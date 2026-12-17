// Conforma - interop: the plugin registry and the C ABI.
//
// Concurrency: the registry is the one piece of process-wide mutable state in
// the library. It is guarded by a mutex and holds only immutable entries
// (a registered plugin is never replaced or removed), so what a lookup
// returns stays valid without the lock. Plugin functions themselves are
// called from the actor that owns the space or the machine.
#include "conforma/interop.hpp"

#include <map>
#include <mutex>
#include <stdexcept>
#include <vector>

#include "conforma/common.hpp"
#include "conforma/engine.hpp"

namespace conforma::interop {
namespace {

struct Registry {
  std::mutex mu;
  std::map<std::string, std::shared_ptr<const IDistanceMetric>> metrics;
  std::map<std::string, EmbeddingFn> embeddings;
  std::map<std::string, BackendFactory> backends;
};

Registry& registry() {
  static Registry instance;
  return instance;
}

bool valid_name(const std::string& name) {
  if (name.empty() || name.size() > 64) return false;
  for (const char c : name) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    if (!ok) return false;
  }
  return !(name[0] >= '0' && name[0] <= '9');
}

class PluginMetric final : public IDistanceMetric {
 public:
  PluginMetric(std::string name, MetricFn fn, bool is_metric)
      : name_(std::move(name)), fn_(std::move(fn)), is_metric_(is_metric) {}
  double distance(const Vec& u, const Vec& v) const override { return fn_(u, v); }
  const char* name() const noexcept override { return name_.c_str(); }
  bool is_metric() const noexcept override { return is_metric_; }

 private:
  std::string name_;
  MetricFn fn_;
  bool is_metric_;
};

/// A backend behind the C vtable.
class PluginBackend final : public quantum::IQuantumBackend {
 public:
  PluginBackend(std::string name, const conforma_backend_vtable& vtable, void* user)
      : name_(std::move(name)), vt_(vtable), state_(vtable.create(user)) {}
  ~PluginBackend() override {
    if (vt_.destroy != nullptr) vt_.destroy(state_);
  }
  PluginBackend(const PluginBackend&) = delete;
  PluginBackend& operator=(const PluginBackend&) = delete;

  const char* name() const noexcept override { return name_.c_str(); }
  std::size_t num_qubits() const noexcept override { return vt_.num_qubits(state_); }
  void grow(std::size_t n) override { vt_.grow(state_, n); }

  void apply(const quantum::Matrix& u, std::span<const std::uint32_t> targets,
             std::span<const quantum::Control> controls) override {
    const std::size_t dim = u.dim();
    std::vector<double> flat;
    flat.reserve(2 * dim * dim);
    for (std::size_t r = 0; r < dim; ++r) {
      for (std::size_t c = 0; c < dim; ++c) {
        flat.push_back(u(r, c).real());
        flat.push_back(u(r, c).imag());
      }
    }
    std::vector<std::uint32_t> control_qubits;
    std::vector<std::uint8_t> control_values;
    for (const quantum::Control& control : controls) {
      control_qubits.push_back(control.qubit);
      control_values.push_back(control.positive ? 1 : 0);
    }
    vt_.apply(state_, flat.data(), dim, targets.data(), targets.size(), control_qubits.data(), control_values.data(),
              control_qubits.size());
  }

  double prob_one(std::uint32_t q) const override { return vt_.prob_one(state_, q); }
  void collapse(std::uint32_t q, int outcome) override { vt_.collapse(state_, q, outcome); }
  bool supports_channels() const noexcept override { return false; }
  void apply_kraus(std::span<const quantum::Matrix>, std::uint32_t) override {
    throw std::runtime_error("the backend `" + name_ + "` has no noise channels");
  }
  double expect_pauli(std::string_view paulis, std::span<const std::uint32_t> qubits) const override {
    if (vt_.expect_pauli == nullptr) {
      throw std::runtime_error("the backend `" + name_ + "` does not compute expectation values");
    }
    const std::string text(paulis);
    return vt_.expect_pauli(state_, text.c_str(), qubits.data(), qubits.size());
  }
  std::string save() const override { throw std::runtime_error("the backend `" + name_ + "` has no snapshot"); }
  void load(std::string_view) override { throw std::runtime_error("the backend `" + name_ + "` has no snapshot"); }

 private:
  std::string name_;
  conforma_backend_vtable vt_;
  void* state_;
};

}  // namespace

bool register_metric(const std::string& name, MetricFn fn, bool is_metric) {
  if (!valid_name(name) || !fn || name == "midpoint" || name == "path") return false;
  Registry& r = registry();
  const std::lock_guard<std::mutex> lock(r.mu);
  return r.metrics.emplace(name, std::make_shared<PluginMetric>(name, std::move(fn), is_metric)).second;
}

bool register_embedding(const std::string& name, EmbeddingFn fn) {
  if (!valid_name(name) || !fn || name == "hash") return false;
  Registry& r = registry();
  const std::lock_guard<std::mutex> lock(r.mu);
  return r.embeddings.emplace(name, std::move(fn)).second;
}

bool register_backend(const std::string& name, BackendFactory factory) {
  if (!valid_name(name) || !factory || name == "statevector" || name == "density") return false;
  Registry& r = registry();
  const std::lock_guard<std::mutex> lock(r.mu);
  return r.backends.emplace(name, std::move(factory)).second;
}

std::shared_ptr<const IDistanceMetric> find_metric(const std::string& name) {
  Registry& r = registry();
  const std::lock_guard<std::mutex> lock(r.mu);
  const auto it = r.metrics.find(name);
  return it != r.metrics.end() ? it->second : nullptr;
}

std::optional<EmbeddingFn> find_embedding(const std::string& name) {
  if (name == "hash") return EmbeddingFn(&hash_embedding);
  Registry& r = registry();
  const std::lock_guard<std::mutex> lock(r.mu);
  const auto it = r.embeddings.find(name);
  if (it == r.embeddings.end()) return std::nullopt;
  return it->second;
}

std::unique_ptr<quantum::IQuantumBackend> make_backend(const std::string& name) {
  BackendFactory factory;
  {
    Registry& r = registry();
    const std::lock_guard<std::mutex> lock(r.mu);
    const auto it = r.backends.find(name);
    if (it == r.backends.end()) return nullptr;
    factory = it->second;
  }
  return factory();
}

Vec hash_embedding(std::string_view text, std::size_t dim) {
  Vec out(dim, 0.0);
  if (dim == 0) return out;
  std::string padded = " ";
  for (const char c : text) padded.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
  padded.push_back(' ');
  bool any = false;
  for (std::size_t i = 0; i + 3 <= padded.size(); ++i) {
    std::uint64_t h = 1469598103934665603ull;  // FNV-1a over the trigram
    for (std::size_t j = 0; j < 3; ++j) {
      h ^= static_cast<unsigned char>(padded[i + j]);
      h *= 1099511628211ull;
    }
    h = Rng::mix(h, 0x9e3779b97f4a7c15ull);  // spread the three bytes over all 64 bits
    out[static_cast<std::size_t>((h >> 1) % dim)] += (h & 1u) != 0 ? 1.0 : -1.0;
    any = true;
  }
  if (!any) out[0] = 1.0;
  return out;
}

}  // namespace conforma::interop

// --- the C ABI ------------------------------------------------------------------
// No exception crosses these functions.

struct conforma_engine {
  std::mutex mu;  ///< the Console actor appends from its own thread
  std::string output;
  std::string output_view;
  std::string diagnostics;
  std::unique_ptr<conforma::Engine> engine;
};

extern "C" {

int conforma_register_metric(const char* name, conforma_metric_fn fn, void* user, int is_metric) {
  if (name == nullptr || fn == nullptr) return 0;
  try {
    return conforma::interop::register_metric(
               name,
               [fn, user](const conforma::Vec& u, const conforma::Vec& v) {
                 return fn(u.data(), v.data(), u.size() < v.size() ? u.size() : v.size(), user);
               },
               is_metric != 0)
               ? 1
               : 0;
  } catch (...) {
    return 0;
  }
}

int conforma_register_embedding(const char* name, conforma_embedding_fn fn, void* user) {
  if (name == nullptr || fn == nullptr) return 0;
  try {
    return conforma::interop::register_embedding(name,
                                                 [fn, user](std::string_view text, std::size_t dim) {
                                                   conforma::Vec out(dim, 0.0);
                                                   if (fn(text.data(), text.size(), out.data(), dim, user) != 0) {
                                                     throw std::runtime_error("the embedding plugin reported an error");
                                                   }
                                                   return out;
                                                 })
               ? 1
               : 0;
  } catch (...) {
    return 0;
  }
}

int conforma_register_backend(const char* name, const conforma_backend_vtable* vtable, void* user) {
  if (name == nullptr || vtable == nullptr) return 0;
  if (vtable->create == nullptr || vtable->num_qubits == nullptr || vtable->grow == nullptr || vtable->apply == nullptr ||
      vtable->prob_one == nullptr || vtable->collapse == nullptr) {
    return 0;
  }
  try {
    const conforma_backend_vtable copy = *vtable;
    const std::string id = name;
    return conforma::interop::register_backend(id,
                                               [id, copy, user]() -> std::unique_ptr<conforma::quantum::IQuantumBackend> {
                                                 return std::make_unique<conforma::interop::PluginBackend>(id, copy, user);
                                               })
               ? 1
               : 0;
  } catch (...) {
    return 0;
  }
}

const char* conforma_version(void) { return conforma::kVersion; }

conforma_engine* conforma_engine_new(uint64_t seed, unsigned threads) {
  try {
    auto handle = std::make_unique<conforma_engine>();
    conforma_engine* raw = handle.get();
    conforma::EngineOptions options;
    options.seed = seed;
    options.threads = threads;
    options.out = [raw](std::string_view line) {
      const std::lock_guard<std::mutex> lock(raw->mu);
      raw->output.append(line);
      raw->output.push_back('\n');
    };
    handle->engine = std::make_unique<conforma::Engine>(std::move(options));
    return handle.release();
  } catch (...) {
    return nullptr;
  }
}

int conforma_engine_run(conforma_engine* engine, const char* source) {
  if (engine == nullptr || source == nullptr) return 1;
  try {
    std::vector<conforma::Diagnostic> diagnostics;
    const bool ok = engine->engine->run(source, diagnostics);
    engine->diagnostics.clear();
    for (const conforma::Diagnostic& d : diagnostics) engine->diagnostics += conforma::to_json(d, "<source>") + "\n";
    return ok ? 0 : 1;
  } catch (const std::exception& e) {
    engine->diagnostics = std::string("{\"severity\":\"error\",\"code\":\"E0900\",\"message\":\"") +
                          conforma::json_escape(e.what()) + "\"}\n";
    return 1;
  } catch (...) {
    return 1;
  }
}

const char* conforma_engine_output(conforma_engine* engine) {
  if (engine == nullptr) return "";
  const std::lock_guard<std::mutex> lock(engine->mu);
  engine->output_view = engine->output;
  return engine->output_view.c_str();
}

const char* conforma_engine_diagnostics(conforma_engine* engine) {
  return engine == nullptr ? "" : engine->diagnostics.c_str();
}

void conforma_engine_free(conforma_engine* engine) {
  if (engine == nullptr) return;
  engine->engine.reset();  // stops the actors before the output buffer goes away
  delete engine;
}

}  // extern "C"
