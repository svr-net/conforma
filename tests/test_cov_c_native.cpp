// The runtime of compiled programs (include/conforma/native.hpp), called directly: the
// conversions at the boundary of boxed values, the checks that fail with the place in the
// source, and a value made on first use by several threads at once. Threads are made as the
// runtime makes them: detached, counted out with fetch-add, waited for by spinning; no join.
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "conforma/native.hpp"
#include "test_framework.hpp"

using namespace conforma;
namespace cf = conforma::native;

namespace {

const Span kWhere{7, 3, 1, 0};

/// The message of the Failure `body` throws, after a check that it carries kWhere; "" when none.
template <class F>
std::string failure_of(F body) {
  try {
    body();
  } catch (const cf::Failure& f) {
    CHECK_EQ(f.span.line, kWhere.line);
    CHECK_EQ(f.span.col, kWhere.col);
    return f.what();
  }
  return "";
}

/// The message of the std::exception `body` throws; "" when none.
template <class F>
std::string error_of(F body) {
  try {
    body();
  } catch (const std::exception& e) {
    return e.what();
  }
  return "";
}

/// A type whose boxed form cannot be read: reading it fails with a place of its own.
struct Unreadable {
  int x = 0;
};

/// Runs `body(t)` on `n` detached threads that start together, and spins until every one is done.
template <class F>
void on_threads(unsigned n, F body) {
  auto done = std::make_shared<std::atomic<unsigned>>(0);
  auto go = std::make_shared<std::atomic<bool>>(false);
  for (unsigned t = 0; t < n; ++t) {
    std::thread([t, done, go, body]() {
      while (!go->load(std::memory_order_acquire)) spin_pause();
      body(t);
      done->fetch_add(1, std::memory_order_acq_rel);
    }).detach();
  }
  go->store(true, std::memory_order_release);
  while (done->load(std::memory_order_acquire) != n) spin_pause();
}

}  // namespace

template <>
struct conforma::native::Boxer<Unreadable> {
  static RuntimeValue box(const Unreadable& u) { return static_cast<std::int64_t>(u.x); }
  static Unreadable unbox(const RuntimeValue&) { throw cf::Failure("not readable here", Span{2, 9, 1, 0}); }
};

TEST(cov_native, a_boxed_value_read_as_another_type_fails_where_it_is_read) {
  // A std::exception from the conversion becomes a Failure at the place of the read.
  CHECK(failure_of([] { (void)cf::from<std::int64_t>(RuntimeValue(std::string("seven")), kWhere); }) != "");
  // A Failure keeps its own place.
  try {
    (void)cf::from<Unreadable>(RuntimeValue(std::int64_t{1}), kWhere);
    CHECK(false);
  } catch (const cf::Failure& f) {
    CHECK_EQ(std::string(f.what()), std::string("not readable here"));
    CHECK_EQ(f.span.line, 2);
  }
  CHECK_EQ(cf::from<std::int64_t>(RuntimeValue(std::int64_t{41}), kWhere), std::int64_t{41});
}

TEST(cov_native, a_list_of_numbers_unboxes_into_a_list_of_another_type) {
  const std::vector<std::int64_t> ints = cf::unbox<std::vector<std::int64_t>>(RuntimeValue(std::vector<double>{1.0, 2.0, 3.0}));
  CHECK(ints == (std::vector<std::int64_t>{1, 2, 3}));
  const std::vector<float> floats = cf::unbox<std::vector<float>>(RuntimeValue(std::vector<double>{0.5}));
  CHECK_EQ(floats.size(), 1u);
  if (!floats.empty()) CHECK_EQ(floats[0], 0.5f);
}

TEST(cov_native, an_array_needs_its_number_of_items) {
  ValueList two;
  two.push_back(RuntimeValue(std::int64_t{1}));
  two.push_back(RuntimeValue(std::int64_t{2}));
  CHECK_EQ(error_of([&] { (void)cf::unbox<std::array<std::int64_t, 3>>(RuntimeValue(two)); }),
           std::string("an array of 3 items cannot be made from 2"));
  const auto pair = cf::unbox<std::array<std::int64_t, 2>>(RuntimeValue(two));
  CHECK_EQ(pair[1], std::int64_t{2});
}

TEST(cov_native, an_integer_of_128_bits_from_a_u64_and_from_an_int) {
  CHECK(cf::as_wide(RuntimeValue(std::uint64_t{18446744073709551615ull})) == cf::uint128{18446744073709551615ull});
  // An Int carries its sign up into all 128 bits.
  CHECK(cf::as_wide(RuntimeValue(std::int64_t{-1})) == ~cf::uint128{0});
  CHECK(cf::as_wide(RuntimeValue(std::int64_t{5})) == cf::uint128{5});
}

TEST(cov_native, a_function_and_an_atomic_are_not_read_from_what_they_are_not) {
  CHECK_EQ(error_of([] { (void)cf::unbox<cf::Fn<std::int64_t(std::int64_t)>>(RuntimeValue(FnV{})); }),
           std::string("a function cannot be read from a boxed value"));
  CHECK(error_of([] { (void)cf::unbox<cf::Atomic<std::int64_t>>(RuntimeValue(std::int64_t{3})); }).find("an Atomic is needed here, found ") == 0);
  const cf::Atomic<std::int64_t> cell(9);
  CHECK_EQ(cf::unbox<cf::Atomic<std::int64_t>>(cf::box(cell)).load(), std::int64_t{9});
}

TEST(cov_native, a_float_too_large_for_an_int_fails) {
  CHECK(failure_of([] { (void)cf::int_of(std::numeric_limits<double>::infinity(), kWhere); }) != "");
  CHECK(failure_of([] { (void)cf::int_of(1e19, kWhere); }) != "");
  CHECK_EQ(cf::int_of(-12.75, kWhere), std::int64_t{-12});
}

TEST(cov_native, numbers_qubits_assertions_and_lists_of_bools) {
  CHECK_EQ(cf::number(std::int64_t{4}, kWhere), 4.0);
  CHECK_EQ(cf::number(2.5, kWhere), 2.5);
  // A qubit moves out of its variable; the variable holds nothing afterwards.
  RuntimeValue held(std::int64_t{3});
  const RuntimeValue moved = cf::take(held);
  CHECK(moved == RuntimeValue(std::int64_t{3}));
  CHECK(std::holds_alternative<UnitV>(held.v));
  (void)cf::check(true, kWhere);
  CHECK_EQ(failure_of([] { (void)cf::check(false, kWhere); }), std::string("assertion failed"));
  std::vector<bool> bits = {true, false};
  CHECK(!cf::pop(bits, kWhere));
  CHECK(cf::pop(bits, kWhere));
  CHECK_EQ(failure_of([&] { (void)cf::pop(bits, kWhere); }), std::string("pop from an empty list"));
}

TEST(cov_native, a_shift_of_128_bits_by_a_count_too_large_fails) {
  CHECK(failure_of([] { (void)cf::shl(cf::int128{1}, std::int64_t{128}, kWhere); }).find("128") != std::string::npos);
  CHECK(failure_of([] { (void)cf::shl(cf::uint128{1}, std::int64_t{-1}, kWhere); }) != "");
  CHECK(cf::shl(cf::uint128{1}, std::int64_t{100}, kWhere) == (cf::uint128{1} << 100));
}

TEST(cov_native, every_row_of_a_matrix_needs_as_many_items_as_the_vector) {
  const std::vector<std::vector<double>> ragged = {{1.0, 2.0}, {3.0}};
  CHECK_EQ(failure_of([&] { cf::math_check_rows(ragged, 2, "vector", kWhere); }), std::string("row 1 of the matrix has 1 items, the vector 2"));
  const std::vector<std::vector<double>> even = {{1.0, 2.0}};
  CHECK_EQ(failure_of([&] { (void)cf::math_dots_width(even, ragged, kWhere); }), std::string("row 1 of the second matrix has 1 items, not 2"));
  CHECK_EQ(cf::math_dots_width(even, even, kWhere), 2u);
}

TEST(cov_native, a_value_made_on_first_use_by_threads_at_once_is_made_once) {
  // Each thread reads the box that holds nothing yet; whichever makes the value first puts it in
  // and the others take that one. Every thread sees the same value.
  for (int round = 0; round < 300; ++round) {
    auto box = std::make_shared<cf::Box<std::vector<std::int64_t>>>();
    auto seen = std::make_shared<std::vector<std::atomic<const void*>>>(4);
    on_threads(4, [box, seen](unsigned t) {
      const cf::Box<std::vector<std::int64_t>>& b = *box;
      (*seen)[t].store(&*b, std::memory_order_release);
    });
    for (unsigned t = 1; t < 4; ++t) CHECK((*seen)[t].load(std::memory_order_acquire) == (*seen)[0].load(std::memory_order_acquire));
  }
}
