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
//  * Concurrency: an EcHnsw instance is meant to be owned by exactly one actor
//    (the LayerRouterActor) and reached through messages, which serialise every
//    change. Its const queries keep their search state per thread (no member is
//    written by a search), so any number of threads may search one index at once
//    while nothing changes it: search_batch and the search phase of insert_batch
//    do that, on threads that claim work by fetch-add and are awaited by spinning
//    (no lock, no join). Changing an index while another thread searches it is a
//    data race; nothing here guards against it.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

#include "conforma/common.hpp"
#include "conforma/map.hpp"

namespace conforma {

class KernelPool;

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

  /// Puts back a field as it was saved: the anchors' positions are taken as they are (they
  /// were normalised when added), so a loaded field gives the saved values to the last digit.
  void restore(double omega0, double zoom, std::vector<Anchor> anchors);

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
  /// True when distances may be asked from several threads at once (the batches of
  /// EcHnsw::search_batch and insert_batch). False unless a metric says otherwise.
  virtual bool concurrent() const noexcept { return false; }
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
  bool concurrent() const noexcept override { return m_.backend == nullptr; }
  const Manifold& manifold() const noexcept { return m_; }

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
  bool concurrent() const noexcept override { return space_->manifold.backend == nullptr; }
  const Space* space() const noexcept { return space_; }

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
  bool concurrent() const noexcept override { return space_->manifold.backend == nullptr; }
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
  /// Router channels by grade: a channel each for points, point pairs, circles and lines,
  /// spheres and planes. An entry links only to entries of its grade, each channel has its
  /// own entry point and levels, and an entry's level comes from its key (key_level), not
  /// from the Rng. Entries that meet are linked across the channels (EcHnsw::meets).
  bool channels = false;
  /// The bytes the index's spans may hold in memory (0: no limit). Past it, trim() writes the
  /// spans used least lately to a file of the index's own and lets them go; a span is read
  /// back when it is next used.
  std::size_t memory = 0;
};

/// What an entry of an index with channels is: a point (grade 1), a point pair (2), a circle
/// or a line (3), a sphere or a plane (4). The entries of an index without channels are None.
enum class Grade : std::uint8_t { None = 0, Point = 1, Pair = 2, Circle = 3, Sphere = 4 };

/// How an entry meets another, said of the first. Inside: in the closed ball of a sphere (a
/// plane is a sphere whose radius is a quarter turn); Holds: the converse. On: a point on a
/// sphere's boundary, a point on a circle or a line, a pair whose ends are on a circle;
/// Through: the converse. End: a point that ends a pair; Joins: a pair, of its ends.
/// Overlaps: two spheres that cross (they share more than a point and neither holds the
/// other: some of one are the other); its own converse.
enum class Meet : std::uint8_t { Inside = 1, Holds = 2, On = 3, Through = 4, End = 5, Joins = 6, Overlaps = 7 };
/// "inside", "holds", "on", "through", "end", "joins", "overlaps".
const char* meet_name(Meet how) noexcept;
/// The Meet of a name meet_name gives; false for any other name.
bool meet_from_name(const std::string& name, Meet& out) noexcept;

/// The level of an entry whose key is `key`: sample_level's distribution, drawn from a hash of
/// the key instead of an Rng, so that the same entries always get the same levels.
int key_level(std::uint64_t key, std::size_t M, double omega_ratio, double alpha, int max_level);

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

/// How two entries of an index meet, each a cap (a closed ball of the manifold: a centre
/// and a geodesic radius, its scope) or a point (radius 0). d is d_E between the centres;
/// every field is exact given d, because d_E is a true metric and a geodesic reaches every
/// distance up to the diameter.
struct CapRelation {
  double d = 0.0;      ///< d_E(c_a, c_b)
  double gap = 0.0;    ///< max(0, d - r_a - r_b): how far apart the boundaries are
  double depth = 0.0;  ///< r_a - d - r_b: >= 0 exactly when a contains b (how far inside)
  double lens = 0.0;   ///< max(0, min(r_a + r_b - d, 2 min(r_a, r_b))): the lens along the centres
  /// "equal", "contains" (a holds b), "inside" (b holds a), "overlaps" (a proper lens),
  /// "touches" (the boundaries meet in a point) or "disjoint".
  const char* relation = "disjoint";
};

/// The records of a saved index (conforma/space_file.hpp writes and reads them).
namespace spacefile {
class Writer;
class In;
}  // namespace spacefile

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
  /// The pool whose threads take the batches' work (kernel.hpp; it lives longer than the index). None: a batch
  /// starts threads of its own.
  void set_loops(KernelPool* loops) noexcept { loops_ = loops; }
  const IDistanceMetric& route_metric() const noexcept { return *metric_; }

  // --- dynamic maintenance -------------------------------------------------
  /// Inserts a vector (normalised with the zero-norm guard) and returns its
  /// sampled level. Throws std::invalid_argument on a duplicate label or a
  /// dimension mismatch.
  int insert(Label label, const Vec& v);
  /// insert(label, v) for an entry with a scope and tags: `radius` > 0 makes it a cap (a
  /// ball of geodesic radius `radius` centred on v; a radius over the diameter is the
  /// diameter, the whole space), and each tag is one the filtered searches can ask for.
  /// The graph routes on the centre either way.
  int insert(Label label, const Vec& v, double radius, const std::vector<std::string>& tags);
  /// Many inserts at once, in the order given; returns how many. The search for each new
  /// entry's neighbours runs on `threads` threads (0: one per core, at most 16) over the
  /// graph as it was before the part of the batch (up to 256 entries) the entry is in;
  /// then, on one thread and in order, each entry is linked to the best of what it found
  /// and of the entries of its part before it (exact distances). Levels are drawn in order
  /// from the index's Rng. The result does not depend on the number of threads, but it is
  /// not the graph one insert after another builds (recall is measured, not assumed).
  /// Throws, inserting nothing, on a duplicate label or a wrong dimension.
  std::size_t insert_batch(const std::vector<Label>& labels, const std::vector<Vec>& vs, unsigned threads = 0);
  /// insert_batch for points of an index with channels: entry i's level from keys[i] (none: the
  /// keys of the labels). What each new point meets is found on the threads and linked in order.
  std::size_t insert_batch(const std::vector<Label>& labels, const std::vector<Vec>& vs, const std::vector<std::uint64_t>& keys,
                           unsigned threads = 0);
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
  /// search() for many queries: queries[i]'s hits in place i, the same hits and digits
  /// search() gives, the queries shared out among `threads` threads (0: one per core, at
  /// most 16; one when the routing metric is not concurrent()).
  std::vector<std::vector<Hit>> search_batch(const std::vector<Vec>& queries, std::size_t k, std::size_t ef = 0,
                                             unsigned threads = 0) const;

  // --- tags and the filter inside the beam ----------------------------------------
  /// Adds a tag to an entry (false if the label is unknown or the entry has it already).
  bool add_tag(Label label, const std::string& tag);
  bool remove_tag(Label label, const std::string& tag);
  /// The entry's tags in the order they were first used in the index.
  std::vector<std::string> tags_of(Label label) const;
  /// How search_tagged finds the entries with a tag.
  enum class TagPlan {
    Auto,  ///< Scan when the tag is selective enough that a scan costs less (see below), else Beam.
    Beam,  ///< The filter inside the beam: approximate.
    Scan,  ///< Every entry with the tag: exact, brute_force_tagged.
  };
  /// The k nearest entries that carry `tag`. With Beam, the filter acts inside the beam on
  /// layer 0: every entry still routes the search, but only those with the tag fill the
  /// beam's results, so the search goes on until it holds k of them (or has reached every
  /// entry it can); approximate, as search() is. Such a beam evaluates about
  /// ef * M_max0 * live / m distances for a tag on m entries, a scan m: Auto scans when
  /// m * m <= ef * M_max0 * live, so a rare tag is answered exactly and fast.
  std::vector<Hit> search_tagged(const Vec& q, std::size_t k, const std::string& tag, std::size_t ef = 0,
                                 SearchStats* stats = nullptr, TagPlan plan = TagPlan::Auto) const;
  /// The same by scanning the entries with the tag (a list kept for each tag): exact.
  std::vector<Hit> brute_force_tagged(const Vec& q, std::size_t k, const std::string& tag) const;
  /// The entries that carry the tag, removed ones included until compact().
  std::size_t tag_count(const std::string& tag) const;

  // --- caps: entries with a scope -------------------------------------------------
  /// Changes an entry's radius (0 makes it a point again). False if the label is unknown.
  bool set_radius(Label label, double radius);
  /// The entry's radius, or -1 if the label is unknown.
  double radius_of(Label label) const;
  /// How the entries a and b meet. Throws std::invalid_argument on an unknown label.
  CapRelation relate(Label a, Label b) const;
  /// The caps whose ball holds q: Hit.dist is the cap's radius, the smallest (the most
  /// specific) first. Exact: one scan of the caps, the distances in batches of kernels.
  std::vector<Hit> caps_containing(const Vec& q) const;
  /// The caps that hold the entry `label` (a point or a cap), itself left out; as above.
  std::vector<Hit> caps_over(Label label) const;
  /// The entries (points and caps) inside the cap `label`, itself left out: Hit.dist is
  /// d_E from the cap's centre to theirs, the nearest first. Exact: one scan of every entry.
  std::vector<Hit> caps_under(Label label) const;
  /// The caps that overlap the entry `label` without either holding the other: Hit.dist is
  /// d - r_a - r_b (negative: the deepest lens first). Exact.
  std::vector<Hit> caps_overlapping(Label label) const;
  /// The k caps nearest to the entry `label` that do not meet it: Hit.dist is the gap
  /// d - r_a - r_b (> 0), the smallest first. Exact.
  std::vector<Hit> caps_disjoint(Label label, std::size_t k) const;

  // --- router channels by grade (HnswParams::channels) ---------------------------------
  // Each grade is a graph of its own: an entry links only to entries of its grade, from the
  // channel's own entry point, at the level its key gives. The links across channels say
  // where objects meet, found exactly at the insert (no tolerance but 1e-9 of the diameter,
  // within which a point counts as on a boundary, a circle or a line): a point inside a
  // sphere or on it, on a circle or a line, at the end of a pair; a pair, a circle or a
  // sphere inside a sphere; a pair on a circle. Containment is kept as its direct links (to
  // the smallest spheres that hold an entry), so a walk up or down them is every sphere that
  // holds it or everything inside it. Each throws std::invalid_argument on an index without
  // channels, an unknown label, an end that is no point, or a label already present.

  /// A point (grade 1); its level from `key`.
  int insert_point(Label label, const Vec& v, std::uint64_t key, const std::vector<std::string>& tags = {});
  /// A sphere (grade 4): the closed ball of geodesic radius `radius` > 0 about `centre` (a
  /// radius of a quarter turn, pi / (2 sqrt(kappa)), is a plane: its boundary is a great sphere).
  int insert_sphere(Label label, const Vec& centre, double radius, std::uint64_t key, const std::vector<std::string>& tags = {});
  /// A sphere put where it fits, with its spheres of `within` (each a live sphere; one at
  /// least). It fits where it lies in one of `within` at least, in no sphere but those of
  /// `within` and the spheres that hold them, holds no entry and crosses no sphere past its
  /// centre. It goes at `centre` with `radius` when that fits and lies in every sphere of
  /// `within`; else in the lens of all of them, or of all but one, and so on (left out first:
  /// the one that meets the fewest of the rest, missing them by most; when each meets every
  /// other, the one the point deepest in them lies furthest out of; then the smallest): about
  /// the point deepest inside them, no larger than `radius` nor than half of how deep that
  /// point is; the proposal, when it fits, is kept unless that lies in more of them; in none
  /// together, in one alone, the widest first. Which of `within` it lies in does not depend on
  /// their order. Returns the labels of `within` it lies in, in their order; none when it fits
  /// nowhere, and then it is not put in. A radius of 0 is a point, put where it lies in the
  /// spheres in the same way: in as many of `within` as it can lie in together, in no other
  /// sphere, and not on an entry.
  std::vector<Label> fit_sphere(Label label, const Vec& centre, double radius, const std::vector<Label>& within, std::uint64_t key,
                                const std::vector<std::string>& tags = {});
  /// Many points put where they fit, each as fit_sphere puts one of radius 0, in the order given: labels[i] about centres[i]
  /// in spheres of withins[i], its level from keys[i], with tags[i] (no tags at all: an empty list). Their places are found
  /// and linked on up to `threads` threads (as insert_batch), and are the same on any number. Which of its spheres each lies
  /// in; none for one that fits nowhere, which is not put in.
  std::vector<std::vector<Label>> fit_points(const std::vector<Label>& labels, const std::vector<Vec>& centres,
                                             const std::vector<std::vector<Label>>& withins, const std::vector<std::uint64_t>& keys,
                                             const std::vector<std::vector<std::string>>& tags = {}, unsigned threads = 0);
  /// The pair of the points a and b (grade 2), routed at the middle of the arc between them;
  /// its radius is half the arc. In an elliptic space b is taken on a's side.
  int insert_pair(Label label, Label a, Label b, std::uint64_t key, const std::vector<std::string>& tags = {});
  /// The circle through the points a, b and c (grade 3): the sphere's section by the plane of
  /// the three, routed at its centre on the sphere (a great circle, a line, at a). In an
  /// elliptic space b and c are taken on a's side. Throws when two of them are one point.
  int insert_circle(Label label, Label a, Label b, Label c, std::uint64_t key, const std::vector<std::string>& tags = {});
  /// Why the pair (two points) or the circle (three) through `points` cannot be made: the
  /// message insert_pair or insert_circle would throw, empty when it can.
  std::string shape_error(const std::vector<Label>& points) const;
  /// The points the pair or circle `label` was made from that are still there, in the order
  /// given when it was made; none for any other entry.
  std::vector<Label> ends(Label label) const;
  /// The entry's grade: None for an unknown label or an index without channels.
  Grade grade_of(Label label) const;
  /// The live entries `label` meets as `how` (direct links), by label.
  std::vector<Label> meets(Label label, Meet how) const;
  /// Every sphere whose closed ball holds the entry, walked up the links: Hit.dist is its
  /// radius, the smallest first (the most specific).
  std::vector<Hit> over(Label label) const;
  /// Every entry inside the sphere `label`, walked down the links: Hit.dist is d_E from the
  /// sphere's centre to the entry's, the nearest first. Nothing for an entry that is no sphere.
  std::vector<Hit> under(Label label) const;
  /// The k nearest entries of one grade, searched in its channel only (approximate).
  std::vector<Hit> search_grade(const Vec& q, Grade grade, std::size_t k, std::size_t ef = 0) const;
  /// A search that starts in one grade and answers in another: the entries of grade `to` that
  /// the ef nearest of grade `from` meet (their direct links), the k nearest to q of them.
  std::vector<Hit> search_across(const Vec& q, Grade from, Grade to, std::size_t k, std::size_t ef = 0) const;
  /// Coarser: the entry of the same channel that a search for this entry's point reaches one
  /// level above its top level (the express lane over it); itself on its channel's top level.
  Label level_up(Label label) const;
  /// Finer: the entry's links one level below its top level, live entries only (none on level 0).
  std::vector<Label> level_down(Label label) const;

  // --- edges: tagged links from one entry to another, found from either end ----------
  /// An edge from `from` to `to` with the tag `tag`: entries of the index, of any grade; an
  /// edge has no name and no place in the search graph. An edge made twice is there twice.
  /// Throws for a label the index does not hold, or an edge from an entry to itself.
  void insert_edge(Label from, Label to, const std::string& tag);
  /// Many edges, as insert_edge one after another in the order given; each is checked before
  /// any is made. The lists are filled span by span: with a memory limit, the spans out of
  /// memory that the next ones need are read back ahead on `threads` threads (0: the cores, at
  /// most 16), so that each span is read once a batch, not once an edge.
  std::size_t insert_edges(const std::vector<Label>& froms, const std::vector<Label>& tos, const std::vector<std::string>& tags,
                           unsigned threads = 0);
  /// Removes every edge from `from` to `to` with the tag: how many there were.
  std::size_t remove_edge(Label from, Label to, const std::string& tag);
  /// The edges out of `label` (to: the other end) or into it: the other end's label and the
  /// tag's id (tag_name), in the order they were made. None for a label the index does not hold.
  std::vector<std::pair<Label, std::uint32_t>> edges_out(Label label) const;
  std::vector<std::pair<Label, std::uint32_t>> edges_in(Label label) const;
  /// An edge: its two ends' labels and its tag's id.
  struct Edge {
    Label from = 0;
    std::uint32_t tag = 0;
    Label to = 0;
  };
  /// The edges that come from `from` or an entry that lies in it (under), go to `to` or an entry that lies in it, and carry
  /// one of `tags`; an end or tags not given (null) may be any. By the entry each comes from, then the one it goes to, in the
  /// order they were put in, then the tag, in the order of first use. Goes along whichever is least: the edges out of the
  /// entries of one end, those into the entries of the other, or those of the tags.
  std::vector<Edge> edges_within(const Label* from, const std::vector<std::string>* tags, const Label* to);
  /// The number of edges.
  std::size_t edge_count() const noexcept { return edge_count_; }
  /// The name of a tag by its id.
  std::string_view tag_name(std::uint32_t tag) const { return tag_names_.name_at(tag); }

  // --- the graph, for reasoning -----------------------------------------------------
  /// Breadth-first over the live entries of layer 0 from `start`, at most `hops` links
  /// away and at most `limit` entries: Hit.dist is the routing distance from `start`; the
  /// entries one hop away first, each hop by distance (then label). `start` is left out.
  std::vector<Hit> expand(Label start, std::size_t hops, std::size_t limit) const;
  /// The fewest links of layer 0 from `from` to `to` through live entries, both ends
  /// included; empty when `to` is more than `max_hops` links away or not reached. Of the
  /// shortest paths, the one whose entries come first in breadth-first order (neighbour
  /// lists in their stored order).
  std::vector<Label> graph_path(Label from, Label to, std::size_t max_hops) const;

  // --- persistence (conforma/space_file.hpp) ----------------------------------------
  /// Writes the index's records: all of them when `full` (or when its nodes were renumbered
  /// since the last save), otherwise only what changed since the last save - the new
  /// entries, the lists, flags, tags and radii that changed, the tags first used - and the
  /// state. Marks the index saved. Returns false (with the writer's reason) on an I/O error;
  /// the next save then writes everything.
  bool save_records(spacefile::Writer& out, bool full);
  /// True when the next save_records(out, false) would have to write everything.
  bool needs_full_save() const noexcept { return renumbered_; }
  /// Reads one record into an index being loaded (an empty one). Throws on a record that
  /// does not fit (an id out of order, a wrong length, a value out of range).
  void load_record(std::uint8_t type, spacefile::In& in);
  /// Ends a load: checks the structure (check_invariants) and the counters, and marks the
  /// index saved. Throws std::runtime_error with the reason if they do not hold.
  void finish_load();
  /// What the index holds in memory, in bytes (vectors, lists, tags and maps as allocated;
  /// the allocator's own overhead is not counted).
  std::uint64_t memory_bytes() const;
  /// A digest of the live labels that does not depend on their order: the sum of
  /// Rng::mix(label, 0). A load checks the directory of names against it.
  std::uint64_t label_digest() const;

  // --- introspection -----------------------------------------------------------
  bool contains(Label label) const;
  /// Top layer of the node, or -1 if the label is unknown or deleted.
  int level_of(Label label) const;
  /// The entry's point (unit length), or null if the label is unknown. The index keeps its
  /// points in one array; this is a copy made on the first call, which stays valid until the
  /// entry's point changes, the entry is removed by compact(), or the index is destroyed.
  const Vec* vector_of(Label label) const;
  /// Copies the entry's point (unit length) into out, keeping no copy of its own; false if
  /// the label is unknown.
  bool point_of(Label label, Vec& out) const;
  /// The entry's links on `layer`, live entries only, in their stored order.
  std::vector<Label> neighbors(Label label, int layer) const;
  std::size_t size() const noexcept { return live_; }
  std::size_t tombstones() const noexcept { return tombstones_; }
  int max_level() const noexcept { return max_level_; }
  GraphStats graph_stats() const;
  /// Structural self-check (degree caps, valid ids, no self loops or
  /// duplicates, level consistency). Returns false and fills `why` on failure.
  bool check_invariants(std::string* why = nullptr) const;

  // --- memory -------------------------------------------------------------------------
  /// With a memory limit: the spans not used since the last trim are written out and let go,
  /// the least lately used first, until those in memory fit the limit. Call it where no
  /// pointer into the index's storage is held: between calls, as the engine does after each
  /// message; the index calls it itself inside its own long runs (batches, loads, saves).
  void trim();
  /// The limit (0: none); setting it trims.
  void set_memory(std::size_t bytes);
  std::size_t memory_limit() const noexcept { return params_.memory; }
  /// How many spans there are, how many are in memory, and how many times a span was written
  /// out and read back.
  struct SpanStats {
    std::size_t spans = 0;
    std::size_t in_memory = 0;
    std::uint64_t written = 0;
    std::uint64_t read = 0;
  };
  SpanStats span_stats() const;

 private:
  struct Node;
  struct Cand;
  struct Counters;
  static constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

  /// Memory that starts on a cache line: a point of 8 coordinates, or a multiple of 8, then
  /// takes whole lines and no more.
  template <class T>
  struct LineAllocator {
    using value_type = T;
    LineAllocator() = default;
    template <class U>
    LineAllocator(const LineAllocator<U>&) noexcept {}
    T* allocate(std::size_t n) { return static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t{64})); }
    void deallocate(T* p, std::size_t) noexcept { ::operator delete(p, std::align_val_t{64}); }
    friend bool operator==(const LineAllocator&, const LineAllocator&) noexcept { return true; }
    friend bool operator!=(const LineAllocator&, const LineAllocator&) noexcept { return false; }
  };

  std::size_t cap(int layer) const noexcept { return layer == 0 ? params_.M_max0 : params_.M; }
  // --- storage: what each node holds, in spans of kSpan node ids (see Span) ---
  // The accessors are defined in geometry.cpp, the one file that uses them. A pointer or a
  // reference they give stays good until the next trim(), which runs only where none is held.
  struct Span;
  struct Slot;
  static constexpr std::uint32_t kSpanBits = 8;
  static constexpr std::uint32_t kSpan = 1u << kSpanBits;
  /// The span of node `id`, brought in when it is out; `write`: it will change (it is kept
  /// until it is written out, before it may go).
  Span& span_of(std::uint32_t id, bool write) const;
  /// The bytes a span holds in memory.
  static std::size_t span_bytes(const Span& s);
  /// A span written out, read back into its slot (the copy another thread put there first wins).
  Span* bring_in(Slot& slot) const;
  void write_out(Slot& slot, const Span& span);
  std::vector<std::uint8_t> encode_span(const Span& span) const;
  std::unique_ptr<Span> decode_span(const std::vector<std::uint8_t>& bytes) const;
  /// trim(), within the index's own runs: only when the spans in memory may have outgrown the
  /// limit since the last one.
  void trim_now();
  std::size_t clock_ = 0;               ///< the clock's hand: where in resident_ trim looks next
  // The slots whose spans are in memory, as trim knows them, and those that came into memory
  // since (a stack any thread pushes onto by compare-exchange; trim takes it whole), so that a
  // trim costs what is in memory, not the whole index.
  std::vector<std::uint32_t> resident_;
  struct Arrival {
    std::uint32_t slot;
    Arrival* next;
  };
  mutable std::atomic<Arrival*> arrivals_{nullptr};
  void arrived(std::uint32_t slot) const;
  void take_arrivals();
  int spill_ = -1;                      ///< the file spans are written to (-1: none yet)
  std::uint64_t spill_end_ = 0;         ///< its length
  std::uint64_t written_ = 0;           ///< spans written out
  mutable std::atomic<std::uint64_t> read_{0};  ///< spans read back
  std::size_t since_trim_ = 0;          ///< nodes added or changed since the last trim (trim_now)
  /// vector_of's copy of node id's point: dropped when the point changes or the node moves.
  void drop_view(std::uint32_t id);
  void move_view(std::uint32_t from, std::uint32_t to);  ///< compact: the copy goes with the node
  inline const double* row(std::uint32_t id) const;
  inline double* row(std::uint32_t id);
  inline bool dead(std::uint32_t id) const;
  inline void set_dead(std::uint32_t id, bool dead);
  inline double omega_of(std::uint32_t id) const;
  inline void set_omega(std::uint32_t id, double omega);
  inline const Node& node(std::uint32_t id) const;
  inline Node& node_w(std::uint32_t id);
  inline std::uint8_t grade_byte(std::uint32_t id) const;
  inline void set_grade(std::uint32_t id, std::uint8_t grade);
  inline const std::uint32_t* block0(std::uint32_t id) const;
  inline std::uint32_t* block0_w(std::uint32_t id);
  /// The words of the links of `id` on `layer`: the count, then the ids.
  inline std::uint32_t* block_w(std::uint32_t id, int layer);
  /// The links of `id` on `layer` (at most its level): *count ids from the pointer.
  inline const std::uint32_t* links(std::uint32_t id, int layer, std::size_t* count) const;
  const std::uint32_t* upper_links(std::uint32_t id, int layer, std::size_t* count) const;
  std::vector<std::uint32_t> links_of(std::uint32_t id, int layer) const;
  void set_links(std::uint32_t id, int layer, const std::uint32_t* ids, std::size_t count);
  /// Keeps the first `kept` node ids, each as it is, and drops the rest.
  void shrink_to(std::uint32_t kept);
  /// Appends a node and its storage (no links yet); returns its id.
  std::uint32_t add_node(Label label, const Vec& unit, double omega, int level);
  /// Omega at the node's point.
  double omega_at(std::uint32_t id) const;
  // --- distances ---
  /// The routing distances from q (with Omega(q) = omega_q) to the points rows[j], whose Omega
  /// are omegas[j], j < count, into out: the built-in metrics run their batch of kernels on
  /// the rows themselves; any other metric is handed copies of the points. A distance that is
  /// surely at least `limit` may come out as +infinity instead (the built-in metrics then skip
  /// its exact value); every distance under the limit is exact.
  void route_rows(const double* q, double omega_q, const double* const* rows, const double* omegas, std::size_t count,
                  double* out, double limit = std::numeric_limits<double>::infinity()) const;
  double dist_query(const double* q, double omega_q, std::uint32_t id, Counters& c) const;
  /// The routing distances from q to the nodes ids[0 .. count), into out: one batch (with
  /// route_rows' `limit`).
  void dist_batch(const double* q, double omega_q, const std::uint32_t* ids, std::size_t count, double* out,
                  Counters& c, double limit = std::numeric_limits<double>::infinity()) const;
  /// The beam search of one layer: the ef nearest live nodes found from `entries`, ascending,
  /// into out (which may be `entries` itself).
  void search_layer(const double* q, double omega_q, const std::vector<Cand>& entries, std::size_t ef, int layer,
                    Counters& c, std::uint32_t exclude, std::vector<Cand>& out) const;
  std::vector<std::uint32_t> select(std::uint32_t self, const double* q, double omega_q,
                                    const std::vector<Cand>& candidates, int layer) const;
  /// Writes `selected` as the list of id on `layer`, and links each of them back to id.
  void link(std::uint32_t id, int layer, const std::vector<std::uint32_t>& selected);
  /// The link back from `other` to `id` on `layer`: appended while other's list has room, else
  /// that list chosen again with id. Writes only other's list and marks nothing for the next
  /// save; false when id was in the list already.
  bool link_back(std::uint32_t other, int layer, std::uint32_t id);
  void connect_from_top(std::uint32_t id);
  /// The list of id on `layer` chosen again (the rules of select) from itself and `extra`;
  /// choose_again writes only that list and marks nothing for the next save.
  void reselect(std::uint32_t id, int layer, const std::uint32_t* extra, std::size_t extra_count);
  void choose_again(std::uint32_t id, int layer, const std::uint32_t* extra, std::size_t extra_count);
  /// The live node of channel ch on the highest level as its entry point (none: kNone, -1).
  void pick_new_entry(int ch);
  void record_layer(SearchStats* stats, int layer, std::uint32_t entry, const std::vector<Cand>& out,
                    const Counters& before, const Counters& after) const;
  /// Points the built-in routing metrics at their manifold (route_), after the metric changed.
  void refresh_route() noexcept;
  /// The search state of the calling thread (visit marks, heaps and the batch buffers), sized for
  /// this index: searches write nothing of the index, so threads can search it together.
  struct Scratch;
  static Scratch& scratch();
  void search_layer_tagged(const double* q, double omega_q, const std::vector<Cand>& entries, std::size_t ef, Counters& c,
                           std::uint32_t tag, std::vector<Cand>& out) const;
  bool has_tag(std::uint32_t id, std::uint32_t tag) const noexcept;
  std::uint32_t tag_id(const std::string& tag) const noexcept;
  std::uint32_t id_of(Label label) const;    ///< the live node of a label, else kNone
  void know_labels();                        ///< makes ids_ again, with room for as many more
  std::uint32_t node_of(Label label) const;  ///< throws std::invalid_argument when unknown
  double clamp_radius(double radius) const;
  CapRelation relation_of(std::uint32_t a, std::uint32_t b, double d) const noexcept;
  /// d_E from the point `from` to each node of ids, into out (batches of kernels).
  void geodesic_batch(const double* from, const std::vector<std::uint32_t>& ids, std::vector<double>& out) const;
  std::vector<std::uint32_t> live_caps() const;
  /// Runs body(i) for i in [0, n) on up to `threads` threads: those of the pool given (set_loops), else
  /// detached helpers that claim runs of items by fetch-add; the caller works too and spins until
  /// the helpers are out.
  void parallel_for(std::size_t n, unsigned threads, const std::function<void(std::size_t)>& body) const;
  /// One new entry of a batch: what the parallel phase found for it on each layer.
  struct Found;
  /// insert_batch, with what holds each new point (the smallest spheres, sorted) when that is known: null, it is searched for.
  std::size_t insert_batch(const std::vector<Label>& labels, const std::vector<Vec>& vs, const std::vector<std::uint64_t>& keys,
                           const std::vector<std::vector<std::uint32_t>>* held_by, unsigned threads);
  void find_for(std::uint32_t id, Found& out) const;
  // What changed since the last save, for the next incremental save.
  enum Dirty : std::uint8_t { kDirtyLinks = 1, kDirtyMeta = 2, kDirtyNode = 4, kDirtyMeets = 8 };
  void touch(std::uint32_t id, std::uint8_t what);

  Space space_;
  HnswParams params_;
  PruneParams prune_;
  std::shared_ptr<const IDistanceMetric> metric_;
  KernelPool* loops_ = nullptr;      ///< whose threads the batches run on (set_loops)
  const Manifold* route_ = nullptr;  ///< the manifold of a built-in routing metric, else null
  bool route_conformal_ = false;     ///< route_ is that of d_EC (else d_E)
  std::size_t dim_ = 0;
  std::size_t stride0_ = 0;  ///< words of a node's links on layer 0: the count, then M_max0 ids
  std::size_t stride_ = 0;   ///< and on each layer above it: the count, then M_max ids
  std::uint32_t count_ = 0;  ///< node ids given out: 0 .. count_ - 1
  /// The spans, one slot each (a slot stays where it is; its span may be out of memory).
  mutable std::vector<std::unique_ptr<Slot>> slots_;
  std::vector<Label> labels_;  ///< by node id: they stay in memory when a span goes
  SlotTable ids_;              ///< the node ids by their labels, the removed ones too
  // The router channels: channel 0 is the one graph of an index without channels; with
  // channels, channel g holds the entries of grade g. Each has its entry point, its top level
  // and its count of live entries; max_level_ is the top level of all of them.
  static constexpr std::size_t kChannels = 5;
  std::array<std::uint32_t, kChannels> entry_{kNone, kNone, kNone, kNone, kNone};
  std::array<int, kChannels> top_{-1, -1, -1, -1, -1};
  std::array<std::size_t, kChannels> clive_{};
  int max_level_ = -1;
  std::size_t live_ = 0;
  std::size_t tombstones_ = 0;
  Rng rng_;
  // Tags: the names in the order of first use; each node holds the ids of its own, sorted.
  NameTable tag_names_;
  /// The id of a tag, given one when it is new.
  std::uint32_t intern_tag(const std::string& tag);
  /// An edge as one end keeps it: the other end and the tag.
  struct EdgeRef {
    std::uint32_t other = 0;
    std::uint32_t tag = 0;
  };
  std::size_t edge_count_ = 0;
  /// The edges of each tag, by its id: the channel edges_within goes along when it is given a tag. Made the first time it is
  /// asked for one and kept from then on; made again after the entries' ids have changed (compact, load).
  struct EdgeEnds {
    std::uint32_t from = 0;
    std::uint32_t to = 0;
    bool operator==(const EdgeEnds&) const = default;
  };
  std::vector<std::vector<EdgeEnds>> tag_edges_;
  bool tag_edges_known_ = false;
  void know_tag_edges();
  void forget_tag_edges();
  /// An edge made or removed, in the list of its tag, when the lists are known.
  void note_tag_edge(std::uint32_t from, std::uint32_t to, std::uint32_t tag, bool removed);
  /// An edge made or removed since the last save, in order: what the next save appends.
  struct EdgeOp {
    std::uint32_t from = 0;
    std::uint32_t to = 0;
    std::uint32_t tag = 0;
    bool removed = false;
  };
  std::vector<EdgeOp> edge_journal_;
  // With a memory limit, a log of edges longer than an eighth of it is let go: the next save
  // then writes every edge, after a mark that clears those the file holds.
  bool edges_whole_ = false;
  void journal_edge(const EdgeOp& op);
  /// Adds or removes one edge between node ids (removing: every such edge; how many).
  std::size_t apply_edge(const EdgeOp& op);
  /// The edges of a node that goes, removed (and written down for the next save).
  void drop_edges(std::uint32_t id);
  std::vector<ShortList<std::uint32_t>> tag_members_;  ///< by tag id: the nodes with the tag
  void rebuild_tag_members();
  // Nodes that have had a radius > 0 (the scans of the caps look only at these).
  std::vector<std::uint32_t> cap_ids_;
  std::vector<std::uint32_t> circle_ids_;  ///< the circles, in the order made (some may be removed)
  // --- channels by grade: what each node is and what it meets (empty without channels) ---
  struct MeetRef {
    std::uint32_t id = 0;
    Meet how = Meet::Inside;
    Grade grade = Grade::None;  ///< the grade of `id`; None: not known here (link_grade asks)
  };
  /// A pair or a circle: the points it was made from and its geometry. A pair keeps no
  /// coordinates of its own while its points are where they were when it was made: it reads
  /// their rows. Before one of them moves or goes it keeps a copy of both ends, so that it
  /// stays where it was made. A circle keeps the geometry of its plane.
  struct Shape {
    std::uint32_t through[3] = {kNone, kNone, kNone};  ///< the points (a pair: 2, a circle: 3)
    std::uint32_t points = 0;  ///< how many of `through` there are
    double radius = 0.0;       ///< geodesic: half the pair's arc, the circle's radius
    /// A pair: nothing, or its two ends (dim numbers each) once a point moved or went. A
    /// circle: an orthonormal basis u, v of its plane's directions, then the point of its
    /// plane nearest the origin (0 for a line), dim numbers each.
    Vec geo;
    const std::uint32_t* begin() const noexcept { return through; }
    const std::uint32_t* end() const noexcept { return through + points; }
  };
  /// Node ids with O(1) add, erase and membership (the place of each in `ids`).
  struct IdSet {
    std::vector<std::uint32_t> ids;
    std::vector<std::uint32_t> at;
    bool has(std::uint32_t id) const noexcept { return id < at.size() && at[id] != kNone; }
    void add(std::uint32_t id);
    void erase(std::uint32_t id);
    void clear() noexcept {
      ids.clear();
      at.clear();
    }
  };
  std::unordered_map<std::uint32_t, Shape> shapes_;  ///< the pairs and the circles
  IdSet roots_;  ///< live spheres that no sphere holds
  IdSet free_;   ///< live points, pairs and circles that no sphere holds
  inline int channel_of(std::uint32_t id) const;
  inline Grade grade_at(std::uint32_t id) const;
  /// The grade of what a link leads to, without a look at the entry when the link carries it.
  inline Grade link_grade(const MeetRef& link) const;
  inline const ShortList<MeetRef>& meet_list(std::uint32_t id) const;
  inline ShortList<MeetRef>& meet_list_w(std::uint32_t id);
  inline const ShortList<EdgeRef>& out_list(std::uint32_t id) const;
  inline const ShortList<EdgeRef>& in_list(std::uint32_t id) const;
  inline ShortList<EdgeRef>& out_list_w(std::uint32_t id);
  inline ShortList<EdgeRef>& in_list_w(std::uint32_t id);
  void need_channels(const char* what) const;
  /// The node of a new entry of a channel (no links yet), its level from the key.
  std::uint32_t add_graded(Label label, const Vec& unit, Grade grade, std::uint64_t key);
  /// Links a new node in its channel and records it as live (insert's second half).
  int link_new(std::uint32_t id);
  /// Whether the closed ball of the sphere s holds the node x; *on: x is a point on its boundary.
  bool ball_holds(std::uint32_t s, std::uint32_t x, bool* on) const;
  /// Whether the closed ball about `centre` of radius r holds the node x (ball_holds for a
  /// sphere s, `older` whether s is older than x: of two equal balls the older holds the newer).
  bool holds_at(const double* centre, double r, std::uint32_t x, bool older, bool* on) const;
  /// Whether the sphere s holds the closed ball about c of radius r (a ball not yet put in).
  bool holds_ball(std::uint32_t s, const double* c, double r) const;
  /// What the walk that found a ball to fit learnt, so that putting it in asks nothing again:
  /// the smallest spheres that hold it (holders_of), and the spheres it meets that are not
  /// among them, with how far away their centres are.
  struct Fit {
    std::vector<std::uint32_t> holders;
    std::vector<Cand> met;
  };
  /// Whether the ball about c of radius r fits (fit_sphere): it lies in `first`, every smallest
  /// sphere that holds it is in `allowed` (sorted), and it holds no entry. What it learnt in
  /// *fit, when it fits.
  bool ball_fits(const Vec& c, double r, std::uint32_t first, const std::vector<std::uint32_t>& allowed, Fit* fit) const;
  /// The point deepest inside the spheres `in`, from `start`: where the least of r_s - d(x, c_s)
  /// is greatest, that least in *depth (0 or less: they have no lens).
  Vec deepest_point(const std::vector<std::uint32_t>& in, const Vec& start, double* depth) const;
  /// Where a ball of radius r0 (0: a point) fits, and which of the spheres it was to lie in hold it there, by label (none:
  /// it fits nowhere).
  struct Place {
    Vec at;
    double radius = 0.0;
    std::vector<Label> lies;
    Fit fit;
  };
  /// insert_sphere of a ball that was found to fit: nothing is asked again.
  int insert_sphere(Label label, const Vec& centre, double radius, std::uint64_t key, const std::vector<std::string>& tags, const Fit* fit);
  /// The spheres of `within` a new entry is fitted in, each once; throws as fit_sphere does.
  std::vector<std::uint32_t> fit_within(Label label, const Vec& centre, const std::vector<Label>& within) const;
  /// fit_sphere's search for a place, which changes nothing.
  Place find_place(std::uint64_t seed, const Vec& centre, double r0, const std::vector<std::uint32_t>& in) const;
  /// A ball that fits (ball_fits) in the lens of the spheres `in`: about the point deepest
  /// inside them, then about it in directions of the tangent space drawn from `seed` and along
  /// each axis, nearer and smaller in turn; what is known of it in *fit. False when none fits.
  bool fit_in(const std::vector<std::uint32_t>& in, const Vec& start, double radius, std::uint32_t first,
              const std::vector<std::uint32_t>& allowed, std::uint64_t seed, Vec* centre, double* r, Fit* fit) const;
  /// Whether two spheres cross, their centres d apart: they share more than a point and neither
  /// holds the other.
  bool balls_cross(std::uint32_t s, std::uint32_t t, double d) const;
  /// The points and spheres one step of a walk asks about: how far each is from one centre is
  /// one pass of the fused kernels (measure), on whatever backend the space has. `reach` is as
  /// far as the walk needs to know: what is surely further comes out at +infinity.
  struct Step {
    static constexpr std::size_t kMost = 64;
    std::size_t n = 0;
    std::uint32_t ids[kMost];
    bool point[kMost];
    double radius[kMost];  ///< 0 for a point
    double reach[kMost];
    const double* rows[kMost];
    double d[kMost];
  };
  /// `id`, a point or a sphere, asked about in the step, as far as `reach` more than its own
  /// radius (a sphere that holds the whole space: however far).
  void step_add(Step& step, std::uint32_t id, double reach) const;
  /// The distance of each from `centre`, into step.d.
  void step_measure(Step& step, const double* centre) const;
  /// Whether the point p lies on the circle c.
  bool on_circle(std::uint32_t c, const double* p) const;
  /// The ends of the pair x into a and b: its copies, or the rows of its points (in an
  /// elliptic space the second on the first's side).
  void pair_ends(std::uint32_t x, Vec& a, Vec& b) const;
  /// The pairs made from the point p that read its row keep a copy of their ends: p is about
  /// to move or go.
  void keep_pair_ends(std::uint32_t p);
  /// The shape of a pair (2 points) or a circle (3) through `points` and the centre it is routed
  /// at, or why there is none: an error message, empty when the shape is made.
  std::string make_shape(const std::vector<Label>& points, Shape* shape, Vec* centre) const;
  /// Inserts the pair or circle made by make_shape: its top layer.
  int insert_shape(Label label, Shape shape, const Vec& centre, Grade grade, std::uint64_t key, const std::vector<std::string>& tags);
  /// The smallest spheres that hold the node x (x left out): a walk down from the roots.
  std::vector<std::uint32_t> holders_of(std::uint32_t x) const;
  /// a meets b as `how`, and b meets a as its converse; both nodes are marked for the next save.
  void link_meet(std::uint32_t a, std::uint32_t b, Meet how);
  void unlink_meet(std::uint32_t a, std::uint32_t b);
  /// x inside (or on) each sphere of `holders`; x leaves roots_ / free_ when there are any.
  void put_inside(std::uint32_t x, const std::vector<std::uint32_t>& holders);
  /// The spheres x lies directly inside or on.
  std::vector<std::uint32_t> holders_linked(std::uint32_t x) const;
  /// What the new sphere s now holds directly, linked, and the links it makes indirect dropped;
  /// in `met` (when given), the spheres the walk passed through that s does not hold (they
  /// meet s) and how far from s each is, and in `start` the holder it started from (kNone: from
  /// the roots).
  void gather_inside(std::uint32_t s, const std::vector<std::uint32_t>& holders,
                     std::vector<Cand>* met = nullptr, std::uint32_t* start = nullptr);
  /// The spheres the new sphere s crosses, linked: those the walk of gather_inside passed
  /// through (`met`), and those that cross the holder it started from (a sphere that crosses
  /// s and is not inside that holder crosses the holder).
  void cross_new(std::uint32_t s, std::uint32_t start, std::vector<Cand> met);
  /// The spheres of `met` that s crosses, linked.
  void link_crossed(std::uint32_t s, const std::vector<Cand>& met);
  /// Everything the new node x meets, linked (the node is linked in its channel already).
  void meet_new(std::uint32_t x);
  /// What x meets, unlinked: what a sphere held goes to the spheres that held it. With
  /// `keep_ends`, a point keeps ending the pairs and circles made from it.
  void unmeet(std::uint32_t x, bool keep_ends = false);
  /// roots_ and free_ again from the links (after a load or compact).
  void rebuild_roots();
  /// The live nodes of `ch` nearest q: a channel's own search.
  std::vector<Hit> search_in(const Vec& q, int ch, std::size_t k, std::size_t width, SearchStats* stats) const;
  /// The first channel with live entries (0 without channels): where hop and refine route.
  int default_channel() const noexcept;
  RouteState descend_in(const Vec& q, int to_layer, SearchStats* stats, int ch) const;
  // Persistence: what changed since the last save (each node's Dirty bits are in its span).
  inline std::uint8_t dirty_bits(std::uint32_t id) const;
  void clear_dirty();  ///< every node's Dirty bits off
  std::vector<std::uint32_t> dirty_list_;  ///< the nodes with bits set, each once
  std::size_t saved_nodes_ = 0;            ///< nodes_.size() at the last save
  std::size_t saved_tags_ = 0;             ///< tag_names_.size() at the last save
  bool renumbered_ = true;                 ///< nothing saved yet, or compact() renumbered
};

}  // namespace conforma
