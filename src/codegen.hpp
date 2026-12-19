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
#include <vector>

#include "conforma/ast.hpp"

namespace conforma::codegen {

/// The translation unit of `program`. `info` is the Checker's own, taken after
/// the successful check of exactly this program; `sources` are its files (the
/// executable carries them: their declarations are applied when it starts, and
/// a run-time error shows its line).
/// With `library`, the program has no `main`: C and JavaScript call its exported functions
/// (`export def`), and the first call starts it (see native::ExportCall).
std::string emit_cpp(const ast::Program& program, const ProgramInfo& info, const SourceSet& sources, bool library = false);

/// The C++ files the `extern` blocks of `program` name, to compile and link with it: absolute
/// paths, each once, in the order they are written.
std::vector<std::string> cpp_sources(const ast::Program& program, const SourceSet& sources);

/// The program declares functions written in C++ (`extern`): it runs only compiled.
bool calls_cpp(const ast::Program& program);

/// The names C and JavaScript call a library by: its exported functions (`export def`).
std::vector<std::string> export_names(const ast::Program& program);

/// The C header of a library's exported functions; `from` names the program in its comment.
std::string exports_header(const ast::Program& program, const ProgramInfo& info, const std::string& from);

/// The end of the JavaScript of a library compiled to WebAssembly: `conformaLoad()`, which
/// gives the exported functions as JavaScript functions.
std::string exports_js(const ast::Program& program, const ProgramInfo& info, const std::string& wasm_file);

}  // namespace conforma::codegen
