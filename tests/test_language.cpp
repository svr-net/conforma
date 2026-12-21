// The language front end: lexer, parser, formatter, the static checker (types,
// space safety, effects, affine qubits, messages), IR lowering and the QISA scheduler.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>

#include "codegen.hpp"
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

/// The C++ the native back end writes for `source`, a program without errors.
std::string cpp_of(const std::string& source, bool library = false) {
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(source, diagnostics);
  Checker checker;
  const bool ok = !has_errors(diagnostics) && checker.check(*program, diagnostics);
  CHECK_MSG(ok, "errors in: " << source);
  if (!ok) return {};
  SourceSet sources;
  sources.files.push_back(SourceFile{"moves.conforma", source, {}});
  return codegen::emit_cpp(*program, checker.info(), sources, library);
}

/// The body of the program's function `name` in that C++.
std::string body_of(const std::string& cpp, const std::string& name) {
  const std::string head = " fn_" + name + "(cf::Ctx& ctx";
  for (std::size_t at = cpp.find(head); at != std::string::npos; at = cpp.find(head, at + 1)) {
    const std::size_t end_of_line = cpp.find('\n', at);
    if (end_of_line == std::string::npos || cpp[end_of_line - 1] != '{') continue;  // the declaration
    const std::size_t end = cpp.find("\n}\n", end_of_line);
    return cpp.substr(end_of_line, end == std::string::npos ? std::string::npos : end - end_of_line);
  }
  CHECK_MSG(false, "no function " << name);
  return {};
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

TEST(checker, of_two_functions_of_one_name_the_first_stands) {
  // The second is refused and not looked at further: its body is not checked against the
  // parameters of the first, whatever the two take.
  CHECK_EQ(join(codes("def f(parts: List<String>, sep: String) -> String { return sep; }\ndef f(n: Int) -> Int { return n; }\nprint(f([\"a\"], \"-\"));")), "E0305");
  CHECK_EQ(join(codes("def f(n: Int) -> Int { return n; }\ndef f(a: List<String>, b: String, c: Int) -> String { return b; }\nprint(f(1));")), "E0305");
  CHECK_EQ(join(codes("def f<T>(x: T) -> T { return x; }\ndef f(n: Int) -> Int { return n + 1; }\nprint(f(1));")), "E0305");
  CHECK_EQ(join(codes("def f(n: Int) -> Int { return n + 1; }\ndef f<T>(x: T) -> T { return x; }\nprint(f(1));")), "E0305");
  CHECK_EQ(join(codes("def main() -> Int { return 0; }\ndef main(args: List<String>, more: Int) -> String { return more; }")), "E0305");
}

TEST(lexer, a_string_writes_any_byte) {
  std::vector<Diagnostic> diagnostics;
  // \n \t \r \0 \\ \" as one byte each; \xHH one byte as it is; \u{...} a character as UTF-8.
  const std::vector<Token> tokens = lex(R"("a\n\t\r\0\\\"z" "\x41\xff\x00" "\u{e9}\u{20AC}\u{1F600}\u{41}")", diagnostics);
  CHECK(diagnostics.empty());
  CHECK(tokens.size() >= 3);
  if (tokens.size() >= 3) {
    CHECK_EQ(tokens[0].text, std::string("a\n\t\r\0\\\"z", 8));
    CHECK_EQ(tokens[1].text, std::string("A\xff\0", 3));
    CHECK_EQ(tokens[2].text, std::string("\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80" "A"));
  }
  // Anything else after a backslash is a mistake, not the character without it.
  CHECK_REJECTS(R"(let s = "a\qb";)", "E0105");
  CHECK_REJECTS(R"(let s = "\x4";)", "E0105");
  CHECK_REJECTS(R"(let s = "\xzz";)", "E0105");
  CHECK_REJECTS(R"(let s = "\u{}";)", "E0105");
  CHECK_REJECTS(R"(let s = "\u{110000}";)", "E0105");
  CHECK_REJECTS(R"(let s = "\u{D800}";)", "E0105");
  CHECK_REJECTS(R"(let s = "\u0041";)", "E0105");
  CHECK_ACCEPTS(R"(let s = "tab\there, line\r\n, zero\0, byte\x7f, euro\u{20ac}";)");
}

TEST(format, a_string_is_written_so_that_it_reads_back_the_same) {
  // Text stays text; a control character is written \xHH; the bytes of a string that is
  // not UTF-8 are written \xHH, so the file stays text.
  const std::string text = R"(let a = "caf\u{e9} \x80";)";
  CHECK_EQ(formatted(R"(let a = "tab\t cr\r nl\n nul\0 esc\x1b del\x7f q\" b\\";)" "\n"), R"(let a = "tab\t cr\r nl\n nul\0 esc\x1b del\x7f q\" b\\";)" "\n");
  CHECK_EQ(formatted(R"(let a = "caf\u{e9} \u{20AC}";)" "\n"), "let a = \"caf\xc3\xa9 \xe2\x82\xac\";\n");
  CHECK_EQ(formatted(text + "\n"), R"(let a = "caf\xc3\xa9 \x80";)" "\n");
  CHECK_EQ(formatted(R"(let a = "\x41\x42";)" "\n"), "let a = \"AB\";\n");
  // Bytes that only look like UTF-8: a surrogate, a longer form than needed, past U+10FFFF.
  CHECK_EQ(formatted(R"(let a = ["\xed\xa0\x80", "\xc0\xaf", "\xe0\x80\x80", "\xf4\x90\x80\x80", "\xf4\x8f\xbf\xbf"];)" "\n"),
           R"(let a = ["\xed\xa0\x80", "\xc0\xaf", "\xe0\x80\x80", "\xf4\x90\x80\x80", ")" "\xf4\x8f\xbf\xbf" "\"];\n");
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

TEST(checker, the_store_of_the_actors_is_named_by_a_string) {
  CHECK_ACCEPTS("system { store: \"state\" }\nactor A { state n: Int = 0; on Add(k: Int) -> Int { n += k; return n; } }");
  CHECK_ACCEPTS("system { seed: 3, store: \"/var/lib/app/state\" }");
  CHECK_REJECTS("system { store: 5 }", "E0306");
  CHECK_REJECTS("system { store: \"\" }", "E0306");
  CHECK_REJECTS("system { store: true }", "E0306");
  CHECK_REJECTS("system { keep: \"state\" }", "E0306");
}

TEST(checker, the_log_of_the_store_has_a_durability_and_a_bound) {
  CHECK_ACCEPTS("system { store: \"state\", durability: \"flush\" }");
  CHECK_ACCEPTS("system { store: \"state\", durability: \"sync\", log_bytes: 1048576 }");
  CHECK_ACCEPTS("system { store: \"state\", durability: \"none\" }");
  CHECK_REJECTS("system { store: \"state\", durability: \"fast\" }", "E0306");
  CHECK_REJECTS("system { store: \"state\", durability: sync }", "E0306");
  CHECK_REJECTS("system { store: \"state\", log_bytes: 100 }", "E0306");
  CHECK_REJECTS("system { store: \"state\", log_bytes: \"big\" }", "E0306");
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

TEST(ir, a_value_that_sits_in_a_variable_is_read_there) {
  const auto lowered = lower_source("def total(xs: List<Int>) -> Int { return len(xs); }\n"
                                    "def twice(xs: List<Int>) -> Int { return total(xs) + total(xs); }\n"
                                    "var m: Map<String, List<Int>> = map();\n"
                                    "let n = len(m) + len(m[\"a\"]) + total(m[\"a\"]) + m[\"a\"][0];\n");
  const std::string listing = ir::print(lowered->module);
  // The built-in reads the variable, and the entry inside it, where they are.
  CHECK_MSG(listing.find("call \"len\" (at $m)") != std::string::npos, listing);
  CHECK_MSG(listing.find("call \"len\" (at $m{") != std::string::npos, listing);
  // The function gets the entry itself; that the entry exists is checked first, in its turn.
  CHECK_MSG(listing.find("probe $m{") != std::string::npos, listing);
  CHECK_MSG(listing.find("callfn \"total\" (at $m{") != std::string::npos, listing);
  // An item is loaded from its place; the map is never copied whole into a register.
  CHECK_MSG(listing.find("load $m{") != std::string::npos, listing);
  CHECK_MSG(listing.find("getvar \"m\"") == std::string::npos, listing);
  // A parameter is handed on the same way.
  CHECK_MSG(listing.find("callfn \"total\" (at r0)") != std::string::npos, listing);
}

TEST(ir, a_constant_list_is_built_once_before_the_program_and_read_where_it_is) {
  const auto lowered = lower_source("const K = 2;\nconst A: List<List<Int>> = [B, [K]];\nconst B: List<Int> = [1, K];\n"
                                    "def scan(n: Int) -> Int {\n  var t = 0;\n  for i in 0 .. n {\n    t += B[i % 2] + len(A);\n  }\n"
                                    "  return t;\n}\nprint(scan(4));\n");
  const ir::Module& module = lowered->module;
  // One function builds them, B first since A names it, before the program starts.
  CHECK_EQ(module.constant_slots.size(), 2u);
  if (module.constant_slots.size() == 2) {
    CHECK_EQ(module.constant_slots[0].name, std::string("B"));
    CHECK_EQ(module.constant_slots[1].name, std::string("A"));
  }
  const std::string listing = ir::print(module);
  CHECK_MSG(listing.find("constants()") != std::string::npos, listing);
  // The function reads each from its slot once, at its start, and builds no list.
  const std::size_t at = listing.find("def scan(");
  CHECK_MSG(at != std::string::npos, listing);
  if (at == std::string::npos) return;
  std::size_t end = at;
  while ((end = listing.find('\n', end + 1)) != std::string::npos && end + 1 < listing.size() && listing[end + 1] == ' ') {
  }
  const std::string scan = listing.substr(at, end - at);
  CHECK_MSG(scan.find("const A") != std::string::npos, scan);
  CHECK_MSG(scan.find("const B") != std::string::npos, scan);
  CHECK_MSG(scan.find(" = list") == std::string::npos, scan);
}

TEST(ir, a_map_literal_sets_its_entries_in_order_and_a_constant_map_is_built_once) {
  const auto lowered = lower_source("const PORTS: Map<String, Int> = [\"http\": 80, \"https\": 443];\n"
                                    "def port(s: String) -> Int {\n  return PORTS[s];\n}\n"
                                    "let m = [\"b\": port(\"http\"), \"a\": 1];\nprint(m);\n");
  const ir::Module& module = lowered->module;
  CHECK_EQ(module.constant_slots.size(), 1u);
  if (module.constant_slots.size() == 1) CHECK_EQ(module.constant_slots[0].name, std::string("PORTS"));
  const std::string listing = ir::print(module);
  // The map starts empty and each entry is set where it is written, key before value.
  const std::size_t made = listing.find("const {}", listing.find("main()"));
  const std::size_t b = listing.find("= const b", made);
  const std::size_t value = listing.find("callfn \"port\"", b);
  const std::size_t stored = listing.find("store r", value);
  const std::size_t a = listing.find("= const a", stored);
  CHECK_MSG(made != std::string::npos && b != std::string::npos && value != std::string::npos && stored != std::string::npos &&
                a != std::string::npos,
            listing);
  // The function reads the constant from its slot and sets no entry of its own.
  const std::size_t at = listing.find("def port(");
  CHECK_MSG(at != std::string::npos, listing);
  if (at == std::string::npos) return;
  std::size_t end = at;
  while ((end = listing.find('\n', end + 1)) != std::string::npos && end + 1 < listing.size() && listing[end + 1] == ' ') {
  }
  const std::string port = listing.substr(at, end - at);
  CHECK_MSG(port.find("const PORTS") != std::string::npos, port);
  CHECK_MSG(port.find("store") == std::string::npos, port);
}

TEST(ir, an_array_of_copies_works_out_its_item_once) {
  const auto lowered = lower_source("def f() -> Int { return 2; }\nlet a = [f(); 3];\nlet b: Array<Int, 2> = [1, 2];\nprint(a, b);\n");
  const std::string listing = ir::print(lowered->module);
  CHECK_MSG(listing.find(") x 3") != std::string::npos, listing);
  std::size_t calls = 0;
  for (std::size_t at = listing.find("callfn \"f\""); at != std::string::npos; at = listing.find("callfn \"f\"", at + 1)) ++calls;
  CHECK_EQ(calls, 1u);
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

// --- structs, enums, Option, Result, fixed-width integers, maps, places -----------------

TEST(checker, structs_are_built_whole_and_changed_field_by_field) {
  const std::string decl = "struct P { x: Float, y: Float }\n";
  CHECK_ACCEPTS(decl + "let p = P(1, 2);\nvar q = P(x: 1.5, y: 2);\nq.x = p.y;\nq.y += 1;\nprint(q, p == q);");
  CHECK_ACCEPTS("struct Tree { label: String, kids: List<Tree>, parent: Option<Tree> }\nlet t = Tree(\"a\", [], None);\nprint(t);");
  CHECK_REJECTS(decl + "let p = P(1);", "E0303");
  CHECK_REJECTS(decl + "let p = P(y: 1, x: 2);", "E0303");
  CHECK_REJECTS(decl + "let p = P(x: 1, 2);", "E0303");
  CHECK_REJECTS(decl + "let p = P(1, \"a\");", "E0302");
  CHECK_REJECTS(decl + "let p = P(1, 2);\nprint(p.z);", "E0304");
  CHECK_REJECTS(decl + "let p = P(1, 2);\np.x = 3;", "E0307");
  CHECK_REJECTS(decl + "var p = P(1, 2);\np.z = 3;", "E0304");
  CHECK_REJECTS(decl + "var p = P(1, 2);\np.x = \"a\";", "E0302");
  CHECK_REJECTS(decl + "print(sqrt(x: 2.0));", "E0303");
  CHECK_REJECTS(decl + "struct P { z: Int }", "E0305");
  CHECK_REJECTS("struct S { a: Int, a: Int }", "E0305");
  CHECK_REJECTS("struct S { }", "E0314");
  CHECK_REJECTS("struct S { q: Qubit }", "E0314");
  CHECK_REJECTS("struct S { next: S }", "E0314");
  CHECK_REJECTS("struct A { b: B }\nstruct B { a: A }", "E0314");
}

TEST(checker, a_match_covers_every_variant) {
  const std::string decl = "enum Shape { Circle(Float), Rect(Float, Float), Empty }\nlet s = Rect(1, 2);\n";
  CHECK_ACCEPTS(decl + "match (s) { Circle(r) => { print(r); } Rect(w, _) => { print(w); } Empty => { } }");
  CHECK_ACCEPTS(decl + "match (s) { Circle(r) => { print(r); } _ => { } }");
  CHECK_ACCEPTS("enum E { A(Int), B }\ndef f(e: E) -> Int { match (e) { A(n) => { return n; } B => { return 0; } } }");
  CHECK_ACCEPTS("enum Expr { Num(Int), Add(Expr, Expr) }\nlet e = Add(Num(1), Num(2));\nprint(e == e);");
  CHECK_REJECTS(decl + "match (s) { Circle(r) => { } Empty => { } }", "E0311");
  CHECK_REJECTS(decl + "match (s) { Circle(r) => { } Rect(w) => { } Empty => { } }", "E0311");
  CHECK_REJECTS(decl + "match (s) { _ => { } Empty => { } }", "E0311");
  CHECK_REJECTS(decl + "match (s) { Square(a) => { } _ => { } }", "E0311");
  CHECK_REJECTS(decl + "match (s) { Empty => { } Empty => { } _ => { } }", "E0311");
  CHECK_REJECTS(decl + "match (s) { Circle(r) => { r = 2.0; } _ => { } }", "E0307");
  CHECK_REJECTS(decl + "match (3.5) { _ => { } }", "E0311");
  CHECK_REJECTS(decl + "let c = Circle(1, 2);", "E0303");
  CHECK_REJECTS(decl + "let c = Circle(\"a\");", "E0302");
  CHECK_REJECTS(decl + "let c: Shape = 3;", "E0302");
  CHECK_REJECTS("enum E { }", "E0314");
  CHECK_REJECTS("enum E { A, A }", "E0305");
  CHECK_REJECTS("enum E { A }\nenum F { A }", "E0305");
  CHECK_REJECTS("enum E { Some(Int) }", "E0305");
  CHECK_REJECTS("enum E { A(Qubit) }", "E0314");
  CHECK_REJECTS("def f(e: Float) -> Int { match (e) { _ => { return 1; } } }", "E0311");
}

TEST(checker, a_match_takes_numbers_strings_and_bools_by_value) {
  CHECK_ACCEPTS("def f(n: Int) -> Int { match (n) { 0 => { return 1; } 1 | 2 => { return 2; } 3 .. 10 => { return 3; } _ => { return 4; } } }\n"
                "print(f(2));");
  CHECK_ACCEPTS("def f(b: U8) -> Bool { match (b) { 48 .. 58 | 0x41 => { return true; } _ => { return false; } } }\nprint(f(50));");
  CHECK_ACCEPTS("def f(s: String) -> Int { match (s) { \"a\" | \"b\" => { return 1; } _ => { return 0; } } }\nprint(f(\"a\"));");
  CHECK_ACCEPTS("def f(b: Bool) -> Int { match (b) { true => { return 1; } false => { return 0; } } }\nprint(f(true));");
  CHECK_ACCEPTS("def f(n: Int) -> Int { match (n) { -3 .. 0 => { return -1; } _ => { return 1; } } }\nprint(f(-1));");
  CHECK_ACCEPTS("match (3) { _ => { } }");
  // Several variants in one case, when it names none of the values they hold.
  CHECK_ACCEPTS("enum E { A(Int), B, C }\ndef f(e: E) -> Int { match (e) { A | B => { return 1; } C => { return 2; } } }\nprint(f(B));");
  CHECK_REJECTS("enum E { A(Int), B, C }\ndef f(e: E) -> Int { match (e) { A(x) | B => { return 1; } C => { return 2; } } }", "E0311");
  CHECK_REJECTS("enum E { A(Int), B, C }\ndef f(e: E) -> Int { match (e) { A | B => { return 1; } } }", "E0311");
  CHECK_REJECTS("enum E { A(Int), B, C }\ndef f(e: E) -> Int { match (e) { A | A => { return 1; } _ => { return 2; } } }", "E0311");
  // A number or a string has more values than cases: `_` takes the rest. A Bool has two.
  CHECK_REJECTS("def f(n: Int) { match (n) { 0 => { } 1 => { } } }", "E0311");
  CHECK_REJECTS("def f(s: String) { match (s) { \"a\" => { } } }", "E0311");
  CHECK_REJECTS("def f(b: Bool) { match (b) { true => { } } }", "E0311");
  CHECK_REJECTS("def f(n: Int) { match (n) { _ => { } 0 => { } } }", "E0311");
  CHECK_REJECTS("def f(n: Int) { match (n) { _ | 1 => { } } }", "E0311");
  // A value has one case, however it is written; a range holds something.
  CHECK_REJECTS("def f(n: Int) { match (n) { 16 => { } 0x10 => { } _ => { } } }", "E0311");
  CHECK_REJECTS("def f(s: String) { match (s) { \"a\" | \"a\" => { } _ => { } } }", "E0311");
  CHECK_REJECTS("def f(n: Int) { match (n) { 5 .. 5 => { } _ => { } } }", "E0311");
  CHECK_REJECTS("def f(n: Int) { match (n) { 7 .. -2 => { } _ => { } } }", "E0311");
  // A case is of the type the `match` is on.
  CHECK_REJECTS("def f(n: Int) { match (n) { \"x\" => { } _ => { } } }", "E0311");
  CHECK_REJECTS("def f(s: String) { match (s) { 1 => { } _ => { } } }", "E0311");
  CHECK_REJECTS("def f(s: String) { match (s) { \"a\" .. \"c\" => { } _ => { } } }", "E0311");
  CHECK_REJECTS("def f(b: U8) { match (b) { 300 => { } _ => { } } }", "E0102");
  CHECK_REJECTS("const LIMIT = 3;\ndef f(n: Int) { match (n) { LIMIT => { } _ => { } } }", "E0311");
  CHECK_REJECTS("enum E { A, B }\ndef f(e: E) { match (e) { 1 => { } _ => { } } }", "E0311");
  CHECK_REJECTS("def f(n: Int) { match (n) { 1.5 => { } _ => { } } }", "E0201");
  CHECK_REJECTS("def f(xs: List<Int>) { match (xs) { _ => { } } }", "E0311");
}

TEST(checker, a_match_gives_a_value_where_one_is_used) {
  CHECK_ACCEPTS("def f(n: Int) -> String { return match (n) { 0 => \"none\", 1 => \"one\", _ => \"many\", }; }\nprint(f(1));");
  CHECK_ACCEPTS("def f(n: Int) -> String { return match (n) { 0 => \"none\", _ => \"many\" }; }\nprint(f(1));");
  // The place the value goes to says what each case is to be.
  CHECK_ACCEPTS("def f(n: Int) -> Option<Int> { return match (n) { 0 => None, _ => Some(n), }; }\nprint(f(1));");
  CHECK_ACCEPTS("let n = 2;\nlet x: Float = match (n) { 0 => 1, _ => 2.5, };\nprint(x);");
  CHECK_ACCEPTS("let n = 2;\nlet xs: List<Int> = match (n) { 0 => [], _ => [n], };\nprint(xs);");
  CHECK_ACCEPTS("let n = 2;\nvar label = \"\";\nlabel = match (n) { 0 => \"none\", _ => \"some\", };\nprint(label);");
  // Where no place says it, the case that says its own type best does.
  CHECK_ACCEPTS("let n = 2;\nlet x = match (n) { 0 => None, _ => Some(n), };\nprint(x);");
  CHECK_ACCEPTS("let n = 2;\nlet x = match (n) { 0 => None, _ => Some(1), };\nprint(x);");
  CHECK_ACCEPTS("let b: U8 = 7;\nlet x: U8 = match (b) { 0 => 1, _ => b, };\nprint(x);");
  CHECK_ACCEPTS("let b: U8 = 7;\nlet x = match (b) { 0 => 1, _ => b, };\nlet y: U8 = x;\nprint(y);");
  // Inside a larger expression, one inside another, with the names of a variant.
  CHECK_ACCEPTS("let n = 2;\nprint(1 + match (n) { 0 => 10, _ => 20, } * 2);");
  CHECK_ACCEPTS("enum S { Circle(Float), Dot }\ndef area(s: S) -> Float { return match (s) { Circle(r) => 3.0 * r * r, Dot => 0, }; }\n"
                "print(area(Dot));");
  CHECK_ACCEPTS("let o: Option<Int> = Some(2);\n"
                "let t = match (o) { Some(v) => match (v) { 1 => \"one\", _ => \"more\", }, None => \"none\", };\nprint(t);");
  CHECK_ACCEPTS("struct P { x: Int }\ndef P.twice(p: P) -> Int { return p.x * 2; }\nlet o: Option<P> = Some(P(3));\n"
                "print(match (o) { Some(p) => p.twice(), None => 0, });");
  CHECK_ACCEPTS("import \"std:list\";\nlet n = 1;\nlet xs: List<Int> = [1, 2, 3];\n"
                "print(match (n) { 0 => xs, _ => keep(xs, fn(x) => x > n), });");
  CHECK_ACCEPTS("def g(n: Int) -> Option<Int> { if (n > 0) { return Some(n); } return None; }\n"
                "def f(n: Int) -> Option<Int> { let v = match (n) { 0 => 1, _ => try g(n - 5), }; return Some(v); }\nprint(f(3), f(9));");
  // All cases give one type, and each gives a value.
  CHECK_REJECTS("def f(n: Int) -> Int { return match (n) { 0 => 1, _ => \"two\", }; }", "E0302");
  CHECK_REJECTS("let n = 1;\nlet x = match (n) { 0 => 1, _ => \"two\", };", "E0302");
  CHECK_REJECTS("let n = 1;\nlet x = match (n) { 0 => print(\"a\"), _ => print(\"b\"), };", "E0302");
  CHECK_REJECTS("let n = 1;\nlet x = match (n) { 0 => None, _ => None, };", "E0312");
  // The cases take every value, as in a statement.
  CHECK_REJECTS("def f(n: Int) -> Int { return match (n) { 0 => 1, 1 => 2, }; }", "E0311");
  CHECK_REJECTS("enum E { A, B }\ndef f(e: E) -> Int { return match (e) { A => 1, }; }", "E0311");
  // A block is the case of a statement, an expression the case of a value.
  CHECK_REJECTS("def f(n: Int) -> Int { return match (n) { 0 => { return 1; } _ => 2, }; }", "E0210");
  CHECK_REJECTS("def f(n: Int) { match (n) { 0 => print(\"a\"), _ => print(\"b\"), } }", "E0201");
  CHECK_REJECTS("let n = 1;\nlet x = match (n) { 0 => 1 _ => 2 };", "E0201");
  // A name of a case ends with the case.
  CHECK_REJECTS("let o: Option<Int> = Some(2);\nlet t = match (o) { Some(v) => v, None => 0, } + v;", "E0300");
}

TEST(checker, option_and_result_take_their_type_from_the_place) {
  CHECK_ACCEPTS("let a: Option<Int> = None;\nlet b = Some(3);\nprint(a == b, is_some(a), unwrap_or(a, 0), unwrap(b));");
  CHECK_ACCEPTS("def f(n: Int) -> Result<Int, String> { if (n < 0) { return Err(\"negative\"); } return Ok(n); }\n"
                "def g(n: Int) -> Result<Int, String> { let v = try f(n); return Ok(v + try f(v)); }\nprint(g(1));");
  CHECK_ACCEPTS("def f() -> Result<Unit, String> { return Ok(); }\nmatch (f()) { Ok => { } Err(e) => { print(e); } }");
  CHECK_ACCEPTS("def f(xs: List<Int>) -> Option<Int> { if (len(xs) == 0) { return None; } return Some(xs[0]); }\n"
                "def g(xs: List<Int>) -> Option<Int> { return Some(try f(xs) + 1); }\nprint(g([1]));");
  CHECK_REJECTS("let a = None;", "E0312");
  CHECK_REJECTS("let a = Ok(3);", "E0312");
  CHECK_REJECTS("let a = Err(\"x\");", "E0312");
  CHECK_REJECTS("let m = map();", "E0312");
  CHECK_REJECTS("let a: Option<Int> = Some(\"x\");", "E0302");
  CHECK_REJECTS("let a: Option<Int> = 3;", "E0302");
  CHECK_REJECTS("let a: Option<Qubit> = None;", "E0302");
  CHECK_REJECTS("let a: Option<Int> = None;\nprint(a + 1);", "E0302");
  CHECK_REJECTS("print(unwrap(3));", "E0302");
  CHECK_REJECTS("print(is_ok(Some(1)));", "E0302");
  CHECK_REJECTS("let r: Result<Int, String> = Ok(1);\nlet v = try r;", "E0313");                               // not inside a function
  CHECK_REJECTS("def f() -> Int { let r: Result<Int, String> = Ok(1); return try r; }", "E0313");            // f returns no Result
  CHECK_REJECTS("def f() -> Option<Int> { let r: Result<Int, String> = Ok(1); return Some(try r); }", "E0313");
  CHECK_REJECTS("def f() -> Result<Int, Int> { let r: Result<Int, String> = Ok(1); return Ok(try r); }", "E0313");
  CHECK_REJECTS("def f() -> Option<Int> { return Some(try 3); }", "E0313");
  CHECK_REJECTS("let a: Result<Qubit, String> = Err(\"x\");", "E0302");
  CHECK_REJECTS("var m: Map<String, Qubit> = map();", "E0302");
  CHECK_REJECTS("def f(o: Option<Int>) -> Option<Int> { box [duration: 400ns] { let v = try o; } return o; }", "E0313");
}

TEST(checker, integers_of_different_widths_never_mix_by_themselves) {
  CHECK_ACCEPTS("let a: U8 = 255;\nlet b: U8 = a + 1;\nlet c: U32 = u32(a) << 4;\nlet d = int(c) + 1;\nprint(a, b, c, d, a < b, ~a, a & 0x0f);");
  CHECK_ACCEPTS("var flags: U8 = 0;\nflags |= 1 << 3;\nflags &= ~u8(1);\nflags <<= 1;\nlet h: U64 = 0xcbf29ce484222325;\nprint(flags, h * 0x100000001b3);");
  CHECK_ACCEPTS("let i: I16 = -32768;\nlet j: I8 = -(100 + 28);\nprint(i, j, min(i, 3), 18446744073709551615 == u64(-1));");
  CHECK_ACCEPTS("let xs: List<U8> = [1, 2, 255];\nlet data = bytes(\"ab\");\nprint(xs, text(data), slice(data, 0, 1), data[0] + 1);");
  CHECK_REJECTS("let a: U8 = 256;", "E0102");
  CHECK_REJECTS("let a: U8 = -1;", "E0102");
  CHECK_REJECTS("let a: I8 = 128;", "E0102");
  CHECK_REJECTS("let a: I8 = -129;", "E0102");
  CHECK_REJECTS("let xs: List<U8> = [1, 300];", "E0102");
  CHECK_REJECTS("let big = 18446744073709551615;", "E0102");   // an Int is 64 bits with a sign
  CHECK_REJECTS("let a: U8 = 1;\nlet b: U16 = 2;\nprint(a + b);", "E0302");
  CHECK_REJECTS("let a: U8 = 1;\nlet n = 2;\nprint(a + n);", "E0302");
  CHECK_REJECTS("let a: U8 = 1;\nprint(a + 1.5);", "E0302");
  CHECK_REJECTS("let a: U8 = 1;\nlet b: U16 = a;", "E0302");
  CHECK_REJECTS("let a: U8 = 1;\nlet n: Int = a;", "E0302");
  CHECK_REJECTS("let a: U8 = 1;\nprint(a < 2.5);", "E0302");
  CHECK_REJECTS("print(1.5 & 3);", "E0302");
  CHECK_REJECTS("print(1 << 2.0);", "E0302");
  CHECK_REJECTS("print(~1.5);", "E0302");
  CHECK_REJECTS("print(u8(1.5));", "E0302");
  CHECK_REJECTS("print(text(\"ab\"));", "E0302");
  CHECK_REJECTS("let x = 0xZZ;", "E0103");
}

TEST(checker, the_number_functions_take_the_numbers_they_work_on) {
  CHECK_ACCEPTS("let a: U32 = 7;\nlet r: U32 = rotate_left(a, 3);\nlet n: Int = count_ones(a) + leading_zeros(a) + trailing_zeros(-1);\nprint(r, n);");
  CHECK_ACCEPTS("let bits: U64 = float_bits(2.5);\nlet x: Float = float_from_bits(bits) + ldexp(mantissa(3), exponent(3.0));\nprint(x, atan2(1, 2), hypot(1, 2.0), fmod(5, 3), log2(2), log10(10));");
  CHECK_ACCEPTS("let p: Option<Float> = parse_float(\"1.5\");\nlet t: String = str(1.5, 3) + fixed(1.5, 2);\nlet ok: Bool = is_finite(1.5) && !is_nan(2);\nprint(p, t, ok);");
  CHECK_REJECTS("print(count_ones(1.5));", "E0302");
  CHECK_REJECTS("print(leading_zeros(true));", "E0302");
  CHECK_REJECTS("print(rotate_left(3, 1.0));", "E0302");
  CHECK_REJECTS("print(rotate_right(3));", "E0303");
  CHECK_REJECTS("let r: U8 = rotate_left(3, 1);", "E0302");  // an Int turned is an Int
  CHECK_REJECTS("print(float_bits(\"1\"));", "E0302");
  CHECK_REJECTS("print(float_from_bits(3.0));", "E0302");
  CHECK_REJECTS("print(float_from_bits(-1));", "E0102");  // -1 is no U64
  CHECK_REJECTS("print(ldexp(1.0, 2.0));", "E0302");
  CHECK_REJECTS("print(atan2(1.0));", "E0303");
  CHECK_REJECTS("print(str(\"a\", 3));", "E0302");
  CHECK_REJECTS("print(str(1.5, 2.0));", "E0302");
  CHECK_REJECTS("print(fixed(1.5));", "E0303");
  CHECK_REJECTS("print(parse_float(15));", "E0302");
  CHECK_REJECTS("let x: Float = parse_float(\"1\");", "E0302");
}

TEST(checker, shortest_takes_one_number_and_gives_a_string) {
  CHECK_ACCEPTS("let t: String = shortest(1.5) + shortest(3) + shortest(f32(0.1));\nprint(t);");
  CHECK_REJECTS("print(shortest(\"1.5\"));", "E0302");
  CHECK_REJECTS("print(shortest(1.5, 3));", "E0303");
  CHECK_REJECTS("let x: Float = shortest(1.5);", "E0302");
}

TEST(checker, an_f32_works_with_f32_values_and_literals_only) {
  // A literal beside an F32 is an F32; so is each part of an expression of literals.
  CHECK_ACCEPTS("let a: F32 = 0.1;\nlet b: F32 = 2;\nlet c: F32 = a * 2.0 + 1 / 3.0 - b;\nvar d = -c;\nd += 0.5;\nd *= 3;\nprint(a < b, 1.5 > a, d == 0.25, c);");
  CHECK_ACCEPTS("let x: F32 = 2.0;\nlet r: F32 = sqrt(x) + abs(-x) + min(x, 1.0) + max(0.5, x) + pow(x, 3.0) + atan2(x, 1.0) + hypot(x, x) + fmod(x, 1.5);\n"
                "let i: Int = floor(x) + ceil(x) + round(x) + int(x) + exponent(x);\nlet m: F32 = mantissa(x) + ldexp(x, 2) + round(x, 2);\nprint(r, i, m, is_nan(x), is_finite(x), str(x, 3), fixed(x, 2));");
  CHECK_ACCEPTS("let f: F32 = f32(1) + f32(2.5) + f32(true) + f32(u8(3));\nlet g: Float = float(f);\nlet bits: U32 = f32_bits(f);\nlet back: F32 = f32_from_bits(bits);\nprint(g, back);");
  CHECK_ACCEPTS("const HALF: F32 = 0.5;\nstruct S {\n  v: F32,\n}\nlet xs: List<F32> = [1.0, 2, HALF];\nlet o: Option<F32> = Some(1.5);\nvar s = S(1.0);\ns.v += 1.0;\nprint(xs, o, s);");
  CHECK_ACCEPTS("def total<T: Number>(xs: List<T>) -> T {\n  var s: T = 0;\n  for x in xs {\n    s = s + x;\n  }\n  return s;\n}\nlet xs: List<F32> = [1.5, 2.5];\nprint(total(xs));");
  CHECK_ACCEPTS("let b: Bytes = pack(f32(1.5));\nlet back: Result<F32, String> = unpack(b);\nlet f: F64 = 1.5;\nprint(back, f + 1.0);");  // F64 is Float
  // Never mixed with another number by itself.
  CHECK_REJECTS("let a: F32 = 1.0;\nlet x = 2.0;\nprint(a + x);", "E0302");
  CHECK_REJECTS("let a: F32 = 1.0;\nprint(a * 3 + len([1]));", "E0302");
  CHECK_REJECTS("let a: F32 = 1.0;\nlet u: U8 = 2;\nprint(a < u);", "E0302");
  CHECK_REJECTS("let x = 1.5;\nlet a: F32 = x;", "E0302");
  CHECK_REJECTS("let n = 3;\nlet a: F32 = n;", "E0302");
  CHECK_REJECTS("let a: F32 = 1.0;\nlet x: Float = a;", "E0302");
  CHECK_REJECTS("let a: F32 = 1.0;\nprint(a % a);", "E0302");
  CHECK_REJECTS("let a: F32 = 1.0;\nprint(a & a);", "E0302");
  CHECK_REJECTS("let a: F32 = 1.0;\nprint(atan2(a, 1.5 + float(a)));", "E0302");
  CHECK_REJECTS("let a: F32 = 1.0;\nprint(min(a, 2.0 * float(a)));", "E0302");
  CHECK_REJECTS("let a: F32 = 1.0;\nprint(u8(a));", "E0302");
  CHECK_REJECTS("let a: F32 = 1.0;\nprint(count_ones(a));", "E0302");
  CHECK_REJECTS("let a: F32 = 1.0;\nprint(float_bits(a));", "E0302");
  CHECK_REJECTS("print(f32_bits(1.5 * float(2)));", "E0302");
  CHECK_REJECTS("print(f32_from_bits(-1));", "E0102");  // -1 is no U32
  CHECK_REJECTS("print(f32(\"1.5\"));", "E0302");
  // A literal is the nearest F32, which is to be finite.
  CHECK_REJECTS("let a: F32 = 1.0e39;", "E0102");
  CHECK_REJECTS("let a: F32 = -4e38 + 1;", "E0102");
  CHECK_REJECTS("var m: Map<F32, Int> = map();", "E0302");  // not a key, as a Float is not
}

TEST(checker, an_i128_and_a_u128_hold_128_bits_and_never_mix_by_themselves) {
  // A literal beside one is one, up to 39 digits; the operators, the bit functions and the
  // conversions take them as they take the other widths.
  CHECK_ACCEPTS("let a: I128 = 170141183460469231731687303715884105727;\nlet b: I128 = -170141183460469231731687303715884105728;\n"
                "let c: U128 = 340282366920938463463374607431768211455;\nlet d: U128 = 0xffffffffffffffffffffffffffffffff;\n"
                "print(a, b, c, d, a + 1, c * 2, -a, ~c, a < 0, c >> 64, d & 0xff, 1 << 100 == d);");
  CHECK_ACCEPTS("let x: I128 = i128(-5) * i128(3);\nlet y: U128 = u128(u64(7)) << 100;\nlet n: Int = int(x) + count_ones(y) + leading_zeros(y) + trailing_zeros(x);\n"
                "let f: Float = float(y);\nlet r: U128 = rotate_left(y, 3);\nvar z = x;\nz *= 99999999999999999999;\nprint(x, y, n, f, r, min(x, 2), max(y, 1), z, str(y));");
  CHECK_ACCEPTS("var m: Map<U128, String> = map();\nm[1 << 100] = \"far\";\nlet xs: List<I128> = [1, -2, 99999999999999999999999];\n"
                "let b: Bytes = pack(xs);\nlet back: Result<List<I128>, String> = unpack(b);\nprint(m, back);");
  CHECK_ACCEPTS("def f(v: I128) -> String {\n  return match (v) {\n    0 => \"zero\",\n    1 .. 100000000000000000000 => \"some\",\n    _ => \"other\",\n  };\n}\nprint(f(5));");
  CHECK_ACCEPTS("def total<T: Number>(xs: List<T>) -> T {\n  var s: T = 0;\n  for x in xs {\n    s = s + x;\n  }\n  return s;\n}\nlet xs: List<U128> = [1, 2];\nprint(total(xs));");
  CHECK_ACCEPTS("struct Big {\n  v: I128,\n}\nconst ONE: U128 = 1;\nlet b = Big(-1);\nprint(b, ONE, b.v + 1);");
  // Each holds its range, and no more.
  CHECK_REJECTS("let a: I128 = 170141183460469231731687303715884105728;", "E0102");
  CHECK_REJECTS("let a: I128 = -170141183460469231731687303715884105729;", "E0102");
  CHECK_REJECTS("let a: U128 = -1;", "E0102");
  CHECK_REJECTS("let a: U128 = 340282366920938463463374607431768211456;", "E0102");  // above 128 bits: no integer
  CHECK_REJECTS("let a: U128 = 0x1ffffffffffffffffffffffffffffffff;", "E0102");
  CHECK_REJECTS("let x = 18446744073709551616;", "E0102");  // an Int has 64 bits
  CHECK_REJECTS("let a: U64 = 18446744073709551616;", "E0102");
  // Never mixed with another number by itself.
  CHECK_REJECTS("let a: I128 = 1;\nlet n = 2;\nprint(a + n);", "E0302");
  CHECK_REJECTS("let a: I128 = 1;\nlet b: U128 = 1;\nprint(a == b);", "E0302");
  CHECK_REJECTS("let a: I128 = 1;\nlet n: Int = a;", "E0302");
  CHECK_REJECTS("let a: U64 = 1;\nlet b: U128 = a;", "E0302");
  CHECK_REJECTS("let a: I128 = 1;\nprint(a + 1.5);", "E0302");
  CHECK_REJECTS("print(i128(1.5));", "E0302");
  CHECK_REJECTS("struct I128 {\n  v: Int,\n}", "E0305");
}

TEST(checker, a_key_is_made_of_integers_strings_and_bools_all_the_way_down) {
  const std::string decls =
      "struct Cell {\n  row: Int,\n  col: Int,\n}\n"
      "struct Reading {\n  name: String,\n  level: Float,\n}\n"
      "enum Shape {\n  Dot,\n  Square(U8),\n  At(Cell, Bool),\n}\n"
      "enum Event {\n  Seen(Reading),\n  Lost,\n}\n"
      "enum Tree {\n  Leaf(Int),\n  Node(Tree, Tree),\n}\n"
      "struct Pair<A, B> {\n  a: A,\n  b: B,\n}\n";
  CHECK_ACCEPTS(decls + "var a: Map<Cell, Int> = map();\na[Cell(1, 2)] = 3;\nvar b: Map<Shape, String> = map();\nb[At(Cell(0, 0), true)] = \"x\";\n"
                        "var c: Map<Tree, Int> = map();\nvar d: Map<List<String>, Int> = map();\nvar e: Map<Option<Cell>, Int> = map();\n"
                        "var f: Map<Result<Int, String>, Int> = map();\nvar g: Map<Pair<Cell, List<Shape>>, Int> = map();\nvar h: Map<Bytes, Int> = map();\n"
                        "print(a, b, c, d, e, f, g, h);");
  // A struct used as a key before it is declared, and a struct that holds a map keyed by itself.
  CHECK_ACCEPTS("struct Index {\n  by: Map<Spot, Int>,\n}\nstruct Spot {\n  x: Int,\n}\nlet i = Index(map());\nprint(i);");
  CHECK_REJECTS(decls + "var m: Map<Reading, Int> = map();", "E0302");
  CHECK_REJECTS(decls + "var m: Map<Event, Int> = map();", "E0302");
  CHECK_REJECTS(decls + "var m: Map<Pair<Int, Float>, Int> = map();", "E0302");
  CHECK_REJECTS(decls + "var m: Map<Option<Map<Int, Int>>, Int> = map();", "E0302");
  CHECK_REJECTS(decls + "struct Holder {\n  m: Map<Event, Int>,\n}\nlet h = Holder(map());", "E0302");
  // The error names the part that keeps the type from being a key.
  std::vector<Diagnostic> found;
  (void)Engine::check(decls + "var m: Map<Event, Int> = map();\nvar n: Map<List<Float>, Int> = map();\n", found);
  std::string messages;
  std::size_t errors = 0;
  for (const Diagnostic& d : found) {
    messages += d.message + "\n";
    if (d.severity == Diagnostic::Severity::Error) ++errors;
  }
  CHECK_MSG(messages.find("`Event` holds a Float: the field `level` of `Reading`") != std::string::npos, messages);
  CHECK_MSG(messages.find("`List<Float>` holds a Float") != std::string::npos, messages);
  CHECK_MSG(errors == 2, messages);
}

TEST(checker, maps_have_typed_keys_and_values) {
  CHECK_ACCEPTS("var m: Map<String, Int> = map();\nm[\"a\"] = 1;\nm[\"a\"] += 2;\nprint(m[\"a\"], has(m, \"b\"), get(m, \"a\"), keys(m), values(m), len(m));");
  CHECK_ACCEPTS("var m: Map<U32, List<String>> = map();\nm[7] = [];\nappend(m[7], \"x\");\nlet gone = erase(m, 7);\nclear(m);\nprint(gone, m);");
  CHECK_REJECTS("var m: Map<Float, Int> = map();", "E0302");
  CHECK_REJECTS("var m: Map<List<Float>, Int> = map();", "E0302");
  CHECK_REJECTS("var m: Map<String> = map();", "E0201");
  CHECK_REJECTS("var m: Map<String, Int> = map();\nm[1] = 1;", "E0302");
  CHECK_REJECTS("var m: Map<String, Int> = map();\nm[\"a\"] = \"b\";", "E0302");
  CHECK_REJECTS("var m: Map<String, Int> = map();\nprint(m[3]);", "E0302");
  CHECK_REJECTS("var m: Map<String, Int> = map();\nprint(has(m, 3));", "E0302");
  CHECK_REJECTS("let m: Map<String, Int> = map();\nm[\"a\"] = 1;", "E0307");
  CHECK_REJECTS("print(keys([1, 2]));", "E0302");
}

TEST(checker, places_are_changed_where_they_are) {
  CHECK_ACCEPTS("var xs: List<List<Int>> = [[1], [2]];\nxs[0][0] = 5;\nxs[1][0] += 1;\nappend(xs[0], 6);\nlet last = pop(xs[1]);\nprint(xs, last);");
  CHECK_ACCEPTS("var v = [1.0, 2.0];\nv[0] = 3;\nappend(v, 4);\nclear(v);\nprint(v);");
  CHECK_ACCEPTS("var i = 0;\nwhile (true) { i += 1; if (i > 3) { break; } if (i == 2) { continue; } }\nfor k in 0 .. 3 { if (k == 1) { break; } }");
  CHECK_ACCEPTS("var s = \"a\";\ns += \"b\";\nvar f = 1.5;\nf *= 2;\nf += 1;\nprint(s, f);");
  CHECK_REJECTS("let xs = [1, 2];\nxs[0] = 5;", "E0307");
  CHECK_REJECTS("let xs: List<Int> = [1, 2];\nappend(xs, 3);", "E0307");
  CHECK_REJECTS("var xs: List<Int> = [1, 2];\nxs[\"a\"] = 5;", "E0302");
  CHECK_REJECTS("var xs: List<Int> = [1, 2];\nxs[0] = \"a\";", "E0302");
  CHECK_REJECTS("var xs: List<Int> = [1, 2];\nappend(xs, \"a\");", "E0302");
  CHECK_REJECTS("var s = \"abc\";\ns[0] = \"x\";", "E0307");
  CHECK_REJECTS("var n = 3;\nappend(n, 1);", "E0302");
  CHECK_REJECTS("var n = 3;\nn += \"a\";", "E0302");
  CHECK_REJECTS("var n = 3;\nn += 1.5;", "E0302");
  CHECK_REJECTS("var xs: List<Int> = [1];\nlen(xs) = 3;", "E0211");
  CHECK_REJECTS("def f(xs: List<Int>) { append(xs, 1); }", "E0307");
  CHECK_REJECTS("for i in 0 .. 3 { i += 1; }", "E0307");
  CHECK_REJECTS("break;", "E0310");
  CHECK_REJECTS("def f() { continue; }", "E0310");
}

TEST(checker, a_mutating_built_in_stands_alone) {
  CHECK_ACCEPTS("var xs: List<Int> = [1, 2];\nappend(xs, 3);\nlet last = pop(xs);\nvar other = 0;\nother = pop(xs);\nclear(xs);\nprint(last, other);");
  CHECK_ACCEPTS("def take(xs: List<Int>) -> Int { var mine = xs; return pop(mine); }\nprint(take([1, 2]));");
  CHECK_REJECTS("var xs: List<Int> = [1, 2];\nprint(pop(xs));", "E0315");
  CHECK_REJECTS("var xs: List<Int> = [1, 2];\nlet n = pop(xs) + 1;", "E0315");
  CHECK_REJECTS("var xs: List<Int> = [1, 2];\nxs[pop(xs)] = 1;", "E0315");
  CHECK_REJECTS("var xs: List<Int> = [1, 2];\nvar n = 1;\nn += pop(xs);", "E0315");
  CHECK_REJECTS("var m: Map<String, Int> = map();\nif (erase(m, \"a\")) { }", "E0315");
  CHECK_REJECTS("var xs: List<Int> = [1, 2];\nvar ys: List<Int> = [];\nappend(ys, pop(xs));", "E0315");
}

TEST(checker, constants_are_known_everywhere_and_never_change) {
  CHECK_ACCEPTS("const A = B + 1;\nconst B = 2;\ndef f() -> Int { return A * B; }\nprint(f(), A);");
  CHECK_ACCEPTS("const M: U8 = 0xff;\nconst N: U8 = M >> 4;\nconst F: Float = 2;\nconst S = \"s\";\nconst T = true;\n"
                "const W = u32(7) * 3;\nconst D = 40ns;\nconst H = 90deg;\nprint(M, N, F, S, T, W, D, H);");
  CHECK_ACCEPTS("const K = 4;\nactor A { state n: Int = K; on Get() -> Int { return n + K; } }");
  CHECK_ACCEPTS("const K: U64 = 0xcbf29ce484222325;\ndef f(x: U64) -> U64 { return x ^ K; }");
  CHECK_REJECTS("const A = B;\nconst B = A;", "E0317");
  CHECK_REJECTS("def f() -> Int { return 1; }\nconst A = f();", "E0318");
  CHECK_REJECTS("const A: Map<String, Int> = map();", "E0318");
  CHECK_REJECTS("let x = 1;\nconst A = x;", "E0318");
  CHECK_REJECTS("const A: U8 = \"x\";", "E0302");
  CHECK_REJECTS("const A: U8 = 300;", "E0102");
  CHECK_REJECTS("const A = 1;\nconst A = 2;", "E0305");
  CHECK_REJECTS("const A = 1;\ndef A() { }", "E0305");
  CHECK_REJECTS("const A = 1;\nlet A = 2;", "E0305");
  CHECK_REJECTS("const A = 1;\ndef f() { var A = 2; }", "E0305");
  CHECK_REJECTS("const A = 1;\nactor B { state A: Int = 0; }", "E0305");
  CHECK_REJECTS("const A = 1;\nA = 2;", "E0307");
  CHECK_REJECTS("const A = 1;\nA += 2;", "E0307");
  CHECK_REJECTS("const pi = 3;", "E0305");
  CHECK_REJECTS("const A = 1", "E0201");
  CHECK_REJECTS("const A: Int = 1.5;", "E0302");
  // A constant has one type: it does not become another one where it is used.
  CHECK_REJECTS("const A = 1;\nlet b: U8 = A;", "E0302");
}

TEST(checker, a_constant_list_is_built_from_constants_and_never_changes) {
  CHECK_ACCEPTS("const K = 4;\nconst W: U32 = 7;\nconst A: List<U32> = [1, W, 0xffffffff];\nconst R: List<List<Int>> = [[1], [], [K]];\n"
                "const E: List<String> = [];\nconst V = [1, 2.5];\nconst B: List<List<List<Int>>> = [R, [[K * 2]]];\n"
                "def f(i: Int) -> U32 { return A[i]; }\nprint(f(1), R, len(E), V, B);");
  CHECK_ACCEPTS("const A: List<Int> = [1, 2];\nvar xs = A;\nxs[0] = 3;\nxs.append(4);\nfor x in A { print(x); }");
  const std::string decl = "const A: List<Int> = [1, 2];\n";
  CHECK_REJECTS(decl + "A.append(3);", "E0307");
  CHECK_REJECTS(decl + "A[0] = 3;", "E0307");
  CHECK_REJECTS(decl + "A = [3];", "E0307");
  CHECK_REJECTS(decl + "def g(inout xs: List<Int>) { xs.append(1); }\ng(inout A);", "E0307");
  CHECK_REJECTS("def f() -> Int { return 1; }\nconst A = [f()];", "E0318");
  CHECK_REJECTS(decl + "const B = A[0];", "E0318");
  CHECK_REJECTS("const A = [];", "E0318");
  CHECK_REJECTS("const A = [1, \"x\"];", "E0318");
  CHECK_REJECTS("const A: List<U8> = [300];", "E0102");
  // An item that is a constant keeps its type, as a constant does wherever it is used.
  CHECK_REJECTS("const K = 4;\nconst A: List<U8> = [K];", "E0302");
}

TEST(checker, a_map_is_written_with_its_entries) {
  CHECK_ACCEPTS("let m = [\"b\": 2, \"a\": 1];\nlet e: Map<Int, String> = [:];\nlet f: Map<String, Float> = [\"a\": 1, \"b\": 2.5];\n"
                "let w = [\"x\": 1, \"y\": 2.5];\nvar v = [\"k\": [1, 2], \"z\": []];\nv[\"q\"] = [3];\n"
                "print(m[\"a\"], len(e), f, w[\"x\"] / 2.0, v, [1: [2: 3]][1][2]);");
  CHECK_ACCEPTS("def size(m: Map<String, Int>) -> Int { return len(m); }\ndef none() -> Map<String, Int> { return [:]; }\n"
                "print(size([\"a\": 1]), size([:]), len(none()));");
  // A key or a value that only its place can type takes the type of the others: `None`, `[:]`.
  CHECK_ACCEPTS("struct P { x: Int }\nlet s = [P(1): \"a\", P(2): \"b\"];\nlet o = [\"a\": Some(1), \"b\": None];\n"
                "let l = [[\"a\": 1], [:]];\nlet d = [\"a\": [\"x\": 1.5], \"b\": [:]];\nlet k = [None, Some(\"x\")];\nprint(s, o, l, d, k);");
  CHECK_REJECTS("let m = [:];", "E0312");
  CHECK_REJECTS("let m = [\"a\": None];", "E0312");
  CHECK_REJECTS("let m = [\"a\": 1, 2: 3];", "E0302");
  CHECK_REJECTS("let m = [\"a\": 1, \"b\": \"x\"];", "E0302");
  CHECK_REJECTS("let m = [1.5: 1];", "E0302");
  CHECK_REJECTS("let m: Map<String, Int> = [\"a\": \"x\"];", "E0302");
  CHECK_REJECTS("let m: Map<String, Int> = [1: 2];", "E0302");
  CHECK_REJECTS("let q = qreg(2);\nlet m = [\"a\": q[0]];", "E0506");
  CHECK_REJECTS("let m = [\"a\": 1];\nm[\"b\"] = 2;", "E0307");
  CHECK_REJECTS("let m = [\"a\": 1, \"b\"];", "E0201");
  CHECK_REJECTS("let m = [\"a\": 1, \"b\": 2", "E0201");
}

TEST(checker, a_constant_map_is_built_from_constants_and_never_changes) {
  CHECK_ACCEPTS("const PORTS: Map<String, Int> = [\"http\": 80, \"https\": HTTPS];\nconst HTTPS = 443;\n"
                "const NAMES = [1: \"one\", 2: \"two\"];\nconst GROUPS: Map<String, List<Int>> = [\"low\": [1, 2], \"none\": []];\n"
                "const DEPTH = [\"a\": [\"x\": 1.5], \"b\": [:]];\nconst EMPTY: Map<String, Int> = [:];\n"
                "def port(s: String) -> Int { return PORTS[s]; }\nprint(port(\"http\"), NAMES, GROUPS, DEPTH, len(EMPTY), keys(PORTS));");
  CHECK_ACCEPTS("const M = [\"a\": 1];\nvar m = M;\nm[\"b\"] = 2;\nfor k in keys(M) { print(k, M[k]); }");
  const std::string decl = "const M = [\"a\": 1];\n";
  CHECK_REJECTS(decl + "M[\"a\"] = 2;", "E0307");
  CHECK_REJECTS(decl + "M = [\"b\": 2];", "E0307");
  CHECK_REJECTS(decl + "def g(inout m: Map<String, Int>) { m[\"b\"] = 1; }\ng(inout M);", "E0307");
  CHECK_REJECTS("def f() -> Int { return 1; }\nconst M = [\"a\": f()];", "E0318");
  CHECK_REJECTS("struct P { x: Int }\nconst M = [P(1): 2];", "E0318");
  CHECK_REJECTS("const M = [:];", "E0312");
  CHECK_REJECTS("const M: Map<String, U8> = [\"a\": 300];", "E0102");
}

TEST(checker, an_array_holds_a_number_of_items_known_before_the_program_runs) {
  CHECK_ACCEPTS("var a: Array<Int, 3> = [1, 2, 3];\na[1] = 20;\nlet b = [7; 3];\nlet c: Array<Float, 2> = [1, 2.5];\n"
                "let g: Array<Array<Float, 2>, 2> = [[0.0; 2]; 2];\nlet l: List<Int> = a;\nlet p = push(a, 4);\nlet e: Array<Int, 0> = [];\n"
                "print(a == b, len(a), slice(a, 0, 2), l, p, g[1][0], c, e, [0; 0]);");
  CHECK_ACCEPTS("const N = 4;\nconst K: Array<U32, N> = [0; N * 2 - N];\nconst T = [1; N];\n"
                "def total(xs: Array<U32, N>) -> U32 { var s: U32 = 0; for x in xs { s += x; } return s; }\nprint(total(K), T, K[N - 1]);");
  // A generic parameter takes the type of the items; `inout` lends the array itself.
  CHECK_ACCEPTS("def head<T>(xs: Array<T, 3>) -> T { return xs[0]; }\ndef bump(inout xs: Array<Int, 2>) { xs[0] += 1; }\n"
                "struct Cell { hits: Array<Int, 2> }\nvar a = [0; 2];\nbump(inout a);\nvar c = Cell([0; 2]);\nc.hits[1] = 3;\n"
                "let rows: List<Array<Int, 2>> = [[1, 2], [3; 2]];\nprint(head([\"x\", \"y\", \"z\"]), a, c, rows);");
  // A struct or an enum may name a constant declared after it.
  CHECK_ACCEPTS("struct Body { at: Array<Float, DIM> }\nenum Shape { Box(Array<Float, DIM>) }\nconst DIM: U8 = 3;\n"
                "print(Body([0.0; DIM]), Box([1.0; DIM * 2 - 3]));");
  CHECK_REJECTS("struct Body { at: Array<Float, D> }\nconst D = 3.0;", "E0302");
  CHECK_REJECTS("struct Body { at: Array<Float, D> }\nconst D: Float = 3;", "E0302");
  CHECK_REJECTS("struct Body { at: Array<Float, D> }", "E0302");
  CHECK_REJECTS("let a: Array<Int, 3> = [1, 2];", "E0302");
  CHECK_REJECTS("let n = 3;\nlet a = [0; n];", "E0302");
  CHECK_REJECTS("let a = [0; 2.5];", "E0302");
  CHECK_REJECTS("let a = [0; -1];", "E0302");
  CHECK_REJECTS("let a: Array<Int, 70000> = [0; 70000];", "E0302");
  // Its length never changes...
  CHECK_REJECTS("var a = [0; 3];\nappend(a, 1);", "E0302");
  CHECK_REJECTS("var a = [0; 3];\nlet x = pop(a);", "E0302");
  CHECK_REJECTS("var a = [0; 3];\nclear(a);", "E0302");
  CHECK_REJECTS("def grow(inout xs: List<Int>) { append(xs, 1); }\nvar a = [0; 3];\ngrow(inout a);", "E0302");
  // ...so a list, or an array of another length, is not one.
  CHECK_REJECTS("let l: List<Int> = [1, 2];\nlet a: Array<Int, 2> = l;", "E0302");
  CHECK_REJECTS("let a: Array<Int, 2> = [0; 2];\nlet b: Array<Int, 3> = a;", "E0302");
  // An index known before the run is inside it.
  CHECK_REJECTS("let a = [0; 3];\nprint(a[3]);", "E0328");
  CHECK_REJECTS("const N = 2;\nvar a: Array<Int, N> = [0; N];\na[N] = 1;", "E0328");
  CHECK_REJECTS("let q = qubit();\nlet a = [q; 2];", "E0506");
  CHECK_REJECTS("const A = [0; 2];\nA[0] = 1;", "E0307");
  CHECK_REJECTS("let a: Array<Int> = [1];", "E0201");
  CHECK_REJECTS("let a = [0; 3;", "E0201");
}

TEST(checker, a_function_written_in_cpp_takes_and_gives_what_crosses_to_cpp) {
  // tests/native/compiled/extern.conforma calls such functions in a compiled program.
  CHECK_ACCEPTS("extern \"<cmath>\" { def root(x: Float) -> Float = \"std::sqrt\"; }\nprint(root(2.0));");
  CHECK_ACCEPTS(
      "extern \"geo.hpp\", \"geo.cpp\" {\n"
      "  def scale(inout xs: List<Float>, by: Float) = \"geo::scale\";\n"
      "  def count(data: Bytes, b: U8) -> Int;\n"
      "  def flip(xs: Array<I32, 3>) -> Array<I32, 3>;\n"
      "  def wide(x: U128, y: I128, z: F32, w: Vec) -> List<List<String>>;\n"
      "  def log(line: String) with io;\n"
      "}\n"
      "def main() with io {\n"
      "  var xs: List<Float> = [1.0];\n"
      "  scale(inout xs, 2.0);\n"
      "  let f: Fn(Bytes, U8) -> Int = count;\n"
      "  print(f(bytes(\"a\"), 97), flip([1, 2, 3]));\n"
      "  log(\"done\");\n"
      "}");
  // `extern` names a block only in front of a string: elsewhere it is a name.
  CHECK_ACCEPTS("let extern = 1;\nprint(extern);");
  // What C++ has no type for does not cross: an Option, a Map, a struct, a function, a qubit.
  CHECK_REJECTS("extern \"a.hpp\" { def f(x: Option<Int>); }", "E0329");
  CHECK_REJECTS("extern \"a.hpp\" { def f() -> Map<String, Int>; }", "E0329");
  CHECK_REJECTS("struct P { x: Int }\nextern \"a.hpp\" { def f(p: P); }", "E0329");
  CHECK_REJECTS("extern \"a.hpp\" { def f(g: Fn(Int) -> Int) -> Int; }", "E0329");
  CHECK_REJECTS("extern \"a.hpp\" { def f() -> List<Option<Int>>; }", "E0329");
  CHECK_REJECTS("extern \"a.hpp\" { def f(q: Qubit); }", "E0329");
  // The program starts in Conforma.
  CHECK_REJECTS("extern \"a.hpp\" { def main(); }", "E0329");
  // A function written in C++ has the effects it says, as any other.
  CHECK_REJECTS("extern \"a.hpp\" { def log(line: String) with io; }\ndef f() { log(\"x\"); }", "E0401");
  // A header, a C++ file and a C++ name are written as C++ has them.
  CHECK_REJECTS("extern \"\" { def f(); }", "E0216");
  CHECK_REJECTS("extern \"<cmath\" { def f(); }", "E0216");
  CHECK_REJECTS("extern \"a<b>.hpp\" { def f(); }", "E0216");
  CHECK_REJECTS("extern \"a.hpp\", \"\" { def f(); }", "E0216");
  CHECK_REJECTS("extern \"a.hpp\" { def f() = \"a b\"; }", "E0216");
  CHECK_REJECTS("extern \"a.hpp\" { def f() = \"geo::\"; }", "E0216");
  CHECK_REJECTS("extern \"a.hpp\" { def f() = \"9lives\"; }", "E0216");
  // A function written in C++ is plain, its body is in C++, and the block declares one.
  CHECK_REJECTS("extern \"a.hpp\" { def T.f(); }", "E0216");
  CHECK_REJECTS("extern \"a.hpp\" { def f<T>(x: T); }", "E0216");
  CHECK_REJECTS("extern \"a.hpp\" { def f() { } }", "E0216");
  CHECK_REJECTS("extern \"a.hpp\" { }", "E0216");
  CHECK_REJECTS("extern \"a.hpp\" { def f(); ", "E0203");
  CHECK_REJECTS("extern \"a.hpp\" { def f() = geo; }", "E0201");
}

TEST(checker, an_exported_function_takes_and_gives_what_crosses_to_c_and_javascript) {
  // tests/native/exported/exported.conforma is called from C and from JavaScript.
  CHECK_ACCEPTS("export def add(a: Int, b: Int) -> Int { return a + b; }");
  CHECK_ACCEPTS(
      "export def f(a: Bool, b: String, c: Bytes, d: List<F32>, e: Vec, g: U64, h: I8, i: List<U16>, j: Float) -> String {\n"
      "  return b;\n}\n"
      "export def g(xs: List<Int>) -> List<Float> { return [1.0]; }\n"
      "export def h() -> Bytes { return bytes(\"x\"); }\n"
      "export def note(line: String) { print(line); }\n"
      "export def read_it(path: String) -> Int with io { return 0; }\n"
      "def main() { print(add(1, 2)); }\n"
      "export def add(a: Int, b: Int) -> Int { return a + b; }");
  // `export` stands for exporting only in front of `def`: elsewhere it is a name.
  CHECK_ACCEPTS("let export = 1;\nprint(export);");
  // What C has no type for does not cross: an Option, a Map, a struct, a list of strings or
  // of lists, an array, a 128-bit number, a function, a qubit.
  CHECK_REJECTS("export def f(x: Option<Int>) { }", "E0330");
  CHECK_REJECTS("export def f() -> Map<String, Int> { return [:]; }", "E0330");
  CHECK_REJECTS("struct P { x: Int }\nexport def f(p: P) { }", "E0330");
  CHECK_REJECTS("export def f(xs: List<String>) { }", "E0330");
  CHECK_REJECTS("export def f(xs: List<Bool>) { }", "E0330");
  CHECK_REJECTS("export def f() -> List<List<Int>> { return []; }", "E0330");
  CHECK_REJECTS("export def f(xs: Array<Int, 3>) { }", "E0330");
  CHECK_REJECTS("export def f(x: U128) { }", "E0330");
  CHECK_REJECTS("export def f(g: Fn(Int) -> Int) { }", "E0330");
  CHECK_REJECTS("export def f<T>(x: T) { }", "E0330");
  CHECK_REJECTS("export def f(q: Qubit) { }", "E0330");
  // C and JavaScript hand over copies.
  CHECK_REJECTS("export def f(inout xs: List<Int>) { }", "E0330");
  // The program starts at `main`; a function of a type is called through a plain one.
  CHECK_REJECTS("export def main() { }", "E0330");
  CHECK_REJECTS("struct P { x: Int }\nexport def P.f(p: P) -> Int { return p.x; }", "E0330");
  // The name is the C name: not a word of C or C++, not the runtime's.
  CHECK_REJECTS("export def double(x: Int) -> Int { return 2 * x; }", "E0330");
  CHECK_REJECTS("export def free(x: Int) { }", "E0330");
  CHECK_REJECTS("export def conforma_mine() { }", "E0330");
  // An exported function has the effects it says, as any other.
  CHECK_REJECTS("export def f(path: String) { let s = open(path); }", "E0401");
}

TEST(checker, a_program_with_main_starts_there) {
  CHECK_ACCEPTS("def main() { print(1); }");
  CHECK_ACCEPTS("def main() -> Int { return 3; }");
  CHECK_ACCEPTS("def main(args: List<String>) -> Result<Unit, String> { if (len(args) == 0) { return Err(\"none\"); } return Ok(); }");
  CHECK_ACCEPTS("const N = 2;\nstruct P { x: Int }\ndef helper() -> Int { return N; }\ndef main() -> Int { return helper(); }");
  CHECK_REJECTS("def main() -> Int { return 0; }\nprint(1);", "E0319");
  CHECK_REJECTS("def main(n: Int) { }", "E0319");
  CHECK_REJECTS("def main(a: List<String>, b: Int) { }", "E0319");
  CHECK_REJECTS("def main() -> String { return \"x\"; }", "E0319");
  CHECK_REJECTS("def main() -> Result<Int, String> { return Ok(1); }", "E0319");
  // `main` declares its effects like any other function.
  CHECK_REJECTS("def main() { let f = stdin(); }", "E0401");
}

TEST(checker, a_result_is_never_dropped_without_a_word) {
  const std::string f = "def f() -> Result<Int, String> { return Ok(1); }\n";
  CHECK_REJECTS(f + "f();", "E0316");
  CHECK_REJECTS(f + "def g() { f(); }", "E0316");
  CHECK_ACCEPTS(f + "let _ = f();\nlet _ = f();");
  CHECK_ACCEPTS(f + "def g() -> Result<Unit, String> { let n = try f(); let _ = n; return Ok(); }");
  CHECK_ACCEPTS(f + "print(unwrap(f()));\nmatch (f()) { Ok(n) => { print(n); } Err(e) => { print(e); } }");
  CHECK_ACCEPTS("def w() -> Result<Unit, String> { return Ok(); }\ndef g() -> Result<Unit, String> { try w(); unwrap(w()); return Ok(); }");
  // An Option is not an error: it may be left alone.
  CHECK_ACCEPTS("var m: Map<String, Int> = map();\nerase(m, \"a\");");
}

TEST(checker, files_need_the_io_effect_and_stay_where_they_are_opened) {
  CHECK_ACCEPTS("def size(path: String) -> Result<Int, String> with io {\n  let f = try open(path);\n  var n = 0;\n"
                "  while (true) { let chunk = try read(f, 4096); if (len(chunk) == 0) { break; } n += len(chunk); }\n"
                "  try close(f);\n  return Ok(n);\n}");
  CHECK_ACCEPTS("def f(out: File, data: Bytes) -> Result<Unit, String> with io { try write(out, data); try write(out, \"text\"); "
                "try flush(out); return Ok(); }");
  CHECK_ACCEPTS("def f(x: File) -> Result<Int, String> with io { try seek(x, 10); return position(x); }");
  CHECK_ACCEPTS("def f() -> Result<Option<String>, String> with io { return read_line(stdin()); }");
  CHECK_ACCEPTS("let fs: List<File> = [stdin()];\nprint(len(fs), len(args()));");
  CHECK_REJECTS("def f() { let f = open(\"x\"); }", "E0401");
  CHECK_REJECTS("def f() with actor_io { let f = stdin(); }", "E0401");
  CHECK_REJECTS("actor A { on Go() { let r = create(\"x\"); } }", "E0401");
  CHECK_ACCEPTS("actor A { on Go() -> Int with actor_io, io { match (create(\"x\")) { Ok(f) => { let _ = close(f); return 1; } "
                "Err(e) => { return len(e); } } } }");
  CHECK_REJECTS("struct S { f: File }", "E0314");
  CHECK_REJECTS("actor A { state f: Int = 0; on Take(f: File) { } }", "E0703");
  CHECK_REJECTS("let x: Option<File> = None;", "E0302");
  CHECK_REJECTS("let m: Map<String, File> = map();", "E0302");
  CHECK_REJECTS("def f() with io { let r = read(stdin(), \"a\"); }", "E0302");
  CHECK_REJECTS("def f(x: File) with io { let r = write(x, 3); }", "E0302");
  CHECK_REJECTS("def f(x: File) with io { let r = read(3, 3); }", "E0302");
  CHECK_REJECTS("def f(x: File) with io { close(x); }", "E0316");
  CHECK_REJECTS("def f() with ioo { }", "E0205");
  // What a store on disk needs: forcing a file to the device, a new name in one step, looking and removing.
  CHECK_ACCEPTS("def put(path: String, data: Bytes) -> Result<Int, String> with io {\n  let f = try create(path + \".part\");\n"
                "  try write(f, data);\n  try sync(f);\n  try close(f);\n  try rename_file(path + \".part\", path);\n"
                "  if (!file_exists(path)) { return Err(\"gone\"); }\n  let n = try file_size(path);\n  try remove_file(path);\n  return Ok(n);\n}");
  CHECK_REJECTS("def f() -> Bool { return file_exists(\"x\"); }", "E0401");
  CHECK_REJECTS("def f() { let r = remove_file(\"x\"); }", "E0401");
  CHECK_REJECTS("def f() with io { rename_file(\"a\", \"b\"); }", "E0316");
  CHECK_REJECTS("def f() with io { let r = rename_file(\"a\"); }", "E0303");
  CHECK_REJECTS("def f() with io { let n: Int = file_size(\"a\"); }", "E0302");
  CHECK_REJECTS("def f(x: File) with io { let r = sync(3); }", "E0302");
  // Directories, the environment and random bytes are the operating system's, as files are.
  CHECK_ACCEPTS("def keep(root: String) -> Result<List<String>, String> with io {\n  try make_dir(root + \"/a/b\");\n"
                "  let names: List<String> = try list_dir(root);\n  let ms: Int = try modified_ms(root);\n"
                "  if (is_dir(root + \"/a/b\")) { try remove_dir(root + \"/a/b\"); }\n"
                "  let home: Option<String> = env(\"HOME\");\n  let key: Bytes = random_bytes(32);\n  return Ok(names);\n}");
  CHECK_REJECTS("def f() -> Bool { return is_dir(\"x\"); }", "E0401");
  CHECK_REJECTS("def f() -> Option<String> { return env(\"HOME\"); }", "E0401");
  CHECK_REJECTS("def f() -> Bytes { return random_bytes(16); }", "E0401");
  CHECK_REJECTS("def f() { let r = list_dir(\".\"); }", "E0401");
  CHECK_REJECTS("def f() with io { make_dir(\"a\"); }", "E0316");
  CHECK_REJECTS("def f() with io { remove_dir(\"a\"); }", "E0316");
  CHECK_REJECTS("def f() with io { let r = list_dir(3); }", "E0302");
  CHECK_REJECTS("def f() with io { let r = env(); }", "E0303");
  CHECK_REJECTS("def f() with io { let r = random_bytes(\"16\"); }", "E0302");
  CHECK_REJECTS("def f() with io { let n: Int = modified_ms(\"a\"); }", "E0302");
}

TEST(checker, packed_records_take_their_type_from_where_they_go) {
  const std::string decls = "struct Fact { subject: String, weight: Int }\nenum Shape { Circle(Float), Empty }\n";
  CHECK_ACCEPTS(decls + "let data = pack(Fact(\"a\", 1));\nlet back: Result<Fact, String> = unpack(data);\nprint(len(data), back);");
  CHECK_ACCEPTS(decls + "def read(data: Bytes) -> Result<Fact, String> { return unpack(data); }");
  CHECK_ACCEPTS(decls + "def weight(data: Bytes) -> Result<Int, String> { let f: Fact = try unpack(data); return Ok(f.weight); }");
  CHECK_ACCEPTS(decls + "def shapes(data: Bytes) -> Result<Int, String> { let all: Map<String, List<Shape>> = try unpack(data); return Ok(len(all)); }");
  CHECK_ACCEPTS(decls + "def show(r: Result<Shape, String>) { print(r); }\nshow(unpack(pack(Empty)));");
  CHECK_ACCEPTS("let a = pack(3);\nlet b = pack([1.5, 2.5]);\nlet c = pack(Some(\"x\"));\nlet d = pack(bytes(\"raw\"));\nprint(a == b, c == d);");
  // pack is pure: it needs no effect.
  CHECK_ACCEPTS(decls + "def size(f: Fact) -> Int { return len(pack(f)); }");
  // Without a place that names the type, the bytes could be anything.
  CHECK_REJECTS("let data = pack(3);\nlet back = unpack(data);", "E0312");
  CHECK_REJECTS(decls + "def weight(data: Bytes) -> Result<Int, String> { let f = try unpack(data); return Ok(1); }", "E0312");
  CHECK_REJECTS("let data = pack(3);\nmatch (unpack(data)) { Ok(n) => { } Err(e) => { } }", "E0312");
  // The error is a sentence; the bytes are Bytes; what has no packed form is refused.
  CHECK_REJECTS("let back: Result<Int, Int> = unpack(pack(3));", "E0302");
  CHECK_REJECTS("let back: Result<Int, String> = unpack(\"text\");", "E0302");
  CHECK_REJECTS("let back: Result<Int, String> = unpack(pack(3), 1);", "E0303");
  CHECK_REJECTS("let back: Result<File, String> = unpack(pack(3));", "E0302");
  CHECK_REJECTS("def f() with io { let data = pack(stdin()); }", "E0302");
  CHECK_REJECTS("space Words { dim: 3 }\nlet data = pack(point(Words, [1.0, 0.0, 0.0]));", "E0302");
  CHECK_REJECTS("let data = pack(90deg);", "E0302");
  CHECK_REJECTS("let data = pack();", "E0303");
}

TEST(checker, a_function_of_a_type_is_called_on_a_value) {
  const std::string decls =
      "struct Tally { count: Int, names: List<String> }\n"
      "def Tally.new() -> Tally { return Tally(0, []); }\n"
      "def Tally.note(inout t: Tally, name: String) { t.count += 1; append(t.names, name); }\n"
      "def Tally.total(t: Tally) -> Int { return t.count; }\n"
      "def bump(inout n: Int, by: Int) { n += by; }\n"
      "def Int.half(n: Int) -> Int { return n >> 1; }\n";
  CHECK_ACCEPTS(decls + "var t = Tally.new();\nt.note(\"a\");\nprint(t.total(), t.total().half(), t.names.len());");
  // The value in front is the first argument: a function or a built-in of that name serves any type,
  // and an `inout` first parameter takes the value in front as it is.
  CHECK_ACCEPTS(decls + "var n = 1;\nn.bump(2);\nvar xs: List<Int> = [];\nxs.append(n);\nprint(xs.len(), \"abc\".len(), 9.half());");
  CHECK_ACCEPTS(decls + "var all: Map<String, Tally> = map();\nall[\"x\"] = Tally.new();\nall[\"x\"].note(\"a\");\nprint(all.has(\"x\"));");
  // The spelling with the type in front is the same call.
  CHECK_ACCEPTS(decls + "var t = Tally.new();\nTally.note(inout t, \"a\");\nprint(Tally.total(t), Int.half(8));");
  // A variable named like a built-in type is a value: its own type decides.
  CHECK_ACCEPTS(decls + "let Float = 8;\nprint(Float.half());");
  // The type's own function comes before a built-in of the same name.
  CHECK_ACCEPTS(decls + "def Tally.len(t: Tally) -> String { return \"many\"; }\nlet t = Tally.new();\nlet s: String = t.len();\nlet n: Int = t.names.len();");
  // Effects are those of the function called.
  CHECK_REJECTS(decls + "def Tally.save(t: Tally) with io { }\ndef f(t: Tally) { t.save(); }", "E0401");
  CHECK_ACCEPTS(decls + "def Tally.save(t: Tally) with io { }\ndef f(t: Tally) with io { t.save(); }");
  // What changes the value in front needs a variable that can be changed, and stands on its own.
  CHECK_REJECTS(decls + "let t = Tally.new();\nt.note(\"a\");", "E0307");
  CHECK_REJECTS(decls + "Tally.new().note(\"a\");", "E0307");
  CHECK_REJECTS(decls + "var t = Tally.new();\nprint(t.note(\"a\"));", "E0320");
  CHECK_REJECTS(decls + "def Tally.take(inout t: Tally, other: Tally) { }\nvar t = Tally.new();\nt.take(t);", "E0320");
  // A name that nothing answers to.
  CHECK_REJECTS(decls + "var t = Tally.new();\nt.drop();", "E0300");
  CHECK_REJECTS(decls + "let t = Tally.missing();", "E0300");
  CHECK_REJECTS(decls + "let n = 3;\nprint(n.total());", "E0300");
  // Arguments are checked as in any call.
  CHECK_REJECTS(decls + "var t = Tally.new();\nt.note(3);", "E0302");
  CHECK_REJECTS(decls + "var t = Tally.new();\nt.note();", "E0303");
  CHECK_REJECTS(decls + "var t = Tally.new();\nprint(t.new());", "E0303");
  CHECK_REJECTS(decls + "var t = Tally.new();\nprint(t.total(1));", "E0303");
  {
    // One error for one mistake: the `inout` the checker put in front is not reported on top.
    const std::vector<std::string> found = codes(decls + "var t = Tally.new();\nt.note();");
    CHECK_MSG(found.size() == 1, "found: " << join(found));
  }
  // A function is declared on a struct, an enum or a simple built-in type, once.
  CHECK_ACCEPTS("enum Shape { Dot, Line(Float) }\ndef Shape.len(s: Shape) -> Float { return 0; }\ndef Bytes.first(b: Bytes) -> U8 { return b[0]; }\nprint(Dot.len());");
  CHECK_REJECTS("def Nothing.f() { }", "E0321");
  CHECK_REJECTS("def List.f() { }", "E0321");
  CHECK_REJECTS("def I64.f(n: Int) { }", "E0321");
  CHECK_REJECTS(decls + "def Tally.total(t: Tally) -> Int { return 0; }", "E0305");
}

TEST(checker, a_function_with_type_parameters_is_made_for_the_types_it_is_used_with) {
  const std::string decls =
      "def first<T>(xs: List<T>) -> Option<T> { if (len(xs) == 0) { return None; } return Some(xs[0]); }\n"
      "def largest<T: Ordered>(xs: List<T>, least: T) -> T { var best = least; for x in xs { if (x > best) { best = x; } } return best; }\n"
      "def get_or<K, V>(m: Map<K, V>, key: K, otherwise: V) -> V { if (has(m, key)) { return m[key]; } return otherwise; }\n"
      "def swap<T>(inout a: T, inout b: T) { let kept = a; a = b; b = kept; }\n";
  CHECK_ACCEPTS(decls + "let xs: List<Int> = [1, 2];\nlet a: Option<Int> = first(xs);\nlet b: Option<String> = first([\"x\"]);");
  // The first argument that names a type decides it; a bare number takes the type that is known.
  CHECK_ACCEPTS(decls + "let raw: Bytes = bytes(\"ab\");\nlet top: U8 = largest(raw, 0);\nlet f: Float = largest([1.5, 2.5], 0);\nlet n: Int = largest([], 3);");
  CHECK_ACCEPTS(decls + "var m: Map<String, Int> = map();\nlet n: Int = get_or(m, \"a\", 0);\nlet k: Int = m.get_or(\"b\", 1);");
  CHECK_ACCEPTS(decls + "var a = 1;\nvar b = 2;\nswap(inout a, inout b);\na.swap(inout b);");
  // One generic function may call another, or itself.
  CHECK_ACCEPTS(decls + "def top<T: Ordered>(xs: List<T>, least: T) -> Option<T> { return first([largest(xs, least)]); }\nlet t: Option<String> = top([\"a\"], \"\");");
  CHECK_ACCEPTS("def depth<T>(xs: List<T>, n: Int) -> Int { if (n == 0) { return 0; } return 1 + depth(xs, n - 1); }\nprint(depth([\"a\"], 3));");
  // A function of a type with a type parameter.
  CHECK_ACCEPTS("struct Box { n: Int }\ndef Box.pick<T>(b: Box, low: T, high: T) -> T { if (b.n > 0) { return high; } return low; }\n"
                "let b = Box(1);\nlet s: String = b.pick(\"l\", \"h\");\nlet f: Float = Box.pick(b, 1.5, 2.5);");
  // The arguments must say what every name stands for.
  CHECK_REJECTS(decls + "let a = first([]);", "E0322");
  CHECK_REJECTS("def empty<T>() -> List<T> { return []; }\nlet xs = empty();", "E0322");
  // A name only the result uses is told by the place the result goes to; an argument that names it comes first.
  CHECK_ACCEPTS("def empty<T>() -> List<T> { return []; }\nlet xs: List<Int> = empty();\ndef f() -> List<String> { return empty(); }");
  CHECK_REJECTS("def one<T>(x: T) -> List<T> { return [x]; }\nlet xs: List<String> = one(1);", "E0302");
  // After the types are told, the call is checked like any other.
  CHECK_REJECTS(decls + "let xs: List<Int> = [1];\nlet n = largest(xs, \"a\");", "E0302");
  CHECK_REJECTS(decls + "let xs: List<Int> = [1];\nlet s: String = largest(xs, 0);", "E0302");
  CHECK_REJECTS(decls + "let xs: List<Int> = [1];\nlet n = largest(xs);", "E0303");
  CHECK_REJECTS(decls + "var a = 1;\nvar b = \"x\";\nswap(inout a, inout b);", "E0302");
  CHECK_REJECTS(decls + "var a = 1;\nlet b = 2;\nswap(inout a, inout b);", "E0307");
  // A use with a type that lacks what a name asks for is an error at the call.
  CHECK_REJECTS(decls + "struct P { n: Int }\nlet best = largest([P(1)], P(0));", "E0324");
  CHECK_ACCEPTS(decls + "struct P { n: Int }\nlet p: Option<P> = first([P(1)]);");
  {
    // One report for one mistake in the body, however many types the function is used with.
    const std::vector<std::string> found = codes("def bad<T>(x: T) -> T { return nope; }\nlet a = bad(1);\nlet b = bad(\"s\");\nlet c = bad(2);");
    CHECK_MSG(found.size() == 1 && found[0] == "E0300", "found: " << join(found));
  }
  // A map's key must be a type that can be one, also when a name stands for it.
  CHECK_REJECTS("def index<K>(keys: List<K>) -> Map<K, Int> { var m: Map<K, Int> = map(); return m; }\nlet m = index([1.5]);", "E0302");
  // Names: a type parameter is not the name of a type; a generic function is declared once; `main` is not one.
  CHECK_REJECTS("def f<Int>(x: Int) -> Int { return x; }", "E0305");
  CHECK_REJECTS("def f<T, T>(x: T) -> T { return x; }", "E0305");
  CHECK_REJECTS(decls + "def first(n: Int) -> Int { return n; }", "E0305");
  CHECK_REJECTS("def main<T>() { }", "E0319");
  // A function that would need a new type at every call of itself is stopped.
  CHECK_REJECTS("def deeper<T>(x: T, n: Int) -> Int { if (n == 0) { return 0; } return deeper([x], n - 1); }\nprint(deeper(1, 3));", "E0322");
}

TEST(checker, a_struct_or_an_enum_with_type_parameters_is_made_for_the_types_it_is_used_with) {
  const std::string decls =
      "struct Pair<A, B> { first: A, second: B }\n"
      "enum Tree<T> { Leaf, Node(Tree<T>, T, Tree<T>) }\n"
      "struct Fact { x: Int }\n";
  // The values tell which one is built; so does the place the value goes to.
  CHECK_ACCEPTS(decls + "let p = Pair(1, \"a\");\nlet q: Pair<String, Int> = Pair(p.second, p.first);\nlet r = Pair(first: 1.5, second: [p]);");
  CHECK_ACCEPTS(decls + "let p: Pair<Float, List<Int>> = Pair(2, []);\nlet o: Pair<Option<Int>, U8> = Pair(None, 7);");
  CHECK_ACCEPTS(decls + "let t: Tree<Int> = Leaf;\nlet u = Node(t, 1, Leaf);\nlet same: Bool = u == Node(Leaf, 1, Leaf) && Leaf == t;");
  CHECK_ACCEPTS(decls + "var t: Tree<String> = Leaf;\nt = Node(Leaf, \"a\", t);\nlet xs: List<Tree<String>> = [Leaf, t];\nlet o: Option<Tree<Int>> = Some(Leaf);");
  // Inside other types, as a field, an item and a map's value.
  CHECK_ACCEPTS(decls + "struct Named { at: Pair<Int, Int>, kin: Tree<String> }\nlet n = Named(Pair(0, 0), Leaf);\n"
                        "var m: Map<String, Pair<Int, Float>> = map();\nm[\"a\"] = Pair(1, 2);\nlet f: Float = m[\"a\"].second + n.at.first;");
  CHECK_ACCEPTS(decls + "let deep: Pair<Pair<Int, Int>, Tree<Pair<String, Bool>>> = Pair(Pair(1, 2), Node(Leaf, Pair(\"a\", true), Leaf));");
  // Functions with type parameters read the types out of one, and build one.
  CHECK_ACCEPTS(decls + "def swap<A, B>(p: Pair<A, B>) -> Pair<B, A> { return Pair(p.second, p.first); }\n"
                        "let s: Pair<String, Int> = swap(Pair(1, \"a\"));\nlet n: Int = swap(s).first;");
  CHECK_ACCEPTS(decls + "def Tree.size<T>(t: Tree<T>) -> Int { match (t) { Leaf => { return 0; } Node(l, v, r) => { return l.size() + 1 + r.size(); } } }\n"
                        "let t: Tree<Int> = Node(Leaf, 4, Leaf);\nlet n: Int = t.size() + Tree.size(t);");
  CHECK_ACCEPTS(decls + "def Tree.empty<T>() -> Tree<T> { return Leaf; }\nlet t: Tree<Int> = Tree.empty();\n"
                        "def Pair.put<A, B>(inout p: Pair<A, B>, b: B) { p.second = b; }\nvar p = Pair(1, \"a\");\np.put(\"b\");");
  // A pattern that is never used is read, not checked.
  CHECK_ACCEPTS("struct Unused<T> { x: Nope, y: T }");
  // Nothing says which one.
  CHECK_REJECTS(decls + "let t = Leaf;", "E0322");
  CHECK_REJECTS(decls + "let p = Pair(None, 1);", "E0322");
  CHECK_REJECTS(decls + "print(Leaf);", "E0322");
  // The types it is used with: as many as it names, each one that a struct can hold.
  CHECK_REJECTS(decls + "let p: Pair<Int> = Pair(1, 2);", "E0302");
  CHECK_REJECTS(decls + "def f(t: Tree) { }", "E0302");
  CHECK_REJECTS(decls + "let f: Fact<Int> = Fact(1);", "E0302");
  CHECK_REJECTS(decls + "def f(p: Pair<Int, Qubit>) { }", "E0302");
  CHECK_REJECTS(decls + "def f(p: Pair<Int, Nope>) { }", "E0300");
  // Once the types are known, a value is checked like that of any struct or enum.
  CHECK_REJECTS(decls + "let p: Pair<Int, String> = Pair(\"a\", 1);", "E0302");
  CHECK_REJECTS(decls + "let t: Tree<String> = Node(Leaf, 1, Leaf);", "E0302");
  CHECK_REJECTS(decls + "let a: Tree<Int> = Leaf;\nlet b: Tree<String> = a;", "E0302");
  CHECK_REJECTS(decls + "let p = Pair(1);", "E0303");
  CHECK_REJECTS(decls + "let n = Node;", "E0303");
  CHECK_REJECTS(decls + "let t: Tree<Int> = Node(left: Leaf, 1, Leaf);", "E0303");
  CHECK_REJECTS(decls + "let p = Pair(second: 1, first: 2);", "E0303");
  CHECK_REJECTS(decls + "let p = Pair(1, 2);\nlet n = p.third;", "E0304");
  CHECK_REJECTS(decls + "let t: Tree<Int> = Leaf;\nmatch (t) { Leaf => { } Branch(a) => { } }", "E0311");
  CHECK_REJECTS(decls + "let t: Tree<Int> = Leaf;\nmatch (t) { Leaf => { } }", "E0311");
  // Names: declared once, and a name that stands for a type is not the name of one.
  CHECK_REJECTS(decls + "struct Pair<A> { only: A }", "E0305");
  CHECK_REJECTS(decls + "enum Other { Leaf }", "E0305");
  CHECK_REJECTS(decls + "def Pair(n: Int) -> Int { return n; }", "E0305");
  CHECK_REJECTS(decls + "let Pair = 3;", "E0305");
  CHECK_REJECTS("struct Two<A, A> { x: A }", "E0305");
  CHECK_REJECTS("struct P<Int> { x: Int }", "E0305");
  CHECK_REJECTS(decls + "enum E<Fact> { One(Fact) }", "E0305");
  CHECK_REJECTS("struct Hollow<T> { }", "E0314");
  // A value that would never end, and a type that would never be finished.
  CHECK_REJECTS("struct Loop<T> { next: Loop<T>, v: T }\nlet x: Option<Loop<Int>> = None;", "E0314");
  CHECK_ACCEPTS("struct Chain<T> { next: Option<Chain<T>>, v: T }\nlet x = Chain(None, 1);\nlet y = Chain(Some(x), 2);");
  CHECK_REJECTS("enum Grow<T> { End, More(Grow<List<T>>) }\nlet g: Grow<Int> = End;", "E0322");
  {
    // One report for one mistake in a pattern, however many types it is used with.
    const std::vector<std::string> found =
        codes("struct Bad<T> { x: Nope, y: T }\nlet a: Option<Bad<Int>> = None;\nlet b: Option<Bad<String>> = None;");
    CHECK_MSG(found.size() == 1 && found[0] == "E0300", "found: " << join(found));
  }
  {
    // Between the chunks of a session, what was made stays made.
    Checker checker;
    std::vector<Diagnostic> diagnostics;
    const auto first = parse(decls + "let p = Pair(1, \"a\");\nvar t: Tree<Int> = Leaf;", diagnostics);
    CHECK(checker.check(*first, diagnostics));
    const auto second = parse("t = Node(t, p.first, Leaf);\nlet q: Pair<Int, String> = p;\nprint(q, t);", diagnostics);
    CHECK(checker.check(*second, diagnostics));
    CHECK_MSG(diagnostics.empty(), "found " << diagnostics.size() << " report(s)");
  }
}

TEST(checker, a_function_is_handed_to_a_function) {
  const std::string decls =
      "def collect<T, U>(xs: List<T>, f: Fn(T) -> U) -> List<U> { var out: List<U> = []; for x in xs { out.append(f(x)); } return out; }\n"
      "def keep<T>(xs: List<T>, test: Fn(T) -> Bool) -> List<T> { var out: List<T> = []; for x in xs { if (test(x)) { out.append(x); } } return out; }\n"
      "def fold<T, A>(xs: List<T>, start: A, step: Fn(A, T) -> A) -> A { var acc = start; for x in xs { acc = step(acc, x); } return acc; }\n"
      "def each<T>(xs: List<T>, f: Fn(T)) { for x in xs { f(x); } }\n"
      "def twice(n: Int, f: Fn(Int) -> Int) -> Int { return f(f(n)); }\n"
      "def double(n: Int) -> Int { return n * 2; }\n"
      "def even(n: Int) -> Bool { return n % 2 == 0; }\n"
      "let ints: List<Int> = [1, 2, 3];\n";
  // The name of a function, or a `fn` written in place; what the function gives tells the open types.
  CHECK_ACCEPTS(decls + "let a: List<Int> = collect(ints, double);\nlet b: List<String> = ints.collect(fn(n) => n.str());\nlet c: List<Int> = keep(ints, even);");
  CHECK_ACCEPTS(decls + "let n: Int = fold(ints, 0, fn(sum, n) => sum + n);\nlet s: String = fold(ints, \"\", fn(text: String, n: Int) -> String { return text + n.str(); });");
  CHECK_ACCEPTS(decls + "print(twice(3, double), twice(3, fn(n) => n + 1));");
  // A `fn` reads the variables around it.
  CHECK_ACCEPTS(decls + "let limit = 2;\nlet tail = \"!\";\nprint(keep(ints, fn(n) => n > limit), collect(ints, fn(n) => n.str() + tail), twice(1, fn(n) => n + limit));");
  // A function handed in is handed on; a function of a type is named with its type.
  CHECK_ACCEPTS(decls + "def count<T>(xs: List<T>, test: Fn(T) -> Bool) -> Int { return len(keep(xs, test)); }\nlet limit = 1;\nprint(count(ints, even), count(ints, fn(n) => n > limit));");
  CHECK_ACCEPTS(decls + "struct P { n: Int }\ndef P.size(p: P) -> Int { return p.n; }\nlet sizes: List<Int> = collect([P(1), P(2)], P.size);");
  // What the function handed in may do, the function made for it may do - and its caller must be allowed it.
  CHECK_ACCEPTS(decls + "def show(n: Int) with io { let done = write(stdout(), n.str()); }\ndef all(xs: List<Int>) with io { each(xs, show); each(xs, fn(n) => show(n + 1)); }");
  CHECK_REJECTS(decls + "def show(n: Int) with io { let done = write(stdout(), n.str()); }\ndef all(xs: List<Int>) { each(xs, show); }", "E0401");
  // The function must be what the parameter says.
  CHECK_REJECTS(decls + "let a = keep(ints, double);", "E0302");
  CHECK_REJECTS(decls + "let a = twice(1, even);", "E0302");
  CHECK_REJECTS(decls + "let a = twice(1, fn(a, b) => a + b);", "E0303");
  CHECK_REJECTS(decls + "def two(a: Int, b: Int) -> Int { return a + b; }\nlet a = twice(1, two);", "E0303");
  CHECK_REJECTS(decls + "let a = twice(1, fn(n) => n > 0);", "E0309");
  CHECK_REJECTS(decls + "let a = twice(1, 5);", "E0323");
  CHECK_EQ(join(codes(decls + "let a = twice(1, nothing_here);")), "E0300");
  CHECK_EQ(join(codes(decls + "let a = twice(1, even);")), "E0302");
  CHECK_REJECTS(decls + "def bump(inout n: Int) -> Int { n += 1; return n; }\nlet a = twice(1, bump);", "E0323");
  // A function handed to a function is also a value that can be kept (see a_function_is_kept_as_a_value).
  CHECK_ACCEPTS(decls + "let f = double;\nprint(f(2));");
  CHECK_ACCEPTS(decls + "let f = fn(n: Int) => n + 1;\nprint(f(2));");
  CHECK_ACCEPTS("struct Holder { f: Fn(Int) -> Int }");
  CHECK_ACCEPTS("def make() -> Fn(Int) -> Int { return make(); }");
  CHECK_ACCEPTS("def keeps(n: Int, f: Fn(Int) -> Int) -> Int { let g = f; return g(n); }\ndef one(n: Int) -> Int { return n; }\nprint(keeps(1, one));");
  // A `fn` changes a `var` of the function around it: the variable is lent to it for the call.
  CHECK_ACCEPTS(decls + "var total = 0;\neach(ints, fn(n) { total += n; });\nvar seen: List<Int> = [];\neach(ints, fn(n) { seen.append(n); });");
  CHECK_ACCEPTS(decls + "def bump(inout n: Int) { n += 1; }\nstruct Acc { n: Int }\ndef Acc.add(inout a: Acc, by: Int) { a.n += by; }\n"
                        "var calls = 0;\nvar acc = Acc(0);\nlet doubled = collect(ints, fn(n) -> Int { bump(inout calls); acc.add(n); return n * 2; });");
  // ... from a `fn` inside a `fn`, through a function that hands its function on, and where
  // the function that takes it calls it in the middle of an expression.
  CHECK_ACCEPTS(decls + "var total = 0;\neach(ints, fn(a) { each(ints, fn(b) { total += a * b; }); });");
  CHECK_ACCEPTS(decls + "def again<T>(xs: List<T>, f: Fn(T)) { each(xs, f); each(xs, fn(x) { f(x); }); }\nvar total = 0;\nagain(ints, fn(n) { total += n; });");
  CHECK_ACCEPTS(decls + "var calls = 0;\nlet n = twice(1, fn(n) -> Int { calls += 1; return n + calls; });");
  // What is not a `var` there is not changed.
  CHECK_REJECTS(decls + "let total = 0;\neach(ints, fn(n) { total += n; });", "E0307");
  CHECK_REJECTS(decls + "def sum(xs: List<Int>, start: Int) -> Int { each(xs, fn(n) { start += n; }); return start; }", "E0307");
  CHECK_REJECTS(decls + "for i in 0 .. 3 { each(ints, fn(n) { i += n; }); }", "E0307");
  // The variable is lent as an `inout` argument is: the call stands on its own, and nothing
  // else in it uses the variable - no other argument, and no other `fn`.
  CHECK_REJECTS(decls + "var total = 0;\nprint(keep(ints, fn(n) { total += n; return true; }));", "E0320");
  CHECK_REJECTS(decls + "var total = 0;\nlet n = total + len(keep(ints, fn(n) { total += n; return true; }));", "E0320");
  CHECK_REJECTS(decls + "var xs: List<Int> = [1];\neach(xs, fn(n) { xs.append(n); });", "E0320");
  CHECK_REJECTS(decls + "def both(f: Fn(Int), g: Fn(Int)) { f(1); g(2); }\nvar n = 0;\nboth(fn(a) { n += a; }, fn(b) { print(n); });", "E0320");
  {
    const std::vector<std::string> found = codes(decls + "def both(f: Fn(Int), g: Fn(Int)) { f(1); g(2); }\nvar n = 0;\nboth(fn(a) { n += a; }, fn(b) { n -= b; });");
    CHECK_MSG(found.size() == 1 && found[0] == "E0320", "found: " << join(found));
  }
  // A function hands the function it holds to one parameter of a call; to two only when it changes nothing.
  CHECK_ACCEPTS(decls + "def both(f: Fn(Int), g: Fn(Int)) { f(1); g(2); }\ndef same(f: Fn(Int)) { both(f, f); }\nlet k = 2;\nsame(fn(a) { print(a + k); });");
  CHECK_REJECTS(decls + "def both(f: Fn(Int), g: Fn(Int)) { f(1); g(2); }\ndef same(f: Fn(Int)) { both(f, f); }\nvar n = 0;\nsame(fn(a) { n += a; });", "E0320");
  // A name a block of the `fn` declares is its own from there to the end of that block only.
  CHECK_ACCEPTS(decls + "var n = 0;\neach(ints, fn(x) { if (x > 1) { let n = x; print(n); } n += x; });");
  // The types of a `fn`'s parameters come from the values handed in with it, wherever they
  // stand, or are written.
  CHECK_ACCEPTS("def apply<T, U>(f: Fn(T) -> U, x: T) -> U { return f(x); }\nprint(apply(fn(n) => n + 1, 2));");
  CHECK_REJECTS("def run<T>(f: Fn(T) -> T) -> Int { return 0; }\nprint(run(fn(n) => n));", "E0322");
  CHECK_ACCEPTS("def run<T>(f: Fn(T) -> T) -> Int { return 0; }\nprint(run(fn(n: Int) => n));");
  // A function calls itself and hands the function on; a `fn` hands on what its function was handed.
  CHECK_ACCEPTS("def walk(n: Int, f: Fn(Int) -> Int) -> Int { if (n == 0) { return 0; } return f(n) + walk(n - 1, f); }\n"
                "def one(n: Int) -> Int { return n; }\nlet k = 2;\nprint(walk(3, one), walk(3, fn(n) => n * k));");
  CHECK_ACCEPTS(decls + "def both<T>(xs: List<T>, f: Fn(T) -> T) -> List<T> { return collect(xs, fn(x) => f(f(x))); }\n"
                        "def moved(xs: List<Int>, by: Int, f: Fn(Int) -> Int) -> List<Int> { return collect(xs, fn(x) => twice(x + by, f)); }\n"
                        "let k = 3;\nprint(both(ints, double), both(ints, fn(n) => n + k), moved(ints, k, double), moved(ints, 1, fn(n) => n - k));");
  // A `fn` inside a `fn` takes what it reads from the outer one.
  CHECK_ACCEPTS(decls + "let rows: List<List<Int>> = [[1], [2, 3]];\nlet k = 2;\nprint(collect(rows, fn(row) => collect(row, fn(x) => x * k)));");
}

TEST(checker, a_function_is_kept_as_a_value) {
  const std::string decls =
      "def double(n: Int) -> Int { return n * 2; }\n"
      "def adder(n: Int) -> Fn(Int) -> Int { return fn(x) => x + n; }\n"
      "def keep<T>(xs: List<T>, test: Fn(T) -> Bool) -> List<T> { var out: List<T> = []; for x in xs { if (test(x)) { out.append(x); } } return out; }\n"
      "def largest<T: Ordered>(a: T, b: T) -> T { if (a > b) { return a; } return b; }\n"
      "def there(path: String) -> Bool with io { return file_exists(path); }\n"
      "struct Button { label: String, on_click: Fn(Int) -> Int }\n"
      "enum Op { Unary(Fn(Int) -> Int), Const(Int) }\n"
      "let ints: List<Int> = [1, 2, 3];\n";
  // Made from the name of a function, a `fn`, a function given back; kept in a variable, a
  // field, a variant, a list, a map, an `Option`; called through any of them.
  CHECK_ACCEPTS(decls + "let d: Fn(Int) -> Int = double;\nlet a = adder(3);\nlet k = 10;\nlet s = fn(x: Int) => x * k;\n"
                        "let fs = [d, a, s, fn(x) => x - 1];\nprint(d(1), a(1), s(1), fs[3](1), adder(1)(2));");
  CHECK_ACCEPTS(decls + "let b = Button(\"ok\", double);\nprint(b.on_click(1), Button(\"no\", fn(x) => x).on_click(2));");
  CHECK_ACCEPTS(decls + "def run(op: Op, x: Int) -> Int { match (op) { Unary(f) => { return f(x); } Const(c) => { return c; } } }\nprint(run(Unary(double), 2));");
  CHECK_ACCEPTS(decls + "var m: Map<String, Fn(Int) -> Int> = map();\nm[\"d\"] = double;\nm[\"i\"] = fn(x) => x + 1;\nprint(m[\"d\"](2));\nlet o: Option<Fn(Int) -> Int> = Some(double);");
  // A function with open types, where the place says them; a function of a type.
  CHECK_ACCEPTS(decls + "let m: Fn(Int, Int) -> Int = largest;\nprint(m(1, 2));");
  CHECK_ACCEPTS(decls + "struct P { n: Int }\ndef P.size(p: P) -> Int { return p.n; }\nlet f = P.size;\nprint(f(P(3)));");
  // A variable that holds a function is handed to a function that takes one; a function
  // handed in is kept, also inside a kept `fn`.
  CHECK_ACCEPTS(decls + "let even = fn(x: Int) => x % 2 == 0;\nprint(keep(ints, even), ints.keep(even));");
  CHECK_ACCEPTS(decls + "def hold(f: Fn(Int) -> Int) -> Button { return Button(\"h\", f); }\nprint(hold(fn(x) => x + 1).on_click(1));");
  CHECK_ACCEPTS(decls + "def twice(f: Fn(Int) -> Int) -> Fn(Int) -> Int { return fn(x) => f(f(x)); }\nlet t = twice(fn(x) => x + 1);\nprint(t(1), twice(t)(1));");
  // Effects are part of the type: a pure function fits where one with `io` is taken, not
  // the other way round; calling one with `io` needs `io`.
  CHECK_ACCEPTS(decls + "let fs: List<Fn(String) -> Bool with io> = [there, fn(p) => p == \"x\"];\ndef all(fs: List<Fn(String) -> Bool with io>) with io { for f in fs { print(f(\"x\")); } }");
  CHECK_REJECTS(decls + "let f: Fn(String) -> Bool = there;", "E0302");
  CHECK_REJECTS(decls + "let t = fn(p: String) => file_exists(p);\nlet f: Fn(String) -> Bool = t;", "E0302");
  CHECK_REJECTS(decls + "let f: Fn(String) -> Bool = fn(p) => file_exists(p);", "E0401");
  CHECK_REJECTS(decls + "struct C { run: Fn(String) -> Bool }\ndef hold(run: Fn(String) -> Bool) -> C { return C(run); }\nlet c = hold(fn(p) => file_exists(p));", "E0302");
  CHECK_REJECTS(decls + "def quiet(fs: List<Fn(String) -> Bool with io>) -> Bool { return fs[0](\"x\"); }", "E0401");
  // A parameter of type `Fn(...)` makes a pattern: what its function may do, the function
  // made for it may do, and its caller needs that (see a_function_is_handed_to_a_function).
  CHECK_REJECTS(decls + "def quiet(f: Fn(String) -> Bool) -> Bool { let g = f; return g(\"x\"); }\ndef calm() -> Bool { return quiet(there); }", "E0401");
  CHECK_REJECTS(decls + "struct C { run: Fn(String) -> Bool with io }\ndef quiet(c: C) -> Bool { return c.run(\"x\"); }", "E0401");
  // What cannot be kept (E0325): a `fn` that changes a variable around it, a function with
  // `inout` or one that takes a qubit, a function handed in that was lent a variable.
  CHECK_REJECTS(decls + "var n = 0;\nlet f = fn(x: Int) { n += x; };", "E0325");
  CHECK_REJECTS(decls + "def bump(inout x: Int) { x += 1; }\nlet f = bump;", "E0325");
  CHECK_REJECTS(decls + "def flip(q: Qubit) { x q; }\nlet f = flip;", "E0325");
  CHECK_REJECTS(decls + "struct K { f: Fn(Int) }\ndef hold(f: Fn(Int)) -> K { return K(f); }\nvar n = 0;\nlet k = hold(fn(x) { n += x; });", "E0325");
  // A call of a value takes what its type says; a value that is no function is not called.
  CHECK_REJECTS(decls + "let f = fn(x: Int) => x + 1;\nprint(f(1, 2));", "E0303");
  CHECK_REJECTS(decls + "let f = fn(x: Int) => x + 1;\nprint(f(\"a\"));", "E0302");
  CHECK_REJECTS(decls + "let n = 3;\nprint(n(1));", "E0302");
  // The type of a `fn`'s parameters, and the types of a function with open types, come from
  // what is written or from the place.
  CHECK_REJECTS(decls + "let f = fn(x) => x + 1;", "E0322");
  CHECK_REJECTS(decls + "let f = largest;", "E0322");
  // An expression of a function type that is no variable is put in one before it is handed in.
  CHECK_REJECTS(decls + "let b = Button(\"ok\", double);\nprint(keep(ints, b.on_click));", "E0323");
  // Functions are not compared, and do not travel: not in a message, not as actor state,
  // not packed, not a map's key, not a constant.
  CHECK_REJECTS(decls + "let f = double;\nlet g = double;\nprint(f == g);", "E0302");
  CHECK_REJECTS(decls + "let b = Button(\"ok\", double);\nprint(b == b);", "E0302");
  CHECK_REJECTS(decls + "actor W { on Run(f: Fn(Int) -> Int) -> Int { return f(1); } }", "E0703");
  CHECK_REJECTS(decls + "actor W { on Run(b: Button) -> Int { return 1; } }", "E0703");
  CHECK_REJECTS(decls + "actor W { state fs: List<Fn(Int) -> Int> = []; on Run(x: Int) -> Int { return x; } }", "E0704");
  CHECK_REJECTS(decls + "let bytes = pack(Button(\"ok\", double));", "E0302");
  CHECK_REJECTS(decls + "var m: Map<Fn(Int) -> Int, Int> = map();", "E0302");
  CHECK_REJECTS(decls + "const F: Fn(Int) -> Int = double;", "E0318");
  // A field of a function type and a function of the type with the same name: `x.name()` is
  // the function of the type.
  CHECK_ACCEPTS("struct B { run: Fn(Int) -> Int }\ndef B.run(b: B, x: Int) -> Int { return x; }\nlet b = B(fn(x) => x + 1);\nlet n: Int = b.run(1);");
}

TEST(format, a_function_kept_as_a_value_is_printed_as_it_is_written) {
  const std::string text =
      "struct Handlers {\n  on_open: Fn(String) with io,\n  on_size: Fn(String) -> Int,\n}\n\n"
      "def adder(n: Int) -> Fn(Int) -> Int {\n  return fn(x) => x + n;\n}\n\n"
      "def make() -> (Fn(Int) -> Int) with io {\n  print(file_exists(\"x\"));\n  return fn(x) => x + 1;\n}\n\n"
      "def curry(a: Int) -> Fn(Int) -> Fn(Int) -> Int {\n  return fn(b: Int) -> Fn(Int) -> Int {\n    return fn(c) => a + b + c;\n  };\n}\n\n"
      "let steps: List<Fn(Int) -> Int> = [adder(1), fn(x) => x * 2];\n"
      "print(steps[0](1), adder(1)(2), curry(1)(2)(3));\n"
      "let say = fn(s: String) {\n  print(s);\n};\n";
  CHECK_EQ(formatted(text), text);
  CHECK_ACCEPTS(text);
}

TEST(format, a_function_handed_to_a_function_is_printed_as_it_is_written) {
  const std::string text =
      "def keep<T>(xs: List<T>, test: Fn(T) -> Bool) -> List<T> {\n  var out: List<T> = [];\n  for x in xs {\n    if (test(x)) {\n      out.append(x);\n    }\n  }\n  return out;\n}\n\n"
      "def each<T>(xs: List<T>, f: Fn(T)) {\n  for x in xs {\n    f(x);\n  }\n}\n\n"
      "def even(n: Int) -> Bool {\n  return n % 2 == 0;\n}\n\n"
      "let ints: List<Int> = [1, 2, 3];\nlet limit = 1;\n"
      "print(keep(ints, even), ints.keep(fn(n) => n > limit));\n"
      "let big = keep(ints, fn(n: Int) -> Bool {\n  // one more than the limit\n  let m = n + limit;\n  return m > 2;\n});\n"
      "\ndef all(xs: List<Int>) {\n  each(xs, fn(n) {\n    print(n);\n  });\n}\n";
  CHECK_EQ(formatted(text), text);
  // After the check the program holds three `keep` and one `each`, each made for the
  // function it was handed, and the three `fn` as functions of their own; none is written out.
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(text, diagnostics);
  const std::size_t written = program->items.size();
  Checker checker;
  CHECK(checker.check(*program, diagnostics));
  CHECK(diagnostics.empty());
  CHECK_EQ(program->items.size(), written + 7);
  CHECK_EQ(format(*program), text);
  // Checked again, the program stands as it is.
  Checker again;
  CHECK(again.check(*program, diagnostics));
  CHECK(diagnostics.empty());
  CHECK_EQ(program->items.size(), written + 7);
  CHECK_EQ(format(*program), text);
}

TEST(format, a_function_with_type_parameters_is_printed_as_it_is_written) {
  const std::string text =
      "def first<T>(xs: List<T>) -> Option<T> {\n  if (len(xs) == 0) {\n    return None;\n  }\n  return Some(xs[0]);\n}\n\n"
      "def get_or<K, V>(m: Map<K, V>, key: K, otherwise: V) -> V {\n  return otherwise;\n}\n\n"
      "let xs: List<Int> = [1, 2];\nprint(first(xs), xs.first(), first([\"a\"]));\n";
  CHECK_EQ(formatted(text), text);
  // After the check the program holds the functions made for Int and String; they are not written out.
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(text, diagnostics);
  const std::size_t written = program->items.size();
  Checker checker;
  CHECK(checker.check(*program, diagnostics));
  CHECK(diagnostics.empty());
  CHECK_EQ(program->items.size(), written + 2);
  CHECK_EQ(format(*program), text);
  // Checked again, the program stands as it is: nothing is made twice.
  Checker again;
  CHECK(again.check(*program, diagnostics));
  CHECK_EQ(program->items.size(), written + 2);
}

TEST(format, a_struct_and_an_enum_with_type_parameters_are_printed_as_they_are_written) {
  const std::string text =
      "struct Pair<A, B> {\n  first: A,\n  second: B,\n}\n\n"
      "enum Tree<T> {\n  Leaf,\n  Node(Tree<T>, T, Tree<T>),\n}\n\n"
      "def Pair.swap<A, B>(pair: Pair<A, B>) -> Pair<B, A> {\n  return Pair(pair.second, pair.first);\n}\n\n"
      "let p: Pair<Int, List<String>> = Pair(1, []);\nlet t: Tree<Pair<Int, Int>> = Node(Leaf, Pair(first: 1, second: 2), Leaf);\n"
      "print(p.swap(), t, Pair(1.5, t) == Pair(1.5, t));\n";
  CHECK_EQ(formatted(text), text);
  CHECK_EQ(formatted("struct  Pair < A,B >{first:A;second:B}\nlet p:Pair< Int ,List<Pair<Int,Int>>> =Pair(1,[]);"),
           std::string("struct Pair<A, B> {\n  first: A,\n  second: B,\n}\n\nlet p: Pair<Int, List<Pair<Int, Int>>> = Pair(1, []);\n"));
  // The check leaves what builds a value as it was written, and the structs and enums it
  // made are not written out: the program reads the same, and is checked again as it stands.
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(text, diagnostics);
  Checker checker;
  CHECK(checker.check(*program, diagnostics));
  CHECK(diagnostics.empty());
  CHECK_EQ(format(*program), text);
  Checker again;
  CHECK(again.check(*program, diagnostics));
  CHECK(diagnostics.empty());
  CHECK_EQ(format(*program), text);
  {
    // A function made for a struct that was itself made (`first<Pair<Int, String>>`, and the
    // `fn` that reads `origin`) names that struct as a program writes it, so the program with
    // those functions in it is checked again from the start.
    const std::string more =
        "struct Pair<A, B> {\n  first: A,\n  second: B,\n}\n\n"
        "def first<T>(xs: List<T>) -> Option<T> {\n  if (len(xs) == 0) {\n    return None;\n  }\n  return Some(xs[0]);\n}\n\n"
        "def each<T>(xs: List<T>, f: Fn(T)) {\n  for x in xs {\n    f(x);\n  }\n}\n\n"
        "let ps = [Pair(1, \"a\")];\nlet origin = Pair(2, 0.5);\nlet ns: List<Int> = [1, 2];\nvar total = 0;\n"
        "each(ns, fn(n) {\n  total += n + origin.first;\n});\nprint(first(ps), total);\n";
    std::vector<Diagnostic> found;
    const auto made = parse(more, found);
    const std::size_t written = made->items.size();
    Checker one;
    CHECK(one.check(*made, found));
    CHECK(made->items.size() > written);  // the functions made, not the structs
    CHECK_EQ(format(*made), more);
    Checker two;
    CHECK(two.check(*made, found));
    CHECK_MSG(found.empty(), "found: " << (found.empty() ? std::string() : found[0].code + " " + found[0].message));
    CHECK_EQ(format(*made), more);
  }
}

TEST(format, a_method_call_is_printed_as_it_is_written) {
  const std::string text =
      "struct Tally {\n  count: Int,\n}\n\ndef Tally.new() -> Tally {\n  return Tally(0);\n}\n\n"
      "def Tally.add(inout t: Tally, n: Int) {\n  t.count += n;\n}\n\n"
      "var t = Tally.new();\nt.add(2);\nTally.add(inout t, 3);\n"
      "print(t.count.str().len(), (1 + 2).str(), (-t.count).str(), [1, 2].len(), 9.str());\n";
  CHECK_EQ(formatted(text), text);
  // After the check too: what the checker settles about a call does not change how it is written.
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(text, diagnostics);
  Checker checker;
  CHECK(checker.check(*program, diagnostics));
  CHECK(diagnostics.empty());
  CHECK_EQ(format(*program), text);
}

TEST(checker, a_private_field_is_known_in_the_file_of_its_struct) {
  const std::string lib =
      "struct Tally {\n  private counts: Map<String, Int>,\n  label: String,\n}\n\n"
      "def Tally.new(label: String) -> Tally {\n  return Tally(counts: map(), label: label);\n}\n\n"
      "def Tally.size(t: Tally) -> Int {\n  return len(t.counts);\n}\n";
  const std::map<std::string, std::string> disk = {
      {"ok/lib.conforma", lib},
      {"ok/main.conforma",
       "import \"lib.conforma\";\ndef main() {\n  var t = Tally.new(\"words\");\n  t.label = \"other\";\n"
       "  print(t.label, t.size(), t == Tally.new(\"other\"), t);\n}\n"},
      {"bad/lib.conforma", lib},
      {"bad/main.conforma",
       "import \"lib.conforma\";\ndef main() {\n  var t = Tally.new(\"words\");\n  print(t.counts);\n  t.counts = map();\n"
       "  let u = Tally(counts: map(), label: \"x\");\n  print(u);\n}\n"},
  };
  const FileReader read = [&disk](const std::string& path, std::string& text) {
    const auto found = disk.find(path);
    if (found == disk.end()) return false;
    text = found->second;
    return true;
  };
  {
    SourceSet sources;
    std::vector<Diagnostic> diagnostics;
    const auto program = load_program("ok/main.conforma", read, sources, diagnostics);
    Checker checker;
    CHECK(checker.check(*program, diagnostics));
    CHECK_MSG(diagnostics.empty(), "unexpected: " << (diagnostics.empty() ? std::string() : diagnostics[0].message));
  }
  {
    SourceSet sources;
    std::vector<Diagnostic> diagnostics;
    const auto program = load_program("bad/main.conforma", read, sources, diagnostics);
    Checker checker;
    CHECK(!checker.check(*program, diagnostics));
    // Read on line 4, changed on line 5, built on line 6: each at its place in the importing file.
    std::string lines;
    for (const Diagnostic& d : diagnostics) {
      if (d.code == "E0326" && d.span.file == 0) lines += (lines.empty() ? "" : " ") + std::to_string(d.span.line);
    }
    CHECK_EQ(lines, std::string("4 5 6"));
  }
  // In its own file a private field is a field like any other.
  CHECK_ACCEPTS(lib + "var t = Tally.new(\"x\");\nt.counts[\"a\"] = 1;\nprint(t.counts, Tally(counts: map(), label: \"y\"));");
}

TEST(parser, a_program_of_several_files_is_one_program) {
  // The files live in a map: the reader stands in for the disk.
  const std::map<std::string, std::string> disk = {
      {"app/main.conforma", "import \"lib/a.conforma\";\nimport \"lib/b.conforma\";\ndef main() -> Int { return twice(ONE) + three(); }\n"},
      {"app/lib/a.conforma", "import \"b.conforma\";\nimport \"../lib/./b.conforma\";\nconst ONE = 1;\ndef twice(n: Int) -> Int { return n * TWO; }\n"},
      {"app/lib/b.conforma", "import \"a.conforma\";\nconst TWO = 2;\ndef three() -> Int { return ONE + TWO; }\n"},
      {"bad/main.conforma", "import \"lib.conforma\";\nimport \"missing.conforma\";\ndef main() { }\n"},
      {"bad/lib.conforma", "def f() -> Int {\n  return \"text\";\n}\nprint(1);\n"},
  };
  const FileReader read = [&disk](const std::string& path, std::string& text) {
    const auto found = disk.find(path);
    if (found == disk.end()) return false;
    text = found->second;
    return true;
  };
  {
    SourceSet sources;
    std::vector<Diagnostic> diagnostics;
    const auto program = load_program("app/main.conforma", read, sources, diagnostics);
    CHECK_MSG(diagnostics.empty(), "unexpected: " << (diagnostics.empty() ? std::string() : diagnostics[0].message));
    // Each file once, however often and by whatever spelling it is imported; cycles are fine.
    CHECK_EQ(sources.files.size(), 3u);
    if (sources.files.size() == 3) {
      CHECK_EQ(sources.files[0].name, std::string("app/main.conforma"));
      CHECK_EQ(sources.files[1].name, std::string("app/lib/a.conforma"));
      CHECK_EQ(sources.files[2].name, std::string("app/lib/b.conforma"));
    }
    Checker checker;
    CHECK(checker.check(*program, diagnostics));
    CHECK_EQ(checker.info().funcs.count("twice"), 1u);
    CHECK_EQ(checker.info().consts.count("TWO"), 1u);
    // What a compiled program does at start-up: the same program from the files it carries.
    std::vector<Diagnostic> again;
    const auto reparsed = parse_sources(sources, again);
    CHECK(again.empty());
    CHECK_EQ(format(*reparsed), format(*program));
  }
  {
    SourceSet sources;
    std::vector<Diagnostic> diagnostics;
    const auto program = load_program("bad/main.conforma", read, sources, diagnostics);
    // A statement in an imported file, and a file that is not there: each at its own place.
    bool statement = false;
    bool missing = false;
    for (const Diagnostic& d : diagnostics) {
      statement = statement || (d.code == "E0212" && d.span.file == 1 && d.span.line == 4);
      missing = missing || (d.code == "E0213" && d.span.file == 0 && d.span.line == 2);
    }
    CHECK(statement);
    CHECK(missing);
    // A type error in the imported file is reported in that file.
    std::vector<Diagnostic> found;
    Checker checker;
    CHECK(!checker.check(*program, found));
    bool in_lib = false;
    for (const Diagnostic& d : found) in_lib = in_lib || (d.span.file == 1 && d.span.line == 2);
    CHECK(in_lib);
    if (!found.empty()) {
      const std::string shown = render(found[0], sources);
      CHECK_MSG(shown.find("bad/lib.conforma:2:") == 0, "rendered as: " << shown);
      CHECK(shown.find("return \"text\";") != std::string::npos);
    }
  }
  // A chunk of text that is not a file has nothing to import from.
  CHECK_REJECTS("import \"x.conforma\";", "E0213");
  // The formatter keeps imports and constants as they are written.
  std::vector<Diagnostic> diagnostics;
  const std::string text = "import \"a.conforma\";\nimport \"b.conforma\";\n\nconst A: U8 = 1;\nconst B = A + 1;\n\ndef f() -> U8 {\n  return B;\n}\n";
  CHECK_EQ(format(*parse(text, diagnostics)), text);
  CHECK(diagnostics.empty());
}

TEST(checker, a_private_name_is_its_files_own_and_a_file_is_reached_by_name) {
  // Three files, each with a `helper` of its own; two with a `sort`.
  const std::map<std::string, std::string> disk = {
      {"main.conforma",
       "import \"shapes.conforma\" as shapes;\nimport \"util.conforma\";\n"
       "private def helper(n: Int) -> Int { return n + 1; }\n"
       "def sort(n: Int) -> Int { return n; }\n"
       "def main() -> Int {\n  let c: shapes.Circle = shapes.Circle(r: 2.0);\n  let s = shapes.Round(c);\n"
       "  match (s) {\n    Round(inner) => { print(inner.grown().r); }\n    Empty => { }\n  }\n"
       "  return helper(1) + util_helper() + sort(shapes.LIMIT) + shapes.sort(1);\n}\n"},
      {"shapes.conforma",
       "const LIMIT = 3;\nstruct Circle { r: Float }\nenum Shape { Round(Circle), Empty }\n"
       "private def helper(x: Float) -> Float { return x * 2.0; }\n"
       "def Circle.grown(c: Circle) -> Circle { return Circle(r: helper(c.r)); }\n"
       "def sort(n: Int) -> Int { return n + LIMIT; }\n"},
      {"util.conforma", "private def helper() -> Int { return 10; }\ndef util_helper() -> Int { return helper(); }\n"},
      // What another file keeps to itself, asked for plainly, by name, and as a type.
      {"kept.conforma",
       "private def hidden() -> Int { return 1; }\nprivate struct Inner { n: Int }\nstruct Open { n: Int }\n"
       "private def Open.secret(o: Open) -> Int { return o.n; }\ndef shown() -> Int { return hidden(); }\n"},
      {"plain.conforma", "import \"kept.conforma\";\ndef main() -> Int { return hidden(); }\n"},
      {"named.conforma", "import \"kept.conforma\" as kept;\ndef main() -> Int { return kept.hidden(); }\n"},
      {"type.conforma", "import \"kept.conforma\" as kept;\ndef main() { let i: kept.Inner = kept.Inner(1); }\n"},
      {"method.conforma", "import \"kept.conforma\" as kept;\ndef main() -> Int { return kept.Open(n: 1).secret(); }\n"},
      {"unnamed.conforma", "import \"kept.conforma\" as kept;\ndef main() -> Int { return shown(); }\n"},
      {"fine.conforma", "import \"kept.conforma\" as kept;\ndef main() -> Int { let o: kept.Open = kept.Open(n: 2); return kept.shown() + o.n; }\n"},
      // The name a file is reached by is that file's, in the file that holds the import.
      {"variable.conforma", "import \"kept.conforma\" as kept;\ndef main() { let kept = 1; }\n"},
      {"twice.conforma", "import \"kept.conforma\" as m;\nimport \"util.conforma\" as m;\ndef main() { }\n"},
      {"taken.conforma", "import \"kept.conforma\" as shown2;\ndef shown2() { }\ndef main() { }\n"},
      // A file imported plainly somewhere is known everywhere, and by its name where it has one.
      {"both.conforma", "import \"kept.conforma\" as kept;\nimport \"again.conforma\";\ndef main() -> Int { return kept.shown() + shown() + again(); }\n"},
      {"again.conforma", "import \"kept.conforma\";\ndef again() -> Int { return shown(); }\n"},
      // Variants named as types, in a file reached by name.
      {"boxes.conforma", "enum Box { Int(Int), Text(String) }\ndef Box.size(b: Box) -> Int {\n"
                         "  match (b) {\n    Int(n) => { return n; }\n    Text(s) => { return len(s); }\n  }\n}\n"},
      {"boxed.conforma", "import \"boxes.conforma\" as boxes;\nenum Own { Text(Int) }\n"
                         "def main() -> Int { let b: boxes.Box = boxes.Int(2); return b.size() + boxes.Text(\"ab\").size(); }\n"},
  };
  const FileReader read = [&disk](const std::string& path, std::string& text) {
    const auto found = disk.find(path);
    if (found == disk.end()) return false;
    text = found->second;
    return true;
  };
  const auto found_in = [&read](const std::string& start) {
    SourceSet sources;
    std::vector<Diagnostic> diagnostics;
    const auto program = load_program(start, read, sources, diagnostics);
    Checker checker;
    (void)checker.check(*program, diagnostics);
    std::vector<std::string> out;
    for (const Diagnostic& d : diagnostics) {
      if (d.severity == Diagnostic::Severity::Error) out.push_back(d.code);
      // No message shows the name a declaration has inside the program (`hidden$1`).
      CHECK_MSG(d.message.find('$') == std::string::npos && d.hint.find('$') == std::string::npos, "shown: " << d.message);
    }
    return out;
  };
  {
    SourceSet sources;
    std::vector<Diagnostic> diagnostics;
    const auto program = load_program("main.conforma", read, sources, diagnostics);
    CHECK_MSG(diagnostics.empty(), "unexpected: " << (diagnostics.empty() ? std::string() : diagnostics[0].message));
    Checker checker;
    CHECK(checker.check(*program, diagnostics));
    CHECK_MSG(diagnostics.empty(), "unexpected: " << (diagnostics.empty() ? std::string() : diagnostics[0].message));
    // One function per declaration: the program's `sort` and the one of shapes.conforma
    // (file 1), and a `helper` for each of the three files.
    const ProgramInfo& info = checker.info();
    CHECK_EQ(info.funcs.count("sort"), 1u);
    CHECK_EQ(info.funcs.count("sort$1"), 1u);
    CHECK_EQ(info.funcs.count("helper"), 0u);
    CHECK_EQ(info.funcs.count("helper$0"), 1u);
    CHECK_EQ(info.funcs.count("helper$1"), 1u);
    CHECK_EQ(info.funcs.count("helper$2"), 1u);
    CHECK_EQ(info.funcs.count("util_helper"), 1u);
    CHECK_EQ(info.funcs.count("Circle$1.grown"), 1u);
    CHECK_EQ(info.structs.count("Circle$1"), 1u);
    CHECK_EQ(info.structs.count("Circle"), 0u);
    CHECK_EQ(plain_name("Pair$2<Int, Fact$12>.first$0"), std::string("Pair<Int, Fact>.first"));
    // A compiled program reads its files again at start-up: the same names come out.
    std::vector<Diagnostic> again;
    const auto reparsed = parse_sources(sources, again);
    CHECK(again.empty());
    CHECK_EQ(format(*reparsed), format(*program));
    Checker second;
    CHECK(second.check(*reparsed, again));
    CHECK_EQ(second.info().funcs.count("sort$1"), 1u);
  }
  CHECK_EQ(join(found_in("plain.conforma")), std::string("E0300"));
  CHECK_EQ(join(found_in("named.conforma")), std::string("E0300"));
  CHECK_EQ(join(found_in("type.conforma")), std::string("E0300 E0300"));
  CHECK_EQ(join(found_in("method.conforma")), std::string("E0300"));
  CHECK_EQ(join(found_in("unnamed.conforma")), std::string("E0300"));
  CHECK_EQ(join(found_in("fine.conforma")), std::string("no errors"));
  CHECK_EQ(join(found_in("variable.conforma")), std::string("E0305"));
  CHECK_EQ(join(found_in("twice.conforma")), std::string("E0305"));
  CHECK_EQ(join(found_in("taken.conforma")), std::string("E0305"));
  CHECK_EQ(join(found_in("both.conforma")), std::string("no errors"));
  CHECK_EQ(join(found_in("boxed.conforma")), std::string("no errors"));

  // In one piece of text: a name of the text's own, and the library reached by name.
  CHECK_ACCEPTS("private def helper() -> Int { return 1; }\nlet helper = helper();\nprint(helper);");
  CHECK_ACCEPTS("private enum Light { Red, Green }\nprivate def Light.next(l: Light) -> Light {\n"
                "  match (l) {\n    Red => { return Green; }\n    Green => { return Red; }\n  }\n}\nprint(Red.next(), Light.next(Green));");
  // A variant named as a type is (`Int(Int)`): the type keeps its name where the enum's names are its file's own.
  CHECK_ACCEPTS("private enum Box { Int(Int), Bool(Bool) }\nprivate def Box.twice(b: Box) -> Int {\n"
                "  match (b) {\n    Int(n) => { return n * 2; }\n    Bool(t) => { return 0; }\n  }\n}\n"
                "let n: Int = Int(4).twice();\nlet t: Bool = true;\nprint(n, Bool(t), Box.twice(Bool(t)));");
  CHECK_ACCEPTS("import \"std:list\" as list;\ndef sort(n: Int) -> Int { return n; }\nvar xs: List<Int> = [2, 1];\n"
                "list.sort(inout xs);\nprint(sort(1), xs, list.keep(xs, fn(x) => x > 1));");
  CHECK_ACCEPTS("import \"std:list\";\nprivate def sort(n: Int) -> Int { return n; }\nvar xs: List<Int> = [2, 1];\nprint(sort(1), xs.keep(fn(x) => x > 1));");
  CHECK_REJECTS("import \"std:list\";\ndef sort(n: Int) -> Int { return n; }", "E0305");
  CHECK_REJECTS("import \"std:list\" as list;\nvar xs: List<Int> = [2, 1];\nsort(inout xs);", "E0300");
  CHECK_REJECTS("import \"std:list\" as list;\nlet n = list.nothing(1);", "E0300");
  CHECK_REJECTS("import \"std:nothing\" as n;", "E0213");
  CHECK_REJECTS("private actor A { }", "E0214");
  CHECK_REJECTS("private space S { dim: 3 }", "E0214");
  CHECK_REJECTS("private def main() { }", "E0214");
  CHECK_REJECTS("private const K = 1;\nlet K = 2;", "E0305");
}

TEST(checker, a_trait_is_what_a_name_asks_of_its_type) {
  const std::string decl =
      "trait Shape { def area(s: Self) -> Float; def scaled(s: Self, by: Float) -> Self; }\n"
      "struct Circle { r: Float }\n"
      "def Circle.area(c: Circle) -> Float { return 3.0 * c.r * c.r; }\n"
      "def Circle.scaled(c: Circle, by: Float) -> Circle { return Circle(c.r * by); }\n"
      "def total<T: Shape>(xs: List<T>) -> Float { var sum = 0.0; for x in xs { sum += x.scaled(2.0).area(); } return sum; }\n";
  CHECK_ACCEPTS(decl + "print(total([Circle(1.0), Circle(2.0)]));");
  // A type that lacks a function of the trait, or has it with another shape, is told at the call.
  CHECK_REJECTS(decl + "struct Dot { x: Int }\nprint(total([Dot(1)]));", "E0324");
  CHECK_REJECTS(decl + "let ns: List<Int> = [1];\nprint(total(ns));", "E0324");
  CHECK_REJECTS(decl + "struct Sq { s: Float }\ndef Sq.area(q: Sq) -> Float { return q.s; }\nprint(total([Sq(1.0)]));", "E0324");
  CHECK_REJECTS(decl + "struct Sq { s: Float }\ndef Sq.area(q: Sq) -> Int { return 1; }\n"
                       "def Sq.scaled(q: Sq, by: Float) -> Sq { return q; }\nprint(total([Sq(1.0)]));",
                "E0324");
  CHECK_REJECTS(decl + "struct Sq { s: Float }\ndef Sq.area(q: Sq) -> Float { return q.s; }\n"
                       "def Sq.scaled(q: Sq, by: Int) -> Sq { return q; }\nprint(total([Sq(1.0)]));",
                "E0324");
  CHECK_REJECTS(decl + "struct Sq { s: Float }\ndef Sq.area(q: Sq, twice: Bool) -> Float { return q.s; }\n"
                       "def Sq.scaled(q: Sq, by: Float) -> Sq { return q; }\nprint(total([Sq(1.0)]));",
                "E0324");
  // `inout` and effects are part of what a function takes and does.
  CHECK_ACCEPTS("trait Grows { def grow(inout x: Self, by: Int); }\nstruct C { n: Int }\n"
                "def C.grow(inout c: C, by: Int) { c.n += by; }\n"
                "def twice<T: Grows>(inout x: T) { x.grow(1); x.grow(1); }\nvar c = C(1);\ntwice(inout c);\nprint(c.n);");
  CHECK_REJECTS("trait Grows { def grow(inout x: Self, by: Int); }\nstruct C { n: Int }\ndef C.grow(c: C, by: Int) { }\n"
                "def twice<T: Grows>(inout x: T) { x.grow(1); }\nvar c = C(1);\ntwice(inout c);",
                "E0324");
  CHECK_ACCEPTS("trait Shown { def show(x: Self) with io; }\nstruct C { n: Int }\ndef C.show(c: C) with io { print(c.n); }\n"
                "def twice<T: Shown>(x: T) with io { x.show(); x.show(); }\ntwice(C(4));");
  CHECK_ACCEPTS("trait Shown { def show(x: Self) with io; }\nstruct C { n: Int }\ndef C.show(c: C) { }\n"
                "def twice<T: Shown>(x: T) with io { x.show(); }\ntwice(C(4));");
  CHECK_REJECTS("trait Shown { def show(x: Self); }\nstruct C { n: Int }\ndef C.show(c: C) with io { print(c.n); }\n"
                "def twice<T: Shown>(x: T) with io { x.show(); }\ntwice(C(4));",
                "E0324");
  // Several traits; a type of the language, an enum and a struct with type parameters have traits too.
  CHECK_ACCEPTS(decl + "trait Named { def name(x: Self) -> String; }\ndef Circle.name(c: Circle) -> String { return \"circle\"; }\n"
                       "def tell<T: Shape + Named>(x: T) -> String { return x.name() + str(x.area()); }\nprint(tell(Circle(1.0)));");
  CHECK_REJECTS(decl + "trait Named { def name(x: Self) -> String; }\n"
                       "def tell<T: Shape + Named>(x: T) -> String { return x.name() + str(x.area()); }\nprint(tell(Circle(1.0)));",
                "E0324");
  CHECK_ACCEPTS("trait Half { def half(x: Self) -> Self; }\ndef Int.half(n: Int) -> Int { return n / 2; }\n"
                "def quarter<T: Half>(x: T) -> T { return x.half().half(); }\nprint(quarter(40));");
  CHECK_ACCEPTS("trait Named { def name(x: Self) -> String; }\nenum Colour { Red, Green }\n"
                "def Colour.name(c: Colour) -> String { return match (c) { Red => \"red\", Green => \"green\", }; }\n"
                "def hello<T: Named>(x: T) -> String { return \"hello \" + x.name(); }\nprint(hello(Green));");
  CHECK_ACCEPTS(decl + "struct Box<T> { side: T }\ndef Box.area<T: Number>(b: Box<T>) -> Float { return 2.0; }\n"
                       "def Box.scaled<T>(b: Box<T>, by: Float) -> Box<T> { return b; }\nlet b: Box<Int> = Box(3);\nprint(total([b, b]));");
  // A function of the type with the type in front: `T.fresh()`.
  CHECK_ACCEPTS("trait Fresh { def fresh() -> Self; }\nstruct C { n: Int }\ndef C.fresh() -> C { return C(7); }\n"
                "def make<T: Fresh>(like: T) -> T { return T.fresh(); }\nprint(make(C(1)).n);");
  // The declaration itself.
  CHECK_REJECTS("def f<T: Shapely>(x: T) -> T { return x; }\nprint(f(1));", "E0324");
  CHECK_REJECTS("trait A { def f(x: Self) -> Int; def f(x: Self) -> Int; }", "E0305");
  CHECK_REJECTS("trait A { def f(x: Self, x: Int) -> Int; }", "E0305");
  CHECK_REJECTS("trait A { def f(x: Self) -> Nope; }", "E0300");
  CHECK_REJECTS("trait A { def f(x: Self<Int>) -> Int; }", "E0300");
  CHECK_REJECTS("trait A { def f(x: Self) -> Int { return 1; } }", "E0201");
  CHECK_REJECTS("trait A { def f<T>(x: Self) -> Int; }", "E0201");
  CHECK_REJECTS("trait A { let x = 1; }", "E0201");
  CHECK_REJECTS("struct A { x: Int }\ntrait A { def f(x: Self) -> Int; }", "E0305");
  CHECK_REJECTS("trait A { def f(x: Self) -> Int; }\ntrait A { def g(x: Self) -> Int; }", "E0305");
  CHECK_REJECTS("trait A { def f(x: Self) -> Int; }\ndef A() -> Int { return 1; }", "E0305");
  CHECK_REJECTS("trait Ordered { def f(x: Self) -> Int; }", "E0305");
  CHECK_REJECTS("def f<T: Ordered + Ordered>(x: T) -> T { return x; }", "E0305");
}

TEST(checker, the_operators_have_traits_of_the_language) {
  const std::string decl =
      "def largest<T: Ordered>(xs: List<T>, least: T) -> T { var best = least; for x in xs { if (x > best) { best = x; } } return best; }\n"
      "def sum<T: Number>(xs: List<T>, zero: T) -> T { var all = zero; for x in xs { all = all + x; } return all; }\n"
      "struct P { x: Int }\n";
  CHECK_ACCEPTS(decl + "let ns: List<Int> = [3, 9, 4];\nlet raw: Bytes = bytes(\"ab\");\n"
                       "print(largest(ns, 0), largest([\"pear\", \"apple\"], \"\"), largest(raw, 0), largest([1.5], 0.0));\n"
                       "print(sum(ns, 0), sum([1.5, 2.25], 0.0), sum(raw, 0));");
  CHECK_REJECTS(decl + "print(largest([P(1)], P(0)).x);", "E0324");
  CHECK_REJECTS(decl + "print(largest([true], false));", "E0324");
  CHECK_REJECTS(decl + "print(sum([\"a\"], \"\"));", "E0324");
  CHECK_REJECTS(decl + "print(sum([P(1)], P(0)).x);", "E0324");
  // A struct or an enum asks of the types it holds in the same way.
  CHECK_ACCEPTS("struct Sorted<T: Ordered> { items: List<T> }\nlet ns: List<Int> = [1];\nlet s: Sorted<Int> = Sorted(ns);\nprint(s.items.len());");
  CHECK_REJECTS("struct Sorted<T: Ordered> { items: List<T> }\nstruct P { x: Int }\nlet s: Sorted<P> = Sorted([P(1)]);", "E0324");
  CHECK_ACCEPTS("enum Heap<T: Ordered> { Leaf, Node(T) }\nlet h: Heap<String> = Node(\"a\");\nprint(h);");
  CHECK_REJECTS("enum Heap<T: Ordered> { Leaf, Node(T) }\nlet h: Heap<Bool> = Node(true);", "E0324");
  CHECK_REJECTS("struct Sorted<T: Nope> { items: List<T> }", "E0324");
}

TEST(checker, a_body_with_type_parameters_is_checked_once_against_what_they_ask_for) {
  // What a type parameter asks for is all its body may do with it; the body is checked where it is written,
  // also when nothing calls it.
  CHECK_REJECTS("def biggest<T>(xs: List<T>, least: T) -> T { var best = least; for x in xs { if (best < x) { best = x; } } return best; }", "E0302");
  CHECK_REJECTS("def lost<T>(x: T) -> T { return y; }", "E0300");
  CHECK_REJECTS("trait Shape { def area(s: Self) -> Float; }\ndef total<T>(xs: List<T>) -> Float { var sum = 0.0; for x in xs { sum += x.area(); } return sum; }", "E0300");
  CHECK_ACCEPTS("trait Shape { def area(s: Self) -> Float; }\ndef total<T: Shape>(xs: List<T>) -> Float { var sum = 0.0; for x in xs { sum += x.area(); } return sum; }");
  CHECK_REJECTS("def fresh<T>(a: T) -> T { return T(); }", "E0302");
  CHECK_REJECTS("def radius<T>(a: T) -> Float { return a.r; }", "E0304");
  CHECK_REJECTS("def neg<T>(a: T) -> T { return -a; }", "E0302");
  CHECK_REJECTS("import \"std:list\";\ndef top<T>(xs: List<T>) -> Option<T> { return largest(xs); }", "E0324");
  CHECK_ACCEPTS("import \"std:list\";\ndef top<T: Ordered>(xs: List<T>) -> Option<T> { return largest(xs); }\nprint(top([2, 1]));");
  // Number gives + - * / and the order; Integer adds % & | ^ << >>; both sides are the same type.
  CHECK_ACCEPTS("def below_zero<T: Number>(a: T) -> Bool { return a < 0; }\n"
                "def rem<T: Integer>(a: T, b: T) -> T { return a % b + (a & b) - (a & b); }\n"
                "print(below_zero(-2.5), rem(17, 5), rem(u8(17), u8(5)));");
  CHECK_REJECTS("def rem<T: Number>(a: T, b: T) -> T { return a % b; }", "E0302");
  CHECK_REJECTS("def add<T: Number>(a: T, n: Int) -> T { return a + n; }", "E0302");
  CHECK_REJECTS("def rem<T: Integer>(a: T) -> T { return a % 2; }\nprint(rem(2.5));", "E0324");
  // A whole number from 0 to 127 is a value of every Number; other literals are not.
  CHECK_ACCEPTS("def sum_of<T: Number>(xs: List<T>) -> T { var all: T = 0; for x in xs { all = all + x; } return all; }\n"
                "print(sum_of([u8(200), u8(50)]), sum_of([1.5]));");
  CHECK_REJECTS("def big<T: Number>(a: T) -> T { return a + 300; }", "E0102");
  CHECK_REJECTS("def half<T: Number>(a: T) -> T { return a * 0.5; }", "E0302");
  // A trait's functions are called through the type parameter.
  CHECK_ACCEPTS("trait Fresh { def fresh() -> Self; }\nstruct Box { n: Int }\ndef Box.fresh() -> Box { return Box(0); }\n"
                "def make<T: Fresh>(like: T) -> T { return T.fresh(); }\nprint(make(Box(5)).n);");
  {
    // One report for a mistake in the body, where it is written, and none more at the uses.
    const std::vector<std::string> found = codes("def biggest<T>(xs: List<T>, least: T) -> T { var best = least; for x in xs { if (best < x) { best = x; } } return best; }\nlet a: List<Int> = [1, 2];\nprint(biggest(a, 0));\nprint(biggest([\"b\"], \"a\"));");
    CHECK_MSG(found.size() == 1 && found[0] == "E0302", "found: " << join(found));
  }
  // What the copy for the types it is used with still checks: `==` on a function.
  CHECK_REJECTS("def has<T>(xs: List<T>, x: T) -> Bool { for y in xs { if (y == x) { return true; } } return false; }\n"
                "def one(n: Int) -> Int { return n; }\nlet fs: List<Fn(Int) -> Int> = [one];\nprint(has(fs, one));", "E0302");
}

TEST(format, traits_and_bounds_are_printed_as_they_are_written) {
  const std::string text =
      "// What a shape can tell.\ntrait Shape {\n  def area(s: Self) -> Float;\n  // A copy, larger or smaller.\n"
      "  def scaled(s: Self, by: Float) -> Self;\n  def grow(inout s: Self, by: Float);\n  def show(s: Self) with io;\n}\n\n"
      "private trait Named {\n  def name(x: Self) -> String;\n}\n\n"
      "struct Sorted<T: Ordered> {\n  items: List<T>,\n}\n\n"
      "enum Heap<T: Ordered, U> {\n  Leaf,\n  Node(T, U),\n}\n\n"
      "def tell<T: Shape + Named, U: Number>(x: T, n: U) -> String {\n  return x.name();\n}\n";
  CHECK_EQ(formatted(text), text);
  CHECK_EQ(formatted("trait A{def f(x:Self)->Int;def g(x:Self);}\n"), std::string("trait A {\n  def f(x: Self) -> Int;\n  def g(x: Self);\n}\n"));
  // `trait` is a word of its own only where a trait is declared.
  CHECK_ACCEPTS("let trait = 3;\nprint(trait + 1);");
}

TEST(checker, a_case_may_have_a_condition_read_with_its_names) {
  const std::string decl = "enum Shape { Circle(Float), Rect(Float, Float), Empty }\nlet s = Rect(1, 2);\nlet n = 3;\nlet b = true;\n";
  CHECK_ACCEPTS(decl + "match (s) { Circle(r) if r > 1.0 => { print(r); } Circle(r) => { } _ => { } }");
  CHECK_ACCEPTS(decl + "match (s) { Rect(w, h) if w > h => { print(w); } Rect(w, h) if w < h => { print(h); } _ => { } }");
  CHECK_ACCEPTS(decl + "print(match (n) { _ if n < 0 => \"neg\", 0 => \"zero\", _ => \"pos\", });");
  CHECK_ACCEPTS(decl + "match (n) { 1 | 2 if b => { } 1 => { } _ => { } }");
  CHECK_ACCEPTS(decl + "match (b) { true if n > 2 => { } true => { } false => { } }");
  CHECK_ACCEPTS(decl + "let o: Option<Int> = Some(2);\nmatch (o) { Some(v) if v > n => { print(v); } Some(v) => { } None => { } }");
  CHECK_ACCEPTS(decl + "let f = fn(k: Int) => match (k) { _ if k > n => 1, _ => 0, };\nprint(f(5));");
  // A case with a condition does not cover its variant or value: a case without one
  // follows it, or `_` does.
  CHECK_REJECTS(decl + "match (s) { Circle(r) if r > 1.0 => { } Rect(w, h) => { } Empty => { } }", "E0311");
  CHECK_REJECTS(decl + "match (n) { _ if n > 0 => { } }", "E0311");
  CHECK_REJECTS(decl + "print(match (n) { _ if n > 0 => 1, });", "E0311");
  CHECK_REJECTS(decl + "match (b) { true if b => { } false => { } }", "E0311");
  // After the case without one, a case with one is never reached.
  CHECK_REJECTS(decl + "match (s) { Circle(r) => { } Circle(r) if r > 1.0 => { } _ => { } }", "E0311");
  CHECK_REJECTS(decl + "match (n) { 1 => { } 1 if b => { } _ => { } }", "E0311");
  CHECK_REJECTS(decl + "match (s) { _ if b => { } _ => { } Empty => { } }", "E0311");
  // The condition is a Bool, and knows the names of its own case only.
  CHECK_REJECTS(decl + "match (n) { 1 if 3 => { } _ => { } }", "E0302");
  CHECK_REJECTS(decl + "match (s) { Circle(r) if r => { } _ => { } }", "E0302");
  CHECK_REJECTS(decl + "match (s) { Empty if r > 1.0 => { } _ => { } }", "E0300");
}

TEST(checker, a_case_looks_inside_the_value_a_variant_holds) {
  const std::string decl =
      "enum Shape { Circle(Float), Rect(Float, Float), Dot }\nlet o: Option<Shape> = Some(Dot);\nlet r: Result<Int, String> = Ok(3);\n"
      "let pp: Option<Option<Bool>> = None;\n";
  CHECK_ACCEPTS(decl + "match (o) { Some(Circle(r)) => { print(r); } Some(Rect(w, h)) => { print(w + h); } Some(Dot) => { } None => { } }");
  CHECK_ACCEPTS(decl + "match (o) { Some(Circle(r)) => { } Some(s) => { } None => { } }");
  CHECK_ACCEPTS(decl + "match (r) { Ok(0) => { } Ok(1 .. 10) => { } Ok(n) => { } Err(\"\") => { } Err(e) => { } }");
  CHECK_ACCEPTS(decl + "match (pp) { Some(Some(true)) => { } Some(Some(false)) => { } Some(None) => { } None => { } }");
  CHECK_ACCEPTS(decl + "match (pp) { Some(Some(x)) => { print(x); } Some(None) => { } None => { } }");
  CHECK_ACCEPTS(decl + "match (o) { Some(Circle(_)) | None => { } _ => { } }");
  CHECK_ACCEPTS(decl + "match (o) { Some(Dot) => { print(Dot); } _ => { } }");
  CHECK_ACCEPTS(decl + "match (r) { Ok(x) if x > 1 => { } Ok(0) => { } _ => { } }");
  CHECK_ACCEPTS(decl + "let t = match (o) { Some(Circle(r)) => r, Some(Rect(w, _)) => w, _ => 0.0, };\nprint(t);");
  // A name inside the parentheses is the variant of that name where the value there has one.
  CHECK_ACCEPTS("private enum Light { Red, Green(Int) }\nlet o: Option<Light> = Some(Red);\n"
                "print(match (o) { Some(Red) => 0, Some(Green(n)) => n, None => -1, });");
  // The cases that look inside a variant take all of it only together.
  CHECK_REJECTS(decl + "match (o) { Some(Circle(r)) => { print(r); } Some(Rect(w, h)) => { } None => { } }", "E0311");
  CHECK_REJECTS(decl + "match (r) { Ok(0) => { } Err(e) => { } }", "E0311");
  CHECK_REJECTS(decl + "match (pp) { Some(Some(true)) => { } Some(None) => { } None => { } }", "E0311");
  // A case after those that take every value it takes is never reached.
  CHECK_REJECTS(decl + "match (o) { Some(s) => { } Some(Circle(r)) => { } None => { } }", "E0311");
  CHECK_REJECTS(decl + "match (o) { Some(Circle(_)) => { } Some(Circle(r)) => { } _ => { } }", "E0311");
  CHECK_REJECTS(decl + "match (o) { Some(Circle(r)) => { } Some(Rect(w, h)) => { } Some(Dot) => { } Some(s) => { } None => { } }",
                "E0311");
  // What stands inside is of the type of the value there.
  CHECK_REJECTS(decl + "match (o) { Some(Square(r)) => { } _ => { } }", "E0311");
  CHECK_REJECTS(decl + "match (o) { Some(Circle(r, q)) => { } _ => { } }", "E0311");
  CHECK_REJECTS(decl + "match (o) { Some(3) => { } _ => { } }", "E0311");
  CHECK_REJECTS(decl + "match (r) { Ok(\"a\") => { } _ => { } }", "E0311");
  CHECK_REJECTS(decl + "match (r) { Ok(1 .. 1) => { } _ => { } }", "E0311");
  // Each way of a case with `|` names the same values, and a name is given once.
  CHECK_REJECTS(decl + "match (o) { Some(Circle(r)) | None => { } _ => { } }", "E0311");
  CHECK_REJECTS(decl + "match (o) { Some(Rect(x, x)) => { } _ => { } }", "E0305");
}

TEST(checker, a_case_takes_one_of_several_values_at_a_place_and_each_way_names_the_same_values) {
  const std::string decl =
      "enum Shape { Circle(Float), Rect(Float, Float), Dot }\nlet o: Option<Shape> = Some(Dot);\nlet r: Result<Int, String> = Ok(3);\n"
      "let pp: Option<Option<Bool>> = None;\n";
  // `|` inside the parentheses, at any depth; the cases cover the value together.
  CHECK_ACCEPTS(decl + "match (o) { Some(Circle(_) | Dot) => { } Some(Rect(_, _)) => { } None => { } }");
  CHECK_ACCEPTS(decl + "match (r) { Ok(0 | 1 | 5 .. 9) => { } Ok(n) => { print(n); } Err(\"\" | \"none\") => { } Err(_) => { } }");
  CHECK_ACCEPTS(decl + "match (pp) { Some(Some(true | false)) => { } Some(None) | None => { } }");
  // Each way names the same values, each of one type; a condition reads them.
  CHECK_ACCEPTS(decl + "match (o) { Some(Circle(x) | Rect(x, _)) => { print(x); } Some(Dot) | None => { } }");
  CHECK_ACCEPTS(decl + "match (o) { Some(Circle(x)) | Some(Rect(_, x)) if x > 1.0 => { print(x); } _ => { } }");
  CHECK_ACCEPTS(decl + "let t = match (o) { Some(Rect(w, h) | Rect(h, w)) if w > h => w, _ => 0.0, };\nprint(t);");
  // A value no case takes, and a way that the ways before it take.
  CHECK_REJECTS(decl + "match (o) { Some(Circle(_) | Dot) => { } None => { } }", "E0311");
  CHECK_REJECTS(decl + "match (r) { Ok(1 | 1) => { } _ => { } }", "E0311");
  CHECK_REJECTS(decl + "match (o) { Some(_ | Dot) => { } _ => { } }", "E0311");
  // Ways that name different values, or one value of two types.
  CHECK_REJECTS(decl + "match (o) { Some(Circle(x) | Dot) => { } _ => { } }", "E0311");
  CHECK_REJECTS(decl + "match (o) { Some(Dot) | Some(Circle(x)) => { } _ => { } }", "E0311");
  CHECK_REJECTS(decl + "match (r) { Ok(x) | Err(x) => { } }", "E0311");
  // The messages say which way and which name.
  std::vector<Diagnostic> found;
  (void)Engine::check(decl + "match (r) { Ok(x) | Err(x) => { } }\nmatch (o) { Some(Circle(x) | Dot) => { } _ => { } }\n"
                             "match (r) { Ok(1 | 2 | 1) => { } _ => { } }\n",
                      found);
  std::string messages;
  for (const Diagnostic& d : found) messages += d.message + "\n";
  CHECK_MSG(messages.find("`x` is Int in the first way of the case, and String in this one") != std::string::npos, messages);
  CHECK_MSG(messages.find("this way of the case does not name `x`, which its first way names") != std::string::npos, messages);
  CHECK_MSG(messages.find("`Ok(1)`, one way of this case, is never reached") != std::string::npos, messages);
  // A part the ways share is reported once.
  std::vector<Diagnostic> once;
  (void)Engine::check(decl + "enum Two { T(Shape, Int) }\nlet two = T(Dot, 0);\nmatch (two) { T(Square(_), 1 | 2) => { } _ => { } }\n", once);
  std::size_t square = 0;
  for (const Diagnostic& d : once) square += d.message.find("`Square` is not a variant") != std::string::npos ? 1 : 0;
  CHECK_EQ(square, std::size_t{1});
  // Each `|` multiplies the ways: a case takes at most 256.
  const std::string wide = "enum Wide { W(Int, Int, Int, Int, Int, Int, Int, Int, Int) }\nlet w = W(0, 0, 0, 0, 0, 0, 0, 0, 0);\n";
  CHECK_ACCEPTS(wide + "match (w) { W(0 | 1, 0 | 1, 0 | 1, 0 | 1, 0 | 1, 0 | 1, 0 | 1, 0 | 1, _) => { } _ => { } }");
  CHECK_REJECTS(wide + "match (w) { W(0 | 1, 0 | 1, 0 | 1, 0 | 1, 0 | 1, 0 | 1, 0 | 1, 0 | 1, 0 | 1) => { } _ => { } }", "E0311");
}

TEST(format, a_match_is_printed_with_a_case_on_each_line) {
  const std::string text =
      "def kind(b: U8) -> String {\n  return match (b) {\n    48 .. 58 => \"digit\",\n    65 .. 91 | 97 .. 123 => \"letter\",\n"
      "    // white space\n    9 | 10 | 32 => \"space\",\n    _ => \"other\",\n  };\n}\n\n"
      "def word(n: Int) -> String {\n  match (n) {\n    0 => {\n      return \"zero\";\n    }\n    -1 | 1 => {\n      return \"one\";\n    }\n"
      "    _ => {\n      return \"many\";\n    }\n  }\n}\n\n"
      "let t = match (kind(55)) {\n  \"digit\" => match (word(1)) {\n    \"one\" => true,\n    _ => false,\n  },\n  _ => false,\n};\n";
  CHECK_EQ(formatted(text), text);
  CHECK_EQ(formatted("let x = match (n) { 0 => 1, _ => 2 };\n"), std::string("let x = match (n) {\n  0 => 1,\n  _ => 2,\n};\n"));
  CHECK_EQ(formatted("match (e) { A|B => { } C(x) => { } }\n"), std::string("match (e) {\n  A | B => {\n  }\n  C(x) => {\n  }\n}\n"));
}

TEST(format, a_private_field_is_printed_as_it_is_written) {
  const std::string text = "struct Tally {\n  private counts: Map<String, Int>,\n  label: String,\n  private: Int,\n}\n";
  CHECK_EQ(formatted(text), text);
  CHECK_EQ(formatted("struct S { private  a: Int; b: Int }\n"), std::string("struct S {\n  private a: Int,\n  b: Int,\n}\n"));
}

TEST(format, a_long_constant_list_is_written_as_many_items_to_a_line_as_fit) {
  const std::string items =
      "0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, "
      "0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174";
  const std::string text =
      "const SHORT: List<Int> = [1, 2, 3];\nprivate const ROUND: List<U32> = [\n"
      "  0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,\n"
      "  0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174\n"
      "];\n";
  CHECK_EQ(formatted(text), text);
  CHECK_EQ(formatted("const SHORT: List<Int> = [1,2,3];\nprivate const ROUND: List<U32> = [" + items + "];\n"), text);
}

TEST(format, a_map_is_printed_as_it_is_written) {
  const std::string text =
      "let m = [\"b\": 2, \"a\": 1];\nlet e: Map<Int, String> = [:];\nlet n = [1: [2: 3], 4: [:]];\n\n"
      "const PORTS: Map<String, Int> = [\n"
      "  \"http\": 80, \"https\": 443, \"ssh\": 22, \"smtp\": 25, \"dns\": 53, \"imap\": 143, \"pop3\": 110, \"ntp\": 123,\n"
      "  \"ldap\": 389, \"snmp\": 161\n"
      "];\n";
  CHECK_EQ(formatted(text), text);
  CHECK_EQ(formatted("let m = [\"b\":2,\"a\" : 1,];\nlet e: Map<Int, String> = [ : ];\nlet n = [1:[2:3],4:[:]];\n"
                     "const PORTS: Map<String, Int> = [\"http\": 80, \"https\": 443, \"ssh\": 22, \"smtp\": 25, \"dns\": 53, "
                     "\"imap\": 143, \"pop3\": 110, \"ntp\": 123, \"ldap\": 389, \"snmp\": 161];\n"),
           text);
}

TEST(format, an_array_is_printed_as_it_is_written) {
  const std::string text =
      "const K: Array<U32, 8> = [0; 8];\n\ndef f(xs: Array<Float, 4>) -> Array<Float, 4> {\n  return [xs[0]; 4];\n}\n\n"
      "def main() {\n  let a: Array<Array<Int, 2>, K_N> = [[1, 2]; 3];\n}\n\nconst K_N = 3;\n";
  CHECK_EQ(formatted(text), text);
  CHECK_EQ(formatted("const K:Array<U32,8>=[0;8];\ndef f(xs:Array<Float,4>)->Array<Float,4>{return [xs[0];4];}\n"
                     "def main(){let a:Array<Array<Int,2>,K_N>=[[1,2];3];}\nconst K_N=3;\n"),
           text);
}

TEST(format, imports_of_packages_and_names_through_modules_are_printed_as_they_are_written) {
  const std::string text =
      "import \"geometry:lib\" as geo;\nprivate import \"text:words\" as words;\n\n"
      "def area<S: geo.shapes.Shape>(c: geo.shapes.Circle, s: S) -> Float {\n  return geo.shapes.area(c) + geo.shapes.SIDES;\n}\n";
  CHECK_EQ(formatted(text), text);
}

TEST(checker, a_private_import_names_the_file_it_imports) {
  CHECK_REJECTS("private import \"geometry:lib\";\n", "E0214");
  CHECK_REJECTS("private actor A {\n}\n", "E0214");
}

TEST(format, a_case_that_looks_inside_a_variant_is_printed_as_it_is_written) {
  const std::string text =
      "def simplify(e: Expr) -> Expr {\n  return match (e) {\n    Add(Num(0), x) => x,\n    Mul(_, Num(0)) => Num(0),\n"
      "    Neg(Neg(x)) => x,\n    _ => e,\n  };\n}\n\n"
      "match (r) {\n  Ok(1 .. 10) | Err(\"\") => {\n  }\n  Some(Some(true)) => {\n  }\n  _ => {\n  }\n}\n";
  CHECK_EQ(formatted(text), text);
  CHECK_EQ(formatted("match (o) { Some( Circle( r ) ) => { } _ => { } }\n"),
           std::string("match (o) {\n  Some(Circle(r)) => {\n  }\n  _ => {\n  }\n}\n"));
}

TEST(format, an_extern_block_is_printed_as_it_is_written) {
  const std::string text =
      "// From the system.\nextern \"<cmath>\" {\n  def root(x: Float) -> Float = \"std::sqrt\";\n}\n\n"
      "extern \"geo.hpp\", \"geo.cpp\", \"more.cpp\" {\n  // In place.\n  def scale(inout xs: List<Float>, by: Float) = \"geo::scale\";\n"
      "  def log(line: String) with io;\n  def count(data: Bytes) -> Int;\n}\n\n"
      "def main() {\n  print(root(2.0));\n}\n";
  CHECK_EQ(formatted(text), text);
  CHECK_EQ(formatted("// From the system.\nextern \"<cmath>\"{def root(x:Float)->Float=\"std::sqrt\";}\n"
                     "extern \"geo.hpp\",\"geo.cpp\",\"more.cpp\"{\n// In place.\ndef scale(inout xs:List<Float>,by:Float)=\"geo::scale\";"
                     "def log(line:String) with io;def count(data:Bytes)->Int=\"count\";}\n"
                     "def main(){print(root(2.0));}\n"),
           text);
  // Two blocks for one header stay two blocks.
  const std::string two = "extern \"a.hpp\" {\n  def f();\n}\n\nextern \"a.hpp\" {\n  def g();\n}\n";
  CHECK_EQ(formatted(two), two);
}

TEST(format, an_exported_function_is_printed_as_it_is_written) {
  const std::string text = "// Called from C.\nexport def add(a: Int, b: Int) -> Int {\n  return a + b;\n}\n\n"
                           "export def note(line: String) with io {\n  print(line);\n}\n";
  CHECK_EQ(formatted(text), text);
  CHECK_EQ(formatted("// Called from C.\nexport   def add(a:Int,b:Int)->Int{return a+b;}\nexport def note(line:String) with io {print(line);}\n"),
           text);
}

TEST(format, a_case_with_several_values_at_a_place_is_printed_as_it_is_written) {
  const std::string text =
      "match (o) {\n  Some(Circle(x) | Rect(x, _)) if x > 1.0 => {\n    print(x);\n  }\n"
      "  Some(Some(true | false)) | None => {\n  }\n  Ok(0 | 1 .. 10 | -3) => {\n  }\n  _ => {\n  }\n}\n";
  CHECK_EQ(formatted(text), text);
  CHECK_EQ(formatted("match (r) { Ok( 0|1 ) => { } _ => { } }\n"), std::string("match (r) {\n  Ok(0 | 1) => {\n  }\n  _ => {\n  }\n}\n"));
}

TEST(format, a_case_with_a_condition_is_printed_after_its_names) {
  const std::string text =
      "def kind(s: Shape) -> String {\n  return match (s) {\n    Circle(r) if r > 2.0 => \"big\",\n    Circle(r) => \"small\",\n    _ => \"other\",\n  };\n}\n\n"
      "match (n) {\n  1 | 2 if n > limit => {\n    print(n);\n  }\n  _ => {\n  }\n}\n";
  CHECK_EQ(formatted(text), text);
  CHECK_EQ(formatted("match (n) { _ if n>0&&b => { } _ => { } }\n"), std::string("match (n) {\n  _ if n > 0 && b => {\n  }\n  _ => {\n  }\n}\n"));
}

TEST(format, private_declarations_and_named_imports_are_printed_as_they_are_written) {
  const std::string text =
      "import \"lib/shapes.conforma\" as shapes;\nimport \"std:list\" as list;\n\nprivate const SCALE = 2.0;\n\n"
      "private struct Mark {\n  at: shapes.Circle,\n}\n\nprivate enum Light {\n  Red,\n  Green,\n}\n\n"
      "// Doubles.\nprivate def twice(x: Float) -> Float {\n  return x * SCALE;\n}\n\n"
      "private def Mark.radius(m: Mark) -> Float {\n  return m.at.r;\n}\n\n"
      "def main() {\n  let m = Mark(at: shapes.Circle(r: twice(1.0)));\n  let held: List<shapes.Tagged<Int>> = [shapes.tagged(\"n\", 1)];\n"
      "  print(m.radius(), shapes.LIMIT, shapes.area(shapes.Nothing), len(held));\n}\n";
  CHECK_EQ(formatted(text), text);
  CHECK_EQ(formatted("private   def f( ) { }\n"), std::string("private def f() {\n}\n"));
  CHECK_EQ(formatted("import \"a.conforma\"   as  a ;\n"), std::string("import \"a.conforma\" as a;\n"));
  // Checked, a piece of text is still printed as it is written, and stands when checked again.
  const std::string chunk =
      "private def helper(n: Int) -> Int {\n  return n + 1;\n}\n\nprivate struct Mark {\n  n: Int,\n}\n\n"
      "private def Mark.next(m: Mark) -> Mark {\n  return Mark(n: helper(m.n));\n}\n\nprint(Mark(n: 1).next());\n";
  std::vector<Diagnostic> diagnostics;
  const auto program = parse(chunk, diagnostics);
  join_library(*program, diagnostics);
  Checker checker;
  CHECK(checker.check(*program, diagnostics));
  CHECK(diagnostics.empty());
  CHECK_EQ(format(*program), chunk);
}

TEST(checker, an_inout_argument_lends_a_variable_to_a_function) {
  const std::string fill = "def fill(inout xs: List<Int>, n: Int) -> Int { for i in 0 .. n { append(xs, i); } return len(xs); }\n";
  const std::string bump = "def bump(inout n: Int) -> Int { n += 1; return n; }\n";
  // A variable, a field, an item and an entry can be lent; the parameter is changed like a `var`.
  CHECK_ACCEPTS(fill + "var xs: List<Int> = [];\nfill(inout xs, 3);\nprint(xs);");
  CHECK_ACCEPTS(fill + "struct Shelf { items: List<Int> }\nvar s = Shelf([1]);\nfill(inout s.items, 2);\n"
                       "var rows: List<List<Int>> = [[1], [2]];\nfill(inout rows[1], 2);\n"
                       "var m: Map<String, List<Int>> = map();\nm[\"a\"] = [];\nfill(inout m[\"a\"], 1);");
  CHECK_ACCEPTS(fill + "def twice(inout xs: List<Int>) { fill(inout xs, 1); fill(inout xs, 1); }");
  // The call is the statement, or the whole value that is stored, returned, tested or matched; a `try` may stand in front.
  const std::string more = "def more(inout n: Int) -> Bool { n += 1; return n < 5; }\n";
  CHECK_ACCEPTS(bump + more + "var k = 0;\nlet a = bump(inout k);\nif (more(inout k)) { print(a, k); }\nwhile (more(inout k)) { }\nk = bump(inout k);");
  CHECK_ACCEPTS("def next(inout at: Int) -> Result<Int, String> { at += 1; return Ok(at); }\n"
                "def g() -> Result<Int, String> { var at = 0; let n = try next(inout at); try next(inout at); return next(inout at); }\n"
                "def h(inout at: Int) -> Int { match (next(inout at)) { Ok(n) => { return n; } Err(e) => { return 0; } } }");
  // Actor state is lent by its own handlers.
  CHECK_ACCEPTS("def add(inout total: Int, n: Int) { total += n; }\n"
                "actor Counter { state total: Int = 0; on Add(n: Int) -> Int { add(inout total, n); return total; } }");
  // Without `inout`, a parameter is a value of the function's own and is not changed.
  CHECK_REJECTS("def f(xs: List<Int>) { append(xs, 1); }", "E0307");
  // Both sides say it: the declaration and the call.
  CHECK_REJECTS(fill + "var xs: List<Int> = [];\nfill(xs, 3);", "E0320");
  CHECK_REJECTS("def g(n: Int) { }\nvar k = 1;\ng(inout k);", "E0320");
  CHECK_REJECTS(fill + "print(len(inout [1]));", "E0300");
  CHECK_REJECTS("var k = 1;\nlet xs = [inout k];", "E0320");
  CHECK_REJECTS("var xs = [1];\nprint(len(inout xs));", "E0320");
  // Only what can be changed is lent, and it is exactly the parameter's type.
  CHECK_REJECTS(fill + "let xs: List<Int> = [];\nfill(inout xs, 3);", "E0307");
  CHECK_REJECTS(fill + "def g(xs: List<Int>) { fill(inout xs, 1); }", "E0307");
  CHECK_REJECTS("def h(inout x: Float) { x = 1.5; }\nvar k = 1;\nh(inout k);", "E0302");
  CHECK_REJECTS(fill + "var xs: List<Float> = [];\nfill(inout xs, 3);", "E0302");
  // One call does not hold a variable twice, nor read it while it is lent.
  const std::string two = "def two(inout a: List<Int>, b: List<Int>) { append(a, len(b)); }\n"
                          "def both(inout a: List<Int>, inout b: List<Int>) { append(a, 1); append(b, 2); }\n";
  const std::string xs = "var xs: List<Int> = [1];\n";
  CHECK_ACCEPTS(two + xs + "var ys: List<Int> = [2];\ntwo(inout xs, ys);\nboth(inout xs, inout ys);\nlet seen = xs;\ntwo(inout xs, seen);");
  CHECK_REJECTS(two + xs + "two(inout xs, xs);", "E0320");
  CHECK_REJECTS(two + xs + "both(inout xs, inout xs);", "E0320");
  CHECK_REJECTS(two + "var rows: List<List<Int>> = [[1], [2]];\nboth(inout rows[0], inout rows[1]);", "E0320");
  CHECK_REJECTS(fill + xs + "fill(inout xs, len(xs));", "E0320");
  // The index of the lent place itself is read before the call: that is no second use.
  CHECK_ACCEPTS(fill + "var rows: List<List<Int>> = [[1], [2]];\nfill(inout rows[len(rows) - 1], 2);");
  // Inside a larger expression the order of the change would not be visible: such a call stands on its own.
  CHECK_REJECTS(bump + "var k = 0;\nprint(bump(inout k));", "E0320");
  CHECK_REJECTS(bump + "var k = 0;\nlet a = bump(inout k) + 1;", "E0320");
  CHECK_REJECTS(bump + "var k = 0;\nwhile (bump(inout k) < 3) { }", "E0320");
  CHECK_REJECTS(bump + "var k = 0;\nvar xs = [1, 2];\nxs[bump(inout k)] = 5;", "E0320");
  // A message carries copies, a qubit is already the caller's own, `main` is called by nobody.
  CHECK_REJECTS("actor A { on Put(inout x: Int) { x = 1; } }", "E0320");
  CHECK_REJECTS("def q(inout a: Qubit) { h a; }", "E0320");
  CHECK_REJECTS("def main(inout args: List<String>) { }", "E0319");
  CHECK_REJECTS("gate g(inout q) { h q; }", "E0320");
  // The formatter keeps the word on both sides.
  std::vector<Diagnostic> diagnostics;
  const std::string text = "def bump(inout n: Int, by: Int) {\n  n += by;\n}\n\nvar k = 0;\nbump(inout k, 2);\nvar rows = [[1]];\nlet n = try fill(inout rows[0], 1);\n";
  CHECK_EQ(format(*parse(text, diagnostics)), text);
  CHECK(diagnostics.empty());
  // `inout` is not a reserved word: it is one only in front of a name.
  CHECK_ACCEPTS("let inout = 3;\nprint(inout + 1);");
}

TEST(codegen, a_variable_read_for_the_last_time_moves_and_is_copied_everywhere_else) {
  // tests/native/moves.conforma runs these and more, natively and in the interpreter.
  const std::string cpp = cpp_of(R"(enum Tree {
  Leaf(Int),
  Node(List<Tree>),
}
def grow(n: Int) -> Tree {
  var kids: List<Tree> = [];
  var i = 0;
  while (i < n) {
    let kid = Leaf(i);
    kids.append(kid);
    i += 1;
  }
  return Node(kids);
}
def again(n: Int) -> List<List<Int>> {
  var rows: List<List<Int>> = [];
  let row: List<Int> = [n, n];
  var i = 0;
  while (i < 3) {
    rows.append(row);
    i += 1;
  }
  let both = [row, row];
  rows.append(both[1]);
  return rows;
}
def kept(o: Option<List<Int>>) -> Int {
  let held = o;
  match (held) {
    Some(xs) => {
      let copy = [held];
      return len(xs) + len(copy);
    }
    None => {
      return 0;
    }
  }
}
def arms(o: Option<List<Int>>) -> Int {
  let held = o;
  match (held) {
    Some(xs) => {
      let n = len(xs);
      let gone = held;
      return n + len(unwrap(gone));
    }
    None => {
      return 0;
    }
  }
}
def half(n: Int) -> Result<List<Int>, String> {
  if (n % 2 == 1) {
    return Err("odd");
  }
  return Ok([n / 2]);
}
def halves(n: Int) -> Result<List<Int>, String> {
  let xs = try half(n);
  return Ok(xs);
}
def same(xs: List<Int>) -> List<Int> {
  var ys = xs;
  ys = ys;
  return ys;
}
def deeper(n: Int) -> Tree {
  var t = Leaf(n);
  t = Node([t]);
  t = Node([t, t]);
  return t;
}
def walk(rows: List<List<Int>>) -> Int {
  let all = rows;
  var total = 0;
  for row in all {
    let seen = all;
    total += len(row) + len(seen);
  }
  let last = all;
  return total + len(last);
}
def table(names: List<String>) -> Map<String, List<String>> {
  var m: Map<String, List<String>> = map();
  for name in names {
    let entry = [name, name + name];
    m[name] = entry;
  }
  return m;
}
)");
  const auto moves = [&](const std::string& fn, const std::string& what) {
    return body_of(cpp, fn).find("std::move(" + what + ")") != std::string::npos;
  };
  // Declared in the loop, read once: each moves.
  CHECK(moves("grow", "v_kid"));
  CHECK(moves("grow", "v_kids"));
  // Declared before the loop, or read twice in one statement: copied.
  CHECK(!moves("again", "v_row"));
  CHECK(body_of(cpp, "again").find("push_back(v_row)") != std::string::npos);
  // While `xs`, which looks into `held`, is still read, `held` stays; after that it moves.
  CHECK(!moves("kept", "v_held"));
  CHECK(moves("arms", "v_held"));
  // What a call gave moves out of the `try`; a parameter never moves.
  CHECK(body_of(cpp, "halves").find("cf::held(std::move(") != std::string::npos);
  CHECK(moves("halves", "v_xs"));
  CHECK(!moves("same", "v_xs"));
  // `x = x;` keeps x; `t = Node([t]);` moves the old t into the new one, `[t, t]` copies.
  CHECK(!moves("same", "v_ys"));
  CHECK(body_of(cpp, "deeper").find("std::vector<T_Tree>{std::move(v_t)}") != std::string::npos);
  CHECK(body_of(cpp, "deeper").find("std::vector<T_Tree>{v_t, v_t}") != std::string::npos);
  // Read each time round inside the loop; moved once the loop is done.
  CHECK(body_of(cpp, "walk").find("v_seen = v_all;") != std::string::npos);
  CHECK(body_of(cpp, "walk").find("v_last = std::move(v_all);") != std::string::npos);
  CHECK(moves("table", "v_entry"));
}

TEST(codegen, a_case_of_a_match_on_a_value_of_its_own_moves_out_of_it_and_a_built_in_takes_a_last_read) {
  // tests/native/moves.conforma runs these, natively and in the interpreter.
  const std::string cpp = cpp_of(R"(def find(n: Int) -> Option<List<Int>> {
  if (n < 0) {
    return None;
  }
  return Some([n, n + 1]);
}
def found(n: Int) -> Result<List<Int>, String> {
  match (find(n)) {
    Some(xs) => {
      return Ok(xs);
    }
    None => {
      return Err("none");
    }
  }
}
def both(n: Int) -> List<List<Int>> {
  match (find(n)) {
    Some(xs) => {
      return [xs, xs];
    }
    None => {
      return [];
    }
  }
}
def guarded(n: Int) -> List<Int> {
  match (find(n)) {
    Some(xs) if len(xs) > 5 => {
      return [];
    }
    Some(xs) => {
      return xs;
    }
    None => {
      return [-1];
    }
  }
}
def looked(o: Option<List<Int>>) -> List<Int> {
  match (o) {
    Some(xs) => {
      return xs;
    }
    None => {
      return [];
    }
  }
}
def unpacked(s: String) -> String {
  let data = pack(s);
  let a: Result<String, String> = unpack(data);
  let b: Result<String, String> = unpack(data);
  return str(a) + " " + str(b);
}
)");
  const auto has = [&](const std::string& fn, const std::string& what) { return body_of(cpp, fn).find(what) != std::string::npos; };
  // What the call gave is the statement's own: the case's name refers into it, and its one read moves it.
  CHECK(has("found", "auto&& v_xs"));
  CHECK(has("found", "std::move(v_xs)"));
  // Read twice in one statement: copied.
  CHECK(has("both", "auto&& v_xs"));
  CHECK(!has("both", "std::move(v_xs)"));
  // A case with a condition: a later case may read the value again, so nothing moves out of it.
  CHECK(!has("guarded", "auto&& "));
  CHECK(!has("guarded", "std::move("));
  // A variable looked into: its parts stay where they are.
  CHECK(!has("looked", "auto&& "));
  CHECK(!has("looked", "std::move(v_xs)"));
  // A built-in reads its arguments where they are made; the last read of `data` moves into its box, a parameter never.
  CHECK(has("unpacked", "ctx.builtin(\"pack\", {cf::box(v_s), "));
  CHECK(has("unpacked", "ctx.builtin(\"unpack\", {cf::box(v_data), "));
  CHECK(has("unpacked", "ctx.builtin(\"unpack\", {cf::box(std::move(v_data)), "));
}

TEST(codegen, a_loop_walks_a_string_or_a_map_where_it_is_unless_the_body_changes_it) {
  // tests/native/walks.conforma runs these and more, natively and in the interpreter.
  const std::string cpp = cpp_of(R"(def total(s: String) -> Int {
  var n = 0;
  for c in bytes(s) {
    n = n + int(c);
  }
  return n;
}
def changed(s: String) -> String {
  var t = s;
  for c in bytes(t) {
    t = t + "!";
  }
  return t;
}
def sums(m: Map<String, Int>) -> Int {
  var n = 0;
  for k in keys(m) {
    n = n + m[k] * len(k);
  }
  for v in m.values() {
    n = n + v;
  }
  return n;
}
def grows(m: Map<String, Int>) -> Map<String, Int> {
  var g = m;
  for k in g.keys() {
    g[k + k] = g[k] + 1;
  }
  return g;
}
)");
  const auto has = [&](const std::string& fn, const std::string& what) { return body_of(cpp, fn).find(what) != std::string::npos; };
  // `bytes(s)` makes no list: the loop reads the string's bytes, where the string is when the body leaves it alone.
  CHECK(has("total", "const std::string& list"));
  CHECK(!has("total", "cf::bytes("));
  CHECK(has("changed", "const std::string list"));
  CHECK(!has("changed", "const std::string& list"));
  // `keys(m)` and `values(m)` make no list either, and `m[k]` is the entry the loop is at, not a lookup.
  CHECK(has("sums", ".positions()"));
  CHECK(has("sums", ".key_at("));
  CHECK(has("sums", ".value_at("));
  CHECK(!has("sums", ".keys()"));
  CHECK(!has("sums", ".values()"));
  CHECK(!has("sums", "cf::map_at("));
  // A body that changes the map walks a copy of its keys, as before.
  CHECK(has("grows", "(v_g).keys()"));
  CHECK(has("grows", "cf::map_at("));
}

TEST(codegen, a_constant_list_is_one_vector_built_when_the_program_starts) {
  // tests/native/consts.conforma runs these and more, natively and in the interpreter.
  const std::string cpp = cpp_of(R"(const K = 2;
const A: List<List<Int>> = [B, [K]];
const B: List<Int> = [1, K];
def pick(i: Int) -> Int {
  return B[i] + len(A);
}
print(pick(1));
)");
  const auto has = [&](const std::string& fn, const std::string& what) { return body_of(cpp, fn).find(what) != std::string::npos; };
  // Each is one vector, declared before the functions, B first since A names it...
  const std::size_t b = cpp.find("std::vector<std::int64_t> k0_B;");
  const std::size_t a = cpp.find("std::vector<std::vector<std::int64_t>> k1_A;");
  CHECK(b != std::string::npos);
  CHECK(a != std::string::npos);
  CHECK(b < a);
  CHECK(a < cpp.find(" fn_pick("));
  // ...built when the program starts, before its first statement...
  const std::size_t start = cpp.find("void program_main(cf::Ctx& ctx) {");
  CHECK(start != std::string::npos);
  CHECK(cpp.find("k0_B = ", start) < cpp.find("k1_A = ", start));
  CHECK(cpp.find("k1_A = ", start) < cpp.find("fn_pick(ctx", start));
  // ...and read where it is: the function builds no list of its own.
  CHECK(has("pick", "cf::at(k0_B, "));
  CHECK(has("pick", "cf::len(k1_A)"));
  CHECK(!has("pick", "std::vector<"));
}

TEST(codegen, an_array_is_a_std_array_and_its_copies_are_made_in_place) {
  // tests/native/arrays.conforma runs these and more, natively and in the interpreter.
  const std::string cpp = cpp_of(R"(struct Cell {
  hits: Array<Int, 3>,
}
def total(xs: Array<Int, 3>) -> Int {
  var s = 0;
  for x in xs {
    s += x;
  }
  return s;
}
def grid() -> Array<Array<Float, 2>, 2> {
  return [[0.0; 2]; 2];
}
def as_list(xs: Array<Int, 3>) -> List<Int> {
  return xs;
}
print(total([1, 2, 3]), grid(), Cell([0; 3]), as_list([4; 3]));
)");
  const auto has = [&](const std::string& fn, const std::string& what) { return body_of(cpp, fn).find(what) != std::string::npos; };
  // An array is held where it is, with no allocation: in a field, a parameter, a result.
  CHECK(cpp.find("std::array<std::int64_t, 3> f_hits") != std::string::npos);
  CHECK(cpp.find("fn_total(cf::Ctx& ctx, const std::array<std::int64_t, 3>& v_xs)") != std::string::npos);
  CHECK(!has("total", "std::vector<"));
  // `[x; N]` makes its N copies in place, the inner array first.
  CHECK(has("grid", "cf::filled<std::array<double, 2>, 2>(cf::filled<double, 2>(0.0))"));
  // An array where a list is wanted is copied into one.
  CHECK(has("as_list", "std::vector<std::int64_t>"));
}

TEST(codegen, a_map_literal_sets_its_entries_and_a_constant_map_is_built_when_the_program_starts) {
  // tests/native/map_literals.conforma runs these and more, natively and in the interpreter.
  const std::string cpp = cpp_of(R"(const PORTS: Map<String, Int> = ["http": 80, "https": 443];
def port(s: String) -> Int {
  return PORTS[s];
}
def pair(a: String) -> Map<String, Int> {
  return [a: 1, "z": port(a)];
}
print(pair("http"), len(pair("https")));
)");
  const auto has = [&](const std::string& fn, const std::string& what) { return body_of(cpp, fn).find(what) != std::string::npos; };
  // The constant is one map, declared before the functions and built when the program starts...
  const std::size_t declared = cpp.find("cf::Map<std::string, std::int64_t> k0_PORTS;");
  CHECK(declared != std::string::npos);
  CHECK(declared < cpp.find(" fn_port("));
  const std::size_t start = cpp.find("void program_main(cf::Ctx& ctx) {");
  CHECK(start != std::string::npos);
  CHECK(cpp.find("k0_PORTS = ", start) < cpp.find("fn_pair(ctx", start));
  // ...and read where it is.
  CHECK(has("port", "cf::map_at(k0_PORTS, "));
  CHECK(!has("port", "slot("));
  // A literal sets each entry in place, key before value, in the order they are written.
  CHECK(has("pair", "made.slot(key) = INT64_C(1);"));
  CHECK(has("pair", "made.slot(key) = fn_port(ctx"));
  CHECK(body_of(cpp, "pair").find("INT64_C(1)") < body_of(cpp, "pair").find("fn_port(ctx"));
}

TEST(codegen, a_function_written_in_cpp_is_called_through_a_function_that_turns_its_exceptions_into_errors) {
  // tests/native/compiled/extern.conforma compiles, links and runs these, natively and in WebAssembly.
  const std::string cpp = cpp_of(R"(extern "<cmath>" {
  def root(x: Float) -> Float = "std::sqrt";
}
extern "geo.hpp", "geo.cpp" {
  def scale(inout xs: List<Float>, by: Float) = "geo::scale";
  def total(xs: List<Float>) -> Float;
}
extern "<cmath>" {
  def cube(x: Float) -> Float = "std::cbrt";
}
var xs: List<Float> = [1.0];
scale(inout xs, 2.0);
print(root(total(xs)), cube(8.0));
)");
  const auto has = [&](const std::string& fn, const std::string& what) { return body_of(cpp, fn).find(what) != std::string::npos; };
  // Each header is included once, before the runtime: a header of the system as it is
  // written, another by its absolute path, made from the directory of the file that names it.
  const std::size_t runtime = cpp.find("#include \"conforma/native.hpp\"");
  const std::size_t cmath = cpp.find("#include <cmath>\n");
  CHECK(cmath != std::string::npos && cmath < runtime);
  CHECK(cpp.find("#include <cmath>\n", cmath + 1) == std::string::npos);
  const std::size_t geo = cpp.find("#include \"" + (std::filesystem::current_path() / "geo.hpp").lexically_normal().string() + "\"\n");
  CHECK(geo != std::string::npos && geo < runtime);
  // The call is made by the C++ name, with the program's own types; a result is turned
  // into the type the program has for it, an exception into an error at the declaration.
  CHECK(cpp.find("static double fn_root(cf::Ctx& ctx, double v_x) {") != std::string::npos);
  CHECK(has("root", "return static_cast<double>(std::sqrt(v_x));"));
  CHECK(has("root", "catch (const cf::Failure&)"));
  CHECK(has("root", "catch (const std::exception& e)"));
  CHECK(has("root", "the C++ function `std::sqrt` failed: "));
  // `inout` hands C++ the caller's own list; a function that gives nothing gives Unit.
  CHECK(cpp.find("static cf::Unit fn_scale(cf::Ctx& ctx, std::vector<double>& v_xs, double v_by) {") != std::string::npos);
  CHECK(has("scale", "geo::scale(v_xs, v_by);"));
  CHECK(has("scale", "return {};"));
  // Without a C++ name, the function is called by its own.
  CHECK(has("total", "static_cast<double>(total(v_xs))"));
}

TEST(codegen, an_exported_function_is_called_from_c_by_its_name) {
  // tests/native/exported/exported.conforma is built so, natively and in WebAssembly, and
  // called from C and JavaScript.
  const std::string source = R"(print("started");
export def add(a: Int, b: Int) -> Int {
  return a + b;
}
export def greet(name: String) -> String {
  return "hello, " + name;
}
export def scaled(xs: List<F32>, by: F32) -> List<F32> {
  return xs;
}
export def note(line: String) {
  print(line);
}
export def is_even(n: I32) -> Bool {
  return n % 2 == 0;
}
)";
  const std::string cpp = cpp_of(source, true);
  // A library has no `main`: the program is built at the first call, by conforma_program.
  CHECK(cpp.find("int main(") == std::string::npos);
  CHECK(cpp.find("void conforma_program(cf::Program& program) {") != std::string::npos);
  // Each exported function is a C function of its name that calls the program's function in
  // the context the runtime keeps, and gives 0 after an error.
  const std::size_t add = cpp.find("extern \"C\" std::int64_t add(std::int64_t p_a, std::int64_t p_b) {\n");
  CHECK(add != std::string::npos);
  const std::string add_body = cpp.substr(add, cpp.find("\n}\n", add) - add);
  CHECK(add_body.find("cf::ExportCall call(&conforma_program);") != std::string::npos);
  CHECK(add_body.find("const std::int64_t made = fn_add(*ctx, p_a, p_b);") != std::string::npos);
  CHECK(add_body.find("call.done();") != std::string::npos);
  CHECK(add_body.find("call.failed(error);") != std::string::npos);
  CHECK(add_body.find("return {};") != std::string::npos);
  // A String comes as its bytes and their number; a String, Bytes or a list goes back
  // through conforma_result(), the function giving its length.
  CHECK(cpp.find("extern \"C\" std::size_t greet(const char* p_name, std::size_t p_name_size) {") != std::string::npos);
  CHECK(cpp.find("cf::give(fn_greet(*ctx, std::string(p_name, p_name_size)))") != std::string::npos);
  CHECK(cpp.find("extern \"C\" std::size_t scaled(const float* p_xs, std::size_t p_xs_count, float p_by) {") != std::string::npos);
  CHECK(cpp.find("cf::give(fn_scaled(*ctx, std::vector<float>(p_xs, p_xs + p_xs_count), p_by))") != std::string::npos);
  // A function that gives nothing gives nothing to C.
  CHECK(cpp.find("extern \"C\" void note(const char* p_line, std::size_t p_line_size) {") != std::string::npos);
  CHECK(cpp.find("extern \"C\" bool is_even(std::int32_t p_n) {") != std::string::npos);
  // A program is built as before: its start, and no C functions.
  const std::string program = cpp_of(source);
  CHECK(program.find("int main(int argc, char** argv) {\n  cf::Program program;\n  conforma_program(program);\n") != std::string::npos);
  CHECK(program.find("extern \"C\"") == std::string::npos);

  std::vector<Diagnostic> diagnostics;
  const auto parsed = parse(source, diagnostics);
  Checker checker;
  CHECK(checker.check(*parsed, diagnostics));
  CHECK(codegen::export_names(*parsed) == (std::vector<std::string>{"add", "greet", "scaled", "note", "is_even"}));
  // The header C includes: each function as C declares it, with the declaration it was
  // written as, and what the runtime gives.
  const std::string h = codegen::exports_header(*parsed, checker.info(), "lib.conforma");
  CHECK(h.find("#pragma once") != std::string::npos);
  CHECK(h.find("#ifdef __cplusplus\nextern \"C\" {\n#endif") != std::string::npos);
  CHECK(h.find("/* add(a: Int, b: Int) -> Int */\nint64_t add(int64_t a, int64_t b);") != std::string::npos);
  CHECK(h.find("size_t greet(const char* name, size_t name_size);") != std::string::npos);
  CHECK(h.find("size_t scaled(const float* xs, size_t xs_count, float by);") != std::string::npos);
  CHECK(h.find("/* note(line: String) */\nvoid note(const char* line, size_t line_size);") != std::string::npos);
  CHECK(h.find("bool is_even(int32_t n);") != std::string::npos);
  CHECK(h.find("const char* conforma_error(void);") != std::string::npos);
  CHECK(h.find("const void* conforma_result(void);") != std::string::npos);
  CHECK(h.find("void conforma_close(void);") != std::string::npos);
  // The end of the WebAssembly loader: a function for each, which turns JavaScript's values
  // into C's and back and throws the error a call ended in.
  const std::string js = codegen::exports_js(*parsed, checker.info(), "lib.wasm");
  CHECK(js.find("var conformaLoad = function (options) {") != std::string::npos);
  // Node.js reads the module from beside the loader (the fetch of Node.js 18 takes no file).
  CHECK(js.find("settings.wasmBinary = require('fs').readFileSync(require('path').join(__dirname, 'lib.wasm'));") != std::string::npos);
  CHECK(codegen::exports_js(*parsed, checker.info(), "it's.wasm").find("__dirname, 'it\\'s.wasm')") != std::string::npos);
  CHECK(js.find("add: function (a0, a1) {\n        return invoke(function (held) {\n          return m._add(BigInt(a0), BigInt(a1));\n"
                "        }, function (r) {\n          return r;\n        });") != std::string::npos);
  CHECK(js.find("var b0 = encoder.encode(String(a0));") != std::string::npos);
  CHECK(js.find("return decoder.decode(result(r));") != std::string::npos);
  CHECK(js.find("var b0 = items(Float32Array, a0);") != std::string::npos);
  CHECK(js.find("m._scaled(place(b0, held), b0.length, a1)") != std::string::npos);
  CHECK(js.find("return new Float32Array(result(r * Float32Array.BYTES_PER_ELEMENT).buffer);") != std::string::npos);
  CHECK(js.find("return r !== 0;") != std::string::npos);
  CHECK(js.find("return invoke(function () { return m._conforma_close(); }, function () { return undefined; });") != std::string::npos);
  // A call places its arguments and calls the module, then checks for an error; with WebGPU
  // each call gives a Promise and starts once the one before has ended.
  CHECK(js.find("var r = call(held);\n          check();\n          return give(r);") != std::string::npos);
  CHECK(js.find("var next = queue.then(run, run);") != std::string::npos);
  // WebGPU: asked for when the backend is gpu or qpu (here the program names none), the shader
  // of math_webgpu.cpp compiled, and the module's two imports the device's, one suspending.
  CHECK(js.find(" : '';\n  var gpu = null;") != std::string::npos);
  CHECK(js.find("(wants === 'gpu' || wants === 'qpu') && options.webgpu !== false ? conformaWebgpu()") != std::string::npos);
  CHECK(js.find("@compute @workgroup_size(64)") != std::string::npos);
  CHECK(js.find("imports.env.conforma_webgpu_run = new WebAssembly.Suspending(gpu.run);") != std::string::npos);
  CHECK(js.find("['add', 'greet', 'scaled', 'note', 'is_even', 'conforma_close'].forEach(function (name) {") != std::string::npos);
  CHECK(js.find("exports[name] = WebAssembly.promising(instance.exports[name]);") != std::string::npos);
  CHECK(js.find("async: gpu !== null,") != std::string::npos);
  // A program whose own backend is gpu asks for WebGPU when the host names none.
  {
    const std::string gpu_source = "math { backend: gpu }\nexport def twice(x: Float) -> Float {\n  return 2.0 * x;\n}\n";
    std::vector<Diagnostic> gpu_diagnostics;
    const auto gpu_parsed = parse(gpu_source, gpu_diagnostics);
    Checker gpu_checker;
    CHECK(gpu_checker.check(*gpu_parsed, gpu_diagnostics));
    CHECK(codegen::exports_js(*gpu_parsed, gpu_checker.info(), "lib.wasm").find(" : 'gpu';\n  var gpu = null;") != std::string::npos);
  }
  CHECK(js.find("module.exports = conformaLoad;") != std::string::npos);
  // options.math: the host's choice of math backend, before the program starts.
  CHECK(js.find("var chosen = m._conforma_math_choose(place(encoder.encode(String(options.math) + '\\0'), held));") != std::string::npos);
}

TEST(codegen, arithmetic_on_vectors_is_a_fused_kernel_in_compiled_code) {
  // One loop for the whole expression, its item written out as C++, and its description
  // beside it for a math backend; no boxed operator of the interpreter, no list in between.
  const std::string cpp = cpp_of(R"(def step(x: Vec, v: Vec, dt: Float) -> Vec {
  return x + v * dt - x / 2.0;
}
def len2(a: Vec, b: Vec) -> Float {
  return dot(a - b, a - b);
}
def nearest(m: List<Vec>, q: Vec) -> Vec {
  return distances(m, q);
}
print(step([1.0], [2.0], 0.5), len2([1.0], [2.0]), nearest([[1.0]], [0.0]));
)");
  const auto has = [&](const std::string& fn, const std::string& what) { return body_of(cpp, fn).find(what) != std::string::npos; };
  CHECK(has("step", "cf::fused_map(ctx, "));
  CHECK(has("step", "CONFORMA_MATH_MAP"));
  CHECK(!has("step", "ctx.binary("));
  CHECK(has("len2", "cf::fused_sum(ctx, "));
  CHECK(!has("len2", "ctx.binary("));
  CHECK(has("nearest", "cf::fused_grid(ctx, "));
  CHECK(has("nearest", "CONFORMA_MATH_SUM_SQRT"));
  CHECK(has("nearest", "cf::math_check_rows("));
}
