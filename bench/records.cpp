// The same program written by hand.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <variant>
#include <vector>

struct Circle { double r; };
struct Rect { double w, h; };
struct Tri { double a, b, c; };
struct Dot {};
using Shape = std::variant<Circle, Rect, Tri, Dot>;

struct Body {
  double x;
  double v;
  std::int64_t hits;
};

static double area(const Shape& s) {
  switch (s.index()) {
    case 0: {
      const double r = std::get<0>(s).r;
      return 3.141592653589793 * r * r;
    }
    case 1: return std::get<1>(s).w * std::get<1>(s).h;
    case 2: {
      const Tri& t = std::get<2>(s);
      const double p = (t.a + t.b + t.c) / 2.0;
      return std::sqrt(p * (p - t.a) * (p - t.b) * (p - t.c));
    }
    default: return 0.0;
  }
}

int main() {
  volatile std::int64_t n = 400000;
  std::vector<Shape> all;
  for (std::int64_t i = 0; i < n; ++i) {
    const double k = static_cast<double>(i % 97) + 1.0;
    if (i % 4 == 0) {
      all.push_back(Circle{k});
    } else if (i % 4 == 1) {
      all.push_back(Rect{k, k + 2.0});
    } else if (i % 4 == 2) {
      all.push_back(Tri{k + 3.0, k + 4.0, k + 5.0});
    } else {
      all.push_back(Dot{});
    }
  }
  double sum = 0.0;
  for (int round = 0; round < 10; ++round) {
    for (const Shape& s : all) sum += area(s);
  }
  std::vector<Body> bodies;
  for (std::int64_t i = 0; i < 1000; ++i) bodies.push_back(Body{static_cast<double>(i), static_cast<double>(i % 7) - 3.0, 0});
  for (int step = 0; step < 2000; ++step) {
    for (std::size_t i = 0; i < bodies.size(); ++i) {
      bodies.at(i).x += bodies.at(i).v * 0.01;
      if (bodies.at(i).x < 0.0 || bodies.at(i).x > 1000.0) {
        bodies.at(i).v = 0.0 - bodies.at(i).v;
        bodies.at(i).hits += 1;
      }
    }
  }
  std::int64_t hits = 0;
  double reach = 0.0;
  for (const Body& b : bodies) {
    hits += b.hits;
    reach += b.x;
  }
  std::printf("%lld %lld %lld\n", std::llround(sum), static_cast<long long>(hits), std::llround(reach));
  return 0;
}
