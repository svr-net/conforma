// Conforma - engine: the HIR interpreter and the engine's actors.
//
// Concurrency rules followed here (see also docs/concurrency.md)
// --------------------------------------------------------------
//  * Every piece of mutable state below belongs to exactly one actor and is
//    touched only inside that actor's handlers: the conformal field and the
//    entity directory (SpaceCoordinator), the index (LayerRouter), the
//    quantum machine (QuantumExecutor), an entity's data (Entity), a script
//    actor's state (ScriptActor), the printed lines (Console), the trace
//    (Trace). The top level's variables belong to the thread that calls
//    Engine::run.
//  * `Shared` (lowered code, declared manifolds) is written only while a
//    chunk is being loaded, which happens when no actor is running, and is
//    read-only afterwards.
//  * The coordinator, the router, the executor, the console and the trace
//    never wait for another actor (`never_waits`): they answer from their own
//    state and at most `tell`. Clients (the top level, script actors, query
//    and entity actors) orchestrate multi-actor operations step by step, so a
//    waiting handler only ever waits for an actor that can run.
//  * Errors a program can cause (a duplicate name, a qubit used after
//    measurement, a box that is too short) are replies, not actor failures:
//    the engine's actors keep their state, the caller gets the message.
#include "conforma/engine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "conforma/common.hpp"
#include "conforma/ecga.hpp"
#include "conforma/ecga_ops.hpp"
#include "conforma/geometry.hpp"
#include "conforma/grammar.hpp"
#include "conforma/links.hpp"
#include "conforma/interop.hpp"
#include "conforma/kernel.hpp"
#include "conforma/math.hpp"
#include "conforma/native.hpp"
#include "conforma/space_file.hpp"

#if defined(__GLIBC__)
#include <pthread.h>
#endif
#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#include <emscripten/stack.h>
#endif
#include "conforma/quantum.hpp"
#include "ir.hpp"
#include "pack.hpp"

namespace conforma {

namespace {
class Args;
class Vm;
struct Shared;
/// What the actors of a part are started with.
struct Start {
  ActorOptions leaf;  ///< an actor that never waits for another
  unsigned threads = 0;
  std::chrono::nanoseconds entity_idle{0};
  bool trace = false;
  bool record_quantum = false;
};
using BuiltIn = RuntimeValue (Vm::*)(const std::string& name, const Args& args, Span span);
}  // namespace

/// The operations of the runtime's parts, each reached only through its pointer here. The interpreter has them all
/// (`every_part`). A compiled program sets those of the parts it uses (native.hpp): nothing else names the code of the
/// others, so the linker leaves it out.
struct native::Parts {
  BuiltIn algebra = nullptr;   ///< `ga_...`: conformal geometric algebra
  BuiltIn grammars = nullptr;  ///< `grammar_...`
  BuiltIn links = nullptr;     ///< `links_...`
  BuiltIn boxed_maps = nullptr;  ///< ParMap, ParSet and ParIndex of boxed values: a compiled program has its own, by type
  // Spaces: their built-ins and queries, their actors, and what declares one.
  BuiltIn spaces = nullptr;
  RuntimeValue (Vm::*route)(const ir::RoutePlan& plan, const std::vector<RuntimeValue>& args) = nullptr;
  void (*start_spaces)(ActorSystem& system, const Start& with) = nullptr;
  void (*create_space)(Shared& shared, ActorSystem& system, std::uint64_t seed, const ast::SpaceDecl& decl) = nullptr;
  // The quantum machine: its actor, and the gates and calibrations a program declares.
  void (*start_quantum)(ActorSystem& system, const Start& with) = nullptr;
  void (*define_gate)(ActorSystem& system, const ast::GateDecl& decl) = nullptr;
  void (*calibrate)(ActorSystem& system, const ast::DefcalDecl& decl, double dt) = nullptr;
};

std::string to_json(const TraceEvent& event) {
  return "{\"seq\":" + std::to_string(event.seq) + ",\"kind\":\"" + json_escape(event.kind) + "\",\"actor\":\"" +
         json_escape(event.actor) + "\",\"text\":\"" + json_escape(event.text) + "\"}";
}

namespace {

const char* const kCoordinator = "SpaceCoordinator";
const char* const kRouter = "LayerRouter";
const char* const kEntity = "Entity";
const char* const kQuery = "Query";
const char* const kQuantum = "QuantumExecutor";
const char* const kConsole = "Console";
const char* const kTrace = "Trace";

ActorId coordinator_of(const std::string& space) { return ActorId{kCoordinator, space}; }
ActorId router_of(const std::string& space) { return ActorId{kRouter, space}; }
ActorId executor_id() { return ActorId{kQuantum, "main"}; }

// --- payloads (immutable once sent) ---------------------------------------------
struct ErrorReply final : MessagePayload {
  std::string message;
  int index = -1;  ///< instruction of a QISA block that failed, if any
};
struct SpaceSpec final : MessagePayload {
  Manifold manifold;
  double omega0 = 1.0;
  HnswParams params;
  std::string metric = "midpoint";
  std::size_t path_steps = 32;
  std::string embedding;
};
struct FieldPayload final : MessagePayload {
  ConformalField field;
};
struct RoutePayload final : MessagePayload {
  RouteState route;
  std::vector<Hit> hits;
  SearchStats stats;
};
/// The hits of many queries at once (nearest_all), in the order of the queries.
struct BatchPayload final : MessagePayload {
  std::vector<std::vector<Hit>> hits;
};
/// Many names in one text, one after another: what a batch sends to the space's actors and gets from them.
struct Names final : MessagePayload {
  std::string text;
  std::vector<std::size_t> ends;  ///< where each name ends in `text`
  Names() = default;
  explicit Names(const ValueList& names) {
    ends.reserve(names.size());
    for (const RuntimeValue& name : names) add(name.as<std::string>());
  }
  void add(std::string_view name) {
    text += name;
    ends.push_back(text.size());
  }
  std::size_t size() const noexcept { return ends.size(); }
  std::string_view operator[](std::size_t i) const {
    const std::size_t begin = i == 0 ? 0 : ends[i - 1];
    return std::string_view(text).substr(begin, ends[i] - begin);
  }
};
/// Many labels, one for each name asked about; a name the space does not hold has kNoLabel.
struct Labels final : MessagePayload {
  std::vector<Label> all;
};
constexpr Label kNoLabel = ~Label{0};
/// Lists of labels, one after another, and where each list ends.
struct LabelLists final : MessagePayload {
  std::vector<Label> all;
  std::vector<std::size_t> ends;
  void end() { ends.push_back(all.size()); }
  std::vector<Label> operator[](std::size_t i) const {
    const auto at = [this](std::size_t k) { return all.begin() + static_cast<std::ptrdiff_t>(k == 0 ? 0 : ends[k - 1]); };
    return std::vector<Label>(at(i), at(i + 1));
  }
};
/// The entries a batch puts in: what each is called and labelled, and, as its kind needs them, its centre and radius,
/// the spheres it is to lie in or the points it goes through, and its tags (none at all, or a list for each).
struct EntryBatch final : MessagePayload {
  std::shared_ptr<const Names> names;
  std::vector<Label> labels;
  std::vector<Vec> centres;
  std::vector<double> radii;
  LabelLists of;
  std::vector<std::vector<std::string>> tags;
  /// What an entry's level comes from in a space with channels, so that the same names make the same graph.
  std::vector<std::uint64_t> keys() const {
    std::vector<std::uint64_t> out(names->size());
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = Rng::hash((*names)[i]);
    return out;
  }
};
/// Edges between entries, in their order.
struct EdgeBatch final : MessagePayload {
  std::vector<Label> froms;
  std::vector<Label> tos;
  std::vector<std::string> tags;
};
struct QueryRequest final : MessagePayload {
  ir::RoutePlan plan;
  Vec q;
  Vec q2;
  RouteV route;
  std::int64_t k = 0;
  std::int64_t ef = 0;
  std::int64_t layer = 0;
  std::int64_t steps = 0;
  double radius = 0.0;
};
struct QuantumConfig final : MessagePayload {
  quantum::MachineConfig config;
  std::string backend = "statevector";
  std::uint32_t shots = 0;  ///< swap tests and kernels: 0 = the exact probability, otherwise sampled
};
struct GatePayload final : MessagePayload {
  quantum::GateDef def;
};
struct CalibrationPayload final : MessagePayload {
  std::string name;
  quantum::Calibration calibration;
};
struct BlockPayload final : MessagePayload {
  ir::QisaBlock block;
};

RuntimeValue error_reply(std::string message, int index = -1) {
  auto error = std::make_shared<ErrorReply>();
  error->message = std::move(message);
  error->index = index;
  return OpaqueV{std::move(error)};
}

const ErrorReply* as_error(const RuntimeValue& value) {
  if (const OpaqueV* opaque = std::get_if<OpaqueV>(&value.v)) return dynamic_cast<const ErrorReply*>(opaque->payload.get());
  return nullptr;
}

template <class T>
const T& payload_of(const ActorMessage& message) {
  const T* payload = dynamic_cast<const T*>(message.payload.get());
  if (payload == nullptr) throw std::runtime_error("the message " + message.type + " carries no payload of the expected kind");
  return *payload;
}

template <class T>
const T& opaque_as(const RuntimeValue& value) {
  const OpaqueV* opaque = std::get_if<OpaqueV>(&value.v);
  const T* payload = opaque != nullptr ? dynamic_cast<const T*>(opaque->payload.get()) : nullptr;
  if (payload == nullptr) throw std::runtime_error("an engine actor answered with an unexpected reply");
  return *payload;
}

ActorMessage msg(std::string type, std::vector<RuntimeValue> args = {},
                 std::shared_ptr<const MessagePayload> payload = nullptr) {
  ActorMessage message;
  message.type = std::move(type);
  message.args = std::move(args);
  message.payload = std::move(payload);
  return message;
}

/// An error that carries the place in the source where it happened.
using RuntimeError = native::Failure;

/// Carries the instruction index of a failed QISA block to the interpreter.
class BlockError : public std::runtime_error {
 public:
  BlockError(const std::string& message, int instr) : std::runtime_error(message), index(instr) {}
  int index;
};

/// ask + wait + check: the reply of an engine actor, or its error as an exception.
RuntimeValue request(ActorSystem& sys, const ActorId& to, std::string type, std::vector<RuntimeValue> args = {},
                     std::shared_ptr<const MessagePayload> payload = nullptr) {
  RuntimeValue reply = sys.ask_sync(to, msg(std::move(type), std::move(args), std::move(payload)));
  if (const ErrorReply* error = as_error(reply)) {
    if (error->index >= 0) throw BlockError(error->message, error->index);
    throw std::runtime_error(error->message);
  }
  return reply;
}

/// request for a batch: the payload is shared with the actor, and what it answers is of the kind `T`.
template <class T>
std::shared_ptr<const T> batch_of(ActorSystem& sys, const ActorId& to, std::string type, std::shared_ptr<const MessagePayload> payload) {
  const RuntimeValue reply = request(sys, to, std::move(type), {}, std::move(payload));
  return std::static_pointer_cast<const T>(std::get<OpaqueV>(reply.v).payload);
}

/// The names of the entries hit, in their order.
std::shared_ptr<const Names> names_for(ActorSystem& sys, const std::string& space, const std::vector<Hit>& hits) {
  auto labels = std::make_shared<Labels>();
  labels->all.reserve(hits.size());
  for (const Hit& h : hits) labels->all.push_back(h.label);
  return batch_of<Names>(sys, coordinator_of(space), "Names", std::move(labels));
}

void trace_event(ActorSystem& sys, const std::string& kind, const std::string& actor, std::string text) {
  (void)sys.tell(ActorId{kTrace, "main"},
                 msg("Event", {RuntimeValue(static_cast<std::int64_t>(sys.next_seq())), RuntimeValue(kind),
                               RuntimeValue(actor), RuntimeValue(std::move(text))}));
}

// --- value helpers -------------------------------------------------------------------
double to_double(const RuntimeValue& v) {
  if (const auto* p = std::get_if<std::int64_t>(&v.v)) return static_cast<double>(*p);
  if (const auto* p = std::get_if<double>(&v.v)) return *p;
  if (const auto* p = std::get_if<AngleV>(&v.v)) return p->rad;
  if (const auto* p = std::get_if<DurationV>(&v.v)) return p->seconds;
  if (const auto* p = std::get_if<bool>(&v.v)) return *p ? 1.0 : 0.0;
  if (const auto* p = std::get_if<BitsV>(&v.v)) return static_cast<double>(p->to_uint());
  if (const auto* p = std::get_if<std::uint64_t>(&v.v)) return static_cast<double>(*p);
  if (const auto* p = std::get_if<I128V>(&v.v)) return static_cast<double>(p->v);
  if (!v.is<U128V>()) throw std::runtime_error(std::string("a number is needed here, found ") + v.type_name());
  return static_cast<double>(v.as<U128V>().v);
}

std::int64_t to_int(const RuntimeValue& v) {
  if (const auto* p = std::get_if<std::int64_t>(&v.v)) return *p;
  if (const auto* p = std::get_if<bool>(&v.v)) return *p ? 1 : 0;
  if (const auto* p = std::get_if<BitsV>(&v.v)) return static_cast<std::int64_t>(p->to_uint());
  if (const auto* p = std::get_if<double>(&v.v)) {
    if (std::isfinite(*p) && std::fabs(*p) < 9.2e18) return static_cast<std::int64_t>(*p);
    throw std::runtime_error("the number " + format_double(*p) + " has no integer value");
  }
  if (const auto* p = std::get_if<std::uint64_t>(&v.v)) return static_cast<std::int64_t>(*p);  // the same 64 bits
  if (const auto* p = std::get_if<I128V>(&v.v)) return static_cast<std::int64_t>(static_cast<std::uint64_t>(p->v));  // the low 64 bits
  if (!v.is<U128V>()) throw std::runtime_error(std::string("an integer is needed here, found ") + v.type_name());
  return static_cast<std::int64_t>(static_cast<std::uint64_t>(v.as<U128V>().v));
}

bool is_wide(const RuntimeValue& v) noexcept { return v.is<I128V>() || v.is<U128V>(); }

/// An integer as 128 bits: an Int (and an I128) with its sign carried up, a U64 as it is.
uint128 to_wide(const RuntimeValue& v) {
  if (const auto* p = std::get_if<I128V>(&v.v)) return static_cast<uint128>(p->v);
  if (const auto* p = std::get_if<U128V>(&v.v)) return p->v;
  if (const auto* p = std::get_if<std::uint64_t>(&v.v)) return *p;
  return static_cast<uint128>(static_cast<int128>(to_int(v)));
}

/// `v` as an integer of `code` bits (negative: signed): the low bits are kept. A U64 is
/// held as an unsigned value of its own; the narrower widths as an Int inside their range.
RuntimeValue wrap_int(const RuntimeValue& v, int code) {
  if (code == 128) return U128V{to_wide(v)};
  if (code == -128) return I128V{static_cast<int128>(to_wide(v))};
  const auto raw = static_cast<std::uint64_t>(to_int(v));
  switch (code) {
    case 8: return static_cast<std::int64_t>(static_cast<std::uint8_t>(raw));
    case 16: return static_cast<std::int64_t>(static_cast<std::uint16_t>(raw));
    case 32: return static_cast<std::int64_t>(static_cast<std::uint32_t>(raw));
    case 64: return raw;
    case -8: return static_cast<std::int64_t>(static_cast<std::int8_t>(raw));
    case -16: return static_cast<std::int64_t>(static_cast<std::int16_t>(raw));
    case -32: return static_cast<std::int64_t>(static_cast<std::int32_t>(raw));
    default: return static_cast<std::int64_t>(raw);
  }
}

/// A list of bytes from its compact form, or from a list of integers.
std::vector<std::uint8_t> to_bytes(const RuntimeValue& v) {
  if (const auto* p = std::get_if<BytesV>(&v.v)) return p->data;
  if (!v.is<ValueList>()) throw std::runtime_error(std::string("a list of bytes is needed here, found ") + v.type_name());
  std::vector<std::uint8_t> out;
  out.reserve(v.as<ValueList>().size());
  for (const RuntimeValue& item : v.as<ValueList>()) out.push_back(static_cast<std::uint8_t>(to_int(item)));
  return out;
}

const RecordV& to_record(const RuntimeValue& v, const char* what) {
  if (!v.is<RecordV>()) throw std::runtime_error(std::string(what) + " is needed here, found " + v.type_name());
  return v.as<RecordV>();
}

std::string no_entry(const RuntimeValue& key) { return "the map has no entry for the key " + key.to_string(); }

/// The arguments of a built-in function: each one is read where it is - a register, a
/// variable, an item inside a variable - and none is copied to be passed. Up to kHeld of them
/// are pointed to from inside the Args, which lives on the stack; only a call with more puts
/// its pointers on the heap.
class Args {
 public:
  Args() = default;
  /// The `n` values at `values`, read in place; they must outlive this.
  Args(const RuntimeValue* values, std::size_t n) {
    reserve(n);
    for (std::size_t i = 0; i < n; ++i) add(values[i]);
  }
  explicit Args(const std::vector<RuntimeValue>& values) : Args(values.data(), values.size()) {}
  Args(const Args&) = delete;
  Args& operator=(const Args&) = delete;
  void reserve(std::size_t n) {
    if (n > kHeld) more_.reserve(n);
  }
  void add(const RuntimeValue& value) {
    if (n_ < kHeld && more_.empty()) {
      held_[n_] = &value;
    } else {
      if (more_.empty()) more_.assign(held_.begin(), held_.begin() + static_cast<std::ptrdiff_t>(n_));
      more_.push_back(&value);
    }
    ++n_;
  }
  const RuntimeValue& at(std::size_t i) const {
    if (i >= n_) throw std::runtime_error("a built-in function was called with too few arguments");
    return (*this)[i];
  }
  const RuntimeValue& operator[](std::size_t i) const { return *(more_.empty() ? held_[i] : more_[i]); }
  std::size_t size() const noexcept { return n_; }

 private:
  static constexpr std::size_t kHeld = 6;  ///< more than nearly every built-in takes
  std::array<const RuntimeValue*, kHeld> held_{};
  std::vector<const RuntimeValue*> more_;  ///< all of them, once there are more than kHeld
  std::size_t n_ = 0;
};

std::size_t slice_bounds(const Args& a, std::size_t size, std::size_t& from) {
  const std::int64_t lo = to_int(a.at(1));
  const std::int64_t hi = to_int(a.at(2));
  if (lo < 0 || hi < lo || static_cast<std::uint64_t>(hi) > size) {
    throw std::runtime_error("slice " + std::to_string(lo) + " .. " + std::to_string(hi) + " is outside 0 .. " + std::to_string(size));
  }
  from = static_cast<std::size_t>(lo);
  return static_cast<std::size_t>(hi - lo);
}

Vec to_vec(const RuntimeValue& v) {
  // A point is handed over as its Vec (`position`), and a list of numbers is a Vec already.
  if (!v.is<Vec>()) throw std::runtime_error(std::string("a vector is needed here, found ") + v.type_name());
  return v.as<Vec>();
}

/// Runs a fused kernel (src/fuse.hpp) over its leaves, worked out already and in order: on
/// the backend the program names (`math { backend: ... }`), or from its description on the
/// CPU. The sizes are checked first, in the order the program does its operations.
RuntimeValue run_kernel(const fuse::Kernel& k, const std::vector<const RuntimeValue*>& leaves, const math::Backend* backend) {
  const auto numbers = [](const RuntimeValue& v) -> const Vec& {
    if (!v.is<Vec>()) throw std::runtime_error(std::string("a vector is needed here, found ") + v.type_name());
    return v.as<Vec>();
  };
  struct Matrix {
    std::vector<const double*> rows;
    std::vector<std::size_t> sizes;
  };
  const std::size_t n_inputs = fuse::inputs_of(k);
  std::vector<conforma_math_input> inputs;
  std::vector<std::size_t> sizes;  // of each input that is a vector
  std::vector<Matrix> matrices;    // of each input that is a list of vectors
  std::vector<double> scalars;
  inputs.reserve(n_inputs);
  sizes.reserve(n_inputs);
  matrices.reserve(n_inputs);
  for (std::size_t j = 0; j < k.leaves.size(); ++j) {
    const RuntimeValue& v = *leaves[j];
    if (k.leaves[j] == fuse::Leaf::Scalar) {
      scalars.push_back(to_double(v));
      continue;
    }
    Matrix m;
    std::size_t size = 0;
    conforma_math_input in{CONFORMA_MATH_VECTOR, nullptr, nullptr};
    if (k.leaves[j] == fuse::Leaf::Vector) {
      const Vec& x = numbers(v);
      in.data = x.data();
      size = x.size();
    } else {
      in.axis = k.leaves[j] == fuse::Leaf::Rows ? CONFORMA_MATH_BY_ROW : CONFORMA_MATH_BY_COL;
      if (!v.is<ValueList>()) throw std::runtime_error(std::string("a list of vectors is needed here, found ") + v.type_name());
      for (const RuntimeValue& row : v.as<ValueList>()) {
        const Vec& x = numbers(row);
        m.rows.push_back(x.data());
        m.sizes.push_back(x.size());
      }
    }
    inputs.push_back(in);
    sizes.push_back(size);
    matrices.push_back(std::move(m));
  }
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    if (inputs[i].axis != CONFORMA_MATH_VECTOR) inputs[i].rows = matrices[i].rows.data();
  }
  for (const fuse::Join& join : k.joins) {
    if (sizes[join.left] != sizes[join.right]) throw RuntimeError("the two vectors have different sizes", join.span);
  }
  std::size_t n = 0;
  std::size_t rows = 1;
  std::size_t cols = 1;
  if (k.name == "matvec" || k.name == "distances") {
    n = sizes[k.first];
    const Matrix& m = matrices[0];
    rows = m.rows.size();
    for (std::size_t r = 0; r < rows; ++r) {
      if (m.sizes[r] != n) {
        throw RuntimeError("row " + std::to_string(r) + " of the matrix has " + std::to_string(m.sizes[r]) + " items, the " +
                               (k.name == "matvec" ? "vector " : "point ") + std::to_string(n),
                           k.span);
      }
    }
  } else if (k.name == "dots") {
    const Matrix& a = matrices[0];
    const Matrix& b = matrices[1];
    rows = a.rows.size();
    cols = b.rows.size();
    n = rows > 0 ? a.sizes[0] : cols > 0 ? b.sizes[0] : 0;
    for (std::size_t side = 0; side < 2; ++side) {
      const Matrix& m = side == 0 ? a : b;
      for (std::size_t r = 0; r < m.sizes.size(); ++r) {
        if (m.sizes[r] != n) {
          throw RuntimeError("row " + std::to_string(r) + " of the " + (side == 0 ? "first" : "second") + " matrix has " +
                                 std::to_string(m.sizes[r]) + " items, not " + std::to_string(n),
                             k.span);
        }
      }
    }
  } else {
    n = sizes[k.first];
  }
  const conforma_math_kernel kernel{k.shape,         k.code.data(), k.code.size(), inputs.data(), inputs.size(), scalars.data(),
                                    scalars.size(), n,             rows,          cols};
  Vec out(k.shape == CONFORMA_MATH_MAP ? n : rows * cols);
  if (!math::offer(backend, kernel, out.data())) math::run_described(kernel, out.data());
  switch (k.gives) {
    case fuse::Gives::Float: return out[0];
    case fuse::Gives::Vec: return out;
    case fuse::Gives::Matrix: break;
  }
  ValueList result;
  result.reserve(rows);
  for (std::size_t r = 0; r < rows; ++r) {
    result.emplace_back(Vec(out.begin() + static_cast<std::ptrdiff_t>(r * cols), out.begin() + static_cast<std::ptrdiff_t>((r + 1) * cols)));
  }
  return result;
}

const std::string& to_text(const RuntimeValue& v) {
  if (!v.is<std::string>()) throw std::runtime_error(std::string("a string is needed here, found ") + v.type_name());
  return v.as<std::string>();
}

ActorId to_actor(const RuntimeValue& v) {
  if (!v.is<ActorId>()) throw std::runtime_error(std::string("an actor reference is needed here, found ") + v.type_name());
  return v.as<ActorId>();
}

void expand_qubits(const RuntimeValue& v, std::vector<std::uint32_t>& out) {
  if (const auto* r = std::get_if<QRegV>(&v.v)) {
    out.insert(out.end(), r->indices.begin(), r->indices.end());
    return;
  }
  if (!v.is<QubitV>()) throw std::runtime_error(std::string("a qubit is needed here, found ") + v.type_name());
  out.push_back(v.as<QubitV>().index);
}

std::string hit_name(const HitV& hit) {
  const std::size_t prefix = hit.space.size() + 1;
  return hit.entity.key.size() >= prefix ? hit.entity.key.substr(prefix) : hit.entity.key;
}

std::string seconds_text(double seconds) { return quantum::qasm::duration_ns(seconds); }

std::string qubits_text(const std::vector<std::uint32_t>& qubits) {
  std::string out;
  for (const std::uint32_t q : qubits) out += (out.empty() ? "q" : ", q") + std::to_string(q);
  return out;
}

// --- shared, read-only after load -----------------------------------------------------
struct Shared {
  native::Parts parts;  ///< set before the actor system starts
  std::vector<std::unique_ptr<ast::Program>> programs;  ///< kept alive: the checker's info points into them
  std::vector<std::unique_ptr<ir::Module>> modules;
  struct Code {
    const ir::Module* module = nullptr;
    const ir::Function* fn = nullptr;
  };
  std::map<std::string, Code> funcs;
  std::map<std::string, Manifold> manifolds;
  bool trace = false;
  /// What a compiled program shares a kernel's loop out by (`par_collect`), among the threads
  /// of the actor system; none without a pool of threads, and in the interpreter, which runs
  /// each loop on one thread.
  KernelPool* kernels = nullptr;
  double dt = 1e-9;  ///< seconds per `dt` (quantum { dt: ... })
  /// The backend `math { backend: ... }` names; null for `cpu`, the compiled loops (and, in
  /// the interpreter, the descriptions run on the CPU).
  const math::Backend* math = nullptr;
  std::vector<std::string> args;  ///< the program's own arguments (`args()`)
  // What `main` returned. Written by the top level only, read when the run is over.
  mutable int exit_status = 0;
  mutable std::string exit_error;  ///< the Err of a `main` that returns a Result
  mutable bool exit_failed = false;
};

// --- files -------------------------------------------------------------------------------
/// An open file or a standard stream. The value a program holds is a handle: its
/// copies share the file, which closes at `close` or when the last copy goes.
/// A handle never travels in a message, so one actor at a time uses the file.
struct FileHandle final : MessagePayload {
  enum class Kind { Disk, Stdin, Stdout, Stderr };
  Kind kind = Kind::Disk;
  std::string path;
  mutable std::FILE* file = nullptr;  ///< null once closed
  bool reads = false;
  bool writes = false;
  FileHandle() = default;
  FileHandle(const FileHandle&) = delete;
  FileHandle& operator=(const FileHandle&) = delete;
  ~FileHandle() override {
    if (file != nullptr && kind == Kind::Disk) std::fclose(file);
  }
  std::string describe() const override { return "<file " + path + ">"; }
};

const FileHandle& to_file(const RuntimeValue& value) {
  const OpaqueV* opaque = std::get_if<OpaqueV>(&value.v);
  const FileHandle* file = opaque != nullptr ? dynamic_cast<const FileHandle*>(opaque->payload.get()) : nullptr;
  if (file == nullptr) throw std::runtime_error("a file is needed here");
  return *file;
}

RuntimeValue result_ok() {
  RecordV r;
  r.type = result_type();
  return r;
}
RuntimeValue result_ok(RuntimeValue value) {
  RecordV r;
  r.type = result_type();
  r.fields.push_back(std::move(value));
  return r;
}
RuntimeValue result_err(std::string error) {
  RecordV r;
  r.type = result_type();
  r.tag = 1;
  r.fields.push_back(RuntimeValue(std::move(error)));
  return r;
}
/// "cannot open notes.txt: No such file or directory"
std::string os_error(const std::string& what) {
  const int code = errno;
  return code != 0 ? what + ": " + std::strerror(code) : what;
}
/// The Err a closed file, or one opened the other way, answers with; empty when the file can be used.
std::string unusable(const FileHandle& f, bool to_read) {
  if (f.file == nullptr) return "the file " + f.path + " is closed";
  if (to_read && !f.reads) return "the file " + f.path + " is not open for reading";
  if (!to_read && !f.writes) return "the file " + f.path + " is not open for writing";
  return {};
}

// =============================================================================
// Engine actors
// =============================================================================

/// Catches everything a handler throws and turns it into an error reply.
template <class Fn>
RuntimeValue guarded(Fn&& fn) {
  try {
    return fn();
  } catch (const std::exception& e) {
    return error_reply(e.what());
  }
}

class ConsoleActor final : public Actor {
 public:
  /// `sink` takes a printed line, `raw` what a program writes to `stdout()`, as written; `flush` hands what they wrote to
  /// the operating system (nothing, for a host that takes the lines itself).
  ConsoleActor(std::function<void(std::string_view)> sink, std::function<void(std::string_view)> raw, std::function<void()> flush)
      : sink_(std::move(sink)), raw_(std::move(raw)), flush_(std::move(flush)) {}
  RuntimeValue receive(ActorContext&, const ActorMessage& message) override {
    if (message.type == "Print" && !message.args.empty()) sink_(message.args[0].to_string());
    if (message.type == "Write" && !message.args.empty()) {
      if (const std::string* text = std::get_if<std::string>(&message.args[0].v)) raw_(*text);
    }
    // asked for after the lines and writes it is to hand over: a client's messages arrive in the order it sent them
    if (message.type == "Flush" && flush_) flush_();
    return UnitV{};
  }

 private:
  std::function<void(std::string_view)> sink_;
  std::function<void(std::string_view)> raw_;
  std::function<void()> flush_;
};

class TraceActor final : public Actor {
 public:
  RuntimeValue receive(ActorContext&, const ActorMessage& message) override {
    if (message.type == "Event" && message.args.size() == 4) {
      events_.push_back(ValueList(message.args.begin(), message.args.end()));
      return UnitV{};
    }
    if (message.type != "Take") return UnitV{};  // the engine sends nothing else
    ValueList out;
    out.swap(events_);
    return out;
  }

 private:
  ValueList events_;
};

// --- the records of a saved space that the actors share (conforma/space_file.hpp) -----------
void encode_field(spacefile::Out& p, const ConformalField& field) {
  p.f64(field.omega0());
  p.f64(field.zoom());
  p.u32(static_cast<std::uint32_t>(field.anchors().size()));
  for (const Anchor& anchor : field.anchors()) {
    p.u32(static_cast<std::uint32_t>(anchor.a.size()));
    for (const double x : anchor.a) p.f64(x);
    p.f64(anchor.w);
    p.f64(anchor.sigma);
  }
}

ConformalField decode_field(spacefile::In& in, std::size_t dim) {
  const double omega0 = in.f64();
  const double zoom = in.f64();
  const std::uint32_t count = in.u32();
  if (!(omega0 > 0.0) || !(zoom > 0.0) || !std::isfinite(omega0) || !std::isfinite(zoom)) {
    throw std::runtime_error("the saved field does not fit: omega0 and zoom must be positive");
  }
  std::vector<Anchor> anchors;
  for (std::uint32_t k = 0; k < count; ++k) {
    Anchor anchor;
    const std::uint32_t n = in.u32();
    if (n != dim) throw std::runtime_error("the saved field does not fit: an anchor of the wrong dimension");
    anchor.a.resize(n);
    for (double& x : anchor.a) x = in.f64();
    anchor.w = in.f64();
    anchor.sigma = in.f64();
    if (!(anchor.sigma > 0.0) || !std::isfinite(anchor.w)) throw std::runtime_error("the saved field does not fit: an anchor out of range");
    anchors.push_back(std::move(anchor));
  }
  if (!in.done()) throw std::runtime_error("the saved field does not fit: a record longer than its contents");
  ConformalField field;
  field.restore(omega0, zoom, std::move(anchors));
  return field;
}

/// SpaceCoordinator/<space>: the conformal field, the entity directory and
/// the embedding of one space. Never waits.
/// The hash of a name, the same for a string and for a piece of a longer text.
class SpaceCoordinatorActor final : public Actor {
 public:
  explicit SpaceCoordinatorActor(std::string name) : name_(std::move(name)), router_(router_of(name_)) {}

  RuntimeValue receive(ActorContext& ctx, const ActorMessage& m) override {
    return guarded([&] { return handle(ctx, m); });
  }

 private:
  Vec checked(const RuntimeValue& value) const {
    Vec v = to_vec(value);
    if (v.size() != space_.manifold.dim) throw std::runtime_error("the vector has " + std::to_string(v.size()) + " coordinates, but the space `" + name_ + "` has dim " + std::to_string(space_.manifold.dim));
    return normalize(v);
  }

  void publish_field(ActorContext& ctx) {
    auto payload = std::make_shared<FieldPayload>();
    payload->field = space_.field;
    (void)ctx.tell(router_, msg("SetField", {}, std::move(payload)));
  }

  ActorId entity_of(std::string_view entity) const { return ActorId{kEntity, name_ + "/" + std::string(entity)}; }


  RuntimeValue handle(ActorContext& ctx, const ActorMessage& m) {
    const std::string& t = m.type;
    if (t == "Create") {
      if (created_) throw std::runtime_error("the space `" + name_ + "` already exists");
      const auto& spec = payload_of<SpaceSpec>(m);
      space_.manifold = spec.manifold;
      space_.field = ConformalField(spec.omega0);
      omega0_ = spec.omega0;
      if (!spec.embedding.empty()) {
        embedding_ = interop::find_embedding(spec.embedding);
        if (!embedding_) throw std::runtime_error("no embedding named `" + spec.embedding + "` is registered");
      }
      created_ = true;
      (void)ctx.tell(router_, msg("Init", {}, m.payload));
      return UnitV{};
    }
    if (!created_) throw std::runtime_error("the space `" + name_ + "` does not exist");
    if (t == "Reserve") {
      const std::string& entity = to_text(m.args.at(0));
      (void)checked(m.args.at(1));
      if (names_.find(entity) != NameTable::kNone) {
        throw std::runtime_error("the space `" + name_ + "` already holds an entity named \"" + entity + "\"");
      }
      const Label label = next_++;
      names_.add(entity, label);
      note(true, label, entity);
      return static_cast<std::int64_t>(label);
    }
    if (t == "ReserveAll") {  // every name or none
      const Names& names = payload_of<Names>(m);
      std::unordered_set<std::string_view> seen;
      seen.reserve(names.size());
      for (std::size_t i = 0; i < names.size(); ++i) {
        if (names_.find(names[i]) != NameTable::kNone || !seen.insert(names[i]).second) {
          throw std::runtime_error("the space `" + name_ + "` already holds an entity named \"" + std::string(names[i]) + "\"");
        }
      }
      auto labels = std::make_shared<Labels>();
      labels->all.reserve(names.size());
      for (std::size_t i = 0; i < names.size(); ++i) {
        const Label label = next_++;
        names_.add(names[i], label);
        if (journaling_) note(true, label, std::string(names[i]));
        labels->all.push_back(label);
      }
      return OpaqueV{std::move(labels)};
    }
    if (t == "RemoveAll") {  // the labels of the names it held, each name let go; a name it does not hold is left out
      const Names& names = payload_of<Names>(m);
      auto labels = std::make_shared<Labels>();
      for (std::size_t i = 0; i < names.size(); ++i) {
        const std::size_t at = names_.find(names[i]);
        if (at == NameTable::kNone) continue;
        if (ctx.system().is_active(entity_of(names[i]))) (void)ctx.tell(entity_of(names[i]), msg("Forget"));
        labels->all.push_back(names_.label_at(at));
        note(false, names_.label_at(at), {});
        names_.remove(at);
      }
      return OpaqueV{std::move(labels)};
    }
    if (t == "UnreserveAll") {  // the names fit_caps found no place for, or a batch the router failed
      const Names& names = payload_of<Names>(m);
      for (std::size_t i = 0; i < names.size(); ++i) {
        const std::size_t at = names_.find(names[i]);
        if (at == NameTable::kNone) continue;  // GCOVR_EXCL_LINE: every name sent was reserved
        note(false, names_.label_at(at), {});
        names_.remove(at);
      }
      return UnitV{};
    }
    if (t == "Renew") {  // the space as declared, empty: no names, labels from 1, the declared field, nothing journaled
      names_.each([&](std::string_view entity, Label) {
        if (ctx.system().is_active(entity_of(entity))) (void)ctx.tell(entity_of(entity), msg("Forget"));
      });
      names_.clear();
      next_ = 1;
      space_.field = ConformalField(omega0_);
      journal_.clear();
      journaling_ = false;
      field_saved_ = ~std::uint64_t{0};
      return UnitV{};
    }
    if (t == "SaveNames") return save_names(to_text(m.args.at(0)), m.args.at(1).as<bool>());
    if (t == "SaveNamesBytes") {  // a whole save, into memory
      spacefile::Writer w;
      w.open_memory(false);
      write_names(w, true);
      return BytesV{w.take()};
    }
    if (t == "LoadNames" || t == "LoadNamesBytes") {
      const auto limit = static_cast<std::uint64_t>(to_int(m.args.at(1)));
      const auto entries = static_cast<std::uint64_t>(to_int(m.args.at(2)));
      const auto digest = static_cast<std::uint64_t>(to_int(m.args.at(3)));
      // The router refused a space that is not empty before it read anything.
      if (!names_.empty()) throw std::runtime_error("`load` needs an empty space: `" + name_ + "` holds " + std::to_string(names_.size()) + " entities");
      spacefile::Reader in;
      std::string why;
      if (t == "LoadNames") {
        const std::string path = to_text(m.args.at(0));
        if (!in.open(path, why)) throw std::runtime_error(why);
        return load_names(ctx, in, path, limit, entries, digest);
      }
      const std::vector<std::uint8_t>& data = std::get<BytesV>(m.args.at(0).v).data;
      (void)in.open_memory(data.data(), data.size(), why);  // the router has read the same bytes
      return load_names(ctx, in, "the data", limit, entries, digest);
    }
    if (t == "Bytes") {
      std::uint64_t bytes = names_.bytes();
      for (const NameOp& op : journal_) bytes += sizeof(NameOp) + (op.name.capacity() > 15 ? op.name.capacity() + 1 : 0);
      return static_cast<std::int64_t>(bytes);
    }
    if (t == "Unreserve" || t == "Remove" || t == "Moved" || t == "Find" || t == "Label") {
      const std::string& entity = to_text(m.args.at(0));
      const std::size_t at = names_.find(entity);
      if (at == NameTable::kNone) {
        if (t == "Label") throw std::runtime_error("the space `" + name_ + "` holds no entity named \"" + entity + "\"");
        return std::int64_t{-1};
      }
      const Label label = names_.label_at(at);
      if (t == "Moved") {
        if (ctx.system().is_active(entity_of(entity))) (void)ctx.tell(entity_of(entity), msg("Moved", {m.args.at(1)}));
      } else if (t == "Remove" || t == "Unreserve") {
        if (t == "Remove" && ctx.system().is_active(entity_of(entity))) (void)ctx.tell(entity_of(entity), msg("Forget"));
        note(false, label, {});
        names_.remove(at);
      }
      return static_cast<std::int64_t>(label);
    }
    if (t == "LabelsOf" || t == "FindAll") {
      // The label of each name; a name it does not hold is an error (LabelsOf) or has kNoLabel (FindAll).
      const Names& names = payload_of<Names>(m);
      auto labels = std::make_shared<Labels>();
      labels->all.reserve(names.size());
      for (std::size_t i = 0; i < names.size(); ++i) {
        const std::size_t at = names_.find(names[i]);
        if (at == NameTable::kNone && t == "LabelsOf") {
          throw std::runtime_error("the space `" + name_ + "` holds no entity named \"" + std::string(names[i]) + "\"");
        }
        labels->all.push_back(at == NameTable::kNone ? kNoLabel : names_.label_at(at));
      }
      return OpaqueV{std::move(labels)};
    }
    if (t == "Names") {
      auto names = std::make_shared<Names>();
      for (const Label label : payload_of<Labels>(m).all) {
        const std::size_t at = names_.place_of(label);
        names->add(at != NameTable::kNone ? names_.name_at(at) : std::string_view("?"));
      }
      return OpaqueV{std::move(names)};
    }
    if (t == "Size") return static_cast<std::int64_t>(names_.size());
    if (t == "Anchor") {
      Anchor anchor;
      anchor.a = checked(m.args.at(0));
      anchor.w = to_double(m.args.at(1));
      anchor.sigma = to_double(m.args.at(2));
      if (!(anchor.sigma > 0.0)) throw std::runtime_error("the width of an anchor must be greater than 0");
      const std::size_t index = space_.field.add_anchor(std::move(anchor));
      publish_field(ctx);
      return static_cast<std::int64_t>(index);
    }
    if (t == "SetAnchor") {
      const std::int64_t index = to_int(m.args.at(0));
      const double sigma = to_double(m.args.at(2));
      if (!(sigma > 0.0)) throw std::runtime_error("the width of an anchor must be greater than 0");
      const bool ok = index >= 0 && space_.field.update_anchor(static_cast<std::size_t>(index), to_double(m.args.at(1)), sigma);
      if (ok) publish_field(ctx);
      return ok;
    }
    if (t == "Zoom") {
      const double factor = to_double(m.args.at(0));
      if (!(factor > 0.0) || !std::isfinite(factor)) throw std::runtime_error("a zoom factor must be greater than 0");
      space_.field.set_zoom(factor);
      publish_field(ctx);
      return UnitV{};
    }
    if (t == "Adapt") {
      const double omega = space_.field.adapt(space_.manifold, checked(m.args.at(0)), to_double(m.args.at(1)),
                                              to_double(m.args.at(2)));
      publish_field(ctx);
      return omega;
    }
    if (t == "Omega") return space_.omega(checked(m.args.at(0)));
    if (t == "Cdist") return space_.conformal(checked(m.args.at(0)), checked(m.args.at(1)));
    if (t == "PathDist") {
      const std::int64_t steps = to_int(m.args.at(2));
      if (steps < 1 || steps > 100000) throw std::runtime_error("the number of integration steps must be 1 to 100000");
      return PathIntegralConformalMetric(&space_, static_cast<std::size_t>(steps))
          .distance(checked(m.args.at(0)), checked(m.args.at(1)));
    }
    if (t != "Embed") throw std::runtime_error("the space coordinator does not handle " + t);
    if (!embedding_) {
      throw std::runtime_error("the space `" + name_ + "` has no embedding (add `embedding: hash` or a plugin's name)");
    }
    Vec v = (*embedding_)(to_text(m.args.at(0)), space_.manifold.dim);
    if (v.size() != space_.manifold.dim) throw std::runtime_error("the embedding returned a vector of the wrong size");
    return normalize(v);
  }

  /// A change to the directory since the last save (kept only once the space was saved or
  /// loaded: before that a save writes the directory whole).
  struct NameOp {
    bool add = false;
    Label label = 0;
    std::string name;
  };
  void note(bool add, Label label, const std::string& entity) {
    if (journaling_) journal_.push_back(NameOp{add, label, add ? entity : std::string()});
  }

  /// Appends the field (when it changed), the directory (whole, or its changes) and the next
  /// label to `file`. Returns the bytes written.
  RuntimeValue save_names(const std::string& file, bool full) {
    spacefile::Writer w;
    if (!w.open(file, false)) throw std::runtime_error(w.why());
    write_names(w, full);
    if (!w.close(false)) throw std::runtime_error(w.why());
    return static_cast<std::int64_t>(w.written());
  }

  /// The records of the field, the directory and the next label, to `w`; what was saved is
  /// then what the directory knows.
  void write_names(spacefile::Writer& w, bool full) {
    spacefile::Out p;
    if (full || space_.field.version() != field_saved_) {
      encode_field(p, space_.field);
      (void)w.record(spacefile::kField, p);
    }
    std::uint32_t count = 0;
    const auto start = [&] {
      p.clear();
      p.u32(0);
      count = 0;
    };
    const auto end = [&] {
      if (count == 0) return;
      p.patch_u32(0, count);
      (void)w.record(spacefile::kNames, p);
    };
    const auto add = [&](bool added, Label label, std::string_view entity) {
      p.u8(added ? 1 : 0);
      p.u64(label);
      if (added) p.str(entity);
      if (++count == 4096 || p.size() > (1u << 20)) {
        end();
        start();
      }
    };
    start();
    if (full) {
      names_.each([&](std::string_view entity, Label label) { add(true, label, entity); });
    } else {
      for (const NameOp& op : journal_) add(op.add, op.label, op.name);
    }
    end();
    p.clear();
    p.u64(next_);
    (void)w.record(spacefile::kCoord, p);
    journal_.clear();
    journaling_ = true;
    field_saved_ = space_.field.version();
  }

  /// Reads the field, the directory and the next label from the records of `path` before
  /// `limit` (the end of its last COMMIT). The directory must be empty.
  // Reads the names of a saved space into an empty directory: all of them or, on any error,
  // none (the directory is left as it was). `entries` and `digest` are what the router
  // loaded (EcHnsw::label_digest): the names must give exactly its labels.
  // `in` reads the file or the bytes the router loaded; `path` names them.
  RuntimeValue load_names(ActorContext& ctx, spacefile::Reader& in, const std::string& path, std::uint64_t limit,
                          std::uint64_t entries, std::uint64_t digest) {
    std::uint8_t type = 0;
    std::vector<std::uint8_t> payload;
    bool have_field = false;
    ConformalField field;
    std::map<Label, std::string> read;  // releases before 3.6 wrote the names in no order
    Label next = next_;
    while (in.offset() < limit) {
      if (in.next(type, payload) != spacefile::Reader::Next::Record) throw std::runtime_error(path + " changed while it was loaded");
      spacefile::In r(payload.data(), payload.size());
      if (type == spacefile::kField) {
        field = decode_field(r, space_.manifold.dim);
        have_field = true;
      } else if (type == spacefile::kCoord) {
        next = r.u64();
      } else if (type == spacefile::kNames) {
        const std::uint32_t count = r.u32();
        for (std::uint32_t i = 0; i < count; ++i) {
          const std::uint8_t op = r.u8();
          const Label label = r.u64();
          if (op == 1) {
            if (!read.emplace(label, r.str()).second) throw std::runtime_error(path + " does not fit: a name or a label used twice");
          } else if (op != 0 || read.erase(label) == 0) {
            throw std::runtime_error(path + " does not fit: a removed name that was not there");
          }
        }
        if (!r.done()) throw std::runtime_error(path + " does not fit: a record longer than its contents");
      }
    }
    std::uint64_t sum = 0;
    NameTable names;
    for (const auto& [label, entity] : read) {
      if (label >= next) throw std::runtime_error(path + " does not fit: a label beyond the next one");
      if (names.find(entity) != NameTable::kNone) throw std::runtime_error(path + " does not fit: a name or a label used twice");
      names.add(entity, label);
      sum += Rng::mix(label, 0);
    }
    if (names.size() != entries || sum != digest) {
      throw std::runtime_error(path + " does not fit: its " + std::to_string(names.size()) + " names are not the labels of its " +
                               std::to_string(entries) + " entries");
    }
    names_ = std::move(names);
    next_ = next;
    if (have_field) {
      space_.field = field;
      publish_field(ctx);
    }
    journal_.clear();
    journaling_ = true;
    field_saved_ = space_.field.version();
    return static_cast<std::int64_t>(names_.size());
  }

  std::string name_;
  ActorId router_;
  bool created_ = false;
  Space space_;
  std::optional<interop::EmbeddingFn> embedding_;
  NameTable names_;
  Label next_ = 1;
  double omega0_ = 1.0;  // the declared field's, which renew puts back
  std::vector<NameOp> journal_;
  bool journaling_ = false;
  std::uint64_t field_saved_ = ~std::uint64_t{0};
};

/// LayerRouter/<space>: owns the EC-HNSW index. Never waits. Its batches (insert_all, fit_caps,
/// nearest_all) share their work out among the program's own threads (`system { threads: N }`):
/// those that have no message to handle meanwhile.
class LayerRouterActor final : public Actor {
 public:
  LayerRouterActor(std::string name, unsigned threads) : name_(std::move(name)), threads_(threads == 0 ? 1 : threads) {}

  RuntimeValue receive(ActorContext& ctx, const ActorMessage& m) override {
    return guarded([&] {
      if (threads_ > 1) loops_ = ctx.system().loops();
      RuntimeValue out = handle(m);
      // Between messages nothing holds the index's storage: with a memory limit, the spans
      // used least lately go out here.
      if (index_) index_->trim();
      return out;
    });
  }

 private:
  static RuntimeValue reply(std::shared_ptr<RoutePayload> payload) { return OpaqueV{std::move(payload)}; }

  RuntimeValue handle(const ActorMessage& m) {
    const std::string& t = m.type;
    if (t == "Init") {
      spec_ = payload_of<SpaceSpec>(m);
      index_ = make_index(spec_.params, ConformalField(spec_.omega0));
      return UnitV{};
    }
    if (!index_) throw std::runtime_error("the space `" + name_ + "` does not exist");
    if (t == "Renew") {  // a new index, as Init made it: no entries, the declared field, the random state of the seed
      index_ = make_index(spec_.params, ConformalField(spec_.omega0));
      before_load_.reset();
      saved_path_.clear();
      saved_size_ = 0;
      saved_token_ = 0;
      return UnitV{};
    }
    EcHnsw& index = *index_;
    if (t == "SetField") {
      index.set_field(payload_of<FieldPayload>(m).field);
      return UnitV{};
    }
    if (t == "Insert") {
      const Label label = label_of(m.args.at(0));
      // With channels an entry's level comes from its name, so that the same names make the same graph.
      if (index.params().channels) return static_cast<std::int64_t>(index.insert_point(label, to_vec(m.args.at(1)), Rng::hash(to_text(m.args.at(2)))));
      return static_cast<std::int64_t>(index.insert(label, to_vec(m.args.at(1))));
    }
    if (t == "Update") return index.update_vec(label_of(m.args.at(0)), to_vec(m.args.at(1)));
    if (t == "Remove") return index.remove(label_of(m.args.at(0)));
    if (t == "Vector") {
      Vec v;
      if (!index.point_of(label_of(m.args.at(0)), v)) throw std::runtime_error("the index of `" + name_ + "` holds no such point");
      return v;
    }
    if (t == "Level") return static_cast<std::int64_t>(index.level_of(label_of(m.args.at(0))));
    if (t == "Layers") return static_cast<std::int64_t>(index.max_level() + 1);
    if (t == "Repair") return static_cast<std::int64_t>(index.repair());
    if (t == "Compact") return static_cast<std::int64_t>(index.compact());

    // --- the space as a basis for meaning engines: tags, caps, the graph, batches, files ---
    if (t == "InsertWith") {
      std::vector<std::string> tags;
      for (const RuntimeValue& tag : std::get<ValueList>(m.args.at(3).v)) tags.push_back(to_text(tag));
      const Label label = label_of(m.args.at(0));
      const Vec v = to_vec(m.args.at(1));
      const double radius = to_double(m.args.at(2));
      if (index.params().channels) {
        const std::uint64_t key = Rng::hash(to_text(m.args.at(4)));
        return static_cast<std::int64_t>(radius > 0.0 ? index.insert_sphere(label, v, radius, key, tags) : index.insert_point(label, v, key, tags));
      }
      return static_cast<std::int64_t>(index.insert(label, v, radius, tags));
    }
    if (t == "InsertAll") {
      const EntryBatch& batch = payload_of<EntryBatch>(m);
      if (index.params().channels) return static_cast<std::int64_t>(index.insert_batch(batch.labels, batch.centres, batch.keys(), threads_));
      return static_cast<std::int64_t>(index.insert_batch(batch.labels, batch.centres, threads_));
    }
    if (t == "InsertCaps") {
      // One message for many caps, inserted one after another in the order given, as `insert_cap` inserts each: with
      // channels each meets those before it as it comes in.
      const EntryBatch& batch = payload_of<EntryBatch>(m);
      const std::vector<std::uint64_t> keys = batch.keys();
      const std::vector<std::string> tags;
      for (std::size_t i = 0; i < batch.labels.size(); ++i) {
        const Label label = batch.labels[i];
        const Vec& v = batch.centres[i];
        const double radius = batch.radii[i];
        if (index.params().channels) {
          (void)(radius > 0.0 ? index.insert_sphere(label, v, radius, keys[i], tags) : index.insert_point(label, v, keys[i], tags));
        } else {
          (void)index.insert(label, v, radius, tags);
        }
      }
      return static_cast<std::int64_t>(batch.labels.size());
    }
    if (t == "FitCaps") {
      // One message for many spheres, each fitted (fit_sphere) in the order given, after those before it. A sphere it lies
      // in may be one of the batch: one fitted before it, or none when that one found no place (it is then left out of
      // the list, and with nothing left the sphere finds no place either). Checked before any is put in.
      if (!index.params().channels) throw std::runtime_error("`fit_caps` needs a space with channels (channels: grade)");
      const EntryBatch& batch = payload_of<EntryBatch>(m);
      const std::size_t n = batch.labels.size();
      const std::vector<std::uint64_t> all_keys = batch.keys();
      {
        std::unordered_set<Label> before;
        std::size_t k = 0;
        for (std::size_t i = 0; i < n; ++i) {
          for (; k < batch.of.ends[i]; ++k) {
            if (before.count(batch.of.all[k]) == 0 && index.grade_of(batch.of.all[k]) != Grade::Sphere) {
              throw std::runtime_error("`fit_caps` fits a sphere within spheres, of the space or of the batch before it");
            }
          }
          before.insert(batch.labels[i]);
        }
      }
      std::vector<std::vector<Label>> lies(n);
      const auto within_of = [&](std::size_t i) {
        std::vector<Label> within = batch.of[i];
        std::erase_if(within, [&](Label label) { return index.grade_of(label) != Grade::Sphere; });
        return within;
      };
      for (std::size_t i = 0; i < n;) {
        if (batch.radii[i] > 0.0) {
          const std::vector<Label> within = within_of(i);
          if (!within.empty()) {
            lies[i] = index.fit_sphere(batch.labels[i], batch.centres[i], batch.radii[i], within, all_keys[i],
                                       batch.tags.empty() ? std::vector<std::string>{} : batch.tags[i]);
          }
          ++i;
          continue;
        }
        // The points up to the next sphere, together: none holds another, so they look for their places on the threads.
        std::vector<std::size_t> which;
        std::vector<Label> ids;
        std::vector<Vec> centres;
        std::vector<std::vector<Label>> in;
        std::vector<std::uint64_t> keys;
        std::vector<std::vector<std::string>> its;
        for (; i < n && batch.radii[i] <= 0.0; ++i) {
          std::vector<Label> within = within_of(i);
          if (within.empty()) continue;
          which.push_back(i);
          ids.push_back(batch.labels[i]);
          centres.push_back(batch.centres[i]);
          in.push_back(std::move(within));
          keys.push_back(all_keys[i]);
          if (!batch.tags.empty()) its.push_back(batch.tags[i]);
        }
        std::vector<std::vector<Label>> got = index.fit_points(ids, centres, in, keys, its, threads_);
        for (std::size_t k = 0; k < which.size(); ++k) lies[which[k]] = std::move(got[k]);
      }
      auto out = std::make_shared<LabelLists>();
      for (const std::vector<Label>& one : lies) {
        out->all.insert(out->all.end(), one.begin(), one.end());
        out->end();
      }
      return OpaqueV{std::move(out)};
    }
    if (t == "RemoveAll") {
      std::int64_t removed = 0;
      for (const Label label : payload_of<Labels>(m).all) removed += index.remove(label) ? 1 : 0;
      return removed;
    }
    // --- router channels by grade ---
    if (t == "InsertPair") {
      return static_cast<std::int64_t>(index.insert_pair(label_of(m.args.at(0)), label_of(m.args.at(2)), label_of(m.args.at(3)),
                                                         Rng::hash(to_text(m.args.at(1))), texts_of(m.args.at(4))));
    }
    if (t == "InsertCircle") {
      return static_cast<std::int64_t>(index.insert_circle(label_of(m.args.at(0)), label_of(m.args.at(2)), label_of(m.args.at(3)),
                                                           label_of(m.args.at(4)), Rng::hash(to_text(m.args.at(1))), texts_of(m.args.at(5))));
    }
    if (t == "InsertShapes") {
      // Pairs (two points each) or circles (three), checked before any is put in.
      const EntryBatch& batch = payload_of<EntryBatch>(m);
      const std::size_t n = batch.labels.size();
      for (std::size_t i = 0; i < n; ++i) {
        const std::string why = index.shape_error(batch.of[i]);
        if (!why.empty()) throw std::runtime_error("`" + std::string((*batch.names)[i]) + "`: " + why);
      }
      const std::vector<std::uint64_t> keys = batch.keys();
      for (std::size_t i = 0; i < n; ++i) {
        const std::vector<Label> points = batch.of[i];
        const std::vector<std::string> its = batch.tags.empty() ? std::vector<std::string>{} : batch.tags[i];
        if (points.size() == 2) {
          (void)index.insert_pair(batch.labels[i], points[0], points[1], keys[i], its);
        } else {
          (void)index.insert_circle(batch.labels[i], points[0], points[1], points[2], keys[i], its);
        }
      }
      return static_cast<std::int64_t>(n);
    }
    if (t == "InsertEdges" || t == "RemoveEdges") {
      // Edges between entries, in the order given; removing: every edge of each (from, to, tag).
      const EdgeBatch& edges = payload_of<EdgeBatch>(m);
      if (t == "InsertEdges") return static_cast<std::int64_t>(index.insert_edges(edges.froms, edges.tos, edges.tags, threads_));
      std::int64_t n = 0;
      for (std::size_t i = 0; i < edges.froms.size(); ++i) {
        n += static_cast<std::int64_t>(index.remove_edge(edges.froms[i], edges.tos[i], edges.tags[i]));
      }
      return n;
    }
    if (t == "EdgesOf") {
      // [from, tag, to] of each edge out of the entry, then of each into it: labels and tag names.
      const Label label = label_of(m.args.at(0));
      ValueList out;
      for (const auto& [other, tag] : index.edges_out(label)) {
        out.emplace_back(ValueList{static_cast<std::int64_t>(label), std::string(index.tag_name(tag)), static_cast<std::int64_t>(other)});
      }
      for (const auto& [other, tag] : index.edges_in(label)) {
        out.emplace_back(ValueList{static_cast<std::int64_t>(other), std::string(index.tag_name(tag)), static_cast<std::int64_t>(label)});
      }
      return out;
    }
    if (t == "EdgesWithin") {
      // Each [from, tag, to]: an end not given is -1, tags not given are Unit.
      const std::int64_t a = to_int(m.args.at(0));
      const std::int64_t b = to_int(m.args.at(2));
      const Label from = a < 0 ? 0 : label_of(m.args.at(0));
      const Label to = b < 0 ? 0 : label_of(m.args.at(2));
      const bool tagged = m.args.at(1).is<ValueList>();
      const std::vector<std::string> tags = tagged ? texts_of(m.args.at(1)) : std::vector<std::string>{};
      ValueList out;
      for (const EcHnsw::Edge& e : index.edges_within(a < 0 ? nullptr : &from, tagged ? &tags : nullptr, b < 0 ? nullptr : &to)) {
        out.emplace_back(ValueList{static_cast<std::int64_t>(e.from), std::string(index.tag_name(e.tag)), static_cast<std::int64_t>(e.to)});
      }
      return out;
    }
    if (t == "EdgesOut" || t == "EdgesIn") {
      // The other ends of the edges out of (into) the entry with the tag, in the order made.
      const std::string& tag = to_text(m.args.at(1));
      ValueList out;
      for (const auto& [other, id] : t == "EdgesOut" ? index.edges_out(label_of(m.args.at(0))) : index.edges_in(label_of(m.args.at(0)))) {
        if (index.tag_name(id) == tag) out.emplace_back(static_cast<std::int64_t>(other));
      }
      return out;
    }
    if (t == "EdgeCount") return static_cast<std::int64_t>(index.edge_count());
    if (t == "Spans") {
      // [spans, in memory, written out, read back], after the trim the message before ended with.
      const EcHnsw::SpanStats s = index.span_stats();
      return ValueList{static_cast<std::int64_t>(s.spans), static_cast<std::int64_t>(s.in_memory), static_cast<std::int64_t>(s.written),
                       static_cast<std::int64_t>(s.read)};
    }
    if (t == "Ends") {
      ValueList out;
      for (const Label label : index.ends(label_of(m.args.at(0)))) out.emplace_back(static_cast<std::int64_t>(label));
      return out;
    }
    if (t == "Grade") return static_cast<std::int64_t>(index.grade_of(label_of(m.args.at(0))));
    if (t == "Meets" || t == "LevelDown") {
      Meet how = Meet::Inside;
      if (t == "Meets" && !meet_from_name(to_text(m.args.at(1)), how)) {
        throw std::runtime_error("entries meet as \"inside\", \"holds\", \"on\", \"through\", \"end\", \"joins\" or \"overlaps\", not \"" +
                                 to_text(m.args.at(1)) + "\"");
      }
      const std::vector<Label> labels = t == "Meets" ? index.meets(label_of(m.args.at(0)), how) : index.level_down(label_of(m.args.at(0)));
      ValueList out;
      for (const Label label : labels) out.emplace_back(static_cast<std::int64_t>(label));
      return out;
    }
    if (t == "LevelUp") return static_cast<std::int64_t>(index.level_up(label_of(m.args.at(0))));
    if (t == "SetRadius") return index.set_radius(label_of(m.args.at(0)), to_double(m.args.at(1)));
    if (t == "CapRadius") return index.radius_of(label_of(m.args.at(0)));
    if (t == "Tag") return index.add_tag(label_of(m.args.at(0)), to_text(m.args.at(1)));
    if (t == "Untag") return index.remove_tag(label_of(m.args.at(0)), to_text(m.args.at(1)));
    if (t == "Tags") {
      ValueList out;
      for (std::string& tag : index.tags_of(label_of(m.args.at(0)))) out.emplace_back(std::move(tag));
      return out;
    }
    if (t == "Relate") {
      const CapRelation r = index.relate(label_of(m.args.at(0)), label_of(m.args.at(1)));
      return ValueList{RuntimeValue(r.d), RuntimeValue(r.gap), RuntimeValue(r.depth), RuntimeValue(r.lens), RuntimeValue(std::string(r.relation))};
    }
    if (t == "Neighbors" || t == "GraphPath") {
      const std::vector<Label> labels =
          t == "Neighbors" ? index.neighbors(label_of(m.args.at(0)), static_cast<int>(std::clamp<std::int64_t>(to_int(m.args.at(1)), -1, 1 << 20)))
                           : index.graph_path(label_of(m.args.at(0)), label_of(m.args.at(1)), count_of(m.args.at(2)));
      ValueList out;
      for (const Label label : labels) out.emplace_back(static_cast<std::int64_t>(label));
      return out;
    }
    if (t == "Bytes") return static_cast<std::int64_t>(index.memory_bytes());
    if (t == "SaveIndex") return save_index(index, to_text(m.args.at(0)));
    if (t == "Saved") {
      saved_path_ = to_text(m.args.at(0));
      saved_size_ = static_cast<std::uint64_t>(to_int(m.args.at(1)));
      saved_token_ = static_cast<std::uint64_t>(to_int(m.args.at(2)));
      return UnitV{};
    }
    if (t == "SaveIndexBytes") return save_index_bytes(index);
    if (t == "LoadIndex") return load_index(to_text(m.args.at(0)));
    if (t == "LoadIndexBytes") return load_index_bytes(std::get<BytesV>(m.args.at(0).v).data);
    if (t == "Unload") {  // the names did not load: back to the index there was before
      if (before_load_) index_ = std::move(before_load_);
      saved_path_.clear();
      saved_size_ = 0;
      saved_token_ = 0;
      return RuntimeValue(true);
    }
    if (t == "NearestAll") {
      std::vector<Vec> queries;
      for (const RuntimeValue& q : std::get<ValueList>(m.args.at(0).v)) queries.push_back(to_vec(q));
      auto batch = std::make_shared<BatchPayload>();
      batch->hits = index.search_batch(queries, count_of(m.args.at(1)), 0, threads_);
      return OpaqueV{std::move(batch)};
    }
    if (t == "CapsContaining" || t == "CapsOver" || t == "CapsUnder" || t == "CapsOverlapping" || t == "CapsDisjoint" || t == "Expand" ||
        t == "NearestWhere" || t == "ExactWhere" || t == "Over" || t == "Under" || t == "NearestGrade" || t == "NearestAcross") {
      auto found = std::make_shared<RoutePayload>();
      if (t == "Over") found->hits = index.over(label_of(m.args.at(0)));
      if (t == "Under") found->hits = index.under(label_of(m.args.at(0)));
      if (t == "NearestGrade") found->hits = index.search_grade(to_vec(m.args.at(1)), grade_named(m.args.at(0)), count_of(m.args.at(2)));
      if (t == "NearestAcross") {
        found->hits = index.search_across(to_vec(m.args.at(0)), grade_named(m.args.at(1)), grade_named(m.args.at(2)), count_of(m.args.at(3)));
      }
      if (t == "CapsContaining") found->hits = index.caps_containing(to_vec(m.args.at(0)));
      if (t == "CapsOver") found->hits = index.caps_over(label_of(m.args.at(0)));
      if (t == "CapsUnder") found->hits = index.caps_under(label_of(m.args.at(0)));
      if (t == "CapsOverlapping") found->hits = index.caps_overlapping(label_of(m.args.at(0)));
      if (t == "CapsDisjoint") found->hits = index.caps_disjoint(label_of(m.args.at(0)), count_of(m.args.at(1)));
      if (t == "Expand") found->hits = index.expand(label_of(m.args.at(0)), count_of(m.args.at(1)), count_of(m.args.at(2)));
      if (t == "NearestWhere") {
        found->hits = index.search_tagged(to_vec(m.args.at(0)), count_of(m.args.at(1)), to_text(m.args.at(2)), 0, &found->stats);
      }
      if (t == "ExactWhere") found->hits = index.brute_force_tagged(to_vec(m.args.at(0)), count_of(m.args.at(1)), to_text(m.args.at(2)));
      return reply(std::move(found));
    }

    auto out = std::make_shared<RoutePayload>();
    if (index.size() == 0) return reply(std::move(out));  // nothing to route through
    const Vec q = to_vec(m.args.at(0));
    if (t == "Descend") {
      const std::int64_t wanted = to_int(m.args.at(1));
      const int layer = static_cast<int>(std::clamp<std::int64_t>(wanted, 0, index.max_level()));
      out->route = index.descend(q, layer, &out->stats);
    } else if (t == "Refine") {
      const std::int64_t ef = to_int(m.args.at(1));
      const std::int64_t k = to_int(m.args.at(2));
      const std::size_t width = ef > 0 ? static_cast<std::size_t>(ef)
                                       : std::max<std::size_t>(index.params().ef_search, static_cast<std::size_t>(std::max<std::int64_t>(k, 1)));
      out->route = index.refine(q, payload_of<RoutePayload>(m).route, width, &out->stats);
    } else if (t == "Radius") {
      out->hits = index.search_radius(q, to_double(m.args.at(1)), 0, &out->stats);
    } else if (t == "Arc") {
      const std::int64_t steps = to_int(m.args.at(2));
      const std::int64_t k = to_int(m.args.at(3));
      if (steps < 1 || steps > 10000 || k < 1) throw std::runtime_error("an arc search needs 1 to 10000 steps and at least 1 hit per step");
      out->hits = index.search_arc(q, to_vec(m.args.at(1)), static_cast<std::size_t>(steps), static_cast<std::size_t>(k), &out->stats);
    } else {
      if (t != "Exact") throw std::runtime_error("the layer router does not handle " + t);
      const std::int64_t k = to_int(m.args.at(1));
      out->hits = index.brute_force(q, static_cast<std::size_t>(std::max<std::int64_t>(k, 0)));
    }
    return reply(std::move(out));
  }

  static Label label_of(const RuntimeValue& value) { return static_cast<Label>(to_int(value)); }
  /// A list of strings, as the index takes tags.
  static std::vector<std::string> texts_of(const RuntimeValue& value) {
    std::vector<std::string> out;
    for (const RuntimeValue& text : std::get<ValueList>(value.v)) out.push_back(to_text(text));
    return out;
  }
  static std::size_t count_of(const RuntimeValue& value) { return static_cast<std::size_t>(std::max<std::int64_t>(to_int(value), 0)); }
  /// A grade as the language gives it: 1 a point, 2 a pair, 3 a circle or a line, 4 a sphere or a plane.
  static Grade grade_named(const RuntimeValue& value) {
    const std::int64_t g = to_int(value);
    if (g < 1 || g > 4) {
      throw std::runtime_error("a grade is 1 (a point), 2 (a pair), 3 (a circle or a line) or 4 (a sphere or a plane), not " + std::to_string(g));
    }
    return static_cast<Grade>(g);
  }

  std::unique_ptr<EcHnsw> make_index(const HnswParams& params, const ConformalField& field) const {
    Space space;
    space.manifold = spec_.manifold;
    space.field = field;
    auto index = std::make_unique<EcHnsw>(space, params);
    index->set_loops(loops_);
    if (spec_.metric == "path") {
      index->set_route_metric(std::make_shared<PathIntegralConformalMetric>(&index->space(), spec_.path_steps));
    } else if (spec_.metric != "midpoint") {
      std::shared_ptr<const IDistanceMetric> metric = interop::find_metric(spec_.metric);
      if (!metric) throw std::runtime_error("no metric named `" + spec_.metric + "` is registered");
      index->set_route_metric(std::move(metric));
    }
    return index;
  }

  // SETTINGS: what a space must agree on to be loaded, then the index's parameters.
  void encode_settings(spacefile::Out& p, const HnswParams& params) const {
    p.u32(static_cast<std::uint32_t>(spec_.manifold.dim));
    p.u8(spec_.manifold.model == Model::Elliptic ? 0 : 1);
    p.f64(spec_.manifold.kappa);
    p.str(spec_.metric);
    p.u32(static_cast<std::uint32_t>(spec_.path_steps));
    p.str(spec_.embedding);
    p.u32(static_cast<std::uint32_t>(params.M));
    p.u32(static_cast<std::uint32_t>(params.M_max0));
    p.u32(static_cast<std::uint32_t>(params.ef_construction));
    p.u32(static_cast<std::uint32_t>(params.ef_search));
    p.f64(params.alpha);
    p.f64(params.gamma);
    p.f64(params.min_angle_deg);
    p.u8(params.prune_mode == PruneAngleMode::EdgeAngle ? 1 : 0);
    p.u8(params.backfill ? 1 : 0);
    p.i32(params.max_level);
    p.u64(params.seed);
    if (params.channels) p.u8(1);  // a space without channels writes what it always did
  }

  /// The index's parameters from SETTINGS (the beam width of searches stays the declared
  /// one). Throws when the file holds a space of another shape than the declaration.
  HnswParams decode_settings(spacefile::In& in, const std::string& path) const {
    const std::uint32_t dim = in.u32();
    const Model model = in.u8() == 0 ? Model::Elliptic : Model::Spherical;
    const double kappa = in.f64();
    const std::string metric = in.str();
    const std::uint32_t path_steps = in.u32();
    (void)in.str();  // the embedding: the coordinator's, not part of the index
    if (dim != spec_.manifold.dim || model != spec_.manifold.model || kappa != spec_.manifold.kappa || metric != spec_.metric ||
        (metric == "path" && path_steps != spec_.path_steps)) {
      throw std::runtime_error(path + " holds a space of dim " + std::to_string(dim) + ", model " + model_name(model) + ", kappa " +
                               format_double(kappa) + ", metric " + metric + "; `" + name_ + "` is declared with dim " +
                               std::to_string(spec_.manifold.dim) + ", model " + model_name(spec_.manifold.model) + ", kappa " +
                               format_double(spec_.manifold.kappa) + ", metric " + spec_.metric);
    }
    HnswParams params;
    params.M = in.u32();
    params.M_max0 = in.u32();
    params.ef_construction = in.u32();
    params.ef_search = spec_.params.ef_search;
    params.memory = spec_.params.memory;  // the declaration's, as the beam width
    (void)in.u32();
    params.alpha = in.f64();
    params.gamma = in.f64();
    params.min_angle_deg = in.f64();
    params.prune_mode = in.u8() == 1 ? PruneAngleMode::EdgeAngle : PruneAngleMode::PointSeparation;
    params.backfill = in.u8() == 1;
    params.max_level = in.i32();
    params.seed = in.u64();
    if (!in.done()) {
      if (in.u8() != 1) throw std::runtime_error(path + " does not fit: a setting out of range");
      params.channels = true;
    }
    if (params.channels != spec_.params.channels) {
      throw std::runtime_error(path + (params.channels ? " holds a space with channels by grade; `" + name_ + "` is declared without them"
                                                       : " holds a space without channels; `" + name_ + "` is declared with channels: grade"));
    }
    if (!in.done()) throw std::runtime_error(path + " does not fit: the settings are longer than their contents");
    return params;
  }

  /// The first part of a save: the index's records. Appended to the file the last save left,
  /// when it is unchanged and the appends have not made it more than twice what a whole save
  /// writes (plus 1 MiB); otherwise everything, into <path>.part. Returns [the file written,
  /// whether whole, the token of the COMMIT to come, the bytes written].
  RuntimeValue save_index(EcHnsw& index, const std::string& path) {
    const bool append = !index.needs_full_save() && path == saved_path_ &&
                        saved_size_ <= 2 * index.memory_bytes() + (1u << 20) &&
                        spacefile::ends_with_commit(path, saved_size_, saved_token_);
    const std::string file = append ? path : path + ".part";
    spacefile::Writer w;
    if (!w.open(file, !append)) throw std::runtime_error(w.why());
    if (!append) {
      spacefile::Out p;
      encode_settings(p, index.params());
      (void)w.record(spacefile::kSettings, p);
    }
    if (!w.ok() || !index.save_records(w, !append) || !w.close(false)) throw std::runtime_error(w.why());
    const std::uint64_t token = Rng::mix(Rng::mix(Rng::hash(name_), ++saves_),
                                         static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
    return ValueList{RuntimeValue(file), RuntimeValue(!append), RuntimeValue(static_cast<std::int64_t>(token & 0x7FFFFFFFFFFFFFFFull)),
                     RuntimeValue(static_cast<std::int64_t>(w.written()))};
  }

  /// The index's records, whole, into memory (after the header and its settings): the first
  /// part of save_bytes. The file the last save left no longer holds what the index counts as
  /// saved, so the next save to a file writes the space whole.
  RuntimeValue save_index_bytes(EcHnsw& index) {
    spacefile::Writer w;
    w.open_memory(true);
    spacefile::Out p;
    encode_settings(p, index.params());
    (void)w.record(spacefile::kSettings, p);
    const bool ok = index.save_records(w, true);
    saved_path_.clear();
    saved_size_ = 0;
    saved_token_ = 0;
    if (!ok) throw std::runtime_error(w.why());  // GCOVR_EXCL_LINE: only a record longer than 64 MiB fails in memory
    return BytesV{w.take()};
  }

  /// Loads the index from every record of `path` up to its last COMMIT, into an empty space.
  /// The file is read twice, a record at a time: once to check every checksum and find the
  /// last COMMIT, once to build the index. Returns [the end of the last COMMIT, the entries,
  /// the digest of the labels].
  RuntimeValue load_index(const std::string& path) {
    need_empty();
    spacefile::Scan scan;
    std::string why;
    if (!spacefile::scan(path, scan, why)) throw std::runtime_error(why);
    spacefile::Reader in;
    if (!in.open(path, why)) throw std::runtime_error(why);
    read_index(in, scan, path);
    saved_path_ = path;
    saved_size_ = scan.limit;
    saved_token_ = scan.token;
    return loaded_reply(scan);
  }

  /// The same from bytes in memory (load_bytes): checked whole, then read.
  RuntimeValue load_index_bytes(const std::vector<std::uint8_t>& data) {
    need_empty();
    spacefile::Scan scan;
    std::string why;
    if (!spacefile::scan(data.data(), data.size(), scan, why)) throw std::runtime_error(why);
    spacefile::Reader in;
    (void)in.open_memory(data.data(), data.size(), why);  // scan has checked the header
    read_index(in, scan, "the data");
    saved_path_.clear();
    saved_size_ = 0;
    saved_token_ = 0;
    return loaded_reply(scan);
  }

  void need_empty() const {
    if (index_->size() + index_->tombstones() != 0) {
      throw std::runtime_error("`load` needs an empty space: `" + name_ + "` holds " + std::to_string(index_->size()) + " entries");
    }
  }

  RuntimeValue loaded_reply(const spacefile::Scan& scan) const {
    return ValueList{RuntimeValue(static_cast<std::int64_t>(scan.limit)), RuntimeValue(static_cast<std::int64_t>(index_->size())),
                     RuntimeValue(static_cast<std::int64_t>(index_->label_digest()))};
  }

  /// Builds the index from the records `in` reads up to the scan's limit and puts it in place
  /// of the empty one, which is kept until the names have loaded. `path` names what is read.
  void read_index(spacefile::Reader& in, const spacefile::Scan& scan, const std::string& path) {
    std::unique_ptr<EcHnsw> loaded;
    ConformalField field(spec_.omega0);
    std::uint8_t type = 0;
    std::vector<std::uint8_t> payload;
    while (in.offset() < scan.limit) {
      if (in.next(type, payload) != spacefile::Reader::Next::Record) throw std::runtime_error(path + " changed while it was loaded");
      spacefile::In r(payload.data(), payload.size());
      if (type == spacefile::kSettings) {
        if (loaded) throw std::runtime_error(path + " does not fit: settings twice");
        loaded = make_index(decode_settings(r, path), field);
      } else if (type == spacefile::kField) {
        field = decode_field(r, spec_.manifold.dim);
      } else if (type == spacefile::kNode || type == spacefile::kLinks || type == spacefile::kMeta || type == spacefile::kTags ||
                 type == spacefile::kState || type == spacefile::kGrade || type == spacefile::kChannels || type == spacefile::kEdges) {
        if (!loaded) throw std::runtime_error(path + " does not fit: the index comes before its settings");
        loaded->load_record(type, r);
      }
    }
    if (!loaded) throw std::runtime_error(path + " does not fit: no settings");
    loaded->set_field(field);
    loaded->finish_load();
    before_load_ = std::move(index_);
    index_ = std::move(loaded);
  }

  std::string name_;
  std::unique_ptr<EcHnsw> index_;
  std::unique_ptr<EcHnsw> before_load_;  // the empty index a load replaced, until the names have loaded
  SpaceSpec spec_;
  // The file the last save or load left: a save appends to it while it is unchanged.
  std::string saved_path_;
  std::uint64_t saved_size_ = 0;
  std::uint64_t saved_token_ = 0;
  std::uint64_t saves_ = 0;
  unsigned threads_ = 1;
  KernelPool* loops_ = nullptr;  // the program's threads, for the index's batches (one thread: none)
};

/// Query/<client>: runs one RoutePlan against the router of its space, step by
/// step, and gives the hits their names. One per client, so a client's
/// queries are answered in the order it asked.
class QueryActor final : public Actor {
 public:
  QueryActor(ActorId id, bool trace) : id_(std::move(id)), trace_(trace) {}

  RuntimeValue receive(ActorContext& ctx, const ActorMessage& m) override {
    return guarded([&] { return run(ctx.system(), payload_of<QueryRequest>(m)); });
  }

 private:
  void note(ActorSystem& sys, std::string text) const {
    if (trace_) trace_event(sys, "route", id_.str(), std::move(text));
  }

  void note_layers(ActorSystem& sys, const char* step, const SearchStats& stats) const {
    if (!trace_) return;
    for (const LayerTrace& layer : stats.layers) {
      note(sys, std::string("  ") + step + " layer " + std::to_string(layer.layer) + ": entry #" + std::to_string(layer.entry) +
                    ", exit #" + std::to_string(layer.exit) + ", hops " + std::to_string(layer.hops) + ", distance evaluations " +
                    std::to_string(layer.dist_evals) + ", best " + format_double(layer.best));
    }
  }

  RuntimeValue run(ActorSystem& sys, const QueryRequest& req) {
    const ir::RoutePlan& plan = req.plan;
    const bool continues = plan.space.empty();  // refine / take start from a route
    const std::string& space = continues ? req.route.space : plan.space;
    const Vec& q = continues ? req.route.query : req.q;
    const ActorId router = router_of(space);

    RouteState state;
    bool refined = false;
    if (continues) {
      state.layer = req.route.layer;
      refined = req.route.refined;
      for (const HitV& h : req.route.candidates) state.candidates.push_back(Hit{h.label, h.dist});
    }
    std::vector<Hit> hits;
    bool have_hits = false;

    if (trace_) {
      std::string head = plan.source + " in " + space + ":";
      for (std::size_t i = 0; i < plan.steps.size(); ++i) head += std::string(i == 0 ? " " : " -> ") + ir::to_string(plan.steps[i]);
      head += plan.approximate ? "   [approximate: the index may miss true neighbours; the distance is not a metric]" : "   [exact scan]";
      note(sys, std::move(head));
    }

    for (const ir::RoutePlan::Step step : plan.steps) {
      switch (step) {
        case ir::RoutePlan::Step::Descend: {
          const std::int64_t layer = plan.source == "nearest" ? 1 : req.layer;
          const RuntimeValue answer = request(sys, router, "Descend", {RuntimeValue(q), RuntimeValue(layer)});
          const auto& payload = opaque_as<RoutePayload>(answer);
          state = payload.route;
          note_layers(sys, "descend", payload.stats);
          break;
        }
        case ir::RoutePlan::Step::Beam: {
          auto from = std::make_shared<RoutePayload>();
          from->route = state;
          const RuntimeValue answer =
              request(sys, router, "Refine", {RuntimeValue(q), RuntimeValue(req.ef), RuntimeValue(req.k)}, std::move(from));
          const auto& payload = opaque_as<RoutePayload>(answer);
          state = payload.route;
          refined = true;
          note_layers(sys, "beam", payload.stats);
          break;
        }
        case ir::RoutePlan::Step::Take: {
          hits = state.candidates;
          if (req.k >= 0 && hits.size() > static_cast<std::size_t>(req.k)) hits.resize(static_cast<std::size_t>(req.k));
          have_hits = true;
          break;
        }
        case ir::RoutePlan::Step::Radius: {
          const RuntimeValue answer = request(sys, router, "Radius", {RuntimeValue(q), RuntimeValue(req.radius)});
          const auto& payload = opaque_as<RoutePayload>(answer);
          hits = payload.hits;
          have_hits = true;
          note_layers(sys, "radius", payload.stats);
          break;
        }
        case ir::RoutePlan::Step::Arc: {
          const RuntimeValue answer = request(sys, router, "Arc", {RuntimeValue(q), RuntimeValue(req.q2), RuntimeValue(req.steps), RuntimeValue(req.k)});
          const auto& payload = opaque_as<RoutePayload>(answer);
          hits = payload.hits;
          have_hits = true;
          note(sys, "  arc: " + std::to_string(req.steps + 1) + " samples, hops " + std::to_string(payload.stats.hops) +
                        ", distance evaluations " + std::to_string(payload.stats.dist_evals));
          break;
        }
        case ir::RoutePlan::Step::Scan: {
          const RuntimeValue answer = request(sys, router, "Exact", {RuntimeValue(q), RuntimeValue(req.k)});
          state.candidates = opaque_as<RoutePayload>(answer).hits;
          state.layer = 0;
          refined = true;
          break;
        }
      }
    }

    // Names come from the coordinator's directory.
    const std::vector<Hit>& found = have_hits ? hits : state.candidates;
    const std::shared_ptr<const Names> names = names_for(sys, space, found);
    std::vector<HitV> named;
    for (std::size_t i = 0; i < found.size(); ++i) {
      HitV h;
      h.space = space;
      h.entity = ActorId{kEntity, space + "/" + std::string((*names)[i])};
      h.label = found[i].label;
      h.dist = found[i].dist;
      named.push_back(std::move(h));
    }
    if (trace_) {
      std::string result = "  result:";
      for (const HitV& h : named) result += " " + hit_name(h) + " " + format_double(h.dist) + ";";
      if (named.empty()) result += " nothing";
      note(sys, std::move(result));
    }
    if (have_hits) {
      ValueList out;
      for (HitV& h : named) out.emplace_back(std::move(h));
      return out;
    }
    RouteV route;
    route.space = space;
    route.query = q;
    route.layer = state.layer;
    route.refined = refined;
    route.candidates = std::move(named);
    return route;
  }

  ActorId id_;
  bool trace_;
};

/// Entity/<space>/<name>: one indexed point. Nothing exists for it until its
/// first message; it then reads its label and vector from the space's actors.
/// Its touch counter and attributes live in its snapshot across passivation.
class EntityActor final : public Actor {
 public:
  explicit EntityActor(const ActorId& id) {
    const std::size_t slash = id.key.find('/');
    space_ = id.key.substr(0, slash);
    name_ = slash == std::string::npos ? std::string() : id.key.substr(slash + 1);
  }

  RuntimeValue receive(ActorContext& ctx, const ActorMessage& m) override {
    return guarded([&] { return handle(ctx, m); });
  }

  std::string snapshot() const override {
    ValueList state;
    state.emplace_back(loaded_);
    state.emplace_back(gone_);
    state.emplace_back(static_cast<std::int64_t>(label_));
    state.emplace_back(vec_);
    state.emplace_back(touches_);
    for (const auto& [key, value] : attrs_) {
      state.emplace_back(key);
      state.push_back(value);
    }
    return serialize(state);
  }

  void restore(std::string_view bytes) override {
    const ValueList state = deserialize_list(bytes);
    if (state.size() < 5) return;
    loaded_ = state[0].as<bool>();
    gone_ = state[1].as<bool>();
    label_ = static_cast<Label>(to_int(state[2]));
    vec_ = to_vec(state[3]);
    touches_ = to_int(state[4]);
    for (std::size_t i = 5; i + 1 < state.size(); i += 2) attrs_[to_text(state[i])] = state[i + 1];
  }

 private:
  RuntimeValue handle(ActorContext& ctx, const ActorMessage& m) {
    const std::string& t = m.type;
    if (t == "Moved") {
      if (loaded_) vec_ = normalize(to_vec(m.args.at(0)));
      return UnitV{};
    }
    if (t == "Forget") {
      gone_ = true;
      return UnitV{};
    }
    if (!loaded_) {
      ActorSystem& sys = ctx.system();
      const RuntimeValue label = request(sys, coordinator_of(space_), "Label", {RuntimeValue(name_)});
      vec_ = to_vec(request(sys, router_of(space_), "Vector", {label}));
      label_ = static_cast<Label>(to_int(label));
      loaded_ = true;
    }
    if (gone_) throw std::runtime_error("the entity \"" + name_ + "\" was removed from the space `" + space_ + "`");
    if (t == "Vector") return vec_;
    if (t == "Name") return name_;
    if (t == "Space") return space_;
    if (t == "Touch") return ++touches_;
    if (t == "Set") {
      attrs_[to_text(m.args.at(0))] = m.args.at(1);
      return UnitV{};
    }
    if (t != "Get") throw std::runtime_error("an entity does not handle " + t);
    const auto it = attrs_.find(to_text(m.args.at(0)));
    if (it == attrs_.end()) throw std::runtime_error("the entity \"" + name_ + "\" has no attribute \"" + to_text(m.args.at(0)) + "\"");
    return it->second;
  }

  std::string space_;
  std::string name_;
  bool loaded_ = false;
  bool gone_ = false;
  Label label_ = 0;
  Vec vec_;
  std::int64_t touches_ = 0;
  std::map<std::string, RuntimeValue> attrs_;
};

/// QuantumExecutor/main: owns the quantum machine. Never waits.
class QuantumExecutorActor final : public Actor {
 public:
  QuantumExecutorActor(ActorId id, bool trace, bool record) : id_(std::move(id)), trace_(trace), record_(record) {
    config_.enforce_measured = true;
  }

  RuntimeValue receive(ActorContext& ctx, const ActorMessage& m) override {
    RuntimeValue out = guarded([&] { return handle(m); });
    if (trace_) {
      for (std::string& line : lines_) trace_event(ctx.system(), "quantum", id_.str(), std::move(line));
    }
    lines_.clear();
    return out;
  }

 private:
  quantum::QuantumMachine& machine() {
    if (machine_) return *machine_;
    if (backend_ == "statevector" || backend_ == "density") {
      config_.backend = backend_ == "density" ? quantum::BackendKind::DensityMatrix : quantum::BackendKind::Statevector;
      machine_ = std::make_unique<quantum::QuantumMachine>(config_, table_);
    } else {
      std::unique_ptr<quantum::IQuantumBackend> backend = interop::make_backend(backend_);
      if (!backend) throw std::runtime_error("no quantum backend named `" + backend_ + "` is registered");
      machine_ = std::make_unique<quantum::QuantumMachine>(config_, table_, std::move(backend));
    }
    if (trace_) {
      machine_->set_observer([this](const quantum::ExecRecord& r) {
        std::string line = r.op;
        if (!r.detail.empty()) line += " " + r.detail;
        if (!r.qubits.empty()) line += " on " + qubits_text(r.qubits);
        line += "  t0 " + seconds_text(r.t0) + ", duration " + seconds_text(r.duration);
        if (r.outcome >= 0) line += ", outcome " + std::to_string(r.outcome);
        if (r.has_value) line += ", value " + format_double(r.value);
        lines_.push_back(std::move(line));
      });
    }
    return *machine_;
  }

  void record(const quantum::Instr& instr) {
    if (record_) recorded_.push_back(instr);
  }

  RuntimeValue handle(const ActorMessage& m) {
    const std::string& t = m.type;
    if (t == "Configure") {
      const auto& wanted = payload_of<QuantumConfig>(m);
      if (machine_ && machine_->live_qubits() > 0) {
        throw std::runtime_error("the quantum settings cannot change while qubits are allocated");
      }
      if (wanted.backend == "statevector" && wanted.config.noise.needs_density()) {
        throw std::runtime_error("gate noise and T1/T2 need the density-matrix backend (quantum { backend: density })");
      }
      config_ = wanted.config;
      config_.enforce_measured = true;
      backend_ = wanted.backend;
      shots_ = wanted.shots;
      machine_.reset();
      return UnitV{};
    }
    if (t == "DefineGate") {
      table_->define(payload_of<GatePayload>(m).def);
      return UnitV{};
    }
    if (t == "Calibrate") {
      const auto& cal = payload_of<CalibrationPayload>(m);
      table_->calibrate(cal.name, cal.calibration);
      return UnitV{};
    }
    if (t == "Alloc") {
      const std::int64_t n = to_int(m.args.at(0));
      quantum::QuantumMachine& qm = machine();
      if (n < 1 || qm.live_qubits() + static_cast<std::size_t>(n) > config_.max_qubits) {
        throw std::runtime_error("this needs " + std::to_string(qm.live_qubits() + static_cast<std::size_t>(std::max<std::int64_t>(n, 0))) +
                                 " live qubits at once; the limit is " + std::to_string(config_.max_qubits) +
                                 " (quantum { max_qubits })");
      }
      ValueList indices;
      quantum::Instr alloc;
      alloc.kind = quantum::Instr::Kind::Alloc;
      for (std::int64_t i = 0; i < n; ++i) {
        const std::uint32_t q = qm.allocate();
        alloc.qubits.push_back(q);
        indices.emplace_back(static_cast<std::int64_t>(q));
      }
      record(alloc);
      return indices;
    }
    if (t == "Release") {
      quantum::Instr release;
      release.kind = quantum::Instr::Kind::Release;
      for (const RuntimeValue& q : std::get<ValueList>(m.args.at(0).v)) release.qubits.push_back(static_cast<std::uint32_t>(to_int(q)));
      for (const std::uint32_t q : release.qubits) machine().release(q);
      record(release);
      return UnitV{};
    }
    if (t == "Exec") return execute(payload_of<BlockPayload>(m).block);
    if (t == "Box") {
      ir::QisaBlock block = payload_of<BlockPayload>(m).block;
      const ir::Schedule plan = ir::schedule(block, table_.get(), config_.timing);
      std::set<std::uint32_t> touched;
      for (quantum::Instr& instr : block.instrs) {
        if (instr.kind == quantum::Instr::Kind::Delay && !instr.params.empty() && instr.params[0] < 0.0) instr.params[0] = plan.stretch;
        touched.insert(instr.qubits.begin(), instr.qubits.end());
      }
      quantum::Instr begin;
      begin.kind = quantum::Instr::Kind::BoxBegin;
      begin.qubits.assign(touched.begin(), touched.end());
      quantum::Instr end;
      end.kind = quantum::Instr::Kind::BoxEnd;
      end.params = {block.box_seconds};
      (void)machine().execute(begin);
      record(begin);
      lines_.push_back("box of " + seconds_text(block.box_seconds) + ": content " + seconds_text(plan.length) +
                       (plan.stretch > 0.0 ? ", each stretch " + seconds_text(plan.stretch) : std::string()));
      const RuntimeValue inner = execute(block);
      if (as_error(inner) != nullptr) return inner;
      (void)machine().execute(end);
      record(end);
      return UnitV{};
    }
    if (t == "Duration") {
      const ir::Schedule plan = ir::schedule(payload_of<BlockPayload>(m).block, table_.get(), config_.timing);
      return DurationV{plan.length};
    }
    if (t != "Qasm") throw std::runtime_error("the quantum executor does not handle " + t);
    const std::size_t n = machine_ ? machine_->num_qubits() : 0;
    return quantum::OpenQasm3Exporter().export_instrs(recorded_, n, table_.get());
  }

  /// Runs a block; the reply holds one entry per measuring or value-producing instruction.
  RuntimeValue execute(const ir::QisaBlock& block) {
    quantum::QuantumMachine& qm = machine();
    ValueList results;
    for (std::size_t i = 0; i < block.instrs.size(); ++i) {
      quantum::Instr instr = block.instrs[i];
      const bool estimate = instr.kind == quantum::Instr::Kind::SwapTest || instr.kind == quantum::Instr::Kind::SwapKernel;
      if (estimate && instr.shots == 0) instr.shots = shots_;
      try {
        const quantum::InstrResult r = qm.execute(instr);
        record(instr);
        if (instr.kind == quantum::Instr::Kind::Measure) {
          BitsV bits;
          bits.bits = r.bits;
          bits.is_register = true;
          results.emplace_back(std::move(bits));
        } else if (r.has_value) {
          results.emplace_back(r.value);
        }
      } catch (const std::exception& e) {
        return error_reply(e.what(), static_cast<int>(i));
      }
    }
    return results;
  }

  ActorId id_;
  bool trace_;
  bool record_;
  std::shared_ptr<quantum::GateTable> table_ = std::make_shared<quantum::GateTable>();
  quantum::MachineConfig config_;
  std::string backend_ = "statevector";
  std::uint32_t shots_ = 0;
  std::unique_ptr<quantum::QuantumMachine> machine_;
  std::vector<quantum::Instr> recorded_;
  std::vector<std::string> lines_;
};

// =============================================================================
// The HIR interpreter
// =============================================================================

/// Nested calls of declared functions a program may reach before it is stopped.
constexpr int kMaxCallDepth = 200;

class Vm {
 public:
  Vm(const Shared& shared, ActorSystem& sys, std::map<std::string, RuntimeValue>& vars, std::string client,
     ActorContext* ctx)
      : shared_(shared), sys_(sys), vars_(vars), client_(std::move(client)), ctx_(ctx) {}

  /// `back`: where the parameters go when the function ends, however it ends - a caller
  /// that lent a value to an `inout` parameter takes it back from there.
  RuntimeValue run(const ir::Module& module, const ir::Function& fn, std::vector<RuntimeValue> args,
                   std::vector<RuntimeValue>* back = nullptr) {
    if (++depth_ > kMaxCallDepth + 1) {
      --depth_;
      throw RuntimeError("calls are nested too deeply", Span{});
    }
    std::vector<RuntimeValue> regs(static_cast<std::size_t>(fn.nregs));
    for (std::size_t i = 0; i < args.size() && i < regs.size(); ++i) regs[i] = std::move(args[i]);
    struct GiveBack {  // nothing is allocated here: it also runs while an error leaves the function
      std::vector<RuntimeValue>* to;
      std::vector<RuntimeValue>& from;
      ~GiveBack() {
        if (to == nullptr) return;
        for (std::size_t i = 0; i < to->size() && i < from.size(); ++i) (*to)[i] = std::move(from[i]);
      }
    } give_back{back, regs};
    RuntimeValue result = UnitV{};
    const ir::Op* current = nullptr;
    try {
      std::size_t pc = 0;
      while (pc < fn.ops.size()) {
        const ir::Op& op = fn.ops[pc++];
        current = &op;
        if (op.code == ir::OpCode::Jump) {
          pc = static_cast<std::size_t>(op.index);
        } else if (op.code == ir::OpCode::JumpIfNot) {
          if (!regs[reg(op.a)].as<bool>()) pc = static_cast<std::size_t>(op.index);
        } else if (op.code == ir::OpCode::Return) {
          flush();
          if (op.a != ir::kNoReg) {
            // A parameter that goes back to the caller is copied, not moved, into the result.
            if (back != nullptr && reg(op.a) < args.size()) {
              result = regs[reg(op.a)];
            } else {
              result = std::move(regs[reg(op.a)]);
            }
          }
          break;
        } else {
          step(module, op, regs);
        }
      }
    } catch (const RuntimeError&) {
      leave_failed();
      throw;
    } catch (const std::exception& e) {  // exec() has turned a failed block into a RuntimeError already
      leave_failed();
      throw RuntimeError(e.what(), current != nullptr ? current->span : Span{});
    }
    --depth_;
    return result;
  }

  /// Qubits this interpreter allocated and has not released: after a successful
  /// top-level run, the ones its variables hold.
  const std::vector<std::uint32_t>& live_qubits() const noexcept { return live_; }

  // The operations below work on values, not on registers: the interpreter's `step`
  // and natively compiled code (native::Ctx) both call them.
  static std::size_t reg(ir::Reg r) { return static_cast<std::size_t>(r); }

  bool has_pending() const noexcept { return !pending_.instrs.empty(); }

  /// A piece of native code ended in an error: as leave_failed for the outermost run.
  void abandon() noexcept {
    depth_ = 1;
    leave_failed();
  }

  /// A run ended in an error. When it was the outermost one, nothing can hold the
  /// qubits it allocated any more - no variable of a failed chunk or handler survives -
  /// so they go back to the machine instead of staying allocated for good.
  void leave_failed() noexcept {
    if (--depth_ > 0 || live_.empty()) return;
    pending_.instrs.clear();
    pending_.spans.clear();
    collectors_.clear();
    ValueList list;
    for (const std::uint32_t q : live_) list.emplace_back(static_cast<std::int64_t>(q));
    live_.clear();
    try {
      (void)request(sys_, executor_id(), "Release", {RuntimeValue(std::move(list))});
    } catch (...) {  // GCOVR_EXCL_LINE: the executor fails to release its own qubits only when memory runs out
      // The error that ended the run is the one to report.
    }
  }

  std::vector<RuntimeValue> values(const std::vector<ir::Reg>& regs_list, const std::vector<RuntimeValue>& regs) const {
    std::vector<RuntimeValue> out;
    out.reserve(regs_list.size());
    for (const ir::Reg r : regs_list) out.push_back(regs[reg(r)]);
    return out;
  }

  const Manifold& manifold(const std::string& space) const {
    const auto it = shared_.manifolds.find(space);
    if (it == shared_.manifolds.end()) throw std::runtime_error("the space `" + space + "` does not exist");
    return it->second;
  }

  /// A Vec or a point as a unit vector of the space.
  Vec position(const std::string& space, const RuntimeValue& value) const {
    if (const auto* p = std::get_if<PointV>(&value.v)) {
      if (p->space != space) throw std::runtime_error("a point of the space `" + p->space + "` cannot be used in the space `" + space + "`");
      return p->v;
    }
    const Manifold& m = manifold(space);
    Vec v = to_vec(value);
    if (v.size() != m.dim) {
      throw std::runtime_error("the vector has " + std::to_string(v.size()) + " coordinates, but the space `" + space +
                               "` has dim " + std::to_string(m.dim));
    }
    for (const double x : v) {
      if (!std::isfinite(x)) throw std::runtime_error("a coordinate is not a finite number");
    }
    return normalize(v);
  }

  static const PointV& point(const RuntimeValue& value) {
    if (!value.is<PointV>()) throw std::runtime_error(std::string("a point of a space is needed here, found ") + value.type_name());
    return value.as<PointV>();
  }

  const PointV& same_space(const RuntimeValue& a, const RuntimeValue& b) const {
    const PointV& pa = point(a);
    const PointV& pb = point(b);
    if (pa.space != pb.space) throw std::runtime_error("the points belong to two spaces, `" + pa.space + "` and `" + pb.space + "`");
    return pa;
  }

  // --- quantum ----------------------------------------------------------------------
  void append(quantum::Instr instr, Span span) {
    ir::QisaBlock& block = collectors_.empty() ? pending_ : collectors_.back();
    block.instrs.push_back(std::move(instr));
    block.spans.push_back(span);
  }

  /// Sends a block to the executor; a failing instruction is reported at its own line.
  ValueList exec(ir::QisaBlock block, const char* how = "Exec") {
    auto payload = std::make_shared<BlockPayload>();
    payload->block = std::move(block);
    const std::vector<Span> spans = payload->block.spans;
    try {
      RuntimeValue reply = request(sys_, executor_id(), how, {}, std::move(payload));
      if (auto* list = std::get_if<ValueList>(&reply.v)) return std::move(*list);
      return {};
    } catch (const BlockError& e) {
      const auto index = static_cast<std::size_t>(e.index);
      throw RuntimeError(e.what(), index < spans.size() ? spans[index] : Span{});
    }
  }

  void flush() {
    if (pending_.instrs.empty() || !collectors_.empty()) return;
    ir::QisaBlock block;
    block.instrs.swap(pending_.instrs);
    block.spans.swap(pending_.spans);
    (void)exec(std::move(block));
  }

  /// A statement of the lowered code with its registers read.
  native::QStmt resolve(const ir::QTemplate& t, const std::vector<RuntimeValue>& regs) const {
    native::QStmt s;
    s.kind = t.kind;
    s.name = t.name;
    for (const ir::Reg r : t.operands) s.operands.push_back(regs[reg(r)]);
    for (const ir::QTemplate::Mod& m : t.mods) {
      quantum::Modifier mod;
      mod.kind = m.kind;
      mod.n = m.n;
      if (m.k != ir::kNoReg) mod.k = to_double(regs[reg(m.k)]);
      s.mods.push_back(mod);
    }
    if (t.kind == quantum::Instr::Kind::SwapKernel) {
      for (const ir::Reg r : t.params) s.operands.push_back(regs[reg(r)]);
    } else {
      for (const ir::Reg r : t.params) s.params.push_back(to_double(regs[reg(r)]));
    }
    if (t.text != ir::kNoReg) s.text = to_text(regs[reg(t.text)]);
    return s;
  }

  quantum::Instr instruction(const native::QStmt& t) const {
    quantum::Instr instr;
    instr.kind = t.kind;
    instr.name = t.name;
    for (const RuntimeValue& operand : t.operands) expand_qubits(operand, instr.qubits);
    instr.mods = t.mods;
    instr.params = t.params;
    if (t.kind == quantum::Instr::Kind::Gate) {
      std::vector<std::uint32_t> sorted = instr.qubits;
      std::sort(sorted.begin(), sorted.end());
      if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end()) {
        throw std::runtime_error("the same qubit appears twice in one gate (two indices name one qubit)");
      }
    }
    return instr;
  }

  RuntimeValue quantum_value(const native::QStmt& t, Span span) {
    quantum::Instr instr;
    instr.kind = t.kind;
    bool is_prob = false;
    if (t.kind == quantum::Instr::Kind::Expect) {
      for (const RuntimeValue& operand : t.operands) expand_qubits(operand, instr.qubits);
      is_prob = t.name == "prob";
      instr.name = is_prob ? std::string("Z") : t.text;
      if (instr.name.size() != instr.qubits.size()) {
        throw std::runtime_error("the observable \"" + instr.name + "\" has " + std::to_string(instr.name.size()) +
                                 " letters for " + std::to_string(instr.qubits.size()) + " qubit(s)");
      }
      if (instr.name.find_first_not_of("IXYZ") != std::string::npos) {
        throw std::runtime_error("an observable is a string of the letters I, X, Y and Z");
      }
    } else if (t.kind == quantum::Instr::Kind::SwapTest) {
      std::vector<std::uint32_t> a;
      std::vector<std::uint32_t> b;
      expand_qubits(t.operands.at(0), a);
      expand_qubits(t.operands.at(1), b);
      if (a.size() != b.size()) throw std::runtime_error("q_angle_sim needs two registers of one size");
      instr.qubits = a;
      instr.qubits.insert(instr.qubits.end(), b.begin(), b.end());
    } else {
      instr.vec_u = position(t.name, t.operands.at(0));
      instr.vec_v = position(t.name, t.operands.at(1));
    }
    if (!collectors_.empty()) throw std::runtime_error("a value cannot be read inside a box or durationof");
    pending_.instrs.push_back(std::move(instr));
    pending_.spans.push_back(span);
    ir::QisaBlock block;
    block.instrs.swap(pending_.instrs);
    block.spans.swap(pending_.spans);
    const ValueList results = exec(std::move(block));
    if (results.empty()) throw std::runtime_error("the quantum executor returned no value");
    const double value = to_double(results.back());
    return is_prob ? 0.5 * (1.0 - value) : value;
  }

  // --- operators ----------------------------------------------------------------------
  bool equal(const RuntimeValue& a, const RuntimeValue& b) const {
    if (a.is<std::int64_t>() && b.is<std::int64_t>()) return a.as<std::int64_t>() == b.as<std::int64_t>();
    if ((is_wide(a) && (is_wide(b) || b.is<std::int64_t>())) || (is_wide(b) && a.is<std::int64_t>())) return to_wide(a) == to_wide(b);
    if (a.is_number() && b.is_number()) return to_double(a) == to_double(b);
    const bool bits_a = a.is<BitsV>();
    const bool bits_b = b.is<BitsV>();
    if ((bits_a && (bits_b || b.is<std::int64_t>())) || (bits_b && a.is<std::int64_t>())) return to_int(a) == to_int(b);
    if (a.is<PointV>() && b.is<PointV>()) {
      // Exact equality of points: in an elliptic space u and -u are one point.
      const PointV& pa = same_space(a, b);
      return manifold(pa.space).same_point(pa.v, point(b).v);
    }
    return a == b;
  }

  static RuntimeValue scale(const RuntimeValue& v, double k) {
    if (const auto* a = std::get_if<AngleV>(&v.v)) return AngleV{a->rad * k};
    if (const auto* d = std::get_if<DurationV>(&v.v)) return DurationV{d->seconds * k};
    Vec out = std::get<std::vector<double>>(v.v);
    for (double& x : out) x *= k;
    return out;
  }

  /// `bits`: for `<<` and `>>`, the width of the left side's type.
  RuntimeValue binary(const std::string& op, const RuntimeValue& a, const RuntimeValue& b, int bits = 64) const {
    if (op == "==") return equal(a, b);
    if (op == "!=") return !equal(a, b);
    if (is_wide(a) || is_wide(b)) return wide_binary(op, a, b);
    if (op == "<" || op == "<=" || op == ">" || op == ">=") {
      int order = 0;
      if (a.is<std::string>() && b.is<std::string>()) {
        order = to_text(a).compare(to_text(b));
      } else if (a.is<std::int64_t>() && b.is<std::int64_t>()) {
        const std::int64_t x = a.as<std::int64_t>();
        const std::int64_t y = b.as<std::int64_t>();
        order = x < y ? -1 : (x > y ? 1 : 0);
      } else if (a.is<std::uint64_t>() && b.is<std::uint64_t>()) {
        const std::uint64_t x = a.as<std::uint64_t>();
        const std::uint64_t y = b.as<std::uint64_t>();
        order = x < y ? -1 : (x > y ? 1 : 0);
      } else {
        const double x = to_double(a);
        const double y = to_double(b);
        order = x < y ? -1 : (x > y ? 1 : 0);
        if (std::isnan(x) || std::isnan(y)) return false;
      }
      if (op == "<") return order < 0;
      if (op == "<=") return order <= 0;
      if (op == ">") return order > 0;
      return order >= 0;
    }
    const char c = op.empty() ? '?' : op[0];
    if (op == "<<" || op == ">>") {
      const int width = bits > 0 ? bits : 64;
      const bool count_ok = b.is<std::uint64_t>() ? b.as<std::uint64_t>() < static_cast<std::uint64_t>(width)
                                                  : (to_int(b) >= 0 && to_int(b) < width);
      if (!count_ok) {
        throw std::runtime_error("a shift count of " + b.to_string() + " is outside 0 .. " + std::to_string(width - 1));
      }
      const auto n = static_cast<unsigned>(to_int(b));
      if (const auto* u = std::get_if<std::uint64_t>(&a.v)) return c == '<' ? *u << n : *u >> n;
      const std::int64_t x = to_int(a);
      return c == '<' ? static_cast<std::int64_t>(static_cast<std::uint64_t>(x) << n) : x >> n;
    }
    if (a.is<std::int64_t>() && b.is<std::int64_t>()) {
      const std::int64_t x = a.as<std::int64_t>();
      const std::int64_t y = b.as<std::int64_t>();
      const auto ux = static_cast<std::uint64_t>(x);
      const auto uy = static_cast<std::uint64_t>(y);
      switch (c) {  // + - * wrap around in 64 bits instead of being undefined
        case '+': return static_cast<std::int64_t>(ux + uy);
        case '-': return static_cast<std::int64_t>(ux - uy);
        case '*': return static_cast<std::int64_t>(ux * uy);
        case '/':
        case '%':
          if (y == 0) throw std::runtime_error(c == '/' ? "division by zero" : "remainder of a division by zero");
          if (y == -1) return c == '/' ? static_cast<std::int64_t>(0 - ux) : std::int64_t{0};
          return c == '/' ? x / y : x % y;
        case '&': return x & y;
        case '|': return x | y;
        case '^': return x ^ y;
      }
    }
    if (a.is<std::uint64_t>() && b.is<std::uint64_t>()) {
      const std::uint64_t x = a.as<std::uint64_t>();
      const std::uint64_t y = b.as<std::uint64_t>();
      switch (c) {
        case '+': return x + y;
        case '-': return x - y;
        case '*': return x * y;
        case '/':
        case '%':
          if (y == 0) throw std::runtime_error(c == '/' ? "division by zero" : "remainder of a division by zero");
          return c == '/' ? x / y : x % y;
        case '&': return x & y;
        case '|': return x | y;
        case '^': return x ^ y;
      }
    }
    if (a.is_number() && b.is_number()) {
      const double x = to_double(a);
      const double y = to_double(b);
      switch (c) {
        case '+': return x + y;
        case '-': return x - y;
        case '*': return x * y;
        case '/': return x / y;
      }
    }
    if (c == '+' && a.is<std::string>() && b.is<std::string>()) return to_text(a) + to_text(b);
    if ((c == '+' || c == '-') && a.v.index() == b.v.index()) {
      const double sign = c == '+' ? 1.0 : -1.0;
      if (const auto* x = std::get_if<AngleV>(&a.v)) return AngleV{x->rad + sign * std::get<AngleV>(b.v).rad};
      if (const auto* x = std::get_if<DurationV>(&a.v)) return DurationV{x->seconds + sign * std::get<DurationV>(b.v).seconds};
      if (const auto* x = std::get_if<std::vector<double>>(&a.v)) {
        const Vec& y = std::get<std::vector<double>>(b.v);
        if (x->size() != y.size()) throw std::runtime_error("the two vectors have different sizes");
        Vec out = *x;
        for (std::size_t i = 0; i < out.size(); ++i) out[i] += sign * y[i];
        return out;
      }
    }
    const bool scalable_a = a.is<AngleV>() || a.is<DurationV>() || a.is<std::vector<double>>();
    const bool scalable_b = b.is<AngleV>() || b.is<DurationV>() || b.is<std::vector<double>>();
    if (c == '*' && scalable_a && b.is_number()) return scale(a, to_double(b));
    if (c == '*' && scalable_b && a.is_number()) return scale(b, to_double(a));
    if (c == '/' && scalable_a && b.is_number()) {
      // Each item divided, as a fused kernel divides it (not multiplied by 1 / b).
      const double by = to_double(b);
      if (const auto* x = std::get_if<std::vector<double>>(&a.v)) {
        Vec out = *x;
        for (double& item : out) item /= by;
        return out;
      }
      return scale(a, 1.0 / by);
    }
    if (c != '/' || a.v.index() != b.v.index() || !(a.is<AngleV>() || a.is<DurationV>())) throw std::runtime_error("`" + op + "` is not defined for " + a.type_name() + " and " + b.type_name());
    return to_double(a) / to_double(b);
  }

  /// An operator on two 128-bit integers (one may be an Int literal's value): + - * wrap
  /// around in 128 bits, as they do in 64 for an Int.
  static RuntimeValue wide_binary(const std::string& op, const RuntimeValue& a, const RuntimeValue& b) {
    const bool sign = a.is<I128V>() || (!a.is<U128V>() && b.is<I128V>());
    const uint128 x = to_wide(a);
    const uint128 y = to_wide(b);
    const auto out = [sign](uint128 r) -> RuntimeValue {
      if (sign) return I128V{static_cast<int128>(r)};
      return U128V{r};
    };
    if (op == "<" || op == "<=" || op == ">" || op == ">=") {
      const int order = sign ? (static_cast<int128>(x) < static_cast<int128>(y) ? -1 : static_cast<int128>(x) > static_cast<int128>(y) ? 1 : 0)
                             : (x < y ? -1 : x > y ? 1 : 0);
      if (op == "<") return order < 0;
      if (op == "<=") return order <= 0;
      if (op == ">") return order > 0;
      return order >= 0;
    }
    if (op == "<<" || op == ">>") {
      const bool count_ok = b.is<I128V>() ? b.as<I128V>().v >= 0 && b.as<I128V>().v < 128
                            : is_wide(b)  ? y < 128
                                          : (to_int(b) >= 0 && to_int(b) < 128);
      if (!count_ok) throw std::runtime_error("a shift count of " + b.to_string() + " is outside 0 .. 127");
      const auto n = static_cast<unsigned>(y);
      if (op == "<<") return out(x << n);
      return sign ? out(static_cast<uint128>(static_cast<int128>(x) >> n)) : out(x >> n);
    }
    const char c = op.empty() ? '?' : op[0];
    switch (c) {
      case '+': return out(x + y);
      case '-': return out(x - y);
      case '*': return out(x * y);
      case '/':
      case '%':
        if (y == 0) throw std::runtime_error(c == '/' ? "division by zero" : "remainder of a division by zero");
        if (!sign) return out(c == '/' ? x / y : x % y);
        if (static_cast<int128>(y) == -1) return out(c == '/' ? 0 - x : 0);  // the smallest I128 / -1 wraps to itself
        return out(static_cast<uint128>(c == '/' ? static_cast<int128>(x) / static_cast<int128>(y)
                                                 : static_cast<int128>(x) % static_cast<int128>(y)));
      case '&': return out(x & y);
      case '|': return out(x | y);
    }
    if (c != '^') throw std::runtime_error("`" + op + "` is not defined for " + a.type_name() + " and " + b.type_name());
    return out(x ^ y);
  }

  static RuntimeValue unary(const std::string& op, const RuntimeValue& a) {
    if (op == "!") return !a.as<bool>();
    if (const auto* w = std::get_if<I128V>(&a.v)) {
      const auto bits = static_cast<uint128>(w->v);
      return I128V{static_cast<int128>(op == "~" ? ~bits : 0 - bits)};
    }
    if (const auto* w = std::get_if<U128V>(&a.v)) return U128V{op == "~" ? ~w->v : 0 - w->v};
    if (op == "~") {
      if (const auto* u = std::get_if<std::uint64_t>(&a.v)) return ~*u;
      return ~to_int(a);
    }
    if (const auto* u = std::get_if<std::uint64_t>(&a.v)) return std::uint64_t{0} - *u;
    if (const auto* i = std::get_if<std::int64_t>(&a.v)) return static_cast<std::int64_t>(0 - static_cast<std::uint64_t>(*i));
    if (const auto* d = std::get_if<double>(&a.v)) return -*d;
    return scale(a, -1.0);
  }

  static RuntimeValue index(const RuntimeValue& base, const RuntimeValue& at) {
    if (const auto* m = std::get_if<MapV>(&base.v)) {
      const RuntimeValue* found = m->entries.find(at);
      if (found == nullptr) throw std::runtime_error(no_entry(at));
      return *found;
    }
    const std::int64_t i = to_int(at);
    const auto check = [i](std::size_t size) {
      if (i < 0 || static_cast<std::size_t>(i) >= size) {
        throw std::runtime_error("index " + std::to_string(i) + " is outside 0 .. " + std::to_string(size) + " (exclusive)");
      }
      return static_cast<std::size_t>(i);
    };
    if (const auto* v = std::get_if<std::vector<double>>(&base.v)) return (*v)[check(v->size())];
    if (const auto* l = std::get_if<ValueList>(&base.v)) return (*l)[check(l->size())];
    if (const auto* bytes = std::get_if<BytesV>(&base.v)) return static_cast<std::int64_t>(bytes->data[check(bytes->data.size())]);
    if (const auto* r = std::get_if<QRegV>(&base.v)) return QubitV{r->indices[check(r->indices.size())]};
    if (!base.is<BitsV>()) throw std::runtime_error(std::string(base.type_name()) + " cannot be indexed");
    const BitsV& b = base.as<BitsV>();
    BitsV bit;
    bit.bits = {b.bits[check(b.bits.size())]};
    return bit;
  }

  static RuntimeValue field(const RuntimeValue& base, const std::string& name) {
    if (const auto* h = std::get_if<HitV>(&base.v)) {
      if (name == "name") return hit_name(*h);
      if (name == "dist") return h->dist;
      if (name == "label") return static_cast<std::int64_t>(h->label);
      if (name == "entity") return h->entity;
    } else if (const auto* r = std::get_if<RouteV>(&base.v)) {
      if (name == "layer") return static_cast<std::int64_t>(r->layer);
      if (name == "size") return static_cast<std::int64_t>(r->candidates.size());
      if (name == "refined") return r->refined;
    } else if (const auto* p = std::get_if<PointV>(&base.v)) {
      if (name == "vec") return p->v;
      if (name == "space") return p->space;
    }
    // A struct's fields are read by their place (GetField), so what is left is an actor reference.
    if (!base.is<ActorId>() || (name != "type" && name != "key")) throw std::runtime_error(std::string(base.type_name()) + " has no field `" + name + "`");
    return name == "type" ? base.as<ActorId>().type : base.as<ActorId>().key;
  }

  static RuntimeValue length(const RuntimeValue& v) {
    if (const auto* p = std::get_if<std::vector<double>>(&v.v)) return static_cast<std::int64_t>(p->size());
    if (const auto* p = std::get_if<ValueList>(&v.v)) return static_cast<std::int64_t>(p->size());
    if (const auto* p = std::get_if<std::string>(&v.v)) return static_cast<std::int64_t>(p->size());
    if (const auto* p = std::get_if<QRegV>(&v.v)) return static_cast<std::int64_t>(p->indices.size());
    if (const auto* p = std::get_if<BitsV>(&v.v)) return static_cast<std::int64_t>(p->bits.size());
    if (const auto* p = std::get_if<BytesV>(&v.v)) return static_cast<std::int64_t>(p->data.size());
    if (!v.is<MapV>()) throw std::runtime_error(std::string("`len` is not defined for ") + v.type_name());
    return static_cast<std::int64_t>(v.as<MapV>().entries.size());
  }

  /// `push` on the list itself.
  static void append_item(RuntimeValue& list, const RuntimeValue& item) {
    if (auto* text = std::get_if<std::string>(&list.v)) {
      *text += item.as<std::string>();  // `text += more;`
    } else if (auto* v = std::get_if<std::vector<double>>(&list.v)) {
      v->push_back(to_double(item));
    } else if (auto* bytes = std::get_if<BytesV>(&list.v)) {
      bytes->data.push_back(static_cast<std::uint8_t>(to_int(item)));
    } else {
      list.as<ValueList>().push_back(item);
    }
  }

  // --- places: values changed where they are ---------------------------------------------
  static std::size_t item_index(const RuntimeValue& at, std::size_t size) {
    const std::int64_t i = to_int(at);
    if (i < 0 || static_cast<std::size_t>(i) >= size) {
      throw std::runtime_error("index " + std::to_string(i) + " is outside 0 .. " + std::to_string(size) + " (exclusive)");
    }
    return static_cast<std::size_t>(i);
  }

  RuntimeValue& place_root(const ir::Place& place, std::vector<RuntimeValue>& regs) {
    if (place.root != ir::kNoReg) return regs[reg(place.root)];
    const auto it = vars_.find(place.var);
    if (it == vars_.end()) throw std::runtime_error("the variable `" + place.var + "` has no value (the statement that sets it did not finish)");
    return it->second;
  }

  /// The value the first `count` steps of a place lead to.
  RuntimeValue& place_walk(const ir::Place& place, std::size_t count, std::vector<RuntimeValue>& regs) {
    RuntimeValue* at = &place_root(place, regs);
    for (std::size_t i = 0; i < count; ++i) {
      const ir::Place::Step& step = place.steps[i];
      switch (step.kind) {
        case ir::Place::Step::Kind::Index: {
          ValueList& list = at->as<ValueList>();
          at = &list[item_index(regs[reg(step.reg)], list.size())];
          break;
        }
        case ir::Place::Step::Kind::Key: {
          RuntimeValue* found = at->as<MapV>().entries.find(regs[reg(step.reg)]);
          if (found == nullptr) throw std::runtime_error(no_entry(regs[reg(step.reg)]));
          at = found;
          break;
        }
        case ir::Place::Step::Kind::Field: at = &at->as<RecordV>().fields.at(static_cast<std::size_t>(step.field)); break;
      }
    }
    return *at;
  }

  RuntimeValue place_load(const ir::Place& place, std::vector<RuntimeValue>& regs) {
    if (place.steps.empty()) return place_root(place, regs);
    const RuntimeValue& base = place_walk(place, place.steps.size() - 1, regs);
    const ir::Place::Step& last = place.steps.back();
    if (last.kind == ir::Place::Step::Kind::Field) return base.as<RecordV>().fields.at(static_cast<std::size_t>(last.field));
    return index(base, regs[reg(last.reg)]);
  }

  /// The value at a place, moved out of it (a number or a byte is read): what an `inout`
  /// argument hands to the function. place_store puts it back.
  RuntimeValue place_take(const ir::Place& place, std::vector<RuntimeValue>& regs) {
    if (place.steps.empty()) return std::move(place_root(place, regs));
    RuntimeValue& base = place_walk(place, place.steps.size() - 1, regs);
    const ir::Place::Step& last = place.steps.back();
    switch (last.kind) {
      case ir::Place::Step::Kind::Field: return std::move(base.as<RecordV>().fields.at(static_cast<std::size_t>(last.field)));
      case ir::Place::Step::Kind::Key: {
        RuntimeValue* found = base.as<MapV>().entries.find(regs[reg(last.reg)]);
        if (found == nullptr) throw std::runtime_error(no_entry(regs[reg(last.reg)]));
        return std::move(*found);
      }
      case ir::Place::Step::Kind::Index: break;
    }
    if (auto* list = std::get_if<ValueList>(&base.v)) return std::move((*list)[item_index(regs[reg(last.reg)], list->size())]);
    return index(base, regs[reg(last.reg)]);
  }

  void place_store(const ir::Place& place, RuntimeValue value, std::vector<RuntimeValue>& regs) {
    if (place.steps.empty()) {
      place_root(place, regs) = std::move(value);
      return;
    }
    RuntimeValue& base = place_walk(place, place.steps.size() - 1, regs);
    const ir::Place::Step& last = place.steps.back();
    switch (last.kind) {
      case ir::Place::Step::Kind::Index: {
        const RuntimeValue& at = regs[reg(last.reg)];
        if (auto* numbers = std::get_if<std::vector<double>>(&base.v)) {
          (*numbers)[item_index(at, numbers->size())] = to_double(value);
        } else if (auto* bytes = std::get_if<BytesV>(&base.v)) {
          bytes->data[item_index(at, bytes->data.size())] = static_cast<std::uint8_t>(to_int(value));
        } else {
          ValueList& list = base.as<ValueList>();
          list[item_index(at, list.size())] = std::move(value);
        }
        break;
      }
      case ir::Place::Step::Kind::Key: base.as<MapV>().entries.slot(regs[reg(last.reg)]) = std::move(value); break;
      case ir::Place::Step::Kind::Field: base.as<RecordV>().fields.at(static_cast<std::size_t>(last.field)) = std::move(value); break;
    }
  }

  /// append, pop, clear and erase on the value a place holds.
  RuntimeValue place_mutate(const std::string& what, RuntimeValue& target, const std::vector<RuntimeValue>& args) {
    if (what == "append") {
      append_item(target, args.at(0));
      return UnitV{};
    }
    if (what == "pop") {
      const char* const empty = "pop from an empty list";
      if (auto* numbers = std::get_if<std::vector<double>>(&target.v)) {
        if (numbers->empty()) throw std::runtime_error(empty);
        const double last = numbers->back();
        numbers->pop_back();
        return last;
      }
      if (auto* bytes = std::get_if<BytesV>(&target.v)) {
        if (bytes->data.empty()) throw std::runtime_error(empty);
        const auto last = static_cast<std::int64_t>(bytes->data.back());
        bytes->data.pop_back();
        return last;
      }
      ValueList& list = target.as<ValueList>();
      if (list.empty()) throw std::runtime_error(empty);
      RuntimeValue last = std::move(list.back());
      list.pop_back();
      return last;
    }
    if (what == "clear") {
      if (auto* numbers = std::get_if<std::vector<double>>(&target.v)) {
        numbers->clear();
      } else if (auto* bytes = std::get_if<BytesV>(&target.v)) {
        bytes->data.clear();
      } else if (auto* entries = std::get_if<MapV>(&target.v)) {
        entries->entries.clear();
      } else {
        target.as<ValueList>().clear();
      }
      return UnitV{};
    }
    return target.as<MapV>().entries.erase(args.at(0));  // erase
  }

  // --- built-in functions ---------------------------------------------------------------
  /// The built-ins of elliptic conformal geometric algebra (src/ecga.cpp): a multivector is a
  /// Vec of 2^(n+2) coordinates, each product one fused kernel on the program's math backend.
  RuntimeValue geometric_algebra(const std::string& fn, const Args& a, Span span) {
    const math::Backend* backend = shared_.math;
    const auto v = [&a](std::size_t i) { return to_vec(a.at(i)); };
    const auto num = [&a](std::size_t i) { return to_double(a.at(i)); };
    const auto count = [&a, &fn, span](std::size_t i) {
      const std::int64_t x = to_int(a.at(i));
      if (x < 0) throw RuntimeError("`" + fn + "` takes no negative count", span);
      return static_cast<std::size_t>(x);
    };
    try {
      if (fn == "ga_gp") return ecga::product(ecga::Product::Geometric, v(0), v(1), backend);
      if (fn == "ga_outer") return ecga::product(ecga::Product::Outer, v(0), v(1), backend);
      if (fn == "ga_inner") return ecga::product(ecga::Product::Inner, v(0), v(1), backend);
      if (fn == "ga_rev") return ecga::reverse(v(0), backend);
      if (fn == "ga_grade") return ecga::grade(v(0), static_cast<int>(std::clamp<std::int64_t>(to_int(a.at(1)), -1, 64)), backend);
      if (fn == "ga_dual") return ecga::dual(v(0), backend);
      if (fn == "ga_undual") return ecga::undual(v(0), backend);
      if (fn == "ga_norm") return ecga::norm(v(0), backend);
      if (fn == "ga_blade") return ecga::blade(count(0), count(1));
      if (fn == "ga_e0") return ecga::e0(count(0));
      if (fn == "ga_einf") return ecga::einf(count(0));
      if (fn == "ga_point") return ecga::point(v(0), backend);
      if (fn == "ga_unpoint") return ecga::unpoint(v(0), backend);
      if (fn == "ga_sphere") return ecga::sphere(v(0), num(1), backend);
      if (fn == "ga_plane") return ecga::plane(v(0), num(1), backend);
      if (fn == "ga_meet") return ecga::meet(v(0), v(1), backend);
      if (fn == "ga_join") return ecga::join(v(0), v(1), backend);
      if (fn == "ga_rotor") return ecga::rotor(v(0), num(1), backend);
      if (fn == "ga_translator") return ecga::translator(v(0), backend);
      if (fn == "ga_dilator") return ecga::dilator(count(0), num(1), backend);
      if (fn == "ga_apply") return ecga::apply(v(0), v(1), backend);
      if (fn == "ga_dist") return ecga::dist(v(0), v(1), backend);
      if (fn == "ga_apply_all" || fn == "ga_gp_all") {
        // A list of multivectors in, one batch kernel, a list of multivectors out.
        std::vector<Vec> xs;
        if (!a.at(1).is<ValueList>()) throw RuntimeError("`" + fn + "` takes a list of multivectors", span);
        xs.reserve(a.at(1).as<ValueList>().size());
        for (const RuntimeValue& x : a.at(1).as<ValueList>()) xs.push_back(to_vec(x));
        std::vector<Vec> got = fn == "ga_apply_all" ? ecga::apply_all(v(0), xs, backend) : ecga::product_all(v(0), xs, backend);
        ValueList out;
        out.reserve(got.size());
        for (Vec& x : got) out.emplace_back(std::move(x));
        return out;
      }
      return geometric_algebra_ops(fn, a, span);
    } catch (const std::invalid_argument& e) {
      throw RuntimeError("`" + fn + "`: " + e.what(), span);
    }
  }

  /// The rest of the algebra (src/ecga_ops.cpp): objects and relations, conformal maps, every
  /// grade and involution, inverses, exp and log.
  RuntimeValue geometric_algebra_ops(const std::string& fn, const Args& a, Span span) {
    const math::Backend* backend = shared_.math;
    const auto v = [&a](std::size_t i) { return to_vec(a.at(i)); };
    const auto num = [&a](std::size_t i) { return to_double(a.at(i)); };
    const auto points = [&a](std::size_t i) {
      std::vector<Vec> out;
      for (const RuntimeValue& item : a.at(i).as<ValueList>()) out.push_back(to_vec(item));
      return out;
    };  // GCOVR_EXCL_LINE: the clean-up here runs only when an allocation fails (the checker gives a List<Vec>)
    // objects and relations
    if (fn == "ga_cap") return ecga::cap(v(0), num(1), backend);
    if (fn == "ga_cap_center") return ecga::cap_center(v(0), backend);
    if (fn == "ga_cap_radius") return ecga::cap_radius(v(0), backend);
    if (fn == "ga_cap_distance") return ecga::cap_distance(v(0), v(1), backend);
    if (fn == "ga_round") return ecga::round_through(points(0), backend);
    if (fn == "ga_flat") return ecga::flat_through(points(0), backend);
    if (fn == "ga_center") return ecga::center(v(0), backend);
    if (fn == "ga_radius2") return ecga::radius2(v(0), backend);
    if (fn == "ga_direction") return ecga::direction(v(0), backend);
    if (fn == "ga_location") return ecga::location(v(0), backend);
    if (fn == "ga_euclid") return ecga::euclid(v(0), backend);
    if (fn == "ga_ends") {
      ValueList out;
      for (Vec& p : ecga::ends(v(0), backend)) out.push_back(RuntimeValue(std::move(p)));
      return RuntimeValue(std::move(out));
    }
    if (fn == "ga_other_end") return ecga::other_end(v(0), v(1), backend);
    if (fn == "ga_kind") return ecga::kind(v(0), backend);
    if (fn == "ga_inversive") return ecga::inversive(v(0), v(1), backend);
    if (fn == "ga_angle") return ecga::angle(v(0), v(1), backend);
    if (fn == "ga_relation") return ecga::relation(v(0), v(1), backend);
    if (fn == "ga_lens") return ecga::lens(v(0), v(1), backend);
    if (fn == "ga_radical") return ecga::radical(v(0), v(1), backend);
    if (fn == "ga_signed_distance") return ecga::signed_distance(v(0), v(1), backend);
    if (fn == "ga_gap") return ecga::gap(v(0), v(1), backend);
    // conformal maps
    if (fn == "ga_sandwich") return ecga::sandwich(v(0), v(1), backend);
    if (fn == "ga_dilator_at") return ecga::dilator_at(v(0), num(1), backend);
    if (fn == "ga_inversion") return ecga::inversion(v(0), num(1), backend);
    if (fn == "ga_reflection") return ecga::reflection(v(0), num(1), backend);
    if (fn == "ga_transversor") return ecga::transversor(v(0), backend);
    if (fn == "ga_motor") return ecga::motor(v(0), v(1), num(2), backend);
    if (fn == "ga_sphere_rotor") return ecga::sphere_rotor(v(0), v(1), backend);
    if (fn == "ga_boost") return ecga::boost(v(0), num(1), backend);
    // grades, involutions, products, inverses
    if (fn == "ga_involute") return ecga::involute(v(0), backend);
    if (fn == "ga_conjugate") return ecga::conjugate(v(0), backend);
    if (fn == "ga_scalar") return ecga::scalar(v(0));
    if (fn == "ga_grades") {
      ValueList out;
      for (const int g : ecga::grades(v(0))) out.push_back(RuntimeValue(static_cast<std::int64_t>(g)));
      return RuntimeValue(std::move(out));
    }
    if (fn == "ga_even") return ecga::even(v(0), backend);
    if (fn == "ga_odd") return ecga::odd(v(0), backend);
    if (fn == "ga_rcontract") return ecga::right_contract(v(0), v(1), backend);
    if (fn == "ga_scalar_product") return ecga::scalar_product(v(0), v(1), backend);
    if (fn == "ga_commutator") return ecga::commutator(v(0), v(1), backend);
    if (fn == "ga_vee") return ecga::vee(v(0), v(1), backend);
    if (fn == "ga_versor_inverse") return ecga::versor_inverse(v(0), backend);
    if (fn == "ga_inverse") return ecga::inverse(v(0), backend);
    if (fn == "ga_normalize") return ecga::normalize(v(0), backend);
    if (fn == "ga_project") return ecga::project(v(0), v(1), backend);
    if (fn == "ga_reject") return ecga::reject(v(0), v(1), backend);
    // exponential and logarithm
    if (fn == "ga_exp") return ecga::exp_bivector(v(0), backend);
    if (fn == "ga_log") return ecga::log_versor(v(0), backend);
    if (fn == "ga_sqrt") return ecga::sqrt_versor(v(0), backend);
    if (fn != "ga_interp") throw RuntimeError("there is no built-in `" + fn + "`", span);
    return ecga::interpolate(v(0), v(1), num(2), backend);
  }

  // --- ParMap, ParSet and ParIndex: the lock-free ordered store of par.hpp ----------------
  /// Calls a function kept as a value with `args`; what it took along follows them.
  RuntimeValue call_value(const RuntimeValue& f, std::vector<RuntimeValue> args) {
    const std::shared_ptr<const FnBlock> block = f.as<FnV>().block;
    const auto it = shared_.funcs.find(block->target);
    if (it == shared_.funcs.end()) throw std::runtime_error("the function `" + block->target + "` is not loaded");
    args.insert(args.end(), block->taken.begin(), block->taken.end());
    return run(*it->second.module, *it->second.fn, std::move(args));
  }
  /// The key functions of an index are called through the machine of the thread that puts.
  struct Calls final : par::Caller {
    explicit Calls(Vm& machine) : vm(machine) {}
    RuntimeValue call(const RuntimeValue& fn, std::vector<RuntimeValue> args) override { return vm.call_value(fn, std::move(args)); }
    Vm& vm;
  };
  static RuntimeValue some(RuntimeValue v) {
    RecordV out;
    out.type = option_type();
    out.tag = 1;
    out.fields.push_back(std::move(v));
    return out;
  }
  static RuntimeValue none() {
    RecordV out;
    out.type = option_type();
    return out;
  }
  static std::string show_map_entry(const RuntimeValue& id, const RuntimeValue& v) { return id.to_string() + ": " + v.to_string(); }
  static std::string show_set_entry(const RuntimeValue& id, const RuntimeValue&) { return id.to_string(); }
  /// `par_map()` and `par_set()`: a store ordered by the key (a map's) or the value (a set's).
  static RuntimeValue make_par(bool map) {
    return OpaqueV{std::make_shared<const par::ValueStore>(
        map ? par::Kind::Map : par::Kind::Set,
        [](par::Caller&, const RuntimeValue& id, const RuntimeValue&, std::string& out) { par::order_key(out, id); },
        map ? &show_map_entry : &show_set_entry)};
  }

  /// `ParMap.put`, `ParSet.walk`, `ParIndex.pop_first`, ...: the operation after the dot, on
  /// the store (and the order of it) in the first argument, as a compiled program does it (cf::ParOf).
  RuntimeValue par_op(const std::string& fn, const Args& a, Span) {
    if (fn == "par_map" || fn == "par_set") return make_par(fn == "par_map");
    using Entry = par::ValueStore::Entry;
    const std::string op = fn.substr(fn.find('.') + 1);
    const OpaqueV* opaque = std::get_if<OpaqueV>(&a.at(0).v);
    std::shared_ptr<const par::ValueStore> store;
    unsigned index = 0;
    if (opaque != nullptr) {
      if (auto s = std::dynamic_pointer_cast<const par::ValueStore>(opaque->payload)) {
        store = std::move(s);
      } else if (auto order = std::dynamic_pointer_cast<const par::ValueOrder>(opaque->payload)) {
        store = order->store;
        index = order->index;
      }
    }
    if (!store) throw std::runtime_error("`" + op + "` needs a ParMap, a ParSet or a ParIndex, found " + a.at(0).type_name());
    const bool mapish = store->kind() == par::Kind::Map;
    const auto item = [mapish](const Entry& e) { return mapish ? e.val : e.id; };
    const auto probe = [&](const RuntimeValue& k) {
      std::string out;
      if (store->order(index) == par::Order::Z) {
        std::vector<std::uint64_t> w;
        par::z_words(w, k);
        par::put_z_key(out, w);
      } else {
        par::order_key(out, k);
      }
      return out;
    };  // GCOVR_EXCL_LINE: the clean-up here runs only when an allocation fails
    const auto visit_with = [&](const RuntimeValue& f) {
      return [this, f, mapish](const Entry& e) {
        const RuntimeValue go = mapish ? call_value(f, {e.id, e.val}) : call_value(f, {e.id});
        return go.as<bool>();
      };
    };
    Calls calls(*this);
    if (op == "put" || op == "put_new" || op == "add") {
      bool done = false;
      const std::optional<RuntimeValue> was = store->put(calls, a.at(1), op == "add" ? RuntimeValue(UnitV{}) : a.at(2), op == "put", done);
      if (op != "put") return done;
      return was.has_value() ? some(*was) : none();
    }
    if (op == "remove") {
      std::string key;
      par::order_key(key, a.at(1));
      const auto got = store->remove(key);
      if (!mapish) return got.has_value();
      return got.has_value() ? some(got->second) : none();
    }
    if (op == "index" || op == "index_z") {
      const RuntimeValue f = a.at(1);
      const bool z = op == "index_z";
      const unsigned n = store->add_order(z ? par::Order::Z : par::Order::Lex, 0,
                                          [f, mapish, z](par::Caller& c, const RuntimeValue& id, const RuntimeValue& val, std::string& out) {
                                            const RuntimeValue k = c.call(f, {mapish ? val : id});
                                            if (z) {
                                              std::vector<std::uint64_t> w;
                                              par::z_words(w, k);
                                              par::put_z_key(out, w);
                                            } else {
                                              par::order_key(out, k);
                                            }
                                          });
      return OpaqueV{std::make_shared<const par::ValueOrder>(store, n)};
    }
    if (op == "size") return static_cast<std::int64_t>(store->size());
    if (op == "get" || op == "has") {
      const std::string key = probe(a.at(1));
      std::optional<RuntimeValue> found;
      store->walk(index, &key, &key, false, [&](const Entry& e) {
        found = item(e);
        return false;
      });
      if (op == "has") return found.has_value();
      return found.has_value() ? some(*found) : none();
    }
    if (op == "first" || op == "last" || op == "first_key" || op == "last_key") {
      const bool key = op == "first_key" || op == "last_key";
      std::optional<RuntimeValue> found;
      store->walk(index, nullptr, nullptr, op == "last" || op == "last_key", [&](const Entry& e) {
        found = key ? e.id : item(e);
        return false;
      });
      return found.has_value() ? some(*found) : none();
    }
    if (op == "pop_first" || op == "pop_last") {
      const auto got = store->pop(index, op == "pop_last");
      if (!got.has_value()) return none();
      return some(mapish ? got->second : got->first);
    }
    if (op == "walk" || op == "walk_back") {
      store->walk(index, nullptr, nullptr, op == "walk_back", visit_with(a.at(1)));
      return UnitV{};
    }
    if (op == "walk_from" || op == "walk_back_from") {
      const std::string from = probe(a.at(1));
      const bool back = op == "walk_back_from";
      store->walk(index, back ? nullptr : &from, back ? &from : nullptr, back, visit_with(a.at(2)));
      return UnitV{};
    }
    if (op == "walk_between" || op == "walk_back_between") {
      const std::string lo = probe(a.at(1));
      const std::string hi = probe(a.at(2));
      store->walk(index, &lo, &hi, op == "walk_back_between", visit_with(a.at(3)));
      return UnitV{};
    }
    if (op == "within") {
      std::vector<std::uint64_t> lo;
      std::vector<std::uint64_t> hi;
      par::z_words(lo, a.at(1));
      par::z_words(hi, a.at(2));
      store->within(index, lo, hi, visit_with(a.at(3)));
      return UnitV{};
    }
    if (op != "keys_from" && op != "values_from") throw std::runtime_error("`" + op + "` is not an operation of a parallel map or set");
    ValueList out;
    const std::int64_t limit = to_int(a.at(2));
    if (limit <= 0) return out;
    const std::string from = probe(a.at(1));
    const bool keys = op == "keys_from";
    store->walk(index, &from, nullptr, false, [&](const Entry& e) {
      out.push_back(keys ? e.id : item(e));
      return static_cast<std::int64_t>(out.size()) < limit;
    });
    return out;
  }

  /// load, store, exchange, fetch_add, fetch_sub and compare_exchange of an Atomic; the
  /// value an Atomic<Int> gives back is the Int of the same 64 bits.
  static RuntimeValue atomic_op(const AtomicCell& cell, const std::string& fn, const Args& a) {
    const auto give = [&cell](std::uint64_t bits) {
      return cell.is_unsigned ? RuntimeValue(bits) : RuntimeValue(static_cast<std::int64_t>(bits));
    };
    const auto arg = [&a](std::size_t i) { return static_cast<std::uint64_t>(to_int(a.at(i))); };
    if (fn == "load") return give(cell.bits.load(std::memory_order_seq_cst));
    if (fn == "store") {
      cell.bits.store(arg(1), std::memory_order_seq_cst);
      return UnitV{};
    }
    if (fn == "exchange") return give(cell.bits.exchange(arg(1), std::memory_order_seq_cst));
    if (fn == "fetch_add") return give(cell.bits.fetch_add(arg(1), std::memory_order_seq_cst));
    if (fn == "fetch_sub") return give(cell.bits.fetch_sub(arg(1), std::memory_order_seq_cst));
    if (fn != "compare_exchange") throw std::runtime_error("`" + fn + "` does not take an Atomic");
    std::uint64_t seen = arg(1);
    cell.bits.compare_exchange_strong(seen, arg(2), std::memory_order_seq_cst);
    return give(seen);
  }

  /// The built-ins of spaces: these and the ones of space_basis.
  static bool space_builtin(const std::string& fn) {
    static const std::set<std::string> others = {"point",  "dist",   "angle", "recall",     "omega", "cdist", "pathdist", "insert",  "update", "remove", "lookup",
                                                 "layer",  "anchor", "set_anchor", "zoom",  "adapt", "repair",   "compact", "size",   "layers", "embed"};
    return others.count(fn) != 0 || space_basis(fn, 0);
  }

  /// The built-ins that make a space a basis for meaning engines: entries with tags and a
  /// scope (caps), the filter inside the beam, how caps meet, the graph, batches on threads,
  /// files to save to and load from, and the memory a space holds.
  static bool space_basis(const std::string& fn, std::size_t args) {
    static const std::set<std::string> names = {
        "insert_cap",  "insert_caps",  "fit_caps",        "remove_all",      "insert_all",   "nearest_all",     "nearest_where",    "exact_where",   "tag",
        "untag",       "tags",         "cap_radius",      "set_radius",       "cap_relation",  "cap_gap",
        "cap_depth",   "cap_lens",     "caps_containing", "caps_over",        "caps_under",    "caps_overlapping",
        "caps_disjoint", "neighbors",  "expand",          "graph_path",       "space_bytes",   "save",
        "load",        "insert_pair",  "insert_circle",   "insert_pairs",     "insert_circles", "ends",
        "insert_edges", "remove_edges", "edges_of",       "edges_within",  "edges_out",        "edges_in",      "edge_count",
        "space_spans",
        "grade",       "meets",        "over",
        "under",       "nearest_grade", "nearest_across", "level_up",         "level_down",    "save_bytes",
        "load_bytes",  "renew"};
    return (fn == "insert" && args == 4) || names.count(fn) != 0;
  }

  /// Hits of the index as the language's hits: their names from the coordinator.
  ValueList named_hits(const std::string& space, const std::vector<Hit>& hits) {
    const std::shared_ptr<const Names> names = names_for(sys_, space, hits);
    ValueList out;
    out.reserve(hits.size());
    for (std::size_t i = 0; i < hits.size(); ++i) {
      HitV h;
      h.space = space;
      h.entity = ActorId{kEntity, space + "/" + std::string((*names)[i])};
      h.label = hits[i].label;
      h.dist = hits[i].dist;
      out.emplace_back(std::move(h));
    }
    return out;
  }

  RuntimeValue space_basis_call(const std::string& fn, const Args& a, Span span) {
    const std::string& space = to_text(a.at(0));
    const ActorId coordinator = coordinator_of(space);
    const ActorId router = router_of(space);
    const auto label = [&](std::size_t i) { return request(sys_, coordinator, "Label", {a.at(i)}); };
    const auto count = [&](std::size_t i, const char* what) {
      const std::int64_t n = to_int(a.at(i));
      if (n < 0) throw RuntimeError(std::string(what) + " must be 0 or more", span);
      return RuntimeValue(n);
    };
    const auto hits_of = [&](const RuntimeValue& reply) { return named_hits(space, opaque_as<RoutePayload>(reply).hits); };
    const auto names_of = [&](const RuntimeValue& labels) {
      auto asked = std::make_shared<Labels>();
      for (const RuntimeValue& label : std::get<ValueList>(labels.v)) asked->all.push_back(static_cast<Label>(to_int(label)));
      const std::shared_ptr<const Names> names = batch_of<Names>(sys_, coordinator, "Names", std::move(asked));
      ValueList out;
      out.reserve(names->size());
      for (std::size_t i = 0; i < names->size(); ++i) out.emplace_back(std::string((*names)[i]));
      return RuntimeValue(std::move(out));
    };
    // The names of a batch, and the labels the coordinator gives them (every one or none) or has for them.
    const auto names_in = [&](std::size_t i) { return std::make_shared<const Names>(std::get<ValueList>(a.at(i).v)); };
    const auto reserve = [&](const std::shared_ptr<const Names>& names) { return batch_of<Labels>(sys_, coordinator, "ReserveAll", names)->all; };
    const auto tags_in = [&](std::size_t i) {
      std::vector<std::vector<std::string>> out;
      if (a.size() <= i) return out;
      for (const RuntimeValue& list : std::get<ValueList>(a.at(i).v)) {
        std::vector<std::string>& one = out.emplace_back();
        for (const RuntimeValue& tag : std::get<ValueList>(list.v)) one.push_back(to_text(tag));
      }
      return out;
    };
    if (fn == "insert" || fn == "insert_cap") {
      const Vec v = position(space, a.at(2));
      double radius = 0.0;
      ValueList tags;
      if (fn == "insert") {
        tags = std::get<ValueList>(a.at(3).v);
      } else {
        radius = to_double(a.at(3));
        if (!(radius >= 0.0) || !std::isfinite(radius)) throw RuntimeError("a radius must be a finite number of 0 or more", span);
        if (a.size() > 4) tags = std::get<ValueList>(a.at(4).v);
      }
      const RuntimeValue id = request(sys_, coordinator, "Reserve", {a.at(1), RuntimeValue(v)});
      try {
        return request(sys_, router, "InsertWith", {id, RuntimeValue(v), RuntimeValue(radius), RuntimeValue(std::move(tags)), a.at(1)});
      } catch (...) {  // GCOVR_EXCL_START: the router fails after the reservation only when memory runs out
        (void)sys_.tell(coordinator, msg("Unreserve", {a.at(1)}));
        throw;
      }  // GCOVR_EXCL_STOP
    }
    if (fn == "insert_caps") {
      const ValueList& names = std::get<ValueList>(a.at(1).v);
      const ValueList& centres = std::get<ValueList>(a.at(2).v);
      // A list of numbers is a Vec already (`to_vec`); an empty one may be a list of values.
      Vec radii;
      if (a.at(3).is<Vec>()) {
        radii = a.at(3).as<Vec>();
      } else {
        for (const RuntimeValue& r : std::get<ValueList>(a.at(3).v)) radii.push_back(to_double(r));
      }
      if (names.size() != centres.size() || names.size() != radii.size()) {
        throw RuntimeError("`insert_caps` needs one centre and one radius for each name: " + std::to_string(names.size()) + " names, " +
                               std::to_string(centres.size()) + " centres, " + std::to_string(radii.size()) + " radii",
                           span);
      }
      auto batch = std::make_shared<EntryBatch>();
      batch->centres.reserve(centres.size());
      for (const RuntimeValue& c : centres) batch->centres.push_back(position(space, c));
      for (const double radius : radii) {
        if (!(radius >= 0.0) || !std::isfinite(radius)) throw RuntimeError("a radius must be a finite number of 0 or more", span);
      }
      batch->radii = std::move(radii);
      batch->names = names_in(1);
      batch->labels = reserve(batch->names);
      try {
        return request(sys_, router, "InsertCaps", {}, batch);
      } catch (...) {  // GCOVR_EXCL_START: after the reservation the router fails only when its reply misses the ask timeout or memory runs out
        (void)sys_.tell(coordinator, msg("UnreserveAll", {}, batch->names));
        throw;
      }  // GCOVR_EXCL_STOP
    }
    if (fn == "fit_caps") {
      const ValueList& names = std::get<ValueList>(a.at(1).v);
      const ValueList& centres = std::get<ValueList>(a.at(2).v);
      Vec radii;
      if (a.at(3).is<Vec>()) {
        radii = a.at(3).as<Vec>();
      } else {
        for (const RuntimeValue& r : std::get<ValueList>(a.at(3).v)) radii.push_back(to_double(r));
      }
      const ValueList& withins = std::get<ValueList>(a.at(4).v);
      if (names.size() != centres.size() || names.size() != radii.size() || names.size() != withins.size()) {
        throw RuntimeError("`fit_caps` needs one centre, one radius and one list of spheres to lie in for each name: " +
                               std::to_string(names.size()) + " names, " + std::to_string(centres.size()) + " centres, " +
                               std::to_string(radii.size()) + " radii, " + std::to_string(withins.size()) + " lists",
                           span);
      }
      auto batch = std::make_shared<EntryBatch>();
      batch->centres.reserve(centres.size());
      for (const RuntimeValue& c : centres) batch->centres.push_back(position(space, c));
      for (const double radius : radii) {
        if (!(radius >= 0.0) || !std::isfinite(radius)) throw RuntimeError("a radius must be a finite number of 0 or more (0: a point)", span);
      }
      batch->radii = std::move(radii);
      auto spheres = std::make_shared<Names>();
      for (const RuntimeValue& within : withins) {
        const ValueList& one = std::get<ValueList>(within.v);
        if (one.empty()) throw RuntimeError("`fit_caps` fits each sphere within one sphere at least", span);
        for (const RuntimeValue& sphere : one) spheres->add(to_text(sphere));
        batch->of.ends.push_back(spheres->size());
      }
      batch->tags = tags_in(5);
      if (a.size() > 5 && batch->tags.size() != names.size()) {
        throw RuntimeError("`fit_caps` needs one list of tags for each name: " + std::to_string(names.size()) + " names, " +
                               std::to_string(batch->tags.size()) + " lists of tags",
                           span);
      }
      batch->names = names_in(1);
      batch->labels = reserve(batch->names);
      std::shared_ptr<const LabelLists> held;
      try {
        // Each sphere to lie in by its label: a name of the batch is reserved already.
        batch->of.all = batch_of<Labels>(sys_, coordinator, "LabelsOf", std::move(spheres))->all;
        held = batch_of<LabelLists>(sys_, router, "FitCaps", batch);
      } catch (...) {
        (void)request(sys_, coordinator, "UnreserveAll", {}, batch->names);
        throw;
      }
      // The names it found no place for let go; for the rest, the spheres each lies in by name.
      auto unplaced = std::make_shared<Names>();
      std::size_t at = 0;
      for (std::size_t i = 0; i < names.size(); ++i) {
        if (held->ends[i] == at) unplaced->add((*batch->names)[i]);
        at = held->ends[i];
      }
      if (unplaced->size() != 0) (void)request(sys_, coordinator, "UnreserveAll", {}, std::move(unplaced));
      auto asked = std::make_shared<Labels>();
      asked->all = held->all;
      const std::shared_ptr<const Names> all = batch_of<Names>(sys_, coordinator, "Names", std::move(asked));
      ValueList out;
      out.reserve(names.size());
      at = 0;
      for (std::size_t i = 0; i < names.size(); ++i) {
        ValueList one;
        one.reserve(held->ends[i] - at);
        for (; at < held->ends[i]; ++at) one.emplace_back(std::string((*all)[at]));
        out.emplace_back(std::move(one));
      }
      return out;
    }
    if (fn == "remove_all") {
      return request(sys_, router, "RemoveAll", {}, batch_of<Labels>(sys_, coordinator, "RemoveAll", names_in(1)));
    }
    if (fn == "insert_all") {
      const ValueList& names = std::get<ValueList>(a.at(1).v);
      const ValueList& positions = std::get<ValueList>(a.at(2).v);
      if (names.size() != positions.size()) {
        throw RuntimeError("`insert_all` needs one position for each name: " + std::to_string(names.size()) + " names, " +
                               std::to_string(positions.size()) + " positions",
                           span);
      }
      auto batch = std::make_shared<EntryBatch>();
      batch->centres.reserve(positions.size());
      for (const RuntimeValue& p : positions) batch->centres.push_back(position(space, p));
      batch->names = names_in(1);
      batch->labels = reserve(batch->names);
      try {
        return request(sys_, router, "InsertAll", {}, batch);
      } catch (...) {  // GCOVR_EXCL_START: after the reservation the router fails only when its reply misses the ask timeout or memory runs out
        (void)sys_.tell(coordinator, msg("UnreserveAll", {}, batch->names));
        throw;
      }  // GCOVR_EXCL_STOP
    }
    if (fn == "nearest_all") {
      ValueList qs;
      for (const RuntimeValue& q : std::get<ValueList>(a.at(1).v)) qs.emplace_back(position(space, q));
      const RuntimeValue reply = request(sys_, router, "NearestAll", {RuntimeValue(std::move(qs)), count(2, "the number of hits")});
      const auto& batch = opaque_as<BatchPayload>(reply).hits;
      std::vector<Hit> all;
      for (const auto& hits : batch) all.insert(all.end(), hits.begin(), hits.end());
      ValueList named = named_hits(space, all);
      ValueList out;
      out.reserve(batch.size());
      std::size_t at = 0;
      for (const auto& hits : batch) {
        const auto first = std::make_move_iterator(named.begin() + static_cast<std::ptrdiff_t>(at));
        ValueList one(first, first + static_cast<std::ptrdiff_t>(hits.size()));
        at += hits.size();
        out.emplace_back(std::move(one));
      }
      return out;
    }
    if (fn == "nearest_where" || fn == "exact_where") {
      return hits_of(request(sys_, router, fn == "nearest_where" ? "NearestWhere" : "ExactWhere",
                             {RuntimeValue(position(space, a.at(1))), count(2, "the number of hits"), a.at(3)}));
    }
    if (fn == "tag" || fn == "untag") {
      const RuntimeValue id = request(sys_, coordinator, "Find", {a.at(1)});
      if (to_int(id) < 0) return false;
      return request(sys_, router, fn == "tag" ? "Tag" : "Untag", {id, a.at(2)});
    }
    if (fn == "tags") return request(sys_, router, "Tags", {label(1)});
    if (fn == "cap_radius") return request(sys_, router, "CapRadius", {label(1)});
    if (fn == "set_radius") {
      const double radius = to_double(a.at(2));
      if (!(radius >= 0.0) || !std::isfinite(radius)) throw RuntimeError("a radius must be a finite number of 0 or more", span);
      const RuntimeValue id = request(sys_, coordinator, "Find", {a.at(1)});
      if (to_int(id) < 0) return false;
      return request(sys_, router, "SetRadius", {id, RuntimeValue(radius)});
    }
    if (fn == "cap_relation" || fn == "cap_gap" || fn == "cap_depth" || fn == "cap_lens") {
      const RuntimeValue r = request(sys_, router, "Relate", {label(1), label(2)});
      const ValueList& parts = std::get<ValueList>(r.v);
      if (fn == "cap_relation") return parts.at(4);
      return parts.at(fn == "cap_gap" ? 1 : fn == "cap_depth" ? 2 : 3);
    }
    if (fn == "caps_containing") return hits_of(request(sys_, router, "CapsContaining", {RuntimeValue(position(space, a.at(1)))}));
    if (fn == "caps_over" || fn == "caps_under" || fn == "caps_overlapping") {
      return hits_of(request(sys_, router, fn == "caps_over" ? "CapsOver" : fn == "caps_under" ? "CapsUnder" : "CapsOverlapping", {label(1)}));
    }
    if (fn == "caps_disjoint") return hits_of(request(sys_, router, "CapsDisjoint", {label(1), count(2, "the number of caps")}));
    if (fn == "neighbors") return names_of(request(sys_, router, "Neighbors", {label(1), count(2, "the layer")}));
    if (fn == "expand") {
      return hits_of(request(sys_, router, "Expand", {label(1), count(2, "the number of hops"), count(3, "the number of entries")}));
    }
    if (fn == "graph_path") return names_of(request(sys_, router, "GraphPath", {label(1), label(2), count(3, "the number of hops")}));
    if (fn == "insert_pair" || fn == "insert_circle") {
      // The points first (an unknown name is an error before anything is reserved), then the name.
      const std::size_t n = fn == "insert_pair" ? 4 : 5;
      std::vector<RuntimeValue> args{RuntimeValue(std::int64_t{0}), a.at(1)};
      for (std::size_t i = 2; i < n; ++i) args.push_back(label(i));
      args.push_back(a.size() > n ? a.at(n) : RuntimeValue(ValueList{}));
      const RuntimeValue id = request(sys_, coordinator, "Reserve", {a.at(1), RuntimeValue(Vec(manifold(space).dim, 0.0))});
      args[0] = id;
      try {
        return request(sys_, router, fn == "insert_pair" ? "InsertPair" : "InsertCircle", std::move(args));
      } catch (...) {
        (void)sys_.tell(coordinator, msg("Unreserve", {a.at(1)}));
        throw;
      }
    }
    if (fn == "insert_pairs" || fn == "insert_circles") {
      // Many pairs or circles in one message, in the order given; every one or none.
      const std::size_t n = fn == "insert_pairs" ? 4 : 5;
      const ValueList& names = std::get<ValueList>(a.at(1).v);
      for (std::size_t i = 2; i < n; ++i) {
        if (std::get<ValueList>(a.at(i).v).size() != names.size()) {
          throw RuntimeError("`" + fn + "` needs one point of each list for each name: " + std::to_string(names.size()) + " names, " +
                                 std::to_string(std::get<ValueList>(a.at(i).v).size()) + " points in a list",
                             span);
        }
      }
      auto batch = std::make_shared<EntryBatch>();
      batch->tags = tags_in(n);
      if (a.size() > n && batch->tags.size() != names.size()) {
        throw RuntimeError("`" + fn + "` needs a list of tags for each name: " + std::to_string(names.size()) + " names, " +
                               std::to_string(batch->tags.size()) + " lists of tags",
                           span);
      }
      // The points first (an unknown name is an error before anything is reserved), then the names.
      auto points = std::make_shared<Names>();
      for (std::size_t k = 0; k < names.size(); ++k) {
        for (std::size_t i = 2; i < n; ++i) points->add(to_text(std::get<ValueList>(a.at(i).v)[k]));
        batch->of.ends.push_back(points->size());
      }
      batch->of.all = batch_of<Labels>(sys_, coordinator, "LabelsOf", std::move(points))->all;
      batch->names = names_in(1);
      batch->labels = reserve(batch->names);
      try {
        return request(sys_, router, "InsertShapes", {}, batch);
      } catch (...) {
        (void)sys_.tell(coordinator, msg("UnreserveAll", {}, batch->names));
        throw;
      }
    }
    if (fn == "ends") return names_of(request(sys_, router, "Ends", {label(1)}));
    if (fn == "insert_edges" || fn == "remove_edges") {
      const ValueList& froms = std::get<ValueList>(a.at(1).v);
      const ValueList& tos = std::get<ValueList>(a.at(2).v);
      const ValueList& tags = std::get<ValueList>(a.at(3).v);
      if (tos.size() != froms.size() || tags.size() != froms.size()) {
        throw RuntimeError("`" + fn + "` needs one entry it goes to and one tag for each entry it comes from: " + std::to_string(froms.size()) +
                               " from, " + std::to_string(tos.size()) + " to, " + std::to_string(tags.size()) + " tags",
                           span);
      }
      // Every name is the space's (an error before anything changes); removing, a name it does
      // not hold has no edges.
      const bool insert = fn == "insert_edges";
      const std::size_t n = froms.size();
      auto ends = std::make_shared<Names>();
      ends->ends.reserve(2 * n);
      for (const RuntimeValue& from : froms) ends->add(to_text(from));
      for (const RuntimeValue& to : tos) ends->add(to_text(to));
      const std::shared_ptr<const Labels> labels = batch_of<Labels>(sys_, coordinator, insert ? "LabelsOf" : "FindAll", std::move(ends));
      auto edges = std::make_shared<EdgeBatch>();
      edges->froms.reserve(n);
      edges->tos.reserve(n);
      edges->tags.reserve(n);
      for (std::size_t i = 0; i < n; ++i) {
        if (labels->all[i] == kNoLabel || labels->all[n + i] == kNoLabel) continue;
        edges->froms.push_back(labels->all[i]);
        edges->tos.push_back(labels->all[n + i]);
        edges->tags.push_back(to_text(tags[i]));
      }
      return request(sys_, router, insert ? "InsertEdges" : "RemoveEdges", {}, std::move(edges));
    }
    if (fn == "edges_of" || fn == "edges_within") {
      RuntimeValue edges;
      if (fn == "edges_of") {
        edges = request(sys_, router, "EdgesOf", {label(1)});
      } else {
        // An end given as "" may be any; a tag that is an entry's name stands for it and all that lies in it.
        const auto end = [&](std::size_t i) { return to_text(a.at(i)).empty() ? RuntimeValue(std::int64_t{-1}) : label(i); };
        const RuntimeValue from = end(1);
        const RuntimeValue to = end(3);
        RuntimeValue tags{UnitV{}};
        if (!to_text(a.at(2)).empty()) {
          ValueList its{a.at(2)};
          const RuntimeValue id = request(sys_, coordinator, "Find", {a.at(2)});
          if (to_int(id) >= 0 && to_int(request(sys_, router, "Grade", {id})) > 0) {
            const RuntimeValue in = request(sys_, router, "Under", {id});
            ValueList labels;
            for (const Hit& hit : opaque_as<RoutePayload>(in).hits) labels.emplace_back(static_cast<std::int64_t>(hit.label));
            const RuntimeValue names = names_of(RuntimeValue(std::move(labels)));
            for (const RuntimeValue& name : std::get<ValueList>(names.v)) its.push_back(name);
          }
          tags = RuntimeValue(std::move(its));
        }
        edges = request(sys_, router, "EdgesWithin", {from, tags, to});
      }
      ValueList labels;
      for (const RuntimeValue& e : std::get<ValueList>(edges.v)) {
        labels.push_back(std::get<ValueList>(e.v).at(0));
        labels.push_back(std::get<ValueList>(e.v).at(2));
      }
      const RuntimeValue names = names_of(RuntimeValue(std::move(labels)));
      const ValueList& n = std::get<ValueList>(names.v);
      ValueList out;
      std::size_t k = 0;
      for (const RuntimeValue& e : std::get<ValueList>(edges.v)) {
        out.emplace_back(ValueList{n.at(k), std::get<ValueList>(e.v).at(1), n.at(k + 1)});
        k += 2;
      }
      return out;
    }
    if (fn == "edges_out" || fn == "edges_in") return names_of(request(sys_, router, fn == "edges_out" ? "EdgesOut" : "EdgesIn", {label(1), a.at(2)}));
    if (fn == "edge_count") return request(sys_, router, "EdgeCount", {});
    if (fn == "space_spans") return request(sys_, router, "Spans", {});
    if (fn == "grade") {  // 0 for a name the space does not hold
      const RuntimeValue id = request(sys_, coordinator, "Find", {a.at(1)});
      return to_int(id) < 0 ? RuntimeValue(std::int64_t{0}) : request(sys_, router, "Grade", {id});
    }
    if (fn == "meets") return names_of(request(sys_, router, "Meets", {label(1), a.at(2)}));
    if (fn == "over" || fn == "under") return hits_of(request(sys_, router, fn == "over" ? "Over" : "Under", {label(1)}));
    if (fn == "level_up") {
      const RuntimeValue up = request(sys_, router, "LevelUp", {label(1)});
      return std::get<ValueList>(names_of(RuntimeValue(ValueList{up})).v).at(0);
    }
    if (fn == "level_down") return names_of(request(sys_, router, "LevelDown", {label(1)}));
    if (fn == "nearest_grade") {
      return hits_of(request(sys_, router, "NearestGrade", {a.at(1), RuntimeValue(position(space, a.at(2))), count(3, "the number of hits")}));
    }
    if (fn == "nearest_across") {
      return hits_of(request(sys_, router, "NearestAcross", {RuntimeValue(position(space, a.at(1))), a.at(2), a.at(3), count(4, "the number of hits")}));
    }
    if (fn == "space_bytes") return to_int(request(sys_, router, "Bytes")) + to_int(request(sys_, coordinator, "Bytes"));
    if (fn == "save") {
      const std::string& path = to_text(a.at(1));
      try {
        const RuntimeValue plan_reply = request(sys_, router, "SaveIndex", {a.at(1)});
        const ValueList& plan = std::get<ValueList>(plan_reply.v);
        const std::string& file = to_text(plan.at(0));
        const bool whole = plan.at(1).as<bool>();
        std::int64_t written = to_int(plan.at(3));
        written += to_int(request(sys_, coordinator, "SaveNames", {plan.at(0), plan.at(1)}));
        spacefile::Writer w;
        spacefile::Out commit;
        commit.u64(static_cast<std::uint64_t>(to_int(plan.at(2))));
        if (!w.open(file, false) || !w.record(spacefile::kCommit, commit) || !w.close(true)) return result_err(w.why());
        written += static_cast<std::int64_t>(w.written());
        if (whole) {
          errno = 0;
          if (std::rename(file.c_str(), path.c_str()) != 0) return result_err(os_error("cannot rename " + file + " to " + path));
        }
        struct stat st {};
        errno = 0;
        if (::stat(path.c_str(), &st) != 0) return result_err(os_error("cannot look at " + path));
        (void)request(sys_, router, "Saved", {a.at(1), RuntimeValue(static_cast<std::int64_t>(st.st_size)), plan.at(2)});
        return result_ok(RuntimeValue(written));
      } catch (const std::exception& e) {
        return result_err(e.what());
      }
    }
    if (fn == "renew") {
      (void)request(sys_, coordinator, "Renew");
      (void)request(sys_, router, "Renew");
      return UnitV{};
    }
    if (fn == "save_bytes") {
      // The router's part (the header, the settings and the index), then the names' part, then
      // a COMMIT whose token comes from the bytes: the same space gives the same bytes.
      RuntimeValue index_part;
      RuntimeValue names_part;
      try {
        index_part = request(sys_, router, "SaveIndexBytes");
        names_part = request(sys_, coordinator, "SaveNamesBytes");
      } catch (const std::exception& e) {  // GCOVR_EXCL_LINE: only a record longer than 64 MiB fails in memory
        throw RuntimeError(e.what(), span);  // GCOVR_EXCL_LINE
      }
      std::vector<std::uint8_t> out = std::move(std::get<BytesV>(index_part.v).data);
      const std::vector<std::uint8_t>& names = std::get<BytesV>(names_part.v).data;
      out.insert(out.end(), names.begin(), names.end());
      spacefile::Out commit;
      commit.u64(Rng::mix(spacefile::crc32(out.data(), out.size()), out.size()) & 0x7FFFFFFFFFFFFFFFull);
      spacefile::Writer w;
      w.open_memory(false);
      (void)w.record(spacefile::kCommit, commit);
      const std::vector<std::uint8_t> tail = w.take();
      out.insert(out.end(), tail.begin(), tail.end());
      return BytesV{std::move(out)};
    }
    if (fn != "load" && fn != "load_bytes") throw RuntimeError("there is no built-in `" + fn + "`", span);
    const bool bytes = fn == "load_bytes";
    try {
      const RuntimeValue from = bytes && !a.at(1).is<BytesV>() ? RuntimeValue(BytesV{to_bytes(a.at(1))}) : a.at(1);
      const RuntimeValue got_reply = request(sys_, router, bytes ? "LoadIndexBytes" : "LoadIndex", {from});
      const ValueList& got = std::get<ValueList>(got_reply.v);
      try {
        (void)request(sys_, coordinator, bytes ? "LoadNamesBytes" : "LoadNames", {from, got.at(0), got.at(1), got.at(2)});
      } catch (const std::exception& e) {
        (void)request(sys_, router, "Unload", {});  // all or nothing: the index goes too
        return result_err(e.what());
      }
      return result_ok(got.at(1));
    } catch (const std::exception& e) {
      return result_err(e.what());
    }
  }

  // The built-ins of std:grammar (include/conforma/grammar.hpp). A grammar's groups of words are split by fused
  // kernels on the program's math backend.
  RuntimeValue grammar_builtin(const std::string& fn, const Args& a, Span) {
    const math::Backend* const backend = shared_.math;
    const auto bytes_of = [](const std::string& s) { return RuntimeValue(BytesV{std::vector<std::uint8_t>(s.begin(), s.end())}); };
    const auto loaded = [&a]() -> const grammar::Grammar* { return grammar::installed(to_text(a.at(0))); };
    const auto none = [&a]() { return result_err("no grammar is loaded under the name `" + to_text(a.at(0)) + "`"); };
    if (fn == "grammar_learn" || fn == "grammar_scores") {
      std::string why;
      const std::vector<grammar::Sentence> bank = grammar::read_conllu(to_text(a.at(fn == "grammar_learn" ? 0 : 1)), why);
      if (!why.empty()) return result_err(why);
      if (fn == "grammar_scores") {
        const grammar::Grammar* g = loaded();
        if (g == nullptr) return none();
        return result_ok(bytes_of(grammar::pack_scores(g->evaluate(bank))));
      }
      try {
        grammar::Options options;
        options.backend = backend;
        return result_ok(bytes_of(grammar::Grammar::train(bank, options, to_text(a.at(1))).save()));
      } catch (const std::exception& e) {
        return result_err(e.what());
      }
    }
    if (fn == "grammar_load") {
      const std::vector<std::uint8_t> data = to_bytes(a.at(1));
      const std::string why = grammar::install(to_text(a.at(0)), std::string_view(reinterpret_cast<const char*>(data.data()), data.size()));
      return why.empty() ? result_ok() : result_err(why);
    }
    const grammar::Grammar* g = loaded();
    if (g == nullptr) return none();
    if (fn == "grammar_read") return result_ok(bytes_of(grammar::pack_sentences(g->read(to_text(a.at(1))))));
    ValueList names;
    for (const std::string& n : fn == "grammar_tags" ? g->upos_tags() : g->relations()) names.push_back(RuntimeValue(n));
    return result_ok(RuntimeValue(std::move(names)));
  }

  // The built-ins of std:links (include/conforma/links.hpp): grammars written as rules, compiled from a dictionary's files.
  RuntimeValue links_builtin(const std::string& fn, const Args& a, Span) {
    const auto bytes_of = [](const std::string& s) { return RuntimeValue(BytesV{std::vector<std::uint8_t>(s.begin(), s.end())}); };
    if (fn == "links_compile") {
      std::map<std::string, std::string> files;
      const auto& entries = a.at(0).as<MapV>().entries;
      const ValueList keys = entries.keys();
      const ValueList texts = entries.values();
      for (std::size_t i = 0; i < keys.size(); ++i) files[to_text(keys[i])] = to_text(texts[i]);
      try {
        return result_ok(bytes_of(links::Grammar::compile(files, to_text(a.at(1))).save()));
      } catch (const std::exception& e) {
        return result_err(e.what());
      }
    }
    if (fn == "links_load") {
      const std::vector<std::uint8_t> data = to_bytes(a.at(1));
      const std::string why = links::install(to_text(a.at(0)), std::string_view(reinterpret_cast<const char*>(data.data()), data.size()));
      return why.empty() ? result_ok() : result_err(why);
    }
    const links::Grammar* g = links::installed(to_text(a.at(0)));
    if (g == nullptr) return result_err("no link grammar is loaded under the name `" + to_text(a.at(0)) + "`");
    if (fn == "links_acceptable") {
      const ValueList& as = a.at(2).as<ValueList>();
      const ValueList& bs = a.at(3).as<ValueList>();
      const ValueList& ls = a.at(4).as<ValueList>();
      if (bs.size() != as.size() || ls.size() != as.size()) return result_err("`links_acceptable` needs two ends and a name for each link");
      std::vector<std::pair<int, int>> ends;
      std::vector<std::string> labels;
      for (std::size_t i = 0; i < as.size(); ++i) {
        ends.emplace_back(static_cast<int>(to_int(as[i])), static_cast<int>(to_int(bs[i])));
        labels.push_back(to_text(ls[i]));
      }
      return result_ok(RuntimeValue(g->acceptable(static_cast<int>(to_int(a.at(1))), ends, labels)));
    }
    if (fn == "links_sentences") return result_ok(bytes_of(links::pack_tokens(g->sentences(to_text(a.at(1))))));
    if (fn == "links_dictionary") return result_ok(bytes_of(g->dictionary()));
    if (fn == "links_class") return result_ok(RuntimeValue(g->class_of(to_text(a.at(1)))));
    ValueList names;
    for (const std::string& n : fn == "links_entries" ? g->entries_of(to_text(a.at(1))) : g->link_names()) names.push_back(RuntimeValue(n));
    return result_ok(RuntimeValue(std::move(names)));
  }

  /// The built-ins of spaces that take one entry, a point or the field; space_basis_call has the others.
  RuntimeValue space_call(const std::string& fn, const Args& a, Span span) {
    // exact geometry of the manifold: local, the manifold never changes
    if (fn == "point") return PointV{to_text(a.at(0)), position(to_text(a.at(0)), a.at(1))};
    if (fn == "dist") {
      const PointV& p = same_space(a.at(0), a.at(1));
      return manifold(p.space).geodesic(p.v, point(a[1]).v);
    }
    if (fn == "angle") {
      const PointV& p = same_space(a.at(0), a.at(1));
      return AngleV{manifold(p.space).angle(p.v, point(a[1]).v)};
    }
    if (fn == "recall") {
      const ValueList& found = std::get<ValueList>(a.at(0).v);
      const ValueList& truth = std::get<ValueList>(a.at(1).v);
      if (truth.empty()) return 1.0;
      std::set<Label> labels;
      for (const RuntimeValue& h : found) labels.insert(h.as<HitV>().label);
      std::size_t hit = 0;
      for (const RuntimeValue& h : truth) hit += labels.count(h.as<HitV>().label);
      return static_cast<double>(hit) / static_cast<double>(truth.size());
    }

    // the conformal field: owned by the coordinator
    if (fn == "omega") {
      const PointV& p = point(a.at(0));
      return request(sys_, coordinator_of(p.space), "Omega", {RuntimeValue(p.v)});
    }
    if (fn == "cdist" || fn == "pathdist") {
      const PointV& p = same_space(a.at(0), a.at(1));
      std::vector<RuntimeValue> args = {RuntimeValue(p.v), RuntimeValue(point(a[1]).v)};
      if (fn == "pathdist") args.push_back(a.at(2));
      return request(sys_, coordinator_of(p.space), fn == "cdist" ? "Cdist" : "PathDist", std::move(args));
    }

    // the first argument is the space's name
    if (space_basis(fn, a.size())) return space_basis_call(fn, a, span);
    const std::string& space = to_text(a.at(0));
    const ActorId coordinator = coordinator_of(space);
    const ActorId router = router_of(space);
    if (fn == "insert") {
      const Vec v = position(space, a.at(2));
      const RuntimeValue label = request(sys_, coordinator, "Reserve", {a.at(1), RuntimeValue(v)});
      try {
        return request(sys_, router, "Insert", {label, RuntimeValue(v), a.at(1)});
      } catch (...) {  // GCOVR_EXCL_START: the router fails after the reservation only when memory runs out
        (void)sys_.tell(coordinator, msg("Unreserve", {a.at(1)}));
        throw;
      }  // GCOVR_EXCL_STOP
    }
    if (fn == "update") {
      const Vec v = position(space, a.at(2));
      const RuntimeValue label = request(sys_, coordinator, "Moved", {a.at(1), RuntimeValue(v)});
      if (to_int(label) < 0) return false;
      return request(sys_, router, "Update", {label, RuntimeValue(v)});
    }
    if (fn == "remove") {
      const RuntimeValue label = request(sys_, coordinator, "Remove", {a.at(1)});
      if (to_int(label) < 0) return false;
      return request(sys_, router, "Remove", {label});
    }
    if (fn == "lookup" || fn == "layer") {
      const RuntimeValue label = request(sys_, coordinator, "Label", {a.at(1)});
      if (fn == "layer") return request(sys_, router, "Level", {label});
      return PointV{space, to_vec(request(sys_, router, "Vector", {label}))};
    }
    if (fn == "anchor") return request(sys_, coordinator, "Anchor", {RuntimeValue(position(space, a.at(1))), a.at(2), a.at(3)});
    if (fn == "set_anchor") return request(sys_, coordinator, "SetAnchor", {a.at(1), a.at(2), a.at(3)});
    if (fn == "zoom") return request(sys_, coordinator, "Zoom", {a.at(1)});
    if (fn == "adapt") return request(sys_, coordinator, "Adapt", {RuntimeValue(position(space, a.at(1))), a.at(2), a.at(3)});
    if (fn == "size") return request(sys_, coordinator, "Size");
    if (fn == "embed") return PointV{space, to_vec(request(sys_, coordinator, "Embed", {a.at(1)}))};
    if (fn == "layers") return request(sys_, router, "Layers");
    return request(sys_, router, fn == "repair" ? "Repair" : "Compact");
  }

  /// Calls a built-in of a part of the runtime (native::Parts).
  RuntimeValue of_part(BuiltIn operation, const std::string& fn, const Args& a, Span span) {
    if (operation == nullptr) throw std::runtime_error("the program was built without the part of the runtime that has `" + fn + "`");
    return (this->*operation)(fn, a, span);
  }

  RuntimeValue builtin(const std::string& called, const Args& a, Span span) {
    // As a view, a comparison with a name of another length is one of two numbers, with no call.
    const std::string_view fn(called);
    const auto num = [&a](std::size_t i) { return to_double(a.at(i)); };
    // Atomic<Int> and Atomic<U64>: each operation one atomic instruction on the cell every copy
    // shares, as the compiled program does it (cf::Atomic).
    // ParMap, ParSet and ParIndex: the operations are methods, settled by the checker as
    // `ParMap.put` and the like.
    if (fn == "par_map" || fn == "par_set" || (fn.size() > 4 && fn.compare(0, 3, "Par") == 0 && fn.find('.') != std::string::npos)) {
      return of_part(shared_.parts.boxed_maps, called, a, span);
    }
    if (fn == "atomic") {
      const bool is_unsigned = a.at(0).is<std::uint64_t>();
      return OpaqueV{std::make_shared<const AtomicCell>(static_cast<std::uint64_t>(to_int(a.at(0))), is_unsigned)};
    }
    if (a.size() != 0 && (fn == "load" || fn == "store" || fn == "exchange" || fn == "fetch_add" || fn == "fetch_sub" ||
                          fn == "compare_exchange")) {
      if (const AtomicCell* cell = atomic_cell(a[0])) return atomic_op(*cell, called, a);
    }
    // abs, sqrt, exp, acos or asin of a Vec handed over as a value: each item, one kernel.
    if (a.size() == 1 && std::holds_alternative<std::vector<double>>(a[0].v)) {
      if (const std::uint8_t op = fuse::elementwise(called); op != 0) {
        fuse::Kernel k;
        k.name = called;
        k.span = span;
        k.shape = CONFORMA_MATH_MAP;
        k.gives = fuse::Gives::Vec;
        k.leaves = {fuse::Leaf::Vector};
        k.code = {CONFORMA_MATH_INPUT, 0, op};
        return run_kernel(k, {&a[0]}, shared_.math);
      }
    }
    if (fn.size() > 3 && fn.compare(0, 3, "ga_") == 0) return of_part(shared_.parts.algebra, called, a, span);
    // math
    if (fn == "sqrt") return std::sqrt(num(0));
    if (fn == "sin") return std::sin(num(0));
    if (fn == "cos") return std::cos(num(0));
    if (fn == "tan") return std::tan(num(0));
    if (fn == "asin") return std::asin(num(0));
    if (fn == "acos") return std::acos(num(0));
    if (fn == "atan") return std::atan(num(0));
    if (fn == "exp") return std::exp(num(0));
    if (fn == "log") return std::log(num(0));
    if (fn == "log2") return std::log2(num(0));
    if (fn == "log10") return std::log10(num(0));
    if (fn == "atan2") return std::atan2(num(0), num(1));
    if (fn == "hypot") return std::hypot(num(0), num(1));
    if (fn == "fmod") return std::fmod(num(0), num(1));
    if (fn == "is_finite") return static_cast<bool>(std::isfinite(num(0)));
    if (fn == "is_nan") return static_cast<bool>(std::isnan(num(0)));
    if (fn == "mantissa") return float_mantissa(num(0));
    if (fn == "exponent") return float_exponent(num(0));
    if (fn == "ldexp") return float_scaled(num(0), to_int(a.at(1)));
    if (fn == "float_bits") return float_bits(num(0));
    if (fn == "float_from_bits") return float_from_bits(static_cast<std::uint64_t>(to_int(a.at(0))));
    if (fn == "count_ones" || fn == "leading_zeros" || fn == "trailing_zeros" || fn == "rotate_left" || fn == "rotate_right") {
      // The last argument is the width and sign of the integer, as `Wrap` takes it (Int: -64).
      const int code = static_cast<int>(to_int(a.at(a.size() - 1)));
      const int width = code < 0 ? -code : code;
      if (width == 128) {
        const uint128 x = to_wide(a.at(0));
        const auto low = static_cast<std::uint64_t>(x);
        const auto high = static_cast<std::uint64_t>(x >> 64);
        if (fn == "count_ones") return static_cast<std::int64_t>(std::popcount(low) + std::popcount(high));
        if (fn == "leading_zeros") return static_cast<std::int64_t>(high != 0 ? std::countl_zero(high) : 64 + std::countl_zero(low));
        if (fn == "trailing_zeros") return static_cast<std::int64_t>(low != 0 ? std::countr_zero(low) : 64 + std::countr_zero(high));
        const std::int64_t places = to_int(a.at(1)) % 128;
        int left = static_cast<int>(places < 0 ? places + 128 : places);
        if (fn == "rotate_right") left = (128 - left) % 128;
        const uint128 turned = left == 0 ? x : (x << left) | (x >> (128 - left));
        return wrap_int(RuntimeValue(U128V{turned}), code);
      }
      const std::uint64_t mask = width >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << width) - 1;
      const std::uint64_t x = static_cast<std::uint64_t>(to_int(a.at(0))) & mask;
      if (fn == "count_ones") return static_cast<std::int64_t>(std::popcount(x));
      if (fn == "leading_zeros") return static_cast<std::int64_t>(std::countl_zero(x) - (64 - width));
      if (fn == "trailing_zeros") return static_cast<std::int64_t>(x == 0 ? width : std::countr_zero(x));
      const std::int64_t places = to_int(a.at(1)) % width;
      int left = static_cast<int>(places < 0 ? places + width : places);
      if (fn == "rotate_right") left = (width - left) % width;
      const std::uint64_t turned = left == 0 ? x : ((x << left) | (x >> (width - left))) & mask;
      return wrap_int(RuntimeValue(turned), code);
    }
    if (fn == "abs") {
      if (const auto* i = std::get_if<std::int64_t>(&a.at(0).v)) return *i < 0 ? static_cast<std::int64_t>(0 - static_cast<std::uint64_t>(*i)) : *i;
      return std::fabs(num(0));
    }
    if (fn == "round") {
      if (a.size() < 2) return to_int(RuntimeValue(std::round(num(0))));
      const double scale = std::pow(10.0, static_cast<double>(std::clamp<std::int64_t>(to_int(a[1]), 0, 15)));
      const double rounded = std::round(num(0) * scale) / scale;
      return rounded == 0.0 ? 0.0 : rounded;  // no "-0"
    }
    if (fn == "floor") return to_int(RuntimeValue(std::floor(num(0))));
    if (fn == "ceil") return to_int(RuntimeValue(std::ceil(num(0))));
    if (fn == "min" || fn == "max") {
      if (a.at(0).is<std::int64_t>() && a.at(1).is<std::int64_t>()) {  // exact: not through doubles
        const std::int64_t x = a[0].as<std::int64_t>();
        const std::int64_t y = a[1].as<std::int64_t>();
        return (fn == "min" ? x <= y : x >= y) ? x : y;
      }
      if (a.at(0).is<std::uint64_t>() && a.at(1).is<std::uint64_t>()) {
        const std::uint64_t x = a[0].as<std::uint64_t>();
        const std::uint64_t y = a[1].as<std::uint64_t>();
        return (fn == "min" ? x <= y : x >= y) ? x : y;
      }
      if (is_wide(a.at(0)) || is_wide(a.at(1))) {
        const bool first = wide_binary(fn == "min" ? "<=" : ">=", a[0], a[1]).as<bool>();
        return first ? a[0] : a[1];
      }
      const bool first = fn == "min" ? num(0) <= num(1) : num(0) >= num(1);
      return first ? num(0) : num(1);
    }
    if (fn == "pow") return std::pow(num(0), num(1));
    if (fn == "int") {
      if (const auto* d = std::get_if<DurationV>(&a.at(0).v)) return to_int(RuntimeValue(std::round(d->seconds * 1e9)));  // nanoseconds
      if (a.at(0).is<AngleV>()) return to_int(RuntimeValue(num(0)));
      return to_int(a.at(0));
    }
    if (fn == "float") return num(0);
    if (fn == "f32") return f32_rounded(num(0));
    if (fn == "f32_bits") return static_cast<std::int64_t>(f32_bits(num(0)));
    if (fn == "f32_from_bits") return f32_from_bits(static_cast<std::uint32_t>(to_int(a.at(0))));
    if (fn == "deg") return a.at(0).is<AngleV>() ? a[0] : RuntimeValue(AngleV{num(0) * 0.017453292519943295769});
    if (fn == "rad") return AngleV{num(0)};
    if (fn == "str") return a.size() == 2 ? RuntimeValue(float_text(num(0), to_int(a[1]))) : RuntimeValue(a.at(0).to_string());
    if (fn == "fixed") return fixed_text(num(0), to_int(a.at(1)));
    if (fn == "shortest") return shortest_text(num(0));
    if (fn == "parse_float") {
      RecordV out;
      out.type = option_type();
      double value = 0.0;
      if (parse_float_text(a.at(0).as<std::string>(), value)) {
        out.tag = 1;
        out.fields.emplace_back(value);
      }
      return out;
    }
    if (fn == "len") return length(a.at(0));
    if (fn == "dot" || fn == "norm" || fn == "dot_accurate" || fn == "norm_accurate" || fn == "matvec" || fn == "dots" ||
        fn == "distances") {
      // The fused kernel of the call, on the values it is handed.
      fuse::Kernel k;
      if (!fuse::leaf_call(called, a.size(), span, k)) throw std::runtime_error("`" + called + "` was called with the wrong number of arguments");
      std::vector<const RuntimeValue*> leaves;
      for (std::size_t i = 0; i < a.size(); ++i) leaves.push_back(&a[i]);
      return run_kernel(k, leaves, shared_.math);
    }
    if (fn == "normalize") return normalize(to_vec(a.at(0)));
    if (fn == "push") {
      if (const auto* v = std::get_if<std::vector<double>>(&a.at(0).v)) {
        Vec out = *v;
        out.push_back(num(1));
        return out;
      }
      if (const auto* bytes = std::get_if<BytesV>(&a.at(0).v)) {
        BytesV out = *bytes;
        out.data.push_back(static_cast<std::uint8_t>(to_int(a.at(1))));
        return out;
      }
      ValueList out = a.at(0).as<ValueList>();
      out.push_back(a.at(1));
      return out;
    }

    // Option and Result
    if (fn == "is_some" || fn == "is_err") return to_record(a.at(0), "an Option or a Result").tag == 1;
    if (fn == "is_none" || fn == "is_ok") return to_record(a.at(0), "an Option or a Result").tag == 0;
    if (fn == "unwrap" || fn == "unwrap_or") {
      const RecordV& r = to_record(a.at(0), "an Option or a Result");
      const bool is_option = r.type == option_type();
      if (r.tag == (is_option ? 1u : 0u)) return r.fields.empty() ? RuntimeValue(UnitV{}) : r.fields[0];
      if (fn == "unwrap_or") return a.at(1);
      throw std::runtime_error(is_option ? "unwrap of None" : "unwrap of " + a[0].to_string());
    }

    // maps
    if (fn == "has") return a.at(0).as<MapV>().entries.find(a.at(1)) != nullptr;
    if (fn == "get") {
      const RuntimeValue* found = a.at(0).as<MapV>().entries.find(a.at(1));
      RecordV out;
      out.type = option_type();
      if (found != nullptr) {
        out.tag = 1;
        out.fields.push_back(*found);
      }
      return out;
    }
    if (fn == "keys") return ValueList(a.at(0).as<MapV>().entries.keys());
    if (fn == "values") return ValueList(a.at(0).as<MapV>().entries.values());
    if (fn == "$bytes") return BytesV{to_bytes(a.at(0))};
    if (fn == "$vec") return to_vec(a.at(0));

    // bytes, text, slices
    if (fn == "grammar_learn" || fn == "grammar_load" || fn == "grammar_read" || fn == "grammar_scores" || fn == "grammar_relations" ||
        fn == "grammar_tags") {
      return of_part(shared_.parts.grammars, called, a, span);
    }
    if (fn == "links_compile" || fn == "links_load" || fn == "links_names" || fn == "links_entries" || fn == "links_sentences" ||
        fn == "links_acceptable" || fn == "links_dictionary" || fn == "links_class") {
      return of_part(shared_.parts.links, called, a, span);
    }
    if (fn == "bytes") {
      const std::string& text = to_text(a.at(0));
      return BytesV{std::vector<std::uint8_t>(text.begin(), text.end())};
    }
    if (fn == "text") {
      const std::vector<std::uint8_t> data = to_bytes(a.at(0));
      return std::string(data.begin(), data.end());
    }
    if (fn == "slice") {
      std::size_t from = 0;
      if (const auto* text = std::get_if<std::string>(&a.at(0).v)) {
        const std::size_t count = slice_bounds(a, text->size(), from);
        return text->substr(from, count);
      }
      if (const auto* bytes = std::get_if<BytesV>(&a.at(0).v)) {
        const std::size_t count = slice_bounds(a, bytes->data.size(), from);
        const auto first = bytes->data.begin() + static_cast<std::ptrdiff_t>(from);
        return BytesV{std::vector<std::uint8_t>(first, first + static_cast<std::ptrdiff_t>(count))};
      }
      if (const auto* numbers = std::get_if<std::vector<double>>(&a.at(0).v)) {
        const std::size_t count = slice_bounds(a, numbers->size(), from);
        const auto first = numbers->begin() + static_cast<std::ptrdiff_t>(from);
        return Vec(first, first + static_cast<std::ptrdiff_t>(count));
      }
      const ValueList& list = a.at(0).as<ValueList>();
      const std::size_t count = slice_bounds(a, list.size(), from);
      const auto first = list.begin() + static_cast<std::ptrdiff_t>(from);
      return ValueList(first, first + static_cast<std::ptrdiff_t>(count));
    }
    if (fn == "print") {
      std::string line;
      for (std::size_t i = 0; i < a.size(); ++i) line += (i == 0 ? "" : " ") + a[i].to_string();
      if (shared_.trace) trace_event(sys_, "print", client_, line);
      (void)sys_.tell(ActorId{kConsole, "main"}, msg("Print", {RuntimeValue(std::move(line))}));
      return UnitV{};
    }
    // the program's arguments and what `main` returns
    if (fn == "args") {
      ValueList out;
      for (const std::string& arg : shared_.args) out.push_back(RuntimeValue(arg));
      return out;
    }
    if (fn == "$exit") {
      const RuntimeValue& result = a.at(0);
      if (const RecordV* record = std::get_if<RecordV>(&result.v)) {  // Result<Unit, String>
        if (record->tag == 1) {
          shared_.exit_status = 1;
          shared_.exit_failed = true;
          shared_.exit_error = to_text(record->fields.at(0));
        }
        return UnitV{};
      }
      const std::int64_t status = to_int(result);
      if (status < 0 || status > 255) {
        throw RuntimeError("`main` returned " + std::to_string(status) + ": an exit status is 0 .. 255", span);
      }
      shared_.exit_status = static_cast<int>(status);
      return UnitV{};
    }

    // files and the standard streams
    if (fn == "open" || fn == "create" || fn == "open_append") {
      auto handle = std::make_shared<FileHandle>();
      handle->path = to_text(a.at(0));
      handle->reads = fn == "open";
      handle->writes = !handle->reads;
      errno = 0;
      handle->file = std::fopen(handle->path.c_str(), fn == "open" ? "rb" : fn == "create" ? "wb" : "ab");
      if (handle->file == nullptr) return result_err(os_error("cannot " + std::string(fn == "create" ? "create " : "open ") + handle->path));
      return result_ok(OpaqueV{std::move(handle)});
    }
    if (fn == "stdin" || fn == "stdout" || fn == "stderr") {
      auto handle = std::make_shared<FileHandle>();
      handle->path = called;
      handle->kind = fn == "stdin" ? FileHandle::Kind::Stdin : fn == "stdout" ? FileHandle::Kind::Stdout : FileHandle::Kind::Stderr;
      handle->file = fn == "stdin" ? stdin : fn == "stdout" ? stdout : stderr;
      handle->reads = fn == "stdin";
      handle->writes = !handle->reads;
      return OpaqueV{std::move(handle)};
    }
    if (fn == "read") {
      const FileHandle& f = to_file(a.at(0));
      const std::int64_t most = to_int(a.at(1));
      if (most < 1 || most > (std::int64_t{1} << 30)) {
        throw RuntimeError("`read` takes between 1 and 1073741824 bytes at a time, not " + std::to_string(most), span);
      }
      if (std::string why = unusable(f, true); !why.empty()) return result_err(std::move(why));
      if (f.kind == FileHandle::Kind::Stdin) flush_console();  // a prompt or an answer is out before the program waits
      BytesV out;
      out.data.resize(static_cast<std::size_t>(most));
      errno = 0;
      const std::size_t got = std::fread(out.data.data(), 1, out.data.size(), f.file);
      if (got < out.data.size() && std::ferror(f.file) != 0) {
        const std::string why = os_error("cannot read " + f.path);
        std::clearerr(f.file);
        return result_err(why);
      }
      out.data.resize(got);
      return result_ok(std::move(out));
    }
    if (fn == "read_line") {
      const FileHandle& f = to_file(a.at(0));
      if (std::string why = unusable(f, true); !why.empty()) return result_err(std::move(why));
      if (f.kind == FileHandle::Kind::Stdin) flush_console();  // a prompt or an answer is out before the program waits
      std::string line;
      bool any = false;
      errno = 0;
      for (int c = std::getc(f.file); c != EOF; c = std::getc(f.file)) {
        any = true;
        if (c == '\n') break;
        line.push_back(static_cast<char>(c));
      }
      if (std::ferror(f.file) != 0) {
        const std::string why = os_error("cannot read " + f.path);
        std::clearerr(f.file);
        return result_err(why);
      }
      RecordV option;
      option.type = option_type();
      if (any) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        option.tag = 1;
        option.fields.push_back(RuntimeValue(std::move(line)));
      }
      return result_ok(std::move(option));
    }
    if (fn == "write") {
      const FileHandle& f = to_file(a.at(0));
      if (std::string why = unusable(f, false); !why.empty()) return result_err(std::move(why));
      std::vector<std::uint8_t> copied;
      std::string_view data;
      if (const std::string* text = std::get_if<std::string>(&a.at(1).v)) {
        data = *text;
      } else if (const BytesV* bytes = std::get_if<BytesV>(&a.at(1).v)) {
        data = std::string_view(reinterpret_cast<const char*>(bytes->data.data()), bytes->data.size());
      } else {
        copied = to_bytes(a.at(1));
        data = std::string_view(reinterpret_cast<const char*>(copied.data()), copied.size());
      }
      if (f.kind == FileHandle::Kind::Stdout) {  // through the console, so writes and prints keep their order
        (void)sys_.tell(ActorId{kConsole, "main"}, msg("Write", {RuntimeValue(std::string(data))}));
        return result_ok();
      }
      errno = 0;
      if (std::fwrite(data.data(), 1, data.size(), f.file) != data.size()) {
        const std::string why = os_error("cannot write " + f.path);
        std::clearerr(f.file);
        return result_err(why);
      }
      return result_ok();
    }
    if (fn == "flush" || fn == "close" || fn == "sync") {
      const FileHandle& f = to_file(a.at(0));
      if (f.file == nullptr) return fn == "close" ? result_ok() : result_err("the file " + f.path + " is closed");
      if (f.kind == FileHandle::Kind::Stdout && fn == "flush") {  // what was printed and written before is handed over
        flush_console();
        return result_ok();
      }
      if (f.kind == FileHandle::Kind::Stdin || f.kind == FileHandle::Kind::Stdout) return result_ok();
      errno = 0;
      if (fn == "sync" && f.kind == FileHandle::Kind::Disk) {  // what was written is on the device when this returns
        if (std::fflush(f.file) != 0 || ::fsync(fileno(f.file)) != 0) return result_err(os_error("cannot write " + f.path));
        return result_ok();
      }
      if (fn == "flush" || f.kind == FileHandle::Kind::Stderr) {
        return std::fflush(f.file) == 0 ? result_ok() : result_err(os_error("cannot write " + f.path));
      }
      std::FILE* const file = f.file;
      f.file = nullptr;
      return std::fclose(file) == 0 ? result_ok() : result_err(os_error("cannot finish writing " + f.path));
    }
    if (fn == "seek" || fn == "position") {
      const FileHandle& f = to_file(a.at(0));
      if (f.file == nullptr) return result_err("the file " + f.path + " is closed");
      if (f.kind != FileHandle::Kind::Disk) return result_err(f.path + " is a stream: it has no positions");
      errno = 0;
      if (fn == "position") {
        const off_t at = ftello(f.file);
        return at >= 0 ? result_ok(RuntimeValue(static_cast<std::int64_t>(at))) : result_err(os_error("cannot tell the position in " + f.path));
      }
      const std::int64_t to = to_int(a.at(1));
      if (to < 0) return result_err("a position is 0 or more, not " + std::to_string(to));
      return fseeko(f.file, static_cast<off_t>(to), SEEK_SET) == 0 ? result_ok() : result_err(os_error("cannot move in " + f.path));
    }
    if (fn == "remove_file") {
      const std::string path = to_text(a.at(0));
      errno = 0;
      return ::unlink(path.c_str()) == 0 ? result_ok() : result_err(os_error("cannot remove " + path));
    }
    if (fn == "rename_file") {  // within one file system the new name appears in one step: readers see the old file or the new one
      const std::string from = to_text(a.at(0));
      const std::string to = to_text(a.at(1));
      errno = 0;
      return std::rename(from.c_str(), to.c_str()) == 0 ? result_ok() : result_err(os_error("cannot rename " + from + " to " + to));
    }
    if (fn == "file_exists" || fn == "file_size") {
      const std::string path = to_text(a.at(0));
      struct stat info {};
      errno = 0;
      const bool found = ::stat(path.c_str(), &info) == 0;
      if (fn == "file_exists") return found;
      if (!found) return result_err(os_error("cannot look at " + path));
      return result_ok(RuntimeValue(static_cast<std::int64_t>(info.st_size)));
    }

    // directories: what is in one, in the order of the bytes of the names, so that every
    // machine lists it alike
    if (fn == "list_dir") {
      const std::string path = to_text(a.at(0));
      errno = 0;
      DIR* const dir = ::opendir(path.c_str());
      if (dir == nullptr) return result_err(os_error("cannot read the directory " + path));
      std::vector<std::string> names;
      int failed = 0;
      while (true) {
        errno = 0;
        const dirent* const entry = ::readdir(dir);
        if (entry == nullptr) {
          failed = errno;
          break;
        }
        const std::string_view name = entry->d_name;
        if (name != "." && name != "..") names.emplace_back(name);
      }
      ::closedir(dir);
      if (failed != 0) {  // GCOVR_EXCL_START: readdir failing part-way (an I/O error of the device) cannot be made in a test
        errno = failed;
        return result_err(os_error("cannot read the directory " + path));
      }  // GCOVR_EXCL_STOP
      std::sort(names.begin(), names.end());
      ValueList out;
      out.reserve(names.size());
      for (std::string& name : names) out.emplace_back(std::move(name));
      return result_ok(RuntimeValue(std::move(out)));
    }
    if (fn == "make_dir") {  // each directory on the way that is not there yet, then the last; one that is there is kept
      const std::string path = to_text(a.at(0));
      if (path.empty()) return result_err("cannot make a directory with an empty path");
      for (std::size_t end = path.find('/', 1);; end = path.find('/', end + 1)) {
        const std::string part = path.substr(0, end);
        if (!part.empty() && part.back() != '/') {
          errno = 0;
          if (::mkdir(part.c_str(), 0777) != 0) {
            const int code = errno;
            struct stat info {};
            if (code != EEXIST || ::stat(part.c_str(), &info) != 0 || !S_ISDIR(info.st_mode)) {
              errno = code == EEXIST ? ENOTDIR : code;
              return result_err(os_error("cannot make the directory " + part));
            }
          }
        }
        if (end == std::string::npos) break;
      }
      return result_ok();
    }
    if (fn == "remove_dir") {  // only an empty directory: what is in one is removed first, by name
      const std::string path = to_text(a.at(0));
      errno = 0;
      return ::rmdir(path.c_str()) == 0 ? result_ok() : result_err(os_error("cannot remove the directory " + path));
    }
    if (fn == "is_dir" || fn == "modified_ms") {
      const std::string path = to_text(a.at(0));
      struct stat info {};
      errno = 0;
      const bool found = ::stat(path.c_str(), &info) == 0;
      if (fn == "is_dir") return found && S_ISDIR(info.st_mode);
      if (!found) return result_err(os_error("cannot look at " + path));
      const std::int64_t ms = static_cast<std::int64_t>(info.st_mtim.tv_sec) * 1000 + static_cast<std::int64_t>(info.st_mtim.tv_nsec) / 1000000;
      return result_ok(RuntimeValue(ms));
    }

    // the environment the program was started with
    // the level the backend of `math { backend: ... }` resolved to (math.h): "cpu", "shared",
    // a registered name, or a level of the chains `gpu` and `qpu`
    if (fn == "math_backend") return std::string(math::level_of(shared_.math));
    if (fn == "env") {
      const std::string name = to_text(a.at(0));
      RecordV option;
      option.type = option_type();
      if (const char* value = name.find('=') == std::string::npos ? std::getenv(name.c_str()) : nullptr; value != nullptr) {
        option.tag = 1;
        option.fields.push_back(RuntimeValue(std::string(value)));
      }
      return option;
    }
    // bytes the operating system gives for keys and nonces: /dev/urandom, which never blocks
    // once the system has started
    if (fn == "random_bytes") {
      const std::int64_t n = to_int(a.at(0));
      if (n < 0 || n > (std::int64_t{1} << 30)) {
        throw RuntimeError("`random_bytes` gives between 0 and 1073741824 bytes at a time, not " + std::to_string(n), span);
      }
      std::vector<std::uint8_t> out(static_cast<std::size_t>(n));
      if (n > 0) {
        errno = 0;
        std::FILE* const source = std::fopen("/dev/urandom", "rb");
        const std::size_t got = source != nullptr ? std::fread(out.data(), 1, out.size(), source) : 0;
        const std::string why = got == out.size() ? std::string() : os_error("cannot read random bytes from /dev/urandom");
        if (source != nullptr) std::fclose(source);
        if (!why.empty()) throw RuntimeError(why, span);
      }
      return BytesV{std::move(out)};
    }

    // the clocks: the same two readings a compiled program takes
    if (fn == "clock_ns") return native::clock_ns();
    if (fn == "unix_ms") return native::unix_ms();

    // typed binary records: the second argument is the layout of the type
    if (fn == "pack") return BytesV{pack_value(a.at(0), a.at(1))};
    if (fn == "unpack") {
      RuntimeValue out;
      std::string why;
      bool ok = false;
      if (const BytesV* bytes = std::get_if<BytesV>(&a.at(0).v)) {
        ok = unpack_value(bytes->data.data(), bytes->data.size(), a.at(1), out, why);
      } else {
        const std::vector<std::uint8_t> copied = to_bytes(a.at(0));
        ok = unpack_value(copied.data(), copied.size(), a.at(1), out, why);
      }
      return ok ? result_ok(std::move(out)) : result_err("cannot unpack: " + why);
    }

    if (fn == "fail") throw RuntimeError(to_text(a.at(0)), span);
    if (fn == "assert") {
      if (!a.at(0).as<bool>()) throw RuntimeError(a.size() > 1 ? "assertion failed: " + to_text(a[1]) : "assertion failed", span);
      return UnitV{};
    }

    // spaces, their points and their queries
    if (space_builtin(called)) return of_part(shared_.parts.spaces, called, a, span);

    // actors and the system
    if (fn == "passivate") {
      flush();
      const ActorId id = to_actor(a.at(0));
      Reply done = sys_.passivate(id);
      return sys_.await(done, id);
    }
    if (fn == "is_active") return sys_.is_active(to_actor(a.at(0)));
    if (fn == "activations" || fn == "passivations" || fn == "restarts" || fn == "state_of") {
      const ActorStats stats = sys_.stats(to_actor(a.at(0)));
      if (fn == "state_of") return std::string(to_string(stats.state));
      return static_cast<std::int64_t>(fn == "activations" ? stats.activations : fn == "passivations" ? stats.passivations : stats.restarts);
    }
    if (fn == "advance") {
      const double seconds = to_double(a.at(0));
      if (!(seconds >= 0.0) || seconds > 1e9) throw std::runtime_error("`advance` needs a duration of 0 or more");
      sys_.advance_time(std::chrono::nanoseconds(static_cast<std::int64_t>(seconds * 1e9)));
      return UnitV{};
    }
    if (fn == "sweep") {
      const auto swept = static_cast<std::int64_t>(sys_.sweep_idle());
      // At the top level the passivations are done when `sweep` returns. A handler cannot wait for the
      // whole system (it is part of it): there they happen once the swept actors get their turn.
      if (ctx_ == nullptr) sys_.run_until_idle();
      return swept;
    }
    if (fn == "settle") {
      flush();
      sys_.run_until_idle();
      return UnitV{};
    }
    if (fn != "checkpoint") throw std::runtime_error("there is no built-in function named `" + called + "`");
    if (ctx_ != nullptr) ctx_->checkpoint();
    return UnitV{};
  }

  RuntimeValue query(const ir::RoutePlan& plan, const std::vector<RuntimeValue>& a) {
    if (shared_.parts.route == nullptr) throw std::runtime_error("the program was built without the part of the runtime that has spaces");
    return (this->*shared_.parts.route)(plan, a);
  }

  RuntimeValue route(const ir::RoutePlan& plan, const std::vector<RuntimeValue>& a) {
    flush();
    auto req = std::make_shared<QueryRequest>();
    req->plan = plan;
    const std::string& source = plan.source;
    const auto count = [&a](std::size_t i, const char* what) {
      const std::int64_t n = to_int(a.at(i));
      if (n < 0 || n > 10000000) throw std::runtime_error(std::string(what) + " must be 0 or more");
      return n;
    };
    if (source == "nearest" || source == "exact") {
      req->q = position(plan.space, a.at(0));
      req->k = count(1, "the number of hits");
    } else if (source == "hop") {
      req->q = position(plan.space, a.at(0));
      req->layer = count(1, "the layer");
    } else if (source == "refine") {
      req->route = a.at(0).as<RouteV>();
      req->ef = count(1, "the beam width");
      if (req->ef < 1) throw std::runtime_error("the beam width must be at least 1");
    } else if (source == "take") {
      req->route = a.at(0).as<RouteV>();
      req->k = count(1, "the number of hits");
    } else if (source == "within") {
      req->q = position(plan.space, a.at(0));
      req->radius = to_double(a.at(1));
      if (!(req->radius >= 0.0)) throw std::runtime_error("a radius must be 0 or more");
    } else {
      req->q = position(plan.space, a.at(0));
      req->q2 = position(plan.space, a.at(1));
      req->steps = count(2, "the number of steps");
      req->k = count(3, "the number of hits per step");
    }
    return request(sys_, ActorId{kQuery, client_}, "Run", {}, std::move(req));
  }

  // --- actors ------------------------------------------------------------------------------
  void tell(const RuntimeValue& target, const std::string& name, std::vector<RuntimeValue> args) {
    flush();
    const ActorId to = to_actor(target);
    if (shared_.trace) trace_event(sys_, "message", client_, "tell " + to.str() + " " + name);
    const SendStatus status = sys_.tell(to, msg(name, std::move(args)));
    if (status != SendStatus::Accepted) {
      throw std::runtime_error("the message " + name + " to " + to.str() + " was not accepted: " + to_string(status));
    }
  }

  // What the program printed and wrote to `stdout()` before this, handed to the operating system: the console answers the
  // Flush after the lines this client sent it before.
  void flush_console() { (void)request(sys_, ActorId{kConsole, "main"}, "Flush"); }

  RuntimeValue ask(const RuntimeValue& target, const std::string& name, std::vector<RuntimeValue> args) {
    flush();
    FutureV future;
    future.from = to_actor(target);
    if (shared_.trace) trace_event(sys_, "message", client_, "ask " + future.from.str() + " " + name);
    future.reply = sys_.ask(future.from, msg(name, std::move(args)));
    return future;
  }

  RuntimeValue await_reply(const RuntimeValue& pending, Span span) {
    flush();
    FutureV future = pending.as<FutureV>();  // shares the reply with `pending`
    if (!future.reply.valid()) throw std::runtime_error("this reply was already awaited");
    RuntimeValue value;
    try {
      value = sys_.await(future.reply, future.from);
    } catch (const std::exception& e) {
      throw RuntimeError("the ask to " + future.from.str() + " failed: " + e.what(), span);
    }
    if (const ErrorReply* error = as_error(value)) throw RuntimeError(error->message, span);
    return value;
  }

  RuntimeValue self() const {
    if (ctx_ == nullptr) throw std::runtime_error("`self` stands only inside an actor");
    return ctx_->self();
  }

  // --- qubits --------------------------------------------------------------------------------
  RuntimeValue qalloc(std::int64_t n, bool is_register) {
    flush();
    if (n < 1 || n > 24) throw std::runtime_error("a register has 1 to 24 qubits");
    const RuntimeValue reply = request(sys_, executor_id(), "Alloc", {RuntimeValue(n)});
    const ValueList& indices = std::get<ValueList>(reply.v);
    for (const RuntimeValue& q : indices) live_.push_back(static_cast<std::uint32_t>(to_int(q)));
    if (!is_register) return QubitV{static_cast<std::uint32_t>(to_int(indices.at(0)))};
    QRegV r;
    for (const RuntimeValue& q : indices) r.indices.push_back(static_cast<std::uint32_t>(to_int(q)));
    return r;
  }

  void qrelease(RuntimeValue& held) {
    if (!held.is<QubitV>() && !held.is<QRegV>()) return;
    flush();
    std::vector<std::uint32_t> qubits;
    expand_qubits(held, qubits);
    ValueList list;
    for (const std::uint32_t q : qubits) {
      list.emplace_back(static_cast<std::int64_t>(q));
      live_.erase(std::remove(live_.begin(), live_.end(), q), live_.end());
    }
    held = UnitV{};
    (void)request(sys_, executor_id(), "Release", {RuntimeValue(std::move(list))});
  }

  RuntimeValue qmeasure(const RuntimeValue& target, Span span) {
    if (!collectors_.empty()) throw std::runtime_error("a measurement cannot stand inside a box or durationof");
    quantum::Instr instr;
    instr.kind = quantum::Instr::Kind::Measure;
    expand_qubits(target, instr.qubits);
    const bool is_register = target.is<QRegV>();
    pending_.instrs.push_back(std::move(instr));
    pending_.spans.push_back(span);
    ir::QisaBlock block;
    block.instrs.swap(pending_.instrs);
    block.spans.swap(pending_.spans);
    ValueList results = exec(std::move(block));
    if (results.empty()) throw std::runtime_error("the quantum executor returned no measurement");
    BitsV bits = results.back().as<BitsV>();
    bits.is_register = is_register;
    return bits;
  }

  void box_begin(double seconds) {
    flush();
    ir::QisaBlock block;
    block.box_seconds = seconds;
    if (!(block.box_seconds > 0.0)) throw std::runtime_error("a box needs a duration greater than 0");
    collectors_.push_back(std::move(block));
  }

  void box_end() {
    ir::QisaBlock block = std::move(collectors_.back());
    collectors_.pop_back();
    (void)exec(std::move(block), "Box");
  }

  void dur_begin() { collectors_.emplace_back(); }

  RuntimeValue dur_end() {
    auto payload = std::make_shared<BlockPayload>();
    payload->block = std::move(collectors_.back());
    collectors_.pop_back();
    return request(sys_, executor_id(), "Duration", {}, std::move(payload));
  }

 private:
  void step(const ir::Module& module, const ir::Op& op, std::vector<RuntimeValue>& regs) {
    using ir::OpCode;
    const auto dst = [&]() -> RuntimeValue& { return regs[reg(op.dst)]; };
    switch (op.code) {
      case OpCode::Const: dst() = module.consts[static_cast<std::size_t>(op.index)]; break;
      case OpCode::Move: {
        RuntimeValue value = regs[reg(op.a)];
        dst() = std::move(value);
        break;
      }
      case OpCode::Clear: regs[reg(op.a)] = UnitV{}; break;
      case OpCode::GetVar: {
        const auto it = vars_.find(op.name);
        if (it == vars_.end()) throw std::runtime_error("the variable `" + op.name + "` has no value (the statement that sets it did not finish)");
        dst() = it->second;
        break;
      }
      case OpCode::SetVar: vars_[op.name] = regs[reg(op.a)]; break;
      case OpCode::Self: dst() = self(); break;
      case OpCode::Unary: dst() = unary(op.name, regs[reg(op.a)]); break;
      case OpCode::Binary: {
        RuntimeValue value = binary(op.name, regs[reg(op.a)], regs[reg(op.b)], op.tag);
        dst() = std::move(value);
        break;
      }
      case OpCode::Fused: {
        std::vector<const RuntimeValue*> leaves;
        leaves.reserve(op.args.size());
        for (const ir::Reg r : op.args) leaves.push_back(&regs[reg(r)]);
        RuntimeValue value = run_kernel(module.kernels[static_cast<std::size_t>(op.index)], leaves, shared_.math);
        dst() = std::move(value);
        break;
      }
      case OpCode::List: {
        if (op.tag > 0) {  // [x; N]: N copies of the one value
          const RuntimeValue& item = regs[reg(op.args[0])];
          const auto count = static_cast<std::size_t>(op.tag);
          if (op.index == 1) {
            dst() = Vec(count, to_double(item));
          } else if (op.index == 2) {
            BytesV bytes;
            bytes.data.assign(count, static_cast<std::uint8_t>(to_int(item)));
            dst() = std::move(bytes);
          } else {
            dst() = ValueList(std::vector<RuntimeValue>(count, item));
          }
          break;
        }
        if (op.index == 1) {
          Vec v;
          for (const ir::Reg r : op.args) v.push_back(to_double(regs[reg(r)]));
          dst() = std::move(v);
        } else if (op.index == 2) {
          BytesV bytes;
          for (const ir::Reg r : op.args) bytes.data.push_back(static_cast<std::uint8_t>(to_int(regs[reg(r)])));
          dst() = std::move(bytes);
        } else {
          dst() = ValueList(values(op.args, regs));
        }
        break;
      }
      case OpCode::Index: {
        RuntimeValue value = index(regs[reg(op.a)], regs[reg(op.b)]);
        dst() = std::move(value);
        break;
      }
      case OpCode::Field: {
        RuntimeValue value = field(regs[reg(op.a)], op.name);
        dst() = std::move(value);
        break;
      }
      case OpCode::Call: {
        // Every argument is read where it is: a register, or (seen) a place in a variable.
        // Nothing is copied to make the call.
        Args args;
        args.reserve(op.args.size());
        for (std::size_t i = 0; i < op.args.size(); ++i) {
          if (i < op.seen.size() && op.seen[i] >= 0) {
            const ir::Place& place = module.places[static_cast<std::size_t>(op.seen[i])];
            args.add(place_walk(place, place.steps.size(), regs));
          } else {
            args.add(regs[reg(op.args[i])]);
          }
        }
        RuntimeValue value = builtin(op.name, args, op.span);
        dst() = std::move(value);
        break;
      }
      case OpCode::Append: {
        const RuntimeValue item = regs[reg(op.a)];
        if (op.dst != ir::kNoReg) {
          append_item(dst(), item);
        } else {
          const auto it = vars_.find(op.name);
          if (it == vars_.end()) throw std::runtime_error("the variable `" + op.name + "` has no value (the statement that sets it did not finish)");
          append_item(it->second, item);
        }
        break;
      }
      case OpCode::CallFn: {
        const auto it = shared_.funcs.find(op.name);
        if (it == shared_.funcs.end()) throw std::runtime_error("the function `" + op.name + "` is not loaded");
        if (depth_ >= kMaxCallDepth) {
          throw RuntimeError("calls are nested more than " + std::to_string(kMaxCallDepth) + " deep (a recursion without an end?)",
                             op.span);
        }
        if (op.lent.empty() && op.seen.empty()) {
          RuntimeValue value = run(*it->second.module, *it->second.fn, values(op.args, regs));
          dst() = std::move(value);
          break;
        }
        // Arguments that sit in a variable: each value is moved out of its place into the
        // function and moved back when the function ends, also when it ends in an error.
        // Nothing is copied. An `inout` parameter comes back changed; any other comes back as
        // it went, since a function cannot change a parameter that is not `inout`.
        const auto from = [&op](std::size_t i) {
          if (i < op.lent.size() && op.lent[i] >= 0) return op.lent[i];
          return i < op.seen.size() ? op.seen[i] : -1;
        };
        std::vector<RuntimeValue> args(op.args.size());
        for (std::size_t i = 0; i < op.args.size(); ++i) {
          if (from(i) < 0) args[i] = regs[reg(op.args[i])];
        }
        std::vector<RuntimeValue> back(op.args.size());
        std::size_t taken = 0;
        const auto put_back = [&]() {
          for (std::size_t i = 0; i < taken; ++i) {
            if (from(i) >= 0 && i < back.size()) place_store(module.places[static_cast<std::size_t>(from(i))], std::move(back[i]), regs);
          }
        };
        try {
          for (; taken < op.args.size(); ++taken) {
            if (from(taken) >= 0) args[taken] = place_take(module.places[static_cast<std::size_t>(from(taken))], regs);
          }
        } catch (...) {
          back.swap(args);  // a later place does not exist: the earlier ones get their values back
          put_back();
          throw;
        }
        RuntimeValue value;
        try {
          value = run(*it->second.module, *it->second.fn, std::move(args), &back);
        } catch (...) {
          put_back();
          throw;
        }
        put_back();
        dst() = std::move(value);
        break;
      }
      case OpCode::MakeFn: {
        auto block = std::make_shared<FnBlock>();
        block->target = op.name;
        block->taken = values(op.args, regs);
        dst() = FnV{std::move(block)};
        break;
      }
      case OpCode::CallValue: {
        // The block is held for the length of the call: the register may be written meanwhile.
        const std::shared_ptr<const FnBlock> block = regs[reg(op.a)].as<FnV>().block;
        const auto it = shared_.funcs.find(block->target);
        if (it == shared_.funcs.end()) throw std::runtime_error("the function `" + block->target + "` is not loaded");
        if (depth_ >= kMaxCallDepth) {
          throw RuntimeError("calls are nested more than " + std::to_string(kMaxCallDepth) + " deep (a recursion without an end?)",
                             op.span);
        }
        std::vector<RuntimeValue> args = values(op.args, regs);
        args.insert(args.end(), block->taken.begin(), block->taken.end());
        RuntimeValue value = run(*it->second.module, *it->second.fn, std::move(args));
        dst() = std::move(value);
        break;
      }
      case OpCode::ActorRef: dst() = ActorId{op.name, to_text(regs[reg(op.a)])}; break;
      case OpCode::Tell: tell(regs[reg(op.a)], op.name, values(op.args, regs)); break;
      case OpCode::Ask: dst() = ask(regs[reg(op.a)], op.name, values(op.args, regs)); break;
      case OpCode::Await: {
        RuntimeValue value = await_reply(regs[reg(op.a)], op.span);
        dst() = std::move(value);
        break;
      }
      case OpCode::Route: {
        RuntimeValue value = route(module.plans[static_cast<std::size_t>(op.index)], values(op.args, regs));
        dst() = std::move(value);
        break;
      }
      case OpCode::QAlloc: dst() = qalloc(op.index == 1 ? to_int(regs[reg(op.a)]) : 1, op.index == 1); break;
      case OpCode::QRelease: qrelease(regs[reg(op.a)]); break;
      case OpCode::Quantum:
        append(instruction(resolve(module.qops[static_cast<std::size_t>(op.index)], regs)), op.span);
        break;
      case OpCode::QMeasure: {
        RuntimeValue value = qmeasure(regs[reg(op.a)], op.span);
        dst() = std::move(value);
        break;
      }
      case OpCode::QValue: {
        RuntimeValue value = quantum_value(resolve(module.qops[static_cast<std::size_t>(op.index)], regs), op.span);
        dst() = std::move(value);
        break;
      }
      case OpCode::BoxBegin: box_begin(to_double(regs[reg(op.a)])); break;
      case OpCode::BoxEnd: box_end(); break;
      case OpCode::DurBegin: dur_begin(); break;
      case OpCode::DurEnd: dst() = dur_end(); break;
      case OpCode::Wrap: {
        RuntimeValue value = op.index == 0 ? RuntimeValue(f32_rounded(to_double(regs[reg(op.a)]))) : wrap_int(regs[reg(op.a)], op.index);
        dst() = std::move(value);
        break;
      }
      case OpCode::Record: {
        RecordV record;
        record.type = module.records[static_cast<std::size_t>(op.index)];
        record.tag = static_cast<std::uint32_t>(op.tag);
        record.fields = values(op.args, regs);
        dst() = std::move(record);
        break;
      }
      case OpCode::Tag: dst() = static_cast<std::int64_t>(to_record(regs[reg(op.a)], "a struct or an enum value").tag); break;
      case OpCode::Part: {
        RuntimeValue value = to_record(regs[reg(op.a)], "a struct or an enum value").fields.at(static_cast<std::size_t>(op.index));
        dst() = std::move(value);
        break;
      }
      case OpCode::Load: {
        RuntimeValue value = place_load(module.places[static_cast<std::size_t>(op.index)], regs);
        dst() = std::move(value);
        break;
      }
      case OpCode::Store: {
        RuntimeValue value = regs[reg(op.a)];  // a copy: the value may be part of the place it goes to
        place_store(module.places[static_cast<std::size_t>(op.index)], std::move(value), regs);
        break;
      }
      case OpCode::Mutate: {
        const ir::Place& place = module.places[static_cast<std::size_t>(op.index)];
        const std::vector<RuntimeValue> args = values(op.args, regs);
        RuntimeValue value = place_mutate(op.name, place_walk(place, place.steps.size(), regs), args);
        dst() = std::move(value);
        break;
      }
      case OpCode::Probe: {
        const ir::Place& place = module.places[static_cast<std::size_t>(op.index)];
        (void)place_walk(place, place.steps.size(), regs);
        break;
      }
      case OpCode::Jump:  // GCOVR_EXCL_LINE: run() handles the jumps and the return; listed for -Wswitch
      case OpCode::JumpIfNot:
      case OpCode::Return: break;  // GCOVR_EXCL_LINE: as above
    }
  }

  const Shared& shared_;
  ActorSystem& sys_;
  std::map<std::string, RuntimeValue>& vars_;
  std::string client_;
  ActorContext* ctx_;
  int depth_ = 0;
  std::vector<std::uint32_t> live_;  ///< qubits allocated here and not released
  ir::QisaBlock pending_;
  std::vector<ir::QisaBlock> collectors_;
};

/// `system { store: "dir" }`: the state of the actors a program declares is kept in files
/// in that directory, one for each actor, so that it outlasts the process. The runtime's own
/// actors (the console, spaces and their entities, the quantum executor) keep theirs in
/// memory, as without a store: what they hold is rebuilt by the program each run.
/// With `durability` other than "none", every change a handled message makes is appended to
/// the store's log before the message is acknowledged (StateLog in actor.hpp).
class ProgramStore final : public ISnapshotStore {
 public:
  ProgramStore(std::string directory, StateLogOptions options) : files_(std::move(directory), options) {}

  void save(const ActorId& id, std::string bytes) override { pick(id).save(id, std::move(bytes)); }
  std::optional<std::string> load(const ActorId& id) override { return pick(id).load(id); }
  void erase(const ActorId& id) override { pick(id).erase(id); }
  StateLog* log_for(const ActorId& id) override { return &pick(id) == &files_ ? files_.log_for(id) : nullptr; }
  void close() override { files_.close(); }

 private:
  ISnapshotStore& pick(const ActorId& id) {
    for (const char* own : {kCoordinator, kRouter, kEntity, kQuery, kQuantum, kConsole, kTrace}) {
      if (id.type == own) return memory_;
    }
    return files_;
  }

  StateLog files_;
  InMemorySnapshotStore memory_;
};

/// One activation of an actor declared in the program.
class ScriptActor final : public Actor {
 public:
  ScriptActor(const Shared* shared, const ir::Module* module, const ir::ActorCode* code)
      : shared_(shared), module_(module), code_(code) {}

  void on_activate(ActorContext& ctx) override {
    // A field the stored state did not hold (none was stored, or the field is new since)
    // starts from its initialiser.
    for (const auto& [name, init] : code_->state) {
      if (state_.count(name) == 0) state_[name] = call(ctx, init, {});
    }
    lifecycle(ctx, "activate");
  }

  void on_passivate(ActorContext& ctx) override { lifecycle(ctx, "passivate"); }

  RuntimeValue receive(ActorContext& ctx, const ActorMessage& message) override {
    const auto it = code_->handlers.find(message.type);
    // The checker lets a program send only the messages a handler takes, with their arguments.
    const bool handled = it != code_->handlers.end() && message.type != "activate" && message.type != "passivate" && message.type != "failure";
    if (!handled) throw ActorError("the actor type " + code_->name + " does not handle the message " + message.type);
    if (message.args.size() != it->second.params.size()) throw ActorError("the message " + message.type + " takes " + std::to_string(it->second.params.size()) + " argument(s)");
    return call(ctx, it->second, message.args);
  }

  std::string snapshot() const override {
    std::vector<const RuntimeValue*> values;
    values.reserve(code_->fields.size());
    for (const StateField& field : code_->fields) {
      const auto it = state_.find(field.name);
      values.push_back(it == state_.end() ? nullptr : &it->second);
    }
    return save_state(code_->fields, values);
  }

  bool state_entries(std::vector<std::string>& out) const override {
    std::vector<const RuntimeValue*> values;
    values.reserve(code_->fields.size());
    for (const StateField& field : code_->fields) {
      const auto it = state_.find(field.name);
      values.push_back(it == state_.end() ? nullptr : &it->second);
    }
    out = conforma::state_entries(code_->fields, values);
    return true;
  }

  void restore(std::string_view bytes) override {
    std::vector<std::optional<RuntimeValue>> values = load_state(bytes, code_->fields, code_->name);
    for (std::size_t i = 0; i < values.size(); ++i) {
      if (values[i]) state_[code_->fields[i].name] = std::move(*values[i]);
    }
  }

  SupervisorDirective on_child_failure(ActorContext& ctx, const ActorId& child, const std::string& error) override {
    const auto it = code_->handlers.find("failure");
    if (it == code_->handlers.end()) return SupervisorDirective::Escalate;
    const RuntimeValue decision = call(ctx, it->second, {RuntimeValue(child.str()), RuntimeValue(error)});
    const std::string* word = std::get_if<std::string>(&decision.v);
    if (word != nullptr && *word == "restart") return SupervisorDirective::Restart;
    if (word != nullptr && *word == "stop") return SupervisorDirective::Stop;
    return SupervisorDirective::Escalate;
  }

 private:
  RuntimeValue call(ActorContext& ctx, const ir::Function& fn, std::vector<RuntimeValue> args) {
    Vm vm(*shared_, ctx.system(), state_, ctx.self().str(), &ctx);
    try {
      return vm.run(*module_, fn, std::move(args));
    } catch (const RuntimeError& e) {
      // The place travels in the text: the failure crosses actors as a plain exception.
      throw ActorError(e.span.line > 0 ? "line " + std::to_string(e.span.line) + ": " + e.what() : std::string(e.what()));
    }
  }

  void lifecycle(ActorContext& ctx, const char* name) {
    const auto it = code_->handlers.find(name);
    if (it != code_->handlers.end()) (void)call(ctx, it->second, {});
  }

  const Shared* shared_;
  const ir::Module* module_;
  const ir::ActorCode* code_;
  std::map<std::string, RuntimeValue> state_;
};

// =============================================================================
// Natively compiled code
// =============================================================================

/// The lowest address compiled code may let this thread's stack reach: the end of the
/// stack plus room for what the engine itself needs beneath a call.
const char* stack_floor() {
  thread_local std::uintptr_t floor = 0;
  if (floor == 0) {
    constexpr std::size_t kReserve = 256 * 1024;
#if defined(__GLIBC__)
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr) == 0) {
      void* low = nullptr;
      std::size_t size = 0;
      if (pthread_attr_getstack(&attr, &low, &size) == 0 && size > 2 * kReserve) {
        floor = reinterpret_cast<std::uintptr_t>(low) + kReserve;
      }
      pthread_attr_destroy(&attr);
    }
#elif defined(__EMSCRIPTEN__)
    // A WebAssembly program has one stack in its memory, from the base down to the end.
    const std::uintptr_t low = emscripten_stack_get_end();
    if (emscripten_stack_get_base() - low > 2 * kReserve) floor = low + kReserve;
#else
    (void)kReserve;
#endif
    if (floor == 0) {  // unknown stack: allow one megabyte below this frame
#if defined(__GNUC__) || defined(__clang__)
      floor = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0)) - 1024 * 1024;
#else
      floor = 1;
#endif
    }
  }
  return reinterpret_cast<const char*>(floor);
}

/// native::Ctx on the interpreter's own operations: one machine for one
/// activation, exactly like the Vm a script actor creates per call.
class NativeCtx final : public native::Ctx {
 public:
  NativeCtx(const Shared& shared, ActorSystem& sys, std::string client, ActorContext* actor)
      : shared_(shared), sys_(sys), client_(client), actor_(actor), vm_(shared, sys, no_vars_, std::move(client), actor) {
    dt = shared.dt;
    stack_limit = stack_floor();
  }

  const math::Backend* math_backend() const override { return shared_.math; }

  /// Each thread that helps runs its ranges with a NativeCtx of its own, made on that thread
  /// (its stack is the one `stack_limit` guards) the first time it gets a range of this loop.
  void parallel(std::size_t n, const std::function<void(native::Ctx&, std::size_t, std::size_t)>& body) override {
    KernelPool* pool = shared_.kernels;
    if (pool == nullptr || n < 2) {
      body(*this, 0, n);
      return;
    }
    std::vector<std::unique_ptr<NativeCtx>> own(std::size_t{pool->helpers()} + 1);
    const bool shared_out = pool->run(n, 0, [&](unsigned who, std::size_t begin, std::size_t end) {
      if (who == 0) {
        body(*this, begin, end);
        return;
      }
      std::unique_ptr<NativeCtx>& ctx = own[who];
      if (!ctx) ctx = std::make_unique<NativeCtx>(shared_, sys_, client_, actor_);
      body(*ctx, begin, end);
    });
    if (!shared_out) body(*this, 0, n);
  }

  void flush() override {
    guard(Span{}, [&] { vm_.flush(); });
  }
  void abandon() noexcept {
    vm_.abandon();
    pending = false;
  }

  RuntimeValue builtin_of(const char* name, const RuntimeValue* args, std::size_t n, Span where) override {
    return guard(where, [&] { return vm_.builtin(name, Args(args, n), where); });
  }
  RuntimeValue binary(const char* op, const RuntimeValue& a, const RuntimeValue& b, Span where) override {
    return guard(where, [&] { return vm_.binary(op, a, b); });
  }
  RuntimeValue unary(const char* op, const RuntimeValue& a, Span where) override {
    return guard(where, [&] { return Vm::unary(op, a); });
  }
  RuntimeValue index(const RuntimeValue& base, const RuntimeValue& at, Span where) override {
    return guard(where, [&] { return Vm::index(base, at); });
  }
  RuntimeValue field(const RuntimeValue& base, const char* name, Span where) override {
    return guard(where, [&] { return Vm::field(base, name); });
  }
  void print(std::string line) override {
    const RuntimeValue one(std::move(line));
    guard(Span{}, [&] { (void)vm_.builtin("print", Args(&one, 1), Span{}); });
  }

  RuntimeValue route(const char* source, const char* space, std::vector<RuntimeValue> args, Span where) override {
    return guard(where, [&] {
      ir::RoutePlan plan;
      plan.source = source;
      plan.space = space;
      using Step = ir::RoutePlan::Step;
      if (plan.source == "nearest") plan.steps = {Step::Descend, Step::Beam, Step::Take};
      else if (plan.source == "hop") plan.steps = {Step::Descend};
      else if (plan.source == "refine") plan.steps = {Step::Beam};
      else if (plan.source == "take") plan.steps = {Step::Take};
      else if (plan.source == "within") plan.steps = {Step::Radius};
      else if (plan.source == "arc") plan.steps = {Step::Arc};
      else plan.steps = {Step::Scan, Step::Take};
      plan.approximate = plan.source != "exact";
      return vm_.query(plan, args);
    });
  }

  RuntimeValue self(Span where) override {
    return guard(where, [&] { return vm_.self(); });
  }
  void tell(const RuntimeValue& to, const char* message, std::vector<RuntimeValue> args, Span where) override {
    guard(where, [&] { vm_.tell(to, message, std::move(args)); });
  }
  RuntimeValue ask(const RuntimeValue& to, const char* message, std::vector<RuntimeValue> args, Span where) override {
    return guard(where, [&] { return vm_.ask(to, message, std::move(args)); });
  }
  RuntimeValue await(const RuntimeValue& future, Span where) override {
    return guard(where, [&] { return vm_.await_reply(future, where); });
  }

  RuntimeValue qalloc(std::int64_t n, bool is_register, Span where) override {
    return guard(where, [&] { return vm_.qalloc(n, is_register); });
  }
  void qrelease(RuntimeValue& held, Span where) override {
    guard(where, [&] { vm_.qrelease(held); });
  }
  void quantum(const native::QStmt& stmt, Span where) override {
    guard(where, [&] { vm_.append(vm_.instruction(stmt), where); });
  }
  RuntimeValue qmeasure(const RuntimeValue& target, Span where) override {
    return guard(where, [&] { return vm_.qmeasure(target, where); });
  }
  RuntimeValue qvalue(const native::QStmt& stmt, Span where) override {
    return guard(where, [&] { return vm_.quantum_value(stmt, where); });
  }
  void box_begin(const RuntimeValue& duration, Span where) override {
    guard(where, [&] { vm_.box_begin(to_double(duration)); });
  }
  void box_end(Span where) override {
    guard(where, [&] { vm_.box_end(); });
  }
  void dur_begin() override { vm_.dur_begin(); }
  RuntimeValue dur_end(Span where) override {
    return guard(where, [&] { return vm_.dur_end(); });
  }

 private:
  /// Runs one operation; an error it reports carries the place of the statement.
  template <class Fn>
  auto guard(Span where, Fn&& fn) -> decltype(fn()) {
    struct Sync {
      NativeCtx& self;
      ~Sync() { self.pending = self.vm_.has_pending(); }
    } sync{*this};
    try {
      return fn();
    } catch (const RuntimeError&) {
      throw;
    } catch (const std::exception& e) {
      throw RuntimeError(e.what(), where);
    }
  }

  const Shared& shared_;
  ActorSystem& sys_;
  std::string client_;
  ActorContext* actor_;
  std::map<std::string, RuntimeValue> no_vars_;
  Vm vm_;
};

/// One activation of an actor whose handlers are compiled code.
class NativeActorHost final : public Actor {
 public:
  NativeActorHost(const Shared* shared, std::string type, std::shared_ptr<const std::vector<StateField>> fields,
                  std::unique_ptr<native::NativeActor> actor)
      : shared_(shared), type_(std::move(type)), fields_(std::move(fields)), actor_(std::move(actor)) {}

  void on_activate(ActorContext& ctx) override {
    // The fields the stored state did not hold start from their initialisers.
    restored_.resize(fields_->size(), false);
    run(ctx, [this](native::Ctx& native) {
      actor_->init(native, restored_);
      return RuntimeValue(UnitV{});
    });
    lifecycle(ctx, "activate");
  }

  void on_passivate(ActorContext& ctx) override { lifecycle(ctx, "passivate"); }

  RuntimeValue receive(ActorContext& ctx, const ActorMessage& message) override {
    const int arity = actor_->arity(message.type);
    if (arity < 0 || message.type == "activate" || message.type == "passivate" || message.type == "failure") {
      throw ActorError("the actor type " + type_ + " does not handle the message " + message.type);
    }
    if (message.args.size() != static_cast<std::size_t>(arity)) {
      throw ActorError("the message " + message.type + " takes " + std::to_string(arity) + " argument(s)");
    }
    return call(ctx, message.type, message.args);
  }

  std::string snapshot() const override {
    ValueList list;  // name, value, name, value, ... in the order of the fields
    actor_->save(list);
    std::vector<const RuntimeValue*> values;
    values.reserve(fields_->size());
    for (std::size_t i = 0; i < fields_->size(); ++i) values.push_back(2 * i + 1 < list.size() ? &list[2 * i + 1] : nullptr);
    return save_state(*fields_, values);
  }

  bool state_entries(std::vector<std::string>& out) const override {
    ValueList list;  // name, value, name, value, ... in the order of the fields
    actor_->save(list);
    std::vector<const RuntimeValue*> values;
    values.reserve(fields_->size());
    for (std::size_t i = 0; i < fields_->size(); ++i) values.push_back(2 * i + 1 < list.size() ? &list[2 * i + 1] : nullptr);
    out = conforma::state_entries(*fields_, values);
    return true;
  }

  void restore(std::string_view bytes) override {
    std::vector<std::optional<RuntimeValue>> values = load_state(bytes, *fields_, type_);
    restored_.assign(fields_->size(), false);
    for (std::size_t i = 0; i < values.size(); ++i) {
      if (!values[i]) continue;
      actor_->load((*fields_)[i].name, *values[i]);
      restored_[i] = true;
    }
  }

  SupervisorDirective on_child_failure(ActorContext& ctx, const ActorId& child, const std::string& error) override {
    if (actor_->arity("failure") < 0) return SupervisorDirective::Escalate;
    const RuntimeValue decision = call(ctx, "failure", {RuntimeValue(child.str()), RuntimeValue(error)});
    const std::string* word = std::get_if<std::string>(&decision.v);
    if (word != nullptr && *word == "restart") return SupervisorDirective::Restart;
    if (word != nullptr && *word == "stop") return SupervisorDirective::Stop;
    return SupervisorDirective::Escalate;
  }

 private:
  template <class Fn>
  RuntimeValue run(ActorContext& ctx, Fn&& fn) {
    NativeCtx native(*shared_, ctx.system(), ctx.self().str(), &ctx);
    try {
      RuntimeValue result = fn(native);
      native.flush();
      return result;
    } catch (const RuntimeError& e) {
      native.abandon();
      // The place travels in the text: the failure crosses actors as a plain exception.
      throw ActorError(e.span.line > 0 ? "line " + std::to_string(e.span.line) + ": " + e.what() : std::string(e.what()));
    } catch (const std::exception& e) {  // an ActorError among them: it goes on as one, with its text
      native.abandon();
      throw ActorError(e.what());
    }
  }

  RuntimeValue call(ActorContext& ctx, std::string_view message, const ValueList& args) {
    return run(ctx, [&](native::Ctx& native) { return actor_->receive(native, message, args); });
  }

  void lifecycle(ActorContext& ctx, const char* name) {
    if (actor_->arity(name) >= 0) (void)call(ctx, name, {});
  }

  const Shared* shared_;
  std::string type_;
  std::shared_ptr<const std::vector<StateField>> fields_;  // shared with the actor's factory, which owns a copy
  std::unique_ptr<native::NativeActor> actor_;
  std::vector<bool> restored_;  ///< by field: its value came from the stored state
};

// --- settings -----------------------------------------------------------------------------
double const_number(const ast::Expr& e) {
  // The checker lets only these through (E0306): a number, `pi`, a minus, and + - * / of them.
  using Kind = ast::Expr::Kind;
  if (e.kind == Kind::Int) return static_cast<double>(e.integer);
  if (e.kind == Kind::Float || e.kind == Kind::Duration || e.kind == Kind::Angle) return e.number;
  if (e.kind == Kind::Ident) {
    if (e.text != "pi") throw RuntimeError("this setting needs a constant number", e.span);
    return 3.14159265358979323846;
  }
  if (e.kind == Kind::Unary) {
    if (e.text != "-") throw RuntimeError("this setting needs a constant number", e.span);
    return -const_number(*e.args[0]);
  }
  if (e.kind != Kind::Binary) throw RuntimeError("this setting needs a constant number", e.span);
  const double a = const_number(*e.args[0]);
  const double b = const_number(*e.args[1]);
  if (e.text == "+") return a + b;
  if (e.text == "-") return a - b;
  if (e.text == "*") return a * b;
  if (e.text != "/") throw RuntimeError("this setting needs a constant number", e.span);
  return a / b;
}

std::chrono::nanoseconds const_duration(const ast::Expr& e, double dt) {
  return std::chrono::nanoseconds(static_cast<std::int64_t>(std::llround(ir::duration_seconds(e, dt) * 1e9)));
}

/// Declares a space: its manifold, its field's coordinator and, at its first entry, its index.
void create_space(Shared& shared, ActorSystem& system, std::uint64_t seed, const ast::SpaceDecl& decl) {
  auto spec = std::make_shared<SpaceSpec>();
  spec->params.seed = Rng::mix(seed, Rng::hash(decl.name));
  for (const ast::KeyValue& kv : decl.props) {
    const ast::Expr& v = *kv.value;
    const auto count = [&v] { return static_cast<std::size_t>(const_number(v)); };
    if (kv.key == "dim") spec->manifold.dim = count();
    else if (kv.key == "kappa") spec->manifold.kappa = const_number(v);
    else if (kv.key == "model") spec->manifold.model = v.text == "spherical" ? Model::Spherical : Model::Elliptic;
    else if (kv.key == "omega0") spec->omega0 = const_number(v);
    else if (kv.key == "M") spec->params.M = count();
    else if (kv.key == "M_max") spec->params.M_max0 = count();
    else if (kv.key == "ef_construction") spec->params.ef_construction = count();
    else if (kv.key == "ef_search") spec->params.ef_search = count();
    else if (kv.key == "alpha") spec->params.alpha = const_number(v);
    else if (kv.key == "gamma") spec->params.gamma = const_number(v);
    else if (kv.key == "min_angle_deg") spec->params.min_angle_deg = const_number(v);
    else if (kv.key == "prune_mode") spec->params.prune_mode = v.text == "edge" ? PruneAngleMode::EdgeAngle : PruneAngleMode::PointSeparation;
    else if (kv.key == "backfill") spec->params.backfill = v.boolean;
    else if (kv.key == "channels") spec->params.channels = v.text == "grade";
    else if (kv.key == "memory") spec->params.memory = count() << 20;
    else if (kv.key == "seed") spec->params.seed = static_cast<std::uint64_t>(const_number(v));
    else if (kv.key == "max_level") spec->params.max_level = static_cast<int>(const_number(v));
    else if (kv.key == "path_steps") spec->path_steps = count();
    else if (kv.key == "metric") {
      spec->metric = v.text;  // validate refused a metric that is not registered
    } else if (kv.key == "embedding") {
      spec->embedding = v.text;  // and an embedding
    }
  }
  if (spec->params.M_max0 < spec->params.M) spec->params.M_max0 = 2 * spec->params.M;
  spec->manifold.backend = shared.math;  // the geometry's kernels go to the program's math backend first
  const Manifold manifold = spec->manifold;
  // The coordinator refuses a space that exists or an embedding nobody registered; the
  // checker and validate() have refused both already.
  (void)request(system, coordinator_of(decl.name), "Create", {}, std::move(spec));
  shared.manifolds[decl.name] = manifold;
}

void start_spaces(ActorSystem& system, const Start& with) {
  system.register_virtual_actor(
      kCoordinator, [](const ActorId& id) { return std::make_unique<SpaceCoordinatorActor>(id.key); }, with.leaf);
  system.register_virtual_actor(
      kRouter, [batch = with.threads](const ActorId& id) { return std::make_unique<LayerRouterActor>(id.key, batch); }, with.leaf);
  ActorOptions query;  // waits for the router and the coordinator
  system.register_virtual_actor(kQuery, [trace = with.trace](const ActorId& id) { return std::make_unique<QueryActor>(id, trace); }, query);
  ActorOptions entity;
  entity.idle_timeout = with.entity_idle;
  system.register_virtual_actor(kEntity, [](const ActorId& id) { return std::make_unique<EntityActor>(id); }, entity);
}

void start_quantum(ActorSystem& system, const Start& with) {
  system.register_virtual_actor(
      kQuantum,
      [trace = with.trace, record = with.record_quantum](const ActorId& id) {
        return std::make_unique<QuantumExecutorActor>(id, trace, record);
      },
      with.leaf);
}

void define_gate(ActorSystem& system, const ast::GateDecl& decl) {
  auto payload = std::make_shared<GatePayload>();
  payload->def = ir::lower_gate(decl);
  try {
    (void)request(system, executor_id(), "DefineGate", {}, std::move(payload));
  } catch (const std::exception& e) {  // a gate defined again by a later chunk
    throw RuntimeError(e.what(), decl.span);
  }
}

void calibrate(ActorSystem& system, const ast::DefcalDecl& decl, double dt) {
  auto payload = std::make_shared<CalibrationPayload>();
  payload->name = quantum::canonical_gate_name(decl.name);
  payload->calibration = ir::lower_calibration(decl, dt);
  (void)request(system, executor_id(), "Calibrate", {}, std::move(payload));  // replaces any calibration before it
}

/// The quantum executor of a program without qubits: it takes the settings every program sends when it starts, so
/// that a seed gives the same order of messages whether the program is interpreted or compiled, and has no machine.
class NoQubitsActor final : public Actor {
 public:
  RuntimeValue receive(ActorContext&, const ActorMessage&) override { return UnitV{}; }
  static void start(ActorSystem& system, const Start& with) {
    system.register_virtual_actor(kQuantum, [](const ActorId&) { return std::make_unique<NoQubitsActor>(); }, with.leaf);
  }
};

}  // namespace

// The parts, by the names a compiled program gives them (native.hpp).
namespace native {

void spaces(Parts& parts) {
  parts.spaces = &Vm::space_call;
  parts.route = &Vm::route;
  parts.start_spaces = &start_spaces;
  parts.create_space = &create_space;
}
void qubits(Parts& parts) {
  parts.start_quantum = &start_quantum;
  parts.define_gate = &define_gate;
  parts.calibrate = &calibrate;
}
void algebra(Parts& parts) { parts.algebra = &Vm::geometric_algebra; }
void grammars(Parts& parts) { parts.grammars = &Vm::grammar_builtin; }
void links(Parts& parts) { parts.links = &Vm::links_builtin; }

/// What the interpreter runs with: any program may come.
static void every_part(Parts& parts) {
  for (const Part part : {&spaces, &qubits, &algebra, &grammars, &links}) part(parts);
  parts.boxed_maps = &Vm::par_op;
}

}  // namespace native

// =============================================================================
// Engine
// =============================================================================

namespace {
/// An error of a run, as it is reported.
Diagnostic run_time_error(const std::string& message, Span span = {}) {
  return Diagnostic{Diagnostic::Severity::Error, "E0900", message, span, {}};
}
}  // namespace

struct Engine::Impl {
  EngineOptions options;
  std::shared_ptr<Checker> checker;  ///< made by the first chunk of source: a compiled program was checked when it was built
  Shared shared;
  std::map<std::string, RuntimeValue> globals;
  std::vector<std::string> library;  ///< the library modules that chunks of this session have brought
  std::shared_ptr<const ModuleNames> names;  ///< and the names of the session that not every file knows
  std::unique_ptr<ActorSystem> system;
  /// The context the calls of a program's exported functions run in (`open_native`); it
  /// goes before the actor system does.
  std::unique_ptr<NativeCtx> exported;
  std::atomic<bool> closing{false};

  // settings gathered from `system { }` and `quantum { }`
  std::uint64_t seed = 1;
  unsigned threads = 0;
  Span threads_span;  ///< where the program sets `threads`, if it does
  std::chrono::nanoseconds ask_timeout = std::chrono::seconds(5);
  std::chrono::nanoseconds sweep{0};
  std::chrono::nanoseconds entity_idle = std::chrono::seconds(60);
  std::string store;  ///< `system { store }`: the directory of the actors' state
  Span store_span;
  StateLogOptions store_log;  ///< `system { durability, log_bytes }`: how the store keeps it
  QuantumConfig quantum;
  bool quantum_seed_set = false;

  ~Impl() {
    closing.store(true, std::memory_order_release);
    if (system) system->shutdown();
  }

  /// The first chunk's `system { }`: validate refuses one in a later chunk.
  void read_system(const ast::ConfigDecl& decl) {
    for (const ast::KeyValue& kv : decl.props) {
      if (kv.key == "seed") {
        seed = static_cast<std::uint64_t>(const_number(*kv.value));
      } else if (kv.key == "threads") {
        // `all`: a thread for each processor
        threads = kv.value->kind == ast::Expr::Kind::Ident ? processors() : static_cast<unsigned>(const_number(*kv.value));
        threads_span = kv.span;
      } else if (kv.key == "ask_timeout") {
        ask_timeout = const_duration(*kv.value, 1e-9);
      } else if (kv.key == "sweep") {
        sweep = const_duration(*kv.value, 1e-9);
      } else if (kv.key == "entity_idle") {
        entity_idle = const_duration(*kv.value, 1e-9);
      } else if (kv.key == "store") {
        store = kv.value->text;
        store_span = kv.value->span;
      } else if (kv.key == "durability") {
        if (const auto level = durability_named(kv.value->text)) store_log.durability = *level;
      } else if (kv.key == "log_bytes") {
        store_log.log_bytes = static_cast<std::uint64_t>(const_number(*kv.value));
      }
    }
  }

  /// `math { backend: name }`: the backend every fused kernel is offered first.
  void read_math(const ast::ConfigDecl& decl) {
    for (const ast::KeyValue& kv : decl.props) {
      if (kv.key != "backend") continue;
      bool known = false;
      const math::Backend* backend = math::find_backend(kv.value->text, &known);
      if (!known) throw RuntimeError("no math backend named `" + kv.value->text + "` is registered", kv.value->span);
      shared.math = backend;
    }
  }

  /// The backend the host chose (math.h: conforma_math_choose, else CONFORMA_MATH) comes
  /// before the program's own.
  void read_host_math() {
    const std::string chosen = math::chosen_backend();
    if (chosen.empty()) return;
    bool known = false;
    const math::Backend* backend = math::find_backend(chosen, &known);
    if (!known) throw RuntimeError("no math backend named `" + chosen + "` is registered (the host's choice, CONFORMA_MATH)", Span{});
    shared.math = backend;
  }

  void read_quantum(const ast::ConfigDecl& decl) {
    quantum::MachineConfig& config = quantum.config;
    for (const ast::KeyValue& kv : decl.props) {
      const ast::Expr& v = *kv.value;
      if (kv.key == "backend") {
        quantum.backend = v.text;
        if (v.text != "statevector" && v.text != "density" && !interop::make_backend(v.text)) {
          throw RuntimeError("no quantum backend named `" + v.text + "` is registered", v.span);
        }
      } else if (kv.key == "seed") {
        config.seed = static_cast<std::uint64_t>(const_number(v));
        quantum_seed_set = true;
      } else if (kv.key == "max_qubits") {
        config.max_qubits = static_cast<std::size_t>(const_number(v));
      } else if (kv.key == "shots") {
        quantum.shots = static_cast<std::uint32_t>(const_number(v));
      } else if (kv.key == "depolarizing") {
        config.noise.gate_depolarizing = const_number(v);
      } else if (kv.key == "readout_p01") {
        config.noise.readout_p01 = const_number(v);
      } else if (kv.key == "readout_p10") {
        config.noise.readout_p10 = const_number(v);
      } else if (kv.key == "dt") {
        config.timing.dt = ir::duration_seconds(v, config.timing.dt);
      } else if (kv.key == "t1") {
        config.noise.t1 = ir::duration_seconds(v, config.timing.dt);
      } else if (kv.key == "t2") {
        config.noise.t2 = ir::duration_seconds(v, config.timing.dt);
      }
    }
  }

  void send_quantum_config(Span span) {
    auto payload = std::make_shared<QuantumConfig>(quantum);
    if (!quantum_seed_set) payload->config.seed = Rng::mix(seed, Rng::hash("quantum"));
    try {
      (void)request(*system, executor_id(), "Configure", {}, std::move(payload));
    } catch (const std::exception& e) {
      throw RuntimeError(e.what(), span);
    }
  }

  void start() {
    if (options.seed) seed = *options.seed;
    if (options.threads) threads = *options.threads;
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
    // `conforma build --target wasm` refuses such a program (E0801); this is for a
    // translation unit that was compiled for WebAssembly by hand.
    if (threads > 0) {
      throw RuntimeError("`threads: " + std::to_string(threads) + "`: a WebAssembly program has no pool of threads", threads_span);
    }
#endif
    SystemConfig config;
    config.seed = seed;
    config.deterministic = threads == 0;
    config.threads = threads == 0 ? 1 : threads;
    config.ask_timeout = ask_timeout;
    config.sweep_interval = threads == 0 ? std::chrono::nanoseconds(0) : sweep;
    const std::string& directory = options.store.empty() ? store : options.store;
    if (!directory.empty()) {
      try {
        StateLogOptions log = store_log;
#if defined(__EMSCRIPTEN__)
        // A WebAssembly program keeps the store as 0.7.0 did: snapshots when an actor is
        // passivated, at checkpoint() and at the end, and no log (docs/language.md).
        log.durability = Durability::None;
#endif
        config.snapshots = std::make_shared<ProgramStore>(directory, log);
      } catch (const std::exception& e) {
        throw RuntimeError(e.what(), options.store.empty() ? store_span : Span{});
      }
    }
    if (!options.wal_path.empty()) config.wal = std::make_shared<FileWal>(options.wal_path);
    system = std::make_unique<ActorSystem>(config);
    shared.trace = options.trace;

    ActorOptions leaf;
    leaf.pinned = true;
    leaf.never_waits = true;
    const bool trace = options.trace;
    std::function<void(std::string_view)> sink = options.out;
    std::function<void(std::string_view)> raw = options.out;  // a host that takes the lines takes the writes too
    std::function<void()> to_system;                          // and has nothing to hand over
    if (!sink) {
      sink = [](std::string_view line) {
        std::fwrite(line.data(), 1, line.size(), stdout);
        std::fputc('\n', stdout);
      };
      raw = [](std::string_view data) { std::fwrite(data.data(), 1, data.size(), stdout); };
      to_system = [] { std::fflush(stdout); };
    }
    system->register_virtual_actor(
        kConsole, [sink, raw, to_system](const ActorId&) { return std::make_unique<ConsoleActor>(sink, raw, to_system); },
        leaf);
    system->register_virtual_actor(kTrace, [](const ActorId&) { return std::make_unique<TraceActor>(); }, leaf);
    const Start with{leaf, config.threads, entity_idle, trace, options.record_quantum};
    if (shared.parts.start_spaces != nullptr) shared.parts.start_spaces(*system, with);
    (shared.parts.start_quantum != nullptr ? shared.parts.start_quantum : &NoQubitsActor::start)(*system, with);

    if (trace) {
      system->set_event_hook([this](const SystemEvent& event) {
        if (closing.load(std::memory_order_acquire)) return;
        if (event.actor.type == kTrace || event.actor.type == kConsole) return;
        trace_event(*system, "actor", event.actor.str(),
                    std::string(to_string(event.kind)) + (event.detail.empty() ? "" : ": " + event.detail));
      });
    }
  }

  ActorOptions actor_options(const ast::ActorDecl& decl) const {
    ActorOptions options;
    bool policy_given = false;
    for (const ast::KeyValue& kv : decl.options) {
      const ast::Expr& v = *kv.value;
      if (kv.key == "idle") options.idle_timeout = const_duration(v, quantum.config.timing.dt);
      else if (kv.key == "on_failure") {
        policy_given = true;
        options.on_failure = v.text == "stop" ? SupervisorDirective::Stop
                             : v.text == "escalate" ? SupervisorDirective::Escalate
                                                    : SupervisorDirective::Restart;
      } else if (kv.key == "max_restarts") options.max_restarts = static_cast<std::uint32_t>(const_number(v));
      else if (kv.key == "mailbox") options.mailbox_capacity = static_cast<std::size_t>(const_number(v));
      else if (kv.key == "pinned") options.pinned = v.boolean;
      else if (kv.key == "restore") options.restore_snapshot_on_restart = v.boolean;
      else if (kv.key == "supervisor" && v.kind == ast::Expr::Kind::Call && !v.args.empty()) {
        options.supervisor = ActorId{v.text, v.args[0]->text};
      }
    }
    // An actor that names a supervisor asks it what to do, unless it states a policy of its own.
    if (options.supervisor && !policy_given) options.on_failure = SupervisorDirective::Escalate;
    return options;
  }

  void register_actor(const ast::ActorDecl& decl, const ir::Module* module, const ir::ActorCode* code) {
    const ActorOptions options = actor_options(decl);
    const Shared* code_base = &shared;
    system->register_virtual_actor(
        decl.name, [code_base, module, code](const ActorId&) { return std::make_unique<ScriptActor>(code_base, module, code); },
        options);
  }

  /// Applies the settings and declarations of a chunk and lowers its code.
  ir::Module* load(const ast::Program& program) {
    declare(program);
    ir::LowerOptions lower_options;
    lower_options.dt = shared.dt;
    shared.modules.push_back(std::make_unique<ir::Module>(ir::lower(program, checker->info(), lower_options)));
    ir::Module* module = shared.modules.back().get();
    for (const auto& [name, fn] : module->funcs) shared.funcs[name] = Shared::Code{module, &fn};
    for (const auto& [name, code] : module->actors) register_actor(*code.decl, module, &code);
    return module;
  }

  /// The settings, spaces, gates and calibrations of a chunk.
  void declare(const ast::Program& program) {
    bool quantum_changed = false;
    Span quantum_span;
    for (const ast::Item& item : program.items) {
      if (item.kind != ast::Item::Kind::Config) continue;
      if (item.config->section == "system") {
        read_system(*item.config);
      } else if (item.config->section == "math") {
        read_math(*item.config);
      } else {
        read_quantum(*item.config);
        quantum_changed = true;
        quantum_span = item.config->span;
      }
    }
    read_host_math();
    if (!system) {
      start();
      quantum_changed = true;
    }
    if (quantum_changed) send_quantum_config(quantum_span);
    shared.dt = quantum.config.timing.dt;

    for (const ast::Item& item : program.items) {
      if (item.kind == ast::Item::Kind::Space) {
        shared.parts.create_space(shared, *system, seed, *item.space);
      } else if (item.kind == ast::Item::Kind::Gate) {
        shared.parts.define_gate(*system, *item.gate);
      } else if (item.kind == ast::Item::Kind::Defcal) {
        shared.parts.calibrate(*system, *item.defcal, quantum.config.timing.dt);
      }
    }
  }

  /// A natively compiled program: its declarations are applied as `load` applies
  /// them, its actors are the compiled ones, and its top level is `main`.
  void run_native(const native::Program& program, void (*main)(native::Ctx&));

  /// Refuses, before anything takes effect, what would make a declaration of this
  /// chunk fail while it is loaded.
  void validate(const ast::Program& program) const {
    for (const ast::Item& item : program.items) {
      if (item.kind == ast::Item::Kind::Config && item.config->section == "system" && system) {
        throw RuntimeError("the actor system is already running; `system { }` belongs to the first chunk", item.config->span);
      }
      if (item.kind == ast::Item::Kind::Config && item.config->section == "math") {
        for (const ast::KeyValue& kv : item.config->props) {
          bool known = false;
          if (kv.key == "backend") (void)math::find_backend(kv.value->text, &known);
          if (kv.key == "backend" && !known) {
            throw RuntimeError("no math backend named `" + kv.value->text + "` is registered", kv.value->span);
          }
        }
      }
      if (item.kind != ast::Item::Kind::Space) continue;
      for (const ast::KeyValue& kv : item.space->props) {
        const ast::Expr& v = *kv.value;
        if (kv.key == "metric" && v.text != "midpoint" && v.text != "path" && !interop::find_metric(v.text)) {
          throw RuntimeError("no metric named `" + v.text + "` is registered", v.span);
        }
        if (kv.key == "embedding" && !interop::find_embedding(v.text)) {
          throw RuntimeError("no embedding named `" + v.text + "` is registered", v.span);
        }
      }
    }
  }

  void load_and_run(std::unique_ptr<ast::Program> owned) {
    const ast::Program& program = *owned;
    shared.programs.push_back(std::move(owned));
    ir::Module* module = nullptr;
    try {
      validate(program);
      module = load(program);
    } catch (...) {
      // The declarations of this chunk did not load: the checker forgets the chunk.
      checker->forget_last_program();
      throw;
    }

    Vm vm(shared, *system, globals, "main", nullptr);
    try {
      // The list constants are built once, before the first statement, each into its slot.
      if (!module->constant_slots.empty()) {
        RuntimeValue built = vm.run(*module, module->constants, {});
        ValueList& lists = std::get<ValueList>(built.v);
        for (std::size_t i = 0; i < module->constant_slots.size(); ++i) {
          module->consts[static_cast<std::size_t>(module->constant_slots[i].index)] = std::move(lists[i]);
        }
      }
      (void)vm.run(*module, module->main, {});
    } catch (...) {
      // A chunk that fails while running declares no variables: the interpreter has
      // returned its qubits, and neither the checker nor the session keeps its names.
      // What it did to spaces and actors before the error has happened and stays.
      checker->forget_last_variables();
      for (auto it = globals.begin(); it != globals.end();) {
        it = checker->info().globals.count(it->first) == 0 ? globals.erase(it) : std::next(it);
      }
      throw;
    }
  }
};

Engine::Engine(EngineOptions options) : impl_(std::make_unique<Impl>()) {
  impl_->shared.args = options.args;
  impl_->options = std::move(options);
}

int Engine::exit_status() const noexcept { return impl_->shared.exit_status; }

std::string Engine::math_report() const {
  const math::Backend* backend = impl_->shared.math;
  std::string text = "math backend: " + math::level_of(backend);
  if (backend != nullptr && backend->counts != nullptr) {
    const std::uint64_t ran = backend->counts->ran.load(std::memory_order_relaxed);
    const std::uint64_t back = backend->counts->handed_back.load(std::memory_order_relaxed);
    text += " (" + std::to_string(ran) + (ran == 1 ? " kernel" : " kernels") + " ran there, " + std::to_string(back) +
            " handed back to the CPU)";
  }
  return text;
}

std::optional<std::string> Engine::exit_error() const {
  if (!impl_->shared.exit_failed) return std::nullopt;
  return impl_->shared.exit_error;
}
Engine::~Engine() = default;

bool Engine::close(std::vector<Diagnostic>& diagnostics) {
  if (!impl_->system) return true;
  bool ok = true;
  for (const RootFailure& unsaved : impl_->system->shutdown()) {
    Diagnostic d;
    d.code = "E0900";
    d.message = "the state of " + unsaved.actor.str() + " was not saved: " + unsaved.error;
    diagnostics.push_back(std::move(d));
    ok = false;
  }
  return ok;
}

bool Engine::check(std::string_view source, std::vector<Diagnostic>& diagnostics) {
  std::vector<Diagnostic> found;
  const std::unique_ptr<ast::Program> program = parse(source, found);
  if (!has_errors(found)) join_library(*program, found);
  const bool ok = !has_errors(found) && check(*program, found);
  for (Diagnostic& d : found) diagnostics.push_back(std::move(d));
  return ok;
}

bool Engine::check(const ast::Program& program, std::vector<Diagnostic>& diagnostics) {
  Checker checker;
  return checker.check(program, diagnostics);
}

bool Engine::run(std::string_view source, std::vector<Diagnostic>& diagnostics) {
  std::vector<Diagnostic> found;
  std::unique_ptr<ast::Program> program = parse(source, found);
  std::vector<std::string> joined;
  if (!has_errors(found)) join_library(*program, found, impl_->library, &joined, impl_->names);
  const std::shared_ptr<const ModuleNames> names = program->names;
  if (has_errors(found)) {
    for (Diagnostic& d : found) diagnostics.push_back(std::move(d));
    return false;
  }
  for (Diagnostic& d : found) diagnostics.push_back(std::move(d));
  const std::size_t before = diagnostics.size();
  const bool ok = run(std::move(program), diagnostics);
  // The chunk's declarations are the session's once it has passed the check - whatever
  // happened when it ran (a run-time error is E0900) - and so are the modules it brought.
  bool checked = true;
  for (std::size_t i = before; i < diagnostics.size(); ++i) {
    checked = checked && (diagnostics[i].severity != Diagnostic::Severity::Error || diagnostics[i].code == "E0900");
  }
  if (checked) impl_->library.insert(impl_->library.end(), joined.begin(), joined.end());
  if (checked && names) impl_->names = names;
  return ok;
}

bool Engine::run(std::unique_ptr<ast::Program> program, std::vector<Diagnostic>& diagnostics) {
  std::vector<Diagnostic> found;
  if (!impl_->checker) {
    impl_->checker = std::make_shared<Checker>();
    native::every_part(impl_->shared.parts);
  }
  (void)impl_->checker->check(*program, found);
  // A function written in C++ is compiled with the program: the interpreter has no C++ to call.
  for (const ast::Item& item : program->items) {
    if (has_errors(found)) break;
    if (item.kind != ast::Item::Kind::Func || !item.func->external) continue;
    Diagnostic d;
    d.code = "E0802";
    d.message = "`" + item.func->name + "` is written in C++: a program that calls C++ runs compiled";
    d.hint = "`conforma build`, or `conforma run`, which builds the program and runs it";
    d.span = item.func->span;
    found.push_back(std::move(d));
  }
  if (!has_errors(found)) {
    const auto runtime_error = [&found](const std::string& message, Span span) { found.push_back(run_time_error(message, span)); };
    try {
      impl_->load_and_run(std::move(program));
    } catch (const RuntimeError& e) {
      runtime_error(e.what(), e.span);
    } catch (const std::exception& e) {
      runtime_error(e.what(), Span{});
    }
    if (impl_->system) {
      try {
        impl_->system->run_until_idle();
      } catch (const std::exception& e) {  // GCOVR_EXCL_START: run_until_idle throws only when memory runs out
        runtime_error(std::string("while the actors finished: ") + e.what(), Span{});
      }  // GCOVR_EXCL_STOP
    }
  }
  const bool ok = !has_errors(found);
  for (Diagnostic& d : found) diagnostics.push_back(std::move(d));
  return ok;
}

void Engine::Impl::run_native(const native::Program& program, void (*main)(native::Ctx&)) {
  for (const native::Part part : program.parts) part(shared.parts);
  shared.programs.push_back(unpack_declarations(program.declarations));
  const ast::Program& declarations = *shared.programs.back();
  validate(declarations);
  declare(declarations);
  // The program's threads also share out the loops of its kernels (`par_collect`).
  if (threads > 1) shared.kernels = system->loops();
  for (const ast::Item& item : declarations.items) {
    if (item.kind != ast::Item::Kind::Actor) continue;
    const std::string& name = item.actor->name;
    const native::ActorEntry* entry = nullptr;
    for (const native::ActorEntry& candidate : program.actors) {
      if (candidate.name == name) entry = &candidate;
    }
    if (entry == nullptr) throw RuntimeError("the compiled program has no code for the actor `" + name + "`", item.actor->span);
    const Shared* code_base = &shared;
    const std::function<std::unique_ptr<native::NativeActor>()> make = entry->make;
    // A copy of the fields, held by the factory and each activation: the program handed in may be gone before an actor
    // is first activated, as a library's is once `open_native` returns.
    const auto fields = std::make_shared<const std::vector<StateField>>(entry->fields);
    system->register_virtual_actor(
        name,
        [code_base, name, fields, make](const ActorId&) {
          return std::make_unique<NativeActorHost>(code_base, name, fields, make());
        },
        actor_options(*item.actor));
  }
  if (main == nullptr) return;
  NativeCtx ctx(shared, *system, "main", nullptr);
  try {
    main(ctx);
    ctx.flush();
  } catch (...) {
    ctx.abandon();
    throw;
  }
}

native::Ctx* Engine::open_native(const native::Program& program, std::vector<Diagnostic>& diagnostics) {
  try {
    impl_->run_native(program, nullptr);  // the actors are registered; the statements run below, in the kept context
    impl_->exported = std::make_unique<NativeCtx>(impl_->shared, *impl_->system, "main", nullptr);
    if (program.main != nullptr) {
      try {
        program.main(*impl_->exported);
        impl_->exported->flush();
      } catch (...) {
        impl_->exported->abandon();
        throw;
      }
    }
  } catch (const RuntimeError& e) {
    diagnostics.push_back(run_time_error(e.what(), e.span));
    impl_->exported.reset();
    return nullptr;
  } catch (const std::exception& e) {
    diagnostics.push_back(run_time_error(e.what()));
    impl_->exported.reset();
    return nullptr;
  }
  if (!settle_native(diagnostics)) impl_->exported.reset();
  return impl_->exported.get();
}

bool Engine::settle_native(std::vector<Diagnostic>& diagnostics) {
  if (!impl_->system) return true;
  try {
    impl_->system->run_until_idle();
  } catch (const std::exception& e) {  // GCOVR_EXCL_START: run_until_idle throws only when memory runs out
    diagnostics.push_back(run_time_error(std::string("while the actors worked: ") + e.what()));
    return false;
  }  // GCOVR_EXCL_STOP
  return true;
}

bool Engine::run_native(const native::Program& program, std::vector<Diagnostic>& diagnostics) {
  bool ran = false;
  try {
    impl_->run_native(program, program.main);
    ran = true;
  } catch (const RuntimeError& e) {
    diagnostics.push_back(run_time_error(e.what(), e.span));
  } catch (const std::exception& e) {
    diagnostics.push_back(run_time_error(e.what()));
  }
  return settle_native(diagnostics) && ran;
}

// --- the library side of conforma/native.hpp ---------------------------------------------
namespace native {

void fail(const std::string& message, Span where) { throw Failure(message, where); }

const char kStackUsedUp[] = "the call stack is used up: calls are nested too deep (a recursion without an end?)";

void fail_stack(Span where) { throw Failure(kStackUsedUp, where); }

void fail_index(std::int64_t i, std::size_t size, Span where) {
  throw Failure("index " + std::to_string(i) + " is outside 0 .. " + std::to_string(size) + " (exclusive)", where);
}

double as_double(const RuntimeValue& value) { return to_double(value); }
std::int64_t as_int(const RuntimeValue& value) { return to_int(value); }
const std::string& as_text(const RuntimeValue& value) { return to_text(value); }
std::vector<double> as_vec(const RuntimeValue& value) { return to_vec(value); }
std::vector<std::uint8_t> as_bytes(const RuntimeValue& value) { return to_bytes(value); }
const RecordV& as_record(const RuntimeValue& value, std::size_t parts) {
  const RecordV& record = to_record(value, "a struct or an enum value");
  if (record.fields.size() < parts) throw std::runtime_error("a record with " + std::to_string(parts) + " value(s) is needed here");
  return record;
}
std::shared_ptr<const RecordType> record_type(std::string name, bool is_enum, std::vector<std::string> names) {
  auto type = std::make_shared<RecordType>();
  type->name = std::move(name);
  type->is_enum = is_enum;
  (is_enum ? type->variants : type->fields) = std::move(names);
  return type;
}
void fail_shift(const std::string& count, int bits, Span where) {
  throw Failure("a shift count of " + count + " is outside 0 .. " + std::to_string(bits - 1), where);
}
void fail_key(const std::string& key, Span where) { throw Failure("the map has no entry for the key " + key, where); }
void fail_slice(std::int64_t from, std::int64_t to, std::size_t size, Span where) {
  throw Failure("slice " + std::to_string(from) + " .. " + std::to_string(to) + " is outside 0 .. " + std::to_string(size), where);
}
void fail_int(double value, Span where) {
  // Called only for a value int_of refuses, which is what to_int refuses: the interpreter's message.
  throw Failure("the number " + format_double(value) + " has no integer value", where);
}

double dot(const std::vector<double>& a, const std::vector<double>& b, Span where) {
  if (a.size() != b.size()) throw Failure("the two vectors have different sizes", where);
  return conforma::dot(a, b);
}
double norm(const std::vector<double>& a) { return conforma::norm(a); }

namespace {
/// The errors as text, each with its line of the program: the generated code carries the lines an error can point at.
std::string rendered(const std::vector<Diagnostic>& diagnostics, const Program& program) {
  std::string out;
  for (const Diagnostic& d : diagnostics) {
    const auto file = std::find_if(program.sources.begin(), program.sources.end(), [&d](const SourceText& s) { return s.file == d.span.file; });
    out += file != program.sources.end() ? render(d, file->text, file->name) : render(d, {}, "<program>");
  }
  return out;
}
}  // namespace

int run(const Program& program, int argc, char** argv) {
  // The engine's own settings come first; the first argument that is not one of them, and
  // everything after it or after `--`, is the program's.
  EngineOptions options;
  int i = 1;
  for (; i < argc; ++i) {
    const std::string arg = argv[i];
    const bool has_value = i + 1 < argc;
    if (arg == "--seed" && has_value) {
      options.seed = std::strtoull(argv[++i], nullptr, 10);
    } else if (arg == "--threads" && has_value) {
      const std::string threads = argv[++i];
      options.threads = threads == "all" ? processors() : static_cast<unsigned>(std::strtoul(threads.c_str(), nullptr, 10));
    } else if (arg == "--store" && has_value) {
      options.store = argv[++i];
    } else {
      if (arg == "--") ++i;
      break;
    }
  }
  for (; i < argc; ++i) options.args.emplace_back(argv[i]);
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
  if (options.threads && *options.threads > 0) {
    std::fprintf(stderr, "error: --threads %u: a WebAssembly program has no pool of threads; its actors run on one thread (--threads 0)\n",
                 *options.threads);
    return 2;
  }
#endif
  Engine engine(options);
  std::vector<Diagnostic> diagnostics;
  bool ok = engine.run_native(program, diagnostics);
  ok = engine.close(diagnostics) && ok;  // the actors' state is written before the run is reported
  std::fflush(stdout);
  std::fprintf(stderr, "%s", rendered(diagnostics, program).c_str());
  for (const RootFailure& failure : engine.root_failures()) {
    std::fprintf(stderr, "actor %s failed: %s\n", failure.actor.str().c_str(), failure.error.c_str());
  }
  if (!ok) return 1;
  if (const auto error = engine.exit_error()) std::fprintf(stderr, "error: %s\n", error->c_str());
  return engine.exit_status();
}

// --- exported functions ---------------------------------------------------------------------
namespace {

/// The program of the exported functions and its engine, made at the first call. Read and
/// changed only by the caller that holds `export_busy`.
struct Exported {
  Program program;
  std::unique_ptr<Engine> engine;
  Ctx* ctx = nullptr;
  std::string start_error;  ///< why the engine did not start
};
std::atomic<bool> export_busy{false};
Exported* exported = nullptr;
thread_local std::string export_error;
thread_local std::vector<std::uint8_t> export_bytes;
thread_local bool export_inside = false;  ///< this thread is in a call: one more would wait for itself

}  // namespace

std::vector<std::uint8_t>& export_result() { return export_bytes; }

ExportCall::ExportCall(void (*build)(Program&)) {
  if (export_inside) {
    export_error = "error: an exported function was called while another ran on the same thread (from C++ the program called)\n";
    return;
  }
  bool expected = false;
  while (!export_busy.compare_exchange_weak(expected, true, std::memory_order_acquire, std::memory_order_relaxed)) {
    expected = false;
    spin_pause();
  }
  holds_ = true;
  export_inside = true;
  export_error.clear();
  if (exported == nullptr) {
    exported = new Exported;
    build(exported->program);
    exported->engine = std::make_unique<Engine>(EngineOptions{});
    std::vector<Diagnostic> diagnostics;
    exported->ctx = exported->engine->open_native(exported->program, diagnostics);
    exported->start_error = rendered(diagnostics, exported->program);
    if (exported->ctx == nullptr && exported->start_error.empty()) exported->start_error = "error: the program did not start\n";
  }
  ctx_ = exported->ctx;
  if (ctx_ == nullptr) {
    export_error = exported->start_error;
  } else {
    ctx_->stack_limit = stack_floor();  // the stack of the thread that calls
  }
}

ExportCall::~ExportCall() {
  if (!holds_) return;
#if defined(__EMSCRIPTEN__)
  std::fflush(stdout);  // what the call printed is on the console before JavaScript goes on
#endif
  export_inside = false;
  export_busy.store(false, std::memory_order_release);
}

void ExportCall::done() {
  std::vector<Diagnostic> diagnostics;
  if (!exported->engine->settle_native(diagnostics)) export_error = rendered(diagnostics, exported->program);
}

void ExportCall::failed(const std::exception& error) {
  if (ctx_ != nullptr) static_cast<NativeCtx*>(ctx_)->abandon();
  if (const auto* failure = dynamic_cast<const Failure*>(&error)) {
    export_error = rendered({Diagnostic{Diagnostic::Severity::Error, "E0900", failure->what(), failure->span, {}}}, exported->program);
  } else {
    export_error = std::string("error: ") + error.what() + "\n";
  }
}

}  // namespace native
}  // namespace conforma

// What C and JavaScript read after calling an exported function, and how they end the program.
extern "C" {
#if defined(__EMSCRIPTEN__)
#define CONFORMA_EXPORT EMSCRIPTEN_KEEPALIVE
#else
#define CONFORMA_EXPORT __attribute__((visibility("default")))
#endif
/// What went wrong in the last call on this thread, as the command line reports it; null
/// when nothing did.
CONFORMA_EXPORT const char* conforma_error(void) {
  return conforma::native::export_error.empty() ? nullptr : conforma::native::export_error.c_str();
}
/// The String, Bytes or list the last call on this thread gave: its bytes, as many as that
/// call's result says (a list: items of the list's type, one after another).
CONFORMA_EXPORT const void* conforma_result(void) { return conforma::native::export_bytes.data(); }
/// Ends the program the exported functions belong to: its actors are passivated and their
/// state written, as when a program ends. A call after this starts it again.
CONFORMA_EXPORT void conforma_close(void) {
  using namespace conforma::native;
  if (export_inside) {
    export_error = "error: conforma_close() was called while an exported function ran on the same thread\n";
    return;
  }
  bool expected = false;
  while (!export_busy.compare_exchange_weak(expected, true, std::memory_order_acquire, std::memory_order_relaxed)) {
    expected = false;
    conforma::spin_pause();
  }
  export_error.clear();
  if (exported != nullptr) {
    std::vector<conforma::Diagnostic> diagnostics;
    if (exported->ctx != nullptr && !exported->engine->close(diagnostics)) export_error = rendered(diagnostics, exported->program);
    delete exported;
    exported = nullptr;
  }
  export_busy.store(false, std::memory_order_release);
}
}

namespace conforma {

#if defined(__EMSCRIPTEN__)
// Emscripten 3.1.6 starts a program at the symbol `main`, and the compiler it is packaged
// with (clang 15) names a `main` that takes arguments `__main_argc_argv`: on its own the
// program would be loaded and never started. This `main` hands over to that one. Both are
// weak: where the compiler keeps the name, the program's own `main` takes the place of this one.
extern "C" {
__attribute__((weak)) int __main_argc_argv(int argc, char** argv);
__attribute__((weak)) int conforma_wasm_main(int argc, char** argv) __asm__("main");
int conforma_wasm_main(int argc, char** argv) { return __main_argc_argv(argc, argv); }

// The loader calls this when the stack of the JavaScript engine ended before the check in
// native::enter saw the module's own stack end, so that such a program ends as every
// other that nests its calls too deep: what it wrote is written, then the error (without
// the line, which only the check knows).
EMSCRIPTEN_KEEPALIVE void conforma_stack_used_up() {
  std::fflush(nullptr);
  std::fprintf(stderr, "error[E0900]: %s\n", conforma::native::kStackUsedUp);
  std::fflush(stderr);
}
}
#endif

std::vector<TraceEvent> Engine::take_trace() {
  std::vector<TraceEvent> events;
  if (!impl_->system || !impl_->options.trace) return events;
  impl_->system->run_until_idle();
  const RuntimeValue reply = request(*impl_->system, ActorId{kTrace, "main"}, "Take");
  for (const RuntimeValue& entry : std::get<ValueList>(reply.v)) {
    const ValueList& fields = std::get<ValueList>(entry.v);
    TraceEvent event;
    event.seq = static_cast<std::uint64_t>(to_int(fields.at(0)));
    event.kind = to_text(fields.at(1));
    event.actor = to_text(fields.at(2));
    event.text = to_text(fields.at(3));
    events.push_back(std::move(event));
  }
  std::stable_sort(events.begin(), events.end(), [](const TraceEvent& a, const TraceEvent& b) { return a.seq < b.seq; });
  return events;
}

std::string Engine::ir() const {
  std::string out;
  for (std::size_t i = 0; i < impl_->shared.modules.size(); ++i) {
    if (impl_->shared.modules.size() > 1) out += "; chunk " + std::to_string(i + 1) + "\n";
    out += ir::print(*impl_->shared.modules[i]);
  }
  return out;
}

std::string Engine::export_qasm() {
  if (!impl_->system) return {};
  impl_->system->run_until_idle();
  return to_text(request(*impl_->system, executor_id(), "Qasm"));
}

std::optional<RuntimeValue> Engine::global(const std::string& name) const {
  const auto it = impl_->globals.find(name);
  if (it == impl_->globals.end()) return std::nullopt;
  return it->second;
}

std::vector<RootFailure> Engine::root_failures() const {
  return impl_->system ? impl_->system->root_failures() : std::vector<RootFailure>{};
}

ActorSystem* Engine::system() noexcept { return impl_->system.get(); }

}  // namespace conforma
