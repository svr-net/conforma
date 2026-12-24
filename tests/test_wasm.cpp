// The WebAssembly target of `conforma build`: what it refuses, and what it hands to
// Emscripten. The programs themselves are compiled and run by `docker build --target wasm`.
#include <string>

#include "conforma/ast.hpp"
#include "conforma/engine.hpp"
#include "test_framework.hpp"
#include "wasm.hpp"

using namespace conforma;

namespace {

std::vector<Diagnostic> refused(const std::string& source) {
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(source, diagnostics);
  CHECK_MSG(!has_errors(diagnostics), "syntax error in: " << source);
  return wasm::refusals(*program);
}

}  // namespace

TEST(wasm, a_pool_of_threads_is_refused_with_its_place) {
  const std::vector<Diagnostic> found = refused("system {\n  seed: 7,\n  threads: 4,\n}\n\nprint(1);\n");
  CHECK_EQ(found.size(), std::size_t{1});
  if (found.size() == 1) {
    CHECK_EQ(found[0].code, std::string("E0801"));
    CHECK(found[0].severity == Diagnostic::Severity::Error);
    CHECK_EQ(found[0].span.line, 3);
    CHECK_EQ(found[0].span.col, 3);
    CHECK_MSG(found[0].message.find("`threads: 4`") != std::string::npos, found[0].message);
    CHECK(!found[0].hint.empty());
  }
  // The number may be written as arithmetic; the engine reads it the same way.
  CHECK_EQ(refused("system { threads: 1 + 1 }").size(), std::size_t{1});
  // A thread for each processor is a pool as well.
  const std::vector<Diagnostic> all = refused("system { threads: all }");
  CHECK_EQ(all.size(), std::size_t{1});
  if (!all.empty()) CHECK_MSG(all[0].message.find("`threads: all`") != std::string::npos, all[0].message);
}

TEST(wasm, a_program_on_one_thread_is_not_refused) {
  CHECK(refused("print(1);").empty());
  CHECK(refused("system {\n  threads: 0,\n  seed: 3,\n}\nprint(1);").empty());
  CHECK(refused("system { seed: 9 }\nquantum { shots: 4 }\nactor A { on Go() { print(1); } }").empty());
  CHECK(refused("system { threads: 2 - 2 }").empty());
}

TEST(wasm, the_compiler_is_given_exceptions_files_and_a_loader) {
  // Exceptions are a matter of both steps: how the program is compiled, and which library is linked.
  const std::string compile(wasm::compile_options());
  const std::string link(wasm::link_options());
  CHECK(compile.find("-fwasm-exceptions") != std::string::npos);
  CHECK(link.find("-fwasm-exceptions") != std::string::npos);
  CHECK(link.find("-sNODERAWFS=1") != std::string::npos);
  CHECK(compile.find(" -s") == std::string::npos);  // what the module is given is said to the link
  // One thread: no mutex, no lock, nothing shared.
  CHECK(compile.find("-pthread") == std::string::npos);
  CHECK(link.find("-pthread") == std::string::npos);
  const std::string loader(wasm::loader());
  CHECK(loader.find("conformaProgram(program)") != std::string::npos);
  CHECK(link.find("-sEXPORT_NAME=conformaProgram") != std::string::npos);
  CHECK(loader.find("process.argv.slice(2)") != std::string::npos);
}
