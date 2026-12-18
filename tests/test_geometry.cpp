// Geometry and EC-HNSW tests (specification sections 2 and 7.3).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <unordered_set>

#include "conforma/bench.hpp"
#include "conforma/geometry.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {
constexpr double kPi = 3.14159265358979323846;

Manifold manifold(std::size_t dim, Model model, double kappa = 1.0) {
  Manifold m;
  m.dim = dim;
  m.model = model;
  m.kappa = kappa;
  return m;
}

/// Point on the unit 2-sphere at polar angle `theta` from the north pole,
/// azimuth `phi`.
Vec polar(double theta, double phi) {
  return Vec{std::sin(theta) * std::cos(phi), std::sin(theta) * std::sin(phi), std::cos(theta)};
}

Space test_space(std::size_t dim, Model model) {
  Space s;
  s.manifold = manifold(dim, model);
  return s;
}

double recall(const std::vector<Hit>& approx, const std::vector<Hit>& exact) {
  std::unordered_set<Label> truth;
  for (const Hit& h : exact) truth.insert(h.label);
  double found = 0.0;
  for (const Hit& h : approx) found += truth.count(h.label) != 0 ? 1.0 : 0.0;
  return exact.empty() ? 1.0 : found / static_cast<double>(exact.size());
}

struct Fixture {
  std::vector<Vec> data;
  std::vector<Vec> queries;
  std::unique_ptr<EcHnsw> index;
};

Fixture build(std::size_t n, std::size_t dim, Model model, std::uint64_t seed, HnswParams params = {},
              bool with_field = true) {
  Fixture f;
  std::vector<Vec> centres;
  f.data = bench::make_dataset(n, dim, 12, 0.35, seed, &centres);
  f.queries = bench::make_dataset(100, dim, 12, 0.35, seed + 1000);
  Space space = test_space(dim, model);
  if (with_field) {
    space.field.add_anchor(Anchor{centres[0], 1.5, 0.4});
    space.field.add_anchor(Anchor{centres[1], -0.4, 0.3});
  }
  params.seed = seed;
  f.index = std::make_unique<EcHnsw>(space, params);
  for (std::size_t i = 0; i < f.data.size(); ++i) f.index->insert(static_cast<Label>(i), f.data[i]);
  return f;
}

double mean_recall(const Fixture& f, std::size_t k, std::size_t ef) {
  double sum = 0.0;
  for (const Vec& q : f.queries) sum += recall(f.index->search(q, k, ef), f.index->brute_force(q, k));
  return sum / static_cast<double>(f.queries.size());
}
}  // namespace

// --- manifold math -----------------------------------------------------------

TEST(geometry, normalize_guards_zero_tiny_and_nan) {
  bool fallback = false;
  Vec z = normalize(Vec{0.0, 0.0, 0.0}, &fallback);
  CHECK(fallback);
  CHECK(z == (Vec{1.0, 0.0, 0.0}));
  Vec tiny = normalize(Vec{1e-200, 0.0, 1e-200}, &fallback);
  CHECK(fallback);
  CHECK(tiny == (Vec{1.0, 0.0, 0.0}));
  Vec nan = normalize(Vec{std::numeric_limits<double>::quiet_NaN(), 1.0}, &fallback);
  CHECK(fallback);
  CHECK(nan == (Vec{1.0, 0.0}));
  Vec ok = normalize(Vec{3.0, 4.0}, &fallback);
  CHECK(!fallback);
  CHECK_NEAR(ok[0], 0.6, 1e-15);
  CHECK_NEAR(ok[1], 0.8, 1e-15);
  CHECK_NEAR(norm(ok), 1.0, 1e-15);
}

TEST(geometry, acos_argument_is_clamped) {
  const Manifold m = manifold(2, Model::Spherical);
  // Not unit vectors: the inner product is 1.21 and -1.21; without the clamp
  // acos would return NaN.
  const Vec u{1.1, 0.0};
  const Vec v{-1.1, 0.0};
  CHECK_NEAR(m.geodesic(u, u), 0.0, 0.0);
  CHECK_NEAR(m.geodesic(u, v), kPi, 1e-15);
  CHECK(std::isfinite(m.geodesic(u, v)));
}

TEST(geometry, elliptic_antipodal_equivalence_versus_spherical) {
  const Manifold elliptic = manifold(3, Model::Elliptic);
  const Manifold spherical = manifold(3, Model::Spherical);
  const Vec u = normalize(Vec{0.3, -0.5, 0.8});
  const Vec minus_u{-u[0], -u[1], -u[2]};
  // sqrt(2 * 2^-53): the rounding of |<u,-u>| can leave it one ulp below 1.
  CHECK_NEAR(elliptic.geodesic(u, minus_u), 0.0, 1.5e-8);
  CHECK_NEAR(spherical.geodesic(u, minus_u), kPi, 1e-7);
  CHECK(elliptic.same_point(u, minus_u));
  CHECK(!spherical.same_point(u, minus_u));
  // An arbitrary pair: the elliptic distance is min(theta, pi - theta).
  const Vec v = normalize(Vec{-0.9, 0.1, -0.2});
  const double theta = spherical.geodesic(u, v);
  CHECK(theta > kPi / 2);
  CHECK_NEAR(elliptic.geodesic(u, v), kPi - theta, 1e-12);
  CHECK_NEAR(elliptic.geodesic(u, v), elliptic.geodesic(minus_u, v), 1e-15);
  CHECK_NEAR(elliptic.diameter(), kPi / 2, 1e-15);
  CHECK_NEAR(spherical.diameter(), kPi, 1e-15);
}

TEST(geometry, geodesic_scales_with_curvature_radius) {
  const Vec x{1.0, 0.0, 0.0};
  const Vec y{0.0, 1.0, 0.0};
  CHECK_NEAR(manifold(3, Model::Spherical, 1.0).geodesic(x, y), kPi / 2, 1e-15);
  CHECK_NEAR(manifold(3, Model::Spherical, 4.0).geodesic(x, y), kPi / 4, 1e-15);   // R = 1/2
  CHECK_NEAR(manifold(3, Model::Spherical, 0.25).geodesic(x, y), kPi, 1e-15);      // R = 2
  CHECK_NEAR(manifold(3, Model::Spherical, 4.0).radius(), 0.5, 1e-15);
}

// --- conformal field -----------------------------------------------------------

TEST(geometry, omega_field_values_clamp_and_zoom) {
  Space s = test_space(3, Model::Spherical);
  const Vec north{0.0, 0.0, 1.0};
  const Vec equator{1.0, 0.0, 0.0};
  CHECK_NEAR(s.omega(north), 1.0, 0.0);
  s.field.add_anchor(Anchor{north, 2.0, 0.3});
  CHECK_NEAR(s.omega(north), 3.0, 1e-15);  // Omega_0 + w at the anchor
  const double d = kPi / 2;
  CHECK_NEAR(s.omega(equator), 1.0 + 2.0 * std::exp(-(d * d) / (2 * 0.3 * 0.3)), 1e-15);
  CHECK(s.omega(polar(0.2, 0.0)) > s.omega(polar(0.4, 0.0)));  // decays away from the anchor
  // A strongly negative anchor would make the sum negative: clamped to 1e-6.
  s.field.add_anchor(Anchor{equator, -50.0, 0.2});
  CHECK_NEAR(s.omega(equator), kOmegaFloor, 0.0);
  CHECK(s.omega(north) > 0.0);
  // Uniform zoom multiplies the field.
  Space z = test_space(3, Model::Spherical);
  z.field.add_anchor(Anchor{north, 2.0, 0.3});
  const double before = z.omega(polar(0.25, 1.0));
  z.field.set_zoom(2.5);
  CHECK_NEAR(z.omega(polar(0.25, 1.0)), 2.5 * before, 1e-12);
}

TEST(geometry, conformal_distance_is_midpoint_rule_and_scales_with_omega) {
  Space s = test_space(3, Model::Spherical);
  const Vec u = polar(0.1, 0.0);
  const Vec v = polar(0.5, 0.3);
  const double base = s.geodesic(u, v);
  CHECK_NEAR(s.conformal(u, v), base, 1e-15);  // Omega == 1 everywhere
  s.field.add_anchor(Anchor{Vec{0.0, 0.0, 1.0}, 2.0, 0.3});
  CHECK_NEAR(s.conformal(u, v), 0.5 * (s.omega(u) + s.omega(v)) * base, 1e-15);
  CHECK_NEAR(s.conformal(u, v), s.conformal(v, u), 0.0);
  CHECK(s.conformal(u, v) > base);  // Omega > Omega_0 stretches distances
  Space c = test_space(3, Model::Spherical);
  c.field.add_anchor(Anchor{Vec{0.0, 0.0, 1.0}, -0.5, 0.6});
  CHECK(c.conformal(u, v) < base);  // Omega < Omega_0 compresses them
  MidpointConformalMetric metric(&s);
  CHECK(!metric.is_metric());
  CHECK_NEAR(metric.distance(u, v), s.conformal(u, v), 0.0);
  CHECK_NEAR(metric.distance_cached(u, s.omega(u), v, s.omega(v)), s.conformal(u, v), 1e-15);
}

TEST(geometry, conformal_distance_violates_triangle_inequality) {
  // u, m, v on one meridian, 0.5 rad apart; Omega is 3 at u and v and about 1 at m.
  Space s = test_space(3, Model::Spherical);
  const Vec u = polar(0.5, 0.0);
  const Vec m = polar(1.0, 0.0);
  const Vec v = polar(1.5, 0.0);
  s.field.add_anchor(Anchor{u, 2.0, 0.1});
  s.field.add_anchor(Anchor{v, 2.0, 0.1});
  const double direct = s.conformal(u, v);
  const double via_m = s.conformal(u, m) + s.conformal(m, v);
  std::printf("    d_EC(u,v)=%.6f  d_EC(u,m)+d_EC(m,v)=%.6f  Omega(u)=%.6f Omega(m)=%.6f Omega(v)=%.6f\n",
              direct, via_m, s.omega(u), s.omega(m), s.omega(v));
  CHECK_NEAR(direct, 3.0, 1e-6);  // (3 + 3)/2 * 1.0
  CHECK_NEAR(via_m, 2.0, 1e-4);   // 2 * (3 + 1)/2 * 0.5
  CHECK(direct > via_m + 0.9);    // the triangle inequality fails by about 1
  // The base geodesic distance is a metric: equality on a geodesic.
  CHECK_NEAR(s.geodesic(u, v), s.geodesic(u, m) + s.geodesic(m, v), 1e-12);
}

TEST(geometry, path_integral_metric_matches_and_refines_midpoint) {
  Space s = test_space(3, Model::Spherical);
  const Vec u = polar(0.5, 0.0);
  const Vec v = polar(1.5, 0.0);
  const PathIntegralConformalMetric uniform(&s, 16);
  CHECK_NEAR(uniform.distance(u, v), s.geodesic(u, v), 1e-12);  // Omega == 1
  // A bump half-way between u and v: invisible to the midpoint rule.
  s.field.add_anchor(Anchor{polar(1.0, 0.0), 2.0, 0.15});
  const PathIntegralConformalMetric one_step(&s, 1);
  const PathIntegralConformalMetric coarse(&s, 64);
  const PathIntegralConformalMetric fine(&s, 256);
  CHECK_NEAR(one_step.distance(u, v), s.conformal(u, v), 1e-15);  // trapezoid == midpoint formula
  // Closed form: 1.0 + 2 * integral of exp(-x^2 / (2*0.15^2)) over [-0.5, 0.5]
  const double exact = 1.0 + 2.0 * 0.15 * std::sqrt(2.0 * kPi) * std::erf(0.5 / (0.15 * std::sqrt(2.0)));
  CHECK_NEAR(fine.distance(u, v), exact, 1e-7);
  CHECK_NEAR(coarse.distance(u, v), fine.distance(u, v), 1e-5);
  CHECK(fine.distance(u, v) > s.conformal(u, v) + 0.5);
  // Elliptic model: the integral runs along the short arc to the representative.
  Space e = test_space(3, Model::Elliptic);
  const PathIntegralConformalMetric em(&e, 8);
  const Vec far = polar(2.5, 0.0);
  CHECK_NEAR(em.distance(polar(0.0, 0.0), far), kPi - 2.5, 1e-12);
}

TEST(geometry, conformal_rescaling_preserves_angles) {
  Space s = test_space(3, Model::Spherical);
  const Vec b = polar(0.7, 0.2);
  const Vec a = polar(0.7001, 0.2);       // tiny step along the meridian
  const Vec c = polar(0.7, 0.2 + 0.0002); // tiny step along the parallel
  const double angle_before = s.manifold.vertex_angle(a, b, c);
  const double ratio_before = s.conformal(b, a) / s.conformal(b, c);
  s.field.add_anchor(Anchor{polar(0.6, 0.1), 3.0, 0.5});
  s.field.set_zoom(1.7);
  const double angle_after = s.manifold.vertex_angle(a, b, c);
  const double ratio_after = s.conformal(b, a) / s.conformal(b, c);
  CHECK_NEAR(angle_before, kPi / 2, 1e-3);
  CHECK_NEAR(angle_after, angle_before, 0.0);
  // Locally the rescaling is uniform: both short sides grow by the same
  // factor Omega(b) (to first order), so the shape of the triangle is kept.
  CHECK(s.conformal(b, a) > 1.5 * s.geodesic(b, a));
  CHECK_NEAR(ratio_after, ratio_before, 1e-3 * ratio_before);
}

TEST(geometry, dynamic_anchor_updates_and_online_adaptation) {
  Space s = test_space(3, Model::Spherical);
  const Vec p = polar(0.4, 0.5);
  const std::size_t idx = s.field.add_anchor(Anchor{p, 1.0, 0.3});
  const std::uint64_t v0 = s.field.version();
  CHECK_NEAR(s.omega(p), 2.0, 1e-15);
  CHECK(s.field.update_anchor(idx, 0.25, 0.3));
  CHECK_NEAR(s.omega(p), 1.25, 1e-15);
  CHECK(s.field.version() > v0);
  CHECK(s.field.move_anchor(idx, polar(2.0, 0.5)));
  CHECK(s.omega(p) < 1.01);
  CHECK(!s.field.update_anchor(7, 1.0, 1.0));
  CHECK(!s.field.update_anchor(idx, 1.0, 0.0));
  CHECK(s.field.remove_anchor(idx));
  CHECK_NEAR(s.omega(p), 1.0, 0.0);
  CHECK_THROWS(s.field.add_anchor(Anchor{p, 1.0, -1.0}));
  // Online adaptation: no anchor nearby, so the first step creates one.
  double value = s.field.adapt(s.manifold, p, 2.0, 0.5);
  CHECK_EQ(s.field.anchors().size(), std::size_t{1});
  CHECK_NEAR(value, 1.5, 1e-12);
  for (int i = 0; i < 40; ++i) value = s.field.adapt(s.manifold, p, 2.0, 0.5);
  CHECK_NEAR(value, 2.0, 1e-9);
  CHECK_EQ(s.field.anchors().size(), std::size_t{1});
  // Adapting downward compresses.
  for (int i = 0; i < 60; ++i) value = s.field.adapt(s.manifold, p, 0.5, 0.5);
  CHECK_NEAR(value, 0.5, 1e-9);
}

// --- level sampling and pruning ---------------------------------------------------

TEST(hnsw, level_sampling_follows_the_conformal_formula) {
  const std::size_t M = 16;
  const int n = 200000;
  const auto fraction_above_zero = [&](double ratio, double alpha) {
    Rng rng(123);
    int above = 0;
    for (int i = 0; i < n; ++i) above += sample_level(rng, M, ratio, alpha, 24) >= 1 ? 1 : 0;
    return static_cast<double>(above) / n;
  };
  // P(l >= 1) = M^(-1/boost), boost = clamp(ratio, 0.5, 2)^alpha.
  CHECK_NEAR(fraction_above_zero(1.0, 1.0), 1.0 / 16.0, 0.003);
  CHECK_NEAR(fraction_above_zero(2.0, 1.0), 0.25, 0.004);            // 16^(-1/2)
  CHECK_NEAR(fraction_above_zero(0.5, 1.0), 1.0 / 256.0, 0.001);     // 16^(-2)
  CHECK_NEAR(fraction_above_zero(100.0, 1.0), 0.25, 0.004);          // ratio clamped to 2
  CHECK_NEAR(fraction_above_zero(0.001, 1.0), 1.0 / 256.0, 0.001);   // ratio clamped to 0.5
  CHECK_NEAR(fraction_above_zero(2.0, 0.0), 1.0 / 16.0, 0.003);      // alpha = 0 disables the boost
  CHECK_NEAR(fraction_above_zero(2.0, 2.0), std::pow(16.0, -0.25), 0.005);
  Rng rng(5);
  for (int i = 0; i < 10000; ++i) {
    const int level = sample_level(rng, 2, 2.0, 2.0, 3);
    CHECK(level >= 0 && level <= 3);
  }
  Rng a(9);
  Rng b(9);
  for (int i = 0; i < 1000; ++i) CHECK_EQ(sample_level(a, M, 1.3, 1.0, 24), sample_level(b, M, 1.3, 1.0, 24));
}

TEST(hnsw, pruning_enforces_conformal_diversity_with_backfill) {
  Space s = test_space(3, Model::Spherical);
  const MidpointConformalMetric metric(&s);
  const Vec q = polar(0.0, 0.0);
  const Vec a = polar(0.10, 0.0);
  const Vec b = polar(0.12, 0.05);     // almost behind a
  const Vec c = polar(0.30, kPi / 2);  // a different direction
  const auto cands = [&]() {
    return std::vector<PruneCandidate>{
        {2, &c, 1.0, s.conformal(q, c)}, {0, &a, 1.0, s.conformal(q, a)}, {1, &b, 1.0, s.conformal(q, b)}};
  };
  PruneParams p;
  std::vector<std::uint32_t> pruned;
  auto kept = prune_neighbors(s.manifold, metric, p, q, 1.0, cands(), 2, &pruned);
  CHECK(kept == (std::vector<std::uint32_t>{0, 2}));  // b is redundant next to a
  CHECK(pruned == (std::vector<std::uint32_t>{1}));
  kept = prune_neighbors(s.manifold, metric, p, q, 1.0, cands(), 3, &pruned);
  CHECK(kept == (std::vector<std::uint32_t>{0, 2, 1}));  // degree < cap: backfilled
  p.backfill = false;
  kept = prune_neighbors(s.manifold, metric, p, q, 1.0, cands(), 3, &pruned);
  CHECK(kept == (std::vector<std::uint32_t>{0, 2}));
  // gamma scales the threshold tau = gamma * Omega(q)/Omega(e): 0 disables the rule.
  p.gamma = 0.0;
  kept = prune_neighbors(s.manifold, metric, p, q, 1.0, cands(), 2, &pruned);
  CHECK(kept == (std::vector<std::uint32_t>{0, 1}));
  CHECK(pruned.empty());
  // tau(q, e) = Omega(q)/Omega(e): a candidate in a much finer region (large
  // Omega(e)) has a small threshold and survives. d(b, a) is about 0.02 and
  // d(q, b) = 0.12, so b is pruned at tau = 1 and kept at tau = 0.1.
  p.gamma = 1.0;
  std::vector<PruneCandidate> fine{{0, &a, 1.0, 0.10}, {1, &b, 10.0, 0.12}, {2, &c, 1.0, 0.30}};
  const GeodesicMetric geodesic(s.manifold);
  kept = prune_neighbors(s.manifold, geodesic, p, q, 1.0, fine, 2, &pruned);
  CHECK(kept == (std::vector<std::uint32_t>{0, 1}));
}

TEST(hnsw, pruning_enforces_minimum_angular_separation) {
  Space s = test_space(3, Model::Spherical);
  const GeodesicMetric metric(s.manifold);
  const Vec q = polar(0.0, 0.0);
  const Vec a = polar(0.10, 0.0);
  const Vec near_a = polar(0.11, 0.02);   // 1 degree from a as a point
  const Vec beyond_a = polar(0.50, 0.02); // 23 degrees from a, same direction from q
  const Vec side = polar(0.30, kPi / 2);
  PruneParams p;
  p.gamma = 0.0;  // isolate the angular rule
  p.backfill = false;
  p.theta_min = 10.0 * kPi / 180.0;
  const std::vector<PruneCandidate> cands{{0, &a, 1.0, 0.10}, {1, &near_a, 1.0, 0.11},
                                          {2, &side, 1.0, 0.30}, {3, &beyond_a, 1.0, 0.50}};
  std::vector<std::uint32_t> pruned;
  p.mode = PruneAngleMode::PointSeparation;
  auto kept = prune_neighbors(s.manifold, metric, p, q, 1.0, cands, 8, &pruned);
  CHECK(kept == (std::vector<std::uint32_t>{0, 2, 3}));
  CHECK(pruned == (std::vector<std::uint32_t>{1}));
  p.mode = PruneAngleMode::EdgeAngle;  // collinear edges from q are rejected too
  kept = prune_neighbors(s.manifold, metric, p, q, 1.0, cands, 8, &pruned);
  CHECK(kept == (std::vector<std::uint32_t>{0, 2}));
  CHECK(pruned == (std::vector<std::uint32_t>{1, 3}));
  p.theta_min = 0.0;
  kept = prune_neighbors(s.manifold, metric, p, q, 1.0, cands, 8, &pruned);
  CHECK_EQ(kept.size(), std::size_t{4});
  // Elliptic separation: the antipode of a is the same point as a.
  Space e = test_space(3, Model::Elliptic);
  const GeodesicMetric em(e.manifold);
  const Vec anti_a{-a[0], -a[1], -a[2]};
  p.theta_min = 10.0 * kPi / 180.0;
  p.mode = PruneAngleMode::PointSeparation;
  const std::vector<PruneCandidate> ec{{0, &a, 1.0, 0.10}, {1, &anti_a, 1.0, 0.10}, {2, &side, 1.0, 0.30}};
  kept = prune_neighbors(e.manifold, em, p, q, 1.0, ec, 8, &pruned);
  CHECK(kept == (std::vector<std::uint32_t>{0, 2}));
}

// --- the index -------------------------------------------------------------------

TEST(hnsw, builds_a_valid_layered_graph) {
  Fixture f = build(1500, 16, Model::Elliptic, 7);
  std::string why;
  CHECK_MSG(f.index->check_invariants(&why), why);
  const GraphStats g = f.index->graph_stats();
  CHECK_EQ(g.live, std::size_t{1500});
  CHECK(g.max_level >= 1);
  CHECK_EQ(g.nodes_per_layer[0], std::size_t{1500});
  for (std::size_t l = 1; l < g.nodes_per_layer.size(); ++l) CHECK(g.nodes_per_layer[l] < g.nodes_per_layer[l - 1]);
  CHECK(g.edges_per_layer[0] <= 1500 * f.index->params().M_max0);
  CHECK_THROWS(f.index->insert(3, f.data[3]));               // duplicate label
  CHECK_THROWS(f.index->insert(99999, Vec{1.0, 0.0}));       // wrong dimension
}

TEST(hnsw, recall_against_brute_force) {
  Fixture f = build(2000, 16, Model::Elliptic, 11);
  const double r10 = mean_recall(f, 10, 64);
  const double r1 = mean_recall(f, 1, 64);
  std::printf("    n=2000 dim=16 elliptic M=16 M_max=32 efc=200 ef=64 seed=11: recall@10=%.4f recall@1=%.4f\n",
              r10, r1);
  CHECK(r10 >= 0.90);
  CHECK(r1 >= 0.90);
  // A wider beam can only see more candidates.
  CHECK(mean_recall(f, 10, 256) >= r10 - 1e-12);
  // Hits come back sorted and carry the routing distance d_EC.
  const auto hits = f.index->search(f.queries[0], 10, 64);
  CHECK_EQ(hits.size(), std::size_t{10});
  const Vec q = normalize(f.queries[0]);
  for (std::size_t i = 0; i < hits.size(); ++i) {
    if (i > 0) CHECK(hits[i - 1].dist <= hits[i].dist);
    CHECK_NEAR(hits[i].dist, f.index->space().conformal(q, *f.index->vector_of(hits[i].label)), 1e-12);
  }
}

TEST(hnsw, spherical_model_recall) {
  Fixture f = build(2000, 16, Model::Spherical, 13);
  const double r10 = mean_recall(f, 10, 64);
  std::printf("    n=2000 dim=16 spherical M=16 M_max=32 efc=200 ef=64 seed=13: recall@10=%.4f\n", r10);
  CHECK(r10 >= 0.90);
}

TEST(hnsw, elliptic_antipodal_routing) {
  Fixture e = build(800, 8, Model::Elliptic, 21);
  Fixture s = build(800, 8, Model::Spherical, 21);
  int same = 0;
  int differ = 0;
  for (const Vec& q : e.queries) {
    Vec minus_q(q.size());
    for (std::size_t i = 0; i < q.size(); ++i) minus_q[i] = -q[i];
    const auto a = e.index->search(q, 5, 64);
    const auto b = e.index->search(minus_q, 5, 64);
    bool equal = a.size() == b.size();
    for (std::size_t i = 0; equal && i < a.size(); ++i) {
      equal = a[i].label == b[i].label && std::fabs(a[i].dist - b[i].dist) < 1e-9;
    }
    same += equal ? 1 : 0;
    const auto c = s.index->search(q, 5, 64);
    const auto d = s.index->search(minus_q, 5, 64);
    differ += (!c.empty() && !d.empty() && c[0].label != d[0].label) ? 1 : 0;
  }
  CHECK_EQ(same, static_cast<int>(e.queries.size()));    // q and -q are the same query
  CHECK_EQ(differ, static_cast<int>(s.queries.size()));  // on the sphere they are opposite
}

TEST(hnsw, same_seed_same_graph_different_seed_different_levels) {
  Fixture a = build(600, 8, Model::Elliptic, 5);
  Fixture b = build(600, 8, Model::Elliptic, 5);
  bool identical = true;
  for (Label i = 0; i < 600; ++i) {
    identical = identical && a.index->level_of(i) == b.index->level_of(i);
    for (int l = 0; l <= a.index->level_of(i); ++l) {
      identical = identical && a.index->neighbors(i, l) == b.index->neighbors(i, l);
    }
  }
  CHECK(identical);
  // Same data, different sampling seed.
  HnswParams other;
  other.seed = 6;
  EcHnsw c(a.index->space(), other);
  for (std::size_t i = 0; i < a.data.size(); ++i) c.insert(static_cast<Label>(i), a.data[i]);
  int level_differences = 0;
  for (Label i = 0; i < 600; ++i) level_differences += a.index->level_of(i) != c.level_of(i) ? 1 : 0;
  CHECK(level_differences > 0);
}

TEST(hnsw, conformal_field_raises_levels_near_anchors) {
  // Points inside a region with Omega = 2 * Omega_0 get boost 2: P(level >= 1) = M^(-1/2).
  Space s = test_space(8, Model::Elliptic);
  const Vec centre = fallback_unit(8);
  s.field.add_anchor(Anchor{centre, 1.0, 5.0});  // sigma far wider than the space: Omega ~ 2 everywhere
  HnswParams p;
  p.seed = 3;
  EcHnsw boosted(s, p);
  EcHnsw plain(test_space(8, Model::Elliptic), p);
  const auto data = bench::make_dataset(3000, 8, 0, 0.0, 17);
  int up_boosted = 0;
  int up_plain = 0;
  for (std::size_t i = 0; i < data.size(); ++i) {
    up_boosted += boosted.insert(static_cast<Label>(i), data[i]) >= 1 ? 1 : 0;
    up_plain += plain.insert(static_cast<Label>(i), data[i]) >= 1 ? 1 : 0;
  }
  std::printf("    nodes above layer 0: Omega=2*Omega_0 -> %d of 3000, Omega=Omega_0 -> %d of 3000\n", up_boosted,
              up_plain);
  CHECK_NEAR(up_plain / 3000.0, 1.0 / 16.0, 0.02);
  CHECK(up_boosted / 3000.0 > 0.18);  // about 16^(-1/boost) with boost close to 2
  CHECK(up_boosted > 2 * up_plain);
}

TEST(hnsw, update_vec_moves_a_point) {
  Fixture f = build(1000, 8, Model::Elliptic, 31);
  const Vec target = normalize(f.queries[3]);
  const Label moved = 123;
  const auto before = f.index->search(target, 1, 64);
  CHECK(before[0].label != moved);
  Vec nudged = target;
  nudged[0] += 1e-4;
  CHECK(f.index->update_vec(moved, nudged));
  CHECK(!f.index->update_vec(999999, nudged));
  const auto after = f.index->search(target, 1, 64);
  CHECK_EQ(after[0].label, moved);
  CHECK(after[0].dist < before[0].dist);
  std::string why;
  CHECK_MSG(f.index->check_invariants(&why), why);
  // Moving many points keeps the index searchable.
  Rng rng(77);
  for (Label i = 0; i < 200; ++i) {
    Vec v(8);
    for (auto& x : v) x = rng.normal();
    CHECK(f.index->update_vec(i, v));
    f.data[i] = normalize(v);
  }
  CHECK_MSG(f.index->check_invariants(&why), why);
  const double r = mean_recall(f, 10, 64);
  std::printf("    recall@10 after moving 201 of 1000 points: %.4f\n", r);
  CHECK(r >= 0.85);
}

TEST(hnsw, tombstones_repair_and_compaction) {
  Fixture f = build(1200, 8, Model::Elliptic, 41);
  // Remove every third point (including whatever the entry point is).
  std::unordered_set<Label> removed;
  for (Label i = 0; i < 1200; i += 3) {
    CHECK(f.index->remove(i));
    removed.insert(i);
  }
  CHECK(!f.index->remove(0));  // already gone
  CHECK_EQ(f.index->size(), std::size_t{800});
  CHECK_EQ(f.index->tombstones(), std::size_t{400});
  CHECK(!f.index->contains(0));
  CHECK_EQ(f.index->level_of(0), -1);
  std::string why;
  CHECK_MSG(f.index->check_invariants(&why), why);
  // Tombstones are traversed but never returned.
  for (const Vec& q : f.queries) {
    for (const Hit& h : f.index->search(q, 10, 64)) CHECK(removed.count(h.label) == 0);
  }
  const double with_tombstones = mean_recall(f, 10, 64);
  // Repair: no live node points at a tombstone any more.
  const std::size_t rewired = f.index->repair();
  CHECK(rewired > 0);
  for (Label i = 0; i < 1200; ++i) {
    if (removed.count(i) != 0) continue;
    for (int l = 0; l <= f.index->level_of(i); ++l) {
      for (const Label n : f.index->neighbors(i, l)) CHECK(removed.count(n) == 0);
    }
  }
  CHECK_MSG(f.index->check_invariants(&why), why);
  const double repaired = mean_recall(f, 10, 64);
  // Compaction: tombstones are physically gone, labels are stable.
  CHECK_EQ(f.index->compact(), std::size_t{400});
  CHECK_EQ(f.index->tombstones(), std::size_t{0});
  CHECK_EQ(f.index->graph_stats().nodes, std::size_t{800});
  CHECK_MSG(f.index->check_invariants(&why), why);
  CHECK(f.index->contains(1) && f.index->contains(1199));
  CHECK_NEAR(dot(*f.index->vector_of(1), f.data[1]), 1.0, 1e-12);
  const double compacted = mean_recall(f, 10, 64);
  std::printf("    recall@10 with 400 tombstones=%.4f, after repair=%.4f, after compaction=%.4f\n", with_tombstones,
              repaired, compacted);
  CHECK(with_tombstones >= 0.85);
  CHECK(repaired >= 0.85);
  CHECK(compacted >= 0.85);
  // A removed label can be inserted again.
  f.index->insert(0, f.data[0]);
  CHECK(f.index->contains(0));
  const auto hit = f.index->search(f.data[0], 1, 64);
  CHECK_EQ(hit[0].label, Label{0});
  // Deleting everything and starting again works.
  EcHnsw small(test_space(3, Model::Spherical), HnswParams{});
  small.insert(1, polar(0.1, 0.0));
  small.insert(2, polar(0.2, 0.0));
  CHECK(small.remove(1) && small.remove(2));
  CHECK(small.search(polar(0.1, 0.0), 1).empty());
  small.insert(3, polar(0.3, 0.0));
  CHECK_EQ(small.search(polar(0.1, 0.0), 1)[0].label, Label{3});
  CHECK_EQ(small.compact(), std::size_t{2});
  CHECK_MSG(small.check_invariants(&why), why);
  CHECK_EQ(small.search(polar(0.1, 0.0), 1)[0].label, Label{3});
}

TEST(hnsw, hop_refine_and_rerank_stages) {
  Fixture f = build(2000, 16, Model::Elliptic, 51);
  const Vec q = f.queries[5];
  SearchStats stats;
  const int top = f.index->max_level();
  CHECK(top >= 1);
  const RouteState coarse = f.index->descend(q, top, &stats);
  CHECK_EQ(coarse.layer, top);
  CHECK_EQ(coarse.candidates.size(), std::size_t{1});
  CHECK(f.index->level_of(coarse.candidates[0].label) >= top);  // a top-layer representative
  const RouteState mid = f.index->descend(q, 1);
  CHECK(f.index->level_of(mid.candidates[0].label) >= 1);
  CHECK(mid.candidates[0].dist <= coarse.candidates[0].dist + 1e-12);  // lower layers only get closer
  const RouteState fine = f.index->refine(q, mid, 64, &stats);
  CHECK_EQ(fine.layer, 0);
  const auto direct = f.index->search(q, 10, 64);
  for (std::size_t i = 0; i < direct.size(); ++i) CHECK_EQ(fine.candidates[i].label, direct[i].label);
  CHECK(stats.hops > 0 && stats.dist_evals > 0);
  CHECK(!stats.layers.empty());
  CHECK_EQ(stats.layers.back().layer, 0);
  // A target above the top layer leaves every layer to refine().
  const RouteState above = f.index->descend(q, top + 5);
  CHECK_EQ(above.layer, top + 1);
  const RouteState from_above = f.index->refine(q, above, 64);
  CHECK_EQ(from_above.candidates[0].label, direct[0].label);
  // Reranking with the path-integral metric re-scores and re-sorts the beam.
  const PathIntegralConformalMetric exact(&f.index->space(), 32);
  const auto reranked = f.index->search(q, 10, 64, nullptr, &exact);
  CHECK_EQ(reranked.size(), std::size_t{10});
  const Vec qn = normalize(q);
  for (std::size_t i = 0; i < reranked.size(); ++i) {
    if (i > 0) CHECK(reranked[i - 1].dist <= reranked[i].dist);
    CHECK_NEAR(reranked[i].dist, exact.distance(qn, *f.index->vector_of(reranked[i].label)), 1e-12);
  }
}

TEST(hnsw, radius_and_arc_queries) {
  Fixture f = build(1500, 8, Model::Elliptic, 61);
  double recall_sum = 0.0;
  int counted = 0;
  for (std::size_t i = 0; i < 30; ++i) {
    const Vec& q = f.queries[i];
    const double radius = f.index->brute_force(q, 25).back().dist;  // about 25 points inside
    const auto exact = f.index->brute_force_radius(q, radius);
    const auto approx = f.index->search_radius(q, radius, 32);
    for (const Hit& h : approx) CHECK(h.dist <= radius);  // no false positives
    recall_sum += recall(approx, exact);
    ++counted;
  }
  std::printf("    radius query recall over %d queries: %.4f\n", counted, recall_sum / counted);
  CHECK(recall_sum / counted >= 0.90);
  // Arc query: both endpoints' nearest neighbours are found, and every hit is
  // close to some sample of the arc.
  const Vec a = f.data[10];
  const Vec b = f.data[20];
  const auto arc = f.index->search_arc(a, b, 8, 5);
  std::unordered_set<Label> labels;
  for (const Hit& h : arc) labels.insert(h.label);
  CHECK(labels.count(10) != 0);
  CHECK(labels.count(20) != 0);
  CHECK(arc.size() >= 5);
  for (std::size_t i = 1; i < arc.size(); ++i) CHECK(arc[i - 1].dist <= arc[i].dist);
}

TEST(hnsw, field_change_and_custom_route_metric) {
  Fixture f = build(800, 8, Model::Elliptic, 71, HnswParams{}, false);
  const Vec q = normalize(f.queries[1]);
  const auto before = f.index->search(q, 5, 64);
  CHECK_NEAR(before[0].dist, f.index->space().geodesic(q, *f.index->vector_of(before[0].label)), 1e-12);
  ConformalField zoomed = f.index->space().field;
  zoomed.set_zoom(3.0);
  f.index->set_field(zoomed);
  const auto after = f.index->search(q, 5, 64);
  for (std::size_t i = 0; i < 5; ++i) {
    CHECK_EQ(after[i].label, before[i].label);          // a uniform zoom keeps the order
    CHECK_NEAR(after[i].dist, 3.0 * before[i].dist, 1e-12);
  }
  CHECK(f.index->search_radius(q, before[4].dist).size() < 5);  // the same radius now holds fewer points
  // Any IDistanceMetric can route. With the geodesic metric the zoom is ignored.
  f.index->set_route_metric(std::make_shared<GeodesicMetric>(f.index->space().manifold));
  const auto geo = f.index->search(q, 5, 64);
  for (std::size_t i = 0; i < 5; ++i) CHECK_NEAR(geo[i].dist, before[i].dist, 1e-12);
  CHECK(f.index->route_metric().is_metric());
}

TEST(hnsw, min_angle_pruning_in_the_index) {
  HnswParams p;
  p.min_angle_deg = 8.0;
  p.backfill = false;
  Fixture f = build(1200, 8, Model::Elliptic, 81, p);
  std::string why;
  CHECK_MSG(f.index->check_invariants(&why), why);
  // Lists written by select() respect the separation; verify it on the lists
  // of the most recently inserted nodes (later inserts cannot have appended
  // un-pruned back edges to them beyond the cap-triggered reselect).
  const Manifold& m = f.index->space().manifold;
  const double theta_min = 8.0 * kPi / 180.0;
  const Label last = 1199;
  const auto nbrs = f.index->neighbors(last, 0);
  CHECK(!nbrs.empty());
  for (std::size_t i = 0; i < nbrs.size(); ++i) {
    for (std::size_t j = i + 1; j < nbrs.size(); ++j) {
      CHECK(m.angle(*f.index->vector_of(nbrs[i]), *f.index->vector_of(nbrs[j])) >= theta_min - 1e-12);
    }
  }
  const double r = mean_recall(f, 10, 64);
  std::printf("    recall@10 with min_angle_deg=8, no backfill: %.4f\n", r);
  CHECK(r >= 0.80);
}

TEST(hnsw, kernel_dot_matches_reference) {
  Rng rng(3);
  for (std::size_t n : {std::size_t{0}, std::size_t{1}, std::size_t{3}, std::size_t{4}, std::size_t{7},
                        std::size_t{8}, std::size_t{9}, std::size_t{31}, std::size_t{64}, std::size_t{257}}) {
    Vec a(n);
    Vec b(n);
    long double ref = 0.0L;
    for (std::size_t i = 0; i < n; ++i) {
      a[i] = rng.normal();
      b[i] = rng.normal();
      ref += static_cast<long double>(a[i]) * static_cast<long double>(b[i]);
    }
    CHECK_NEAR(kernels::dot(a.data(), b.data(), n), static_cast<double>(ref), 1e-12 * (1.0 + static_cast<double>(n)));
  }
  std::printf("    dot kernel: %s\n", kernels::backend_name());
}

// --- benchmark (only with --bench) -------------------------------------------------

BENCH(ec_hnsw_recall_hops_latency) {
  bench::HnswConfig config;
  for (const Model model : {Model::Elliptic, Model::Spherical}) {
    config.model = model;
    const bench::HnswResult r = bench::run_hnsw(config);
    std::printf("    config: %s\n    result: %s\n", bench::describe(config).c_str(),
                bench::describe(r, config.k).c_str());
  }
}
