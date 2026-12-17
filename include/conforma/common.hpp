// Conforma - shared small utilities: version, deterministic PRNG, string helpers.
//
// Determinism note: every stochastic decision in the system (HNSW level
// sampling, quantum measurement, message scheduling order in replay mode)
// draws from an Rng defined here. The generator and the conversion to
// double are implemented in this file, not taken from <random>, so that a
// fixed seed yields the same stream with every standard library.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace conforma {

inline constexpr const char* kVersion = "0.1.0";

/// xoshiro256** seeded through SplitMix64. Not cryptographic.
class Rng {
 public:
  explicit Rng(std::uint64_t seed = 0x9E3779B97F4A7C15ull) noexcept { reseed(seed); }

  void reseed(std::uint64_t seed) noexcept;
  std::uint64_t next() noexcept;
  /// Uniform in [0, 1) with 53 random bits.
  double uniform() noexcept;
  /// Uniform integer in [0, n); n == 0 yields 0. Unbiased (rejection sampling).
  std::uint64_t below(std::uint64_t n) noexcept;
  /// Standard normal variate (Box-Muller, no cached second value).
  double normal() noexcept;

  std::array<std::uint64_t, 4> state() const noexcept { return s_; }
  void set_state(const std::array<std::uint64_t, 4>& s) noexcept { s_ = s; }

  /// Deterministically combines two 64-bit values into a sub-seed.
  static std::uint64_t mix(std::uint64_t a, std::uint64_t b) noexcept;
  /// FNV-1a hash of a string, used to derive per-actor streams from names.
  static std::uint64_t hash(std::string_view text) noexcept;

 private:
  std::array<std::uint64_t, 4> s_{};
};

/// Formats a double with up to `digits` significant digits ("%.{digits}g").
std::string format_double(double value, int digits = 6);

/// Escapes a string for inclusion inside a JSON string literal (no quotes added).
std::string json_escape(std::string_view text);

}  // namespace conforma
