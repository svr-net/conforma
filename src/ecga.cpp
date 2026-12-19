// Conforma - elliptic conformal geometric algebra on the fused kernels. See conforma/ecga.hpp.
#include "conforma/ecga.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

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
                                " coordinates; a multivector has 2^(n+2) of them, n from 1 to " + std::to_string(kMaxDim) +
                                ": 8, 16, 32, ... " + std::to_string(std::size_t{1} << (kMaxDim + 2)));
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
    const conforma_math_kernel k{CONFORMA_MATH_SUM_ACCURATE, code, sizeof code, in, 1, nullptr, 0, n, 1, 1};
    const double* p = x.data();
    q = math::offer_accurate_sum(backend, k, [p](std::size_t i) { return math::Two{p[i], p[i]}; });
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

/// True when the product of the given kind keeps the pair e_i e_j.
inline bool kept(Product kind, std::size_t i, std::size_t j) noexcept {
  return kind == Product::Geometric || (kind == Product::Outer && (i & j) == 0) || (kind == Product::Inner && (i & j) == i);
}

/// The most items one kernel of a product or a batch holds in its tables: a product whose rows
/// by items pass it runs as several kernels, each a run of its rows (each row's sum is the
/// same whichever kernel holds it), so nothing grows as size^2.
constexpr std::size_t kChunkItems = std::size_t{1} << 15;

/// The rows a kernel of `width` items holds.
std::size_t chunk_rows(std::size_t width) noexcept { return std::max<std::size_t>(1, kChunkItems / std::max<std::size_t>(1, width)); }

/// The scratch of a sparse product a b: the coordinates of a that are not 0 (`ia`, increasing,
/// and their values `xa`: the items), the result blades that can be other than 0 (`rows`,
/// increasing: i xor j for a_i != 0, b_j != 0 and a pair the product keeps), and one run of
/// rows of the table y[r][t] = s b_j (j = ia[t] xor rows[r], s the sign of e_i e_j; 0 when
/// b_j is 0 or the product drops the pair). One per thread, used again from call to call; a
/// call made while it is in use (a backend that calls back) makes one of its own.
struct Terms {
  std::vector<std::uint32_t> ia, jb;
  std::vector<double> xa;
  std::vector<std::uint8_t> hit;      // for each result blade: 0 between calls
  std::vector<std::uint32_t> rows;
  std::vector<double> y;              // a run of rows x ia.size()
  std::vector<const double*> yr;      // each row's start
  std::vector<double> got;            // the sum of each row of the run
  bool busy = false;

  void gather(Product kind, const Vec& a, const Vec& b) {
    const std::size_t size = a.size();
    ia.clear();
    jb.clear();
    xa.clear();
    rows.clear();
    for (std::size_t i = 0; i < size; ++i) {
      if (a[i] != 0.0) {
        ia.push_back(static_cast<std::uint32_t>(i));
        xa.push_back(a[i]);
      }
    }
    for (std::size_t j = 0; j < size; ++j) {
      if (b[j] != 0.0) jb.push_back(static_cast<std::uint32_t>(j));
    }
    if (ia.empty() || jb.empty()) return;
    if (hit.size() < size) hit.resize(size, 0);
    for (const std::uint32_t i : ia) {
      for (const std::uint32_t j : jb) {
        if (!kept(kind, i, j)) continue;
        const std::uint32_t k = i ^ j;
        if (hit[k] == 0) {
          hit[k] = 1;
          rows.push_back(k);
        }
      }
    }
    std::sort(rows.begin(), rows.end());
    for (const std::uint32_t k : rows) hit[k] = 0;
  }

  /// Fills y for rows [r0, r1).
  void fill(Product kind, const Vec& b, std::size_t n, std::size_t r0, std::size_t r1) {
    const std::size_t width = ia.size();
    y.resize((r1 - r0) * width);
    yr.resize(r1 - r0);
    for (std::size_t r = r0; r < r1; ++r) {
      const std::uint32_t k = rows[r];
      double* to = y.data() + (r - r0) * width;
      yr[r - r0] = to;
      for (std::size_t t = 0; t < width; ++t) {
        const std::uint32_t i = ia[t];
        const std::uint32_t j = i ^ k;
        to[t] = b[j] != 0.0 && kept(kind, i, j) ? blade_factor(n, i, j) * b[j] : 0.0;  // exact: the sign is +1 or -1
      }
    }
  }
};

/// The product a b of the given kind into out (all 0 on entry), as SUM_ACCURATE grid kernels
/// of rows by one result, the items the coordinates of a that are not 0 in increasing order.
void sparse_product(Product kind, const Vec& a, const Vec& b, Vec& out, const math::Backend* backend) {
  thread_local Terms mine;
  Terms own;
  Terms& t = mine.busy ? own : mine;
  t.gather(kind, a, b);
  if (t.rows.empty()) return;
  t.busy = true;
  const std::size_t n = base_dim(a.size());
  const std::size_t width = t.ia.size();
  const std::size_t run = chunk_rows(width);
  static constexpr std::uint8_t code[] = {kIn, 0, kIn, 1, CONFORMA_MATH_MUL};
  for (std::size_t r0 = 0; r0 < t.rows.size(); r0 += run) {
    const std::size_t r1 = std::min(t.rows.size(), r0 + run);
    t.fill(kind, b, n, r0, r1);
    t.got.assign(r1 - r0, 0.0);
    const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, t.xa.data(), nullptr}, {CONFORMA_MATH_BY_ROW, nullptr, t.yr.data()}};
    const conforma_math_kernel k{CONFORMA_MATH_SUM_ACCURATE, code, sizeof code, in, 2, nullptr, 0, width, r1 - r0, 1};
    const double* x = t.xa.data();
    const double* const* y = t.yr.data();
    math::offer_accurate_column(backend, k, t.got.data(), [x, y](std::size_t r, std::size_t, std::size_t i) { return math::Two{x[i], y[r][i]}; });
    for (std::size_t r = r0; r < r1; ++r) out[t.rows[r]] = t.got[r - r0] + 0.0;
  }
  t.busy = false;
}

}  // namespace

std::size_t base_dim(std::size_t size) noexcept {
  for (std::size_t n = 1; n <= kMaxDim; ++n) {
    if (size == size_of(n)) return n;
  }
  return 0;
}

int grade_of(std::size_t i) noexcept { return std::popcount(i); }

double blade_factor(std::size_t n, std::size_t a, std::size_t b) noexcept {
  // The swaps that put the vectors of e_a e_b in increasing order (each vector of b passes the
  // vectors of a above it), then the squares of the vectors they share: only e- squares to -1.
  int swaps = 0;
  for (std::size_t x = a >> 1; x != 0; x >>= 1) swaps += std::popcount(x & b);
  double f = (swaps & 1) != 0 ? -1.0 : 1.0;
  if (((a & b) >> (n + 1)) & 1U) f = -f;
  return f;
}

Vec product(Product kind, const Vec& a, const Vec& b, const math::Backend* backend) {
  (void)dims_of(a, b);
  Vec out(a.size(), 0.0);
  sparse_product(kind, a, b, out, backend);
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
    // a_i * (a_i * s_i), the product taken exactly (s_i is +1 or -1): an accurate sum.
    static constexpr std::uint8_t code[] = {kIn, 0, kIn, 0, kIn, 1, CONFORMA_MATH_MUL, CONFORMA_MATH_MUL};
    const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, a.data(), nullptr}, {CONFORMA_MATH_VECTOR, squares.data(), nullptr}};
    const conforma_math_kernel k{CONFORMA_MATH_SUM_ACCURATE, code, sizeof code, in, 2, nullptr, 0, a.size(), 1, 1};
    const double* x = a.data();
    const double* s = squares.data();
    total = math::offer_accurate_sum(backend, k, [x, s](std::size_t i) { return math::Two{x[i], x[i] * s[i]}; });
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

namespace {

/// The linear map whose matrix has rows `out` and items `in` (fill(r, row) writes row r:
/// row[t] is coordinate out[r] of the image of blade in[t]) applied to each multivector of
/// xs: SUM_ACCURATE grid kernels of the rows by the multivectors, each result an accurate sum
/// over the blades of `in` in increasing order; a matrix whose rows by items pass kChunkItems
/// runs as several kernels, each a run of its rows. Each result has `size` coordinates, 0
/// but at `out`.
template <class Fill>
std::vector<Vec> apply_rows(const std::vector<std::uint32_t>& in, const std::vector<std::uint32_t>& out, Fill&& fill,
                            const std::vector<Vec>& xs, std::size_t size, const math::Backend* backend) {
  const std::size_t width = in.size();
  const std::size_t count = xs.size();
  std::vector<Vec> results(count, Vec(size, 0.0));
  if (out.empty() || count == 0 || width == 0) return results;
  // The items of each multivector at the blades of `in`: its own coordinates when `in` is
  // every blade, else gathered.
  const bool every = width == size;
  std::vector<double> gathered(every ? 0 : count * width);
  std::vector<const double*> cols(count);
  for (std::size_t c = 0; c < count; ++c) {
    if (every) {
      cols[c] = xs[c].data();
      continue;
    }
    double* to = gathered.data() + c * width;
    for (std::size_t t = 0; t < width; ++t) to[t] = xs[c][in[t]];
    cols[c] = to;
  }
  const std::size_t run = chunk_rows(width);
  std::vector<double> m(std::min(run, out.size()) * width);
  std::vector<const double*> mr(std::min(run, out.size()));
  std::vector<double> got;
  static constexpr std::uint8_t code[] = {kIn, 0, kIn, 1, CONFORMA_MATH_MUL};
  for (std::size_t r0 = 0; r0 < out.size(); r0 += run) {
    const std::size_t r1 = std::min(out.size(), r0 + run);
    for (std::size_t r = r0; r < r1; ++r) {
      mr[r - r0] = m.data() + (r - r0) * width;
      fill(r, m.data() + (r - r0) * width);
    }
    got.assign((r1 - r0) * count, 0.0);
    const conforma_math_input inputs[] = {{CONFORMA_MATH_BY_ROW, nullptr, mr.data()}, {CONFORMA_MATH_BY_COL, nullptr, cols.data()}};
    const conforma_math_kernel k{CONFORMA_MATH_SUM_ACCURATE, code, sizeof code, inputs, 2, nullptr, 0, width, r1 - r0, count};
    const double* const* mp = mr.data();
    const double* const* cp = cols.data();
    math::offer_accurate_grid(backend, k, got.data(),
                              [mp, cp](std::size_t r, std::size_t c, std::size_t t) { return math::Two{mp[r][t], cp[c][t]}; });
    for (std::size_t r = r0; r < r1; ++r) {
      for (std::size_t c = 0; c < count; ++c) results[c][out[r]] = got[(r - r0) * count + c] + 0.0;
    }
  }
  return results;
}

/// The most entries apply_all keeps of a map's matrix (8 MB); a larger map applies to each
/// multivector on its own.
constexpr std::size_t kMatrixEntries = std::size_t{1} << 20;

/// The blades that are not 0 in any of xs, in increasing order; xs all of one size.
std::vector<std::uint32_t> support(const std::vector<Vec>& xs, std::size_t size) {
  std::vector<std::uint8_t> seen(size, 0);
  for (const Vec& x : xs) {
    for (std::size_t i = 0; i < size; ++i) seen[i] |= x[i] != 0.0 ? 1 : 0;
  }
  std::vector<std::uint32_t> out;
  for (std::size_t i = 0; i < size; ++i) {
    if (seen[i] != 0) out.push_back(static_cast<std::uint32_t>(i));
  }
  return out;
}

/// Checks that each multivector of a batch has the size of `v`.
void check_batch(const Vec& v, const std::vector<Vec>& xs) {
  (void)dim_of(v, "the first multivector");
  for (std::size_t c = 0; c < xs.size(); ++c) {
    if (xs[c].size() != v.size()) {
      throw std::invalid_argument("multivector " + std::to_string(c) + " of the list has " + std::to_string(xs[c].size()) +
                                  " coordinates, the first multivector " + std::to_string(v.size()));
    }
  }
}

}  // namespace

std::vector<Vec> product_all(const Vec& a, const std::vector<Vec>& xs, const math::Backend* backend) {
  check_batch(a, xs);
  const std::size_t size = a.size();
  const std::size_t n = base_dim(size);
  const std::vector<std::uint32_t> in = support(xs, size);
  std::vector<std::uint32_t> ia;
  for (std::size_t i = 0; i < size; ++i) {
    if (a[i] != 0.0) ia.push_back(static_cast<std::uint32_t>(i));
  }
  // The result blades i xor t; row r of the matrix: s a_i at item t, i = out[r] xor in[t].
  std::vector<std::uint8_t> hit(size, 0);
  for (const std::uint32_t i : ia) {
    for (const std::uint32_t t : in) hit[i ^ t] = 1;
  }
  std::vector<std::uint32_t> out;
  for (std::size_t k = 0; k < size; ++k) {
    if (hit[k] != 0) out.push_back(static_cast<std::uint32_t>(k));
  }
  const auto fill = [&](std::size_t r, double* row) {
    for (std::size_t t = 0; t < in.size(); ++t) {
      const std::uint32_t i = out[r] ^ in[t];
      row[t] = a[i] != 0.0 ? blade_factor(n, i, in[t]) * a[i] : 0.0;  // exact
    }
  };
  return apply_rows(in, out, fill, xs, size, backend);
}

std::vector<Vec> apply_all(const Vec& v, const std::vector<Vec>& xs, const math::Backend* backend) {
  check_batch(v, xs);
  const std::size_t size = v.size();
  const std::size_t n = base_dim(size);
  const std::vector<std::uint32_t> in = support(xs, size);
  // The image v e_t ~v of each blade the multivectors hold, as its coordinates that are not 0:
  // the columns of the map's matrix.
  const Vec rv = reverse(v, backend);
  std::vector<std::vector<std::pair<std::uint32_t, double>>> images(in.size());
  std::vector<std::uint8_t> hit(size, 0);
  for (std::size_t t = 0; t < in.size(); ++t) {
    const Vec image = product(Product::Geometric, product(Product::Geometric, v, blade(n, in[t]), backend), rv, backend);
    for (std::size_t k = 0; k < size; ++k) {
      if (image[k] == 0.0) continue;
      images[t].emplace_back(static_cast<std::uint32_t>(k), image[k]);
      hit[k] = 1;
    }
  }
  std::vector<std::uint32_t> out;
  std::vector<std::uint32_t> row_of(size, 0);
  for (std::size_t k = 0; k < size; ++k) {
    if (hit[k] == 0) continue;
    row_of[k] = static_cast<std::uint32_t>(out.size());
    out.push_back(static_cast<std::uint32_t>(k));
  }
  if (out.size() * in.size() > kMatrixEntries) {
    std::vector<Vec> results;
    results.reserve(xs.size());
    for (const Vec& x : xs) results.push_back(apply(v, x, backend));
    return results;
  }
  std::vector<double> m(out.size() * in.size(), 0.0);
  for (std::size_t t = 0; t < in.size(); ++t) {
    for (const auto& [k, value] : images[t]) m[row_of[k] * in.size() + t] = value;
  }
  const auto fill = [&](std::size_t r, double* row) { std::copy_n(m.data() + r * in.size(), in.size(), row); };
  return apply_rows(in, out, fill, xs, size, backend);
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
