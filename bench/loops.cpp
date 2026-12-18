// The same program written by hand.
#include <cmath>
#include <cstdint>
#include <cstdio>

static double run(std::int64_t n) {
  std::int64_t hash = 7;
  double total = 0.0;
  for (std::int64_t i = 0; i < n; ++i) {
    hash = (hash * 48271 + i) % 2147483647;
    if (hash % 3 == 0) {
      total = total + std::sqrt(static_cast<double>(hash));
    } else {
      total = total - 0.5;
    }
  }
  return total + static_cast<double>(hash);
}

int main() {
  volatile std::int64_t n = 20000000;
  std::printf("%.6g\n", std::round(run(n) * 1000.0) / 1000.0);
  return 0;
}
