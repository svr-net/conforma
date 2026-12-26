// The parser, the formatter, the loading of files and packages, the IR and its listing, and
// what the WebAssembly target refuses: the cases the other tests leave out.
#include <map>
#include <string>
#include <vector>

#include "conforma/ast.hpp"
#include "conforma/engine.hpp"
#include "ir.hpp"
#include "test_framework.hpp"
#include "wasm.hpp"

using namespace conforma;

namespace {

/// The diagnostics of parsing `source`, each as "E0201 message".
std::vector<std::string> parse_problems(const std::string& source) {
  std::vector<Diagnostic> diagnostics;
  (void)parse(source, diagnostics);
  std::vector<std::string> out;
  for (const Diagnostic& d : diagnostics) out.push_back(d.code + " " + d.message);
  return out;
}

bool has_problem(const std::vector<std::string>& problems, const std::string& part) {
  for (const std::string& p : problems) {
    if (p.find(part) != std::string::npos) return true;
  }
  return false;
}

std::string all(const std::vector<std::string>& problems) {
  std::string out;
  for (const std::string& p : problems) out += p + "\n";
  return out.empty() ? "no problems" : out;
}

#define CHECK_PROBLEM(source, part) CHECK_MSG(has_problem(parse_problems(source), part), "expected " << (part) << ", found: " << all(parse_problems(source)))

/// The source again, as `conforma fmt` prints it.
std::string formatted(const std::string& source) {
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(source, diagnostics);
  CHECK_MSG(!has_errors(diagnostics), "syntax error in: " << source);
  return format(*program);
}

/// Files on a disk that is a map from path to text.
FileReader reader_of(const std::map<std::string, std::string>& disk) {
  return [disk](const std::string& path, std::string& text) {
    const auto found = disk.find(path);
    if (found == disk.end()) return false;
    text = found->second;
    return true;
  };
}

/// The diagnostics of loading and checking `start` from `disk`, each as "E0215 message".
std::vector<std::string> load_problems(const std::map<std::string, std::string>& disk, const std::string& start) {
  SourceSet sources;
  std::vector<Diagnostic> diagnostics;
  auto program = load_program(start, reader_of(disk), sources, diagnostics);
  if (!has_errors(diagnostics)) (void)Engine::check(*program, diagnostics);
  std::vector<std::string> out;
  for (const Diagnostic& d : diagnostics) out.push_back(d.code + " " + d.message);
  return out;
}

/// What a program prints, run by the interpreter; its errors, if it fails, as lines too.
std::vector<std::string> run_lines(const std::string& source) {
  std::vector<std::string> lines;
  EngineOptions options;
  options.out = [&lines](std::string_view line) { lines.emplace_back(line); };
  std::vector<Diagnostic> diagnostics;
  bool ok = false;
  {
    Engine engine(std::move(options));
    ok = engine.run(source, diagnostics);
  }
  for (const Diagnostic& d : diagnostics) lines.push_back("error " + d.code + ": " + d.message);
  CHECK_MSG(ok, "the program failed: " << (lines.empty() ? std::string() : lines.back()));
  return lines;
}

struct Lowered {
  std::unique_ptr<ast::Program> program;
  Checker checker;
  ir::Module module;
};

std::unique_ptr<Lowered> lower_source(const std::string& source) {
  auto out = std::make_unique<Lowered>();
  std::vector<Diagnostic> diagnostics;
  out->program = parse(source, diagnostics);
  const bool ok = !has_errors(diagnostics) && out->checker.check(*out->program, diagnostics);
  for (const Diagnostic& d : diagnostics) t::fail(__FILE__, __LINE__, render(d, source, "cov-test"));
  if (ok) out->module = ir::lower(*out->program, out->checker.info());
  return out;
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

}  // namespace

// --- the parser's messages ------------------------------------------------------------------------

TEST(cov_parser, what_was_found_instead_is_named) {
  CHECK_PROBLEM("let \"x\" = 1;", "E0201 expected a variable name, found the string \"x\"");
  CHECK_PROBLEM("let x = ", "E0210 expected an expression, found the end of the file");
  CHECK_PROBLEM("extern \"c.cpp\" { fn f(); }", "E0201 expected `def` in front of a function written in C++, found `fn`");
  CHECK_PROBLEM("for i at 0 .. 3 { }", "E0201 expected `in` after the loop variable, found `at`");
  CHECK_PROBLEM("box [length: 2ns] { }", "E0201 expected `duration` inside `box [...]`, found `length`");
  CHECK_PROBLEM("let x: List<Int = 1;", "E0201 expected `>` to close the type argument, found `=`");
  CHECK_PROBLEM("def f() with foo { }", "E0205 `foo` is not an effect");
  CHECK_PROBLEM("struct S { f: Fn(Int) with foo }", "E0205 `foo` is not an effect");
  CHECK_PROBLEM("actor A { let x = 1; }", "E0206 expected `state` or `on` inside an actor, found `let`");
  CHECK_PROBLEM("let x = while;", "E0209 `while` cannot start an expression");
}

TEST(cov_parser, a_statement_in_error_is_skipped_to_its_semicolon) {
  // The rest of the block is read: one problem, and the function is there with its second statement.
  std::vector<Diagnostic> diagnostics;
  const auto program = parse("def f() {\n  let x = while;\n  let y = 2;\n}\n", diagnostics);
  CHECK_EQ(diagnostics.size(), 1u);
  CHECK_EQ(program->items.size(), 1u);
  if (program->items.size() == 1 && program->items[0].func) CHECK_EQ(program->items[0].func->body.stmts.size(), 1u);
}

TEST(cov_parser, types_with_a_count_and_function_types_with_several_effects) {
  CHECK(parse_problems("let v: Vec<3> = [1.0, 2.0, 3.0];").empty());
  CHECK(parse_problems("struct S { on_open: Fn(Int) with io, actor_io, size: Int }").empty());
  CHECK_EQ(formatted("struct S { on_open: Fn(Int) with io, actor_io, size: Int }"),
           std::string("struct S {\n  on_open: Fn(Int) with actor_io, io,\n  size: Int,\n}\n"));
}

// --- the formatter ---------------------------------------------------------------------------------

TEST(cov_format, text_in_four_bytes_a_continue_and_a_calibration_with_a_body) {
  // Characters of four bytes (a lead byte F0, and one of F1 to F3) are text: written as they are.
  const std::string text = "print(\"\xf0\x9f\x98\x80 \xf1\x80\x80\x80 \xf4\x8f\xbf\xbf\");\n";
  CHECK_EQ(formatted(text), text);
  const std::string loop = "for i in 0 .. 2 {\n  if (i == 0) {\n    continue;\n  }\n}\n";
  CHECK_EQ(formatted(loop), loop);
  const std::string defcal = "defcal x(q) [duration: 40ns, amplitude_damping: 0.01, phase_damping: 0.02] {\n  h q;\n}\n";
  CHECK_EQ(formatted(defcal), defcal);
  CHECK_EQ(formatted("let m = match (1) { 1 => \"one\", _ => \"many\", };\n"),
           std::string("let m = match (1) {\n  1 => \"one\",\n  _ => \"many\",\n};\n"));
}

// --- files, modules and packages ---------------------------------------------------------------------

TEST(cov_load, a_module_imported_by_name_gives_a_constant_and_a_trait) {
  // `Array<Float, geo.BLADES>` and `<T: geo.Shape>` name what the module offers; inside the module
  // its own trait is named by its plain name.
  const std::map<std::string, std::string> disk = {
      {"/m/geo.conforma",
       "const BLADES = 4;\n\ntrait Shape {\n  def area(s: Self) -> Float;\n}\n\nstruct Circle {\n  r: Float,\n}\n\n"
       "def Circle.area(c: Circle) -> Float {\n  return 3.0 * c.r * c.r;\n}\n\n"
       "def total<T: Shape>(xs: List<T>) -> Float {\n  var sum = 0.0;\n  for x in xs {\n    sum += x.area();\n  }\n  return sum;\n}\n"},
      {"/m/main.conforma",
       "import \"geo.conforma\" as geo;\n\ndef sum_area<T: geo.Shape>(xs: List<T>) -> Float {\n  var sum = 0.0;\n  for x in xs {\n"
       "    sum += x.area();\n  }\n  return sum;\n}\n\nlet a: Array<Float, geo.BLADES> = [1.0, 2.0, 3.0, 4.0];\n"
       "let cs = [geo.Circle(r: 1.0), geo.Circle(r: 2.0)];\nprint(len(a), sum_area(cs), geo.total(cs));\n"},
  };
  SourceSet sources;
  std::vector<Diagnostic> diagnostics;
  auto program = load_program("/m/main.conforma", reader_of(disk), sources, diagnostics);
  CHECK_MSG(diagnostics.empty(), "unexpected: " << (diagnostics.empty() ? std::string() : diagnostics[0].message));
  std::vector<std::string> lines;
  EngineOptions options;
  options.out = [&lines](std::string_view line) { lines.emplace_back(line); };
  {
    Engine engine(std::move(options));
    CHECK(engine.run(std::move(program), diagnostics));
  }
  CHECK_EQ(lines.size(), 1u);
  if (!lines.empty()) CHECK_EQ(lines[0], std::string("4 15 15"));
}

TEST(cov_load, an_import_names_a_file) {
  const std::map<std::string, std::string> disk = {{"/m/main.conforma", "import \"\";\nprint(1);\n"}};
  CHECK(has_problem(load_problems(disk, "/m/main.conforma"), "an import names a file"));
}

TEST(cov_load, a_name_of_a_file_that_is_not_there_is_a_mistake_too) {
  const std::map<std::string, std::string> disk = {{"/m/main.conforma", "import \"gone.conforma\" as gone;\nprint(gone.f());\n"}};
  const FileReader read = [&disk](const std::string& path, std::string& text) {
    const auto found = disk.find(path);
    if (found == disk.end()) return false;
    text = found->second;
    return true;
  };
  SourceSet sources;
  std::vector<Diagnostic> diagnostics;
  const auto program = load_program("/m/main.conforma", read, sources, diagnostics);
  CHECK(program != nullptr);
  CHECK(has_errors(diagnostics));
  std::vector<Diagnostic> checked;
  CHECK(!Engine::check(*program, checked));
}

TEST(cov_load, what_a_manifest_may_say_once) {
  const std::map<std::string, std::string> base = {
      {"/w/app/conforma.package", "name app\nversion 0.1.0\nneeds text 0.3\n"},
      {"/w/app/main.conforma", "import \"text:words\" as words;\nprint(words.shout(\"x\"));\n"},
      {"/w/app/packages/text/conforma.package", "name text\nversion 0.3.2\n"},
      {"/w/app/packages/text/words.conforma", "def shout(s: String) -> String {\n  return s + \"!\";\n}\n"},
  };
  CHECK(load_problems(base, "/w/app/main.conforma").empty());
  const auto with = [&base](const std::string& manifest) {
    std::map<std::string, std::string> changed = base;
    changed["/w/app/conforma.package"] = manifest;
    return load_problems(changed, "/w/app/main.conforma");
  };
  CHECK(has_problem(with("name app\nname app\nversion 0.1.0\nneeds text 0.3\n"), "/w/app/conforma.package:2: the package is named twice"));
  CHECK(has_problem(with("name app\nversion 0.1.0\nversion 0.1.0\nneeds text 0.3\n"), "conforma.package:3: the version is given twice"));
  CHECK(has_problem(with("name app\nversion 0.1.0\nneeds text\n"), "`needs` takes a package's name and the versions it takes"));
  CHECK(has_problem(with("name app\nversion 0.1.0\nneeds text 0.3\nneeds text 0.3.1\n"), "conforma.package:4: `text` is needed twice"));
  // Versions before 1: `0.0.3` takes 0.0.3 only, `0.0` takes 0.0.x, `0` takes 0.x.y.
  CHECK(has_problem(with("name app\nversion 0.1.0\nneeds text 0.0.3\n"), "needs `text` 0.0.3"));
  CHECK(has_problem(with("name app\nversion 0.1.0\nneeds text 0.0\n"), "needs `text` 0.0"));
  CHECK(with("name app\nversion 0.1.0\nneeds text 0\n").empty());
}

TEST(cov_load, a_function_with_type_parameters_keeps_the_modifiers_of_its_gates) {
  // Each use makes the function again, a copy of its body: the `ctrl` and `pow` stay on their gates.
  const std::vector<std::string> lines = run_lines(
      "def flip<T>(tag: T, r: QReg<2>) -> T {\n  ctrl @ x r[0], r[1];\n  pow(2) @ x r[0];\n  return tag;\n}\n"
      "let r = qreg(2);\nx r[0];\nprint(flip(5, r), measure r[1]);\n");
  CHECK_EQ(lines.size(), 1u);
  if (!lines.empty()) CHECK_EQ(lines[0], std::string("5 1"));
}

// --- the IR and its listing ---------------------------------------------------------------------------

TEST(cov_ir, every_operation_and_step_has_its_name) {
  std::vector<std::string> seen;
  for (int code = 0; code <= static_cast<int>(ir::OpCode::Fused); ++code) {
    const std::string name = ir::to_string(static_cast<ir::OpCode>(code));
    CHECK_MSG(name != "?", "operation " << code << " has no name");
    for (const std::string& other : seen) CHECK_MSG(other != name, name << " is the name of two operations");
    seen.push_back(name);
  }
  std::vector<std::string> steps;
  for (int step = 0; step <= static_cast<int>(ir::RoutePlan::Step::Scan); ++step) {
    const std::string name = ir::to_string(static_cast<ir::RoutePlan::Step>(step));
    CHECK_MSG(name != "?", "step " << step << " has no name");
    steps.push_back(name);
  }
  CHECK_EQ(steps.size(), 6u);
  if (steps.size() == 6) CHECK_EQ(steps[4], std::string("arc"));
  // A value outside the enumeration (any int is one of its values) has a name too.
  CHECK_EQ(std::string(ir::to_string(static_cast<ir::OpCode>(1000))), std::string("?"));
  CHECK_EQ(std::string(ir::to_string(static_cast<ir::RoutePlan::Step>(1000))), std::string("?"));
}

TEST(cov_ir, a_quantum_value_of_another_kind_is_listed_as_an_instruction) {
  // The listing takes any module: a template the lowering never makes is an `instr`.
  ir::Module module;
  ir::QTemplate t;
  t.kind = quantum::Instr::Kind::Measure;
  module.qops.push_back(t);
  ir::Op op;
  op.code = ir::OpCode::QValue;
  op.dst = 0;
  op.index = 0;
  module.main.ops.push_back(op);
  module.main.nregs = 1;
  const std::string listing = ir::print(module);
  CHECK_MSG(contains(listing, "r0 = qvalue q0  ; instr"), listing);
}

TEST(cov_ir, the_parameters_of_a_gate_are_worked_out_from_its_arguments) {
  std::vector<Diagnostic> diagnostics;
  const auto program = parse("gate g(t: Angle, a, b) {\n  rz(-t) a;\n  rx(t - 1) a;\n  ry(t * 2) b;\n  u(t / 2, pi, 1.5) a;\n"
                             "  rz(sqrt(t)) a;\n  rx(t + 1) b;\n  negctrl @ x a, b;\n  ctrl(2) @ x a, b;\n  pow(t) @ x a;\n  inv @ s a;\n}\n",
                             diagnostics);
  CHECK(!has_errors(diagnostics));
  if (program->items.size() != 1 || !program->items[0].gate) return;
  const quantum::GateDef gate = ir::lower_gate(*program->items[0].gate);
  CHECK_EQ(gate.body.size(), 10u);
  if (gate.body.size() != 10) return;
  const double t[1] = {3.0};
  CHECK_NEAR(gate.body[0].params.at(0).eval(t), -3.0, 1e-15);
  CHECK_EQ(gate.body[0].params.at(0).text, std::string("-(t)"));
  CHECK_NEAR(gate.body[1].params.at(0).eval(t), 2.0, 1e-15);
  CHECK_NEAR(gate.body[2].params.at(0).eval(t), 6.0, 1e-15);
  CHECK_NEAR(gate.body[3].params.at(0).eval(t), 1.5, 1e-15);
  CHECK_NEAR(gate.body[3].params.at(1).eval(t), 3.14159265358979323846, 1e-15);
  CHECK_EQ(gate.body[3].params.at(1).text, std::string("pi"));
  // A call is no parameter the machine works out: 0.
  CHECK_NEAR(gate.body[4].params.at(0).eval(t), 0.0, 1e-15);
  CHECK_EQ(gate.body[4].params.at(0).text, std::string("0"));
  CHECK_NEAR(gate.body[5].params.at(0).eval(t), 4.0, 1e-15);
  CHECK(gate.body[6].mods.at(0).kind == quantum::Modifier::Kind::NegCtrl);
  CHECK(gate.body[7].mods.at(0).kind == quantum::Modifier::Kind::Ctrl);
  CHECK_EQ(gate.body[7].mods.at(0).n, 2u);
  CHECK(gate.body[8].mods.at(0).kind == quantum::Modifier::Kind::Pow);
  CHECK_NEAR(gate.body[8].mods.at(0).k.eval(t), 3.0, 1e-15);
  CHECK(gate.body[9].mods.at(0).kind == quantum::Modifier::Kind::Inv);
}

TEST(cov_ir, the_listing_shows_records_places_widths_kernels_and_quantum_values) {
  const auto lowered = lower_source(
      "quantum { backend: density, seed: 3 }\nspace S { dim: 2 }\nstruct P { x: Int, y: Float }\nenum Shape { Dot, Disc(Float) }\n"
      "def bump(inout p: P) {\n  p.x += 1;\n}\ndef made() -> P {\n  return P(x: 3, y: 1.0);\n}\n"
      "var p = P(x: 1, y: 2.0);\nbump(inout p);\np.y = 4.5;\nlet s = Disc(1.5);\nlet b = u8(300);\nlet c = i16(70000);\n"
      "let f = f32(1.25);\nvar xs: List<Int> = [1, 2];\nappend(xs, 3);\nlet last = pop(xs);\nxs[0] = 5;\nlet w = [1.0, 0.5];\n"
      "let z = abs(w) + sqrt(w) - exp(w) + acos(w) - asin(w) * 2.0 / 4.0;\nlet m = -w;\n"
      "print(dot(w, w), norm(w), dot_accurate(w, w), norm_accurate(w), z, m);\n"
      "print(math_backend(), p.x, made().y, s, b, c, f, last, xs);\nlet r = qreg(2);\nh r[0];\ncx r[0], r[1];\ndelay[20ns] r;\n"
      "channel amplitude_damping(0.1) r[0];\nprint(expect(\"ZZ\", r) < 1.1, prob(r[0]) <= 1.0);\n"
      "let u = point(S, [0.5, 0.1]);\nlet a = qreg(1);\nlet a2 = qreg(1);\nprint(q_angle_sim(a, a2) >= 0.0, q_swap_kernel(u, u, S) >= 0.0);\n");
  const std::string listing = ir::print(lowered->module);
  for (const char* part : {"record P (", "record Shape.Disc (", " as u8", " as i16", " as f32", "callfn \"bump\" (inout $p)",
                           "store $p.1 = ", "mutate append $xs (", "mutate pop $xs", "call \"math_backend\"", " = part r",
                           "fused map", "fused sum \"dot\"", "fused sqrt-sum \"norm\"", "fused accurate-sum \"dot_accurate\"",
                           "fused sqrt-accurate-sum \"norm_accurate\"", " abs", " sqrt", " exp", " acos", " asin", " neg", " s0",
                           "; delay", "; channel amplitude_damping", "; expect", "; prob", "; swap_test", "; swap_kernel S"}) {
    CHECK_MSG(contains(listing, part), "no `" << part << "` in:\n" << listing);
  }
}

TEST(cov_ir, a_qubit_moves_from_one_name_to_another) {
  const auto lowered = lower_source(
      "def pass_on() -> CBit with quantum_stochastic {\n  let q = qubit();\n  let r = q;\n  x r;\n  return measure r;\n}\nprint(pass_on());\n");
  const std::string listing = ir::print(lowered->module);
  CHECK_MSG(contains(listing, " = move r") && contains(listing, "clear r"), listing);
  const std::vector<std::string> lines = run_lines("let q = qubit();\nlet r = q;\nx r;\nprint(measure r);\n");
  CHECK_EQ(lines.size(), 1u);
  if (!lines.empty()) CHECK_EQ(lines[0], std::string("1"));
}

TEST(cov_ir, a_calibration_with_noise_and_a_body) {
  std::vector<Diagnostic> diagnostics;
  const auto program = parse("defcal x(q) [duration: 40ns, amplitude_damping: 0.01, phase_damping: 0.02] {\n  rz(pi / 2) q;\n  inv @ h q;\n}\n",
                             diagnostics);
  CHECK(!has_errors(diagnostics));
  if (program->items.size() != 1 || !program->items[0].defcal) return;
  const quantum::Calibration cal = ir::lower_calibration(*program->items[0].defcal, 1e-9);
  CHECK_NEAR(cal.duration, 40e-9, 1e-15);
  CHECK_NEAR(cal.amplitude_damping, 0.01, 1e-15);
  CHECK_NEAR(cal.phase_damping, 0.02, 1e-15);
  CHECK(cal.body.has_value());
  if (!cal.body) return;
  CHECK_EQ(cal.body->name, std::string("x"));
  CHECK_EQ(cal.body->arity(), 1u);
  CHECK_EQ(cal.body->body.size(), 2u);
  if (cal.body->body.size() == 2) {
    CHECK_NEAR(cal.body->body[0].params.at(0).eval({}), 3.14159265358979323846 / 2, 1e-15);
    CHECK_EQ(cal.body->body[1].mods.size(), 1u);
  }
}

TEST(cov_ir, measure_and_reset_take_their_time_in_a_schedule) {
  quantum::TimingModel timing;
  timing.measure = 700e-9;
  timing.reset = 300e-9;
  ir::QisaBlock block;
  quantum::Instr measure;
  measure.kind = quantum::Instr::Kind::Measure;
  measure.qubits = {0};
  quantum::Instr reset;
  reset.kind = quantum::Instr::Kind::Reset;
  reset.qubits = {0};
  block.instrs = {measure, reset};
  const ir::Schedule s = ir::schedule(block, nullptr, timing);
  CHECK_EQ(s.start.size(), 2u);
  if (s.start.size() != 2) return;
  CHECK_NEAR(s.duration[0], 700e-9, 1e-15);
  CHECK_NEAR(s.start[1], 700e-9, 1e-15);
  CHECK_NEAR(s.duration[1], 300e-9, 1e-15);
  CHECK_NEAR(s.length, 1000e-9, 1e-15);
}

// --- the WebAssembly target ---------------------------------------------------------------------------

namespace {

std::vector<Diagnostic> wasm_refused(const std::string& source) {
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(source, diagnostics);
  CHECK_MSG(!has_errors(diagnostics), "syntax error in: " << source);
  return wasm::refusals(*program);
}

}  // namespace

TEST(cov_wasm, the_number_of_threads_is_worked_out_as_the_engine_does) {
  CHECK_EQ(wasm_refused("system { threads: 2.5 }").size(), 1u);
  CHECK_EQ(wasm_refused("system { threads: -(-3) }").size(), 1u);
  CHECK_EQ(wasm_refused("system { threads: 2 * 3 }").size(), 1u);
  CHECK_EQ(wasm_refused("system { threads: 8 / 2 }").size(), 1u);
  CHECK(wasm_refused("system { threads: -4 }").empty());
  // What the engine does not read as a number is no pool of threads.
  CHECK(wasm_refused("system { threads: ~4 }").empty());
  CHECK(wasm_refused("system { threads: 7 % 2 }").empty());
  CHECK(wasm_refused("system { threads: many }").empty());
}

TEST(cov_wasm, a_library_exports_its_functions_and_the_runtime_s) {
  const std::string options = wasm::library_link_options({"add", "greet"});
  CHECK(contains(options, "-sEXPORTED_FUNCTIONS=_malloc,_free,_conforma_error,_conforma_result,_conforma_close,_conforma_math_choose,_add,_greet "));
  CHECK(contains(options, "--no-entry"));
  CHECK(contains(options, "-sWASM_BIGINT=1"));
  CHECK(!contains(options, "NODERAWFS"));  // a library's files are Emscripten's, in memory
  CHECK(contains(wasm::library_link_options({}), "_conforma_close,_conforma_math_choose "));
}

TEST(cov_c_front, a_case_of_underscore_without_a_condition_takes_the_rest) {
  ast::MatchArm arm;
  ast::Pattern any;
  any.variant = "_";
  arm.alts.push_back(std::move(any));
  CHECK(arm.takes_all());
  CHECK(arm.takes_rest());
  arm.guard = std::make_unique<ast::Expr>();  // `_ if ...`: other cases may follow
  CHECK(arm.takes_all());
  CHECK(!arm.takes_rest());
  ast::MatchArm circle;
  ast::Pattern c;
  c.variant = "Circle";
  circle.alts.push_back(std::move(c));
  CHECK(!circle.takes_all());
  CHECK(!circle.takes_rest());
}

TEST(cov_c_front, a_type_is_of_its_kind) {
  Type t;
  t.kind = Type::Kind::U64;
  CHECK(t.is(Type::Kind::U64));
  CHECK(!t.is(Type::Kind::Int));
}
