// Conforma - benchmark harness shared by `conforma bench` and `test_conforma --bench`.
//
// Every figure printed by these functions is measured in the call that
// prints it; nothing is cached or estimated.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "conforma/geometry.hpp"

namespace conforma::bench {

struct HnswConfig {
  std::size_t n = 20000;
  std::size_t dim = 32;
  std::size_t queries = 500;
  std::size_t k = 10;
  Model model = Model::Elliptic;
  double kappa = 1.0;
  std::size_t clusters = 32;     ///< 0 = uniform on the sphere
  double spread = 0.35;          ///< cluster noise (standard deviation per coordinate)
  std::size_t anchors = 4;       ///< conformal anchors placed on cluster centres
  double anchor_weight = 1.5;
  double anchor_sigma = 0.4;
  HnswParams params;
  std::uint64_t seed = 42;
};

struct HnswResult {
  double build_seconds = 0.0;
  double recall_at_k = 0.0;
  double mean_hops = 0.0;
  double mean_dist_evals = 0.0;
  double mean_latency_us = 0.0;
  double p95_latency_us = 0.0;
  double brute_latency_us = 0.0;
  GraphStats graph;
};

/// Unit vectors: `clusters` Gaussian blobs around random centres (or uniform
/// if clusters == 0). Deterministic in `seed`.
std::vector<Vec> make_dataset(std::size_t n, std::size_t dim, std::size_t clusters, double spread,
                              std::uint64_t seed, std::vector<Vec>* centres = nullptr);

/// Builds an index, runs the queries against it and against brute force.
HnswResult run_hnsw(const HnswConfig& config);

std::string describe(const HnswConfig& config);
std::string describe(const HnswResult& result, std::size_t k);

}  // namespace conforma::bench
