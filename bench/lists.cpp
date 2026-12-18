// The same program written by hand.
#include <cstdint>
#include <cstdio>
#include <vector>

static std::vector<std::int64_t> build(std::int64_t n) {
  std::vector<std::int64_t> xs;
  for (std::int64_t i = 0; i < n; ++i) xs.push_back((i * 7919) % 10007);
  return xs;
}

static std::int64_t total(const std::vector<std::int64_t>& xs) {
  std::int64_t sum = 0;
  for (const std::int64_t x : xs) sum += x;
  return sum;
}

static std::int64_t inversions(const std::vector<std::int64_t>& xs, std::int64_t window) {
  std::int64_t count = 0;
  const auto n = static_cast<std::int64_t>(xs.size());
  for (std::int64_t i = 0; i < n - window; ++i) {
    for (std::int64_t j = 1; j < window; ++j) {
      if (xs.at(static_cast<std::size_t>(i)) > xs.at(static_cast<std::size_t>(i + j))) ++count;
    }
  }
  return count;
}

int main() {
  volatile std::int64_t n = 300000;
  const std::vector<std::int64_t> xs = build(n);
  std::printf("%zu %lld %lld\n", xs.size(), static_cast<long long>(total(xs)), static_cast<long long>(inversions(xs, 16)));
  return 0;
}
