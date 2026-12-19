// Conforma - elliptic conformal geometric algebra on the fused kernels. See conforma/ecga.hpp.
#include "conforma/ecga.hpp"

#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>

#include "conforma/geometry.hpp"
#include "conforma/math.hpp"

namespace conforma::ecga {

namespace {

constexpr std::uint8_t kIn = CONFORMA_MATH_INPUT;
constexpr std::uint8_t kSc = CONFORMA_MATH_SCALAR;

std::size_t dim_of(const Vec& a, const char* what) {
  const std::size_t n = base_dim(a.size());
  if (n == 0) {
    throw std::invalid_argument(std::string(what) + " has " + std::to_string(a.size()) +
                                " coordinates; a multivector has 2^(n+2) of them: 8, 16, 32, 64, 128 or 256");
  }
  return n;
}

std::size_t dims_of(const Vec& a, const Vec& b) {
  const std::size_t n = dim_of(a, "the first multivector");
  (void)dim_of(b, "the second multivector");
  if (a.size() != b.size()) {
    throw std::invalid_argument("the multivectors have " + std::to_string(a.size()) + " and " + std::to_string(b.size()) +
                                " coordinates, not one number of them");
  }
  return n;
}

void check_base(std::size_t n, const char* what) {
  if (n == 0 || n > kMaxDim) {
    throw std::invalid_argument(std::string(what) + " has " + std::to_string(n) + " coordinates; a point has 1 to " +
                                std::to_string(kMaxDim));
  }
}

std::size_t size_of(std::size_t n) { return std::size_t{1} << (n + 2); }

/// a[i] * f[i] + 0.0 for each coordinate: one map kernel (the + 0.0 turns a -0 into 0).
Vec scaled(const Vec& a, const std::vector<double>& f, const math::Backend* backend) {
  static constexpr std::uint8_t code[] = {kIn, 0, kIn, 1, CONFORMA_MATH_MUL, kSc, 0, CONFORMA_MATH_ADD};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, a.data(), nullptr}, {CONFORMA_MATH_VECTOR, f.data(), nullptr}};
  const double sc[] = {0.0};
  const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 2, sc, 1, a.size(), 1, 1};
  Vec out(a.size());
  const double* x = a.data();
  const double* y = f.data();
  math::offer_map(backend, k, out.data(), [x, y](std::size_t i) { return x[i] * y[i] + 0.0; });
  return out;
}

/// x a[i] + y b[i] + 0.0 for each coordinate: one map kernel.
Vec combine(double x, const Vec& a, double y, const Vec& b, const math::Backend* backend) {
  static constexpr std::uint8_t code[] = {kSc, 0, kIn, 0, CONFORMA_MATH_MUL, kSc, 1, kIn, 1, CONFORMA_MATH_MUL,
                                          CONFORMA_MATH_ADD, kSc, 2, CONFORMA_MATH_ADD};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, a.data(), nullptr}, {CONFORMA_MATH_VECTOR, b.data(), nullptr}};
  const double sc[] = {x, y, 0.0};
  const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 2, sc, 3, a.size(), 1, 1};
  Vec out(a.size());
  const double* p = a.data();
  const double* q = b.data();
  math::offer_map(backend, k, out.data(), [x, y, p, q](std::size_t i) { return x * p[i] + y * q[i] + 0.0; });
  return out;
}

/// A multivector of `size` coordinates, 0 but at index[j], which holds values[j] + 0.0: one
/// map kernel, then the values put in place.
Vec placed(std::size_t size, const std::vector<double>& values, const std::vector<std::size_t>& index,
           const math::Backend* backend) {
  static constexpr std::uint8_t code[] = {kIn, 0, kSc, 0, CONFORMA_MATH_ADD};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, values.data(), nullptr}};
  const double sc[] = {0.0};
  const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 1, sc, 1, values.size(), 1, 1};
  std::vector<double> got(values.size());
  const double* v = values.data();
  math::offer_map(backend, k, got.data(), [v](std::size_t i) { return v[i] + 0.0; });
  Vec out(size, 0.0);
  for (std::size_t j = 0; j < index.size(); ++j) out[index[j]] = got[j];
  return out;
}

/// The point x (or, with r > 0, the sphere about x of radius r) as a vector:
/// x + ((|x|^2 - 1) / 2 - r^2 / 2) e+ + ((|x|^2 + 1) / 2 - r^2 / 2) e-. One sum kernel (|x|^2),
/// then one map kernel over the n + 2 coordinates it sets.
Vec embed(const Vec& x, double r, const math::Backend* backend) {
  const std::size_t n = x.size();
  check_base(n, "the point");
  double q = 0.0;
  {
    static constexpr std::uint8_t code[] = {kIn, 0, kIn, 0, CONFORMA_MATH_MUL};
    const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, x.data(), nullptr}};
    const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 1, nullptr, 0, n, 1, 1};
    const double* p = x.data();
    q = math::offer_sum(backend, k, [p](std::size_t i) { return p[i] * p[i]; });
  }
  // (base + lift * (q / 2)) - lift * (r^2 / 2): base is x, then -1/2 and 1/2; lift is 0 for x.
  std::vector<double> base(x.begin(), x.end());
  std::vector<double> lift(n, 0.0);
  std::vector<std::size_t> index;
  for (std::size_t k = 0; k < n; ++k) index.push_back(std::size_t{1} << k);
  base.push_back(-0.5);
  lift.push_back(1.0);
  index.push_back(std::size_t{1} << n);
  base.push_back(0.5);
  lift.push_back(1.0);
  index.push_back(std::size_t{1} << (n + 1));
  static constexpr std::uint8_t code[] = {kIn, 0, kIn, 1, kSc, 0, kSc, 1, CONFORMA_MATH_MUL, CONFORMA_MATH_MUL, CONFORMA_MATH_ADD,
                                          kIn, 1, kSc, 0, kSc, 2, CONFORMA_MATH_MUL, kSc, 2, CONFORMA_MATH_MUL, CONFORMA_MATH_MUL,
                                          CONFORMA_MATH_SUB};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, base.data(), nullptr}, {CONFORMA_MATH_VECTOR, lift.data(), nullptr}};
  const double sc[] = {0.5, q, r};
  const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 2, sc, 3, base.size(), 1, 1};
  std::vector<double> got(base.size());
  const double* b = base.data();
  const double* l = lift.data();
  math::offer_map(backend, k, got.data(), [b, l, q, r](std::size_t i) { return (b[i] + l[i] * (0.5 * q)) - l[i] * (0.5 * r * r); });
  Vec out(size_of(n), 0.0);
  for (std::size_t j = 0; j < index.size(); ++j) out[index[j]] = got[j];
  return out;
}

}  // namespace

std::size_t base_dim(std::size_t size) noexcept {
  for (std::size_t n = 1; n <= kMaxDim; ++n) {
    if (size == size_of(n)) return n;
  }
  return 0;
}

int grade_of(std::size_t i) noexcept {
  int g = 0;
  for (; i != 0; i &= i - 1) ++g;
  return g;
}

double blade_factor(std::size_t n, std::size_t a, std::size_t b) noexcept {
  // The swaps that put the vectors of e_a e_b in increasing order, then the squares of the
  // vectors they share: only e- squares to -1.
  int swaps = 0;
  for (std::size_t x = a >> 1; x != 0; x >>= 1) swaps += grade_of(x & b);
  double f = (swaps & 1) != 0 ? -1.0 : 1.0;
  if (((a & b) >> (n + 1)) & 1U) f = -f;
  return f;
}

Vec product(Product kind, const Vec& a, const Vec& b, const math::Backend* backend) {
  const std::size_t n = dims_of(a, b);
  const std::size_t size = a.size();
  // Row k of the grid: the coordinates of b moved to i (b[i xor k]) and the factors of the
  // pairs (e_i e_(i xor k), or 0 where the kind of product drops the pair).
  std::vector<double> moved(size * size);
  std::vector<double> factors(size * size);
  std::vector<const double*> moved_rows(size);
  std::vector<const double*> factor_rows(size);
  for (std::size_t k = 0; k < size; ++k) {
    for (std::size_t i = 0; i < size; ++i) {
      const std::size_t j = i ^ k;
      const bool kept = kind == Product::Geometric || (kind == Product::Outer && (i & j) == 0) ||
                        (kind == Product::Inner && (i & j) == i);
      moved[k * size + i] = b[j];
      factors[k * size + i] = kept ? blade_factor(n, i, j) : 0.0;
    }
    moved_rows[k] = moved.data() + k * size;
    factor_rows[k] = factors.data() + k * size;
  }
  static constexpr std::uint8_t code[] = {kIn, 0, kIn, 1, CONFORMA_MATH_MUL, kIn, 2, CONFORMA_MATH_MUL};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, a.data(), nullptr},
                                    {CONFORMA_MATH_BY_ROW, nullptr, moved_rows.data()},
                                    {CONFORMA_MATH_BY_ROW, nullptr, factor_rows.data()}};
  const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 3, nullptr, 0, size, size, 1};
  Vec out(size);
  const double* x = a.data();
  const double* const* m = moved_rows.data();
  const double* const* f = factor_rows.data();
  math::offer_grid(backend, k, out.data(), [x, m, f](std::size_t r, std::size_t, std::size_t i) { return x[i] * m[r][i] * f[r][i]; });
  return out;
}

Vec reverse(const Vec& a, const math::Backend* backend) {
  (void)dim_of(a, "the multivector");
  std::vector<double> f(a.size());
  for (std::size_t i = 0; i < a.size(); ++i) {
    const int g = grade_of(i);
    f[i] = ((g * (g - 1) / 2) & 1) != 0 ? -1.0 : 1.0;
  }
  return scaled(a, f, backend);
}

Vec grade(const Vec& a, int k, const math::Backend* backend) {
  (void)dim_of(a, "the multivector");
  std::vector<double> f(a.size());
  for (std::size_t i = 0; i < a.size(); ++i) f[i] = grade_of(i) == k ? 1.0 : 0.0;
  return scaled(a, f, backend);
}

Vec dual(const Vec& a, const math::Backend* backend) {
  const std::size_t n = dim_of(a, "the multivector");
  // I^-1 = ~I / (I ~I), and I ~I is the product of the squares: -1 (e-).
  const int m = static_cast<int>(n + 2);
  const double reversed = ((m * (m - 1) / 2) & 1) != 0 ? -1.0 : 1.0;
  Vec inverse(a.size(), 0.0);
  inverse.back() = -reversed;
  return product(Product::Geometric, a, inverse, backend);
}

Vec undual(const Vec& a, const math::Backend* backend) {
  (void)dim_of(a, "the multivector");
  Vec pseudoscalar(a.size(), 0.0);
  pseudoscalar.back() = 1.0;
  return product(Product::Geometric, a, pseudoscalar, backend);
}

double norm(const Vec& a, const math::Backend* backend) {
  const std::size_t n = dim_of(a, "the multivector");
  // <a ~a>_0 = the sum of a_i^2 e_i ~e_i, and e_i ~e_i is the product of the squares of its vectors.
  std::vector<double> squares(a.size());
  for (std::size_t i = 0; i < a.size(); ++i) squares[i] = ((i >> (n + 1)) & 1U) != 0 ? -1.0 : 1.0;
  double total = 0.0;
  {
    static constexpr std::uint8_t code[] = {kIn, 0, kIn, 0, CONFORMA_MATH_MUL, kIn, 1, CONFORMA_MATH_MUL};
    const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, a.data(), nullptr}, {CONFORMA_MATH_VECTOR, squares.data(), nullptr}};
    const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 2, nullptr, 0, a.size(), 1, 1};
    const double* x = a.data();
    const double* s = squares.data();
    total = math::offer_sum(backend, k, [x, s](std::size_t i) { return x[i] * x[i] * s[i]; });
  }
  return std::sqrt(std::fabs(total));  // one value: no kernel for it
}

Vec blade(std::size_t n, std::size_t index) {
  check_base(n, "the base");
  if (index >= size_of(n)) {
    throw std::invalid_argument("blade " + std::to_string(index) + " is not one of the " + std::to_string(size_of(n)) +
                                " of a base of " + std::to_string(n));
  }
  Vec out(size_of(n), 0.0);
  out[index] = 1.0;
  return out;
}

Vec e0(std::size_t n) {
  check_base(n, "the base");
  Vec out(size_of(n), 0.0);
  out[std::size_t{1} << n] = -0.5;
  out[std::size_t{1} << (n + 1)] = 0.5;
  return out;
}

Vec einf(std::size_t n) {
  check_base(n, "the base");
  Vec out(size_of(n), 0.0);
  out[std::size_t{1} << n] = 1.0;
  out[std::size_t{1} << (n + 1)] = 1.0;
  return out;
}

Vec point(const Vec& x, const math::Backend* backend) { return embed(x, 0.0, backend); }

Vec unpoint(const Vec& X, const math::Backend* backend) {
  const std::size_t n = dim_of(X, "the point");
  std::vector<double> coords(n);
  for (std::size_t k = 0; k < n; ++k) coords[k] = X[std::size_t{1} << k];
  // -X . einf = X- - X+.
  static constexpr std::uint8_t code[] = {kIn, 0, kSc, 0, kSc, 1, CONFORMA_MATH_SUB, CONFORMA_MATH_DIV, kSc, 2, CONFORMA_MATH_ADD};
  const double minus = X[std::size_t{1} << (n + 1)];
  const double plus = X[std::size_t{1} << n];
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, coords.data(), nullptr}};
  const double sc[] = {minus, plus, 0.0};
  const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 1, sc, 3, n, 1, 1};
  Vec out(n);
  const double* c = coords.data();
  math::offer_map(backend, k, out.data(), [c, minus, plus](std::size_t i) { return c[i] / (minus - plus) + 0.0; });
  return out;
}

Vec sphere(const Vec& c, double r, const math::Backend* backend) { return embed(c, r, backend); }

Vec plane(const Vec& normal, double d, const math::Backend* backend) {
  const std::size_t n = normal.size();
  check_base(n, "the normal");
  std::vector<double> values(normal.begin(), normal.end());
  std::vector<std::size_t> index;
  for (std::size_t k = 0; k < n; ++k) index.push_back(std::size_t{1} << k);
  values.push_back(d);
  index.push_back(std::size_t{1} << n);
  values.push_back(d);
  index.push_back(std::size_t{1} << (n + 1));
  return placed(size_of(n), values, index, backend);
}

Vec meet(const Vec& a, const Vec& b, const math::Backend* backend) {
  (void)dims_of(a, b);
  return undual(product(Product::Outer, dual(a, backend), dual(b, backend), backend), backend);
}

Vec join(const Vec& a, const Vec& b, const math::Backend* backend) { return product(Product::Outer, a, b, backend); }

Vec rotor(const Vec& b, double angle, const math::Backend* backend) {
  const std::size_t n = dim_of(b, "the plane of the rotor");
  const double size = norm(b, backend);
  if (!(size > 0.0) || !std::isfinite(size)) throw std::invalid_argument("the plane of a rotor is a bivector whose norm is above 0");
  const double c = std::cos(0.5 * angle);
  const double s = std::sin(0.5 * angle);
  return combine(c, blade(n, 0), -(s / size), b, backend);
}

Vec translator(const Vec& t, const math::Backend* backend) {
  const std::size_t n = t.size();
  check_base(n, "the translation");
  std::vector<std::size_t> index;
  for (std::size_t k = 0; k < n; ++k) index.push_back(std::size_t{1} << k);
  const Vec moved = product(Product::Geometric, placed(size_of(n), std::vector<double>(t.begin(), t.end()), index, backend),
                            einf(n), backend);
  return combine(1.0, blade(n, 0), -0.5, moved, backend);
}

Vec dilator(std::size_t n, double s, const math::Backend* backend) {
  check_base(n, "the base");
  if (!(s > 0.0) || !std::isfinite(s)) throw std::invalid_argument("a dilation scales by a factor above 0");
  const double l = std::log(s);
  const Vec boost = blade(n, (std::size_t{1} << n) | (std::size_t{1} << (n + 1)));  // e+ e- = einf ^ e0
  return combine(std::cosh(0.5 * l), blade(n, 0), -std::sinh(0.5 * l), boost, backend);
}

Vec apply(const Vec& v, const Vec& x, const math::Backend* backend) {
  (void)dims_of(v, x);
  return product(Product::Geometric, product(Product::Geometric, v, x, backend), reverse(v, backend), backend);
}

double dist(const Vec& X, const Vec& Y, const math::Backend* backend) {
  const std::size_t n = dims_of(X, Y);
  Manifold m;
  m.dim = n;
  m.kappa = 1.0;
  m.model = Model::Elliptic;
  m.backend = backend;
  return m.geodesic(normalize(unpoint(X, backend)), normalize(unpoint(Y, backend)));
}

}  // namespace conforma::ecga
