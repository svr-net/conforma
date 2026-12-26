// Conforma - the runtime interface of natively compiled programs.
//
// `conforma build` turns a checked program into one C++ translation unit
// that includes this header and links the Conforma library. The generated
// code is typed: an Int is a std::int64_t, a Float a double, a String a
// std::string, a List<T> a std::vector<T>, a U8 a std::uint8_t (Bytes is a
// std::vector<std::uint8_t>), a struct a C++ struct, an enum a std::variant,
// an Option<T> a std::optional<T>, a Map<K, V> a hash map, and arithmetic,
// control flow, indexing, field access, matching and calls between the
// program's functions are plain C++ with no interpreter in between.
//
// What the engine owns - spaces and their index, actors and messages, the
// quantum machine - is reached through `Ctx`, whose operations are the very
// ones the interpreter executes (src/engine.cpp implements both on one
// class), so a native program and an interpreted one do the same thing in
// the same order. Values of the engine's own types (points, hits, routes,
// qubits, bits, angles, durations, actor references, futures) are held as
// RuntimeValue; `box` and `unbox` convert at that boundary.
//
// The binary carries what it needs and no more. Its declarations (spaces,
// gates, calibrations, `quantum` and `system` settings, actor options) are
// bytes, applied at start-up exactly as the interpreter applies them; the
// parts of the runtime it uses are named in it, and the linker leaves the
// others out; and of its source it has the lines a run-time error can be at.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "conforma/ast.hpp"
#include "conforma/math.hpp"
#include "conforma/par.hpp"
#include "conforma/quantum.hpp"
#include "conforma/value.hpp"

namespace conforma::native {

using conforma::int128;
using conforma::uint128;
/// An I128 or a U128. (The C++ library may not count them as integral types, so each
/// operation on them is written out below.)
template <class T>
inline constexpr bool is_wide_int = std::is_same_v<T, int128> || std::is_same_v<T, uint128>;

/// A run-time error with the place in the source where it happened.
class Failure : public std::runtime_error {
 public:
  Failure(const std::string& message, Span where) : std::runtime_error(message), span(where) {}
  Span span;
};

[[noreturn]] void fail(const std::string& message, Span where);

/// One quantum statement with its operands already evaluated.
struct QStmt {
  quantum::Instr::Kind kind = quantum::Instr::Kind::Gate;
  std::string name;                     ///< gate or channel name; "prob" for prob(); the space of a swap kernel
  std::vector<quantum::Modifier> mods;
  std::vector<double> params;           ///< gate parameters, channel strength, delay length in seconds
  std::vector<RuntimeValue> operands;   ///< qubits or registers; the two vectors of a swap kernel
  std::string text;                     ///< the Pauli string of expect
};

/// What the engine does for a running piece of native code. One Ctx belongs
/// to one activation: the top level, or one handler call of one actor.
class Ctx {
 public:
  virtual ~Ctx() = default;

  const char* stack_limit = nullptr;  ///< the lowest address the call stack may reach on this thread
  bool pending = false;  ///< quantum instructions are waiting to be sent
  double dt = 1e-9;      ///< seconds per `dt`, from the program's `quantum { dt: ... }`

  /// Sends the waiting quantum instructions, as the interpreter does when a function returns.
  void settle_pending() {
    if (pending) flush();
  }
  virtual void flush() = 0;

  // Values of the engine's own types: the interpreter's operators and built-ins.
  /// A built-in called with the `n` values at `args`, read where they are: the caller keeps them, the built-in copies
  /// what it keeps. Generated code calls it with a `{...}` list, whose values are made where the call stands (on the
  /// stack) and passed with no copy and no allocation.
  virtual RuntimeValue builtin_of(const char* name, const RuntimeValue* args, std::size_t n, Span where) = 0;
  RuntimeValue builtin(const char* name, std::initializer_list<RuntimeValue> args, Span where) {
    return builtin_of(name, args.begin(), args.size(), where);
  }
  virtual RuntimeValue binary(const char* op, const RuntimeValue& a, const RuntimeValue& b, Span where) = 0;
  virtual RuntimeValue unary(const char* op, const RuntimeValue& a, Span where) = 0;
  virtual RuntimeValue index(const RuntimeValue& base, const RuntimeValue& at, Span where) = 0;
  virtual RuntimeValue field(const RuntimeValue& base, const char* name, Span where) = 0;
  virtual void print(std::string line) = 0;

  // Geometric queries: `source` is nearest, hop, refine, take, within, arc or exact.
  virtual RuntimeValue route(const char* source, const char* space, std::vector<RuntimeValue> args, Span where) = 0;

  // Actors.
  virtual RuntimeValue self(Span where) = 0;
  virtual void tell(const RuntimeValue& to, const char* message, std::vector<RuntimeValue> args, Span where) = 0;
  virtual RuntimeValue ask(const RuntimeValue& to, const char* message, std::vector<RuntimeValue> args, Span where) = 0;
  virtual RuntimeValue await(const RuntimeValue& future, Span where) = 0;

  // Qubits and quantum instructions.
  virtual RuntimeValue qalloc(std::int64_t n, bool is_register, Span where) = 0;
  virtual void qrelease(RuntimeValue& held, Span where) = 0;
  virtual void quantum(const QStmt& stmt, Span where) = 0;
  virtual RuntimeValue qmeasure(const RuntimeValue& target, Span where) = 0;
  virtual RuntimeValue qvalue(const QStmt& stmt, Span where) = 0;
  virtual void box_begin(const RuntimeValue& duration, Span where) = 0;
  virtual void box_end(Span where) = 0;
  virtual void dur_begin() = 0;
  virtual RuntimeValue dur_end(Span where) = 0;

  /// The calls of a loop whose items do not depend on each other (`par_collect`): `body`
  /// runs over ranges that together cover the items [0, n), each range with the Ctx of the
  /// thread that runs it, and this returns once all have run. An error a range throws is
  /// thrown here; of several, that of the range that comes first. The threads that have
  /// nothing else to do take ranges, also of a loop started inside a range of another one.
  /// Without a pool of threads: body(*this, 0, n), on this thread.
  virtual void parallel(std::size_t n, const std::function<void(Ctx&, std::size_t, std::size_t)>& body) = 0;

  /// The backend `math { backend: ... }` names, offered every fused kernel first; null for
  /// `cpu`: the compiled loops.
  virtual const math::Backend* math_backend() const = 0;
};

[[noreturn]] void fail_stack(Span where);

/// Stands at the start of every function of the program: a recursion without
/// an end is reported instead of running off the stack. One comparison; the
/// depth a program may reach is what the thread's stack holds.
#if defined(__EMSCRIPTEN__)
[[gnu::always_inline]]
#endif
inline void enter(const Ctx& ctx, Span where) {
#if defined(__EMSCRIPTEN__)
  // A WebAssembly function keeps on the stack in the module's memory only the values whose
  // address is taken; one that keeps none there would never be seen to go deeper. These
  // bytes belong to the function this is part of, so every call takes its share.
  volatile char depth[32];
  depth[0] = 0;
#endif
#if defined(__GNUC__) || defined(__clang__)
  const char* here = static_cast<const char*>(__builtin_frame_address(0));
#else
  const char marker = 0;
  const char* here = &marker;
#endif
  if (here < ctx.stack_limit) [[unlikely]] fail_stack(where);
}

/// The state and handlers of one activation of an actor declared in the program.
class NativeActor {
 public:
  virtual ~NativeActor() = default;
  /// Runs the state initialisers in the order they were declared, of the fields that
  /// `restored` (by field, in that order) does not mark as read from a stored state.
  virtual void init(Ctx& ctx, const std::vector<bool>& restored) = 0;
  /// Number of parameters of the handler of `message`, or -1 when there is none.
  virtual int arity(std::string_view message) const = 0;
  virtual RuntimeValue receive(Ctx& ctx, std::string_view message, const ValueList& args) = 0;
  /// The state as name, value, name, value, ...
  virtual void save(ValueList& out) const = 0;
  virtual void load(const std::string& name, const RuntimeValue& value) = 0;
};

struct ActorEntry {
  std::string name;
  std::function<std::unique_ptr<NativeActor>()> make;
  std::vector<StateField> fields;  ///< the state, as its snapshot names it: name, type, shape
};

/// The parts of the runtime that not every program needs. A compiled program is linked with those it names in
/// `Program::parts`, which `conforma build` finds out, and the linker leaves the code of the others out of it.
struct Parts;
using Part = void (*)(Parts&);
void spaces(Parts& parts);    ///< `space`: the index, the conformal field, entities and queries
void qubits(Parts& parts);    ///< the quantum machine, gates and calibrations
void algebra(Parts& parts);   ///< `ga_...`
void grammars(Parts& parts);  ///< `grammar_...`: a grammar learned from read sentences
void links(Parts& parts);     ///< `links_...`: a dictionary of links

/// The lines of one file that an error of the run can point at, each at its number (the others are empty).
struct SourceText {
  int file = 0;  ///< Span::file
  std::string_view name;
  std::string_view text;
};

struct Program {
  std::vector<SourceText> sources;
  std::string_view declarations;  ///< the settings, spaces, gates and actors' options, as pack_declarations wrote them
  std::vector<Part> parts;
  std::vector<ActorEntry> actors;
  void (*main)(Ctx&) = nullptr;
};

/// Runs a compiled program. `--seed N`, `--threads N` and `--store DIR` come first, as for
/// `conforma run`; the first argument that is none of them, and all after it or after `--`,
/// are the program's own (`args()`). Returns the exit status: what `main` returned, 0 for a
/// program without one, 1 after a run-time error or a `main` that returned an Err.
int run(const Program& program, int argc, char** argv);

// --- a program whose functions C and JavaScript call (`export def`) ----------------------

/// One call of an exported function, from C or JavaScript. The first call of the process
/// builds the program (`build`) and starts its engine: the declarations applied, the
/// statements outside functions run, once. The engine stays for the calls that follow,
/// until conforma_close(). One call runs at a time: a call made while another runs waits
/// for it, spinning on an atomic flag (no lock); one made from inside a call on the same
/// thread (by C++ the program calls) fails instead. What went wrong in the call, or in the
/// start, is what conforma_error() gives until the next call on the thread.
class ExportCall {
 public:
  explicit ExportCall(void (*build)(Program&));
  ~ExportCall();
  ExportCall(const ExportCall&) = delete;
  ExportCall& operator=(const ExportCall&) = delete;

  /// The context to run the call in; null when the engine did not start, or the call was
  /// made from inside another.
  Ctx* ctx() const noexcept { return ctx_; }
  /// The call returned: the actors work until none has anything to do.
  void done();
  /// The call ended in an error: its message, with the place for a run-time error.
  void failed(const std::exception& error);

 private:
  Ctx* ctx_ = nullptr;
  bool holds_ = false;  ///< this call holds the flag, and lets it go when it ends
};

/// The bytes an exported function that gives a String, Bytes or a list hands back
/// (conforma_result()); they stay until the next call on the thread.
std::vector<std::uint8_t>& export_result();

/// Keeps a String, Bytes or a list where conforma_result() finds it; gives its length in
/// bytes (a String, Bytes) or items (a list).
inline std::size_t give(const std::string& text) {
  std::vector<std::uint8_t>& out = export_result();
  out.assign(text.begin(), text.end());
  return text.size();
}
template <class T>
std::size_t give(const std::vector<T>& items) {
  static_assert(std::is_arithmetic_v<T> && !std::is_same_v<T, bool>, "a list C and JavaScript take holds numbers");
  std::vector<std::uint8_t>& out = export_result();
  out.resize(items.size() * sizeof(T));
  if (!items.empty()) std::memcpy(out.data(), items.data(), out.size());
  return items.size();
}

// --- conversions between typed values and RuntimeValue ---------------------------------

double as_double(const RuntimeValue& value);       ///< Int, Float, Bool, Angle, Duration, bits
std::int64_t as_int(const RuntimeValue& value);    ///< Int, Bool, bits, an integral Float; the 64 bits of a U64
std::vector<std::uint8_t> as_bytes(const RuntimeValue& value);
/// The record a boxed struct or enum value is; it holds at least `parts` values.
const RecordV& as_record(const RuntimeValue& value, std::size_t parts);
/// What `print` shows for the values of a struct (its field names) or an enum (its variants).
std::shared_ptr<const RecordType> record_type(std::string name, bool is_enum, std::vector<std::string> names);
/// The layout of a type's packed values, from the text the compiler wrote: the second
/// argument of the built-ins `pack` and `unpack`.
RuntimeValue layout(std::string_view text);
const std::string& as_text(const RuntimeValue& value);
std::vector<double> as_vec(const RuntimeValue& value);
/// The integer value of a Float as `int`, `floor`, `ceil` and `round` give it.
[[noreturn]] void fail_int(double value, Span where);
inline std::int64_t int_of(double value, Span where) {
  if (std::isfinite(value) && std::fabs(value) < 9.2e18) return static_cast<std::int64_t>(value);
  fail_int(value, where);
}

struct Unit {
  friend bool operator==(const Unit&, const Unit&) = default;
};

template <class T, class = void>
struct Boxer;  // specialised below; generated code adds its own structs and enums

template <class T>
RuntimeValue box(const T& value) {
  return Boxer<T>::box(value);
}
// A value that is not read again (what a call gave, or a variable read for the last time) moves into the box: the
// bytes, the text or the numbers are not copied.
inline RuntimeValue box(std::vector<std::uint8_t>&& bytes) { return BytesV{std::move(bytes)}; }
inline RuntimeValue box(std::string&& text) { return RuntimeValue(std::move(text)); }
inline RuntimeValue box(std::vector<double>&& numbers) { return RuntimeValue(std::move(numbers)); }
template <class T>
RuntimeValue box(std::vector<T>&& items) {
  ValueList out;
  out.reserve(items.size());
  for (std::size_t i = 0; i < items.size(); ++i) {
    if constexpr (std::is_same_v<T, bool>) {
      out.emplace_back(static_cast<bool>(items[i]));
    } else {
      out.push_back(box(std::move(items[i])));
    }
  }
  return out;
}

template <class T>
T unbox(const RuntimeValue& value) {
  return Boxer<T>::unbox(value);
}

template <>
struct Boxer<Unit> {
  static RuntimeValue box(Unit) { return UnitV{}; }
  static Unit unbox(const RuntimeValue&) { return Unit{}; }
};
template <>
struct Boxer<bool> {
  static RuntimeValue box(bool b) { return b; }
  static bool unbox(const RuntimeValue& v) { return v.as<bool>(); }
};
template <>
struct Boxer<std::int64_t> {
  static RuntimeValue box(std::int64_t i) { return i; }
  static std::int64_t unbox(const RuntimeValue& v) { return as_int(v); }
};
template <>
struct Boxer<double> {
  static RuntimeValue box(double d) { return d; }
  static double unbox(const RuntimeValue& v) { return as_double(v); }
};
template <>
struct Boxer<float> {  // an F32 is held as the double of the same value
  static RuntimeValue box(float f) { return static_cast<double>(f); }
  static float unbox(const RuntimeValue& v) { return static_cast<float>(as_double(v)); }
};
template <>
struct Boxer<std::string> {
  static RuntimeValue box(const std::string& s) { return s; }
  static std::string unbox(const RuntimeValue& v) { return as_text(v); }
};
template <>
struct Boxer<RuntimeValue> {
  static RuntimeValue box(const RuntimeValue& v) { return v; }
  static RuntimeValue unbox(const RuntimeValue& v) { return v; }
};
template <>
struct Boxer<std::vector<double>> {
  static RuntimeValue box(const std::vector<double>& v) { return v; }
  static std::vector<double> unbox(const RuntimeValue& v) { return as_vec(v); }
};
template <class T>
struct Boxer<std::vector<T>> {
  static RuntimeValue box(const std::vector<T>& xs) {
    ValueList out;
    out.reserve(xs.size());
    for (std::size_t i = 0; i < xs.size(); ++i) out.push_back(Boxer<T>::box(static_cast<T>(xs[i])));
    return out;
  }
  static std::vector<T> unbox(const RuntimeValue& v) {
    std::vector<T> out;
    if (const auto* numbers = std::get_if<std::vector<double>>(&v.v)) {
      out.reserve(numbers->size());
      for (const double x : *numbers) out.push_back(Boxer<T>::unbox(RuntimeValue(x)));
      return out;
    }
    const ValueList& list = v.as<ValueList>();
    out.reserve(list.size());
    for (const RuntimeValue& item : list) out.push_back(Boxer<T>::unbox(item));
    return out;
  }
};

/// U8, U16, U32, I8, I16, I32: an Int inside the type's range when boxed.
template <class T>
inline constexpr bool is_narrow_int = std::is_integral_v<T> && !std::is_same_v<T, bool> && !std::is_same_v<T, std::int64_t> &&
                                      !std::is_same_v<T, std::uint64_t> && !is_wide_int<T>;
template <class T>
struct Boxer<T, std::enable_if_t<is_narrow_int<T>>> {
  static RuntimeValue box(T x) { return static_cast<std::int64_t>(x); }
  static T unbox(const RuntimeValue& v) { return static_cast<T>(as_int(v)); }
};
template <>
struct Boxer<std::uint64_t> {
  static RuntimeValue box(std::uint64_t x) { return x; }
  static std::uint64_t unbox(const RuntimeValue& v) { return static_cast<std::uint64_t>(as_int(v)); }
};
/// An integer of 128 bits from a boxed value: an Int with its sign carried up.
inline uint128 as_wide(const RuntimeValue& v) {
  if (const auto* w = std::get_if<I128V>(&v.v)) return static_cast<uint128>(w->v);
  if (const auto* w = std::get_if<U128V>(&v.v)) return w->v;
  if (const auto* u = std::get_if<std::uint64_t>(&v.v)) return *u;
  return static_cast<uint128>(static_cast<int128>(as_int(v)));
}
template <>
struct Boxer<int128> {
  static RuntimeValue box(int128 x) { return I128V{x}; }
  static int128 unbox(const RuntimeValue& v) { return static_cast<int128>(as_wide(v)); }
};
template <>
struct Boxer<uint128> {
  static RuntimeValue box(uint128 x) { return U128V{x}; }
  static uint128 unbox(const RuntimeValue& v) { return as_wide(v); }
};
template <>
struct Boxer<std::vector<std::uint8_t>> {
  static RuntimeValue box(const std::vector<std::uint8_t>& bytes) { return BytesV{bytes}; }
  static std::vector<std::uint8_t> unbox(const RuntimeValue& v) { return as_bytes(v); }
};
/// Array<T, N>: boxed as the list of its items, as the interpreter holds it; read back only
/// when the list holds N items.
template <class T, std::size_t N>
struct Boxer<std::array<T, N>> {
  static RuntimeValue box(const std::array<T, N>& xs) { return Boxer<std::vector<T>>::box(std::vector<T>(xs.begin(), xs.end())); }
  static std::array<T, N> unbox(const RuntimeValue& v) {
    const std::vector<T> items = Boxer<std::vector<T>>::unbox(v);
    if (items.size() != N) {
      throw std::runtime_error("an array of " + std::to_string(N) + " items cannot be made from " + std::to_string(items.size()));
    }
    std::array<T, N> out{};
    std::copy(items.begin(), items.end(), out.begin());
    return out;
  }
};

/// Option<T>: nothing, or one T.
/// A function kept as a value: what the name of a function, or a `fn`, gives where a value
/// is used. The values it took along are copies the callable holds; nothing is shared that
/// can change. Two functions are never equal, and a function has no boxed form to be read
/// back from: it prints as `<fn>`.
template <class Sig>
class Fn;
template <class R, class... A>
class Fn<R(A...)> {
 public:
  Fn() = default;
  template <class F>
    requires(!std::same_as<std::remove_cvref_t<F>, Fn>) && std::is_invocable_r_v<R, const F&, Ctx&, const A&...>
  Fn(F call) : call_(std::move(call)) {}  // NOLINT: implicit by design
  R operator()(Ctx& ctx, const A&... args) const { return call_(ctx, args...); }
  friend bool operator==(const Fn&, const Fn&) noexcept { return false; }

 private:
  std::function<R(Ctx&, const A&...)> call_;
};
template <class R, class... A>
struct Boxer<Fn<R(A...)>> {
  static RuntimeValue box(const Fn<R(A...)>&) { return FnV{}; }
  static Fn<R(A...)> unbox(const RuntimeValue&) { throw std::runtime_error("a function cannot be read from a boxed value"); }
};

/// Atomic<Int> (T = std::int64_t) and Atomic<U64> (T = std::uint64_t): a handle on one
/// AtomicCell, shared by every copy; each operation is one atomic instruction on its 64-bit
/// word (compare_exchange one compare-exchange), sequentially consistent, without a lock.
/// The interpreter does the same to the same cell, so a boxed Atomic is that cell.
template <class T>
class Atomic {
  static_assert(std::is_same_v<T, std::int64_t> || std::is_same_v<T, std::uint64_t>, "an Atomic holds an Int or a U64");

 public:
  Atomic() : Atomic(T{0}) {}
  explicit Atomic(T first) : cell_(std::make_shared<const AtomicCell>(static_cast<std::uint64_t>(first), std::is_unsigned_v<T>)) {}
  explicit Atomic(std::shared_ptr<const AtomicCell> cell) noexcept : cell_(std::move(cell)) {}

  T load() const noexcept { return static_cast<T>(cell_->bits.load(std::memory_order_seq_cst)); }
  Unit store(T value) const noexcept {
    cell_->bits.store(static_cast<std::uint64_t>(value), std::memory_order_seq_cst);
    return Unit{};
  }
  T exchange(T value) const noexcept { return static_cast<T>(cell_->bits.exchange(static_cast<std::uint64_t>(value), std::memory_order_seq_cst)); }
  T fetch_add(T value) const noexcept { return static_cast<T>(cell_->bits.fetch_add(static_cast<std::uint64_t>(value), std::memory_order_seq_cst)); }
  T fetch_sub(T value) const noexcept { return static_cast<T>(cell_->bits.fetch_sub(static_cast<std::uint64_t>(value), std::memory_order_seq_cst)); }
  /// Puts `desired` in if the value is `expected`; gives the value it found, so it swapped
  /// when that is `expected`. Never fails for no reason (the strong compare-exchange).
  T compare_exchange(T expected, T desired) const noexcept {
    std::uint64_t seen = static_cast<std::uint64_t>(expected);
    cell_->bits.compare_exchange_strong(seen, static_cast<std::uint64_t>(desired), std::memory_order_seq_cst);
    return static_cast<T>(seen);
  }
  const std::shared_ptr<const AtomicCell>& cell() const noexcept { return cell_; }
  /// The same cell (the language itself does not compare Atomics).
  friend bool operator==(const Atomic& a, const Atomic& b) noexcept { return a.cell_ == b.cell_; }

 private:
  std::shared_ptr<const AtomicCell> cell_;
};
template <class T>
struct Boxer<Atomic<T>> {
  static RuntimeValue box(const Atomic<T>& a) { return OpaqueV{a.cell()}; }
  static Atomic<T> unbox(const RuntimeValue& v) {
    const OpaqueV* opaque = std::get_if<OpaqueV>(&v.v);
    if (opaque != nullptr && atomic_cell(v) != nullptr) {
      return Atomic<T>(std::static_pointer_cast<const AtomicCell>(opaque->payload));
    }
    throw std::runtime_error(std::string("an Atomic is needed here, found ") + v.type_name());
  }
};

template <class T>
using Option = std::optional<T>;
template <class T>
struct Boxer<std::optional<T>> {
  static RuntimeValue box(const std::optional<T>& x) {
    RecordV r;
    r.type = option_type();
    if (x.has_value()) {
      r.tag = 1;
      r.fields.push_back(Boxer<T>::box(*x));
    }
    return r;
  }
  static std::optional<T> unbox(const RuntimeValue& v) {
    const RecordV& r = as_record(v, 0);
    if (r.tag == 0 || r.fields.empty()) return std::nullopt;
    return std::optional<T>(std::in_place, Boxer<T>::unbox(r.fields[0]));
  }
};

/// Result<T, E>: the value of a success, or the error of a failure.
template <class T, class E>
struct Result {
  std::variant<T, E> v;  ///< 0: Ok, 1: Err
  static Result ok(T value) {
    Result r;
    r.v.template emplace<0>(std::move(value));
    return r;
  }
  static Result err(E error) {
    Result r;
    r.v.template emplace<1>(std::move(error));
    return r;
  }
  bool is_ok() const noexcept { return v.index() == 0; }
  const T& value() const { return *std::get_if<0>(&v); }
  const E& error() const { return *std::get_if<1>(&v); }
  T& value() { return *std::get_if<0>(&v); }  // a case of a `match` on a result of its own: the value may move out
  E& error() { return *std::get_if<1>(&v); }
  friend bool operator==(const Result&, const Result&) = default;
};
template <class T, class E>
struct Boxer<Result<T, E>> {
  static RuntimeValue box(const Result<T, E>& x) {
    RecordV r;
    r.type = result_type();
    if (x.is_ok()) {
      if constexpr (!std::is_same_v<T, Unit>) r.fields.push_back(Boxer<T>::box(x.value()));
    } else {
      r.tag = 1;
      r.fields.push_back(Boxer<E>::box(x.error()));
    }
    return r;
  }
  static Result<T, E> unbox(const RuntimeValue& v) {
    const RecordV& r = as_record(v, 0);
    if (r.tag == 1) return Result<T, E>::err(Boxer<E>::unbox(as_record(v, 1).fields[0]));
    if constexpr (std::is_same_v<T, Unit>) {
      return Result<T, E>::ok(Unit{});
    } else {
      return Result<T, E>::ok(Boxer<T>::unbox(as_record(v, 1).fields[0]));
    }
  }
};

/// Map<K, V>: the same insertion-ordered hash map the interpreter uses. A key is an integer, a
/// String or a Bool, or a struct, an enum, an Option, a Result or a List made of them; the
/// structs and enums of a program have a `cf_key_hash` that `conforma build` writes.
template <class K>
std::size_t key_hash(const K& key);
template <class K>
struct KeyHash {
  std::size_t operator()(const K& key) const { return key_hash(key); }
};
template <class K, class V>
using Map = OrderedMap<K, V, KeyHash<K>>;
template <class K, class V>
struct Boxer<OrderedMap<K, V, KeyHash<K>>> {
  static RuntimeValue box(const Map<K, V>& m) {
    MapV out;
    out.entries.reserve(m.size());
    m.each([&out](const K& key, const V& value) { out.entries.slot(Boxer<K>::box(key)) = Boxer<V>::box(value); });
    return out;
  }
  static Map<K, V> unbox(const RuntimeValue& v) {
    Map<K, V> out;
    out.reserve(v.as<MapV>().entries.size());
    v.as<MapV>().entries.each([&out](const RuntimeValue& key, const RuntimeValue& value) {
      out.slot(Boxer<K>::unbox(key)) = Boxer<V>::unbox(value);
    });
    return out;
  }
};

/// A value held behind a pointer: what lets a struct or an enum hold a value
/// of its own type (a tree, a list cell). It copies and compares as the value.
template <class T>
class Box {
 public:
  Box() = default;
  Box(const T& value) : p_(new T(value)) {}             // NOLINT: implicit by design
  Box(T&& value) : p_(new T(std::move(value))) {}       // NOLINT: implicit by design
  Box(const Box& other) : p_(other.peek() ? new T(*other.peek()) : nullptr) {}
  Box(Box&& other) noexcept : p_(other.p_.exchange(nullptr, std::memory_order_relaxed)) {}
  ~Box() { delete p_.load(std::memory_order_relaxed); }
  Box& operator=(const Box& other) {
    if (this != &other) {
      T* copy = other.peek() ? new T(*other.peek()) : nullptr;  // before the old one goes: `other` may be inside it
      delete p_.exchange(copy, std::memory_order_acq_rel);
    }
    return *this;
  }
  Box& operator=(Box&& other) noexcept {
    if (this != &other) delete p_.exchange(other.p_.exchange(nullptr, std::memory_order_acq_rel), std::memory_order_acq_rel);
    return *this;
  }
  T& operator*() { return *ensure(); }
  const T& operator*() const { return *ensure(); }
  friend bool operator==(const Box& a, const Box& b) { return (!a.peek() && !b.peek()) || *a == *b; }

 private:
  T* peek() const noexcept { return p_.load(std::memory_order_acquire); }
  /// The value, made on first use. Several threads may read one value at once (the calls of
  /// `par_collect`): the one that makes it puts it in by compare-exchange, and a thread that
  /// comes second takes the one already there.
  T* ensure() const {
    if (T* p = peek()) return p;
    T* made = new T();
    T* none = nullptr;
    if (p_.compare_exchange_strong(none, made, std::memory_order_acq_rel, std::memory_order_acquire)) return made;
    delete made;
    return none;
  }
  mutable std::atomic<T*> p_{nullptr};
};

template <class T>
struct IsBox : std::false_type {};
template <class T>
struct IsBox<Box<T>> : std::true_type {};
template <class T>
struct IsOptional : std::false_type {};
template <class T>
struct IsOptional<std::optional<T>> : std::true_type {};
template <class T>
struct IsResult : std::false_type {};
template <class T, class E>
struct IsResult<Result<T, E>> : std::true_type {};
template <class T>
struct IsList : std::false_type {};
template <class T>
struct IsList<std::vector<T>> : std::true_type {};
template <class T, std::size_t N>
struct IsList<std::array<T, N>> : std::true_type {};
template <class T>
struct IsArray : std::false_type {};
template <class T, std::size_t N>
struct IsArray<std::array<T, N>> : std::true_type {};
/// An array of bytes, hashed as Bytes are.
template <class T>
struct IsByteArray : std::false_type {};
template <std::size_t N>
struct IsByteArray<std::array<std::uint8_t, N>> : std::true_type {};

template <class K>
std::size_t key_hash(const K& key) {
  if constexpr (std::is_same_v<K, std::string>) {
    return std::hash<std::string_view>{}(key);
  } else if constexpr (std::is_same_v<K, bool>) {
    return key ? 1 : 0;
  } else if constexpr (is_wide_int<K>) {  // as the interpreter hashes it
    const auto bits = static_cast<uint128>(key);
    return static_cast<std::size_t>(mix_key(static_cast<std::uint64_t>(bits) ^ mix_key(static_cast<std::uint64_t>(bits >> 64))));
  } else if constexpr (std::is_integral_v<K>) {
    return static_cast<std::size_t>(mix_key(static_cast<std::uint64_t>(key)));
  } else if constexpr (std::is_same_v<K, std::vector<std::uint8_t>> || IsByteArray<K>::value) {
    return hash_join(key.size(), std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char*>(key.data()), key.size())));
  } else if constexpr (IsList<K>::value) {
    std::size_t h = hash_join(0, key.size());
    for (const auto& item : key) h = hash_join(h, key_hash<typename K::value_type>(item));
    return h;
  } else if constexpr (IsOptional<K>::value) {
    return key.has_value() ? hash_join(1, key_hash(*key)) : hash_join(0, 0);
  } else if constexpr (IsResult<K>::value) {
    return key.v.index() == 0 ? hash_join(0, key_hash(std::get<0>(key.v))) : hash_join(1, key_hash(std::get<1>(key.v)));
  } else if constexpr (IsBox<K>::value) {
    return key_hash(*key);
  } else {
    return cf_key_hash(key);  // a struct or an enum of the program, found where its type is
  }
}

// --- ParMap, ParSet and ParIndex: the lock-free ordered store of par.hpp --------------------

/// The key of a value as bytes in its order, as the interpreter writes it (par::order_key):
/// U64 as itself, the other integers through int_word, Floats through float_word, texts
/// escaped, a list item by item, an Option or a Result as its variant's number and what it
/// holds; the structs and enums of a program have a `cf_order_key` that `conforma build` writes.
template <class T>
void order_key(std::string& out, const T& x) {
  if constexpr (std::is_same_v<T, bool>) {
    out.push_back(x ? 1 : 0);
  } else if constexpr (std::is_same_v<T, std::string>) {
    par::put_text(out, x);
  } else if constexpr (std::is_same_v<T, int128>) {
    const auto bits = static_cast<uint128>(x) ^ (static_cast<uint128>(1) << 127);
    par::put_word(out, static_cast<std::uint64_t>(bits >> 64));
    par::put_word(out, static_cast<std::uint64_t>(bits));
  } else if constexpr (std::is_same_v<T, uint128>) {
    par::put_word(out, static_cast<std::uint64_t>(x >> 64));
    par::put_word(out, static_cast<std::uint64_t>(x));
  } else if constexpr (std::is_same_v<T, std::uint64_t>) {
    par::put_word(out, x);
  } else if constexpr (std::is_integral_v<T>) {
    par::put_word(out, par::int_word(static_cast<std::int64_t>(x)));
  } else if constexpr (std::is_floating_point_v<T>) {
    par::put_word(out, par::float_word(static_cast<double>(x)));
  } else if constexpr (IsList<T>::value) {
    for (const auto& item : x) {
      out.push_back(1);
      order_key<typename T::value_type>(out, item);  // a List<Bool>'s item is a proxy in libc++
    }
    out.push_back(0);
  } else if constexpr (IsOptional<T>::value) {
    out.push_back(x.has_value() ? 1 : 0);
    if (x.has_value()) order_key(out, *x);
  } else if constexpr (IsResult<T>::value) {
    out.push_back(static_cast<char>(x.v.index()));
    if (x.v.index() == 0) {
      if constexpr (!std::is_same_v<std::remove_cvref_t<decltype(x.value())>, Unit>) order_key(out, x.value());
    } else {
      order_key(out, x.error());
    }
  } else if constexpr (IsBox<T>::value) {
    order_key(out, *x);
  } else if constexpr (std::is_same_v<T, Unit>) {
  } else {
    cf_order_key(out, x);  // a struct or an enum of the program, found where its type is
  }
}

/// The coordinates of a point as words in the order of each coordinate: a number, or a
/// struct of numbers of the program (`cf_z_words`, written by `conforma build`).
template <class T>
void z_words(std::vector<std::uint64_t>& out, const T& x) {
  if constexpr (std::is_same_v<T, std::uint64_t>) {
    out.push_back(x);
  } else if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>) {
    out.push_back(par::int_word(static_cast<std::int64_t>(x)));
  } else if constexpr (std::is_floating_point_v<T>) {
    out.push_back(par::float_word(static_cast<double>(x)));
  } else {
    cf_z_words(out, x);
  }
}
/// Is a T a point: a number (not a Bool, not 128 bits), or a struct with `cf_z_words`?
template <class T>
concept ZPoint = (std::is_arithmetic_v<T> && !std::is_same_v<T, bool>) ||
                 requires(std::vector<std::uint64_t>& out, const T& x) { cf_z_words(out, x); };

/// What a ParMap, a ParSet or one of their ParIndexes is to the program.
enum class ParShape { Map, Set, MapIndex, SetIndex };

/// ParMap<K, V> (Ord = Id = K, Val = V), ParSet<T> (Ord = Id = T, Val = Unit) and their
/// indexes (Ord = I): a handle on one store of par.hpp and one of its orders, shared by every
/// copy. Each operation is lock-free; a walk calls the function it is handed with each live
/// entry in its turn, on the thread that walks.
template <class Ord, class Id, class Val, ParShape Shape>
class ParOf {
 public:
  static constexpr bool kMapish = Shape == ParShape::Map || Shape == ParShape::MapIndex;
  static constexpr bool kIndex = Shape == ParShape::MapIndex || Shape == ParShape::SetIndex;
  using S = par::Store<Id, Val, Ctx>;
  using Entry = typename S::Entry;
  /// What one entry gives: a map's value, a set's value.
  using Item = std::conditional_t<kMapish, Val, Id>;
  template <class I>
  using IndexOf = ParOf<I, Id, Val, kMapish ? ParShape::MapIndex : ParShape::SetIndex>;

  ParOf()
      : store_(std::make_shared<const S>(
            kMapish ? par::Kind::Map : par::Kind::Set, [](Ctx&, const Id& id, const Val&, std::string& out) { order_key(out, id); }, &show)) {}
  ParOf(std::shared_ptr<const S> store, unsigned index) noexcept : store_(std::move(store)), index_(index) {}

  const std::shared_ptr<const S>& store() const noexcept { return store_; }
  unsigned index() const noexcept { return index_; }
  friend bool operator==(const ParOf& a, const ParOf& b) noexcept { return a.store_ == b.store_ && a.index_ == b.index_; }

  // --- what changes the entries: a map and a set ---
  Option<Val> put(Ctx& ctx, const Id& k, const Val& v) const {
    bool done = false;
    return store_->put(ctx, k, v, true, done);
  }
  bool put_new(Ctx& ctx, const Id& k, const Val& v) const {
    bool done = false;
    (void)store_->put(ctx, k, v, false, done);
    return done;
  }
  bool add(Ctx& ctx, const Id& x) const {
    bool done = false;
    (void)store_->put(ctx, x, Val{}, false, done);
    return done;
  }
  auto remove(const Id& k) const {
    std::string key;
    order_key(key, k);
    const auto got = store_->remove(key);
    if constexpr (kMapish) {
      return got.has_value() ? Option<Val>(got->second) : Option<Val>();
    } else {
      return got.has_value();
    }
  }
  /// A new order by `f`; made after the first value went in, it is a run-time error at `where`.
  template <class I>
  IndexOf<I> index(const Fn<I(Item)>& f, Span where) const {
    return IndexOf<I>(store_, add(par::Order::Lex, where, [f](Ctx& ctx, const Id& id, const Val& v, std::string& out) {
                        order_key(out, f(ctx, item_of(id, v)));
                      }));
  }
  template <class I>
  IndexOf<I> index_z(const Fn<I(Item)>& f, Span where) const {
    return IndexOf<I>(store_, add(par::Order::Z, where, [f](Ctx& ctx, const Id& id, const Val& v, std::string& out) {
                        std::vector<std::uint64_t> w;
                        if constexpr (ZPoint<I>) z_words(w, f(ctx, item_of(id, v)));
                        par::put_z_key(out, w);
                      }));
  }

  // --- what reads them, in the order of this map, set or index ---
  std::int64_t size() const noexcept { return store_->size(); }
  Option<Item> get(const Ord& k) const {
    Option<Item> out;
    const std::string key = probe(k);
    store_->walk(index_, &key, &key, false, [&](const Entry& e) {
      out = item_of(e.id, e.val);
      return false;
    });
    return out;
  }
  bool has(const Ord& k) const { return get(k).has_value(); }
  Option<Item> first() const { return one(false, [](const Entry& e) { return item_of(e.id, e.val); }); }
  Option<Item> last() const { return one(true, [](const Entry& e) { return item_of(e.id, e.val); }); }
  Option<Id> first_key() const { return one(false, [](const Entry& e) { return e.id; }); }
  Option<Id> last_key() const { return one(true, [](const Entry& e) { return e.id; }); }
  Option<Item> pop_first() const { return popped(store_->pop(index_, false)); }
  Option<Item> pop_last() const { return popped(store_->pop(index_, true)); }
  template <class F>
  Unit walk(Ctx& ctx, const F& f) const {
    return run(ctx, nullptr, nullptr, false, f);
  }
  template <class F>
  Unit walk_back(Ctx& ctx, const F& f) const {
    return run(ctx, nullptr, nullptr, true, f);
  }
  template <class F>
  Unit walk_from(Ctx& ctx, const Ord& from, const F& f) const {
    const std::string lo = probe(from);
    return run(ctx, &lo, nullptr, false, f);
  }
  template <class F>
  Unit walk_back_from(Ctx& ctx, const Ord& from, const F& f) const {
    const std::string hi = probe(from);
    return run(ctx, nullptr, &hi, true, f);
  }
  template <class F>
  Unit walk_between(Ctx& ctx, const Ord& low, const Ord& high, const F& f) const {
    const std::string lo = probe(low);
    const std::string hi = probe(high);
    return run(ctx, &lo, &hi, false, f);
  }
  template <class F>
  Unit walk_back_between(Ctx& ctx, const Ord& low, const Ord& high, const F& f) const {
    const std::string lo = probe(low);
    const std::string hi = probe(high);
    return run(ctx, &lo, &hi, true, f);
  }
  template <class F>
  Unit within(Ctx& ctx, const Ord& low, const Ord& high, const F& f) const {
    if constexpr (ZPoint<Ord>) {
      std::vector<std::uint64_t> lo;
      std::vector<std::uint64_t> hi;
      z_words(lo, low);
      z_words(hi, high);
      store_->within(index_, lo, hi, [&](const Entry& e) { return call(ctx, f, e); });
    }
    return Unit{};
  }
  std::vector<Id> keys_from(const Ord& from, std::int64_t limit) const {
    return listed<Id>(from, limit, [](const Entry& e) { return e.id; });
  }
  std::vector<Item> values_from(const Ord& from, std::int64_t limit) const {
    return listed<Item>(from, limit, [](const Entry& e) { return item_of(e.id, e.val); });
  }

 private:
  static Item item_of(const Id& id, const Val& v) {
    if constexpr (kMapish) {
      (void)id;
      return v;
    } else {
      (void)v;
      return id;
    }
  }
  unsigned add(par::Order order, Span where, typename S::KeyFn key) const {
    try {
      return store_->add_order(order, 0, std::move(key));
    } catch (const std::runtime_error& e) {
      fail(e.what(), where);
    }
  }
  /// A key of this order as the store compares it.
  std::string probe(const Ord& k) const {
    std::string out;
    if (store_->order(index_) == par::Order::Z) {
      std::vector<std::uint64_t> w;
      if constexpr (ZPoint<Ord>) z_words(w, k);
      par::put_z_key(out, w);
    } else {
      order_key(out, k);
    }
    return out;
  }
  template <class F>
  static bool call(Ctx& ctx, const F& f, const Entry& e) {
    if constexpr (kMapish) {
      return f(ctx, e.id, e.val);
    } else {
      return f(ctx, e.id);
    }
  }
  template <class F>
  Unit run(Ctx& ctx, const std::string* lo, const std::string* hi, bool back, const F& f) const {
    store_->walk(index_, lo, hi, back, [&](const Entry& e) { return call(ctx, f, e); });
    return Unit{};
  }
  template <class G>
  auto one(bool back, const G& give) const -> Option<std::remove_cvref_t<decltype(give(std::declval<const Entry&>()))>> {
    Option<std::remove_cvref_t<decltype(give(std::declval<const Entry&>()))>> out;
    store_->walk(index_, nullptr, nullptr, back, [&](const Entry& e) {
      out = give(e);
      return false;
    });
    return out;
  }
  static Option<Item> popped(const std::optional<std::pair<Id, Val>>& got) {
    return got.has_value() ? Option<Item>(item_of(got->first, got->second)) : Option<Item>();
  }
  template <class T, class G>
  std::vector<T> listed(const Ord& from, std::int64_t limit, const G& give) const {
    std::vector<T> out;
    if (limit <= 0) return out;
    const std::string lo = probe(from);
    store_->walk(index_, &lo, nullptr, false, [&](const Entry& e) {
      out.push_back(give(e));
      return static_cast<std::int64_t>(out.size()) < limit;
    });
    return out;
  }
  static std::string show(const Id& id, const Val& v) {
    if constexpr (kMapish) {
      return Boxer<Id>::box(id).to_string() + ": " + Boxer<Val>::box(v).to_string();
    } else {
      (void)v;
      return Boxer<Id>::box(id).to_string();
    }
  }

  std::shared_ptr<const S> store_;
  unsigned index_ = 0;
};
template <class K, class V>
using ParMap = ParOf<K, K, V, ParShape::Map>;
template <class T>
using ParSet = ParOf<T, T, Unit, ParShape::Set>;
template <class I, class K, class V>
using ParIndex = ParOf<I, K, V, ParShape::MapIndex>;
template <class I, class T>
using ParSetIndex = ParOf<I, T, Unit, ParShape::SetIndex>;

/// A ParMap or a ParSet boxes to its store, an index to its store and its number: the actor
/// that gets one in a message shares the store.
template <class Ord, class Id, class Val, ParShape Shape>
struct Boxer<ParOf<Ord, Id, Val, Shape>> {
  using P = ParOf<Ord, Id, Val, Shape>;
  using S = typename P::S;
  static RuntimeValue box(const P& p) {
    if constexpr (P::kIndex) {
      return OpaqueV{std::make_shared<const par::OrderOf<S>>(p.store(), p.index())};
    } else {
      return OpaqueV{p.store()};
    }
  }
  static P unbox(const RuntimeValue& v) {
    if (const OpaqueV* opaque = std::get_if<OpaqueV>(&v.v)) {
      if constexpr (P::kIndex) {
        if (auto order = std::dynamic_pointer_cast<const par::OrderOf<S>>(opaque->payload)) return P(order->store, order->index);
      } else {
        if (auto store = std::dynamic_pointer_cast<const S>(opaque->payload)) return P(store, 0);
      }
    }
    throw std::runtime_error(std::string("a parallel map or set is needed here, found ") + v.type_name());
  }
};

/// `par_collect` of std:list in a compiled program: f(ctx, xs[i]) for each item, the calls
/// shared out among the program's threads (Ctx::parallel), each result written to the place
/// of its own item. A Bool is kept in a byte of its own until the end, so that no two
/// threads write one word.
template <class U, class T, class F>
std::vector<U> par_collect(Ctx& ctx, const std::vector<T>& xs, const F& f) {
  if constexpr (std::is_same_v<U, bool>) {
    std::vector<unsigned char> got(xs.size());
    ctx.parallel(xs.size(), [&](Ctx& on, std::size_t begin, std::size_t end) {
      for (std::size_t i = begin; i < end; ++i) got[i] = f(on, xs[i]) ? 1 : 0;
    });
    return std::vector<bool>(got.begin(), got.end());
  } else {
    std::vector<U> out(xs.size());
    ctx.parallel(xs.size(), [&](Ctx& on, std::size_t begin, std::size_t end) {
      for (std::size_t i = begin; i < end; ++i) out[i] = f(on, xs[i]);
    });
    return out;
  }
}

/// How many integers `from .. to` holds: `max(0, to - from)`, with the subtraction wrapping
/// as an Int's does, as std:list works it out.
inline std::size_t range_count(std::int64_t from, std::int64_t to) noexcept {
  const auto d = static_cast<std::int64_t>(static_cast<std::uint64_t>(to) - static_cast<std::uint64_t>(from));
  return d > 0 ? static_cast<std::size_t>(d) : 0;
}
/// `for i in from .. to { append(xs, x); }`: the copies of `x` go to the end of `xs` at once.
template <class T, class U>
inline void append_copies(std::vector<T>& xs, std::int64_t from, std::int64_t to, const U& x) {
  if (from < to) xs.insert(xs.end(), static_cast<std::size_t>(static_cast<std::uint64_t>(to) - static_cast<std::uint64_t>(from)), static_cast<T>(x));
}
/// The integer number k of `from .. to`.
inline std::int64_t range_at(std::int64_t from, std::size_t k) noexcept {
  return static_cast<std::int64_t>(static_cast<std::uint64_t>(from) + static_cast<std::uint64_t>(k));
}

/// `par_collect(range(a, b), f)` (par_collect_range of std:list) in a compiled program:
/// f(ctx, k) for k in [0, n), shared out as par_collect shares them, each result written to
/// the place of its own k.
template <class U, class F>
std::vector<U> par_collect_n(Ctx& ctx, std::size_t n, const F& f) {
  if constexpr (std::is_same_v<U, bool>) {
    std::vector<unsigned char> got(n);
    ctx.parallel(n, [&](Ctx& on, std::size_t begin, std::size_t end) {
      for (std::size_t k = begin; k < end; ++k) got[k] = f(on, k) ? 1 : 0;
    });
    return std::vector<bool>(got.begin(), got.end());
  } else {
    std::vector<U> out(n);
    ctx.parallel(n, [&](Ctx& on, std::size_t begin, std::size_t end) {
      for (std::size_t k = begin; k < end; ++k) out[k] = f(on, k);
    });
    return out;
  }
}

/// How many items each part of a `par_fold` of n items holds: decided by n alone (up to 1024
/// items, one part; more, at most 1024 parts), as std:list decides it, so that the parts and
/// the order they are joined in are the same on any number of threads.
inline std::size_t fold_part(std::size_t n) noexcept { return std::max<std::size_t>(1024, (n + 1023) / 1024); }

/// `par_fold` of std:list in a compiled program, over the items [0, n): each part folded
/// from `init` by step(ctx, acc, k), the parts shared out among the program's threads, then
/// their values joined first to last by combine(ctx, total, part) on this thread. Of steps
/// that fail, the one reported is that of the first item, as on one thread; no join runs then.
template <class A, class Step, class Combine>
A par_fold(Ctx& ctx, std::size_t n, const A& init, const Step& step, const Combine& combine) {
  const std::size_t size = fold_part(n);
  const std::size_t parts = (n + size - 1) / size;
  if (parts == 0) return init;
  // One slot each, so that no two threads write one word (an optional<bool> is a value of its own).
  std::vector<std::optional<A>> got(parts);
  ctx.parallel(parts, [&](Ctx& on, std::size_t first, std::size_t last) {
    for (std::size_t p = first; p < last; ++p) {
      A acc = init;
      const std::size_t end = std::min(n, (p + 1) * size);
      for (std::size_t k = p * size; k < end; ++k) acc = step(on, std::move(acc), k);
      got[p].emplace(std::move(acc));
    }
  });
  A total = std::move(*got[0]);
  for (std::size_t p = 1; p < parts; ++p) total = combine(ctx, std::move(total), std::move(*got[p]));
  return total;
}

/// `par_for` of std:list in a compiled program: f(ctx, k) for k in [0, n), shared out among
/// the program's threads in no fixed order.
template <class F>
void par_for(Ctx& ctx, std::size_t n, const F& f) {
  ctx.parallel(n, [&](Ctx& on, std::size_t begin, std::size_t end) {
    for (std::size_t k = begin; k < end; ++k) f(on, k);
  });
}

template <class T>
struct IsVector : std::false_type {};
template <class T>
struct IsVector<std::vector<T>> : std::true_type {};

/// A value of one static type where another is expected: Int where a Float is
/// wanted, a typed value where the engine wants a RuntimeValue, and back.
template <class To, class From>
To conv(const From& x) {
  if constexpr (std::is_same_v<To, From>) {
    return x;
  } else if constexpr (std::is_same_v<To, RuntimeValue>) {
    return box(x);
  } else if constexpr (std::is_same_v<From, RuntimeValue>) {
    return unbox<To>(x);
  } else if constexpr ((std::is_arithmetic_v<To> || is_wide_int<To>) && (std::is_arithmetic_v<From> || is_wide_int<From>)) {
    return static_cast<To>(x);
  } else if constexpr (IsVector<To>::value && (IsVector<From>::value || IsArray<From>::value)) {
    To out;
    out.reserve(x.size());
    for (std::size_t i = 0; i < x.size(); ++i) {
      out.push_back(conv<typename To::value_type, typename From::value_type>(static_cast<typename From::value_type>(x[i])));
    }
    return out;
  } else if constexpr (IsArray<To>::value && IsArray<From>::value && std::tuple_size_v<To> == std::tuple_size_v<From>) {
    To out{};
    for (std::size_t i = 0; i < x.size(); ++i) out[i] = conv<typename To::value_type, typename From::value_type>(x[i]);
    return out;
  } else {
    return unbox<To>(box(x));
  }
}

/// A value of the engine arriving where the program states a type: the check
/// the interpreter makes when the value is used, made at that place.
template <class T>
T from(const RuntimeValue& value, Span where) {
  try {
    return unbox<T>(value);
  } catch (const Failure&) {
    throw;
  } catch (const std::exception& e) {
    fail(e.what(), where);
  }
}
inline double number(double x, Span) { return x; }
inline double number(std::int64_t x, Span) { return static_cast<double>(x); }
inline double number(const RuntimeValue& value, Span where) { return from<double>(value, where); }

/// The qubit a variable holds, moved out of it: the variable holds nothing afterwards.
inline RuntimeValue take(RuntimeValue& held) {
  RuntimeValue out = std::move(held);
  held = UnitV{};
  return out;
}

/// What `print` and `str` show.
template <class T>
std::string str(const T& value) {
  if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>) {
    return std::to_string(value);
  } else {
    return box(value).to_string();
  }
}
inline std::string str(int128 value) { return conforma::i128_text(value); }
inline std::string str(uint128 value) { return conforma::u128_text(value); }
inline std::string str(const std::string& value) { return value; }
inline std::string str(const RuntimeValue& value) { return value.to_string(); }

inline Unit check(bool holds, Span where) {
  if (!holds) fail("assertion failed", where);
  return Unit{};
}
inline Unit check(bool holds, const std::string& message, Span where) {
  if (!holds) fail("assertion failed: " + message, where);
  return Unit{};
}

// --- typed operations: the interpreter's rules for Int, Float, String and lists -------

inline std::int64_t add(std::int64_t a, std::int64_t b) {
  return static_cast<std::int64_t>(static_cast<std::uint64_t>(a) + static_cast<std::uint64_t>(b));
}
inline std::int64_t sub(std::int64_t a, std::int64_t b) {
  return static_cast<std::int64_t>(static_cast<std::uint64_t>(a) - static_cast<std::uint64_t>(b));
}
inline std::int64_t mul(std::int64_t a, std::int64_t b) {
  return static_cast<std::int64_t>(static_cast<std::uint64_t>(a) * static_cast<std::uint64_t>(b));
}
inline std::int64_t neg(std::int64_t a) { return static_cast<std::int64_t>(0 - static_cast<std::uint64_t>(a)); }
inline std::int64_t div(std::int64_t a, std::int64_t b, Span where) {
  if (b == 0) fail("division by zero", where);
  if (b == -1) return neg(a);
  return a / b;
}
inline std::int64_t rem(std::int64_t a, std::int64_t b, Span where) {
  if (b == 0) fail("remainder of a division by zero", where);
  if (b == -1) return 0;
  return a % b;
}
inline std::int64_t iabs(std::int64_t a) { return a < 0 ? neg(a) : a; }
inline std::int64_t min2(std::int64_t a, std::int64_t b) { return a <= b ? a : b; }
inline std::int64_t max2(std::int64_t a, std::int64_t b) { return a >= b ? a : b; }
inline double min2(double a, double b) { return a <= b ? a : b; }
inline double max2(double a, double b) { return a >= b ? a : b; }
inline Option<double> parse_float(const std::string& text) {
  double value = 0.0;
  if (conforma::parse_float_text(text, value)) return value;
  return std::nullopt;
}
/// The bits of an integer of any width, as its unsigned type of the same width.
template <class T>
constexpr std::make_unsigned_t<T> bits_of(T x) noexcept {
  return static_cast<std::make_unsigned_t<T>>(x);
}
template <class T>
constexpr T rotate(T x, std::int64_t places, bool left) noexcept {
  constexpr std::int64_t width = static_cast<std::int64_t>(sizeof(T) * 8);
  const int by = static_cast<int>(places % width);
  return static_cast<T>(left ? std::rotl(bits_of(x), by) : std::rotr(bits_of(x), by));
}
inline double round_to(double x, std::int64_t decimals) {
  const double scale = std::pow(10.0, static_cast<double>(decimals < 0 ? 0 : decimals > 15 ? 15 : decimals));
  const double rounded = std::round(x * scale) / scale;
  return rounded == 0.0 ? 0.0 : rounded;
}

// --- integers of a fixed width: every operation wraps in the type's own width -------------

template <class T>
concept NarrowInt = std::is_integral_v<T> && !std::is_same_v<T, bool> && !std::is_same_v<T, std::int64_t> && !is_wide_int<T>;
template <class T>
concept AnyInt = std::is_integral_v<T> && !std::is_same_v<T, bool> && !is_wide_int<T>;
/// An I128 or a U128.
template <class T>
concept WideInt = is_wide_int<T>;

template <NarrowInt T>
constexpr T add(T a, T b) {
  return static_cast<T>(static_cast<std::uint64_t>(a) + static_cast<std::uint64_t>(b));
}
template <NarrowInt T>
constexpr T sub(T a, T b) {
  return static_cast<T>(static_cast<std::uint64_t>(a) - static_cast<std::uint64_t>(b));
}
template <NarrowInt T>
constexpr T mul(T a, T b) {
  return static_cast<T>(static_cast<std::uint64_t>(a) * static_cast<std::uint64_t>(b));
}
template <NarrowInt T>
constexpr T neg(T a) {
  return static_cast<T>(std::uint64_t{0} - static_cast<std::uint64_t>(a));
}
template <NarrowInt T>
T div(T a, T b, Span where) {
  if (b == 0) fail("division by zero", where);
  if constexpr (std::is_signed_v<T>) {
    return static_cast<T>(static_cast<std::int64_t>(a) / static_cast<std::int64_t>(b));  // 32 bits at most: no overflow in 64
  } else {
    return static_cast<T>(static_cast<std::uint64_t>(a) / static_cast<std::uint64_t>(b));
  }
}
template <NarrowInt T>
T rem(T a, T b, Span where) {
  if (b == 0) fail("remainder of a division by zero", where);
  if constexpr (std::is_signed_v<T>) {
    return static_cast<T>(static_cast<std::int64_t>(a) % static_cast<std::int64_t>(b));
  } else {
    return static_cast<T>(static_cast<std::uint64_t>(a) % static_cast<std::uint64_t>(b));
  }
}
template <NarrowInt T>
constexpr T min2(T a, T b) {
  return a <= b ? a : b;
}
template <NarrowInt T>
constexpr T max2(T a, T b) {
  return a >= b ? a : b;
}
template <AnyInt T>
constexpr T band(T a, T b) {
  return static_cast<T>(a & b);
}
template <AnyInt T>
constexpr T bor(T a, T b) {
  return static_cast<T>(a | b);
}
template <AnyInt T>
constexpr T bxor(T a, T b) {
  return static_cast<T>(a ^ b);
}
template <AnyInt T>
constexpr T bnot(T a) {
  return static_cast<T>(~a);
}
[[noreturn]] void fail_shift(const std::string& count, int bits, Span where);
/// The count of a shift: 0 up to the width of the shifted type, exclusive.
template <AnyInt T, AnyInt N>
unsigned shift_count(N n, Span where) {
  const int bits = static_cast<int>(sizeof(T) * 8);
  // A negative count is a huge unsigned one.
  if (static_cast<std::uint64_t>(n) >= static_cast<std::uint64_t>(bits)) fail_shift(std::to_string(n), bits, where);
  return static_cast<unsigned>(n);
}
template <AnyInt T, AnyInt N>
T shl(T a, N n, Span where) {
  return static_cast<T>(static_cast<std::uint64_t>(a) << shift_count<T, N>(n, where));
}
template <AnyInt T, AnyInt N>
T shr(T a, N n, Span where) {
  const unsigned count = shift_count<T, N>(n, where);
  if constexpr (std::is_signed_v<T>) {
    return static_cast<T>(static_cast<std::int64_t>(a) >> count);  // the sign bit fills in
  } else {
    return static_cast<T>(static_cast<std::uint64_t>(a) >> count);
  }
}

// --- I128 and U128: every operation wraps in 128 bits --------------------------------------

template <WideInt T>
constexpr T add(T a, T b) {
  return static_cast<T>(static_cast<uint128>(a) + static_cast<uint128>(b));
}
template <WideInt T>
constexpr T sub(T a, T b) {
  return static_cast<T>(static_cast<uint128>(a) - static_cast<uint128>(b));
}
template <WideInt T>
constexpr T mul(T a, T b) {
  return static_cast<T>(static_cast<uint128>(a) * static_cast<uint128>(b));
}
template <WideInt T>
constexpr T neg(T a) {
  return static_cast<T>(uint128{0} - static_cast<uint128>(a));
}
template <WideInt T>
T div(T a, T b, Span where) {
  if (b == 0) fail("division by zero", where);
  if constexpr (std::is_same_v<T, int128>) {
    if (b == -1) return neg(a);  // the smallest I128 / -1 wraps to itself
  }
  return static_cast<T>(a / b);
}
template <WideInt T>
T rem(T a, T b, Span where) {
  if (b == 0) fail("remainder of a division by zero", where);
  if constexpr (std::is_same_v<T, int128>) {
    if (b == -1) return 0;
  }
  return static_cast<T>(a % b);
}
template <WideInt T>
constexpr T min2(T a, T b) {
  return a <= b ? a : b;
}
template <WideInt T>
constexpr T max2(T a, T b) {
  return a >= b ? a : b;
}
template <WideInt T>
constexpr T band(T a, T b) {
  return static_cast<T>(a & b);
}
template <WideInt T>
constexpr T bor(T a, T b) {
  return static_cast<T>(a | b);
}
template <WideInt T>
constexpr T bxor(T a, T b) {
  return static_cast<T>(a ^ b);
}
template <WideInt T>
constexpr T bnot(T a) {
  return static_cast<T>(~a);
}
/// The count of a shift of 128 bits: 0 up to 127. A negative count is a huge unsigned one.
template <class N>
unsigned wide_shift_count(N n, Span where) {
  uint128 count = 0;
  if constexpr (std::is_same_v<N, int128> || std::is_signed_v<N>) {
    count = static_cast<uint128>(static_cast<int128>(n));
  } else {
    count = static_cast<uint128>(n);
  }
  if (count >= 128) {
    if constexpr (is_wide_int<N>) {
      fail_shift(str(n), 128, where);
    } else {
      fail_shift(std::to_string(n), 128, where);
    }
  }
  return static_cast<unsigned>(count);
}
template <WideInt T, class N>
T shl(T a, N n, Span where) {
  return static_cast<T>(static_cast<uint128>(a) << wide_shift_count(n, where));
}
template <WideInt T, class N>
T shr(T a, N n, Span where) {
  return static_cast<T>(a >> wide_shift_count(n, where));  // an I128 fills in its sign bit
}
inline std::int64_t wide_count_ones(uint128 x) {
  return std::popcount(static_cast<std::uint64_t>(x)) + std::popcount(static_cast<std::uint64_t>(x >> 64));
}
inline std::int64_t wide_leading_zeros(uint128 x) {
  const auto high = static_cast<std::uint64_t>(x >> 64);
  return high != 0 ? std::countl_zero(high) : 64 + std::countl_zero(static_cast<std::uint64_t>(x));
}
inline std::int64_t wide_trailing_zeros(uint128 x) {
  const auto low = static_cast<std::uint64_t>(x);
  return low != 0 ? std::countr_zero(low) : 64 + std::countr_zero(static_cast<std::uint64_t>(x >> 64));
}
template <WideInt T>
T wide_rotate(T x, std::int64_t places, bool left) {
  std::int64_t by = places % 128;
  if (by < 0) by += 128;
  if (!left) by = (128 - by) % 128;
  const auto bits = static_cast<uint128>(x);
  return static_cast<T>(by == 0 ? bits : (bits << by) | (bits >> (128 - by)));
}

[[noreturn]] void fail_index(std::int64_t i, std::size_t size, Span where);

// Indexing is in every loop of a compiled program, so it is always inlined: in range it is one comparison.
template <class T>
[[gnu::always_inline]] inline const T& at(const std::vector<T>& xs, std::int64_t i, Span where) {
  if (i < 0 || static_cast<std::size_t>(i) >= xs.size()) fail_index(i, xs.size(), where);
  return xs[static_cast<std::size_t>(i)];
}
[[gnu::always_inline]] inline bool at(const std::vector<bool>& xs, std::int64_t i, Span where) {
  if (i < 0 || static_cast<std::size_t>(i) >= xs.size()) fail_index(i, xs.size(), where);
  return xs[static_cast<std::size_t>(i)];
}

/// `[x; N]` where an Array<T, N> is wanted: N copies of x, made in place (T needs no default).
template <class T, std::size_t N, std::size_t... I>
std::array<T, N> filled_of(const T& x, std::index_sequence<I...>) {
  if constexpr (N == 0) {
    (void)x;
    return {};
  } else {
    return {{((void)I, x)...}};
  }
}
template <class T, std::size_t N>
std::array<T, N> filled(const T& x) {
  return filled_of<T, N>(x, std::make_index_sequence<N>{});
}

template <class T, std::size_t N>
[[gnu::always_inline]] inline const T& at(const std::array<T, N>& xs, std::int64_t i, Span where) {
  if (i < 0 || static_cast<std::size_t>(i) >= N) fail_index(i, N, where);
  return xs[static_cast<std::size_t>(i)];
}

template <class T, std::size_t N, class U>
std::vector<T> push(const std::array<T, N>& xs, const U& item) {  // an array with one more item is a list
  std::vector<T> out;
  out.reserve(N + 1);
  out.assign(xs.begin(), xs.end());
  out.push_back(conv<T, U>(item));
  return out;
}
template <class T, class U>
std::vector<T> push(const std::vector<T>& xs, const U& item) {
  std::vector<T> out;
  out.reserve(xs.size() + 1);
  out = xs;
  out.push_back(conv<T, U>(item));
  return out;
}

template <class T>
std::int64_t len(const std::vector<T>& xs) {
  return static_cast<std::int64_t>(xs.size());
}
template <class T, std::size_t N>
std::int64_t len(const std::array<T, N>&) {
  return static_cast<std::int64_t>(N);
}
inline std::int64_t len(const std::string& s) { return static_cast<std::int64_t>(s.size()); }
template <class K, class V, class H>
std::int64_t len(const OrderedMap<K, V, H>& m) {
  return static_cast<std::int64_t>(m.size());
}

// --- values changed where they are ---------------------------------------------------------

template <class T>
[[gnu::always_inline]] inline T& at_mut(std::vector<T>& xs, std::int64_t i, Span where) {
  if (i < 0 || static_cast<std::size_t>(i) >= xs.size()) fail_index(i, xs.size(), where);
  return xs[static_cast<std::size_t>(i)];
}
template <class T, std::size_t N>
[[gnu::always_inline]] inline T& at_mut(std::array<T, N>& xs, std::int64_t i, Span where) {
  if (i < 0 || static_cast<std::size_t>(i) >= N) fail_index(i, N, where);
  return xs[static_cast<std::size_t>(i)];
}
[[gnu::always_inline]] inline std::vector<bool>::reference at_mut(std::vector<bool>& xs, std::int64_t i, Span where) {
  if (i < 0 || static_cast<std::size_t>(i) >= xs.size()) fail_index(i, xs.size(), where);
  return xs[static_cast<std::size_t>(i)];
}
/// An item of a List<Bool> lent to an `inout` parameter. C++ packs those bits, so the
/// function works on a bool of its own; the item is written when the call ends, however it ends.
struct BitLend {
  std::vector<bool>::reference item;
  bool value;
  explicit BitLend(std::vector<bool>::reference r) : item(r), value(r) {}
  BitLend(const BitLend&) = delete;
  BitLend& operator=(const BitLend&) = delete;
  ~BitLend() { item = value; }
};
template <class T>
T pop(std::vector<T>& xs, Span where) {
  if (xs.empty()) fail("pop from an empty list", where);
  T last = std::move(xs.back());
  xs.pop_back();
  return last;
}
inline bool pop(std::vector<bool>& xs, Span where) {
  if (xs.empty()) fail("pop from an empty list", where);
  const bool last = xs.back();
  xs.pop_back();
  return last;
}

// --- maps --------------------------------------------------------------------------------------

[[noreturn]] void fail_key(const std::string& key, Span where);
template <class K, class V>
const V& map_at(const Map<K, V>& m, const std::type_identity_t<K>& key, Span where) {
  const V* found = m.find(key);
  if (found == nullptr) fail_key(str(key), where);
  return *found;
}
template <class K, class V>
V& map_ref(Map<K, V>& m, const std::type_identity_t<K>& key, Span where) {
  V* found = m.find(key);
  if (found == nullptr) fail_key(str(key), where);
  return *found;
}
template <class K, class V>
Option<V> map_get(const Map<K, V>& m, const std::type_identity_t<K>& key) {
  const V* found = m.find(key);
  return found != nullptr ? Option<V>(std::in_place, *found) : Option<V>();
}
template <class K, class V>
bool map_has(const Map<K, V>& m, const std::type_identity_t<K>& key) {
  return m.find(key) != nullptr;
}

// --- Option and Result -------------------------------------------------------------------------

template <class T>
T unwrap(const Option<T>& x, Span where) {
  if (!x.has_value()) fail("unwrap of None", where);
  return *x;
}
template <class T, class E>
T unwrap(const Result<T, E>& x, Span where) {
  if (!x.is_ok()) fail("unwrap of Err(" + str(x.error()) + ")", where);
  return x.value();
}
template <class T>
T unwrap_or(const Option<T>& x, const std::type_identity_t<T>& other) {
  return x.has_value() ? *x : other;
}
template <class T, class E>
T unwrap_or(const Result<T, E>& x, const std::type_identity_t<T>& other) {
  return x.is_ok() ? x.value() : other;
}

// `try`: the value inside, or the function is left with the None or the Err.
template <class T>
bool holds(const Option<T>& x) {
  return x.has_value();
}
template <class T, class E>
bool holds(const Result<T, E>& x) {
  return x.is_ok();
}
template <class T>
const T& held(const Option<T>& x) {
  return *x;
}
template <class T, class E>
const T& held(const Result<T, E>& x) {
  return x.value();
}
/// The value inside a result of its own, which nothing reads again: it moves out.
template <class T>
T held(Option<T>&& x) {
  return std::move(*x);
}
template <class T, class E>
T held(Result<T, E>&& x) {
  return std::move(*std::get_if<0>(&x.v));
}
/// What the function returns when `try` found no value: its own None, or its own Err of the same error.
template <class R, class T>
R leave(const Option<T>&) {
  return R();
}
template <class R, class T, class E>
R leave(const Result<T, E>& x) {
  return R::err(x.error());
}
template <class R, class T, class E>
R leave(Result<T, E>&& x) {
  return R::err(std::move(*std::get_if<1>(&x.v)));
}
/// Carries the result out of the middle of an expression.
template <class R>
struct Leave {
  R value;
};
/// `try` inside a larger expression: `before` gives back the qubits the function holds.
template <class R, class X, class F>
auto pass(X&& x, F&& before) {
  if (!holds(x)) {
    before();
    throw Leave<R>{leave<R>(std::forward<X>(x))};
  }
  return held(std::forward<X>(x));  // a result of its own (what a call gave) moves out
}

// --- bytes, text and slices ----------------------------------------------------------------------

inline std::vector<std::uint8_t> bytes(const std::string& text) { return std::vector<std::uint8_t>(text.begin(), text.end()); }
inline std::string text(const std::vector<std::uint8_t>& data) { return std::string(data.begin(), data.end()); }
[[noreturn]] void fail_slice(std::int64_t from, std::int64_t to, std::size_t size, Span where);
template <class C>
C slice(const C& xs, std::int64_t from, std::int64_t to, Span where) {
  if (from < 0 || to < from || static_cast<std::uint64_t>(to) > xs.size()) fail_slice(from, to, xs.size(), where);
  return C(xs.begin() + static_cast<std::ptrdiff_t>(from), xs.begin() + static_cast<std::ptrdiff_t>(to));
}
template <class T, std::size_t N>
std::vector<T> slice(const std::array<T, N>& xs, std::int64_t from, std::int64_t to, Span where) {  // a part of an array is a list
  if (from < 0 || to < from || static_cast<std::uint64_t>(to) > N) fail_slice(from, to, N, where);
  return std::vector<T>(xs.begin() + static_cast<std::ptrdiff_t>(from), xs.begin() + static_cast<std::ptrdiff_t>(to));
}

double dot(const std::vector<double>& a, const std::vector<double>& b, Span where);
double norm(const std::vector<double>& a);

// --- fused math kernels (conforma/math.h) -------------------------------------------------------
// A compiled program's arithmetic on vectors and matrices: the code generator writes each
// kernel's description (offered to the program's math backend first) and, beside it, one item
// as a C++ expression, which these run over the items in the order math.h fixes.

/// Shares a kernel's blocks among the threads of the program's pool.
struct MathSplit {
  Ctx& ctx;
  template <class Body>
  void operator()(std::size_t count, Body&& body) const {
    ctx.parallel(count, [&](Ctx&, std::size_t begin, std::size_t end) { body(begin, end); });
  }
};

/// out[i] = item(i), i < k.n.
template <class Item>
std::vector<double> fused_map(Ctx& ctx, const conforma_math_kernel& k, Item&& item) {
  std::vector<double> out(k.n);
  if (const math::Backend* backend = ctx.math_backend(); backend != nullptr && math::offer(backend, k, out.data())) return out;
  math::map(k.n, out.data(), item, MathSplit{ctx});
  return out;
}

/// The sum of item(i), i < k.n (its square root for a SUM_SQRT kernel): dot and norm.
template <class Item>
double fused_sum(Ctx& ctx, const conforma_math_kernel& k, Item&& item) {
  double out = 0.0;
  if (const math::Backend* backend = ctx.math_backend(); backend != nullptr && math::offer(backend, k, &out)) return out;
  const double total = math::sum(k.n, item, MathSplit{ctx});
  return k.shape == CONFORMA_MATH_SUM_SQRT ? std::sqrt(total) : total;
}

/// The accurate sum (math.h) of item(i), a math::Two, i < k.n (its square root for
/// SUM_ACCURATE_SQRT): dot_accurate and norm_accurate.
template <class Item>
double fused_accurate_sum(Ctx& ctx, const conforma_math_kernel& k, Item&& item) {
  double out = 0.0;
  if (const math::Backend* backend = ctx.math_backend(); backend != nullptr && math::offer(backend, k, &out)) return out;
  const double total = math::value_of(math::accurate_sum(k.n, item, MathSplit{ctx}));
  return math::rooted(k.shape) ? std::sqrt(total) : total;
}

/// out[r * k.cols + c] = the sum of item(r, c, i), i < k.n: matvec, distances, dots.
template <class Item>
std::vector<double> fused_grid(Ctx& ctx, const conforma_math_kernel& k, Item&& item) {
  std::vector<double> out(k.rows * k.cols);
  if (const math::Backend* backend = ctx.math_backend(); backend != nullptr && math::offer(backend, k, out.data())) return out;
  const bool root = k.shape == CONFORMA_MATH_SUM_SQRT;
  math::grid(k.rows, k.cols, k.n, out.data(), item, [root](double t) { return root ? std::sqrt(t) : t; }, MathSplit{ctx});
  return out;
}

/// The items of a grid as its rows: what `dots` gives.
inline std::vector<std::vector<double>> fused_rows(const std::vector<double>& flat, std::size_t rows, std::size_t cols) {
  std::vector<std::vector<double>> out;
  out.reserve(rows);
  for (std::size_t r = 0; r < rows; ++r) {
    out.emplace_back(flat.begin() + static_cast<std::ptrdiff_t>(r * cols), flat.begin() + static_cast<std::ptrdiff_t>((r + 1) * cols));
  }
  return out;
}

/// The rows of a matrix (a list of vectors), as the pointers a description holds.
template <class M>
std::vector<const double*> math_rows(const M& m) {
  std::vector<const double*> out;
  out.reserve(m.size());
  for (const auto& row : m) out.push_back(row.data());
  return out;
}

/// Each row of m has n items, or the call at `where` fails: `what` is "vector" or "point".
template <class M>
void math_check_rows(const M& m, std::size_t n, const char* what, Span where) {
  for (std::size_t r = 0; r < m.size(); ++r) {
    if (m[r].size() != n) {
      throw Failure("row " + std::to_string(r) + " of the matrix has " + std::to_string(m[r].size()) + " items, the " + what + " " +
                        std::to_string(n),
                    where);
    }
  }
}

/// The items of each row of a and b, which must all have as many: `dots`.
template <class A, class B>
std::size_t math_dots_width(const A& a, const B& b, Span where) {
  const std::size_t n = !a.empty() ? a[0].size() : !b.empty() ? b[0].size() : 0;
  const auto check = [&](const auto& m, const char* which) {
    for (std::size_t r = 0; r < m.size(); ++r) {
      if (m[r].size() != n) {
        throw Failure("row " + std::to_string(r) + " of the " + which + " matrix has " + std::to_string(m[r].size()) + " items, not " +
                          std::to_string(n),
                      where);
      }
    }
  };
  check(a, "first");
  check(b, "second");
  return n;
}

[[noreturn]] inline void fail_sizes(Span where) { throw Failure("the two vectors have different sizes", where); }

// --- the clocks ------------------------------------------------------------------------------------
// Read here by the interpreter and by compiled programs alike.

/// `clock_ns()`: nanoseconds on a clock that never goes back, counted from a start of its own.
inline std::int64_t clock_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
/// `unix_ms()`: the machine's time of day, in milliseconds since 1970-01-01T00:00:00Z.
inline std::int64_t unix_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

}  // namespace conforma::native
