// Typed binary records.
//
// A packed value holds no names and no types: its layout is the type, known to the
// program that packs and to the program that unpacks. The form is the same on every
// machine and has one encoding per value, so equal values are equal bytes.
//
//   Int, I8, I16, I32    a varint of the zigzag form (small numbers of either sign are short)
//   U16, U32, U64        a varint: seven bits a byte, low bits first, in its shortest form
//   I128, U128           the same, of 128 bits (up to 19 bytes)
//   U8, Bool             one byte (a Bool is 0 or 1)
//   Float                eight bytes, IEEE 754, low byte first
//   F32                  four bytes, IEEE 754, low byte first
//   String               its length in bytes as a varint, then the bytes
//   Bytes                the same
//   Vec, List<Float>     the count as a varint, then eight bytes each
//   List<T>              the count as a varint, then the items
//   Array<T, N>          the N items, with no count: the type says how many
//   Map<K, V>            the count as a varint, then key and value of each entry, in the map's order
//   Option<T>            one byte: 0 for None, 1 for Some and then the value
//   Result<T, E>         one byte: 0 for Ok, 1 for Err, then the value (nothing for Unit)
//   a struct             its fields in the order they are declared
//   an enum              the variant's number as a varint, then what the variant holds
//
// The layout of a type as text, which the two back ends hand to the built-ins:
//
//   i b w d  Int I8 I16 I32      B W D Q  U8 U16 U32 U64      f t s u  Float Bool String Unit
//   g  F32                       x X  I128 U128
//   v  Vec or List<Float>        y  Bytes                     L<T>  M<K><V>  O<T>  R<T><E>
//   A<N>;<T>                     Array<T, N>
//   S<name>{<field>:<T>;...}     a struct, where it is first met
//   E<name>{<variant>:<T>...;...}  an enum, where it is first met
//   ^<name>;                     a struct or an enum met before (or the one being described)
#include "pack.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>

#include "conforma/native.hpp"

namespace conforma {
namespace {

struct Layout final : MessagePayload {
  enum class Kind : std::uint8_t { Int, I8, I16, I32, U8, U16, U32, U64, Float, Bool, String, Unit, Vec, Bytes, List, Map, Option, Result, Record, F32, I128, U128, Array };
  struct Node {
    Kind kind = Kind::Unit;
    int a = -1;  ///< the item of a List, the key of a Map, the inside of an Option, the Ok of a Result; the record of a Record
    int b = -1;  ///< the value of a Map, the Err of a Result; how many items an Array holds
  };
  struct Record {
    std::shared_ptr<const RecordType> type;
    std::vector<std::vector<int>> parts;  ///< a struct: its fields; an enum: what each variant holds
  };
  std::vector<Node> nodes;
  std::vector<Record> records;
  int root = -1;
  std::string describe() const override { return "<layout>"; }
};

using Kind = Layout::Kind;

const Layout& layout_of(const RuntimeValue& value) {
  if (const OpaqueV* opaque = std::get_if<OpaqueV>(&value.v)) {
    if (const auto* layout = dynamic_cast<const Layout*>(opaque->payload.get())) return *layout;
  }
  throw std::runtime_error("`pack` and `unpack` need the layout of the type");
}

// --- the layout of a type ----------------------------------------------------------------

bool packable_part(const Type& t, const ProgramInfo& info, std::set<std::string>& seen, std::string& why) {
  using K = Type::Kind;
  switch (t.kind) {
    case K::Int:
    case K::I8:
    case K::I16:
    case K::I32:
    case K::U8:
    case K::U16:
    case K::U32:
    case K::U64:
    case K::I128:
    case K::U128:
    case K::Float:
    case K::F32:
    case K::Bool:
    case K::String:
    case K::Vec: return true;
    case K::List:
    case K::Option: return t.elem != nullptr && packable_part(*t.elem, info, seen, why);
    case K::Map: return t.elem && t.elem2 && packable_part(*t.elem, info, seen, why) && packable_part(*t.elem2, info, seen, why);
    case K::Result:
      return t.elem && t.elem2 && (t.elem->kind == K::Unit || packable_part(*t.elem, info, seen, why)) &&
             packable_part(*t.elem2, info, seen, why);
    case K::Struct: {
      if (!seen.insert(t.name).second) return true;
      const auto found = info.structs.find(t.name);
      if (found == info.structs.end()) break;
      for (const auto& field : found->second.fields) {
        if (!packable_part(field.second, info, seen, why)) return false;
      }
      return true;
    }
    case K::Enum: {
      if (!seen.insert(t.name).second) return true;
      const auto found = info.enums.find(t.name);
      if (found == info.enums.end()) break;
      for (const VariantInfo& variant : found->second.variants) {
        for (const Type& part : variant.fields) {
          if (!packable_part(part, info, seen, why)) return false;
        }
      }
      return true;
    }
    default: break;
  }
  if (why.empty()) why = t.str();
  return false;
}

void write_layout(const Type& t, const ProgramInfo& info, std::set<std::string>& seen, std::string& out) {
  using K = Type::Kind;
  switch (t.kind) {
    case K::Int: out += 'i'; return;
    case K::I8: out += 'b'; return;
    case K::I16: out += 'w'; return;
    case K::I32: out += 'd'; return;
    case K::U8: out += 'B'; return;
    case K::U16: out += 'W'; return;
    case K::U32: out += 'D'; return;
    case K::U64: out += 'Q'; return;
    case K::I128: out += 'x'; return;
    case K::U128: out += 'X'; return;
    case K::Float: out += 'f'; return;
    case K::F32: out += 'g'; return;
    case K::Bool: out += 't'; return;
    case K::String: out += 's'; return;
    case K::Unit: out += 'u'; return;
    case K::Vec: out += 'v'; return;
    case K::List:
      if (t.n >= 0) {  // Array<T, N>
        out += 'A' + std::to_string(t.n) + ';';
        if (t.elem) write_layout(*t.elem, info, seen, out);
      } else if (t.elem && t.elem->kind == K::Float) {
        out += 'v';
      } else if (t.elem && t.elem->kind == K::U8) {
        out += 'y';
      } else {
        out += 'L';
        if (t.elem) write_layout(*t.elem, info, seen, out);
      }
      return;
    case K::Option:
      out += 'O';
      if (t.elem) write_layout(*t.elem, info, seen, out);
      return;
    case K::Map:
    case K::Result:
      out += t.kind == K::Map ? 'M' : 'R';
      if (t.elem) write_layout(*t.elem, info, seen, out);
      if (t.elem2) write_layout(*t.elem2, info, seen, out);
      return;
    case K::Struct:
    case K::Enum: {
      if (!seen.insert(t.name).second) {
        out += '^';
        out += plain_name(t.name);
        out += ';';
        return;
      }
      out += t.kind == K::Struct ? 'S' : 'E';
      out += plain_name(t.name);  // as written: the layout does not depend on which file declares the type
      out += '{';
      if (t.kind == K::Struct) {
        for (const auto& field : info.structs.at(t.name).fields) {
          out += field.first;
          out += ':';
          write_layout(field.second, info, seen, out);
          out += ';';
        }
      } else {
        for (const VariantInfo& variant : info.enums.at(t.name).variants) {
          out += plain_name(variant.name);
          out += ':';
          for (const Type& part : variant.fields) write_layout(part, info, seen, out);
          out += ';';
        }
      }
      out += '}';
      return;
    }
    default: out += '?'; return;
  }
}

struct LayoutReader {
  std::string_view text;
  Layout& out;
  std::size_t at = 0;
  std::map<std::string, int> named;

  [[noreturn]] void bad() const { throw std::runtime_error("this is not the layout of a type: " + std::string(text)); }
  char next() {
    if (at >= text.size()) bad();
    return text[at++];
  }
  bool more(char end) const { return at < text.size() && text[at] != end; }
  std::string name(char end) {
    std::string word;
    for (char c = next(); c != end; c = next()) word += c;
    if (word.empty()) bad();
    return word;
  }
  /// One type; its node's index. (Nodes are reached by index: reading the parts adds nodes.)
  int node() {
    const char c = next();
    const int index = static_cast<int>(out.nodes.size());
    out.nodes.emplace_back();
    const auto leaf = [&](Kind kind) {
      out.nodes[static_cast<std::size_t>(index)].kind = kind;
      return index;
    };
    switch (c) {
      case 'i': return leaf(Kind::Int);
      case 'b': return leaf(Kind::I8);
      case 'w': return leaf(Kind::I16);
      case 'd': return leaf(Kind::I32);
      case 'B': return leaf(Kind::U8);
      case 'W': return leaf(Kind::U16);
      case 'D': return leaf(Kind::U32);
      case 'Q': return leaf(Kind::U64);
      case 'x': return leaf(Kind::I128);
      case 'X': return leaf(Kind::U128);
      case 'f': return leaf(Kind::Float);
      case 'g': return leaf(Kind::F32);
      case 't': return leaf(Kind::Bool);
      case 's': return leaf(Kind::String);
      case 'u': return leaf(Kind::Unit);
      case 'v': return leaf(Kind::Vec);
      case 'y': return leaf(Kind::Bytes);
      case 'A': {
        const std::string digits = name(';');
        if (digits.size() > 6 || digits.find_first_not_of("0123456789") != std::string::npos) bad();
        const int count = std::stoi(digits);
        const int a = node();
        out.nodes[static_cast<std::size_t>(index)] = {Kind::Array, a, count};
        return index;
      }
      case 'L':
      case 'O': {
        const int a = node();
        out.nodes[static_cast<std::size_t>(index)] = {c == 'L' ? Kind::List : Kind::Option, a, -1};
        return index;
      }
      case 'M':
      case 'R': {
        const int a = node();
        const int b = node();
        out.nodes[static_cast<std::size_t>(index)] = {c == 'M' ? Kind::Map : Kind::Result, a, b};
        return index;
      }
      case '^': {
        const auto found = named.find(name(';'));
        if (found == named.end()) bad();
        out.nodes[static_cast<std::size_t>(index)] = {Kind::Record, found->second, -1};
        return index;
      }
      case 'S':
      case 'E': {
        auto type = std::make_shared<RecordType>();
        type->name = name('{');
        type->is_enum = c == 'E';
        const int record = static_cast<int>(out.records.size());
        out.records.emplace_back();
        named[type->name] = record;
        out.nodes[static_cast<std::size_t>(index)] = {Kind::Record, record, -1};
        std::vector<std::vector<int>> parts;
        if (c == 'S') parts.emplace_back();
        while (more('}')) {
          std::string part = name(':');
          if (c == 'S') {
            type->fields.push_back(std::move(part));
            parts[0].push_back(node());
          } else {
            type->variants.push_back(std::move(part));
            parts.emplace_back();
            while (more(';')) parts.back().push_back(node());
          }
          if (next() != ';') bad();
        }
        if (next() != '}' || parts.empty() || (c == 'S' && parts[0].empty())) bad();
        out.records[static_cast<std::size_t>(record)].type = std::move(type);
        out.records[static_cast<std::size_t>(record)].parts = std::move(parts);
        return index;
      }
      default: bad();
    }
  }
};

// --- a value into bytes ---------------------------------------------------------------------

std::uint64_t integer(const RuntimeValue& v) {
  if (const auto* i = std::get_if<std::int64_t>(&v.v)) return static_cast<std::uint64_t>(*i);
  if (const auto* u = std::get_if<std::uint64_t>(&v.v)) return *u;
  if (const auto* b = std::get_if<bool>(&v.v)) return *b ? 1 : 0;
  throw std::runtime_error(std::string("`pack` found a ") + v.type_name() + " where the type has an integer");
}

uint128 integer128(const RuntimeValue& v) {
  if (const auto* w = std::get_if<I128V>(&v.v)) return static_cast<uint128>(w->v);
  if (const auto* w = std::get_if<U128V>(&v.v)) return w->v;
  if (const auto* i = std::get_if<std::int64_t>(&v.v)) return static_cast<uint128>(static_cast<int128>(*i));
  return integer(v);
}

const RecordV& record(const RuntimeValue& v) {
  if (const auto* r = std::get_if<RecordV>(&v.v)) return *r;
  throw std::runtime_error(std::string("`pack` found a ") + v.type_name() + " where the type has a struct, an enum, an Option or a Result");
}

struct Packer {
  const Layout& layout;
  std::vector<std::uint8_t>& out;

  void varint(std::uint64_t x) {
    while (x >= 0x80) {
      out.push_back(static_cast<std::uint8_t>(x) | 0x80);
      x >>= 7;
    }
    out.push_back(static_cast<std::uint8_t>(x));
  }
  void varint128(uint128 x) {
    while (x >= 0x80) {
      out.push_back(static_cast<std::uint8_t>(x) | 0x80);
      x >>= 7;
    }
    out.push_back(static_cast<std::uint8_t>(x));
  }
  void real(double d) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &d, sizeof bits);
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<std::uint8_t>(bits >> (8 * i)));
  }
  void put(const RuntimeValue& v, int at, int depth) {
    if (depth > kPackDepth) throw std::runtime_error("`pack` takes values nested up to " + std::to_string(kPackDepth) + " deep; this one goes deeper");
    const Layout::Node n = layout.nodes[static_cast<std::size_t>(at)];
    switch (n.kind) {
      case Kind::Int:
      case Kind::I8:
      case Kind::I16:
      case Kind::I32: {
        const auto x = static_cast<std::int64_t>(integer(v));
        varint((static_cast<std::uint64_t>(x) << 1) ^ static_cast<std::uint64_t>(x >> 63));
        break;
      }
      case Kind::U8: out.push_back(static_cast<std::uint8_t>(integer(v))); break;
      case Kind::U16:
      case Kind::U32:
      case Kind::U64: varint(integer(v)); break;
      case Kind::I128: {
        const uint128 x = integer128(v);
        varint128((x << 1) ^ static_cast<uint128>(static_cast<int128>(x) >> 127));
        break;
      }
      case Kind::U128: varint128(integer128(v)); break;
      case Kind::Float: real(v.number()); break;
      case Kind::F32: {
        const std::uint32_t bits = f32_bits(v.number());
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(bits >> (8 * i)));
        break;
      }
      case Kind::Bool: out.push_back(v.as<bool>() ? 1 : 0); break;
      case Kind::String: {
        const std::string& s = v.as<std::string>();
        varint(s.size());
        out.insert(out.end(), s.begin(), s.end());
        break;
      }
      case Kind::Unit: break;
      case Kind::Vec:
        if (const auto* numbers = std::get_if<std::vector<double>>(&v.v)) {
          varint(numbers->size());
          for (const double d : *numbers) real(d);
        } else {
          const ValueList& items = v.as<ValueList>();
          varint(items.size());
          for (const RuntimeValue& item : items) real(item.number());
        }
        break;
      case Kind::Bytes:
        if (const auto* bytes = std::get_if<BytesV>(&v.v)) {
          varint(bytes->data.size());
          out.insert(out.end(), bytes->data.begin(), bytes->data.end());
        } else {
          const ValueList& items = v.as<ValueList>();
          varint(items.size());
          for (const RuntimeValue& item : items) out.push_back(static_cast<std::uint8_t>(integer(item)));
        }
        break;
      case Kind::List: {
        const ValueList& items = v.as<ValueList>();
        varint(items.size());
        for (const RuntimeValue& item : items) put(item, n.a, depth + 1);
        break;
      }
      case Kind::Array: {  // the items alone: the type says how many
        const auto count = static_cast<std::size_t>(n.b);
        const auto holds = [&](std::size_t size) {
          if (size != count) {
            throw std::runtime_error("`pack` found " + std::to_string(size) + " items where the type has an array of " + std::to_string(count));
          }
        };
        if (const auto* numbers = std::get_if<std::vector<double>>(&v.v)) {
          holds(numbers->size());
          for (const double d : *numbers) put(RuntimeValue(d), n.a, depth + 1);
        } else if (const auto* bytes = std::get_if<BytesV>(&v.v)) {
          holds(bytes->data.size());
          for (const std::uint8_t b : bytes->data) put(RuntimeValue(static_cast<std::int64_t>(b)), n.a, depth + 1);
        } else {
          const ValueList& items = v.as<ValueList>();
          holds(items.size());
          for (const RuntimeValue& item : items) put(item, n.a, depth + 1);
        }
        break;
      }
      case Kind::Map: {
        const MapV& map = v.as<MapV>();
        varint(map.entries.size());
        map.entries.each([&](const RuntimeValue& key, const RuntimeValue& value) {
          put(key, n.a, depth + 1);
          put(value, n.b, depth + 1);
        });
        break;
      }
      case Kind::Option: {
        const RecordV& r = record(v);
        out.push_back(r.tag != 0 ? 1 : 0);
        if (r.tag != 0) put(r.fields.at(0), n.a, depth + 1);
        break;
      }
      case Kind::Result: {
        const RecordV& r = record(v);
        out.push_back(r.tag != 0 ? 1 : 0);
        const int inside = r.tag != 0 ? n.b : n.a;
        if (layout.nodes[static_cast<std::size_t>(inside)].kind != Kind::Unit) put(r.fields.at(0), inside, depth + 1);
        break;
      }
      case Kind::Record: {
        const Layout::Record& shape = layout.records[static_cast<std::size_t>(n.a)];
        const RecordV& r = record(v);
        std::size_t which = 0;
        if (shape.type->is_enum) {
          which = r.tag;
          if (which >= shape.parts.size()) throw std::runtime_error("`pack` found a variant that " + shape.type->name + " does not have");
          varint(which);
        }
        const std::vector<int>& parts = shape.parts[which];
        for (std::size_t i = 0; i < parts.size(); ++i) put(r.fields.at(i), parts[i], depth + 1);
        break;
      }
    }
  }
};

// --- bytes into a value ---------------------------------------------------------------------

struct Unpacker {
  const Layout& layout;
  const std::uint8_t* begin;
  const std::uint8_t* at;
  const std::uint8_t* end;
  std::string why;

  bool fail(std::string message) {
    if (why.empty()) why = std::move(message);
    return false;
  }
  std::size_t left() const { return static_cast<std::size_t>(end - at); }
  // Where a thing starts is kept as a number; the words for it are made only for a message.
  std::size_t offset() const { return static_cast<std::size_t>(at - begin); }
  static std::string at_byte(std::size_t where) { return "byte " + std::to_string(where); }
  std::string here() const { return at_byte(offset()); }
  bool ended(const char* what) { return fail(std::string("the data ends inside ") + what + " (it is " + std::to_string(end - begin) + " bytes long)"); }

  bool varint(std::uint64_t& x) {
    x = 0;
    const std::size_t start = offset();
    for (int shift = 0;; shift += 7) {  // ends by the last byte that fits: a byte that says more follow does not
      if (at == end) return ended("a number");
      const std::uint8_t byte = *at++;
      if (shift == 63 && byte > 1) return fail("the number at " + at_byte(start) + " does not fit in 64 bits");
      x |= static_cast<std::uint64_t>(byte & 0x7F) << shift;
      if ((byte & 0x80) == 0) {
        if (byte == 0 && shift != 0) return fail("the number at " + at_byte(start) + " is not in its shortest form");
        return true;
      }
    }
  }
  bool varint128(uint128& x) {
    x = 0;
    const std::size_t start = offset();
    for (int shift = 0;; shift += 7) {  // ends by the last byte that fits: a byte that says more follow does not
      if (at == end) return ended("a number");
      const std::uint8_t byte = *at++;
      if (shift == 126 && byte > 3) return fail("the number at " + at_byte(start) + " does not fit in 128 bits");
      x |= static_cast<uint128>(byte & 0x7F) << shift;
      if ((byte & 0x80) == 0) {
        if (byte == 0 && shift != 0) return fail("the number at " + at_byte(start) + " is not in its shortest form");
        return true;
      }
    }
  }
  /// A count of things that take at least `least` bytes each: more than fit in what is left is an error.
  bool count(std::uint64_t& n, std::size_t least) {
    const std::size_t start = offset();
    if (!varint(n)) return false;
    if (n > left() / least) {
      return fail("the count " + std::to_string(n) + " at " + at_byte(start) + " is more than the " + std::to_string(left()) + " bytes that follow can hold");
    }
    return true;
  }
  bool flag(std::uint8_t& out, const char* what) {
    if (at == end) return ended(what);
    if (*at > 1) return fail(here() + " is " + std::to_string(*at) + " where " + what + " has 0 or 1");
    out = *at++;
    return true;
  }
  bool real(double& d) {
    if (left() < 8) return ended("a Float");
    std::uint64_t bits = 0;
    for (int i = 0; i < 8; ++i) bits |= static_cast<std::uint64_t>(at[i]) << (8 * i);
    at += 8;
    std::memcpy(&d, &bits, sizeof d);
    return true;
  }
  bool is_signed(std::int64_t& out, std::int64_t low, std::int64_t high, const char* type) {
    const std::size_t start = offset();
    std::uint64_t x = 0;
    if (!varint(x)) return false;
    out = static_cast<std::int64_t>(x >> 1) ^ -static_cast<std::int64_t>(x & 1);
    if (out < low || out > high) return fail("the number " + std::to_string(out) + " at " + at_byte(start) + " does not fit " + type);
    return true;
  }
  bool is_unsigned(std::uint64_t& out, std::uint64_t high, const char* type) {
    const std::size_t start = offset();
    if (!varint(out)) return false;
    if (out > high) return fail("the number " + std::to_string(out) + " at " + at_byte(start) + " does not fit " + type);
    return true;
  }
  bool parts(const std::vector<int>& of, int depth, ValueList& fields) {
    fields.reserve(of.size());
    for (const int part : of) {
      RuntimeValue value;
      if (!get(part, depth + 1, value)) return false;
      fields.push_back(std::move(value));
    }
    return true;
  }

  bool get(int index, int depth, RuntimeValue& out) {
    if (depth > kPackDepth) return fail("the data is nested more than " + std::to_string(kPackDepth) + " deep");
    const Layout::Node n = layout.nodes[static_cast<std::size_t>(index)];
    constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
    constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
    switch (n.kind) {
      case Kind::Int:
      case Kind::I8:
      case Kind::I16:
      case Kind::I32: {
        std::int64_t x = 0;
        const bool ok = n.kind == Kind::Int   ? is_signed(x, kMin, kMax, "an Int")
                        : n.kind == Kind::I8  ? is_signed(x, -128, 127, "an I8")
                        : n.kind == Kind::I16 ? is_signed(x, -32768, 32767, "an I16")
                                              : is_signed(x, -2147483648LL, 2147483647LL, "an I32");
        if (!ok) return false;
        out = x;
        return true;
      }
      case Kind::U8:
        if (at == end) return ended("a U8");
        out = static_cast<std::int64_t>(*at++);
        return true;
      case Kind::U16:
      case Kind::U32: {
        std::uint64_t x = 0;
        if (!(n.kind == Kind::U16 ? is_unsigned(x, 0xFFFF, "a U16") : is_unsigned(x, 0xFFFFFFFFULL, "a U32"))) return false;
        out = static_cast<std::int64_t>(x);
        return true;
      }
      case Kind::U64: {
        std::uint64_t x = 0;
        if (!varint(x)) return false;
        out = x;
        return true;
      }
      case Kind::I128: {
        uint128 x = 0;
        if (!varint128(x)) return false;
        out = I128V{static_cast<int128>(x >> 1) ^ -static_cast<int128>(x & 1)};
        return true;
      }
      case Kind::U128: {
        uint128 x = 0;
        if (!varint128(x)) return false;
        out = U128V{x};
        return true;
      }
      case Kind::Float: {
        double d = 0.0;
        if (!real(d)) return false;
        out = d;
        return true;
      }
      case Kind::F32: {
        if (left() < 4) return ended("an F32");
        std::uint32_t bits = 0;
        for (int i = 0; i < 4; ++i) bits |= static_cast<std::uint32_t>(at[i]) << (8 * i);
        at += 4;
        out = f32_from_bits(bits);
        return true;
      }
      case Kind::Bool: {
        std::uint8_t b = 0;
        if (!flag(b, "a Bool")) return false;
        out = b != 0;
        return true;
      }
      case Kind::String: {
        std::uint64_t size = 0;
        if (!count(size, 1)) return false;
        out = std::string(reinterpret_cast<const char*>(at), static_cast<std::size_t>(size));
        at += size;
        return true;
      }
      case Kind::Unit:
        out = UnitV{};
        return true;
      case Kind::Vec: {
        std::uint64_t size = 0;
        if (!count(size, 8)) return false;
        std::vector<double> numbers(static_cast<std::size_t>(size));
        for (double& d : numbers) {
          if (!real(d)) return false;
        }
        out = std::move(numbers);
        return true;
      }
      case Kind::Bytes: {
        std::uint64_t size = 0;
        if (!count(size, 1)) return false;
        BytesV bytes;
        bytes.data.assign(at, at + size);
        at += size;
        out = std::move(bytes);
        return true;
      }
      case Kind::Array: {  // N items, held as the interpreter holds an array of their type
        const auto size = static_cast<std::size_t>(n.b);
        const Kind item = layout.nodes[static_cast<std::size_t>(n.a)].kind;
        if (item == Kind::Float) {
          std::vector<double> numbers(size);
          for (double& d : numbers) {
            if (!real(d)) return false;
          }
          out = std::move(numbers);
          return true;
        }
        if (item == Kind::U8) {
          if (left() < size) return ended("an array of bytes");
          BytesV bytes;
          bytes.data.assign(at, at + size);
          at += size;
          out = std::move(bytes);
          return true;
        }
        ValueList items;
        items.reserve(size);
        for (std::size_t i = 0; i < size; ++i) {
          RuntimeValue value;
          if (!get(n.a, depth + 1, value)) return false;
          items.push_back(std::move(value));
        }
        out = std::move(items);
        return true;
      }
      case Kind::List: {
        std::uint64_t size = 0;
        if (!count(size, 1)) return false;
        // Room for every item at once: `count` has checked that each could take a byte of what is left, so this is no
        // more than a list of that many one-byte items would need.
        ValueList items;
        items.reserve(static_cast<std::size_t>(size));
        for (std::uint64_t i = 0; i < size; ++i) {
          RuntimeValue item;
          if (!get(n.a, depth + 1, item)) return false;
          items.push_back(std::move(item));
        }
        out = std::move(items);
        return true;
      }
      case Kind::Map: {
        std::uint64_t size = 0;
        if (!count(size, 2)) return false;
        MapV map;
        map.entries.reserve(static_cast<std::size_t>(size));  // the entries once, and the table at its final size
        for (std::uint64_t i = 0; i < size; ++i) {
          const std::size_t start = offset();
          RuntimeValue key;
          RuntimeValue value;
          if (!get(n.a, depth + 1, key) || !get(n.b, depth + 1, value)) return false;
          if (map.entries.find(key) != nullptr) return fail("the key " + key.to_string() + " at " + at_byte(start) + " is in the map twice");
          map.entries.slot(key) = std::move(value);
        }
        out = std::move(map);
        return true;
      }
      case Kind::Option:
      case Kind::Result: {
        std::uint8_t tag = 0;
        if (!flag(tag, n.kind == Kind::Option ? "an Option" : "a Result")) return false;
        RecordV r;
        r.type = n.kind == Kind::Option ? option_type() : result_type();
        r.tag = tag;
        const int inside = n.kind == Kind::Option ? (tag != 0 ? n.a : -1) : (tag != 0 ? n.b : n.a);
        if (inside >= 0 && layout.nodes[static_cast<std::size_t>(inside)].kind != Kind::Unit) {
          if (!parts({inside}, depth, r.fields)) return false;
        }
        out = std::move(r);
        return true;
      }
      case Kind::Record: break;  // below
    }
    const Layout::Record& shape = layout.records[static_cast<std::size_t>(n.a)];
    RecordV r;
    r.type = shape.type;
    std::uint64_t which = 0;
    if (shape.type->is_enum) {
      const std::size_t start = offset();
      if (!varint(which)) return false;
      if (which >= shape.parts.size()) {
        return fail("the variant " + std::to_string(which) + " at " + at_byte(start) + " is not one of " + shape.type->name + ": it has " +
                    std::to_string(shape.parts.size()));
      }
      r.tag = static_cast<std::uint32_t>(which);
    }
    if (!parts(shape.parts[static_cast<std::size_t>(which)], depth, r.fields)) return false;
    out = std::move(r);
    return true;
  }
};

}  // namespace

bool packable(const Type& type, const ProgramInfo& info, std::string& why) {
  std::set<std::string> seen;
  return packable_part(type, info, seen, why);
}

std::string pack_layout(const Type& type, const ProgramInfo& info) {
  std::set<std::string> seen;
  std::string out;
  write_layout(type, info, seen, out);
  return out;
}

namespace {

/// `open` holds the structs and enums being written, outermost first: a type that holds
/// itself is written as `@` and the depth where it was opened.
void write_shape(const Type& t, const ProgramInfo& info, std::vector<std::string>& open, std::string& out) {
  using K = Type::Kind;
  const auto part = [&](const Type* inner) {
    if (inner == nullptr) {
      out += '_';
    } else {
      write_shape(*inner, info, open, out);
    }
  };
  switch (t.kind) {
    case K::List:
      if (t.n >= 0) {
        out += "Array<";
        part(t.elem.get());
        out += ',' + std::to_string(t.n) + '>';
        return;
      }
      out += "List<";
      part(t.elem.get());
      out += '>';
      return;
    case K::Option: out += "Option<"; part(t.elem.get()); out += '>'; return;
    case K::Map: out += "Map<"; part(t.elem.get()); out += ','; part(t.elem2.get()); out += '>'; return;
    case K::Result: out += "Result<"; part(t.elem.get()); out += ','; part(t.elem2.get()); out += '>'; return;
    case K::Struct:
    case K::Enum: {
      for (std::size_t i = 0; i < open.size(); ++i) {
        if (open[i] == t.name) {
          out += '@' + std::to_string(i);
          return;
        }
      }
      out += plain_name(t.name);
      open.push_back(t.name);
      if (const auto st = info.structs.find(t.name); t.kind == K::Struct && st != info.structs.end()) {
        out += '{';
        for (const auto& [field, field_type] : st->second.fields) {
          out += field + ':';
          write_shape(field_type, info, open, out);
          out += ',';
        }
        out += '}';
      } else if (const auto en = info.enums.find(t.name); t.kind == K::Enum && en != info.enums.end()) {
        out += '[';
        for (const VariantInfo& variant : en->second.variants) {
          out += plain_name(variant.name) + '(';
          for (const Type& inner : variant.fields) {
            write_shape(inner, info, open, out);
            out += ',';
          }
          out += ')';
        }
        out += ']';
      }
      open.pop_back();
      return;
    }
    default: out += plain_name(t.str()); return;
  }
}

}  // namespace

std::string state_shape(const Type& type, const ProgramInfo& info) {
  std::vector<std::string> open;
  std::string out;
  write_shape(type, info, open, out);
  return out;
}

std::vector<StateField> state_fields(const ast::ActorDecl& decl, const ProgramInfo& info) {
  std::vector<StateField> fields;
  const auto actor = info.actors.find(decl.name);
  if (actor == info.actors.end()) return fields;
  for (const ast::StateDecl& state : decl.state) {
    const auto type = actor->second.state.find(state.name);
    if (type == actor->second.state.end()) continue;
    StateField field;
    field.name = state.name;
    field.type = plain_name(type->second.str());
    field.shape = Rng::hash(state_shape(type->second, info));
    fields.push_back(std::move(field));
  }
  return fields;
}

RuntimeValue parse_pack_layout(std::string_view text) {
  auto layout = std::make_shared<Layout>();
  LayoutReader reader{text, *layout, 0, {}};
  layout->root = reader.node();
  if (reader.at != text.size()) reader.bad();
  return OpaqueV{std::move(layout)};
}

std::vector<std::uint8_t> pack_value(const RuntimeValue& value, const RuntimeValue& layout) {
  const Layout& shape = layout_of(layout);
  std::vector<std::uint8_t> out;
  Packer{shape, out}.put(value, shape.root, 0);
  return out;
}

bool unpack_value(const std::uint8_t* data, std::size_t size, const RuntimeValue& layout, RuntimeValue& out, std::string& why) {
  const Layout& shape = layout_of(layout);
  Unpacker reader{shape, data, data, data + size, {}};
  if (!reader.get(shape.root, 0, out)) {
    why = std::move(reader.why);
    return false;
  }
  if (reader.at != reader.end) {
    why = std::to_string(reader.left()) + " byte(s) are left over after the value";
    return false;
  }
  return true;
}

namespace native {

RuntimeValue layout(std::string_view text) { return parse_pack_layout(text); }

}  // namespace native

}  // namespace conforma
