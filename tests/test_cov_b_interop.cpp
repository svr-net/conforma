// The plugin registry and the C ABI beyond what a program reaches: the plugin classes
// called directly, and the guards that keep every exception, an allocation that fails among
// them, from crossing the C functions.
#include <cstdlib>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>

#include "conforma/interop.hpp"
#include "conforma/quantum.hpp"
#include "test_framework.hpp"

// The test binary's own operator new: as the standard one, except that a test can make the
// n-th allocation of its own thread fail (fail_allocation below). The count is per thread,
// so other threads of the process allocate as usual.
namespace {
thread_local int g_fail_in = 0;
}  // namespace

void* operator new(std::size_t size) {
  if (g_fail_in > 0 && --g_fail_in == 0) throw std::bad_alloc();
  if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
  throw std::bad_alloc();
}
// The nothrow forms too (std::stable_sort's temporary buffer uses them): left to the
// sanitizer's runtime, their memory would come from its operator new and go back through the
// free below, which AddressSanitizer reports as an alloc-dealloc mismatch.
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
  try {
    return ::operator new(size);
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }

using namespace conforma;

namespace {

/// The next allocation of this thread throws std::bad_alloc.
void fail_allocation() { g_fail_in = 1; }

template <class Fn>
bool throws_with(Fn&& fn, const std::string& part) {
  try {
    fn();
  } catch (const std::runtime_error& e) {
    return std::string(e.what()).find(part) != std::string::npos;
  }
  return false;
}

double flat_metric(const double*, const double*, size_t, void*) { return 1.0; }
int zero_embedding(const char*, size_t, double* out, size_t dim, void*) {
  for (size_t i = 0; i < dim; ++i) out[i] = 0.0;
  return 0;
}

quantum::StatevectorBackend* sv(void* state) { return static_cast<quantum::StatevectorBackend*>(state); }

/// A backend through the C table with only the required entries: no expectation values.
conforma_backend_vtable bare_vtable() {
  conforma_backend_vtable vt{};
  vt.create = [](void*) -> void* { return new quantum::StatevectorBackend(); };
  vt.destroy = [](void* state) { delete sv(state); };
  vt.num_qubits = [](void* state) -> size_t { return sv(state)->num_qubits(); };
  vt.grow = [](void* state, size_t n) { sv(state)->grow(n); };
  vt.apply = [](void*, const double*, size_t, const uint32_t*, size_t, const uint32_t*, const uint8_t*, size_t) {};
  vt.prob_one = [](void* state, uint32_t q) -> double { return sv(state)->prob_one(q); };
  vt.collapse = [](void* state, uint32_t q, int outcome) { sv(state)->collapse(q, outcome); };
  return vt;
}

}  // namespace

TEST(cov_b_interop, a_plugin_metric_names_itself) {
  CHECK(interop::register_metric("cov_b_metric", [](const Vec&, const Vec&) { return 0.5; }, true));
  CHECK(!interop::register_metric("cov_b_metric", [](const Vec&, const Vec&) { return 0.5; }, true));  // taken
  const std::shared_ptr<const IDistanceMetric> metric = interop::find_metric("cov_b_metric");
  CHECK(metric != nullptr);
  if (metric == nullptr) return;
  CHECK_EQ(std::string(metric->name()), std::string("cov_b_metric"));
  CHECK(metric->is_metric());
  CHECK_EQ(metric->distance(Vec{1.0}, Vec{0.0}), 0.5);
  CHECK(interop::find_metric("cov_b_no_such_metric") == nullptr);
  CHECK(!interop::register_metric("9starts_with_a_digit", [](const Vec&, const Vec&) { return 0.0; }, true));
  CHECK(!interop::register_metric(std::string(65, 'a'), [](const Vec&, const Vec&) { return 0.0; }, true));
  CHECK(!interop::register_metric("path", [](const Vec&, const Vec&) { return 0.0; }, true));
  CHECK(!interop::register_metric("cov_b_empty_fn", interop::MetricFn(), true));
}

TEST(cov_b_interop, a_plugin_backend_says_what_it_cannot_do) {
  static const conforma_backend_vtable vt = bare_vtable();
  CHECK_EQ(conforma_register_backend("cov_b_bare", &vt, nullptr), 1);
  CHECK_EQ(conforma_register_backend("cov_b_bare", &vt, nullptr), 0);
  CHECK_EQ(conforma_register_backend(nullptr, &vt, nullptr), 0);
  CHECK_EQ(conforma_register_backend("cov_b_none", nullptr, nullptr), 0);
  std::unique_ptr<quantum::IQuantumBackend> backend = interop::make_backend("cov_b_bare");
  CHECK(backend != nullptr);
  if (backend == nullptr) return;
  CHECK_EQ(std::string(backend->name()), std::string("cov_b_bare"));
  backend->grow(1);
  CHECK_EQ(backend->num_qubits(), 1u);
  CHECK(!backend->supports_channels());
  const quantum::Matrix identity = quantum::Matrix::identity(2);
  CHECK(throws_with([&] { backend->apply_kraus(std::span<const quantum::Matrix>(&identity, 1), 0); },
                    "the backend `cov_b_bare` has no noise channels"));
  const std::uint32_t q = 0;
  CHECK(throws_with([&] { (void)backend->expect_pauli("Z", std::span<const std::uint32_t>(&q, 1)); },
                    "does not compute expectation values"));
  CHECK(throws_with([&] { (void)backend->save(); }, "the backend `cov_b_bare` has no snapshot"));
  CHECK(throws_with([&] { backend->load(""); }, "has no snapshot"));
  CHECK(interop::make_backend("cov_b_no_such_backend") == nullptr);
}

TEST(cov_b_interop, registering_while_memory_runs_out_answers_no) {
  static const conforma_backend_vtable vt = bare_vtable();
  fail_allocation();
  CHECK_EQ(conforma_register_metric("cov_b_oom_metric", &flat_metric, nullptr, 1), 0);
  fail_allocation();
  CHECK_EQ(conforma_register_embedding("cov_b_oom_embedding", &zero_embedding, nullptr), 0);
  fail_allocation();
  CHECK_EQ(conforma_register_backend("cov_b_oom_backend", &vt, nullptr), 0);
  // Nothing was registered: the names are free afterwards.
  CHECK_EQ(conforma_register_metric("cov_b_oom_metric", &flat_metric, nullptr, 1), 1);
  CHECK_EQ(conforma_register_embedding("cov_b_oom_embedding", &zero_embedding, nullptr), 1);
  CHECK_EQ(conforma_register_backend("cov_b_oom_backend", &vt, nullptr), 1);
  CHECK_EQ(conforma_register_embedding(nullptr, &zero_embedding, nullptr), 0);
}

TEST(cov_b_interop, an_engine_while_memory_runs_out) {
  fail_allocation();
  CHECK(conforma_engine_new(1, 0) == nullptr);

  conforma_engine* engine = conforma_engine_new(1, 0);
  CHECK(engine != nullptr);
  if (engine == nullptr) return;
  fail_allocation();
  CHECK_EQ(conforma_engine_run(engine, "print(1);"), 1);
  CHECK(std::string(conforma_engine_diagnostics(engine)).find("\"code\":\"E0900\"") != std::string::npos);
  // The engine is still usable.
  CHECK_EQ(conforma_engine_run(engine, "print(2);"), 0);
  CHECK_EQ(std::string(conforma_engine_output(engine)), std::string("2\n"));
  CHECK_EQ(conforma_engine_run(engine, nullptr), 1);
  CHECK_EQ(conforma_engine_run(nullptr, "print(3);"), 1);
  CHECK_EQ(std::string(conforma_engine_output(nullptr)), std::string(""));
  CHECK_EQ(std::string(conforma_engine_diagnostics(nullptr)), std::string(""));
  conforma_engine_free(engine);
  conforma_engine_free(nullptr);
}

TEST(cov_b_interop, what_is_not_a_standard_exception_stops_at_the_c_abi) {
  // A backend whose factory throws something that is not a std::exception, when the program
  // names it: it leaves the engine and is stopped by conforma_engine_run.
  CHECK(interop::register_backend("cov_b_throwing", []() -> std::unique_ptr<quantum::IQuantumBackend> { throw 7; }));
  conforma_engine* engine = conforma_engine_new(1, 0);
  CHECK(engine != nullptr);
  if (engine == nullptr) return;
  CHECK_EQ(conforma_engine_run(engine, "quantum { backend: cov_b_throwing }\nprint(1);"), 1);
  conforma_engine_free(engine);
}
