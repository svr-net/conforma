// Typed binary records (src/pack.cpp) below the language: the layout of every kind of type,
// values packed and read back in each layout, the layouts and the data that are refused, and
// the shapes of an actor's stored state.
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "conforma/ast.hpp"
#include "conforma/value.hpp"
#include "pack.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

using K = Type::Kind;

Type type_of(K kind, std::string name = {}) {
  Type t;
  t.kind = kind;
  t.name = std::move(name);
  return t;
}

Type with(K kind, Type elem) {
  Type t = type_of(kind);
  t.elem = std::make_shared<Type>(std::move(elem));
  return t;
}

Type with2(K kind, Type elem, Type elem2) {
  Type t = with(kind, std::move(elem));
  t.elem2 = std::make_shared<Type>(std::move(elem2));
  return t;
}

std::vector<std::uint8_t> packed(const RuntimeValue& value, const std::string& layout) {
  return pack_value(value, parse_pack_layout(layout));
}

/// The value read back from `bytes` in `layout`; the reason when it does not read.
std::string unpacked(const std::vector<std::uint8_t>& bytes, const std::string& layout) {
  RuntimeValue out;
  std::string why;
  if (!unpack_value(bytes.data(), bytes.size(), parse_pack_layout(layout), out, why)) return "refused: " + why;
  return out.to_string();
}

std::string thrown(const std::function<void()>& f) {
  try {
    f();
  } catch (const std::runtime_error& e) {
    return e.what();
  }
  return "nothing thrown";
}

RecordV some(RuntimeValue inside) {
  RecordV r;
  r.type = option_type();
  r.tag = 1;
  r.fields.push_back(std::move(inside));
  return r;
}

RecordV ok_or_err(std::uint32_t tag, ValueList fields) {
  RecordV r;
  r.type = result_type();
  r.tag = tag;
  r.fields = std::move(fields);
  return r;
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

}  // namespace

TEST(cov_d_pack, every_kind_of_type_has_its_layout) {
  ProgramInfo info;
  CHECK_EQ(pack_layout(type_of(K::I16), info), std::string("w"));
  CHECK_EQ(pack_layout(type_of(K::I32), info), std::string("d"));
  CHECK_EQ(pack_layout(type_of(K::U16), info), std::string("W"));
  CHECK_EQ(pack_layout(type_of(K::U32), info), std::string("D"));
  CHECK_EQ(pack_layout(type_of(K::Unit), info), std::string("u"));
  CHECK_EQ(pack_layout(with(K::List, type_of(K::Float)), info), std::string("v"));
  CHECK_EQ(pack_layout(with(K::List, type_of(K::U8)), info), std::string("y"));
  CHECK_EQ(pack_layout(with2(K::Result, type_of(K::Unit), type_of(K::String)), info), std::string("Rus"));
  // A type with no packed form has no layout either: packable() says why.
  CHECK_EQ(pack_layout(type_of(K::Qubit), info), std::string("?"));
  std::string why;
  CHECK(!packable(type_of(K::Qubit), info, why));
  CHECK(!why.empty());
}

TEST(cov_d_pack, a_struct_is_packable_when_its_fields_are) {
  ProgramInfo info;
  // struct Node { next: List<Node>, name: String }: it holds itself, and is packable.
  StructInfo node;
  node.fields.push_back({"next", with(K::List, type_of(K::Struct, "Node"))});
  node.fields.push_back({"name", type_of(K::String)});
  info.structs["Node"] = node;
  std::string why;
  CHECK(packable(type_of(K::Struct, "Node"), info, why));
  CHECK_EQ(pack_layout(type_of(K::Struct, "Node"), info), std::string("SNode{next:L^Node;;name:s;}"));
  // A struct the program does not declare, and one with a field that has no packed form.
  why.clear();
  CHECK(!packable(type_of(K::Struct, "Missing"), info, why));
  StructInfo holder;
  holder.fields.push_back({"q", type_of(K::Qubit)});
  info.structs["Holder"] = holder;
  why.clear();
  CHECK(!packable(type_of(K::Struct, "Holder"), info, why));
  // An enum that holds itself, one not declared, and one holding a part with no packed form.
  EnumInfo tree;
  tree.variants.push_back(VariantInfo{"Leaf", {}});
  tree.variants.push_back(VariantInfo{"Branch", {type_of(K::Enum, "Tree"), type_of(K::Enum, "Tree")}});
  info.enums["Tree"] = tree;
  why.clear();
  CHECK(packable(type_of(K::Enum, "Tree"), info, why));
  why.clear();
  CHECK(!packable(type_of(K::Enum, "Gone"), info, why));
  EnumInfo bad;
  bad.variants.push_back(VariantInfo{"Holds", {type_of(K::Qubit)}});
  info.enums["Bad"] = bad;
  why.clear();
  CHECK(!packable(type_of(K::Enum, "Bad"), info, why));
  // Maps and Results are packable when what they hold is (an Ok may be Unit).
  why.clear();
  CHECK(packable(with2(K::Map, type_of(K::String), type_of(K::Int)), info, why));
  CHECK(packable(with2(K::Result, type_of(K::Unit), type_of(K::String)), info, why));
  CHECK(packable(with2(K::Result, type_of(K::Int), type_of(K::String)), info, why));
  CHECK(!packable(with2(K::Map, type_of(K::String), type_of(K::Qubit)), info, why));
  // A list whose item type is not known has no packed form.
  why.clear();
  CHECK(!packable(type_of(K::List), info, why));
}

TEST(cov_d_pack, the_shape_of_stored_state_writes_out_every_type) {
  ProgramInfo info;
  StructInfo node;
  node.fields.push_back({"next", with(K::Option, type_of(K::Struct, "Node"))});
  info.structs["Node"] = node;
  EnumInfo colour;
  colour.variants.push_back(VariantInfo{"Red", {}});
  colour.variants.push_back(VariantInfo{"Mix", {type_of(K::Int), type_of(K::Float)}});
  info.enums["Colour"] = colour;
  Type array = with(K::List, type_of(K::Int));
  array.n = 3;
  CHECK_EQ(state_shape(array, info), std::string("Array<Int,3>"));
  CHECK_EQ(state_shape(with2(K::Result, type_of(K::Int), type_of(K::String)), info), std::string("Result<Int,String>"));
  CHECK_EQ(state_shape(type_of(K::Struct, "Node"), info), std::string("Node{next:Option<@0>,}"));
  CHECK_EQ(state_shape(type_of(K::Enum, "Colour"), info), std::string("Colour[Red()Mix(Int,Float,)]"));
  CHECK_EQ(state_shape(type_of(K::List), info), std::string("List<_>"));
}

TEST(cov_d_pack, values_of_every_layout_come_back) {
  CHECK_EQ(parse_pack_layout("i").to_string(), std::string("<layout>"));
  CHECK_EQ(unpacked(packed(std::int64_t{-300}, "w"), "w"), std::string("-300"));
  CHECK_EQ(unpacked(packed(std::int64_t{-70000}, "d"), "d"), std::string("-70000"));
  CHECK_EQ(unpacked(packed(true, "i"), "i"), std::string("1"));  // a Bool where an integer goes
  CHECK_EQ(unpacked(packed(std::uint64_t{7}, "x"), "x"), std::string("7"));
  CHECK_EQ(unpacked(packed(std::int64_t{70000}, "D"), "D"), std::string("70000"));
  CHECK_EQ(unpacked(packed(std::numeric_limits<std::uint64_t>::max(), "Q"), "Q"),
           RuntimeValue(std::numeric_limits<std::uint64_t>::max()).to_string());
  CHECK_EQ(unpacked(packed(std::int64_t{-5}, "x"), "x"), std::string("-5"));
  CHECK(packed(UnitV{}, "u").empty());
  CHECK_EQ(unpacked({}, "u"), RuntimeValue(UnitV{}).to_string());
  // A Vec held as a list of numbers, Bytes held as a list of integers.
  ValueList numbers = {RuntimeValue(1.5), RuntimeValue(std::int64_t{2})};
  CHECK(packed(numbers, "v") == packed(std::vector<double>{1.5, 2.0}, "v"));
  ValueList bytes = {RuntimeValue(std::int64_t{1}), RuntimeValue(std::int64_t{255})};
  BytesV raw;
  raw.data = {1, 255};
  CHECK(packed(bytes, "y") == packed(raw, "y"));
  // Arrays of Floats and of bytes are read back as a Vec and as Bytes.
  CHECK_EQ(unpacked(packed(std::vector<double>{1.0, 2.0}, "A2;f"), "A2;f"), RuntimeValue(std::vector<double>{1.0, 2.0}).to_string());
  CHECK_EQ(unpacked(packed(raw, "A2;B"), "A2;B"), RuntimeValue(raw).to_string());
  CHECK(contains(unpacked({1, 2, 3}, "A2;f"), "the data ends inside a Float"));
  CHECK(contains(unpacked({1}, "A2;B"), "the data ends inside an array of bytes"));
  // Result: an Ok of Unit holds nothing, an Err holds its value.
  CHECK(packed(ok_or_err(0, {}), "Rus") == (std::vector<std::uint8_t>{0}));
  const std::vector<std::uint8_t> err = packed(ok_or_err(1, {RuntimeValue(std::string("no"))}), "Rus");
  CHECK_EQ(err.size(), std::size_t{4});
  CHECK(contains(unpacked(err, "Rus"), "no"));
  CHECK_EQ(packed(some(std::int64_t{3}), "Oi").size(), std::size_t{2});
}

TEST(cov_d_pack, values_that_do_not_fit_their_layout_are_refused) {
  CHECK(contains(thrown([] { packed(std::string("text"), "i"); }), "where the type has an integer"));
  CHECK(contains(thrown([] { packed(std::int64_t{1}, "Oi"); }), "where the type has a struct, an enum, an Option or a Result"));
  CHECK(contains(thrown([] { packed(std::vector<double>{1.0}, "A2;f"); }), "1 items where the type has an array of 2"));
  CHECK(contains(thrown([] { pack_value(std::int64_t{1}, std::int64_t{2}); }), "need the layout of the type"));
  RuntimeValue out;
  std::string why;
  const std::uint8_t one[] = {0};
  CHECK(contains(thrown([&] { unpack_value(one, 1, RuntimeValue(std::string("not a layout")), out, why); }), "need the layout"));
}

TEST(cov_d_pack, layouts_that_no_type_has_are_refused) {
  for (const char* text : {"", "Z", "A1234567;i", "A;i", "^Nope;", "S{}", "SN{a:i", "SN{a:i;", "SN{a:i}", "LL", "i?"}) {
    CHECK_MSG(contains(thrown([&] { parse_pack_layout(text); }), "this is not the layout of a type"), text);
  }
}

TEST(cov_d_pack, numbers_too_long_for_their_width_are_refused) {
  // Ten bytes, each saying another follows: more than 64 bits.
  std::vector<std::uint8_t> long64(10, 0xFF);
  CHECK(contains(unpacked(long64, "Q"), "does not fit in 64 bits"));
  // Nineteen bytes, each saying another follows: more than 128 bits.
  std::vector<std::uint8_t> long128(19, 0xFF);
  CHECK(contains(unpacked(long128, "X"), "does not fit in 128 bits"));
  // An I16 and an I32 out of their range.
  CHECK(contains(unpacked(packed(std::int64_t{40000}, "i"), "w"), "does not fit an I16"));
  CHECK(contains(unpacked(packed(std::int64_t{1} << 40, "i"), "d"), "does not fit an I32"));
}
