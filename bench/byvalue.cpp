// The same program written by hand: the list is copied in and moved back.
#include <cstdint>
#include <cstdio>
#include <vector>

static std::vector<std::int64_t> bump(const std::vector<std::int64_t>& xs, std::int64_t at) {
  std::vector<std::int64_t> out = xs;
  out.at(static_cast<std::size_t>(at % static_cast<std::int64_t>(out.size()))) += at;
  return out;
}

int main() {
  volatile std::int64_t n = 100000;
  std::vector<std::int64_t> xs;
  for (std::int64_t i = 0; i < n; ++i) xs.push_back(i);
  for (std::int64_t i = 0; i < 5000; ++i) xs = bump(xs, i * 7);
  std::int64_t sum = 0;
  for (const std::int64_t x : xs) sum += x;
  std::printf("%zu %lld\n", xs.size(), static_cast<long long>(sum));
  return 0;
}
