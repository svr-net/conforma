// Conforma - elliptic / spherical manifold math, the conformal scale field
// Omega(u), distance metrics and the Elliptic Conformal Geometric HNSW index
// (EC-HNSW).
//
// Mathematical conventions (docs/specification.md, section 2)
// -----------------------------------------------------------
//  * Points are unit vectors u in S^{d-1}; curvature kappa > 0, R = 1/sqrt(kappa).
//  * ip(u, v) = |<u, v>| for `model: elliptic` (antipodal points are the same
//    point), <u, v> for `model: spherical`.
//  * Base geodesic distance:  d_E(u, v) = (1/sqrt(kappa)) * acos(clip(ip, -1, 1)).
//    Angles under about 2.6 degrees are taken from the chord, 2 asin(|u -+ v| / 2),
//    because acos loses half of its digits next to 1.
//  * Conformal field:  Omega(u) = Omega_0 + sum_k w_k exp(-d_E(u, a_k)^2 / (2 sigma_k^2)),
//    multiplied by a uniform zoom factor and clamped to at least 1e-6.
//  * Conformal distance (symmetric midpoint rule):
//        d_EC(u, v) = (Omega(u) + Omega(v)) / 2 * d_E(u, v).
//
// All of this math runs as fused kernels (conforma/math.h), many distances in one kernel:
// a batch of distances from u to the points v_r is one sum kernel of the dot products <u, v_r>
// (in the order of `dot`), one map kernel of the angles (ABS, ACOS, a scale), the chord
// kernels for the pairs closer than about 2.6 degrees, and for d_EC one map kernel of
// (Omega(u) + Omega(v_r)) / 2 * d_E. Omega(u) is a batch of the anchors' distances and one
// sum kernel of w_k exp(-d^2 / (2 sigma_k^2)), in the order of math.h, added to Omega_0.
// Each kernel is offered first to the backend the manifold names (`math { backend: ... }`
// in a program); with none, the CPU runs its compiled loops.
//
// Trade-offs that callers must know about
// ---------------------------------------
//  * d_EC is NOT a metric. It is symmetric and zero on identical points, but
//    the triangle inequality fails whenever Omega is larger at the endpoints
//    than at an intermediate point (tests/test_geometry.cpp computes a
//    concrete violation). HNSW only needs a dissimilarity, but pruning
//    arguments that rely on metric properties do not hold; recall is measured,
//    never assumed.
//  * EC-HNSW is an approximate index: `search` can miss true nearest
//    neighbours. `brute_force` is the exact reference.
//  * Level sampling is stochastic; it is reproducible because the index owns
//    a seeded Rng.
//  * Concurrency: none of the classes here is thread-safe. An EcHnsw instance
//    is meant to be owned by exactly one actor (the LayerRouterActor) and
//    reached through messages.
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "conforma/common.hpp"

namespace conforma {

namespace math {
struct Backend;
}

using Vec = std::vector<double>;

enum class Model { Elliptic, Spherical };
const char* model_name(Model model) noexcept;

/// Norms at or below this value are treated as zero and replaced by the
/// deterministic fallback unit vector e_0.
inline constexpr double kNormEpsilon = 1e-12;
/// Lower clamp of the conformal factor.
inline constexpr double kOmegaFloor = 1e-6;

/// Numeric kernels. This namespace is the SIMD/GPU seam: build with
/// -DCONFORMA_SIMD=ON for the AVX2/FMA implementation of `dot`.
namespace kernels {
double dot(const double* a, const double* b, std::size_t n) noexcept;
const char* backend_name() noexcept;
}  // namespace kernels

double dot(const Vec& a, const Vec& b) noexcept;
double norm(const Vec& a) noexcept;
double clip(double x, double lo, double hi) noexcept;
/// The fallback unit vector e_0 = (1, 0, ..., 0).
Vec fallback_unit(std::size_t dim);
/// Returns v / |v|, or the fallback unit vector if |v| is zero, tiny or not finite.
Vec normalize(const Vec& v, bool* used_fallback = nullptr);
/// Great-circle interpolation between unit vectors (t in [0, 1]).
Vec slerp(const Vec& a, const Vec& b, double t);

struct Manifold {
  std::size_t dim = 3;
  double kappa = 1.0;
  Model model = Model::Elliptic;
  /// The backend each kernel of the geometry is offered first (`math { backend: ... }`);
  /// null: the CPU's compiled loops.
  const math::Backend* backend = nullptr;

  double radius() const noexcept;
  /// |<u,v>| (elliptic) or <u,v> (spherical).
  double ip(const Vec& u, const Vec& v) const noexcept;
  /// acos(clip(ip, -1, 1)) in radians (from the chord for small angles).
  double angle(const Vec& u, const Vec& v) const noexcept;
  /// d_E(u, v).
  double geodesic(const Vec& u, const Vec& v) const noexcept;
  /// d_E(u, *vs[r]) for r < count, into out: one batch of fused kernels. Each *vs[r] has at
  /// least u.size() coordinates. geodesic(u, v) is the batch of one, so the two agree.
  void geodesics(const Vec& u, const Vec* const* vs, std::size_t count, double* out) const;
  /// angle(u, *vs[r]) for r < count, into out, the same way.
  void angles(const Vec& u, const Vec* const* vs, std::size_t count, double* out) const;
  /// Largest possible d_E: pi*R/2 (elliptic) or pi*R (spherical).
  double diameter() const noexcept;
  /// v, or -v when the model is elliptic and -v lies on u's hemisphere.
  Vec representative(const Vec& u, const Vec& v) const;
  /// Point at parameter t on the geodesic from u to (the representative of) v.
  Vec arc_point(const Vec& u, const Vec& v, double t) const;
  /// Angle at vertex b between the geodesics b->a and b->c. Conformal
  /// rescaling leaves this angle unchanged.
  double vertex_angle(const Vec& a, const Vec& b, const Vec& c) const;
  /// Exact equality of points (modulo the antipodal identification).
  bool same_point(const Vec& u, const Vec& v) const noexcept;
};

struct Anchor {
  Vec a;               ///< unit vector
  double w = 0.0;      ///< weight; negative weights compress (Omega < Omega_0)
  double sigma = 1.0;  ///< width in geodesic-distance units
};

/// Smooth positive scalar field Omega(u) with dynamic anchors.
class ConformalField {
 public:
  explicit ConformalField(double omega0 = 1.0) : omega0_(omega0) {}

  double omega0() const noexcept { return omega0_; }
  void set_omega0(double omega0) noexcept;
  /// Uniform zoom factor multiplying the whole field (1 by default).
  double zoom() const noexcept { return zoom_; }
  void set_zoom(double zoom) noexcept;

  const std::vector<Anchor>& anchors() const noexcept { return anchors_; }
  std::size_t add_anchor(Anchor anchor);
  bool update_anchor(std::size_t index, double w, double sigma);
  bool move_anchor(std::size_t index, const Vec& position);
  bool remove_anchor(std::size_t index);

  double omega(const Manifold& m, const Vec& u) const noexcept;

  /// Online adaptation: one least-mean-squares step moving Omega(u) toward
  /// `target`. Anchors near u have their weights adjusted; if none is near
  /// (all basis values below 1e-3) a new anchor is created at u.
  /// Returns Omega(u) after the step.
  double adapt(const Manifold& m, const Vec& u, double target, double rate, double new_sigma = 0.5);

  /// Incremented by every mutation; lets caches detect staleness.
  std::uint64_t version() const noexcept { return version_; }

 private:
  double omega0_ = 1.0;
  double zoom_ = 1.0;
  std::vector<Anchor> anchors_;
  std::uint64_t version_ = 0;
};

/// A manifold together with its conformal field.
struct Space {
  Manifold manifold;
  ConformalField field;

  double omega(const Vec& u) const noexcept { return field.omega(manifold, u); }
  double geodesic(const Vec& u, const Vec& v) const noexcept { return manifold.geodesic(u, v); }
  /// d_EC(u, v), the symmetric midpoint conformal distance.
  double conformal(const Vec& u, const Vec& v) const noexcept;
};

/// Distance interface used for routing and for reranking. Implementations
/// may be true metrics or mere dissimilarities; `is_metric` says which.
class IDistanceMetric {
 public:
  virtual ~IDistanceMetric() = default;
  virtual double distance(const Vec& u, const Vec& v) const = 0;
  /// Fast path when Omega at both endpoints is already known (the index
  /// caches Omega per node). The default ignores the cached values.
  virtual double distance_cached(const Vec& u, double omega_u, const Vec& v, double omega_v) const {
    (void)omega_u;
    (void)omega_v;
    return distance(u, v);
  }
  /// distance_cached(u, omega_u, *vs[r], omegas[r]) for r < count, into out: the index asks
  /// for its distances in batches. The metrics of this file run a batch as a few fused
  /// kernels; this default calls distance_cached for each.
  virtual void distances_cached(const Vec& u, double omega_u, const Vec* const* vs, const double* omegas,
                                std::size_t count, double* out) const;
  virtual const char* name() const noexcept = 0;
  /// True only when the triangle inequality is guaranteed.
  virtual bool is_metric() const noexcept = 0;
};

/// d_E. A true metric.
class GeodesicMetric final : public IDistanceMetric {
 public:
  explicit GeodesicMetric(Manifold m) : m_(m) {}
  double distance(const Vec& u, const Vec& v) const override { return m_.geodesic(u, v); }
  void distances_cached(const Vec& u, double omega_u, const Vec* const* vs, const double* omegas, std::size_t count,
                        double* out) const override;
  const char* name() const noexcept override { return "geodesic"; }
  bool is_metric() const noexcept override { return true; }

 private:
  Manifold m_;
};

/// d_EC, the symmetric midpoint rule. Not a metric. Holds a non-owning
/// pointer to the Space, which must outlive the metric.
class MidpointConformalMetric final : public IDistanceMetric {
 public:
  explicit MidpointConformalMetric(const Space* space) : space_(space) {}
  double distance(const Vec& u, const Vec& v) const override { return space_->conformal(u, v); }
  double distance_cached(const Vec& u, double omega_u, const Vec& v, double omega_v) const override {
    return 0.5 * (omega_u + omega_v) * space_->manifold.geodesic(u, v);
  }
  void distances_cached(const Vec& u, double omega_u, const Vec* const* vs, const double* omegas, std::size_t count,
                        double* out) const override;
  const char* name() const noexcept override { return "conformal-midpoint"; }
  bool is_metric() const noexcept override { return false; }

 private:
  const Space* space_;
};

/// Conformal length of the base geodesic: integral of Omega along the
/// great-circle arc from u to v (composite Simpson rule with `steps`
/// sub-intervals). With steps == 1 it is the trapezoid rule, i.e. exactly the
/// midpoint formula d_EC. It is the length of one specific path, hence an
/// upper bound on the true conformal geodesic distance (a shortest path
/// would bend toward regions of small Omega); it is not a metric either.
class PathIntegralConformalMetric final : public IDistanceMetric {
 public:
  PathIntegralConformalMetric(const Space* space, std::size_t steps = 32);
  double distance(const Vec& u, const Vec& v) const override;
  const char* name() const noexcept override { return "conformal-path-integral"; }
  bool is_metric() const noexcept override { return false; }
  std::size_t steps() const noexcept { return steps_; }

 private:
  const Space* space_;
  std::size_t steps_;
};

// ---------------------------------------------------------------------------
// Level sampling and neighbour pruning (free functions so they can be tested
// in isolation; EcHnsw uses exactly these).
// ---------------------------------------------------------------------------

/// Conformal-aware level:
///   l = floor(-ln(r) * (1/ln M) * clamp(Omega(u)/Omega_0, 0.5, 2.0)^alpha),  r ~ U(0, 1].
/// `omega_ratio` is Omega(u)/Omega_0. The result is capped at `max_level`.
int sample_level(Rng& rng, std::size_t M, double omega_ratio, double alpha, int max_level);

/// How the minimum angular separation theta_min is measured during pruning.
enum class PruneAngleMode {
  /// Elliptic angle between the candidate and an already kept neighbour,
  /// acos(ip(e, r)). This is the default reading of the specification.
  PointSeparation,
  /// Angle at the query between the geodesics q->e and q->r (rejects
  /// collinear edges even when the two endpoints are far apart).
  EdgeAngle,
};

struct PruneParams {
  double gamma = 1.0;      ///< diversity factor in tau(q, e) = gamma * Omega(q)/Omega(e)
  double theta_min = 0.0;  ///< minimum angular separation in radians (0 disables)
  PruneAngleMode mode = PruneAngleMode::PointSeparation;
  bool backfill = true;    ///< refill from pruned candidates while degree < cap
};

struct PruneCandidate {
  std::uint32_t id = 0;
  const Vec* v = nullptr;
  double omega = 1.0;
  double dist = 0.0;  ///< routing distance to the query
};

/// Angular-geodesic neighbour selection. Candidates are visited in order of
/// increasing distance to q; e is kept unless, for some already kept r,
///     d(e, r) < tau(q, e) * d(q, e)        (conformal diversity), or
///     separation(e, r) < theta_min          (angular redundancy).
/// With gamma = 1 and a constant field the first rule is the classic HNSW
/// heuristic. If fewer than `cap` are kept and `backfill` is set, pruned
/// candidates are appended in order of distance. `pruned_out`, if given,
/// receives the ids rejected by the two rules (before backfill).
std::vector<std::uint32_t> prune_neighbors(const Manifold& m, const IDistanceMetric& metric,
                                           const PruneParams& params, const Vec& q, double omega_q,
                                           std::vector<PruneCandidate> candidates, std::size_t cap,
                                           std::vector<std::uint32_t>* pruned_out = nullptr);

// ---------------------------------------------------------------------------
// EC-HNSW
// ---------------------------------------------------------------------------

using Label = std::uint64_t;

struct HnswParams {
  std::size_t M = 16;        ///< degree cap on layers >= 1
  std::size_t M_max0 = 32;   ///< degree cap on layer 0 ("M_max")
  std::size_t ef_construction = 200;
  std::size_t ef_search = 64;
  double alpha = 1.0;        ///< exponent of the conformal level boost
  double gamma = 1.0;        ///< diversity factor of the pruning threshold
  double min_angle_deg = 0.0;
  PruneAngleMode prune_mode = PruneAngleMode::PointSeparation;
  bool backfill = true;
  int max_level = 24;
  std::uint64_t seed = 42;
};

struct Hit {
  Label label = 0;
  double dist = 0.0;
};

struct LayerTrace {
  int layer = 0;
  Label entry = 0;
  Label exit = 0;
  std::uint32_t hops = 0;        ///< node expansions on this layer
  std::uint32_t dist_evals = 0;  ///< distance evaluations on this layer
  double best = 0.0;             ///< best distance when leaving the layer
};

/// A "hop" is one node expansion (its adjacency list is scanned).
struct SearchStats {
  std::uint64_t hops = 0;
  std::uint64_t dist_evals = 0;
  std::vector<LayerTrace> layers;
};

/// Intermediate routing state: the candidates found on `layer`.
struct RouteState {
  int layer = 0;
  std::vector<Hit> candidates;  ///< ascending distance
};

struct GraphStats {
  std::size_t nodes = 0;       ///< stored nodes including tombstones
  std::size_t live = 0;
  std::size_t tombstones = 0;
  int max_level = -1;
  std::vector<std::size_t> nodes_per_layer;
  std::vector<std::size_t> edges_per_layer;
};

class EcHnsw {
 public:
  EcHnsw(Space space, HnswParams params);
  ~EcHnsw();
  EcHnsw(const EcHnsw&) = delete;
  EcHnsw& operator=(const EcHnsw&) = delete;

  const Space& space() const noexcept { return space_; }
  const HnswParams& params() const noexcept { return params_; }

  /// Replaces the conformal field and refreshes the cached Omega of every
  /// node. Existing edges are kept: the graph stays navigable, but it was
  /// pruned under the previous field (measure recall if that matters).
  void set_field(const ConformalField& field);
  /// Overrides the routing metric (default: MidpointConformalMetric over this
  /// index's space). The index was built for dissimilarities, not metrics.
  void set_route_metric(std::shared_ptr<const IDistanceMetric> metric);
  const IDistanceMetric& route_metric() const noexcept { return *metric_; }

  // --- dynamic maintenance -------------------------------------------------
  /// Inserts a vector (normalised with the zero-norm guard) and returns its
  /// sampled level. Throws std::invalid_argument on a duplicate label or a
  /// dimension mismatch.
  int insert(Label label, const Vec& v);
  /// Moves an existing point: repairs the lists of its former neighbours and
  /// relinks the node on every layer it lives on. In-edges from nodes that
  /// were not its out-neighbours are kept as they are (they stay valid edges).
  bool update_vec(Label label, const Vec& v);
  /// Soft delete: the node stays in the graph as a traversable tombstone but
  /// is never returned or linked to again.
  bool remove(Label label);
  /// Rewires every live node that points at a tombstone, bridging through the
  /// tombstone's own neighbours, then disconnects the tombstones. Returns the
  /// number of adjacency lists rewritten.
  std::size_t repair();
  /// repair() followed by physical removal of the tombstones (internal ids
  /// are renumbered; labels are stable). Returns the number of nodes removed.
  std::size_t compact();

  // --- queries ---------------------------------------------------------------
  /// Approximate k nearest neighbours under the routing metric. `ef` = 0 uses
  /// params.ef_search. If `rerank` is given, the ef candidates are re-scored
  /// with it before the top k are taken.
  std::vector<Hit> search(const Vec& q, std::size_t k, std::size_t ef = 0, SearchStats* stats = nullptr,
                          const IDistanceMetric* rerank = nullptr) const;
  /// Greedy descent from the top layer down to and including `to_layer`.
  RouteState descend(const Vec& q, int to_layer, SearchStats* stats = nullptr) const;
  /// Continues from `from`: greedy on the layers below from.layer, beam of
  /// width `ef` on layer 0.
  RouteState refine(const Vec& q, const RouteState& from, std::size_t ef, SearchStats* stats = nullptr) const;
  /// Re-scores hits with another metric and sorts them.
  std::vector<Hit> rerank(const Vec& q, std::vector<Hit> hits, const IDistanceMetric& metric) const;
  /// All points with routing distance <= radius found by an expanding beam.
  std::vector<Hit> search_radius(const Vec& q, double radius, std::size_t ef = 0,
                                 SearchStats* stats = nullptr) const;
  /// Points near the great-circle arc from a to b: `steps`+1 samples, k hits
  /// per sample, merged by smallest distance to the arc samples.
  std::vector<Hit> search_arc(const Vec& a, const Vec& b, std::size_t steps, std::size_t k_per_step,
                              SearchStats* stats = nullptr) const;
  /// Exact reference: scans every live node.
  std::vector<Hit> brute_force(const Vec& q, std::size_t k, const IDistanceMetric* metric = nullptr) const;
  std::vector<Hit> brute_force_radius(const Vec& q, double radius) const;

  // --- introspection -----------------------------------------------------------
  bool contains(Label label) const;
  /// Top layer of the node, or -1 if the label is unknown or deleted.
  int level_of(Label label) const;
  const Vec* vector_of(Label label) const;
  std::vector<Label> neighbors(Label label, int layer) const;
  std::size_t size() const noexcept { return live_; }
  std::size_t tombstones() const noexcept { return tombstones_; }
  int max_level() const noexcept { return max_level_; }
  GraphStats graph_stats() const;
  /// Structural self-check (degree caps, valid ids, no self loops or
  /// duplicates, level consistency). Returns false and fills `why` on failure.
  bool check_invariants(std::string* why = nullptr) const;

 private:
  struct Node;
  struct Cand;
  struct Counters;
  static constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

  std::size_t cap(int layer) const noexcept { return layer == 0 ? params_.M_max0 : params_.M; }
  double dist_query(const Vec& q, double omega_q, std::uint32_t id, Counters& c) const;
  /// The routing distances from q to the nodes ids[0 .. count), into out: one batch.
  void dist_batch(const Vec& q, double omega_q, const std::uint32_t* ids, std::size_t count, double* out,
                  Counters& c) const;
  std::vector<Cand> search_layer(const Vec& q, double omega_q, const std::vector<Cand>& entries,
                                 std::size_t ef, int layer, Counters& c, std::uint32_t exclude) const;
  std::vector<std::uint32_t> select(std::uint32_t self, const Vec& q, double omega_q,
                                    const std::vector<Cand>& candidates, int layer) const;
  void link(std::uint32_t id, int layer, const std::vector<std::uint32_t>& selected);
  void connect_from_top(std::uint32_t id);
  void reselect(std::uint32_t id, int layer, const std::vector<std::uint32_t>& extra);
  void pick_new_entry();
  bool mark_visited(std::uint32_t id) const;
  void begin_visit() const;
  void record_layer(SearchStats* stats, int layer, std::uint32_t entry, const std::vector<Cand>& out,
                    const Counters& before, const Counters& after) const;

  Space space_;
  HnswParams params_;
  PruneParams prune_;
  std::shared_ptr<const IDistanceMetric> metric_;
  std::vector<Node> nodes_;
  std::unordered_map<Label, std::uint32_t> by_label_;
  std::uint32_t entry_ = kNone;
  int max_level_ = -1;
  std::size_t live_ = 0;
  std::size_t tombstones_ = 0;
  Rng rng_;
  // Search scratch space; the reason the index is single-threaded.
  mutable std::vector<std::uint32_t> visit_stamp_;
  mutable std::uint32_t stamp_ = 0;
  // The batch a search hands to the metric: the nodes, their points and their Omega.
  mutable std::vector<std::uint32_t> batch_ids_;
  mutable std::vector<const Vec*> batch_points_;
  mutable std::vector<double> batch_omegas_;
  mutable std::vector<double> batch_dists_;
};

}  // namespace conforma
