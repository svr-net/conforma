#include "conforma/bench.hpp"

#include <algorithm>
#include <chrono>
#include <sstream>
#include <unordered_set>

namespace conforma::bench {

namespace {
using Clock = std::chrono::steady_clock;
double seconds_since(Clock::time_point start) {
  return std::chrono::duration<double>(Clock::now() - start).count();
}
}  // namespace

std::vector<Vec> make_dataset(std::size_t n, std::size_t dim, std::size_t clusters, double spread,
                              std::uint64_t seed, std::vector<Vec>* centres) {
  Rng rng(seed);
  const auto random_unit = [&]() {
    Vec v(dim);
    for (auto& x : v) x = rng.normal();
    return normalize(v);
  };
  std::vector<Vec> centre_list;
  for (std::size_t c = 0; c < clusters; ++c) centre_list.push_back(random_unit());
  std::vector<Vec> data;
  data.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    if (clusters == 0) {
      data.push_back(random_unit());
      continue;
    }
    Vec v = centre_list[rng.below(clusters)];
    for (auto& x : v) x += spread * rng.normal();
    data.push_back(normalize(v));
  }
  if (centres != nullptr) *centres = std::move(centre_list);
  return data;
}

HnswResult run_hnsw(const HnswConfig& config) {
  HnswResult result;
  std::vector<Vec> centres;
  const std::vector<Vec> data =
      make_dataset(config.n, config.dim, config.clusters, config.spread, config.seed, &centres);
  const std::vector<Vec> queries = make_dataset(config.queries, config.dim, config.clusters, config.spread,
                                                Rng::mix(config.seed, 0x51ED270Bull));

  Space space;
  space.manifold.dim = config.dim;
  space.manifold.kappa = config.kappa;
  space.manifold.model = config.model;
  Rng anchor_rng(Rng::mix(config.seed, 0xA11C0Full));
  for (std::size_t a = 0; a < config.anchors; ++a) {
    Vec position;
    if (a < centres.size()) {
      position = centres[a];
    } else {
      position.resize(config.dim);
      for (auto& x : position) x = anchor_rng.normal();
    }
    space.field.add_anchor(Anchor{position, config.anchor_weight, config.anchor_sigma});
  }

  HnswParams params = config.params;
  params.seed = config.seed;
  EcHnsw index(space, params);
  const auto build_start = Clock::now();
  for (std::size_t i = 0; i < data.size(); ++i) index.insert(static_cast<Label>(i), data[i]);
  result.build_seconds = seconds_since(build_start);
  result.graph = index.graph_stats();

  std::vector<double> latencies;
  latencies.reserve(queries.size());
  double found = 0.0;
  double hops = 0.0;
  double evals = 0.0;
  double brute_seconds = 0.0;
  for (const Vec& q : queries) {
    SearchStats stats;
    const auto start = Clock::now();
    const std::vector<Hit> approx = index.search(q, config.k, params.ef_search, &stats);
    latencies.push_back(seconds_since(start) * 1e6);
    hops += static_cast<double>(stats.hops);
    evals += static_cast<double>(stats.dist_evals);

    const auto brute_start = Clock::now();
    const std::vector<Hit> exact = index.brute_force(q, config.k);
    brute_seconds += seconds_since(brute_start);
    std::unordered_set<Label> truth;
    for (const Hit& h : exact) truth.insert(h.label);
    for (const Hit& h : approx) found += truth.count(h.label) != 0 ? 1.0 : 0.0;
  }
  const double nq = static_cast<double>(std::max<std::size_t>(queries.size(), 1));
  const double denom = nq * static_cast<double>(std::min(config.k, std::max<std::size_t>(config.n, 1)));
  result.recall_at_k = denom > 0.0 ? found / denom : 0.0;
  result.mean_hops = hops / nq;
  result.mean_dist_evals = evals / nq;
  double total = 0.0;
  for (const double l : latencies) total += l;
  result.mean_latency_us = total / nq;
  std::sort(latencies.begin(), latencies.end());
  if (!latencies.empty()) {
    result.p95_latency_us = latencies[std::min(latencies.size() - 1, (latencies.size() * 95) / 100)];
  }
  result.brute_latency_us = brute_seconds * 1e6 / nq;
  return result;
}

std::string describe(const HnswConfig& c) {
  std::ostringstream os;
  os << "n=" << c.n << " dim=" << c.dim << " queries=" << c.queries << " k=" << c.k
     << " model=" << model_name(c.model) << " kappa=" << format_double(c.kappa) << " clusters=" << c.clusters
     << " spread=" << format_double(c.spread) << " anchors=" << c.anchors << " (w="
     << format_double(c.anchor_weight) << ", sigma=" << format_double(c.anchor_sigma) << ")"
     << " M=" << c.params.M << " M_max=" << c.params.M_max0 << " ef_construction=" << c.params.ef_construction
     << " ef_search=" << c.params.ef_search << " alpha=" << format_double(c.params.alpha)
     << " gamma=" << format_double(c.params.gamma) << " min_angle_deg=" << format_double(c.params.min_angle_deg)
     << " seed=" << c.seed << " kernel=" << kernels::backend_name();
  return os.str();
}

std::string describe(const HnswResult& r, std::size_t k) {
  std::ostringstream os;
  os << "recall@" << k << "=" << format_double(r.recall_at_k, 4) << " mean_hops=" << format_double(r.mean_hops, 4)
     << " mean_dist_evals=" << format_double(r.mean_dist_evals, 5)
     << " mean_latency_us=" << format_double(r.mean_latency_us, 4)
     << " p95_latency_us=" << format_double(r.p95_latency_us, 4)
     << " brute_force_latency_us=" << format_double(r.brute_latency_us, 4)
     << " build_s=" << format_double(r.build_seconds, 4) << " max_level=" << r.graph.max_level
     << " layer0_mean_degree="
     << format_double(r.graph.nodes_per_layer.empty() || r.graph.nodes_per_layer[0] == 0
                          ? 0.0
                          : static_cast<double>(r.graph.edges_per_layer[0]) /
                                static_cast<double>(r.graph.nodes_per_layer[0]),
                      4);
  return os.str();
}

}  // namespace conforma::bench
