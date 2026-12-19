// test_conforma - unit, lifecycle, quantum, EC-HNSW, language and end-to-end tests.
//
//   test_conforma                 run every test
//   test_conforma --list          list the tests
//   test_conforma --filter=text   run tests whose "group.name" contains text
//   test_conforma --shard=i/n     run every n-th test, from the i-th (1 <= i <= n): n processes
//                                 with i = 1 .. n run each test once (tests/run_tests.sh)
//   test_conforma --bench         additionally run the benchmark section
//   test_conforma --examples=DIR  directory of the example programs
#include "test_framework.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>

#include "conforma/common.hpp"

namespace t {

void set_examples_dir(const std::string& dir);
int failures_in_current_test();
void reset_failures();

namespace {
std::atomic<int> g_failures_in_test{0};
conforma::SpinWord g_print_word;  // serialises failure output from worker threads
std::string g_examples_dir =
#ifdef CONFORMA_EXAMPLES_DIR
    CONFORMA_EXAMPLES_DIR;
#else
    "examples";
#endif
}  // namespace

std::vector<Case>& registry() {
  static std::vector<Case> cases;
  return cases;
}

void fail(const char* file, int line, const std::string& message) {
  g_failures_in_test.fetch_add(1);
  const conforma::SpinHold hold(g_print_word);
  std::printf("    %s:%d: %s\n", file, line, message.c_str());
}

std::vector<Case>& bench_registry() {
  static std::vector<Case> cases;
  return cases;
}

const std::string& examples_dir() { return g_examples_dir; }

void set_examples_dir(const std::string& dir) { g_examples_dir = dir; }
int failures_in_current_test() { return g_failures_in_test.load(); }
void reset_failures() { g_failures_in_test.store(0); }

}  // namespace t

int main(int argc, char** argv) {
  std::string filter;
  bool list = false;
  bool bench = false;
  long shard = 1;
  long shards = 1;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--list") {
      list = true;
    } else if (arg == "--bench") {
      bench = true;
    } else if (arg.rfind("--filter=", 0) == 0) {
      filter = arg.substr(9);
    } else if (arg.rfind("--shard=", 0) == 0) {
      char* end = nullptr;
      const std::string text = arg.substr(8);
      shard = std::strtol(text.c_str(), &end, 10);
      shards = *end == '/' ? std::strtol(end + 1, &end, 10) : 0;
      if (*end != '\0' || shards < 1 || shard < 1 || shard > shards) {
        std::fprintf(stderr, "--shard=%s: give i/n with 1 <= i <= n\n", text.c_str());
        return 2;
      }
    } else if (arg.rfind("--examples=", 0) == 0) {
      t::set_examples_dir(arg.substr(11));
    } else {
      std::fprintf(stderr, "unknown argument: %s\n", arg.c_str());
      return 2;
    }
  }

  auto cases = t::registry();
  std::stable_sort(cases.begin(), cases.end(), [](const t::Case& a, const t::Case& b) {
    return std::strcmp(a.group, b.group) < 0;
  });

  int passed = 0;
  int failed = 0;
  std::vector<std::string> failed_names;
  long index = 0;
  for (const auto& c : cases) {
    const std::string full = std::string(c.group) + "." + c.name;
    if (!filter.empty() && full.find(filter) == std::string::npos) continue;
    if (index++ % shards != shard - 1) continue;
    if (list) {
      std::printf("%s\n", full.c_str());
      continue;
    }
    std::printf("[ RUN  ] %s\n", full.c_str());
    std::fflush(stdout);
    t::reset_failures();
    try {
      c.fn();
    } catch (const std::exception& e) {
      t::fail(__FILE__, __LINE__, std::string("uncaught exception: ") + e.what());
    } catch (...) {
      t::fail(__FILE__, __LINE__, "uncaught non-standard exception");
    }
    if (t::failures_in_current_test() == 0) {
      ++passed;
      std::printf("[  OK  ] %s\n", full.c_str());
    } else {
      ++failed;
      failed_names.push_back(full);
      std::printf("[ FAIL ] %s\n", full.c_str());
    }
    std::fflush(stdout);
  }
  if (list) return 0;

  std::printf("\n%d passed, %d failed, %d total\n", passed, failed, passed + failed);
  for (const auto& name : failed_names) std::printf("  failed: %s\n", name.c_str());

  if (bench) {
    std::printf("\n== benchmarks ==\n");
    for (const auto& b : t::bench_registry()) {
      if (!filter.empty() && (std::string("bench.") + b.name).find(filter) == std::string::npos) continue;
      std::printf("[ BENCH ] %s\n", b.name);
      std::fflush(stdout);
      b.fn();
      std::fflush(stdout);
    }
  }
  return failed == 0 ? 0 : 1;
}
