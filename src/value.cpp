#include "conforma/value.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <thread>

#include "conforma/common.hpp"

namespace conforma {

std::uint64_t BitsV::to_uint() const noexcept {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < bits.size() && i < 64; ++i) value |= static_cast<std::uint64_t>(bits[i] & 1u) << i;
  return value;
}

const char* RuntimeValue::type_name() const noexcept {
  static const char* const names[] = {"Unit",  "Bool", "Int",   "Float", "String", "Angle", "Duration", "Vec", "List",
                                      "Actor", "Point", "Hit",  "Route", "Qubit",  "QReg",  "Bits",     "Future",
                                      "Opaque", "U64", "Bytes", "Record", "Map", "Fn",
                                      "I128", "U128"};
  return names[v.index()];
}

std::string AtomicCell::describe() const {
  const std::uint64_t now = bits.load(std::memory_order_seq_cst);
  return "Atomic(" + (is_unsigned ? std::to_string(now) : std::to_string(static_cast<std::int64_t>(now))) + ")";
}

void RuntimeValue::throw_type_error() const {
  throw std::runtime_error(std::string("runtime value has type ") + type_name() + ", which is not the type requested");
}

double RuntimeValue::number() const {
  if (const auto* i = std::get_if<std::int64_t>(&v)) return static_cast<double>(*i);
  if (const auto* d = std::get_if<double>(&v)) return *d;
  if (const auto* a = std::get_if<AngleV>(&v)) return a->rad;
  if (const auto* b = std::get_if<BitsV>(&v)) return static_cast<double>(b->to_uint());
  if (const auto* u = std::get_if<std::uint64_t>(&v)) return static_cast<double>(*u);
  if (const auto* w = std::get_if<I128V>(&v)) return static_cast<double>(w->v);
  if (const auto* w = std::get_if<U128V>(&v)) return static_cast<double>(w->v);
  throw std::runtime_error(std::string("expected a number, found ") + type_name());
}

bool operator==(const RuntimeValue& a, const RuntimeValue& b) { return a.v == b.v; }

bool operator==(const RecordV& a, const RecordV& b) {
  if (a.tag != b.tag || a.fields != b.fields) return false;
  if (a.type == b.type) return true;
  return a.type && b.type && a.type->name == b.type->name;
}

bool operator==(const MapV& a, const MapV& b) { return a.entries == b.entries; }

std::size_t ValueKeyHash::operator()(const RuntimeValue& key) const {
  if (const auto* i = std::get_if<std::int64_t>(&key.v)) return static_cast<std::size_t>(mix_key(static_cast<std::uint64_t>(*i)));
  if (const auto* u = std::get_if<std::uint64_t>(&key.v)) return static_cast<std::size_t>(mix_key(*u));
  if (const auto* w = std::get_if<I128V>(&key.v)) {
    const auto bits = static_cast<uint128>(w->v);
    return static_cast<std::size_t>(mix_key(static_cast<std::uint64_t>(bits) ^ mix_key(static_cast<std::uint64_t>(bits >> 64))));
  }
  if (const auto* w = std::get_if<U128V>(&key.v)) {
    return static_cast<std::size_t>(mix_key(static_cast<std::uint64_t>(w->v) ^ mix_key(static_cast<std::uint64_t>(w->v >> 64))));
  }
  if (const auto* s = std::get_if<std::string>(&key.v)) return std::hash<std::string_view>{}(*s);
  if (const auto* b = std::get_if<bool>(&key.v)) return *b ? 1 : 0;
  // A struct, an enum, an Option, a Result, a List or Bytes: its parts, one after another (the
  // checker lets only such keys through whose parts are keys too).
  if (const auto* r = std::get_if<RecordV>(&key.v)) {
    std::size_t h = hash_join(0, r->tag);
    for (const RuntimeValue& field : r->fields) h = hash_join(h, (*this)(field));
    return h;
  }
  if (const auto* xs = std::get_if<ValueList>(&key.v)) {
    std::size_t h = hash_join(0, xs->size());
    for (const RuntimeValue& x : *xs) h = hash_join(h, (*this)(x));
    return h;
  }
  if (const auto* bytes = std::get_if<BytesV>(&key.v)) {
    return hash_join(bytes->data.size(), std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char*>(bytes->data.data()), bytes->data.size())));
  }
  throw std::runtime_error(std::string("a ") + key.type_name() + " cannot be the key of a map");
}

const std::shared_ptr<const RecordType>& option_type() {
  static const std::shared_ptr<const RecordType> type = [] {  // GCOVR_EXCL_LINE: the count here is the abort path of the static guard, taken only when an allocation fails
    auto t = std::make_shared<RecordType>();
    t->name = "Option";
    t->is_enum = true;
    t->variants = {"None", "Some"};
    return t;
  }();
  return type;
}

const std::shared_ptr<const RecordType>& result_type() {
  static const std::shared_ptr<const RecordType> type = [] {  // GCOVR_EXCL_LINE: the count here is the abort path of the static guard, taken only when an allocation fails
    auto t = std::make_shared<RecordType>();
    t->name = "Result";
    t->is_enum = true;
    t->variants = {"Ok", "Err"};
    return t;
  }();
  return type;
}

namespace {

std::string vec_text(const std::vector<double>& values) {
  std::string out = "[";
  for (std::size_t i = 0; i < values.size(); ++i) out += (i > 0 ? ", " : "") + format_double(values[i]);
  return out + "]";
}

std::string duration_text(double seconds) {
  const double a = std::fabs(seconds);
  if (a == 0.0) return "0ns";
  if (a < 1e-6) return format_double(seconds * 1e9) + "ns";
  if (a < 1e-3) return format_double(seconds * 1e6) + "us";
  if (a < 1.0) return format_double(seconds * 1e3) + "ms";
  return format_double(seconds) + "s";
}

struct Printer {
  std::string operator()(const UnitV&) const { return "()"; }
  std::string operator()(bool b) const { return b ? "true" : "false"; }
  std::string operator()(std::int64_t i) const { return std::to_string(i); }
  std::string operator()(double d) const { return format_double(d); }
  std::string operator()(const std::string& s) const { return s; }
  std::string operator()(const AngleV& a) const { return format_double(a.rad) + "rad"; }
  std::string operator()(const DurationV& d) const { return duration_text(d.seconds); }
  std::string operator()(const std::vector<double>& values) const { return vec_text(values); }
  std::string operator()(const ValueList& list) const {
    std::string out = "[";
    for (std::size_t i = 0; i < list.size(); ++i) out += (i > 0 ? ", " : "") + list[i].to_string();
    return out + "]";
  }
  std::string operator()(const ActorId& id) const { return id.str(); }
  std::string operator()(const PointV& p) const { return p.space + vec_text(p.v); }
  std::string operator()(const HitV& h) const { return "Hit(" + h.entity.str() + ", " + format_double(h.dist) + ")"; }
  std::string operator()(const RouteV& r) const {
    return "Route(" + r.space + ", layer " + std::to_string(r.layer) + ", " + std::to_string(r.candidates.size()) +
           (r.candidates.size() == 1 ? " candidate)" : " candidates)");
  }
  std::string operator()(const QubitV& q) const { return "qubit#" + std::to_string(q.index); }
  std::string operator()(const QRegV& r) const { return "qreg[" + std::to_string(r.indices.size()) + "]"; }
  std::string operator()(const BitsV& b) const {
    if (!b.is_register) return b.bits.empty() || b.bits[0] == 0 ? "0" : "1";
    std::string out;  // most significant bit first
    for (std::size_t i = b.bits.size(); i-- > 0;) out += b.bits[i] != 0 ? '1' : '0';
    return out;
  }
  std::string operator()(const FutureV&) const { return "<future>"; }
  std::string operator()(const FnV&) const { return "<fn>"; }
  std::string operator()(const OpaqueV& o) const { return o.payload ? o.payload->describe() : "<null payload>"; }
  std::string operator()(std::uint64_t u) const { return std::to_string(u); }
  std::string operator()(const I128V& w) const { return i128_text(w.v); }
  std::string operator()(const U128V& w) const { return u128_text(w.v); }
  std::string operator()(const BytesV& b) const {
    std::string out = "[";
    for (std::size_t i = 0; i < b.data.size(); ++i) out += (i > 0 ? ", " : "") + std::to_string(static_cast<unsigned>(b.data[i]));
    return out + "]";
  }
  std::string operator()(const RecordV& r) const {
    if (!r.type) return "<record>";
    const RecordType& t = *r.type;
    // A struct made from one with type parameters (`Pair<Int, String>`) is shown as it is built: `Pair(...)`.
    // One that only its own file knows by its plain name (`Circle$2`) is shown as it is written.
    std::string out = plain_name(t.is_enum ? (r.tag < t.variants.size() ? t.variants[r.tag] : std::string("?")) : t.name.substr(0, t.name.find('<')));
    if (t.is_enum && r.fields.empty()) return out;
    out += "(";
    for (std::size_t i = 0; i < r.fields.size(); ++i) {
      if (i > 0) out += ", ";
      if (!t.is_enum && i < t.fields.size()) out += t.fields[i] + ": ";
      out += r.fields[i].to_string();
    }
    return out + ")";
  }
  std::string operator()(const MapV& m) const {
    std::string out = "{";
    bool first = true;
    m.entries.each([&](const RuntimeValue& key, const RuntimeValue& value) {
      out += (first ? "" : ", ") + key.to_string() + ": " + value.to_string();
      first = false;
    });
    return out + "}";
  }
};

template <class T>
void put(std::string& out, const T& value) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(T));
}

void put_string(std::string& out, std::string_view text) {
  put(out, static_cast<std::uint32_t>(text.size()));
  out.append(text);
}

void put_doubles(std::string& out, const std::vector<double>& values) {
  put(out, static_cast<std::uint32_t>(values.size()));
  for (const double d : values) put(out, d);
}

template <class T>
T take(std::string_view& in) {
  if (in.size() < sizeof(T)) throw std::runtime_error("truncated serialized value");
  T value;
  std::memcpy(&value, in.data(), sizeof(T));
  in.remove_prefix(sizeof(T));
  return value;
}

std::string take_string(std::string_view& in) {
  const auto size = take<std::uint32_t>(in);
  if (in.size() < size) throw std::runtime_error("truncated serialized value");
  std::string text(in.substr(0, size));
  in.remove_prefix(size);
  return text;
}

std::vector<double> take_doubles(std::string_view& in) {
  const auto size = take<std::uint32_t>(in);
  if (in.size() < static_cast<std::size_t>(size) * sizeof(double)) throw std::runtime_error("truncated serialized value");
  std::vector<double> values(size);
  for (auto& d : values) d = take<double>(in);
  return values;
}

void put_hit(std::string& out, const HitV& h) {
  put_string(out, h.space);
  put_string(out, h.entity.type);
  put_string(out, h.entity.key);
  put(out, h.label);
  put(out, h.dist);
}

HitV take_hit(std::string_view& in) {
  HitV h;
  h.space = take_string(in);
  h.entity.type = take_string(in);
  h.entity.key = take_string(in);
  h.label = take<std::uint64_t>(in);
  h.dist = take<double>(in);
  return h;
}

struct Writer {
  std::string& out;
  void operator()(const UnitV&) const {}
  void operator()(bool b) const { put(out, static_cast<std::uint8_t>(b ? 1 : 0)); }
  void operator()(std::int64_t i) const { put(out, i); }
  void operator()(double d) const { put(out, d); }
  void operator()(const std::string& s) const { put_string(out, s); }
  void operator()(const AngleV& a) const { put(out, a.rad); }
  void operator()(const DurationV& d) const { put(out, d.seconds); }
  void operator()(const std::vector<double>& values) const { put_doubles(out, values); }
  void operator()(const ValueList& list) const {
    put(out, static_cast<std::uint32_t>(list.size()));
    for (const RuntimeValue& item : list) serialize(item, out);
  }
  void operator()(const ActorId& id) const {
    put_string(out, id.type);
    put_string(out, id.key);
  }
  void operator()(const PointV& p) const {
    put_string(out, p.space);
    put_doubles(out, p.v);
  }
  void operator()(const HitV& h) const { put_hit(out, h); }
  void operator()(const RouteV& r) const {
    put_string(out, r.space);
    put_doubles(out, r.query);
    put(out, static_cast<std::int32_t>(r.layer));
    put(out, static_cast<std::uint8_t>(r.refined ? 1 : 0));
    put(out, static_cast<std::uint32_t>(r.candidates.size()));
    for (const HitV& h : r.candidates) put_hit(out, h);
  }
  void operator()(const QubitV&) const { throw std::runtime_error("a Qubit cannot be serialized"); }
  void operator()(const QRegV&) const { throw std::runtime_error("a QReg cannot be serialized"); }
  void operator()(const BitsV& b) const {
    put(out, static_cast<std::uint8_t>(b.is_register ? 1 : 0));
    put(out, static_cast<std::uint32_t>(b.bits.size()));
    out.append(reinterpret_cast<const char*>(b.bits.data()), b.bits.size());
  }
  void operator()(const FutureV&) const { throw std::runtime_error("a Future cannot be serialized"); }
  void operator()(const FnV&) const { throw std::runtime_error("a function cannot be serialized"); }
  void operator()(const OpaqueV&) const { throw std::runtime_error("an opaque payload cannot be serialized"); }
  void operator()(std::uint64_t u) const { put(out, u); }
  // A 128-bit integer: its low 64 bits, then its high 64 bits.
  void operator()(const I128V& w) const { put_wide(static_cast<uint128>(w.v)); }
  void operator()(const U128V& w) const { put_wide(w.v); }
  void put_wide(uint128 bits) const {
    put(out, static_cast<std::uint64_t>(bits));
    put(out, static_cast<std::uint64_t>(bits >> 64));
  }
  void operator()(const BytesV& b) const {
    put(out, static_cast<std::uint64_t>(b.data.size()));
    out.append(reinterpret_cast<const char*>(b.data.data()), b.data.size());
  }
  // A record carries its type's names, so a snapshot can be read without the program.
  void operator()(const RecordV& r) const {
    const RecordType empty;
    const RecordType& t = r.type ? *r.type : empty;
    put_string(out, t.name);
    put(out, static_cast<std::uint8_t>(t.is_enum ? 1 : 0));
    put(out, static_cast<std::uint32_t>(t.variants.size()));
    for (const std::string& name : t.variants) put_string(out, name);
    put(out, static_cast<std::uint32_t>(t.fields.size()));
    for (const std::string& name : t.fields) put_string(out, name);
    put(out, r.tag);
    put(out, static_cast<std::uint32_t>(r.fields.size()));
    for (const RuntimeValue& item : r.fields) serialize(item, out);
  }
  void operator()(const MapV& m) const {
    put(out, static_cast<std::uint64_t>(m.entries.size()));
    m.entries.each([this](const RuntimeValue& key, const RuntimeValue& value) {
      serialize(key, out);
      serialize(value, out);
    });
  }
};

}  // namespace

std::string RuntimeValue::to_string() const { return std::visit(Printer{}, v); }

void serialize(const RuntimeValue& value, std::string& out) {
  put(out, static_cast<std::uint8_t>(value.v.index()));
  std::visit(Writer{out}, value.v);
}

std::string serialize(const ValueList& values) {
  std::string out;
  put(out, static_cast<std::uint32_t>(values.size()));
  for (const RuntimeValue& value : values) serialize(value, out);
  return out;
}

RuntimeValue deserialize(std::string_view& in) {
  const auto tag = take<std::uint8_t>(in);
  switch (tag) {
    case 0: return UnitV{};
    case 1: return take<std::uint8_t>(in) != 0;
    case 2: return take<std::int64_t>(in);
    case 3: return take<double>(in);
    case 4: return take_string(in);
    case 5: return AngleV{take<double>(in)};
    case 6: return DurationV{take<double>(in)};
    case 7: return take_doubles(in);
    case 8: {
      const auto size = take<std::uint32_t>(in);
      ValueList list;
      for (std::uint32_t i = 0; i < size; ++i) list.push_back(deserialize(in));
      return list;
    }
    case 9: {
      ActorId id;
      id.type = take_string(in);
      id.key = take_string(in);
      return id;
    }
    case 10: {
      PointV p;
      p.space = take_string(in);
      p.v = take_doubles(in);
      return p;
    }
    case 11: return take_hit(in);
    case 12: {
      RouteV r;
      r.space = take_string(in);
      r.query = take_doubles(in);
      r.layer = take<std::int32_t>(in);
      r.refined = take<std::uint8_t>(in) != 0;
      const auto size = take<std::uint32_t>(in);
      for (std::uint32_t i = 0; i < size; ++i) r.candidates.push_back(take_hit(in));
      return r;
    }
    case 15: {
      BitsV b;
      b.is_register = take<std::uint8_t>(in) != 0;
      const auto size = take<std::uint32_t>(in);
      if (in.size() < size) throw std::runtime_error("truncated serialized value");
      b.bits.assign(in.begin(), in.begin() + size);
      in.remove_prefix(size);
      return b;
    }
    case 18: return take<std::uint64_t>(in);
    case 19: {
      const auto size = take<std::uint64_t>(in);
      if (in.size() < size) throw std::runtime_error("truncated serialized value");
      BytesV b;
      b.data.assign(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(size));
      in.remove_prefix(static_cast<std::size_t>(size));
      return b;
    }
    case 20: {
      auto type = std::make_shared<RecordType>();
      type->name = take_string(in);
      type->is_enum = take<std::uint8_t>(in) != 0;
      const auto variants = take<std::uint32_t>(in);
      for (std::uint32_t i = 0; i < variants; ++i) type->variants.push_back(take_string(in));
      const auto names = take<std::uint32_t>(in);
      for (std::uint32_t i = 0; i < names; ++i) type->fields.push_back(take_string(in));
      RecordV r;
      r.tag = take<std::uint32_t>(in);
      const auto size = take<std::uint32_t>(in);
      for (std::uint32_t i = 0; i < size; ++i) r.fields.push_back(deserialize(in));
      // The two built-in enums keep their one shared descriptor.
      if (type->is_enum && type->name == "Option") {
        r.type = option_type();
      } else if (type->is_enum && type->name == "Result") {
        r.type = result_type();
      } else {
        r.type = std::move(type);
      }
      return r;
    }
    case 21: {
      const auto size = take<std::uint64_t>(in);
      MapV m;
      for (std::uint64_t i = 0; i < size; ++i) {
        RuntimeValue key = deserialize(in);
        m.entries.slot(key) = deserialize(in);
      }
      return m;
    }
    case 23:
    case 24: {
      const auto low = take<std::uint64_t>(in);
      const auto high = take<std::uint64_t>(in);
      const uint128 bits = (static_cast<uint128>(high) << 64) | low;
      if (tag == 23) return I128V{static_cast<int128>(bits)};
      return U128V{bits};
    }
    default: throw std::runtime_error("unknown tag in serialized value");
  }
}

ValueList deserialize_list(std::string_view in) {
  const auto size = take<std::uint32_t>(in);
  ValueList list;
  for (std::uint32_t i = 0; i < size; ++i) list.push_back(deserialize(in));
  return list;
}

// ---------------------------------------------------------------------------
// The stored state of a program's actor
// ---------------------------------------------------------------------------
namespace {

/// What a snapshot of a program actor's state starts with: the form of what follows.
constexpr std::string_view kStateForm = "conforma state 1";

}  // namespace

std::vector<std::string> state_entries(const std::vector<StateField>& fields, const std::vector<const RuntimeValue*>& values) {
  std::vector<std::string> entries(fields.size());
  for (std::size_t i = 0; i < fields.size(); ++i) {
    std::string& out = entries[i];
    serialize(RuntimeValue(fields[i].name), out);
    serialize(RuntimeValue(fields[i].type), out);
    serialize(RuntimeValue(fields[i].shape), out);
    serialize(i < values.size() && values[i] != nullptr ? *values[i] : RuntimeValue(), out);
  }
  return entries;
}

std::string join_state(const std::vector<std::string>& entries) {
  std::string out;
  std::size_t bytes = 0;
  for (const std::string& entry : entries) bytes += entry.size();
  out.reserve(bytes + 32);
  serialize(RuntimeValue(std::string(kStateForm)), out);
  serialize(RuntimeValue(static_cast<std::int64_t>(entries.size())), out);
  for (const std::string& entry : entries) out += entry;
  return out;
}

std::vector<std::string> split_state(std::string_view bytes) {
  const std::string unreadable = "a stored state is not one this program can read";
  const RuntimeValue form = deserialize(bytes);
  const auto* form_text = std::get_if<std::string>(&form.v);
  if (form_text == nullptr || *form_text != kStateForm) throw std::runtime_error(unreadable);
  const RuntimeValue count = deserialize(bytes);
  const auto* n = std::get_if<std::int64_t>(&count.v);
  if (n == nullptr || *n < 0) throw std::runtime_error(unreadable);
  std::vector<std::string> entries;
  entries.reserve(static_cast<std::size_t>(std::min<std::int64_t>(*n, 1 << 16)));
  for (std::int64_t k = 0; k < *n; ++k) {
    const char* start = bytes.data();
    for (int part = 0; part < 4; ++part) (void)deserialize(bytes);
    entries.emplace_back(start, static_cast<std::size_t>(bytes.data() - start));
  }
  if (!bytes.empty()) throw std::runtime_error(unreadable);
  return entries;
}

std::string state_entry_name(std::string_view entry) {
  const RuntimeValue name = deserialize(entry);
  const auto* text = std::get_if<std::string>(&name.v);
  if (text == nullptr) throw std::runtime_error("a stored state is not one this program can read");
  return *text;
}

std::string save_state(const std::vector<StateField>& fields, const std::vector<const RuntimeValue*>& values) {
  return join_state(state_entries(fields, values));
}

std::vector<std::optional<RuntimeValue>> load_state(std::string_view bytes, const std::vector<StateField>& fields,
                                                    const std::string& actor) {
  const std::string unreadable = "the stored state of `" + actor + "` is not one this program can read";
  std::vector<std::optional<RuntimeValue>> out(fields.size());
  const RuntimeValue form = deserialize(bytes);
  const auto* form_text = std::get_if<std::string>(&form.v);
  if (form_text == nullptr || *form_text != kStateForm) throw std::runtime_error(unreadable);
  const RuntimeValue count = deserialize(bytes);
  const auto* n = std::get_if<std::int64_t>(&count.v);
  if (n == nullptr || *n < 0) throw std::runtime_error(unreadable);
  for (std::int64_t k = 0; k < *n; ++k) {
    const RuntimeValue name = deserialize(bytes);
    const RuntimeValue type = deserialize(bytes);
    const RuntimeValue shape = deserialize(bytes);
    RuntimeValue value = deserialize(bytes);
    const auto* name_text = std::get_if<std::string>(&name.v);
    const auto* type_text = std::get_if<std::string>(&type.v);
    const auto* shape_hash = std::get_if<std::uint64_t>(&shape.v);
    if (name_text == nullptr || type_text == nullptr || shape_hash == nullptr) throw std::runtime_error(unreadable);
    std::size_t i = 0;
    while (i < fields.size() && fields[i].name != *name_text) ++i;
    if (i == fields.size()) continue;  // the program no longer declares this field
    if (fields[i].shape != *shape_hash) {
      const std::string was =
          *type_text == fields[i].type
              ? "`" + *name_text + "` as a `" + *type_text + "` of another shape: a struct or enum in it has changed since"
              : "`" + *name_text + "` as `" + *type_text + "`, and the program declares it as `" + fields[i].type + "`";
      throw std::runtime_error("the stored state of `" + actor + "` holds " + was +
                               ": give the field another name, or remove the actor's file from the store");
    }
    out[i] = std::move(value);
  }
  if (!bytes.empty()) throw std::runtime_error(unreadable);
  return out;
}

// ---------------------------------------------------------------------------
// Reply
// ---------------------------------------------------------------------------
// The low byte of the state word is the phase of the reply. A thread that waits for the
// reply spins on the word until the phase is a value or an error.
namespace {

constexpr std::uint32_t kEmpty = 0;    ///< nobody has answered
constexpr std::uint32_t kWriting = 1;  ///< one answerer has won and is storing its answer
constexpr std::uint32_t kValue = 2;    ///< the value is there
constexpr std::uint32_t kError = 3;    ///< the error is there
constexpr std::uint32_t kTaken = 4;    ///< `get` has handed the answer out
constexpr std::uint32_t kPhase = 0xFF;

/// Empty -> writing: true for exactly one answerer.
bool claim(std::atomic<std::uint32_t>& state) noexcept {
  std::uint32_t s = state.load(std::memory_order_acquire);
  for (;;) {
    if ((s & kPhase) != kEmpty) return false;
    if (state.compare_exchange_weak(s, kWriting, std::memory_order_acq_rel,
                                    std::memory_order_acquire)) {
      return true;
    }
  }
}

/// Writing -> value / error: whoever spins on the word sees it.
void publish(std::atomic<std::uint32_t>& state, std::uint32_t phase) noexcept {
  state.store(phase, std::memory_order_release);
}

bool is_ready(std::uint32_t s) noexcept { return (s & kPhase) >= kValue; }

}  // namespace

bool ReplyCell::set_value(RuntimeValue v) noexcept {
  if (!claim(state)) return false;
  value = std::move(v);
  publish(state, kValue);
  return true;
}

bool ReplyCell::set_error(std::exception_ptr e) noexcept {
  if (!claim(state)) return false;
  error = std::move(e);
  publish(state, kError);
  return true;
}

bool ReplyCell::answered() const noexcept { return (state.load(std::memory_order_acquire) & kPhase) != kEmpty; }

Reply Reply::of(RuntimeValue value) {
  auto cell = std::make_shared<ReplyCell>();
  (void)cell->set_value(std::move(value));
  return Reply(std::move(cell));
}

Reply Reply::failed(std::exception_ptr error) {
  auto cell = std::make_shared<ReplyCell>();
  (void)cell->set_error(std::move(error));
  return Reply(std::move(cell));
}

bool Reply::valid() const noexcept {
  return cell_ != nullptr && (cell_->state.load(std::memory_order_acquire) & kPhase) != kTaken;
}

bool Reply::ready() const noexcept { return cell_ != nullptr && is_ready(cell_->state.load(std::memory_order_acquire)); }

bool Reply::wait_for(std::chrono::nanoseconds at_most) const noexcept {
  if (cell_ == nullptr) return false;
  std::atomic<std::uint32_t>& state = cell_->state;
  if (is_ready(state.load(std::memory_order_acquire))) return true;
  if (at_most.count() <= 0) return false;
  // Spin on the word: processor pauses first, then the rest of the time slice is given away.
  const bool bounded = at_most != kForever;
  const auto deadline = bounded ? std::chrono::steady_clock::now() + at_most : std::chrono::steady_clock::time_point::max();
  Backoff backoff;
  for (;;) {
    backoff.pause();
    if (is_ready(state.load(std::memory_order_acquire))) return true;
    if (bounded && std::chrono::steady_clock::now() >= deadline) return false;
  }
}

RuntimeValue Reply::get() {
  if (cell_ == nullptr) throw std::runtime_error("this reply is empty");
  (void)wait_for(kForever);
  switch (cell_->state.exchange(kTaken, std::memory_order_acq_rel) & kPhase) {
    case kValue: return std::move(cell_->value);
    case kError: std::rethrow_exception(cell_->error);
    default: break;
  }
  throw std::runtime_error("this reply was already taken");
}

}  // namespace conforma
