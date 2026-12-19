#include "conforma/common.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <thread>

#if defined(__linux__)
#include <linux/futex.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#endif
#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

namespace conforma {

// ---------------------------------------------------------------------------
// Waiting without locks
// ---------------------------------------------------------------------------
void spin_pause() noexcept {
#if defined(__x86_64__) || defined(__i386__)
  _mm_pause();
#elif defined(__aarch64__)
  __asm__ __volatile__("isb");
#else
  std::this_thread::yield();
#endif
}

void Backoff::pause() noexcept {
  if (spins_ < 64) {
    ++spins_;
    spin_pause();
  } else {
    std::this_thread::yield();
  }
}

#if defined(__linux__)
namespace {
// The kernel reads the word as a plain 32-bit integer.
static_assert(sizeof(std::atomic<std::uint32_t>) == sizeof(std::uint32_t));
long futex(const std::atomic<std::uint32_t>& word, int op, std::uint32_t value, const timespec* timeout) noexcept {
  return ::syscall(SYS_futex, reinterpret_cast<const std::uint32_t*>(&word), op, value, timeout, nullptr, 0);
}
}  // namespace

void park(const std::atomic<std::uint32_t>& word, std::uint32_t seen, std::chrono::nanoseconds at_most) noexcept {
  if (at_most.count() <= 0) return;
  if (at_most == kForever) {
    (void)futex(word, FUTEX_WAIT_PRIVATE, seen, nullptr);
    return;
  }
  timespec ts{};
  ts.tv_sec = static_cast<time_t>(at_most.count() / 1000000000);
  ts.tv_nsec = static_cast<long>(at_most.count() % 1000000000);
  (void)futex(word, FUTEX_WAIT_PRIVATE, seen, &ts);
}

void unpark_one(const std::atomic<std::uint32_t>& word) noexcept { (void)futex(word, FUTEX_WAKE_PRIVATE, 1, nullptr); }

void unpark_all(const std::atomic<std::uint32_t>& word) noexcept {
  (void)futex(word, FUTEX_WAKE_PRIVATE, INT_MAX, nullptr);
}
#else
void park(const std::atomic<std::uint32_t>& word, std::uint32_t seen, std::chrono::nanoseconds at_most) noexcept {
  // No futex here: look at the word between short sleeps.
  const bool bounded = at_most != kForever;
  const auto start = std::chrono::steady_clock::now();
  std::chrono::microseconds slice(20);
  while (word.load(std::memory_order_acquire) == seen) {
    if (bounded && std::chrono::steady_clock::now() - start >= at_most) return;
    std::this_thread::sleep_for(slice);
    if (slice < std::chrono::microseconds(1000)) slice *= 2;
  }
}

void unpark_one(const std::atomic<std::uint32_t>&) noexcept {}
void unpark_all(const std::atomic<std::uint32_t>&) noexcept {}
#endif

void Signal::raise_one() noexcept {
  word_.fetch_add(1, std::memory_order_seq_cst);
  if (sleepers_.load(std::memory_order_seq_cst) != 0) unpark_one(word_);
}

void Signal::raise_all() noexcept {
  word_.fetch_add(1, std::memory_order_seq_cst);
  if (sleepers_.load(std::memory_order_seq_cst) != 0) unpark_all(word_);
}

void Signal::wait(std::uint32_t seen, std::chrono::nanoseconds at_most) noexcept {
  sleepers_.fetch_add(1, std::memory_order_seq_cst);
  if (word_.load(std::memory_order_seq_cst) == seen) park(word_, seen, at_most);
  sleepers_.fetch_sub(1, std::memory_order_seq_cst);
}

void SpinWord::take() noexcept {
  Backoff backoff;
  while (held_.exchange(true, std::memory_order_acquire)) {
    while (held_.load(std::memory_order_relaxed)) backoff.pause();
  }
}

namespace {
std::uint64_t splitmix64(std::uint64_t& x) noexcept {
  x += 0x9E3779B97F4A7C15ull;
  std::uint64_t z = x;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}
std::uint64_t rotl(std::uint64_t x, int k) noexcept { return (x << k) | (x >> (64 - k)); }
}  // namespace

void Rng::reseed(std::uint64_t seed) noexcept {
  std::uint64_t x = seed;
  for (auto& word : s_) word = splitmix64(x);
}

std::uint64_t Rng::next() noexcept {
  const std::uint64_t result = rotl(s_[1] * 5, 7) * 9;
  const std::uint64_t t = s_[1] << 17;
  s_[2] ^= s_[0];
  s_[3] ^= s_[1];
  s_[1] ^= s_[2];
  s_[0] ^= s_[3];
  s_[2] ^= t;
  s_[3] = rotl(s_[3], 45);
  return result;
}

double Rng::uniform() noexcept {
  return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0);  // 2^-53
}

std::uint64_t Rng::below(std::uint64_t n) noexcept {
  if (n <= 1) return 0;
  // Rejection sampling on the top of the range keeps the result unbiased.
  const std::uint64_t limit = UINT64_MAX - (UINT64_MAX % n);
  std::uint64_t x = next();
  while (x >= limit) x = next();
  return x % n;
}

double Rng::normal() noexcept {
  const double u1 = 1.0 - uniform();  // (0, 1]
  const double u2 = uniform();
  return std::sqrt(-2.0 * std::log(u1)) * std::cos(6.283185307179586476925 * u2);
}

std::uint64_t Rng::mix(std::uint64_t a, std::uint64_t b) noexcept {
  std::uint64_t x = a ^ (b + 0x9E3779B97F4A7C15ull + (a << 6) + (a >> 2));
  return splitmix64(x);
}

std::uint64_t Rng::hash(std::string_view text) noexcept {
  std::uint64_t h = 0xCBF29CE484222325ull;
  for (const char c : text) {
    h ^= static_cast<unsigned char>(c);
    h *= 0x100000001B3ull;
  }
  return h;
}

std::string format_double(double value, int digits) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.*g", digits, value);
  return buf;
}

std::string float_text(double value, std::int64_t digits) {
  return format_double(value, static_cast<int>(std::clamp<std::int64_t>(digits, 1, 17)));
}

std::string fixed_text(double value, std::int64_t decimals) {
  const int places = static_cast<int>(std::clamp<std::int64_t>(decimals, 0, 40));
  const int size = std::snprintf(nullptr, 0, "%.*f", places, value);
  std::string out(static_cast<std::size_t>(size > 0 ? size : 0), '\0');
  std::snprintf(out.data(), out.size() + 1, "%.*f", places, value);
  if (!out.empty() && out[0] == '-' && out.find_first_not_of("0.", 1) == std::string::npos) out.erase(0, 1);  // no "-0.00"
  return out;
}

std::string shortest_text(double value) {
  if (!std::isfinite(value)) return format_double(value, 17);
  int digits = 1;
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
  // The shortest digits that read back as `value`: no fewer can do, so the search starts there.
  char buf[64];
  const std::to_chars_result r = std::to_chars(buf, buf + sizeof buf, value, std::chars_format::scientific);
  if (r.ec == std::errc()) {
    int count = 0;
    for (const char* p = buf; p < r.ptr && *p != 'e'; ++p) count += *p >= '0' && *p <= '9' ? 1 : 0;
    digits = std::max(count, 1);
  }
#endif
  for (; digits < 17; ++digits) {
    std::string text = format_double(value, digits);
    double back = 0.0;
    if (parse_float_text(text, back) && back == value) return text;
  }
  return format_double(value, 17);
}

bool parse_float_text(std::string_view text, double& out) {
  std::size_t i = 0;
  const std::size_t n = text.size();
  bool negative = false;
  if (i < n && (text[i] == '+' || text[i] == '-')) negative = text[i++] == '-';
  const auto word = [&](std::string_view w) {
    if (n - i != w.size()) return false;
    for (std::size_t k = 0; k < w.size(); ++k) {
      if (std::tolower(static_cast<unsigned char>(text[i + k])) != w[k]) return false;
    }
    return true;
  };
  if (word("inf") || word("infinity")) {
    out = negative ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity();
    return true;
  }
  if (word("nan")) {
    out = negative ? -std::numeric_limits<double>::quiet_NaN() : std::numeric_limits<double>::quiet_NaN();
    return true;
  }
  const auto digits = [&] {
    const std::size_t from = i;
    while (i < n && text[i] >= '0' && text[i] <= '9') ++i;
    return i - from;
  };
  std::size_t whole = digits();
  std::size_t part = 0;
  if (i < n && text[i] == '.') {
    ++i;
    part = digits();
  }
  if (whole + part == 0) return false;
  if (i < n && (text[i] == 'e' || text[i] == 'E')) {
    ++i;
    if (i < n && (text[i] == '+' || text[i] == '-')) ++i;
    if (digits() == 0) return false;
  }
  if (i != n) return false;
  const std::string copy(text);  // strtod reads up to a zero byte
  out = std::strtod(copy.c_str(), nullptr);  // the nearest double; HUGE_VAL or 0 past the range
  return true;
}

double float_mantissa(double value) noexcept {
  if (!std::isfinite(value) || value == 0.0) return value;
  int power = 0;
  return std::frexp(value, &power);
}

std::int64_t float_exponent(double value) noexcept {
  if (!std::isfinite(value) || value == 0.0) return 0;
  int power = 0;
  std::frexp(value, &power);
  return power;
}

double float_scaled(double value, std::int64_t power) noexcept {
  // Past 2^2200 either way every double has become an infinity or zero already.
  return std::ldexp(value, static_cast<int>(std::clamp<std::int64_t>(power, -2200, 2200)));
}

// memcpy rather than std::bit_cast: the library of the browser build has no bit_cast.
std::uint64_t float_bits(double value) noexcept {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof bits);
  return bits;
}

double float_from_bits(std::uint64_t bits) noexcept {
  double value = 0;
  std::memcpy(&value, &bits, sizeof value);
  return value;
}

double f32_rounded(double value) noexcept {
  // From the largest F32 and half a step up (2^128 - 2^103), the nearest is an infinity: said
  // here, since the standard leaves a conversion out of range undefined.
  constexpr double kOver = 340282356779733661637539395458142568448.0;  // 2^128 - 2^103
  if (value >= kOver) return std::numeric_limits<double>::infinity();
  if (value <= -kOver) return -std::numeric_limits<double>::infinity();
  return static_cast<double>(static_cast<float>(value));
}

std::uint32_t f32_bits(double value) noexcept {
  const float f = static_cast<float>(f32_rounded(value));
  std::uint32_t bits = 0;
  std::memcpy(&bits, &f, sizeof bits);
  return bits;
}

double f32_from_bits(std::uint32_t bits) noexcept {
  float f = 0;
  std::memcpy(&f, &bits, sizeof f);
  return static_cast<double>(f);
}

std::string u128_text(uint128 value) {
  char digits[40];
  int n = 0;
  do {
    digits[n++] = static_cast<char>('0' + static_cast<int>(value % 10));
    value /= 10;
  } while (value != 0);
  std::string out;
  out.reserve(static_cast<std::size_t>(n));
  while (n > 0) out += digits[--n];
  return out;
}

std::string i128_text(int128 value) {
  if (value >= 0) return u128_text(static_cast<uint128>(value));
  return "-" + u128_text(uint128{0} - static_cast<uint128>(value));
}

bool i128_of_double(double value, int128& out) noexcept {
  constexpr double kLimit = 170141183460469231731687303715884105728.0;  // 2^127
  if (!std::isfinite(value) || value >= kLimit || value < -kLimit) return false;
  out = static_cast<int128>(value);
  return true;
}

std::string json_escape(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 8);
  for (const char c : text) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
          out += buf;
        } else {
          out += c;
        }
    }
  }
  return out;
}

}  // namespace conforma
