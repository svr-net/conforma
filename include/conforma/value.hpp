// Conforma - RuntimeValue: the typed value that travels in actor messages,
// replies, snapshots and the interpreter's registers.
//
// A RuntimeValue is a self-contained value: copying it copies everything it
// holds (the one exception is OpaqueV, which shares an immutable payload).
// Messages therefore never give two actors access to the same mutable state.
#pragma once

#include <atomic>
#include <chrono>
#include <compare>
#include <concepts>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include "conforma/common.hpp"
#include "conforma/map.hpp"

namespace conforma {

/// Identity of a virtual actor: its registered type plus a key.
struct ActorId {
  std::string type;
  std::string key;
  std::string str() const { return type + "/" + key; }
  friend bool operator==(const ActorId&, const ActorId&) = default;
  /// By type, then by key. Written out: a standard library without `<=>` for strings
  /// (the one Emscripten 3.1.6 carries) cannot make the defaulted one.
  friend std::strong_ordering operator<=>(const ActorId& a, const ActorId& b) {
    if (const int by_type = a.type.compare(b.type); by_type != 0) return by_type <=> 0;
    return a.key.compare(b.key) <=> 0;
  }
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
struct ReplyCell;  // defined below, once RuntimeValue is complete
/// The reading end of one reply: the value an `ask` will be answered with,
/// or the error it failed with. Copies share the same reply, and it is taken
/// once. No lock stands behind it: the cell is a state word changed by
/// compare-exchange, and a thread that waits spins on that word.
class Reply {
 public:
  Reply() = default;
  explicit Reply(std::shared_ptr<ReplyCell> cell) noexcept : cell_(std::move(cell)) {}
  /// A reply that already holds `value` / that already failed with `error`.
  static Reply of(RuntimeValue value);
  static Reply failed(std::exception_ptr error);

  /// False for an empty handle and after `get`.
  bool valid() const noexcept;
  /// True once the value or the error is there.
  bool ready() const noexcept;
  /// Waits until the reply is ready; false when `at_most` passed first.
  bool wait_for(std::chrono::nanoseconds at_most) const noexcept;
  /// Waits, then hands out the value or throws the error. Once per reply.
  RuntimeValue get();

  friend bool operator==(const Reply& a, const Reply& b) noexcept { return a.cell_.get() == b.cell_.get(); }

 private:
  std::shared_ptr<ReplyCell> cell_;
};
/// Pending reply of an `ask`. Not serialisable and not sendable.
struct FutureV {
  Reply reply;
  ActorId from;  ///< the actor that will answer (lets a waiting handler run exactly that actor)
  friend bool operator==(const FutureV& a, const FutureV& b) noexcept { return a.reply == b.reply; }
};
struct OpaqueV {
  std::shared_ptr<const MessagePayload> payload;
  friend bool operator==(const OpaqueV& a, const OpaqueV& b) { return a.payload == b.payload; }
};
/// What an Atomic<Int> or an Atomic<U64> of the language holds: one 64-bit word, read and
/// changed only by atomic instructions, and shared by every copy of the value (it travels as
/// the payload of an OpaqueV). No lock: std::atomic of 64 bits is lock-free where threads run.
struct AtomicCell final : MessagePayload {
  AtomicCell(std::uint64_t first, bool is_unsigned_) noexcept : bits(first), is_unsigned(is_unsigned_) {}
  mutable std::atomic<std::uint64_t> bits;
  const bool is_unsigned;  ///< an Atomic<U64>; otherwise an Atomic<Int>, whose Int has the same 64 bits
  /// `Atomic(5)`: the value as it is when it is read.
  std::string describe() const override;
};
#if !defined(__EMSCRIPTEN__)
static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "an Atomic is one lock-free 64-bit word");
#endif
/// A List<U8> (the language's Bytes): one byte per item.
struct BytesV {
  std::vector<std::uint8_t> data;
  friend bool operator==(const BytesV&, const BytesV&) = default;
};
/// What a value of a `struct` or an `enum` is: its type's name, and the names
/// that `print` shows. Shared by every value of the type and never changed.
struct RecordType {
  std::string name;
  bool is_enum = false;
  std::vector<std::string> variants;  ///< enum: the variants, by tag
  std::vector<std::string> fields;    ///< struct: the field names, in order
};
/// A struct value (tag 0, one item per field) or an enum value (the variant's
/// tag and what the variant holds). Option and Result are enums: None / Some,
/// Ok / Err.
struct RecordV {
  std::shared_ptr<const RecordType> type;
  std::uint32_t tag = 0;
  ValueList fields;
  friend bool operator==(const RecordV& a, const RecordV& b);
};
/// Keys of a Map: Int and the fixed-width integers, String, Bool.
struct ValueKeyHash {
  std::size_t operator()(const RuntimeValue& key) const;
};
struct MapV {
  OrderedMap<RuntimeValue, RuntimeValue, ValueKeyHash> entries;
  friend bool operator==(const MapV& a, const MapV& b);
};

/// An I128 and a U128: integers of 128 bits, with a sign and without one.
struct I128V {
  int128 v = 0;
  friend bool operator==(const I128V&, const I128V&) = default;
};
struct U128V {
  uint128 v = 0;
  friend bool operator==(const U128V&, const U128V&) = default;
};

struct FnBlock;  // defined below, once RuntimeValue is complete

/// A function kept as a value: the function it calls and the values that go with every
/// call of it, in a block its copies share and nothing changes. It stays in the program that
/// made it: not serialisable and not sendable. Two functions are never equal.
struct FnV {
  std::shared_ptr<const FnBlock> block;
  friend bool operator==(const FnV&, const FnV&) noexcept { return false; }
};

struct RuntimeValue {
  // The order is part of the snapshot format: new kinds go at the end.
  using Variant = std::variant<UnitV, bool, std::int64_t, double, std::string, AngleV, DurationV,
                               std::vector<double>, ValueList, ActorId, PointV, HitV, RouteV, QubitV, QRegV,
                               BitsV, FutureV, OpaqueV, std::uint64_t, BytesV, RecordV, MapV, FnV, I128V, U128V>;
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

/// What a function value holds: the name of the function and the values taken along
/// when it was made (they follow the arguments of every call).
struct FnBlock {
  std::string target;
  ValueList taken;
};

/// The slot behind a Reply. Whoever answers writes it once: the first of
/// `set_value` / `set_error` wins (by compare-exchange on the state word) and
/// the others return false.
struct ReplyCell {
  std::atomic<std::uint32_t> state{0};
  RuntimeValue value;
  std::exception_ptr error;

  bool set_value(RuntimeValue v) noexcept;
  bool set_error(std::exception_ptr e) noexcept;
  bool answered() const noexcept;
};

/// The cell of an Atomic held in `value`; null for any other value.
inline const AtomicCell* atomic_cell(const RuntimeValue& value) noexcept {
  const OpaqueV* opaque = std::get_if<OpaqueV>(&value.v);
  return opaque != nullptr ? dynamic_cast<const AtomicCell*>(opaque->payload.get()) : nullptr;
}

/// The shared descriptors of the two built-in enums.
const std::shared_ptr<const RecordType>& option_type();  ///< None (tag 0), Some (tag 1)
const std::shared_ptr<const RecordType>& result_type();  ///< Ok (tag 0), Err (tag 1)

/// Binary serialisation used by snapshots and the write-ahead log. Futures,
/// qubits and opaque payloads are not serialisable: std::runtime_error.
void serialize(const RuntimeValue& value, std::string& out);
std::string serialize(const ValueList& values);
/// Consumes one value from the front of `in`.
RuntimeValue deserialize(std::string_view& in);
ValueList deserialize_list(std::string_view in);

/// One field of the state of an actor declared in a program: its name, its type as the
/// program writes it, and the hash of its shape (state_shape in src/pack.cpp), which is
/// the same for two types only when a value of one is a value of the other.
struct StateField {
  std::string name;
  std::string type;
  std::uint64_t shape = 0;
};

/// The snapshot of a program actor's state: each field with its name, type and shape,
/// then its value. `values[i]` is the value of `fields[i]`.
std::string save_state(const std::vector<StateField>& fields, const std::vector<const RuntimeValue*>& values);

/// The entries of save_state, one for each field: its name, type, shape and value, serialized.
std::vector<std::string> state_entries(const std::vector<StateField>& fields, const std::vector<const RuntimeValue*>& values);
/// A stored state made of entries (save_state is join_state of state_entries).
std::string join_state(const std::vector<std::string>& entries);
/// The entries of a stored state, in its order. std::runtime_error on bytes join_state did not write.
std::vector<std::string> split_state(std::string_view bytes);
/// The name of the field an entry holds.
std::string state_entry_name(std::string_view entry);

/// The values a snapshot written by save_state holds for the fields the program declares
/// now, in their order: none for a field the snapshot does not hold (it starts from its
/// initialiser). A field the program no longer declares is left out. std::runtime_error
/// on a field whose shape changed, and on bytes save_state did not write. `actor` names
/// the actor type in the message.
std::vector<std::optional<RuntimeValue>> load_state(std::string_view bytes, const std::vector<StateField>& fields,
                                                    const std::string& actor);

}  // namespace conforma
