// Conforma - shared small utilities: version, deterministic PRNG, string helpers.
//
// Determinism note: every stochastic decision in the system (HNSW level
// sampling, quantum measurement, message scheduling order in replay mode)
// draws from an Rng defined here. The generator and the conversion to
// double are implemented in this file, not taken from <random>, so that a
// fixed seed yields the same stream with every standard library.
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace conforma {

inline constexpr const char* kVersion = "3.7.0";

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

/// The processors this process may run on, 1 to 256: the threads of `threads: all`.
unsigned processors() noexcept;

// --- waiting without locks and without blocking -----------------------------------
// The library holds no mutex, no condition variable and no lock of the standard
// library, and no thread blocks: none sleeps in the kernel (no futex, no timed
// sleep) and none joins another. Threads coordinate through atomics alone: a value
// is claimed by compare-exchange, and a thread that waits spins on a word until
// another thread changes it - processor pauses first, then it gives the rest of its
// time slice away and looks again. A thread with nothing to do therefore keeps its
// processor busy until there is work (the price of never blocking).

/// One step of a spin-wait: tells the processor that this thread is waiting.
void spin_pause() noexcept;

/// A spin-wait that backs off: processor pauses first, then it gives the
/// rest of its time slice away.
class Backoff {
 public:
  void pause() noexcept;
  void reset() noexcept { spins_ = 0; }

 private:
  unsigned spins_ = 0;
};

inline constexpr std::chrono::nanoseconds kForever = std::chrono::nanoseconds::max();

/// Spins while `word` holds `seen`, at most for `at_most`, backing off as Backoff does.
/// Returns true once the word has changed, false when the time is over.
bool spin_while(const std::atomic<std::uint32_t>& word, std::uint32_t seen,
                std::chrono::nanoseconds at_most = kForever) noexcept;

/// A counter that threads spin on until it moves.
///
/// A waiter reads `seen()`, looks for work, and calls `wait(seen)` if there is none;
/// `raise` moves the counter after the work is there. A waiter that read the counter
/// before the work came sees it move, so a wake-up is never lost.
class Signal {
 public:
  std::uint32_t seen() const noexcept { return word_.load(std::memory_order_acquire); }
  void raise() noexcept { word_.fetch_add(1, std::memory_order_acq_rel); }
  /// Spins until the counter is no longer `seen`, at most for `at_most`.
  void wait(std::uint32_t seen, std::chrono::nanoseconds at_most = kForever) const noexcept {
    (void)spin_while(word_, seen, at_most);
  }

 private:
  std::atomic<std::uint32_t> word_{0};
};

/// One word that a thread takes by compare-exchange and others spin for. It
/// stands where a section is a few instructions long (one pointer is copied,
/// one line is appended); nothing that can wait is ever done while it is held.
class SpinWord {
 public:
  void take() noexcept;
  void give() noexcept { held_.store(false, std::memory_order_release); }

 private:
  std::atomic<bool> held_{false};
};

/// Takes a SpinWord for the length of a scope.
class SpinHold {
 public:
  explicit SpinHold(SpinWord& word) noexcept : word_(word) { word_.take(); }
  ~SpinHold() { word_.give(); }
  SpinHold(const SpinHold&) = delete;
  SpinHold& operator=(const SpinHold&) = delete;

 private:
  SpinWord& word_;
};

/// Formats a double with up to `digits` significant digits ("%.{digits}g").
std::string format_double(double value, int digits = 6);

// --- numbers: the language's `str(x, digits)`, `fixed`, `parse_float`, `mantissa`,
// `exponent` and `ldexp`, shared by the interpreter and compiled programs -----------------

/// `str(x, digits)`: `digits` significant digits, held within 1 .. 17 (17 gives every
/// double back exactly through `parse_float`).
std::string float_text(double value, std::int64_t digits);
/// `fixed(x, decimals)`: `decimals` digits after the point, held within 0 .. 40; a value
/// that rounds to zero is written without a minus sign.
std::string fixed_text(double value, std::int64_t decimals);
/// `shortest(x)`: the fewest significant digits that give `value` back through
/// `parse_float`, as `float_text` writes them (an infinity or not a number as 17 digits write it).
std::string shortest_text(double value);
/// `parse_float(s)`: the nearest double to a number written in decimal - an optional sign,
/// digits with an optional point (a digit on at least one side), an optional exponent
/// `e` or `E` with an optional sign and digits - or `inf`, `infinity` or `nan` in any case
/// after the sign. Anything else, spaces included, is no number. A number too large for a
/// double is an infinity; one too small, zero.
bool parse_float_text(std::string_view text, double& out);
/// `mantissa(x)` and `exponent(x)`: x == mantissa * 2^exponent with the mantissa's size in
/// [0.5, 1) (C's frexp); of 0, an infinity or not a number, the number itself and 0.
double float_mantissa(double value) noexcept;
std::int64_t float_exponent(double value) noexcept;
/// `ldexp(x, e)`: x * 2^e, exactly where it fits a double.
double float_scaled(double value, std::int64_t power) noexcept;
/// `float_bits(x)` and `float_from_bits(b)`: the 64 bits of a double as they are, and back.
std::uint64_t float_bits(double value) noexcept;
double float_from_bits(std::uint64_t bits) noexcept;
/// An F32 is held as the double of the same value. `f32_rounded(x)`: the nearest 32-bit float
/// (IEEE 754, ties to even; past the largest, an infinity), as C++'s `static_cast<float>` does.
double f32_rounded(double value) noexcept;
/// `f32_bits(x)` and `f32_from_bits(b)`: the 32 bits of an F32, and back.
std::uint32_t f32_bits(double value) noexcept;
double f32_from_bits(std::uint32_t bits) noexcept;

/// The integers of 128 bits, `I128` and `U128`: g++'s and clang's own (`__extension__` keeps
/// `-Wpedantic` quiet about the name).
__extension__ typedef __int128 int128;
__extension__ typedef unsigned __int128 uint128;
/// The decimal text of a 128-bit integer (C++ has no `std::to_string` for one).
std::string u128_text(uint128 value);
std::string i128_text(int128 value);
/// The whole part of a double as a 128-bit integer; false where there is none (an infinity,
/// not a number, or a magnitude of 2^127 or more).
bool i128_of_double(double value, int128& out) noexcept;

/// Escapes a string for inclusion inside a JSON string literal (no quotes added).
std::string json_escape(std::string_view text);

/// A declaration that is not known in every file of a program - a `private` one, or one of
/// a module that is only imported by name (`import "shapes.conforma" as shapes;`) - has a
/// name of its own in the program: the name as written, `$`, and the number of its file
/// (`area$2`). No program can write such a name. This gives the name as it was written,
/// for a message, a printed value or a printed program: every `$` and the digits after it
/// are taken out (`Pair$2<Int, Fact$2>` -> `Pair<Int, Fact>`).
inline std::string plain_name(std::string_view name) {
  std::string out;
  out.reserve(name.size());
  for (std::size_t i = 0; i < name.size(); ++i) {
    if (name[i] != '$') {
      out += name[i];
      continue;
    }
    while (i + 1 < name.size() && name[i + 1] >= '0' && name[i + 1] <= '9') ++i;
  }
  return out;
}


}  // namespace conforma
