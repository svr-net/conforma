// Conformal geometric algebra (src/ecga.cpp, src/ecga_ops.cpp): the refusals each operation
// gives an object it does not take, a batch whose multivectors fill every blade, and the
// relation of a half space to the outside of a ball, the half space named first.
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

#include "conforma/common.hpp"
#include "conforma/ecga.hpp"
#include "conforma/ecga_ops.hpp"
#include "test_framework.hpp"

using namespace conforma;
using namespace conforma::ecga;

namespace {

/// The message of what `f` throws, or "" when it throws nothing.
template <class F>
std::string refusal(F&& f) {
  try {
    f();
  } catch (const std::invalid_argument& e) {
    return e.what();
  }
  return "";
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

/// A multivector of a base of 2 (16 blades) with the given blades set.
Vec mv2(std::initializer_list<std::pair<std::size_t, double>> parts) {
  Vec v(16, 0.0);
  for (const auto& [at, x] : parts) v[at] = x;
  return v;
}

}  // namespace

TEST(cov_d_ecga, a_blade_past_the_last_is_refused) {
  CHECK(has(refusal([] { (void)blade(1, 8); }), "blade 8 is not one of the 8 of a base of 1"));
  CHECK_EQ(blade(1, 7)[7], 1.0);
}

TEST(cov_d_ecga, a_batch_that_fills_every_blade_is_read_in_place) {
  // Every one of the 8 blades of a base of 1 is set in x: the batch is not gathered.
  const Vec a = point({0.5}, nullptr);
  const Vec x = {1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0};
  const Vec y = {8.0, 7.0, 6.0, 5.0, 4.0, 3.0, 2.0, 1.0};
  const std::vector<Vec> one = product_all(a, {x}, nullptr);
  CHECK(one.size() == 1);
  CHECK(one[0] == product(Product::Geometric, a, x, nullptr));
  const std::vector<Vec> applied = apply_all(a, {x}, nullptr);
  CHECK(applied.size() == 1);
  const Vec direct = apply(a, x, nullptr);
  for (std::size_t i = 0; i < direct.size(); ++i) CHECK_NEAR(applied[0][i], direct[i], 1e-9 * (1.0 + std::fabs(direct[i])));
  const std::vector<Vec> two = product_all(a, {x, y}, nullptr);
  CHECK(two[0] == product(Product::Geometric, a, x, nullptr));
  CHECK(two[1] == product(Product::Geometric, a, y, nullptr));
}

TEST(cov_d_ecga, objects_an_operation_does_not_take_are_refused) {
  // A multivector of a size no base has: the message lists the sizes there are.
  const std::string sizes = refusal([] { (void)center(Vec(5, 1.0), nullptr); });
  CHECK(has(sizes, "has 5 coordinates; a multivector has 2^(n+2) of them: 8, 16, "));
  CHECK(has(sizes, " or "));
  // e0 has an e+ part: no cap.
  CHECK(has(refusal([] { (void)cap_center(e0(2), nullptr); }), "this is not a cap of the unit sphere"));
  // Three points of a line make no round of a line.
  CHECK(has(refusal([] { (void)round_through({{0.0}, {1.0}, {2.0}}, nullptr); }), "goes through at most 2 points, not 3"));
  // A point pair with one end at infinity: a flat point.
  const Vec flat_point = product(Product::Outer, point({1.0, 2.0}, nullptr), einf(2), nullptr);
  CHECK(has(refusal([&] { (void)ends(flat_point, nullptr); }), "one end of this point pair is at infinity"));
  // A point is null: it makes no angle.
  CHECK(has(refusal([] { (void)inversive(point({1.0, 0.0}, nullptr), sphere({0.0, 0.0}, 1.0, nullptr), nullptr); }),
            "a null object"));
  // Multivectors of two sizes, and a point of no coordinates.
  CHECK(has(refusal([] { (void)inversive(Vec(8, 1.0), Vec(16, 1.0), nullptr); }), "have 8 and 16 coordinates, not one number of them"));
  CHECK(has(refusal([] { (void)round_through({Vec{}}, nullptr); }), "a point has 0 coordinates; a point has 1 to "));
  // A point of three coordinates and a cap of a plane.
  CHECK(has(refusal([] { (void)cap_distance({1.0, 0.0, 0.0}, cap({1.0, 0.0}, 0.5, nullptr), nullptr); }),
            "the point has 3 coordinates where the multivector's space has 2"));
  // A plane has no radical plane with a sphere.
  CHECK(has(refusal([] { (void)radical(plane({1.0, 0.0}, 0.0, nullptr), sphere({0.0, 0.0}, 1.0, nullptr), nullptr); }),
            "a plane has no radical plane"));
}

TEST(cov_d_ecga, the_centre_of_a_sphere_given_as_a_vector) {
  const Vec c = center(sphere({1.0, 2.0}, 0.5, nullptr), nullptr);
  CHECK_NEAR(c[0], 1.0, 1e-12);
  CHECK_NEAR(c[1], 2.0, 1e-12);
}

TEST(cov_d_ecga, a_half_space_and_the_outside_of_a_ball_the_half_space_first) {
  const Vec H = plane({1.0, 0.0}, 0.0, nullptr);
  Vec outside = sphere({-3.0, 0.0}, 1.0, nullptr);
  for (double& x : outside) x = -x;
  CHECK_EQ(relation(outside, H, nullptr), std::string("contains"));
  CHECK_EQ(relation(H, outside, nullptr), std::string("inside"));
  // A ball on the other side: no side to swap.
  CHECK_EQ(relation(H, sphere({-3.0, 0.0}, 1.0, nullptr), nullptr), std::string("disjoint"));
}

TEST(cov_d_ecga, versors_that_are_no_exponential_have_no_logarithm) {
  // Two planes with a part of grade 4 that do not commute as an exponential's would.
  const Vec two = mv2({{0, 1.0}, {3, 0.2}, {5, 0.3}, {15, 0.5}});
  CHECK(has(refusal([&] { (void)log_versor(two, nullptr); }), "the exponential of at most two commuting planes"));
  // e1e2 and e+e- commute but are not one plane: no part of grade 4 to make them two.
  const Vec one = mv2({{0, 1.0}, {3, 0.3}, {12, 0.4}});
  CHECK(has(refusal([&] { (void)log_versor(one, nullptr); }), "or of two commuting planes; this one is not"));
}
