// Typed binary records: the layout of a type's values, and a value in that layout.
// `pack(value)` and `unpack(bytes)` of the language are built on this.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "conforma/ast.hpp"
#include "conforma/value.hpp"

namespace conforma {

/// How deep a packed value may be nested (a list in a struct in a list ...).
inline constexpr int kPackDepth = 512;

/// True when the values of `type` have a packed form: numbers, Bool, String, lists, maps,
/// structs, enums, Option and Result of such. Otherwise `why` names the part that has none.
bool packable(const Type& type, const ProgramInfo& info, std::string& why);

/// The layout of the values of a packable type, as text (the grammar is in pack.cpp).
std::string pack_layout(const Type& type, const ProgramInfo& info);

/// The type of an actor's state field as its stored state names it: every struct and
/// enum written out to its fields and variants, in their order, so that two types have
/// the same shape only when a stored value of one reads as a value of the other.
std::string state_shape(const Type& type, const ProgramInfo& info);

/// The state fields of an actor type, in the order they are declared, each with the
/// hash of its shape (StateField in value.hpp).
std::vector<StateField> state_fields(const ast::ActorDecl& decl, const ProgramInfo& info);

/// The layout read from its text, as the value that the built-ins `pack` and `unpack`
/// take as their second argument. Throws std::runtime_error on a text pack_layout did
/// not write.
RuntimeValue parse_pack_layout(std::string_view text);

/// The bytes of `value`. Throws std::runtime_error when the value is nested deeper than
/// kPackDepth.
std::vector<std::uint8_t> pack_value(const RuntimeValue& value, const RuntimeValue& layout);

/// Reads the one value that `data` holds, all of it. False with the reason in `why`:
/// nothing is trusted, every count and every number is checked against what is there.
bool unpack_value(const std::uint8_t* data, std::size_t size, const RuntimeValue& layout, RuntimeValue& out, std::string& why);

}  // namespace conforma
