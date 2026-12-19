// Conforma - the WebAssembly target of `conforma build`.
//
//   source --emit_cpp--> C++20 --Emscripten's em++, with the runtime compiled for WebAssembly-->
//          program.wasm (the module) and program.js (the code that loads and starts it)
//
// The translation unit is the one a native build compiles, and the runtime is the same
// library compiled by Emscripten (lib/wasm/libconforma.a), so a WebAssembly program does
// what the native executable does: `node program.js [arguments]` prints the same on
// standard output and standard error and ends with the same status. Files and the
// standard streams are those of the machine (Node.js gives them to the module).
//
// What the target does not have is refused when the program is built (`refusals`): a
// pool of threads. A WebAssembly program runs its actors on one thread, in the order the
// seed gives (`threads: 0`).
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "conforma/ast.hpp"

namespace conforma::wasm {

/// What `program` asks for that a WebAssembly program does not have: an error each, with
/// the place (E0801). Empty for a program the target can run.
std::vector<Diagnostic> refusals(const ast::Program& program);

/// The options em++ compiles a program with, after `-std=c++20 -O2`: C++ exceptions as
/// WebAssembly's own.
std::string_view compile_options();

/// The options em++ links the compiled program and the runtime with: the files and
/// streams of Node.js, a stack as large as a native program's main thread, memory that
/// grows. The link is Emscripten's quick one (`-O1`): the program and the runtime are
/// optimised when they are compiled, and its slower pass over the whole module is left out.
std::string_view link_options();

/// The options em++ links a library with (`conforma build --target wasm --lib`): no start;
/// `exports` (the program's exported functions) and what their loader needs are reachable
/// from JavaScript; it loads in a browser, a worker or Node.js; its files are in memory.
std::string library_link_options(const std::vector<std::string>& exports);

/// The end of program.js: starts the module on a thread whose stack holds calls nested
/// as deep as the module's own stack allows, hands it the arguments and passes on its
/// exit status.
std::string_view loader();

}  // namespace conforma::wasm
