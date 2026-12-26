// A space as the basis of a meaning engine: tags and the filter inside the beam, caps
// (entries with a scope) and how they meet, the graph for reasoning, batches on threads,
// and the file a space is saved in and loaded from - in C++ and in the language.
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <thread>
#include <unordered_set>

#include "conforma/actor.hpp"
#include "conforma/bench.hpp"
#include "conforma/engine.hpp"
#include "conforma/geometry.hpp"
#include "conforma/math.hpp"
#include "conforma/space_file.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

Space make_space(std::size_t dim, Model model = Model::Elliptic) {
  Space s;
  s.manifold.dim = dim;
  s.manifold.model = model;
  return s;
}

/// An index over a clustered data set with a conformal field (the shape bench::run_hnsw uses).
struct Built {
  std::vector<Vec> data;
  std::vector<Vec> queries;
  std::unique_ptr<EcHnsw> index;
};

Built build(std::size_t n, std::size_t dim, std::uint64_t seed, HnswParams params = {}, bool insert = true) {
  Built b;
  std::vector<Vec> centres;
  b.data = bench::make_dataset(n, dim, 12, 0.35, seed, &centres);
  b.queries = bench::make_dataset(100, dim, 12, 0.35, seed + 1000);
  Space space = make_space(dim);
  space.field.add_anchor(Anchor{centres[0], 1.5, 0.4});
  space.field.add_anchor(Anchor{centres[1], -0.4, 0.3});
  params.seed = seed;
  b.index = std::make_unique<EcHnsw>(space, params);
  if (insert) {
    for (std::size_t i = 0; i < b.data.size(); ++i) b.index->insert(static_cast<Label>(i), b.data[i]);
  }
  return b;
}

double recall(const std::vector<Hit>& found, const std::vector<Hit>& truth) {
  if (truth.empty()) return 1.0;
  std::unordered_set<Label> labels;
  for (const Hit& h : truth) labels.insert(h.label);
  double hit = 0.0;
  for (const Hit& h : found) hit += labels.count(h.label) != 0 ? 1.0 : 0.0;
  return hit / static_cast<double>(truth.size());
}

bool same_hits(const std::vector<Hit>& a, const std::vector<Hit>& b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i].label != b[i].label || std::memcmp(&a[i].dist, &b[i].dist, sizeof(double)) != 0) return false;
  }
  return true;
}

/// Every layer's list of every label, as the graph's fingerprint.
std::vector<std::vector<Label>> graph_of(const EcHnsw& index, std::size_t n) {
  std::vector<std::vector<Label>> out;
  for (Label i = 0; i < n; ++i) {
    for (int l = 0; l <= index.level_of(i); ++l) out.push_back(index.neighbors(i, l));
  }
  return out;
}

std::string temp_path(const std::string& name) {
  return (std::filesystem::temp_directory_path() / ("conforma_space_" + std::to_string(::getpid()) + "_" + name)).string();
}

/// Writes the index's records and a COMMIT; returns the bytes written.
std::uint64_t save(EcHnsw& index, const std::string& path, bool full) {
  spacefile::Writer w;
  CHECK(w.open(path, full));
  CHECK(index.save_records(w, full));
  spacefile::Out commit;
  commit.u64(7);
  CHECK(w.record(spacefile::kCommit, commit));
  CHECK(w.close(true));
  return w.written();
}

/// Builds an index from every record of the file up to its last COMMIT.
std::unique_ptr<EcHnsw> load(const std::string& path, const Space& space, HnswParams params) {
  spacefile::Scan scan;
  std::string why;
  CHECK_MSG(spacefile::scan(path, scan, why), why);
  auto index = std::make_unique<EcHnsw>(space, params);
  spacefile::Reader in;
  CHECK(in.open(path, why));
  std::uint8_t type = 0;
  std::vector<std::uint8_t> payload;
  while (in.offset() < scan.limit) {
    CHECK(in.next(type, payload) == spacefile::Reader::Next::Record);
    spacefile::In r(payload.data(), payload.size());
    index->load_record(type, r);
  }
  index->finish_load();
  return index;
}

}  // namespace

// --- searches keep their state per thread ------------------------------------------------

TEST(space, searches_on_threads_give_the_digits_of_one_thread) {
  Built b = build(3000, 16, 11);
  const std::vector<std::vector<Hit>> four = b.index->search_batch(b.queries, 10, 0, 4);
  const std::vector<std::vector<Hit>> one = b.index->search_batch(b.queries, 10, 0, 1);
  CHECK_EQ(four.size(), b.queries.size());
  for (std::size_t i = 0; i < b.queries.size(); ++i) {
    CHECK(same_hits(four[i], b.index->search(b.queries[i], 10)));
    CHECK(same_hits(one[i], four[i]));
  }
  CHECK(b.index->search_batch({}, 10).empty());
  CHECK_THROWS(b.index->search_batch({Vec{1.0, 0.0}}, 10));
}

TEST(space, a_batch_builds_the_same_graph_on_any_number_of_threads) {
  Built a = build(2500, 12, 21, {}, false);
  Built b = build(2500, 12, 21, {}, false);
  std::vector<Label> labels(a.data.size());
  for (std::size_t i = 0; i < labels.size(); ++i) labels[i] = static_cast<Label>(i);
  CHECK_EQ(a.index->insert_batch(labels, a.data, 1), labels.size());
  CHECK_EQ(b.index->insert_batch(labels, b.data, 4), labels.size());
  std::string why;
  CHECK_MSG(a.index->check_invariants(&why), why);
  CHECK_MSG(b.index->check_invariants(&why), why);
  CHECK(graph_of(*a.index, labels.size()) == graph_of(*b.index, labels.size()));
  CHECK_EQ(a.index->size(), labels.size());
  // Levels are drawn in order from the index's Rng, as one insert after another draws them.
  Built c = build(2500, 12, 21);
  for (Label i = 0; i < labels.size(); ++i) CHECK_EQ(a.index->level_of(i), c.index->level_of(i));
  double batch = 0.0;
  double serial = 0.0;
  for (const Vec& q : a.queries) {
    batch += recall(a.index->search(q, 10), a.index->brute_force(q, 10));
    serial += recall(c.index->search(q, 10), c.index->brute_force(q, 10));
  }
  batch /= static_cast<double>(a.queries.size());
  serial /= static_cast<double>(a.queries.size());
  std::printf("    recall@10 of a batch-built graph %.4f, one insert after another %.4f\n", batch, serial);
  CHECK(batch >= 0.97);
  CHECK(batch >= serial - 0.02);
}

TEST(space, a_batch_on_the_threads_of_a_program_builds_the_same_graph) {
  // The threads of an actor system take the batch's parts (set_loops). A search keeps fewer than a part has entries, so
  // that most of those of its part before it are no choice of an entry.
  SystemConfig config;
  config.threads = 3;
  ActorSystem system(config);
  HnswParams params;
  params.ef_construction = 24;
  Built a = build(1500, 12, 23, params, false);
  Built b = build(1500, 12, 23, params, false);
  std::vector<Label> labels(a.data.size());
  for (std::size_t i = 0; i < labels.size(); ++i) labels[i] = static_cast<Label>(i);
  CHECK_EQ(a.index->insert_batch(labels, a.data, 1), labels.size());
  b.index->set_loops(system.loops());
  CHECK_EQ(b.index->insert_batch(labels, b.data, 4), labels.size());
  std::string why;
  CHECK_MSG(b.index->check_invariants(&why), why);
  CHECK(graph_of(*a.index, labels.size()) == graph_of(*b.index, labels.size()));
  const std::vector<std::vector<Hit>> shared = b.index->search_batch(b.queries, 10, 0, 4);
  const std::vector<std::vector<Hit>> alone = b.index->search_batch(b.queries, 10, 0, 1);  // one thread: the caller's
  for (std::size_t i = 0; i < b.queries.size(); ++i) CHECK(same_hits(shared[i], alone[i]));
  double sum = 0.0;
  for (const Vec& q : b.queries) sum += recall(b.index->search(q, 10), b.index->brute_force(q, 10));
  CHECK(sum / static_cast<double>(b.queries.size()) >= 0.95);
}

TEST(space, a_batch_goes_into_a_graph_that_has_entries) {
  Built b = build(600, 8, 31);
  const std::vector<Vec> more = bench::make_dataset(1400, 8, 12, 0.35, 32);
  std::vector<Label> labels;
  for (std::size_t i = 0; i < more.size(); ++i) labels.push_back(static_cast<Label>(600 + i));
  b.index->remove(5);
  CHECK_EQ(b.index->insert_batch(labels, more), more.size());
  std::string why;
  CHECK_MSG(b.index->check_invariants(&why), why);
  CHECK_EQ(b.index->size(), 1999u);
  double sum = 0.0;
  for (const Vec& q : b.queries) sum += recall(b.index->search(q, 10), b.index->brute_force(q, 10));
  CHECK(sum / static_cast<double>(b.queries.size()) >= 0.97);
  // Nothing goes in when one label is there already or a vector has the wrong size.
  CHECK_THROWS(b.index->insert_batch({5000, 600}, {more[0], more[1]}));
  CHECK_THROWS(b.index->insert_batch({5000, 5000}, {more[0], more[1]}));
  CHECK_THROWS(b.index->insert_batch({5000}, {Vec{1.0}}));
  CHECK_THROWS(b.index->insert_batch({5000}, {}));
  CHECK_EQ(b.index->size(), 1999u);
  CHECK(!b.index->contains(5000));
  // An index of tombstones only: the batch's first entry is the entry point.
  EcHnsw empty(make_space(3), HnswParams{});
  empty.insert(1, {1.0, 0.0, 0.0});
  empty.remove(1);
  CHECK_EQ(empty.insert_batch({2, 3, 4}, {{0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}, {1.0, 1.0, 0.0}}), 3u);
  CHECK_MSG(empty.check_invariants(&why), why);
  CHECK_EQ(empty.search({0.0, 1.0, 0.1}, 1).at(0).label, 2u);
}

// --- tags: the filter inside the beam ----------------------------------------------------

TEST(space, a_tagged_search_fills_the_beam_with_matches_only) {
  Built b = build(4000, 16, 41);
  // Every tenth entry is "kind", entries 7, 1007 and 3007 are "rare".
  for (Label i = 0; i < 4000; i += 10) CHECK(b.index->add_tag(i, "kind"));
  for (const Label i : {7u, 1007u, 3007u}) CHECK(b.index->add_tag(i, "rare"));
  CHECK(!b.index->add_tag(10, "kind"));
  CHECK(!b.index->add_tag(99999, "kind"));
  double sum = 0.0;
  std::size_t post_filter_short = 0;
  using Plan = EcHnsw::TagPlan;
  for (const Vec& q : b.queries) {
    const std::vector<Hit> found = b.index->search_tagged(q, 10, "kind", 0, nullptr, Plan::Beam);
    const std::vector<Hit> truth = b.index->brute_force_tagged(q, 10, "kind");
    CHECK_EQ(found.size(), 10u);
    CHECK_EQ(truth.size(), 10u);
    for (const Hit& h : found) CHECK(h.label % 10 == 0);
    for (std::size_t i = 1; i < truth.size(); ++i) CHECK(truth[i - 1].dist <= truth[i].dist);
    sum += recall(found, truth);
    // Filtering the 10 nearest afterwards leaves fewer than 10 almost always.
    std::size_t kept = 0;
    for (const Hit& h : b.index->search(q, 10)) kept += h.label % 10 == 0 ? 1 : 0;
    post_filter_short += kept < 10 ? 1 : 0;
  }
  const double mean = sum / static_cast<double>(b.queries.size());
  std::printf("    recall@10 of the tag on 10%% of the entries %.4f; filtering afterwards came up short %zu of %zu times\n", mean,
              post_filter_short, b.queries.size());
  CHECK(mean >= 0.95);
  CHECK(post_filter_short > b.queries.size() / 2);
  // A tag on three entries: the beam reaches every one of them.
  for (const Vec& q : b.queries) {
    const std::vector<Hit> rare = b.index->search_tagged(q, 10, "rare", 0, nullptr, Plan::Beam);
    CHECK(same_hits(rare, b.index->brute_force_tagged(q, 10, "rare")));
  }
  // Auto scans a tag on few entries (m * m <= ef * M_max0 * live): the exact hits, with
  // one distance for each entry that has the tag and no hop of the graph; a tag on every
  // entry goes through the beam.
  CHECK_EQ(b.index->tag_count("kind"), 400u);
  for (Label i = 0; i < 4000; ++i) CHECK(b.index->add_tag(i, "all"));
  for (const Vec& q : b.queries) {
    SearchStats scan;
    CHECK(same_hits(b.index->search_tagged(q, 10, "kind", 0, &scan), b.index->brute_force_tagged(q, 10, "kind")));
    CHECK_EQ(scan.dist_evals, 400u);
    CHECK_EQ(scan.hops, 0u);
    SearchStats beam;
    CHECK(same_hits(b.index->search_tagged(q, 10, "all", 0, &beam), b.index->search_tagged(q, 10, "all", 0, nullptr, Plan::Beam)));
    CHECK(beam.hops > 0);
    CHECK(same_hits(b.index->search_tagged(q, 10, "all", 0, nullptr, Plan::Scan), b.index->brute_force(q, 10)));
  }
  CHECK(b.index->search_tagged(b.queries[0], 10, "nobody").empty());
  CHECK(b.index->brute_force_tagged(b.queries[0], 10, "nobody").empty());
  CHECK((b.index->tags_of(7) == std::vector<std::string>{"rare", "all"}));  // in the order first used
  CHECK((b.index->tags_of(10) == std::vector<std::string>{"kind", "all"}));
  CHECK(b.index->remove_tag(7, "rare"));
  CHECK(!b.index->remove_tag(7, "rare"));
  CHECK(!b.index->remove_tag(7, "nobody"));
  CHECK((b.index->tags_of(7) == std::vector<std::string>{"all"}));
  CHECK(b.index->tags_of(99999).empty());
  CHECK_EQ(b.index->tag_count("rare"), 2u);
  CHECK_EQ(b.index->tag_count("nobody"), 0u);
  // A removed entry is never a match.
  b.index->remove(1007);
  for (const Hit& h : b.index->search_tagged(b.data[1007], 10, "rare")) CHECK(h.label != 1007);
  CHECK_EQ(b.index->brute_force_tagged(b.data[1007], 10, "rare").size(), 1u);
}

// --- caps: entries with a scope ----------------------------------------------------------

TEST(space, how_two_caps_meet_is_exact) {
  EcHnsw index(make_space(3), HnswParams{});
  const double pi = 3.14159265358979323846;
  const auto at = [](double theta) { return Vec{std::cos(theta), std::sin(theta), 0.0}; };
  index.insert(1, at(0.0), 0.5, {"concept"});   // A
  index.insert(2, at(0.1), 0.2, {});            // B, inside A: 0.1 + 0.2 <= 0.5
  index.insert(3, at(0.6), 0.3, {});            // C, a lens with A
  index.insert(4, at(1.4), 0.1, {});            // D, apart from A
  index.insert(5, at(0.0), 0.5, {});            // A again: equal
  index.insert(6, at(0.3), 0.0, {});            // a point inside A
  const CapRelation ab = index.relate(1, 2);
  CHECK_EQ(std::string(ab.relation), std::string("contains"));
  CHECK_EQ(std::string(index.relate(2, 1).relation), std::string("inside"));
  CHECK_NEAR(ab.d, 0.1, 1e-15);
  CHECK_EQ(ab.gap, 0.0);
  CHECK_NEAR(ab.depth, 0.5 - 0.1 - 0.2, 1e-15);
  CHECK_NEAR(ab.lens, 0.4, 1e-15);  // capped by the inner ball's width
  const CapRelation ac = index.relate(1, 3);
  CHECK_EQ(std::string(ac.relation), std::string("overlaps"));
  CHECK_NEAR(ac.lens, 0.5 + 0.3 - 0.6, 1e-15);
  CHECK(ac.depth < 0.0);
  const CapRelation ad = index.relate(1, 4);
  CHECK_EQ(std::string(ad.relation), std::string("disjoint"));
  CHECK_NEAR(ad.gap, 1.4 - 0.5 - 0.1, 1e-15);
  CHECK_EQ(ad.lens, 0.0);
  CHECK_EQ(std::string(index.relate(1, 5).relation), std::string("equal"));
  CHECK_EQ(std::string(index.relate(1, 6).relation), std::string("contains"));
  CHECK_EQ(std::string(index.relate(6, 6).relation), std::string("equal"));
  // Two caps whose radii add up to their distance exactly meet in one point.
  const double d = index.relate(1, 4).d;
  index.insert(7, at(0.0), d / 2, {});
  index.insert(8, at(1.4), d / 2, {});
  CHECK_EQ(std::string(index.relate(7, 8).relation), std::string("touches"));
  // A radius over the diameter is the diameter: the whole space holds everything.
  index.insert(9, at(2.0), 100.0, {});
  CHECK_EQ(index.radius_of(9), pi / 2);
  CHECK_EQ(std::string(index.relate(9, 4).relation), std::string("contains"));
  CHECK_THROWS(index.insert(10, at(0.0), -1.0, {}));
  CHECK_THROWS(index.insert(10, at(0.0), std::nan(""), {}));
  CHECK_THROWS(index.relate(1, 12345));
  CHECK_EQ(index.radius_of(12345), -1.0);
  CHECK(!index.set_radius(12345, 1.0));
  CHECK_THROWS(index.set_radius(1, -0.5));
  // The queries.
  std::vector<Label> got;
  for (const Hit& h : index.caps_containing(at(0.05))) got.push_back(h.label);
  CHECK((got == std::vector<Label>{2, 1, 5, 7, 9}));  // the most specific first (radius, then label)
  got.clear();
  for (const Hit& h : index.caps_over(2)) got.push_back(h.label);
  CHECK((got == std::vector<Label>{1, 5, 7, 9}));
  got.clear();
  for (const Hit& h : index.caps_under(1)) got.push_back(h.label);
  CHECK((got == std::vector<Label>{5, 2, 6}));  // by distance from A's centre; 7 is larger than A
  got.clear();
  for (const Hit& h : index.caps_overlapping(1)) got.push_back(h.label);
  CHECK((got == std::vector<Label>{3}));  // 7 and 9 hold A, 8 is apart
  got.clear();
  for (const Hit& h : index.caps_disjoint(1, 10)) got.push_back(h.label);
  CHECK((got == std::vector<Label>{8, 4}));  // the smallest gap first
  got.clear();
  for (const Hit& h : index.caps_disjoint(1, 1)) got.push_back(h.label);
  CHECK((got == std::vector<Label>{8}));
  CHECK(index.caps_under(6).empty());  // a point holds nothing
  CHECK(index.set_radius(6, 0.25));
  CHECK_EQ(index.radius_of(6), 0.25);
  CHECK(index.set_radius(6, 0.0));
  index.remove(5);
  got.clear();
  for (const Hit& h : index.caps_over(2)) got.push_back(h.label);
  CHECK((got == std::vector<Label>{1, 7, 9}));
}

TEST(space, the_cap_queries_agree_with_every_pair) {
  // 300 points and 60 caps at random; each query against the relation of every pair.
  const std::vector<Vec> data = bench::make_dataset(360, 6, 8, 0.4, 51);
  EcHnsw index(make_space(6), HnswParams{});
  Rng rng(52);
  for (std::size_t i = 0; i < data.size(); ++i) {
    const double r = i % 6 == 0 ? 0.05 + 0.6 * rng.uniform() : 0.0;
    index.insert(static_cast<Label>(i), data[i], r, {});
  }
  const auto labels = [](const std::vector<Hit>& hits) {
    std::set<Label> out;
    for (const Hit& h : hits) out.insert(h.label);
    return out;
  };
  for (Label a = 0; a < data.size(); a += 7) {
    std::set<Label> over, under, overlapping, disjoint;
    for (Label b = 0; b < data.size(); ++b) {
      if (a == b) continue;
      const std::string rel = index.relate(b, a).relation;  // how b meets a
      const bool b_cap = index.radius_of(b) > 0.0;
      if (b_cap && (rel == "contains" || rel == "equal")) over.insert(b);
      if (index.radius_of(a) > 0.0 && (rel == "inside" || rel == "equal")) under.insert(b);
      if (b_cap && rel == "overlaps") overlapping.insert(b);
      if (b_cap && rel == "disjoint") disjoint.insert(b);
    }
    CHECK(labels(index.caps_over(a)) == over);
    CHECK(labels(index.caps_under(a)) == under);
    CHECK(labels(index.caps_overlapping(a)) == overlapping);
    CHECK(labels(index.caps_disjoint(a, data.size())) == disjoint);
    std::set<Label> containing;
    for (Label b = 0; b < data.size(); ++b) {
      const double r = index.radius_of(b);
      if (r > 0.0 && index.space().manifold.geodesic(*index.vector_of(b), data[a]) <= r) containing.insert(b);
    }
    CHECK(labels(index.caps_containing(data[a])) == containing);
  }
}

// --- the graph ---------------------------------------------------------------------------

TEST(space, a_walk_over_the_graph_follows_its_links) {
  Built b = build(1500, 8, 61);
  const Label start = 3;
  // One hop: the links of layer 0, by distance.
  const std::vector<Label> links = b.index->neighbors(start, 0);
  std::vector<Hit> one = b.index->expand(start, 1, 1000);
  std::set<Label> a(links.begin(), links.end());
  std::set<Label> c;
  for (const Hit& h : one) c.insert(h.label);
  CHECK(a == c);
  for (std::size_t i = 1; i < one.size(); ++i) CHECK(one[i - 1].dist <= one[i].dist);
  // Two hops: breadth first, at most `limit`, never the start, each entry once.
  const std::vector<Hit> two = b.index->expand(start, 2, 200);
  CHECK(two.size() == 200u);
  std::set<Label> seen;
  for (const Hit& h : two) {
    CHECK(h.label != start);
    CHECK(seen.insert(h.label).second);
  }
  for (std::size_t i = 0; i < one.size(); ++i) CHECK_EQ(two[i].label, one[i].label);
  CHECK(b.index->expand(start, 0, 10).empty());
  CHECK(b.index->expand(start, 3, 0).empty());
  // A path: consecutive entries linked, as short as breadth first finds.
  std::map<Label, int> hops{{start, 0}};
  std::vector<Label> frontier{start};
  for (int h = 1; !frontier.empty(); ++h) {
    std::vector<Label> next;
    for (const Label f : frontier) {
      for (const Label n : b.index->neighbors(f, 0)) {
        if (hops.emplace(n, h).second) next.push_back(n);
      }
    }
    frontier = next;
  }
  for (const Label to : {Label{10}, Label{700}, Label{1499}}) {
    const std::vector<Label> path = b.index->graph_path(start, to, 64);
    CHECK(!path.empty());
    CHECK_EQ(path.front(), start);
    CHECK_EQ(path.back(), to);
    CHECK_EQ(static_cast<int>(path.size()) - 1, hops.at(to));
    for (std::size_t i = 1; i < path.size(); ++i) {
      const std::vector<Label> n = b.index->neighbors(path[i - 1], 0);
      CHECK(std::find(n.begin(), n.end(), path[i]) != n.end());
    }
    if (hops.at(to) > 1) CHECK(b.index->graph_path(start, to, static_cast<std::size_t>(hops.at(to) - 1)).empty());
  }
  CHECK((b.index->graph_path(start, start, 0) == std::vector<Label>{start}));
  CHECK_THROWS(b.index->graph_path(start, 99999, 3));
  CHECK_THROWS(b.index->expand(99999, 1, 1));
  // Removed entries are not walked through and not listed.
  for (const Label n : links) b.index->remove(n);
  CHECK(b.index->neighbors(start, 0).empty());
  CHECK(b.index->expand(start, 3, 100).empty());
}

// --- the file of a space -----------------------------------------------------------------

TEST(space, a_saved_index_loads_to_the_same_hits_and_digits) {
  HnswParams params;
  params.M = 8;
  params.ef_construction = 64;
  Built b = build(1200, 10, 71, params);
  for (Label i = 0; i < 1200; i += 9) b.index->add_tag(i, "nine");
  for (Label i = 0; i < 1200; i += 50) b.index->set_radius(i, 0.2);
  for (Label i = 3; i < 1200; i += 101) b.index->remove(i);
  b.index->repair();
  const std::string path = temp_path("index.space");
  const std::uint64_t whole = save(*b.index, path, true);
  std::unique_ptr<EcHnsw> loaded = load(path, b.index->space(), b.index->params());
  const auto same = [&](const EcHnsw& x, const EcHnsw& y) {
    std::string why;
    CHECK_MSG(y.check_invariants(&why), why);
    CHECK_EQ(x.size(), y.size());
    CHECK_EQ(x.tombstones(), y.tombstones());
    CHECK_EQ(x.max_level(), y.max_level());
    CHECK_EQ(x.tag_count("nine"), y.tag_count("nine"));
    for (const Vec& q : b.queries) {
      CHECK(same_hits(x.search(q, 10), y.search(q, 10)));
      CHECK(same_hits(x.search_tagged(q, 5, "nine"), y.search_tagged(q, 5, "nine")));
      CHECK(same_hits(x.search_tagged(q, 5, "nine", 0, nullptr, EcHnsw::TagPlan::Beam),
                      y.search_tagged(q, 5, "nine", 0, nullptr, EcHnsw::TagPlan::Beam)));
      CHECK(same_hits(x.caps_containing(q), y.caps_containing(q)));
    }
    for (Label i = 0; i < 1500; ++i) {
      CHECK_EQ(x.level_of(i), y.level_of(i));
      CHECK(x.tags_of(i) == y.tags_of(i));
      CHECK_EQ(x.radius_of(i), y.radius_of(i));
      for (int l = 0; l <= x.level_of(i); ++l) CHECK(x.neighbors(i, l) == y.neighbors(i, l));
    }
  };
  same(*b.index, *loaded);
  // The Rng travels with the file: the next insert lands on the same level, in the same place.
  const Vec extra = bench::make_dataset(1, 10, 1, 0.3, 72)[0];
  CHECK_EQ(b.index->insert(5000, extra), loaded->insert(5000, extra));
  CHECK(b.index->neighbors(5000, 0) == loaded->neighbors(5000, 0));
  // Changes after a save are appended: new entries whole, changed lists, flags and tags alone.
  std::vector<Label> labels;
  const std::vector<Vec> more = bench::make_dataset(299, 10, 12, 0.35, 73);
  for (std::size_t i = 0; i < more.size(); ++i) labels.push_back(static_cast<Label>(1200 + i));
  b.index->insert_batch(labels, more);
  b.index->add_tag(1250, "late");
  b.index->remove(20);
  b.index->update_vec(30, more[3]);
  b.index->set_radius(40, 0.1);
  const std::uint64_t appended = save(*b.index, path, false);
  std::printf("    file: %llu bytes whole for 1200 entries, %llu bytes appended for 300 more and 4 changes\n",
              static_cast<unsigned long long>(whole), static_cast<unsigned long long>(appended));
  CHECK(appended < whole);
  loaded = load(path, b.index->space(), b.index->params());
  same(*b.index, *loaded);
  CHECK((loaded->tags_of(1250) == std::vector<std::string>{"late"}));
  // Saved again with nothing changed: the state alone.
  CHECK(save(*b.index, path, false) < 200u);
  // After compact the ids change: the next save is whole whatever was asked.
  const std::size_t nines = b.index->tag_count("nine");
  b.index->compact();
  CHECK(b.index->needs_full_save());
  CHECK(b.index->tag_count("nine") <= nines);
  save(*b.index, path, true);
  loaded = load(path, b.index->space(), b.index->params());
  same(*b.index, *loaded);
  std::remove(path.c_str());
}

TEST(space, a_cut_file_loads_to_its_last_commit_and_damage_is_found) {
  Built b = build(300, 6, 81);
  const std::string path = temp_path("cut.space");
  save(*b.index, path, true);
  const auto first_size = std::filesystem::file_size(path);
  const std::vector<Vec> more = bench::make_dataset(50, 6, 4, 0.3, 82);
  for (std::size_t i = 0; i < more.size(); ++i) b.index->insert(static_cast<Label>(300 + i), more[i]);
  save(*b.index, path, false);
  const auto full_size = std::filesystem::file_size(path);
  spacefile::Scan scan;
  std::string why;
  CHECK_MSG(spacefile::scan(path, scan, why), why);
  CHECK_EQ(scan.limit, full_size);
  CHECK(spacefile::ends_with_commit(path, full_size, 7));
  CHECK(!spacefile::ends_with_commit(path, full_size, 8));
  CHECK(!spacefile::ends_with_commit(path, full_size - 1, 7));
  // Cut in the middle of the second save: the first save is what the file holds.
  std::filesystem::resize_file(path, first_size + (full_size - first_size) / 2);
  CHECK_MSG(spacefile::scan(path, scan, why), why);
  CHECK_EQ(scan.limit, first_size);
  std::unique_ptr<EcHnsw> loaded = load(path, b.index->space(), b.index->params());
  CHECK_EQ(loaded->size(), 300u);
  // A byte changed inside the first save: damage, not a cut.
  {
    std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
    f.seekp(static_cast<std::streamoff>(first_size / 2));
    char c = 0;
    f.read(&c, 1);
    f.seekp(static_cast<std::streamoff>(first_size / 2));
    c = static_cast<char>(c ^ 0x40);
    f.write(&c, 1);
  }
  CHECK(!spacefile::scan(path, scan, why));
  CHECK(why.find("damaged") != std::string::npos);
  // Not a space file; a file with no commit.
  {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << "hello";
  }
  CHECK(!spacefile::scan(path, scan, why));
  CHECK(why.find("not a saved space") != std::string::npos);
  {
    spacefile::Writer w;
    CHECK(w.open(path, true));
    CHECK(w.close(false));
  }
  CHECK(!spacefile::scan(path, scan, why));
  CHECK(why.find("no complete save") != std::string::npos);
  std::remove(path.c_str());
  CHECK(!spacefile::scan(path, scan, why));
  CHECK_EQ(spacefile::crc32(reinterpret_cast<const std::uint8_t*>("123456789"), 9), 0xCBF43926u);
}

TEST(space, records_that_do_not_fit_are_refused) {
  EcHnsw index(make_space(3), HnswParams{});
  const auto refuse = [&](std::uint8_t type, const spacefile::Out& p) {
    spacefile::In in(p.bytes().data(), p.size());
    CHECK_THROWS(index.load_record(type, in));
  };
  spacefile::Out p;
  p.u32(5);  // an entry out of order
  refuse(spacefile::kNode, p);
  p.clear();
  p.u32(0);  // a change to an entry that does not exist
  refuse(spacefile::kLinks, p);
  p.clear();
  p.u32(3);  // tags out of order
  p.u32(0);
  refuse(spacefile::kTags, p);
  p.clear();
  p.u32(1);  // a state for another number of entries
  refuse(spacefile::kState, p);
  p.clear();
  p.u32(0);  // a vector of the wrong dimension
  p.u64(1);
  p.i32(0);
  p.u8(0);
  p.f64(0.0);
  p.u32(0);
  p.u32(2);
  p.f64(1.0);
  p.f64(0.0);
  refuse(spacefile::kNode, p);
}

TEST(space, a_list_longer_than_its_cap_is_refused_on_load) {
  // An entry whose list on layer 0 is longer than M_max0 does not fit the index's storage.
  HnswParams params;
  params.M = 4;
  params.M_max0 = 4;
  EcHnsw index(make_space(3), params);
  CHECK_EQ(index.params().M_max0, 4u);
  spacefile::Out p;
  p.u32(0);  // the entry: id, label, level, tombstone, radius, tags, the point
  p.u64(1);
  p.i32(0);
  p.u8(0);
  p.f64(0.0);
  p.u32(0);
  p.u32(3);
  p.f64(1.0);
  p.f64(0.0);
  p.f64(0.0);
  p.u32(1);  // one layer, five links
  p.u32(5);
  for (std::uint32_t i = 0; i < 5; ++i) p.u32(0);
  spacefile::In in(p.bytes().data(), p.size());
  CHECK_THROWS(index.load_record(spacefile::kNode, in));
}

TEST(space, the_vector_of_an_entry_stays_put_while_the_index_grows) {
  Built b = build(50, 8, 31);
  const Vec* first = b.index->vector_of(7);
  CHECK(first != nullptr);
  CHECK(*first == normalize(b.data[7]));
  CHECK(b.index->vector_of(7) == first);  // made once
  std::vector<Vec> more = bench::make_dataset(3000, 8, 12, 0.35, 32);
  for (std::size_t i = 0; i < more.size(); ++i) b.index->insert(static_cast<Label>(1000 + i), more[i]);
  CHECK(b.index->vector_of(7) == first);
  CHECK(*first == normalize(b.data[7]));
  // A new point: a new copy, of the new point.
  CHECK(b.index->update_vec(7, more[0]));
  const Vec* moved = b.index->vector_of(7);
  CHECK(moved != nullptr);
  CHECK(*moved == normalize(more[0]));
  CHECK(b.index->vector_of(8000) == nullptr);
  // A copy without one kept by the index.
  Vec copy;
  CHECK(b.index->point_of(9, copy));
  CHECK(copy == normalize(b.data[9]));
  CHECK(!b.index->point_of(8000, copy));
}

namespace {

/// A backend that runs the kernels of the bound that lets a search skip distances (MAP
/// kernels with 7 scalars) from their description, and checks each result against the
/// distance it bounds; it hands every other kernel back.
std::atomic<std::size_t> bounds_checked{0};
std::atomic<std::size_t> bounds_over{0};
int run_bound(void*, const conforma_math_kernel* k, double* out) {
  if (k->shape != CONFORMA_MATH_MAP || k->n_scalars != 7 || k->n_inputs != 2) return 0;
  math::run_described(*k, out);
  const double* omegas = k->inputs[0].data;
  const double* d = k->inputs[1].data;
  const double omega_u = k->scalars[1];
  const double scale = k->scalars[2];
  for (std::size_t r = 0; r < k->n; ++r) {
    // The conformal distance on the elliptic model, from the dot product.
    const double exact = (0.5 * (omega_u + omegas[r])) * (scale * math::acos_clip(std::fabs(d[r])));
    if (!(out[r] <= exact * exact * (1.0 + 1e-13))) bounds_over.fetch_add(1);
    bounds_checked.fetch_add(1);
  }
  return 1;
}

}  // namespace

TEST(space, the_bound_that_skips_distances_is_under_each_distance) {
  const conforma_math_vtable vtable{&run_bound};
  CHECK(math::register_backend("bound_check", vtable, nullptr));
  bool known = false;
  const math::Backend* backend = math::find_backend("bound_check", &known);
  CHECK(backend != nullptr);
  Built a = build(1500, 12, 41, {}, false);
  Built b = build(1500, 12, 41, {}, false);
  Space space = b.index->space();
  space.manifold.backend = backend;
  HnswParams params = b.index->params();
  b.index = std::make_unique<EcHnsw>(space, params);
  for (std::size_t i = 0; i < a.data.size(); ++i) {
    a.index->insert(static_cast<Label>(i), a.data[i]);
    b.index->insert(static_cast<Label>(i), a.data[i]);
  }
  std::printf("    %zu bounds checked\n", bounds_checked.load());
  CHECK(bounds_checked.load() > 10000);
  CHECK_EQ(bounds_over.load(), 0u);
  // The bounds from the description skip what the compiled loop skips: the same graph, the
  // same hits.
  CHECK(graph_of(*a.index, a.data.size()) == graph_of(*b.index, a.data.size()));
  for (const Vec& q : a.queries) CHECK(same_hits(a.index->search(q, 10), b.index->search(q, 10)));
}

TEST(space, the_described_kernels_build_the_graph_of_the_compiled_loops) {
  // Every kernel of the index from its description (the backend `shared`): the dot products,
  // the bounds, the distances and the chords give the digits of the loops the CPU runs.
  bool known = false;
  const math::Backend* shared = math::find_backend("shared", &known);
  CHECK(shared != nullptr);
  Built a = build(1200, 12, 43, {}, false);
  Built b = build(1200, 12, 43, {}, false);
  Space space = b.index->space();
  space.manifold.backend = shared;
  b.index = std::make_unique<EcHnsw>(space, b.index->params());
  std::vector<Label> labels(a.data.size());
  for (std::size_t i = 0; i < labels.size(); ++i) labels[i] = static_cast<Label>(i);
  // A few points twice, so that some pairs are near (the chords).
  for (std::size_t i = 0; i < 20; ++i) a.data[600 + i] = a.data[i];
  CHECK_EQ(a.index->insert_batch(labels, a.data, 2), labels.size());
  CHECK_EQ(b.index->insert_batch(labels, a.data, 2), labels.size());
  CHECK(graph_of(*a.index, labels.size()) == graph_of(*b.index, labels.size()));
  for (const Vec& q : a.queries) {
    CHECK(same_hits(a.index->search(q, 10), b.index->search(q, 10)));
    CHECK(same_hits(a.index->brute_force(q, 10), b.index->brute_force(q, 10)));
  }
}

TEST(space, memory_is_counted_per_entry) {
  Built b = build(2000, 32, 91);
  const std::uint64_t bytes = b.index->memory_bytes();
  // At least the vectors themselves; at most what vectors and full lists would take.
  CHECK(bytes > 2000u * 32u * 8u);
  CHECK(bytes < 2000u * (32u * 8u + 2u * 32u * 4u + 600u));
}

// --- in the language -----------------------------------------------------------------------

namespace {

struct Lines {
  SpinWord word;
  std::vector<std::string> lines;
};

std::vector<std::string> run_program(const std::string& source, bool* ok = nullptr) {
  Lines out;
  EngineOptions options;
  options.out = [&out](std::string_view line) {
    const SpinHold hold(out.word);
    out.lines.emplace_back(line);
  };
  std::vector<Diagnostic> diagnostics;
  bool good = false;
  {
    Engine engine(std::move(options));
    good = engine.run(source, diagnostics);
  }
  if (ok != nullptr) *ok = good;
  if (!good && ok == nullptr) {
    std::string text;
    for (const Diagnostic& d : diagnostics) text += d.code + " line " + std::to_string(d.span.line) + ": " + d.message + "\n";
    CHECK_MSG(good, "the program failed:\n" << text);
  }
  return out.lines;
}

const char* kSpace = R"(
space S { dim: 4, M: 6, ef_search: 24, seed: 5 }
)";

}  // namespace

TEST(space_lang, tags_caps_and_the_graph_in_a_program) {
  const std::vector<std::string> lines = run_program(std::string(kSpace) + R"(
var names: List<String> = [];
var places: List<Vec> = [];
for i in 0 .. 300 {
  let t = float(i);
  names = push(names, "p" + str(i));
  places = push(places, [sin(t), cos(t * 1.3), sin(t * 0.7), cos(t * 2.1)]);
}
print(insert_all(S, names, places), size(S));
insert(S, "q", [1.0, 0.2, 0.0, 0.0], ["kind", "rare"]);
print(tags(S, "q"), tag(S, "p3", "kind"), tag(S, "p3", "kind"), untag(S, "p4", "kind"), tag(S, "nobody", "kind"));
let near = nearest_where(S, [1.0, 0.0, 0.0, 0.0], 5, "kind");
let truth = exact_where(S, [1.0, 0.0, 0.0, 0.0], 5, "kind");
print(len(near), len(truth), recall(near, truth), truth[0].name);
insert_cap(S, "animal", [1.0, 0.0, 0.0, 0.0], 0.6);
insert_cap(S, "dog", [1.0, 0.1, 0.0, 0.0], 0.2, ["concept"]);
insert_cap(S, "plant", [0.0, 0.0, 1.0, 0.0], 0.3);
print(cap_relation(S, "animal", "dog"), cap_relation(S, "dog", "animal"), cap_relation(S, "animal", "plant"));
print(round(cap_gap(S, "dog", "plant"), 4), round(cap_depth(S, "animal", "dog"), 4), round(cap_lens(S, "animal", "dog"), 4));
print(cap_radius(S, "dog"), set_radius(S, "dog", 0.25), cap_radius(S, "dog"), set_radius(S, "nobody", 1.0));
var over: List<String> = [];
for h in caps_over(S, "dog") {
  over = push(over, h.name);
}
print(over, len(caps_containing(S, [1.0, 0.05, 0.0, 0.0])) >= 2, len(caps_disjoint(S, "dog", 5)), len(caps_overlapping(S, "dog")));
print(len(caps_under(S, "animal")) >= 2, caps_under(S, "animal")[0].name);
let links = neighbors(S, "p10", 0);
let ring = expand(S, "p10", 1, 1000);
print(len(links) == len(ring), len(expand(S, "p10", 2, 50)), len(neighbors(S, "p10", 99)));
let path = graph_path(S, "p10", "p200", 32);
print(path[0], path[len(path) - 1], len(graph_path(S, "p10", "p10", 0)));
let many = nearest_all(S, [[1.0, 0.0, 0.0, 0.0], [0.0, 1.0, 0.0, 0.0]], 3);
print(len(many), len(many[0]), many[1][0].name == nearest(S, [0.0, 1.0, 0.0, 0.0], 1)[0].name);
print(space_bytes(S) > 300 * 4 * 8);
)");
  CHECK_EQ(lines.size(), 12u);
  if (lines.size() < 12) return;
  CHECK_EQ(lines[0], "300 300");
  CHECK_EQ(lines[1], "[kind, rare] true false false false");
  CHECK_EQ(lines[2], "2 2 1 q");  // "q" and "p3" carry the tag
  CHECK_EQ(lines[3], "contains inside disjoint");
  CHECK_EQ(lines[5], "0.2 true 0.25 false");
  CHECK_EQ(lines[6].substr(0, 9), "[animal] ");
  CHECK_EQ(lines[7], "true dog");
  CHECK_EQ(lines[8].substr(0, 5), "true ");
  CHECK_EQ(lines[9], "p10 p200 1");
  CHECK_EQ(lines[10], "2 3 true");
  CHECK_EQ(lines[11], "true");
}

TEST(space_lang, a_space_saved_by_one_program_is_loaded_by_another) {
  const std::string path = temp_path("program.space");
  std::remove(path.c_str());
  const std::string build_part = std::string(kSpace) + R"(
for i in 0 .. 400 {
  let t = float(i);
  insert(S, "p" + str(i), [sin(t), cos(t * 1.3), sin(t * 0.7), cos(t * 2.1)], ["all"]);
}
anchor(S, [1.0, 0.0, 0.0, 0.0], 1.5, 0.4);
insert_cap(S, "c", [0.0, 1.0, 0.0, 0.0], 0.5);
remove(S, "p7");
)";
  const std::string query_part = R"(
for h in nearest(S, [0.3, 0.5, -0.2, 0.7], 5) {
  print(h.name, h.dist);
}
print(omega(point(S, [1.0, 0.0, 0.0, 0.0])), size(S), cap_radius(S, "c"), tags(S, "p9"));
)";
  const std::vector<std::string> first =
      run_program(build_part + "match (save(S, \"" + path + "\")) {\n  Ok(n) => { print(n); }\n  Err(e) => { print(e); }\n}\n" + query_part);
  const std::vector<std::string> second =
      run_program(std::string(kSpace) + "match (load(S, \"" + path + "\")) {\n  Ok(n) => { print(n); }\n  Err(e) => { print(e); }\n}\n" + query_part);
  CHECK_EQ(first.size(), 7u);
  CHECK_EQ(second.size(), 7u);
  if (first.size() != 7 || second.size() != 7) return;
  CHECK(std::stoll(first[0]) > 0);
  CHECK_EQ(second[0], "400");
  for (std::size_t i = 1; i < 7; ++i) CHECK_EQ(first[i], second[i]);
  // The second program adds and saves again: an append, smaller than the whole.
  const std::string grow = std::string(kSpace) + "let _ = load(S, \"" + path + "\");\n" + R"(
insert(S, "late", [0.3, 0.5, -0.2, 0.7]);
match (save(S, ")" + path + R"(")) {
  Ok(n) => { print(n); }
  Err(e) => { print(e); }
}
)";
  const std::vector<std::string> grown = run_program(grow);
  CHECK_EQ(grown.size(), 1u);
  if (grown.size() == 1) {
    std::printf("    a program's save: %s bytes whole, %s bytes appended for one more entry\n", first[0].c_str(), grown[0].c_str());
    CHECK(std::stoll(grown[0]) < std::stoll(first[0]) / 4);
  }
  const std::vector<std::string> third =
      run_program(std::string(kSpace) + "let _ = load(S, \"" + path + "\");\nprint(size(S), nearest(S, [0.3, 0.5, -0.2, 0.7], 1)[0].name);\n");
  CHECK((third == std::vector<std::string>{"401 late"}));
  // Errors are values: a space that is not empty, a file that is not there, another shape.
  const std::vector<std::string> errors = run_program(R"(
space S { dim: 4 }
space T { dim: 5 }
insert(S, "x", [1.0, 0.0, 0.0, 0.0]);
match (load(S, ")" + path + R"(")) {
  Ok(n) => { print(n); }
  Err(e) => { print(e); }
}
match (load(T, ")" + path + R"(")) {
  Ok(n) => { print(n); }
  Err(e) => { print(e); }
}
match (load(T, ")" + path + R"(.missing")) {
  Ok(n) => { print(n); }
  Err(e) => { print(e); }
}
)");
  CHECK_EQ(errors.size(), 3u);
  if (errors.size() == 3) {
    CHECK(errors[0].find("needs an empty space") != std::string::npos);
    CHECK(errors[1].find("holds a space of dim 4") != std::string::npos);
    CHECK(errors[2].find("cannot open") != std::string::npos);
  }
  // A file whose names are not the labels of its entries (one label moved to the label of
  // the removed entry, its CRC made good again) is refused, and the space stays empty:
  // the index the router had loaded goes with the names.
  {
    std::vector<std::uint8_t> bytes;
    {
      std::FILE* f = std::fopen(path.c_str(), "rb");
      CHECK(f != nullptr);
      if (f == nullptr) return;
      std::uint8_t buf[4096];
      std::size_t got = 0;
      while ((got = std::fread(buf, 1, sizeof buf, f)) > 0) bytes.insert(bytes.end(), buf, buf + got);
      std::fclose(f);
    }
    const auto get32 = [&](std::size_t at) {
      return static_cast<std::uint32_t>(bytes[at]) | static_cast<std::uint32_t>(bytes[at + 1]) << 8 |
             static_cast<std::uint32_t>(bytes[at + 2]) << 16 | static_cast<std::uint32_t>(bytes[at + 3]) << 24;
    };
    const auto get64 = [&](std::size_t at) { return static_cast<std::uint64_t>(get32(at)) | static_cast<std::uint64_t>(get32(at + 4)) << 32; };
    std::set<std::uint64_t> labels;
    std::uint64_t next = 0;
    std::size_t first_record = 0;  // where the first NAMES record starts
    std::size_t first_label = 0;   // where its first label is
    for (std::size_t at = spacefile::kHeaderBytes; at + 5 <= bytes.size();) {
      const std::uint8_t type = bytes[at];
      const std::uint32_t n = get32(at + 1);
      const std::size_t body = at + 5;
      if (type == spacefile::kCoord) next = get64(body);
      if (type == spacefile::kNames) {
        std::size_t q = body + 4;
        for (std::uint32_t i = 0, count = get32(body); i < count; ++i) {
          const std::uint8_t op = bytes[q];
          const std::uint64_t label = get64(q + 1);
          if (first_label == 0) {
            first_record = at;
            first_label = q + 1;
          }
          q += 9;
          if (op == 1) {
            labels.insert(label);
            q += 4 + get32(q);
          } else {
            labels.erase(label);
          }
        }
      }
      at = body + n + 4;
    }
    std::uint64_t gap = 1;
    while (labels.count(gap) != 0) ++gap;
    CHECK(gap < next && first_label != 0);
    if (gap >= next || first_label == 0) return;
    for (int i = 0; i < 8; ++i) bytes[first_label + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(gap >> (8 * i));
    const std::uint32_t n = get32(first_record + 1);
    const std::uint32_t crc = spacefile::crc32(bytes.data() + first_record + 5, n, spacefile::crc32(bytes.data() + first_record, 5));
    for (int i = 0; i < 4; ++i) bytes[first_record + 5 + n + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(crc >> (8 * i));
    const std::string bad = path + ".bad";
    std::FILE* f = std::fopen(bad.c_str(), "wb");
    CHECK(f != nullptr);
    if (f == nullptr) return;
    std::fwrite(bytes.data(), 1, bytes.size(), f);
    std::fclose(f);
    const std::vector<std::string> refused = run_program(std::string(kSpace) + R"(
match (load(S, ")" + bad + R"(")) {
  Ok(n) => { print(n); }
  Err(e) => { print(e); }
}
print(size(S), len(nearest(S, [0.3, 0.5, -0.2, 0.7], 3)));
match (load(S, ")" + path + R"(")) {
  Ok(n) => { print(n); }
  Err(e) => { print(e); }
}
print(size(S), nearest(S, [0.3, 0.5, -0.2, 0.7], 1)[0].name);
)");
    CHECK_EQ(refused.size(), 4u);
    if (refused.size() == 4) {
      CHECK(refused[0].find("are not the labels of its 401 entries") != std::string::npos);
      CHECK_EQ(refused[1], "0 0");
      CHECK_EQ(refused[2], "401");
      CHECK_EQ(refused[3], "401 late");
    }
    std::remove(bad.c_str());
  }
  std::remove(path.c_str());
}

TEST(space_lang, the_checker_knows_the_new_built_ins) {
  bool ok = true;
  (void)run_program("space S { dim: 3 }\ndef f() { insert_cap(S, \"a\", [1.0, 0.0, 0.0], 0.5); }\n", &ok);
  CHECK(!ok);  // actor_io is not declared
  (void)run_program("space S { dim: 3 }\nlet x = nearest_where(S, [1.0, 0.0, 0.0], 2, 7);\n", &ok);
  CHECK(!ok);  // the tag is a String
  (void)run_program("space S { dim: 3 }\nlet x = save(S, \"p\") + 1;\n", &ok);
  CHECK(!ok);  // a Result, not an Int
  (void)run_program("space S { dim: 3 }\ninsert(S, \"a\", [1.0, 0.0], [\"t\"]);\n", &ok);
  CHECK(!ok);  // two coordinates in a space of three
}

// --- measured at 10^5 entries ------------------------------------------------------------

namespace {

double seconds_since(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}

/// The resident memory of this process, from /proc/self/statm (0 where there is none).
double rss_mb() {
  std::ifstream f("/proc/self/statm");
  long pages = 0;
  long resident = 0;
  if (!(f >> pages >> resident)) return 0.0;
  return static_cast<double>(resident) * static_cast<double>(::sysconf(_SC_PAGESIZE)) / (1024.0 * 1024.0);
}

}  // namespace

BENCH(space_basis_at_1e5_entries) {
  const std::size_t n = 100000;
  const std::size_t dim = 32;
  std::vector<Vec> centres;
  const std::vector<Vec> data = bench::make_dataset(n, dim, 32, 0.35, 42, &centres);
  const std::vector<Vec> queries = bench::make_dataset(1000, dim, 32, 0.35, 43);
  Space space = make_space(dim);
  for (std::size_t a = 0; a < 4; ++a) space.field.add_anchor(Anchor{centres[a], 1.5, 0.4});
  HnswParams params;
  std::vector<Label> labels(n);
  for (std::size_t i = 0; i < n; ++i) labels[i] = static_cast<Label>(i);
  const unsigned cores = std::thread::hardware_concurrency();
  std::printf("    n %zu, dim %zu, M %zu, M_max0 %zu, ef_construction %zu, ef_search %zu, %u cores\n", n, dim, params.M, params.M_max0,
              params.ef_construction, params.ef_search, cores);

  const auto measure = [&](const EcHnsw& index, const char* what) {
    std::vector<std::vector<Hit>> truth(queries.size());
    for (std::size_t i = 0; i < queries.size(); ++i) truth[i] = index.brute_force(queries[i], 10);
    double found = 0.0;
    const auto t = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < queries.size(); ++i) found += recall(index.search(queries[i], 10), truth[i]);
    const double latency = seconds_since(t) / static_cast<double>(queries.size()) * 1e6;
    std::printf("    %s: recall@10 %.4f, %.1f us a query\n", what, found / static_cast<double>(queries.size()), latency);
  };

  double before = rss_mb();
  auto serial = std::make_unique<EcHnsw>(space, params);
  auto t = std::chrono::steady_clock::now();
  for (std::size_t i = 0; i < n; ++i) serial->insert(labels[i], data[i]);
  const double serial_s = seconds_since(t);
  const double serial_mb = rss_mb() - before;
  std::printf("    one insert after another: %.2f s; memory %.1f MB resident (%.0f bytes an entry), %.0f bytes an entry counted\n", serial_s,
              serial_mb, serial_mb * 1024 * 1024 / static_cast<double>(n),
              static_cast<double>(serial->memory_bytes()) / static_cast<double>(n));
  measure(*serial, "one insert after another");

  for (const unsigned threads : {1u, 4u}) {
    EcHnsw batch(space, params);
    t = std::chrono::steady_clock::now();
    batch.insert_batch(labels, data, threads);
    std::printf("    insert_batch on %u thread%s: %.2f s\n", threads, threads == 1 ? "" : "s", seconds_since(t));
    if (threads == 4) measure(batch, "insert_batch");
  }

  for (const unsigned threads : {1u, 4u}) {
    t = std::chrono::steady_clock::now();
    const auto hits = serial->search_batch(queries, 10, 0, threads);
    std::printf("    search_batch of %zu queries on %u thread%s: %.3f s\n", queries.size(), threads, threads == 1 ? "" : "s",
                seconds_since(t));
  }

  for (std::size_t i = 0; i < n; i += 10) serial->add_tag(static_cast<Label>(i), "tenth");
  for (std::size_t i = 0; i < n; i += 1000) serial->add_tag(static_cast<Label>(i), "thousandth");
  for (std::size_t i = 0; i < n; i += 2) serial->add_tag(static_cast<Label>(i), "half");
  for (const char* tag : {"half", "tenth", "thousandth"}) {
    for (const EcHnsw::TagPlan plan : {EcHnsw::TagPlan::Auto, EcHnsw::TagPlan::Beam, EcHnsw::TagPlan::Scan}) {
      double found = 0.0;
      double latency = 0.0;
      for (const Vec& q : queries) {
        const auto truth = serial->brute_force_tagged(q, 10, tag);
        t = std::chrono::steady_clock::now();
        const auto hits = serial->search_tagged(q, 10, tag, 0, nullptr, plan);
        latency += seconds_since(t);
        found += recall(hits, truth);
      }
      std::printf("    tag on %zu entries, %s: recall@10 %.4f, %.1f us a query\n", serial->tag_count(tag),
                  plan == EcHnsw::TagPlan::Auto ? "auto" : plan == EcHnsw::TagPlan::Beam ? "beam" : "scan",
                  found / static_cast<double>(queries.size()), latency / static_cast<double>(queries.size()) * 1e6);
    }
  }

  const std::string path = temp_path("bench.space");
  t = std::chrono::steady_clock::now();
  const std::uint64_t whole = save(*serial, path, true);
  const double save_s = seconds_since(t);
  before = rss_mb();
  t = std::chrono::steady_clock::now();
  std::unique_ptr<EcHnsw> loaded = load(path, serial->space(), serial->params());
  std::printf("    save whole: %.1f MB in %.2f s; load: %.2f s, %.1f MB resident more\n", static_cast<double>(whole) / (1024 * 1024), save_s,
              seconds_since(t), rss_mb() - before);
  std::vector<Label> more_labels;
  const std::vector<Vec> more = bench::make_dataset(1000, dim, 32, 0.35, 44);
  for (std::size_t i = 0; i < more.size(); ++i) more_labels.push_back(static_cast<Label>(n + i));
  serial->insert_batch(more_labels, more);
  t = std::chrono::steady_clock::now();
  const std::uint64_t appended = save(*serial, path, false);
  std::printf("    1000 more entries appended: %.2f MB in %.3f s\n", static_cast<double>(appended) / (1024 * 1024), seconds_since(t));
  std::remove(path.c_str());
}

namespace {

/// A digest of the whole graph (every entry's level and links on each layer, by label), so
/// that two builds can be compared for the same graph.
std::uint64_t graph_digest(const EcHnsw& index, std::size_t n) {
  std::uint64_t h = 0;
  for (std::size_t i = 0; i < n; ++i) {
    const Label label = static_cast<Label>(i);
    const int level = index.level_of(label);
    h = Rng::mix(h ^ static_cast<std::uint64_t>(level + 1), label);
    for (int l = 0; l <= level; ++l) {
      for (const Label other : index.neighbors(label, l)) h = Rng::mix(h, other + 1);
      h = Rng::mix(h, 0xffffu);
    }
  }
  return h;
}

/// A digest of hits: their labels and the bits of their distances.
std::uint64_t hits_digest(const std::vector<std::vector<Hit>>& all) {
  std::uint64_t h = 0;
  for (const auto& hits : all) {
    for (const Hit& hit : hits) {
      std::uint64_t bits = 0;
      std::memcpy(&bits, &hit.dist, sizeof bits);
      h = Rng::mix(h ^ hit.label, bits);
    }
    h = Rng::mix(h, 0xffffu);
  }
  return h;
}

}  // namespace

// The shape of space_basis_at_1e5_entries at a size set by CONFORMA_PROFILE_N (20000 by
// default), with digests of the graph and of the hits, so that two builds can be compared.
BENCH(space_basis_profile) {
  const char* env = std::getenv("CONFORMA_PROFILE_N");
  const std::size_t n = env != nullptr ? static_cast<std::size_t>(std::strtoull(env, nullptr, 10)) : 20000;
  const std::size_t dim = 32;
  std::vector<Vec> centres;
  const std::vector<Vec> data = bench::make_dataset(n, dim, 32, 0.35, 42, &centres);
  const std::vector<Vec> queries = bench::make_dataset(1000, dim, 32, 0.35, 43);
  Space space = make_space(dim);
  for (std::size_t a = 0; a < 4; ++a) space.field.add_anchor(Anchor{centres[a], 1.5, 0.4});
  HnswParams params;
  std::vector<Label> labels(n);
  for (std::size_t i = 0; i < n; ++i) labels[i] = static_cast<Label>(i);
  EcHnsw serial(space, params);
  auto t = std::chrono::steady_clock::now();
  for (std::size_t i = 0; i < n; ++i) serial.insert(labels[i], data[i]);
  std::printf("    n %zu: one insert after another %.3f s, graph %016llx\n", n, seconds_since(t),
              static_cast<unsigned long long>(graph_digest(serial, n)));
  std::vector<std::vector<Hit>> truth(queries.size());
  for (std::size_t i = 0; i < queries.size(); ++i) truth[i] = serial.brute_force(queries[i], 10);
  std::vector<std::vector<Hit>> found(queries.size());
  t = std::chrono::steady_clock::now();
  for (std::size_t i = 0; i < queries.size(); ++i) found[i] = serial.search(queries[i], 10);
  const double latency = seconds_since(t) / static_cast<double>(queries.size()) * 1e6;
  double r = 0.0;
  for (std::size_t i = 0; i < queries.size(); ++i) r += recall(found[i], truth[i]);
  std::printf("    recall@10 %.4f, %.1f us a query, hits %016llx, truth %016llx\n", r / static_cast<double>(queries.size()), latency,
              static_cast<unsigned long long>(hits_digest(found)), static_cast<unsigned long long>(hits_digest(truth)));
  for (const unsigned threads : {1u, 4u}) {
    EcHnsw batch(space, params);
    t = std::chrono::steady_clock::now();
    batch.insert_batch(labels, data, threads);
    const double s = seconds_since(t);
    t = std::chrono::steady_clock::now();
    const auto hits = batch.search_batch(queries, 10, 0, threads);
    std::printf("    insert_batch on %u: %.3f s, graph %016llx; search_batch %.3f s, hits %016llx\n", threads, s,
                static_cast<unsigned long long>(graph_digest(batch, n)), seconds_since(t),
                static_cast<unsigned long long>(hits_digest(hits)));
  }
}
