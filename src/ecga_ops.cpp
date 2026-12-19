// Conforma - the rest of elliptic conformal geometric algebra on the fused kernels: objects
// and relations, conformal maps, grades, inverses, exp and log. See conforma/ecga_ops.hpp.
#include "conforma/ecga_ops.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

#include "conforma/math.hpp"

namespace conforma::ecga {

namespace {

constexpr std::uint8_t kIn = CONFORMA_MATH_INPUT;
constexpr std::uint8_t kSc = CONFORMA_MATH_SCALAR;
constexpr double kEps = std::numeric_limits<double>::epsilon();
constexpr double kPi = 3.14159265358979323846;
/// A part this many times smaller than the whole is read as 0 when an object is classified
/// (its grade, its kind, whether two boundaries touch): a few products leave less rounding.
constexpr double kZero = 0x1p-40;

using std::invalid_argument;

std::size_t size_of(std::size_t n) { return std::size_t{1} << (n + 2); }
std::size_t plus_bit(std::size_t n) { return std::size_t{1} << n; }
std::size_t minus_bit(std::size_t n) { return std::size_t{1} << (n + 1); }

std::string number(double x) {
  std::string s = std::to_string(x);
  while (s.size() > 1 && s.back() == '0') s.pop_back();
  if (!s.empty() && s.back() == '.') s.pop_back();
  return s;
}

std::string sizes() {
  std::string out;
  for (std::size_t n = 1; n <= kMaxDim; ++n) {
    if (n > 1) out += n == kMaxDim ? " or " : ", ";
    out += std::to_string(size_of(n));
  }
  return out;
}

std::size_t dim_of(const Vec& a, const char* what) {
  const std::size_t n = base_dim(a.size());
  if (n == 0) {
    throw invalid_argument(std::string(what) + " has " + std::to_string(a.size()) + " coordinates; a multivector has 2^(n+2) of them: " +
                           sizes());
  }
  return n;
}

std::size_t dims_of(const Vec& a, const Vec& b, const char* first = "the first multivector", const char* second = "the second multivector") {
  const std::size_t n = dim_of(a, first);
  (void)dim_of(b, second);
  if (a.size() != b.size()) {
    throw invalid_argument("the multivectors have " + std::to_string(a.size()) + " and " + std::to_string(b.size()) +
                           " coordinates, not one number of them");
  }
  return n;
}

void check_base(std::size_t n, const char* what) {
  if (n == 0 || n > kMaxDim) {
    throw invalid_argument(std::string(what) + " has " + std::to_string(n) + " coordinates; a point has 1 to " + std::to_string(kMaxDim));
  }
}

void check_point(const Vec& p, std::size_t n, const char* what) {
  if (p.size() != n) {
    throw invalid_argument(std::string(what) + " has " + std::to_string(p.size()) + " coordinates where the multivector's space has " +
                           std::to_string(n));
  }
}

double max_abs(const Vec& a) {
  double m = 0.0;
  for (const double x : a) m = std::max(m, std::fabs(x));
  return m;
}

// --- kernels ------------------------------------------------------------------------------

/// out[i] = f[i] a[i] + 0.0: one map kernel (the + 0.0 turns a -0 into 0).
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

/// out[i] = x a[i] + y b[i] + 0.0: one map kernel.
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

/// out[i] = x a[i] + 0.0: one map kernel.
Vec times(double x, const Vec& a, const math::Backend* backend) {
  static constexpr std::uint8_t code[] = {kSc, 0, kIn, 0, CONFORMA_MATH_MUL, kSc, 1, CONFORMA_MATH_ADD};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, a.data(), nullptr}};
  const double sc[] = {x, 0.0};
  const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 1, sc, 2, a.size(), 1, 1};
  Vec out(a.size());
  const double* p = a.data();
  math::offer_map(backend, k, out.data(), [x, p](std::size_t i) { return x * p[i] + 0.0; });
  return out;
}

/// The sum of a[i] b[i] w[i]: one sum kernel.
double weighted(const Vec& a, const Vec& b, const std::vector<double>& w, const math::Backend* backend) {
  static constexpr std::uint8_t code[] = {kIn, 0, kIn, 1, CONFORMA_MATH_MUL, kIn, 2, CONFORMA_MATH_MUL};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, a.data(), nullptr},
                                    {CONFORMA_MATH_VECTOR, b.data(), nullptr},
                                    {CONFORMA_MATH_VECTOR, w.data(), nullptr}};
  const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 3, nullptr, 0, a.size(), 1, 1};
  const double* x = a.data();
  const double* y = b.data();
  const double* z = w.data();
  return math::offer_sum(backend, k, [x, y, z](std::size_t i) { return x[i] * y[i] * z[i]; });
}

/// The sum of a[i]^2: one sum kernel.
double sum_squares(const Vec& a, const math::Backend* backend) {
  static constexpr std::uint8_t code[] = {kIn, 0, kIn, 0, CONFORMA_MATH_MUL};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, a.data(), nullptr}};
  const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 1, nullptr, 0, a.size(), 1, 1};
  const double* x = a.data();
  return math::offer_sum(backend, k, [x](std::size_t i) { return x[i] * x[i]; });
}

double length(const Vec& a, const math::Backend* backend) { return std::sqrt(sum_squares(a, backend)); }

/// The sum of |a[i] b[i] w[i]|: the scale of the rounding of weighted(a, b, w).
double weighted_abs(const Vec& a, const Vec& b, const std::vector<double>& w, const math::Backend* backend) {
  static constexpr std::uint8_t code[] = {kIn, 0, kIn, 1, CONFORMA_MATH_MUL, kIn, 2, CONFORMA_MATH_MUL, CONFORMA_MATH_ABS};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, a.data(), nullptr},
                                    {CONFORMA_MATH_VECTOR, b.data(), nullptr},
                                    {CONFORMA_MATH_VECTOR, w.data(), nullptr}};
  const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 3, nullptr, 0, a.size(), 1, 1};
  const double* x = a.data();
  const double* y = b.data();
  const double* z = w.data();
  return math::offer_sum(backend, k, [x, y, z](std::size_t i) { return std::fabs(x[i] * y[i] * z[i]); });
}

/// A multivector of `size` coordinates, 0 but at index[j], which holds values[j] * f[j] + 0.0:
/// one map kernel, then the values put in place.
Vec placed(std::size_t size, const std::vector<double>& values, const std::vector<double>& f, const std::vector<std::size_t>& index,
           const math::Backend* backend) {
  const Vec got = scaled(values, f, backend);
  Vec out(size, 0.0);
  for (std::size_t j = 0; j < index.size(); ++j) out[index[j]] = got[j];
  return out;
}

/// The vector x_1 e1 + ... + x_n en of the algebra of n = x.size().
Vec vector_of(const Vec& x, const math::Backend* backend) {
  const std::size_t n = x.size();
  std::vector<std::size_t> index;
  for (std::size_t k = 0; k < n; ++k) index.push_back(std::size_t{1} << k);
  return placed(size_of(n), std::vector<double>(x.begin(), x.end()), std::vector<double>(n, 1.0), index, backend);
}

// --- tables of signs ------------------------------------------------------------------------

/// e_i e_i for each blade: the sign of putting its vectors in order times their squares.
std::vector<double> squares(std::size_t n) {
  std::vector<double> f(size_of(n));
  for (std::size_t i = 0; i < f.size(); ++i) f[i] = blade_factor(n, i, i);
  return f;
}

/// e_i ~e_i for each blade: the product of the squares of its vectors (-1 with e-).
std::vector<double> reverse_squares(std::size_t n) {
  std::vector<double> f(size_of(n));
  for (std::size_t i = 0; i < f.size(); ++i) f[i] = ((i >> (n + 1)) & 1U) != 0 ? -1.0 : 1.0;
  return f;
}

/// (-1)^g, (-1)^(g (g - 1) / 2) or (-1)^(g (g + 1) / 2) for each blade of grade g.
enum class Sign { Involute, Conjugate };
std::vector<double> grade_signs(std::size_t size, Sign which) {
  std::vector<double> f(size);
  for (std::size_t i = 0; i < size; ++i) {
    const int g = grade_of(i);
    const int e = which == Sign::Involute ? g : g * (g + 1) / 2;
    f[i] = (e & 1) != 0 ? -1.0 : 1.0;
  }
  return f;
}

/// 1 where the blade's grade is in `mask` (bit g for grade g), else 0.
std::vector<double> grade_mask(std::size_t size, unsigned mask) {
  std::vector<double> f(size);
  for (std::size_t i = 0; i < size; ++i) f[i] = ((mask >> grade_of(i)) & 1U) != 0 ? 1.0 : 0.0;
  return f;
}

/// The grades (bit g for grade g) of the coordinates larger than kZero times the largest.
unsigned grades_present(const Vec& a) {
  const double m = max_abs(a);
  unsigned mask = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::fabs(a[i]) > kZero * m) mask |= 1U << grade_of(i);
  }
  return mask;
}

/// The one grade of a multivector (its other parts below kZero of it): -1 for 0, -2 for
/// a multivector of more than one grade.
int single_grade(const Vec& a) {
  const unsigned mask = grades_present(a);
  if (mask == 0) return -1;
  if ((mask & (mask - 1)) != 0) return -2;
  int g = 0;
  while (((mask >> g) & 1U) == 0) ++g;
  return g;
}

/// X . einf of the vector part of X: X+ - X-.
double einf_dot(const Vec& x, std::size_t n) { return x[plus_bit(n)] - x[minus_bit(n)]; }

/// ~v / <v ~v>_0 with no check that v ~v is a number (for the blades and versors made here).
Vec inverse_of_versor(const Vec& v, const math::Backend* backend, const char* what) {
  const std::size_t n = dim_of(v, what);
  const double k = weighted(v, v, reverse_squares(n), backend);
  if (!(std::fabs(k) > kZero * kZero * sum_squares(v, backend)) || !std::isfinite(k)) {
    throw invalid_argument(std::string(what) + " has no inverse: v ~v is 0 (a null blade, such as a point or a tangent)");
  }
  return times(1.0 / k, reverse(v, backend), backend);
}

Vec one(std::size_t n) { return blade(n, 0); }

}  // namespace

// --- objects of a meaning engine ------------------------------------------------------------

Vec cap(const Vec& u, double alpha, const math::Backend* backend) {
  const std::size_t n = u.size();
  check_base(n, "the centre of the cap");
  if (!(alpha >= 0.0 && alpha <= kPi)) throw invalid_argument("the angular radius of a cap is from 0 to pi, not " + number(alpha));
  const double len = length(u, backend);
  if (!(len > 0.0) || !std::isfinite(len)) throw invalid_argument("the centre of a cap is a direction: a vector that is not 0");
  std::vector<double> values(u.begin(), u.end());
  values.push_back(std::cos(alpha));
  std::vector<double> f(n, 1.0 / len);
  f.push_back(1.0);
  std::vector<std::size_t> index;
  for (std::size_t k = 0; k < n; ++k) index.push_back(std::size_t{1} << k);
  index.push_back(minus_bit(n));
  return placed(size_of(n), values, f, index, backend);
}

namespace {
/// The cap's vector, checked: a vector at right angles to the unit sphere (no e+).
std::size_t checked_cap(const Vec& a) {
  const std::size_t n = dim_of(a, "the cap");
  if (single_grade(a) != 1 || std::fabs(a[plus_bit(n)]) > kZero * max_abs(a)) {
    throw invalid_argument("this is not a cap of the unit sphere (a vector u + c e-, as ga_cap makes)");
  }
  return n;
}
}  // namespace

Vec cap_center(const Vec& a, const math::Backend* backend) {
  (void)checked_cap(a);
  const Vec e = euclid(a, backend);
  const double len = length(e, backend);
  if (!(len > 0.0)) throw invalid_argument("this cap has no centre: its vector is a multiple of e-");
  return times(1.0 / len, e, backend);
}

double cap_radius(const Vec& a, const math::Backend* backend) {
  const std::size_t n = checked_cap(a);
  const double len = length(euclid(a, backend), backend);
  if (!(len > 0.0)) throw invalid_argument("this cap has no radius: its vector is a multiple of e-");
  return std::acos(std::clamp(a[minus_bit(n)] / len, -1.0, 1.0));
}

double cap_distance(const Vec& x, const Vec& a, const math::Backend* backend) {
  const std::size_t n = checked_cap(a);
  check_point(x, n, "the point");
  const Vec u = cap_center(a, backend);
  const double lx = length(x, backend);
  if (!(lx > 0.0)) throw invalid_argument("the point of the sphere is a direction: a vector that is not 0");
  // The angle from the centre as atan2 of the parts of x across and along u: to the last
  // digits at every angle (an arc cosine of the dot loses them near 0 and pi).
  const double along = weighted(x, u, std::vector<double>(n, 1.0), backend);
  const double across = length(combine(1.0, x, -along, u, backend), backend);
  return cap_radius(a, backend) - std::atan2(across, along);
}

Vec round_through(const std::vector<Vec>& points, const math::Backend* backend) {
  if (points.empty()) throw invalid_argument("a round goes through at least one point");
  const std::size_t n = points[0].size();
  check_base(n, "a point");
  if (points.size() > n + 1) {
    throw invalid_argument("a round in " + std::to_string(n) + " dimensions goes through at most " + std::to_string(n + 1) + " points, not " +
                           std::to_string(points.size()));
  }
  Vec x = point(points[0], backend);
  for (std::size_t i = 1; i < points.size(); ++i) {
    check_point(points[i], n, "a point");
    x = product(Product::Outer, x, point(points[i], backend), backend);
  }
  if (max_abs(x) == 0.0) throw invalid_argument("the points span no round: two are the same, or they lie on a smaller round");
  return x;
}

Vec flat_through(const std::vector<Vec>& points, const math::Backend* backend) {
  if (points.empty()) throw invalid_argument("a flat goes through at least one point");
  const std::size_t n = points[0].size();
  check_base(n, "a point");
  if (points.size() > n) {
    throw invalid_argument("a flat in " + std::to_string(n) + " dimensions goes through at most " + std::to_string(n) + " points, not " +
                           std::to_string(points.size()));
  }
  const Vec x = product(Product::Outer, round_through(points, backend), einf(n), backend);
  if (max_abs(x) == 0.0) throw invalid_argument("the points span no flat: two are the same, or they lie on a smaller flat");
  return x;
}

Vec center(const Vec& x, const math::Backend* backend) {
  const std::size_t n = dim_of(x, "the round");
  const int g = single_grade(x);
  if (g == 1) {
    if (std::fabs(einf_dot(x, n)) <= kZero * max_abs(x)) throw invalid_argument("a plane has no centre");
    return unpoint(x, backend);
  }
  if (g < 2) throw invalid_argument("this is not a round: a sphere as a vector, or the outer product of points");
  const Vec y = grade(product(Product::Geometric, product(Product::Geometric, x, einf(n), backend), x, backend), 1, backend);
  if (std::fabs(einf_dot(y, n)) <= kZero * max_abs(y)) throw invalid_argument("a flat has no centre");
  return unpoint(y, backend);
}

double radius2(const Vec& x, const math::Backend* backend) {
  const std::size_t n = dim_of(x, "the round");
  const int g = single_grade(x);
  const std::vector<double> sq = squares(n);
  if (g == 1) {
    const double d = einf_dot(x, n);
    if (std::fabs(d) <= kZero * max_abs(x)) throw invalid_argument("a plane has no radius");
    return weighted(x, x, sq, backend) / (d * d);
  }
  if (g < 2) throw invalid_argument("this is not a round: a sphere as a vector, or the outer product of points");
  std::vector<double> w = grade_signs(x.size(), Sign::Involute);
  for (std::size_t i = 0; i < w.size(); ++i) w[i] *= sq[i];
  const double num = weighted(x, x, w, backend);
  const Vec e = product(Product::Inner, einf(n), x, backend);
  const double den = weighted(e, e, sq, backend);
  if (!(std::fabs(den) > kZero * kZero * sum_squares(e, backend))) throw invalid_argument("a flat has no radius");
  return num / den;
}

Vec direction(const Vec& x, const math::Backend* backend) {
  const std::size_t n = dim_of(x, "the flat");
  const int g = single_grade(x);
  if (g == 1) {
    if (std::fabs(einf_dot(x, n)) > kZero * max_abs(x)) {
      throw invalid_argument("a sphere has no direction (a plane, a vector with X . einf = 0, has its normal)");
    }
    std::vector<double> f(x.size(), 0.0);
    for (std::size_t k = 0; k < n; ++k) f[std::size_t{1} << k] = 1.0;
    return scaled(x, f, backend);
  }
  if (g < 2) throw invalid_argument("this is not a flat: a plane as a vector, or the outer product of points and einf");
  const Vec o = product(Product::Outer, einf(n), x, backend);
  if (max_abs(o) > kZero * max_abs(x)) throw invalid_argument("this is not a flat (it does not hold einf); a round has no direction");
  const Vec d = product(Product::Inner, e0(n), product(Product::Inner, einf(n), x, backend), backend);
  return times((g & 1) != 0 ? -1.0 : 1.0, d, backend);
}

Vec location(const Vec& x, const math::Backend* backend) {
  const std::size_t n = dim_of(x, "the flat");
  const int g = single_grade(x);
  if (g == 1) {
    if (std::fabs(einf_dot(x, n)) > kZero * max_abs(x)) return center(x, backend);
    const Vec normal = euclid(x, backend);
    const double len2 = sum_squares(normal, backend);
    if (!(len2 > 0.0)) throw invalid_argument("this vector is a multiple of einf: it has no location");
    return times(x[plus_bit(n)] / len2, normal, backend);
  }
  if (g < 2) throw invalid_argument("this is not a flat or a round");
  const Vec o = product(Product::Outer, einf(n), x, backend);
  if (max_abs(o) > kZero * max_abs(x)) return center(x, backend);
  const Vec y = grade(product(Product::Geometric, product(Product::Inner, e0(n), x, backend), inverse_of_versor(x, backend, "the flat"), backend),
                      1, backend);
  if (std::fabs(einf_dot(y, n)) <= kZero * max_abs(y)) throw invalid_argument("this flat has no point nearest the origin");
  return unpoint(y, backend);
}

Vec euclid(const Vec& x, const math::Backend* backend) {
  const std::size_t n = dim_of(x, "the multivector");
  std::vector<double> values(n);
  for (std::size_t k = 0; k < n; ++k) values[k] = x[std::size_t{1} << k];
  return scaled(values, std::vector<double>(n, 1.0), backend);
}

std::vector<Vec> ends(const Vec& t, const math::Backend* backend) {
  const std::size_t n = dim_of(t, "the point pair");
  if (single_grade(t) != 2) throw invalid_argument("this is not a point pair: the outer product of two points");
  const double t2 = weighted(t, t, squares(n), backend);
  if (t2 < -kZero * sum_squares(t, backend)) throw invalid_argument("an imaginary point pair has no real ends");
  const double s = t2 > 0.0 ? std::sqrt(t2) : 0.0;
  const Vec e = product(Product::Inner, einf(n), t, backend);
  const Vec a = grade(product(Product::Geometric, combine(1.0, t, -s, one(n), backend), e, backend), 1, backend);
  const Vec b = grade(product(Product::Geometric, combine(1.0, t, s, one(n), backend), e, backend), 1, backend);
  if (std::fabs(einf_dot(a, n)) <= kZero * max_abs(a) || std::fabs(einf_dot(b, n)) <= kZero * max_abs(b)) {
    throw invalid_argument("one end of this point pair is at infinity (it is a flat point)");
  }
  return {unpoint(a, backend), unpoint(b, backend)};
}

Vec other_end(const Vec& t, const Vec& p, const math::Backend* backend) {
  const std::vector<Vec> e = ends(t, backend);
  check_point(p, e[0].size(), "the end");
  const double d0 = sum_squares(combine(1.0, e[0], -1.0, p, backend), backend);
  const double d1 = sum_squares(combine(1.0, e[1], -1.0, p, backend), backend);
  return d0 > d1 ? e[0] : e[1];
}

std::string kind(const Vec& x, const math::Backend* backend) {
  const std::size_t n = dim_of(x, "the multivector");
  const int g = single_grade(x);
  if (g == -1) return "zero";
  if (g == -2) return "mixed grades";
  if (g == 0) return "scalar";
  if (g == static_cast<int>(n + 2)) return "pseudoscalar";
  const double m = max_abs(x);
  const double ss = sum_squares(x, backend);
  const std::vector<double> sq = squares(n);
  if (g == 1) {
    const double x2 = weighted(x, x, sq, backend);
    const bool null = std::fabs(x2) <= kZero * ss;
    if (std::fabs(einf_dot(x, n)) <= kZero * m) return null ? "infinity" : (x2 > 0.0 ? "plane" : "imaginary plane");
    if (null) return "point";
    return x2 > 0.0 ? "sphere" : "imaginary sphere";
  }
  const Vec inner = product(Product::Inner, einf(n), x, backend);
  const Vec outer = product(Product::Outer, einf(n), x, backend);
  const bool has_inner = max_abs(inner) > kZero * m;
  const bool has_outer = max_abs(outer) > kZero * m;
  const int dim = g - 2;  // of a flat or a round of grade g
  if (!has_outer) {
    if (!has_inner) return "direction";
    if (dim == 0) return "flat point";
    if (dim == 1) return "line";
    if (dim == 2) return "plane";
    return "flat of dimension " + std::to_string(dim);
  }
  std::vector<double> w = grade_signs(x.size(), Sign::Involute);
  for (std::size_t i = 0; i < w.size(); ++i) w[i] *= sq[i];
  const double xx = weighted(x, x, w, backend);
  if (std::fabs(xx) <= kZero * ss) return "tangent";
  const double r2 = radius2(x, backend);
  const std::string name = dim == 0 ? "point pair" : dim == 1 ? "circle" : dim == 2 ? "sphere" : "sphere of dimension " + std::to_string(dim);
  return r2 < 0.0 ? "imaginary " + name : name;
}

double inversive(const Vec& a, const Vec& b, const math::Backend* backend) {
  const std::size_t n = dims_of(a, b, "the first object", "the second object");
  const std::vector<double> rm = reverse_squares(n);
  const double ab = weighted(a, b, rm, backend);
  const double aa = weighted(a, a, rm, backend);
  const double bb = weighted(b, b, rm, backend);
  // Null to the rounding of <a ~a>_0 (a few units of the last place of the sum of squares):
  // a measurement, so only what is surely null is refused.
  if (!(std::fabs(aa) > 64.0 * kEps * sum_squares(a, backend)) || !(std::fabs(bb) > 64.0 * kEps * sum_squares(b, backend))) {
    throw invalid_argument("a null object (a point, a tangent) makes no angle with another");
  }
  return ab / std::sqrt(std::fabs(aa) * std::fabs(bb));
}

double angle(const Vec& a, const Vec& b, const math::Backend* backend) {
  return std::acos(std::clamp(inversive(a, b, backend), -1.0, 1.0));
}

namespace {

enum class Region { Point, Sphere, Plane };

Region region_of(const Vec& x, std::size_t n, double x2, const char* what) {
  const double m = max_abs(x);
  const bool flat = std::fabs(einf_dot(x, n)) <= kZero * m;
  const bool null = std::fabs(x2) <= kZero * static_cast<double>(n + 2) * m * m;
  if (flat && null) throw invalid_argument(std::string(what) + " is a multiple of einf: it has no region");
  if (!null && x2 < 0.0) throw invalid_argument(std::string(what) + " is an imaginary sphere: it has no region");
  if (flat) return Region::Plane;
  return null ? Region::Point : Region::Sphere;
}

const char* swap_sides(const std::string& r) {
  if (r == "inside") return "contains";
  if (r == "contains") return "inside";
  return nullptr;
}

}  // namespace

std::string relation(const Vec& a, const Vec& b, const math::Backend* backend) {
  const std::size_t n = dims_of(a, b, "the first object", "the second object");
  if (single_grade(a) != 1 || single_grade(b) != 1) {
    throw invalid_argument("`relation` compares spheres, caps, planes and points, each a vector");
  }
  const std::vector<double> sq = squares(n);
  const double a2 = weighted(a, a, sq, backend);
  const double b2 = weighted(b, b, sq, backend);
  const double ab = weighted(a, b, sq, backend);
  const double ab_scale = weighted_abs(a, b, sq, backend);
  const Region ra = region_of(a, n, a2, "the first object");
  const Region rb = region_of(b, n, b2, "the second object");
  const double da = -einf_dot(a, n);
  const double db = -einf_dot(b, n);
  if (ra == Region::Point && rb == Region::Point) {
    // P . Q = -|p - q|^2 / 2 for points of weight 1.
    const double d2 = -2.0 * ab / (da * db);
    const double scale = 2.0 * ab_scale / std::fabs(da * db);
    return std::fabs(d2) <= kZero * scale ? "equal" : "disjoint";
  }
  if (ra == Region::Point || rb == Region::Point) {
    // P . X of the point of weight 1, over |X|: how far inside the region, in its units.
    const bool first = ra == Region::Point;
    const double w = first ? da : db;
    const double other2 = first ? b2 : a2;
    const double v = ab / w / std::sqrt(other2);
    const double err = kZero * ab_scale / std::fabs(w) / std::sqrt(other2);
    const std::string r = std::fabs(v) <= err ? "touching" : (v > 0.0 ? "in" : "out");
    if (r == "out") return "disjoint";
    return std::string(first ? "inside" : "contains") + (r == "touching" ? " touching" : "");
  }
  const double c = ab / std::sqrt(a2 * b2);
  const double ec = kZero * (1.0 + ab_scale / std::sqrt(a2 * b2));
  // The same region, or the two sides of one boundary.
  {
    const double la = std::sqrt(a2);
    const double lb = std::sqrt(b2);
    double same = 0.0;
    double opposite = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
      same = std::max(same, std::fabs(a[i] / la - b[i] / lb));
      opposite = std::max(opposite, std::fabs(a[i] / la + b[i] / lb));
    }
    const double tol = kZero * std::max(max_abs(a) / la, max_abs(b) / lb);
    if (same <= tol) return "equal";
    if (opposite <= tol) return "disjoint touching";
  }
  if (ra == Region::Plane && rb == Region::Plane) {
    if (std::fabs(c) < 1.0 - ec) return "overlap";
    // Parallel: the planes n . x = d of the regions n . x >= d.
    const double la = length(euclid(a, backend), backend);
    const double lb = length(euclid(b, backend), backend);
    const double oa = a[plus_bit(n)] / la;
    const double ob = b[plus_bit(n)] / lb;
    const double tol = kZero * (1.0 + std::fabs(oa) + std::fabs(ob));
    if (c > 0.0) {
      if (std::fabs(oa - ob) <= tol) return "equal";
      return oa > ob ? "inside" : "contains";
    }
    if (std::fabs(oa + ob) <= tol) return "disjoint touching";
    return oa > -ob ? "disjoint" : "cover";
  }
  const bool touching = std::fabs(std::fabs(c) - 1.0) <= ec;
  if (!touching && std::fabs(c) < 1.0) return "overlap";
  std::string r;
  if (ra == Region::Plane || rb == Region::Plane) {
    // A half space and a ball (or the outside of one): the ball is on one side of the plane.
    const bool plane_first = ra == Region::Plane;
    const double sigma = plane_first ? (db > 0.0 ? 1.0 : -1.0) : (da > 0.0 ? 1.0 : -1.0);
    const bool ball_in_half = c * sigma > 0.0;
    if (sigma > 0.0) {
      r = ball_in_half ? "inside" : "disjoint";
    } else {
      r = ball_in_half ? "cover" : "contains";
    }
    if (plane_first) {
      if (const char* swapped = swap_sides(r)) r = swapped;
    }
  } else {
    // Two balls (each region the ball or its outside): nested or apart, then each side.
    const double sa = da > 0.0 ? 1.0 : -1.0;
    const double sb = db > 0.0 ? 1.0 : -1.0;
    const double rad_a = std::sqrt(a2) / std::fabs(da);
    const double rad_b = std::sqrt(b2) / std::fabs(db);
    enum { AInB, BInA, Apart } ball = c * sa * sb > 0.0 ? (rad_a < rad_b ? AInB : BInA) : Apart;
    // [a's region the ball][b's region the ball][a's ball in b's, b's in a's, apart]
    static const char* const table[2][2][3] = {
        {{"contains", "inside", "cover"}, {"cover", "disjoint", "contains"}},
        {{"disjoint", "cover", "inside"}, {"inside", "contains", "disjoint"}},
    };
    r = table[sa > 0.0 ? 1 : 0][sb > 0.0 ? 1 : 0][ball];
  }
  return touching ? r + " touching" : r;
}

Vec lens(const Vec& a, const Vec& b, const math::Backend* backend) {
  (void)dims_of(a, b, "the first object", "the second object");
  if (single_grade(a) != 1 || single_grade(b) != 1) throw invalid_argument("`lens` takes two spheres, caps or planes, each a vector");
  return undual(product(Product::Outer, a, b, backend), backend);
}

Vec radical(const Vec& a, const Vec& b, const math::Backend* backend) {
  const std::size_t n = dims_of(a, b, "the first sphere", "the second sphere");
  if (single_grade(a) != 1 || single_grade(b) != 1) throw invalid_argument("`radical` takes two spheres or caps, each a vector");
  const double da = -einf_dot(a, n);
  const double db = -einf_dot(b, n);
  if (std::fabs(da) <= kZero * max_abs(a) || std::fabs(db) <= kZero * max_abs(b)) {
    throw invalid_argument("a plane has no radical plane with another object: it is one");
  }
  const Vec p = combine(1.0 / da, a, -1.0 / db, b, backend);
  const double len = length(euclid(p, backend), backend);
  if (!(len > kZero * max_abs(p))) throw invalid_argument("spheres with one centre have no radical plane");
  return times(1.0 / len, p, backend);
}

double signed_distance(const Vec& p, const Vec& x, const math::Backend* backend) {
  const std::size_t n = dim_of(x, "the region");
  check_point(p, n, "the point");
  if (single_grade(x) != 1) throw invalid_argument("`signed_distance` measures to a sphere or a plane, a vector");
  const std::vector<double> sq = squares(n);
  const double v = weighted(point(p, backend), x, sq, backend);
  const double d = -einf_dot(x, n);
  if (std::fabs(d) <= kZero * max_abs(x)) {
    const double len = length(euclid(x, backend), backend);
    if (!(len > 0.0)) throw invalid_argument("this vector is a multiple of einf: it has no boundary");
    return v / len;
  }
  const double r2 = weighted(x, x, sq, backend) / (d * d);
  if (r2 < -kZero * (1.0 + std::fabs(r2))) throw invalid_argument("an imaginary sphere has no boundary");
  const double r = std::sqrt(std::max(r2, 0.0));
  const double v0 = v / d;  // (r^2 - |p - c|^2) / 2
  const double rest = std::sqrt(std::max(r2 - 2.0 * v0, 0.0));
  const double dist = r + rest > 0.0 ? 2.0 * v0 / (r + rest) : 0.0;
  return d > 0.0 ? dist : -dist;
}

double gap(const Vec& a, const Vec& b, const math::Backend* backend) {
  const std::size_t n = dims_of(a, b, "the first sphere", "the second sphere");
  if (single_grade(a) != 1 || single_grade(b) != 1) throw invalid_argument("`gap` takes two spheres, each a vector");
  (void)n;
  const double ra2 = radius2(a, backend);
  const double rb2 = radius2(b, backend);
  if (ra2 < 0.0 || rb2 < 0.0) throw invalid_argument("an imaginary sphere has no gap to another");
  const double d = length(combine(1.0, unpoint(a, backend), -1.0, unpoint(b, backend), backend), backend);
  return d - std::sqrt(ra2) - std::sqrt(rb2);
}

// --- conformal maps -------------------------------------------------------------------------

Vec sandwich(const Vec& v, const Vec& x, const math::Backend* backend) {
  (void)dims_of(v, x, "the versor", "the multivector");
  const Vec vi = inverse_of_versor(v, backend, "the versor");
  return product(Product::Geometric, product(Product::Geometric, involute(v, backend), x, backend), vi, backend);
}

Vec dilator_at(const Vec& c, double s, const math::Backend* backend) {
  const std::size_t n = c.size();
  check_base(n, "the centre");
  const Vec t = translator(c, backend);
  return product(Product::Geometric, product(Product::Geometric, t, dilator(n, s, backend), backend), reverse(t, backend), backend);
}

Vec inversion(const Vec& c, double r, const math::Backend* backend) {
  if (!(r > 0.0) || !std::isfinite(r)) throw invalid_argument("an inversion is in a sphere of radius above 0, not " + number(r));
  return times(1.0 / r, sphere(c, r, backend), backend);
}

Vec reflection(const Vec& normal, double d, const math::Backend* backend) {
  const double len = length(normal, backend);
  if (!(len > 0.0) || !std::isfinite(len)) throw invalid_argument("the normal of a mirror is a vector that is not 0");
  return times(1.0 / len, plane(normal, d, backend), backend);
}

Vec transversor(const Vec& b, const math::Backend* backend) {
  const std::size_t n = b.size();
  check_base(n, "the transversion");
  return combine(1.0, one(n), -1.0, product(Product::Geometric, vector_of(b, backend), e0(n), backend), backend);
}

Vec motor(const Vec& c, const Vec& b, double angle, const math::Backend* backend) {
  const std::size_t n = dim_of(b, "the plane of the rotation");
  check_point(c, n, "the centre");
  const Vec t = translator(c, backend);
  return product(Product::Geometric, product(Product::Geometric, t, rotor(b, angle, backend), backend), reverse(t, backend), backend);
}

Vec sphere_rotor(const Vec& u, const Vec& v, const math::Backend* backend) {
  const std::size_t n = u.size();
  check_base(n, "the direction");
  check_point(v, n, "the second direction");
  const double lu = length(u, backend);
  const double lv = length(v, backend);
  if (!(lu > 0.0) || !(lv > 0.0)) throw invalid_argument("a point of the sphere is a direction: a vector that is not 0");
  const Vec uh = times(1.0 / lu, u, backend);
  const Vec vh = times(1.0 / lv, v, backend);
  const double half = length(combine(1.0, uh, 1.0, vh, backend), backend);  // |u + v| = sqrt(2 (1 + u . v))
  if (!(half > 0x1p-26)) throw invalid_argument("opposite directions are joined by every great circle through them: no one rotor");
  const Vec vu = product(Product::Geometric, vector_of(vh, backend), vector_of(uh, backend), backend);
  return combine(1.0 / half, one(n), 1.0 / half, vu, backend);
}

Vec boost(const Vec& d, double t, const math::Backend* backend) {
  const std::size_t n = d.size();
  check_base(n, "the direction of the boost");
  const double len = length(d, backend);
  if (!(len > 0.0) || !std::isfinite(len)) throw invalid_argument("a boost goes toward a direction: a vector that is not 0");
  if (!std::isfinite(t)) throw invalid_argument("a boost goes a finite way");
  const Vec plane_of = product(Product::Geometric, vector_of(times(1.0 / len, d, backend), backend), blade(n, minus_bit(n)), backend);
  return combine(std::cosh(0.5 * t), one(n), -std::sinh(0.5 * t), plane_of, backend);
}

// --- grades, involutions, products ------------------------------------------------------------

Vec involute(const Vec& a, const math::Backend* backend) {
  (void)dim_of(a, "the multivector");
  return scaled(a, grade_signs(a.size(), Sign::Involute), backend);
}

Vec conjugate(const Vec& a, const math::Backend* backend) {
  (void)dim_of(a, "the multivector");
  return scaled(a, grade_signs(a.size(), Sign::Conjugate), backend);
}

double scalar(const Vec& a) {
  (void)dim_of(a, "the multivector");
  return a[0] + 0.0;
}

std::vector<int> grades(const Vec& a) {
  const std::size_t n = dim_of(a, "the multivector");
  std::vector<int> out;
  for (int g = 0; g <= static_cast<int>(n + 2); ++g) {
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (grade_of(i) == g && a[i] != 0.0) {
        out.push_back(g);
        break;
      }
    }
  }
  return out;
}

Vec even(const Vec& a, const math::Backend* backend) {
  (void)dim_of(a, "the multivector");
  return scaled(a, grade_mask(a.size(), 0x55555555U), backend);
}

Vec odd(const Vec& a, const math::Backend* backend) {
  (void)dim_of(a, "the multivector");
  return scaled(a, grade_mask(a.size(), 0xAAAAAAAAU), backend);
}

Vec right_contract(const Vec& a, const Vec& b, const math::Backend* backend) {
  (void)dims_of(a, b);
  // (a |_ b)~ = ~b _| ~a.
  return reverse(product(Product::Inner, reverse(b, backend), reverse(a, backend), backend), backend);
}

double scalar_product(const Vec& a, const Vec& b, const math::Backend* backend) {
  const std::size_t n = dims_of(a, b);
  return weighted(a, b, squares(n), backend);
}

Vec commutator(const Vec& a, const Vec& b, const math::Backend* backend) {
  (void)dims_of(a, b);
  return combine(0.5, product(Product::Geometric, a, b, backend), -0.5, product(Product::Geometric, b, a, backend), backend);
}

Vec vee(const Vec& a, const Vec& b, const math::Backend* backend) {
  (void)dims_of(a, b);
  return undual(product(Product::Outer, dual(a, backend), dual(b, backend), backend), backend);
}

Vec versor_inverse(const Vec& v, const math::Backend* backend) {
  const std::size_t n = dim_of(v, "the versor");
  const Vec r = reverse(v, backend);
  const Vec p = product(Product::Geometric, v, r, backend);
  double rest = 0.0;
  for (std::size_t i = 1; i < p.size(); ++i) rest = std::max(rest, std::fabs(p[i]));
  const double scale = sum_squares(v, backend);
  if (rest > kZero * scale * static_cast<double>(v.size())) {
    throw invalid_argument("this is not a versor or a blade: v ~v has parts of grade above 0 (ga_inverse inverts any multivector)");
  }
  (void)n;
  if (!(std::fabs(p[0]) > kZero * kZero * scale)) throw invalid_argument("this versor has no inverse: v ~v is 0");
  return times(1.0 / p[0], r, backend);
}

Vec normalize(const Vec& a, const math::Backend* backend) {
  const std::size_t n = dim_of(a, "the multivector");
  const double k = std::sqrt(std::fabs(weighted(a, a, reverse_squares(n), backend)));
  if (!(k > 0.0) || !std::isfinite(k)) throw invalid_argument("a null multivector (a ~a = 0) has no unit multiple");
  return times(1.0 / k, a, backend);
}

Vec project(const Vec& a, const Vec& b, const math::Backend* backend) {
  (void)dims_of(a, b, "the multivector", "the blade");
  return product(Product::Inner, product(Product::Inner, a, b, backend), inverse_of_versor(b, backend, "the blade"), backend);
}

Vec reject(const Vec& a, const Vec& b, const math::Backend* backend) {
  return combine(1.0, a, -1.0, project(a, b, backend), backend);
}

// --- the inverse of any multivector -------------------------------------------------------------

namespace {

/// out[j] = row[j] - l * pivot[j]: one map kernel.
void eliminate(double* row, const double* pivot, double l, std::size_t count, const math::Backend* backend) {
  static constexpr std::uint8_t code[] = {kIn, 0, kSc, 0, kIn, 1, CONFORMA_MATH_MUL, CONFORMA_MATH_SUB};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, row, nullptr}, {CONFORMA_MATH_VECTOR, pivot, nullptr}};
  const double sc[] = {l};
  const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 2, sc, 1, count, 1, 1};
  std::vector<double> out(count);
  math::offer_map(backend, k, out.data(), [row, pivot, l](std::size_t j) { return row[j] - l * pivot[j]; });
  std::copy(out.begin(), out.end(), row);
}

/// The sum of a[j] b[j], j < count: one sum kernel.
double dot_of(const double* a, const double* b, std::size_t count, const math::Backend* backend) {
  if (count == 0) return 0.0;
  static constexpr std::uint8_t code[] = {kIn, 0, kIn, 1, CONFORMA_MATH_MUL};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, a, nullptr}, {CONFORMA_MATH_VECTOR, b, nullptr}};
  const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 2, nullptr, 0, count, 1, 1};
  return math::offer_sum(backend, k, [a, b](std::size_t j) { return a[j] * b[j]; });
}

/// Solves (P^T L U) x = rhs with the factors of `lu` (rows permuted by `perm`).
Vec solve_lu(const std::vector<double>& lu, const std::vector<std::size_t>& perm, const Vec& rhs, const math::Backend* backend) {
  const std::size_t size = rhs.size();
  Vec y(size);
  for (std::size_t i = 0; i < size; ++i) y[i] = rhs[perm[i]] - dot_of(&lu[i * size], y.data(), i, backend);
  Vec x(size);
  for (std::size_t i = size; i-- > 0;) {
    x[i] = (y[i] - dot_of(&lu[i * size + i + 1], &x[i + 1], size - i - 1, backend)) / lu[i * size + i];
  }
  return x;
}

}  // namespace

Vec inverse(const Vec& a, const math::Backend* backend) {
  const std::size_t n = dim_of(a, "the multivector");
  const std::size_t size = a.size();
  // Row k of the left product of a: (a x)[k] = the sum over j of a[j ^ k] e_(j^k) e_j x[j].
  std::vector<double> moved(size * size);
  std::vector<double> factors(size * size);
  for (std::size_t k = 0; k < size; ++k) {
    for (std::size_t j = 0; j < size; ++j) {
      moved[k * size + j] = a[j ^ k];
      factors[k * size + j] = blade_factor(n, j ^ k, j);
    }
  }
  std::vector<double> lu = scaled(moved, factors, backend);
  std::vector<std::size_t> perm(size);
  for (std::size_t i = 0; i < size; ++i) perm[i] = i;
  const double big = max_abs(lu);
  for (std::size_t p = 0; p < size; ++p) {
    std::size_t at = p;
    for (std::size_t i = p + 1; i < size; ++i) {
      if (std::fabs(lu[i * size + p]) > std::fabs(lu[at * size + p])) at = i;
    }
    if (!(std::fabs(lu[at * size + p]) > static_cast<double>(size) * kEps * big)) {
      throw invalid_argument("this multivector has no inverse (the matrix of its product is singular)");
    }
    if (at != p) {
      std::swap_ranges(lu.begin() + static_cast<std::ptrdiff_t>(p * size), lu.begin() + static_cast<std::ptrdiff_t>((p + 1) * size),
                       lu.begin() + static_cast<std::ptrdiff_t>(at * size));
      std::swap(perm[p], perm[at]);
    }
    const double pivot = lu[p * size + p];
    for (std::size_t i = p + 1; i < size; ++i) {
      const double l = lu[i * size + p] / pivot;
      lu[i * size + p] = l;
      if (l != 0.0) eliminate(&lu[i * size + p + 1], &lu[p * size + p + 1], l, size - p - 1, backend);
    }
  }
  Vec rhs(size, 0.0);
  rhs[0] = 1.0;
  Vec x = solve_lu(lu, perm, rhs, backend);
  // One step of refinement: the residual 1 - a x, solved again, added.
  const Vec residual = combine(1.0, rhs, -1.0, product(Product::Geometric, a, x, backend), backend);
  const Vec d = solve_lu(lu, perm, residual, backend);
  return combine(1.0, x, 1.0, d, backend);
}

// --- exponential and logarithm ------------------------------------------------------------------

namespace {

/// C(l) = sum l^k / (2k)!, S(l) = sum l^k / (2k + 1)!, and their derivatives in l: cos(t) and
/// sin(t) / t for l = -t^2, cosh(t) and sinh(t) / t for l = t^2.
struct Even {
  double c, s, dc, ds;
};

Even even_parts(double l) {
  if (std::fabs(l) < 1.0) {
    // The series, summed until its terms are below the last place (1 / 32! at |l| < 1).
    Even e{0.0, 0.0, 0.0, 0.0};
    double power = 1.0;  // l^k
    double fc = 1.0;     // (2k)!
    for (int k = 0; k <= 15; ++k) {
      if (k > 0) fc *= static_cast<double>((2 * k - 1) * (2 * k));
      const double fs = fc * static_cast<double>(2 * k + 1);
      e.c += power / fc;
      e.s += power / fs;
      e.dc += static_cast<double>(k + 1) * power / (fs * static_cast<double>(2 * k + 2));
      e.ds += static_cast<double>(k + 1) * power / (fs * static_cast<double>((2 * k + 2) * (2 * k + 3)));
      power *= l;
    }
    return e;
  }
  const double t = std::sqrt(std::fabs(l));
  if (l < 0.0) {
    const double c = std::cos(t);
    const double s = std::sin(t) / t;
    return Even{c, s, s / 2.0, (s - c) / (2.0 * t * t)};
  }
  const double c = std::cosh(t);
  const double s = std::sinh(t) / t;
  return Even{c, s, s / 2.0, (c - s) / (2.0 * t * t)};
}

/// exp(b) by the series of b / 2^k, then k squarings.
Vec exp_series(const Vec& b, std::size_t n, const math::Backend* backend) {
  double size = 0.0;
  for (const double x : b) size += std::fabs(x);
  int k = 0;
  while (size > 0.25 && k < 1100) {
    size /= 2.0;
    ++k;
  }
  const Vec x = times(std::ldexp(1.0, -k), b, backend);
  Vec out = one(n);
  Vec term = one(n);
  for (int j = 1; j <= 18; ++j) {
    term = times(1.0 / j, product(Product::Geometric, term, x, backend), backend);
    out = combine(1.0, out, 1.0, term, backend);
  }
  for (int j = 0; j < k; ++j) out = product(Product::Geometric, out, out, backend);
  return out;
}

}  // namespace

Vec exp_bivector(const Vec& b, const math::Backend* backend) {
  const std::size_t n = dim_of(b, "the bivector");
  const int g = single_grade(b);
  if (g == -1) return one(n);
  if (g != 2) throw invalid_argument("`exp` takes a bivector (a multivector of grade 2)");
  double size = 0.0;
  for (const double x : b) size += std::fabs(x);
  const double tol = 32.0 * static_cast<double>(b.size()) * kEps;
  const Vec bb = product(Product::Geometric, b, b, backend);
  const double s = bb[0];
  std::vector<double> rest(b.size(), 1.0);
  rest[0] = 0.0;
  const Vec q = scaled(bb, rest, backend);  // B^2 = s + Q
  const double q_size = max_abs(q);
  if (q_size <= tol * size * size) {
    // One plane: C(s) + S(s) B.
    const Even e = even_parts(s);
    return combine(e.c, one(n), e.s, b, backend);
  }
  const Vec qq = product(Product::Geometric, q, q, backend);
  const Vec bq = product(Product::Geometric, b, q, backend);
  const Vec qb = product(Product::Geometric, q, b, backend);
  double qq_rest = 0.0;
  for (std::size_t i = 1; i < qq.size(); ++i) qq_rest = std::max(qq_rest, std::fabs(qq[i]));
  double commutes = 0.0;
  for (std::size_t i = 0; i < bq.size(); ++i) commutes = std::max(commutes, std::fabs(bq[i] - qb[i]));
  const double s4 = size * size * size * size;
  if (qq_rest <= tol * s4 && commutes <= tol * s4 / std::max(size, 1e-300)) {
    const double q2 = qq[0];  // Q^2 = 4 l1 l2
    if (std::fabs(q2) <= tol * s4) {
      // A plane and a null plane (a screw): C(s) + C'(s) Q + B (S(s) + S'(s) Q).
      const Even e = even_parts(s);
      Vec out = combine(e.c, one(n), e.dc, q, backend);
      out = combine(1.0, out, e.s, b, backend);
      return combine(1.0, out, e.ds, bq, backend);
    }
    // Two planes of squares l1 and l2 (l1 + l2 = s, 4 l1 l2 = Q^2):
    // C1 C2 + S1 S2 Q / 2 + alpha B + beta B Q.
    const double root = std::sqrt(std::max(s * s - q2, 0.0));
    double l1 = 0.0;
    double l2 = 0.0;
    if (s >= 0.0) {
      l2 = 0.5 * (s + root);
      l1 = q2 / (4.0 * l2);
    } else {
      l1 = 0.5 * (s - root);
      l2 = q2 / (4.0 * l1);
    }
    if (l2 - l1 > 1e-3 * (std::fabs(l1) + std::fabs(l2))) {
      const Even e1 = even_parts(l1);
      const Even e2 = even_parts(l2);
      const double alpha = (l2 * e1.c * e2.s - l1 * e2.c * e1.s) / (l2 - l1);
      const double beta = (e2.c * e1.s - e1.c * e2.s) / (2.0 * (l2 - l1));
      Vec out = combine(e1.c * e2.c, one(n), 0.5 * e1.s * e2.s, q, backend);
      out = combine(1.0, out, alpha, b, backend);
      return combine(1.0, out, beta, bq, backend);
    }
  }
  return exp_series(b, n, backend);
}

namespace {

/// The largest coordinate of exp(b) - u: 0 when b is a logarithm of u.
double miss(const Vec& b, const Vec& u, const math::Backend* backend) {
  const Vec back = exp_bivector(b, backend);
  double off = 0.0;
  for (std::size_t i = 0; i < u.size(); ++i) off = std::max(off, std::fabs(back[i] - u[i]));
  return off;
}

/// z / sin(z) for cos(z) = cz and sin(z)^2 = s2, z the smallest: an angle over its sine when s2 > 0,
/// asinh(t) / t when s2 = -t^2 < 0; none at a half turn (cz = -1) or for minus a boost.
template <typename T>
std::optional<T> angle_over_sine(T cz, T s2) {
  if (std::abs(s2) < 1e-4 && std::real(cz) > 0.0) {
    // asin(s) / s in powers of s^2: the first term left out is below 1e-26.
    return T(1.0) + s2 * (T(1.0 / 6.0) + s2 * (T(3.0 / 40.0) + s2 * (T(5.0 / 112.0) + s2 * (T(35.0 / 1152.0) + s2 * T(63.0 / 2816.0)))));
  }
  if constexpr (std::is_same_v<T, double>) {
    if (s2 > 0.0) return std::atan2(std::sqrt(s2), cz) / std::sqrt(s2);
    if (s2 < 0.0 && cz > 0.0) return std::asinh(std::sqrt(-s2)) / std::sqrt(-s2);
    return std::nullopt;
  } else {
    const T i(0.0, 1.0);
    const T s = std::sqrt(s2);
    const T w = cz + i * s;  // exp(i z); z / s is the same for either root s
    if (w.imag() == 0.0 && !(w.real() > 0.0)) return std::nullopt;
    return -i * std::log(w) / s;
  }
}

/// The logarithm of u = exp(B1 + B2) for two commuting planes B1, B2, neither null (a turn with a
/// scaling or a boost, two turns at right angles...), from its parts c, x and y of grades 0, 2 and
/// 4, y^2 = yy not 0. J = y / |y| commutes with x and J^2 = +-1, so 1 and J span numbers, split
/// (J^2 = 1) or complex (J^2 = -1), and u = cos(z) + b sin(z) with z such a number and b a unit
/// bivector: cos(z) = c + y, sin(z)^2 = -x^2, and B = (z / sin z) x, a function of cos(z) and
/// sin(z)^2 alone. Nothing splits u into its planes, so two planes of close angles keep every digit.
std::optional<Vec> log_two_planes(double c, const Vec& x, const Vec& y, double yy, std::size_t n, const math::Backend* backend) {
  const double b = std::sqrt(std::fabs(yy));
  const Vec j = times(1.0 / b, y, backend);
  const Vec jx = grade(product(Product::Geometric, j, x, backend), 2, backend);
  if (yy > 0.0) {
    // Split: (1 +- J) / 2 are idempotents, and x (1 +- J) / 2 = (x +- J x) / 2 are the parts of
    // the two planes with cos = c +- |y| and sin^2 = -2 <(x (1 +- J) / 2)^2>_0.
    const Vec plus = combine(0.5, x, 0.5, jx, backend);
    const Vec minus = combine(0.5, x, -0.5, jx, backend);
    // A sine squared at the level of rounding is 0: no turn, or a half turn (many logarithms).
    const double tol = 32.0 * static_cast<double>(x.size()) * kEps * sum_squares(x, backend);
    const auto sine2 = [&](const Vec& part) {
      const double s2 = -2.0 * weighted(part, part, squares(n), backend);
      return std::fabs(s2) <= tol ? 0.0 : s2;
    };
    const std::optional<double> gp = angle_over_sine(c + b, sine2(plus));
    const std::optional<double> gm = angle_over_sine(c - b, sine2(minus));
    if (!gp || !gm) return std::nullopt;
    return combine(*gp, plus, *gm, minus, backend);
  }
  // Complex: -x^2 = s0 + s1 J, with s1 = -<<-x^2>_4 J>_0 since J^2 = -1.
  const Vec xx = product(Product::Geometric, x, x, backend);
  const std::complex<double> s2(-xx[0], weighted(grade(xx, 4, backend), j, squares(n), backend));
  const std::optional<std::complex<double>> g = angle_over_sine(std::complex<double>(c, b), s2);
  if (!g) return std::nullopt;
  return combine(g->real(), x, g->imag(), jx, backend);
}

}  // namespace

Vec log_versor(const Vec& v, const math::Backend* backend) {
  const std::size_t n = dim_of(v, "the versor");
  const unsigned mask = grades_present(v);
  if (mask == 0) throw invalid_argument("0 has no logarithm");
  if ((mask & ~0x15U) != 0) throw invalid_argument("`log` takes a rotor, translator, dilator, boost or motor: grades 0, 2 and 4 only");
  const double k = weighted(v, v, reverse_squares(n), backend);
  if (!(k > 0.0)) throw invalid_argument("this versor has no logarithm: v ~v is not above 0");
  const Vec u = times(1.0 / std::sqrt(k), v, backend);
  const double c = u[0];
  const Vec x = grade(u, 2, backend);
  Vec y = grade(u, 4, backend);
  // A part of grade 4 at the level of rounding is none (a pure rotation, boost or dilation):
  // kept, it would be divided by x2, which is small near a half turn.
  if (max_abs(y) <= 64.0 * kEps * (1.0 + max_abs(u))) y.assign(y.size(), 0.0);
  const double limit = 0x1p-26;
  const double yy = weighted(y, y, squares(n), backend);
  if (std::fabs(yy) > 32.0 * static_cast<double>(v.size()) * kEps * sum_squares(y, backend)) {
    // y^2 is not 0: two commuting planes, neither null.
    if (const std::optional<Vec> b = log_two_planes(c, x, y, yy, n, backend)) {
      if (miss(*b, u, backend) <= limit * (1.0 + max_abs(*b))) return *b;
      throw invalid_argument("`log` takes the exponential of at most two commuting planes; this versor is not one");
    }
    throw invalid_argument("this versor has no one logarithm: a half turn in one of its two planes, or minus the exponential of a boost");
  }
  const double x2 = weighted(x, x, squares(n), backend);
  const double tol = 32.0 * static_cast<double>(v.size()) * kEps * sum_squares(x, backend);
  if (std::fabs(x2) <= tol) {
    if (c < 0.0) throw invalid_argument("a rotation by a full turn has no one logarithm");
    if (max_abs(y) == 0.0) return x;  // a translation: exp(B) = 1 + B
  }
  if (std::fabs(x2) > tol) {
    double t = 0.0;
    double s = 1.0;   // sin(t) / t or sinh(t) / t
    double k1 = 0.0;  // 1 - t cot(t) or 1 - t coth(t)
    const double sn = std::sqrt(std::fabs(x2));
    if (x2 < 0.0) {
      t = std::atan2(sn, c);
      s = sn / t;
      k1 = t < 0.01 ? t * t / 3.0 + std::pow(t, 4) / 45.0 + 2.0 * std::pow(t, 6) / 945.0 : 1.0 - t * std::cos(t) / std::sin(t);
    } else if (c > 0.0) {
      t = std::asinh(sn);
      s = sn / t;
      k1 = t < 0.01 ? -(t * t / 3.0) + std::pow(t, 4) / 45.0 - 2.0 * std::pow(t, 6) / 945.0 : 1.0 - t * std::cosh(t) / std::sinh(t);
    }
    if (t != 0.0) {
      // u = (C + S B1)(1 + B2): x = S B1 + C B2, y = S B1 B2, x y = x2 B2, so B1 + B2 = x / S + (1 - C / S) B2.
      const Vec xy = product(Product::Geometric, x, y, backend);
      const Vec b = combine(1.0 / s, x, k1 / x2, grade(xy, 2, backend), backend);
      // That is the form of one plane and a commuting null plane: kept when it gives u back.
      if (miss(b, u, backend) <= limit * (1.0 + max_abs(b))) return b;
    }
  }
  if (x2 > tol && !(c > 0.0)) throw invalid_argument("this versor has no logarithm: it is minus the exponential of a boost");
  throw invalid_argument(
      "`log` takes a versor of one rotation, boost or dilation plane with a commuting translation, or of two commuting planes; this one is "
      "not");
}

Vec sqrt_versor(const Vec& v, const math::Backend* backend) { return exp_bivector(times(0.5, log_versor(v, backend), backend), backend); }

Vec interpolate(const Vec& v1, const Vec& v2, double t, const math::Backend* backend) {
  (void)dims_of(v1, v2, "the first versor", "the second versor");
  if (!std::isfinite(t)) throw invalid_argument("the step of an interpolation is a finite number");
  const Vec step = log_versor(product(Product::Geometric, v2, inverse_of_versor(v1, backend, "the first versor"), backend), backend);
  return product(Product::Geometric, exp_bivector(times(t, step, backend), backend), v1, backend);
}

}  // namespace conforma::ecga
