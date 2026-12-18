// The same program written by hand.
#include <cstdint>
#include <cstdio>

static std::int64_t fib(std::int64_t n) {
  if (n < 2) return n;
  return fib(n - 1) + fib(n - 2);
}

int main() {
  volatile std::int64_t n = 35;
  std::printf("%lld\n", static_cast<long long>(fib(n)));
  return 0;
}
