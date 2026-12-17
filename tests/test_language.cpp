// The language front end: lexer, parser, formatter, the static checker (types,
// space safety, effects, affine qubits, messages), IR lowering and the QISA scheduler.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>

#include "conforma/ast.hpp"
#include "conforma/engine.hpp"
#include "ir.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

std::vector<std::string> codes(const std::string& source) {
  std::vector<Diagnostic> diagnostics;
  (void)Engine::check(source, diagnostics);
  std::vector<std::string> out;
  for (const Diagnostic& d : diagnostics) {
    if (d.severity == Diagnostic::Severity::Error) out.push_back(d.code);
  }
  return out;
}

bool rejects(const std::string& source, const std::string& code) {
  const std::vector<std::string> found = codes(source);
  return std::find(found.begin(), found.end(), code) != found.end();
}

std::string join(const std::vector<std::string>& items) {
  std::string out;
  for (const std::string& item : items) out += (out.empty() ? "" : " ") + item;
  return out.empty() ? "no errors" : out;
}

#define CHECK_REJECTS(source, code) CHECK_MSG(rejects(source, code), "expected " << code << ", found: " << join(codes(source)))
#define CHECK_ACCEPTS(source) CHECK_MSG(codes(source).empty(), "expected no errors, found: " << join(codes(source)))

std::string formatted(const std::string& source) {
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(source, diagnostics);
  CHECK_MSG(!has_errors(diagnostics), "syntax error in: " << source);
  return format(*program);
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

const char* const kSpace = "space S { dim: 3 }\nspace T { dim: 3 }\n";

/// A program that uses every construct of the grammar.
const char* const kEverything = R"(// header comment
system { seed: 3, threads: 0, ask_timeout: 2s }
quantum { backend: density, seed: 5, max_qubits: 6, depolarizing: 0.01, t1: 50us }
space S { dim: 3, kappa: 1.0, model: elliptic, M: 8 }

gate bell(a, b) {
  h a;
  cx a, b;
}

gate turn(theta: Angle, q) {
  rz(theta / 2) q;
}

defcal x [duration: 40ns];
defcal cx(a, b) [duration: 250ns, depolarizing: 0.02];

actor Counter [idle: 5s, on_failure: restart, max_restarts: 2] {
  state count: Int = 0;

  on activate {
    count = count + 0;
  }

  on Add(n: Int) -> Int {
    count = count + n;
    return count;
  }

  on Near(v: Vec) -> Int with approx_route {
    return len(nearest(S, v, 1));
  }

  on failure(child, error) {
    return "restart";
  }
}

def half(a: Angle) -> Angle {
  return a / 2;
}

def flip() -> Int with quantum_stochastic {
  let q = qubit();
  h q;
  return int(measure q);
}

// a comment before a statement
let p = point(S, [1.0, 0.0, 0.0]);
var total = 0;
for i in 0 .. 3 {
  total = total + i * 2 - 1;
}
for v in [1.0, 2.0] {
  total = total + int(v);
}
while (total > 100 && !(total == 3)) {
  total = total - 1;
}
if (total >= 2) {
  print("big", total);
} else if (total != 0) {
  print("small");
} else {
  print("zero");
}
let c = Counter("a");
c ! Add(1);
let reply = c ? Add(2);
let sum = await reply;
let r = qreg(2);
bell r[0], r[1];
ctrl @ x r[0], r[1];
negctrl(1) @ inv @ pow(0.5) @ turn(90deg) r[0], r[1];
barrier r;
delay[100ns] r[0];
let pad: Stretch;
box [duration: 1us] {
  delay[pad] r[0];
  x r[0];
}
channel depolarizing(0.1) r[1];
let length = durationof({ x r[0]; cx r[0], r[1]; });
let bits = measure r;
reset r;
print(p ~ p, dist(p, p), half(1rad), flip(), bits[0], sum, length);
// trailing comment
)";

}  // namespace

// --- lexer -----------------------------------------------------------------------

TEST(lexer, literals_carry_their_units) {
  std::vector<Diagnostic> diagnostics;
  const std::vector<Token> tokens = lex("delay[35ns] q; rz(90deg) q; let a = 2us + 1.5ms; let n = 42; \"hi\\n\"", diagnostics);
  CHECK(diagnostics.empty());
  std::vector<const Token*> durations;
  std::vector<const Token*> angles;
  const Token* integer = nullptr;
  const Token* text = nullptr;
  for (const Token& t : tokens) {
    if (t.kind == Token::Kind::Duration) durations.push_back(&t);
    if (t.kind == Token::Kind::Angle) angles.push_back(&t);
    if (t.kind == Token::Kind::Int) integer = &t;
    if (t.kind == Token::Kind::String) text = &t;
  }
  CHECK_EQ(durations.size(), 3u);
  if (durations.size() == 3) {
    CHECK_NEAR(durations[0]->number, 35e-9, 1e-18);
    CHECK_NEAR(durations[1]->number, 2e-6, 1e-15);
    CHECK_NEAR(durations[2]->number, 1.5e-3, 1e-12);
  }
  CHECK_EQ(angles.size(), 1u);
  if (!angles.empty()) CHECK_NEAR(angles[0]->number, 1.5707963267948966, 1e-12);
  CHECK(integer != nullptr && integer->integer == 42);
  CHECK(text != nullptr && text->text == "hi\n");
  CHECK(tokens.back().kind == Token::Kind::End);
}

TEST(lexer, dt_counts_steps_of_the_device) {
  std::vector<Diagnostic> diagnostics;
  const std::vector<Token> tokens = lex("16dt", diagnostics);
  CHECK(diagnostics.empty());
  CHECK(tokens[0].kind == Token::Kind::Duration);
  CHECK_NEAR(tokens[0].number, 16.0, 0.0);  // steps, not seconds: the device's dt is known only at run time
  CHECK(tokens[0].text.size() >= 2 && tokens[0].text.substr(tokens[0].text.size() - 2) == "dt");
}

TEST(lexer, spans_and_comments) {
  std::vector<Diagnostic> diagnostics;
  const std::vector<Token> tokens = lex("let x = 1;\n// about y\n  let y = x ~ x;", diagnostics);
  CHECK(diagnostics.empty());
  const Token* second_let = nullptr;
  const Token* tilde = nullptr;
  for (const Token& t : tokens) {
    if (t.text == "let" && t.span.line == 3) second_let = &t;
    if (t.kind == Token::Kind::Punct && t.text == "~") tilde = &t;
  }
  CHECK(second_let != nullptr);
  if (second_let != nullptr) {
    CHECK_EQ(second_let->span.col, 3);
    CHECK_EQ(second_let->span.len, 3);
    CHECK_EQ(second_let->comments.size(), 1u);
    if (!second_let->comments.empty()) CHECK(second_let->comments[0].find("about y") != std::string::npos);
  }
  CHECK(tilde != nullptr && tilde->span.line == 3 && tilde->span.col == 13);
}

TEST(lexer, errors_are_diagnostics_not_exceptions) {
  CHECK_REJECTS("let s = \"abc", "E0104");
  CHECK_REJECTS("let x = 99999999999999999999;", "E0102");
  CHECK_REJECTS("let y = 1 # 2;", "E0101");
}

// --- parser and formatter ------------------------------------------------------------

TEST(parser, formatting_is_stable_and_reparses) {
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(kEverything, diagnostics);
  for (const Diagnostic& d : diagnostics) t::fail(__FILE__, __LINE__, render(d, kEverything, "everything"));
  const std::string once = format(*program);
  const std::string twice = formatted(once);
  CHECK_EQ(once, twice);
  CHECK(once.find("// header comment") != std::string::npos);
  CHECK(once.find("// a comment before a statement") != std::string::npos);
  CHECK(once.find("// trailing comment") != std::string::npos);
  CHECK(once.find("negctrl(1) @ inv @ pow(0.5) @ turn(90deg) r[0], r[1];") != std::string::npos);
  CHECK(once.find("delay[100ns] r[0];") != std::string::npos);
  CHECK_ACCEPTS(once);
}

TEST(parser, formatting_keeps_the_meaning_of_operators) {
  CHECK_EQ(formatted("let a=1+2*3-(4-5);"), std::string("let a = 1 + 2 * 3 - (4 - 5);\n"));
  CHECK_EQ(formatted("let b=(1+2)*3;"), std::string("let b = (1 + 2) * 3;\n"));
  CHECK_EQ(formatted("let c=-(1+2);"), std::string("let c = -(1 + 2);\n"));
  CHECK_EQ(formatted("let d=!(true&&false)||true;"), std::string("let d = !(true && false) || true;\n"));
  CHECK_EQ(formatted("delay 50ns q;"), std::string("delay[50ns] q;\n"));
}

TEST(parser, syntax_errors_have_codes_and_parsing_resumes) {
  std::vector<Diagnostic> diagnostics;
  const auto program = parse("let x = ;\nlet y = 2;\nprint(y);", diagnostics);
  CHECK(has_errors(diagnostics));
  CHECK(!diagnostics.empty() && diagnostics[0].code == "E0210" && diagnostics[0].span.line == 1);
  CHECK(program->items.size() >= 2);  // the statements after the error are still there
  CHECK_REJECTS("let while = 1;", "E0202");
  CHECK_REJECTS("if (true) { print(1);", "E0203");
  CHECK_REJECTS("def f(a) -> Int { return 1; }", "E0204");
  CHECK_REJECTS("def f() with magic { }", "E0205");
  CHECK_REJECTS("var x;", "E0207");
  CHECK_REJECTS("if true { }", "E0201");
}

TEST(parser, a_field_may_be_spelt_like_a_reserved_word) {
  CHECK_ACCEPTS(std::string(kSpace) + "let p = point(S, [1.0, 0.0, 0.0]);\nprint(p.vec, p.space);");
}

TEST(parser, deep_nesting_is_an_error_not_a_crash) {
  std::string source = "let x = ";
  for (int i = 0; i < 5000; ++i) source += "(";
  source += "1";
  for (int i = 0; i < 5000; ++i) source += ")";
  source += ";";
  CHECK_REJECTS(source, "E0208");
}

TEST(parser, the_examples_are_in_canonical_form) {
  std::size_t seen = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(t::examples_dir())) {
    if (entry.path().extension() != ".conforma") continue;
    ++seen;
    const std::string source = read_file(entry.path());
    std::vector<Diagnostic> diagnostics;
    const auto program = parse(source, diagnostics);
    CHECK_MSG(!has_errors(diagnostics), entry.path().string() << " has syntax errors");
    CHECK_MSG(format(*program) == source, entry.path().string() << " is not what `conforma fmt` prints");
  }
  CHECK(seen >= 6);
}

// --- diagnostics ---------------------------------------------------------------------

TEST(diagnostics, render_and_json) {
  const std::string source = "let q = qubit();\nlet m = measure q;\nx q;\n";
  std::vector<Diagnostic> diagnostics;
  CHECK(!Engine::check(source, diagnostics));
  CHECK_EQ(diagnostics.size(), 1u);
  if (diagnostics.empty()) return;
  const Diagnostic& d = diagnostics[0];
  CHECK_EQ(d.code, std::string("E0501"));
  CHECK_EQ(d.span.line, 3);
  CHECK_EQ(d.span.col, 3);
  CHECK(!d.hint.empty());
  const std::string text = render(d, source, "prog.conforma");
  CHECK(text.find("prog.conforma:3:3: error[E0501]") != std::string::npos);
  CHECK(text.find("x q;") != std::string::npos);
  CHECK(text.find("^") != std::string::npos);
  CHECK(text.find("hint") != std::string::npos);
  const std::string json = to_json(d, "prog.conforma");
  CHECK(json.find("\"code\":\"E0501\"") != std::string::npos);
  CHECK(json.find("\"line\":3") != std::string::npos);
  CHECK(json.find("\"file\":\"prog.conforma\"") != std::string::npos);
  CHECK(json.find("\"severity\":\"error\"") != std::string::npos);
  CHECK(json.find('\n') == std::string::npos);
}

// --- checker: names and types ----------------------------------------------------------

TEST(checker, names_and_types) {
  CHECK_REJECTS("let x: Int = \"a\";", "E0302");
  CHECK_REJECTS("print(nope);", "E0300");
  CHECK_REJECTS("let x = 1;\nx = 2;", "E0307");
  CHECK_ACCEPTS("var x = 1;\nx = 2;");
  CHECK_REJECTS("def f() -> Int { return \"a\"; }", "E0309");
  CHECK_REJECTS("let x = 1;\nlet x = 2;", "E0305");
  CHECK_REJECTS("let pi = 3;", "E0305");
  CHECK_REJECTS("print(sqrt(1.0, 2.0));", "E0303");
  CHECK_REJECTS("space S { kappa: 1.0 }", "E0306");
  CHECK_REJECTS("space S { dim: 3, colour: 1 }", "E0306");
  CHECK_REJECTS("quantum { colour: 1 }", "E0306");
  CHECK_REJECTS(std::string(kSpace) + "let p = point(S, [1.0, 0.0, 0.0]);\nprint(p.colour);", "E0304");
  CHECK_ACCEPTS("let a: Angle = 90deg + 0.5rad;\nlet d: Duration = 3ns * 2;\nlet ratio: Float = 10ns / 5ns;\nprint(round(1.26, 1), round(2.5));");
}

TEST(checker, functions_do_not_see_top_level_variables) {
  // Isolation: a function or a handler reads its parameters (and an actor its state), nothing else.
  CHECK_REJECTS("let secret = 1;\ndef f() -> Int { return secret; }", "E0300");
  CHECK_REJECTS("var total = 0;\nactor A { on Add(n: Int) { total = total + n; } }", "E0300");
}

// --- checker: spaces --------------------------------------------------------------------

TEST(checker, points_of_two_spaces_never_mix) {
  const std::string two = std::string(kSpace) + "let a = point(S, [1.0, 0.0, 0.0]);\nlet b = point(T, [0.0, 1.0, 0.0]);\n";
  CHECK_REJECTS(two + "print(dist(a, b));", "E0301");
  CHECK_REJECTS(two + "print(a ~ b);", "E0301");
  CHECK_REJECTS(two + "print(angle(a, b));", "E0301");
  CHECK_REJECTS(two + "print(a == b);", "E0301");
  CHECK_REJECTS(two + "insert(S, \"b\", b);", "E0301");
  CHECK_REJECTS(two + "let hits = nearest(S, b, 1);", "E0301");
  CHECK_REJECTS(two + "print(recall(nearest(S, a, 1), exact(T, b, 1)));", "E0301");
  CHECK_REJECTS(two + "def f(p: Point<S>) { }\nf(b);", "E0302");
  CHECK_ACCEPTS(two + "print(dist(a, a), a ~ a, b ~ b);\ninsert(S, \"a\", a);");
}

TEST(checker, dimensions_are_checked_where_they_are_known) {
  CHECK_REJECTS(std::string(kSpace) + "let p = point(S, [1.0, 0.0]);", "E0308");
  CHECK_REJECTS(std::string(kSpace) + "insert(S, \"x\", [1.0, 0.0, 0.0, 0.0]);", "E0308");
  CHECK_REJECTS("print(nearest(Nowhere, [1.0], 1));", "E0300");
}

// --- checker: effects -------------------------------------------------------------------

TEST(checker, effects_must_be_declared) {
  const std::string s = kSpace;
  // pure by default
  CHECK_REJECTS(s + "def f(a: Point<S>, b: Point<S>) -> Float { return a ~ b; }", "E0401");
  CHECK_ACCEPTS(s + "def f(a: Point<S>, b: Point<S>) -> Float with approx_route { return a ~ b; }");
  CHECK_ACCEPTS(s + "def f(a: Point<S>, b: Point<S>) -> Float { return dist(a, b); }");  // exact geometry is pure
  CHECK_REJECTS(s + "def f(a: Point<S>) -> Float { return omega(a); }", "E0401");
  CHECK_REJECTS(s + "def f(v: Vec) with approx_route { insert(S, \"x\", v); }", "E0401");
  CHECK_REJECTS("def f() -> Int { let q = qubit(); h q; return int(measure q); }", "E0401");
  CHECK_ACCEPTS("def f() -> Int with quantum_stochastic { let q = qubit(); h q; return int(measure q); }");
  CHECK_ACCEPTS("def f() { let q = qubit(); h q; }");  // a gate alone is deterministic
  // effects travel through calls
  CHECK_REJECTS("def coin() -> Int with quantum_stochastic { let q = qubit(); h q; return int(measure q); }\n"
                "def twice() -> Int { return coin() + coin(); }",
                "E0401");
  CHECK_ACCEPTS("def coin() -> Int with quantum_stochastic { let q = qubit(); h q; return int(measure q); }\n"
                "def twice() -> Int with quantum_stochastic { return coin() + coin(); }");
  // a handler has actor_io unless it says otherwise
  CHECK_ACCEPTS("actor A { on Ping(other: Actor<A>) { other ! Ping(self); } }");
  CHECK_REJECTS("actor A { on Ping(other: Actor<A>) with approx_route { other ! Ping(self); } }", "E0401");
  CHECK_REJECTS(s + "actor A { on Near(v: Vec) -> Int { return len(nearest(S, v, 1)); } }", "E0401");
}

TEST(checker, effect_diagnostics_say_what_to_add) {
  std::vector<Diagnostic> diagnostics;
  (void)Engine::check(std::string(kSpace) + "def f(a: Point<S>) -> Float with quantum_stochastic { return omega(a); }", diagnostics);
  CHECK_EQ(diagnostics.size(), 1u);
  if (diagnostics.empty()) return;
  CHECK(diagnostics[0].message.find("approx_route") != std::string::npos);
  CHECK(diagnostics[0].hint.find("with approx_route, quantum_stochastic") != std::string::npos);
}

// --- checker: affine qubits ---------------------------------------------------------------

TEST(checker, a_measured_qubit_needs_a_reset) {
  CHECK_REJECTS("let q = qubit();\nlet m = measure q;\nx q;", "E0501");
  CHECK_ACCEPTS("let q = qubit();\nlet m = measure q;\nreset q;\nx q;");
  CHECK_REJECTS("let r = qreg(2);\nlet m = measure r;\nh r[0];", "E0501");
  CHECK_REJECTS("let q = qubit();\nlet m = measure q;\nprint(prob(q));", "E0501");
}

TEST(checker, a_qubit_has_one_owner) {
  CHECK_REJECTS("let q = qubit();\nlet a = q;\nh q;", "E0502");
  CHECK_REJECTS("let q = qubit();\nlet a = q;\nlet b = q;", "E0502");
  CHECK_ACCEPTS("let q = qubit();\nlet a = q;\nh a;");
  CHECK_REJECTS("let c = qubit();\ncx c, c;", "E0503");
  CHECK_REJECTS("let r = qreg(2);\ncx r[1], r[1];", "E0503");
  CHECK_REJECTS("let a = qreg(1);\nprint(q_angle_sim(a, a));", "E0503");
}

TEST(checker, branches_and_loops_join_qubit_states) {
  CHECK_REJECTS("let d = qubit();\nlet flag = true;\nif (flag) { let seen = measure d; }\nh d;", "E0505");
  CHECK_ACCEPTS("let d = qubit();\nlet flag = true;\nif (flag) { let seen = measure d; reset d; }\nh d;");
  CHECK_REJECTS("let q = qubit();\nfor i in 0 .. 3 { let m = measure q; }", "E0505");
  CHECK_ACCEPTS("let q = qubit();\nfor i in 0 .. 3 { let m = measure q; reset q; }");
}

TEST(checker, a_borrowed_qubit_comes_back_usable) {
  CHECK_REJECTS("def f(q: Qubit) with quantum_stochastic { let m = measure q; }", "E0504");
  CHECK_ACCEPTS("def f(q: Qubit) -> Int with quantum_stochastic { let m = measure q; reset q; return int(m); }");
  CHECK_ACCEPTS("def prepare(q: Qubit) { h q; }\nlet q = qubit();\nprepare(q);\nx q;");
}

// --- checker: quantum operations -------------------------------------------------------------

TEST(checker, gates_and_their_operands) {
  CHECK_REJECTS("let q = qubit();\nfrob q;", "E0601");
  CHECK_REJECTS("let q = qubit();\ncx q;", "E0602");
  CHECK_REJECTS("let q = qubit();\nrx q;", "E0602");
  CHECK_ACCEPTS("let q = qubit();\nrx(pi / 2) q;\nrx(90deg) q;");
  CHECK_REJECTS("let r = qreg(2);\nh r[5];", "E0605");
  CHECK_REJECTS("let r = qreg(2);\nprint(expect(\"ZQ\", r));", "E0606");
  CHECK_REJECTS("let r = qreg(2);\nprint(expect(\"Z\", r));", "E0606");
  CHECK_ACCEPTS("gate pair(a, b) { h a; cx a, b; }\nlet r = qreg(3);\npair r[0], r[2];\nctrl @ pair r[1], r[0], r[2];");
  CHECK_REJECTS("gate bad(a) { let m = measure a; }", "E0603");  // a gate body holds gate applications only
}

TEST(checker, timing_and_noise) {
  CHECK_REJECTS("let q = qubit();\nbox [duration: 1us] { let m = measure q; }", "E0603");
  CHECK_REJECTS("let q = qubit();\nlet s: Stretch;\ndelay[s] q;", "E0603");
  CHECK_ACCEPTS("let q = qubit();\nlet s: Stretch;\nbox [duration: 1us] { delay[s] q; x q; delay[s] q; }");
  CHECK_REJECTS("let q = qubit();\nchannel depolarizing(0.1) q;", "E0604");  // a statevector holds no mixed state
  CHECK_ACCEPTS("quantum { backend: density }\nlet q = qubit();\nchannel depolarizing(0.1) q;");
  CHECK_REJECTS("quantum { backend: density }\nlet q = qubit();\nchannel smudge(0.1) q;", "E0604");
}

// --- checker: actors and messages ------------------------------------------------------------

TEST(checker, messages_are_typed) {
  const std::string a = "actor A { on Ping(n: Int) -> Int { return n; } }\n";
  CHECK_REJECTS(a + "A(\"a\") ! Pong();", "E0701");
  CHECK_REJECTS(a + "A(\"a\") ! Ping(\"x\");", "E0702");
  CHECK_REJECTS(a + "A(\"a\") ! Ping(1, 2);", "E0702");
  CHECK_REJECTS(a + "let x: String = await A(\"a\") ? Ping(1);", "E0302");
  CHECK_ACCEPTS(a + "let x: Int = await A(\"a\") ? Ping(1);");
  CHECK_REJECTS("let x = await 3;", "E0705");
  CHECK_REJECTS("actor A { on Ping() { settle(); } }", "E0705");
}

TEST(checker, qubits_do_not_cross_actors) {
  CHECK_REJECTS("actor A { on Take(q: Qubit) { } }", "E0703");
  CHECK_REJECTS("actor A { state q: Qubit = qubit(); on Ping() { } }", "E0704");
}

TEST(checker, actors_may_name_themselves_and_each_other) {
  CHECK_ACCEPTS("actor A { on Ping(other: Actor<B>) { other ! Pong(self); } }\n"
                "actor B { on Pong(back: Actor<A>) { } }\n"
                "A(\"a\") ! Ping(B(\"b\"));");
  CHECK_REJECTS("actor A { on Ping(other: Actor<Nobody>) { } }", "E0701");
  CHECK_REJECTS("actor Entity { on Ping() { } }", "E0305");
}

TEST(checker, state_is_kept_between_chunks_and_untouched_by_a_failed_one) {
  Checker checker;
  std::vector<Diagnostic> diagnostics;
  const auto first = parse("space S { dim: 3 }\nlet x = 1;", diagnostics);
  CHECK(checker.check(*first, diagnostics));
  const auto bad = parse("let y = x + nope;", diagnostics);
  CHECK(!checker.check(*bad, diagnostics));
  CHECK(has_errors(diagnostics));
  diagnostics.clear();
  const auto third = parse("let y = x + 1;\nlet p = point(S, [1.0, 0.0, 0.0]);", diagnostics);  // y is free: the failed chunk left nothing
  CHECK(checker.check(*third, diagnostics));
  CHECK(diagnostics.empty());
  CHECK(checker.info().spaces.count("S") == 1);
}

// --- IR ------------------------------------------------------------------------------------

namespace {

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
  for (const Diagnostic& d : diagnostics) t::fail(__FILE__, __LINE__, render(d, source, "ir-test"));
  if (ok) out->module = ir::lower(*out->program, out->checker.info());
  return out;
}

std::string steps_of(const ir::RoutePlan& plan) {
  std::string out;
  for (const ir::RoutePlan::Step step : plan.steps) out += std::string(out.empty() ? "" : " ") + ir::to_string(step);
  return out;
}

}  // namespace

TEST(ir, routes_lower_to_plans) {
  const auto lowered = lower_source("space S { dim: 3 }\n"
                                    "let q = point(S, [1.0, 0.0, 0.0]);\n"
                                    "let a = nearest(S, q, 3);\n"
                                    "let b = take(refine(hop(S, q, 1), 16), 3);\n"
                                    "let c = exact(S, q, 3);\n"
                                    "let d = within(S, q, 0.5);\n"
                                    "let e = arc(S, q, q, 4, 1);\n");
  const std::vector<ir::RoutePlan>& plans = lowered->module.plans;
  CHECK_EQ(plans.size(), 7u);
  std::map<std::string, const ir::RoutePlan*> by_source;
  for (const ir::RoutePlan& plan : plans) by_source[plan.source] = &plan;
  for (const char* source : {"nearest", "hop", "refine", "take", "exact", "within", "arc"}) {
    CHECK_MSG(by_source.count(source) == 1, "no plan for " << source);
  }
  if (by_source.size() != 7) return;
  // One call is the three stages in a row.
  CHECK_EQ(steps_of(*by_source["nearest"]),
           steps_of(*by_source["hop"]) + " " + steps_of(*by_source["refine"]) + " " + steps_of(*by_source["take"]));
  CHECK_EQ(steps_of(*by_source["nearest"]), std::string("descend beam take"));
  CHECK_EQ(steps_of(*by_source["exact"]), std::string("scan take"));
  CHECK(by_source["nearest"]->approximate);
  CHECK(by_source["within"]->approximate);
  CHECK(!by_source["exact"]->approximate);  // the scan is the only exact plan
  CHECK_EQ(by_source["nearest"]->space, std::string("S"));
  CHECK(by_source["take"]->space.empty());  // refine and take get their space from the route
  const std::string listing = ir::print(lowered->module);
  CHECK(listing.find("route plans") != std::string::npos);
  CHECK(listing.find("main") != std::string::npos);
}

TEST(ir, functions_actors_and_quantum_templates) {
  const auto lowered = lower_source("def twice(n: Int) -> Int { return n * 2; }\n"
                                    "actor A { state total: Int = 1; on Add(n: Int) -> Int { total = total + n; return total; } }\n"
                                    "let r = qreg(2);\n"
                                    "ctrl @ rx(pi / 2) r[0], r[1];\n");
  const ir::Module& m = lowered->module;
  CHECK(m.funcs.count("twice") == 1);
  CHECK(m.actors.count("A") == 1);
  if (m.funcs.count("twice") == 1) {
    const ir::Function& fn = m.funcs.at("twice");
    CHECK_EQ(fn.params.size(), 1u);
    CHECK_EQ(fn.effects, static_cast<unsigned>(kPure));
    CHECK(!fn.ops.empty() && fn.ops.back().code == ir::OpCode::Return);
  }
  if (m.actors.count("A") == 1) {
    const ir::ActorCode& actor = m.actors.at("A");
    CHECK_EQ(actor.state.size(), 1u);
    CHECK(actor.handlers.count("Add") == 1);
  }
  bool saw_ctrl_rx = false;
  for (const ir::QTemplate& t : m.qops) {
    if (t.kind == quantum::Instr::Kind::Gate && t.name == "rx") {
      saw_ctrl_rx = t.mods.size() == 1 && t.mods[0].kind == quantum::Modifier::Kind::Ctrl && t.params.size() == 1 && t.operands.size() == 2;
    }
  }
  CHECK(saw_ctrl_rx);
}

TEST(ir, gate_and_calibration_declarations) {
  std::vector<Diagnostic> diagnostics;
  const auto program = parse("gate turn(theta: Angle, a, b) { rz(theta / 2) a; inv @ cx a, b; }\n"
                             "defcal cx(a, b) [duration: 250ns, depolarizing: 0.02];\n"
                             "defcal h [duration: 16dt];\n",
                             diagnostics);
  CHECK(!has_errors(diagnostics));
  CHECK_EQ(program->items.size(), 3u);
  if (program->items.size() != 3) return;
  const quantum::GateDef gate = ir::lower_gate(*program->items[0].gate);
  CHECK_EQ(gate.name, std::string("turn"));
  CHECK_EQ(gate.nparams(), 1u);
  CHECK_EQ(gate.arity(), 2u);
  CHECK_EQ(gate.body.size(), 2u);
  if (gate.body.size() == 2) {
    const double theta[1] = {3.0};
    CHECK_NEAR(gate.body[0].params.at(0).eval(theta), 1.5, 1e-12);
    CHECK_EQ(gate.body[1].mods.size(), 1u);
    CHECK_EQ(gate.body[1].qubits.size(), 2u);
  }
  const quantum::Calibration cx = ir::lower_calibration(*program->items[1].defcal, 1e-9);
  CHECK_NEAR(cx.duration, 250e-9, 1e-15);
  CHECK_NEAR(cx.depolarizing, 0.02, 1e-12);
  const quantum::Calibration h = ir::lower_calibration(*program->items[2].defcal, 2e-9);
  CHECK_NEAR(h.duration, 32e-9, 1e-15);  // 16 steps of a 2 ns device
}

namespace {

quantum::Instr gate_instr(const char* name, std::vector<std::uint32_t> qubits) {
  quantum::Instr instr;
  instr.kind = quantum::Instr::Kind::Gate;
  instr.name = name;
  instr.qubits = std::move(qubits);
  return instr;
}

quantum::Instr delay_instr(double seconds, std::vector<std::uint32_t> qubits) {
  quantum::Instr instr;
  instr.kind = quantum::Instr::Kind::Delay;
  instr.params = {seconds};
  instr.qubits = std::move(qubits);
  return instr;
}

}  // namespace

TEST(ir, schedule_is_as_soon_as_possible_per_qubit) {
  const quantum::TimingModel timing;  // 50 ns one-qubit gates, 300 ns two-qubit gates
  ir::QisaBlock block;
  block.instrs = {gate_instr("h", {0}), gate_instr("x", {1}), gate_instr("x", {1}), gate_instr("cx", {0, 1}),
                  delay_instr(20e-9, {2})};
  const ir::Schedule s = ir::schedule(block, nullptr, timing);
  CHECK_EQ(s.start.size(), 5u);
  if (s.start.size() != 5) return;
  CHECK_NEAR(s.start[0], 0.0, 1e-15);
  CHECK_NEAR(s.start[1], 0.0, 1e-15);      // another qubit: in parallel
  CHECK_NEAR(s.start[2], 50e-9, 1e-15);    // the same qubit: after the first x
  CHECK_NEAR(s.start[3], 100e-9, 1e-15);   // waits for both of its qubits
  CHECK_NEAR(s.duration[3], 300e-9, 1e-15);
  CHECK_NEAR(s.start[4], 0.0, 1e-15);
  CHECK_NEAR(s.length, 400e-9, 1e-15);
}

TEST(ir, a_stretch_fills_its_box) {
  const quantum::TimingModel timing;
  ir::QisaBlock block;
  block.box_seconds = 400e-9;
  block.instrs = {delay_instr(-1.0, {0}), gate_instr("h", {0}), delay_instr(-1.0, {0})};
  const ir::Schedule s = ir::schedule(block, nullptr, timing);
  CHECK_NEAR(s.stretch, 175e-9, 1e-12);  // (400 - 50) / 2
  CHECK_NEAR(s.length, 400e-9, 1e-12);

  ir::QisaBlock too_long;
  too_long.box_seconds = 40e-9;
  too_long.instrs = {gate_instr("h", {0})};
  CHECK_THROWS(ir::schedule(too_long, nullptr, timing));

  ir::QisaBlock outside;  // no box: a stretch has nothing to fill
  outside.instrs = {delay_instr(-1.0, {0})};
  CHECK_THROWS(ir::schedule(outside, nullptr, timing));
}

TEST(ir, a_calibration_changes_the_schedule) {
  auto table = std::make_shared<quantum::GateTable>();
  quantum::Calibration cal;
  cal.duration = 30e-9;
  table->calibrate("h", cal);
  ir::QisaBlock block;
  block.instrs = {gate_instr("h", {0}), gate_instr("x", {0})};
  const ir::Schedule s = ir::schedule(block, table.get(), quantum::TimingModel{});
  CHECK_NEAR(s.start[1], 30e-9, 1e-15);
  CHECK_NEAR(s.length, 80e-9, 1e-15);
}
