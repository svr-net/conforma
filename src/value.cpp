#include "conforma/value.hpp"

#include <cmath>
#include <cstring>
#include <stdexcept>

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
                                      "Opaque"};
  return names[v.index()];
}

void RuntimeValue::throw_type_error() const {
  throw std::runtime_error(std::string("runtime value has type ") + type_name() + ", which is not the type requested");
}

double RuntimeValue::number() const {
  if (const auto* i = std::get_if<std::int64_t>(&v)) return static_cast<double>(*i);
  if (const auto* d = std::get_if<double>(&v)) return *d;
  if (const auto* a = std::get_if<AngleV>(&v)) return a->rad;
  if (const auto* b = std::get_if<BitsV>(&v)) return static_cast<double>(b->to_uint());
  throw std::runtime_error(std::string("expected a number, found ") + type_name());
}

bool operator==(const RuntimeValue& a, const RuntimeValue& b) { return a.v == b.v; }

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
  std::string operator()(const OpaqueV& o) const { return o.payload ? o.payload->describe() : "<null payload>"; }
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
  void operator()(const OpaqueV&) const { throw std::runtime_error("an opaque payload cannot be serialized"); }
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
    default: throw std::runtime_error("unknown tag in serialized value");
  }
}

ValueList deserialize_list(std::string_view in) {
  const auto size = take<std::uint32_t>(in);
  ValueList list;
  for (std::uint32_t i = 0; i < size; ++i) list.push_back(deserialize(in));
  return list;
}

}  // namespace conforma
