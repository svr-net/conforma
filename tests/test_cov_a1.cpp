// Tests of the checker's own diagnostics and of the shared parts of the front end: the
// settings of a space, of `quantum`, `math`, `system` and of an actor, the types a program
// writes, and the text a type is shown by.
#include <algorithm>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "conforma/ast.hpp"
#include "conforma/engine.hpp"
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

/// The messages of the errors, one after another.
std::string messages(const std::string& source) {
  std::vector<Diagnostic> diagnostics;
  (void)Engine::check(source, diagnostics);
  std::string out;
  for (const Diagnostic& d : diagnostics) {
    if (d.severity == Diagnostic::Severity::Error) out += d.code + ": " + d.message + "\n";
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

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

}  // namespace

#define CHECK_REJECTS(source, code) CHECK_MSG(rejects(source, code), "expected " << code << ", found: " << join(codes(source)))
#define CHECK_ACCEPTS(source) CHECK_MSG(codes(source).empty(), "expected no errors, found: " << messages(source))
#define CHECK_SAYS(source, text) CHECK_MSG(has(messages(source), text), "expected a message with `" << text << "`, found: " << messages(source))

// --- the text of a type --------------------------------------------------------------

TEST(cov_a_types, every_kind_has_its_text) {
  using K = Type::Kind;
  const auto of = [](K kind, std::string name = {}, int n = -1) {
    Type t;
    t.kind = kind;
    t.name = std::move(name);
    t.n = n;
    return t;
  };
  CHECK_EQ(of(K::Error).str(), std::string("<error>"));
  CHECK_EQ(of(K::Duration).str(), std::string("Duration"));
  CHECK_EQ(of(K::Stretch).str(), std::string("Stretch"));
  CHECK_EQ(of(K::Hit, "S").str(), std::string("Hit<S>"));
  CHECK_EQ(of(K::Route, "S").str(), std::string("Route<S>"));
  CHECK_EQ(of(K::QReg, {}, 3).str(), std::string("QReg<3>"));
  CHECK_EQ(of(K::QReg).str(), std::string("QReg"));
  CHECK_EQ(of(K::CBit).str(), std::string("CBit"));
  CHECK_EQ(of(K::CReg, {}, 2).str(), std::string("CReg<2>"));
  CHECK_EQ(of(K::CReg).str(), std::string("CReg"));
  CHECK_EQ(of(K::Future).str(), std::string("Future<Any>"));
  Type future = of(K::Future);
  future.elem = std::make_shared<Type>(of(K::Int));
  CHECK_EQ(future.str(), std::string("Future<Int>"));
  CHECK_EQ(of(K::Space, "S").str(), std::string("Space<S>"));
  CHECK_EQ(of(K::I16).str(), std::string("I16"));
  CHECK_EQ(of(K::Bool).bits(), 0);
  CHECK_EQ(of(K::I16).bits(), 16);
}

TEST(cov_a_types, a_pattern_with_choices_names_those_of_its_first) {
  ast::Pattern first;
  first.name = "a";
  ast::Pattern second;
  second.name = "b";
  ast::Pattern p;
  p.either.push_back(std::move(first));
  p.either.push_back(std::move(second));
  std::vector<std::string> names;
  p.names(names);
  CHECK_EQ(names.size(), 1u);
  CHECK(!names.empty() && names[0] == "a");
  CHECK(p.binds());
  CHECK(!p.takes_any());
}

// --- settings ------------------------------------------------------------------------

TEST(cov_a_settings, a_space_takes_constant_numbers_in_range) {
  CHECK_ACCEPTS("space S { dim: 3, kappa: pi / 2.0, omega0: -1.0 * -2.0, alpha: 1.0 + 1.0, gamma: 3.0 - 1.0 }");
  CHECK_ACCEPTS("space S { dim: 1 + 2, kappa: 2.0 * pi, min_angle_deg: 45.0, seed: 7, M: 16, backfill: true }");
  CHECK_REJECTS("space S { dim: x }", "E0306");
  CHECK_SAYS("space S { dim: x }", "needs a constant number");
  CHECK_SAYS("space S { dim: 1 }", "out of range (2 to 4096, whole numbers)");
  CHECK_SAYS("space S { dim: 2.5 }", "whole numbers");
  CHECK_SAYS("space S { dim: 3, omega0: 0.0 }", "out of range (1e-06 to 1000000000)");
  CHECK_SAYS("space S { dim: 3, alpha: -1.0 }", "out of range (0 to 1000000)");
  CHECK_SAYS("space S { dim: 3, min_angle_deg: 91.0 }", "out of range (0 to 90)");
  CHECK_SAYS("space S { dim: 3, kappa: 0.0 }", "the curvature kappa must be a constant greater than 0");
  CHECK_SAYS("space S { dim: 3, kappa: -pi }", "the curvature kappa must be a constant greater than 0");
  CHECK_SAYS("space S { dim: 3, kappa: 1.0 / 0.0 }", "the curvature kappa must be a constant greater than 0");
  CHECK_SAYS("space S { dim: 3, kappa: 2.0 % 1.0 }", "the curvature kappa must be a constant greater than 0");
  CHECK_SAYS("space S { dim: 3, kappa: !1.0 }", "the curvature kappa must be a constant greater than 0");
  CHECK_SAYS("space S { dim: 3, kappa: \"one\" }", "the curvature kappa must be a constant greater than 0");
  CHECK_SAYS("space S { dim: 3, prune_mode: corner }", "must be one of: point, edge");
  CHECK_ACCEPTS("space S { dim: 3, prune_mode: edge }");
  CHECK_SAYS("space S { dim: 3, metric: 1 }", "needs a name");
  CHECK_SAYS("space S { dim: 3, embedding: 1 }", "needs a name");
  CHECK_SAYS("space S { dim: 3, backfill: 1 }", "must be true or false");
  CHECK_SAYS("space S { dim: 3, seed: -1 }", "out of range");
}

TEST(cov_a_settings, quantum_math_and_system_settings) {
  CHECK_SAYS("quantum { backend: 1 }", "the setting `backend` needs a name");
  CHECK_SAYS("quantum { t1: 5 }", "needs a duration such as 50ms");
  CHECK_ACCEPTS("quantum { t1: 50us, t2: 70us, dt: 1ns, shots: 10, depolarizing: 0.5 }");
  CHECK_SAYS("math { backend: 1 }", "the setting `backend` needs a name");
  CHECK_SAYS("math { threads: 1 }", "is not a setting of `math`");
  CHECK_SAYS("system { store: 1 }", "the setting `store` needs the name of a directory");
  CHECK_SAYS("system { store: \"\" }", "the setting `store` needs the name of a directory");
  CHECK_SAYS("system { threads: 300 }", "out of range (0 to 256, whole numbers)");
  CHECK_ACCEPTS("system { threads: all }");
  CHECK_SAYS("system { threads: many }", "the setting `threads` needs a constant number");
  CHECK_SAYS("system { colour: 1 }", "is not a setting of `system`");
}

TEST(cov_a_settings, actor_options) {
  CHECK_ACCEPTS("actor A [mailbox: 10, pinned: true, restore: false, on_failure: stop] { on Ping() -> Int { return 1; } }");
  CHECK_SAYS("actor A [pinned: 1] { on Ping() -> Int { return 1; } }", "must be true or false");
  CHECK_SAYS("actor A [mailbox: -1] { on Ping() -> Int { return 1; } }", "out of range");
  CHECK_SAYS("actor A [supervisor: 3] { on Ping() -> Int { return 1; } }", "the supervisor is written as an actor reference");
  CHECK_SAYS("actor A [colour: 3] { on Ping() -> Int { return 1; } }", "is not an option of an actor");
  CHECK_SAYS("actor A { on Ping() -> Int { return 1; }\n on Ping() -> Int { return 2; } }", "handles `Ping` twice");
  CHECK_SAYS("actor A { on Ping() -> Fn(Int) -> Int { return fn(x: Int) -> Int => x; } }", "which cannot travel in a message");
}

// --- types as a program writes them ----------------------------------------------------

TEST(cov_a_types, a_type_that_is_written_short_or_wrong) {
  CHECK_SAYS("space S { dim: 3 }\nlet S = 1;", "`S` is already the name of a space or an actor");
  CHECK_SAYS("actor A { on P() -> Int { return 1; } }\ndef f(a: Int) -> Int { let A = 2; return a; }", "already the name of a space or an actor");
  CHECK_REJECTS("def f(g: Fn(Nope) -> Int) -> Int { return 1; }", "E0300");
  CHECK_SAYS("def f(g: Fn(Qubit) -> Int) -> Int { return 1; }", "a function kept as a value cannot take a Qubit");
  CHECK_REJECTS("def f(g: Fn(Int) -> Nope) -> Int { return 1; }", "E0300");
  CHECK_SAYS("def f(g: Fn(Int) -> Qubit) -> Int { return 1; }", "a function kept as a value cannot give a Qubit");
  CHECK_SAYS("let a: Array = [1];", "`Array` needs the type of its items");
  CHECK_SAYS("let a: Atomic = 1;", "`Atomic` needs the integer it holds");
  CHECK_SAYS("let a: Result = 1;", "`Result` needs its two types");
  CHECK_SAYS("let a: Map = 1;", "`Map` needs its key and value types");
  CHECK_SAYS("let q: QReg = qreg(2);", "`QReg` needs its size");
  CHECK_ACCEPTS("let q: QReg<2> = qreg(2);\nprint(measure(q));");
  CHECK_SAYS("let p: Point<T> = 1;", "`Point<T>` names no declared space");
  CHECK_SAYS("let p: Hit = 1;", "names no declared space");
  CHECK_SAYS("let m: ParMap<Int, Qubit> = 1;", "a ParMap cannot hold a Qubit");
}

TEST(cov_a_types, the_length_of_an_array_is_worked_out_before_the_program_runs) {
  CHECK_ACCEPTS(
      "const N = 4;\nlet a: List<Int> = [0; int(N) / 2 + N % 3 + (N << 1) + (N >> 1) + (N & 1) + (N | 1) + (N ^ 1) - N * 1];\n"
      "print(a.len());");
  CHECK_SAYS("const N = 4;\nlet a = [0; int(N, 2)];", "the length of an array is known before the program runs");
  CHECK_SAYS("const N = 4;\nlet a = [0; N / 0];", "the length of an array is known before the program runs");
  CHECK_SAYS("const N = 4;\nlet a = [0; N % 0];", "the length of an array is known before the program runs");
  CHECK_SAYS("const N = 4;\nlet a = [0; N << 70];", "the length of an array is known before the program runs");
  CHECK_SAYS("const N = 4;\nlet a = [0; N >> -1];", "the length of an array is known before the program runs");
}

// --- declarations ------------------------------------------------------------------------

TEST(cov_a_declarations, names_that_are_taken) {
  CHECK_SAYS("struct A { x: Int }\nenum E { A, B }", "`A` is already declared");
}

TEST(cov_a_declarations, two_files_cannot_export_one_name) {
  const std::map<std::string, std::string> disk = {
      {"a.conforma", "import \"b.conforma\" as b;\nexport def add(a: Int, c: Int) -> Int { return a + c; }\n"},
      {"b.conforma", "export def add(a: Int, c: Int) -> Int { return a - c; }\n"},
  };
  const FileReader read = [&disk](const std::string& path, std::string& text) {
    const auto found = disk.find(path);
    if (found == disk.end()) return false;
    text = found->second;
    return true;
  };
  SourceSet sources;
  std::vector<Diagnostic> diagnostics;
  const auto program = load_program("a.conforma", read, sources, diagnostics);
  Checker checker;
  CHECK(!checker.check(*program, diagnostics));
  bool said = false;
  for (const Diagnostic& d : diagnostics) said = said || (d.code == "E0330" && has(d.message, "two functions are exported as `add`"));
  CHECK(said);
}

// --- qubits --------------------------------------------------------------------------------

TEST(cov_a_qubits, what_is_known_of_a_register_and_its_parts) {
  CHECK_SAYS("let r = qreg(3);\nlet a = measure(r[0]);\nlet b = measure(r[1]);\nlet c = measure(r);", "`r` was measured and not reset");
  CHECK_SAYS("let r = qreg(2);\nif (true) { let s = r; }\nh r[0];", "`r[0]` may have been moved away on another path");
  CHECK_SAYS("let r = qreg(2);\nlet q = r[0];", "a single qubit cannot be moved out of its register");
  CHECK_SAYS("def f(q: Qubit) -> Qubit { return q; }", "`q` is borrowed from the caller and cannot be moved");
}

// --- traits --------------------------------------------------------------------------------

TEST(cov_a_traits, what_a_type_lacks_for_a_trait) {
  const std::string named = "trait Named { def name(x: Self) -> String; }\ndef show<T: Named>(x: T) -> String { return x.name(); }\n";
  CHECK_SAYS(named + "let ns: List<Int> = [1];\nprint(show(ns));", "it has no functions of its own");
  CHECK_SAYS(named + "struct Box<T> { v: T }\ndef Box.name<T>(b: Box<T>, f: Fn(T) -> String) -> String { return f(b.v); }\nprint(show(Box(1)));",
             "`Box.name` takes a function, and the trait's `name` does not");
  CHECK_SAYS(named + "struct Box<T> { v: T }\ndef Box.name<T>(b: Box<T>, n: Int) -> String { return \"box\"; }\nprint(show(Box(1)));",
             "`Box.name` takes 2 values, and the trait's `name` takes 1 value");
  CHECK_SAYS("trait Mapper { def go(x: Self, f: Fn(Int) -> Int) -> Int; }", "a function of a trait takes no function");
}

// --- functions handed to functions, and `fn` --------------------------------------------------

TEST(cov_a_functions, a_function_handed_in_is_found_in_every_part_of_a_body) {
  CHECK_ACCEPTS(
      "def apply(xs: List<Int>, f: Fn(Int) -> Int) -> Int {\n  var t = 0;\n  for x in xs {\n"
      "    let v = match (x) { 3 if f(3) > 2 => f(x), _ => 0, };\n    match (x) {\n      1 if f(1) > 0 => { t += 1; }\n"
      "      _ => { t += f(x); }\n    }\n    t += v;\n  }\n  return t;\n}\n"
      "let ns: List<Int> = [1, 2, 3];\nprint(apply(ns, fn(x: Int) -> Int => x * 2));");
  CHECK_ACCEPTS(
      "def run(q: QReg<2>, f: Fn(Int) -> Int) {\n  pow(0.5) @ x q[0];\n  ctrl(1) @ x q[0], q[1];\n  print(f(1));\n}\n"
      "let r = qreg(2);\nrun(r, fn(x: Int) -> Int => x + 1);");
}

TEST(cov_a_functions, what_a_fn_reads_and_changes_around_it) {
  CHECK_ACCEPTS(
      "struct Tally { n: Int, rows: List<Int> }\ndef Tally.note(inout t: Tally, k: Int) { t.n += k; }\n"
      "def Int.twice(x: Int) -> Int { return x * 2; }\ndef each(xs: List<Int>, f: Fn(Int)) { for x in xs { f(x); } }\n"
      "def main() {\n  var t = 0;\n  var tally = Tally(0, [1, 2]);\n  var keep: List<Tally> = [Tally(0, [])];\n"
      "  var m: Map<String, Int> = [\"a\": 1];\n  let v: Vec = [1.0, 2.0];\n  let ns: List<Int> = [1, 2];\n"
      "  each(ns, fn(k: Int) {\n    for i in ns { t += i; }\n    match (k) {\n      1 if t > 0 => { t += 1; }\n      _ => { t += 2; }\n    }\n"
      "    t += tally.rows[0].twice();\n    t += m[\"a\"].twice();\n    t += int(v[0].floor());\n    keep[0].note(k);\n    tally.note(1);\n  });\n"
      "  print(t, keep[0].n, tally.n);\n}");
  CHECK_ACCEPTS(
      "def main() {\n  let r = qreg(2);\n  let ns: List<Int> = [1, 2];\n  let g = fn(k: Int) -> Int {\n    var s = 0;\n    for i in ns { s += i; }\n"
      "    match (k) {\n      1 if s > 0 => { s += 1; }\n      _ => { s += 2; }\n    }\n    return s + k;\n  };\n  print(g(1));\n}");
}

TEST(cov_a_functions, a_function_run_on_several_threads_is_looked_through) {
  CHECK_ACCEPTS(
      "import \"std:list\";\ndef k(x: Int) -> Int {\n  var t = 0;\n  match (x) {\n    1 if x > 0 => { t = 1; }\n"
      "    _ => { t = match (x) { 2 if x > 1 => 2, _ => 3, }; }\n  }\n  return t;\n}\n"
      "let ns: List<Int> = [1, 2];\nprint(par_collect(ns, k));");
  CHECK_SAYS("import \"std:list\";\ndef k(x: Int) -> Int {\n  var t = 0;\n  match (x) {\n    1 if x > 0 => { t = 1; }\n    _ => { print(x); }\n  }\n"
             "  return t;\n}\nlet ns: List<Int> = [1, 2];\nprint(par_collect(ns, k));",
             "`k` prints");
  CHECK_SAYS("import \"std:list\";\ndef k(x: Int) -> Int {\n  let s = match (x) { 2 if x > 1 => 2, _ => 3, };\n  print(s);\n  return 1;\n}\n"
             "let ns: List<Int> = [1, 2];\nprint(par_collect(ns, k));",
             "`k` prints");
  CHECK_SAYS("import \"std:list\";\ndef g(q: Qubit) { h q; }\ndef k(x: Int) -> Int {\n  g(qubit());\n  return x;\n}\n"
             "let ns: List<Int> = [1, 2];\nprint(par_collect(ns, k));",
             "`k` uses qubits (in `g`, which it calls)");
}

TEST(cov_a_functions, a_fn_handed_to_a_function_with_type_parameters) {
  const std::string map_it =
      "def map_it<T, U>(xs: List<T>, f: Fn(T) -> U) -> List<U> { var out: List<U> = []; for x in xs { out.append(f(x)); } return out; }\n"
      "let ns: List<Int> = [1];\n";
  CHECK_SAYS("def each<T>(xs: List<T>, f: Fn(T)) { for x in xs { f(x); } }\ndef main() {\n  let q = qubit();\n  let ns: List<Int> = [1];\n"
             "  each(ns, fn(k: Int) { h q; });\n}",
             "a `fn` cannot take `q` (Qubit) with it");
  CHECK_SAYS(map_it + "print(map_it(ns, fn(k: Int) => None));", "the type of what this `fn` gives is not known here");
  CHECK_SAYS(map_it + "print(map_it(ns, fn(k: Int) { return k; }));", "the type of what this `fn` gives is not known here");
  CHECK_ACCEPTS(map_it + "def Int.twice(x: Int) -> Int { return x * 2; }\nprint(map_it(ns, Int.twice));");
}

TEST(cov_a_functions, what_a_fn_takes_with_it_is_written_as_its_type) {
  CHECK_ACCEPTS(
      "space S { dim: 3 }\nactor A { on P() -> Int { return 1; } }\ndef each(xs: List<Int>, f: Fn(Int)) { for x in xs { f(x); } }\n"
      "def main() with actor_io, quantum_stochastic, approx_route {\n  let p: Point<S> = point(S, [1.0, 0.0, 0.0]);\n"
      "  insert(S, \"a\", [1.0, 0.0, 0.0]);\n  let hits = nearest(S, p, 1);\n  let h = hits[0];\n  let route = hop(S, p, 0);\n"
      "  let r: Result<Int, String> = Ok(1);\n  let a: Actor<A> = A(\"x\");\n  let fut = a ? P();\n  let c = measure(qreg(2));\n"
      "  let ns: List<Int> = [1];\n  each(ns, fn(k: Int) { print(p, r, a.key, c, h.name, route.layer); let g = fut; });\n  print(await fut);\n}");
}

TEST(cov_a_functions, a_struct_with_type_parameters_holds_a_function) {
  CHECK_ACCEPTS(
      "struct Button<T> { test: Fn(T) -> Bool, v: T }\ndef Int.pos(x: Int) -> Bool { return x > 0; }\n"
      "def count_of<K, V>(m: ParMap<K, V>) -> Int { return m.size(); }\ndef main() {\n"
      "  let b = Button(fn(x: Int) -> Bool => x > 0, 1);\n  print(b.test(b.v));\n  let c = Button(Int.pos, -1);\n  print(c.test(c.v));\n"
      "  let m: ParMap<String, Int> = par_map();\n  m.put(\"a\", 1);\n  print(count_of(m));\n}");
}

TEST(cov_a_functions, a_function_kept_as_a_value) {
  CHECK_SAYS("let q = qubit();\nlet g = fn(k: Int) { h q; };", "a `fn` cannot take `q` (Qubit) with it");
  CHECK_ACCEPTS("let g = fn(k: Int) => print(k);\ng(1);");
  CHECK_SAYS("let g = fn(k: Int) => nope(k);", "there is no function named `nope`");
  CHECK_SAYS("let g = fn(k: Int) => None;", "the type of this `None` is not known here");
  CHECK_SAYS("def mk() -> Qubit { return qubit(); }\nlet g = mk;", "`mk` gives a Qubit: it is called by its name, not kept as a value");
  CHECK_SAYS("let xs: List<Int> = [1];\nxs[0](2);", "only a function is called, and this is a Int");
  CHECK_SAYS("nope[0](1);", "`nope` is not declared");
  CHECK_SAYS("let g = fn(k: Int) -> Int => k;\nvar x = 1;\nprint(g(inout x));", "a function kept as a value takes values: nothing is lent to it");
  CHECK_SAYS("let g = fn(k: Int) -> Int => k;\nprint(g(k: 1));", "a function kept as a value takes its arguments in order, without names");
  CHECK_REJECTS(
      "def apply(xs: List<Int>, f: Fn(Int) -> Int) -> Int {\n  let g = fn(k: Int) -> Int => f(k);\n  return g(xs[0]);\n}\n"
      "def main() {\n  var t = 1;\n  let ns: List<Int> = [1];\n  print(apply(ns, fn(k: Int) -> Int => k + t));\n"
      "  print(apply(ns, fn(k: Int) -> Int { t += 1; return k; }));\n}",
      "E0325");
}

TEST(cov_a_functions, what_a_kept_fn_gives) {
  CHECK_ACCEPTS("let g: Fn(Int) = fn(k: Int) { print(k); };\ng(1);");
  CHECK_SAYS("let g = fn(k: Int) => [];", "the type of what this `fn` gives is not known here");
  CHECK_SAYS("let g = fn(k: Int) => qreg(k);", "the type of what this `fn` gives is not known here");
}

// --- expressions -----------------------------------------------------------------------

TEST(cov_a_expressions, lists_arrays_and_maps_of_what_they_cannot_hold) {
  CHECK_SAYS("enum E { A(Int), B }\nlet e = A;", "the variant `A` holds 1 value(s): write `A(...)`");
  CHECK_SAYS("let xs = [qubit()];", "a qubit cannot be put in a list; use a register (qreg)");
  CHECK_SAYS("let xs: Array<Qubit, 2> = [qubit(); 2];", "a qubit cannot be put in an array; use a register (qreg)");
  CHECK_SAYS("let xs: Array<Int, 2> = [1.5; 2];", "the array holds Int, found Float");
  CHECK_SAYS("let xs: Array<Int, 2> = [1; 3];", "an Array<Int, 2> holds 2 items, found 3");
  CHECK_SAYS("let m = [\"a\": qubit()];", "a qubit cannot be put in a map; use a register (qreg)");
}

TEST(cov_a_expressions, positions_and_points) {
  CHECK_SAYS("space S { dim: 3 }\nprint(dist(1, 2));", "`dist` works on points of a space, found Int");
  CHECK_SAYS("space S { dim: 3 }\nlet p = point(S, [1.0, 0.0, 0.0]);\nprint(p ~ 3);", "`~` works on points of a space, found Int");
  CHECK_SAYS("space S { kappa: 1.0 }\nlet p = point(S, [1.0]);", "the space `S` needs its dimension");
  CHECK_SAYS("space S { dim: x }\nlet p = point(S, [1.0]);", "the setting `dim` needs a constant number");
  CHECK_SAYS("space S { dim: 3 }\nlet p = point(S, 5);", "the position needs a Vec or a Point<S>, found Int");
  CHECK_SAYS("print(1.5 % 2);", "`%` needs two Int values, found Float and Int");
}

TEST(cov_a_expressions, cases_inside_a_case) {
  CHECK_SAYS("let o: Option<String> = Some(\"b\");\nlet x = match (o) { Some(\"a\" .. \"c\") => 1, _ => 2, };",
             "a range is of whole numbers, and the value here is String");
  CHECK_SAYS("enum E { A(Int), B }\nlet e = A(1);\nmatch (e) { A(x, y) => { print(x); } B => { } }", "`A` holds 1 value(s), but this case names 2");
}

TEST(cov_a_expressions, places_that_cannot_be_changed) {
  CHECK_SAYS("nope = 1;", "`nope` is not declared");
  CHECK_SAYS("nope[0] = 1;", "`nope` is not declared");
  CHECK_SAYS("def main() { let n = 1; let g = fn(k: Int) { n = 2; }; }", "`n` cannot be changed by this `fn`: it is not a `var` of the function around it");
  CHECK_ACCEPTS("actor A { state n: Int = 0; on activate { n = 1; } on P() -> Int { return n; } }");
  CHECK_SAYS("def f<T>(x: T) { var y = x; y.a = 1; }", "`T` stands for a type and has no fields: `a` is not known of it");
  CHECK_SAYS("var o: Option<Int> = None;\no.x = 1;", "only the fields of a struct can be changed, not those of a Option<Int>");
}

TEST(cov_a_expressions, calls_of_the_library_with_the_wrong_values) {
  CHECK_SAYS("print(par_collect([1], fn(k: Int) -> Int => k));", "there is no function named `par_collect`");
  CHECK_SAYS("def f(a: Int) -> Int { return a; }\nprint(f(1, 2));", "`f` takes 1 argument(s), found 2");
  CHECK_SAYS("def f(a: Qubit, b: Qubit) { h a; }\nlet q = qubit();\nf(q, q);", "`q` is passed twice to `f`; a qubit cannot be in two places");
  CHECK_SAYS("let s = \"x\";\nprint(has(s, 1), get(s, 1));", "`has` needs a map, found String");
  CHECK_SAYS("print(slice(3, 0, 1));", "`slice` needs a list, a vector or a string, found Int");
  CHECK_SAYS("var s = \"x\";\nlet v = pop(s);", "`pop` needs a list, found String");
  CHECK_SAYS("var s = \"x\";\nlet v = erase(s, 1);", "`erase` needs a map, found String");
  CHECK_SAYS("var s = \"x\";\npush(s, 1);", "`push` needs a list, found String");
  CHECK_SAYS("let xs: List<Int> = [1];\nvar ys = xs;\npush(ys, \"a\");", "the list holds Int, found String");
  CHECK_SAYS("print(refine(3, 2));", "`refine` needs a Route (from hop or refine), found Int");
  CHECK_SAYS("print(recall(1, 2));", "`recall` compares two lists of hits, found Int and Int");
  CHECK_SAYS("let r = qreg();", "`qreg` takes 1 argument, found 0");
  CHECK_SAYS("let r = qreg(3);\nprint(expect());", "`expect` takes 2 to 99 arguments, found 0");
  CHECK_SAYS("print(prob(3));", "`prob` reads qubits or registers, found Int");
  CHECK_SAYS("let a = qreg(2);\nprint(prob(a));", "`prob` reads one qubit");
  CHECK_SAYS("print(q_angle_sim(1, 2));", "`q_angle_sim` compares two registers (or two qubits), found Int");
  CHECK_SAYS("let a = qreg(2);\nlet b = qreg(3);\nprint(q_angle_sim(a, b));", "`q_angle_sim` needs registers of one size, found 2 and 3 qubits");
  CHECK_SAYS("checkpoint();", "`checkpoint` saves the snapshot of the running actor, so it stands only inside a handler");
  CHECK_SAYS("let q = qubit();\nh(q);", "there is no function named `h`");
}

TEST(cov_a_expressions, messages_to_an_entity) {
  const std::string e = "space S { dim: 3 }\ninsert(S, \"a\", [1.0, 0.0, 0.0]);\nlet e = nearest(S, [1.0, 0.1, 0.0], 1)[0].entity;\n";
  CHECK_SAYS(e + "e ! Colour();", "an entity does not handle `Colour`");
  CHECK_SAYS(e + "e ! Set(\"a\");", "`Set` of an entity takes 2 argument(s), found 1");
  CHECK_SAYS(e + "e ! Get(3);", "argument 1 of `Get` needs String, found Int");
  CHECK_SAYS(e + "let q = qubit();\ne ! Set(\"a\", q);", "a Qubit cannot travel in a message");
  CHECK_SAYS("let n = 3;\nn ! Ping();", "a message needs an actor reference on its left, found Int");
}

TEST(cov_a_expressions, values_operators_and_fields) {
  CHECK_SAYS("space S { dim: 3 }\nlet x = S;", "the space `S` is not a value");
  CHECK_ACCEPTS("print(-9223372036854775808);");
  CHECK_ACCEPTS("def neg<T: Number>(x: T) -> T { return -x; }\nprint(neg(2));");
  CHECK_SAYS("print(-\"a\");", "`-` needs a number, found String");
  CHECK_SAYS("let b = true;\nprint(b[0]);", "Bool cannot be indexed");
  const std::string s = "space S { dim: 3 }\ninsert(S, \"a\", [1.0, 0.0, 0.0]);\nlet h = nearest(S, [1.0, 0.1, 0.0], 1)[0];\n"
                        "let r = hop(S, [1.0, 0.1, 0.0], 0);\n";
  CHECK_SAYS(s + "print(h.colour);", "a hit has the fields name, dist, label and entity, not `colour`");
  CHECK_SAYS(s + "print(r.colour);", "a route has the fields layer, size and refined, not `colour`");
  CHECK_SAYS(s + "print(h.entity.colour);", "an actor reference has the fields type and key, not `colour`");
  CHECK_SAYS("print(measure(3));", "`measure` needs a qubit or a register, found Int");
}

// --- statements ----------------------------------------------------------------------------

TEST(cov_a_statements, gates_and_their_operands) {
  CHECK_SAYS("def mk() -> Qubit { return qubit(); }\nh mk();", "the operand of the gate `h` must be a qubit variable or an element of a register");
  CHECK_SAYS("let r = qreg(2);\ndelay[10ns] r;\nx r;", "the gate `x` works on single qubits; `r` is a whole register");
  CHECK_SAYS("let n = 3;\nx n;", "the gate `x` needs a qubit, found Int");
  CHECK_SAYS("let r = qreg(3);\nctrl(9) @ x r[0], r[1];", "the number of controls is a literal from 1 to 8");
  CHECK_SAYS("let q = qubit();\npow @ x q;", "`pow` needs its exponent, as in `pow(0.5) @`");
  CHECK_SAYS("let q = qubit();\ninv(2) @ x q;", "`inv` takes no argument");
}

TEST(cov_a_statements, declarations_conditions_loops_and_returns) {
  CHECK_SAYS("let x;", "`let x` needs a value");
  CHECK_SAYS("let qs = qreg(2);\nlet a = match (1) { _ => qs, };", "a qubit comes from qubit(), qreg(n), a function that returns one, or a move");
  CHECK_SAYS("if (1) { print(1); }", "a condition needs a Bool, found Int");
  CHECK_SAYS("let c = measure(qubit());\nif (c) { print(1); }", "a condition needs a Bool, found CBit");
  CHECK_SAYS("for x in 3 { print(x); }", "`for ... in` walks a list or a vector, found Int");
  CHECK_SAYS("return 1;", "`return` stands only inside a function or a handler");
  CHECK_SAYS("def f() { return 1; }", "the function `f` declares no result, but this returns Int");
  CHECK_SAYS("let r = qreg(2);\nlet s = r;\nreset r;", "`r` was moved away and no longer names a qubit");
  CHECK_SAYS("let q = qubit();\ndelay[5] q;", "`delay` needs a duration such as 500ns, found Int");
  CHECK_SAYS("let q = qubit();\nbox [duration: 100ns] { reset q; }", "`reset` is not scheduled inside a box in this version");
  CHECK_SAYS("def f() -> Int { if (true) { return 1; } else { return 2; } }\ndef g(n: Int) -> Int { match (n) { 1 => { return 1; } _ => { return 2; } } }\n"
             "def k() -> Int { fail(\"x\"); }\ndef m() -> Int { print(1); }\nprint(f(), g(1), k());",
             "the function `m` must end by returning a Int");
}

TEST(cov_a_statements, gate_declarations_and_calibrations) {
  CHECK_SAYS("gate g(a, t: Bool) { h a; }", "a gate parameter is an Angle or a Float; untyped names are its qubits");
  CHECK_SAYS("gate g(a, a) { h a; }", "`a` appears twice in the gate's header");
  CHECK_SAYS("gate h(a) { x a; }", "`h` is a native gate and cannot be redefined");
  CHECK_SAYS("gate g(a, t: Angle) { nope a; }", "there is no gate named `nope`");
  const std::string body =
      "gate g(a, b, t: Angle) { ctrl(2) @ x a, b; pow(t) @ x a; rx(t, t) a; cx a; h c; cx a, a; rx(-t * 2.0 + pi / 2.0 - 1) a; rx(t % 2) a; "
      "rx(!t) a; rx(u) a; }";
  CHECK_SAYS(body, "`x` here acts on 3 qubit(s), found 2");
  CHECK_SAYS(body, "the gate `rx` takes 1 parameter(s), found 2");
  CHECK_SAYS(body, "inside a gate, operands are the gate's own qubits (a, b)");
  CHECK_SAYS(body, "`a` appears twice in one gate; a qubit cannot be both of its own operands");
  CHECK_SAYS(body, "a gate parameter is built from numbers, pi, the gate's own parameters and + - * /");
  CHECK_SAYS(body, "`u` is not a parameter of this gate");
  CHECK_SAYS("defcal nope [duration: 10ns];", "`defcal` calibrates a gate that exists; there is no gate named `nope`");
  CHECK_SAYS("defcal h [depolarizing: 0.1];", "a calibration with noise needs the density-matrix backend");
  CHECK_ACCEPTS("quantum { backend: density }\ndefcal h [depolarizing: 0.1];");
  CHECK_SAYS("defcal h [colour: 1];", "`colour` is not a setting of a calibration");
  const std::string cal = "defcal h(a) [duration: 10ns] { let k = measure(a); nope a; x b; rx(1.0) a; rx(q) a; }";
  CHECK_SAYS(cal, "a calibration body holds native gates only");
  CHECK_SAYS(cal, "inside a calibration, operands are its own qubits");
  CHECK_SAYS(cal, "`q` is not a parameter of this gate");
}

TEST(cov_a_declarations, spaces_actors_and_their_state) {
  CHECK_SAYS("space S { dim: 3 }\nspace S { dim: 4 }", "`S` is already declared");
  CHECK_SAYS("actor S { on P() -> Int { return 1; } }\nspace S { dim: 4 }", "`S` is already declared");
  CHECK_SAYS("struct A { x: Int }\nactor A { on P() -> Int { return 1; } }", "`A` is already declared");
  CHECK_SAYS("actor A { state n: Int = \"a\"; on P() -> Int { return n; } }", "the state variable `n` is Int, but its initial value is String");
  CHECK_SAYS("actor A [supervisor: Nope(\"x\")] { on P() -> Int { return 1; } }", "the supervisor `Nope` is not a declared actor type");
}

TEST(cov_a_declarations, a_constant_cannot_take_the_name_of_an_earlier_variable) {
  Checker checker;
  std::vector<Diagnostic> diagnostics;
  const auto first = parse("let N = 1;", diagnostics);
  CHECK(checker.check(*first, diagnostics));
  const auto second = parse("const N = 2;", diagnostics);
  CHECK(!checker.check(*second, diagnostics));
  bool said = false;
  for (const Diagnostic& d : diagnostics) said = said || has(d.message, "`N` is already the name of a variable");
  CHECK(said);
}

TEST(cov_a_functions, a_function_of_a_type_handed_by_its_name) {
  const std::string apply =
      "def apply(xs: List<Int>, f: Fn(Int) -> Int) -> Int { return f(xs[0]); }\ndef Int.twice(x: Int) -> Int { return x * 2; }\n"
      "let ns: List<Int> = [3];\n";
  CHECK_ACCEPTS(apply + "print(apply(ns, Int.twice));\nlet g: Fn(Int) -> Int = Int.twice;\nprint(g(4));");
  CHECK_SAYS(apply +
                 "def map_it<T, U>(xs: List<T>, f: Fn(T) -> U) -> List<U> { var out: List<U> = []; for x in xs { out.append(f(x)); } return out; }\n"
                 "def Float.half(x: Float) -> Float { return x / 2.0; }\nprint(map_it(ns, Float.half));",
             "`Float.half` takes a Float as argument 1, but `f` of `map_it` is called with a Int");
}

TEST(cov_a_functions, a_register_stands_for_a_type_parameter) {
  CHECK_ACCEPTS("def one<T>(x: T) -> Int { return 1; }\nlet r = qreg(2);\nprint(one(r));");
  CHECK_ACCEPTS(
      "def each(xs: List<Int>, f: Fn(Int)) { for x in xs { f(x); } }\nspace S { dim: 3 }\ndef main() with quantum_stochastic {\n"
      "  let p = point(S, [1.0, 0.0, 0.0]);\n  var t = 0;\n  let ns: List<Int> = [1];\n  each(ns, fn(k: Int) {\n    let q = qubit();\n"
      "    pow(0.5) @ x q;\n    reset q;\n    t += p.vec.len();\n  });\n  print(t);\n}");
}

TEST(cov_a_expressions, a_qubit_cannot_be_put_in_a_typed_list_or_map) {
  CHECK_SAYS("let xs: List<Int> = [qubit()];", "a qubit cannot be put in a list");
  CHECK_SAYS("let m: Map<String, Int> = [\"a\": qubit()];", "a qubit cannot be put in a map");
}

TEST(cov_a_functions, a_variable_lent_is_found_in_the_arms_of_a_match) {
  const std::string lend = "def f(inout a: Int, b: Int) { a += b; }\nvar x = 1;\n";
  CHECK_SAYS(lend + "f(inout x, match (1) { 1 if x > 0 => 1, _ => 2, });", "is lent to `f`");
  CHECK_SAYS(lend + "f(inout x, match (1) { 1 => 1, _ => x, });", "is lent to `f`");
}

TEST(cov_a_functions, a_fn_cannot_change_a_let_around_it) {
  CHECK_SAYS("def main() {\n  let n = 1;\n  let g = fn(k: Int) { n += k; };\n}",
             "`n` cannot be changed by this `fn`: it is not a `var` of the function around it");
  CHECK_SAYS("def main() {\n  let ns: List<Int> = [];\n  let g = fn(k: Int) { append(ns, k); };\n}",
             "`ns` cannot be changed by this `fn`: it is not a `var` of the function around it");
}

TEST(cov_a_functions, a_fn_cannot_travel_in_a_message) {
  CHECK_SAYS("actor A { on P(n: Int) -> Int { return n; } }\nlet a = A(\"x\");\nlet g = fn(k: Int) -> Int => k;\na ! P(g);",
             "cannot travel in a message");
}

TEST(cov_a_functions, a_fn_keeps_a_function_handed_in) {
  const std::string run =
      "def run(xs: List<Int>, f: Fn(Int) -> Int) {\n  let g = fn(k: Int) -> Int { let h = f; return h(k); };\n  print(g(xs[0]));\n}\n"
      "def main() {\n  var t = 1;\n  let ns: List<Int> = [5];\n";
  CHECK_ACCEPTS(run + "  run(ns, fn(k: Int) -> Int => k + t);\n}");
  CHECK_SAYS(run + "  run(ns, fn(k: Int) -> Int { t += 1; return k; });\n}",
             "this `fn` calls `f`, a function that changes a variable");
}

TEST(cov_a_functions, a_function_named_under_what_is_not_a_type) {
  CHECK_REJECTS(
      "def apply(xs: List<Int>, f: Fn(Int) -> Int) -> Int { return f(xs[0]); }\ndef Nope.x(n: Int) -> Int { return n; }\n"
      "let ns: List<Int> = [1];\nprint(apply(ns, Nope.x));\nlet g: Fn(Int) -> Int = Nope.x;",
      "E0321");
}

TEST(cov_a_statements, a_gate_body_uses_gates_declared_before) {
  CHECK_ACCEPTS("gate g(a) { h a; }\ngate k(a, b) { g a; cx a, b; }");
  CHECK_REJECTS("gate g(a, t: Angle) { rx(sin(t)) a; }", "E0602");
}
