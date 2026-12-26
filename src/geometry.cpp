#include "conforma/geometry.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <functional>
#include <queue>
#include <stdexcept>
#include <thread>
#include <unordered_set>

#include <fcntl.h>
#include <unistd.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "conforma/kernel.hpp"
#include "conforma/math.hpp"
#include "conforma/space_file.hpp"

namespace conforma {

namespace {
constexpr double kPi = 3.14159265358979323846;
}

const char* model_name(Model model) noexcept { return model == Model::Elliptic ? "elliptic" : "spherical"; }

// ---------------------------------------------------------------------------
// kernels
// ---------------------------------------------------------------------------
namespace kernels {

// The sum in the order of conforma/math.h: eight lanes, then blocks. The eight lanes do not
// depend on each other, so the compiler keeps them in vector registers; the digits are those
// of a `dot` in a program and of every math backend that keeps that order.
double dot(const double* a, const double* b, std::size_t n) noexcept {
  return math::sum(n, [a, b](std::size_t i) { return a[i] * b[i]; }, math::OneThread{});
}
#if defined(CONFORMA_SIMD_AVX2) && defined(__AVX2__)
const char* backend_name() noexcept { return "lanes-avx2"; }
#else
const char* backend_name() noexcept { return "lanes"; }
#endif

}  // namespace kernels

// ---------------------------------------------------------------------------
// vector helpers
// ---------------------------------------------------------------------------
double dot(const Vec& a, const Vec& b) noexcept {
  return kernels::dot(a.data(), b.data(), std::min(a.size(), b.size()));
}

double norm(const Vec& a) noexcept { return std::sqrt(kernels::dot(a.data(), a.data(), a.size())); }

double clip(double x, double lo, double hi) noexcept { return x < lo ? lo : (x > hi ? hi : x); }

Vec fallback_unit(std::size_t dim) {
  Vec e(dim, 0.0);
  if (dim > 0) e[0] = 1.0;
  return e;
}

Vec normalize(const Vec& v, bool* used_fallback) {
  const double n = norm(v);
  if (!(n > kNormEpsilon) || !std::isfinite(n)) {
    if (used_fallback != nullptr) *used_fallback = true;
    return fallback_unit(v.size());
  }
  if (used_fallback != nullptr) *used_fallback = false;
  Vec out(v.size());
  const double inv = 1.0 / n;
  for (std::size_t i = 0; i < v.size(); ++i) out[i] = v[i] * inv;
  return out;
}

Vec slerp(const Vec& a, const Vec& b, double t) {
  const double c = clip(dot(a, b), -1.0, 1.0);
  const double theta = std::acos(c);
  const double s = std::sin(theta);
  Vec out(a.size());
  if (s < 1e-9) {
    if (c > 0.0) {
      // Nearly identical points: linear interpolation is exact to rounding.
      for (std::size_t i = 0; i < a.size(); ++i) out[i] = (1.0 - t) * a[i] + t * b[i];
      return normalize(out);
    }
    // Antipodal points: every great circle through a is a geodesic. Choose
    // the one through the coordinate axis least aligned with a.
    std::size_t axis = 0;
    for (std::size_t i = 1; i < a.size(); ++i) {
      if (std::fabs(a[i]) < std::fabs(a[axis])) axis = i;
    }
    Vec p(a.size(), 0.0);
    if (!p.empty()) p[axis] = 1.0;
    const double proj = dot(p, a);
    for (std::size_t i = 0; i < a.size(); ++i) p[i] -= proj * a[i];
    p = normalize(p);
    for (std::size_t i = 0; i < a.size(); ++i) out[i] = std::cos(kPi * t) * a[i] + std::sin(kPi * t) * p[i];
    return normalize(out);
  }
  const double wa = std::sin((1.0 - t) * theta) / s;
  const double wb = std::sin(t * theta) / s;
  for (std::size_t i = 0; i < a.size(); ++i) out[i] = wa * a[i] + wb * b[i];
  return normalize(out);
}

// ---------------------------------------------------------------------------
// Manifold
// ---------------------------------------------------------------------------
double Manifold::radius() const noexcept { return 1.0 / std::sqrt(kappa); }

double Manifold::ip(const Vec& u, const Vec& v) const noexcept {
  const double d = dot(u, v);
  return model == Model::Elliptic ? std::fabs(d) : d;
}

namespace {

/// Above this cosine (an angle under about 2.6 degrees) acos loses half of its digits:
/// acos(1 - 1e-16) is 1.5e-8, not 0. Such angles are taken from the chord instead,
/// 2 asin(|u - s v| / 2), so that a point is at distance 0 from itself and, in an elliptic
/// space, from its antipode.
constexpr double kNearCos = 0.999;

/// Room for a few values on the stack, on the heap past that.
template <class T, std::size_t N = 32>
class Scratch {
 public:
  explicit Scratch(std::size_t n) {
    if (n > N) big_.resize(n);
    data_ = n > N ? big_.data() : small_;
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  T* data() noexcept { return data_; }
  T& operator[](std::size_t i) noexcept { return data_[i]; }

 private:
  T small_[N];  // written before it is read
  std::vector<T> big_;
  T* data_ = nullptr;
};

// Each kernel below is offered to the manifold's backend first (math::offer_map, offer_column,
// offer_sum); else the CPU runs the same item in the compiled loops of math.hpp.
template <class F>
void run_map(const math::Backend* backend, const conforma_math_kernel& k, double* out, F&& f) {
  math::offer_map(backend, k, out, f);
}

template <class F>
void run_column(const math::Backend* backend, const conforma_math_kernel& k, double* out, F&& f) {
  math::offer_column(backend, k, out, f);
}

template <class F>
double run_sum(const math::Backend* backend, const conforma_math_kernel& k, F&& f) {
  return math::offer_sum(backend, k, f);
}

constexpr std::uint8_t kIn = CONFORMA_MATH_INPUT;
constexpr std::uint8_t kSc = CONFORMA_MATH_SCALAR;

/// The chords |u - s rows[r]| for r < count (s = +1 or -1), into out: one SUM_SQRT kernel.
void chords(const math::Backend* backend, const double* u, std::size_t n, const double* const* rows, std::size_t count,
            double s, double* out) {
  static constexpr std::uint8_t code[] = {kIn, 0, kSc, 0, kIn, 1, CONFORMA_MATH_MUL, CONFORMA_MATH_SUB,
                                          kIn, 0, kSc, 0, kIn, 1, CONFORMA_MATH_MUL, CONFORMA_MATH_SUB, CONFORMA_MATH_MUL};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, u, nullptr}, {CONFORMA_MATH_BY_ROW, nullptr, rows}};
  const double sc[] = {s};
  const conforma_math_kernel k{CONFORMA_MATH_SUM_SQRT, code, sizeof code, in, 2, sc, 1, n, count, 1};
  run_column(backend, k, out, [u, rows, s](std::size_t r, std::size_t, std::size_t i) {
    const double t = u[i] - s * rows[r][i];
    return t * t;
  });
}

/// scale * 2 asin(c[j] / 2), or scale * (pi - 2 asin(c[j] / 2)) when `opposite` (a spherical
/// pair next to the antipode), for j < count: one MAP kernel.
void chord_angles(const math::Backend* backend, const double* c, std::size_t count, double scale, bool opposite,
                  double* out) {
  static constexpr std::uint8_t near_code[] = {kSc, 0, kSc, 1, kSc, 2, kIn, 0, CONFORMA_MATH_MUL,
                                               CONFORMA_MATH_ASIN, CONFORMA_MATH_MUL, CONFORMA_MATH_MUL};
  static constexpr std::uint8_t far_code[] = {kSc, 0, kSc, 3, kSc, 1, kSc, 2, kIn, 0, CONFORMA_MATH_MUL,
                                              CONFORMA_MATH_ASIN, CONFORMA_MATH_MUL, CONFORMA_MATH_SUB, CONFORMA_MATH_MUL};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, c, nullptr}};
  const double sc[] = {scale, 2.0, 0.5, kPi};
  const conforma_math_kernel k{CONFORMA_MATH_MAP, opposite ? far_code : near_code,
                               opposite ? sizeof far_code : sizeof near_code, in, 1, sc, 4, count, 1, 1};
  if (opposite) {
    run_map(backend, k, out, [c, scale](std::size_t j) { return scale * (kPi - 2.0 * math::asin_clip(0.5 * c[j])); });
  } else {
    run_map(backend, k, out, [c, scale](std::size_t j) { return scale * (2.0 * math::asin_clip(0.5 * c[j])); });
  }
}

/// Hits by distance, then label.
bool hit_less(const Hit& a, const Hit& b) { return a.dist < b.dist || (a.dist == b.dist && a.label < b.label); }

/// What one thread's batches of distances keep between calls, so that a batch allocates
/// nothing once the buffers have grown to its size.
struct BatchScratch {
  std::vector<double> d;  // the dot products
  std::vector<std::size_t> which;
  std::vector<const double*> picked;
  std::vector<double> c;
  std::vector<double> angle;
  std::vector<double> omegas;
  std::vector<double> near_out;
  std::vector<double> bound;  // the lower bounds
  std::vector<std::size_t> keep;  // the rows whose distance is computed
  std::vector<double> gd;  // their dot products,
  std::vector<double> go;  // their Omega
  std::vector<double> gout;  // and their distances, gathered
  template <class T>
  static T* room(std::vector<T>& v, std::size_t n) {
    if (v.size() < n) v.resize(n);
    return v.data();
  }
};

BatchScratch& batch_scratch() {
  thread_local BatchScratch s;
  return s;
}

/// Squared lower bounds of the angle, of the geodesic distance and of the conformal distance, as
/// kernels. acos(c) = 2 asin(h) with h = sqrt((1 - c) / 2) for every c in [-1, 1], and the series
/// of asin has only positive terms, so 2 (h + h^3 / 6 + 3 h^5 / 40) <= acos(c): written with
/// U = h^2 and P = 1 + U (1/6 + U 3/40), its square is 4 U P^2, and the bound's square is
/// (t t) (U (4 (P P))) with t = scale, or t = (0.5 * (Omega(u) + Omega(v))) * scale. The gap is
/// under 0.1% for angles up to a radian, and no square root is taken.
/// The scalars: 0.5, Omega(u), scale, 4, 1, 1/6, 3/40.
struct BoundCode {
  std::uint8_t code[128] = {};
  std::size_t size = 0;
};
constexpr BoundCode bound_code(bool conformal, bool elliptic) {
  BoundCode b;
  const auto put = [&b](std::uint8_t x) { b.code[b.size++] = x; };
  const auto put_t = [&]() {  // t
    if (conformal) put(kSc), put(0), put(kSc), put(1), put(kIn), put(0), put(CONFORMA_MATH_ADD), put(CONFORMA_MATH_MUL);
    put(kSc), put(2);
    if (conformal) put(CONFORMA_MATH_MUL);
  };
  const auto put_u = [&]() {  // U = |1 - c| * 0.5, c = |d| (elliptic) or d
    put(kSc), put(4), put(kIn), put(1);
    if (elliptic) put(CONFORMA_MATH_ABS);
    put(CONFORMA_MATH_SUB), put(CONFORMA_MATH_ABS), put(kSc), put(0), put(CONFORMA_MATH_MUL);
  };
  const auto put_p = [&]() {  // P = 1 + U (1/6 + U 3/40)
    put(kSc), put(4);
    put_u();
    put(kSc), put(5);
    put_u();
    put(kSc), put(6), put(CONFORMA_MATH_MUL), put(CONFORMA_MATH_ADD), put(CONFORMA_MATH_MUL), put(CONFORMA_MATH_ADD);
  };
  put_t();
  put_t();
  put(CONFORMA_MATH_MUL);
  put_u();
  put(kSc), put(3);
  put_p();
  put_p();
  put(CONFORMA_MATH_MUL), put(CONFORMA_MATH_MUL), put(CONFORMA_MATH_MUL), put(CONFORMA_MATH_MUL);
  return b;
}
/// By [conformal][elliptic].
constexpr BoundCode kBound[2][2] = {{bound_code(false, false), bound_code(false, true)},
                                    {bound_code(true, false), bound_code(true, true)}};
constexpr double kSixth = 1.0 / 6.0;
constexpr double kThreeFortieths = 3.0 / 40.0;
/// A distance whose squared lower bound is at least (limit * kBoundMargin)^2 is more than the
/// limit: the bound's square and the distance each carry a relative error of a few units of
/// 2^-53 (about 1e-15), the margin is a thousand times that.
constexpr double kBoundMargin = 1.0 + 1e-12;

/// The squared bounds above on the CPU, for rows r < count (c = d[r]): one loop per kind, so that
/// each is a straight loop of products and sums.
template <bool kConformal, bool kElliptic>
void squared_bounds(const double* d, const double* omegas, double omega_u, double scale, std::size_t count,
                    double* out) {
  for (std::size_t r = 0; r < count; ++r) {
    const double c = kElliptic ? std::fabs(d[r]) : d[r];
    const double u = std::fabs(1.0 - c) * 0.5;
    const double p = 1.0 + u * (kSixth + u * kThreeFortieths);
    const double t = kConformal ? (0.5 * (omega_u + omegas[r])) * scale : scale;
    out[r] = (t * t) * (u * (4.0 * (p * p)));
  }
}

/// The angles (scale 1) or the geodesic distances (scale 1/sqrt(kappa)) from u to rows[r],
/// r < count, into out; with `omegas`, the conformal distances (Omega(u) + omegas[r]) / 2 times
/// those (omega_u = Omega(u)):
///  1. one SUM kernel over the rows: d[r] = <rows[r], u>, in the order of `dot`;
///  2. with a finite `limit`, one MAP kernel of the square of a lower bound of each distance
///     (above): a row whose squared bound is at least (limit * kBoundMargin)^2 is more than
///     `limit` away, and gets +infinity
///     instead of its distance (a caller that keeps only what is under the limit loses nothing,
///     and every distance it compares is exact); the pairs closer than kNearCos are kept. With
///     `limits`, each row has its own (a negative one: nothing is under it);
///  3. one MAP kernel over the rows kept: scale * acos(clip(|d[r]|)) (elliptic) or
///     scale * acos(clip(d[r])), and with `omegas` (0.5 * (omega_u + omegas[r])) * that, the
///     digits of the two maps one after the other;
///  4. for the pairs whose cosine is above kNearCos, the chord: per sign s, one SUM_SQRT
///     kernel of (u - s rows[r])^2, one MAP kernel of the chord's angle and, with `omegas`, one
///     MAP kernel of the conformal factor times it.
/// Each kernel is offered to the manifold's backend first; on the CPU the dot products are
/// math::dot_rows (the lanes in registers, the rows asked into the cache ahead) and each map is
/// one loop over the rows it is for.
void measure(const Manifold& m, const double* u, std::size_t n, const double* const* rows, std::size_t count,
             double scale, const double* omegas, double omega_u, double* out,
             double limit = std::numeric_limits<double>::infinity(), const double* limits = nullptr) {
  if (count == 0) return;
  const math::Backend* backend = m.backend;
  const bool elliptic = m.model == Model::Elliptic;
  BatchScratch& s = batch_scratch();
  double* d = BatchScratch::room(s.d, count);
  {
    static constexpr std::uint8_t code[] = {kIn, 0, kIn, 1, CONFORMA_MATH_MUL};
    const conforma_math_input in[] = {{CONFORMA_MATH_BY_ROW, nullptr, rows}, {CONFORMA_MATH_VECTOR, u, nullptr}};
    const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 2, nullptr, 0, n, count, 1};
    if (!math::offer(backend, k, d)) math::dot_rows(u, n, rows, count, d);
  }
  const auto near_pair = [d](std::size_t r) { return d[r] > kNearCos || d[r] < -kNearCos; };
  // The rows whose distance is computed: all of them, or those the bound keeps.
  std::size_t kept = count;
  std::size_t* keep = nullptr;
  std::size_t near = 0;  // the near pairs
  if (limit < std::numeric_limits<double>::infinity() || limits != nullptr) {
    double* bound = BatchScratch::room(s.bound, count);
    const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, omegas != nullptr ? omegas : d, nullptr},
                                      {CONFORMA_MATH_VECTOR, d, nullptr}};
    const double sc[] = {0.5, omega_u, scale, 4.0, 1.0, kSixth, kThreeFortieths};
    const BoundCode& code = kBound[omegas != nullptr ? 1 : 0][elliptic ? 1 : 0];
    const conforma_math_kernel k{CONFORMA_MATH_MAP, code.code, code.size, in, 2, sc, 7, count, 1, 1};
    if (!math::offer(backend, k, bound)) {
      if (omegas != nullptr) {
        (elliptic ? squared_bounds<true, true> : squared_bounds<true, false>)(d, omegas, omega_u, scale, count, bound);
      } else {
        (elliptic ? squared_bounds<false, true> : squared_bounds<false, false>)(d, omegas, omega_u, scale, count, bound);
      }
    }
    const auto cut_at = [](double l) { return l < 0.0 ? -1.0 : (l * kBoundMargin) * (l * kBoundMargin); };
    double cut = cut_at(limit);
    keep = BatchScratch::room(s.keep, count);
    kept = 0;
    near = 0;
    for (std::size_t r = 0; r < count; ++r) {
      const bool is_near = near_pair(r);
      near += is_near ? 1 : 0;
      if (limits != nullptr) cut = cut_at(limits[r]);
      if (bound[r] >= cut && !is_near) {
        out[r] = std::numeric_limits<double>::infinity();
      } else {
        keep[kept++] = r;
      }
    }
  } else {
    for (std::size_t r = 0; r < count; ++r) near += near_pair(r) ? 1 : 0;
  }
  if (kept != 0) {
    // The exact distances of the rows kept, from their dot products (and Omega): one MAP kernel
    // over them, gathered when only some are kept.
    const double* dk = d;
    const double* ok = omegas;
    double* to = out;
    if (kept != count) {
      double* gd = BatchScratch::room(s.gd, kept);
      for (std::size_t j = 0; j < kept; ++j) gd[j] = d[keep[j]];
      dk = gd;
      if (omegas != nullptr) {
        double* go = BatchScratch::room(s.go, kept);
        for (std::size_t j = 0; j < kept; ++j) go[j] = omegas[keep[j]];
        ok = go;
      }
      to = BatchScratch::room(s.gout, kept);
    }
    if (omegas == nullptr) {
      static constexpr std::uint8_t elliptic_code[] = {kSc, 0, kIn, 0, CONFORMA_MATH_ABS, CONFORMA_MATH_ACOS, CONFORMA_MATH_MUL};
      static constexpr std::uint8_t spherical_code[] = {kSc, 0, kIn, 0, CONFORMA_MATH_ACOS, CONFORMA_MATH_MUL};
      const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, dk, nullptr}};
      const double sc[] = {scale};
      const conforma_math_kernel k{CONFORMA_MATH_MAP, elliptic ? elliptic_code : spherical_code,
                                   elliptic ? sizeof elliptic_code : sizeof spherical_code, in, 1, sc, 1, kept, 1, 1};
      if (!math::offer(backend, k, to)) {
        if (elliptic) {
          for (std::size_t r = 0; r < kept; ++r) to[r] = scale * math::acos_clip(std::fabs(dk[r]));
        } else {
          for (std::size_t r = 0; r < kept; ++r) to[r] = scale * math::acos_clip(dk[r]);
        }
      }
    } else {
      static constexpr std::uint8_t elliptic_code[] = {kSc, 0, kSc, 1, kIn, 0, CONFORMA_MATH_ADD, CONFORMA_MATH_MUL,
                                                       kSc, 2, kIn, 1, CONFORMA_MATH_ABS, CONFORMA_MATH_ACOS,
                                                       CONFORMA_MATH_MUL, CONFORMA_MATH_MUL};
      static constexpr std::uint8_t spherical_code[] = {kSc, 0, kSc, 1, kIn, 0, CONFORMA_MATH_ADD, CONFORMA_MATH_MUL,
                                                        kSc, 2, kIn, 1, CONFORMA_MATH_ACOS, CONFORMA_MATH_MUL, CONFORMA_MATH_MUL};
      const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, ok, nullptr}, {CONFORMA_MATH_VECTOR, dk, nullptr}};
      const double sc[] = {0.5, omega_u, scale};
      const conforma_math_kernel k{CONFORMA_MATH_MAP, elliptic ? elliptic_code : spherical_code,
                                   elliptic ? sizeof elliptic_code : sizeof spherical_code, in, 2, sc, 3, kept, 1, 1};
      if (!math::offer(backend, k, to)) {
        if (elliptic) {
          for (std::size_t r = 0; r < kept; ++r) to[r] = (0.5 * (omega_u + ok[r])) * (scale * math::acos_clip(std::fabs(dk[r])));
        } else {
          for (std::size_t r = 0; r < kept; ++r) to[r] = (0.5 * (omega_u + ok[r])) * (scale * math::acos_clip(dk[r]));
        }
      }
    }
    if (kept != count) {
      for (std::size_t j = 0; j < kept; ++j) out[keep[j]] = to[j];
    }
  }
  // The near pairs, by the sign of their cosine: s = +1, then s = -1.
  if (near == 0) return;
  std::size_t* which = BatchScratch::room(s.which, near);
  const double** picked = BatchScratch::room(s.picked, near);
  double* c = BatchScratch::room(s.c, near);
  double* angle = BatchScratch::room(s.angle, near);
  double* near_omegas = omegas != nullptr ? BatchScratch::room(s.omegas, near) : nullptr;
  double* near_out = omegas != nullptr ? BatchScratch::room(s.near_out, near) : nullptr;
  for (const double sign : {1.0, -1.0}) {
    std::size_t k = 0;
    for (std::size_t r = 0; r < count; ++r) {
      if (sign > 0.0 ? d[r] > kNearCos : d[r] < -kNearCos) {
        which[k] = r;
        picked[k++] = rows[r];
      }
    }
    if (k == 0) continue;
    chords(backend, u, n, picked, k, sign, c);
    chord_angles(backend, c, k, scale, !elliptic && sign < 0.0, angle);
    if (omegas == nullptr) {
      for (std::size_t j = 0; j < k; ++j) out[which[j]] = angle[j];
      continue;
    }
    // (Omega(u) + Omega(v)) / 2 times the chord's angle: one MAP kernel.
    for (std::size_t j = 0; j < k; ++j) near_omegas[j] = omegas[which[j]];
    static constexpr std::uint8_t code[] = {kSc, 0, kSc, 1, kIn, 0, CONFORMA_MATH_ADD, CONFORMA_MATH_MUL, kIn, 1, CONFORMA_MATH_MUL};
    const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, near_omegas, nullptr}, {CONFORMA_MATH_VECTOR, angle, nullptr}};
    const double sc[] = {0.5, omega_u};
    const conforma_math_kernel kc{CONFORMA_MATH_MAP, code, sizeof code, in, 2, sc, 2, k, 1, 1};
    if (!math::offer(backend, kc, near_out)) {
      for (std::size_t j = 0; j < k; ++j) near_out[j] = (0.5 * (omega_u + near_omegas[j])) * angle[j];
    }
    for (std::size_t j = 0; j < k; ++j) out[which[j]] = near_out[j];
  }
}

/// The coordinates of each point, as a kernel's rows; the items each has (u's, or fewer
/// when a point has fewer).
std::size_t rows_of(const Vec& u, const Vec* const* vs, std::size_t count, const double** rows) {
  std::size_t n = u.size();
  for (std::size_t r = 0; r < count; ++r) {
    rows[r] = vs[r]->data();
    n = std::min(n, vs[r]->size());
  }
  return n;
}

/// exp(-(d^2) / (2 sigma^2)), the item of the field's anchors (postfix, without the weight).
#define CONFORMA_GAUSSIAN(d, s)                                                                      \
  kIn, d, kIn, d, CONFORMA_MATH_MUL, CONFORMA_MATH_NEG, kSc, 0, kIn, s, CONFORMA_MATH_MUL, kIn, s, \
      CONFORMA_MATH_MUL, CONFORMA_MATH_DIV, CONFORMA_MATH_EXP

}  // namespace

double Manifold::angle(const Vec& u, const Vec& v) const noexcept {
  const double* row = v.data();
  double out = 0.0;
  measure(*this, u.data(), std::min(u.size(), v.size()), &row, 1, 1.0, nullptr, 0.0, &out);
  return out;
}

double Manifold::geodesic(const Vec& u, const Vec& v) const noexcept {
  const double* row = v.data();
  double out = 0.0;
  measure(*this, u.data(), std::min(u.size(), v.size()), &row, 1, 1.0 / std::sqrt(kappa), nullptr, 0.0, &out);
  return out;
}

void Manifold::geodesics(const Vec& u, const Vec* const* vs, std::size_t count, double* out) const {
  Scratch<const double*> rows(count);
  measure(*this, u.data(), rows_of(u, vs, count, rows.data()), rows.data(), count, 1.0 / std::sqrt(kappa), nullptr, 0.0, out);
}

void Manifold::angles(const Vec& u, const Vec* const* vs, std::size_t count, double* out) const {
  Scratch<const double*> rows(count);
  measure(*this, u.data(), rows_of(u, vs, count, rows.data()), rows.data(), count, 1.0, nullptr, 0.0, out);
}

double Manifold::diameter() const noexcept {
  return (model == Model::Elliptic ? 0.5 * kPi : kPi) * radius();
}

Vec Manifold::representative(const Vec& u, const Vec& v) const {
  if (model == Model::Elliptic && dot(u, v) < 0.0) {
    Vec flipped(v.size());
    for (std::size_t i = 0; i < v.size(); ++i) flipped[i] = -v[i];
    return flipped;
  }
  return v;
}

Vec Manifold::arc_point(const Vec& u, const Vec& v, double t) const {
  return slerp(u, representative(u, v), t);
}

double Manifold::vertex_angle(const Vec& a, const Vec& b, const Vec& c) const {
  const auto tangent = [&](const Vec& p, bool* degenerate) {
    const Vec rep = representative(b, p);
    const double proj = dot(rep, b);
    Vec tan(b.size());
    for (std::size_t i = 0; i < b.size(); ++i) tan[i] = rep[i] - proj * b[i];
    const double n = norm(tan);
    *degenerate = !(n > 1e-12);
    if (!*degenerate) {
      for (auto& x : tan) x /= n;
    }
    return tan;
  };
  bool da = false;
  bool dc = false;
  const Vec ta = tangent(a, &da);
  const Vec tc = tangent(c, &dc);
  if (da || dc) return 0.0;
  return std::acos(clip(dot(ta, tc), -1.0, 1.0));
}

bool Manifold::same_point(const Vec& u, const Vec& v) const noexcept {
  if (u.size() != v.size()) return false;
  if (u == v) return true;
  if (model != Model::Elliptic) return false;
  for (std::size_t i = 0; i < u.size(); ++i) {
    if (u[i] != -v[i]) return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// ConformalField
// ---------------------------------------------------------------------------
void ConformalField::set_omega0(double omega0) noexcept {
  omega0_ = omega0 > kOmegaFloor ? omega0 : kOmegaFloor;
  ++version_;
}

void ConformalField::set_zoom(double zoom) noexcept {
  zoom_ = (zoom > kOmegaFloor && std::isfinite(zoom)) ? zoom : kOmegaFloor;
  ++version_;
}

void ConformalField::restore(double omega0, double zoom, std::vector<Anchor> anchors) {
  omega0_ = omega0;
  zoom_ = zoom;
  anchors_ = std::move(anchors);
  ++version_;
}

std::size_t ConformalField::add_anchor(Anchor anchor) {
  if (!(anchor.sigma > 0.0) || !std::isfinite(anchor.sigma) || !std::isfinite(anchor.w)) {
    throw std::invalid_argument("anchor needs a finite weight and sigma > 0");
  }
  anchor.a = normalize(anchor.a);
  anchors_.push_back(std::move(anchor));
  ++version_;
  return anchors_.size() - 1;
}

bool ConformalField::update_anchor(std::size_t index, double w, double sigma) {
  if (index >= anchors_.size() || !(sigma > 0.0) || !std::isfinite(sigma) || !std::isfinite(w)) return false;
  anchors_[index].w = w;
  anchors_[index].sigma = sigma;
  ++version_;
  return true;
}

bool ConformalField::move_anchor(std::size_t index, const Vec& position) {
  if (index >= anchors_.size() || position.size() != anchors_[index].a.size()) return false;
  anchors_[index].a = normalize(position);
  ++version_;
  return true;
}

bool ConformalField::remove_anchor(std::size_t index) {
  if (index >= anchors_.size()) return false;
  anchors_.erase(anchors_.begin() + static_cast<std::ptrdiff_t>(index));
  ++version_;
  return true;
}

double ConformalField::omega(const Manifold& m, const Vec& u) const noexcept {
  double sum = omega0_;
  const std::size_t count = anchors_.size();
  if (count != 0) {
    // The anchors' distances in one batch, then one sum kernel of w_k exp(-d_k^2 / (2 sigma_k^2)),
    // in the order of math.h, added to Omega_0.
    Scratch<const Vec*> at(count);
    Scratch<double> d(count);
    Scratch<double> w(count);
    Scratch<double> sigma(count);
    for (std::size_t k = 0; k < count; ++k) {
      at[k] = &anchors_[k].a;
      w[k] = anchors_[k].w;
      sigma[k] = anchors_[k].sigma;
    }
    m.geodesics(u, at.data(), count, d.data());
    static constexpr std::uint8_t code[] = {kIn, 1, CONFORMA_GAUSSIAN(0, 2), CONFORMA_MATH_MUL};
    const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, d.data(), nullptr},
                                      {CONFORMA_MATH_VECTOR, w.data(), nullptr},
                                      {CONFORMA_MATH_VECTOR, sigma.data(), nullptr}};
    const double sc[] = {2.0};
    const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 3, sc, 1, count, 1, 1};
    const double* dd = d.data();
    const double* ww = w.data();
    const double* ss = sigma.data();
    sum = omega0_ + run_sum(m.backend, k, [dd, ww, ss](std::size_t i) {
            return ww[i] * std::exp(-(dd[i] * dd[i]) / (2.0 * ss[i] * ss[i]));
          });
  }
  sum *= zoom_;
  return sum > kOmegaFloor ? sum : kOmegaFloor;  // also maps NaN to the floor
}

double ConformalField::adapt(const Manifold& m, const Vec& u, double target, double rate, double new_sigma) {
  const double error = target - omega(m, u);
  const std::size_t count = anchors_.size();
  std::vector<double> phi(count);
  double strongest = 0.0;
  if (count != 0) {
    // phi_k = exp(-d_k^2 / (2 sigma_k^2)): the anchors' distances in one batch, one map kernel.
    std::vector<const Vec*> at(count);
    std::vector<double> d(count);
    std::vector<double> sigma(count);
    for (std::size_t k = 0; k < count; ++k) {
      at[k] = &anchors_[k].a;
      sigma[k] = anchors_[k].sigma;
    }
    m.geodesics(u, at.data(), count, d.data());
    static constexpr std::uint8_t code[] = {CONFORMA_GAUSSIAN(0, 1)};
    const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, d.data(), nullptr}, {CONFORMA_MATH_VECTOR, sigma.data(), nullptr}};
    const double sc[] = {2.0};
    const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 2, sc, 1, count, 1, 1};
    const double* dd = d.data();
    const double* ss = sigma.data();
    run_map(m.backend, k, phi.data(), [dd, ss](std::size_t i) { return std::exp(-(dd[i] * dd[i]) / (2.0 * ss[i] * ss[i])); });
    for (const double p : phi) strongest = std::max(strongest, p);
  }
  if (anchors_.empty() || strongest < 1e-3) {
    add_anchor(Anchor{normalize(u), rate * error, new_sigma});
  } else {
    // w_k + (rate * error) phi_k: one map kernel.
    std::vector<double> w(count);
    std::vector<double> next(count);
    for (std::size_t k = 0; k < count; ++k) w[k] = anchors_[k].w;
    static constexpr std::uint8_t code[] = {kIn, 0, kSc, 0, kIn, 1, CONFORMA_MATH_MUL, CONFORMA_MATH_ADD};
    const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, w.data(), nullptr}, {CONFORMA_MATH_VECTOR, phi.data(), nullptr}};
    const double step = rate * error;
    const double sc[] = {step};
    const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 2, sc, 1, count, 1, 1};
    const double* ww = w.data();
    const double* pp = phi.data();
    run_map(m.backend, k, next.data(), [ww, pp, step](std::size_t i) { return ww[i] + step * pp[i]; });
    for (std::size_t k = 0; k < count; ++k) anchors_[k].w = next[k];
    ++version_;
  }
  return omega(m, u);
}

#undef CONFORMA_GAUSSIAN

// ---------------------------------------------------------------------------
// batches of distances
// ---------------------------------------------------------------------------
void IDistanceMetric::distances_cached(const Vec& u, double omega_u, const Vec* const* vs, const double* omegas,
                                       std::size_t count, double* out) const {
  for (std::size_t r = 0; r < count; ++r) out[r] = distance_cached(u, omega_u, *vs[r], omegas[r]);
}

void GeodesicMetric::distances_cached(const Vec& u, double omega_u, const Vec* const* vs, const double* omegas,
                                      std::size_t count, double* out) const {
  (void)omega_u;
  (void)omegas;
  m_.geodesics(u, vs, count, out);
}

void MidpointConformalMetric::distances_cached(const Vec& u, double omega_u, const Vec* const* vs, const double* omegas,
                                               std::size_t count, double* out) const {
  if (count == 0) return;
  const Manifold& m = space_->manifold;
  Scratch<const double*> rows(count);
  // d_E and (Omega(u) + Omega(v_r)) / 2 * d_E(u, v_r) in one batch of kernels.
  measure(m, u.data(), rows_of(u, vs, count, rows.data()), rows.data(), count, 1.0 / std::sqrt(m.kappa), omegas, omega_u, out);
}

double Space::conformal(const Vec& u, const Vec& v) const noexcept {
  return 0.5 * (omega(u) + omega(v)) * manifold.geodesic(u, v);
}

// ---------------------------------------------------------------------------
// PathIntegralConformalMetric
// ---------------------------------------------------------------------------
PathIntegralConformalMetric::PathIntegralConformalMetric(const Space* space, std::size_t steps)
    : space_(space), steps_(steps == 0 ? 1 : steps) {
  if (steps_ > 1 && steps_ % 2 == 1) ++steps_;  // Simpson needs an even count
}

double PathIntegralConformalMetric::distance(const Vec& u, const Vec& v) const {
  const Manifold& m = space_->manifold;
  const double d = m.geodesic(u, v);
  if (!(d > 0.0)) return 0.0;
  const Vec end = m.representative(u, v);
  const auto omega_at = [&](double t) { return space_->omega(slerp(u, end, t)); };
  if (steps_ == 1) return 0.5 * (omega_at(0.0) + omega_at(1.0)) * d;
  const double h = 1.0 / static_cast<double>(steps_);
  double sum = omega_at(0.0) + omega_at(1.0);
  for (std::size_t i = 1; i < steps_; ++i) {
    sum += (i % 2 == 1 ? 4.0 : 2.0) * omega_at(static_cast<double>(i) * h);
  }
  return d * sum * h / 3.0;
}

// ---------------------------------------------------------------------------
// level sampling and pruning
// ---------------------------------------------------------------------------
int sample_level(Rng& rng, std::size_t M, double omega_ratio, double alpha, int max_level) {
  const double r = 1.0 - rng.uniform();  // (0, 1]
  const double inv_ln_m = 1.0 / std::log(static_cast<double>(std::max<std::size_t>(M, 2)));
  const double boost = std::pow(clip(omega_ratio, 0.5, 2.0), alpha);
  const double level = std::floor(-std::log(r) * inv_ln_m * boost);
  if (!(level > 0.0)) return 0;
  return level >= static_cast<double>(max_level) ? max_level : static_cast<int>(level);
}

int key_level(std::uint64_t key, std::size_t M, double omega_ratio, double alpha, int max_level) {
  // The top 53 bits of a mix of the key, as a number in (0, 1]: what Rng::uniform would give.
  const std::uint64_t bits = Rng::mix(key, 0x9E3779B97F4A7C15ull) >> 11;
  const double r = (static_cast<double>(bits) + 1.0) * 0x1.0p-53;
  const double inv_ln_m = 1.0 / std::log(static_cast<double>(std::max<std::size_t>(M, 2)));
  const double boost = std::pow(clip(omega_ratio, 0.5, 2.0), alpha);
  const double level = std::floor(-std::log(r) * inv_ln_m * boost);
  if (!(level > 0.0)) return 0;
  return level >= static_cast<double>(max_level) ? max_level : static_cast<int>(level);
}

const char* meet_name(Meet how) noexcept {
  switch (how) {
    case Meet::Inside: return "inside";
    case Meet::Holds: return "holds";
    case Meet::On: return "on";
    case Meet::Through: return "through";
    case Meet::End: return "end";
    case Meet::Joins: return "joins";
    case Meet::Overlaps: return "overlaps";
  }
  return "inside";  // GCOVR_EXCL_LINE: every Meet is named above
}

bool meet_from_name(const std::string& name, Meet& out) noexcept {
  for (const Meet how : {Meet::Inside, Meet::Holds, Meet::On, Meet::Through, Meet::End, Meet::Joins, Meet::Overlaps}) {
    if (name == meet_name(how)) {
      out = how;
      return true;
    }
  }
  return false;
}

namespace {

/// The converse of a meet: Inside and Holds, On and Through, End and Joins; Overlaps is its own.
Meet converse(Meet how) noexcept {
  if (how == Meet::Overlaps) return how;
  const int n = static_cast<int>(how);
  return static_cast<Meet>(n % 2 == 1 ? n + 1 : n - 1);
}

}  // namespace

namespace {

/// A candidate of the pruning, as the rules read it.
struct PruneItem {
  std::uint32_t id = 0;
  double omega = 1.0;
  double dist = 0.0;
};

/// The rules of prune_neighbors over candidates c[0 .. count) sorted by (dist, id):
/// distances(e, kept, k, limit, out) gives d(c[e], c[kept[j]]) for j < k into out (one batch of
/// kernels; a distance surely at least `limit` may come out as +infinity, as only whether it is
/// under the limit counts), separation(e, r) the angle the rule of theta_min compares. Fills
/// `kept` with the positions kept (backfill included) and `pruned` with those the rules rejected.
/// Whether e is kept depends only on whether some kept r makes it redundant, not on which r is
/// looked at first.
template <class Distances, class Separation>
void prune_sorted(const PruneParams& params, double omega_q, const PruneItem* c, std::size_t count, std::size_t cap,
                  Distances&& distances, Separation&& separation, std::vector<std::uint32_t>& kept,
                  std::vector<std::uint32_t>& pruned) {
  kept.clear();
  pruned.clear();
  std::size_t previous = count;
  for (std::size_t at = 0; at < count; ++at) {
    const PruneItem& e = c[at];
    // The same id carries the same distance, so duplicates are adjacent.
    if (previous != count && c[previous].id == e.id) continue;
    previous = at;
    if (kept.size() >= cap) break;
    const double tau = params.gamma * (omega_q / e.omega);
    bool keep = true;
    // The distances from e to the kept, a tile of them at a time (one batch of kernels each):
    // the first kept that makes e redundant ends the walk, so few are computed for nothing.
    constexpr std::size_t kChunk = math::kGridTile;
    double d_er[kChunk];
    for (std::size_t j0 = 0; keep && j0 < kept.size(); j0 += kChunk) {
      const std::size_t chunk = std::min(kChunk, kept.size() - j0);
      const double limit = tau * e.dist;
      distances(at, kept.data() + j0, chunk, limit, d_er);
      for (std::size_t j = 0; j < chunk; ++j) {
        if (d_er[j] < limit) {
          keep = false;  // conformal diversity: e is redundant next to the kept one
          break;
        }
        if (params.theta_min > 0.0 && separation(at, kept[j0 + j]) < params.theta_min) {
          keep = false;  // angular redundancy
          break;
        }
      }
    }
    (keep ? kept : pruned).push_back(static_cast<std::uint32_t>(at));
  }
  if (params.backfill) {
    for (const std::uint32_t at : pruned) {
      if (kept.size() >= cap) break;
      kept.push_back(at);
    }
  }
}

}  // namespace

std::vector<std::uint32_t> prune_neighbors(const Manifold& m, const IDistanceMetric& metric,
                                           const PruneParams& params, const Vec& q, double omega_q,
                                           std::vector<PruneCandidate> candidates, std::size_t cap,
                                           std::vector<std::uint32_t>* pruned_out) {
  std::sort(candidates.begin(), candidates.end(), [](const PruneCandidate& a, const PruneCandidate& b) {
    return a.dist < b.dist || (a.dist == b.dist && a.id < b.id);
  });
  std::vector<PruneItem> items(candidates.size());
  for (std::size_t i = 0; i < candidates.size(); ++i) items[i] = PruneItem{candidates[i].id, candidates[i].omega, candidates[i].dist};
  std::vector<std::uint32_t> kept;
  std::vector<std::uint32_t> pruned;
  const auto distances = [&](std::size_t e, const std::uint32_t* to, std::size_t k, double, double* out) {
    const Vec* points[math::kGridTile];
    double omegas[math::kGridTile];
    for (std::size_t j = 0; j < k; ++j) {
      points[j] = candidates[to[j]].v;
      omegas[j] = candidates[to[j]].omega;
    }
    metric.distances_cached(*candidates[e].v, candidates[e].omega, points, omegas, k, out);
  };
  const auto separation = [&](std::size_t e, std::size_t r) {
    return params.mode == PruneAngleMode::PointSeparation ? m.angle(*candidates[e].v, *candidates[r].v)
                                                         : m.vertex_angle(*candidates[e].v, q, *candidates[r].v);
  };
  prune_sorted(params, omega_q, items.data(), items.size(), cap, distances, separation, kept, pruned);
  if (pruned_out != nullptr) {
    pruned_out->clear();
    for (const std::uint32_t at : pruned) pruned_out->push_back(candidates[at].id);
  }
  std::vector<std::uint32_t> out;
  out.reserve(kept.size());
  for (const std::uint32_t at : kept) out.push_back(candidates[at].id);
  return out;
}

// ---------------------------------------------------------------------------
// EcHnsw
// ---------------------------------------------------------------------------
// Storage. Nodes are kept in spans of kSpan ids (Span). What a search reads lies in arrays of
// the span, indexed by the node's place in it: the points, dim coordinates each, one after
// another from a cache line (coords); Omega at each point (omegas); a byte that marks a removed
// node (dead); the links of layer 0, M_max0 + 1 words a node, the count and then the ids
// (links0). So a step of a search reads a node's links in one place and its neighbours' points
// from addresses it computes, and asks for them ahead. The rest of a node (label, radius, level,
// links above layer 0, tags) is in its Node; what it meets and its edges in lists beside it.
struct EcHnsw::Node {
  Label label = 0;
  double radius = 0.0;                            // > 0: a cap of this geodesic radius
  int level = 0;
  std::vector<std::vector<std::uint32_t>> upper;  // one list per layer 1..level
  std::vector<std::uint32_t> tags;                // tag ids, sorted
};

// The storage of kSpan node ids (the last span: those given out so far). Every array has room
// for the whole span from the start; the lists of what nodes meet and of their edges are made
// when the first node of the span has one.
struct EcHnsw::Span {
  std::vector<double, LineAllocator<double>> coords;  // dim_ coordinates of each node
  std::vector<double> omegas;                         // Omega at each node's point
  std::vector<std::uint8_t> dead;                     // 1 for a removed node (a tombstone)
  std::vector<std::uint32_t> links0;                  // stride0_ words of each node: its links on layer 0
  std::vector<Node> nodes;
  std::vector<std::uint8_t> grade;                    // each node's Grade (a space with channels)
  std::vector<std::uint8_t> dirty;                    // each node's Dirty bits, for the next save
  std::vector<std::vector<MeetRef>> meets;            // what each node meets: none, or kSpan lists
  std::vector<std::vector<EdgeRef>> out;              // each node's edges out: none, or kSpan lists
  std::vector<std::vector<EdgeRef>> in;               // and in

  Span(std::size_t dim, std::size_t stride0)
      : coords(kSpan * dim, 0.0), omegas(kSpan, 0.0), dead(kSpan, 0), links0(kSpan * stride0, 0u), nodes(kSpan),
        grade(kSpan, 0), dirty(kSpan, 0) {}
};

// Where a span is. In memory (span), or written out to the index's file (at, length; `room`
// bytes are kept for it there, so that it is written over in place while it fits); and the
// flags of the clock: used since the last trim, changed since it was last written out, and
// whether `bytes` counts it as it is now. The slot stays in memory when its span goes, with
// vector_of's copies of its points (made on first use by compare-exchange, so that threads that
// ask at once agree on one copy, and dropped when the point changes).
struct EcHnsw::Slot {
  std::atomic<Span*> span{nullptr};
  std::atomic<std::uint8_t> used{1};
  std::atomic<std::uint8_t> changed{1};
  std::atomic<std::uint8_t> sized{0};
  std::atomic<std::uint8_t> listed{0};  // in resident_ or on the stack of arrivals
  std::uint32_t index = 0;              // its place among the slots
  std::atomic<std::atomic<Vec*>*> views{nullptr};
  std::uint64_t at = 0;
  std::uint64_t length = 0;
  std::uint64_t room = 0;
  std::size_t bytes = 0;
  Slot() = default;
  Slot(const Slot&) = delete;
  Slot& operator=(const Slot&) = delete;
  ~Slot() {
    delete span.load(std::memory_order_relaxed);
    std::atomic<Vec*>* v = views.load(std::memory_order_relaxed);
    if (v == nullptr) return;
    for (std::uint32_t i = 0; i < kSpan; ++i) delete v[i].load(std::memory_order_relaxed);
    delete[] v;
  }
};

std::size_t EcHnsw::span_bytes(const Span& s) {
  std::size_t bytes = sizeof(Span) + s.coords.capacity() * sizeof(double) + s.omegas.capacity() * sizeof(double) + s.dead.capacity() +
                      s.links0.capacity() * sizeof(std::uint32_t) + s.nodes.capacity() * sizeof(Node) + s.grade.capacity() +
                      s.dirty.capacity();
  for (const Node& n : s.nodes) {
    bytes += n.upper.capacity() * sizeof(std::vector<std::uint32_t>) + n.tags.capacity() * sizeof(std::uint32_t);
    for (const auto& list : n.upper) bytes += list.capacity() * sizeof(std::uint32_t);
  }
  bytes += s.meets.capacity() * sizeof(std::vector<MeetRef>);
  for (const auto& list : s.meets) bytes += list.capacity() * sizeof(MeetRef);
  bytes += (s.out.capacity() + s.in.capacity()) * sizeof(std::vector<EdgeRef>);
  for (const auto& list : s.out) bytes += list.capacity() * sizeof(EdgeRef);
  for (const auto& list : s.in) bytes += list.capacity() * sizeof(EdgeRef);
  return bytes;
}

EcHnsw::Span& EcHnsw::span_of(std::uint32_t id, bool write) const {
  Slot& slot = *slots_[id >> kSpanBits];
  Span* s = slot.span.load(std::memory_order_acquire);
  if (s == nullptr) s = bring_in(slot);
  // Each flag is written only when it changes, so that threads reading one span do not write
  // its cache line over and over.
  if (slot.used.load(std::memory_order_relaxed) == 0) slot.used.store(1, std::memory_order_relaxed);
  if (write) {
    if (slot.changed.load(std::memory_order_relaxed) == 0) slot.changed.store(1, std::memory_order_relaxed);
    if (slot.sized.load(std::memory_order_relaxed) != 0) slot.sized.store(0, std::memory_order_relaxed);
  }
  return *s;
}

namespace {
constexpr std::uint32_t kInSpan = (1u << 8) - 1;  // a node's place in its span: id & kInSpan
}  // namespace

inline const double* EcHnsw::row(std::uint32_t id) const { return span_of(id, false).coords.data() + (id & kInSpan) * dim_; }
inline double* EcHnsw::row(std::uint32_t id) { return span_of(id, true).coords.data() + (id & kInSpan) * dim_; }
inline bool EcHnsw::dead(std::uint32_t id) const { return span_of(id, false).dead[id & kInSpan] != 0; }
inline void EcHnsw::set_dead(std::uint32_t id, bool d) { span_of(id, true).dead[id & kInSpan] = d ? 1 : 0; }
inline double EcHnsw::omega_of(std::uint32_t id) const { return span_of(id, false).omegas[id & kInSpan]; }
inline void EcHnsw::set_omega(std::uint32_t id, double omega) { span_of(id, true).omegas[id & kInSpan] = omega; }
inline const EcHnsw::Node& EcHnsw::node(std::uint32_t id) const { return span_of(id, false).nodes[id & kInSpan]; }
inline EcHnsw::Node& EcHnsw::node_w(std::uint32_t id) { return span_of(id, true).nodes[id & kInSpan]; }
inline std::uint8_t EcHnsw::grade_byte(std::uint32_t id) const { return span_of(id, false).grade[id & kInSpan]; }
inline void EcHnsw::set_grade(std::uint32_t id, std::uint8_t grade) { span_of(id, true).grade[id & kInSpan] = grade; }
inline std::uint8_t EcHnsw::dirty_bits(std::uint32_t id) const { return span_of(id, false).dirty[id & kInSpan]; }
inline const std::uint32_t* EcHnsw::block0(std::uint32_t id) const {
  return span_of(id, false).links0.data() + (id & kInSpan) * stride0_;
}
inline std::uint32_t* EcHnsw::block0_w(std::uint32_t id) { return span_of(id, true).links0.data() + (id & kInSpan) * stride0_; }
inline const std::uint32_t* EcHnsw::links(std::uint32_t id, int layer, std::size_t* count) const {
  if (layer != 0) return upper_links(id, layer, count);
  const std::uint32_t* block = block0(id);
  *count = block[0];
  return block + 1;
}
inline int EcHnsw::channel_of(std::uint32_t id) const { return params_.channels ? static_cast<int>(grade_byte(id)) : 0; }
inline Grade EcHnsw::grade_at(std::uint32_t id) const { return params_.channels ? static_cast<Grade>(grade_byte(id)) : Grade::None; }
inline Grade EcHnsw::link_grade(const MeetRef& link) const { return link.grade != Grade::None ? link.grade : grade_at(link.id); }
inline const std::vector<EcHnsw::MeetRef>& EcHnsw::meet_list(std::uint32_t id) const {
  static const std::vector<MeetRef> none;
  const Span& s = span_of(id, false);
  return s.meets.empty() ? none : s.meets[id & kInSpan];
}
inline std::vector<EcHnsw::MeetRef>& EcHnsw::meet_list_w(std::uint32_t id) {
  Span& s = span_of(id, true);
  if (s.meets.empty()) s.meets.resize(kSpan);
  return s.meets[id & kInSpan];
}
inline const std::vector<EcHnsw::EdgeRef>& EcHnsw::out_list(std::uint32_t id) const {
  static const std::vector<EdgeRef> none;
  const Span& s = span_of(id, false);
  return s.out.empty() ? none : s.out[id & kInSpan];
}
inline const std::vector<EcHnsw::EdgeRef>& EcHnsw::in_list(std::uint32_t id) const {
  static const std::vector<EdgeRef> none;
  const Span& s = span_of(id, false);
  return s.in.empty() ? none : s.in[id & kInSpan];
}
inline std::vector<EcHnsw::EdgeRef>& EcHnsw::out_list_w(std::uint32_t id) {
  Span& s = span_of(id, true);
  if (s.out.empty()) {
    s.out.resize(kSpan);
    s.in.resize(kSpan);
  }
  return s.out[id & kInSpan];
}
inline std::vector<EcHnsw::EdgeRef>& EcHnsw::in_list_w(std::uint32_t id) {
  Span& s = span_of(id, true);
  if (s.out.empty()) {
    s.out.resize(kSpan);
    s.in.resize(kSpan);
  }
  return s.in[id & kInSpan];
}

// --- spans out of memory ---------------------------------------------------------------------
// A span is written out as its arrays as they lie in memory, then each node's lists, each with
// its length first. The file is the index's own, made when the first span goes out and gone
// with the index; a span read back is read with pread, which any thread may call at once.

namespace {
struct Bytes {
  std::vector<std::uint8_t> b;
  void raw(const void* p, std::size_t n) {
    const auto* q = static_cast<const std::uint8_t*>(p);
    b.insert(b.end(), q, q + n);
  }
  template <class T>
  void put(T x) {
    raw(&x, sizeof x);
  }
  template <class T>
  void list(const std::vector<T>& v) {
    put(static_cast<std::uint32_t>(v.size()));
    if (!v.empty()) raw(v.data(), v.size() * sizeof(T));
  }
};

struct Reading {
  const std::uint8_t* p;
  const std::uint8_t* end;
  void raw(void* out, std::size_t n) {
    if (static_cast<std::size_t>(end - p) < n) throw std::runtime_error("a span read back is shorter than it was written");
    std::copy(p, p + n, static_cast<std::uint8_t*>(out));
    p += n;
  }
  template <class T>
  T get() {
    T x{};
    raw(&x, sizeof x);
    return x;
  }
  template <class T>
  void list(std::vector<T>& v) {
    v.resize(get<std::uint32_t>());
    if (!v.empty()) raw(v.data(), v.size() * sizeof(T));
  }
};

void write_all(int fd, const std::uint8_t* p, std::size_t n, std::uint64_t at) {
  while (n > 0) {
    const ::ssize_t w = ::pwrite(fd, p, n, static_cast<::off_t>(at));
    if (w <= 0) throw std::runtime_error("the space could not write a span out to its file");
    p += w;
    n -= static_cast<std::size_t>(w);
    at += static_cast<std::uint64_t>(w);
  }
}

void read_all(int fd, std::uint8_t* p, std::size_t n, std::uint64_t at) {
  while (n > 0) {
    const ::ssize_t r = ::pread(fd, p, n, static_cast<::off_t>(at));
    if (r <= 0) throw std::runtime_error("the space could not read a span back from its file");
    p += r;
    n -= static_cast<std::size_t>(r);
    at += static_cast<std::uint64_t>(r);
  }
}
}  // namespace

std::vector<std::uint8_t> EcHnsw::encode_span(const Span& s) const {
  Bytes out;
  out.b.reserve(span_bytes(s));
  out.raw(s.coords.data(), s.coords.size() * sizeof(double));
  out.raw(s.omegas.data(), s.omegas.size() * sizeof(double));
  out.raw(s.dead.data(), s.dead.size());
  out.raw(s.grade.data(), s.grade.size());
  out.raw(s.dirty.data(), s.dirty.size());
  out.raw(s.links0.data(), s.links0.size() * sizeof(std::uint32_t));
  for (const Node& n : s.nodes) {
    out.put(n.label);
    out.put(n.radius);
    out.put(static_cast<std::int32_t>(n.level));
    // The lists above layer 0 as they are: a node moved away by compact keeps its level and no lists.
    out.put(static_cast<std::uint32_t>(n.upper.size()));
    for (const auto& list : n.upper) out.list(list);
    out.list(n.tags);
  }
  out.put(static_cast<std::uint8_t>(s.meets.empty() ? 0 : 1));
  for (const auto& list : s.meets) out.list(list);
  out.put(static_cast<std::uint8_t>(s.out.empty() ? 0 : 1));
  for (const auto& list : s.out) out.list(list);
  for (const auto& list : s.in) out.list(list);
  return std::move(out.b);
}

std::unique_ptr<EcHnsw::Span> EcHnsw::decode_span(const std::vector<std::uint8_t>& bytes) const {
  auto s = std::make_unique<Span>(dim_, stride0_);
  Reading in{bytes.data(), bytes.data() + bytes.size()};
  in.raw(s->coords.data(), s->coords.size() * sizeof(double));
  in.raw(s->omegas.data(), s->omegas.size() * sizeof(double));
  in.raw(s->dead.data(), s->dead.size());
  in.raw(s->grade.data(), s->grade.size());
  in.raw(s->dirty.data(), s->dirty.size());
  in.raw(s->links0.data(), s->links0.size() * sizeof(std::uint32_t));
  for (Node& n : s->nodes) {
    n.label = in.get<Label>();
    n.radius = in.get<double>();
    n.level = in.get<std::int32_t>();
    n.upper.resize(in.get<std::uint32_t>());
    for (auto& list : n.upper) in.list(list);
    in.list(n.tags);
  }
  if (in.get<std::uint8_t>() != 0) {
    s->meets.resize(kSpan);
    for (auto& list : s->meets) in.list(list);
  }
  if (in.get<std::uint8_t>() != 0) {
    s->out.resize(kSpan);
    s->in.resize(kSpan);
    for (auto& list : s->out) in.list(list);
    for (auto& list : s->in) in.list(list);
  }
  if (in.p != in.end) throw std::runtime_error("a span read back is longer than it was written");
  return s;
}

EcHnsw::Span* EcHnsw::bring_in(Slot& slot) const {
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(slot.length));
  read_all(spill_, bytes.data(), bytes.size(), slot.at);
  std::unique_ptr<Span> fresh = decode_span(bytes);
  Span* seen = nullptr;
  if (!slot.span.compare_exchange_strong(seen, fresh.get(), std::memory_order_acq_rel, std::memory_order_acquire)) return seen;
  slot.sized.store(0, std::memory_order_relaxed);
  read_.fetch_add(1, std::memory_order_relaxed);
  if (slot.listed.exchange(1, std::memory_order_acq_rel) == 0) arrived(slot.index);
  return fresh.release();
}

void EcHnsw::arrived(std::uint32_t slot) const {
  auto* a = new Arrival{slot, arrivals_.load(std::memory_order_relaxed)};
  while (!arrivals_.compare_exchange_weak(a->next, a, std::memory_order_release, std::memory_order_relaxed)) {
  }
}

void EcHnsw::take_arrivals() {
  Arrival* a = arrivals_.exchange(nullptr, std::memory_order_acquire);
  while (a != nullptr) {
    resident_.push_back(a->slot);
    Arrival* next = a->next;
    delete a;
    a = next;
  }
}

void EcHnsw::write_out(Slot& slot, const Span& span) {
  if (spill_ < 0) {
    // A file of the index's own: made, opened and unlinked at once, so that it goes with the
    // index (or the process) and nothing else can open it.
    const char* dir = std::getenv("TMPDIR");
    std::string path = std::string(dir != nullptr && *dir != '\0' ? dir : "/tmp") + "/conforma-space-XXXXXX";
    spill_ = ::mkstemp(path.data());
    if (spill_ < 0) throw std::runtime_error("the space could not make a file to write its spans out to");
    ::unlink(path.c_str());
  }
  const std::vector<std::uint8_t> bytes = encode_span(span);
  if (bytes.size() > slot.room) {
    // Room at the end of the file, twice what it needs, the next power of 2: a span that grows
    // is moved a few times only.
    std::uint64_t room = 4096;
    while (room < bytes.size()) room *= 2;
    slot.at = spill_end_;
    slot.room = room;
    spill_end_ += room;
  }
  write_all(spill_, bytes.data(), bytes.size(), slot.at);
  slot.length = bytes.size();
  slot.changed.store(0, std::memory_order_relaxed);
  ++written_;
}

void EcHnsw::trim() {
  since_trim_ = 0;
  if (params_.memory == 0 || slots_.empty()) return;
  take_arrivals();
  std::size_t total = 0;
  for (const std::uint32_t at : resident_) {
    Slot& slot = *slots_[at];
    const Span* s = slot.span.load(std::memory_order_relaxed);
    if (slot.sized.load(std::memory_order_relaxed) == 0) {
      slot.bytes = span_bytes(*s);
      slot.sized.store(1, std::memory_order_relaxed);
    }
    total += slot.bytes;
  }
  if (total <= params_.memory) return;
  // The clock, over the spans in memory: one used since the hand last passed it is passed once
  // more (its flag cleared); one not used is written out (if it changed since it last was) and
  // let go. Down to 7/8 of the limit, so that the next trims have room before they write
  // anything out.
  const std::size_t goal = params_.memory - params_.memory / 8;
  std::size_t gone = 0;
  const std::size_t round = resident_.size();
  for (std::size_t step = 0; step < 2 * round && total > goal && !resident_.empty(); ++step) {
    if (clock_ >= resident_.size()) clock_ = 0;
    Slot& slot = *slots_[resident_[clock_]];
    if (slot.used.exchange(0, std::memory_order_relaxed) != 0) {
      ++clock_;
      continue;
    }
    Span* s = slot.span.load(std::memory_order_relaxed);
    if (slot.changed.load(std::memory_order_relaxed) != 0) write_out(slot, *s);
    slot.span.store(nullptr, std::memory_order_release);
    slot.listed.store(0, std::memory_order_relaxed);
    total -= slot.bytes;
    gone += slot.bytes;
    delete s;
    // Out of the list: the last one takes its place, and the hand stays to look at it.
    resident_[clock_] = resident_.back();
    resident_.pop_back();
  }
#if defined(__GLIBC__)
  // The allocator keeps what was freed for itself; the pages of what went are given back, so
  // that the limit holds for the process, not only for what the index counts.
  if (gone > 0) ::malloc_trim(0);
#else
  (void)gone;
#endif
}

void EcHnsw::trim_now() {
  // Within the index's own runs: about once a span's worth of nodes added or changed.
  if (params_.memory == 0 || ++since_trim_ < kSpan) return;
  trim();
}

void EcHnsw::set_memory(std::size_t bytes) {
  if (params_.memory == 0 && bytes != 0) {
    // Spans made without a limit were not listed: all of them are in memory.
    for (std::size_t at = 0; at < slots_.size(); ++at) {
      if (slots_[at]->listed.exchange(1, std::memory_order_relaxed) == 0) resident_.push_back(static_cast<std::uint32_t>(at));
    }
  }
  params_.memory = bytes;
  trim();
}

EcHnsw::SpanStats EcHnsw::span_stats() const {
  SpanStats out;
  out.spans = slots_.size();
  for (const auto& slot : slots_) {
    if (slot->span.load(std::memory_order_acquire) != nullptr) ++out.in_memory;
  }

  out.written = written_;
  out.read = read_.load(std::memory_order_relaxed);
  return out;
}

void EcHnsw::drop_view(std::uint32_t id) {
  std::atomic<Vec*>* views = slots_[id >> kSpanBits]->views.load(std::memory_order_acquire);
  if (views != nullptr) delete views[id & kInSpan].exchange(nullptr, std::memory_order_acq_rel);
}

void EcHnsw::move_view(std::uint32_t from, std::uint32_t to) {
  drop_view(to);
  std::atomic<Vec*>* views = slots_[from >> kSpanBits]->views.load(std::memory_order_acquire);
  Vec* v = views == nullptr ? nullptr : views[from & kInSpan].exchange(nullptr, std::memory_order_acq_rel);
  if (v == nullptr) return;
  Slot& slot = *slots_[to >> kSpanBits];
  std::atomic<Vec*>* into = slot.views.load(std::memory_order_acquire);
  if (into == nullptr) {
    into = new std::atomic<Vec*>[kSpan]();
    slot.views.store(into, std::memory_order_release);
  }
  into[to & kInSpan].store(v, std::memory_order_release);
}

struct EcHnsw::Cand {
  double dist = 0.0;
  std::uint32_t id = 0;
  bool operator<(const Cand& o) const noexcept { return dist < o.dist || (dist == o.dist && id < o.id); }
  bool operator>(const Cand& o) const noexcept { return o < *this; }
};

struct EcHnsw::Counters {
  std::uint64_t hops = 0;
  std::uint64_t evals = 0;
};

// The search state of one thread. Each search starts a new mark, so a mark left by a search of
// another index (or an earlier one of this) never counts as visited; the marks are 16 bits, so
// they take half the cache, and are cleared once every 65535 searches.
struct EcHnsw::Scratch {
  std::vector<std::uint16_t> stamp;
  std::uint16_t mark = 0;
  std::vector<Cand> open;           // a heap: the closest candidate on top
  std::vector<Cand> best;           // a heap: the farthest result on top
  std::vector<std::uint32_t> ids;   // the batch a search hands to the metric: the nodes,
  std::vector<double> dists;        // their distances,
  std::vector<const double*> rows;  // their points
  std::vector<double> omegas;       // and their Omega
  Vec query;                        // copies of the points for a metric that takes Vecs
  std::vector<Vec> views;
  std::vector<const Vec*> points;
  std::vector<Cand> pool;  // select: the candidates
  std::vector<std::uint32_t> kept;
  std::vector<std::uint32_t> pruned;
  std::vector<std::uint32_t> re_pool;  // reselect: the list and what joins it,
  std::vector<std::uint32_t> re_ids;   // those that can be linked,
  std::vector<double> re_dists;        // their distances
  std::vector<Cand> re_cands;
  void begin(std::size_t n) {
    if (stamp.size() < n) stamp.resize(n, 0u);
    if (++mark == 0) {
      std::fill(stamp.begin(), stamp.end(), static_cast<std::uint16_t>(0));
      mark = 1;
    }
  }
  bool visit(std::uint32_t id) {
    if (stamp[id] == mark) return false;
    stamp[id] = mark;
    return true;
  }
};

EcHnsw::Scratch& EcHnsw::scratch() {
  thread_local Scratch s;
  return s;
}

struct EcHnsw::Found {
  std::vector<std::vector<Cand>> layers;  // what the search found on each layer it searched
};

namespace {
constexpr double kDegToRad = kPi / 180.0;

/// The candidates of one thread's pruning, as the rules read them.
std::vector<PruneItem>& prune_items() {
  thread_local std::vector<PruneItem> items;
  return items;
}
}  // namespace

EcHnsw::EcHnsw(Space space, HnswParams params)
    : space_(std::move(space)), params_(params), rng_(params.seed) {
  if (!(space_.manifold.kappa > 0.0)) throw std::invalid_argument("curvature kappa must be > 0");
  if (space_.manifold.dim == 0) throw std::invalid_argument("dimension must be > 0");
  if (params_.M < 2) params_.M = 2;
  if (params_.M_max0 < params_.M) params_.M_max0 = params_.M;
  if (params_.ef_construction < params_.M) params_.ef_construction = params_.M;
  if (params_.ef_search == 0) params_.ef_search = 1;
  if (params_.max_level < 0) params_.max_level = 0;
  prune_.gamma = params_.gamma;
  prune_.theta_min = params_.min_angle_deg * kDegToRad;
  prune_.mode = params_.prune_mode;
  prune_.backfill = params_.backfill;
  dim_ = space_.manifold.dim;
  stride0_ = params_.M_max0 + 1;
  if (params_.memory == 0) {
    // A limit for every index that sets none, in bytes: to see a program run with its spaces
    // mostly out of memory.
    const char* limit = std::getenv("CONFORMA_SPACE_MEMORY");
    if (limit != nullptr && *limit != '\0') params_.memory = static_cast<std::size_t>(std::strtoull(limit, nullptr, 10));
  }
  metric_ = std::make_shared<MidpointConformalMetric>(&space_);
  refresh_route();
}

EcHnsw::~EcHnsw() {
  take_arrivals();
  if (spill_ >= 0) ::close(spill_);
}

void EcHnsw::refresh_route() noexcept {
  route_ = nullptr;
  route_conformal_ = false;
  if (const auto* conformal = dynamic_cast<const MidpointConformalMetric*>(metric_.get())) {
    route_ = &conformal->space()->manifold;
    route_conformal_ = true;
  } else if (const auto* geodesic = dynamic_cast<const GeodesicMetric*>(metric_.get())) {
    route_ = &geodesic->manifold();
  }
}

void EcHnsw::set_field(const ConformalField& field) {
  space_.field = field;
  for (std::uint32_t id = 0; id < count_; ++id) {
    trim_now();
    set_omega(id, omega_at(id));
  }
}

void EcHnsw::set_route_metric(std::shared_ptr<const IDistanceMetric> metric) {
  metric_ = metric ? std::move(metric) : std::make_shared<MidpointConformalMetric>(&space_);
  refresh_route();
}

// --- storage --------------------------------------------------------------------------------
const std::uint32_t* EcHnsw::upper_links(std::uint32_t id, int layer, std::size_t* count) const {
  const std::vector<std::uint32_t>& list = node(id).upper[static_cast<std::size_t>(layer) - 1];
  *count = list.size();
  return list.data();
}

std::vector<std::uint32_t> EcHnsw::links_of(std::uint32_t id, int layer) const {
  std::size_t count = 0;
  const std::uint32_t* list = links(id, layer, &count);
  return std::vector<std::uint32_t>(list, list + count);
}

void EcHnsw::set_links(std::uint32_t id, int layer, const std::uint32_t* ids, std::size_t count) {
  if (layer == 0) {
    if (count >= stride0_) throw std::length_error("more links on layer 0 than M_max0");
    std::uint32_t* block = block0_w(id);
    std::copy(ids, ids + count, block + 1);
    block[0] = static_cast<std::uint32_t>(count);
    return;
  }
  node_w(id).upper[static_cast<std::size_t>(layer) - 1].assign(ids, ids + count);
}

std::uint32_t EcHnsw::add_node(Label label, const Vec& unit, double omega, int level) {
  const std::uint32_t id = count_;
  if ((id & kInSpan) == 0) {
    slots_.push_back(std::make_unique<Slot>());
    slots_.back()->index = static_cast<std::uint32_t>(slots_.size() - 1);
    slots_.back()->span.store(new Span(dim_, stride0_), std::memory_order_release);
    if (params_.memory != 0) {
      slots_.back()->listed.store(1, std::memory_order_relaxed);
      resident_.push_back(static_cast<std::uint32_t>(slots_.size() - 1));
    }
  }
  ++count_;
  Node& node = node_w(id);
  node.label = label;
  node.level = level;
  node.upper.resize(static_cast<std::size_t>(level));
  std::copy(unit.begin(), unit.end(), row(id));
  set_omega(id, omega);
  return id;
}

void EcHnsw::shrink_to(std::uint32_t kept) {
  // The ids past `kept` in its span hold nothing again, and the spans after it go.
  for (std::uint32_t id = kept; id < count_ && (id & kInSpan) != 0; ++id) drop_view(id);
  if ((kept & kInSpan) != 0) {
    Span& s = span_of(kept, true);
    for (std::uint32_t at = kept & kInSpan; at < kSpan; ++at) {
      s.nodes[at] = Node{};
      std::fill(s.coords.begin() + at * dim_, s.coords.begin() + (at + 1) * dim_, 0.0);
      std::fill(s.links0.begin() + at * stride0_, s.links0.begin() + (at + 1) * stride0_, 0u);
      s.omegas[at] = 0.0;
      s.dead[at] = 0;
      s.grade[at] = 0;
      s.dirty[at] = 0;
      if (!s.meets.empty()) s.meets[at].clear();
      if (!s.out.empty()) {
        s.out[at].clear();
        s.in[at].clear();
      }
    }
  }
  slots_.resize((static_cast<std::size_t>(kept) + kSpan - 1) >> kSpanBits);
  take_arrivals();
  const std::size_t slots = slots_.size();
  resident_.erase(std::remove_if(resident_.begin(), resident_.end(), [slots](std::uint32_t s) { return s >= slots; }), resident_.end());
  clock_ = 0;
  count_ = kept;
}

double EcHnsw::omega_at(std::uint32_t id) const {
  thread_local Vec point;
  point.assign(row(id), row(id) + dim_);
  return space_.omega(point);
}

// --- distances ------------------------------------------------------------------------------
void EcHnsw::route_rows(const double* q, double omega_q, const double* const* rows, const double* omegas, std::size_t count,
                        double* out, double limit) const {
  if (count == 0) return;
  if (route_ != nullptr) {
    // What GeodesicMetric::distances_cached and MidpointConformalMetric::distances_cached
    // compute, on the rows themselves.
    measure(*route_, q, dim_, rows, count, 1.0 / std::sqrt(route_->kappa), route_conformal_ ? omegas : nullptr, omega_q, out,
            limit);
    return;
  }
  Scratch& s = scratch();
  s.query.assign(q, q + dim_);
  if (s.views.size() < count) s.views.resize(count);
  s.points.resize(count);
  for (std::size_t j = 0; j < count; ++j) {
    s.views[j].assign(rows[j], rows[j] + dim_);
    s.points[j] = &s.views[j];
  }
  metric_->distances_cached(s.query, omega_q, s.points.data(), omegas, count, out);
}

double EcHnsw::dist_query(const double* q, double omega_q, std::uint32_t id, Counters& c) const {
  if (route_ != nullptr) {  // a batch of one: the digits of distance_cached
    double out = 0.0;
    dist_batch(q, omega_q, &id, 1, &out, c);
    return out;
  }
  ++c.evals;
  Scratch& s = scratch();
  s.query.assign(q, q + dim_);
  if (s.views.empty()) s.views.resize(1);
  s.views[0].assign(row(id), row(id) + dim_);
  return metric_->distance_cached(s.query, omega_q, s.views[0], omega_of(id));
}

void EcHnsw::dist_batch(const double* q, double omega_q, const std::uint32_t* ids, std::size_t count, double* out,
                        Counters& c, double limit) const {
  c.evals += count;
  Scratch& s = scratch();
  s.rows.resize(count);
  s.omegas.resize(count);
  for (std::size_t j = 0; j < count; ++j) {
    s.rows[j] = row(ids[j]);
    s.omegas[j] = omega_of(ids[j]);
  }
  route_rows(q, omega_q, s.rows.data(), s.omegas.data(), count, out, limit);
}

// --- the search of one layer, the choice of links -------------------------------------------
void EcHnsw::search_layer(const double* q, double omega_q, const std::vector<Cand>& entries, std::size_t ef, int layer,
                          Counters& c, std::uint32_t exclude, std::vector<Cand>& out) const {
  Scratch& s = scratch();
  s.begin(count_);
  std::vector<Cand>& open = s.open;  // closest first
  std::vector<Cand>& best = s.best;  // farthest live result on top
  open.clear();
  best.clear();
  const std::greater<Cand> closer;
  Cand fallback{std::numeric_limits<double>::infinity(), kNone};
  const auto offer = [&](const Cand& cand) {
    open.push_back(cand);
    std::push_heap(open.begin(), open.end(), closer);
    if (cand < fallback) fallback = cand;
    if (!dead(cand.id) && cand.id != exclude) {
      best.push_back(cand);
      std::push_heap(best.begin(), best.end());
      if (best.size() > ef) {
        std::pop_heap(best.begin(), best.end());
        best.pop_back();
      }
    }
  };
  for (const Cand& e : entries) {
    if (s.visit(e.id)) offer(e);
  }
  const std::size_t point_bytes = dim_ * sizeof(double);
  while (!open.empty()) {
    const Cand cur = open.front();
    if (best.size() >= ef && cur.dist > best.front().dist) break;
    std::pop_heap(open.begin(), open.end(), closer);
    open.pop_back();
    ++c.hops;
    if (layer > 0 && layer > node(cur.id).level) continue;
    // The neighbours not seen yet, their points asked into the cache as they are found, their
    // distances in one batch, then offered in order.
    std::size_t count = 0;
    const std::uint32_t* list = links(cur.id, layer, &count);
    if (s.ids.size() < count) s.ids.resize(count);
    std::uint32_t* fresh = s.ids.data();
    std::uint16_t* stamp = s.stamp.data();
    const std::uint16_t mark = s.mark;
    std::size_t found = 0;
    for (std::size_t j = 0; j < count; ++j) {
      const std::uint32_t n = list[j];
      if (stamp[n] != mark) {
        stamp[n] = mark;
        fresh[found++] = n;
        math::prefetch(row(n), point_bytes);
      }
    }
    if (found == 0) continue;
    if (s.dists.size() < found) s.dists.resize(found);
    // With the results full, only what comes under the farthest of them is offered.
    const double limit = best.size() >= ef ? best.front().dist : std::numeric_limits<double>::infinity();
    dist_batch(q, omega_q, fresh, found, s.dists.data(), c, limit);
    for (std::size_t j = 0; j < found; ++j) {
      const double d = s.dists[j];
      if (best.size() < ef || d < best.front().dist) offer(Cand{d, fresh[j]});
    }
  }
  // Ascending, the order of the heap's pops; written after `entries` was read (it may be out).
  std::sort_heap(best.begin(), best.end());
  out.assign(best.begin(), best.end());
  // Nothing live was reachable: hand back the closest node seen so that a
  // descent can continue through tombstones.
  if (out.empty() && fallback.id != kNone) out.push_back(fallback);
}

std::vector<std::uint32_t> EcHnsw::select(std::uint32_t self, const double* q, double omega_q,
                                          const std::vector<Cand>& candidates, int layer) const {
  Scratch& s = scratch();
  std::vector<Cand>& pool = s.pool;
  pool.clear();
  for (const Cand& cand : candidates) {
    if (cand.id == self || dead(cand.id)) continue;
    pool.push_back(cand);
  }
  // prune_neighbors' rules, on the nodes' rows: by distance (then id), the conformal
  // diversity and the angle of each against those kept, then the backfill. The results of a
  // search come in that order already.
  if (!std::is_sorted(pool.begin(), pool.end())) std::sort(pool.begin(), pool.end());
  std::vector<PruneItem>& items = prune_items();
  items.resize(pool.size());
  for (std::size_t i = 0; i < pool.size(); ++i) items[i] = PruneItem{pool[i].id, omega_of(pool[i].id), pool[i].dist};
  const auto distances = [&](std::size_t e, const std::uint32_t* to, std::size_t k, double limit, double* out) {
    const double* rows[math::kGridTile];
    double omegas[math::kGridTile];
    for (std::size_t j = 0; j < k; ++j) {
      rows[j] = row(items[to[j]].id);
      omegas[j] = items[to[j]].omega;
    }
    route_rows(row(items[e].id), items[e].omega, rows, omegas, k, out, limit);
  };
  const auto separation = [&](std::size_t e, std::size_t r) {
    const double* u = row(items[e].id);
    const double* v = row(items[r].id);
    if (prune_.mode == PruneAngleMode::PointSeparation) {
      double angle = 0.0;
      measure(space_.manifold, u, dim_, &v, 1, 1.0, nullptr, 0.0, &angle);  // Manifold::angle
      return angle;
    }
    return space_.manifold.vertex_angle(Vec(u, u + dim_), Vec(q, q + dim_), Vec(v, v + dim_));
  };
  prune_sorted(prune_, omega_q, items.data(), items.size(), cap(layer), distances, separation, s.kept, s.pruned);
  std::vector<std::uint32_t> out(s.kept.size());
  for (std::size_t i = 0; i < s.kept.size(); ++i) out[i] = items[s.kept[i]].id;
  return out;
}

void EcHnsw::choose_again(std::uint32_t id, int layer, const std::uint32_t* extra, std::size_t extra_count) {
  Scratch& s = scratch();
  std::size_t count = 0;
  const std::uint32_t* list = links(id, layer, &count);
  std::vector<std::uint32_t>& pool = s.re_pool;
  pool.assign(list, list + count);
  pool.insert(pool.end(), extra, extra + extra_count);
  std::sort(pool.begin(), pool.end());
  pool.erase(std::unique(pool.begin(), pool.end()), pool.end());
  std::vector<std::uint32_t>& ids = s.re_ids;
  ids.clear();
  for (const std::uint32_t other : pool) {
    if (other == id || dead(other)) continue;
    if (layer > node(other).level) continue;
    ids.push_back(other);
  }
  std::vector<double>& dists = s.re_dists;
  dists.resize(ids.size());
  Counters unused;
  dist_batch(row(id), omega_of(id), ids.data(), ids.size(), dists.data(), unused);
  std::vector<Cand>& candidates = s.re_cands;
  candidates.clear();
  for (std::size_t j = 0; j < ids.size(); ++j) candidates.push_back(Cand{dists[j], ids[j]});
  const std::vector<std::uint32_t> chosen = select(id, row(id), omega_of(id), candidates, layer);
  set_links(id, layer, chosen.data(), chosen.size());
}

void EcHnsw::reselect(std::uint32_t id, int layer, const std::uint32_t* extra, std::size_t extra_count) {
  choose_again(id, layer, extra, extra_count);
  touch(id, kDirtyLinks);
}

bool EcHnsw::link_back(std::uint32_t other, int layer, std::uint32_t id) {
  std::size_t count = 0;
  const std::uint32_t* list = links(other, layer, &count);
  if (std::find(list, list + count, id) != list + count) return false;
  if (count < cap(layer)) {
    if (layer == 0) {
      std::uint32_t* block = block0_w(other);
      block[1 + count] = id;
      block[0] = static_cast<std::uint32_t>(count + 1);
    } else {
      node_w(other).upper[static_cast<std::size_t>(layer) - 1].push_back(id);
    }
  } else {
    // A full list: chosen again from itself and the new node.
    choose_again(other, layer, &id, 1);
  }
  return true;
}

void EcHnsw::link(std::uint32_t id, int layer, const std::vector<std::uint32_t>& selected) {
  set_links(id, layer, selected.data(), selected.size());
  touch(id, kDirtyLinks);
  for (const std::uint32_t other : selected) {
    if (link_back(other, layer, id)) touch(other, kDirtyLinks);
  }
}

void EcHnsw::connect_from_top(std::uint32_t id) {
  const double* q = row(id);  // coords_ does not grow while the node is linked
  const double omega_q = omega_of(id);
  const int level = node(id).level;
  const int ch = channel_of(id);
  Counters c;
  std::vector<Cand> entry{Cand{dist_query(q, omega_q, entry_[ch], c), entry_[ch]}};
  for (int l = top_[ch]; l > level; --l) search_layer(q, omega_q, entry, 1, l, c, id, entry);
  std::vector<Cand> found;
  for (int l = std::min(level, top_[ch]); l >= 0; --l) {
    search_layer(q, omega_q, entry, params_.ef_construction, l, c, id, found);
    link(id, l, select(id, q, omega_q, found, l));
    if (!found.empty()) entry.swap(found);
  }
}

void EcHnsw::pick_new_entry(int ch) {
  std::uint32_t best = kNone;
  for (std::uint32_t i = 0; i < count_; ++i) {
    if (dead(i) || channel_of(i) != ch) continue;
    if (best == kNone || node(i).level > node(best).level) best = i;
  }
  entry_[static_cast<std::size_t>(ch)] = best;
  top_[static_cast<std::size_t>(ch)] = best == kNone ? -1 : node(best).level;
  max_level_ = *std::max_element(top_.begin(), top_.end());
}

int EcHnsw::link_new(std::uint32_t id) {
  const auto ch = static_cast<std::size_t>(channel_of(id));
  const int level = node(id).level;
  ++live_;
  const bool first = clive_[ch]++ == 0;
  if (!first) connect_from_top(id);
  if (first || level > top_[ch]) {
    entry_[ch] = id;
    top_[ch] = level;
  }
  max_level_ = std::max(max_level_, level);
  return level;
}

int EcHnsw::insert(Label label, const Vec& v) {
  if (params_.channels) return insert_point(label, v, Rng::mix(label, 0));
  if (v.size() != space_.manifold.dim) throw std::invalid_argument("vector dimension does not match the space");
  if (by_label_.count(label) != 0) throw std::invalid_argument("label already present in the index");
  if (count_ >= kNone - 1) throw std::length_error("index is full");
  const Vec unit = normalize(v);
  const double omega = space_.omega(unit);
  const int level = sample_level(rng_, params_.M, omega / space_.field.omega0(), params_.alpha, params_.max_level);
  const std::uint32_t id = add_node(label, unit, omega, level);
  by_label_[label] = id;
  return link_new(id);
}

bool EcHnsw::update_vec(Label label, const Vec& v) {
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) return false;
  if (v.size() != space_.manifold.dim) throw std::invalid_argument("vector dimension does not match the space");
  const std::uint32_t id = it->second;
  const Grade grade = grade_at(id);
  if (grade == Grade::Pair || grade == Grade::Circle) {
    throw std::invalid_argument("a pair or a circle is where its points were: remove it and insert it again");
  }
  if (params_.channels) {
    // The pairs made from a point stay where they were made, and it still ends them.
    keep_pair_ends(id);
    unmeet(id, true);
  }
  const int level = node(id).level;
  std::vector<std::vector<std::uint32_t>> old(static_cast<std::size_t>(level) + 1);
  for (int l = 0; l <= level; ++l) old[static_cast<std::size_t>(l)] = links_of(id, l);
  const Vec unit = normalize(v);
  std::copy(unit.begin(), unit.end(), row(id));
  drop_view(id);
  set_omega(id, space_.omega(unit));
  touch(id, kDirtyNode);
  // 1. Former neighbours re-evaluate their lists (the moved node competes at
  //    its new position; its other former neighbours are offered as bridges).
  for (int l = 0; l <= level; ++l) {
    const std::vector<std::uint32_t>& former = old[static_cast<std::size_t>(l)];
    for (const std::uint32_t other : former) {
      if (!dead(other)) reselect(other, l, former.data(), former.size());
    }
  }
  // 2. The node itself is linked again from the top.
  if (clive_[static_cast<std::size_t>(channel_of(id))] > 1) connect_from_top(id);
  if (params_.channels) meet_new(id);
  return true;
}

bool EcHnsw::remove(Label label) {
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) return false;
  const std::uint32_t id = it->second;
  if (params_.channels) {
    keep_pair_ends(id);  // the pairs made from it stay where they were made
    unmeet(id);
  }
  drop_edges(id);
  set_dead(id, 1);
  touch(id, kDirtyMeta);
  by_label_.erase(it);
  --live_;
  ++tombstones_;
  const int ch = channel_of(id);
  --clive_[static_cast<std::size_t>(ch)];
  if (id == entry_[static_cast<std::size_t>(ch)]) pick_new_entry(ch);
  return true;
}

std::size_t EcHnsw::repair() {
  if (tombstones_ == 0) return 0;
  std::size_t rewired = 0;
  constexpr std::size_t kMaxBridged = 64;  // bound on tombstones walked per list
  std::vector<std::uint32_t> pending;
  std::vector<std::uint32_t> bridges;
  for (std::uint32_t id = 0; id < count_; ++id) {
    if (dead(id)) continue;
    for (int l = 0; l <= node(id).level; ++l) {
      std::size_t count = 0;
      const std::uint32_t* list = links(id, l, &count);
      pending.clear();
      for (std::size_t j = 0; j < count; ++j) {
        if (dead(list[j])) pending.push_back(list[j]);
      }
      if (pending.empty()) continue;
      Scratch& s = scratch();
      s.begin(count_);
      s.visit(id);
      for (const std::uint32_t gone : pending) s.visit(gone);
      bridges.clear();
      std::size_t walked = 0;
      while (!pending.empty() && walked < kMaxBridged) {
        const std::uint32_t gone = pending.back();
        pending.pop_back();
        ++walked;
        if (l > node(gone).level) continue;
        std::size_t gone_count = 0;
        const std::uint32_t* gone_list = links(gone, l, &gone_count);
        for (std::size_t j = 0; j < gone_count; ++j) {
          const std::uint32_t x = gone_list[j];
          if (!s.visit(x)) continue;
          if (dead(x)) {
            pending.push_back(x);
          } else {
            bridges.push_back(x);
          }
        }
      }
      reselect(id, l, bridges.data(), bridges.size());
      ++rewired;
    }
  }
  for (std::uint32_t id = 0; id < count_; ++id) {
    if (!dead(id)) continue;
    std::uint32_t* block = block0_w(id);
    bool had = block[0] != 0;
    block[0] = 0;
    for (auto& list : node_w(id).upper) {
      had = had || !list.empty();
      list.clear();
    }
    if (had) touch(id, kDirtyLinks);
  }
  return rewired;
}

std::size_t EcHnsw::compact() {
  repair();
  if (tombstones_ == 0) return 0;
  forget_tag_edges();
  const std::size_t n = count_;
  std::vector<std::uint32_t> remap(n, kNone);
  std::uint32_t kept = 0;
  for (std::uint32_t i = 0; i < n; ++i) {
    if (!dead(i)) remap[i] = kept++;
  }
  // In place, in order: node i moves to remap[i] <= i, its links renumbered (links to removed
  // nodes dropped). A list is read before it is written over, in the same order.
  for (std::uint32_t i = 0; i < n; ++i) {
    trim_now();
    const std::uint32_t k = remap[i];
    if (k == kNone) continue;
    const std::uint32_t* from = block0(i);
    std::uint32_t* to = block0_w(k);
    const std::uint32_t count = from[0];
    std::uint32_t m = 0;
    for (std::uint32_t j = 0; j < count; ++j) {
      const std::uint32_t mapped = remap[from[1 + j]];
      if (mapped != kNone) to[1 + m++] = mapped;
    }
    to[0] = m;
    for (auto& list : node_w(i).upper) {
      std::size_t w = 0;
      for (const std::uint32_t other : list) {
        if (remap[other] != kNone) list[w++] = remap[other];
      }
      list.resize(w);
    }
    if (params_.channels) {
      // A live node meets live nodes only (unmeet unlinked the removed ones).
      for (MeetRef& m : meet_list_w(i)) m.id = remap[m.id];
    }
    // A live node's edges join live nodes only (drop_edges removed the others').
    const bool edges = !out_list(i).empty() || !in_list(i).empty() || !out_list(k).empty() || !in_list(k).empty();
    if (edges) {
      for (EdgeRef& e : out_list_w(i)) e.other = remap[e.other];
      for (EdgeRef& e : in_list_w(i)) e.other = remap[e.other];
    }
    if (k != i) {
      std::copy(row(i), row(i) + dim_, row(k));
      set_omega(k, omega_of(i));
      set_dead(k, false);
      node_w(k) = std::move(node_w(i));
      move_view(i, k);
      if (params_.channels) {
        set_grade(k, grade_byte(i));
        meet_list_w(k) = std::move(meet_list_w(i));
        meet_list_w(i).clear();
      }
      if (edges) {
        out_list_w(k) = std::move(out_list_w(i));
        in_list_w(k) = std::move(in_list_w(i));
        out_list_w(i).clear();
        in_list_w(i).clear();
      }
    }
  }
  const std::size_t removed = n - kept;
  for (const std::uint32_t id : dirty_list_) span_of(id, true).dirty[id & kInSpan] = 0;
  dirty_list_.clear();
  shrink_to(kept);
  if (params_.channels) {
    // A shape keeps the points it was made from that are still there.
    std::unordered_map<std::uint32_t, Shape> shapes;
    for (auto& [id, shape] : shapes_) {
      if (remap[id] == kNone) continue;
      std::uint32_t kept_points = 0;
      for (std::uint32_t k = 0; k < shape.points; ++k) {
        const std::uint32_t p = shape.through[k];
        if (p != kNone && remap[p] != kNone) shape.through[kept_points++] = remap[p];
      }
      for (std::uint32_t k = kept_points; k < 3; ++k) shape.through[k] = kNone;
      shape.points = kept_points;
      shapes.emplace(remap[id], std::move(shape));
    }
    shapes_ = std::move(shapes);
    circle_ids_.clear();
    for (std::uint32_t i = 0; i < kept; ++i) {
      if (grade_byte(i) == static_cast<std::uint8_t>(Grade::Circle)) circle_ids_.push_back(i);
    }
  }
  for (std::size_t ch = 0; ch < kChannels; ++ch) {
    entry_[ch] = clive_[ch] > 0 && entry_[ch] != kNone ? remap[entry_[ch]] : kNone;
    if (clive_[ch] == 0) top_[ch] = -1;
  }
  if (live_ == 0) max_level_ = -1;
  by_label_.clear();
  cap_ids_.clear();
  for (std::uint32_t i = 0; i < count_; ++i) {
    by_label_[node(i).label] = i;
    if (node(i).radius > 0.0) cap_ids_.push_back(i);
  }
  rebuild_tag_members();
  if (params_.channels) rebuild_roots();
  tombstones_ = 0;
  edge_journal_.clear();
  // The ids changed: the next save writes everything.
  renumbered_ = true;
  return removed;
}

void EcHnsw::record_layer(SearchStats* stats, int layer, std::uint32_t entry, const std::vector<Cand>& out,
                          const Counters& before, const Counters& after) const {
  if (stats == nullptr) return;
  LayerTrace trace;
  trace.layer = layer;
  trace.entry = node(entry).label;
  trace.exit = out.empty() ? trace.entry : node(out.front().id).label;
  trace.hops = static_cast<std::uint32_t>(after.hops - before.hops);
  trace.dist_evals = static_cast<std::uint32_t>(after.evals - before.evals);
  trace.best = out.empty() ? 0.0 : out.front().dist;
  stats->layers.push_back(trace);
}

int EcHnsw::default_channel() const noexcept {
  if (!params_.channels) return 0;
  for (int ch = 1; ch < static_cast<int>(kChannels); ++ch) {
    if (clive_[static_cast<std::size_t>(ch)] > 0) return ch;
  }
  return 1;
}

RouteState EcHnsw::descend(const Vec& q_raw, int to_layer, SearchStats* stats) const {
  return descend_in(q_raw, to_layer, stats, default_channel());
}

RouteState EcHnsw::descend_in(const Vec& q_raw, int to_layer, SearchStats* stats, int ch) const {
  RouteState out;
  if (live_ == 0) return out;
  if (q_raw.size() != space_.manifold.dim) throw std::invalid_argument("query dimension does not match the space");
  const auto c_ = static_cast<std::size_t>(ch);
  if (clive_[c_] == 0) return out;
  const Vec q = normalize(q_raw);
  const double omega_q = space_.omega(q);
  const int target = std::max(to_layer, 0);
  const int top = top_[c_];
  Counters c;
  std::vector<Cand> cur{Cand{dist_query(q.data(), omega_q, entry_[c_], c), entry_[c_]}};
  for (int l = top; l >= target; --l) {
    const Counters before = c;
    const std::uint32_t entry = cur.front().id;
    search_layer(q.data(), omega_q, cur, 1, l, c, kNone, cur);
    record_layer(stats, l, entry, cur, before, c);
  }
  // A target above the top layer means "no layer searched yet".
  out.layer = target > top ? top + 1 : target;
  for (const Cand& cand : cur) out.candidates.push_back(Hit{node(cand.id).label, cand.dist});
  if (stats != nullptr) {
    stats->hops += c.hops;
    stats->dist_evals += c.evals;
  }
  return out;
}

RouteState EcHnsw::refine(const Vec& q_raw, const RouteState& from, std::size_t ef, SearchStats* stats) const {
  RouteState out;
  if (live_ == 0) return out;
  if (q_raw.size() != space_.manifold.dim) throw std::invalid_argument("query dimension does not match the space");
  const Vec q = normalize(q_raw);
  const double omega_q = space_.omega(q);
  Counters c;
  std::vector<Cand> cur;
  {
    std::vector<std::uint32_t> ids;
    for (const Hit& hit : from.candidates) {
      const auto it = by_label_.find(hit.label);
      if (it != by_label_.end()) ids.push_back(it->second);
    }
    std::vector<double> dists(ids.size());
    dist_batch(q.data(), omega_q, ids.data(), ids.size(), dists.data(), c);
    for (std::size_t j = 0; j < ids.size(); ++j) cur.push_back(Cand{dists[j], ids[j]});
  }
  int start = from.layer;
  const auto ch = static_cast<std::size_t>(cur.empty() ? default_channel() : channel_of(cur.front().id));
  if (cur.empty()) {  // stale or empty route: start over from the entry point
    if (clive_[ch] == 0) return out;
    cur.push_back(Cand{dist_query(q.data(), omega_q, entry_[ch], c), entry_[ch]});
    start = top_[ch] + 1;
  }
  std::sort(cur.begin(), cur.end());
  for (int l = std::min(start - 1, top_[ch]); l >= 1; --l) {
    const Counters before = c;
    const std::uint32_t entry = cur.front().id;
    search_layer(q.data(), omega_q, cur, 1, l, c, kNone, cur);
    record_layer(stats, l, entry, cur, before, c);
  }
  {
    const Counters before = c;
    const std::uint32_t entry = cur.front().id;
    search_layer(q.data(), omega_q, cur, std::max<std::size_t>(ef, 1), 0, c, kNone, cur);
    record_layer(stats, 0, entry, cur, before, c);
  }
  out.layer = 0;
  for (const Cand& cand : cur) {
    if (!dead(cand.id)) out.candidates.push_back(Hit{node(cand.id).label, cand.dist});
  }
  if (stats != nullptr) {
    stats->hops += c.hops;
    stats->dist_evals += c.evals;
  }
  return out;
}

std::vector<Hit> EcHnsw::rerank(const Vec& q_raw, std::vector<Hit> hits, const IDistanceMetric& metric) const {
  const Vec q = normalize(q_raw);
  std::vector<Hit> out;
  out.reserve(hits.size());
  Vec point;
  for (const Hit& hit : hits) {
    const auto it = by_label_.find(hit.label);
    if (it == by_label_.end()) continue;
    point.assign(row(it->second), row(it->second) + dim_);
    out.push_back(Hit{hit.label, metric.distance(q, point)});
  }
  std::sort(out.begin(), out.end(), [](const Hit& a, const Hit& b) {
    return a.dist < b.dist || (a.dist == b.dist && a.label < b.label);
  });
  return out;
}

std::vector<Hit> EcHnsw::search_in(const Vec& q, int ch, std::size_t k, std::size_t width, SearchStats* stats) const {
  (void)k;
  const RouteState coarse = descend_in(q, 1, stats, ch);
  RouteState fine = refine(q, coarse, width, stats);
  return std::move(fine.candidates);
}

std::vector<Hit> EcHnsw::search(const Vec& q, std::size_t k, std::size_t ef, SearchStats* stats,
                                const IDistanceMetric* rerank_metric) const {
  if (live_ == 0 || k == 0) return {};
  const std::size_t width = std::max(ef == 0 ? params_.ef_search : ef, k);
  std::vector<Hit> hits;
  if (!params_.channels) {
    hits = search_in(q, 0, k, width, stats);
  } else {
    // Each channel its own search; the hits of all of them in one order.
    for (int ch = 1; ch < static_cast<int>(kChannels); ++ch) {
      if (clive_[static_cast<std::size_t>(ch)] == 0) continue;
      std::vector<Hit> part = search_in(q, ch, k, width, stats);
      hits.insert(hits.end(), part.begin(), part.end());
    }
    std::sort(hits.begin(), hits.end(), hit_less);
    if (hits.size() > width) hits.resize(width);
  }
  if (rerank_metric != nullptr) hits = rerank(q, std::move(hits), *rerank_metric);
  if (hits.size() > k) hits.resize(k);
  return hits;
}

std::vector<Hit> EcHnsw::search_radius(const Vec& q, double radius, std::size_t ef, SearchStats* stats) const {
  if (live_ == 0) return {};
  std::size_t width = std::max<std::size_t>(ef == 0 ? params_.ef_search : ef, 16);
  std::vector<Hit> hits;
  for (;;) {
    width = std::min(width, live_);
    hits = search(q, width, width, stats);
    if (hits.size() < width || hits.back().dist > radius || width >= live_) break;
    width *= 2;
  }
  hits.erase(std::remove_if(hits.begin(), hits.end(), [radius](const Hit& h) { return h.dist > radius; }),
             hits.end());
  return hits;
}

std::vector<Hit> EcHnsw::search_arc(const Vec& a, const Vec& b, std::size_t steps, std::size_t k_per_step,
                                    SearchStats* stats) const {
  if (live_ == 0 || k_per_step == 0) return {};
  if (a.size() != space_.manifold.dim || b.size() != space_.manifold.dim) {
    throw std::invalid_argument("arc endpoint dimension does not match the space");
  }
  const Vec start = normalize(a);
  const Vec end = normalize(b);
  const std::size_t n = std::max<std::size_t>(steps, 1);
  std::unordered_map<Label, double> nearest;
  for (std::size_t i = 0; i <= n; ++i) {
    const Vec p = space_.manifold.arc_point(start, end, static_cast<double>(i) / static_cast<double>(n));
    for (const Hit& hit : search(p, k_per_step, 0, stats)) {
      const auto it = nearest.find(hit.label);
      if (it == nearest.end() || hit.dist < it->second) nearest[hit.label] = hit.dist;
    }
  }
  std::vector<Hit> out;
  out.reserve(nearest.size());
  for (const auto& [label, dist] : nearest) out.push_back(Hit{label, dist});
  std::sort(out.begin(), out.end(), [](const Hit& x, const Hit& y) {
    return x.dist < y.dist || (x.dist == y.dist && x.label < y.label);
  });
  return out;
}

std::vector<Hit> EcHnsw::brute_force(const Vec& q_raw, std::size_t k, const IDistanceMetric* metric) const {
  if (q_raw.size() != space_.manifold.dim) throw std::invalid_argument("query dimension does not match the space");
  const Vec q = normalize(q_raw);
  const double omega_q = space_.omega(q);
  std::vector<Hit> all;
  all.reserve(live_);
  if (metric != nullptr) {
    Vec point;
    for (std::uint32_t i = 0; i < count_; ++i) {
      if (dead(i)) continue;
      point.assign(row(i), row(i) + dim_);
      all.push_back(Hit{node(i).label, metric->distance(q, point)});
    }
  } else {
    // Every live node in one batch of kernels.
    std::vector<std::uint32_t> ids;
    ids.reserve(live_);
    for (std::uint32_t i = 0; i < count_; ++i) {
      if (!dead(i)) ids.push_back(i);
    }
    std::vector<double> dists(ids.size());
    Counters unused;
    dist_batch(q.data(), omega_q, ids.data(), ids.size(), dists.data(), unused);
    for (std::size_t j = 0; j < ids.size(); ++j) all.push_back(Hit{node(ids[j]).label, dists[j]});
  }
  // The k closest, by distance then label (the labels differ, so these are the first k of the
  // whole order).
  const std::size_t keep = std::min(k, all.size());
  std::partial_sort(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(keep), all.end(), hit_less);
  all.resize(keep);
  return all;
}

std::vector<Hit> EcHnsw::brute_force_radius(const Vec& q, double radius) const {
  std::vector<Hit> all = brute_force(q, live_);
  all.erase(std::remove_if(all.begin(), all.end(), [radius](const Hit& h) { return h.dist > radius; }),
            all.end());
  return all;
}

bool EcHnsw::contains(Label label) const { return by_label_.count(label) != 0; }

int EcHnsw::level_of(Label label) const {
  const auto it = by_label_.find(label);
  return it == by_label_.end() ? -1 : node(it->second).level;
}

const Vec* EcHnsw::vector_of(Label label) const {
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) return nullptr;
  const std::uint32_t id = it->second;
  Slot& slot = *slots_[id >> kSpanBits];
  std::atomic<Vec*>* views = slot.views.load(std::memory_order_acquire);
  if (views == nullptr) {
    auto* made = new std::atomic<Vec*>[kSpan]();
    if (slot.views.compare_exchange_strong(views, made, std::memory_order_acq_rel, std::memory_order_acquire)) {
      views = made;
    } else {
      delete[] made;
    }
  }
  std::atomic<Vec*>& view = views[id & kInSpan];
  Vec* seen = view.load(std::memory_order_acquire);
  if (seen != nullptr) return seen;
  auto made = std::make_unique<Vec>(row(id), row(id) + dim_);
  // Ours, or the one another thread made first (then ours is freed).
  return view.compare_exchange_strong(seen, made.get(), std::memory_order_acq_rel, std::memory_order_acquire) ? made.release()
                                                                                                             : seen;
}

bool EcHnsw::point_of(Label label, Vec& out) const {
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) return false;
  out.assign(row(it->second), row(it->second) + dim_);
  return true;
}

std::vector<Label> EcHnsw::neighbors(Label label, int layer) const {
  std::vector<Label> out;
  const auto it = by_label_.find(label);
  if (it == by_label_.end() || layer < 0 || layer > node(it->second).level) return out;
  std::size_t count = 0;
  const std::uint32_t* list = links(it->second, layer, &count);
  for (std::size_t j = 0; j < count; ++j) {
    if (!dead(list[j])) out.push_back(node(list[j]).label);
  }
  return out;
}

GraphStats EcHnsw::graph_stats() const {
  GraphStats s;
  s.nodes = count_;
  s.live = live_;
  s.tombstones = tombstones_;
  s.max_level = max_level_;
  for (std::uint32_t id = 0; id < count_; ++id) {
    if (dead(id)) continue;
    const std::size_t layers = static_cast<std::size_t>(node(id).level) + 1;
    if (s.nodes_per_layer.size() < layers) {
      s.nodes_per_layer.resize(layers, 0);
      s.edges_per_layer.resize(layers, 0);
    }
    for (std::size_t l = 0; l < layers; ++l) {
      std::size_t count = 0;
      (void)links(id, static_cast<int>(l), &count);
      ++s.nodes_per_layer[l];
      s.edges_per_layer[l] += count;
    }
  }
  return s;
}

bool EcHnsw::check_invariants(std::string* why) const {
  const auto fail = [why](std::string message) {
    if (why != nullptr) *why = std::move(message);
    return false;
  };
  std::size_t live = 0;
  for (std::uint32_t id = 0; id < count_; ++id) {
    const Node& nd = node(id);
    if (static_cast<int>(nd.upper.size()) != nd.level) return fail("layer count != level + 1");
    if (dead(id)) continue;
    ++live;
    const auto it = by_label_.find(nd.label);
    if (it == by_label_.end() || it->second != id) return fail("label map does not point at the node");
    for (int l = 0; l <= nd.level; ++l) {
      std::size_t count = 0;
      const std::uint32_t* list = links(id, l, &count);
      if (count > cap(l)) return fail("degree cap exceeded on layer " + std::to_string(l));
      for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t other = list[i];
        if (other >= count_) return fail("neighbour id out of range");
        if (other == id) return fail("self loop");
        if (channel_of(other) != channel_of(id)) return fail("a link across channels");
        if (node(other).level < l) return fail("neighbour does not exist on the layer");
        if (std::find(list + i + 1, list + count, other) != list + count) return fail("duplicate neighbour");
      }
    }
  }
  if (live != live_) return fail("live counter out of sync");
  if (live_ + tombstones_ != count_) return fail("tombstone counter out of sync");
  std::array<std::size_t, kChannels> counted{};
  for (std::uint32_t id = 0; id < count_; ++id) {
    if (!dead(id)) ++counted[static_cast<std::size_t>(channel_of(id))];
  }
  int top = -1;
  for (std::size_t ch = 0; ch < kChannels; ++ch) {
    if (counted[ch] != clive_[ch]) return fail("channel counter out of sync");
    if (clive_[ch] == 0) continue;
    const std::uint32_t e = entry_[ch];
    if (e == kNone || e >= count_) return fail("missing entry point");
    if (dead(e)) return fail("entry point is a tombstone");
    if (channel_of(e) != static_cast<int>(ch)) return fail("entry point of another channel");
    if (node(e).level != top_[ch]) return fail("entry point level != max level");
    top = std::max(top, top_[ch]);
  }
  if (live_ > 0 && top != max_level_) return fail("entry point level != max level");
  // Edges: between live entries, with tags that exist, each kept at both of its ends.
  std::size_t edges_out = 0;
  std::size_t edges_in = 0;
  for (std::uint32_t id = 0; id < count_; ++id) {
    for (const auto* list : {&out_list(id), &in_list(id)}) {
      for (const EdgeRef& e : *list) {
        if (dead(id) || e.other >= count_ || dead(e.other)) return fail("an edge with no live entry");
        if (e.tag >= tag_names_.size()) return fail("an edge with a tag that does not exist");
      }
    }
    edges_out += out_list(id).size();
    edges_in += in_list(id).size();
  }
  if (edges_out != edge_count_ || edges_in != edge_count_) return fail("edge counter out of sync");
  if (tag_edges_known_) {
    // The edges of each tag are those the entries keep.
    std::vector<std::vector<EdgeEnds>> kept(tag_names_.size());
    for (std::uint32_t id = 0; id < count_; ++id) {
      for (const EdgeRef& e : out_list(id)) kept[e.tag].push_back(EdgeEnds{id, e.other});
    }
    const auto less = [](const EdgeEnds& a, const EdgeEnds& b) { return a.from != b.from ? a.from < b.from : a.to < b.to; };
    for (std::size_t t = 0; t < kept.size(); ++t) {
      std::vector<EdgeEnds> known = t < tag_edges_.size() ? tag_edges_[t] : std::vector<EdgeEnds>{};
      std::sort(known.begin(), known.end(), less);
      std::sort(kept[t].begin(), kept[t].end(), less);
      if (known != kept[t]) return fail("the edges of a tag out of sync");
    }
  }
  if (!params_.channels) return true;
  // Channels: each node a grade, each pair and circle its shape, each link across the channels
  // between live nodes and kept both ways (the second as the first's converse).
  for (std::uint32_t id = 0; id < count_; ++id) {
    if (dead(id)) {
      if (!meet_list(id).empty()) return fail("a removed entry meets another");
      continue;
    }
    const Grade g = grade_at(id);
    if (g == Grade::None || static_cast<int>(g) > 4) return fail("a grade out of range");
    if ((g == Grade::Pair || g == Grade::Circle) != (shapes_.count(id) != 0)) return fail("a pair or a circle without its shape");
    if (g == Grade::Pair && shapes_.at(id).geo.empty()) {
      // A pair that reads its points' rows: both are live points.
      const Shape& sh = shapes_.at(id);
      if (sh.points != 2) return fail("a pair reads the row of a point that went");
      for (const std::uint32_t p : sh) {
        if (dead(p) || grade_at(p) != Grade::Point) return fail("a pair reads the row of an entry that is no point");
      }
    }
    for (const MeetRef& m : meet_list(id)) {
      if (m.id >= count_ || dead(m.id) || m.id == id) return fail("a meet with no live entry");
      const Meet back = converse(m.how);
      const auto& theirs = meet_list(m.id);
      if (std::none_of(theirs.begin(), theirs.end(), [&](const MeetRef& t) { return t.id == id && t.how == back; })) {
        return fail("a meet kept one way");
      }
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// EcHnsw: entries with tags and a scope, the filter inside the beam, the graph,
// batches on threads, and the records of a saved index
// ---------------------------------------------------------------------------
namespace {

constexpr std::size_t kScanChunk = 4096;  // nodes per batch of distance kernels in a scan

}  // namespace

void EcHnsw::clear_dirty() {
  for (const std::uint32_t id : dirty_list_) {
    if (id < count_) span_of(id, true).dirty[id & kInSpan] = 0;
  }
  dirty_list_.clear();
}

void EcHnsw::touch(std::uint32_t id, std::uint8_t what) {
  if (renumbered_ || id >= saved_nodes_) return;  // written whole by the next save anyway
  std::uint8_t& bits = span_of(id, true).dirty[id & kInSpan];
  if (bits == 0) dirty_list_.push_back(id);
  bits = static_cast<std::uint8_t>(bits | what);
}

std::uint32_t EcHnsw::node_of(Label label) const {
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) throw std::invalid_argument("label not present in the index");
  return it->second;
}

double EcHnsw::clamp_radius(double radius) const {
  if (!(radius >= 0.0) || !std::isfinite(radius)) throw std::invalid_argument("a radius must be a finite number of 0 or more");
  return std::min(radius, space_.manifold.diameter());
}

std::uint32_t EcHnsw::tag_id(const std::string& tag) const noexcept {
  const auto it = tag_ids_.find(tag);
  return it == tag_ids_.end() ? kNone : it->second;
}

bool EcHnsw::has_tag(std::uint32_t id, std::uint32_t tag) const noexcept {
  const auto& tags = node(id).tags;
  return std::binary_search(tags.begin(), tags.end(), tag);
}

int EcHnsw::insert(Label label, const Vec& v, double radius, const std::vector<std::string>& tags) {
  const double r = clamp_radius(radius);
  if (params_.channels) {
    return r > 0.0 ? insert_sphere(label, v, r, Rng::mix(label, 0), tags) : insert_point(label, v, Rng::mix(label, 0), tags);
  }
  const int level = insert(label, v);
  const std::uint32_t id = by_label_.at(label);
  node_w(id).radius = r;
  if (r > 0.0) cap_ids_.push_back(id);
  for (const std::string& tag : tags) add_tag(label, tag);
  return level;
}

std::uint32_t EcHnsw::intern_tag(const std::string& tag) {
  std::uint32_t t = tag_id(tag);
  if (t == kNone) {
    t = static_cast<std::uint32_t>(tag_names_.size());
    tag_names_.push_back(tag);
    tag_ids_.emplace(tag, t);
  }
  return t;
}

void EcHnsw::insert_edge(Label from, Label to, const std::string& tag) {
  const auto a = by_label_.find(from);
  const auto b = by_label_.find(to);
  if (a == by_label_.end() || b == by_label_.end()) throw std::invalid_argument("label not present in the index");
  if (a->second == b->second) throw std::invalid_argument("an edge joins two entries, not an entry to itself");
  const EdgeOp op{a->second, b->second, intern_tag(tag), false};
  apply_edge(op);
  journal_edge(op);
  trim_now();
}

std::size_t EcHnsw::insert_edges(const std::vector<Label>& froms, const std::vector<Label>& tos, const std::vector<std::string>& tags,
                                 unsigned threads) {
  if (froms.size() != tos.size() || froms.size() != tags.size()) {
    throw std::invalid_argument("insert_edges needs one entry it goes to and one tag for each entry it comes from");
  }
  const std::size_t n = froms.size();
  std::vector<EdgeOp> ops(n);
  for (std::size_t i = 0; i < n; ++i) {
    const auto a = by_label_.find(froms[i]);
    const auto b = by_label_.find(tos[i]);
    if (a == by_label_.end() || b == by_label_.end()) throw std::invalid_argument("label not present in the index");
    if (a->second == b->second) throw std::invalid_argument("an edge joins two entries, not an entry to itself");
    ops[i].from = a->second;
    ops[i].to = b->second;
  }
  for (std::size_t i = 0; i < n; ++i) ops[i].tag = intern_tag(tags[i]);
  // The lists out of each entry, in the order of the spans of the entries they come from; then
  // the lists into each, by the spans of the entries they go to. Sorted stably, so that each
  // list gets its edges in the order given.
  constexpr std::size_t kAhead = 64;  // spans a step reads ahead and fills
  std::vector<std::uint32_t> order(n);
  for (int side = 0; side < 2; ++side) {
    const auto end_of = [&](std::uint32_t i) { return side == 0 ? ops[i].from : ops[i].to; };
    for (std::uint32_t i = 0; i < n; ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) { return (end_of(a) >> kSpanBits) < (end_of(b) >> kSpanBits); });
    std::size_t i = 0;
    std::vector<std::uint32_t> spans;
    while (i < n) {
      spans.clear();
      std::size_t j = i;
      for (; j < n; ++j) {
        const std::uint32_t s = end_of(order[j]) >> kSpanBits;
        if (spans.empty() || spans.back() != s) {
          if (spans.size() == kAhead) break;
          spans.push_back(s);
        }
      }
      if (params_.memory != 0) {
        std::vector<std::uint32_t> out_of_memory;
        for (const std::uint32_t s : spans) {
          if (slots_[s]->span.load(std::memory_order_acquire) == nullptr) out_of_memory.push_back(s);
        }
        parallel_for(out_of_memory.size(), threads, [&](std::size_t k) { bring_in(*slots_[out_of_memory[k]]); });
      }
      for (std::size_t k = i; k < j; ++k) {
        const EdgeOp& op = ops[order[k]];
        if (side == 0) {
          out_list_w(op.from).push_back(EdgeRef{op.to, op.tag});
        } else {
          in_list_w(op.to).push_back(EdgeRef{op.from, op.tag});
        }
      }
      trim();
      i = j;
    }
  }
  edge_count_ += n;
  for (const EdgeOp& op : ops) {
    note_tag_edge(op.from, op.to, op.tag, false);
    journal_edge(op);
  }
  return n;
}

void EcHnsw::journal_edge(const EdgeOp& op) {
  if (edges_whole_) return;
  edge_journal_.push_back(op);
  if (params_.memory != 0 && edge_journal_.size() * sizeof(EdgeOp) > params_.memory / 8) {
    std::vector<EdgeOp>().swap(edge_journal_);
    edges_whole_ = true;
  }
}

std::size_t EcHnsw::remove_edge(Label from, Label to, const std::string& tag) {
  const auto a = by_label_.find(from);
  const auto b = by_label_.find(to);
  const std::uint32_t t = tag_id(tag);
  if (a == by_label_.end() || b == by_label_.end() || t == kNone) return 0;
  const EdgeOp op{a->second, b->second, t, true};
  const std::size_t removed = apply_edge(op);
  if (removed > 0) journal_edge(op);
  trim_now();
  return removed;
}

std::size_t EcHnsw::apply_edge(const EdgeOp& op) {
  const auto same = [&](std::uint32_t other) { return [&, other](const EdgeRef& e) { return e.other == other && e.tag == op.tag; }; };
  if (!op.removed) {
    out_list_w(op.from).push_back(EdgeRef{op.to, op.tag});
    in_list_w(op.to).push_back(EdgeRef{op.from, op.tag});
    note_tag_edge(op.from, op.to, op.tag, false);
    ++edge_count_;
    return 1;
  }
  if (out_list(op.from).empty() || in_list(op.to).empty()) return 0;
  auto& out = out_list_w(op.from);
  auto& in = in_list_w(op.to);
  const std::size_t before = out.size();
  out.erase(std::remove_if(out.begin(), out.end(), same(op.to)), out.end());
  in.erase(std::remove_if(in.begin(), in.end(), same(op.from)), in.end());
  const std::size_t removed = before - out.size();
  if (removed > 0) note_tag_edge(op.from, op.to, op.tag, true);
  edge_count_ -= removed;
  return removed;
}

void EcHnsw::know_tag_edges() {
  if (tag_edges_known_) return;
  tag_edges_.assign(tag_names_.size(), {});
  for (std::uint32_t id = 0; id < count_; ++id) {
    trim_now();
    for (const EdgeRef& e : out_list(id)) tag_edges_[e.tag].push_back(EdgeEnds{id, e.other});
  }
  tag_edges_known_ = true;
}

void EcHnsw::forget_tag_edges() {
  std::vector<std::vector<EdgeEnds>>().swap(tag_edges_);
  tag_edges_known_ = false;
}

void EcHnsw::note_tag_edge(std::uint32_t from, std::uint32_t to, std::uint32_t tag, bool removed) {
  if (!tag_edges_known_) return;
  if (tag_edges_.size() < tag_names_.size()) tag_edges_.resize(tag_names_.size());
  if (removed) {
    std::erase(tag_edges_[tag], EdgeEnds{from, to});
  } else {
    tag_edges_[tag].push_back(EdgeEnds{from, to});
  }
}

void EcHnsw::drop_edges(std::uint32_t id) {
  if (out_list(id).empty() && in_list(id).empty()) return;
  // Each edge once: those out of it, then those into it (an edge to itself is never made).
  std::vector<EdgeOp> gone;
  for (const EdgeRef& e : out_list(id)) gone.push_back(EdgeOp{id, e.other, e.tag, true});
  for (const EdgeRef& e : in_list(id)) gone.push_back(EdgeOp{e.other, id, e.tag, true});
  for (const EdgeOp& op : gone) {
    if (apply_edge(op) > 0) journal_edge(op);
  }
}

std::vector<std::pair<Label, std::uint32_t>> EcHnsw::edges_out(Label label) const {
  std::vector<std::pair<Label, std::uint32_t>> out;
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) return out;
  for (const EdgeRef& e : out_list(it->second)) out.emplace_back(node(e.other).label, e.tag);
  return out;
}

std::vector<std::pair<Label, std::uint32_t>> EcHnsw::edges_in(Label label) const {
  std::vector<std::pair<Label, std::uint32_t>> out;
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) return out;
  for (const EdgeRef& e : in_list(it->second)) out.emplace_back(node(e.other).label, e.tag);
  return out;
}

std::vector<EcHnsw::Edge> EcHnsw::edges_within(const Label* from, const std::vector<std::string>* tags, const Label* to) {
  // The entries an end may be: the one given and what lies in it.
  const auto within = [&](const Label* end, std::vector<std::uint32_t>& ids, std::vector<std::uint8_t>& in) {
    if (end == nullptr) return;
    const std::uint32_t id = node_of(*end);
    ids.push_back(id);
    if (params_.channels) {
      for (const Hit& h : under(*end)) ids.push_back(by_label_.at(h.label));
    }
    std::sort(ids.begin(), ids.end());
    in.assign(count_, 0);
    for (const std::uint32_t i : ids) in[i] = 1;
  };
  std::vector<std::uint32_t> froms, tos;
  std::vector<std::uint8_t> in_from, in_to, in_tags;
  within(from, froms, in_from);
  within(to, tos, in_to);
  std::vector<std::uint32_t> its;  // the tags' ids, each once
  std::size_t tagged = 0;          // the edges that carry them
  if (tags != nullptr) {
    in_tags.assign(tag_names_.size(), 0);
    know_tag_edges();
    for (const std::string& tag : *tags) {
      const std::uint32_t t = tag_id(tag);
      if (t == kNone || in_tags[t] != 0) continue;
      in_tags[t] = 1;
      its.push_back(t);
      if (t < tag_edges_.size()) tagged += tag_edges_[t].size();
    }
    if (tagged == 0) return {};
  }
  struct Ids {
    std::uint32_t from, to, tag;
  };
  std::vector<Ids> found;
  const auto offer = [&](std::uint32_t a, std::uint32_t b, std::uint32_t tag) {
    if (tags == nullptr || in_tags[tag] != 0) found.push_back(Ids{a, b, tag});
  };
  // Along the tags' edges when they are fewer than the entries of either end; else along the lists of the end with fewer
  // entries; with neither given, along every list.
  const std::size_t any = std::numeric_limits<std::size_t>::max();
  if (tags != nullptr && tagged <= std::min(from == nullptr ? any : froms.size(), to == nullptr ? any : tos.size())) {
    for (const std::uint32_t t : its) {
      if (t >= tag_edges_.size()) continue;
      for (const EdgeEnds& e : tag_edges_[t]) {
        if ((from == nullptr || in_from[e.from] != 0) && (to == nullptr || in_to[e.to] != 0)) found.push_back(Ids{e.from, e.to, t});
      }
    }
  } else if (from == nullptr && to == nullptr) {
    for (std::uint32_t id = 0; id < count_; ++id) {
      trim_now();
      for (const EdgeRef& e : out_list(id)) offer(id, e.other, e.tag);
    }
  } else if (to == nullptr || (from != nullptr && froms.size() <= tos.size())) {
    for (const std::uint32_t id : froms) {
      trim_now();
      for (const EdgeRef& e : out_list(id)) {
        if (to == nullptr || in_to[e.other] != 0) offer(id, e.other, e.tag);
      }
    }
  } else {
    for (const std::uint32_t id : tos) {
      trim_now();
      for (const EdgeRef& e : in_list(id)) {
        if (from == nullptr || in_from[e.other] != 0) offer(e.other, id, e.tag);
      }
    }
  }
  std::sort(found.begin(), found.end(), [](const Ids& a, const Ids& b) {
    return a.from != b.from ? a.from < b.from : a.to != b.to ? a.to < b.to : a.tag < b.tag;
  });
  std::vector<Edge> out;
  out.reserve(found.size());
  for (const Ids& e : found) {
    trim_now();
    const Label a = node(e.from).label;
    out.push_back(Edge{a, e.tag, node(e.to).label});
  }
  return out;
}

bool EcHnsw::add_tag(Label label, const std::string& tag) {
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) return false;
  const std::uint32_t t = intern_tag(tag);
  auto& tags = node_w(it->second).tags;
  const auto at = std::lower_bound(tags.begin(), tags.end(), t);
  if (at != tags.end() && *at == t) return false;
  tags.insert(at, t);
  if (tag_members_.size() <= t) tag_members_.resize(t + 1);
  tag_members_[t].push_back(it->second);
  touch(it->second, kDirtyMeta);
  return true;
}

void EcHnsw::rebuild_tag_members() {
  tag_members_.assign(tag_names_.size(), {});
  for (std::uint32_t i = 0; i < count_; ++i) {
    trim_now();
    for (const std::uint32_t t : node(i).tags) tag_members_[t].push_back(i);
  }
}

std::size_t EcHnsw::tag_count(const std::string& tag) const {
  const std::uint32_t t = tag_id(tag);
  return t == kNone || t >= tag_members_.size() ? 0 : tag_members_[t].size();
}

bool EcHnsw::remove_tag(Label label, const std::string& tag) {
  const auto it = by_label_.find(label);
  const std::uint32_t t = tag_id(tag);
  if (it == by_label_.end() || t == kNone) return false;
  auto& tags = node_w(it->second).tags;
  const auto at = std::lower_bound(tags.begin(), tags.end(), t);
  if (at == tags.end() || *at != t) return false;
  tags.erase(at);
  std::vector<std::uint32_t>& members = tag_members_[t];
  members.erase(std::find(members.begin(), members.end(), it->second));
  touch(it->second, kDirtyMeta);
  return true;
}

std::vector<std::string> EcHnsw::tags_of(Label label) const {
  std::vector<std::string> out;
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) return out;
  for (const std::uint32_t t : node(it->second).tags) out.push_back(tag_names_[t]);
  return out;
}

void EcHnsw::search_layer_tagged(const double* q, double omega_q, const std::vector<Cand>& entries, std::size_t ef, Counters& c,
                                 std::uint32_t tag, std::vector<Cand>& out) const {
  Scratch& s = scratch();
  s.begin(count_);
  std::vector<Cand>& open = s.open;  // closest first: every node routes
  std::vector<Cand>& best = s.best;  // farthest match on top: only matches
  open.clear();
  best.clear();
  const std::greater<Cand> closer;
  const auto offer = [&](const Cand& cand) {
    open.push_back(cand);
    std::push_heap(open.begin(), open.end(), closer);
    if (!dead(cand.id) && has_tag(cand.id, tag)) {
      best.push_back(cand);
      std::push_heap(best.begin(), best.end());
      if (best.size() > ef) {
        std::pop_heap(best.begin(), best.end());
        best.pop_back();
      }
    }
  };
  for (const Cand& e : entries) {
    if (s.visit(e.id)) offer(e);
  }
  const std::size_t point_bytes = dim_ * sizeof(double);
  while (!open.empty()) {
    const Cand cur = open.front();
    if (best.size() >= ef && cur.dist > best.front().dist) break;
    std::pop_heap(open.begin(), open.end(), closer);
    open.pop_back();
    ++c.hops;
    std::size_t count = 0;
    const std::uint32_t* list = links(cur.id, 0, &count);
    s.ids.clear();
    for (std::size_t j = 0; j < count; ++j) {
      if (s.visit(list[j])) {
        s.ids.push_back(list[j]);
        math::prefetch(row(list[j]), point_bytes);
      }
    }
    if (s.ids.empty()) continue;
    s.dists.resize(s.ids.size());
    // With the results full, only what comes under the farthest of them is offered.
    const double limit = best.size() >= ef ? best.front().dist : std::numeric_limits<double>::infinity();
    dist_batch(q, omega_q, s.ids.data(), s.ids.size(), s.dists.data(), c, limit);
    for (std::size_t j = 0; j < s.ids.size(); ++j) {
      const double d = s.dists[j];
      if (best.size() < ef || d < best.front().dist) offer(Cand{d, s.ids[j]});
    }
  }
  std::sort_heap(best.begin(), best.end());
  out.assign(best.begin(), best.end());
}

std::vector<Hit> EcHnsw::search_tagged(const Vec& q_raw, std::size_t k, const std::string& tag, std::size_t ef,
                                       SearchStats* stats, TagPlan plan) const {
  const std::uint32_t t = tag_id(tag);
  if (live_ == 0 || k == 0 || t == kNone) return {};
  if (q_raw.size() != space_.manifold.dim) throw std::invalid_argument("query dimension does not match the space");
  const std::size_t width = std::max(ef == 0 ? params_.ef_search : ef, k);
  if (plan == TagPlan::Auto) {
    const double m = static_cast<double>(tag_members_[t].size());
    plan = m * m <= static_cast<double>(width) * static_cast<double>(params_.M_max0) * static_cast<double>(live_) ? TagPlan::Scan
                                                                                                           : TagPlan::Beam;
  }
  if (plan == TagPlan::Scan) {
    if (stats != nullptr) stats->dist_evals += tag_members_[t].size();
    return brute_force_tagged(q_raw, k, tag);
  }
  const Vec q = normalize(q_raw);
  const double omega_q = space_.omega(q);
  Counters c;
  std::vector<Hit> hits;
  // The beam of each channel (one without channels), the hits of all of them in one order.
  for (std::size_t ch = params_.channels ? 1 : 0; ch < (params_.channels ? kChannels : 1); ++ch) {
    if (clive_[ch] == 0) continue;
    std::vector<Cand> cur{Cand{dist_query(q.data(), omega_q, entry_[ch], c), entry_[ch]}};
    for (int l = top_[ch]; l >= 1; --l) {
      const Counters before = c;
      const std::uint32_t entry = cur.front().id;
      search_layer(q.data(), omega_q, cur, 1, l, c, kNone, cur);
      record_layer(stats, l, entry, cur, before, c);
    }
    const Counters before = c;
    const std::uint32_t entry = cur.front().id;
    search_layer_tagged(q.data(), omega_q, cur, width, c, t, cur);
    record_layer(stats, 0, entry, cur, before, c);
    for (std::size_t i = 0; i < cur.size() && i < k; ++i) hits.push_back(Hit{node(cur[i].id).label, cur[i].dist});
  }
  if (stats != nullptr) {
    stats->hops += c.hops;
    stats->dist_evals += c.evals;
  }
  std::sort(hits.begin(), hits.end(), hit_less);
  if (hits.size() > k) hits.resize(k);
  return hits;
}

std::vector<Hit> EcHnsw::brute_force_tagged(const Vec& q_raw, std::size_t k, const std::string& tag) const {
  const std::uint32_t t = tag_id(tag);
  if (live_ == 0 || k == 0 || t == kNone) return {};
  if (q_raw.size() != space_.manifold.dim) throw std::invalid_argument("query dimension does not match the space");
  const Vec q = normalize(q_raw);
  const double omega_q = space_.omega(q);
  std::vector<std::uint32_t> ids;
  ids.reserve(tag_members_[t].size());
  for (const std::uint32_t i : tag_members_[t]) {
    if (!dead(i)) ids.push_back(i);
  }
  std::vector<double> dists(ids.size());
  Counters unused;
  for (std::size_t from = 0; from < ids.size(); from += kScanChunk) {
    const std::size_t n = std::min(kScanChunk, ids.size() - from);
    dist_batch(q.data(), omega_q, ids.data() + from, n, dists.data() + from, unused);
  }
  std::vector<Hit> all;
  all.reserve(ids.size());
  for (std::size_t j = 0; j < ids.size(); ++j) all.push_back(Hit{node(ids[j]).label, dists[j]});
  const std::size_t keep = std::min(k, all.size());
  std::partial_sort(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(keep), all.end(), hit_less);
  all.resize(keep);
  return all;
}

// --- caps --------------------------------------------------------------------------------
bool EcHnsw::set_radius(Label label, double radius) {
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) return false;
  const double r = clamp_radius(radius);
  if (params_.channels) {
    // A sphere stays a sphere (its grade is what it is); what it holds is found again.
    if (grade_at(it->second) != Grade::Sphere || r <= 0.0) {
      throw std::invalid_argument("with channels, only a sphere has a radius, and it stays greater than 0");
    }
    if (node(it->second).radius == r) return true;
    unmeet(it->second);
    node_w(it->second).radius = r;
    touch(it->second, kDirtyMeta);
    meet_new(it->second);
    return true;
  }
  Node& nd = node_w(it->second);
  if (nd.radius == 0.0 && r > 0.0 && std::find(cap_ids_.begin(), cap_ids_.end(), it->second) == cap_ids_.end()) {
    cap_ids_.push_back(it->second);
  }
  if (nd.radius != r) {
    nd.radius = r;
    touch(it->second, kDirtyMeta);
  }
  return true;
}

double EcHnsw::radius_of(Label label) const {
  const auto it = by_label_.find(label);
  return it == by_label_.end() ? -1.0 : node(it->second).radius;
}

CapRelation EcHnsw::relation_of(std::uint32_t a, std::uint32_t b, double d) const noexcept {
  const double ra = node(a).radius;
  const double rb = node(b).radius;
  const double diameter = space_.manifold.diameter();
  CapRelation out;
  out.d = d;
  out.gap = std::max(0.0, d - ra - rb);
  out.depth = ra - d - rb;
  out.lens = std::max(0.0, std::min(ra + rb - d, 2.0 * std::min(ra, rb)));
  // A ball holds another exactly when d + r_inner <= r_outer (d_E is a metric, and the
  // geodesic through both centres reaches the far side of the inner ball), or when the
  // outer ball is the whole space.
  const bool a_holds = ra >= diameter || d + rb <= ra;
  const bool b_holds = rb >= diameter || d + ra <= rb;
  if (a_holds && b_holds) {
    out.relation = "equal";
  } else if (a_holds) {
    out.relation = "contains";
  } else if (b_holds) {
    out.relation = "inside";
  } else if (d < ra + rb) {
    out.relation = "overlaps";
  } else if (d == ra + rb) {
    out.relation = "touches";
  } else {
    out.relation = "disjoint";
  }
  return out;
}

void EcHnsw::geodesic_batch(const double* from, const std::vector<std::uint32_t>& ids, std::vector<double>& out) const {
  out.resize(ids.size());
  std::vector<const double*> rows(std::min(kScanChunk, ids.size()));
  const Manifold& m = space_.manifold;
  for (std::size_t at = 0; at < ids.size(); at += kScanChunk) {
    const std::size_t n = std::min(kScanChunk, ids.size() - at);
    for (std::size_t j = 0; j < n; ++j) rows[j] = row(ids[at + j]);
    measure(m, from, dim_, rows.data(), n, 1.0 / std::sqrt(m.kappa), nullptr, 0.0, out.data() + at);  // Manifold::geodesics
  }
}

std::vector<std::uint32_t> EcHnsw::live_caps() const {
  std::vector<std::uint32_t> out;
  out.reserve(cap_ids_.size());
  for (const std::uint32_t id : cap_ids_) {
    if (!dead(id) && node(id).radius > 0.0) out.push_back(id);
  }
  std::sort(out.begin(), out.end());
  return out;
}

CapRelation EcHnsw::relate(Label a, Label b) const {
  const std::uint32_t ia = node_of(a);
  const std::uint32_t ib = node_of(b);
  std::vector<double> d;
  geodesic_batch(row(ia), {ib}, d);
  return relation_of(ia, ib, d[0]);
}

std::vector<Hit> EcHnsw::caps_containing(const Vec& q_raw) const {
  if (q_raw.size() != space_.manifold.dim) throw std::invalid_argument("query dimension does not match the space");
  const Vec q = normalize(q_raw);
  const std::vector<std::uint32_t> caps = live_caps();
  std::vector<double> d;
  geodesic_batch(q.data(), caps, d);
  const double diameter = space_.manifold.diameter();
  std::vector<Hit> out;
  for (std::size_t j = 0; j < caps.size(); ++j) {
    const double r = node(caps[j]).radius;
    if (r >= diameter || d[j] <= r) out.push_back(Hit{node(caps[j]).label, r});
  }
  std::sort(out.begin(), out.end(), hit_less);
  return out;
}

std::vector<Hit> EcHnsw::caps_over(Label label) const {
  const std::uint32_t x = node_of(label);
  const std::vector<std::uint32_t> caps = live_caps();
  std::vector<double> d;
  geodesic_batch(row(x), caps, d);
  std::vector<Hit> out;
  for (std::size_t j = 0; j < caps.size(); ++j) {
    if (caps[j] == x) continue;
    const char* rel = relation_of(caps[j], x, d[j]).relation;
    if (rel[0] == 'c' || rel[0] == 'e') out.push_back(Hit{node(caps[j]).label, node(caps[j]).radius});
  }
  std::sort(out.begin(), out.end(), hit_less);
  return out;
}

std::vector<Hit> EcHnsw::caps_under(Label label) const {
  const std::uint32_t c = node_of(label);
  std::vector<Hit> out;
  if (node(c).radius <= 0.0) return out;
  std::vector<std::uint32_t> ids;
  std::vector<double> d;
  for (std::uint32_t from = 0; from < count_; from += static_cast<std::uint32_t>(kScanChunk)) {
    ids.clear();
    const std::uint32_t to = static_cast<std::uint32_t>(std::min<std::size_t>(count_, from + kScanChunk));
    for (std::uint32_t i = from; i < to; ++i) {
      if (!dead(i) && i != c) ids.push_back(i);
    }
    geodesic_batch(row(c), ids, d);
    for (std::size_t j = 0; j < ids.size(); ++j) {
      const char* rel = relation_of(c, ids[j], d[j]).relation;
      if (rel[0] == 'c' || rel[0] == 'e') out.push_back(Hit{node(ids[j]).label, d[j]});
    }
  }
  std::sort(out.begin(), out.end(), hit_less);
  return out;
}

std::vector<Hit> EcHnsw::caps_overlapping(Label label) const {
  const std::uint32_t x = node_of(label);
  const std::vector<std::uint32_t> caps = live_caps();
  std::vector<double> d;
  geodesic_batch(row(x), caps, d);
  std::vector<Hit> out;
  for (std::size_t j = 0; j < caps.size(); ++j) {
    if (caps[j] == x) continue;
    if (relation_of(caps[j], x, d[j]).relation[0] == 'o') {
      out.push_back(Hit{node(caps[j]).label, d[j] - node(caps[j]).radius - node(x).radius});
    }
  }
  std::sort(out.begin(), out.end(), hit_less);
  return out;
}

std::vector<Hit> EcHnsw::caps_disjoint(Label label, std::size_t k) const {
  const std::uint32_t x = node_of(label);
  const std::vector<std::uint32_t> caps = live_caps();
  std::vector<double> d;
  geodesic_batch(row(x), caps, d);
  std::vector<Hit> out;
  for (std::size_t j = 0; j < caps.size(); ++j) {
    if (caps[j] == x) continue;
    if (relation_of(caps[j], x, d[j]).relation[0] == 'd') {
      out.push_back(Hit{node(caps[j]).label, d[j] - node(caps[j]).radius - node(x).radius});
    }
  }
  const std::size_t keep = std::min(k, out.size());
  std::partial_sort(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(keep), out.end(), hit_less);
  out.resize(keep);
  return out;
}

// --- the graph ---------------------------------------------------------------------------
std::vector<Hit> EcHnsw::expand(Label start, std::size_t hops, std::size_t limit) const {
  const std::uint32_t from = node_of(start);
  std::vector<Hit> out;
  if (limit == 0) return out;
  Scratch& s = scratch();
  s.begin(count_);
  s.visit(from);
  std::vector<std::uint32_t> frontier{from};
  std::vector<std::uint32_t> next;
  std::vector<double> dists;
  Counters unused;
  for (std::size_t hop = 1; hop <= hops && !frontier.empty() && out.size() < limit; ++hop) {
    next.clear();
    for (const std::uint32_t f : frontier) {
      std::size_t count = 0;
      const std::uint32_t* list = links(f, 0, &count);
      for (std::size_t j = 0; j < count; ++j) {
        if (!dead(list[j]) && s.visit(list[j])) next.push_back(list[j]);
      }
    }
    dists.resize(next.size());
    for (std::size_t at = 0; at < next.size(); at += kScanChunk) {
      const std::size_t n = std::min(kScanChunk, next.size() - at);
      dist_batch(row(from), omega_of(from), next.data() + at, n, dists.data() + at, unused);
    }
    std::vector<Hit> ring;
    ring.reserve(next.size());
    for (std::size_t j = 0; j < next.size(); ++j) ring.push_back(Hit{node(next[j]).label, dists[j]});
    std::sort(ring.begin(), ring.end(), hit_less);
    for (const Hit& h : ring) {
      if (out.size() == limit) break;
      out.push_back(h);
    }
    frontier.swap(next);
  }
  return out;
}

std::vector<Label> EcHnsw::graph_path(Label from_label, Label to_label, std::size_t max_hops) const {
  const std::uint32_t from = node_of(from_label);
  const std::uint32_t to = node_of(to_label);
  if (from == to) return {from_label};
  Scratch& s = scratch();
  s.begin(count_);
  s.visit(from);
  std::unordered_map<std::uint32_t, std::uint32_t> parent;
  std::vector<std::uint32_t> frontier{from};
  std::vector<std::uint32_t> next;
  bool found = false;
  for (std::size_t hop = 1; hop <= max_hops && !frontier.empty() && !found; ++hop) {
    next.clear();
    for (const std::uint32_t f : frontier) {
      std::size_t count = 0;
      const std::uint32_t* list = links(f, 0, &count);
      for (std::size_t j = 0; j < count; ++j) {
        const std::uint32_t n = list[j];
        if (dead(n) || !s.visit(n)) continue;
        parent.emplace(n, f);
        if (n == to) {
          found = true;
          break;
        }
        next.push_back(n);
      }
      if (found) break;
    }
    frontier.swap(next);
  }
  std::vector<Label> path;
  if (!found) return path;
  for (std::uint32_t at = to;; at = parent.at(at)) {
    path.push_back(node(at).label);
    if (at == from) break;
  }
  std::reverse(path.begin(), path.end());
  return path;
}

// --- batches on threads -----------------------------------------------------------------
void EcHnsw::parallel_for(std::size_t n, unsigned threads, const std::function<void(std::size_t)>& body) const {
  if (n == 0) return;
  if (threads == 0) {
    const unsigned cores = std::thread::hardware_concurrency();
    threads = cores == 0 ? 1u : std::min(cores, 16u);
  }
  constexpr std::size_t kRun = 4;  // items a thread claims at a time
  if (loops_ != nullptr) {
    // The program's own threads, which spin for work anyway: a batch starts none that would share the processors with
    // them, and each thread keeps the marks of its searches (Scratch, WalkMarks) from one batch to the next.
    const bool shared_out = threads > 1 && n > kRun && loops_->run(n, kRun, [&](unsigned, std::size_t begin, std::size_t end) {
      for (std::size_t i = begin; i < end; ++i) body(i);
    });
    if (!shared_out) {
      for (std::size_t i = 0; i < n; ++i) body(i);
    }
    return;
  }
  const std::size_t runs = (n + kRun - 1) / kRun;
  const std::size_t helpers = std::min<std::size_t>(threads - 1, runs > 0 ? runs - 1 : 0);
  std::atomic<std::size_t> next{0};
  std::atomic<bool> stop{false};
  std::vector<std::exception_ptr> thrown(helpers + 1);
  const auto work = [&](std::size_t slot) {
    try {
      while (!stop.load(std::memory_order_relaxed)) {
        const std::size_t first = next.fetch_add(kRun, std::memory_order_relaxed);
        if (first >= n) return;
        const std::size_t last = std::min(n, first + kRun);
        for (std::size_t i = first; i < last; ++i) body(i);
      }
    } catch (...) {
      thrown[slot] = std::current_exception();
      stop.store(true, std::memory_order_relaxed);
    }
  };
  std::atomic<std::size_t> out{0};  // helpers that have finished
  std::size_t started = 0;
  for (; started < helpers; ++started) {
    try {
      std::thread([&work, &out, slot = started + 1] {
        work(slot);
        out.fetch_add(1, std::memory_order_release);
      }).detach();
    } catch (const std::exception&) {  // GCOVR_EXCL_LINE: reached only when the system refuses a thread
      break;  // GCOVR_EXCL_LINE: no more threads: the ones there are, and this one, do the rest
    }
  }
  work(0);
  Backoff backoff;
  while (out.load(std::memory_order_acquire) != started) backoff.pause();
  for (const std::exception_ptr& e : thrown) {
    if (e) std::rethrow_exception(e);
  }
}

std::vector<std::vector<Hit>> EcHnsw::search_batch(const std::vector<Vec>& queries, std::size_t k, std::size_t ef,
                                                   unsigned threads) const {
  for (const Vec& q : queries) {
    if (q.size() != space_.manifold.dim) throw std::invalid_argument("query dimension does not match the space");
  }
  std::vector<std::vector<Hit>> out(queries.size());
  if (!metric_->concurrent()) threads = 1;
  parallel_for(queries.size(), threads, [&](std::size_t i) { out[i] = search(queries[i], k, ef); });
  return out;
}

namespace {
/// The `most` first of the candidates, in order (all of them when there are no more).
template <typename C>
void keep_nearest(std::vector<C>& candidates, std::size_t most) {
  if (candidates.size() > most) {
    const auto end = candidates.begin() + static_cast<std::ptrdiff_t>(most);
    std::nth_element(candidates.begin(), end, candidates.end());
    candidates.resize(most);
  }
  std::sort(candidates.begin(), candidates.end());
}
}  // namespace

void EcHnsw::find_for(std::uint32_t id, Found& out) const {
  const int level = node(id).level;
  const auto ch = static_cast<std::size_t>(channel_of(id));
  const int top = std::min(level, top_[ch]);
  out.layers.assign(static_cast<std::size_t>(std::max(top, -1) + 1), {});
  if (entry_[ch] == kNone || top < 0) return;
  const double* q = row(id);
  const double omega_q = omega_of(id);
  Counters c;
  std::vector<Cand> entry{Cand{dist_query(q, omega_q, entry_[ch], c), entry_[ch]}};
  for (int l = top_[ch]; l > level; --l) search_layer(q, omega_q, entry, 1, l, c, id, entry);
  for (int l = top; l >= 0; --l) {
    std::vector<Cand>& found = out.layers[static_cast<std::size_t>(l)];
    search_layer(q, omega_q, entry, params_.ef_construction, l, c, id, found);
    if (!found.empty()) entry = found;
  }
}

std::size_t EcHnsw::insert_batch(const std::vector<Label>& labels, const std::vector<Vec>& vs, unsigned threads) {
  return insert_batch(labels, vs, std::vector<std::uint64_t>{}, threads);
}

std::size_t EcHnsw::insert_batch(const std::vector<Label>& labels, const std::vector<Vec>& vs, const std::vector<std::uint64_t>& keys,
                                 unsigned threads) {
  return insert_batch(labels, vs, keys, nullptr, threads);
}

std::size_t EcHnsw::insert_batch(const std::vector<Label>& labels, const std::vector<Vec>& vs, const std::vector<std::uint64_t>& keys,
                                 const std::vector<std::vector<std::uint32_t>>* held_by, unsigned threads) {
  if (labels.size() != vs.size()) throw std::invalid_argument("a batch needs one vector for each label");
  if (!keys.empty() && keys.size() != labels.size()) throw std::invalid_argument("a batch needs one key for each label");
  if (!keys.empty()) need_channels("a batch with keys");
  {
    std::unordered_set<Label> seen;
    seen.reserve(labels.size());
    for (std::size_t i = 0; i < labels.size(); ++i) {
      if (vs[i].size() != space_.manifold.dim) throw std::invalid_argument("vector dimension does not match the space");
      if (by_label_.count(labels[i]) != 0 || !seen.insert(labels[i]).second) {
        throw std::invalid_argument("label already present in the index");
      }
    }
  }
  if (count_ + labels.size() >= kNone - 1) throw std::length_error("index is full");
  if (!metric_->concurrent()) threads = 1;
  // Room for the slots of the whole batch at once.
  slots_.reserve((count_ + labels.size() + kSpan - 1) >> kSpanBits);
  constexpr std::size_t kPart = 256;
  std::vector<Found> found;
  std::vector<std::uint32_t> part;
  std::vector<int> tops;                                         // the top layer each entry links
  struct Choice {
    bool made = false;  // the entry's list on the layer is written (with what was chosen, maybe nothing)
    std::vector<std::uint32_t> ids;
  };
  std::vector<std::vector<Choice>> chosen;  // each entry's choice on each layer
  struct LinkBack {
    std::uint32_t node;
    int layer;
    std::uint32_t entry;  // the entry that links to node, by its place in the part
  };
  std::vector<LinkBack> back;
  std::vector<std::size_t> tasks;  // where each list's links back start in `back`
  std::vector<std::uint8_t> wrote;
  for (std::size_t first = 0; first < labels.size(); first += kPart) {
    const std::size_t count = std::min(kPart, labels.size() - first);
    // 1. The entries of the part, their levels drawn in order; nothing links to them yet.
    part.clear();
    for (std::size_t i = first; i < first + count; ++i) {
      const Vec unit = normalize(vs[i]);
      if (params_.channels) {
        part.push_back(add_graded(labels[i], unit, Grade::Point, keys.empty() ? Rng::mix(labels[i], 0) : keys[i]));
        continue;
      }
      const double omega = space_.omega(unit);
      const int level = sample_level(rng_, params_.M, omega / space_.field.omega0(), params_.alpha, params_.max_level);
      const std::uint32_t id = add_node(labels[i], unit, omega, level);
      by_label_[labels[i]] = id;
      part.push_back(id);
    }
    const auto ch = static_cast<std::size_t>(channel_of(part[0]));
    std::size_t start = 0;
    if (clive_[ch] == 0) {  // an empty channel: the first entry is the entry point
      entry_[ch] = part[0];
      top_[ch] = node(part[0]).level;
      max_level_ = std::max(max_level_, top_[ch]);
      start = 1;
    }
    live_ += count;
    clive_[ch] += count;
    // 2. Each entry's search over the graph as it was, on the threads.
    found.assign(count, Found{});
    parallel_for(count - start, threads, [&](std::size_t i) { find_for(part[start + i], found[start + i]); });
    // 3. Each entry's choice of links on each layer, on the threads: the best of what it found
    //    and of the part before it. A choice reads the points, Omega, the levels and the
    //    tombstones, which linking does not change, so no entry waits for the ones before it.
    //    The layers of entry i: up to its level and to the top as it is when i's turn comes.
    tops.assign(count, -1);
    for (std::size_t i = start; i < count; ++i) {
      const int level = node(part[i]).level;
      tops[i] = std::min(level, top_[ch]);
      if (level > top_[ch]) {
        entry_[ch] = part[i];
        top_[ch] = level;
        max_level_ = std::max(max_level_, level);
      }
    }
    // The entries of the part on each layer, in their order: their nodes, and their places in the part.
    struct OnLayer {
      std::vector<std::uint32_t> ids;
      std::vector<std::size_t> at;
    };
    std::vector<OnLayer> on(static_cast<std::size_t>(*std::max_element(tops.begin(), tops.end()) + 1));
    for (std::size_t i = 0; i < count; ++i) {
      const std::size_t layers = std::min(on.size(), static_cast<std::size_t>(node(part[i]).level) + 1);
      for (std::size_t l = 0; l < layers; ++l) {
        on[l].ids.push_back(part[i]);
        on[l].at.push_back(i);
      }
    }
    chosen.resize(count);
    parallel_for(count - start, threads, [&](std::size_t k) {
      const std::size_t i = start + k;
      const std::uint32_t id = part[i];
      const double* q = row(id);
      const double omega_q = omega_of(id);
      std::vector<Choice>& mine = chosen[i];
      mine.assign(static_cast<std::size_t>(tops[i] + 1), Choice{});
      std::vector<double> dists;
      std::vector<Cand> candidates;
      const std::size_t most = params_.ef_construction;
      for (int l = tops[i]; l >= 0; --l) {
        candidates.clear();
        if (static_cast<std::size_t>(l) < found[i].layers.size()) candidates = found[i].layers[static_cast<std::size_t>(l)];
        const std::size_t searched = candidates.size();
        const OnLayer& peers = on[static_cast<std::size_t>(l)];
        const auto before = static_cast<std::size_t>(std::lower_bound(peers.at.begin(), peers.at.end(), i) - peers.at.begin());
        if (before != 0) {
          // With as many found as are kept, one further off than the farthest of them is not among the best.
          // The entry point of a channel that was empty is found and one of the part: then all are compared.
          const double limit =
              start == 0 && searched >= most ? candidates.back().dist : std::numeric_limits<double>::infinity();
          dists.resize(before);
          Counters unused;
          dist_batch(q, omega_q, peers.ids.data(), before, dists.data(), unused, limit);
          for (std::size_t j = 0; j < before; ++j) {
            if (!(dists[j] <= limit)) continue;
            if (start != 0 && peers.at[j] == 0) {  // the entry point: once, at its smaller distance
              const auto known = std::find_if(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(searched),
                                              [&](const Cand& c) { return c.id == peers.ids[j]; });
              if (known != candidates.begin() + static_cast<std::ptrdiff_t>(searched)) {
                known->dist = std::min(known->dist, dists[j]);
                continue;
              }
            }
            candidates.push_back(Cand{dists[j], peers.ids[j]});
          }
        }
        keep_nearest(candidates, most);
        if (candidates.empty()) continue;
        mine[static_cast<std::size_t>(l)] = Choice{true, select(id, q, omega_q, candidates, l)};
      }
    });
    // 4. Each entry's own lists, then the links back. Entry i links only to nodes from before
    //    the part and to entries before it, so a node's list is written first as its own entry's
    //    (if it is one) and then by the links back from later entries, one after the other in
    //    the order of the entries; and a link back writes only the list it goes to. The links
    //    back to one list, in that order, are one task, the lists' tasks run on the threads, and
    //    each list comes out as when the entries were linked one after the other.
    back.clear();
    for (std::size_t i = start; i < count; ++i) {
      for (int l = tops[i]; l >= 0; --l) {
        const Choice& choice = chosen[i][static_cast<std::size_t>(l)];
        if (!choice.made) continue;
        const std::vector<std::uint32_t>& sel = choice.ids;
        set_links(part[i], l, sel.data(), sel.size());
        touch(part[i], kDirtyLinks);
        for (const std::uint32_t other : sel) back.push_back(LinkBack{other, l, static_cast<std::uint32_t>(i)});
      }
    }
    std::stable_sort(back.begin(), back.end(), [](const LinkBack& a, const LinkBack& b) {
      return a.node < b.node || (a.node == b.node && a.layer < b.layer);
    });
    tasks.clear();
    for (std::size_t r = 0; r < back.size(); ++r) {
      if (r == 0 || back[r].node != back[r - 1].node || back[r].layer != back[r - 1].layer) tasks.push_back(r);
    }
    tasks.push_back(back.size());
    wrote.assign(tasks.size() - 1, 0);
    parallel_for(tasks.size() - 1, threads, [&](std::size_t t) {
      for (std::size_t r = tasks[t]; r < tasks[t + 1]; ++r) {
        if (link_back(back[r].node, back[r].layer, part[back[r].entry])) wrote[t] = 1;
      }
    });
    for (std::size_t t = 0; t + 1 < tasks.size(); ++t) {
      if (wrote[t] != 0) touch(back[tasks[t]].node, kDirtyLinks);
    }
    if (params_.channels) {
      // 5. What each point meets: found on the threads (the spheres that hold it, walked down
      //    from the roots; the circles it lies on, a scan), which reads only what a point does
      //    not change; then linked one after the other, in the order of the entries.
      std::vector<std::vector<std::uint32_t>> holders(count);
      std::vector<std::vector<std::uint32_t>> circles(count);
      std::vector<std::uint32_t> all_circles;
      for (const auto& [id, shape] : shapes_) {
        if (!dead(id) && grade_at(id) == Grade::Circle) all_circles.push_back(id);
      }
      std::sort(all_circles.begin(), all_circles.end());
      parallel_for(count, threads, [&](std::size_t i) {
        holders[i] = held_by != nullptr ? (*held_by)[first + i] : holders_of(part[i]);
        for (const std::uint32_t c : all_circles) {
          if (on_circle(c, row(part[i]))) circles[i].push_back(c);
        }
      });
      for (std::size_t i = 0; i < count; ++i) {
        put_inside(part[i], holders[i]);
        for (const std::uint32_t c : circles[i]) link_meet(part[i], c, Meet::On);
      }
    }
    trim();  // nothing of the part is held from here on
  }
  return labels.size();
}

// --- router channels by grade ----------------------------------------------------------

void EcHnsw::IdSet::add(std::uint32_t id) {
  if (has(id)) return;
  if (at.size() <= id) at.resize(static_cast<std::size_t>(id) + 1, kNone);
  at[id] = static_cast<std::uint32_t>(ids.size());
  ids.push_back(id);
}

void EcHnsw::IdSet::erase(std::uint32_t id) {
  if (!has(id)) return;
  const std::uint32_t pos = at[id];
  const std::uint32_t last = ids.back();
  ids[pos] = last;
  at[last] = pos;
  ids.pop_back();
  at[id] = kNone;
}

void EcHnsw::need_channels(const char* what) const {
  if (!params_.channels) throw std::invalid_argument(std::string(what) + " needs an index with channels (channels: grade)");
}

std::uint32_t EcHnsw::add_graded(Label label, const Vec& unit, Grade grade, std::uint64_t key) {
  if (unit.size() != space_.manifold.dim) throw std::invalid_argument("vector dimension does not match the space");
  if (by_label_.count(label) != 0) throw std::invalid_argument("label already present in the index");
  if (count_ >= kNone - 1) throw std::length_error("index is full");  // GCOVR_EXCL_LINE: 4 billion entries
  const double omega = space_.omega(unit);
  const int level = key_level(key, params_.M, omega / space_.field.omega0(), params_.alpha, params_.max_level);
  const std::uint32_t id = add_node(label, unit, omega, level);
  set_grade(id, static_cast<std::uint8_t>(grade));
  by_label_[label] = id;
  return id;
}

int EcHnsw::insert_point(Label label, const Vec& v, std::uint64_t key, const std::vector<std::string>& tags) {
  need_channels("insert_point");
  const std::uint32_t id = add_graded(label, normalize(v), Grade::Point, key);
  const int level = link_new(id);
  for (const std::string& tag : tags) add_tag(label, tag);
  meet_new(id);
  return level;
}

int EcHnsw::insert_sphere(Label label, const Vec& centre, double radius, std::uint64_t key, const std::vector<std::string>& tags) {
  return insert_sphere(label, centre, radius, key, tags, nullptr);
}

int EcHnsw::insert_sphere(Label label, const Vec& centre, double radius, std::uint64_t key, const std::vector<std::string>& tags,
                          const Fit* fit) {
  need_channels("insert_sphere");
  const double r = clamp_radius(radius);
  if (r <= 0.0) throw std::invalid_argument("a sphere's radius must be greater than 0");
  const std::uint32_t id = add_graded(label, normalize(centre), Grade::Sphere, key);
  node_w(id).radius = r;
  cap_ids_.push_back(id);
  const int level = link_new(id);
  for (const std::string& tag : tags) add_tag(label, tag);
  if (fit != nullptr) {  // it holds nothing
    put_inside(id, fit->holders);
    link_crossed(id, fit->met);
  } else {
    meet_new(id);
  }
  return level;
}

std::string EcHnsw::make_shape(const std::vector<Label>& points, Shape* shape, Vec* centre) const {
  const bool pair = points.size() == 2;
  std::uint32_t ids[3] = {kNone, kNone, kNone};
  for (std::size_t k = 0; k < points.size(); ++k) {
    const auto it = by_label_.find(points[k]);
    if (it == by_label_.end()) return "label not present in the index";
    if (grade_byte(it->second) != static_cast<std::uint8_t>(Grade::Point)) return "a pair or a circle is made from points";
    ids[k] = it->second;
  }
  const Manifold& m = space_.manifold;
  const Vec va(row(ids[0]), row(ids[0]) + dim_);
  const Vec vb = m.representative(va, Vec(row(ids[1]), row(ids[1]) + dim_));
  if (pair) {
    if (m.same_point(va, vb)) return "the two points of a pair are one point";
    Vec middle(dim_);
    double norm = 0.0;
    for (std::size_t i = 0; i < dim_; ++i) {
      middle[i] = va[i] + vb[i];
      norm += middle[i] * middle[i];
    }
    if (norm < 1e-24) return "the points of a pair are antipodal: no one arc joins them";
    shape->through[0] = ids[0];
    shape->through[1] = ids[1];
    shape->points = 2;
    shape->radius = m.geodesic(va, vb) / 2.0;
    *centre = normalize(middle);
    return {};
  }
  const Vec vc = m.representative(va, Vec(row(ids[2]), row(ids[2]) + dim_));
  if (m.same_point(va, vb) || m.same_point(va, vc) || m.same_point(vb, vc)) return "two of the points of a circle are one point";
  // An orthonormal basis u, v of the directions of the plane through the three points (three
  // points of a sphere are never on one line), then the plane's point nearest the origin.
  Vec u(dim_), v(dim_), foot(dim_);
  for (std::size_t i = 0; i < dim_; ++i) {
    u[i] = vb[i] - va[i];
    v[i] = vc[i] - va[i];
  }
  const double nu = std::sqrt(dot(u, u));
  for (double& x : u) x /= nu;
  const double vu = dot(v, u);
  for (std::size_t i = 0; i < dim_; ++i) v[i] -= vu * u[i];
  const double nv = std::sqrt(dot(v, v));
  if (!(nv > 1e-12)) return "the points of a circle are too close to one line";
  for (double& x : v) x /= nv;
  const double au = dot(va, u);
  const double av = dot(va, v);
  for (std::size_t i = 0; i < dim_; ++i) foot[i] = va[i] - au * u[i] - av * v[i];
  const double nf = std::sqrt(dot(foot, foot));
  std::copy(ids, ids + 3, shape->through);
  shape->points = 3;
  *centre = va;  // a line (a great circle) is routed at its first point
  if (nf < 1e-12) {
    std::fill(foot.begin(), foot.end(), 0.0);
    shape->radius = (std::acos(0.0)) / std::sqrt(m.kappa);
  } else {
    for (std::size_t i = 0; i < dim_; ++i) (*centre)[i] = foot[i] / nf;
    shape->radius = std::acos(std::min(1.0, nf)) / std::sqrt(m.kappa);
  }
  shape->geo.reserve(3 * dim_);
  shape->geo.insert(shape->geo.end(), u.begin(), u.end());
  shape->geo.insert(shape->geo.end(), v.begin(), v.end());
  shape->geo.insert(shape->geo.end(), foot.begin(), foot.end());
  *centre = normalize(*centre);
  return {};
}

std::string EcHnsw::shape_error(const std::vector<Label>& points) const {
  if (!params_.channels) return "pairs and circles need a space with channels (channels: grade)";
  if (points.size() != 2 && points.size() != 3) return "a pair is made from two points and a circle from three";
  Shape shape;
  Vec centre;
  return make_shape(points, &shape, &centre);
}

int EcHnsw::insert_shape(Label label, Shape shape, const Vec& centre, Grade grade, std::uint64_t key, const std::vector<std::string>& tags) {
  const std::uint32_t id = add_graded(label, centre, grade, key);
  if (grade == Grade::Circle) circle_ids_.push_back(id);
  shapes_.emplace(id, std::move(shape));
  const int level = link_new(id);
  for (const std::string& tag : tags) add_tag(label, tag);
  meet_new(id);
  return level;
}

int EcHnsw::insert_pair(Label label, Label a, Label b, std::uint64_t key, const std::vector<std::string>& tags) {
  need_channels("insert_pair");
  Shape shape;
  Vec centre;
  const std::string why = make_shape({a, b}, &shape, &centre);
  if (!why.empty()) throw std::invalid_argument(why);
  return insert_shape(label, std::move(shape), centre, Grade::Pair, key, tags);
}

int EcHnsw::insert_circle(Label label, Label a, Label b, Label c, std::uint64_t key, const std::vector<std::string>& tags) {
  need_channels("insert_circle");
  Shape shape;
  Vec centre;
  const std::string why = make_shape({a, b, c}, &shape, &centre);
  if (!why.empty()) throw std::invalid_argument(why);
  return insert_shape(label, std::move(shape), centre, Grade::Circle, key, tags);
}

std::vector<Label> EcHnsw::ends(Label label) const {
  std::vector<Label> out;
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) return out;
  const auto shape = shapes_.find(it->second);
  if (shape == shapes_.end()) return out;
  for (const std::uint32_t p : shape->second) {
    if (!dead(p)) out.push_back(node(p).label);
  }
  return out;
}

void EcHnsw::pair_ends(std::uint32_t x, Vec& a, Vec& b) const {
  const Shape& sh = shapes_.at(x);
  if (!sh.geo.empty()) {
    a.assign(sh.geo.begin(), sh.geo.begin() + static_cast<std::ptrdiff_t>(dim_));
    b.assign(sh.geo.begin() + static_cast<std::ptrdiff_t>(dim_), sh.geo.end());
    return;
  }
  a.assign(row(sh.through[0]), row(sh.through[0]) + dim_);
  b.assign(row(sh.through[1]), row(sh.through[1]) + dim_);
  if (space_.manifold.model == Model::Elliptic) b = space_.manifold.representative(a, b);
}

void EcHnsw::keep_pair_ends(std::uint32_t p) {
  if (!params_.channels || grade_at(p) != Grade::Point) return;
  Vec a, b;
  for (const MeetRef& m : meet_list(p)) {
    if (m.how != Meet::End || grade_at(m.id) != Grade::Pair) continue;
    Shape& sh = shapes_.at(m.id);
    if (!sh.geo.empty()) continue;
    pair_ends(m.id, a, b);
    sh.geo.reserve(2 * dim_);
    sh.geo.insert(sh.geo.end(), a.begin(), a.end());
    sh.geo.insert(sh.geo.end(), b.begin(), b.end());
    touch(m.id, kDirtyMeets);
  }
}

namespace {

/// d_E between two points given by their coordinates; +infinity when it is surely more than `limit`.
double between(const Manifold& m, const double* a, const double* b, std::size_t n,
               double limit = std::numeric_limits<double>::infinity()) {
  double out = 0.0;
  measure(m, a, n, &b, 1, 1.0 / std::sqrt(m.kappa), nullptr, 0.0, &out, limit);
  return out;
}

/// Whether a closed ball of radius r holds a point (`point`), or the closed ball of radius rx,
/// whose centre is d from its own; of two equal balls the older holds the newer.
bool covers(double diameter, double r, double d, double rx, bool point, bool older) {
  const double eps = 1e-9 * diameter;
  if (r < diameter && !(d + rx <= r + eps)) return false;
  return point || !(rx >= diameter || d + r <= rx + eps) || older;
}

/// How far a walk needs to know the distance of a centre to tell whether a ball of radius r
/// holds it (covers): all the way for one that holds the whole space.
double cover_reach(double diameter, double r) { return r >= diameter ? std::numeric_limits<double>::infinity() : r + 1e-9 * diameter; }

/// Marks on the nodes for one walk of the links, left from one walk to the next instead of
/// cleared: a mark counts only when it carries the number of the walk under way. Each thread
/// has its own, so walks run on many threads at once (the points of a batch), without locks.
struct WalkMarks {
  std::vector<std::uint32_t> walk;  // the walk that marked each node
  std::vector<std::uint8_t> bits;   // what that walk marked it with
  std::uint32_t now = 0;

  void start(std::size_t nodes) {
    if (walk.size() < nodes) {
      walk.resize(nodes, 0);
      bits.resize(nodes, 0);
    }
    if (++now == 0) {  // the count went round: every old mark is cleared once
      std::fill(walk.begin(), walk.end(), 0);
      now = 1;
    }
  }
  std::uint8_t get(std::uint32_t id) const { return walk[id] == now ? bits[id] : 0; }
  void set(std::uint32_t id, std::uint8_t bit) {
    if (walk[id] != now) {
      walk[id] = now;
      bits[id] = 0;
    }
    bits[id] = static_cast<std::uint8_t>(bits[id] | bit);
  }
};

WalkMarks& walk_marks() {
  thread_local WalkMarks marks;
  return marks;
}

constexpr std::uint8_t kTested = 1;  // holders_of: whether the sphere holds x is known
constexpr std::uint8_t kHolds = 2;   // holders_of: and it does
constexpr std::uint8_t kWalked = 4;  // its links were walked (holders_of, over), or it was reached (gather_inside, under)
constexpr std::uint8_t kReached = 8;  // ball_fits: the second walk was there
constexpr std::uint8_t kNear = 16;    // ball_fits: the first walk found it to meet the ball, and kept how far off it is

}  // namespace

bool EcHnsw::ball_holds(std::uint32_t s, std::uint32_t x, bool* on) const { return holds_at(row(s), node(s).radius, x, s < x, on); }

bool EcHnsw::holds_at(const double* centre, double r, std::uint32_t x, bool older, bool* on) const {
  if (on != nullptr) *on = false;
  const Manifold& m = space_.manifold;
  const double diameter = m.diameter();
  const double eps = 1e-9 * diameter;
  const bool whole = r >= diameter;
  const auto holds_point = [&](const double* p, bool* boundary) {
    if (whole) return true;
    const double d = between(m, centre, p, dim_, r + eps);
    if (boundary != nullptr) *boundary = std::abs(d - r) <= eps;
    return d <= r + eps;
  };
  switch (grade_at(x)) {
    case Grade::Point:
      return holds_point(row(x), on);
    case Grade::Pair: {
      thread_local Vec a, b;
      pair_ends(x, a, b);
      return holds_point(a.data(), nullptr) && holds_point(b.data(), nullptr);
    }
    case Grade::Circle: {
      if (whole) return true;
      // <p, centre> over the circle's points p = foot + rho w (w a unit vector of the plane's
      // directions) runs over [<foot, c> - rho s, <foot, c> + rho s], s = |the projection of c|.
      const double* u = shapes_.at(x).geo.data();
      const double* v = u + dim_;
      const double* foot = v + dim_;
      const double oc = kernels::dot(foot, centre, dim_);
      const double uc = kernels::dot(u, centre, dim_);
      const double vc = kernels::dot(v, centre, dim_);
      const double rho = std::sqrt(std::max(0.0, 1.0 - kernels::dot(foot, foot, dim_)));
      const double spread = rho * std::sqrt(uc * uc + vc * vc);
      const double least = std::cos(r * std::sqrt(m.kappa)) - eps * std::sqrt(m.kappa);
      if (oc - spread >= least) return true;
      return m.model == Model::Elliptic && -(oc + spread) >= least;
    }
    default: {  // a sphere: d + r_x <= r, and of two equal balls the older holds the newer
      const double rx = node(x).radius;
      return covers(diameter, r, between(m, centre, row(x), dim_, cover_reach(diameter, r) - rx), rx, false, older);
    }
  }
}

void EcHnsw::step_add(Step& step, std::uint32_t id, double reach) const {
  const Span& span = span_of(id, false);
  const std::uint32_t k = id & kInSpan;
  const std::size_t at = step.n++;
  const bool point = static_cast<Grade>(span.grade[k]) != Grade::Sphere;
  const double r = point ? 0.0 : span.nodes[k].radius;
  step.ids[at] = id;
  step.point[at] = point;
  step.radius[at] = r;
  step.reach[at] = r >= space_.manifold.diameter() ? std::numeric_limits<double>::infinity() : r + reach;
  step.rows[at] = span.coords.data() + k * dim_;
  math::prefetch(step.rows[at], dim_ * sizeof(double));
}

void EcHnsw::step_measure(Step& step, const double* centre) const {
  measure(space_.manifold, centre, dim_, step.rows, step.n, 1.0 / std::sqrt(space_.manifold.kappa), nullptr, 0.0, step.d,
          std::numeric_limits<double>::infinity(), step.reach);
}

bool EcHnsw::balls_cross(std::uint32_t s, std::uint32_t t, double d) const {
  // More than a point in common (beyond the 1e-9 of the diameter that "on" allows), and
  // neither holds the other.
  const double diameter = space_.manifold.diameter();
  const double rs = node(s).radius;
  const double rt = node(t).radius;
  return d < rs + rt - 1e-9 * diameter && !covers(diameter, rs, d, rt, false, s < t) && !covers(diameter, rt, d, rs, false, t < s);
}

bool EcHnsw::on_circle(std::uint32_t c, const double* p) const {
  // The distance from p (and, elliptic, -p) to the plane of the circle: p is on the sphere.
  const double* u = shapes_.at(c).geo.data();
  const double* v = u + dim_;
  const double* foot = v + dim_;
  const double pu = kernels::dot(p, u, dim_);
  const double pv = kernels::dot(p, v, dim_);
  double plus = 0.0;
  double minus = 0.0;
  for (std::size_t i = 0; i < dim_; ++i) {
    const double along = pu * u[i] + pv * v[i];
    const double e = p[i] - foot[i] - along;
    const double f = -p[i] - foot[i] + along;
    plus += e * e;
    minus += f * f;
  }
  const double tol = 1e-9 * space_.manifold.diameter() * std::sqrt(space_.manifold.kappa);
  if (std::sqrt(plus) <= tol) return true;
  return space_.manifold.model == Model::Elliptic && std::sqrt(minus) <= tol;
}

std::vector<std::uint32_t> EcHnsw::holders_of(std::uint32_t x) const {
  // A sphere that holds x and has no sphere directly inside it that holds x is a smallest one:
  // whatever sphere inside it held x would be reached down the links through spheres holding x.
  WalkMarks& marks = walk_marks();
  marks.start(count_);
  const Grade grade = grade_at(x);
  const bool ball = grade == Grade::Point || grade == Grade::Sphere;
  const double rx = grade == Grade::Sphere ? node(x).radius : 0.0;
  const double diameter = space_.manifold.diameter();
  std::vector<std::uint32_t> out;
  std::vector<std::uint32_t> stack;
  bool deeper = false;
  const auto known = [&](std::uint32_t s, bool holds) {
    marks.set(s, holds ? kTested | kHolds : kTested);
    if (!holds) return;
    deeper = true;
    stack.push_back(s);
  };
  Step step;
  const auto run = [&] {
    step_measure(step, row(x));
    for (std::size_t j = 0; j < step.n; ++j) {
      known(step.ids[j], covers(diameter, step.radius[j], step.d[j], rx, grade == Grade::Point, step.ids[j] < x));
    }
    step.n = 0;
  };
  const auto ask = [&](std::uint32_t s) {
    const std::uint8_t b = marks.get(s);
    if ((b & kTested) != 0) {
      if ((b & kHolds) != 0) known(s, true);
    } else if (s == x || !ball) {
      known(s, s != x && ball_holds(s, x, nullptr));
    } else {
      if (step.n == Step::kMost) run();
      step_add(step, s, 1e-9 * diameter - rx);
    }
  };
  for (const std::uint32_t r : roots_.ids) ask(r);
  run();
  while (!stack.empty()) {
    const std::uint32_t s = stack.back();
    stack.pop_back();
    if ((marks.get(s) & kWalked) != 0) continue;
    marks.set(s, kWalked);
    deeper = false;
    for (const MeetRef& m : meet_list(s)) {
      if (m.how == Meet::Holds && link_grade(m) == Grade::Sphere) ask(m.id);
    }
    run();
    if (!deeper) out.push_back(s);
  }
  std::sort(out.begin(), out.end());
  return out;
}

void EcHnsw::link_meet(std::uint32_t a, std::uint32_t b, Meet how) {
  if (std::any_of(meet_list(a).begin(), meet_list(a).end(), [&](const MeetRef& m) { return m.id == b; })) return;
  meet_list_w(a).push_back(MeetRef{b, how, grade_at(b)});
  meet_list_w(b).push_back(MeetRef{a, converse(how), grade_at(a)});
  touch(a, kDirtyMeets);
  touch(b, kDirtyMeets);
}

void EcHnsw::unlink_meet(std::uint32_t a, std::uint32_t b) {
  const auto drop = [](std::vector<MeetRef>& list, std::uint32_t other) {
    list.erase(std::remove_if(list.begin(), list.end(), [&](const MeetRef& m) { return m.id == other; }), list.end());
  };
  drop(meet_list_w(a), b);
  drop(meet_list_w(b), a);
  touch(a, kDirtyMeets);
  touch(b, kDirtyMeets);
}

void EcHnsw::put_inside(std::uint32_t x, const std::vector<std::uint32_t>& holders) {
  IdSet& top = grade_at(x) == Grade::Sphere ? roots_ : free_;
  if (holders.empty()) {
    top.add(x);
    return;
  }
  top.erase(x);
  for (const std::uint32_t s : holders) {
    bool on = false;
    ball_holds(s, x, &on);
    link_meet(x, s, on ? Meet::On : Meet::Inside);
  }
}

std::vector<std::uint32_t> EcHnsw::holders_linked(std::uint32_t x) const {
  std::vector<std::uint32_t> out;
  for (const MeetRef& m : meet_list(x)) {
    if ((m.how == Meet::Inside || m.how == Meet::On) && link_grade(m) == Grade::Sphere) out.push_back(m.id);
  }
  return out;
}

void EcHnsw::gather_inside(std::uint32_t s, const std::vector<std::uint32_t>& holders, std::vector<Cand>* met,
                           std::uint32_t* start) {
  // Every entry s holds whose smallest holders do not include a sphere s holds: reached down
  // the links through the spheres that meet s (each holder of such an entry meets s, and so
  // does every sphere above it). What s holds lies in every sphere that holds s, so when one
  // does the walk starts there, the one with the fewest links, and not at the top: in a space
  // of nested spheres it then passes over s's siblings only, not those of every sphere above.
  WalkMarks& marks = walk_marks();
  marks.start(count_);
  std::vector<std::uint32_t> stack;
  std::vector<std::uint32_t> held;
  const double diameter = space_.manifold.diameter();
  const double rs = node(s).radius;
  // As far as a sphere that meets s, and all the way when s holds the whole space.
  const double reach = cover_reach(diameter, rs);
  Step step;
  const auto run = [&] {
    step_measure(step, row(s));
    for (std::size_t j = 0; j < step.n; ++j) {
      const std::uint32_t y = step.ids[j];
      if (covers(diameter, rs, step.d[j], step.radius[j], step.point[j], s < y)) {
        held.push_back(y);
      } else if (!step.point[j] && step.d[j] <= rs + step.radius[j] + 1e-9 * diameter) {
        stack.push_back(y);
        if (met != nullptr) met->push_back(Cand{step.d[j], y});
      }
    }
    step.n = 0;
  };
  const auto offer = [&](std::uint32_t y, Grade grade) {
    if (y == s || (marks.get(y) & kWalked) != 0) return;
    marks.set(y, kWalked);
    if (grade != Grade::Sphere && grade != Grade::Point) {
      if (ball_holds(s, y, nullptr)) held.push_back(y);
      return;
    }
    if (step.n == Step::kMost) run();
    step_add(step, y, reach);
  };
  if (holders.empty()) {
    for (const std::uint32_t r : roots_.ids) offer(r, Grade::Sphere);
    // An entry no sphere holds can be inside s only when no sphere holds s either.
    for (const std::uint32_t f : free_.ids) offer(f, grade_at(f));
    run();
  } else {
    std::uint32_t from = holders[0];
    for (const std::uint32_t h : holders) {
      if (meet_list(h).size() < meet_list(from).size()) from = h;
    }
    marks.set(from, kWalked);
    stack.push_back(from);
    if (start != nullptr) *start = from;
  }
  while (!stack.empty()) {
    const std::uint32_t t = stack.back();
    stack.pop_back();
    for (const MeetRef& m : meet_list(t)) {
      if (m.how == Meet::Holds || m.how == Meet::Through) offer(m.id, link_grade(m));
    }
    run();
  }
  std::sort(held.begin(), held.end());
  for (const std::uint32_t y : held) {
    const std::vector<std::uint32_t> direct = holders_linked(y);
    if (std::any_of(direct.begin(), direct.end(), [&](std::uint32_t d) { return ball_holds(s, d, nullptr); })) continue;
    for (const std::uint32_t d : direct) {
      if (ball_holds(d, s, nullptr)) unlink_meet(y, d);
    }
    put_inside(y, {s});
  }
}

void EcHnsw::cross_new(std::uint32_t s, std::uint32_t start, std::vector<Cand> met) {
  // A sphere t that crosses s meets s, and so does every sphere that holds t: t is reached
  // down the links from a sphere that holds s or from a root, through spheres that meet s
  // (`met`). With a holder h of s, a t that is not inside h meets h (s is in h), does not hold
  // it (it would hold s) and is not inside it, so it crosses h: it is one of h's own crossings.
  if (start != kNone) {
    Step step;
    const auto run = [&] {
      step_measure(step, row(s));
      for (std::size_t j = 0; j < step.n; ++j) met.push_back(Cand{step.d[j], step.ids[j]});
      step.n = 0;
    };
    for (const MeetRef& m : meet_list(start)) {
      if (m.how != Meet::Overlaps) continue;
      if (step.n == Step::kMost) run();
      step_add(step, m.id, node(s).radius);
    }
    run();
  }
  link_crossed(s, met);
}

void EcHnsw::link_crossed(std::uint32_t s, const std::vector<Cand>& met) {
  std::vector<std::uint32_t> cross;
  for (const Cand& t : met) {
    if (balls_cross(s, t.id, t.dist)) cross.push_back(t.id);
  }
  std::sort(cross.begin(), cross.end());
  cross.erase(std::unique(cross.begin(), cross.end()), cross.end());
  for (const std::uint32_t t : cross) link_meet(s, t, Meet::Overlaps);
}

bool EcHnsw::holds_ball(std::uint32_t s, const double* c, double r) const {
  // As ball_holds holds a sphere newer than s: of two equal balls the older holds the newer.
  const Manifold& m = space_.manifold;
  const double diameter = m.diameter();
  const double rs = node(s).radius;
  return covers(diameter, rs, between(m, row(s), c, dim_, cover_reach(diameter, rs) - r), r, false, true);
}

bool EcHnsw::ball_fits(const Vec& c, double r, std::uint32_t first, const std::vector<std::uint32_t>& allowed, Fit* fit) const {
  if (!holds_ball(first, c.data(), r)) return false;
  const Manifold& m = space_.manifold;
  const double diameter = m.diameter();
  const double eps = 1e-9 * diameter;
  WalkMarks& marks = walk_marks();
  // The smallest spheres that hold it: each must be allowed. `allowed` holds every sphere above
  // one of its own, and each sphere that holds the ball holds a smallest one, through the links,
  // so then every sphere that holds it is. The ball lies in `first`, so a sphere that holds it
  // and does not hold `first` lies in `first` or crosses it (every crossing is linked,
  // cross_new): the walk goes down the links from `first` and from the spheres that cross it.
  // The spheres it asks about that meet the ball are kept with their distances: the second walk
  // asks about the same ones first.
  marks.start(count_);
  std::vector<std::uint32_t> smallest;
  std::vector<std::uint32_t> stack;
  struct Near {
    std::uint32_t id;
    double d;
    double radius;
  };
  std::vector<Near> near;
  bool deeper = false;
  Step step;
  const auto run = [&] {
    step_measure(step, c.data());
    for (std::size_t j = 0; j < step.n; ++j) {
      const std::uint32_t s = step.ids[j];
      const bool holds = covers(diameter, step.radius[j], step.d[j], r, false, true);
      marks.set(s, holds ? kTested | kHolds : kTested);
      if (r > 0.0 && step.d[j] <= step.radius[j] + r + eps) {
        marks.set(s, kNear);
        near.push_back(Near{s, step.d[j], step.radius[j]});
      }
      if (holds) {
        deeper = true;
        stack.push_back(s);
      }
    }
    step.n = 0;
  };
  // As far as a sphere that holds the ball, or, when it is one, as far as one that meets it.
  const double as_far = r > 0.0 ? r + eps : eps;
  const auto ask = [&](std::uint32_t s) {
    const std::uint8_t b = marks.get(s);
    if ((b & kTested) != 0) {
      if ((b & kHolds) != 0) {
        deeper = true;
        stack.push_back(s);
      }
      return;
    }
    if (step.n == Step::kMost) run();
    step_add(step, s, as_far);
  };
  marks.set(first, kTested | kHolds);
  stack.push_back(first);
  for (const MeetRef& link : meet_list(first)) {
    if (link.how == Meet::Overlaps) ask(link.id);
  }
  run();
  while (!stack.empty()) {
    const std::uint32_t s = stack.back();
    stack.pop_back();
    if ((marks.get(s) & kWalked) != 0) continue;
    marks.set(s, kWalked);
    deeper = false;
    for (const MeetRef& link : meet_list(s)) {
      if (link.how == Meet::Holds && link_grade(link) == Grade::Sphere) ask(link.id);
    }
    run();
    if (deeper) continue;
    if (!std::binary_search(allowed.begin(), allowed.end(), s)) return false;
    smallest.push_back(s);
  }
  std::sort(smallest.begin(), smallest.end());
  std::uint32_t from = smallest.front();
  for (const std::uint32_t h : smallest) {
    if (meet_list(h).size() < meet_list(from).size()) from = h;
  }
  // A point holds nothing and crosses nothing, but it goes on no entry: a point on its spot would
  // lie in the same spheres, so it is linked to each of those directly. Two points no further
  // apart than eps are no further apart along any one axis, so one coordinate rules out nearly all.
  if (r == 0.0) {
    const double off = 1.5 * eps * std::sqrt(m.kappa);
    for (const MeetRef& link : meet_list(from)) {
      if (link.how != Meet::Holds || link_grade(link) != Grade::Point) continue;
      const double* y = row(link.id);
      if (std::abs(y[0] - c[0]) > off && (m.model != Model::Elliptic || std::abs(y[0] + c[0]) > off)) continue;
      if (holds_at(c.data(), 0.0, link.id, false, nullptr)) return false;
    }
    fit->holders = std::move(smallest);
    fit->met.clear();
    return true;
  }
  // What it would hold lies in each of those: down the links from the one with the fewest,
  // through the spheres that meet the ball (gather_inside's walk).
  std::vector<Cand> met;
  marks.set(from, kReached);
  stack.assign(1, from);
  // Whether y, at d, is not in the way: held by the ball, or a sphere the ball would cross too
  // deep. A sphere it would cross, neither holding the other, it crosses no deeper than to the
  // other's centre: neither holds the centre of the other. Else a sphere crossed more deeply
  // would lie almost all in another, with no room left in it for what it is to hold.
  const auto clear = [&](std::uint32_t y, double d, double ry, bool point, bool below) {
    if (below && covers(diameter, r, d, ry, point, false)) return false;
    if (point || d > ry + r + eps) return true;  // not a sphere it meets
    if (!covers(diameter, ry, d, r, false, true) && (d < r - eps || d < ry - eps)) return false;
    met.push_back(Cand{d, y});
    if (below) stack.push_back(y);
    return true;
  };
  const auto all_clear = [&](bool below) {
    step_measure(step, c.data());
    const std::size_t n = step.n;
    step.n = 0;
    for (std::size_t j = 0; j < n; ++j) {
      if (!clear(step.ids[j], step.d[j], step.radius[j], step.point[j], below)) return false;
    }
    return true;
  };
  const auto look = [&](std::uint32_t y, bool below) {
    const std::uint8_t b = marks.get(y);
    if ((b & kReached) != 0) return true;
    marks.set(y, kReached);
    if ((b & kNear) != 0) {
      const auto known = std::find_if(near.begin(), near.end(), [y](const Near& e) { return e.id == y; });
      return clear(y, known->d, known->radius, false, below);
    }
    if ((b & kTested) != 0 && (b & kHolds) == 0) return true;  // too far off to meet it
    if (step.n == Step::kMost && !all_clear(below)) return false;
    step_add(step, y, as_far);
    return true;
  };
  while (!stack.empty()) {
    const std::uint32_t t = stack.back();
    stack.pop_back();
    for (const MeetRef& link : meet_list(t)) {
      if (link.how != Meet::Holds && link.how != Meet::Through) continue;
      const Grade grade = link_grade(link);
      if (grade == Grade::Sphere || grade == Grade::Point) {
        if (!look(link.id, true)) return false;
      } else if (holds_at(c.data(), r, link.id, false, nullptr)) {
        return false;
      }
    }
    if (!all_clear(true)) return false;
  }
  // A sphere it would cross that is not inside `from` meets `from` and crosses it (the ball
  // lies in `from`), so it is one of the crossings linked to `from`.
  for (const MeetRef& link : meet_list(from)) {
    if (link.how == Meet::Overlaps && !look(link.id, false)) return false;
  }
  if (!all_clear(false)) return false;
  fit->holders = std::move(smallest);
  fit->met = std::move(met);
  return true;
}

Vec EcHnsw::deepest_point(const std::vector<std::uint32_t>& in, const Vec& start, double* depth) const {
  const Manifold& m = space_.manifold;
  std::vector<double> away;
  const auto least = [&](const Vec& x, std::uint32_t* worst) {
    geodesic_batch(x.data(), in, away);
    double v = std::numeric_limits<double>::infinity();
    for (std::size_t j = 0; j < in.size(); ++j) {
      const double slack = node(in[j]).radius - away[j];
      if (slack < v) {
        v = slack;
        *worst = in[j];
      }
    }
    return v;
  };
  const auto centre = [&](std::uint32_t s) { return Vec(row(s), row(s) + dim_); };
  std::uint32_t worst = in.front();
  if (in.size() == 1) {
    *depth = node(in.front()).radius;
    return centre(in.front());
  }
  // Two spheres: on the arc between their centres, where they are as deep as each other.
  const Vec a = centre(in[0]);
  const Vec b = centre(in[1]);
  const double d = between(m, a.data(), b.data(), dim_);
  const double t = d > 0.0 ? std::clamp((d + node(in[0]).radius - node(in[1]).radius) / (2.0 * d), 0.0, 1.0) : 0.0;
  Vec best = m.arc_point(a, b, t);
  double most = least(best, &worst);
  if (in.size() == 2) {
    *depth = most;
    return best;
  }
  // More: from the best of that, `start` and the centres, steps toward the centre of the
  // sphere the point is least deep in, each shorter (as Badoiu and Clarkson find the
  // smallest ball about balls).
  const auto offer = [&](const Vec& x) {
    std::uint32_t w = worst;
    const double v = least(x, &w);
    if (v > most) {
      most = v;
      best = x;
    }
  };
  offer(normalize(start));
  for (const std::uint32_t s : in) offer(centre(s));
  Vec x = best;
  for (int k = 0; k < 128; ++k) {
    (void)least(x, &worst);
    x = m.arc_point(x, centre(worst), 1.0 / (k + 2.0));
    offer(x);
  }
  *depth = most;
  return best;
}

bool EcHnsw::fit_in(const std::vector<std::uint32_t>& in, const Vec& start, double radius, std::uint32_t first,
                    const std::vector<std::uint32_t>& allowed, std::uint64_t seed, Vec* centre, double* r, Fit* fit) const {
  const Manifold& m = space_.manifold;
  double depth = 0.0;
  const Vec x = deepest_point(in, start, &depth);
  if (!(depth > 1e-9 * m.diameter())) return false;
  // The tangent space at x: the axes, the least aligned with x first, less what lies along x
  // and along those before (Gram-Schmidt). Its directions: 48 drawn from `seed` (splitmix64),
  // which fall between the axes and their diagonals, where a program that places siblings along
  // those has put them; then +-b_k.
  std::vector<std::size_t> axes(dim_);
  for (std::size_t k = 0; k < dim_; ++k) axes[k] = k;
  std::stable_sort(axes.begin(), axes.end(), [&](std::size_t p, std::size_t q) { return std::fabs(x[p]) < std::fabs(x[q]); });
  std::vector<Vec> basis;
  for (const std::size_t k : axes) {
    if (basis.size() + 1 == dim_) break;
    Vec v(dim_, 0.0);
    v[k] = 1.0;
    const double along = dot(v, x);
    for (std::size_t i = 0; i < dim_; ++i) v[i] -= along * x[i];
    for (const Vec& b : basis) {
      const double on = dot(v, b);
      for (std::size_t i = 0; i < dim_; ++i) v[i] -= on * b[i];
    }
    const double n = norm(v);
    if (n > 1e-6) {
      for (double& e : v) e /= n;
      basis.push_back(std::move(v));
    }
  }
  std::vector<Vec> dirs;
  std::uint64_t z = seed;
  const auto next = [&z] {
    z += 0x9E3779B97F4A7C15ULL;
    std::uint64_t v = z;
    v = (v ^ (v >> 30)) * 0xBF58476D1CE4E5B9ULL;
    v = (v ^ (v >> 27)) * 0x94D049BB133111EBULL;
    return v ^ (v >> 31);
  };
  for (int k = 0; k < 48; ++k) {
    Vec v(dim_, 0.0);
    for (const Vec& b : basis) {
      const double a = static_cast<double>(next() >> 11) * 0x1.0p-52 - 1.0;  // in [-1, 1)
      for (std::size_t i = 0; i < dim_; ++i) v[i] += a * b[i];
    }
    const double n = norm(v);
    if (n > 1e-9) {
      for (double& e : v) e /= n;
      dirs.push_back(std::move(v));
    }
  }
  for (const Vec& b : basis) {
    dirs.push_back(b);
    Vec neg = b;
    for (double& e : neg) e = -e;
    dirs.push_back(std::move(neg));
  }
  // About x, then about it in each direction, out to nine tenths of the room the ball leaves
  // and then half as far: a point delta from x lies at least depth - delta inside each sphere,
  // so a ball of radius rr there lies in all of them while delta <= depth - rr. Then smaller.
  double rr = std::min(radius, 0.5 * depth);
  for (int smaller = 0; smaller < 3; ++smaller, rr *= 0.5) {
    if (smaller > 0 && rr == 0.0) break;  // a point is no smaller the second time
    if (ball_fits(x, rr, first, allowed, fit)) {
      *centre = x;
      *r = rr;
      return true;
    }
    for (const double part : {0.9, 0.45}) {
      const double angle = (depth - rr) * part * std::sqrt(m.kappa);
      for (const Vec& u : dirs) {
        Vec y(dim_);
        for (std::size_t i = 0; i < dim_; ++i) y[i] = x[i] * std::cos(angle) + u[i] * std::sin(angle);
        y = normalize(y);
        if (ball_fits(y, rr, first, allowed, fit)) {
          *centre = std::move(y);
          *r = rr;
          return true;
        }
      }
    }
  }
  return false;
}

std::vector<std::uint32_t> EcHnsw::fit_within(Label label, const Vec& centre, const std::vector<Label>& within) const {
  if (centre.size() != dim_) throw std::invalid_argument("vector dimension does not match the space");
  if (by_label_.count(label) != 0) throw std::invalid_argument("label already present in the index");
  if (within.empty()) throw std::invalid_argument("a sphere is fitted within one sphere at least");
  std::vector<std::uint32_t> in;
  for (const Label w : within) {
    const std::uint32_t id = node_of(w);
    if (grade_at(id) != Grade::Sphere) throw std::invalid_argument("a sphere is fitted within spheres");
    if (std::find(in.begin(), in.end(), id) == in.end()) in.push_back(id);
  }
  return in;
}

EcHnsw::Place EcHnsw::find_place(std::uint64_t seed, const Vec& centre, double r0, const std::vector<std::uint32_t>& in) const {
  // What it may lie in: those spheres and every sphere above them.
  std::vector<std::uint32_t> allowed;
  {
    WalkMarks& marks = walk_marks();
    marks.start(count_);
    std::vector<std::uint32_t> stack = in;
    while (!stack.empty()) {
      const std::uint32_t s = stack.back();
      stack.pop_back();
      if ((marks.get(s) & kWalked) != 0) continue;
      marks.set(s, kWalked);
      allowed.push_back(s);
      for (const std::uint32_t h : holders_linked(s)) stack.push_back(h);
    }
    std::sort(allowed.begin(), allowed.end());
  }
  const Manifold& m = space_.manifold;
  const auto held = [&](const Vec& c, double r) {
    std::vector<std::uint32_t> out;
    for (const std::uint32_t s : in) {
      if (holds_ball(s, c.data(), r)) out.push_back(s);
    }
    return out;
  };
  // The sphere of a set a ball in all of them is checked from: the smallest (it holds the least below it).
  const auto smallest = [&](const std::vector<std::uint32_t>& set) {
    std::uint32_t best = set.front();
    for (const std::uint32_t s : set) {
      if (node(s).radius < node(best).radius || (node(s).radius == node(best).radius && s < best)) best = s;
    }
    return best;
  };
  const Vec c0 = normalize(centre);
  Vec at;
  double r = 0.0;
  std::vector<std::uint32_t> lies;  // the spheres of `in` the ball lies in
  Fit fit, now_fit;
  // Where it is proposed, when it fits there: in the spheres of `in` that hold it.
  {
    const std::vector<std::uint32_t> holding = held(c0, r0);
    if (!holding.empty() && ball_fits(c0, r0, smallest(holding), allowed, &fit)) {
      at = c0;
      r = r0;
      lies = holding;
    }
  }
  // Else, or when it does not lie in them all: in the lens of all of them when it fits there, else of all but one, and so
  // on, as long as that is more of them than the proposal lies in. The one left out: of those that meet the fewest of the
  // rest, the one that misses them by most; when each meets every other, the one the point deepest in them lies furthest
  // out of; then the smallest; then the one put in last. Which spheres it lies in is decided by where they are, not by
  // the order they are given in.
  if (lies.size() < in.size()) {
    const std::size_t k = in.size();
    const double eps = 1e-9 * m.diameter();
    std::vector<double> d(k * k, 0.0);
    std::vector<double> from_one;
    for (std::size_t i = 0; i < k; ++i) {
      geodesic_batch(row(in[i]), in, from_one);
      std::copy(from_one.begin(), from_one.end(), d.begin() + static_cast<std::ptrdiff_t>(i * k));
    }
    std::vector<std::size_t> set(k);
    for (std::size_t i = 0; i < k; ++i) set[i] = i;
    const auto ids = [&] {
      std::vector<std::uint32_t> out;
      for (const std::size_t i : set) out.push_back(in[i]);
      return out;
    };
    // Of candidates as good by the measure before, the smallest, then the one put in last.
    const auto later = [&](std::size_t a, std::size_t b) {
      const double ra = node(in[a]).radius;
      const double rb = node(in[b]).radius;
      return ra < rb || (ra == rb && in[a] > in[b]);
    };
    while (set.size() > lies.size()) {
      bool all_meet = true;
      std::vector<std::size_t> met(set.size(), 0);
      std::vector<double> miss(set.size(), 0.0);
      for (std::size_t a = 0; a < set.size(); ++a) {
        for (std::size_t b = 0; b < set.size(); ++b) {
          if (a == b) continue;
          const double gap = d[set[a] * k + set[b]] - node(in[set[a]]).radius - node(in[set[b]]).radius;
          if (gap <= eps) {
            ++met[a];
          } else {
            miss[a] += gap;
            all_meet = false;
          }
        }
      }
      if (all_meet) {
        const std::vector<std::uint32_t> spheres = ids();
        Vec c;
        double rc = 0.0;
        if (fit_in(spheres, c0, r0, smallest(spheres), allowed, seed, &c, &rc, &now_fit)) {
          std::vector<std::uint32_t> now = held(c, rc);
          if (now.size() > lies.size()) {
            at = std::move(c);
            r = rc;
            lies = std::move(now);
            fit = std::move(now_fit);
          }
          break;
        }
      }
      if (set.size() == 1) break;
      std::size_t out = 0;
      if (!all_meet) {
        for (std::size_t a = 1; a < set.size(); ++a) {
          const bool fewer = met[a] < met[out];
          const bool same = met[a] == met[out];
          if (fewer || (same && (miss[a] > miss[out] + eps || (miss[a] >= miss[out] - eps && later(set[a], set[out]))))) out = a;
        }
      } else {
        double depth = 0.0;
        const std::vector<std::uint32_t> all = ids();
        const Vec x = deepest_point(all, c0, &depth);
        std::vector<double> slack;
        geodesic_batch(x.data(), all, slack);
        for (std::size_t a = 0; a < set.size(); ++a) slack[a] = node(all[a]).radius - slack[a];
        for (std::size_t a = 1; a < set.size(); ++a) {
          if (slack[a] < slack[out] - eps || (slack[a] <= slack[out] + eps && later(set[a], set[out]))) out = a;
        }
      }
      set.erase(set.begin() + static_cast<std::ptrdiff_t>(out));
    }
    // None of them together: in one alone, the widest first.
    if (lies.empty()) {
      std::vector<std::size_t> order(k);
      for (std::size_t i = 0; i < k; ++i) order[i] = i;
      std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return later(b, a); });
      for (const std::size_t i : order) {
        Vec c;
        double rc = 0.0;
        if (fit_in({in[i]}, c0, r0, in[i], allowed, seed, &c, &rc, &fit)) {
          at = std::move(c);
          r = rc;
          lies = held(at, r);
          break;
        }
      }
    }
  }
  // In the order of `in`.
  Place place;
  for (const std::uint32_t s : in) {
    if (std::find(lies.begin(), lies.end(), s) != lies.end()) place.lies.push_back(node(s).label);
  }
  place.at = std::move(at);
  place.radius = r;
  place.fit = std::move(fit);
  return place;
}

std::vector<Label> EcHnsw::fit_sphere(Label label, const Vec& centre, double radius, const std::vector<Label>& within, std::uint64_t key,
                                      const std::vector<std::string>& tags) {
  need_channels("fit_sphere");
  const double r0 = clamp_radius(radius);  // 0: a point
  Place place = find_place(label, centre, r0, fit_within(label, centre, within));
  if (place.lies.empty()) return {};
  if (place.radius > 0.0) {
    (void)insert_sphere(label, place.at, place.radius, key, tags, &place.fit);
  } else {
    (void)insert_point(label, place.at, key, tags);
  }
  return place.lies;
}

std::vector<std::vector<Label>> EcHnsw::fit_points(const std::vector<Label>& labels, const std::vector<Vec>& centres,
                                                   const std::vector<std::vector<Label>>& withins, const std::vector<std::uint64_t>& keys,
                                                   const std::vector<std::vector<std::string>>& tags, unsigned threads) {
  need_channels("fit_points");
  const std::size_t n = labels.size();
  if (centres.size() != n || withins.size() != n || keys.size() != n || (!tags.empty() && tags.size() != n)) {
    throw std::invalid_argument("fit_points needs one centre, one list of spheres and one key for each label");
  }
  std::vector<std::vector<std::uint32_t>> in(n);
  {
    std::unordered_set<Label> seen;
    seen.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
      in[i] = fit_within(labels[i], centres[i], withins[i]);
      if (!seen.insert(labels[i]).second) throw std::invalid_argument("label already present in the index");
    }
  }
  if (!metric_->concurrent()) threads = 1;
  std::vector<std::vector<Label>> out(n);
  // A point lies where the spheres are and holds nothing, so where one goes does not depend on the others, but for two that
  // would go on one spot: each part's points look for their places on the threads, and one that found the spot of a point of
  // its part before it looks again once that is in.
  constexpr std::size_t kPart = 256;
  const double eps = 1e-9 * space_.manifold.diameter();
  std::vector<Place> places;
  std::vector<std::size_t> order;
  std::vector<std::uint8_t> taken;
  for (std::size_t first = 0; first < n; first += kPart) {
    const std::size_t count = std::min(kPart, n - first);
    places.assign(count, Place{});
    parallel_for(count, threads, [&](std::size_t i) { places[i] = find_place(labels[first + i], centres[first + i], 0.0, in[first + i]); });
    // By their first number, two on one spot are near each other.
    order.clear();
    for (std::size_t i = 0; i < count; ++i) {
      if (!places[i].lies.empty()) order.push_back(i);
    }
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
      return places[a].at[0] < places[b].at[0] || (places[a].at[0] == places[b].at[0] && a < b);
    });
    taken.assign(count, 0);
    for (std::size_t a = 0; a < order.size(); ++a) {
      for (std::size_t b = a + 1; b < order.size() && places[order[b]].at[0] - places[order[a]].at[0] <= eps; ++b) {
        if (between(space_.manifold, places[order[a]].at.data(), places[order[b]].at.data(), dim_) <= eps) {
          taken[std::max(order[a], order[b])] = 1;
        }
      }
    }
    std::vector<Label> new_labels;
    std::vector<Vec> new_places;
    std::vector<std::uint64_t> new_keys;
    std::vector<std::vector<std::uint32_t>> new_holders;
    for (std::size_t i = 0; i < count; ++i) {
      if (places[i].lies.empty() || taken[i] != 0) continue;
      out[first + i] = std::move(places[i].lies);
      new_labels.push_back(labels[first + i]);
      new_places.push_back(std::move(places[i].at));
      new_keys.push_back(keys[first + i]);
      new_holders.push_back(std::move(places[i].fit.holders));
    }
    if (!new_labels.empty()) (void)insert_batch(new_labels, new_places, new_keys, &new_holders, threads);
    if (!tags.empty()) {
      for (std::size_t i = 0; i < count; ++i) {
        if (out[first + i].empty()) continue;
        for (const std::string& tag : tags[first + i]) add_tag(labels[first + i], tag);
      }
    }
    for (std::size_t i = 0; i < count; ++i) {
      if (taken[i] == 0) continue;
      const std::size_t at = first + i;
      out[at] = fit_sphere(labels[at], centres[at], 0.0, withins[at], keys[at], tags.empty() ? std::vector<std::string>{} : tags[at]);
    }
  }
  return out;
}

void EcHnsw::meet_new(std::uint32_t x) {
  const Grade grade = grade_at(x);
  const std::vector<std::uint32_t> holders = holders_of(x);
  put_inside(x, holders);
  switch (grade) {
    case Grade::Point: {
      // The circles it lies on, in the order they were made.
      for (const std::uint32_t c : circle_ids_) {
        if (!dead(c) && on_circle(c, row(x))) link_meet(x, c, Meet::On);
      }
      break;
    }
    case Grade::Pair: {
      const Shape& sh = shapes_.at(x);
      for (const std::uint32_t p : sh) link_meet(p, x, Meet::End);
      // The circles both ends lie on: those the first end is on that hold the second.
      Vec a, b;
      pair_ends(x, a, b);
      for (const MeetRef& m : std::vector<MeetRef>(meet_list(sh.through[0]))) {
        if (m.how != Meet::On || grade_at(m.id) != Grade::Circle) continue;
        if (on_circle(m.id, a.data()) && on_circle(m.id, b.data())) link_meet(x, m.id, Meet::On);
      }
      break;
    }
    case Grade::Circle: {
      std::vector<std::uint32_t> on;
      for (std::uint32_t p = 0; p < count_; ++p) {
        if (!dead(p) && grade_at(p) == Grade::Point && on_circle(x, row(p))) on.push_back(p);
      }
      for (const std::uint32_t p : on) link_meet(p, x, Meet::On);
      // The pairs whose ends are both on it.
      Vec a, b;
      for (const std::uint32_t p : on) {
        for (const MeetRef& m : std::vector<MeetRef>(meet_list(p))) {
          if (m.how != Meet::End || grade_at(m.id) != Grade::Pair) continue;
          pair_ends(m.id, a, b);
          if (on_circle(x, a.data()) && on_circle(x, b.data())) link_meet(m.id, x, Meet::On);
        }
      }
      break;
    }
    default: {
      std::vector<Cand> met;
      std::uint32_t start = kNone;
      gather_inside(x, holders, &met, &start);
      cross_new(x, start, std::move(met));
      break;
    }
  }
}

void EcHnsw::unmeet(std::uint32_t x, bool keep_ends) {
  if (grade_at(x) == Grade::Sphere) {
    // What x held directly goes to the spheres that held x, unless it lies in a sphere inside them.
    const std::vector<std::uint32_t> above = holders_linked(x);
    std::vector<std::uint32_t> below;
    for (const MeetRef& m : meet_list(x)) {
      if (m.how == Meet::Holds || m.how == Meet::Through) below.push_back(m.id);
    }
    for (const std::uint32_t y : below) {
      unlink_meet(y, x);
      const std::vector<std::uint32_t> rest = holders_linked(y);
      std::vector<std::uint32_t> add;
      for (const std::uint32_t h : above) {
        if (std::none_of(rest.begin(), rest.end(), [&](std::uint32_t d) { return ball_holds(h, d, nullptr); })) add.push_back(h);
      }
      if (!add.empty()) {
        put_inside(y, add);
      } else if (rest.empty()) {
        put_inside(y, {});  // held by nothing now: back at the top
      }
    }
  }
  for (const MeetRef& m : std::vector<MeetRef>(meet_list(x))) {
    if (!keep_ends || m.how != Meet::End) unlink_meet(x, m.id);
  }
  roots_.erase(x);
  free_.erase(x);
}

void EcHnsw::rebuild_roots() {
  roots_.clear();
  free_.clear();
  for (std::uint32_t id = 0; id < count_; ++id) {
    trim_now();
    if (dead(id) || !holders_linked(id).empty()) continue;
    (grade_at(id) == Grade::Sphere ? roots_ : free_).add(id);
  }
}

Grade EcHnsw::grade_of(Label label) const {
  if (!params_.channels) return Grade::None;
  const auto it = by_label_.find(label);
  return it == by_label_.end() ? Grade::None : grade_at(it->second);
}

std::vector<Label> EcHnsw::meets(Label label, Meet how) const {
  need_channels("meets");
  std::vector<Label> out;
  for (const MeetRef& m : meet_list(node_of(label))) {
    if (m.how == how) out.push_back(node(m.id).label);
  }
  std::sort(out.begin(), out.end());
  return out;
}

std::vector<Hit> EcHnsw::over(Label label) const {
  need_channels("over");
  std::vector<Hit> out;
  WalkMarks& marks = walk_marks();
  marks.start(count_);
  std::vector<std::uint32_t> stack = holders_linked(node_of(label));
  while (!stack.empty()) {
    const std::uint32_t s = stack.back();
    stack.pop_back();
    if ((marks.get(s) & kWalked) != 0) continue;
    marks.set(s, kWalked);
    out.push_back(Hit{node(s).label, node(s).radius});
    for (const std::uint32_t h : holders_linked(s)) stack.push_back(h);
  }
  std::sort(out.begin(), out.end(), hit_less);
  return out;
}

std::vector<Hit> EcHnsw::under(Label label) const {
  need_channels("under");
  const std::uint32_t s = node_of(label);
  std::vector<Hit> out;
  if (grade_at(s) != Grade::Sphere) return out;
  std::vector<std::uint32_t> found;
  WalkMarks& marks = walk_marks();
  marks.start(count_);
  marks.set(s, kWalked);
  std::vector<std::uint32_t> stack{s};
  while (!stack.empty()) {
    const std::uint32_t t = stack.back();
    stack.pop_back();
    for (const MeetRef& m : meet_list(t)) {
      if ((m.how != Meet::Holds && m.how != Meet::Through) || (marks.get(m.id) & kWalked) != 0) continue;
      marks.set(m.id, kWalked);
      found.push_back(m.id);
      if (grade_at(m.id) == Grade::Sphere) stack.push_back(m.id);
    }
  }
  std::vector<double> d;
  geodesic_batch(row(s), found, d);
  out.reserve(found.size());
  for (std::size_t i = 0; i < found.size(); ++i) out.push_back(Hit{node(found[i]).label, d[i]});
  std::sort(out.begin(), out.end(), hit_less);
  return out;
}

namespace {

std::size_t channel_index(Grade grade) {
  if (grade == Grade::None || static_cast<int>(grade) > 4) throw std::invalid_argument("a grade is 1 (point), 2 (pair), 3 (circle) or 4 (sphere)");
  return static_cast<std::size_t>(grade);
}

}  // namespace

std::vector<Hit> EcHnsw::search_grade(const Vec& q, Grade grade, std::size_t k, std::size_t ef) const {
  need_channels("search_grade");
  const std::size_t ch = channel_index(grade);
  if (q.size() != space_.manifold.dim) throw std::invalid_argument("query dimension does not match the space");
  if (clive_[ch] == 0 || k == 0) return {};
  const std::size_t width = std::max(ef == 0 ? params_.ef_search : ef, k);
  std::vector<Hit> hits = search_in(q, static_cast<int>(ch), k, width, nullptr);
  if (hits.size() > k) hits.resize(k);
  return hits;
}

std::vector<Hit> EcHnsw::search_across(const Vec& q, Grade from, Grade to, std::size_t k, std::size_t ef) const {
  need_channels("search_across");
  const std::size_t want = channel_index(to);
  const std::vector<Hit> near = search_grade(q, from, ef == 0 ? params_.ef_search : ef, ef);
  std::vector<std::uint32_t> ids;
  std::unordered_set<std::uint32_t> seen;
  for (const Hit& h : near) {
    for (const MeetRef& m : meet_list(by_label_.at(h.label))) {
      if (static_cast<std::size_t>(grade_byte(m.id)) == want && seen.insert(m.id).second) ids.push_back(m.id);
    }
  }
  const Vec unit = normalize(q);
  std::vector<double> d;
  geodesic_batch(unit.data(), ids, d);
  std::vector<Hit> out;
  out.reserve(ids.size());
  for (std::size_t i = 0; i < ids.size(); ++i) out.push_back(Hit{node(ids[i]).label, d[i]});
  std::sort(out.begin(), out.end(), hit_less);
  if (out.size() > k) out.resize(k);
  return out;
}

Label EcHnsw::level_up(Label label) const {
  need_channels("level_up");
  const std::uint32_t id = node_of(label);
  const int ch = channel_of(id);
  const int level = node(id).level;
  if (level >= top_[static_cast<std::size_t>(ch)]) return label;
  const RouteState up = descend_in(Vec(row(id), row(id) + dim_), level + 1, nullptr, ch);
  return up.candidates.front().label;
}

std::vector<Label> EcHnsw::level_down(Label label) const {
  need_channels("level_down");
  const std::uint32_t id = node_of(label);
  const int level = node(id).level;
  std::vector<Label> out;
  if (level == 0) return out;
  for (const std::uint32_t other : links_of(id, level - 1)) {
    if (!dead(other)) out.push_back(node(other).label);
  }
  return out;
}

// --- the records of a saved index --------------------------------------------------------
namespace {

void put_tags(spacefile::Out& p, const std::vector<std::uint32_t>& tags) {
  p.u32(static_cast<std::uint32_t>(tags.size()));
  for (const std::uint32_t t : tags) p.u32(t);
}

[[noreturn]] void bad_record(const std::string& what) { throw std::runtime_error("the saved index does not fit: " + what); }

}  // namespace

bool EcHnsw::save_records(spacefile::Writer& out, bool full) {
  full = full || renumbered_;
  spacefile::Out p;
  // A node's grade, its shape (a pair, a circle) and what it meets.
  const auto grade_record = [&](std::uint32_t id) {
    spacefile::Out g;
    g.u32(id);
    g.u8(grade_byte(id));
    const auto shape = shapes_.find(id);
    g.u8(shape == shapes_.end() ? 0 : 1);
    if (shape != shapes_.end()) {
      const Shape& sh = shape->second;
      g.u32(sh.points);
      for (const std::uint32_t t : sh) g.u32(t);
      // Three vectors: a pair's two ends (none while it reads its points' rows) and nothing;
      // a circle's u, v and foot.
      const std::size_t parts = sh.geo.size() / dim_;
      for (std::size_t k = 0; k < 3; ++k) {
        g.u32(k < parts ? static_cast<std::uint32_t>(dim_) : 0);
        for (std::size_t i = 0; k < parts && i < dim_; ++i) g.f64(sh.geo[k * dim_ + i]);
      }
      g.f64(sh.radius);
    }
    g.u32(static_cast<std::uint32_t>(meet_list(id).size()));
    for (const MeetRef& m : meet_list(id)) {
      g.u32(m.id);
      g.u8(static_cast<std::uint8_t>(m.how));
    }
    return out.record(spacefile::kGrade, g);
  };
  // The lists of layers 0 .. level: their number, then each one's length and ids.
  const auto put_lists = [&](std::uint32_t id) {
    const int level = node(id).level;
    p.u32(static_cast<std::uint32_t>(level + 1));
    for (int l = 0; l <= level; ++l) {
      std::size_t count = 0;
      const std::uint32_t* list = links(id, l, &count);
      p.u32(static_cast<std::uint32_t>(count));
      for (std::size_t j = 0; j < count; ++j) p.u32(list[j]);
    }
  };
  const auto node_record = [&](std::uint32_t id) {
    const Node& n = node(id);
    p.clear();
    p.u32(id);
    p.u64(n.label);
    p.i32(n.level);
    p.u8(dead(id) ? 1 : 0);
    p.f64(n.radius);
    put_tags(p, n.tags);
    p.u32(static_cast<std::uint32_t>(dim_));
    const double* point = row(id);
    for (std::size_t i = 0; i < dim_; ++i) p.f64(point[i]);
    put_lists(id);
    return out.record(spacefile::kNode, p) && (!params_.channels || grade_record(id));
  };
  bool ok = true;
  // Tag names first: the nodes after them refer to their ids. A record holds at most 4096
  // of them or about 1 MiB, so that a load holds little more than one record at a time.
  for (std::size_t from = full ? 0 : saved_tags_; ok && from < tag_names_.size();) {
    std::size_t to = from;
    std::size_t bytes = 0;
    while (to < tag_names_.size() && to - from < 4096 && bytes < (1u << 20)) bytes += 4 + tag_names_[to++].size();
    p.clear();
    p.u32(static_cast<std::uint32_t>(from));
    p.u32(static_cast<std::uint32_t>(to - from));
    for (std::size_t t = from; t < to; ++t) p.str(tag_names_[t]);
    ok = out.record(spacefile::kTags, p);
    from = to;
  }
  const std::size_t nodes_from = full ? 0 : saved_nodes_;
  for (std::size_t id = nodes_from; ok && id < count_; ++id) {
    trim_now();
    ok = node_record(static_cast<std::uint32_t>(id));
  }
  if (!full) {
    std::vector<std::uint32_t> changed = dirty_list_;
    std::sort(changed.begin(), changed.end());
    for (std::size_t i = 0; ok && i < changed.size(); ++i) {
      trim_now();
      const std::uint32_t id = changed[i];
      const std::uint8_t what = dirty_bits(id);
      const Node& n = node(id);
      if ((what & kDirtyNode) != 0) {
        ok = node_record(id);
        continue;
      }
      if ((what & kDirtyLinks) != 0) {
        p.clear();
        p.u32(id);
        put_lists(id);
        ok = out.record(spacefile::kLinks, p);
      }
      if (ok && (what & kDirtyMeta) != 0) {
        p.clear();
        p.u32(id);
        p.u8(dead(id) ? 1 : 0);
        p.f64(n.radius);
        put_tags(p, n.tags);
        ok = out.record(spacefile::kMeta, p);
      }
      if (ok && (what & kDirtyMeets) != 0) ok = grade_record(id);
    }
  }
  // The edges: those made and removed since the last save, in order; or all of them (after a
  // mark that clears the edges the file holds, when the file keeps its older records). At most
  // 65,536 to a record, written as they are gathered.
  std::vector<EdgeOp> part;
  const auto flush = [&] {
    if (!ok || part.empty()) return;
    p.clear();
    p.u32(static_cast<std::uint32_t>(part.size()));
    for (const EdgeOp& op : part) {
      p.u32(op.from);
      p.u32(op.to);
      p.u32(op.tag);
      p.u8(op.removed ? 1 : 0);
    }
    ok = out.record(spacefile::kEdges, p);
    part.clear();
  };
  const auto add = [&](const EdgeOp& op) {
    part.push_back(op);
    if (part.size() == 65536) flush();
  };
  if (full || edges_whole_) {
    if (!full) {
      // The clearing mark: no edge, flag 2.
      p.clear();
      p.u32(1);
      p.u32(0);
      p.u32(0);
      p.u32(0);
      p.u8(2);
      ok = ok && out.record(spacefile::kEdges, p);
    }
    // Every edge, in an order that keeps each entry's edges out and its edges in as they were
    // made, so that a load gives both back in that order: an edge is written once it is the
    // first left of its start's edges out and the first left of its end's edges in. The order
    // the edges were made is one such order, so one of them always is.
    // An entry is on `ready` once for each time its first edge left out becomes the first left
    // into its end as well: when the entry's own edge before it is written, or when the edge
    // before it into its end is; so it is never on it twice.
    std::vector<std::uint32_t> out_at(count_, 0);
    std::vector<std::uint32_t> in_at(count_, 0);
    std::vector<std::uint32_t> ready;
    // Whether the first edge left out of `from` goes to `to` with `tag`.
    const auto first_out = [&](std::uint32_t from, std::uint32_t to, std::uint32_t tag) {
      const auto& outs = out_list(from);
      return out_at[from] < outs.size() && outs[out_at[from]].other == to && outs[out_at[from]].tag == tag;
    };
    // Whether the first edge left into `to` comes from `from` with `tag`.
    const auto first_in = [&](std::uint32_t to, std::uint32_t from, std::uint32_t tag) {
      const auto& ins = in_list(to);
      return in_at[to] < ins.size() && ins[in_at[to]].other == from && ins[in_at[to]].tag == tag;
    };
    for (std::uint32_t id = 0; id < count_; ++id) {
      trim_now();
      const auto& outs = out_list(id);
      if (!outs.empty() && first_in(outs[0].other, id, outs[0].tag)) ready.push_back(id);
    }
    while (ok && !ready.empty()) {
      trim_now();
      const std::uint32_t from = ready.back();
      ready.pop_back();
      const EdgeRef e = out_list(from)[out_at[from]];
      add(EdgeOp{from, e.other, e.tag, false});
      ++out_at[from];
      ++in_at[e.other];
      // The next edge out of `from`, if it is first into its end too.
      const auto& outs = out_list(from);
      const bool next_out = out_at[from] < outs.size() && first_in(outs[out_at[from]].other, from, outs[out_at[from]].tag);
      if (next_out) ready.push_back(from);
      // The next edge into the end, if it is first out of its start too (and not the edge just
      // put on `ready` as the next out of `from`).
      const auto& ins = in_list(e.other);
      if (in_at[e.other] < ins.size()) {
        const EdgeRef& g = ins[in_at[e.other]];
        const bool same = next_out && g.other == from && outs[out_at[from]].other == e.other && outs[out_at[from]].tag == g.tag;
        if (!same && first_out(g.other, e.other, g.tag)) ready.push_back(g.other);
      }
    }
  } else {
    for (const EdgeOp& op : edge_journal_) add(op);
  }
  flush();
  if (ok) {
    p.clear();
    p.u32(static_cast<std::uint32_t>(count_));
    p.u32(entry_[0]);
    p.i32(max_level_);
    p.u64(live_);
    p.u64(tombstones_);
    for (const std::uint64_t word : rng_.state()) p.u64(word);
    p.u32(static_cast<std::uint32_t>(tag_names_.size()));
    ok = out.record(spacefile::kState, p);
  }
  if (ok && params_.channels) {
    p.clear();
    for (std::size_t ch = 0; ch < kChannels; ++ch) {
      p.u32(entry_[ch]);
      p.i32(top_[ch]);
    }
    ok = out.record(spacefile::kChannels, p);
  }
  clear_dirty();
  edge_journal_.clear();
  edges_whole_ = false;
  saved_nodes_ = count_;
  saved_tags_ = tag_names_.size();
  renumbered_ = !ok;  // after a failed write the file is not what the index knows: write it whole next time
  return ok;
}

void EcHnsw::load_record(std::uint8_t type, spacefile::In& in) {
  trim_now();
  const auto read_tags = [&](std::vector<std::uint32_t>& tags) {
    const std::uint32_t n = in.u32();
    if (n > in.left() / 4) bad_record("a tag list runs past its record");
    tags.resize(n);
    for (std::uint32_t i = 0; i < n; ++i) {
      tags[i] = in.u32();
      if (tags[i] >= tag_names_.size()) bad_record("a tag id out of range");
      if (i > 0 && tags[i] <= tags[i - 1]) bad_record("tag ids out of order");
    }
  };
  // The lists of layers 0 .. level, into `first` (layer 0) and `upper`.
  std::vector<std::uint32_t> first;
  const auto read_lists = [&](std::vector<std::vector<std::uint32_t>>& upper, int level) {
    const std::uint32_t layers = in.u32();
    if (static_cast<std::int64_t>(layers) != static_cast<std::int64_t>(level) + 1) bad_record("the layer count is not the level + 1");
    upper.assign(layers - 1, {});
    for (std::uint32_t l = 0; l < layers; ++l) {
      const std::uint32_t n = in.u32();
      if (n > in.left() / 4) bad_record("a list of links runs past its record");
      // Layer 0 is kept in M_max0 places a node; check_invariants would refuse a longer list.
      if (l == 0 && n > params_.M_max0) bad_record("degree cap exceeded on layer 0");
      std::vector<std::uint32_t>& list = l == 0 ? first : upper[l - 1];
      list.resize(n);
      for (std::uint32_t i = 0; i < n; ++i) list[i] = in.u32();
    }
  };
  const auto read_radius = [&]() {
    const double r = in.f64();
    if (!(r >= 0.0) || !std::isfinite(r) || r > space_.manifold.diameter()) bad_record("a radius out of range");
    return r;
  };
  const auto existing = [&]() {
    const std::uint32_t id = in.u32();
    if (id >= count_) bad_record("a change to an entry that does not exist");
    return id;
  };
  switch (type) {
    case spacefile::kEdges: {
      const std::uint32_t n = in.u32();
      if (n > in.left() / 13) bad_record("a list of edges runs past its record");
      for (std::uint32_t i = 0; i < n; ++i) {
        EdgeOp op;
        op.from = in.u32();
        op.to = in.u32();
        op.tag = in.u32();
        const std::uint8_t removed = in.u8();
        if (removed == 2 && op.from == 0 && op.to == 0 && op.tag == 0) {
          // The mark that clears every edge loaded so far: the whole list follows.
          for (std::uint32_t id = 0; id < count_; ++id) {
            trim_now();
            if (!out_list(id).empty()) out_list_w(id).clear();
            if (!in_list(id).empty()) in_list_w(id).clear();
          }
          edge_count_ = 0;
          forget_tag_edges();
          continue;
        }
        if (op.from >= count_ || op.to >= count_ || op.from == op.to) bad_record("an edge between entries that do not exist");
        if (op.tag >= tag_names_.size()) bad_record("an edge with a tag that does not exist");
        if (removed > 1) bad_record("a flag out of range");
        op.removed = removed == 1;
        apply_edge(op);
      }
      break;
    }
    case spacefile::kTags: {
      const std::uint32_t first = in.u32();
      const std::uint32_t count = in.u32();
      if (first != tag_names_.size()) bad_record("tag ids out of order");
      for (std::uint32_t i = 0; i < count; ++i) {
        std::string name = in.str();
        if (!tag_ids_.emplace(name, static_cast<std::uint32_t>(tag_names_.size())).second) bad_record("a tag named twice");
        tag_names_.push_back(std::move(name));
      }
      break;
    }
    case spacefile::kNode: {
      const std::uint32_t id = in.u32();
      if (id > count_ || id >= kNone - 1) bad_record("an entry out of order");
      Node fresh;
      fresh.label = in.u64();
      fresh.level = in.i32();
      if (fresh.level < 0 || fresh.level > params_.max_level) bad_record("a level out of range");
      const std::uint8_t deleted = in.u8();
      if (deleted > 1) bad_record("a flag out of range");
      fresh.radius = read_radius();
      read_tags(fresh.tags);
      const std::uint32_t dim = in.u32();
      if (dim != space_.manifold.dim) bad_record("a vector of the wrong dimension");
      Vec point(dim);
      for (double& x : point) {
        x = in.f64();
        if (!std::isfinite(x)) bad_record("a coordinate that is not finite");
      }
      read_lists(fresh.upper, fresh.level);
      if (id < count_) {  // a later version of the entry
        const Node& old = node(id);
        if (old.label != fresh.label) bad_record("an entry changed its label");
        if (dead(id) && deleted == 0) bad_record("a removed entry came back");
        if (!dead(id)) by_label_.erase(old.label);
        node_w(id) = std::move(fresh);
        std::copy(point.begin(), point.end(), row(id));
        set_omega(id, 1.0);
      } else {
        const int level = fresh.level;
        (void)add_node(fresh.label, point, 1.0, level);
        node_w(id) = std::move(fresh);
      }
      set_dead(id, deleted);
      set_links(id, 0, first.data(), first.size());
      if (!dead(id) && !by_label_.emplace(node(id).label, id).second) bad_record("a label used twice");
      break;
    }
    case spacefile::kLinks: {
      const std::uint32_t id = existing();
      std::vector<std::vector<std::uint32_t>> upper;
      read_lists(upper, node(id).level);
      node_w(id).upper = std::move(upper);
      set_links(id, 0, first.data(), first.size());
      break;
    }
    case spacefile::kMeta: {
      const std::uint32_t id = existing();
      const std::uint8_t deleted = in.u8();
      if (deleted > 1) bad_record("a flag out of range");
      Node& nd = node_w(id);
      if (dead(id) && deleted == 0) bad_record("a removed entry came back");
      if (!dead(id) && deleted == 1) by_label_.erase(nd.label);
      set_dead(id, deleted);
      nd.radius = read_radius();
      read_tags(nd.tags);
      break;
    }
    case spacefile::kState: {
      if (in.u32() != count_) bad_record("the state counts another number of entries");
      entry_[0] = in.u32();
      max_level_ = in.i32();
      top_[0] = params_.channels ? -1 : max_level_;
      live_ = static_cast<std::size_t>(in.u64());
      tombstones_ = static_cast<std::size_t>(in.u64());
      std::array<std::uint64_t, 4> state{};
      for (std::uint64_t& word : state) word = in.u64();
      rng_.set_state(state);
      if (in.u32() != tag_names_.size()) bad_record("the state counts another number of tags");
      break;
    }
    case spacefile::kGrade: {
      if (!params_.channels) bad_record("a space with channels, loaded into one without");
      const std::uint32_t id = existing();
      const std::uint8_t g = in.u8();
      if (g < 1 || g > 4) bad_record("a grade out of range");
      set_grade(id, g);
      const std::uint8_t has_shape = in.u8();
      if (has_shape > 1) bad_record("a flag out of range");
      shapes_.erase(id);
      if (has_shape == 1) {
        Shape sh;
        const std::uint32_t n = in.u32();
        if (n > 3) bad_record("a shape made from more than three points");
        for (std::uint32_t i = 0; i < n; ++i) {
          const std::uint32_t t = in.u32();
          if (t >= count_) bad_record("a shape made from an entry that does not exist");
          sh.through[sh.points++] = t;
        }
        std::size_t parts = 0;
        for (std::size_t k = 0; k < 3; ++k) {
          const std::uint32_t d = in.u32();
          if (d != dim_ && d != 0) bad_record("a vector of the wrong dimension");
          if (d != 0 && parts != k) bad_record("a shape's vectors out of order");
          if (d != 0) ++parts;
          for (std::uint32_t i = 0; i < d; ++i) {
            const double x = in.f64();
            if (!std::isfinite(x)) bad_record("a coordinate that is not finite");
            sh.geo.push_back(x);
          }
        }
        if (g == static_cast<std::uint8_t>(Grade::Pair) ? parts != 0 && parts != 2 : parts != 3) {
          bad_record("a shape without its geometry");
        }
        sh.radius = in.f64();
        if (!(sh.radius >= 0.0) || !std::isfinite(sh.radius)) bad_record("a radius out of range");
        shapes_.emplace(id, std::move(sh));
      }
      const std::uint32_t n = in.u32();
      if (n > in.left() / 5) bad_record("a list of meets runs past its record");
      std::vector<MeetRef> meets(n);
      for (MeetRef& m : meets) {
        m.id = in.u32();
        const std::uint8_t how = in.u8();
        if (how < 1 || how > 7) bad_record("a meet out of range");
        m.how = static_cast<Meet>(how);
      }
      meet_list_w(id) = std::move(meets);
      break;
    }
    case spacefile::kChannels: {
      if (!params_.channels) bad_record("a space with channels, loaded into one without");
      for (std::size_t ch = 0; ch < kChannels; ++ch) {
        entry_[ch] = in.u32();
        top_[ch] = in.i32();
      }
      break;
    }
    default:
      return;  // the records of the field and the directory are read by their owners
  }
  if (!in.done()) bad_record("a record longer than its contents");
}

void EcHnsw::finish_load() {
  for (std::uint32_t id = 0; id < count_; ++id) {
    trim_now();
    for (int l = 0; l <= node(id).level; ++l) {
      std::size_t count = 0;
      const std::uint32_t* list = links(id, l, &count);
      for (std::size_t j = 0; j < count; ++j) {
        if (list[j] >= count_) bad_record("a link to an entry that does not exist");
      }
    }
  }
  clive_.fill(0);
  for (std::uint32_t id = 0; id < count_; ++id) {
    trim_now();
    if (dead(id)) continue;
    if (params_.channels && grade_byte(id) == 0) bad_record("an entry without its grade");
    ++clive_[static_cast<std::size_t>(channel_of(id))];
  }
  for (std::size_t ch = 0; ch < kChannels; ++ch) {
    if (clive_[ch] > 0 && (entry_[ch] == kNone || entry_[ch] >= count_)) bad_record("no entry point");
  }
  for (std::uint32_t id = 0; params_.channels && id < count_; ++id) {
    for (const MeetRef& m : meet_list(id)) {
      if (m.id >= count_) bad_record("a meet with an entry that does not exist");
    }
  }
  std::string why;
  if (!check_invariants(&why)) bad_record(why);
  if (params_.channels) rebuild_roots();
  for (std::uint32_t id = 0; id < count_; ++id) set_omega(id, omega_at(id));
  cap_ids_.clear();
  circle_ids_.clear();
  for (std::uint32_t i = 0; i < count_; ++i) {
    if (node(i).radius > 0.0) cap_ids_.push_back(i);
    if (params_.channels && grade_byte(i) == static_cast<std::uint8_t>(Grade::Circle)) circle_ids_.push_back(i);
  }
  rebuild_tag_members();
  clear_dirty();
  saved_nodes_ = count_;
  saved_tags_ = tag_names_.size();
  renumbered_ = false;
}

std::uint64_t EcHnsw::label_digest() const {
  std::uint64_t sum = 0;
  for (std::uint32_t id = 0; id < count_; ++id) {
    if (!dead(id)) sum += Rng::mix(node(id).label, 0);
  }
  return sum;
}

std::uint64_t EcHnsw::memory_bytes() const {
  // The spans in memory, and a slot for each span.
  std::uint64_t bytes = sizeof(*this) + slots_.capacity() * sizeof(std::unique_ptr<Slot>) + slots_.size() * sizeof(Slot);
  for (const auto& slot : slots_) {
    const Span* s = slot->span.load(std::memory_order_acquire);
    if (s != nullptr) bytes += span_bytes(*s);
  }
  // An unordered_map: one pointer per bucket, one allocated node (next pointer and the pair) per entry.
  bytes += by_label_.bucket_count() * sizeof(void*) + by_label_.size() * (sizeof(void*) + sizeof(std::pair<const Label, std::uint32_t>));
  bytes += tag_ids_.bucket_count() * sizeof(void*);
  for (const std::string& name : tag_names_) bytes += 2 * (sizeof(std::string) + name.capacity()) + sizeof(void*) + sizeof(std::uint32_t);
  bytes += (cap_ids_.capacity() + circle_ids_.capacity()) * sizeof(std::uint32_t) + dirty_list_.capacity() * sizeof(std::uint32_t);
  bytes += tag_members_.capacity() * sizeof(std::vector<std::uint32_t>);
  for (const auto& members : tag_members_) bytes += members.capacity() * sizeof(std::uint32_t);
  bytes += shapes_.bucket_count() * sizeof(void*);
  for (const auto& [id, shape] : shapes_) {
    bytes += sizeof(void*) + sizeof(std::pair<const std::uint32_t, Shape>) + shape.geo.capacity() * sizeof(double);
  }
  bytes += (roots_.ids.capacity() + roots_.at.capacity() + free_.ids.capacity() + free_.at.capacity()) * sizeof(std::uint32_t);
  bytes += edge_journal_.capacity() * sizeof(EdgeOp);
  bytes += tag_edges_.capacity() * sizeof(std::vector<EdgeEnds>);
  for (const auto& edges : tag_edges_) bytes += edges.capacity() * sizeof(EdgeEnds);
  return bytes;
}

}  // namespace conforma
