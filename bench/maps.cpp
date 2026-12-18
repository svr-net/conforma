// The same program written by hand. The language's Map keeps insertion order;
// here that is a vector of keys beside an unordered_map (erased keys are skipped).
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

int main() {
  volatile std::int64_t n = 400000;
  std::unordered_map<std::int64_t, std::int64_t> m;
  std::vector<std::int64_t> order;
  for (std::int64_t i = 0; i < n; ++i) {
    const std::int64_t k = (i * 7919) % 1000003;
    const auto [it, fresh] = m.insert_or_assign(k, i);
    (void)it;
    if (fresh) order.push_back(k);
  }
  std::int64_t hits = 0;
  for (std::int64_t i = 0; i < 2 * n; ++i) {
    if (m.find(i) != m.end()) ++hits;
  }
  std::int64_t removed = 0;
  for (std::int64_t i = 0; i < n; ++i) {
    if (i % 3 == 0 && m.erase((i * 7919) % 1000003) != 0) ++removed;
  }
  std::int64_t total = 0;
  for (const std::int64_t k : order) {
    const auto it = m.find(k);
    if (it != m.end()) total += it->second % 7;
  }
  std::unordered_map<std::string, std::int64_t> counts;
  for (std::int64_t i = 0; i < 600000; ++i) ++counts["w" + std::to_string((i * 31) % 5000)];
  std::printf("%zu %lld %lld %lld %zu %lld\n", m.size(), static_cast<long long>(hits), static_cast<long long>(removed),
              static_cast<long long>(total), counts.size(), static_cast<long long>(counts.at("w42")));
  return 0;
}
