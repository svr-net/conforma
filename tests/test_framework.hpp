// Minimal self-contained test framework (the project has no external dependencies).
#pragma once

#include <atomic>
#include <cmath>
#include <sstream>
#include <string>
#include <vector>

namespace t {

struct Case {
  const char* group;
  const char* name;
  void (*fn)();
};

std::vector<Case>& registry();
/// Benchmarks are not tests: they run only with --bench, after the tests.
std::vector<Case>& bench_registry();
void fail(const char* file, int line, const std::string& message);
/// Directory holding the example .conforma programs (overridable with --examples=).
const std::string& examples_dir();

struct Registrar {
  Registrar(const char* group, const char* name, void (*fn)()) { registry().push_back({group, name, fn}); }
};
struct BenchRegistrar {
  BenchRegistrar(const char* name, void (*fn)()) { bench_registry().push_back({"bench", name, fn}); }
};

template <class A, class B>
std::string describe(const char* expr_a, const char* expr_b, const A& a, const B& b) {
  std::ostringstream os;
  os << expr_a << " == " << expr_b << "  (left: " << a << ", right: " << b << ")";
  return os.str();
}

}  // namespace t

#define TEST(group, name)                                                      \
  static void test_##group##_##name();                                         \
  static const ::t::Registrar registrar_##group##_##name(#group, #name,        \
                                                         &test_##group##_##name); \
  static void test_##group##_##name()

#define BENCH(name)                                                            \
  static void bench_##name();                                                  \
  static const ::t::BenchRegistrar bench_registrar_##name(#name, &bench_##name); \
  static void bench_##name()

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) ::t::fail(__FILE__, __LINE__, "CHECK(" #cond ")");            \
  } while (0)

#define CHECK_MSG(cond, msg)                                                   \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::ostringstream check_os_;                                            \
      check_os_ << "CHECK(" #cond ") " << msg;                                 \
      ::t::fail(__FILE__, __LINE__, check_os_.str());                          \
    }                                                                          \
  } while (0)

#define CHECK_EQ(a, b)                                                         \
  do {                                                                         \
    const auto check_a_ = (a); /* by value: (a) may point into a temporary */  \
    const auto check_b_ = (b);                                                 \
    if (!(check_a_ == check_b_))                                               \
      ::t::fail(__FILE__, __LINE__, ::t::describe(#a, #b, check_a_, check_b_)); \
  } while (0)

#define CHECK_NEAR(a, b, tol)                                                  \
  do {                                                                         \
    const double check_a_ = static_cast<double>(a);                            \
    const double check_b_ = static_cast<double>(b);                            \
    if (!(std::fabs(check_a_ - check_b_) <= (tol))) {                          \
      std::ostringstream check_os_;                                            \
      check_os_.precision(17);                                                 \
      check_os_ << "CHECK_NEAR(" #a ", " #b ", " #tol ")  (left: " << check_a_ \
                << ", right: " << check_b_ << ")";                             \
      ::t::fail(__FILE__, __LINE__, check_os_.str());                          \
    }                                                                          \
  } while (0)

#define CHECK_THROWS(stmt)                                                     \
  do {                                                                         \
    bool check_threw_ = false;                                                 \
    try {                                                                      \
      stmt;                                                                    \
    } catch (...) {                                                            \
      check_threw_ = true;                                                     \
    }                                                                          \
    if (!check_threw_) ::t::fail(__FILE__, __LINE__, "CHECK_THROWS(" #stmt ")"); \
  } while (0)
