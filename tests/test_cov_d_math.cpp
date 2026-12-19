// The fused kernels of math.hpp and math.cpp below the language: the templates handed a split
// that uses threads (here: a split that runs the ranges backwards on this thread) give the
// digits of the calling thread alone, on big kernels and small ones; descriptions whose items
// are scalars; and a description whose input follows no index.
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "conforma/math.h"
#include "conforma/math.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

/// A split that hands out its ranges one block at a time, the last first: what threads that
/// finish in any order would do, on one thread.
struct Backwards {
  std::size_t* calls;
  template <class Body>
  void operator()(std::size_t count, Body&& body) const {
    ++*calls;
    for (std::size_t at = count; at > 0; --at) body(at - 1, at);
  }
};

std::vector<double> wave(std::size_t n, double phase) {
  std::vector<double> x(n);
  for (std::size_t i = 0; i < n; ++i) x[i] = std::sin(static_cast<double>(i) * 0.37 + phase) * 1e3 + 1.0 / (1.0 + static_cast<double>(i));
  return x;
}

bool same_bits(double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); }

}  // namespace

TEST(cov_d_math, a_split_with_threads_gives_the_digits_of_one_thread) {
  const std::size_t big = math::kParallelItems + 3 * math::kBlock + 5;
  const std::vector<double> x = wave(big, 0.0);
  const std::vector<double> y = wave(big, 1.0);
  std::size_t calls = 0;
  const Backwards split{&calls};
  // map
  std::vector<double> one(big);
  std::vector<double> many(big);
  math::map(big, one.data(), [&](std::size_t i) { return x[i] * y[i]; }, math::OneThread{});
  math::map(big, many.data(), [&](std::size_t i) { return x[i] * y[i]; }, split);
  CHECK(one == many);
  CHECK_EQ(calls, std::size_t{1});
  // sum
  const double s1 = math::sum(big, [&](std::size_t i) { return x[i] * y[i]; }, math::OneThread{});
  const double s2 = math::sum(big, [&](std::size_t i) { return x[i] * y[i]; }, split);
  CHECK(same_bits(s1, s2));
  CHECK_EQ(calls, std::size_t{2});
  // accurate sum
  const math::Pair a1 = math::accurate_sum(big, [&](std::size_t i) { return math::Two{x[i], y[i]}; }, math::OneThread{});
  const math::Pair a2 = math::accurate_sum(big, [&](std::size_t i) { return math::Two{x[i], y[i]}; }, split);
  CHECK(same_bits(math::value_of(a1), math::value_of(a2)));
  CHECK_EQ(calls, std::size_t{3});
  // grids: one column, and 5 by 6 results, over rows of `n` items
  const std::size_t n = math::kParallelItems / 16 + 7;
  std::vector<std::vector<double>> rows;
  for (std::size_t r = 0; r < 18; ++r) rows.push_back(wave(n, 0.1 * static_cast<double>(r)));
  const auto item = [&](std::size_t r, std::size_t c, std::size_t i) { return rows[r][i] * rows[c + 5][i]; };
  const auto two = [&](std::size_t r, std::size_t c, std::size_t i) { return math::Two{rows[r][i], rows[c + 5][i]}; };
  const auto root = [](double t) { return std::sqrt(std::fabs(t)); };
  std::vector<double> g1(18 * 6);
  std::vector<double> g2(18 * 6);
  math::grid(18, 1, n, g1.data(), item, root, math::OneThread{});
  math::grid(18, 1, n, g2.data(), item, root, split);
  CHECK(g1 == g2);
  math::grid(13, 6, n, g1.data(), item, root, math::OneThread{});
  math::grid(13, 6, n, g2.data(), item, root, split);
  CHECK(g1 == g2);
  math::accurate_grid(18, 1, n, g1.data(), two, root, math::OneThread{});
  math::accurate_grid(18, 1, n, g2.data(), two, root, split);
  CHECK(g1 == g2);
  math::accurate_grid(13, 6, n, g1.data(), two, root, math::OneThread{});
  math::accurate_grid(13, 6, n, g2.data(), two, root, split);
  CHECK(g1 == g2);
  CHECK_EQ(calls, std::size_t{7});
}

TEST(cov_d_math, a_small_kernel_does_not_split) {
  const std::size_t small = 3 * math::kBlock + 1;
  const std::vector<double> x = wave(small, 0.5);
  std::size_t calls = 0;
  const Backwards split{&calls};
  std::vector<double> out(small);
  math::map(small, out.data(), [&](std::size_t i) { return x[i] + 1.0; }, split);
  const double s = math::sum(small, [&](std::size_t i) { return x[i]; }, split);
  const math::Pair p = math::accurate_sum(small, [&](std::size_t i) { return math::Two{x[i], 1.0}; }, split);
  std::vector<double> g(4);
  const auto item = [&](std::size_t, std::size_t c, std::size_t i) { return x[i] * static_cast<double>(c + 1); };
  const auto two = [&](std::size_t, std::size_t c, std::size_t i) { return math::Two{x[i], static_cast<double>(c + 1)}; };
  const auto keep = [](double t) { return t; };
  math::grid(2, 2, small, g.data(), item, keep, split);
  math::grid(2, 1, small, g.data(), item, keep, split);
  math::accurate_grid(2, 2, small, g.data(), two, keep, split);
  math::accurate_grid(2, 1, small, g.data(), two, keep, split);
  CHECK_EQ(calls, std::size_t{0});
  CHECK(same_bits(s, math::sum(small, [&](std::size_t i) { return x[i]; }, math::OneThread{})));
  CHECK(same_bits(math::value_of(p), s) || std::fabs(math::value_of(p) - s) < 1e-6);
  CHECK_EQ(out[0], x[0] + 1.0);
}

TEST(cov_d_math, descriptions_whose_items_are_scalars) {
  const std::vector<double> v = {1.0, 2.0, 4.0, 8.0, 16.0};
  const double sc[] = {3.0, 0.5};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, v.data(), nullptr}};
  // A map whose item is a scalar: every item is that number.
  {
    const std::uint8_t code[] = {CONFORMA_MATH_SCALAR, 0, CONFORMA_MATH_SCALAR, 1, CONFORMA_MATH_MUL};
    const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 1, sc, 2, v.size(), 1, 1};
    CHECK_EQ(math::check(k), std::string());
    std::vector<double> out(v.size());
    math::run_described(k, out.data());
    for (const double x : out) CHECK_EQ(x, 1.5);
  }
  // A sum whose item is a scalar: n times that number.
  {
    const std::uint8_t code[] = {CONFORMA_MATH_SCALAR, 0};
    const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 1, sc, 2, v.size(), 1, 1};
    double out = 0.0;
    math::run_described(k, &out);
    CHECK_EQ(out, 15.0);
  }
  // Each operation with a scalar on either side of a vector, in a map.
  const std::uint8_t ops[] = {CONFORMA_MATH_ADD, CONFORMA_MATH_SUB, CONFORMA_MATH_MUL, CONFORMA_MATH_DIV};
  for (const std::uint8_t op : ops) {
    const std::uint8_t left[] = {CONFORMA_MATH_SCALAR, 0, CONFORMA_MATH_INPUT, 0, op};
    const std::uint8_t right[] = {CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_SCALAR, 0, op};
    const conforma_math_kernel kl{CONFORMA_MATH_MAP, left, sizeof left, in, 1, sc, 2, v.size(), 1, 1};
    const conforma_math_kernel kr{CONFORMA_MATH_MAP, right, sizeof right, in, 1, sc, 2, v.size(), 1, 1};
    std::vector<double> ol(v.size());
    std::vector<double> orr(v.size());
    math::run_described(kl, ol.data());
    math::run_described(kr, orr.data());
    for (std::size_t i = 0; i < v.size(); ++i) {
      const double s = 3.0;
      const double x = v[i];
      const double want_l = op == CONFORMA_MATH_ADD ? s + x : op == CONFORMA_MATH_SUB ? s - x : op == CONFORMA_MATH_MUL ? s * x : s / x;
      const double want_r = op == CONFORMA_MATH_ADD ? x + s : op == CONFORMA_MATH_SUB ? x - s : op == CONFORMA_MATH_MUL ? x * s : x / s;
      CHECK_EQ(ol[i], want_l);
      CHECK_EQ(orr[i], want_r);
    }
  }
  // The operations on one value, asin among them, on a vector.
  {
    const std::uint8_t code[] = {CONFORMA_MATH_INPUT, 0, CONFORMA_MATH_SCALAR, 1, CONFORMA_MATH_MUL, CONFORMA_MATH_SCALAR, 1,
                                 CONFORMA_MATH_MUL, CONFORMA_MATH_SCALAR, 1, CONFORMA_MATH_MUL, CONFORMA_MATH_SCALAR, 1,
                                 CONFORMA_MATH_MUL, CONFORMA_MATH_SCALAR, 1, CONFORMA_MATH_MUL, CONFORMA_MATH_ASIN};
    const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 1, sc, 2, v.size(), 1, 1};
    std::vector<double> out(v.size());
    math::run_described(k, out.data());
    CHECK_EQ(out[4], std::asin(0.5));
  }
}

TEST(cov_d_math, an_input_that_follows_no_index_is_refused) {
  const std::vector<double> v = {1.0, 2.0};
  const conforma_math_input in[] = {{7, v.data(), nullptr}};
  const std::uint8_t code[] = {CONFORMA_MATH_INPUT, 0};
  const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 1, nullptr, 0, v.size(), 1, 1};
  CHECK_EQ(math::check(k), std::string("input 0 follows no index"));
}
