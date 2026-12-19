// C++ that tests/native/compiled/extern.conforma calls (`extern "extern_geo.hpp", "extern_geo.cpp"`).
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace geo {

// Declared here, written in extern_geo.cpp: compiled and linked with the program.
void scale(std::vector<double>& xs, double by);
double total(const std::vector<double>& xs);
std::string shout(const std::string& text);
std::int64_t count_bytes(const std::vector<std::uint8_t>& data, std::uint8_t value);
std::int64_t checked(std::int64_t x);

// Written in the header.
inline std::array<std::int64_t, 3> reversed(const std::array<std::int64_t, 3>& xs) { return {xs[2], xs[1], xs[0]}; }
inline __int128 doubled(__int128 x) { return x * 2; }
inline std::vector<std::string> words(const std::string& text) {
  std::vector<std::string> out(1);
  for (const char c : text) {
    if (c == ' ') {
      out.emplace_back();
    } else {
      out.back() += c;
    }
  }
  return out;
}
inline float half(float x) { return x / 2.0f; }
inline bool odd(std::int32_t x) { return x % 2 != 0; }

}  // namespace geo
