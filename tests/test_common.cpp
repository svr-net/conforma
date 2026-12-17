#include "conforma/common.hpp"
#include "test_framework.hpp"

using conforma::Rng;

TEST(common, rng_same_seed_same_stream) {
  Rng a(1234);
  Rng b(1234);
  for (int i = 0; i < 1000; ++i) CHECK(a.next() == b.next());
  Rng c(1235);
  bool differs = false;
  Rng d(1234);
  for (int i = 0; i < 16; ++i) differs = differs || (c.next() != d.next());
  CHECK(differs);
}

TEST(common, rng_uniform_range_and_mean) {
  Rng r(7);
  double sum = 0.0;
  const int n = 200000;
  for (int i = 0; i < n; ++i) {
    const double u = r.uniform();
    CHECK(u >= 0.0 && u < 1.0);
    sum += u;
  }
  CHECK_NEAR(sum / n, 0.5, 0.01);
}

TEST(common, rng_below_is_in_range) {
  Rng r(99);
  int counts[5] = {0, 0, 0, 0, 0};
  for (int i = 0; i < 50000; ++i) {
    const auto v = r.below(5);
    CHECK(v < 5);
    ++counts[v];
  }
  for (const int c : counts) CHECK_NEAR(c / 50000.0, 0.2, 0.02);
  CHECK(r.below(0) == 0);
  CHECK(r.below(1) == 0);
}

TEST(common, rng_state_roundtrip) {
  Rng a(5);
  for (int i = 0; i < 10; ++i) a.next();
  Rng b(0);
  b.set_state(a.state());
  for (int i = 0; i < 100; ++i) CHECK(a.next() == b.next());
}

TEST(common, json_escape_and_format) {
  CHECK_EQ(conforma::json_escape("a\"b\\c\n"), std::string("a\\\"b\\\\c\\n"));
  CHECK_EQ(conforma::format_double(0.5), std::string("0.5"));
  CHECK_EQ(conforma::format_double(1.0 / 3.0, 4), std::string("0.3333"));
}
