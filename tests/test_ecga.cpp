// Math part three: the operations on one value of math.h (ABS, SQRT, EXP, ACOS, ASIN), the
// elliptic geometry as batches of fused kernels (d_E, Omega, d_EC, the index), and elliptic
// conformal geometric algebra (src/ecga.cpp) in C++ and in the language.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "conforma/common.hpp"
#include "conforma/ecga.hpp"
#include "conforma/ecga_ops.hpp"
#include "conforma/engine.hpp"
#include "conforma/geometry.hpp"
#include "conforma/math.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

constexpr double kPi = 3.14159265358979323846;

bool same_bits(double a, double b) { return std::memcmp(&a, &b, sizeof a) == 0; }

Vec unit(std::size_t dim, Rng& rng) {
  Vec v(dim);
  for (double& x : v) x = rng.normal();
  return normalize(v);
}

struct Sink {
  SpinWord word;
  std::vector<std::string> lines;
};

struct Run {
  bool ok = false;
  std::vector<std::string> lines;
  std::vector<Diagnostic> diagnostics;
  std::string errors() const {
    std::string out;
    for (const Diagnostic& d : diagnostics) out += d.code + " line " + std::to_string(d.span.line) + ": " + d.message + "\n";
    return out;
  }
};

Run run(const std::string& source) {
  Sink sink;
  Run out;
  {
    EngineOptions options;
    options.out = [&sink](std::string_view line) {
      const SpinHold hold(sink.word);
      sink.lines.emplace_back(line);
    };
    Engine engine(std::move(options));
    out.ok = engine.run(source, out.diagnostics);
  }
  out.lines = sink.lines;
  return out;
}

Run run_ok(const std::string& source) {
  Run out = run(source);
  CHECK_MSG(out.ok, "the program failed:\n" << out.errors());
  return out;
}

/// A backend that counts what it is offered and hands every kernel back to the CPU.
std::atomic<int> declined{0};
int decline(void*, const conforma_math_kernel*, double*) {
  declined.fetch_add(1);
  return 0;
}

const math::Backend* declining() {
  static const bool done = [] {
    const conforma_math_vtable vtable{&decline};
    return conforma_register_math("declines_for_tests", &vtable, nullptr) == 1;
  }();
  CHECK(done);
  bool known = false;
  return math::find_backend("declines_for_tests", &known);
}

Vec coords(std::size_t n, std::initializer_list<std::pair<std::size_t, double>> at) {
  Vec v(std::size_t{1} << (n + 2), 0.0);
  for (const auto& [i, x] : at) v[i] = x;
  return v;
}

double scalar_of(const Vec& v) { return v.empty() ? 0.0 : v[0]; }

bool near_all(const Vec& a, const Vec& b, double tol) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (!(std::fabs(a[i] - b[i]) <= tol)) return false;
  }
  return true;
}

}  // namespace

// --- the operations on one value of math.h -------------------------------------------------------

TEST(ecga, the_operations_on_one_value_give_the_digits_of_the_compiled_loop) {
  const std::vector<double> x = {-2.5, -1.0, -0.75, -0.0, 0.0, 0.3, 0.999, 1.0, 1.5, 4.0, 1e-300};
  for (const std::uint8_t op : {std::uint8_t{CONFORMA_MATH_ABS}, std::uint8_t{CONFORMA_MATH_SQRT}, std::uint8_t{CONFORMA_MATH_EXP},
                                std::uint8_t{CONFORMA_MATH_ACOS}, std::uint8_t{CONFORMA_MATH_ASIN}}) {
    const std::uint8_t code[] = {CONFORMA_MATH_INPUT, 0, op};
    const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, x.data(), nullptr}};
    const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 1, nullptr, 0, x.size(), 1, 1};
    CHECK_EQ(math::check(k), std::string());
    std::vector<double> described(x.size());
    CHECK_EQ(conforma_math_cpu(&k, described.data()), 1);
    for (std::size_t i = 0; i < x.size(); ++i) {
      const double want = math::apply(op, x[i]);
      CHECK_MSG(same_bits(described[i], want) || (std::isnan(described[i]) && std::isnan(want)),
                "op " << int(op) << " of " << x[i] << ": " << described[i] << " vs " << want);
    }
  }
  // ACOS and ASIN clip to [-1, 1]; a NaN stays NaN; the rest are the C library's.
  CHECK(same_bits(math::apply(CONFORMA_MATH_ACOS, 1.5), 0.0));
  CHECK(same_bits(math::apply(CONFORMA_MATH_ACOS, -2.0), std::acos(-1.0)));
  CHECK(same_bits(math::apply(CONFORMA_MATH_ASIN, 7.0), std::asin(1.0)));
  CHECK(std::isnan(math::apply(CONFORMA_MATH_ACOS, std::numeric_limits<double>::quiet_NaN())));
  CHECK(same_bits(math::apply(CONFORMA_MATH_EXP, 0.5), std::exp(0.5)));
  CHECK(same_bits(math::apply(CONFORMA_MATH_ABS, -0.0), 0.0));
}

TEST(ecga, an_operation_on_one_value_inside_a_sum_and_on_a_scalar) {
  // sqrt(|x_i|) summed over 9000 items (three blocks), and exp of a scalar on every item.
  std::vector<double> x(9000);
  Rng rng(7);
  for (double& v : x) v = rng.normal();
  const double s[] = {0.25};
  const std::uint8_t code[] = {CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_ABS, CONFORMA_MATH_SQRT, CONFORMA_MATH_SCALAR, 0, CONFORMA_MATH_EXP,
                               CONFORMA_MATH_MUL};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, x.data(), nullptr}};
  const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 1, s, 1, x.size(), 1, 1};
  double described = 0.0;
  CHECK_EQ(conforma_math_cpu(&k, &described), 1);
  const double compiled = math::sum(x.size(), [&](std::size_t i) { return std::sqrt(std::fabs(x[i])) * std::exp(0.25); }, math::OneThread{});
  CHECK(same_bits(described, compiled));
}

TEST(ecga, a_description_with_an_operation_on_nothing_is_refused) {
  const std::uint8_t code[] = {CONFORMA_MATH_EXP};
  const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, nullptr, 0, nullptr, 0, 0, 1, 1};
  CHECK(math::check(k).find("takes a value where there is none") != std::string::npos);
  const std::uint8_t unknown[] = {CONFORMA_MATH_SCALAR, 0, 13};
  const double s[] = {1.0};
  const conforma_math_kernel k2{CONFORMA_MATH_MAP, unknown, sizeof unknown, nullptr, 0, s, 1, 0, 1, 1};
  CHECK(math::check(k2).find("is not one of math.h") != std::string::npos);
}

TEST(ecga, elementwise_math_on_a_vector_in_the_language) {
  const Run out = run_ok("let v = [-1.0, 4.0, 0.25];\n"
                         "print(abs(v), sqrt(abs(v)) * 2.0, exp(v * 0.0));\n"
                         "let c = [1.5, -2.0, 0.0, 0.5];\n"
                         "print(acos(c), asin(c));\n"
                         "print(abs(3), abs(-2.5), sqrt(16.0));\n");
  CHECK_EQ(out.lines.size(), 3u);
  if (out.lines.size() != 3) return;
  CHECK_EQ(out.lines[0], std::string("[1, 4, 0.25] [2, 4, 1] [1, 1, 1]"));
  CHECK_EQ(out.lines[1], std::string("[0, 3.14159, 1.5708, 1.0472] [1.5708, -1.5708, 0, 0.523599]"));
  CHECK_EQ(out.lines[2], std::string("3 2.5 4"));
}

TEST(ecga, elementwise_math_of_a_vector_is_offered_to_the_backend_as_one_kernel) {
  (void)declining();
  const int before = declined.load();
  // sqrt(abs(a - b) * 4.0) over two Vecs: one map kernel with SUB, ABS, MUL and SQRT in it.
  const Run out = run_ok("math { backend: declines_for_tests }\n"
                         "let a = [0.5, 1.0];\n"
                         "let b = [4.5, -1.0];\n"
                         "print(sqrt(abs(a - b) * 4.0), exp(a * 0.0));\n");
  CHECK_EQ(declined.load() - before, 2);
  CHECK_EQ(out.lines.size(), 1u);
  if (!out.lines.empty()) CHECK_EQ(out.lines[0], std::string("[4, 2.82843] [1, 1]"));
}

TEST(ecga, elementwise_math_needs_a_number_or_a_vector) {
  const Run out = run("print(sqrt(\"x\"));\n");
  CHECK(!out.ok);
  CHECK(out.errors().find("needs a number or an angle, or a Vec,") != std::string::npos);
}

// --- the elliptic geometry as batches of kernels -------------------------------------------------

TEST(ecga, a_batch_of_geodesics_is_the_geodesic_of_each_pair) {
  for (const Model model : {Model::Elliptic, Model::Spherical}) {
    Manifold m;
    m.dim = 24;
    m.kappa = 2.5;
    m.model = model;
    Rng rng(11);
    const Vec u = unit(m.dim, rng);
    std::vector<Vec> points;
    for (int i = 0; i < 40; ++i) points.push_back(unit(m.dim, rng));
    // Near pairs (taken from the chord), the point itself, its antipode and a near antipode.
    Vec close = u;
    close[0] += 1e-4;
    points.push_back(normalize(close));
    points.push_back(u);
    Vec minus = u;
    for (double& x : minus) x = -x;
    points.push_back(minus);
    Vec near_minus = minus;
    near_minus[1] += 2e-3;
    points.push_back(normalize(near_minus));
    std::vector<const Vec*> ptrs;
    for (const Vec& p : points) ptrs.push_back(&p);
    std::vector<double> batch(points.size());
    m.geodesics(u, ptrs.data(), ptrs.size(), batch.data());
    std::vector<double> angles(points.size());
    m.angles(u, ptrs.data(), ptrs.size(), angles.data());
    for (std::size_t r = 0; r < points.size(); ++r) {
      CHECK(same_bits(batch[r], m.geodesic(u, points[r])));
      CHECK(same_bits(angles[r], m.angle(u, points[r])));
    }
    CHECK(same_bits(batch[points.size() - 3], 0.0));  // the point itself
    if (model == Model::Elliptic) {
      CHECK(same_bits(batch[points.size() - 2], 0.0));  // its antipode is the same point
    } else {
      CHECK_NEAR(batch[points.size() - 2], kPi / std::sqrt(2.5), 1e-15);
    }
    // Away from the chord the angle is acos of the dot product, as before.
    const double d = dot(u, points[0]);
    CHECK(same_bits(angles[0], std::acos(model == Model::Elliptic ? std::fabs(d) : d)));
    CHECK(same_bits(batch[0], (1.0 / std::sqrt(2.5)) * std::acos(model == Model::Elliptic ? std::fabs(d) : d)));
  }
}

TEST(ecga, the_conformal_field_is_a_sum_kernel_over_its_anchors) {
  Space space;
  space.manifold.dim = 8;
  space.manifold.model = Model::Elliptic;
  space.field = ConformalField(0.75);
  Rng rng(3);
  for (int k = 0; k < 11; ++k) space.field.add_anchor(Anchor{unit(8, rng), 0.3 * (k + 1) - 1.2, 0.2 + 0.05 * k});
  const Vec u = unit(8, rng);
  // omega0 + the sum, in the order of math.h, of w_k exp(-d_k^2 / (2 sigma_k^2)).
  std::vector<double> terms;
  for (const Anchor& a : space.field.anchors()) {
    const double d = space.manifold.geodesic(u, a.a);
    terms.push_back(a.w * std::exp(-(d * d) / (2.0 * a.sigma * a.sigma)));
  }
  const double total = math::sum(terms.size(), [&](std::size_t i) { return terms[i]; }, math::OneThread{});
  const double want = std::max(0.75 + total, kOmegaFloor);
  CHECK(same_bits(space.omega(u), want));
  // One anchor: the order is the one of before (omega0 + its term).
  ConformalField one(1.0);
  one.add_anchor(Anchor{u, 2.0, 0.6});
  CHECK(same_bits(one.omega(space.manifold, u), 1.0 + 2.0 * std::exp(-(0.0) / (2.0 * 0.6 * 0.6))));
}

TEST(ecga, a_batch_of_conformal_distances_is_the_distance_of_each_pair) {
  Space space;
  space.manifold.dim = 16;
  Rng rng(5);
  space.field.add_anchor(Anchor{unit(16, rng), 1.5, 0.4});
  space.field.add_anchor(Anchor{unit(16, rng), -0.5, 0.3});
  const MidpointConformalMetric midpoint(&space);
  const GeodesicMetric geodesic(space.manifold);
  const Vec u = unit(16, rng);
  const double omega_u = space.omega(u);
  std::vector<Vec> points;
  std::vector<double> omegas;
  for (int i = 0; i < 25; ++i) {
    points.push_back(unit(16, rng));
    omegas.push_back(space.omega(points.back()));
  }
  points.push_back(u);
  omegas.push_back(omega_u);
  std::vector<const Vec*> ptrs;
  for (const Vec& p : points) ptrs.push_back(&p);
  std::vector<double> d_ec(points.size());
  std::vector<double> d_e(points.size());
  midpoint.distances_cached(u, omega_u, ptrs.data(), omegas.data(), ptrs.size(), d_ec.data());
  geodesic.distances_cached(u, omega_u, ptrs.data(), omegas.data(), ptrs.size(), d_e.data());
  for (std::size_t r = 0; r < points.size(); ++r) {
    CHECK(same_bits(d_ec[r], midpoint.distance_cached(u, omega_u, points[r], omegas[r])));
    CHECK(same_bits(d_ec[r], 0.5 * (omega_u + omegas[r]) * space.manifold.geodesic(u, points[r])));
    CHECK(same_bits(d_e[r], space.manifold.geodesic(u, points[r])));
  }
  CHECK(same_bits(d_ec.back(), 0.0));
}

TEST(ecga, the_geometry_offers_its_kernels_to_the_manifolds_backend) {
  Space space;
  space.manifold.dim = 8;
  Rng rng(9);
  space.field.add_anchor(Anchor{unit(8, rng), 1.0, 0.5});
  const Vec u = unit(8, rng);
  const Vec v = unit(8, rng);
  const double plain = space.conformal(u, v);
  space.manifold.backend = declining();
  const int before = declined.load();
  const double offered = space.conformal(u, v);
  // Each omega: the geodesic (dots, angles) and the sum; then the geodesic of the pair.
  CHECK(declined.load() - before >= 8);
  CHECK(same_bits(plain, offered));  // handed back, the CPU gives the same digits
  bool known = false;
  space.manifold.backend = math::find_backend("shared", &known);  // the description, on the CPU
  CHECK(same_bits(plain, space.conformal(u, v)));
}

TEST(ecga, the_index_finds_the_same_neighbours_with_batches) {
  // The batches keep the order of the offers in a search: the exact scan and the search agree
  // with a scan written out pair by pair.
  Space space;
  space.manifold.dim = 12;
  Rng rng(21);
  space.field.add_anchor(Anchor{unit(12, rng), 1.2, 0.5});
  HnswParams params;
  params.M = 6;
  params.M_max0 = 12;
  params.ef_construction = 40;
  params.seed = 4;
  EcHnsw index(space, params);
  std::vector<Vec> data;
  for (int i = 0; i < 400; ++i) {
    data.push_back(unit(12, rng));
    index.insert(static_cast<Label>(i), data.back());
  }
  std::string why;
  CHECK_MSG(index.check_invariants(&why), why);
  const Vec q = unit(12, rng);
  const std::vector<Hit> exact = index.brute_force(q, 5);
  const double omega_q = index.space().omega(q);
  std::vector<Hit> by_hand;
  for (int i = 0; i < 400; ++i) {
    const Vec v = normalize(data[static_cast<std::size_t>(i)]);
    by_hand.push_back(Hit{static_cast<Label>(i), index.route_metric().distance_cached(q, omega_q, v, index.space().omega(v))});
  }
  std::sort(by_hand.begin(), by_hand.end(), [](const Hit& a, const Hit& b) { return a.dist < b.dist || (a.dist == b.dist && a.label < b.label); });
  CHECK_EQ(exact.size(), 5u);
  for (std::size_t i = 0; i < exact.size() && i < by_hand.size(); ++i) {
    CHECK_EQ(exact[i].label, by_hand[i].label);
    CHECK(same_bits(exact[i].dist, by_hand[i].dist));
  }
  SearchStats stats;
  const std::vector<Hit> found = index.search(q, 5, 64, &stats);
  CHECK_EQ(found.size(), 5u);
  CHECK(stats.dist_evals > 0);
}

// --- elliptic conformal geometric algebra ----------------------------------------------------------

TEST(ecga, the_layout_of_the_blades) {
  using namespace ecga;
  CHECK_EQ(base_dim(32), 3u);
  CHECK_EQ(base_dim(8), 1u);
  CHECK_EQ(base_dim(256), 6u);
  CHECK_EQ(base_dim(33), 0u);
  CHECK_EQ(base_dim(4), 0u);
  const std::size_t n = 3;
  const std::size_t e1 = 1, e2 = 2, ep = 8, em = 16;
  CHECK_EQ(blade_factor(n, e1, e1), 1.0);
  CHECK_EQ(blade_factor(n, ep, ep), 1.0);
  CHECK_EQ(blade_factor(n, em, em), -1.0);
  CHECK_EQ(blade_factor(n, e1, e2), 1.0);   // e1 e2 = e12
  CHECK_EQ(blade_factor(n, e2, e1), -1.0);  // e2 e1 = -e12
  CHECK_EQ(blade_factor(n, 3, 3), -1.0);    // e12 e12 = -1
  // e0 . einf = -1, e0^2 = einf^2 = 0.
  CHECK_EQ(scalar_of(product(Product::Inner, e0(n), einf(n), nullptr)), -1.0);
  CHECK_EQ(scalar_of(product(Product::Geometric, e0(n), e0(n), nullptr)), 0.0);
  CHECK_EQ(scalar_of(product(Product::Geometric, einf(n), einf(n), nullptr)), 0.0);
  // einf ^ e0 = e+ e-.
  CHECK(near_all(product(Product::Outer, einf(n), e0(n), nullptr), coords(n, {{ep | em, 1.0}}), 0.0));
}

TEST(ecga, points_are_null_vectors_whose_inner_product_is_the_squared_distance) {
  using namespace ecga;
  const Vec X = point({1.0, 2.0, 3.0}, nullptr);
  const Vec Y = point({0.0, 1.0, 1.0}, nullptr);
  CHECK_EQ(scalar_of(product(Product::Inner, X, X, nullptr)), 0.0);
  CHECK_EQ(scalar_of(product(Product::Inner, X, Y, nullptr)), -3.0);  // -|x - y|^2 / 2
  CHECK(near_all(unpoint(X, nullptr), {1.0, 2.0, 3.0}, 0.0));
  // On the unit sphere, X . Y = cos(angle) - 1, and dist is the elliptic geodesic.
  const Vec a = normalize({1.0, 1.0, 0.0});
  const Vec b = normalize({0.0, 1.0, 1.0});
  const Vec A = point(a, nullptr);
  const Vec B = point(b, nullptr);
  CHECK_NEAR(scalar_of(product(Product::Inner, A, B, nullptr)), dot(a, b) - 1.0, 1e-15);
  Manifold m;
  m.dim = 3;
  // A point's way back (over -X . einf, which rounds near 1) and normalising again can move
  // the last digit, so the distance is the geodesic's to within rounding.
  CHECK_NEAR(dist(A, B, nullptr), m.geodesic(a, b), 1e-15);
  Vec minus_b = b;
  for (double& x : minus_b) x = -x;
  CHECK(same_bits(dist(A, point(minus_b, nullptr), nullptr), dist(A, B, nullptr)));  // antipodes are one point
}

TEST(ecga, products_reversion_and_norms) {
  using namespace ecga;
  const std::size_t n = 3;
  const Vec a = coords(n, {{1, 2.0}, {2, -1.0}, {8, 0.5}});
  const Vec b = coords(n, {{1, 0.5}, {4, 3.0}, {16, 1.0}});
  // a b = a . b + a ^ b for vectors; a ^ b = -(b ^ a).
  const Vec ab = product(Product::Geometric, a, b, nullptr);
  const Vec in = product(Product::Inner, a, b, nullptr);
  const Vec out = product(Product::Outer, a, b, nullptr);
  Vec sum(ab.size());
  for (std::size_t i = 0; i < sum.size(); ++i) sum[i] = in[i] + out[i];
  CHECK(near_all(ab, sum, 1e-15));
  const Vec ba = product(Product::Outer, b, a, nullptr);
  for (std::size_t i = 0; i < out.size(); ++i) CHECK_EQ(out[i], -ba[i] + 0.0);
  CHECK_EQ(scalar_of(in), 2.0 * 0.5);  // e+ and e- of the two are apart
  // ~(a b) = ~b ~a, and the reverse of a bivector is its negation.
  CHECK(near_all(reverse(ab, nullptr), product(Product::Geometric, reverse(b, nullptr), reverse(a, nullptr), nullptr), 1e-15));
  const Vec e12 = coords(n, {{3, 1.0}});
  CHECK(near_all(reverse(e12, nullptr), coords(n, {{3, -1.0}}), 0.0));
  CHECK_EQ(reverse(coords(n, {{0, 0.0}}), nullptr)[3], 0.0);
  CHECK(!std::signbit(reverse(coords(n, {{3, 0.0}}), nullptr)[3]));  // no -0
  // Norms: |e12| = 1, |e-| = 1, |3 e1 + 4 e2| = 5; grades pick their part.
  CHECK_EQ(norm(e12, nullptr), 1.0);
  CHECK_EQ(norm(coords(n, {{16, 1.0}}), nullptr), 1.0);
  CHECK_EQ(norm(coords(n, {{1, 3.0}, {2, 4.0}}), nullptr), 5.0);
  CHECK(near_all(grade(ab, 2, nullptr), out, 1e-15));
  CHECK(near_all(grade(ab, 0, nullptr), in, 1e-15));
  // The dual and its inverse.
  CHECK(near_all(undual(dual(ab, nullptr), nullptr), ab, 1e-15));
  CHECK_THROWS(product(Product::Geometric, a, Vec(16, 0.0), nullptr));
  CHECK_THROWS(reverse(Vec(30, 0.0), nullptr));
}

TEST(ecga, versors_rotate_translate_and_dilate_points) {
  using namespace ecga;
  const std::size_t n = 3;
  const Vec e12 = coords(n, {{3, 1.0}});
  const Vec R = rotor(e12, kPi / 2.0, nullptr);
  CHECK(near_all(unpoint(apply(R, point({1.0, 0.0, 0.0}, nullptr), nullptr), nullptr), {0.0, 1.0, 0.0}, 1e-15));
  CHECK_NEAR(norm(R, nullptr), 1.0, 1e-15);
  const Vec T = translator({0.5, -1.0, 2.0}, nullptr);
  CHECK(near_all(unpoint(apply(T, point({1.0, 2.0, 3.0}, nullptr), nullptr), nullptr), {1.5, 1.0, 5.0}, 1e-15));
  const Vec D = dilator(n, 2.0, nullptr);
  CHECK(near_all(unpoint(apply(D, point({1.0, 2.0, 3.0}, nullptr), nullptr), nullptr), {2.0, 4.0, 6.0}, 1e-13));
  // A rotation keeps the angle between points of the unit sphere: their elliptic distance.
  const Vec A = point(normalize({1.0, 0.2, 0.0}), nullptr);
  const Vec B = point(normalize({0.3, 1.0, 0.5}), nullptr);
  CHECK_NEAR(dist(apply(R, A, nullptr), apply(R, B, nullptr), nullptr), dist(A, B, nullptr), 1e-15);
  CHECK_THROWS(rotor(coords(n, {}), 1.0, nullptr));
  CHECK_THROWS(dilator(n, -1.0, nullptr));
}

TEST(ecga, spheres_planes_meet_and_join) {
  using namespace ecga;
  const std::size_t n = 3;
  const auto inner = [](const Vec& a, const Vec& b) { return scalar_of(product(Product::Inner, a, b, nullptr)); };
  // The unit sphere about the origin holds the points of the elliptic space.
  const Vec S = sphere({0.0, 0.0, 0.0}, 1.0, nullptr);
  CHECK_NEAR(inner(point(normalize({1.0, 2.0, -2.0}), nullptr), S), 0.0, 1e-15);
  CHECK(inner(point({0.0, 0.0, 2.0}, nullptr), S) < 0.0);  // outside
  CHECK(inner(point({0.0, 0.0, 0.5}, nullptr), S) > 0.0);  // inside
  // The plane z = 1 and the plane x = 0: they meet in the line {x = 0, z = 1}.
  const Vec P1 = plane({0.0, 0.0, 1.0}, 1.0, nullptr);
  const Vec P2 = plane({1.0, 0.0, 0.0}, 0.0, nullptr);
  CHECK_EQ(inner(point({4.0, -3.0, 1.0}, nullptr), P1), 0.0);
  const Vec line = product(Product::Outer, P1, P2, nullptr);  // as vectors: their outer product
  const Vec on = point({0.0, 7.0, 1.0}, nullptr);
  const Vec off = point({1.0, 7.0, 1.0}, nullptr);
  CHECK(near_all(product(Product::Inner, on, line, nullptr), Vec(32, 0.0), 1e-12));
  CHECK(!near_all(product(Product::Inner, off, line, nullptr), Vec(32, 0.0), 1e-12));
  // As subspaces spanned by points (the duals), meet gives the same line: on ^ L = 0.
  const Vec spanned = meet(undual(P1, nullptr), undual(P2, nullptr), nullptr);
  CHECK(near_all(product(Product::Outer, on, spanned, nullptr), Vec(32, 0.0), 1e-12));
  CHECK(!near_all(product(Product::Outer, off, spanned, nullptr), Vec(32, 0.0), 1e-12));
  // The join of two points and infinity is the line through them; a third point on it adds nothing.
  const Vec through = join(join(point({0.0, 0.0, 0.0}, nullptr), point({1.0, 1.0, 1.0}, nullptr), nullptr), einf(n), nullptr);
  CHECK(near_all(join(point({2.0, 2.0, 2.0}, nullptr), through, nullptr), Vec(32, 0.0), 1e-12));
  CHECK(!near_all(join(point({2.0, 2.0, 1.0}, nullptr), through, nullptr), Vec(32, 0.0), 1e-12));
}

TEST(ecga, geometric_algebra_in_the_language) {
  const Run out = run_ok("let x = ga_point([1.0, 2.0, 3.0]);\n"
                         "let y = ga_point([0.0, 1.0, 1.0]);\n"
                         "print(len(x), ga_inner(x, y)[0], ga_inner(x, x)[0]);\n"
                         "let r = ga_rotor(ga_blade(3, 3), pi / 2.0);\n"
                         "print(ga_unpoint(ga_apply(ga_translator([1.0, 0.0, 0.0]), x)));\n"
                         "print(round(ga_norm(r), 12), ga_rev(ga_blade(3, 3))[3]);\n");
  CHECK_EQ(out.lines.size(), 3u);
  if (out.lines.size() != 3) return;
  CHECK_EQ(out.lines[0], std::string("32 -3 0"));
  CHECK_EQ(out.lines[1], std::string("[2, 2, 3]"));
  CHECK_EQ(out.lines[2], std::string("1 -1"));
  const Run bad = run("print(ga_gp([1.0, 2.0], [1.0, 2.0]));\n");
  CHECK(!bad.ok);
  CHECK(bad.errors().find("a multivector has 2^(n+2)") != std::string::npos);
}

// --- the rest of the algebra (src/ecga_ops.cpp), in every dimension n = 1 .. kMaxDim -------------

namespace {

Vec axis(std::size_t n, std::size_t k, double x) {
  Vec v(n, 0.0);
  v[k] = x;
  return v;
}

Vec gaussian(std::size_t n, Rng& rng, double scale) {
  Vec v(n);
  for (double& x : v) x = scale * rng.normal();
  return v;
}

double dot_of(const Vec& a, const Vec& b) {
  double s = 0.0;
  for (std::size_t i = 0; i < a.size(); ++i) s += a[i] * b[i];
  return s;
}

double distance_of(const Vec& a, const Vec& b) {
  double s = 0.0;
  for (std::size_t i = 0; i < a.size(); ++i) s += (a[i] - b[i]) * (a[i] - b[i]);
  return std::sqrt(s);
}

double worst(const Vec& a, const Vec& b) {
  if (a.size() != b.size()) return std::numeric_limits<double>::infinity();
  double m = 0.0;
  for (std::size_t i = 0; i < a.size(); ++i) m = std::max(m, std::fabs(a[i] - b[i]));
  return m;
}

double largest(const Vec& a) {
  double m = 0.0;
  for (const double x : a) m = std::max(m, std::fabs(x));
  return m;
}

Vec plus(const Vec& a, const Vec& b, double y = 1.0) {
  Vec out(a);
  for (std::size_t i = 0; i < a.size(); ++i) out[i] += y * b[i];
  return out;
}

Vec times_of(double x, const Vec& a) {
  Vec out(a);
  for (double& v : out) v *= x;
  return out;
}

/// The multivector x_1 e1 + ... + x_n en.
Vec vector_mv(const Vec& x) {
  Vec v(std::size_t{1} << (x.size() + 2), 0.0);
  for (std::size_t k = 0; k < x.size(); ++k) v[std::size_t{1} << k] = x[k];
  return v;
}

/// k orthonormal vectors of n coordinates (Gram-Schmidt of normal ones).
std::vector<Vec> orthonormal(std::size_t n, std::size_t k, Rng& rng) {
  std::vector<Vec> out;
  while (out.size() < k) {
    Vec v = gaussian(n, rng, 1.0);
    for (const Vec& w : out) v = plus(v, w, -dot_of(v, w));
    const double len = std::sqrt(dot_of(v, v));
    if (len > 1e-3) out.push_back(times_of(1.0 / len, v));
  }
  return out;
}

/// exp(b) by its series: b / 2^k (at most 1/2 in the sum of its coordinates) summed to 40
/// terms, then squared k times. The reference for ga_exp.
Vec series_exp(const Vec& b) {
  using namespace ecga;
  const std::size_t n = base_dim(b.size());
  double size = 0.0;
  for (const double x : b) size += std::fabs(x);
  int k = 0;
  while (size > 0.5) {
    size /= 2.0;
    ++k;
  }
  const Vec x = times_of(std::ldexp(1.0, -k), b);
  Vec out = blade(n, 0);
  Vec term = blade(n, 0);
  for (int j = 1; j <= 40; ++j) {
    term = times_of(1.0 / j, product(Product::Geometric, term, x, nullptr));
    out = plus(out, term);
  }
  for (int j = 0; j < k; ++j) out = product(Product::Geometric, out, out, nullptr);
  return out;
}

Vec image(const Vec& v, const Vec& p) { return ecga::unpoint(ecga::sandwich(v, ecga::point(p, nullptr), nullptr), nullptr); }

/// X . X of a vector over its size: 0 for a point.
double nullness(const Vec& x) { return std::fabs(ecga::scalar_product(x, x, nullptr)) / dot_of(x, x); }

std::string round_name(std::size_t dim) {
  if (dim == 0) return "point pair";
  if (dim == 1) return "circle";
  if (dim == 2) return "sphere";
  return "sphere of dimension " + std::to_string(dim);
}

std::string flat_name(std::size_t dim) {
  if (dim == 0) return "flat point";
  if (dim == 1) return "line";
  if (dim == 2) return "plane";
  return "flat of dimension " + std::to_string(dim);
}

}  // namespace

TEST(ecga, scopes_and_their_relations_in_every_dimension) {
  using namespace ecga;
  for (std::size_t n = 1; n <= kMaxDim; ++n) {
    const Vec o(n, 0.0);
    const auto ball = [n](double x, double r) { return sphere(axis(n, 0, x), r, nullptr); };
    const auto half = [n](double sign, double d) { return plane(axis(n, 0, sign), d, nullptr); };  // sign x1 >= d
    const auto rel = [](const Vec& a, const Vec& b) { return relation(a, b, nullptr); };
    const Vec A = ball(0.0, 1.0);
    const Vec far = ball(5.0, 1.0);
    // Balls: is-a (inside, contains), some (overlap), none (disjoint), and touching boundaries.
    CHECK_EQ(rel(A, sphere(axis(n, 0, 0.2), 3.0, nullptr)), std::string("inside"));
    CHECK_EQ(rel(sphere(axis(n, 0, 0.2), 3.0, nullptr), A), std::string("contains"));
    CHECK_EQ(rel(A, ball(1.5, 1.0)), std::string("overlap"));
    CHECK_EQ(rel(A, far), std::string("disjoint"));
    CHECK_EQ(rel(A, ball(2.0, 1.0)), std::string("disjoint touching"));
    CHECK_EQ(rel(A, ball(1.0, 2.0)), std::string("inside touching"));
    CHECK_EQ(rel(ball(1.0, 2.0), A), std::string("contains touching"));
    CHECK_EQ(rel(A, A), std::string("equal"));
    CHECK_EQ(rel(A, times_of(3.0, A)), std::string("equal"));
    // The negated vector is the outside of the ball.
    CHECK_EQ(rel(times_of(-1.0, A), far), std::string("contains"));
    CHECK_EQ(rel(far, times_of(-1.0, A)), std::string("inside"));
    CHECK_EQ(rel(times_of(-1.0, A), times_of(-1.0, far)), std::string("cover"));
    CHECK_EQ(rel(times_of(-1.0, A), A), std::string("disjoint touching"));
    CHECK_EQ(rel(times_of(-1.0, A), ball(0.0, 0.5)), std::string("disjoint"));
    CHECK_EQ(rel(times_of(-1.0, ball(0.0, 0.5)), A), std::string("cover"));
    CHECK_EQ(rel(times_of(-1.0, ball(0.0, 0.5)), times_of(-1.0, A)), std::string("contains"));
    // Half spaces x1 >= d.
    const Vec H = half(1.0, 0.0);
    CHECK_EQ(rel(ball(3.0, 1.0), H), std::string("inside"));
    CHECK_EQ(rel(H, ball(3.0, 1.0)), std::string("contains"));
    CHECK_EQ(rel(ball(-3.0, 1.0), H), std::string("disjoint"));
    CHECK_EQ(rel(ball(0.5, 1.0), H), std::string("overlap"));
    CHECK_EQ(rel(ball(1.0, 1.0), H), std::string("inside touching"));
    CHECK_EQ(rel(times_of(-1.0, ball(-3.0, 1.0)), H), std::string("contains"));
    CHECK_EQ(rel(times_of(-1.0, ball(3.0, 1.0)), H), std::string("cover"));
    CHECK_EQ(rel(half(1.0, 1.0), H), std::string("inside"));
    CHECK_EQ(rel(H, half(1.0, 1.0)), std::string("contains"));
    CHECK_EQ(rel(H, half(-1.0, 0.0)), std::string("disjoint touching"));
    CHECK_EQ(rel(H, half(-1.0, 1.0)), std::string("disjoint"));
    CHECK_EQ(rel(H, half(-1.0, -1.0)), std::string("cover"));
    if (n >= 2) CHECK_EQ(rel(H, plane(axis(n, 1, 1.0), 0.0, nullptr)), std::string("overlap"));
    // Points: members of a scope or not.
    CHECK_EQ(rel(point(axis(n, 0, 0.5), nullptr), A), std::string("inside"));
    CHECK_EQ(rel(A, point(axis(n, 0, 0.5), nullptr)), std::string("contains"));
    CHECK_EQ(rel(point(axis(n, 0, 3.0), nullptr), A), std::string("disjoint"));
    CHECK_EQ(rel(point(axis(n, 0, 1.0), nullptr), A), std::string("inside touching"));
    CHECK_EQ(rel(point(axis(n, 0, 2.0), nullptr), H), std::string("inside"));
    CHECK_EQ(rel(point(axis(n, 0, 1.0), nullptr), point(axis(n, 0, 1.0), nullptr)), std::string("equal"));
    CHECK_EQ(rel(point(o, nullptr), point(axis(n, 0, 1.0), nullptr)), std::string("disjoint"));
    CHECK_THROWS(rel(A, plus(point(o, nullptr), einf(n), 0.5)));  // an imaginary sphere has no region
    // The signed distance to the boundary, the gap, the radical plane.
    CHECK_NEAR(signed_distance(axis(n, 0, 0.5), A, nullptr), 0.5, 1e-15);
    CHECK_NEAR(signed_distance(axis(n, 0, 3.0), A, nullptr), -2.0, 1e-15);
    CHECK_NEAR(signed_distance(axis(n, 0, 3.0), times_of(-1.0, A), nullptr), 2.0, 1e-15);
    CHECK_NEAR(signed_distance(axis(n, 0, 2.0), half(1.0, 0.5), nullptr), 1.5, 1e-15);
    CHECK_NEAR(signed_distance(axis(n, 0, 2.0), times_of(4.0, sphere(axis(n, 0, 2.0), 3.0, nullptr)), nullptr), 3.0, 1e-15);
    CHECK_NEAR(gap(A, far, nullptr), 3.0, 1e-15);
    CHECK_NEAR(gap(ball(0.0, 2.0), ball(3.0, 2.0), nullptr), -1.0, 1e-15);
    const Vec rad = radical(ball(0.0, 2.0), ball(3.0, 2.0), nullptr);
    CHECK_MSG(worst(location(rad, nullptr), axis(n, 0, 1.5)) <= 1e-15, "n = " << n);
    CHECK_MSG(worst(euclid(direction(rad, nullptr), nullptr), axis(n, 0, -1.0)) <= 1e-15, "n = " << n);  // toward the first
    CHECK(scalar_product(point(o, nullptr), rad, nullptr) > 0.0);  // the first sphere's side
    // What each object is.
    CHECK_EQ(kind(A, nullptr), std::string("sphere"));
    CHECK_EQ(kind(point(axis(n, 0, 2.0), nullptr), nullptr), std::string("point"));
    CHECK_EQ(kind(H, nullptr), std::string("plane"));
    CHECK_EQ(kind(einf(n), nullptr), std::string("infinity"));
    CHECK_EQ(kind(plus(point(o, nullptr), einf(n), 0.5), nullptr), std::string("imaginary sphere"));
    CHECK_EQ(kind(blade(n, 0), nullptr), std::string("scalar"));
    CHECK_EQ(kind(Vec(A.size(), 0.0), nullptr), std::string("zero"));
    CHECK_EQ(kind(plus(blade(n, 0), blade(n, 1)), nullptr), std::string("mixed grades"));
    CHECK_EQ(kind(blade(n, A.size() - 1), nullptr), std::string("pseudoscalar"));
    CHECK_EQ(kind(product(Product::Outer, blade(n, 1), einf(n), nullptr), nullptr), std::string("direction"));
    // The lens of two overlapping balls: where their boundaries meet, a round of dimension n - 2
    // about (1.5, 0, ...) of squared radius 1.75 ("some A are B"); imaginary when apart.
    if (n >= 2) {
      const Vec L = lens(ball(0.0, 2.0), ball(3.0, 2.0), nullptr);
      CHECK_MSG(worst(center(L, nullptr), axis(n, 0, 1.5)) <= 1e-14, "n = " << n);
      CHECK_NEAR(radius2(L, nullptr), 1.75, 1e-14);
      CHECK_EQ(kind(L, nullptr), round_name(n - 2));
      CHECK(radius2(lens(A, far, nullptr), nullptr) < 0.0);
      CHECK_EQ(kind(lens(A, far, nullptr), nullptr), "imaginary " + round_name(n - 2));
    }
    // Readouts refused where there is nothing to read.
    CHECK_THROWS(center(H, nullptr));
    CHECK_THROWS(radius2(H, nullptr));
    CHECK_THROWS(direction(A, nullptr));
    CHECK_THROWS(gap(A, H, nullptr));
    CHECK_THROWS(relation(A, Vec(8, 0.0), nullptr));
  }
}

TEST(ecga, caps_of_the_unit_sphere_and_their_relations_in_every_dimension) {
  using namespace ecga;
  Rng rng(41);
  for (std::size_t n = 2; n <= kMaxDim; ++n) {
    int compared = 0;
    for (int trial = 0; trial < 300; ++trial) {
      const Vec u = normalize(gaussian(n, rng, 1.0));
      const Vec v = normalize(gaussian(n, rng, 1.0));
      const double a = 0.02 + (kPi - 0.04) * rng.uniform();
      const double b = 0.02 + (kPi - 0.04) * rng.uniform();
      const Vec A = cap(times_of(2.5, u), a, nullptr);
      const Vec B = cap(v, b, nullptr);
      CHECK_MSG(worst(cap_center(A, nullptr), u) <= 1e-15, "n = " << n);
      CHECK_NEAR(cap_radius(A, nullptr), a, 1e-13);
      // A point at angle t from the centre: inside when t < a, by a - t.
      const Vec w = orthonormal(n, 1, rng)[0];
      Vec side = normalize(plus(w, u, -dot_of(w, u)));
      side = normalize(plus(side, u, -dot_of(side, u)));  // twice, so that it is at right angles to u to the last digits
      const double t = kPi * rng.uniform();
      const Vec x = plus(times_of(std::cos(t), u), side, std::sin(t));
      CHECK_NEAR(cap_distance(x, A, nullptr), a - t, 1e-14 + 1.5e-15 / std::sin(a));  // a is read back from cos(a)
      CHECK((scalar_product(point(x, nullptr), A, nullptr) >= 0.0) == (t <= a));
      // The inversive product of two caps is the cosine of the angle of their rims.
      const double c = dot_of(u, v);
      CHECK_NEAR(inversive(A, B, nullptr), (c - std::cos(a) * std::cos(b)) / (std::sin(a) * std::sin(b)), 1e-11 / (std::sin(a) * std::sin(b)));
      // The relation of the caps, against the one their angles give.
      const double d = std::acos(std::clamp(c, -1.0, 1.0));
      const double margins[] = {std::fabs(d + a - b), std::fabs(d + b - a), std::fabs(d - a - b), std::fabs(a + b + d - 2.0 * kPi)};
      if (*std::min_element(std::begin(margins), std::end(margins)) < 1e-6) continue;
      std::string truth = "overlap";
      if (d + a < b) {
        truth = "inside";
      } else if (d + b < a) {
        truth = "contains";
      } else if (d > a + b) {
        truth = "disjoint";
      } else if (a + b > 2.0 * kPi - d) {
        truth = "cover";
      }
      CHECK_MSG(relation(A, B, nullptr) == truth, "n = " << n << " d = " << d << " a = " << a << " b = " << b << ": " << relation(A, B, nullptr));
      ++compared;
    }
    CHECK(compared > 250);
  }
  CHECK_THROWS(cap({0.0, 0.0}, 1.0, nullptr));
  CHECK_THROWS(cap({1.0, 0.0}, 4.0, nullptr));
}

TEST(ecga, rounds_flats_and_point_pairs_through_points_in_every_dimension) {
  using namespace ecga;
  Rng rng(43);
  for (std::size_t n = 1; n <= kMaxDim; ++n) {
    // The round through k points of a (k - 2)-sphere of known centre and radius.
    for (std::size_t k = 2; k <= n + 1; ++k) {
      const Vec c = gaussian(n, rng, 1.0);
      const double r = 0.5 + 1.5 * rng.uniform();
      const std::vector<Vec> w = orthonormal(n, k - 1, rng);
      std::vector<Vec> points;
      for (std::size_t i = 0; i < k; ++i) {
        // A 0-sphere has two points: c - r w and c + r w.
        const Vec a = k == 2 ? Vec{i == 0 ? -1.0 : 1.0} : normalize(gaussian(k - 1, rng, 1.0));
        Vec p = c;
        for (std::size_t j = 0; j + 1 < k; ++j) p = plus(p, w[j], r * a[j]);
        points.push_back(p);
      }
      const Vec X = round_through(points, nullptr);
      CHECK_MSG(worst(center(X, nullptr), c) <= 1e-9, "n = " << n << " k = " << k << " off by " << worst(center(X, nullptr), c));
      CHECK_MSG(std::fabs(radius2(X, nullptr) - r * r) <= 1e-9, "n = " << n << " k = " << k);
      CHECK_EQ(kind(X, nullptr), round_name(k - 2));
      CHECK_MSG(worst(location(X, nullptr), center(X, nullptr)) == 0.0, "n = " << n);
    }
    // A point pair splits back into its points.
    const Vec p = gaussian(n, rng, 1.0);
    const Vec q = gaussian(n, rng, 1.0);
    const Vec T = round_through({p, q}, nullptr);
    const std::vector<Vec> two = ends(T, nullptr);
    CHECK_EQ(two.size(), 2u);
    if (two.size() == 2) {
      CHECK_MSG(worst(two[0], p) <= 1e-13 && worst(two[1], q) <= 1e-13, "n = " << n);
    }
    CHECK_MSG(worst(other_end(T, p, nullptr), q) <= 1e-13, "n = " << n);
    CHECK_MSG(worst(other_end(T, q, nullptr), p) <= 1e-13, "n = " << n);
    CHECK((round_through({p}, nullptr)) == (point(p, nullptr)));
    // The flat through k points: its direction is (p1 - p0) ^ ... ^ (pk-1 - p0), its location
    // the point of it nearest the origin.
    for (std::size_t k = 1; k <= n; ++k) {
      std::vector<Vec> pts;
      for (std::size_t i = 0; i < k; ++i) pts.push_back(gaussian(n, rng, 1.0));
      const Vec F = flat_through(pts, nullptr);
      CHECK_EQ(kind(F, nullptr), flat_name(k - 1));
      Vec wedge = blade(n, 0);
      std::vector<Vec> span;
      for (std::size_t i = 1; i < k; ++i) {
        const Vec d = plus(pts[i], pts[0], -1.0);
        wedge = product(Product::Outer, wedge, vector_mv(d), nullptr);
        Vec g = d;
        for (const Vec& s : span) g = plus(g, s, -dot_of(g, s));
        span.push_back(times_of(1.0 / std::sqrt(dot_of(g, g)), g));
      }
      Vec nearest = pts[0];
      for (const Vec& s : span) nearest = plus(nearest, s, -dot_of(pts[0], s));
      CHECK_MSG(worst(direction(F, nullptr), wedge) <= 1e-12 * (1.0 + largest(wedge)), "n = " << n << " k = " << k);
      CHECK_MSG(worst(location(F, nullptr), nearest) <= 1e-12, "n = " << n << " k = " << k);
    }
    CHECK_THROWS(round_through({p, p}, nullptr));
    CHECK_THROWS(flat_through(std::vector<Vec>(n + 1, p), nullptr));
  }
}

TEST(ecga, conformal_maps_move_points_by_their_formulas_in_every_dimension) {
  using namespace ecga;
  Rng rng(47);
  for (std::size_t n = 1; n <= kMaxDim; ++n) {
    const Vec p = gaussian(n, rng, 1.0);
    const Vec q = gaussian(n, rng, 1.0);
    const Vec c = gaussian(n, rng, 1.0);
    const Vec m = gaussian(n, rng, 1.0);
    const Vec b = gaussian(n, rng, 0.3);
    const double r = 0.7;
    const double d = 0.4;
    const double s = 1.7;
    const auto unit_of = [](const Vec& x) { return normalize(x); };
    // Reflection in the mirror m . x = d.
    const Vec mirrored = plus(p, m, -2.0 * (dot_of(m, p) - d) / dot_of(m, m));
    CHECK_MSG(worst(image(reflection(m, d, nullptr), p), mirrored) <= 1e-13, "n = " << n);
    // Inversion in the sphere about c of radius r.
    const double pc2 = distance_of(p, c) * distance_of(p, c);
    CHECK_MSG(worst(image(inversion(c, r, nullptr), p), plus(c, plus(p, c, -1.0), r * r / pc2 - 1.0 + 1.0)) <= 1e-12, "n = " << n);
    // Dilation by s about c, transversion by b.
    CHECK_MSG(worst(image(dilator_at(c, s, nullptr), p), plus(c, plus(p, c, -1.0), s - 1.0 + 1.0)) <= 1e-13, "n = " << n);
    const double bp = dot_of(b, p);
    const double pp = dot_of(p, p);
    const double den = 1.0 + 2.0 * bp + dot_of(b, b) * pp;
    CHECK_MSG(worst(image(transversor(b, nullptr), p), times_of(1.0 / den, plus(p, b, pp))) <= 1e-13, "n = " << n);
    // A translation, and in two dimensions and up a turn about c (a motor).
    const Vec T = translator(m, nullptr);
    CHECK_MSG(worst(image(T, p), plus(p, m)) <= 1e-14, "n = " << n);
    CHECK_MSG(worst(sandwich(T, point(p, nullptr), nullptr), apply(T, point(p, nullptr), nullptr)) <= 1e-14, "n = " << n);
    std::vector<Vec> maps = {reflection(m, d, nullptr), inversion(c, r, nullptr), dilator_at(c, s, nullptr), transversor(b, nullptr), T};
    std::vector<Vec> rigid = {T};
    if (n >= 2) {
      const Vec e12 = product(Product::Outer, blade(n, 1), blade(n, 2), nullptr);
      const double angle = 0.9;
      const Vec rel = plus(p, c, -1.0);
      Vec turned = rel;
      turned[0] = rel[0] * std::cos(angle) - rel[1] * std::sin(angle);
      turned[1] = rel[0] * std::sin(angle) + rel[1] * std::cos(angle);
      const Vec M = motor(c, e12, angle, nullptr);
      CHECK_MSG(worst(image(M, p), plus(c, turned)) <= 1e-13, "n = " << n);
      const Vec R = rotor(product(Product::Outer, vector_mv(gaussian(n, rng, 1.0)), vector_mv(gaussian(n, rng, 1.0)), nullptr), 1.3, nullptr);
      CHECK_MSG(worst(sandwich(R, point(p, nullptr), nullptr), apply(R, point(p, nullptr), nullptr)) <= 1e-14, "n = " << n);
      maps.push_back(M);
      maps.push_back(R);
      rigid.push_back(M);
      rigid.push_back(R);
      maps.push_back(boost(unit_of(gaussian(n, rng, 1.0)), 0.8, nullptr));
      maps.push_back(sphere_rotor(gaussian(n, rng, 1.0), gaussian(n, rng, 1.0), nullptr));
    }
    // Every versor keeps points null; rotors, translators and motors keep distances.
    for (const Vec& V : maps) CHECK_MSG(nullness(sandwich(V, point(p, nullptr), nullptr)) <= 1e-14, "n = " << n);
    for (const Vec& V : rigid) CHECK_NEAR(distance_of(image(V, p), image(V, q)), distance_of(p, q), 1e-13);
    // Every map keeps the angle between two spheres, and between a sphere and a plane.
    const Vec A = sphere(gaussian(n, rng, 0.5), 1.2, nullptr);
    const Vec B = sphere(gaussian(n, rng, 0.5), 0.9, nullptr);
    const Vec P = plane(unit_of(gaussian(n, rng, 1.0)), 0.2, nullptr);
    // The image of a sphere that passes near the centre of an inversion is a sphere far out,
    // whose square <X X>_0 cancels: the inversive product can be had to the rounding of its
    // coordinates times that cancellation (measured: 0.1 to 0.2 of it, up to 2e5 at n = 8).
    const auto cancellation = [](const Vec& x) { return dot_of(x, x) / std::fabs(ecga::scalar_product(x, x, nullptr)); };
    for (const Vec& V : maps) {
      const Vec VA = sandwich(V, A, nullptr);
      const Vec VB = sandwich(V, B, nullptr);
      const double cond = std::max(cancellation(VA), cancellation(VB));
      CHECK_MSG(std::fabs(inversive(VA, VB, nullptr) - inversive(A, B, nullptr)) <= 1e-12 + 2.2e-16 * cond, "n = " << n << ", cancellation " << cond);
      CHECK_MSG(std::fabs(angle(sandwich(V, A, nullptr), sandwich(V, P, nullptr), nullptr) - angle(A, P, nullptr)) <= 1e-7, "n = " << n);
    }
    // Composition is the geometric product: the map of a product is one map after the other.
    const Vec both = product(Product::Geometric, inversion(c, r, nullptr), T, nullptr);
    CHECK_MSG(worst(image(both, p), image(inversion(c, r, nullptr), image(T, p))) <= 1e-12, "n = " << n);
    // Spheres crossing at right angles, planes at 45 degrees.
    CHECK_NEAR(angle(sphere(Vec(n, 0.0), 1.0, nullptr), sphere(axis(n, 0, std::sqrt(2.0)), 1.0, nullptr), nullptr), kPi / 2.0, 1e-15);
    if (n >= 2) {
      Vec diagonal(n, 0.0);
      diagonal[0] = diagonal[1] = std::sqrt(0.5);
      CHECK_NEAR(angle(plane(axis(n, 0, 1.0), 0.0, nullptr), plane(diagonal, 0.3, nullptr), nullptr), kPi / 4.0, 1e-15);
    }
    CHECK_THROWS(inversion(c, 0.0, nullptr));
    CHECK_THROWS(reflection(Vec(n, 0.0), 1.0, nullptr));
    CHECK_THROWS(sandwich(einf(n), point(p, nullptr), nullptr));
  }
}

TEST(ecga, maps_of_the_unit_sphere_in_every_dimension) {
  using namespace ecga;
  Rng rng(53);
  for (std::size_t n = 2; n <= kMaxDim; ++n) {
    const Vec u = normalize(gaussian(n, rng, 1.0));
    const Vec v = normalize(gaussian(n, rng, 1.0));
    const Vec R = sphere_rotor(times_of(3.0, u), v, nullptr);
    CHECK_MSG(worst(image(R, u), v) <= 1e-14, "n = " << n);
    const Vec d = normalize(gaussian(n, rng, 1.0));
    const double t = 0.7;
    const Vec V = boost(d, t, nullptr);
    // Both are versors of the unit sphere: they keep -e+ (the dual unit sphere) as it is.
    const Vec unit_sphere = sphere(Vec(n, 0.0), 1.0, nullptr);
    CHECK_MSG(worst(sandwich(R, unit_sphere, nullptr), unit_sphere) <= 1e-14, "n = " << n);
    CHECK_MSG(worst(sandwich(V, unit_sphere, nullptr), unit_sphere) <= 1e-14, "n = " << n);
    CHECK_NEAR(scalar_product(R, reverse(R, nullptr), nullptr), 1.0, 1e-15);
    CHECK_NEAR(scalar_product(V, reverse(V, nullptr), nullptr), 1.0, 1e-15);
    for (int trial = 0; trial < 20; ++trial) {
      const Vec x = normalize(gaussian(n, rng, 1.0));
      const Vec y = normalize(gaussian(n, rng, 1.0));
      // Points of the sphere stay on it; the rotation keeps their geodesic distance.
      CHECK_NEAR(std::sqrt(dot_of(image(R, x), image(R, x))), 1.0, 1e-14);
      CHECK_NEAR(std::sqrt(dot_of(image(V, x), image(V, x))), 1.0, 1e-14);
      CHECK_NEAR(std::acos(std::clamp(dot_of(image(R, x), image(R, y)), -1.0, 1.0)), std::acos(std::clamp(dot_of(x, y), -1.0, 1.0)), 1e-7);
      CHECK_NEAR(dist(sandwich(R, point(x, nullptr), nullptr), sandwich(R, point(y, nullptr), nullptr), nullptr), dist(point(x, nullptr), point(y, nullptr), nullptr), 1e-7);
    }
    // The boost takes a point at right angles to d to the one at tanh(t) along d.
    const Vec w = normalize(plus(orthonormal(n, 1, rng)[0], d, -dot_of(orthonormal(n, 1, rng)[0], d)));
    const Vec side = normalize(plus(w, d, -dot_of(w, d)));  // twice: at right angles to d to the last digits
    CHECK_NEAR(dot_of(image(V, side), d), std::tanh(t), 1e-15);
    CHECK_THROWS(sphere_rotor(u, times_of(-1.0, u), nullptr));
  }
}

TEST(ecga, grades_involutions_products_and_inverses_in_every_dimension) {
  using namespace ecga;
  Rng rng(59);
  for (std::size_t n = 1; n <= kMaxDim; ++n) {
    const std::size_t size = std::size_t{1} << (n + 2);
    const Vec a = gaussian(size, rng, 1.0);
    const Vec b = gaussian(size, rng, 1.0);
    // Involutions are sign changes: exact.
    CHECK((involute(involute(a, nullptr), nullptr)) == (a));
    CHECK((conjugate(a, nullptr)) == (reverse(involute(a, nullptr), nullptr)));
    CHECK((plus(even(a, nullptr), odd(a, nullptr))) == (a));
    CHECK_EQ(scalar(a), a[0]);
    CHECK((grades(blade(n, 3))) == (std::vector<int>{2}));
    CHECK(grades(Vec(size, 0.0)).empty());
    std::vector<int> all;
    for (int g = 0; g <= static_cast<int>(n + 2); ++g) all.push_back(g);
    CHECK((grades(a)) == (all));
    CHECK((grades(einf(n))) == (std::vector<int>{1}));
    // Products.
    CHECK_NEAR(scalar_product(a, b, nullptr), product(Product::Geometric, a, b, nullptr)[0], 1e-12);
    const Vec ab = product(Product::Geometric, a, b, nullptr);
    const Vec ba = product(Product::Geometric, b, a, nullptr);
    CHECK_MSG(worst(commutator(a, b, nullptr), times_of(0.5, plus(ab, ba, -1.0))) <= 1e-13, "n = " << n);
    CHECK((vee(a, b, nullptr)) == (meet(a, b, nullptr)));
    // The right contraction of basis blades: e_A |_ e_B = e_A e_B when B is a part of A.
    const std::size_t step = size <= 32 ? 1 : size / 16 + 1;
    for (std::size_t i = 0; i < size; i += step) {
      for (std::size_t j = 0; j < size; j += step) {
        Vec want(size, 0.0);
        if ((i & j) == j) want[i ^ j] = blade_factor(n, i, j);
        CHECK((right_contract(blade(n, i), blade(n, j), nullptr)) == (want));
      }
    }
    // Versors: a product of vectors times its inverse is 1.
    Vec v = blade(n, 0);
    for (int k = 0; k < 4; ++k) {
      v = product(Product::Geometric, v, plus(vector_mv(gaussian(n, rng, 1.0)), blade(n, std::size_t{1} << n), rng.normal()), nullptr);
      CHECK_MSG(worst(product(Product::Geometric, v, versor_inverse(v, nullptr), nullptr), blade(n, 0)) <= 1e-13, "n = " << n);
    }
    CHECK_THROWS(versor_inverse(einf(n), nullptr));
    CHECK_THROWS(versor_inverse(a, nullptr));
    // Any multivector: LU of its left product, one step of refinement.
    const Vec ai = inverse(a, nullptr);
    CHECK_MSG(worst(product(Product::Geometric, a, ai, nullptr), blade(n, 0)) <= 1e-12, "n = " << n);
    CHECK_MSG(worst(product(Product::Geometric, ai, a, nullptr), blade(n, 0)) <= 1e-12, "n = " << n);
    CHECK_THROWS(inverse(einf(n), nullptr));
    CHECK_THROWS(inverse(plus(blade(n, 0), blade(n, 1)), nullptr));  // (1 + e1)(1 - e1) = 0
    // normalize, projection and rejection.
    CHECK_NEAR(std::fabs(product(Product::Geometric, ecga::normalize(a, nullptr), reverse(ecga::normalize(a, nullptr), nullptr), nullptr)[0]), 1.0, 1e-14);
    if (n >= 2) {
      const Vec x = vector_mv(gaussian(n, rng, 1.0));
      const Vec e12 = product(Product::Outer, blade(n, 1), blade(n, 2), nullptr);
      Vec in_plane(size, 0.0);
      in_plane[1] = x[1];
      in_plane[2] = x[2];
      CHECK_MSG(worst(project(x, e12, nullptr), in_plane) <= 1e-15, "n = " << n);
      CHECK_MSG(worst(reject(x, e12, nullptr), plus(x, in_plane, -1.0)) <= 1e-15, "n = " << n);
    }
  }
}

TEST(ecga, exponential_and_logarithm_of_versors_in_every_dimension) {
  using namespace ecga;
  Rng rng(61);
  for (std::size_t n = 1; n <= kMaxDim; ++n) {
    const std::size_t size = std::size_t{1} << (n + 2);
    const std::size_t plus_e = std::size_t{1} << n;
    const std::size_t minus_e = std::size_t{1} << (n + 1);
    const Vec ein = einf(n);
    const auto bivector = [&](const Vec& x, const Vec& y) { return product(Product::Outer, x, y, nullptr); };
    // Closed forms against the versors they give.
    const Vec t = gaussian(n, rng, 1.0);
    CHECK_MSG(worst(exp_bivector(times_of(-0.5, bivector(vector_mv(t), ein)), nullptr), translator(t, nullptr)) <= 1e-15, "n = " << n);
    CHECK_MSG(worst(exp_bivector(times_of(-0.5 * std::log(2.5), blade(n, plus_e | minus_e)), nullptr), dilator(n, 2.5, nullptr)) <= 1e-15, "n = " << n);
    const Vec bt = gaussian(n, rng, 0.5);
    CHECK_MSG(worst(exp_bivector(times_of(-1.0, product(Product::Geometric, vector_mv(bt), e0(n), nullptr)), nullptr), transversor(bt, nullptr)) <= 1e-15, "n = " << n);
    const Vec d = normalize(gaussian(n, rng, 1.0));
    CHECK_MSG(worst(exp_bivector(times_of(-0.35, bivector(vector_mv(d), blade(n, minus_e))), nullptr), boost(d, 0.7, nullptr)) <= 1e-15, "n = " << n);
    // Bivectors of every kind against the series.
    std::vector<Vec> cases = {times_of(-0.5, bivector(vector_mv(t), ein)), times_of(0.8, blade(n, plus_e | minus_e)),
                              bivector(vector_mv(gaussian(n, rng, 1.0)), blade(n, minus_e))};
    if (n >= 2) {
      const Vec e12 = bivector(blade(n, 1), blade(n, 2));
      cases.push_back(times_of(1.1, e12));                                                     // rotation
      cases.push_back(plus(times_of(0.9, e12), blade(n, plus_e | minus_e), 0.6));            // rotation and dilation
      cases.push_back(plus(times_of(2.9, e12), bivector(blade(n, 1), ein), 0.7));            // rotation about a point
      cases.push_back(bivector(vector_mv(gaussian(n, rng, 1.0)), vector_mv(gaussian(n, rng, 1.0))));
    }
    if (n >= 3) cases.push_back(plus(times_of(1.7, bivector(blade(n, 1), blade(n, 2))), bivector(blade(n, 4), ein), -0.8));  // screw
    Vec general(size, 0.0);
    for (std::size_t i = 0; i < size; ++i) {
      if (grade_of(i) == 2) general[i] = 0.6 * rng.normal();
    }
    cases.push_back(general);
    for (const Vec& B : cases) {
      const Vec want = series_exp(B);
      CHECK_MSG(worst(exp_bivector(B, nullptr), want) <= 1e-13 * (1.0 + largest(want)), "n = " << n << " off by " << worst(exp_bivector(B, nullptr), want));
    }
    CHECK((exp_bivector(Vec(size, 0.0), nullptr)) == (blade(n, 0)));
    CHECK_THROWS(exp_bivector(blade(n, 1), nullptr));
    // Logarithms: back to the bivector, or (for a motor) back to the versor.
    std::vector<Vec> logs = {times_of(-0.5, bivector(vector_mv(t), ein)), times_of(0.8, blade(n, plus_e | minus_e)),
                             times_of(-0.35, bivector(vector_mv(d), blade(n, minus_e))), times_of(1e-9, blade(n, plus_e | minus_e))};
    std::vector<Vec> versors = {translator(t, nullptr), dilator(n, 3.0, nullptr), boost(d, 1.4, nullptr)};
    if (n >= 2) {
      const Vec e12 = bivector(blade(n, 1), blade(n, 2));
      logs.push_back(times_of(1.4, e12));
      logs.push_back(times_of(1e-8, e12));
      logs.push_back(plus(times_of(1.2, e12), bivector(blade(n, 1), ein), 0.7));
      logs.push_back(plus(times_of(0.9, e12), blade(n, plus_e | minus_e), 0.6));  // two planes: a turn and a scaling
      versors.push_back(motor(gaussian(n, rng, 1.0), e12, 2.5, nullptr));
      versors.push_back(rotor(e12, 3.0, nullptr));
      versors.push_back(sphere_rotor(gaussian(n, rng, 1.0), gaussian(n, rng, 1.0), nullptr));
    }
    if (n >= 3) {
      logs.push_back(plus(times_of(1.7, bivector(blade(n, 1), blade(n, 2))), bivector(blade(n, 4), ein), -0.8));
      logs.push_back(plus(times_of(1.1, bivector(blade(n, 1), blade(n, 2))), bivector(blade(n, 4), blade(n, minus_e)), 0.5));  // a turn and a boost
      versors.push_back(product(Product::Geometric, translator(axis(n, 2, 1.5), nullptr), motor(gaussian(n, rng, 1.0), bivector(blade(n, 1), blade(n, 2)), 1.0, nullptr), nullptr));
    }
    if (n >= 2) logs.push_back(plus(times_of(0.035, bivector(blade(n, 1), blade(n, 2))), blade(n, plus_e | minus_e), -0.032));  // close angles
    if (n >= 4) {
      const Vec e12 = bivector(blade(n, 1), blade(n, 2));
      const Vec e34 = bivector(blade(n, 4), blade(n, 8));
      logs.push_back(plus(times_of(0.7, e12), e34, 1.9));         // two turns
      logs.push_back(plus(times_of(1.1, e12), e34, 1.1));         // isoclinic: one angle, no one pair of planes
      logs.push_back(plus(times_of(0.675, e12), e34, 2.466));     // cosines of opposite sign and close squares
      // Angles past a half turn in sum: exp(-pi e12) exp(-pi e34) = (-1)(-1) = 1, so the logarithm
      // of the smallest angles is each angle less a half turn.
      CHECK_MSG(worst(log_versor(exp_bivector(plus(times_of(2.2, e12), e34, 2.1), nullptr), nullptr), plus(times_of(2.2 - kPi, e12), e34, 2.1 - kPi)) <= 1e-14,
                "n = " << n);
      CHECK_THROWS(log_versor(exp_bivector(plus(times_of(1.2, e12), e34, kPi - 1.2), nullptr), nullptr));  // a half turn in one part: many logarithms
    }
    for (const Vec& B : logs) CHECK_MSG(worst(log_versor(exp_bivector(B, nullptr), nullptr), B) <= 1e-14 * (1.0 + largest(B)), "n = " << n);
    for (const Vec& V : versors) {
      CHECK_MSG(worst(exp_bivector(log_versor(V, nullptr), nullptr), V) <= 1e-13, "n = " << n);
      const Vec root = sqrt_versor(V, nullptr);
      CHECK_MSG(worst(product(Product::Geometric, root, root, nullptr), V) <= 1e-13, "n = " << n);
    }
    // Interpolation: the ends, and half way between two turns of one plane.
    const Vec V1 = translator(t, nullptr);
    const Vec V2 = dilator(n, 2.0, nullptr);
    CHECK_MSG(worst(interpolate(V1, V2, 0.0, nullptr), V1) <= 1e-15, "n = " << n);
    CHECK_MSG(worst(interpolate(V1, V2, 1.0, nullptr), V2) <= 1e-13, "n = " << n);
    if (n >= 2) {
      const Vec e12 = bivector(blade(n, 1), blade(n, 2));
      CHECK_MSG(worst(interpolate(rotor(e12, 0.4, nullptr), rotor(e12, 1.6, nullptr), 0.5, nullptr), rotor(e12, 1.0, nullptr)) <= 1e-15, "n = " << n);
    }
    CHECK_THROWS(log_versor(blade(n, 1), nullptr));
    CHECK_THROWS(log_versor(times_of(-1.0, dilator(n, 2.0, nullptr)), nullptr));
  }
}

TEST(ecga, the_rest_of_the_algebra_in_the_language) {
  const Run out = run_ok("let a = ga_sphere([0.0, 0.0, 0.0], 2.0);\n"
                         "let b = ga_sphere([3.0, 0.0, 0.0], 2.0);\n"
                         "print(ga_relation(a, b), ga_relation(ga_sphere([0.5, 0.0, 0.0], 1.0), a), ga_kind(ga_lens(a, b)));\n"
                         "let rim = ga_lens(a, b);\n"
                         "print(ga_center(rim), ga_radius2(rim), ga_gap(a, b), ga_signed_distance([1.0, 0.0, 0.0], a));\n"
                         "let pair = ga_round([[1.0, 2.0, 3.0], [0.0, 1.0, 0.0]]);\n"
                         "print(ga_ends(pair), ga_other_end(pair, [1.0, 2.0, 3.0]), ga_kind(pair));\n"
                         "print(ga_grades(ga_einf(3)), ga_scalar(ga_rotor(ga_blade(3, 3), 0.0)), len(ga_exp(ga_blade(3, 3))));\n"
                         "let c = ga_cap([0.0, 0.0, 1.0], 0.5);\n"
                         "print(ga_cap_center(c), ga_cap_radius(c), ga_kind(ga_flat([[0.0, 0.0, 0.0], [1.0, 0.0, 0.0]])));\n");
  CHECK_EQ(out.lines.size(), 5u);
  if (out.lines.size() != 5) return;
  CHECK_EQ(out.lines[0], std::string("overlap inside circle"));
  CHECK_EQ(out.lines[1], std::string("[1.5, 0, 0] 1.75 -1 1"));
  CHECK_EQ(out.lines[2], std::string("[[1, 2, 3], [0, 1, 0]] [0, 1, 0] point pair"));
  CHECK_EQ(out.lines[3], std::string("[1] 1 32"));
  CHECK_EQ(out.lines[4], std::string("[0, 0, 1] 0.5 line"));
  const Run bad = run("print(ga_center(ga_plane([1.0, 0.0, 0.0], 1.0)));\n");
  CHECK(!bad.ok);
  CHECK(bad.errors().find("`ga_center`: a plane has no centre") != std::string::npos);
}
