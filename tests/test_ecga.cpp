// Math part three: the operations on one value of math.h (ABS, SQRT, EXP, ACOS, ASIN), the
// elliptic geometry as batches of fused kernels (d_E, Omega, d_EC, the index), and elliptic
// conformal geometric algebra (src/ecga.cpp) in C++ and in the language.
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "conforma/common.hpp"
#include "conforma/ecga.hpp"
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
