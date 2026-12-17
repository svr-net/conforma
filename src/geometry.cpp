#include "conforma/geometry.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <queue>
#include <stdexcept>

#if defined(CONFORMA_SIMD_AVX2) && defined(__AVX2__) && defined(__FMA__)
#include <immintrin.h>
#define CONFORMA_USE_AVX2 1
#endif

namespace conforma {

namespace {
constexpr double kPi = 3.14159265358979323846;
}

const char* model_name(Model model) noexcept { return model == Model::Elliptic ? "elliptic" : "spherical"; }

// ---------------------------------------------------------------------------
// kernels
// ---------------------------------------------------------------------------
namespace kernels {

#ifdef CONFORMA_USE_AVX2
double dot(const double* a, const double* b, std::size_t n) noexcept {
  __m256d acc0 = _mm256_setzero_pd();
  __m256d acc1 = _mm256_setzero_pd();
  std::size_t i = 0;
  for (; i + 8 <= n; i += 8) {
    acc0 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i), _mm256_loadu_pd(b + i), acc0);
    acc1 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i + 4), _mm256_loadu_pd(b + i + 4), acc1);
  }
  for (; i + 4 <= n; i += 4) {
    acc0 = _mm256_fmadd_pd(_mm256_loadu_pd(a + i), _mm256_loadu_pd(b + i), acc0);
  }
  double lanes[4];
  _mm256_storeu_pd(lanes, _mm256_add_pd(acc0, acc1));
  double sum = (lanes[0] + lanes[1]) + (lanes[2] + lanes[3]);
  for (; i < n; ++i) sum += a[i] * b[i];
  return sum;
}
const char* backend_name() noexcept { return "avx2-fma"; }
#else
double dot(const double* a, const double* b, std::size_t n) noexcept {
  double sum = 0.0;
  for (std::size_t i = 0; i < n; ++i) sum += a[i] * b[i];
  return sum;
}
const char* backend_name() noexcept { return "scalar"; }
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

/// 2 asin(|u - sign * v| / 2): the angle between u and sign * v taken from the chord.
double chord_angle(const Vec& u, const Vec& v, double sign) noexcept {
  double sum = 0.0;
  for (std::size_t i = 0; i < u.size() && i < v.size(); ++i) {
    const double d = u[i] - sign * v[i];
    sum += d * d;
  }
  return 2.0 * std::asin(std::min(1.0, 0.5 * std::sqrt(sum)));
}

/// Above this cosine (an angle under about 2.6 degrees) acos loses half of its digits:
/// acos(1 - 1e-16) is 1.5e-8, not 0. Such angles are taken from the chord instead, so
/// that a point is at distance 0 from itself and, in an elliptic space, from its antipode.
constexpr double kNearCos = 0.999;

}  // namespace

double Manifold::angle(const Vec& u, const Vec& v) const noexcept {
  const double d = dot(u, v);
  if (model == Model::Elliptic) {
    if (std::fabs(d) > kNearCos) return chord_angle(u, v, d < 0.0 ? -1.0 : 1.0);
    return std::acos(std::fabs(d));
  }
  if (d > kNearCos) return chord_angle(u, v, 1.0);
  if (d < -kNearCos) return kPi - chord_angle(u, v, -1.0);
  return std::acos(d);
}

double Manifold::geodesic(const Vec& u, const Vec& v) const noexcept {
  return (1.0 / std::sqrt(kappa)) * angle(u, v);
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
  for (const auto& anchor : anchors_) {
    const double d = m.geodesic(u, anchor.a);
    sum += anchor.w * std::exp(-(d * d) / (2.0 * anchor.sigma * anchor.sigma));
  }
  sum *= zoom_;
  return sum > kOmegaFloor ? sum : kOmegaFloor;  // also maps NaN to the floor
}

double ConformalField::adapt(const Manifold& m, const Vec& u, double target, double rate, double new_sigma) {
  const double error = target - omega(m, u);
  std::vector<double> phi(anchors_.size());
  double strongest = 0.0;
  for (std::size_t k = 0; k < anchors_.size(); ++k) {
    const double d = m.geodesic(u, anchors_[k].a);
    phi[k] = std::exp(-(d * d) / (2.0 * anchors_[k].sigma * anchors_[k].sigma));
    strongest = std::max(strongest, phi[k]);
  }
  if (anchors_.empty() || strongest < 1e-3) {
    add_anchor(Anchor{normalize(u), rate * error, new_sigma});
  } else {
    for (std::size_t k = 0; k < anchors_.size(); ++k) anchors_[k].w += rate * error * phi[k];
    ++version_;
  }
  return omega(m, u);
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
    for (const PruneCandidate* r : kept) {
      const double d_er = metric.distance_cached(*e.v, e.omega, *r->v, r->omega);
      if (d_er < tau * e.dist) {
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
  int level = 0;
  bool deleted = false;
  std::vector<std::vector<std::uint32_t>> nbrs;  // one list per layer 0..level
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

void EcHnsw::begin_visit() const {
  if (visit_stamp_.size() < nodes_.size()) visit_stamp_.resize(nodes_.size(), 0);
  if (++stamp_ == 0) {
    std::fill(visit_stamp_.begin(), visit_stamp_.end(), 0u);
    stamp_ = 1;
  }
}

bool EcHnsw::mark_visited(std::uint32_t id) const {
  if (visit_stamp_[id] == stamp_) return false;
  visit_stamp_[id] = stamp_;
  return true;
}

double EcHnsw::dist_query(const Vec& q, double omega_q, std::uint32_t id, Counters& c) const {
  ++c.evals;
  const Node& n = nodes_[id];
  return metric_->distance_cached(q, omega_q, n.v, n.omega);
}

std::vector<EcHnsw::Cand> EcHnsw::search_layer(const Vec& q, double omega_q, const std::vector<Cand>& entries,
                                               std::size_t ef, int layer, Counters& c,
                                               std::uint32_t exclude) const {
  begin_visit();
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
    if (mark_visited(e.id)) offer(e);
  }
  while (!open.empty()) {
    const Cand cur = open.top();
    if (best.size() >= ef && cur.dist > best.top().dist) break;
    open.pop();
    ++c.hops;
    const Node& node = nodes_[cur.id];
    if (layer >= static_cast<int>(node.nbrs.size())) continue;
    for (const std::uint32_t n : node.nbrs[static_cast<std::size_t>(layer)]) {
      if (!mark_visited(n)) continue;
      const double d = dist_query(q, omega_q, n, c);
      if (best.size() < ef || d < best.top().dist) offer(Cand{d, n});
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
  std::vector<Cand> candidates;
  candidates.reserve(pool.size());
  for (const std::uint32_t other : pool) {
    if (other == id || nodes_[other].deleted) continue;
    if (layer > nodes_[other].level) continue;
    candidates.push_back(
        Cand{metric_->distance_cached(node.v, node.omega, nodes_[other].v, nodes_[other].omega), other});
  }
  node.nbrs[l] = select(id, node.v, node.omega, candidates, layer);
}

void EcHnsw::link(std::uint32_t id, int layer, const std::vector<std::uint32_t>& selected) {
  const auto l = static_cast<std::size_t>(layer);
  nodes_[id].nbrs[l] = selected;
  for (const std::uint32_t other : selected) {
    auto& list = nodes_[other].nbrs[l];
    if (std::find(list.begin(), list.end(), id) == list.end()) list.push_back(id);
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
      begin_visit();
      mark_visited(id);
      for (const std::uint32_t dead : pending) mark_visited(dead);
      std::vector<std::uint32_t> bridges;
      std::size_t walked = 0;
      while (!pending.empty() && walked < kMaxBridged) {
        const std::uint32_t dead = pending.back();
        pending.pop_back();
        ++walked;
        if (l >= static_cast<int>(nodes_[dead].nbrs.size())) continue;
        for (const std::uint32_t x : nodes_[dead].nbrs[static_cast<std::size_t>(l)]) {
          if (!mark_visited(x)) continue;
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
  for (auto& node : nodes_) {
    if (!node.deleted) continue;
    for (auto& list : node.nbrs) list.clear();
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
  for (std::uint32_t i = 0; i < nodes_.size(); ++i) by_label_[nodes_[i].label] = i;
  visit_stamp_.assign(nodes_.size(), 0u);
  stamp_ = 0;
  tombstones_ = 0;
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
  for (const Hit& hit : from.candidates) {
    const auto it = by_label_.find(hit.label);
    if (it != by_label_.end()) cur.push_back(Cand{dist_query(q, omega_q, it->second, c), it->second});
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
  for (const Node& node : nodes_) {
    if (node.deleted) continue;
    const double d = metric != nullptr ? metric->distance(q, node.v)
                                       : metric_->distance_cached(q, omega_q, node.v, node.omega);
    all.push_back(Hit{node.label, d});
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
    out.push_back(nodes_[other].label);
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

}  // namespace conforma
