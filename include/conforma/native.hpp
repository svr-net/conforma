// Conforma - the runtime interface of natively compiled programs.
//
// `conforma build` turns a checked program into one C++ translation unit
// that includes this header and links the Conforma library. The generated
// code is typed: an Int is a std::int64_t, a Float a double, a String a
// std::string, a List<T> a std::vector<T>, and arithmetic, control flow,
// indexing and calls between the program's functions are plain C++ with no
// interpreter in between.
//
// What the engine owns - spaces and their index, actors and messages, the
// quantum machine - is reached through `Ctx`, whose operations are the very
// ones the interpreter executes (src/engine.cpp implements both on one
// class), so a native program and an interpreted one do the same thing in
// the same order. Values of the engine's own types (points, hits, routes,
// qubits, bits, angles, durations, actor references, futures) are held as
// RuntimeValue; `box` and `unbox` convert at that boundary.
//
// The binary carries its source text: the declarations in it (spaces, gates,
// calibrations, `quantum` and `system` settings, actor options) are applied
// at start-up exactly as the interpreter applies them, and a run-time error
// is shown with its source line.
#pragma once

#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "conforma/ast.hpp"
#include "conforma/quantum.hpp"
#include "conforma/value.hpp"

namespace conforma::native {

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
  virtual RuntimeValue builtin(const char* name, std::vector<RuntimeValue> args, Span where) = 0;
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
};

[[noreturn]] void fail_stack(Span where);

/// Stands at the start of every function of the program: a recursion without
/// an end is reported instead of running off the stack. One comparison; the
/// depth a program may reach is what the thread's stack holds.
inline void enter(const Ctx& ctx, Span where) {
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
  /// Runs the state initialisers in the order they were declared.
  virtual void init(Ctx& ctx) = 0;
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
};

struct Program {
  std::string source_name;
  std::string source;  ///< the program text: its declarations are applied at start-up
  std::vector<ActorEntry> actors;
  void (*main)(Ctx&) = nullptr;
};

/// Runs a compiled program: `--seed N` and `--threads N` as for `conforma run`.
/// Returns the exit status (0, or 1 after a run-time error).
int run(const Program& program, int argc, char** argv);

// --- conversions between typed values and RuntimeValue ---------------------------------

double as_double(const RuntimeValue& value);       ///< Int, Float, Bool, Angle, Duration, bits
std::int64_t as_int(const RuntimeValue& value);    ///< Int, Bool, bits, an integral Float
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
  } else if constexpr (std::is_arithmetic_v<To> && std::is_arithmetic_v<From>) {
    return static_cast<To>(x);
  } else if constexpr (IsVector<To>::value && IsVector<From>::value) {
    To out;
    out.reserve(x.size());
    for (std::size_t i = 0; i < x.size(); ++i) {
      out.push_back(conv<typename To::value_type, typename From::value_type>(static_cast<typename From::value_type>(x[i])));
    }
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
  return box(value).to_string();
}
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
inline double round_to(double x, std::int64_t decimals) {
  const double scale = std::pow(10.0, static_cast<double>(decimals < 0 ? 0 : decimals > 15 ? 15 : decimals));
  const double rounded = std::round(x * scale) / scale;
  return rounded == 0.0 ? 0.0 : rounded;
}

[[noreturn]] void fail_index(std::int64_t i, std::size_t size, Span where);

template <class T>
const T& at(const std::vector<T>& xs, std::int64_t i, Span where) {
  if (i < 0 || static_cast<std::size_t>(i) >= xs.size()) fail_index(i, xs.size(), where);
  return xs[static_cast<std::size_t>(i)];
}
inline bool at(const std::vector<bool>& xs, std::int64_t i, Span where) {
  if (i < 0 || static_cast<std::size_t>(i) >= xs.size()) fail_index(i, xs.size(), where);
  return xs[static_cast<std::size_t>(i)];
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
inline std::int64_t len(const std::string& s) { return static_cast<std::int64_t>(s.size()); }

double dot(const std::vector<double>& a, const std::vector<double>& b, Span where);
double norm(const std::vector<double>& a);

}  // namespace conforma::native
