// The functions extern_geo.hpp declares: compiled with tests/native/compiled/extern.conforma.
#include "extern_geo.hpp"

#include <cctype>
#include <stdexcept>

namespace geo {

void scale(std::vector<double>& xs, double by) {
  for (double& x : xs) x *= by;
}

double total(const std::vector<double>& xs) {
  double sum = 0.0;
  for (const double x : xs) sum += x;
  return sum;
}

std::string shout(const std::string& text) {
  std::string out = text;
  for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return out + "!";
}

std::int64_t count_bytes(const std::vector<std::uint8_t>& data, std::uint8_t value) {
  std::int64_t n = 0;
  for (const std::uint8_t b : data) n += b == value ? 1 : 0;
  return n;
}

std::int64_t checked(std::int64_t x) {
  if (x < 0) throw std::invalid_argument("a negative number: " + std::to_string(x));
  return x * 10;
}

}  // namespace geo
