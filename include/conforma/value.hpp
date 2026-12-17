// Conforma - RuntimeValue: the typed value that travels in actor messages,
// replies, snapshots and the interpreter's registers.
//
// A RuntimeValue is a self-contained value: copying it copies everything it
// holds (the one exception is OpaqueV, which shares an immutable payload).
// Messages therefore never give two actors access to the same mutable state.
#pragma once

#include <compare>
#include <concepts>
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace conforma {

/// Identity of a virtual actor: its registered type plus a key.
struct ActorId {
  std::string type;
  std::string key;
  std::string str() const { return type + "/" + key; }
  friend bool operator==(const ActorId&, const ActorId&) = default;
  friend auto operator<=>(const ActorId&, const ActorId&) = default;
};

/// Base of immutable structured payloads exchanged by the engine's own
/// actors. Messages only ever hold a pointer-to-const to one.
struct MessagePayload {
  virtual ~MessagePayload() = default;
  virtual std::string describe() const { return "<payload>"; }
};

struct RuntimeValue;
using ValueList = std::vector<RuntimeValue>;

struct UnitV {
  friend bool operator==(const UnitV&, const UnitV&) = default;
};
struct AngleV {
  double rad = 0.0;
  friend bool operator==(const AngleV&, const AngleV&) = default;
};
struct DurationV {
  double seconds = 0.0;
  friend bool operator==(const DurationV&, const DurationV&) = default;
};
/// A point of a declared space (unit vector).
struct PointV {
  std::string space;
  std::vector<double> v;
  friend bool operator==(const PointV&, const PointV&) = default;
};
/// One query result: an entity actor and its routing distance.
struct HitV {
  std::string space;
  ActorId entity;
  std::uint64_t label = 0;
  double dist = 0.0;
  friend bool operator==(const HitV&, const HitV&) = default;
};
/// Intermediate routing state produced by `hop` / `refine`.
struct RouteV {
  std::string space;
  std::vector<double> query;
  int layer = 0;
  bool refined = false;
  std::vector<HitV> candidates;
  friend bool operator==(const RouteV&, const RouteV&) = default;
};
struct QubitV {
  std::uint32_t index = 0;
  friend bool operator==(const QubitV&, const QubitV&) = default;
};
struct QRegV {
  std::vector<std::uint32_t> indices;
  friend bool operator==(const QRegV&, const QRegV&) = default;
};
/// A classical bit (one entry) or classical register (bit 0 first).
struct BitsV {
  std::vector<std::uint8_t> bits;
  bool is_register = false;
  std::uint64_t to_uint() const noexcept;
  friend bool operator==(const BitsV&, const BitsV&) = default;
};
/// Pending reply of an `ask`. Not serialisable and not sendable.
struct FutureV {
  std::shared_ptr<std::future<RuntimeValue>> future;
  ActorId from;  ///< the actor that will answer (lets a waiting handler run exactly that actor)
  // Compared through the raw pointers: comparing the shared_ptrs would make the
  // compiler look into std::future<RuntimeValue> while RuntimeValue is incomplete.
  friend bool operator==(const FutureV& a, const FutureV& b) { return a.future.get() == b.future.get(); }
};
struct OpaqueV {
  std::shared_ptr<const MessagePayload> payload;
  friend bool operator==(const OpaqueV& a, const OpaqueV& b) { return a.payload == b.payload; }
};

struct RuntimeValue {
  using Variant = std::variant<UnitV, bool, std::int64_t, double, std::string, AngleV, DurationV,
                               std::vector<double>, ValueList, ActorId, PointV, HitV, RouteV, QubitV, QRegV,
                               BitsV, FutureV, OpaqueV>;
  Variant v;

  RuntimeValue() = default;
  template <class T>
    requires(!std::same_as<std::remove_cvref_t<T>, RuntimeValue>) && std::constructible_from<Variant, T>
  RuntimeValue(T&& value) : v(std::forward<T>(value)) {}  // NOLINT: implicit by design

  template <class T>
  bool is() const noexcept {
    return std::holds_alternative<T>(v);
  }
  /// Throws std::runtime_error naming both types on a mismatch.
  template <class T>
  const T& as() const {
    if (const T* p = std::get_if<T>(&v)) return *p;
    throw_type_error();
  }
  template <class T>
  T& as() {
    if (T* p = std::get_if<T>(&v)) return *p;
    throw_type_error();
  }
  bool is_number() const noexcept { return is<std::int64_t>() || is<double>(); }
  /// Int or Float as double; throws otherwise.
  double number() const;
  const char* type_name() const noexcept;
  /// Human-readable rendering (what `print` shows). Deterministic.
  std::string to_string() const;

  friend bool operator==(const RuntimeValue& a, const RuntimeValue& b);

 private:
  [[noreturn]] void throw_type_error() const;
};

/// Binary serialisation used by snapshots and the write-ahead log. Futures,
/// qubits and opaque payloads are not serialisable: std::runtime_error.
void serialize(const RuntimeValue& value, std::string& out);
std::string serialize(const ValueList& values);
/// Consumes one value from the front of `in`.
RuntimeValue deserialize(std::string_view& in);
ValueList deserialize_list(std::string_view in);

}  // namespace conforma
