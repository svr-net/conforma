// The parts of the geometry and of the EC-HNSW index that the other tests do not reach:
// slerp between equal and antipodal points, routing by the geodesic distance on the sphere,
// a metric that cannot run on several threads, the pruning by the angle at the query, an
// index whose entries are all removed, a route that has gone stale, an expanding radius, a
// batch whose distances throw, and a saved index whose links are not a graph.
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "conforma/bench.hpp"
#include "conforma/geometry.hpp"
#include "conforma/space_file.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {
constexpr double kPi = 3.14159265358979323846;

Space sphere_space(std::size_t dim, Model model) {
  Space s;
  s.manifold.dim = dim;
  s.manifold.model = model;
  return s;
}

/// n points spread over the unit sphere of dimension 3 (a spiral), deterministic.
std::vector<Vec> spiral(std::size_t n) {
  std::vector<Vec> out;
  for (std::size_t i = 0; i < n; ++i) {
    const double z = 1.0 - (2.0 * static_cast<double>(i) + 1.0) / static_cast<double>(n);
    const double r = std::sqrt(1.0 - z * z);
    const double phi = 2.399963229728653 * static_cast<double>(i);
    out.push_back(Vec{r * std::cos(phi), r * std::sin(phi), z});
  }
  return out;
}

void fill(EcHnsw& index, const std::vector<Vec>& points) {
  for (std::size_t i = 0; i < points.size(); ++i) index.insert(static_cast<Label>(i + 1), points[i]);
}

/// A metric with the defaults of the interface: not concurrent.
class PlainMetric final : public IDistanceMetric {
 public:
  explicit PlainMetric(Manifold m) : m_(m) {}
  double distance(const Vec& u, const Vec& v) const override { return m_.geodesic(u, v); }
  const char* name() const noexcept override { return "plain"; }
  bool is_metric() const noexcept override { return true; }

 private:
  Manifold m_;
};

/// A metric whose distances fail: what a batch does when its body throws on a helper thread.
class FailingMetric final : public IDistanceMetric {
 public:
  double distance(const Vec&, const Vec&) const override { throw std::runtime_error("no distance here"); }
  const char* name() const noexcept override { return "failing"; }
  bool is_metric() const noexcept override { return false; }
  bool concurrent() const noexcept override { return true; }
};
}  // namespace

TEST(cov_d_geometry, slerp_between_equal_and_antipodal_points) {
  const Vec a{1.0, 0.0, 0.0};
  const Vec same = slerp(a, a, 0.3);
  CHECK_NEAR(same[0], 1.0, 1e-15);
  const Vec b{-1.0, 0.0, 0.0};
  const Vec half = slerp(a, b, 0.5);
  // Halfway round a great circle through a: a quarter turn from a, still on the sphere.
  CHECK_NEAR(dot(half, a), 0.0, 1e-12);
  CHECK_NEAR(dot(half, half), 1.0, 1e-12);
  const Vec end = slerp(a, b, 1.0);
  CHECK_NEAR(end[0], -1.0, 1e-12);
}

TEST(cov_d_geometry, the_inner_product_of_each_model) {
  Manifold elliptic;
  Manifold sphere;
  sphere.model = Model::Spherical;
  const Vec u{1.0, 0.0, 0.0};
  const Vec v{-0.5, std::sqrt(0.75), 0.0};
  CHECK_NEAR(elliptic.ip(u, v), 0.5, 1e-15);
  CHECK_NEAR(sphere.ip(u, v), -0.5, 1e-15);
}

TEST(cov_d_geometry, the_field_keeps_its_base_omega_above_the_floor) {
  ConformalField field;
  field.set_omega0(2.0);
  Manifold m;
  CHECK_NEAR(field.omega(m, Vec{1.0, 0.0, 0.0}), 2.0, 1e-15);
  field.set_omega0(-1.0);
  CHECK(field.omega(m, Vec{1.0, 0.0, 0.0}) > 0.0);
}

TEST(cov_d_geometry, routing_by_the_geodesic_distance_on_the_sphere) {
  Space space = sphere_space(3, Model::Spherical);
  EcHnsw index(space, HnswParams{});
  const auto geodesic = std::make_shared<GeodesicMetric>(space.manifold);
  index.set_route_metric(geodesic);
  CHECK_EQ(std::string(index.route_metric().name()), std::string("geodesic"));
  CHECK(index.route_metric().is_metric());
  CHECK(index.route_metric().concurrent());
  const std::vector<Vec> points = spiral(300);
  fill(index, points);
  std::string why;
  CHECK_MSG(index.check_invariants(&why), why);
  const Vec q{0.3, -0.2, 0.9};
  const std::vector<Hit> exact = index.brute_force(q, 5, geodesic.get());
  const std::vector<Hit> found = index.search(q, 5, 64);
  CHECK_EQ(found.size(), std::size_t{5});
  CHECK_EQ(found[0].label, exact[0].label);
  CHECK_NEAR(found[0].dist, exact[0].dist, 1e-12);
  CHECK_NEAR(geodesic->distance(q, points[0]), space.manifold.geodesic(q, points[0]), 0.0);
  const auto batch = index.search_batch({q, Vec{-0.3, 0.2, 0.9}}, 3, 32, 2);
  CHECK_EQ(batch[0][0].label, found[0].label);
}

TEST(cov_d_geometry, every_metric_says_its_name) {
  Space space = sphere_space(3, Model::Elliptic);
  const MidpointConformalMetric midpoint(&space);
  const PathIntegralConformalMetric path(&space, 8);
  CHECK_EQ(std::string(midpoint.name()), std::string("conformal-midpoint"));
  CHECK_EQ(std::string(path.name()), std::string("conformal-path-integral"));
  CHECK(!path.is_metric());
  CHECK(path.concurrent());
  const PlainMetric plain(space.manifold);
  CHECK(!plain.concurrent());
  // A metric that is not concurrent answers a batch on one thread: the same hits.
  EcHnsw index(space, HnswParams{});
  index.set_route_metric(std::make_shared<PlainMetric>(space.manifold));
  fill(index, spiral(60));
  const Vec q{0.1, 0.2, 0.97};
  const auto batch = index.search_batch({q}, 4, 16, 4);
  const auto one = index.search(q, 4, 16);
  CHECK_EQ(batch[0].size(), one.size());
  CHECK_EQ(batch[0][0].label, one[0].label);
}

TEST(cov_d_geometry, a_batch_whose_distances_throw_hands_the_error_back) {
  Space space = sphere_space(3, Model::Elliptic);
  EcHnsw index(space, HnswParams{});
  fill(index, spiral(40));
  index.set_route_metric(std::make_shared<FailingMetric>());
  std::vector<Vec> queries(64, Vec{0.0, 0.0, 1.0});
  bool thrown = false;
  try {
    index.search_batch(queries, 3, 16, 4);
  } catch (const std::runtime_error& e) {
    thrown = std::string(e.what()) == "no distance here";
  }
  CHECK(thrown);
}

TEST(cov_d_geometry, pruning_by_the_angle_at_the_query) {
  HnswParams params;
  params.prune_mode = PruneAngleMode::EdgeAngle;
  params.min_angle_deg = 20.0;
  params.M = 4;
  params.M_max0 = 8;
  EcHnsw index(sphere_space(3, Model::Elliptic), params);
  fill(index, spiral(200));
  std::string why;
  CHECK_MSG(index.check_invariants(&why), why);
  CHECK_EQ(index.search(Vec{0.0, 1.0, 0.0}, 3).size(), std::size_t{3});
}

TEST(cov_d_geometry, an_index_with_every_entry_removed_compacts_to_nothing) {
  EcHnsw index(sphere_space(3, Model::Elliptic), HnswParams{});
  fill(index, spiral(10));
  for (Label l = 1; l <= 10; ++l) CHECK(index.remove(l));
  CHECK_EQ(index.compact(), std::size_t{10});
  CHECK(index.search(Vec{0.0, 0.0, 1.0}, 3).empty());
  std::string why;
  CHECK_MSG(index.check_invariants(&why), why);
  index.insert(99, Vec{0.0, 0.0, 1.0});
  CHECK_EQ(index.search(Vec{0.0, 0.0, 1.0}, 1)[0].label, Label{99});
}

TEST(cov_d_geometry, a_stale_route_starts_over_from_the_entry_point) {
  EcHnsw index(sphere_space(3, Model::Elliptic), HnswParams{});
  fill(index, spiral(50));
  RouteState stale;
  stale.layer = 0;
  stale.candidates.push_back(Hit{12345, 0.0});  // a label the index does not hold
  const Vec q{0.0, 0.6, 0.8};
  const RouteState refined = index.refine(q, stale, 32);
  const std::vector<Hit> direct = index.search(q, 1, 32);
  CHECK(!refined.candidates.empty());
  CHECK_EQ(refined.candidates[0].label, direct[0].label);
}

TEST(cov_d_geometry, a_radius_search_widens_its_beam_until_the_radius_is_reached) {
  EcHnsw index(sphere_space(3, Model::Elliptic), HnswParams{});
  fill(index, spiral(400));
  const Vec q{0.0, 0.0, 1.0};
  const double radius = 1.0;
  const std::vector<Hit> hits = index.search_radius(q, radius, 16);
  const std::vector<Hit> exact = index.brute_force_radius(q, radius);
  CHECK(hits.size() > 16);
  CHECK(hits.size() <= exact.size());
  CHECK(static_cast<double>(hits.size()) >= 0.8 * static_cast<double>(exact.size()));
  for (const Hit& h : hits) CHECK(h.dist <= radius);
}

TEST(cov_d_geometry, an_arc_needs_endpoints_of_the_space_dimension) {
  EcHnsw index(sphere_space(3, Model::Elliptic), HnswParams{});
  fill(index, spiral(10));
  bool thrown = false;
  try {
    index.search_arc(Vec{1.0, 0.0}, Vec{0.0, 1.0, 0.0}, 4, 2);
  } catch (const std::invalid_argument&) {
    thrown = true;
  }
  CHECK(thrown);
}

TEST(cov_d_geometry, the_marks_of_a_search_start_again_after_sixty_five_thousand_searches) {
  // Each search of a layer takes the next mark of its thread's scratch (16 bits); after
  // 65535 of them the marks are cleared and start again, and the searches stay exact.
  HnswParams params;
  params.max_level = 0;
  EcHnsw index(sphere_space(3, Model::Elliptic), params);
  const std::vector<Vec> points = spiral(8);
  fill(index, points);
  std::size_t right = 0;
  for (std::size_t i = 0; i < 66000; ++i) {
    const std::vector<Hit> hits = index.search(points[i % points.size()], 1, 1);
    right += hits.size() == 1 && hits[0].label == static_cast<Label>(i % points.size() + 1) ? 1 : 0;
  }
  CHECK_EQ(right, std::size_t{66000});
}

TEST(cov_d_geometry, a_saved_index_whose_links_are_not_a_graph_does_not_load) {
  EcHnsw index(sphere_space(3, Model::Elliptic), HnswParams{});
  spacefile::Out node;
  node.u32(0);       // id
  node.u64(7);       // label
  node.i32(0);       // level
  node.u8(0);        // not removed
  node.f64(0.0);     // radius
  node.u32(0);       // no tags
  node.u32(3);       // dim
  node.f64(1.0);
  node.f64(0.0);
  node.f64(0.0);
  node.u32(1);       // one layer
  node.u32(1);       // one link on it
  node.u32(0);       // to itself
  spacefile::In in(node.bytes().data(), node.size());
  index.load_record(spacefile::kNode, in);
  spacefile::Out state;
  state.u32(1);  // entries
  state.u32(0);  // entry point
  state.i32(0);  // top layer
  state.u64(1);  // live
  state.u64(0);  // removed
  for (std::uint64_t word : {1ull, 2ull, 3ull, 4ull}) state.u64(word);
  state.u32(0);  // tags
  spacefile::In in_state(state.bytes().data(), state.size());
  index.load_record(spacefile::kState, in_state);
  std::string message;
  try {
    index.finish_load();
  } catch (const std::runtime_error& e) {
    message = e.what();
  }
  CHECK_MSG(message.find("self loop") != std::string::npos, message);
  (void)kPi;
}

TEST(cov_d_geometry, a_bench_with_more_anchors_than_clusters_places_the_rest_at_random) {
  bench::HnswConfig config;
  config.n = 300;
  config.dim = 8;
  config.queries = 20;
  config.k = 5;
  config.clusters = 2;
  config.anchors = 4;  // two on the centres, two at random
  const bench::HnswResult r = bench::run_hnsw(config);
  CHECK(r.recall_at_k > 0.5);
  CHECK(!bench::describe(config).empty());
  CHECK(!bench::describe(r, config.k).empty());
}

TEST(cov_d_geometry, a_path_integral_takes_an_even_number_of_steps) {
  Space space = sphere_space(3, Model::Elliptic);
  // Simpson's rule needs an even count of steps: an odd one is raised by one, none is one.
  CHECK_EQ(PathIntegralConformalMetric(&space, 8).steps(), std::size_t{8});
  CHECK_EQ(PathIntegralConformalMetric(&space, 7).steps(), std::size_t{8});
  CHECK_EQ(PathIntegralConformalMetric(&space, 0).steps(), std::size_t{1});
  CHECK_EQ(PathIntegralConformalMetric(&space).steps(), std::size_t{32});
}
