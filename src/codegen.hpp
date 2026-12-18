// Conforma - the native back end: a checked program as one C++ translation unit.
//
//   source --parse--> AST --Checker--> types and effects --emit_cpp--> C++20
//          --the platform's C++ compiler, with the Conforma library--> a native executable
//
// The generated code is typed. An Int is a std::int64_t, a Float a double, a
// String a std::string, a List<T> a std::vector<T>; arithmetic, comparisons,
// control flow, indexing and calls between the program's functions are plain
// C++ with no interpreter between them. What belongs to the engine - spaces,
// actors and messages, qubits - is reached through conforma::native::Ctx,
// whose operations are the interpreter's own (include/conforma/native.hpp), so
// both back ends do the same thing in the same order.
//
// There is no machine-code emitter here: the last step is the C++ compiler.
#pragma once

#include <string>
#include <string_view>

#include "conforma/ast.hpp"

namespace conforma::codegen {

struct Options {
  std::string source_name = "program.conforma";  ///< shown in run-time error messages
};

/// The translation unit of `program`. `info` is the Checker's own, taken after
/// the successful check of exactly this program; `source` is its text (the
/// executable carries it: its declarations are applied when it starts).
std::string emit_cpp(const ast::Program& program, const ProgramInfo& info, std::string_view source,
                     const Options& options = {});

}  // namespace conforma::codegen
