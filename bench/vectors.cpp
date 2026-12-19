// The same program written by hand: one loop for the map, one for the dot.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

static double run(std::int64_t n, std::int64_t reps) {
  std::vector<double> a;
  std::vector<double> b;
  for (std::int64_t i = 0; i < n; ++i) {
    const double t = static_cast<double>(i);
    a.push_back(t * 0.000001);
    b.push_back(1.0 / (1.0 + t));
  }
  std::vector<double> c(a.size(), 0.0);
  double total = 0.0;
  for (std::int64_t r = 0; r < reps; ++r) {
    for (std::size_t i = 0; i < c.size(); ++i) c[i] = a[i] * 0.5 + b[i] - c[i] * 0.25;
    double dot = 0.0;
    for (std::size_t i = 0; i < c.size(); ++i) dot += c[i] * b[i];
    total = total + dot;
  }
  double squares = 0.0;
  for (const double x : c) squares += x * x;
  return total + std::sqrt(squares);
}

int main() {
  volatile std::int64_t n = 1000000;
  volatile std::int64_t reps = 100;
  std::printf("%.6g\n", run(n, reps));
  return 0;
}
