// The same program written by hand.
#include <cstdint>
#include <cstdio>
#include <vector>

int main(int argc, char** argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: scan <file>\n");
    return 1;
  }
  std::FILE* f = std::fopen(argv[1], "rb");
  if (f == nullptr) {
    std::fprintf(stderr, "cannot open %s\n", argv[1]);
    return 1;
  }
  std::vector<unsigned char> chunk(65536);
  std::int64_t bytes = 0;
  std::int64_t lines = 0;
  std::uint64_t hash = 0xcbf29ce484222325ull;
  for (;;) {
    const std::size_t n = std::fread(chunk.data(), 1, chunk.size(), f);
    if (n == 0) break;
    bytes += static_cast<std::int64_t>(n);
    for (std::size_t i = 0; i < n; ++i) {
      if (chunk[i] == 10) ++lines;
      hash = (hash ^ chunk[i]) * 0x100000001b3ull;
    }
  }
  std::fclose(f);
  std::printf("%lld %lld %llu\n", static_cast<long long>(bytes), static_cast<long long>(lines),
              static_cast<unsigned long long>(hash));
  return 0;
}
