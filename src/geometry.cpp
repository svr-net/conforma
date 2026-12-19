#include "conforma/geometry.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <exception>
#include <functional>
#include <queue>
#include <stdexcept>
#include <thread>
#include <unordered_set>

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

// Each kernel below is offered to the manifold's backend first (math::offer_map, offer_grid,
// offer_sum); else the CPU runs the same item in the compiled loops of math.hpp.
template <class F>
void run_map(const math::Backend* backend, const conforma_math_kernel& k, double* out, F&& f) {
  math::offer_map(backend, k, out, f);
}

template <class F>
void run_grid(const math::Backend* backend, const conforma_math_kernel& k, double* out, F&& f) {
  math::offer_grid(backend, k, out, f);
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
  run_grid(backend, k, out, [u, rows, s](std::size_t r, std::size_t, std::size_t i) {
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

/// The angles (scale 1) or the geodesic distances (scale 1/sqrt(kappa)) from u to rows[r],
/// r < count, into out:
///  1. one SUM kernel over the rows: d[r] = <rows[r], u>, in the order of `dot`;
///  2. one MAP kernel: scale * acos(clip(|d[r]|)) (elliptic) or scale * acos(clip(d[r]));
///  3. for the pairs whose cosine is above kNearCos, the chord: per sign s, one SUM_SQRT
///     kernel of (u - s rows[r])^2 and one MAP kernel of the chord's angle.
void measure(const Manifold& m, const double* u, std::size_t n, const double* const* rows, std::size_t count,
             double scale, double* out) {
  if (count == 0) return;
  const math::Backend* backend = m.backend;
  const bool elliptic = m.model == Model::Elliptic;
  Scratch<double> d(count);
  {
    static constexpr std::uint8_t code[] = {kIn, 0, kIn, 1, CONFORMA_MATH_MUL};
    const conforma_math_input in[] = {{CONFORMA_MATH_BY_ROW, nullptr, rows}, {CONFORMA_MATH_VECTOR, u, nullptr}};
    const conforma_math_kernel k{CONFORMA_MATH_SUM, code, sizeof code, in, 2, nullptr, 0, n, count, 1};
    run_grid(backend, k, d.data(), [rows, u](std::size_t r, std::size_t, std::size_t i) { return rows[r][i] * u[i]; });
  }
  {
    static constexpr std::uint8_t elliptic_code[] = {kSc, 0, kIn, 0, CONFORMA_MATH_ABS, CONFORMA_MATH_ACOS, CONFORMA_MATH_MUL};
    static constexpr std::uint8_t spherical_code[] = {kSc, 0, kIn, 0, CONFORMA_MATH_ACOS, CONFORMA_MATH_MUL};
    const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, d.data(), nullptr}};
    const double sc[] = {scale};
    const conforma_math_kernel k{CONFORMA_MATH_MAP, elliptic ? elliptic_code : spherical_code,
                                 elliptic ? sizeof elliptic_code : sizeof spherical_code, in, 1, sc, 1, count, 1, 1};
    const double* dots = d.data();
    if (elliptic) {
      run_map(backend, k, out, [dots, scale](std::size_t r) { return scale * math::acos_clip(std::fabs(dots[r])); });
    } else {
      run_map(backend, k, out, [dots, scale](std::size_t r) { return scale * math::acos_clip(dots[r]); });
    }
  }
  // The near pairs, by the sign of their cosine: s = +1, then s = -1.
  std::size_t near = 0;
  for (std::size_t r = 0; r < count; ++r) near += (d[r] > kNearCos || d[r] < -kNearCos) ? 1 : 0;
  if (near == 0) return;
  Scratch<std::size_t> which(near);
  Scratch<const double*> picked(near);
  Scratch<double> c(near);
  Scratch<double> angle(near);
  for (const double s : {1.0, -1.0}) {
    std::size_t k = 0;
    for (std::size_t r = 0; r < count; ++r) {
      if (s > 0.0 ? d[r] > kNearCos : d[r] < -kNearCos) {
        which[k] = r;
        picked[k++] = rows[r];
      }
    }
    if (k == 0) continue;
    chords(backend, u, n, picked.data(), k, s, c.data());
    chord_angles(backend, c.data(), k, scale, !elliptic && s < 0.0, angle.data());
    for (std::size_t j = 0; j < k; ++j) out[which[j]] = angle[j];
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
  measure(*this, u.data(), std::min(u.size(), v.size()), &row, 1, 1.0, &out);
  return out;
}

double Manifold::geodesic(const Vec& u, const Vec& v) const noexcept {
  const double* row = v.data();
  double out = 0.0;
  measure(*this, u.data(), std::min(u.size(), v.size()), &row, 1, 1.0 / std::sqrt(kappa), &out);
  return out;
}

void Manifold::geodesics(const Vec& u, const Vec* const* vs, std::size_t count, double* out) const {
  Scratch<const double*> rows(count);
  measure(*this, u.data(), rows_of(u, vs, count, rows.data()), rows.data(), count, 1.0 / std::sqrt(kappa), out);
}

void Manifold::angles(const Vec& u, const Vec* const* vs, std::size_t count, double* out) const {
  Scratch<const double*> rows(count);
  measure(*this, u.data(), rows_of(u, vs, count, rows.data()), rows.data(), count, 1.0, out);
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
  Scratch<double> g(count);
  m.geodesics(u, vs, count, g.data());
  // (Omega(u) + Omega(v_r)) / 2 * d_E(u, v_r): one map kernel.
  static constexpr std::uint8_t code[] = {kSc, 0, kSc, 1, kIn, 0, CONFORMA_MATH_ADD, CONFORMA_MATH_MUL, kIn, 1, CONFORMA_MATH_MUL};
  const conforma_math_input in[] = {{CONFORMA_MATH_VECTOR, omegas, nullptr}, {CONFORMA_MATH_VECTOR, g.data(), nullptr}};
  const double sc[] = {0.5, omega_u};
  const conforma_math_kernel k{CONFORMA_MATH_MAP, code, sizeof code, in, 2, sc, 2, count, 1, 1};
  const double* gg = g.data();
  run_map(m.backend, k, out, [omegas, gg, omega_u](std::size_t r) { return 0.5 * (omega_u + omegas[r]) * gg[r]; });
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

std::vector<std::uint32_t> prune_neighbors(const Manifold& m, const IDistanceMetric& metric,
                                           const PruneParams& params, const Vec& q, double omega_q,
                                           std::vector<PruneCandidate> candidates, std::size_t cap,
                                           std::vector<std::uint32_t>* pruned_out) {
  std::sort(candidates.begin(), candidates.end(), [](const PruneCandidate& a, const PruneCandidate& b) {
    return a.dist < b.dist || (a.dist == b.dist && a.id < b.id);
  });
  std::vector<const PruneCandidate*> kept;
  std::vector<const PruneCandidate*> pruned;
  const PruneCandidate* previous = nullptr;
  for (const auto& e : candidates) {
    // The same id carries the same distance, so duplicates are adjacent.
    if (previous != nullptr && previous->id == e.id) continue;
    previous = &e;
    if (kept.size() >= cap) break;
    const double tau = params.gamma * (omega_q / e.omega);
    bool keep = true;
    // The distances from e to the kept, a tile of them at a time (one batch of kernels each):
    // the first kept that makes e redundant ends the walk, so few are computed for nothing.
    constexpr std::size_t kChunk = math::kGridTile;
    const Vec* points[kChunk];
    double omegas[kChunk];
    double d_er[kChunk];
    for (std::size_t j0 = 0; keep && j0 < kept.size(); j0 += kChunk) {
      const std::size_t chunk = std::min(kChunk, kept.size() - j0);
      for (std::size_t j = 0; j < chunk; ++j) {
        points[j] = kept[j0 + j]->v;
        omegas[j] = kept[j0 + j]->omega;
      }
      metric.distances_cached(*e.v, e.omega, points, omegas, chunk, d_er);
      for (std::size_t j = 0; j < chunk; ++j) {
        const PruneCandidate* r = kept[j0 + j];
        if (d_er[j] < tau * e.dist) {
          keep = false;  // conformal diversity: e is redundant next to r
          break;
        }
        if (params.theta_min > 0.0) {
          const double separation = params.mode == PruneAngleMode::PointSeparation
                                        ? m.angle(*e.v, *r->v)
                                        : m.vertex_angle(*e.v, q, *r->v);
          if (separation < params.theta_min) {
            keep = false;  // angular redundancy
            break;
          }
        }
      }
    }
    (keep ? kept : pruned).push_back(&e);
  }
  if (pruned_out != nullptr) {
    pruned_out->clear();
    for (const PruneCandidate* e : pruned) pruned_out->push_back(e->id);
  }
  if (params.backfill) {
    for (const PruneCandidate* e : pruned) {
      if (kept.size() >= cap) break;
      kept.push_back(e);
    }
  }
  std::vector<std::uint32_t> out;
  out.reserve(kept.size());
  for (const PruneCandidate* e : kept) out.push_back(e->id);
  return out;
}

// ---------------------------------------------------------------------------
// EcHnsw
// ---------------------------------------------------------------------------
struct EcHnsw::Node {
  Label label = 0;
  Vec v;
  double omega = 1.0;
  double radius = 0.0;                           // > 0: a cap of this geodesic radius
  int level = 0;
  bool deleted = false;
  std::vector<std::vector<std::uint32_t>> nbrs;  // one list per layer 0..level
  std::vector<std::uint32_t> tags;               // tag ids, sorted
};

// The search state of one thread. Each search starts a new mark, so a mark left by a search
// of another index (or an earlier one of this) never counts as visited.
struct EcHnsw::Scratch {
  std::vector<std::uint32_t> stamp;
  std::uint32_t mark = 0;
  std::vector<std::uint32_t> ids;  // the batch a search hands to the metric: the nodes,
  std::vector<double> dists;       // their distances,
  std::vector<const Vec*> points;  // their points
  std::vector<double> omegas;      // and their Omega
  void begin(std::size_t n) {
    if (stamp.size() < n) stamp.resize(n, 0u);
    if (++mark == 0) {
      std::fill(stamp.begin(), stamp.end(), 0u);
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

namespace {
constexpr double kDegToRad = kPi / 180.0;
}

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
  metric_ = std::make_shared<MidpointConformalMetric>(&space_);
}

EcHnsw::~EcHnsw() = default;

void EcHnsw::set_field(const ConformalField& field) {
  space_.field = field;
  for (auto& node : nodes_) node.omega = space_.omega(node.v);
}

void EcHnsw::set_route_metric(std::shared_ptr<const IDistanceMetric> metric) {
  metric_ = metric ? std::move(metric) : std::make_shared<MidpointConformalMetric>(&space_);
}

double EcHnsw::dist_query(const Vec& q, double omega_q, std::uint32_t id, Counters& c) const {
  ++c.evals;
  const Node& n = nodes_[id];
  return metric_->distance_cached(q, omega_q, n.v, n.omega);
}

void EcHnsw::dist_batch(const Vec& q, double omega_q, const std::uint32_t* ids, std::size_t count, double* out,
                        Counters& c) const {
  c.evals += count;
  Scratch& s = scratch();
  s.points.resize(count);
  s.omegas.resize(count);
  for (std::size_t j = 0; j < count; ++j) {
    const Node& n = nodes_[ids[j]];
    s.points[j] = &n.v;
    s.omegas[j] = n.omega;
  }
  metric_->distances_cached(q, omega_q, s.points.data(), s.omegas.data(), count, out);
}

std::vector<EcHnsw::Cand> EcHnsw::search_layer(const Vec& q, double omega_q, const std::vector<Cand>& entries,
                                               std::size_t ef, int layer, Counters& c,
                                               std::uint32_t exclude) const {
  Scratch& s = scratch();
  s.begin(nodes_.size());
  std::priority_queue<Cand, std::vector<Cand>, std::greater<Cand>> open;  // closest first
  std::priority_queue<Cand> best;                                         // farthest live result on top
  Cand fallback{std::numeric_limits<double>::infinity(), kNone};
  const auto offer = [&](const Cand& cand) {
    open.push(cand);
    if (cand < fallback) fallback = cand;
    if (!nodes_[cand.id].deleted && cand.id != exclude) {
      best.push(cand);
      if (best.size() > ef) best.pop();
    }
  };
  for (const Cand& e : entries) {
    if (s.visit(e.id)) offer(e);
  }
  while (!open.empty()) {
    const Cand cur = open.top();
    if (best.size() >= ef && cur.dist > best.top().dist) break;
    open.pop();
    ++c.hops;
    const Node& node = nodes_[cur.id];
    if (layer >= static_cast<int>(node.nbrs.size())) continue;
    // The neighbours not seen yet, their distances in one batch, then offered in order.
    s.ids.clear();
    for (const std::uint32_t n : node.nbrs[static_cast<std::size_t>(layer)]) {
      if (s.visit(n)) s.ids.push_back(n);
    }
    if (s.ids.empty()) continue;
    s.dists.resize(s.ids.size());
    dist_batch(q, omega_q, s.ids.data(), s.ids.size(), s.dists.data(), c);
    for (std::size_t j = 0; j < s.ids.size(); ++j) {
      const double d = s.dists[j];
      if (best.size() < ef || d < best.top().dist) offer(Cand{d, s.ids[j]});
    }
  }
  std::vector<Cand> out(best.size());
  for (std::size_t i = best.size(); i-- > 0;) {
    out[i] = best.top();
    best.pop();
  }
  // Nothing live was reachable: hand back the closest node seen so that a
  // descent can continue through tombstones.
  if (out.empty() && fallback.id != kNone) out.push_back(fallback);
  return out;
}

std::vector<std::uint32_t> EcHnsw::select(std::uint32_t self, const Vec& q, double omega_q,
                                          const std::vector<Cand>& candidates, int layer) const {
  std::vector<PruneCandidate> pool;
  pool.reserve(candidates.size());
  for (const Cand& cand : candidates) {
    if (cand.id == self || nodes_[cand.id].deleted) continue;
    pool.push_back(PruneCandidate{cand.id, &nodes_[cand.id].v, nodes_[cand.id].omega, cand.dist});
  }
  return prune_neighbors(space_.manifold, *metric_, prune_, q, omega_q, std::move(pool), cap(layer));
}

void EcHnsw::reselect(std::uint32_t id, int layer, const std::vector<std::uint32_t>& extra) {
  Node& node = nodes_[id];
  const auto l = static_cast<std::size_t>(layer);
  std::vector<std::uint32_t> pool = node.nbrs[l];
  pool.insert(pool.end(), extra.begin(), extra.end());
  std::sort(pool.begin(), pool.end());
  pool.erase(std::unique(pool.begin(), pool.end()), pool.end());
  std::vector<std::uint32_t> ids;
  ids.reserve(pool.size());
  for (const std::uint32_t other : pool) {
    if (other == id || nodes_[other].deleted) continue;
    if (layer > nodes_[other].level) continue;
    ids.push_back(other);
  }
  std::vector<double> dists(ids.size());
  Counters unused;
  dist_batch(node.v, node.omega, ids.data(), ids.size(), dists.data(), unused);
  std::vector<Cand> candidates;
  candidates.reserve(ids.size());
  for (std::size_t j = 0; j < ids.size(); ++j) candidates.push_back(Cand{dists[j], ids[j]});
  node.nbrs[l] = select(id, node.v, node.omega, candidates, layer);
  touch(id, kDirtyLinks);
}

void EcHnsw::link(std::uint32_t id, int layer, const std::vector<std::uint32_t>& selected) {
  const auto l = static_cast<std::size_t>(layer);
  nodes_[id].nbrs[l] = selected;
  touch(id, kDirtyLinks);
  for (const std::uint32_t other : selected) {
    auto& list = nodes_[other].nbrs[l];
    if (std::find(list.begin(), list.end(), id) == list.end()) {
      list.push_back(id);
      touch(other, kDirtyLinks);
    }
    if (list.size() > cap(layer)) reselect(other, layer, {});
  }
}

void EcHnsw::connect_from_top(std::uint32_t id) {
  const Vec q = nodes_[id].v;
  const double omega_q = nodes_[id].omega;
  const int level = nodes_[id].level;
  Counters c;
  std::vector<Cand> entry{Cand{dist_query(q, omega_q, entry_, c), entry_}};
  for (int l = max_level_; l > level; --l) entry = search_layer(q, omega_q, entry, 1, l, c, id);
  for (int l = std::min(level, max_level_); l >= 0; --l) {
    std::vector<Cand> found = search_layer(q, omega_q, entry, params_.ef_construction, l, c, id);
    link(id, l, select(id, q, omega_q, found, l));
    if (!found.empty()) entry = std::move(found);
  }
}

void EcHnsw::pick_new_entry() {
  std::uint32_t best = kNone;
  for (std::uint32_t i = 0; i < nodes_.size(); ++i) {
    if (nodes_[i].deleted) continue;
    if (best == kNone || nodes_[i].level > nodes_[best].level) best = i;
  }
  if (best != kNone) {
    entry_ = best;
    max_level_ = nodes_[best].level;
  }
}

int EcHnsw::insert(Label label, const Vec& v) {
  if (v.size() != space_.manifold.dim) throw std::invalid_argument("vector dimension does not match the space");
  if (by_label_.count(label) != 0) throw std::invalid_argument("label already present in the index");
  if (nodes_.size() >= kNone - 1) throw std::length_error("index is full");
  Node node;
  node.label = label;
  node.v = normalize(v);
  node.omega = space_.omega(node.v);
  node.level = sample_level(rng_, params_.M, node.omega / space_.field.omega0(), params_.alpha, params_.max_level);
  node.nbrs.resize(static_cast<std::size_t>(node.level) + 1);
  const int level = node.level;
  const auto id = static_cast<std::uint32_t>(nodes_.size());
  nodes_.push_back(std::move(node));
  by_label_[label] = id;
  const bool first_live = (live_ == 0);
  ++live_;
  if (first_live) {
    entry_ = id;
    max_level_ = level;
    return level;
  }
  connect_from_top(id);
  if (level > max_level_) {
    entry_ = id;
    max_level_ = level;
  }
  return level;
}

bool EcHnsw::update_vec(Label label, const Vec& v) {
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) return false;
  if (v.size() != space_.manifold.dim) throw std::invalid_argument("vector dimension does not match the space");
  const std::uint32_t id = it->second;
  const std::vector<std::vector<std::uint32_t>> old = nodes_[id].nbrs;
  nodes_[id].v = normalize(v);
  nodes_[id].omega = space_.omega(nodes_[id].v);
  touch(id, kDirtyNode);
  // 1. Former neighbours re-evaluate their lists (the moved node competes at
  //    its new position; its other former neighbours are offered as bridges).
  for (int l = 0; l <= nodes_[id].level; ++l) {
    for (const std::uint32_t other : old[static_cast<std::size_t>(l)]) {
      if (!nodes_[other].deleted) reselect(other, l, old[static_cast<std::size_t>(l)]);
    }
  }
  // 2. The node itself is linked again from the top.
  if (live_ > 1) connect_from_top(id);
  return true;
}

bool EcHnsw::remove(Label label) {
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) return false;
  const std::uint32_t id = it->second;
  nodes_[id].deleted = true;
  touch(id, kDirtyMeta);
  by_label_.erase(it);
  --live_;
  ++tombstones_;
  if (id == entry_) pick_new_entry();
  return true;
}

std::size_t EcHnsw::repair() {
  if (tombstones_ == 0) return 0;
  std::size_t rewired = 0;
  constexpr std::size_t kMaxBridged = 64;  // bound on tombstones walked per list
  for (std::uint32_t id = 0; id < nodes_.size(); ++id) {
    if (nodes_[id].deleted) continue;
    for (int l = 0; l <= nodes_[id].level; ++l) {
      const auto& list = nodes_[id].nbrs[static_cast<std::size_t>(l)];
      std::vector<std::uint32_t> pending;
      for (const std::uint32_t other : list) {
        if (nodes_[other].deleted) pending.push_back(other);
      }
      if (pending.empty()) continue;
      Scratch& s = scratch();
      s.begin(nodes_.size());
      s.visit(id);
      for (const std::uint32_t dead : pending) s.visit(dead);
      std::vector<std::uint32_t> bridges;
      std::size_t walked = 0;
      while (!pending.empty() && walked < kMaxBridged) {
        const std::uint32_t dead = pending.back();
        pending.pop_back();
        ++walked;
        if (l >= static_cast<int>(nodes_[dead].nbrs.size())) continue;
        for (const std::uint32_t x : nodes_[dead].nbrs[static_cast<std::size_t>(l)]) {
          if (!s.visit(x)) continue;
          if (nodes_[x].deleted) {
            pending.push_back(x);
          } else {
            bridges.push_back(x);
          }
        }
      }
      reselect(id, l, bridges);
      ++rewired;
    }
  }
  for (std::uint32_t id = 0; id < nodes_.size(); ++id) {
    Node& node = nodes_[id];
    if (!node.deleted) continue;
    bool had = false;
    for (auto& list : node.nbrs) {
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
  std::vector<std::uint32_t> remap(nodes_.size(), kNone);
  std::vector<Node> kept;
  kept.reserve(live_);
  for (std::uint32_t i = 0; i < nodes_.size(); ++i) {
    if (nodes_[i].deleted) continue;
    remap[i] = static_cast<std::uint32_t>(kept.size());
    kept.push_back(std::move(nodes_[i]));
  }
  for (auto& node : kept) {
    for (auto& list : node.nbrs) {
      std::vector<std::uint32_t> mapped;
      mapped.reserve(list.size());
      for (const std::uint32_t other : list) {
        if (remap[other] != kNone) mapped.push_back(remap[other]);
      }
      list = std::move(mapped);
    }
  }
  const std::size_t removed = nodes_.size() - kept.size();
  entry_ = (live_ > 0 && entry_ != kNone) ? remap[entry_] : kNone;
  nodes_ = std::move(kept);
  if (live_ == 0) {
    entry_ = kNone;
    max_level_ = -1;
  }
  by_label_.clear();
  cap_ids_.clear();
  for (std::uint32_t i = 0; i < nodes_.size(); ++i) {
    by_label_[nodes_[i].label] = i;
    if (nodes_[i].radius > 0.0) cap_ids_.push_back(i);
  }
  rebuild_tag_members();
  tombstones_ = 0;
  // The ids changed: the next save writes everything.
  renumbered_ = true;
  dirty_.clear();
  dirty_list_.clear();
  return removed;
}

void EcHnsw::record_layer(SearchStats* stats, int layer, std::uint32_t entry, const std::vector<Cand>& out,
                          const Counters& before, const Counters& after) const {
  if (stats == nullptr) return;
  LayerTrace trace;
  trace.layer = layer;
  trace.entry = nodes_[entry].label;
  trace.exit = out.empty() ? trace.entry : nodes_[out.front().id].label;
  trace.hops = static_cast<std::uint32_t>(after.hops - before.hops);
  trace.dist_evals = static_cast<std::uint32_t>(after.evals - before.evals);
  trace.best = out.empty() ? 0.0 : out.front().dist;
  stats->layers.push_back(trace);
}

RouteState EcHnsw::descend(const Vec& q_raw, int to_layer, SearchStats* stats) const {
  RouteState out;
  if (live_ == 0) return out;
  if (q_raw.size() != space_.manifold.dim) throw std::invalid_argument("query dimension does not match the space");
  const Vec q = normalize(q_raw);
  const double omega_q = space_.omega(q);
  const int target = std::max(to_layer, 0);
  Counters c;
  std::vector<Cand> cur{Cand{dist_query(q, omega_q, entry_, c), entry_}};
  for (int l = max_level_; l >= target; --l) {
    const Counters before = c;
    const std::uint32_t entry = cur.front().id;
    cur = search_layer(q, omega_q, cur, 1, l, c, kNone);
    record_layer(stats, l, entry, cur, before, c);
  }
  // A target above the top layer means "no layer searched yet".
  out.layer = target > max_level_ ? max_level_ + 1 : target;
  for (const Cand& cand : cur) out.candidates.push_back(Hit{nodes_[cand.id].label, cand.dist});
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
    dist_batch(q, omega_q, ids.data(), ids.size(), dists.data(), c);
    for (std::size_t j = 0; j < ids.size(); ++j) cur.push_back(Cand{dists[j], ids[j]});
  }
  int start = from.layer;
  if (cur.empty()) {  // stale or empty route: start over from the entry point
    cur.push_back(Cand{dist_query(q, omega_q, entry_, c), entry_});
    start = max_level_ + 1;
  }
  std::sort(cur.begin(), cur.end());
  for (int l = std::min(start - 1, max_level_); l >= 1; --l) {
    const Counters before = c;
    const std::uint32_t entry = cur.front().id;
    cur = search_layer(q, omega_q, cur, 1, l, c, kNone);
    record_layer(stats, l, entry, cur, before, c);
  }
  {
    const Counters before = c;
    const std::uint32_t entry = cur.front().id;
    cur = search_layer(q, omega_q, cur, std::max<std::size_t>(ef, 1), 0, c, kNone);
    record_layer(stats, 0, entry, cur, before, c);
  }
  out.layer = 0;
  for (const Cand& cand : cur) {
    if (!nodes_[cand.id].deleted) out.candidates.push_back(Hit{nodes_[cand.id].label, cand.dist});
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
  for (const Hit& hit : hits) {
    const auto it = by_label_.find(hit.label);
    if (it == by_label_.end()) continue;
    out.push_back(Hit{hit.label, metric.distance(q, nodes_[it->second].v)});
  }
  std::sort(out.begin(), out.end(), [](const Hit& a, const Hit& b) {
    return a.dist < b.dist || (a.dist == b.dist && a.label < b.label);
  });
  return out;
}

std::vector<Hit> EcHnsw::search(const Vec& q, std::size_t k, std::size_t ef, SearchStats* stats,
                                const IDistanceMetric* rerank_metric) const {
  if (live_ == 0 || k == 0) return {};
  const std::size_t width = std::max(ef == 0 ? params_.ef_search : ef, k);
  const RouteState coarse = descend(q, 1, stats);
  RouteState fine = refine(q, coarse, width, stats);
  std::vector<Hit> hits = std::move(fine.candidates);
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
    for (const Node& node : nodes_) {
      if (!node.deleted) all.push_back(Hit{node.label, metric->distance(q, node.v)});
    }
  } else {
    // Every live node in one batch of kernels.
    std::vector<std::uint32_t> ids;
    ids.reserve(live_);
    for (std::uint32_t i = 0; i < nodes_.size(); ++i) {
      if (!nodes_[i].deleted) ids.push_back(i);
    }
    std::vector<double> dists(ids.size());
    Counters unused;
    dist_batch(q, omega_q, ids.data(), ids.size(), dists.data(), unused);
    for (std::size_t j = 0; j < ids.size(); ++j) all.push_back(Hit{nodes_[ids[j]].label, dists[j]});
  }
  std::sort(all.begin(), all.end(), [](const Hit& a, const Hit& b) {
    return a.dist < b.dist || (a.dist == b.dist && a.label < b.label);
  });
  if (all.size() > k) all.resize(k);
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
  return it == by_label_.end() ? -1 : nodes_[it->second].level;
}

const Vec* EcHnsw::vector_of(Label label) const {
  const auto it = by_label_.find(label);
  return it == by_label_.end() ? nullptr : &nodes_[it->second].v;
}

std::vector<Label> EcHnsw::neighbors(Label label, int layer) const {
  std::vector<Label> out;
  const auto it = by_label_.find(label);
  if (it == by_label_.end() || layer < 0 || layer > nodes_[it->second].level) return out;
  for (const std::uint32_t other : nodes_[it->second].nbrs[static_cast<std::size_t>(layer)]) {
    if (!nodes_[other].deleted) out.push_back(nodes_[other].label);
  }
  return out;
}

GraphStats EcHnsw::graph_stats() const {
  GraphStats s;
  s.nodes = nodes_.size();
  s.live = live_;
  s.tombstones = tombstones_;
  s.max_level = max_level_;
  for (const Node& node : nodes_) {
    if (node.deleted) continue;
    if (s.nodes_per_layer.size() < node.nbrs.size()) {
      s.nodes_per_layer.resize(node.nbrs.size(), 0);
      s.edges_per_layer.resize(node.nbrs.size(), 0);
    }
    for (std::size_t l = 0; l < node.nbrs.size(); ++l) {
      ++s.nodes_per_layer[l];
      s.edges_per_layer[l] += node.nbrs[l].size();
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
  for (std::uint32_t id = 0; id < nodes_.size(); ++id) {
    const Node& node = nodes_[id];
    if (static_cast<int>(node.nbrs.size()) != node.level + 1) return fail("layer count != level + 1");
    if (node.deleted) continue;
    ++live;
    const auto it = by_label_.find(node.label);
    if (it == by_label_.end() || it->second != id) return fail("label map does not point at the node");
    for (int l = 0; l <= node.level; ++l) {
      const auto& list = node.nbrs[static_cast<std::size_t>(l)];
      if (list.size() > cap(l)) return fail("degree cap exceeded on layer " + std::to_string(l));
      for (std::size_t i = 0; i < list.size(); ++i) {
        const std::uint32_t other = list[i];
        if (other >= nodes_.size()) return fail("neighbour id out of range");
        if (other == id) return fail("self loop");
        if (nodes_[other].level < l) return fail("neighbour does not exist on the layer");
        if (std::find(list.begin() + static_cast<std::ptrdiff_t>(i) + 1, list.end(), other) != list.end()) {
          return fail("duplicate neighbour");
        }
      }
    }
  }
  if (live != live_) return fail("live counter out of sync");
  if (live_ + tombstones_ != nodes_.size()) return fail("tombstone counter out of sync");
  if (live_ > 0) {
    if (entry_ == kNone || entry_ >= nodes_.size()) return fail("missing entry point");
    if (nodes_[entry_].deleted) return fail("entry point is a tombstone");
    if (nodes_[entry_].level != max_level_) return fail("entry point level != max level");
  }
  return true;
}

// ---------------------------------------------------------------------------
// EcHnsw: entries with tags and a scope, the filter inside the beam, the graph,
// batches on threads, and the records of a saved index
// ---------------------------------------------------------------------------
namespace {

constexpr std::size_t kScanChunk = 4096;  // nodes per batch of distance kernels in a scan

bool hit_less(const Hit& a, const Hit& b) { return a.dist < b.dist || (a.dist == b.dist && a.label < b.label); }

}  // namespace

void EcHnsw::touch(std::uint32_t id, std::uint8_t what) {
  if (renumbered_ || id >= saved_nodes_) return;  // written whole by the next save anyway
  if (dirty_.size() < saved_nodes_) dirty_.resize(saved_nodes_, 0);
  if (dirty_[id] == 0) dirty_list_.push_back(id);
  dirty_[id] = static_cast<std::uint8_t>(dirty_[id] | what);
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
  const auto& tags = nodes_[id].tags;
  return std::binary_search(tags.begin(), tags.end(), tag);
}

int EcHnsw::insert(Label label, const Vec& v, double radius, const std::vector<std::string>& tags) {
  const double r = clamp_radius(radius);
  const int level = insert(label, v);
  const std::uint32_t id = by_label_.at(label);
  nodes_[id].radius = r;
  if (r > 0.0) cap_ids_.push_back(id);
  for (const std::string& tag : tags) add_tag(label, tag);
  return level;
}

bool EcHnsw::add_tag(Label label, const std::string& tag) {
  const auto it = by_label_.find(label);
  if (it == by_label_.end()) return false;
  std::uint32_t t = tag_id(tag);
  if (t == kNone) {
    t = static_cast<std::uint32_t>(tag_names_.size());
    tag_names_.push_back(tag);
    tag_ids_.emplace(tag, t);
  }
  auto& tags = nodes_[it->second].tags;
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
  for (std::uint32_t i = 0; i < nodes_.size(); ++i) {
    for (const std::uint32_t t : nodes_[i].tags) tag_members_[t].push_back(i);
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
  auto& tags = nodes_[it->second].tags;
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
  for (const std::uint32_t t : nodes_[it->second].tags) out.push_back(tag_names_[t]);
  return out;
}

std::vector<EcHnsw::Cand> EcHnsw::search_layer_tagged(const Vec& q, double omega_q, const std::vector<Cand>& entries,
                                                      std::size_t ef, Counters& c, std::uint32_t tag) const {
  Scratch& s = scratch();
  s.begin(nodes_.size());
  std::priority_queue<Cand, std::vector<Cand>, std::greater<Cand>> open;  // closest first: every node routes
  std::priority_queue<Cand> best;                                         // farthest match on top: only matches
  const auto offer = [&](const Cand& cand) {
    open.push(cand);
    if (!nodes_[cand.id].deleted && has_tag(cand.id, tag)) {
      best.push(cand);
      if (best.size() > ef) best.pop();
    }
  };
  for (const Cand& e : entries) {
    if (s.visit(e.id)) offer(e);
  }
  while (!open.empty()) {
    const Cand cur = open.top();
    if (best.size() >= ef && cur.dist > best.top().dist) break;
    open.pop();
    ++c.hops;
    const Node& node = nodes_[cur.id];
    s.ids.clear();
    for (const std::uint32_t n : node.nbrs[0]) {
      if (s.visit(n)) s.ids.push_back(n);
    }
    if (s.ids.empty()) continue;
    s.dists.resize(s.ids.size());
    dist_batch(q, omega_q, s.ids.data(), s.ids.size(), s.dists.data(), c);
    for (std::size_t j = 0; j < s.ids.size(); ++j) {
      const double d = s.dists[j];
      if (best.size() < ef || d < best.top().dist) offer(Cand{d, s.ids[j]});
    }
  }
  std::vector<Cand> out(best.size());
  for (std::size_t i = best.size(); i-- > 0;) {
    out[i] = best.top();
    best.pop();
  }
  return out;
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
  std::vector<Cand> cur{Cand{dist_query(q, omega_q, entry_, c), entry_}};
  for (int l = max_level_; l >= 1; --l) {
    const Counters before = c;
    const std::uint32_t entry = cur.front().id;
    cur = search_layer(q, omega_q, cur, 1, l, c, kNone);
    record_layer(stats, l, entry, cur, before, c);
  }
  const Counters before = c;
  const std::uint32_t entry = cur.front().id;
  cur = search_layer_tagged(q, omega_q, cur, width, c, t);
  record_layer(stats, 0, entry, cur, before, c);
  if (stats != nullptr) {
    stats->hops += c.hops;
    stats->dist_evals += c.evals;
  }
  std::vector<Hit> hits;
  hits.reserve(std::min(k, cur.size()));
  for (std::size_t i = 0; i < cur.size() && hits.size() < k; ++i) hits.push_back(Hit{nodes_[cur[i].id].label, cur[i].dist});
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
    if (!nodes_[i].deleted) ids.push_back(i);
  }
  std::vector<double> dists(ids.size());
  Counters unused;
  for (std::size_t from = 0; from < ids.size(); from += kScanChunk) {
    const std::size_t n = std::min(kScanChunk, ids.size() - from);
    dist_batch(q, omega_q, ids.data() + from, n, dists.data() + from, unused);
  }
  std::vector<Hit> all;
  all.reserve(ids.size());
  for (std::size_t j = 0; j < ids.size(); ++j) all.push_back(Hit{nodes_[ids[j]].label, dists[j]});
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
  Node& node = nodes_[it->second];
  if (node.radius == 0.0 && r > 0.0 && std::find(cap_ids_.begin(), cap_ids_.end(), it->second) == cap_ids_.end()) {
    cap_ids_.push_back(it->second);
  }
  if (node.radius != r) {
    node.radius = r;
    touch(it->second, kDirtyMeta);
  }
  return true;
}

double EcHnsw::radius_of(Label label) const {
  const auto it = by_label_.find(label);
  return it == by_label_.end() ? -1.0 : nodes_[it->second].radius;
}

CapRelation EcHnsw::relation_of(std::uint32_t a, std::uint32_t b, double d) const noexcept {
  const double ra = nodes_[a].radius;
  const double rb = nodes_[b].radius;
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

void EcHnsw::geodesic_batch(const Vec& from, const std::vector<std::uint32_t>& ids, std::vector<double>& out) const {
  out.resize(ids.size());
  std::vector<const Vec*> points(std::min(kScanChunk, ids.size()));
  for (std::size_t at = 0; at < ids.size(); at += kScanChunk) {
    const std::size_t n = std::min(kScanChunk, ids.size() - at);
    for (std::size_t j = 0; j < n; ++j) points[j] = &nodes_[ids[at + j]].v;
    space_.manifold.geodesics(from, points.data(), n, out.data() + at);
  }
}

std::vector<std::uint32_t> EcHnsw::live_caps() const {
  std::vector<std::uint32_t> out;
  out.reserve(cap_ids_.size());
  for (const std::uint32_t id : cap_ids_) {
    if (!nodes_[id].deleted && nodes_[id].radius > 0.0) out.push_back(id);
  }
  std::sort(out.begin(), out.end());
  return out;
}

CapRelation EcHnsw::relate(Label a, Label b) const {
  const std::uint32_t ia = node_of(a);
  const std::uint32_t ib = node_of(b);
  std::vector<double> d;
  geodesic_batch(nodes_[ia].v, {ib}, d);
  return relation_of(ia, ib, d[0]);
}

std::vector<Hit> EcHnsw::caps_containing(const Vec& q_raw) const {
  if (q_raw.size() != space_.manifold.dim) throw std::invalid_argument("query dimension does not match the space");
  const Vec q = normalize(q_raw);
  const std::vector<std::uint32_t> caps = live_caps();
  std::vector<double> d;
  geodesic_batch(q, caps, d);
  const double diameter = space_.manifold.diameter();
  std::vector<Hit> out;
  for (std::size_t j = 0; j < caps.size(); ++j) {
    const double r = nodes_[caps[j]].radius;
    if (r >= diameter || d[j] <= r) out.push_back(Hit{nodes_[caps[j]].label, r});
  }
  std::sort(out.begin(), out.end(), hit_less);
  return out;
}

std::vector<Hit> EcHnsw::caps_over(Label label) const {
  const std::uint32_t x = node_of(label);
  const std::vector<std::uint32_t> caps = live_caps();
  std::vector<double> d;
  geodesic_batch(nodes_[x].v, caps, d);
  std::vector<Hit> out;
  for (std::size_t j = 0; j < caps.size(); ++j) {
    if (caps[j] == x) continue;
    const char* rel = relation_of(caps[j], x, d[j]).relation;
    if (rel[0] == 'c' || rel[0] == 'e') out.push_back(Hit{nodes_[caps[j]].label, nodes_[caps[j]].radius});
  }
  std::sort(out.begin(), out.end(), hit_less);
  return out;
}

std::vector<Hit> EcHnsw::caps_under(Label label) const {
  const std::uint32_t c = node_of(label);
  std::vector<Hit> out;
  if (nodes_[c].radius <= 0.0) return out;
  std::vector<std::uint32_t> ids;
  std::vector<double> d;
  for (std::uint32_t from = 0; from < nodes_.size(); from += static_cast<std::uint32_t>(kScanChunk)) {
    ids.clear();
    const std::uint32_t to = static_cast<std::uint32_t>(std::min<std::size_t>(nodes_.size(), from + kScanChunk));
    for (std::uint32_t i = from; i < to; ++i) {
      if (!nodes_[i].deleted && i != c) ids.push_back(i);
    }
    geodesic_batch(nodes_[c].v, ids, d);
    for (std::size_t j = 0; j < ids.size(); ++j) {
      const char* rel = relation_of(c, ids[j], d[j]).relation;
      if (rel[0] == 'c' || rel[0] == 'e') out.push_back(Hit{nodes_[ids[j]].label, d[j]});
    }
  }
  std::sort(out.begin(), out.end(), hit_less);
  return out;
}

std::vector<Hit> EcHnsw::caps_overlapping(Label label) const {
  const std::uint32_t x = node_of(label);
  const std::vector<std::uint32_t> caps = live_caps();
  std::vector<double> d;
  geodesic_batch(nodes_[x].v, caps, d);
  std::vector<Hit> out;
  for (std::size_t j = 0; j < caps.size(); ++j) {
    if (caps[j] == x) continue;
    if (relation_of(caps[j], x, d[j]).relation[0] == 'o') {
      out.push_back(Hit{nodes_[caps[j]].label, d[j] - nodes_[caps[j]].radius - nodes_[x].radius});
    }
  }
  std::sort(out.begin(), out.end(), hit_less);
  return out;
}

std::vector<Hit> EcHnsw::caps_disjoint(Label label, std::size_t k) const {
  const std::uint32_t x = node_of(label);
  const std::vector<std::uint32_t> caps = live_caps();
  std::vector<double> d;
  geodesic_batch(nodes_[x].v, caps, d);
  std::vector<Hit> out;
  for (std::size_t j = 0; j < caps.size(); ++j) {
    if (caps[j] == x) continue;
    if (relation_of(caps[j], x, d[j]).relation[0] == 'd') {
      out.push_back(Hit{nodes_[caps[j]].label, d[j] - nodes_[caps[j]].radius - nodes_[x].radius});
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
  s.begin(nodes_.size());
  s.visit(from);
  std::vector<std::uint32_t> frontier{from};
  std::vector<std::uint32_t> next;
  std::vector<double> dists;
  Counters unused;
  for (std::size_t hop = 1; hop <= hops && !frontier.empty() && out.size() < limit; ++hop) {
    next.clear();
    for (const std::uint32_t f : frontier) {
      for (const std::uint32_t n : nodes_[f].nbrs[0]) {
        if (!nodes_[n].deleted && s.visit(n)) next.push_back(n);
      }
    }
    dists.resize(next.size());
    for (std::size_t at = 0; at < next.size(); at += kScanChunk) {
      const std::size_t n = std::min(kScanChunk, next.size() - at);
      dist_batch(nodes_[from].v, nodes_[from].omega, next.data() + at, n, dists.data() + at, unused);
    }
    std::vector<Hit> ring;
    ring.reserve(next.size());
    for (std::size_t j = 0; j < next.size(); ++j) ring.push_back(Hit{nodes_[next[j]].label, dists[j]});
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
  s.begin(nodes_.size());
  s.visit(from);
  std::unordered_map<std::uint32_t, std::uint32_t> parent;
  std::vector<std::uint32_t> frontier{from};
  std::vector<std::uint32_t> next;
  bool found = false;
  for (std::size_t hop = 1; hop <= max_hops && !frontier.empty() && !found; ++hop) {
    next.clear();
    for (const std::uint32_t f : frontier) {
      for (const std::uint32_t n : nodes_[f].nbrs[0]) {
        if (nodes_[n].deleted || !s.visit(n)) continue;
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
    path.push_back(nodes_[at].label);
    if (at == from) break;
  }
  std::reverse(path.begin(), path.end());
  return path;
}

// --- batches on threads -----------------------------------------------------------------
void EcHnsw::parallel_for(std::size_t n, unsigned threads, const std::function<void(std::size_t)>& body) {
  if (n == 0) return;
  if (threads == 0) {
    const unsigned cores = std::thread::hardware_concurrency();
    threads = cores == 0 ? 1u : std::min(cores, 16u);
  }
  constexpr std::size_t kRun = 4;  // items a thread claims at a time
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
    } catch (const std::exception&) {
      break;  // no more threads: the ones there are, and this one, do the rest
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

void EcHnsw::find_for(std::uint32_t id, Found& out) const {
  const Node& node = nodes_[id];
  const int level = node.level;
  const int top = std::min(level, max_level_);
  out.layers.assign(static_cast<std::size_t>(std::max(top, -1) + 1), {});
  if (entry_ == kNone || top < 0) return;
  Counters c;
  std::vector<Cand> entry{Cand{dist_query(node.v, node.omega, entry_, c), entry_}};
  for (int l = max_level_; l > level; --l) entry = search_layer(node.v, node.omega, entry, 1, l, c, id);
  for (int l = top; l >= 0; --l) {
    std::vector<Cand> found = search_layer(node.v, node.omega, entry, params_.ef_construction, l, c, id);
    out.layers[static_cast<std::size_t>(l)] = found;
    if (!found.empty()) entry = std::move(found);
  }
}

std::size_t EcHnsw::insert_batch(const std::vector<Label>& labels, const std::vector<Vec>& vs, unsigned threads) {
  if (labels.size() != vs.size()) throw std::invalid_argument("a batch needs one vector for each label");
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
  if (nodes_.size() + labels.size() >= kNone - 1) throw std::length_error("index is full");
  if (!metric_->concurrent()) threads = 1;
  constexpr std::size_t kPart = 256;
  std::vector<Found> found;
  std::vector<std::uint32_t> part;
  std::vector<std::uint32_t> ids;
  std::vector<double> dists;
  for (std::size_t first = 0; first < labels.size(); first += kPart) {
    const std::size_t count = std::min(kPart, labels.size() - first);
    // 1. The entries of the part, their levels drawn in order; nothing links to them yet.
    part.clear();
    nodes_.reserve(nodes_.size() + count);
    for (std::size_t i = first; i < first + count; ++i) {
      Node node;
      node.label = labels[i];
      node.v = normalize(vs[i]);
      node.omega = space_.omega(node.v);
      node.level = sample_level(rng_, params_.M, node.omega / space_.field.omega0(), params_.alpha, params_.max_level);
      node.nbrs.resize(static_cast<std::size_t>(node.level) + 1);
      const auto id = static_cast<std::uint32_t>(nodes_.size());
      nodes_.push_back(std::move(node));
      by_label_[labels[i]] = id;
      part.push_back(id);
    }
    std::size_t start = 0;
    if (live_ == 0) {  // an empty index: the first entry is the entry point
      entry_ = part[0];
      max_level_ = nodes_[part[0]].level;
      start = 1;
    }
    live_ += count;
    // 2. Each entry's search over the graph as it was, on the threads.
    found.assign(count, Found{});
    parallel_for(count - start, threads, [&](std::size_t i) { find_for(part[start + i], found[start + i]); });
    // 3. In order: link each entry to the best of what it found and of the part before it.
    for (std::size_t i = start; i < count; ++i) {
      const std::uint32_t id = part[i];
      const Vec q = nodes_[id].v;
      const double omega_q = nodes_[id].omega;
      const int level = nodes_[id].level;
      for (int l = std::min(level, max_level_); l >= 0; --l) {
        std::vector<Cand> candidates;
        if (static_cast<std::size_t>(l) < found[i].layers.size()) candidates = found[i].layers[static_cast<std::size_t>(l)];
        ids.clear();
        for (std::size_t j = 0; j < i; ++j) {
          if (nodes_[part[j]].level >= l) ids.push_back(part[j]);
        }
        dists.resize(ids.size());
        Counters unused;
        if (!ids.empty()) dist_batch(q, omega_q, ids.data(), ids.size(), dists.data(), unused);
        for (std::size_t j = 0; j < ids.size(); ++j) candidates.push_back(Cand{dists[j], ids[j]});
        // Each node once (the entry point of an empty index is in both lists), at its smallest distance.
        std::sort(candidates.begin(), candidates.end(),
                  [](const Cand& a, const Cand& b) { return a.id < b.id || (a.id == b.id && a.dist < b.dist); });
        candidates.erase(std::unique(candidates.begin(), candidates.end(),
                                     [](const Cand& a, const Cand& b) { return a.id == b.id; }),
                         candidates.end());
        std::sort(candidates.begin(), candidates.end());
        if (candidates.size() > params_.ef_construction) candidates.resize(params_.ef_construction);
        if (candidates.empty()) continue;
        link(id, l, select(id, q, omega_q, candidates, l));
      }
      if (level > max_level_) {
        entry_ = id;
        max_level_ = level;
      }
    }
  }
  return labels.size();
}

// --- the records of a saved index --------------------------------------------------------
namespace {

void put_lists(spacefile::Out& p, const std::vector<std::vector<std::uint32_t>>& nbrs) {
  p.u32(static_cast<std::uint32_t>(nbrs.size()));
  for (const auto& list : nbrs) {
    p.u32(static_cast<std::uint32_t>(list.size()));
    for (const std::uint32_t id : list) p.u32(id);
  }
}

void put_tags(spacefile::Out& p, const std::vector<std::uint32_t>& tags) {
  p.u32(static_cast<std::uint32_t>(tags.size()));
  for (const std::uint32_t t : tags) p.u32(t);
}

[[noreturn]] void bad_record(const std::string& what) { throw std::runtime_error("the saved index does not fit: " + what); }

}  // namespace

bool EcHnsw::save_records(spacefile::Writer& out, bool full) {
  full = full || renumbered_;
  spacefile::Out p;
  const auto node_record = [&](std::uint32_t id) {
    const Node& n = nodes_[id];
    p.clear();
    p.u32(id);
    p.u64(n.label);
    p.i32(n.level);
    p.u8(n.deleted ? 1 : 0);
    p.f64(n.radius);
    put_tags(p, n.tags);
    p.u32(static_cast<std::uint32_t>(n.v.size()));
    for (const double x : n.v) p.f64(x);
    put_lists(p, n.nbrs);
    return out.record(spacefile::kNode, p);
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
  for (std::size_t id = nodes_from; ok && id < nodes_.size(); ++id) ok = node_record(static_cast<std::uint32_t>(id));
  if (!full) {
    std::vector<std::uint32_t> changed = dirty_list_;
    std::sort(changed.begin(), changed.end());
    for (std::size_t i = 0; ok && i < changed.size(); ++i) {
      const std::uint32_t id = changed[i];
      const std::uint8_t what = dirty_[id];
      const Node& n = nodes_[id];
      if ((what & kDirtyNode) != 0) {
        ok = node_record(id);
        continue;
      }
      if ((what & kDirtyLinks) != 0) {
        p.clear();
        p.u32(id);
        put_lists(p, n.nbrs);
        ok = out.record(spacefile::kLinks, p);
      }
      if (ok && (what & kDirtyMeta) != 0) {
        p.clear();
        p.u32(id);
        p.u8(n.deleted ? 1 : 0);
        p.f64(n.radius);
        put_tags(p, n.tags);
        ok = out.record(spacefile::kMeta, p);
      }
    }
  }
  if (ok) {
    p.clear();
    p.u32(static_cast<std::uint32_t>(nodes_.size()));
    p.u32(entry_);
    p.i32(max_level_);
    p.u64(live_);
    p.u64(tombstones_);
    for (const std::uint64_t word : rng_.state()) p.u64(word);
    p.u32(static_cast<std::uint32_t>(tag_names_.size()));
    ok = out.record(spacefile::kState, p);
  }
  dirty_.clear();
  dirty_list_.clear();
  saved_nodes_ = nodes_.size();
  saved_tags_ = tag_names_.size();
  renumbered_ = !ok;  // after a failed write the file is not what the index knows: write it whole next time
  return ok;
}

void EcHnsw::load_record(std::uint8_t type, spacefile::In& in) {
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
  const auto read_lists = [&](std::vector<std::vector<std::uint32_t>>& nbrs, int level) {
    const std::uint32_t layers = in.u32();
    if (static_cast<std::int64_t>(layers) != static_cast<std::int64_t>(level) + 1) bad_record("the layer count is not the level + 1");
    nbrs.assign(layers, {});
    for (std::uint32_t l = 0; l < layers; ++l) {
      const std::uint32_t n = in.u32();
      if (n > in.left() / 4) bad_record("a list of links runs past its record");
      nbrs[l].resize(n);
      for (std::uint32_t i = 0; i < n; ++i) nbrs[l][i] = in.u32();
    }
  };
  const auto read_radius = [&]() {
    const double r = in.f64();
    if (!(r >= 0.0) || !std::isfinite(r) || r > space_.manifold.diameter()) bad_record("a radius out of range");
    return r;
  };
  const auto existing = [&]() {
    const std::uint32_t id = in.u32();
    if (id >= nodes_.size()) bad_record("a change to an entry that does not exist");
    return id;
  };
  switch (type) {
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
      if (id > nodes_.size() || id >= kNone - 1) bad_record("an entry out of order");
      Node node;
      node.label = in.u64();
      node.level = in.i32();
      if (node.level < 0 || node.level > params_.max_level) bad_record("a level out of range");
      const std::uint8_t deleted = in.u8();
      if (deleted > 1) bad_record("a flag out of range");
      node.deleted = deleted == 1;
      node.radius = read_radius();
      read_tags(node.tags);
      const std::uint32_t dim = in.u32();
      if (dim != space_.manifold.dim) bad_record("a vector of the wrong dimension");
      node.v.resize(dim);
      for (double& x : node.v) {
        x = in.f64();
        if (!std::isfinite(x)) bad_record("a coordinate that is not finite");
      }
      read_lists(node.nbrs, node.level);
      if (id < nodes_.size()) {  // a later version of the entry
        const Node& old = nodes_[id];
        if (old.label != node.label) bad_record("an entry changed its label");
        if (old.deleted && !node.deleted) bad_record("a removed entry came back");
        if (!old.deleted) by_label_.erase(old.label);
        nodes_[id] = std::move(node);
      } else {
        nodes_.push_back(std::move(node));
      }
      if (!nodes_[id].deleted && !by_label_.emplace(nodes_[id].label, id).second) bad_record("a label used twice");
      break;
    }
    case spacefile::kLinks: {
      const std::uint32_t id = existing();
      read_lists(nodes_[id].nbrs, nodes_[id].level);
      break;
    }
    case spacefile::kMeta: {
      const std::uint32_t id = existing();
      const std::uint8_t deleted = in.u8();
      if (deleted > 1) bad_record("a flag out of range");
      Node& node = nodes_[id];
      if (node.deleted && deleted == 0) bad_record("a removed entry came back");
      if (!node.deleted && deleted == 1) by_label_.erase(node.label);
      node.deleted = deleted == 1;
      node.radius = read_radius();
      read_tags(node.tags);
      break;
    }
    case spacefile::kState: {
      if (in.u32() != nodes_.size()) bad_record("the state counts another number of entries");
      entry_ = in.u32();
      max_level_ = in.i32();
      live_ = static_cast<std::size_t>(in.u64());
      tombstones_ = static_cast<std::size_t>(in.u64());
      std::array<std::uint64_t, 4> state{};
      for (std::uint64_t& word : state) word = in.u64();
      rng_.set_state(state);
      if (in.u32() != tag_names_.size()) bad_record("the state counts another number of tags");
      break;
    }
    default:
      return;  // the records of the field and the directory are read by their owners
  }
  if (!in.done()) bad_record("a record longer than its contents");
}

void EcHnsw::finish_load() {
  for (const Node& node : nodes_) {
    for (const auto& list : node.nbrs) {
      for (const std::uint32_t other : list) {
        if (other >= nodes_.size()) bad_record("a link to an entry that does not exist");
      }
    }
  }
  if (live_ > 0 && (entry_ == kNone || entry_ >= nodes_.size())) bad_record("no entry point");
  std::string why;
  if (!check_invariants(&why)) bad_record(why);
  for (Node& node : nodes_) node.omega = space_.omega(node.v);
  cap_ids_.clear();
  for (std::uint32_t i = 0; i < nodes_.size(); ++i) {
    if (nodes_[i].radius > 0.0) cap_ids_.push_back(i);
  }
  rebuild_tag_members();
  dirty_.clear();
  dirty_list_.clear();
  saved_nodes_ = nodes_.size();
  saved_tags_ = tag_names_.size();
  renumbered_ = false;
}

std::uint64_t EcHnsw::label_digest() const {
  std::uint64_t sum = 0;
  for (const Node& node : nodes_) {
    if (!node.deleted) sum += Rng::mix(node.label, 0);
  }
  return sum;
}

std::uint64_t EcHnsw::memory_bytes() const {
  std::uint64_t bytes = sizeof(*this) + nodes_.capacity() * sizeof(Node);
  for (const Node& node : nodes_) {
    bytes += node.v.capacity() * sizeof(double) + node.nbrs.capacity() * sizeof(std::vector<std::uint32_t>) +
             node.tags.capacity() * sizeof(std::uint32_t);
    for (const auto& list : node.nbrs) bytes += list.capacity() * sizeof(std::uint32_t);
  }
  // An unordered_map: one pointer per bucket, one allocated node (next pointer and the pair) per entry.
  bytes += by_label_.bucket_count() * sizeof(void*) + by_label_.size() * (sizeof(void*) + sizeof(std::pair<const Label, std::uint32_t>));
  bytes += tag_ids_.bucket_count() * sizeof(void*);
  for (const std::string& name : tag_names_) bytes += 2 * (sizeof(std::string) + name.capacity()) + sizeof(void*) + sizeof(std::uint32_t);
  bytes += cap_ids_.capacity() * sizeof(std::uint32_t) + dirty_.capacity() + dirty_list_.capacity() * sizeof(std::uint32_t);
  bytes += tag_members_.capacity() * sizeof(std::vector<std::uint32_t>);
  for (const auto& members : tag_members_) bytes += members.capacity() * sizeof(std::uint32_t);
  return bytes;
}

}  // namespace conforma
