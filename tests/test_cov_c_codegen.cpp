// The C++ back end (src/codegen.cpp): what the other tests leave out of the translation unit it
// writes and of the JavaScript of a library compiled to WebAssembly. The programs that reach
// these paths and are compiled and run (par_for over a list among them, which needs an import)
// are in tests/native/cov_c_*.conforma.
#include <string>
#include <vector>

#include "codegen.hpp"
#include "conforma/ast.hpp"
#include "conforma/engine.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

/// The C++ the native back end writes for `source`, a program without errors.
std::string cpp_of(const std::string& source, bool library = false) {
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(source, diagnostics);
  Checker checker;
  const bool ok = !has_errors(diagnostics) && checker.check(*program, diagnostics);
  for (const Diagnostic& d : diagnostics) t::fail(__FILE__, __LINE__, render(d, source, "cov-codegen"));
  if (!ok) return {};
  SourceSet sources;
  sources.files.push_back(SourceFile{"cov.conforma", source, {}});
  return codegen::emit_cpp(*program, checker.info(), sources, library);
}

/// The JavaScript of `source` compiled as a library to WebAssembly.
std::string js_of(const std::string& source) {
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(source, diagnostics);
  Checker checker;
  const bool ok = !has_errors(diagnostics) && checker.check(*program, diagnostics);
  for (const Diagnostic& d : diagnostics) t::fail(__FILE__, __LINE__, render(d, source, "cov-codegen"));
  if (!ok) return {};
  return codegen::exports_js(*program, checker.info(), "lib.wasm");
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

}  // namespace

TEST(cov_codegen, the_kernels_of_std_list_imported_by_name_are_shared_out_among_threads) {
  // `list.par_collect` is an instance of the library's function under a name of the program's own
  // (`par_collect$N<...>`): it is still a kernel, its calls shared out among the program's threads.
  SourceSet sources;
  sources.files.push_back(SourceFile{"main.conforma",
                                     "import \"std:list\" as list;\n\nsystem {\n  threads: 4,\n}\n\n"
                                     "def sq(x: Int) -> Int {\n  return x * x;\n}\n\n"
                                     "let xs: List<Int> = [1, 2, 3];\n"
                                     "print(list.par_collect(xs, sq), list.par_fold(list.range(0, 4), 0, fn(a: Int, i: Int) => a + i, "
                                     "fn(a: Int, b: Int) => a + b));\n",
                                     {}});
  std::vector<Diagnostic> diagnostics;
  const auto program = parse_sources(sources, diagnostics);
  Checker checker;
  const bool ok = !has_errors(diagnostics) && checker.check(*program, diagnostics);
  for (const Diagnostic& d : diagnostics) t::fail(__FILE__, __LINE__, d.message);
  CHECK(ok);
  if (!ok) return;
  const std::string cpp = codegen::emit_cpp(*program, checker.info(), sources, false);
  CHECK_MSG(contains(cpp, "return cf::par_collect<"), cpp);
  CHECK_MSG(contains(cpp, "cf::par_fold"), cpp);
}

TEST(cov_codegen, a_part_of_a_variable_that_becomes_the_variable_is_copied_out_first) {
  const std::string cpp = cpp_of(
      "struct Tree {\n  v: Int,\n  kids: List<Tree>,\n}\ndef walk_down(t0: Tree) -> Int {\n  var t = t0;\n  t = t.kids[0];\n  return t.v;\n}\n"
      "print(walk_down(Tree(1, [Tree(2, [])])));\n");
  CHECK_MSG(contains(cpp, " = std::move(copy"), cpp);
}

TEST(cov_codegen, float_of_a_bool_and_keys_that_hold_results) {
  const std::string cpp = cpp_of(
      "struct Held {\n  r: Result<Int, String>,\n  n: Int,\n}\nvar hs: Map<Held, Int> = map();\nhs[Held(Ok(1), 2)] = 3;\n"
      "var m: Map<Result<Int, String>, Int> = map();\nm[Ok(1)] = 2;\nprint(hs, m, float(true));\n");
  CHECK_MSG(contains(cpp, "(true ? 1.0 : 0.0)"), cpp);
  CHECK_MSG(contains(cpp, "cf_key_hash"), cpp);
}

TEST(cov_codegen, a_box_and_gates_with_modifiers_inside_a_function) {
  const std::string cpp = cpp_of(
      "def turn(n: Int) -> Int with quantum_stochastic {\n  let r = qreg(2);\n  let k = n + 1;\n  box [duration: 400ns] {\n    h r[0];\n  }\n"
      "  pow(k) @ x r[0];\n  ctrl(1) @ x r[0], r[1];\n  reset r;\n  return k;\n}\nprint(turn(1));\n");
  CHECK_MSG(contains(cpp, "box_begin"), cpp);
  CHECK_MSG(contains(cpp, "box_end"), cpp);
}

TEST(cov_codegen, a_loop_over_a_value_known_only_as_the_program_runs_asks_it_for_its_items) {
  // `held[0]` is Any to the checker: the loop asks the value for its length and its items.
  const std::string cpp = cpp_of("var held = [];\nappend(held, [2.5, 4.0]);\nvar total = 0.0;\nfor y in held[0] {\n  total = total + y;\n}\nprint(total);\n");
  CHECK_MSG(contains(cpp, "ctx.builtin(\"len\""), cpp);
  CHECK_MSG(contains(cpp, "ctx.index("), cpp);
}

TEST(cov_codegen, the_length_of_a_block_reads_the_names_its_gates_use) {
  const std::string cpp = cpp_of(
      "defcal h [duration: 30ns];\ndefcal x [duration: 20ns];\n"
      "def timed(k: Int) -> Duration with quantum_stochastic {\n  let q = qubit();\n  let d = durationof({ pow(k) @ x q; h q; });\n  return d;\n}\n"
      "print(timed(1));\n");
  CHECK_MSG(contains(cpp, "ctx.dur_begin()"), cpp);
}

TEST(cov_codegen, a_qubit_moved_to_another_name_is_taken_from_the_first) {
  const std::string cpp = cpp_of("let q = qubit();\nlet q2 = q;\nx q2;\nprint(measure q2);\n");
  CHECK_MSG(contains(cpp, "cf::take("), cpp);
}

TEST(cov_codegen, the_javascript_of_a_library_reads_and_gives_every_kind_of_list) {
  const std::string js = js_of(
      "export def u64s(xs: List<U64>) -> List<U64> {\n  return xs;\n}\n"
      "export def u16s(xs: List<U16>) -> List<U16> {\n  return xs;\n}\n"
      "export def u32s(xs: List<U32>) -> List<U32> {\n  return xs;\n}\n"
      "export def i8s(xs: List<I8>) -> List<I8> {\n  return xs;\n}\n"
      "export def i16s(xs: List<I16>) -> List<I16> {\n  return xs;\n}\n"
      "export def i32s(xs: List<I32>) -> List<I32> {\n  return xs;\n}\n"
      "export def twice(v: Vec, flag: Bool) -> Vec {\n  return match (flag) { true => v * 2.0, _ => v, };\n}\n");
  for (const char* kind : {"BigUint64Array", "Uint16Array", "Uint32Array", "Int8Array", "Int16Array", "Int32Array"}) {
    CHECK_MSG(contains(js, std::string("items(") + kind + ", a0)"), kind << " in:\n" << js);
    CHECK_MSG(contains(js, std::string("new ") + kind + "(result(r * " + kind + ".BYTES_PER_ELEMENT).buffer)"), kind << " in:\n" << js);
  }
  CHECK_MSG(contains(js, "a1 ? 1 : 0"), js);
  CHECK_MSG(contains(js, "new Float64Array(result(r * 8).buffer)"), js);
}

TEST(cov_codegen, a_loop_that_appends_the_same_each_time_round_gives_each_list_its_copies_at_once) {
  const std::string cpp = cpp_of(
      "struct T { rows: List<Int>, wide: List<U64> }\n"
      "def filled(n: Int, x: U64, y: Float) -> T {\n  var t = T([], []);\n  var ys: List<Float> = [];\n  var cells: List<List<Int>> = [];\n"
      "  var seen: List<Bool> = [];\n  var small: List<U8> = [];\n"
      "  for i in 0 .. n {\n    t.rows.append(-1);\n    t.wide.append(x);\n    ys.append(y);\n    cells.append([]);\n    seen.append(false);\n"
      "    small.append(u8(n));\n  }\n  return t;\n}\nprint(filled(2, u64(1), 0.5));\n");
  std::size_t copies = 0;
  for (std::size_t at = 0; (at = cpp.find("cf::append_copies(", at)) != std::string::npos; ++at) ++copies;
  CHECK_MSG(copies == 6, cpp);
}

TEST(cov_codegen, a_loop_that_appends_what_can_change_is_left_a_loop) {
  const std::string start = "def f(n: Int, s: String) {\n  var xs: List<Int> = [];\n  var ys: List<Int> = [];\n  var zs: List<List<Int>> = [[]];\n"
                            "  var ss: List<String> = [];\n  var k = 0;\n  for i in 0 .. n {\n";
  const std::string end = "  }\n  print(xs, ys, zs, ss, k);\n}\nf(3, \"a\");\n";
  for (const char* body : {"xs.append(i);", "xs.append(k + 1);", "xs.append(k); k += 1;", "xs.append(0); xs.append(1);", "zs[0].append(1);", "ys.append(len(xs));",
                           "ss.append(s);", "zs.append([1]);", "xs.append(-k);", "", "k = 1;", "print(1);", "xs.append(abs(n));"}) {
    const std::string cpp = cpp_of(start + body + "\n" + end);
    CHECK_MSG(!cpp.empty() && !contains(cpp, "cf::append_copies("), body << " in:\n" << cpp);
  }
}
