// Router channels by grade (HnswParams::channels): each grade a graph of its own, and the
// links across the channels that say where points, pairs, circles and spheres meet.
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include "conforma/actor.hpp"
#include "conforma/engine.hpp"
#include "conforma/geometry.hpp"
#include "conforma/space_file.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

constexpr double kPi = 3.14159265358979323846;

Space space_of(Model model, std::size_t dim = 3) {
  Space s;
  s.manifold.dim = dim;
  s.manifold.model = model;
  s.manifold.kappa = 1.0;
  return s;
}

HnswParams channel_params() {
  HnswParams p;
  p.channels = true;
  p.M = 4;
  p.M_max0 = 8;
  p.ef_construction = 32;
  p.ef_search = 32;
  return p;
}

/// A point of the unit 2-sphere at polar angle `theta` from the north pole, azimuth `phi`.
Vec polar(double theta, double phi) {
  return Vec{std::sin(theta) * std::cos(phi), std::sin(theta) * std::sin(phi), std::cos(theta)};
}

Vec negated(Vec v) {
  for (double& x : v) x = -x;
  return v;
}

const Vec kNorth{0.0, 0.0, 1.0};
const Vec kSouth{0.0, 0.0, -1.0};

std::vector<Label> labels_of(const std::vector<Hit>& hits) {
  std::vector<Label> out;
  for (const Hit& h : hits) out.push_back(h.label);
  return out;
}

bool sound(const EcHnsw& index) {
  std::string why;
  const bool ok = index.check_invariants(&why);
  if (!ok) std::fprintf(stderr, "invariant: %s\n", why.c_str());
  return ok;
}

using Labels = std::vector<Label>;

std::string temp_path(const std::string& name) {
  return (std::filesystem::temp_directory_path() / ("conforma_channels_" + std::to_string(::getpid()) + "_" + name)).string();
}

void save_to(EcHnsw& index, const std::string& path, bool fresh) {
  spacefile::Writer w;
  CHECK(w.open(path, fresh));
  CHECK(index.save_records(w, fresh));
  CHECK(w.close(false));
}

std::unique_ptr<EcHnsw> load_from(const std::string& path, const Space& space, const HnswParams& params) {
  auto index = std::make_unique<EcHnsw>(space, params);
  spacefile::Reader r;
  std::string why;
  CHECK(r.open(path, why));
  std::uint8_t type = 0;
  std::vector<std::uint8_t> payload;
  while (r.next(type, payload) == spacefile::Reader::Next::Record) {
    spacefile::In in(payload.data(), payload.size());
    index->load_record(type, in);
  }
  index->finish_load();
  return index;
}

/// What loading `records` (type, payload) and then finishing the load says, "" when it loads.
std::string load_error(const std::vector<std::pair<std::uint8_t, spacefile::Out>>& records, const HnswParams& params) {
  EcHnsw index(space_of(Model::Spherical), params);
  try {
    for (const auto& [type, out] : records) {
      spacefile::In in(out.bytes().data(), out.size());
      index.load_record(type, in);
    }
    index.finish_load();
  } catch (const std::runtime_error& e) {
    return e.what();
  }
  return "";
}

/// A node record: level 0, no tags, the point given, `links` on layer 0.
spacefile::Out node_record(std::uint32_t id, Label label, const Vec& point, double radius = 0.0, const std::vector<std::uint32_t>& links = {},
                           bool removed = false) {
  spacefile::Out o;
  o.u32(id);
  o.u64(label);
  o.i32(0);
  o.u8(removed ? 1 : 0);
  o.f64(radius);
  o.u32(0);
  o.u32(static_cast<std::uint32_t>(point.size()));
  for (const double x : point) o.f64(x);
  o.u32(1);
  o.u32(static_cast<std::uint32_t>(links.size()));
  for (const std::uint32_t l : links) o.u32(l);
  return o;
}

struct MeetOut {
  std::uint32_t id;
  std::uint8_t how;
};

/// A grade record without a shape.
spacefile::Out grade_record(std::uint32_t id, std::uint8_t grade, const std::vector<MeetOut>& meets = {}) {
  spacefile::Out o;
  o.u32(id);
  o.u8(grade);
  o.u8(0);
  o.u32(static_cast<std::uint32_t>(meets.size()));
  for (const MeetOut& m : meets) {
    o.u32(m.id);
    o.u8(m.how);
  }
  return o;
}

spacefile::Out state_record(std::uint32_t nodes, std::uint64_t live, std::uint64_t removed = 0) {
  spacefile::Out o;
  o.u32(nodes);
  o.u32(std::numeric_limits<std::uint32_t>::max());
  o.i32(0);
  o.u64(live);
  o.u64(removed);
  for (std::uint64_t word : {1ull, 2ull, 3ull, 4ull}) o.u64(word);
  o.u32(0);
  return o;
}

/// The entry point and top level of each of the five channels.
spacefile::Out channels_record(const std::vector<std::pair<std::uint32_t, std::int32_t>>& channels) {
  spacefile::Out o;
  for (const auto& [entry, top] : channels) {
    o.u32(entry);
    o.i32(top);
  }
  return o;
}

constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

}  // namespace

TEST(channels, meets_have_names_and_keys_give_levels) {
  for (const Meet how : {Meet::Inside, Meet::Holds, Meet::On, Meet::Through, Meet::End, Meet::Joins, Meet::Overlaps}) {
    Meet back = Meet::Joins;
    CHECK(meet_from_name(meet_name(how), back));
    CHECK(back == how);
  }
  Meet none = Meet::Inside;
  CHECK(!meet_from_name("beside", none));
  CHECK(none == Meet::Inside);
  // The same key, the same level; over many keys, about one in M above level 0.
  std::size_t above = 0;
  for (std::uint64_t key = 0; key < 4000; ++key) {
    const int level = key_level(key, 4, 1.0, 1.0, 24);
    CHECK_EQ(level, key_level(key, 4, 1.0, 1.0, 24));
    CHECK(level >= 0 && level <= 24);
    above += level > 0 ? 1 : 0;
  }
  CHECK(above > 800 && above < 1200);
  CHECK_EQ(key_level(7, 4, 1.0, 1.0, 0), 0);
  CHECK_EQ(key_level(0, 1, 1.0, 1.0, 3), 3);  // M below 2 counts as 2: every level is likely, the cap holds
}

TEST(channels, an_index_without_channels_refuses_what_needs_them) {
  EcHnsw index(space_of(Model::Spherical), HnswParams{});
  index.insert(1, kNorth);
  CHECK(index.grade_of(1) == Grade::None);
  CHECK_THROWS(index.insert_point(2, kNorth, 1));
  CHECK_THROWS(index.insert_sphere(2, kNorth, 0.5, 1));
  CHECK_THROWS(index.insert_pair(2, 1, 1, 1));
  CHECK_THROWS(index.insert_circle(2, 1, 1, 1, 1));
  CHECK_THROWS(index.meets(1, Meet::Inside));
  CHECK_THROWS(index.over(1));
  CHECK_THROWS(index.under(1));
  CHECK_THROWS(index.search_grade(kNorth, Grade::Point, 1));
  CHECK_THROWS(index.search_across(kNorth, Grade::Point, Grade::Sphere, 1));
  CHECK_THROWS(index.level_up(1));
  CHECK_THROWS(index.level_down(1));
  CHECK_THROWS(index.insert_batch({2}, {kNorth}, std::vector<std::uint64_t>{5}));
  std::string message;
  try {
    index.insert_point(2, kNorth, 1);
  } catch (const std::invalid_argument& e) {
    message = e.what();
  }
  CHECK_MSG(message == "insert_point needs an index with channels (channels: grade)", message);
}

TEST(channels, spheres_nest_and_the_walks_go_up_and_down) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(100, kNorth, 1.0, 1);
  index.insert_sphere(101, kNorth, 0.3, 2);
  index.insert_point(1, polar(0.1, 0.0), 11);
  index.insert_point(2, polar(0.6, 0.0), 12);
  index.insert_point(3, polar(2.0, 0.0), 13);
  CHECK(sound(index));
  CHECK(index.grade_of(100) == Grade::Sphere);
  CHECK(index.grade_of(1) == Grade::Point);
  CHECK(index.grade_of(999) == Grade::None);
  CHECK(index.meets(1, Meet::Inside) == Labels{101});
  CHECK(index.meets(2, Meet::Inside) == Labels{100});
  CHECK(index.meets(3, Meet::Inside).empty());
  CHECK(index.meets(101, Meet::Inside) == Labels{100});
  CHECK(index.meets(100, Meet::Holds) == (Labels{2, 101}));
  CHECK(index.meets(101, Meet::Holds) == Labels{1});
  CHECK_THROWS(index.meets(999, Meet::Inside));
  const std::vector<Hit> up = index.over(1);
  CHECK(labels_of(up) == (Labels{101, 100}));
  CHECK_NEAR(up[0].dist, 0.3, 1e-12);
  CHECK_NEAR(up[1].dist, 1.0, 1e-12);
  CHECK(index.over(3).empty());
  const std::vector<Hit> down = index.under(100);
  CHECK(labels_of(down) == (Labels{101, 1, 2}));
  CHECK_NEAR(down[1].dist, 0.1, 1e-9);
  CHECK(index.under(1).empty());  // a point holds nothing
  CHECK_THROWS(index.under(999));

  // A sphere between two: what sat directly in the outer one and is inside it moves under it.
  index.insert_sphere(102, kNorth, 0.65, 3);
  CHECK(sound(index));
  CHECK(index.meets(101, Meet::Inside) == Labels{102});
  CHECK(index.meets(2, Meet::Inside) == Labels{102});
  CHECK(index.meets(102, Meet::Inside) == Labels{100});
  CHECK(index.meets(100, Meet::Holds) == Labels{102});
  CHECK(labels_of(index.over(1)) == (Labels{101, 102, 100}));

  // A sphere over everything: the spheres and points no sphere held go under it.
  index.insert_sphere(99, kNorth, 2.5, 4);
  CHECK(sound(index));
  CHECK(index.meets(3, Meet::Inside) == Labels{99});
  CHECK(index.meets(100, Meet::Inside) == Labels{99});
  CHECK(index.meets(99, Meet::Holds) == (Labels{3, 100}));
  CHECK(labels_of(index.under(99)) == (Labels{100, 101, 102, 1, 2, 3}));

  // Removing a sphere gives what it held to the spheres that held it.
  CHECK(index.remove(102));
  CHECK(sound(index));
  CHECK(index.meets(101, Meet::Inside) == Labels{100});
  CHECK(index.meets(2, Meet::Inside) == Labels{100});
  // Removing the outermost puts what it held back at the top.
  CHECK(index.remove(99));
  CHECK(sound(index));
  CHECK(index.meets(3, Meet::Inside).empty());
  CHECK(index.meets(100, Meet::Inside).empty());
  // ... where a new sphere finds them again.
  index.insert_sphere(98, polar(2.0, 0.0), 0.1, 5);
  CHECK(index.meets(3, Meet::Inside) == Labels{98});
  CHECK(sound(index));
}

TEST(channels, an_entry_in_overlapping_spheres_is_inside_each) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(10, polar(0.5, 0.0), 0.6, 1);
  index.insert_sphere(11, polar(0.5, kPi), 0.6, 2);
  index.insert_point(1, kNorth, 3);
  CHECK(index.meets(1, Meet::Inside) == (Labels{10, 11}));
  // A sphere inside neither, holding the point: the point is in it too (found through the
  // spheres it overlaps, down from the top).
  index.insert_sphere(12, kNorth, 0.2, 4);
  CHECK(sound(index));
  CHECK(index.meets(1, Meet::Inside) == (Labels{10, 11, 12}));
  // A sphere inside all three: it is now the point's one smallest sphere.
  index.insert_sphere(13, kNorth, 0.05, 5);
  CHECK(sound(index));
  CHECK(index.meets(13, Meet::Inside) == (Labels{10, 11, 12}));
  CHECK(index.meets(1, Meet::Inside) == Labels{13});
  CHECK(labels_of(index.over(1)) == (Labels{13, 12, 10, 11}));
  // Removing it gives the point back to all three.
  CHECK(index.remove(13));
  CHECK(index.meets(1, Meet::Inside) == (Labels{10, 11, 12}));
  // Removing one of three: the point stays in the other two, and no sphere holds 10.
  CHECK(index.remove(10));
  CHECK(index.meets(1, Meet::Inside) == (Labels{11, 12}));
  CHECK(sound(index));
}

/// Each entry's smallest holders as a scan of every pair finds them: the spheres that hold it
/// (inside or on) with no other sphere between, by the labels the test gave them.
Labels smallest_holders(const std::vector<std::pair<Label, std::pair<Vec, double>>>& entries, Label x) {
  const auto at = [&](Label l) {
    for (const auto& e : entries) if (e.first == l) return e.second;
    return std::pair<Vec, double>{};
  };
  const auto holds = [](const std::pair<Vec, double>& s, const std::pair<Vec, double>& y) {
    double ip = 0.0;
    for (std::size_t i = 0; i < s.first.size(); ++i) ip += s.first[i] * y.first[i];
    const double d = std::acos(std::max(-1.0, std::min(1.0, ip)));
    return s.second > 0.0 && d + y.second <= s.second + 1e-9;
  };
  const auto ex = at(x);
  Labels out;
  for (const auto& [s, sv] : entries) {
    if (s == x || !holds(sv, ex)) continue;
    bool between = false;
    for (const auto& [t, tv] : entries) {
      if (t != s && t != x && holds(sv, tv) && holds(tv, ex)) between = true;
    }
    if (!between) out.push_back(s);
  }
  std::sort(out.begin(), out.end());
  return out;
}

/// The spheres a sphere crosses as a scan of every pair finds them: more than a point in common
/// and neither holding the other.
Labels crossing(const std::vector<std::pair<Label, std::pair<Vec, double>>>& entries, Label x) {
  Labels out;
  const std::pair<Vec, double>* ex = nullptr;
  for (const auto& e : entries) if (e.first == x) ex = &e.second;
  if (ex == nullptr || ex->second <= 0.0) return out;
  for (const auto& [t, tv] : entries) {
    if (t == x || tv.second <= 0.0) continue;
    double ip = 0.0;
    for (std::size_t i = 0; i < tv.first.size(); ++i) ip += tv.first[i] * ex->first[i];
    const double d = std::acos(std::max(-1.0, std::min(1.0, ip)));
    const double eps = 1e-9 * kPi;
    const bool one_holds = d + tv.second <= ex->second + eps || d + ex->second <= tv.second + eps;
    if (d < ex->second + tv.second - eps && !one_holds) out.push_back(t);
  }
  std::sort(out.begin(), out.end());
  return out;
}

TEST(channels, the_links_inside_are_those_a_scan_of_every_pair_finds) {
  // Spheres nested several deep, and spheres and points scattered over them, put in an order
  // that is not the outermost first, then some taken out: after each step every entry is
  // linked inside exactly its smallest holders, and every sphere to exactly the spheres it
  // crosses.
  EcHnsw index(space_of(Model::Spherical, 4), channel_params());
  std::uint64_t state = 0x9e3779b97f4a7c15ULL;
  const auto next = [&]() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return static_cast<double>(state >> 11) / 9007199254740992.0;
  };
  const auto unit = [&]() {
    Vec v(4);
    double n = 0.0;
    for (double& x : v) {
      x = next() * 2.0 - 1.0;
      n += x * x;
    }
    for (double& x : v) x /= std::sqrt(n);
    return v;
  };
  // A point at angle `a` from `c`, in a direction drawn at random.
  const auto away = [&](const Vec& c, double a) {
    Vec t = unit();
    double ip = 0.0;
    for (std::size_t i = 0; i < 4; ++i) ip += t[i] * c[i];
    double n = 0.0;
    for (std::size_t i = 0; i < 4; ++i) {
      t[i] -= ip * c[i];
      n += t[i] * t[i];
    }
    Vec out(4);
    for (std::size_t i = 0; i < 4; ++i) out[i] = c[i] * std::cos(a) + t[i] / std::sqrt(n) * std::sin(a);
    return out;
  };
  std::vector<std::pair<Label, std::pair<Vec, double>>> entries;
  Label next_label = 1;
  // three trees of spheres, each child inside its parent, and spheres and points anywhere
  for (int tree = 0; tree < 3; ++tree) {
    std::vector<std::pair<Vec, double>> level{{unit(), 0.9}};
    entries.push_back({next_label++, level[0]});
    for (int depth = 0; depth < 3; ++depth) {
      std::vector<std::pair<Vec, double>> below;
      for (const auto& [c, r] : level) {
        for (int k = 0; k < 3; ++k) {
          const double child = r * (0.2 + 0.2 * next());
          below.push_back({away(c, (r - child) * next() * 0.95), child});
          entries.push_back({next_label++, below.back()});
        }
      }
      level = below;
    }
  }
  for (int i = 0; i < 25; ++i) entries.push_back({next_label++, {unit(), 0.05 + 0.6 * next()}});
  for (int i = 0; i < 80; ++i) entries.push_back({next_label++, {unit(), 0.0}});
  // put in a shuffled order
  std::vector<std::size_t> order(entries.size());
  for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
  for (std::size_t i = order.size(); i > 1; --i) std::swap(order[i - 1], order[static_cast<std::size_t>(next() * static_cast<double>(i))]);
  std::vector<std::pair<Label, std::pair<Vec, double>>> in;
  const auto agree = [&]() {
    for (const auto& [x, xv] : in) {
      Labels got = index.meets(x, Meet::Inside);
      for (const Label l : index.meets(x, Meet::On)) got.push_back(l);
      std::sort(got.begin(), got.end());
      if (got != smallest_holders(in, x)) return false;
      Labels crossed = index.meets(x, Meet::Overlaps);
      std::sort(crossed.begin(), crossed.end());
      if (crossed != crossing(in, x)) return false;
    }
    return true;
  };
  for (std::size_t n = 0; n < order.size(); ++n) {
    const auto& e = entries[order[n]];
    if (e.second.second > 0.0) {
      index.insert_sphere(e.first, e.second.first, e.second.second, n + 1);
    } else {
      index.insert_point(e.first, e.second.first, n + 1);
    }
    in.push_back(e);
    if (n % 16 == 15) CHECK(agree());
  }
  CHECK(sound(index));
  CHECK(agree());
  // every third entry taken out
  for (std::size_t n = 0; n < order.size(); n += 3) {
    const Label l = entries[order[n]].first;
    CHECK(index.remove(l));
    in.erase(std::find_if(in.begin(), in.end(), [&](const auto& e) { return e.first == l; }));
  }
  CHECK(sound(index));
  CHECK(agree());
}

TEST(channels, spheres_that_cross_are_linked_both_ways) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(10, polar(0.5, 0.0), 0.6, 1);   // a
  index.insert_sphere(11, polar(0.5, kPi), 0.6, 2);   // b: crosses a over the pole
  CHECK(index.meets(10, Meet::Overlaps) == Labels{11});
  CHECK(index.meets(11, Meet::Overlaps) == Labels{10});
  // Inside a and crossing b: found through b, which crosses a, the sphere that holds it.
  index.insert_sphere(12, polar(0.25, 0.0), 0.3, 3);
  CHECK(index.meets(12, Meet::Inside) == Labels{10});
  CHECK(index.meets(12, Meet::Overlaps) == Labels{11});
  // In the lens of a and b, and inside 12: its smallest holders are 12 and b; it crosses none.
  index.insert_sphere(13, kNorth, 0.04, 4);
  CHECK(index.meets(13, Meet::Inside) == (Labels{11, 12}));
  CHECK(index.meets(13, Meet::Overlaps).empty());
  // Touching a from outside: one point in common is no crossing.
  index.insert_sphere(14, polar(1.6, 0.0), 0.5, 5);
  CHECK(index.meets(14, Meet::Overlaps).empty());
  index.insert_sphere(15, polar(1.6, 0.0), 0.6, 6);   // larger, about the same centre: it crosses a and holds 14
  CHECK(index.meets(15, Meet::Overlaps) == Labels{10});
  CHECK(index.meets(14, Meet::Inside) == Labels{15});
  CHECK(sound(index));
  // Taken out, made smaller, moved: the links follow.
  CHECK(index.remove(11));
  CHECK(index.meets(10, Meet::Overlaps) == Labels{15});
  CHECK(index.meets(12, Meet::Overlaps).empty());
  CHECK(index.set_radius(15, 0.5));
  CHECK(index.meets(10, Meet::Overlaps).empty());
  CHECK(index.update_vec(12, polar(0.5, kPi / 2.0)));  // now partly out of a, apart from the rest
  CHECK(index.meets(12, Meet::Overlaps) == Labels{10});
  CHECK(sound(index));
  // Kept through a save and a load.
  const std::string path = temp_path("overlaps");
  save_to(index, path, true);
  auto loaded = load_from(path, space_of(Model::Spherical), channel_params());
  CHECK(loaded->meets(12, Meet::Overlaps) == Labels{10});
  CHECK(loaded->meets(10, Meet::Overlaps) == Labels{12});
  CHECK(sound(*loaded));
  std::remove(path.c_str());
}

double apart(const Vec& u, const Vec& v) {
  double d = 0.0;
  for (std::size_t i = 0; i < u.size(); ++i) d += u[i] * v[i];
  return std::acos(std::clamp(d, -1.0, 1.0));
}

TEST(channels, a_fitted_sphere_goes_in_the_lens_of_the_spheres_it_lies_in) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(10, polar(0.5, 0.0), 0.6, 1);   // a
  index.insert_sphere(11, polar(0.5, kPi), 0.6, 2);   // b: crosses a over the pole, 0.1 deep there
  index.insert_sphere(12, polar(2.0, 0.0), 0.3, 3);   // c: apart from both
  // Proposed in a alone: it goes to the lens of a and b instead, about the pole, half as wide as the lens is deep.
  CHECK(index.fit_sphere(20, polar(0.3, 0.0), 0.2, {10, 11}, 4) == (Labels{10, 11}));
  CHECK(index.meets(20, Meet::Inside) == (Labels{10, 11}));
  Vec at;
  CHECK(index.point_of(20, at));
  CHECK(apart(at, kNorth) < 1e-6);
  CHECK(std::abs(index.radius_of(20) - 0.05) < 1e-9);
  // Proposed where it fits and lies in each sphere asked for: kept as proposed.
  CHECK(index.fit_sphere(21, polar(0.3, 0.3), 0.1, {10}, 5) == Labels{10});
  CHECK(index.point_of(21, at));
  CHECK(apart(at, polar(0.3, 0.3)) < 1e-6);
  CHECK(index.radius_of(21) == 0.1);
  // a and c have no lens: it lies in a, where it was proposed, and not in c.
  CHECK(index.fit_sphere(22, polar(0.4, -0.5), 0.1, {10, 12}, 6) == Labels{10});
  CHECK(index.point_of(22, at));
  CHECK(apart(at, polar(0.4, -0.5)) < 1e-6);
  // Proposed in b, which it may not lie in: moved into a, about its centre (nothing is there).
  CHECK(index.fit_sphere(23, polar(0.5, kPi), 0.1, {10}, 7) == Labels{10});
  CHECK(index.meets(23, Meet::Inside) == Labels{10});
  CHECK(index.point_of(23, at));
  CHECK(apart(at, polar(0.5, 0.0)) < 1e-6);
  // About the pole it would hold 20, and as wide as 20 it would lie in it: off the pole it crosses 20 and holds nothing.
  CHECK(index.fit_sphere(24, kNorth, 0.08, {10, 11}, 8) == (Labels{10, 11}));
  CHECK(index.meets(24, Meet::Inside) == (Labels{10, 11}));
  CHECK(index.meets(24, Meet::Holds).empty());
  CHECK(index.meets(24, Meet::Overlaps) == Labels{20});
  // The lens of all three is empty: c, which meets neither of the others, is left out, and it lies in a and in b.
  CHECK(index.fit_sphere(25, polar(0.45, 0.0), 0.2, {10, 12, 11}, 9) == (Labels{10, 11}));
  CHECK(index.meets(25, Meet::Inside).size() >= 2);
  CHECK(sound(index));
}

TEST(channels, the_spheres_a_fitted_sphere_lies_in_do_not_depend_on_their_order) {
  const auto space_abc = [] {
    auto index = std::make_unique<EcHnsw>(space_of(Model::Spherical), channel_params());
    index->insert_sphere(10, polar(0.5, 0.0), 0.6, 1);   // a
    index->insert_sphere(11, polar(0.5, kPi), 0.6, 2);   // b: crosses a over the pole
    index->insert_sphere(12, polar(2.0, 0.0), 0.3, 3);   // c: apart from both
    return index;
  };
  Vec at;
  for (const Labels& within : {Labels{10, 11, 12}, Labels{12, 11, 10}, Labels{11, 12, 10}}) {
    // In any order, the lens of a and b; c is left out.
    auto index = space_abc();
    Labels lies = index->fit_sphere(20, polar(0.45, 0.0), 0.2, within, 4);
    std::sort(lies.begin(), lies.end());
    CHECK(lies == (Labels{10, 11}));
    CHECK(index->point_of(20, at));
    CHECK(apart(at, kNorth) < 1e-6);
    CHECK(sound(*index));
  }
  for (const Labels& within : {Labels{10, 12}, Labels{12, 10}}) {
    // a and c have no lens. Proposed in a, where it fits, it stays there whichever is named first.
    auto index = space_abc();
    CHECK(index->fit_sphere(21, polar(0.4, -0.5), 0.1, within, 5) == Labels{10});
    CHECK(index->point_of(21, at));
    CHECK(apart(at, polar(0.4, -0.5)) < 1e-6);
    // Proposed in neither: it goes in a, the wider, whichever is named first.
    CHECK(index->fit_sphere(22, polar(1.5, 0.0), 0.05, within, 6) == Labels{10});
    CHECK(index->meets(22, Meet::Inside) == Labels{10});
    CHECK(sound(*index));
  }
}

TEST(channels, a_fitted_sphere_finds_the_lens_of_more_spheres) {
  for (const Model model : {Model::Spherical, Model::Elliptic}) {
    EcHnsw index(space_of(model), channel_params());
    // Three spheres 0.4 from the pole, 0.5 wide: their lens is about the pole, 0.1 deep.
    index.insert_sphere(1, polar(0.4, 0.0), 0.5, 1);
    index.insert_sphere(2, polar(0.4, 2.0 * kPi / 3.0), 0.5, 2);
    index.insert_sphere(3, polar(0.4, 4.0 * kPi / 3.0), 0.5, 3);
    CHECK(index.fit_sphere(4, polar(0.3, 0.0), 0.3, {1, 2, 3}, 4) == (Labels{1, 2, 3}));
    CHECK(index.meets(4, Meet::Inside) == (Labels{1, 2, 3}));
    Vec at;
    CHECK(index.point_of(4, at));
    CHECK(apart(at, kNorth) < 0.02);
    CHECK(index.radius_of(4) > 0.04);
    CHECK(index.radius_of(4) <= 0.05 + 1e-9);
    CHECK(sound(index));
  }
}

TEST(channels, a_fitted_sphere_crosses_no_sphere_past_its_centre) {
  // k, small, in a. Each proposal below crosses k: deeply (one holds the other's centre) it is moved; shallowly it is kept.
  const auto space_with_k = [] {
    auto index = std::make_unique<EcHnsw>(space_of(Model::Spherical), channel_params());
    index->insert_sphere(10, kNorth, 1.0, 1);           // a
    index->insert_sphere(11, polar(0.3, 0.0), 0.1, 2);  // k
    return index;
  };
  Vec at;
  {
    // 0.12 wide, 0.05 from k's centre: it would hold k's centre.
    auto index = space_with_k();
    CHECK(index->fit_sphere(12, polar(0.35, 0.0), 0.12, {10}, 3) == Labels{10});
    CHECK(index->point_of(12, at));
    CHECK(apart(at, polar(0.3, 0.0)) >= index->radius_of(12) - 1e-9);
    CHECK(sound(*index));
  }
  {
    // 0.05 wide, 0.08 from k's centre: k would hold its centre.
    auto index = space_with_k();
    CHECK(index->fit_sphere(12, polar(0.38, 0.0), 0.05, {10}, 3) == Labels{10});
    CHECK(index->point_of(12, at));
    CHECK(apart(at, polar(0.3, 0.0)) >= 0.1 - 1e-9);
    CHECK(sound(*index));
  }
  {
    // 0.05 wide, 0.12 from k's centre: neither holds the other's centre, so it stays where proposed and crosses k.
    auto index = space_with_k();
    CHECK(index->fit_sphere(12, polar(0.18, 0.0), 0.05, {10}, 3) == Labels{10});
    CHECK(index->point_of(12, at));
    CHECK(apart(at, polar(0.18, 0.0)) < 1e-6);
    CHECK(index->meets(12, Meet::Overlaps) == Labels{11});
    CHECK(sound(*index));
  }
}

TEST(channels, a_sphere_that_fits_nowhere_is_not_put_in) {
  // On a circle (dimension 2): a, and two arcs that cross it and between them cover it. Any arc in a lies in one of them.
  EcHnsw index(space_of(Model::Spherical, 2), channel_params());
  const auto at = [](double angle) { return Vec{std::cos(angle), std::sin(angle)}; };
  index.insert_sphere(1, at(0.0), 0.5, 1);
  index.insert_sphere(2, at(-0.2), 0.6, 2);
  index.insert_sphere(3, at(0.2), 0.6, 3);
  CHECK(index.fit_sphere(4, at(0.0), 0.25, {1}, 4).empty());
  CHECK(index.grade_of(4) == Grade::None);
  // Allowed to lie in the two as well, it fits.
  CHECK(index.fit_sphere(4, at(0.0), 0.25, {1, 2, 3}, 4) == (Labels{1, 2, 3}));
  CHECK(sound(index));
}

TEST(channels, a_fitted_point_lies_where_its_spheres_overlap) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(10, polar(0.5, 0.0), 0.6, 1);    // a
  index.insert_sphere(11, polar(0.5, kPi), 0.6, 2);    // b: crosses a over the pole
  index.insert_sphere(12, polar(2.0, 0.0), 0.3, 3);    // c: apart from both
  index.insert_sphere(13, polar(0.75, 0.0), 0.1, 4);   // d: in a, off its centre
  Vec at;
  // Proposed in a alone, to lie in a and b: a point, in their lens, at the pole.
  CHECK(index.fit_sphere(20, polar(0.3, 0.0), 0.0, {10, 11}, 5) == (Labels{10, 11}));
  CHECK(index.grade_of(20) == Grade::Point);
  CHECK(index.meets(20, Meet::Inside) == (Labels{10, 11}));
  CHECK(index.point_of(20, at));
  CHECK(apart(at, kNorth) < 1e-6);
  // Proposed where it lies in each sphere asked for: kept as proposed.
  CHECK(index.fit_sphere(21, polar(0.3, 0.3), 0.0, {10}, 6) == Labels{10});
  CHECK(index.point_of(21, at));
  CHECK(apart(at, polar(0.3, 0.3)) < 1e-6);
  // Proposed in d, which it may not lie in: moved to the centre of a, where nothing is.
  CHECK(index.fit_sphere(22, polar(0.75, 0.0), 0.0, {10}, 7) == Labels{10});
  CHECK(index.meets(22, Meet::Inside) == Labels{10});
  CHECK(index.point_of(22, at));
  CHECK(apart(at, polar(0.5, 0.0)) < 1e-6);
  // Proposed on 21, and the centre of a holds 22: it goes elsewhere in a, on no entry and in no sphere but a.
  CHECK(index.fit_sphere(23, polar(0.3, 0.3), 0.0, {10}, 8) == Labels{10});
  CHECK(index.meets(23, Meet::Inside) == Labels{10});
  CHECK(index.point_of(23, at));
  CHECK(apart(at, polar(0.3, 0.3)) > 1e-6);
  CHECK(apart(at, polar(0.5, 0.0)) > 1e-6);
  // a and c have no lens: it lies in a, where it was proposed, and not in c.
  CHECK(index.fit_sphere(24, polar(0.4, -0.5), 0.0, {10, 12}, 9) == Labels{10});
  CHECK(index.point_of(24, at));
  CHECK(apart(at, polar(0.4, -0.5)) < 1e-6);
  CHECK(index.under(10).size() >= 5);
  CHECK(sound(index));
}

TEST(channels, fitting_a_sphere_checks_what_it_is_given) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(10, kNorth, 0.5, 1);
  index.insert_point(1, kSouth, 2);
  CHECK_THROWS(index.fit_sphere(20, kNorth, 0.1, {}, 3));                    // within nothing
  CHECK_THROWS(index.fit_sphere(20, kNorth, 0.1, {1}, 3));                   // within a point
  CHECK_THROWS(index.fit_sphere(20, kNorth, 0.1, {99}, 3));                  // within nothing known
  CHECK_THROWS(index.fit_sphere(20, kNorth, -0.1, {10}, 3));                 // a radius below 0
  CHECK_THROWS(index.fit_sphere(10, kNorth, 0.1, {10}, 3));                  // a label it holds
  CHECK_THROWS(index.fit_sphere(20, Vec{1.0, 0.0}, 0.1, {10}, 3));           // the wrong dimension
  EcHnsw plain(space_of(Model::Spherical), HnswParams{});
  CHECK_THROWS(plain.fit_sphere(20, kNorth, 0.1, {10}, 3));                  // no channels
  // Asked to lie in the same sphere twice, it lies in it once.
  CHECK(index.fit_sphere(20, kNorth, 0.1, {10, 10}, 3) == Labels{10});
  CHECK(sound(index));
}

TEST(channels, many_fitted_points_lie_where_each_is_fitted_alone_on_any_number_of_threads) {
  // Eight spheres that cross each other in the upper half, and 600 points proposed all over: in one, in two or in three of
  // them, some on one spot, some in none.
  const auto spheres = [](EcHnsw& index) {
    for (int i = 0; i < 8; ++i) index.insert_sphere(static_cast<Label>(i + 1), polar(0.5, i * kPi / 4.0), 0.45, static_cast<std::uint64_t>(i));
    index.insert_sphere(9, kSouth, 0.2, 9);
  };
  constexpr std::size_t kPoints = 600;
  Labels labels;
  std::vector<Vec> centres;
  std::vector<Labels> withins;
  std::vector<std::uint64_t> keys;
  std::vector<std::vector<std::string>> tags;
  for (std::size_t i = 0; i < kPoints; ++i) {
    labels.push_back(100 + i);
    // Every seventh where the one before it is: one of the two has to go elsewhere.
    centres.push_back(i % 7 == 6 ? centres.back() : polar(0.1 + 0.0013 * static_cast<double>(i), 0.37 * static_cast<double>(i)));
    const Label one = 1 + i % 8;
    withins.push_back(i % 7 == 6 ? withins.back() : i % 3 == 0 ? Labels{one} : i % 3 == 1 ? Labels{one, 1 + (i + 1) % 8} : Labels{one, 1 + (i + 1) % 8, 9});
    keys.push_back(i * 7919);
    tags.push_back(i % 2 == 0 ? std::vector<std::string>{"even", "all"} : std::vector<std::string>{"all"});
  }
  EcHnsw alone(space_of(Model::Spherical), channel_params());
  spheres(alone);
  std::vector<Labels> lies_alone;
  for (std::size_t i = 0; i < kPoints; ++i) lies_alone.push_back(alone.fit_sphere(labels[i], centres[i], 0.0, withins[i], keys[i], tags[i]));
  // On one thread, on threads of the batch's own, and on those of a program.
  SystemConfig config;
  config.threads = 3;
  ActorSystem system(config);
  for (const int run : {0, 1, 2}) {
    const unsigned threads = run == 0 ? 1U : 4U;
    EcHnsw index(space_of(Model::Spherical), channel_params());
    if (run == 2) index.set_loops(system.loops());
    spheres(index);
    const std::vector<Labels> lies = index.fit_points(labels, centres, withins, keys, tags, threads);
    CHECK_EQ(lies.size(), kPoints);
    CHECK(lies == lies_alone);
    std::size_t same_place = 0;
    for (std::size_t i = 0; i < kPoints; ++i) {
      CHECK(!lies[i].empty());
      CHECK(index.grade_of(labels[i]) == Grade::Point);
      CHECK(index.meets(labels[i], Meet::Inside) == alone.meets(labels[i], Meet::Inside));
      Vec a, b;
      CHECK(index.point_of(labels[i], a));
      CHECK(alone.point_of(labels[i], b));
      if (a == b) ++same_place;
    }
    CHECK_EQ(same_place, kPoints);
    CHECK_EQ(index.size(), alone.size());
    CHECK(index.tags_of(100) == (std::vector<std::string>{"even", "all"}));
    CHECK(sound(index));
  }
  // The same in an index that keeps to a limit of memory.
  HnswParams few = channel_params();
  few.memory = 1;  // a byte: every span not in use goes out
  EcHnsw small(space_of(Model::Spherical), few);
  spheres(small);
  CHECK(small.fit_points(labels, centres, withins, keys, {}, 4) == lies_alone);
  CHECK(small.tags_of(100).empty());
  CHECK(sound(small));
}

TEST(channels, a_fitted_point_that_fits_nowhere_is_not_put_in_and_what_is_given_is_checked) {
  // On a circle: a, covered by two arcs that cross it. A point in a lies in one of them, which it may not.
  EcHnsw index(space_of(Model::Spherical, 2), channel_params());
  const auto at = [](double angle) { return Vec{std::cos(angle), std::sin(angle)}; };
  index.insert_sphere(1, at(0.0), 0.5, 1);
  index.insert_sphere(2, at(-0.2), 0.6, 2);
  index.insert_sphere(3, at(0.2), 0.6, 3);
  CHECK(index.fit_points({10, 11}, {at(0.0), at(0.1)}, {{1}, {1, 2, 3}}, {1, 2}) == (std::vector<Labels>{{}, {1, 2, 3}}));
  CHECK(index.grade_of(10) == Grade::None);
  CHECK(index.grade_of(11) == Grade::Point);
  CHECK(index.fit_points({}, {}, {}, {}).empty());
  const std::size_t before = index.size();
  CHECK_THROWS(index.fit_points({20}, {}, {{1}}, {1}));                                      // a centre short
  CHECK_THROWS(index.fit_points({20}, {at(0.0)}, {}, {1}));                                  // a list short
  CHECK_THROWS(index.fit_points({20}, {at(0.0)}, {{1}}, {}));                                // a key short
  CHECK_THROWS(index.fit_points({20}, {at(0.0)}, {{1}}, {1}, {{"a"}, {"b"}}));               // a list of tags too many
  CHECK_THROWS(index.fit_points({20, 20}, {at(0.0), at(0.1)}, {{1, 2, 3}, {1, 2, 3}}, {1, 2}));  // a label twice
  CHECK_THROWS(index.fit_points({20, 11}, {at(0.0), at(0.1)}, {{1, 2, 3}, {1, 2, 3}}, {1, 2}));  // a label it holds
  CHECK_THROWS(index.fit_points({20, 21}, {at(0.0), at(0.1)}, {{1, 2, 3}, {11}}, {1, 2}));       // within a point
  CHECK_EQ(index.size(), before);                                                            // nothing was put in
  EcHnsw plain(space_of(Model::Spherical, 2), HnswParams{});
  CHECK_THROWS(plain.fit_points({1}, {at(0.0)}, {{1}}, {1}));                                // no channels
  CHECK(sound(index));
}

TEST(channels, a_removed_sphere_gives_nothing_to_a_holder_over_another_holder) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(20, kNorth, 1.5, 1);              // holds both below
  index.insert_sphere(21, polar(0.5, 0.0), 0.6, 2);
  index.insert_sphere(22, polar(0.5, kPi), 0.6, 3);
  index.insert_point(1, kNorth, 4);
  CHECK(index.meets(1, Meet::Inside) == (Labels{21, 22}));
  CHECK(index.remove(21));  // 20 holds 22, which still holds the point
  CHECK(index.meets(1, Meet::Inside) == Labels{22});
  CHECK(index.remove(22));  // now 20 is the point's smallest sphere
  CHECK(index.meets(1, Meet::Inside) == Labels{20});
  CHECK(sound(index));
}

TEST(channels, a_point_on_a_boundary_is_on_the_sphere) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(30, kNorth, 0.5, 1);
  index.insert_point(1, polar(0.5, 1.0), 2);
  index.insert_point(2, polar(0.2, 1.0), 3);
  CHECK(index.meets(1, Meet::On) == Labels{30});
  CHECK(index.meets(1, Meet::Inside).empty());
  CHECK(index.meets(30, Meet::Through) == Labels{1});
  CHECK(index.meets(30, Meet::Holds) == Labels{2});
  CHECK(labels_of(index.under(30)) == (Labels{2, 1}));
  CHECK(labels_of(index.over(1)) == Labels{30});
  // A sphere inside it collects the inner point; one outside it, holding it, the boundary point.
  index.insert_sphere(31, kNorth, 1.0, 4);
  CHECK(index.meets(1, Meet::On) == Labels{30});
  CHECK(index.meets(31, Meet::Holds) == Labels{30});
  CHECK(index.remove(30));
  CHECK(index.meets(1, Meet::Inside) == Labels{31});
  CHECK(sound(index));
}

TEST(channels, of_two_equal_spheres_the_older_holds_the_newer) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(40, kNorth, 0.4, 1);
  index.insert_point(1, kNorth, 2);
  index.insert_sphere(41, kNorth, 0.4, 3);
  CHECK(sound(index));
  CHECK(index.meets(41, Meet::Inside) == Labels{40});
  CHECK(index.meets(40, Meet::Inside).empty());
  CHECK(index.meets(1, Meet::Inside) == Labels{41});
  CHECK(labels_of(index.over(1)) == (Labels{40, 41}));
  // Spheres the size of the whole space hold everything; of two, the older the newer.
  index.insert_sphere(42, kNorth, 100.0, 4);
  CHECK_NEAR(index.radius_of(42), kPi, 1e-12);
  index.insert_sphere(43, kSouth, kPi, 5);
  CHECK(sound(index));
  CHECK(index.meets(43, Meet::Inside) == Labels{42});
  CHECK(index.meets(40, Meet::Inside) == Labels{43});
  index.insert_point(2, kSouth, 6);
  CHECK(index.meets(2, Meet::Inside) == Labels{43});
  // A sphere holds no whole sphere unless it is one.
  index.insert_sphere(44, kSouth, 0.1, 7);
  CHECK(index.meets(44, Meet::Inside) == Labels{43});
  CHECK(index.meets(2, Meet::Inside) == Labels{44});
}

TEST(channels, a_sphere_changes_size_and_place) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(50, kNorth, 0.2, 1);
  index.insert_point(1, polar(0.5, 0.0), 2);
  CHECK(index.meets(1, Meet::Inside).empty());
  CHECK(index.set_radius(50, 0.6));
  CHECK(index.meets(1, Meet::Inside) == Labels{50});
  CHECK(index.set_radius(50, 0.6));  // the same radius: nothing to do
  CHECK(index.set_radius(50, 0.1));
  CHECK(index.meets(1, Meet::Inside).empty());
  CHECK(!index.set_radius(999, 0.5));
  CHECK_THROWS(index.set_radius(1, 0.5));   // a point has no radius
  CHECK_THROWS(index.set_radius(50, 0.0));  // a sphere keeps one
  // Moving the sphere onto the point, then the point away from it.
  CHECK(index.update_vec(50, polar(0.5, 0.0)));
  CHECK(index.meets(1, Meet::Inside) == Labels{50});
  CHECK(index.update_vec(1, kSouth));
  CHECK(index.meets(1, Meet::Inside).empty());
  CHECK(index.meets(50, Meet::Holds).empty());
  CHECK(sound(index));
}

TEST(channels, a_pair_joins_two_points) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(60, kNorth, 0.3, 1);
  index.insert_point(1, polar(0.1, 0.0), 2);
  index.insert_point(2, polar(0.1, kPi / 2), 3);
  index.insert_point(3, polar(1.0, 0.0), 4);
  index.insert_pair(70, 1, 2, 5);
  index.insert_pair(71, 1, 3, 6);
  CHECK(sound(index));
  CHECK(index.grade_of(70) == Grade::Pair);
  CHECK(index.meets(70, Meet::Joins) == (Labels{1, 2}));
  CHECK(index.meets(1, Meet::End) == (Labels{70, 71}));
  CHECK(index.meets(70, Meet::Inside) == Labels{60});  // both ends inside
  CHECK(index.meets(71, Meet::Inside).empty());        // one end outside
  CHECK(labels_of(index.under(60)) == (Labels{70, 1, 2}));
  CHECK_THROWS(index.insert_pair(72, 1, 1, 7));      // one point twice
  CHECK_THROWS(index.insert_pair(72, 1, 60, 7));     // a sphere is no end
  CHECK_THROWS(index.insert_pair(72, 1, 999, 7));    // no such entry
  CHECK_THROWS(index.insert_pair(70, 1, 3, 7));      // the label is taken
  CHECK_THROWS(index.update_vec(70, kNorth));        // a pair is where its points were
  index.insert_point(4, kSouth, 8);
  index.insert_point(5, kNorth, 9);
  CHECK_THROWS(index.insert_pair(72, 4, 5, 10));  // antipodal: no one arc
  // A removed end no longer ends the pair; the pair stays where it was.
  CHECK(index.remove(2));
  CHECK(index.meets(70, Meet::Joins) == Labels{1});
  CHECK(index.meets(70, Meet::Inside) == Labels{60});
  // A point moved away from the pair it ends still ends it: the pair was made from it, and
  // stays where it was made.
  CHECK(index.update_vec(1, kSouth));
  CHECK(index.meets(70, Meet::Joins) == Labels{1});
  CHECK(index.meets(70, Meet::Inside) == Labels{60});
  CHECK(index.update_vec(1, polar(0.1, 0.0)));
  CHECK(index.meets(70, Meet::Joins) == Labels{1});
  CHECK(sound(index));
}

TEST(channels, a_pair_reads_its_points_until_one_moves) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(60, kNorth, 0.3, 1);
  index.insert_point(1, polar(0.1, 0.0), 2);
  index.insert_point(2, polar(0.1, kPi / 2), 3);
  index.insert_point(3, polar(0.2, kPi), 4);
  const std::uint64_t before = index.memory_bytes();
  index.insert_pair(70, 1, 2, 5, {"near"});
  const std::uint64_t lean = index.memory_bytes() - before;
  CHECK(index.ends(70) == (Labels{1, 2}));
  CHECK(index.tags_of(70) == std::vector<std::string>{"near"});
  CHECK(index.meets(70, Meet::Inside) == Labels{60});
  // Moving point 1 out of the sphere leaves the pair where it was made: it keeps a copy of
  // both ends (2 x 3 numbers more), and point 1 still ends it.
  CHECK(index.update_vec(1, polar(1.0, 0.0)));
  CHECK(index.memory_bytes() >= before + lean + 6 * sizeof(double));
  CHECK(index.meets(70, Meet::Inside) == Labels{60});
  CHECK(index.meets(1, Meet::End) == Labels{70});
  CHECK(index.meets(1, Meet::Inside).empty());
  CHECK(sound(index));
  // A pair made after the move reads the moved point's row: it does not lie in the sphere.
  index.insert_pair(71, 1, 3, 6);
  CHECK(index.meets(71, Meet::Inside).empty());
  CHECK(index.ends(71) == (Labels{1, 3}));
  // Removing a point: the pairs made from it keep their place, and their other end.
  CHECK(index.remove(3));
  CHECK(index.ends(71) == Labels{1});
  CHECK(index.meets(71, Meet::Joins) == Labels{1});
  CHECK(sound(index));
  CHECK(index.ends(1).empty());   // a point is made from nothing
  CHECK(index.ends(999).empty()); // no such entry
}

TEST(channels, why_a_pair_or_a_circle_cannot_be_made) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(60, kNorth, 0.3, 1);
  index.insert_point(1, polar(0.1, 0.0), 2);
  index.insert_point(2, polar(0.1, kPi / 2), 3);
  index.insert_point(3, polar(0.2, kPi), 4);
  index.insert_point(4, kSouth, 5);
  index.insert_point(5, kNorth, 6);
  CHECK(index.shape_error({1, 2}).empty());
  CHECK(index.shape_error({1, 2, 3}).empty());
  CHECK(index.shape_error({1}) == "a pair is made from two points and a circle from three");
  CHECK(index.shape_error({1, 999}) == "label not present in the index");
  CHECK(index.shape_error({1, 60}) == "a pair or a circle is made from points");
  CHECK(index.shape_error({1, 1}) == "the two points of a pair are one point");
  CHECK(index.shape_error({4, 5}) == "the points of a pair are antipodal: no one arc joins them");
  CHECK(index.shape_error({1, 2, 1}) == "two of the points of a circle are one point");
  EcHnsw plain(space_of(Model::Spherical), {});
  plain.insert(1, polar(0.1, 0.0));
  plain.insert(2, polar(0.1, kPi / 2));
  CHECK(plain.shape_error({1, 2}) == "pairs and circles need a space with channels (channels: grade)");
}

TEST(channels, in_an_elliptic_space_a_pair_is_taken_on_one_side) {
  EcHnsw index(space_of(Model::Elliptic), channel_params());
  index.insert_point(1, polar(0.1, 0.0), 1);
  index.insert_point(2, negated(polar(0.1, kPi)), 2);  // the antipode stands for the same point
  index.insert_pair(3, 1, 2, 3);
  index.insert_sphere(4, kSouth, 0.2, 4);              // the same ball as about the north pole
  CHECK(index.meets(3, Meet::Inside) == Labels{4});
  index.insert_point(5, kSouth, 5);
  index.insert_point(6, kNorth, 6);
  CHECK_THROWS(index.insert_pair(7, 5, 6, 7));  // one point in an elliptic space
  CHECK(sound(index));
}

TEST(channels, a_circle_goes_through_its_points_and_the_pairs_on_it) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_point(1, polar(0.5, 0.0), 1);
  index.insert_point(2, polar(0.5, 2.0), 2);
  index.insert_point(3, polar(0.5, 4.0), 3);
  index.insert_point(4, polar(0.5, 1.0), 4);   // on the circle, there before it
  index.insert_point(9, polar(0.2, 1.0), 5);   // not on it
  index.insert_pair(20, 1, 4, 6);              // both ends on it, there before it
  index.insert_pair(21, 1, 9, 7);              // one end on it
  index.insert_circle(30, 1, 2, 3, 8);
  CHECK(sound(index));
  CHECK(index.grade_of(30) == Grade::Circle);
  CHECK(index.meets(30, Meet::Through) == (Labels{1, 2, 3, 4, 20}));
  CHECK(index.meets(4, Meet::On) == Labels{30});
  CHECK(index.meets(20, Meet::On) == Labels{30});
  CHECK(index.meets(21, Meet::On).empty());
  index.insert_point(5, polar(0.5, 3.0), 9);  // on the circle, there after it
  CHECK(index.meets(5, Meet::On) == Labels{30});
  index.insert_pair(22, 2, 5, 10);            // both ends on it, made after it
  CHECK(index.meets(22, Meet::On) == Labels{30});
  // A sphere that holds the circle, and one that holds only part of it.
  index.insert_sphere(40, kNorth, 0.6, 11);
  index.insert_sphere(41, polar(0.5, 0.0), 0.3, 12);
  CHECK(index.meets(30, Meet::Inside) == Labels{40});
  CHECK(index.meets(40, Meet::Holds) == (Labels{1, 2, 3, 4, 5, 9, 20, 21, 22, 30}));
  CHECK_THROWS(index.insert_circle(31, 1, 1, 2, 13));   // two points the same
  CHECK_THROWS(index.insert_circle(31, 1, 2, 40, 13));  // a sphere is no point of a circle
  CHECK_THROWS(index.update_vec(30, kNorth));
  // Removing the circle unlinks what was on it.
  CHECK(index.remove(30));
  CHECK(index.meets(4, Meet::On).empty());
  CHECK(index.meets(20, Meet::On).empty());
  CHECK(sound(index));
}

TEST(channels, a_line_is_a_great_circle) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_point(1, polar(kPi / 2, 0.0), 1);
  index.insert_point(2, polar(kPi / 2, 1.0), 2);
  index.insert_point(3, polar(kPi / 2, 2.0), 3);
  index.insert_circle(10, 1, 2, 3, 4);
  index.insert_point(4, polar(kPi / 2, 3.0), 5);
  index.insert_point(5, polar(1.0, 3.0), 6);
  CHECK(index.meets(4, Meet::On) == Labels{10});
  CHECK(index.meets(5, Meet::On).empty());
  // A plane (a sphere of a quarter turn) holds the line on its boundary; a smaller one does not.
  index.insert_sphere(20, kNorth, kPi / 2, 7);
  index.insert_sphere(21, kNorth, 1.2, 8);
  CHECK(index.meets(10, Meet::Inside) == Labels{20});
  CHECK(index.meets(1, Meet::On) == (Labels{10, 20}));  // on the line, and on the plane's boundary
  CHECK(index.meets(20, Meet::Holds) == (Labels{10, 21}));
  CHECK(sound(index));
}

TEST(channels, in_an_elliptic_space_a_circle_and_its_antipode_are_one) {
  EcHnsw index(space_of(Model::Elliptic), channel_params());
  index.insert_point(1, polar(0.5, 0.0), 1);
  index.insert_point(2, negated(polar(0.5, 2.0)), 2);
  index.insert_point(3, polar(0.5, 4.0), 3);
  index.insert_circle(10, 1, 2, 3, 4);
  index.insert_point(4, negated(polar(0.5, 1.0)), 5);
  CHECK(index.meets(4, Meet::On) == Labels{10});
  CHECK(index.meets(10, Meet::Through) == (Labels{1, 2, 3, 4}));
  // The ball about the south pole is the ball about the north pole.
  index.insert_sphere(20, kSouth, 0.6, 6);
  CHECK(index.meets(10, Meet::Inside) == Labels{20});
  index.insert_sphere(21, kSouth, 0.4, 7);
  CHECK(index.meets(10, Meet::Inside) == Labels{20});
  CHECK(sound(index));
}

TEST(channels, each_grade_is_searched_in_its_own_channel) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  for (Label i = 0; i < 40; ++i) index.insert_point(i + 1, polar(0.05 * static_cast<double>(i), 0.3 * static_cast<double>(i)), i + 1);
  index.insert_sphere(100, kNorth, 0.5, 100);
  index.insert_sphere(101, polar(1.5, 0.0), 0.5, 101);
  index.insert_sphere(102, kSouth, 0.2, 102);
  CHECK(sound(index));
  const std::vector<Hit> points = index.search_grade(kNorth, Grade::Point, 3);
  CHECK(labels_of(points) == (Labels{1, 2, 3}));
  const std::vector<Hit> spheres = index.search_grade(kNorth, Grade::Sphere, 2, 8);
  CHECK(labels_of(spheres) == (Labels{100, 101}));
  CHECK(index.search_grade(kNorth, Grade::Pair, 3).empty());
  CHECK(index.search_grade(kNorth, Grade::Point, 0).empty());
  CHECK_THROWS(index.search_grade(kNorth, Grade::None, 3));
  CHECK_THROWS(index.search_grade(kNorth, static_cast<Grade>(7), 3));
  CHECK_THROWS(index.search_grade(Vec{1.0, 0.0}, Grade::Point, 3));
  // A plain search answers from every channel, in one order.
  const std::vector<Hit> all = index.search(kNorth, 2);
  CHECK(labels_of(all) == (Labels{1, 100}));
  // From the points near q to the spheres they are in.
  const std::vector<Hit> across = index.search_across(kNorth, Grade::Point, Grade::Sphere, 5, 4);
  CHECK(labels_of(across) == Labels{100});
  CHECK_NEAR(across[0].dist, 0.0, 1e-12);
  CHECK(index.search_across(kNorth, Grade::Sphere, Grade::Point, 3).size() == 3);
  CHECK_THROWS(index.search_across(kNorth, Grade::Point, Grade::None, 1));
  // Tags are searched in every channel.
  CHECK(index.add_tag(2, "t"));
  CHECK(index.add_tag(101, "t"));
  CHECK(labels_of(index.search_tagged(kNorth, 5, "t")) == (Labels{2, 101}));
}

TEST(channels, levels_come_from_keys_and_lead_up_and_down) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  std::vector<int> levels;
  for (Label i = 0; i < 200; ++i) {
    const std::uint64_t key = 1000 + i;
    levels.push_back(index.insert_point(i + 1, polar(0.01 * static_cast<double>(i), 0.7 * static_cast<double>(i)), key));
    CHECK_EQ(levels.back(), key_level(key, 4, 1.0, 1.0, 24));
  }
  CHECK(sound(index));
  const int top = *std::max_element(levels.begin(), levels.end());
  CHECK(top >= 2);
  std::size_t lower = 0;
  for (Label i = 0; i < 200; ++i) {
    const int level = levels[i];
    const Label up = index.level_up(i + 1);
    if (level == top) {
      CHECK_EQ(up, i + 1);
      continue;
    }
    CHECK(up != i + 1);
    CHECK(levels[up - 1] > level);
    const std::vector<Label> down = index.level_down(i + 1);
    if (level == 0) {
      CHECK(down.empty());
    } else {
      for (const Label d : down) CHECK(levels[d - 1] >= level - 1);
      lower += down.size();
    }
  }
  CHECK(lower > 0);
  // A removed neighbour is left out below.
  for (Label i = 0; i < 200; ++i) {
    if (levels[i] == 0) continue;
    const std::vector<Label> down = index.level_down(i + 1);
    if (down.empty()) continue;
    CHECK(index.remove(down[0]));
    const std::vector<Label> after = index.level_down(i + 1);
    CHECK(std::find(after.begin(), after.end(), down[0]) == after.end());
    break;
  }
  CHECK_THROWS(index.level_up(9999));
  CHECK(sound(index));
}

TEST(channels, a_channel_keeps_its_entry_point_when_entries_leave) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  std::vector<int> levels;
  for (Label i = 0; i < 30; ++i) levels.push_back(index.insert_point(i + 1, polar(0.1 * static_cast<double>(i), static_cast<double>(i)), 50 + i));
  index.insert_sphere(100, kNorth, 0.5, 1);
  // Remove the points from the highest level down: the channel's entry point moves each time.
  std::vector<Label> order;
  for (Label i = 0; i < 30; ++i) order.push_back(i + 1);
  std::stable_sort(order.begin(), order.end(), [&](Label a, Label b) { return levels[a - 1] > levels[b - 1]; });
  for (std::size_t i = 0; i < order.size(); ++i) {
    CHECK(index.remove(order[i]));
    CHECK(sound(index));
  }
  CHECK(index.search_grade(kNorth, Grade::Point, 3).empty());
  CHECK(labels_of(index.search(kNorth, 3)) == Labels{100});
  // Hop and refine route in the first channel with entries: the spheres now.
  const RouteState coarse = index.descend(kNorth, 0);
  CHECK(labels_of(coarse.candidates) == Labels{100});
  // Then the points come back.
  index.insert_point(1, kNorth, 77);
  CHECK(labels_of(index.search_grade(kNorth, Grade::Point, 1)) == Labels{1});
  CHECK(index.remove(100));
  CHECK(index.compact() > 0);
  CHECK(sound(index));
  CHECK(labels_of(index.search(kNorth, 3)) == Labels{1});
}

TEST(channels, plain_inserts_make_points_and_spheres) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  CHECK_EQ(index.insert(1, kNorth), key_level(Rng::mix(1, 0), 4, 1.0, 1.0, 24));
  index.insert(2, kNorth, 0.5, {"a"});
  index.insert(3, polar(0.2, 0.0), 0.0, {"b"});
  CHECK(index.grade_of(1) == Grade::Point);
  CHECK(index.grade_of(2) == Grade::Sphere);
  CHECK(index.grade_of(3) == Grade::Point);
  CHECK(index.meets(3, Meet::Inside) == Labels{2});
  CHECK(index.tags_of(2) == std::vector<std::string>{"a"});
  CHECK(index.tags_of(3) == std::vector<std::string>{"b"});
  CHECK_THROWS(index.insert_sphere(4, kNorth, 0.0, 1));
  CHECK_THROWS(index.insert_sphere(4, kNorth, -1.0, 1));
  CHECK_THROWS(index.insert_point(1, kNorth, 1));
  CHECK_THROWS(index.insert_point(4, Vec{1.0, 0.0}, 1));
  CHECK(sound(index));
}

TEST(channels, an_empty_index_routes_nowhere_and_a_shape_is_counted_in_its_memory) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  // No channel has an entry: a route has nowhere to start.
  CHECK(index.descend(kNorth, 0).candidates.empty());
  CHECK(index.search(kNorth, 3).empty());
  index.insert_point(1, polar(0.5, 0.0), 1);
  index.insert_point(2, polar(0.5, 2.0), 2);
  index.insert_point(3, polar(0.5, 4.0), 3);
  index.insert_pair(20, 1, 2, 4);
  const std::uint64_t before = index.memory_bytes();
  index.insert_circle(30, 1, 2, 3, 5);
  CHECK(index.memory_bytes() > before);
  CHECK(labels_of(index.descend(kNorth, 0).candidates).size() == 1);
  CHECK(sound(index));
}

TEST(channels, a_batch_of_points_meets_what_is_there) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_point(1, polar(0.5, 0.0), 1);
  index.insert_point(2, polar(0.5, 2.0), 2);
  index.insert_point(3, polar(0.5, 4.0), 3);
  index.insert_circle(10, 1, 2, 3, 4);
  index.insert_sphere(20, kNorth, 0.3, 5);
  std::vector<Label> labels;
  std::vector<Vec> points;
  std::vector<std::uint64_t> keys;
  for (Label i = 0; i < 600; ++i) {
    labels.push_back(100 + i);
    points.push_back(polar(i % 3 == 0 ? 0.5 : 0.001 * static_cast<double>(i), 0.01 * static_cast<double>(i)));
    keys.push_back(5000 + i);
  }
  CHECK_EQ(index.insert_batch(labels, points, keys, 4), std::size_t{600});
  CHECK(sound(index));
  CHECK(index.meets(100, Meet::On) == Labels{10});
  CHECK(index.meets(101, Meet::Inside) == Labels{20});
  CHECK(index.meets(103, Meet::On) == Labels{10});
  CHECK(index.meets(103, Meet::Inside).empty());
  CHECK_THROWS(index.insert_batch({1000, 1001}, {kNorth, kSouth}, std::vector<std::uint64_t>{1}));
  // Without keys, the labels are the keys.
  EcHnsw plain(space_of(Model::Spherical), channel_params());
  CHECK_EQ(plain.insert_batch({7, 8}, {kNorth, kSouth}), std::size_t{2});
  EcHnsw one(space_of(Model::Spherical), channel_params());
  one.insert_point(7, kNorth, Rng::mix(7, 0));
  one.insert_point(8, kSouth, Rng::mix(8, 0));
  CHECK_EQ(plain.level_up(7), one.level_up(7));
  CHECK(plain.grade_of(8) == Grade::Point);
  CHECK(sound(plain));
}

TEST(channels, an_index_with_channels_saves_and_loads) {
  const Space space = space_of(Model::Spherical);
  EcHnsw index(space, channel_params());
  index.insert_sphere(100, kNorth, 1.0, 1);
  index.insert_point(1, polar(0.5, 0.0), 2);
  index.insert_point(2, polar(0.5, 2.0), 3);
  index.insert_point(3, polar(0.5, 4.0), 4);
  index.insert_pair(10, 1, 2, 5);
  index.insert_circle(20, 1, 2, 3, 6);
  const std::string path = temp_path("save");
  save_to(index, path, true);
  {
    const auto loaded = load_from(path, space, channel_params());
    CHECK(sound(*loaded));
    CHECK(loaded->grade_of(10) == Grade::Pair);
    CHECK(loaded->meets(20, Meet::Through) == (Labels{1, 2, 3, 10}));
    CHECK(loaded->meets(100, Meet::Holds) == (Labels{1, 2, 3, 10, 20}));
    CHECK(labels_of(loaded->search_grade(kNorth, Grade::Point, 3)) == labels_of(index.search_grade(kNorth, Grade::Point, 3)));
    // The tops were rebuilt: a new sphere over everything gathers from them.
    loaded->insert_sphere(99, kNorth, 2.0, 7);
    CHECK(loaded->meets(100, Meet::Inside) == Labels{99});
  }
  // A change saved after: a sphere that holds what was there, and a point removed.
  index.insert_sphere(101, polar(0.5, 0.0), 0.1, 8);
  CHECK(index.remove(3));
  save_to(index, path, false);
  {
    const auto loaded = load_from(path, space, channel_params());
    CHECK(sound(*loaded));
    CHECK(loaded->meets(1, Meet::Inside) == Labels{101});
    CHECK(loaded->meets(20, Meet::Through) == (Labels{1, 2, 10}));
    CHECK(loaded->grade_of(3) == Grade::None);
  }
  // Compacting renumbers: the next save writes everything, with the meets renumbered.
  CHECK_EQ(index.compact(), std::size_t{1});
  CHECK(sound(index));
  CHECK(index.meets(20, Meet::Through) == (Labels{1, 2, 10}));
  CHECK(index.needs_full_save());
  save_to(index, path, true);
  {
    const auto loaded = load_from(path, space, channel_params());
    CHECK(sound(*loaded));
    CHECK(loaded->meets(101, Meet::Inside) == Labels{100});
    CHECK(loaded->meets(10, Meet::Joins) == (Labels{1, 2}));
  }
  // Not into an index without channels.
  bool refused = false;
  try {
    load_from(path, space, HnswParams{});
  } catch (const std::runtime_error& e) {
    refused = std::string(e.what()).find("a space with channels, loaded into one without") != std::string::npos;
  }
  CHECK(refused);
  std::filesystem::remove(path);
}

TEST(channels, a_pair_saved_while_it_reads_its_points_and_after_one_moved) {
  const Space space = space_of(Model::Spherical);
  EcHnsw index(space, channel_params());
  index.insert_sphere(100, kNorth, 0.5, 1);
  index.insert_point(1, polar(0.2, 0.0), 2);
  index.insert_point(2, polar(0.2, 2.0), 3);
  index.insert_pair(10, 1, 2, 4, {"road"});
  const std::string path = temp_path("lean");
  save_to(index, path, true);
  {
    const auto loaded = load_from(path, space, channel_params());
    CHECK(sound(*loaded));
    CHECK(loaded->ends(10) == (Labels{1, 2}));
    CHECK(loaded->tags_of(10) == std::vector<std::string>{"road"});
    CHECK(loaded->meets(10, Meet::Inside) == Labels{100});
  }
  // Point 2 moves out of the sphere: the pair keeps its ends, and the next save says so.
  CHECK(index.update_vec(2, polar(1.5, 2.0)));
  save_to(index, path, false);
  {
    const auto loaded = load_from(path, space, channel_params());
    CHECK(sound(*loaded));
    CHECK(loaded->meets(2, Meet::Inside).empty());
    CHECK(loaded->meets(10, Meet::Inside) == Labels{100});
    CHECK(loaded->meets(2, Meet::End) == Labels{10});
    // Loaded, it still stays where it was made when the other point moves.
    CHECK(loaded->update_vec(1, polar(1.5, 0.0)));
    CHECK(loaded->meets(10, Meet::Inside) == Labels{100});
  }
  // Point 1 goes, and the space is compacted: the pair keeps its place and its other end.
  CHECK(index.remove(1));
  CHECK_EQ(index.compact(), std::size_t{1});
  CHECK(sound(index));
  CHECK(index.ends(10) == Labels{2});
  CHECK(index.meets(10, Meet::Inside) == Labels{100});
  save_to(index, path, true);
  {
    const auto loaded = load_from(path, space, channel_params());
    CHECK(sound(*loaded));
    CHECK(loaded->ends(10) == Labels{2});
  }
  std::filesystem::remove(path);
}

TEST(edges, made_walked_and_removed_in_a_space_with_or_without_channels) {
  for (const bool channels : {false, true}) {
    EcHnsw index(space_of(Model::Spherical), channels ? channel_params() : HnswParams{});
    index.insert(1, polar(0.1, 0.0));
    index.insert(2, polar(0.2, 1.0));
    index.insert(3, polar(0.3, 2.0));
    const std::uint64_t before = index.memory_bytes();
    index.insert_edge(1, 2, "road");
    index.insert_edge(1, 3, "ferry");
    index.insert_edge(1, 2, "road");  // made twice, there twice
    index.insert_edge(3, 2, "road");
    CHECK(index.memory_bytes() > before);
    using Edges = std::vector<std::pair<Label, std::uint32_t>>;
    const std::uint32_t road = 0;
    const std::uint32_t ferry = 1;
    CHECK(index.tag_name(road) == "road");
    CHECK(index.edges_out(1) == (Edges{{2, road}, {3, ferry}, {2, road}}));
    CHECK(index.edges_in(2) == (Edges{{1, road}, {1, road}, {3, road}}));
    CHECK(index.edges_out(2).empty());
    CHECK(index.edges_out(999).empty());
    CHECK(index.edges_in(999).empty());
    CHECK_EQ(index.edge_count(), std::size_t{4});
    CHECK(sound(index));
    CHECK_THROWS(index.insert_edge(1, 999, "road"));
    CHECK_THROWS(index.insert_edge(999, 1, "road"));
    CHECK_THROWS(index.insert_edge(1, 1, "road"));
    CHECK_EQ(index.remove_edge(1, 2, "road"), std::size_t{2});
    CHECK_EQ(index.remove_edge(1, 2, "road"), std::size_t{0});
    CHECK_EQ(index.remove_edge(1, 3, "bridge"), std::size_t{0});  // no such tag
    CHECK_EQ(index.remove_edge(1, 999, "road"), std::size_t{0});
    CHECK(index.edges_out(1) == (Edges{{3, ferry}}));
    // An entry that goes takes its edges with it, out and in.
    CHECK(index.remove(3));
    CHECK_EQ(index.edge_count(), std::size_t{0});
    CHECK(index.edges_out(1).empty());
    CHECK(index.edges_in(2).empty());
    CHECK(sound(index));
    // An entry with no edges goes too, and a new entry past the end of the lists has none.
    CHECK(index.remove(2));
    index.insert(4, polar(0.4, 3.0));
    CHECK(index.edges_out(4).empty());
    CHECK(sound(index));
  }
}

TEST(edges, found_by_what_their_ends_lie_in_and_by_their_tag) {
  EcHnsw index(space_of(Model::Spherical), channel_params());
  index.insert_sphere(1, kNorth, 0.5, 1);            // the north, with 10 and 11 in it, 11 in a smaller sphere of it
  index.insert_sphere(2, polar(0.2, 0.0), 0.1, 2);
  index.insert_sphere(3, kSouth, 0.5, 3);            // the south, with 12 in it
  index.insert_point(10, polar(0.3, 2.0), 4);
  index.insert_point(11, polar(0.2, 0.0), 5);
  index.insert_point(12, kSouth, 6);
  index.insert_point(13, polar(kPi / 2.0, 0.0), 7);  // in neither
  index.insert_edge(11, 12, "road");
  index.insert_edge(10, 12, "ferry");
  index.insert_edge(10, 13, "road");
  index.insert_edge(12, 10, "road");
  index.insert_edge(13, 12, "rail");
  using Found = std::vector<std::tuple<Label, std::string, Label>>;
  using Tags = std::vector<std::string>;
  const auto within = [&](Label from, const Tags* tags, Label to) {  // 0: any
    Found out;
    for (const EcHnsw::Edge& e : index.edges_within(from == 0 ? nullptr : &from, tags, to == 0 ? nullptr : &to)) {
      out.emplace_back(e.from, index.tag_name(e.tag), e.to);
    }
    return out;
  };
  const Tags road{"road"}, both{"rail", "ferry"}, some{"road", "none such"}, none{"none such"};
  // By the entry each comes from, then the one it goes to.
  CHECK(within(1, nullptr, 0) == (Found{{10, "ferry", 12}, {10, "road", 13}, {11, "road", 12}}));
  CHECK(within(2, nullptr, 0) == (Found{{11, "road", 12}}));
  CHECK(within(0, nullptr, 3) == (Found{{10, "ferry", 12}, {11, "road", 12}, {13, "rail", 12}}));
  CHECK(within(0, nullptr, 12) == within(0, nullptr, 3));
  CHECK(within(1, &road, 3) == (Found{{11, "road", 12}}));
  CHECK(within(3, nullptr, 1) == (Found{{12, "road", 10}}));
  CHECK(within(1, nullptr, 2).empty());
  CHECK(within(0, &road, 0) == (Found{{10, "road", 13}, {11, "road", 12}, {12, "road", 10}}));
  CHECK(within(0, &both, 0) == (Found{{10, "ferry", 12}, {13, "rail", 12}}));
  CHECK(within(0, &some, 0) == within(0, &road, 0));
  CHECK(within(0, &none, 0).empty());
  CHECK_EQ(within(0, nullptr, 0).size(), std::size_t{5});
  const Label nobody = 99;
  CHECK_THROWS(index.edges_within(&nobody, nullptr, nullptr));
  // The edges of a tag are kept as edges are made and removed, and after the entries are renumbered.
  CHECK(sound(index));
  index.insert_edge(13, 11, "canal");  // a tag of its own
  const Tags canal{"canal"};
  CHECK(within(0, &canal, 0) == (Found{{13, "canal", 11}}));
  CHECK(within(0, &canal, 1) == (Found{{13, "canal", 11}}));
  CHECK(within(0, &canal, 3).empty());
  CHECK_EQ(index.insert_edges({10, 11}, {11, 13}, {"canal", "lane"}), std::size_t{2});
  CHECK(within(1, &canal, 0) == (Found{{10, "canal", 11}}));
  CHECK_EQ(index.remove_edge(10, 13, "road"), std::size_t{1});
  CHECK(within(0, &road, 0) == (Found{{11, "road", 12}, {12, "road", 10}}));
  CHECK(sound(index));
  const std::uint64_t bytes = index.memory_bytes();
  CHECK(index.remove(10));
  CHECK(index.compact() > 0);
  CHECK(index.memory_bytes() < bytes);
  CHECK(within(0, &road, 0) == (Found{{11, "road", 12}}));
  CHECK(within(0, &canal, 0) == (Found{{13, "canal", 11}}));
  CHECK(within(1, nullptr, 0) == (Found{{11, "road", 12}, {11, "lane", 13}}));
  CHECK(sound(index));
  // Without channels an end is the entry itself.
  EcHnsw plain(space_of(Model::Spherical), HnswParams{});
  plain.insert(1, kNorth);
  plain.insert(2, kSouth);
  plain.insert_edge(1, 2, "road");
  const Label one = 1, two = 2;
  CHECK_EQ(plain.edges_within(&one, &road, &two).size(), std::size_t{1});
  CHECK(plain.edges_within(&two, nullptr, nullptr).empty());
}

TEST(edges, saved_whole_and_in_parts_and_loaded) {
  const Space space = space_of(Model::Spherical);
  EcHnsw index(space, channel_params());
  index.insert_sphere(100, kNorth, 1.0, 1);
  for (Label l = 1; l <= 4; ++l) index.insert_point(l, polar(0.1 * static_cast<double>(l), static_cast<double>(l)), l + 1);
  index.insert_edge(1, 2, "road");
  index.insert_edge(2, 100, "in");  // an edge to a sphere: entries of any grade
  const std::string path = temp_path("edges");
  save_to(index, path, true);
  using Edges = std::vector<std::pair<Label, std::uint32_t>>;
  {
    const auto loaded = load_from(path, space, channel_params());
    CHECK(sound(*loaded));
    CHECK(loaded->edges_out(1) == (Edges{{2, 0}}));
    CHECK(loaded->edges_in(100) == (Edges{{2, 1}}));
    CHECK_EQ(loaded->edge_count(), std::size_t{2});
  }
  // Appended: an edge made, one removed, and an entry removed with its edges.
  index.insert_edge(3, 4, "road");
  index.insert_edge(4, 1, "ferry");
  CHECK_EQ(index.remove_edge(1, 2, "road"), std::size_t{1});
  CHECK(index.remove(2));
  save_to(index, path, false);
  {
    const auto loaded = load_from(path, space, channel_params());
    CHECK(sound(*loaded));
    CHECK(loaded->edges_out(3) == (Edges{{4, 0}}));
    CHECK(loaded->edges_in(1) == (Edges{{4, 2}}));
    CHECK(loaded->edges_in(100).empty());
    CHECK_EQ(loaded->edge_count(), std::size_t{2});
  }
  // Compacted: renumbered, and saved whole.
  CHECK_EQ(index.compact(), std::size_t{1});
  CHECK(sound(index));
  CHECK(index.edges_out(3) == (Edges{{4, 0}}));
  CHECK(index.edges_out(4) == (Edges{{1, 2}}));
  save_to(index, path, true);
  {
    const auto loaded = load_from(path, space, channel_params());
    CHECK(sound(*loaded));
    CHECK(loaded->edges_out(4) == (Edges{{1, 2}}));
    CHECK_EQ(loaded->edge_count(), std::size_t{2});
  }
  std::filesystem::remove(path);
}

TEST(edges, saved_whole_and_loaded_in_the_order_they_were_made) {
  // Edges into 1 made from entries in another order than the entries were made, two of them
  // between the same two entries with other tags, and one made twice: a load gives each entry's
  // edges in and out back in the order they were made, not in the order of the entries.
  const Space space = space_of(Model::Spherical);
  EcHnsw index(space, channel_params());
  for (Label l = 1; l <= 6; ++l) index.insert_point(l, polar(0.1 * static_cast<double>(l), static_cast<double>(l)), l + 1);
  index.insert_edge(5, 1, "a");
  index.insert_edge(1, 3, "x");
  index.insert_edge(2, 1, "b");
  index.insert_edge(4, 1, "a");
  index.insert_edge(1, 2, "y");
  index.insert_edge(6, 1, "c");
  index.insert_edge(2, 1, "a");
  index.insert_edge(5, 1, "a");
  index.insert_edge(2, 6, "x");
  using Edges = std::vector<std::pair<Label, std::uint32_t>>;
  const Edges in = {{5, 0}, {2, 2}, {4, 0}, {6, 4}, {2, 0}, {5, 0}};
  CHECK(index.edges_in(1) == in);
  const std::string path = temp_path("edge-order");
  save_to(index, path, true);
  {
    const auto loaded = load_from(path, space, channel_params());
    CHECK(sound(*loaded));
    CHECK(loaded->edges_in(1) == in);
    CHECK(loaded->edges_out(1) == (Edges{{3, 1}, {2, 3}}));
    CHECK(loaded->edges_out(2) == (Edges{{1, 2}, {1, 0}, {6, 1}}));
    CHECK(loaded->edges_out(5) == (Edges{{1, 0}, {1, 0}}));
    CHECK(loaded->edges_in(6) == (Edges{{2, 1}}));
    CHECK_EQ(loaded->edge_count(), std::size_t{9});
    // Saved whole again from what was loaded, and loaded: the same order again.
    const std::string again = temp_path("edge-order-again");
    save_to(*loaded, again, true);
    const auto twice = load_from(again, space, channel_params());
    CHECK(twice->edges_in(1) == in);
    CHECK(twice->edges_out(2) == loaded->edges_out(2));
    std::filesystem::remove(again);
  }
  std::filesystem::remove(path);
}

TEST(edges, many_made_and_removed_at_random_load_in_the_order_they_were_made) {
  // 2000 edges among 40 entries, with three tags, many between the same two entries and some
  // made twice, then every seventh removed: each entry's edges out and in, loaded, are as they
  // were, in the same order.
  const Space space = space_of(Model::Spherical);
  EcHnsw index(space, channel_params());
  for (Label l = 1; l <= 40; ++l) index.insert_point(l, polar(0.05 * static_cast<double>(l), static_cast<double>(l)), l + 1);
  std::uint64_t x = 88172645463325252ull;
  std::vector<std::tuple<Label, Label, std::string>> made;
  while (made.size() < 2000) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    const Label from = x % 40 + 1;
    const Label to = (x >> 20) % 40 + 1;
    if (from == to) continue;
    made.emplace_back(from, to, "t" + std::to_string((x >> 40) % 3));
    index.insert_edge(from, to, std::get<2>(made.back()));
  }
  for (std::size_t i = 0; i < made.size(); i += 7) index.remove_edge(std::get<0>(made[i]), std::get<1>(made[i]), std::get<2>(made[i]));
  const std::string path = temp_path("edge-random");
  save_to(index, path, true);
  const auto loaded = load_from(path, space, channel_params());
  CHECK(sound(*loaded));
  CHECK_EQ(loaded->edge_count(), index.edge_count());
  for (Label l = 1; l <= 40; ++l) {
    CHECK(loaded->edges_out(l) == index.edges_out(l));
    CHECK(loaded->edges_in(l) == index.edges_in(l));
  }
  std::filesystem::remove(path);
}

TEST(edges, a_saved_index_whose_edges_do_not_fit_does_not_load) {
  const HnswParams params = channel_params();
  using Records = std::vector<std::pair<std::uint8_t, spacefile::Out>>;
  const auto fits = [&](const Records& records, const std::string& what) {
    const std::string why = load_error(records, params);
    CHECK_MSG(why.find(what) != std::string::npos, what << " / " << why);
  };
  const auto tags = [] {
    spacefile::Out o;
    o.u32(0);
    o.u32(1);
    o.str("road");
    return o;
  };
  const auto edge = [](std::uint32_t from, std::uint32_t to, std::uint32_t tag, std::uint8_t removed) {
    spacefile::Out o;
    o.u32(1);
    o.u32(from);
    o.u32(to);
    o.u32(tag);
    o.u8(removed);
    return o;
  };
  const auto chan = channels_record({{kNone, -1}, {0, 0}, {kNone, -1}, {kNone, -1}, {kNone, -1}});
  // Two nodes, one tag.
  const auto state = [](bool second_removed) {
    spacefile::Out o;
    o.u32(2);
    o.u32(std::numeric_limits<std::uint32_t>::max());
    o.i32(0);
    o.u64(second_removed ? 1 : 2);
    o.u64(second_removed ? 1 : 0);
    for (std::uint64_t word : {1ull, 2ull, 3ull, 4ull}) o.u64(word);
    o.u32(1);
    return o;
  };
  const auto two = [&](spacefile::Out edges, bool second_removed) {
    return Records{{spacefile::kTags, tags()},
                   {spacefile::kNode, node_record(0, 1, kNorth)},
                   {spacefile::kGrade, grade_record(0, 1)},
                   {spacefile::kNode, node_record(1, 2, kSouth, 0.0, {}, second_removed)},
                   {spacefile::kGrade, grade_record(1, 1)},
                   {spacefile::kEdges, std::move(edges)},
                   {spacefile::kState, state(second_removed)},
                   {spacefile::kChannels, chan}};
  };
  fits(two(edge(0, 5, 0, 0), false), "an edge between entries that do not exist");
  fits(two(edge(0, 0, 0, 0), false), "an edge between entries that do not exist");
  fits(two(edge(0, 1, 7, 0), false), "an edge with a tag that does not exist");
  fits(two(edge(0, 1, 0, 2), false), "a flag out of range");
  spacefile::Out many;
  many.u32(1000);
  fits(two(std::move(many), false), "a list of edges runs past its record");
  fits(two(edge(0, 1, 0, 0), true), "an edge with no live entry");
  CHECK(load_error(two(edge(0, 1, 0, 0), false), params).empty());
}

TEST(channels, a_saved_index_with_channels_that_does_not_fit_does_not_load) {
  const HnswParams params = channel_params();
  using Records = std::vector<std::pair<std::uint8_t, spacefile::Out>>;
  const auto fits = [&](const Records& records, const std::string& what) {
    const std::string why = load_error(records, params);
    CHECK_MSG(why.find(what) != std::string::npos, what << " / " << why);
  };
  const auto with_grade = [&](spacefile::Out grade) { return Records{{spacefile::kNode, node_record(0, 1, kNorth)}, {spacefile::kGrade, std::move(grade)}}; };
  spacefile::Out g;
  g.u32(0);
  g.u8(9);
  fits(with_grade(g), "a grade out of range");
  g = spacefile::Out{};
  g.u32(0);
  g.u8(2);
  g.u8(2);
  fits(with_grade(g), "a flag out of range");
  g = spacefile::Out{};
  g.u32(0);
  g.u8(2);
  g.u8(1);
  g.u32(4);
  fits(with_grade(g), "a shape made from more than three points");
  g = spacefile::Out{};
  g.u32(0);
  g.u8(2);
  g.u8(1);
  g.u32(1);
  g.u32(5);
  fits(with_grade(g), "a shape made from an entry that does not exist");
  g = spacefile::Out{};
  g.u32(0);
  g.u8(2);
  g.u8(1);
  g.u32(0);
  g.u32(2);
  fits(with_grade(g), "a vector of the wrong dimension");
  g = spacefile::Out{};
  g.u32(0);
  g.u8(2);
  g.u8(1);
  g.u32(0);
  g.u32(3);
  g.f64(std::nan(""));
  fits(with_grade(g), "a coordinate that is not finite");
  g = spacefile::Out{};
  g.u32(0);
  g.u8(2);
  g.u8(1);
  g.u32(0);
  for (int v = 0; v < 3; ++v) g.u32(0);
  g.f64(-1.0);
  fits(with_grade(g), "a radius out of range");
  g = spacefile::Out{};
  g.u32(0);
  g.u8(1);
  g.u8(0);
  g.u32(1000);
  fits(with_grade(g), "a list of meets runs past its record");
  fits(with_grade(grade_record(0, 1, {{0, 8}})), "a meet out of range");
  fits(Records{{spacefile::kNode, node_record(0, 1, kNorth)},
               {spacefile::kGrade, grade_record(0, 1, {{5, 1}})},
               {spacefile::kState, state_record(1, 1)},
               {spacefile::kChannels, channels_record({{kNone, -1}, {0, 0}, {kNone, -1}, {kNone, -1}, {kNone, -1}})}},
       "a meet with an entry that does not exist");
  // A circle saved without its plane, and a pair's ends with the first missing.
  g = spacefile::Out{};
  g.u32(0);
  g.u8(3);
  g.u8(1);
  g.u32(0);
  for (int v = 0; v < 3; ++v) g.u32(0);
  g.f64(0.5);
  fits(with_grade(g), "a shape without its geometry");
  g = spacefile::Out{};
  g.u32(0);
  g.u8(2);
  g.u8(1);
  g.u32(0);
  g.u32(0);
  g.u32(3);
  for (int v = 0; v < 3; ++v) g.f64(0.0);
  g.u32(0);
  g.f64(0.5);
  fits(with_grade(g), "a shape's vectors out of order");
  g = spacefile::Out{};
  g.u32(0);
  g.u8(2);
  g.u8(1);
  g.u32(0);
  g.u32(3);
  for (int v = 0; v < 3; ++v) g.f64(0.0);
  g.u32(0);
  g.u32(0);
  g.f64(0.5);
  fits(with_grade(g), "a shape without its geometry");
  // A pair that reads its points' rows, made from an entry that is no point, or from one point.
  const auto lean_pair = [](std::vector<std::uint32_t> through) {
    spacefile::Out o;
    o.u32(0);
    o.u8(2);
    o.u8(1);
    o.u32(static_cast<std::uint32_t>(through.size()));
    for (const std::uint32_t t : through) o.u32(t);
    for (int v = 0; v < 3; ++v) o.u32(0);
    o.f64(0.5);
    o.u32(0);
    return o;
  };
  const auto pair_channel = channels_record({{kNone, -1}, {kNone, -1}, {0, 0}, {kNone, -1}, {kNone, -1}});
  fits(Records{{spacefile::kNode, node_record(0, 1, kNorth)},
               {spacefile::kGrade, lean_pair({0, 0})},
               {spacefile::kState, state_record(1, 1)},
               {spacefile::kChannels, pair_channel}},
       "a pair reads the row of an entry that is no point");
  fits(Records{{spacefile::kNode, node_record(0, 1, kNorth)},
               {spacefile::kGrade, lean_pair({0})},
               {spacefile::kState, state_record(1, 1)},
               {spacefile::kChannels, pair_channel}},
       "a pair reads the row of a point that went");
  // A grade for an entry that is not there.
  fits(Records{{spacefile::kGrade, grade_record(3, 1)}}, "a change to an entry that does not exist");
  const auto chan = [](std::uint32_t point_entry, std::uint32_t sphere_entry) {
    return channels_record({{kNone, -1}, {point_entry, point_entry == kNone ? -1 : 0}, {kNone, -1}, {kNone, -1}, {sphere_entry, sphere_entry == kNone ? -1 : 0}});
  };
  // An entry whose grade was never saved.
  fits(Records{{spacefile::kNode, node_record(0, 1, kNorth)}, {spacefile::kState, state_record(1, 1)}, {spacefile::kChannels, chan(0, kNone)}},
       "an entry without its grade");
  // A channel with entries and no entry point.
  fits(Records{{spacefile::kNode, node_record(0, 1, kNorth)},
               {spacefile::kGrade, grade_record(0, 1)},
               {spacefile::kState, state_record(1, 1)},
               {spacefile::kChannels, chan(kNone, kNone)}},
       "no entry point");
  // A link from a point to a sphere.
  fits(Records{{spacefile::kNode, node_record(0, 1, kNorth, 0.0, {1})},
               {spacefile::kGrade, grade_record(0, 1)},
               {spacefile::kNode, node_record(1, 2, kSouth, 0.5, {0})},
               {spacefile::kGrade, grade_record(1, 4)},
               {spacefile::kState, state_record(2, 2)},
               {spacefile::kChannels, chan(0, 1)}},
       "a link across channels");
  // An entry point of another channel.
  fits(Records{{spacefile::kNode, node_record(0, 1, kNorth)},
               {spacefile::kGrade, grade_record(0, 1)},
               {spacefile::kNode, node_record(1, 2, kSouth, 0.5)},
               {spacefile::kGrade, grade_record(1, 4)},
               {spacefile::kState, state_record(2, 2)},
               {spacefile::kChannels, chan(1, 1)}},
       "entry point of another channel");
  // A meet kept one way, a meet of an entry with itself, a removed entry that meets another.
  fits(Records{{spacefile::kNode, node_record(0, 1, kNorth)},
               {spacefile::kGrade, grade_record(0, 1, {{1, 1}})},
               {spacefile::kNode, node_record(1, 2, kSouth, 0.5)},
               {spacefile::kGrade, grade_record(1, 4)},
               {spacefile::kState, state_record(2, 2)},
               {spacefile::kChannels, chan(0, 1)}},
       "a meet kept one way");
  fits(Records{{spacefile::kNode, node_record(0, 1, kNorth)},
               {spacefile::kGrade, grade_record(0, 1, {{0, 1}})},
               {spacefile::kState, state_record(1, 1)},
               {spacefile::kChannels, chan(0, kNone)}},
       "a meet with no live entry");
  fits(Records{{spacefile::kNode, node_record(0, 1, kNorth)},
               {spacefile::kGrade, grade_record(0, 1)},
               {spacefile::kNode, node_record(1, 2, kSouth, 0.0, {}, true)},
               {spacefile::kGrade, grade_record(1, 1, {{0, 1}})},
               {spacefile::kState, state_record(2, 1, 1)},
               {spacefile::kChannels, chan(0, kNone)}},
       "a removed entry meets another");
  // A pair without its shape.
  fits(Records{{spacefile::kNode, node_record(0, 1, kNorth)},
               {spacefile::kGrade, grade_record(0, 2)},
               {spacefile::kState, state_record(1, 1)},
               {spacefile::kChannels, channels_record({{kNone, -1}, {kNone, -1}, {0, 0}, {kNone, -1}, {kNone, -1}})}},
       "a pair or a circle without its shape");
  // An entry point whose level is not its channel's top.
  fits(Records{{spacefile::kNode, node_record(0, 1, kNorth)},
               {spacefile::kGrade, grade_record(0, 1)},
               {spacefile::kState, state_record(1, 1)},
               {spacefile::kChannels, channels_record({{kNone, -1}, {0, 3}, {kNone, -1}, {kNone, -1}, {kNone, -1}})}},
       "entry point level != max level");
  // Records of channels into an index without them.
  const std::string why = load_error(Records{{spacefile::kChannels, chan(kNone, kNone)}}, HnswParams{});
  CHECK_MSG(why.find("a space with channels, loaded into one without") != std::string::npos, why);
  // What fits loads.
  CHECK_EQ(load_error(Records{{spacefile::kNode, node_record(0, 1, kNorth)},
                              {spacefile::kGrade, grade_record(0, 1)},
                              {spacefile::kState, state_record(1, 1)},
                              {spacefile::kChannels, chan(0, kNone)}},
                      params),
           std::string(""));
}

// --- in the language -----------------------------------------------------------------------

namespace {

struct Run {
  bool ok = false;
  std::vector<std::string> lines;
  std::string errors;  ///< each diagnostic: its code, then its message
};

Run run_program(const std::string& source) {
  struct Lines {
    SpinWord word;
    std::vector<std::string> lines;
  } out;
  EngineOptions options;
  options.out = [&out](std::string_view line) {
    const SpinHold hold(out.word);
    out.lines.emplace_back(line);
  };
  std::vector<Diagnostic> diagnostics;
  Run run;
  {
    Engine engine(std::move(options));
    run.ok = engine.run(source, diagnostics);
  }
  run.lines = std::move(out.lines);
  for (const Diagnostic& d : diagnostics) run.errors += d.code + " " + d.message + "\n";
  return run;
}

const char* kShapes = R"(
space Shapes { dim: 3, model: spherical, channels: grade, seed: 1 }

def names(hits: List<Hit<Shapes>>) -> List<String> {
  var out: List<String> = [];
  for h in hits {
    out = push(out, h.name);
  }
  return out;
}

insert_cap(Shapes, "near", [0.0, 0.0, 1.0], 0.9);
insert(Shapes, "e", [1.0, 0.0, 1.0]);
insert(Shapes, "n", [0.0, 1.0, 1.0]);
insert(Shapes, "w", [-1.0, 0.0, 1.0]);
insert(Shapes, "s", [0.0, -1.0, 1.0]);
insert(Shapes, "pole", [0.0, 0.0, 1.0]);
insert(Shapes, "far", [0.0, 0.0, -1.0]);
insert_pair(Shapes, "e-n", "e", "n");
insert_circle(Shapes, "ring", "e", "n", "w");
)";

bool says(const Run& run, const std::string& text) { return run.errors.find(text) != std::string::npos; }

}  // namespace

TEST(channels_lang, grades_meets_walks_and_searches_in_a_program) {
  const Run run = run_program(std::string(kShapes) + R"(
print(grade(Shapes, "pole"), grade(Shapes, "e-n"), grade(Shapes, "ring"), grade(Shapes, "near"), grade(Shapes, "nobody"));
print(meets(Shapes, "ring", "through"));
print(meets(Shapes, "s", "on"), meets(Shapes, "e-n", "joins"), meets(Shapes, "e", "end"));
print(names(over(Shapes, "pole")), names(under(Shapes, "near")));
insert_cap(Shapes, "top", [0.0, 0.0, 1.0], 0.2, ["small"]);
print(meets(Shapes, "pole", "inside"), names(over(Shapes, "pole")), tags(Shapes, "top"));
print(names(nearest_grade(Shapes, 1, [0.0, 0.1, 1.0], 2)), names(nearest_grade(Shapes, 4, point(Shapes, [0.0, 0.0, 1.0]), 5)));
print(names(nearest_across(Shapes, [1.0, 0.1, 1.0], 1, 3, 5)), len(nearest_grade(Shapes, 2, [0.0, 0.0, 1.0], 0)));
let up = level_up(Shapes, "far");
print(layer(Shapes, up) >= layer(Shapes, "far"), len(level_down(Shapes, "far")) == 0 || layer(Shapes, "far") > 0);
print(insert_all(Shapes, ["x1", "x2"], [[0.1, 0.0, 1.0], [0.0, 0.0, -1.0]]), meets(Shapes, "x1", "inside"));
print(remove(Shapes, "top"), meets(Shapes, "pole", "inside"), set_radius(Shapes, "near", 0.5), meets(Shapes, "e", "inside"));
insert_cap(Shapes, "side", [1.0, 0.0, 0.0], 1.2);
print(meets(Shapes, "side", "overlaps"), meets(Shapes, "near", "overlaps"));
)");
  CHECK_MSG(run.ok, run.errors);
  const std::vector<std::string> want = {
      "1 2 3 4 0",
      "[e, n, w, s, e-n]",
      "[ring] [e, n] [e-n]",
      "[near] [pole, ring, e-n, e, n, w, s]",
      "[top] [top, near] [small]",
      "[pole, n] [near, top]",
      "[ring] 0",
      "true true",
      "2 [top]",
      "true [near] true []",
      "[near] [side]",
  };
  CHECK_EQ(run.lines.size(), want.size());
  for (std::size_t i = 0; i < want.size() && i < run.lines.size(); ++i) CHECK_EQ(run.lines[i], want[i]);
}

TEST(channels_lang, what_does_not_fit_is_an_error) {
  // A setting that is no word of `channels`.
  Run run = run_program("space S { dim: 3, channels: sideways }\nprint(1);\n");
  CHECK(!run.ok);
  CHECK_MSG(says(run, "E0306"), run.errors);
  // Wrong arguments, found before the program runs.
  run = run_program(std::string(kShapes) + "insert_pair(Shapes, \"p\", \"e\");\n");
  CHECK(!run.ok);
  run = run_program(std::string(kShapes) + "print(meets(Shapes, \"e\", 3));\n");
  CHECK(!run.ok);
  run = run_program(std::string(kShapes) + "print(nearest_grade(Shapes, \"one\", [0.0, 0.0, 1.0], 2));\n");
  CHECK(!run.ok);
  run = run_program(std::string(kShapes) + "print(nearest_across(Shapes, [0.0, 0.0, 1.0], 1, 3));\n");
  CHECK(!run.ok);
  run = run_program(std::string(kShapes) + "print(level_down(Shapes, 1));\n");
  CHECK(!run.ok);
  // Errors while it runs.
  run = run_program(std::string(kShapes) + "print(meets(Shapes, \"e\", \"beside\"));\n");
  CHECK(!run.ok);
  CHECK_MSG(says(run, "not \"beside\""), run.errors);
  run = run_program(std::string(kShapes) + "print(nearest_grade(Shapes, 7, [0.0, 0.0, 1.0], 2));\n");
  CHECK(!run.ok);
  CHECK_MSG(says(run, "a grade is 1 (a point)"), run.errors);
  run = run_program(std::string(kShapes) + "print(nearest_grade(Shapes, 1, [0.0, 0.0, 1.0], -1));\n");
  CHECK(!run.ok);
  run = run_program(std::string(kShapes) + "insert_pair(Shapes, \"p\", \"e\", \"nobody\");\n");
  CHECK(!run.ok);
  CHECK_MSG(says(run, "holds no entity named \"nobody\""), run.errors);
  // A pair of a point and a sphere: refused, and the name is free again.
  run = run_program(std::string(kShapes) + R"(
print(grade(Shapes, "p"));
insert_pair(Shapes, "p", "e", "near");
)");
  CHECK(!run.ok);
  CHECK_MSG(says(run, "a pair or a circle is made from points"), run.errors);
  run = run_program(std::string(kShapes) + "insert_circle(Shapes, \"c\", \"e\", \"e\", \"n\");\n");
  CHECK(!run.ok);
  CHECK_MSG(says(run, "two of the points of a circle are one point"), run.errors);
  // Without channels.
  run = run_program("space S { dim: 3, channels: one }\ninsert(S, \"a\", [1.0, 0.0, 0.0]);\ninsert(S, \"b\", [0.0, 1.0, 0.0]);\ninsert_pair(S, \"p\", \"a\", \"b\");\n");
  CHECK(!run.ok);
  CHECK_MSG(says(run, "insert_pair needs an index with channels (channels: grade)"), run.errors);
}

TEST(channels_lang, a_space_with_channels_is_saved_and_loaded_by_another_program) {
  const std::string path = temp_path("lang.space");
  std::filesystem::remove(path);
  const std::string save = std::string(kShapes) + "match (save(Shapes, \"" + path + "\")) {\n  Ok(n) => { print(n > 0); }\n  Err(e) => { print(e); }\n}\n";
  Run run = run_program(save);
  CHECK_MSG(run.ok, run.errors);
  CHECK(run.lines == std::vector<std::string>{"true"});
  const std::string load = "match (load(Shapes, \"" + path + "\")) {\n  Ok(n) => { print(n); }\n  Err(e) => { print(e); }\n}\n";
  run = run_program("space Shapes { dim: 3, model: spherical, channels: grade, seed: 1 }\n" + load +
                    "print(meets(Shapes, \"ring\", \"through\"), grade(Shapes, \"e-n\"));\ninsert(Shapes, \"q\", [0.0, -1.0, 1.0001]);\nprint(meets(Shapes, \"q\", \"inside\"));\n");
  CHECK_MSG(run.ok, run.errors);
  CHECK(run.lines == (std::vector<std::string>{"9", "[e, n, w, s, e-n] 2", "[near]"}));
  // Not into a space declared without channels, nor one without into one with.
  run = run_program("space Shapes { dim: 3, model: spherical, seed: 1 }\n" + load);
  CHECK_MSG(run.ok, run.errors);
  CHECK_EQ(run.lines.size(), 1u);
  if (!run.lines.empty()) CHECK_MSG(run.lines[0].find("holds a space with channels by grade; `Shapes` is declared without them") != std::string::npos, run.lines[0]);
  const std::string plain = temp_path("lang-plain.space");
  run = run_program("space Shapes { dim: 3, model: spherical, seed: 1 }\ninsert(Shapes, \"a\", [1.0, 0.0, 0.0]);\nmatch (save(Shapes, \"" + plain +
                    "\")) {\n  Ok(n) => { print(n > 0); }\n  Err(e) => { print(e); }\n}\n");
  CHECK_MSG(run.ok, run.errors);
  run = run_program("space Shapes { dim: 3, model: spherical, channels: grade, seed: 1 }\nmatch (load(Shapes, \"" + plain +
                    "\")) {\n  Ok(n) => { print(n); }\n  Err(e) => { print(e); }\n}\n");
  CHECK_MSG(run.ok, run.errors);
  CHECK_EQ(run.lines.size(), 1u);
  if (!run.lines.empty()) CHECK_MSG(run.lines[0].find("holds a space without channels; `Shapes` is declared with channels: grade") != std::string::npos, run.lines[0]);
  std::filesystem::remove(path);
  std::filesystem::remove(plain);
}
