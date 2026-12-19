// End-to-end: programs run on the engine (interpreter + engine actors), the
// plugin registry and the C ABI, and every example with its expected output.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>

#include <unistd.h>

#include "conforma/engine.hpp"
#include "conforma/interop.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

struct Outcome {
  bool ok = false;
  std::vector<std::string> lines;
  std::vector<Diagnostic> diagnostics;

  std::string text() const {
    std::string out;
    for (const std::string& line : lines) out += line + "\n";
    return out;
  }
  std::string errors() const {
    std::string out;
    for (const Diagnostic& d : diagnostics) out += d.code + " line " + std::to_string(d.span.line) + ": " + d.message + "\n";
    return out;
  }
  /// The last printed line (most tests print their result last).
  std::string last() const { return lines.empty() ? std::string("<nothing printed>") : lines.back(); }
};

/// Collects printed lines; the Console actor may call it from a pool thread.
struct Sink {
  SpinWord word;
  std::vector<std::string> lines;
  std::function<void(std::string_view)> fn() {
    return [this](std::string_view line) {
      const SpinHold hold(word);
      lines.emplace_back(line);
    };
  }
};

Outcome run(const std::string& source, EngineOptions options = {}) {
  Sink sink;
  Outcome out;
  {
    options.out = sink.fn();
    Engine engine(std::move(options));
    out.ok = engine.run(source, out.diagnostics);
  }
  out.lines = sink.lines;
  return out;
}

/// Runs and expects success; a failure is reported with its diagnostics.
Outcome run_ok(const std::string& source, EngineOptions options = {}) {
  Outcome out = run(source, std::move(options));
  CHECK_MSG(out.ok, "the program failed:\n" << out.errors());
  return out;
}

/// Expects a run-time error (E0900) on `line` whose message contains `part`.
void expect_runtime_error(const std::string& source, int line, const std::string& part) {
  const Outcome out = run(source);
  CHECK_MSG(!out.ok, "expected a run-time error, the program printed:\n" << out.text());
  bool found = false;
  for (const Diagnostic& d : out.diagnostics) {
    found = found || (d.code == "E0900" && d.span.line == line && d.message.find(part) != std::string::npos);
  }
  CHECK_MSG(found, "expected E0900 on line " << line << " containing \"" << part << "\", found:\n" << out.errors());
}

double number(const std::string& text) { return std::stod(text); }

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

/// 300 deterministic points of a 6-dimensional space named S.
const char* const kCloud = R"(
space S { dim: 6, model: elliptic, M: 8, ef_construction: 64, ef_search: 48, seed: 11 }
var i = 0;
while (i < 300) {
  let t = float(i);
  insert(S, "p" + str(i), [sin(t * 1.7), cos(t * 2.3), sin(t * 0.9 + 1.0), cos(t * 3.1 + 0.5), sin(t * 4.3), cos(t * 0.37)]);
  i = i + 1;
}
)";

}  // namespace

// --- the interpreter ------------------------------------------------------------------

TEST(engine, values_and_operators) {
  const Outcome out = run_ok("print(1 + 2 * 3, 7 / 2, 7 % 3, 7.0 / 2, -3, 2 - 5);\n"
                             "print(\"a\" + \"b\", len(\"abc\"), str(12) + \"!\", true && !false, 1 < 2, \"a\" < \"b\");\n"
                             "print([1, 2, 3], len([1, 2, 3]), [1.5, 2.5][1], push([1.0], 2.0));\n"
                             "print(90deg / 1deg, 3ns * 2, 10ns / 5ns, 1us + 500ns, int(2us));\n"
                             "print(min(2, 3), max(2.5, 1), abs(-4), floor(2.7), ceil(2.1), round(2.5), round(1.26, 1), pow(2, 10));\n"
                             "print(round(sin(pi / 2), 9), round(dot([1.0, 2.0], [3.0, 4.0]), 9), round(norm([3.0, 4.0]), 9));\n");
  CHECK_EQ(out.lines.size(), 6u);
  if (out.lines.size() != 6) return;
  CHECK_EQ(out.lines[0], std::string("7 3 1 3.5 -3 -3"));
  CHECK_EQ(out.lines[1], std::string("ab 3 12! true true true"));
  CHECK_EQ(out.lines[2], std::string("[1, 2, 3] 3 2.5 [1, 2]"));
  CHECK_EQ(out.lines[3], std::string("90 6ns 2 1.5us 2000"));
  CHECK_EQ(out.lines[4], std::string("2 2.5 4 2 3 3 1.3 1024"));
  CHECK_EQ(out.lines[5], std::string("1 11 5"));
}

TEST(engine, control_flow_and_functions) {
  const Outcome out = run_ok("def fib(n: Int) -> Int {\n"
                             "  if (n < 2) { return n; }\n"
                             "  return fib(n - 1) + fib(n - 2);\n"
                             "}\n"
                             "def never() -> Bool { fail(\"the right side of a decided && or || must not run\"); return true; }\n"
                             "var total = 0;\n"
                             "for i in 0 .. 5 { total = total + i; }\n"
                             "for v in [10, 20] { total = total + int(v); }\n"   // a list of numbers is a vector: its items are Float

                             "var n = 0;\n"
                             "while (n * n < 50) { n = n + 1; }\n"
                             "print(fib(15), total, n, false && never(), true || never());\n");
  CHECK_EQ(out.last(), std::string("610 40 8 false true"));
}

TEST(engine, run_time_errors_carry_their_line) {
  expect_runtime_error("let a = [1, 2];\nprint(a[5]);", 2, "index 5");
  expect_runtime_error("let zero = 0;\nlet x = 1;\nprint(x / zero);", 3, "division by zero");
  expect_runtime_error("let ok = false;\nassert(ok, \"it must hold\");", 2, "it must hold");
  expect_runtime_error("def f(n: Int) -> Int { return f(n + 1); }\nprint(f(0));", 1, "nested");
  // What was printed before the error stays printed.
  const Outcome out = run("print(\"before\");\nfail(\"stop here\");\nprint(\"after\");");
  CHECK(!out.ok);
  CHECK_EQ(out.text(), std::string("before\n"));
}

TEST(engine, a_static_error_runs_nothing) {
  const Outcome out = run("print(\"side effect\");\nlet x: Int = \"a\";");
  CHECK(!out.ok);
  CHECK(out.lines.empty());
  CHECK(!out.diagnostics.empty() && out.diagnostics[0].code == "E0302");
}

TEST(engine, a_program_that_calls_cpp_runs_compiled) {
  // The interpreter has no C++ to call: it says so before running anything, at the function.
  const Outcome out = run("print(\"side effect\");\nextern \"<cmath>\" {\n  def root(x: Float) -> Float = \"std::sqrt\";\n}\nprint(root(2.0));");
  CHECK(!out.ok);
  CHECK(out.lines.empty());
  CHECK(!out.diagnostics.empty() && out.diagnostics[0].code == "E0802" && out.diagnostics[0].span.line == 3);
  CHECK(!out.diagnostics.empty() && out.diagnostics[0].message.find("`root` is written in C++") != std::string::npos);
}

// --- elliptic conformal spaces ----------------------------------------------------------

TEST(engine, antipodes_are_one_point_in_an_elliptic_space) {
  const Outcome out = run_ok(std::string(kCloud) +
                             "let v = [0.3, -0.2, 0.5, 0.1, -0.7, 0.4];\n"
                             "let u = point(S, v);\n"
                             "let w = point(S, v * -1.0);\n"
                             "print(u == w, round(dist(u, w), 9), round(u ~ w, 9));\n"
                             "let a = nearest(S, u, 5);\n"
                             "let b = nearest(S, w, 5);\n"
                             "var same = true;\n"
                             "for k in 0 .. 5 { same = same && a[k].name == b[k].name && round(a[k].dist, 9) == round(b[k].dist, 9); }\n"
                             "print(same);\n"
                             "var longest = 0.0;\n"
                             "for k in 0 .. 300 { longest = max(longest, dist(u, lookup(S, \"p\" + str(k)))); }\n"
                             "print(longest <= pi / 2 + 0.000000001);\n");
  CHECK_EQ(out.lines.size(), 3u);
  if (out.lines.size() != 3) return;
  CHECK_EQ(out.lines[0], std::string("true 0 0"));
  CHECK_EQ(out.lines[1], std::string("true"));
  CHECK_EQ(out.lines[2], std::string("true"));  // no two points of an elliptic space are further apart than pi/2
}

TEST(engine, antipodes_differ_on_a_sphere) {
  const Outcome out = run_ok("space B { dim: 3, model: spherical }\n"
                             "let u = point(B, [0.0, 0.0, 1.0]);\n"
                             "let w = point(B, [0.0, 0.0, -1.0]);\n"
                             "print(u == w, round(dist(u, w), 6));\n");
  CHECK_EQ(out.last(), std::string("false 3.14159"));
}

TEST(engine, curvature_scales_geodesic_distance) {
  const Outcome out = run_ok("space A { dim: 3, kappa: 1.0 }\nspace B { dim: 3, kappa: 4.0 }\n"
                             "let d1 = dist(point(A, [1.0, 0.0, 0.0]), point(A, [1.0, 1.0, 0.0]));\n"
                             "let d4 = dist(point(B, [1.0, 0.0, 0.0]), point(B, [1.0, 1.0, 0.0]));\n"
                             "print(round(d1, 6), round(d4, 6), round(d1 / d4, 6));\n");
  CHECK_EQ(out.last(), std::string("0.785398 0.392699 2"));  // radius 1/sqrt(kappa)
}

TEST(engine, the_field_scales_conformal_distance) {
  const Outcome out = run_ok("space S { dim: 3, omega0: 1.5 }\n"
                             "let a = point(S, [1.0, 0.0, 0.0]);\n"
                             "let b = point(S, [1.0, 0.4, 0.0]);\n"
                             "let far = point(S, [0.0, 0.0, 1.0]);\n"
                             "let g = dist(a, b);\n"
                             "print(round(omega(a), 9), round((a ~ b) / g, 9));\n"                 // 1: omega0 everywhere
                             "let id = anchor(S, a, 2.0, 0.3);\n"
                             "print(round(omega(a), 9), omega(far) < 1.5001, (a ~ b) / g > 1.5, round(dist(a, b) - g, 12));\n"  // 2
                             "let before = a ~ b;\n"
                             "zoom(S, 3.0);\n"
                             "print(round((a ~ b) / before, 9), round(dist(a, b) - g, 12));\n"       // 3: zoom scales, geodesic stays
                             "zoom(S, 1.0);\n"
                             "print(round((a ~ b) - cdist(a, b), 12), abs(pathdist(a, b, 64) - (a ~ b)) / (a ~ b) < 0.05);\n"  // 4
                             "print(set_anchor(S, id, -0.5, 0.3), omega(a) < 1.5, set_anchor(S, 99, 1.0, 1.0));\n"  // 5: a negative weight compresses
                             "let target = adapt(S, far, 2.5, 1.0);\n"
                             "print(round(omega(far), 3) == round(target, 3), omega(far) > 1.6);\n");  // 6
  CHECK_EQ(out.lines.size(), 6u);
  if (out.lines.size() != 6) return;
  CHECK_EQ(out.lines[0], std::string("1.5 1.5"));
  CHECK_EQ(out.lines[1], std::string("3.5 true true 0"));
  CHECK_EQ(out.lines[2], std::string("3 0"));
  CHECK_EQ(out.lines[3], std::string("0 true"));
  CHECK_EQ(out.lines[4], std::string("true true false"));
  CHECK_EQ(out.lines[5], std::string("true true"));
}

TEST(engine, staged_route_equals_nearest_and_recall_is_measured) {
  const Outcome out = run_ok(std::string(kCloud) +
                             "var same = true;\n"
                             "var total = 0.0;\n"
                             "var worst = 1.0;\n"
                             "for j in 0 .. 40 {\n"
                             "  let t = float(j) + 0.5;\n"
                             "  let q = point(S, [cos(t * 1.1), sin(t * 2.9), cos(t * 0.7), sin(t * 1.9), cos(t * 3.3), sin(t * 0.21)]);\n"
                             "  let direct = nearest(S, q, 10);\n"
                             "  let staged = take(refine(hop(S, q, 1), 48), 10);\n"
                             "  for k in 0 .. 10 { same = same && direct[k].name == staged[k].name; }\n"
                             "  let truth = exact(S, q, 10);\n"
                             "  let r = recall(direct, truth);\n"
                             "  total = total + r;\n"
                             "  worst = min(worst, r);\n"
                             "  for k in 1 .. 10 { same = same && direct[k - 1].dist <= direct[k].dist; }\n"
                             "}\n"
                             "print(same, size(S), layers(S) > 1);\n"
                             "print(total / 40);\n");
  CHECK_EQ(out.lines.size(), 2u);
  if (out.lines.size() != 2) return;
  CHECK_EQ(out.lines[0], std::string("true 300 true"));
  CHECK_MSG(number(out.lines[1]) >= 0.95, "mean recall@10 over 40 queries was " << out.lines[1]);
}

TEST(engine, a_route_can_be_inspected_between_stages) {
  const Outcome out = run_ok(std::string(kCloud) +
                             "let q = point(S, [0.2, 0.4, -0.1, 0.8, 0.3, -0.5]);\n"
                             "let coarse = hop(S, q, 1);\n"
                             "let fine = refine(coarse, 32);\n"
                             "print(coarse.layer, coarse.refined, coarse.size >= 1, fine.layer, fine.refined, fine.size >= 10);\n"
                             "print(len(take(fine, 3)), len(take(fine, 0)), len(take(coarse, 1)));\n");
  CHECK_EQ(out.lines.size(), 2u);
  if (out.lines.size() != 2) return;
  CHECK_EQ(out.lines[0], std::string("1 false true 0 true true"));
  CHECK_EQ(out.lines[1], std::string("3 0 1"));
}

TEST(engine, insert_update_remove_lookup) {
  const Outcome out = run_ok("space S { dim: 3 }\n"
                             "insert(S, \"a\", [1.0, 0.0, 0.0]);\n"
                             "insert(S, \"b\", [0.0, 1.0, 0.0]);\n"
                             "insert(S, \"c\", [0.0, 0.0, 1.0]);\n"
                             "let q = point(S, [0.9, 0.1, 0.0]);\n"
                             "print(size(S), nearest(S, q, 1)[0].name, lookup(S, \"a\") == point(S, [2.0, 0.0, 0.0]));\n"
                             "print(update(S, \"a\", [0.0, 0.1, 1.0]), update(S, \"nobody\", [1.0, 0.0, 0.0]), nearest(S, q, 1)[0].name);\n"
                             "print(remove(S, \"b\"), remove(S, \"b\"), size(S), len(exact(S, q, 10)), len(nearest(S, q, 10)));\n"
                             "print(repair(S) >= 0, compact(S) >= 0, size(S), nearest(S, q, 1)[0].name);\n");
  CHECK_EQ(out.lines.size(), 4u);
  if (out.lines.size() != 4) return;
  CHECK_EQ(out.lines[0], std::string("3 a true"));
  CHECK_EQ(out.lines[1], std::string("true false b"));
  CHECK_EQ(out.lines[2], std::string("true false 2 2 2"));
  CHECK_EQ(out.lines[3], std::string("true true 2 a"));
  expect_runtime_error("space S { dim: 3 }\ninsert(S, \"a\", [1.0, 0.0, 0.0]);\ninsert(S, \"a\", [0.0, 1.0, 0.0]);", 3, "already holds");
  expect_runtime_error("space S { dim: 3 }\nprint(lookup(S, \"ghost\"));", 2, "no entity named");
  expect_runtime_error("space S { dim: 3 }\nlet v = [1.0, 2.0];\nlet n = len(v);\nprint(point(S, push(v, 1.0)), nearest(S, push(push(v, 1.0), 2.0), 1));", 4, "dim 3");
}

TEST(engine, an_empty_space_answers_with_nothing) {
  const Outcome out = run_ok("space S { dim: 3 }\nlet q = point(S, [1.0, 0.0, 0.0]);\n"
                             "print(len(nearest(S, q, 3)), len(exact(S, q, 3)), len(within(S, q, 1.0)), hop(S, q, 2).size, size(S));\n");
  CHECK_EQ(out.last(), std::string("0 0 0 0 0"));
}

TEST(engine, radius_and_arc_queries) {
  const Outcome out = run_ok("space S { dim: 3, M: 4 }\n"
                             "for i in 0 .. 9 {\n"
                             "  let t = float(i) * 0.19;\n"
                             "  insert(S, \"p\" + str(i), [cos(t), sin(t), 0.0]);\n"
                             "}\n"
                             "insert(S, \"pole\", [0.0, 0.0, 1.0]);\n"
                             "let near = within(S, point(S, [1.0, 0.0, 0.0]), 0.4);\n"
                             "var names = \"\";\n"
                             "for h in near { names = names + h.name + \" \"; }\n"
                             "print(names);\n"
                             "var all_inside = true;\n"
                             "for h in near { all_inside = all_inside && h.dist <= 0.4; }\n"
                             "print(all_inside);\n"
                             "let along = arc(S, point(S, [1.0, 0.0, 0.0]), point(S, [0.0, 1.0, 0.0]), 8, 1);\n"
                             "var pole_seen = false;\n"
                             "for h in along { pole_seen = pole_seen || h.name == \"pole\"; }\n"
                             "print(len(along) >= 5, pole_seen);\n");
  CHECK_EQ(out.lines.size(), 3u);
  if (out.lines.size() != 3) return;
  CHECK_EQ(out.lines[0], std::string("p0 p1 p2 "));  // 0, 0.19 and 0.38 radians away, nearest first
  CHECK_EQ(out.lines[1], std::string("true"));
  CHECK_EQ(out.lines[2], std::string("true false"));  // the arc stays on the equator
}

TEST(engine, a_plugin_free_embedding_places_text) {
  const Outcome out = run_ok("space D { dim: 64, embedding: hash }\n"
                             "for title in [\"conformal geometry\", \"quantum gates\", \"virtual actors\"] { insert(D, title, embed(D, title)); }\n"
                             "print(nearest(D, embed(D, \"Quantum Gate\"), 1)[0].name, embed(D, \"abc\") == embed(D, \"ABC\"));\n");
  CHECK_EQ(out.last(), std::string("quantum gates true"));
  expect_runtime_error("space D { dim: 8 }\nprint(embed(D, \"x\"));", 2, "no embedding");
}

// --- actors -----------------------------------------------------------------------------

TEST(engine, entities_are_virtual_actors) {
  const Outcome out = run("space S { dim: 3 }\n"
                             "insert(S, \"a\", [1.0, 0.0, 0.0]);\n"
                             "insert(S, \"b\", [0.0, 1.0, 0.0]);\n"
                             "let e = nearest(S, [0.9, 0.1, 0.0], 1)[0].entity;\n"
                             "print(e.type, e.key, is_active(e), activations(e));\n"                      // 1: nothing exists yet
                             "print(await e ? Name(), await e ? Space(), await e ? Touch(), await e ? Touch(), is_active(e));\n"  // 2
                             "e ! Set(\"colour\", \"red\");\n"
                             "print(passivate(e), is_active(e), state_of(e));\n"                          // 3
                             "print(await e ? Touch(), await e ? Get(\"colour\"), activations(e), passivations(e));\n"  // 4: state came back
                             "update(S, \"a\", [0.0, 0.0, 1.0]);\n"
                             "print(await e ? Vector());\n"                                               // 5: the entity follows its point
                             "remove(S, \"a\");\n"
                             "settle();\n"
                             "let gone = e ? Name();\n"
                             "print(\"asked\");\n"
                             "print(await gone);\n");
  CHECK(!out.ok);  // the last await reports that the entity was removed
  CHECK_EQ(out.lines.size(), 6u);
  if (out.lines.size() != 6) return;
  CHECK_EQ(out.lines[0], std::string("Entity S/a false 0"));
  CHECK_EQ(out.lines[1], std::string("a S 1 2 true"));
  CHECK_EQ(out.lines[2], std::string("true false passive"));
  CHECK_EQ(out.lines[3], std::string("3 red 2 1"));
  CHECK_EQ(out.lines[4], std::string("[0, 0, 1]"));
  CHECK_EQ(out.lines[5], std::string("asked"));
  CHECK(!out.diagnostics.empty() && out.diagnostics.back().message.find("was removed") != std::string::npos);
  CHECK(!out.diagnostics.empty() && out.diagnostics.back().span.line == 16);
}

TEST(engine, idle_entities_are_passivated_by_the_sweep) {
  const Outcome out = run_ok("system { entity_idle: 2s }\nspace S { dim: 3 }\n"
                             "insert(S, \"a\", [1.0, 0.0, 0.0]);\n"
                             "let e = nearest(S, [1.0, 0.0, 0.0], 1)[0].entity;\n"
                             "print(await e ? Touch(), sweep(), is_active(e));\n"
                             "advance(3s);\n"
                             "print(sweep(), is_active(e), await e ? Touch());\n");
  CHECK_EQ(out.lines.size(), 2u);
  if (out.lines.size() != 2) return;
  CHECK_EQ(out.lines[0], std::string("1 0 true"));
  CHECK_EQ(out.lines[1], std::string("1 false 2"));
}

TEST(engine, declared_actors_have_a_lifecycle) {
  const Outcome out = run_ok("actor Counter [idle: 5s] {\n"
                             "  state count: Int = 10;\n"
                             "  on activate { print(\"up\", self.key, count); }\n"
                             "  on passivate { print(\"down\", self.key, count); }\n"
                             "  on Add(n: Int) -> Int { count = count + n; return count; }\n"
                             "}\n"
                             "let c = Counter(\"k\");\n"
                             "print(is_active(c), state_of(c));\n"
                             "c ! Add(1);\n"
                             "c ! Add(2);\n"
                             "print(await c ? Add(3));\n"
                             "advance(6s);\n"
                             "print(sweep(), is_active(c));\n"
                             "print(await c ? Add(4), activations(c), passivations(c));\n");
  const std::vector<std::string> expected = {"false idle", "up k 10", "16", "down k 16", "1 false", "up k 16", "20 2 1"};
  CHECK_EQ(out.text(), [&] {
    std::string joined;
    for (const std::string& line : expected) joined += line + "\n";
    return joined;
  }());
}

TEST(engine, actors_ask_each_other) {
  const Outcome out = run_ok("actor Account {\n"
                             "  state balance: Int = 100;\n"
                             "  on Withdraw(n: Int) -> Int { assert(n <= balance, \"not enough\"); balance = balance - n; return balance; }\n"
                             "  on Deposit(n: Int) -> Int { balance = balance + n; return balance; }\n"
                             "  on Balance() -> Int { return balance; }\n"
                             "}\n"
                             "actor Teller {\n"
                             "  on Move(source: Actor<Account>, target: Actor<Account>, n: Int) -> Int {\n"
                             "    let left = await source ? Withdraw(n);\n"
                             "    let there = await target ? Deposit(n);\n"
                             "    return left + there;\n"
                             "  }\n"
                             "}\n"
                             "let a = Account(\"a\");\n"
                             "let b = Account(\"b\");\n"
                             "print(await Teller(\"t\") ? Move(a, b, 30), await a ? Balance(), await b ? Balance());\n");
  CHECK_EQ(out.last(), std::string("200 70 130"));
}

TEST(engine, a_failing_handler_answers_the_asker_with_its_error) {
  const Outcome out = run("actor Strict {\n"
                          "  on Check(n: Int) -> Int {\n"
                          "    assert(n > 0, \"n must be positive\");\n"
                          "    return n;\n"
                          "  }\n"
                          "}\n"
                          "print(await Strict(\"s\") ? Check(1));\n"
                          "print(await Strict(\"s\") ? Check(0));\n"
                          "print(\"not reached\");\n");
  CHECK(!out.ok);
  CHECK_EQ(out.text(), std::string("1\n"));
  CHECK_EQ(out.diagnostics.size(), 1u);
  if (out.diagnostics.empty()) return;
  CHECK_EQ(out.diagnostics[0].span.line, 8);
  CHECK(out.diagnostics[0].message.find("Strict/s") != std::string::npos);
  CHECK(out.diagnostics[0].message.find("line 3: assertion failed: n must be positive") != std::string::npos);
}

TEST(engine, supervision_policies) {
  // restart (the default): the actor starts again from its last snapshot, and from its
  // initial state when it never took one
  Outcome out = run_ok("actor W [max_restarts: 5] {\n"
                       "  state done: Int = 0;\n"
                       "  on Work(n: Int) -> Int { assert(n >= 0, \"bad\"); done = done + n; return done; }\n"
                       "  on Save() -> Int { checkpoint(); return done; }\n"
                       "}\n"
                       "let w = W(\"w\");\n"
                       "print(await w ? Work(5));\n"
                       "w ! Work(-1);\n"
                       "settle();\n"
                       "print(restarts(w), state_of(w), await w ? Work(1));\n"
                       "print(await w ? Work(4), await w ? Save());\n"
                       "w ! Work(-1);\n"
                       "settle();\n"
                       "print(restarts(w), await w ? Work(1));\n");
  CHECK_EQ(out.lines.size(), 4u);
  if (out.lines.size() == 4) {
    CHECK_EQ(out.lines[0], std::string("5"));
    CHECK_EQ(out.lines[1], std::string("1 passive 1"));
    CHECK_EQ(out.lines[2], std::string("5 5"));
    CHECK_EQ(out.lines[3], std::string("2 6"));
  }

  // stop
  out = run_ok("actor W [on_failure: stop] {\n"
               "  on Work(n: Int) -> Int { assert(n >= 0, \"bad\"); return n; }\n"
               "}\n"
               "let w = W(\"w\");\n"
               "w ! Work(-1);\n"
               "settle();\n"
               "print(state_of(w));\n");
  CHECK_EQ(out.last(), std::string("stopped"));

  // a supervisor decides: restart twice, then stop
  out = run_ok("actor Boss {\n"
               "  state seen: Int = 0;\n"
               "  on failure(child, error) {\n"
               "    seen = seen + 1;\n"
               "    if (seen > 2) { return \"stop\"; }\n"
               "    return \"restart\";\n"
               "  }\n"
               "  on Seen() -> Int { return seen; }\n"
               "}\n"
               "actor W [supervisor: Boss(\"b\"), max_restarts: 10] {\n"
               "  on Work(n: Int) -> Int { assert(n >= 0, \"bad\"); return n; }\n"
               "}\n"
               "let w = W(\"w\");\n"
               "w ! Work(-1);\n"
               "settle();\n"
               "print(state_of(w), restarts(w));\n"
               "w ! Work(-1);\n"
               "w ! Work(-1);\n"
               "settle();\n"
               "print(state_of(w), await Boss(\"b\") ? Seen());\n");
  CHECK_EQ(out.lines.size(), 2u);
  if (out.lines.size() != 2) return;
  CHECK_EQ(out.lines[0], std::string("passive 1"));  // restarted: it wakes with its next message
  CHECK_EQ(out.lines[1], std::string("stopped 3"));
}

TEST(engine, the_same_seed_replays_the_same_run) {
  const std::string program = std::string(kCloud) +
                              "actor Flipper {\n"
                              "  state heads: Int = 0;\n"
                              "  on Flip() -> Int with quantum_stochastic { let q = qubit(); h q; heads = heads + int(measure q); return heads; }\n"
                              "}\n"
                              "var bits = \"\";\n"
                              "for i in 0 .. 60 {\n"
                              "  let q = qubit();\n"
                              "  h q;\n"
                              "  bits = bits + str(int(measure q));\n"
                              "  Flipper(\"f\" + str(i % 3)) ! Flip();\n"
                              "}\n"
                              "settle();\n"
                              "print(bits);\n"
                              "print(await Flipper(\"f0\") ? Flip(), await Flipper(\"f1\") ? Flip(), await Flipper(\"f2\") ? Flip());\n"
                              "for h in nearest(S, [0.1, 0.9, 0.2, -0.4, 0.3, 0.6], 4) { print(h.name, h.dist); }\n";
  EngineOptions seven;
  seven.seed = 7;
  EngineOptions eight;
  eight.seed = 8;
  const Outcome a = run_ok(program, seven);
  const Outcome b = run_ok(program, seven);
  const Outcome c = run_ok(program, eight);
  CHECK(a.lines.size() == 6);
  CHECK_EQ(a.text(), b.text());
  CHECK(a.text() != c.text());  // 60 fair bits: two seeds agree with probability 2^-60
}

TEST(engine, the_thread_pool_runs_the_same_program) {
  const std::string program = "actor Tally {\n"
                              "  state sum: Int = 0;\n"
                              "  on Add(n: Int) { sum = sum + n; }\n"
                              "  on Sum() -> Int { return sum; }\n"
                              "}\n"
                              "actor Feeder {\n"
                              "  on Feed(to: Actor<Tally>, count: Int) { for i in 0 .. count { to ! Add(1); } }\n"
                              "}\n"
                              "space S { dim: 3 }\n"
                              "for i in 0 .. 50 { insert(S, \"p\" + str(i), [cos(float(i)), sin(float(i)), 0.3]); }\n"
                              "for i in 0 .. 8 { Feeder(\"f\" + str(i)) ! Feed(Tally(\"t\"), 250); }\n"
                              "settle();\n"
                              "let q = qreg(2);\nh q[0];\ncx q[0], q[1];\n"
                              "print(await Tally(\"t\") ? Sum(), size(S), nearest(S, [1.0, 0.0, 0.3], 1)[0].name, round(expect(\"ZZ\", q), 9));\n";
  EngineOptions pooled;
  pooled.threads = 4;
  const Outcome threaded = run_ok(program, pooled);
  const Outcome replay = run_ok(program);
  CHECK_EQ(threaded.last(), std::string("2000 50 p0 1"));
  CHECK_EQ(replay.last(), threaded.last());
}

// --- quantum ----------------------------------------------------------------------------

TEST(engine, gate_identities) {
  const Outcome out = run_ok("gate pair(a, b) { h a; cx a, b; }\n"
                             "gate turn(theta: Angle, q) { rz(theta) q; ry(theta / 2) q; }\n"
                             "let r = qreg(3);\n"
                             "h r[0]; z r[0]; h r[0];\n"
                             "print(round(prob(r[0]), 9));\n"                                    // 1: HZH = X
                             "x r[0];\n"
                             "turn(70deg) r[0]; inv @ turn(70deg) r[0];\n"
                             "s r[0]; inv @ s r[0]; t r[0]; inv @ t r[0];\n"
                             "print(round(prob(r[0]), 9));\n"                                    // 2: inverses undo
                             "pow(2) @ s r[1]; z r[1]; pow(0.5) @ x r[1]; pow(0.5) @ x r[1];\n"
                             "print(round(prob(r[1]), 9));\n"                                    // 3: s^2 = z, sqrt(x)^2 = x
                             "ctrl @ x r[0], r[2];\n"
                             "negctrl @ x r[1], r[2];\n"
                             "print(round(prob(r[2]), 9));\n"                                    // 4: r0 = 0, r1 = 1: neither fires
                             "x r[0];\n"
                             "ctrl @ x r[0], r[2];\n"
                             "ctrl(2) @ z r[0], r[1], r[2];\n"
                             "ctrl @ negctrl @ x r[0], r[1], r[2];\n"
                             "print(round(prob(r[2]), 9));\n"                                    // 5: only the first fires
                             "reset r;\n"
                             "pair r[0], r[1];\n"
                             "print(round(expect(\"ZZ\", r[0], r[1]), 9), round(expect(\"XX\", r[0], r[1]), 9), round(expect(\"ZI\", r[0], r[1]), 9));\n"  // 6
                             "inv @ pair r[0], r[1];\n"
                             "swap r[0], r[2];\n"
                             "x r[2];\n"
                             "print(round(prob(r[0]), 9), round(prob(r[2]), 9));\n");            // 7
  const std::vector<std::string> expected = {"1", "0", "1", "0", "1", "1 1 0", "0 1"};
  CHECK_EQ(out.lines.size(), expected.size());
  for (std::size_t i = 0; i < expected.size() && i < out.lines.size(); ++i) CHECK_EQ(out.lines[i], expected[i]);
}

TEST(engine, measurement_follows_the_born_rule) {
  EngineOptions options;
  options.seed = 12345;
  const Outcome out = run_ok("var ones = 0;\n"
                             "for shot in 0 .. 4000 {\n"
                             "  let q = qubit();\n"
                             "  ry(70deg) q;\n"
                             "  ones = ones + int(measure q);\n"
                             "}\n"
                             "print(ones);\n"
                             "var agree = 0;\n"
                             "for shot in 0 .. 500 {\n"
                             "  let r = qreg(2);\n"
                             "  h r[0];\n"
                             "  cx r[0], r[1];\n"
                             "  let m = measure r;\n"
                             "  if (m[0] == m[1]) { agree = agree + 1; }\n"
                             "}\n"
                             "print(agree);\n",
                             options);
  CHECK_EQ(out.lines.size(), 2u);
  if (out.lines.size() != 2) return;
  const double p = std::sin(35.0 * 3.14159265358979323846 / 180.0) * std::sin(35.0 * 3.14159265358979323846 / 180.0);
  const double sigma = std::sqrt(4000.0 * p * (1.0 - p));
  CHECK_MSG(std::fabs(number(out.lines[0]) - 4000.0 * p) < 5.0 * sigma,
            "ry(70deg): " << out.lines[0] << " ones of 4000, expected " << 4000.0 * p << " +- " << sigma);
  CHECK_EQ(out.lines[1], std::string("500"));  // a Bell pair always agrees
}

TEST(engine, mid_circuit_measurement_feeds_forward) {
  const Outcome out = run_ok("def teleport(theta: Angle) -> Float with quantum_stochastic {\n"
                             "  let message = qubit();\n  let here = qubit();\n  let there = qubit();\n"
                             "  ry(theta) message;\n  h here;\n  cx here, there;\n  cx message, here;\n  h message;\n"
                             "  let m1 = measure message;\n  let m2 = measure here;\n"
                             "  if (m2 == 1) { x there; }\n  if (m1 == 1) { z there; }\n"
                             "  return prob(there);\n"
                             "}\n"
                             "var worst = 0.0;\n"
                             "for i in 0 .. 24 {\n"
                             "  let theta = rad(float(i) * 0.26);\n"
                             "  let expected = sin(float(i) * 0.13) * sin(float(i) * 0.13);\n"
                             "  worst = max(worst, abs(teleport(theta) - expected));\n"
                             "}\n"
                             "print(worst < 0.000000001);\n");
  CHECK_EQ(out.last(), std::string("true"));
}

TEST(engine, qubit_rules_hold_at_run_time_where_the_checker_cannot_see) {
  // The checker does not follow computed indices; the machine does.
  expect_runtime_error("let r = qreg(2);\nlet i = 1;\nlet j = 2 - 1;\ncx r[i], r[j];", 4, "twice");
  expect_runtime_error("let r = qreg(2);\nvar i = 0;\nlet m = measure r[i];\ni = i + 0;\nh r[i];", 5, "after measurement");
  expect_runtime_error("let r = qreg(2);\nlet i = 7;\nh r[i];", 3, "index 7");
  expect_runtime_error("quantum { max_qubits: 3 }\nlet a = qreg(2);\nlet b = qreg(2);", 3, "limit is 3");
  // Qubits are released at the end of their scope, so a loop does not exhaust the machine.
  const Outcome out = run_ok("quantum { max_qubits: 2 }\nfor i in 0 .. 50 { let r = qreg(2); h r[0]; }\nprint(\"done\");");
  CHECK_EQ(out.last(), std::string("done"));
}

TEST(engine, timing_boxes_and_stretches) {
  const Outcome out = run_ok("defcal h [duration: 30ns];\n"
                             "let q = qubit();\nlet p = qubit();\nlet pad: Stretch;\n"
                             "print(durationof({ h q; }), durationof({ x q; }), durationof({ h q; cx q, p; }), durationof({ h q; x p; }));\n"
                             "print(durationof({ delay[75ns] q; x q; }), durationof({ ctrl @ x q, p; }), durationof({ barrier q, p; }));\n"
                             "box [duration: 400ns] { delay[pad] q; h q; delay[pad] q; }\n"
                             "box [duration: 30ns] { h q; }\n"
                             "print(round(prob(q), 9));\n");
  CHECK_EQ(out.lines.size(), 3u);
  if (out.lines.size() != 3) return;
  CHECK_EQ(out.lines[0], std::string("30ns 50ns 330ns 50ns"));
  CHECK_EQ(out.lines[1], std::string("125ns 300ns 0ns"));
  CHECK_EQ(out.lines[2], std::string("0"));  // h twice
  expect_runtime_error("let q = qubit();\nbox [duration: 20ns] {\n  h q;\n}", 2, "box");
}

TEST(engine, noise_needs_the_density_backend_and_lowers_correlations) {
  const Outcome clean = run_ok("let r = qreg(2);\nh r[0];\ncx r[0], r[1];\nprint(round(expect(\"ZZ\", r), 9));");
  CHECK_EQ(clean.last(), std::string("1"));
  const Outcome noisy = run_ok("quantum { backend: density, depolarizing: 0.05 }\n"
                               "let r = qreg(2);\nh r[0];\ncx r[0], r[1];\nprint(expect(\"ZZ\", r), expect(\"XX\", r));\n"
                               "let q = qubit();\nx q;\nchannel amplitude_damping(0.25) q;\nprint(prob(q));\n");
  CHECK_EQ(noisy.lines.size(), 2u);
  if (noisy.lines.size() != 2) return;
  const double zz = number(noisy.lines[0].substr(0, noisy.lines[0].find(' ')));
  CHECK_MSG(zz > 0.6 && zz < 0.95, "<ZZ> of a Bell pair with 5% depolarizing per gate: " << zz);
  const double p1 = number(noisy.lines[1]);
  CHECK_MSG(p1 > 0.65 && p1 < 0.75, "P(1) after x and amplitude damping 0.25: " << p1);
  // T1 decay during a delay
  const Outcome decay = run_ok("quantum { backend: density, t1: 100us }\nlet q = qubit();\nx q;\ndelay[100us] q;\nprint(prob(q));");
  CHECK_NEAR(number(decay.last()), std::exp(-1.0), 2e-3);
  // Readout errors flip reports, not states.
  EngineOptions options;
  options.seed = 99;
  const Outcome readout = run_ok("quantum { backend: density, readout_p01: 0.1 }\n"
                                 "var wrong = 0;\n"
                                 "for shot in 0 .. 3000 { let q = qubit(); wrong = wrong + int(measure q); }\n"
                                 "print(wrong);\n",
                                 options);
  CHECK_MSG(std::fabs(number(readout.last()) - 300.0) < 5.0 * std::sqrt(3000.0 * 0.1 * 0.9),
            "|0> read as 1 in " << readout.last() << " of 3000 shots, expected about 300");
  // The statevector backend refuses noise it cannot represent.
  expect_runtime_error("quantum { depolarizing: 0.05 }\nlet q = qubit();", 1, "density");
}

TEST(engine, quantum_kernels) {
  const Outcome exact = run_ok("space S { dim: 4 }\n"
                               "let u = point(S, [0.5, 0.0, 0.9, 0.1]);\n"
                               "let v = point(S, [0.7, 0.0, 0.7, 0.1]);\n"
                               "let w = point(S, [0.0, 1.0, 0.0, 0.0]);\n"
                               "print(round(q_swap_kernel(u, u, S), 9), round(q_swap_kernel(u, w, S), 9));\n"
                               "print(round(q_swap_kernel(u, v, S) - cos(dist(u, v)) * cos(dist(u, v)), 9));\n"
                               "print(round(q_swap_kernel(u, point(S, [-0.5, 0.0, -0.9, -0.1]), S), 9));\n"
                               "let a = qreg(1);\nlet b = qreg(1);\nry(40deg) a[0];\nry(40deg) b[0];\n"
                               "print(round(q_angle_sim(a, b), 9));\n"
                               "ry(50deg) b[0];\n"   // b is now ry(90deg)|0>: the overlap is cos^2(25deg)
                               "print(round(q_angle_sim(a, b), 4));\n");
  CHECK_EQ(exact.lines.size(), 5u);
  if (exact.lines.size() != 5) return;
  CHECK_EQ(exact.lines[0], std::string("1 0"));
  CHECK_EQ(exact.lines[1], std::string("0"));
  CHECK_EQ(exact.lines[2], std::string("1"));   // the kernel of an elliptic space: u and -u are one point
  CHECK_EQ(exact.lines[3], std::string("1"));
  CHECK_EQ(exact.lines[4], std::string("0.8214"));

  EngineOptions options;
  options.seed = 5;
  const Outcome sampled = run_ok("space S { dim: 4 }\nquantum { shots: 4000 }\n"
                                 "let u = point(S, [0.5, 0.0, 0.9, 0.1]);\n"
                                 "let v = point(S, [0.7, 0.0, 0.7, 0.1]);\n"
                                 "print(q_swap_kernel(u, v, S), cos(dist(u, v)) * cos(dist(u, v)));\n",
                                 options);
  const std::string line = sampled.last();
  const double estimate = number(line.substr(0, line.find(' ')));
  const double truth = number(line.substr(line.find(' ') + 1));
  CHECK_MSG(std::fabs(estimate - truth) < 0.08 && estimate != truth, "sampled kernel " << estimate << " against " << truth);
}

TEST(engine, openqasm_export_of_what_ran) {
  EngineOptions options;
  options.record_quantum = true;
  options.out = [](std::string_view) {};
  Engine engine(std::move(options));
  std::vector<Diagnostic> diagnostics;
  const bool ok = engine.run("gate pair(a, b) { h a; cx a, b; }\n"
                             "let r = qreg(2);\n"
                             "pair r[0], r[1];\n"
                             "ctrl @ rz(pi / 4) r[0], r[1];\n"
                             "negctrl @ inv @ s r[0], r[1];\n"
                             "pow(0.5) @ x r[1];\n"
                             "delay[20ns] r[0];\n"
                             "barrier r;\n"
                             "let m = measure r[0];\n"
                             "if (m == 1) { x r[1]; }\n"
                             "reset r[0];\n",
                             diagnostics);
  CHECK(ok);
  const std::string qasm = engine.export_qasm();
  for (const char* part : {"OPENQASM 3.0;", "gate pair a, b {", "qubit[2] q;", "pair q[0], q[1];", "ctrl @ rz(", "negctrl @ inv @ s q[0], q[1];",
                           "pow(0.5) @ x q[1];", "delay[20ns] q[0];", "barrier q[0], q[1];", "= measure q[0];", "reset q[0];"}) {
    CHECK_MSG(qasm.find(part) != std::string::npos, "the export lacks `" << part << "`:\n" << qasm);
  }
  // Without recording nothing is kept.
  EngineOptions plain;
  plain.out = [](std::string_view) {};
  Engine other(std::move(plain));
  CHECK(other.run("let q = qubit();\nh q;\n", diagnostics));
  CHECK(other.export_qasm().find("h q") == std::string::npos);
}

// --- traces, chunks, globals ---------------------------------------------------------------

TEST(engine, explain_trace_covers_routes_quantum_actors_and_messages) {
  EngineOptions options;
  options.trace = true;
  options.out = [](std::string_view) {};
  Engine engine(std::move(options));
  std::vector<Diagnostic> diagnostics;
  CHECK(engine.run("space S { dim: 3 }\n"
                   "insert(S, \"a\", [1.0, 0.0, 0.0]);\ninsert(S, \"b\", [0.0, 1.0, 0.0]);\n"
                   "actor Echo { on Say(text: String) -> String { return text; } }\n"
                   "let hits = nearest(S, [0.9, 0.1, 0.0], 1);\n"
                   "let truth = exact(S, [0.9, 0.1, 0.0], 1);\n"
                   "let q = qubit();\nh q;\nlet m = measure q;\n"
                   "print(await Echo(\"e\") ? Say(\"hello\"));\n",
                   diagnostics));
  const std::vector<TraceEvent> trace = engine.take_trace();
  std::map<std::string, std::string> text_by_kind;
  std::uint64_t last = 0;
  bool ordered = true;
  for (const TraceEvent& e : trace) {
    text_by_kind[e.kind] += e.actor + " " + e.text + "\n";
    ordered = ordered && e.seq > last;
    last = e.seq;
  }
  CHECK(ordered);
  for (const char* kind : {"route", "quantum", "actor", "message", "print"}) {
    CHECK_MSG(text_by_kind.count(kind) == 1, "no trace event of kind " << kind);
  }
  const std::string& route = text_by_kind["route"];
  CHECK(route.find("Query/main nearest in S: descend -> beam -> take") != std::string::npos);
  CHECK(route.find("approximate") != std::string::npos);
  CHECK(route.find("exact in S: scan -> take   [exact scan]") != std::string::npos);
  CHECK(route.find("result: a ") != std::string::npos);
  CHECK(route.find("hops") != std::string::npos);
  CHECK(text_by_kind["quantum"].find("measure") != std::string::npos);
  CHECK(text_by_kind["quantum"].find("QuantumExecutor/main") != std::string::npos);
  CHECK(text_by_kind["actor"].find("Echo/e activated") != std::string::npos);
  CHECK(text_by_kind["message"].find("main ask Echo/e Say") != std::string::npos);
  CHECK(text_by_kind["print"].find("hello") != std::string::npos);
  CHECK(!trace.empty() && to_json(trace.front()).find("\"seq\":") != std::string::npos);
  CHECK(engine.take_trace().empty());  // taken means taken
  CHECK(engine.ir().find("route plans") != std::string::npos);
}

TEST(engine, chunks_share_one_session) {
  Sink sink;
  EngineOptions options;
  options.out = sink.fn();
  Engine engine(std::move(options));
  std::vector<Diagnostic> d;
  CHECK(engine.run("space S { dim: 3 }\nlet x = 20;\ndef twice(n: Int) -> Int { return n * 2; }\n"
                   "actor Box { state v: Int = 0; on Put(n: Int) -> Int { v = v + n; return v; } }\n",
                   d));
  CHECK(engine.run("insert(S, \"a\", [1.0, 0.0, 0.0]);\nlet y = twice(x) + 2;\nprint(y, await Box(\"b\") ? Put(y));\n", d));
  CHECK(!engine.run("let z = y + nope;\n", d));       // a static error: nothing ran, nothing was declared
  CHECK(!engine.run("print(1 / (y - 42));\n", d));    // a run-time error
  d.clear();
  CHECK(engine.run("let z = y + 1;\nprint(z, size(S), await Box(\"b\") ? Put(1));\n", d));
  CHECK(d.empty());
  CHECK(!engine.run("system { seed: 3 }\n", d));       // the system is already running
  CHECK_EQ(sink.lines.size(), 2u);
  if (sink.lines.size() == 2) {
    CHECK_EQ(sink.lines[0], std::string("42 42"));
    CHECK_EQ(sink.lines[1], std::string("43 1 43"));
  }
  const std::optional<RuntimeValue> y = engine.global("y");
  CHECK(y.has_value() && y->is<std::int64_t>() && y->as<std::int64_t>() == 42);
  CHECK(!engine.global("nope").has_value());
  CHECK(engine.system() != nullptr);
}

TEST(engine, top_level_qubits_live_across_chunks) {
  Sink sink;
  EngineOptions options;
  options.out = sink.fn();
  Engine engine(std::move(options));
  std::vector<Diagnostic> d;
  CHECK(engine.run("let q = qubit();\nx q;\n", d));
  CHECK(engine.run("print(round(prob(q), 9));\n", d));
  CHECK_MSG(d.empty(), (d.empty() ? std::string() : d[0].message));
  CHECK(!sink.lines.empty() && sink.lines.back() == "1");
}

TEST(engine, a_session_keeps_the_names_its_chunks_import_and_declare) {
  Sink sink;
  EngineOptions options;
  options.out = sink.fn();
  Engine engine(std::move(options));
  std::vector<Diagnostic> d;
  // The library by name, and a name of the session's own: both are there for the chunks that follow.
  CHECK(engine.run("import \"std:list\" as list;\nprivate def twice(n: Int) -> Int { return n * 2; }\n"
                   "def sort(n: Int) -> Int { return n + 1; }\n",
                   d));
  CHECK(engine.run("var xs: List<Int> = [3, 1, 2];\nlist.sort(inout xs);\nprint(xs, twice(4), sort(1), list.keep(xs, fn(x) => x > 1));\n", d));
  CHECK(!engine.run("print(count(xs, fn(x) => x > 2));\n", d));  // not known plainly: the module was imported by name
  d.clear();
  // Imported plainly later, the module's names are known plainly too - beside the session's own `sort`.
  CHECK(engine.run("import \"std:list\";\nprint(count(xs, fn(x) => x > 2), sort(5), list.count(xs, fn(x) => x > 0));\n", d));
  CHECK_MSG(d.empty(), "unexpected: " << (d.empty() ? std::string() : d[0].message));
  CHECK_EQ(sink.lines.size(), 2u);
  if (sink.lines.size() == 2) {
    CHECK_EQ(sink.lines[0], std::string("[1, 2, 3] 8 2 [2, 3]"));
    CHECK_EQ(sink.lines[1], std::string("1 6 3"));
  }
}

TEST(engine, a_match_runs_the_first_case_that_takes_the_value) {
  Sink sink;
  EngineOptions options;
  options.out = sink.fn();
  Engine engine(std::move(options));
  std::vector<Diagnostic> d;
  CHECK(engine.run("enum Shape { Circle(Float), Rect(Float, Float), Dot, Empty }\n"
                   "def kind(b: U8) -> String {\n"
                   "  return match (b) { 48 .. 58 => \"digit\", 65 .. 91 | 97 .. 123 => \"letter\", 9 | 10 | 32 => \"space\", _ => \"other\", };\n"
                   "}\n"
                   "def area(s: Shape) -> Float { return match (s) { Circle(r) => 3.0 * r * r, Rect(w, h) => w * h, Dot | Empty => 0, }; }\n"
                   "def word(n: Int) -> String {\n"
                   "  match (n) { 0 => { return \"zero\"; } -2 .. 0 | 1 | 2 => { return \"few\"; } 3 .. 10 => { return \"some\"; } _ => { return \"many\"; } }\n"
                   "}\n"
                   "def colour(name: String) -> Option<Int> { return match (name) { \"red\" => Some(1), \"green\" | \"lime\" => Some(2), _ => None, }; }\n",
                   d));
  CHECK(engine.run("print(kind(48), kind(57), kind(58), kind(90), kind(91), kind(122), kind(10), kind(0));\n"
                   "print(area(Circle(2.0)), area(Rect(2.0, 3.5)), area(Dot), area(Empty));\n"
                   "print(word(0), word(-2), word(-3), word(2), word(3), word(9), word(10));\n"
                   "print(colour(\"red\"), colour(\"lime\"), colour(\"blue\"));\n",
                   d));
  // The first case that takes the value runs, also when a later one would; a value is worked out once.
  CHECK(engine.run("def next() -> Int { return 7; }\n"
                   "let n = 5;\nlet first = match (n) { 0 .. 10 => \"range\", 5 => \"five\", _ => \"other\", };\n"
                   "var total = 0;\nfor i in 0 .. 6 { total += match (i) { 0 | 1 => 1, 2 .. 4 => 10, _ => 100, }; }\n"
                   "let yes = match (n > 3) { true => \"yes\", false => \"no\", };\n"
                   "print(first, total, yes, 1 + match (next()) { 7 => 10, _ => 20, } * 2);\n",
                   d));
  CHECK_MSG(d.empty(), "unexpected: " << (d.empty() ? std::string() : d[0].message));
  CHECK_EQ(sink.lines.size(), 5u);
  if (sink.lines.size() == 5) {
    CHECK_EQ(sink.lines[0], std::string("digit digit other letter other letter space other"));
    CHECK_EQ(sink.lines[1], std::string("12 7 0 0"));
    CHECK_EQ(sink.lines[2], std::string("zero few many few some some many"));
    CHECK_EQ(sink.lines[3], std::string("Some(1) Some(2) None"));
    CHECK_EQ(sink.lines[4], std::string("range 222 yes 21"));
  }
}

TEST(engine, a_chunk_that_fails_while_running_declares_nothing) {
  Sink sink;
  EngineOptions options;
  options.out = sink.fn();
  Engine engine(std::move(options));
  std::vector<Diagnostic> d;
  CHECK(engine.run("quantum { max_qubits: 4 }\nspace S { dim: 3 }\nlet kept = qreg(1);\nvar count = 1;\n", d));
  // This chunk takes the three remaining qubits, changes a variable and the space,
  // declares a name and then fails.
  CHECK(!engine.run("let a = qreg(3);\ncount = count + 1;\ninsert(S, \"p\", [1.0, 0.0, 0.0]);\nlet later = 5;\nfail(\"boom\");\n", d));
  CHECK(!engine.global("a").has_value());
  CHECK(!engine.global("later").has_value());
  d.clear();
  // Its qubits are free again and its names can be declared anew, with other types.
  // What it did before the error - the assignment, the insert - has happened.
  CHECK(engine.run("let a = qreg(3);\nlet later = \"text\";\nx kept[0];\n"
                   "print(count, size(S), later, round(prob(kept[0]), 6), round(prob(a[2]), 6));\n",
                   d));
  CHECK_MSG(d.empty(), (d.empty() ? std::string() : d[0].code + ": " + d[0].message));
  CHECK(!sink.lines.empty() && sink.lines.back() == "2 1 text 1 0");
  // A qubit of an earlier chunk that the failed chunk measured: the checker no longer
  // knows, the machine does.
  CHECK(!engine.run("let m = measure kept[0];\nfail(\"after the measurement\");\n", d));
  d.clear();
  CHECK(!engine.run("h kept[0];\n", d));
  CHECK(d.size() == 1 && d[0].code == "E0900" && d[0].message.find("after measurement") != std::string::npos);
  d.clear();
  CHECK(engine.run("reset kept[0];\nh kept[0];\nprint(round(prob(kept[0]), 6));\n", d));
  CHECK(!sink.lines.empty() && sink.lines.back() == "0.5");
}

TEST(engine, a_chunk_whose_declarations_do_not_load_is_forgotten) {
  Sink sink;
  EngineOptions options;
  options.out = sink.fn();
  Engine engine(std::move(options));
  std::vector<Diagnostic> d;
  CHECK(engine.run("let x = 1;\n", d));
  // The metric does not exist, so nothing of this chunk takes effect.
  CHECK(!engine.run("space P { dim: 3, metric: no_such_metric }\nlet y = 2;\ndef f() -> Int { return 1; }\n", d));
  CHECK(!d.empty() && d.back().code == "E0900" && d.back().span.line == 1);
  d.clear();
  // The space, the variable and the function can all be declared, differently.
  CHECK(engine.run("space P { dim: 3 }\nlet y = \"two\";\ndef f() -> String { return \"one\"; }\n"
                   "insert(P, \"a\", [1.0, 0.0, 0.0]);\nprint(x, y, f(), size(P));\n",
                   d));
  CHECK_MSG(d.empty(), (d.empty() ? std::string() : d[0].code + ": " + d[0].message));
  CHECK(!sink.lines.empty() && sink.lines.back() == "1 two one 1");
  CHECK(!engine.run("system { seed: 3 }\nlet z = 1;\n", d));  // the system is already running
  d.clear();
  CHECK(engine.run("let z = 2;\nprint(z);\n", d));
  CHECK(!sink.lines.empty() && sink.lines.back() == "2");
}

TEST(engine, a_failing_function_or_handler_gives_its_qubits_back) {
  // Each failed call would otherwise keep three qubits of a machine that has three.
  const Outcome out = run_ok("quantum { max_qubits: 3 }\n"
                             "actor Lab [max_restarts: 100] {\n"
                             "  on Try(ok: Bool) -> Int {\n"
                             "    let r = qreg(3);\n"
                             "    h r[0];\n"
                             "    assert(ok, \"failed on purpose\");\n"
                             "    return 1;\n"
                             "  }\n"
                             "}\n"
                             "for i in 0 .. 5 { Lab(\"l\") ! Try(false); }\n"
                             "settle();\n"
                             "print(await Lab(\"l\") ? Try(true), restarts(Lab(\"l\")));\n");
  CHECK_EQ(out.last(), std::string("1 5"));

  Sink sink;
  EngineOptions options;
  options.out = sink.fn();
  Engine engine(std::move(options));
  std::vector<Diagnostic> d;
  CHECK(engine.run("quantum { max_qubits: 3 }\n"
                   "def risky(ok: Bool) -> Float {\n"
                   "  let r = qreg(2);\n"
                   "  x r[1];\n"
                   "  assert(ok, \"no\");\n"
                   "  return 1.0;\n"
                   "}\n"
                   "let mine = qubit();\nx mine;\n",
                   d));
  for (int i = 0; i < 4; ++i) CHECK(!engine.run("print(risky(false));\n", d));
  d.clear();
  CHECK(engine.run("print(risky(true), round(prob(mine), 6));\n", d));  // the caller's qubit was not touched
  CHECK(!sink.lines.empty() && sink.lines.back() == "1 1");
}

// --- examples -------------------------------------------------------------------------------

TEST(examples, every_program_prints_its_expected_output) {
  std::set<std::string> seen;
  for (const auto& entry : std::filesystem::directory_iterator(t::examples_dir())) {
    if (entry.path().extension() != ".conforma") continue;
    const std::string name = entry.path().stem().string();
    seen.insert(name);
    std::filesystem::path expected_path = entry.path();
    expected_path.replace_extension(".expected");
    CHECK_MSG(std::filesystem::exists(expected_path), name << " has no .expected file");
    const Outcome out = run(read_file(entry.path()));
    CHECK_MSG(out.ok, name << " failed:\n" << out.errors());
    CHECK_MSG(out.text() == read_file(expected_path), name << " printed:\n" << out.text());
  }
  for (const char* name : {"semantic_search", "actors", "quantum", "hybrid_kernel", "noise", "effects"}) {
    CHECK_MSG(seen.count(name) == 1, "the example " << name << " is missing");
  }
}

TEST(examples, rejected_programs_get_their_expected_diagnostics) {
  std::size_t seen = 0;
  for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(t::examples_dir()) / "errors")) {
    if (entry.path().extension() != ".conforma") continue;
    ++seen;
    const std::string source = read_file(entry.path());
    std::vector<Diagnostic> diagnostics;
    CHECK_MSG(!Engine::check(source, diagnostics), entry.path().string() << " was accepted");
    std::string rendered;
    for (const Diagnostic& d : diagnostics) rendered += render(d, source, entry.path().filename().string());
    std::filesystem::path expected_path = entry.path();
    expected_path.replace_extension(".expected");
    CHECK_MSG(rendered == read_file(expected_path), entry.path().filename().string() << " reported:\n" << rendered);
  }
  CHECK(seen >= 3);
}

// --- the reference -----------------------------------------------------------------------------

// docs/language.md shows programs in ```conforma blocks; a block followed by "prints"
// and a plain block states its output. Each one is run here, so the page cannot drift
// away from the implementation.
TEST(docs, the_programs_in_the_reference_run) {
  const std::string text = read_file(std::filesystem::path(CONFORMA_DOCS_DIR) / "language.md");
  CHECK_MSG(!text.empty(), "docs/language.md was not found in " << CONFORMA_DOCS_DIR);
  const std::string open = "```conforma\n";
  const std::string close = "```";
  const std::string prints = "\n\nprints\n\n```\n";
  std::size_t at = 0;
  std::size_t programs = 0;
  std::size_t compared = 0;
  while ((at = text.find(open, at)) != std::string::npos) {
    const std::size_t begin = at + open.size();
    const std::size_t end = text.find(close, begin);
    if (end == std::string::npos) break;
    const auto line = 1 + std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(at), '\n');
    const Outcome out = run(text.substr(begin, end - begin));
    ++programs;
    CHECK_MSG(out.ok, "docs/language.md line " << line << " failed:\n" << out.errors());
    at = end + close.size();
    if (text.compare(at, prints.size(), prints) == 0) {
      const std::size_t expected_begin = at + prints.size();
      const std::size_t expected_end = text.find(close, expected_begin);
      if (expected_end == std::string::npos) break;
      ++compared;
      CHECK_MSG(out.text() == text.substr(expected_begin, expected_end - expected_begin),
                "docs/language.md line " << line << " printed:\n" << out.text());
      at = expected_end + close.size();
    }
  }
  CHECK_MSG(programs >= 12 && compared >= 6, programs << " programs, " << compared << " with a stated output");
}

// --- plugins and the C ABI --------------------------------------------------------------------

namespace {

std::atomic<int> g_metric_calls{0};
std::atomic<int> g_backend_applies{0};
std::atomic<int> g_backends_alive{0};

double chord_metric(const double* u, const double* v, size_t dim, void* user) {
  g_metric_calls.fetch_add(1, std::memory_order_relaxed);
  const double scale = *static_cast<const double*>(user);
  double dot = 0.0;
  for (size_t i = 0; i < dim; ++i) dot += u[i] * v[i];
  return scale * std::sqrt(std::max(0.0, 2.0 - 2.0 * std::fabs(dot)));  // chord length up to sign: fits an elliptic space
}

int byte_embedding(const char* text, size_t length, double* out, size_t dim, void*) {
  if (length == 0) return 1;  // refuses the empty text
  for (size_t i = 0; i < dim; ++i) out[i] = 0.0;
  for (size_t i = 0; i < length; ++i) out[static_cast<unsigned char>(text[i]) % dim] += 1.0;
  return 0;
}

quantum::StatevectorBackend* sv(void* state) { return static_cast<quantum::StatevectorBackend*>(state); }

conforma_backend_vtable statevector_vtable() {
  conforma_backend_vtable vt{};
  vt.create = [](void*) -> void* {
    g_backends_alive.fetch_add(1);
    return new quantum::StatevectorBackend();
  };
  vt.destroy = [](void* state) {
    g_backends_alive.fetch_sub(1);
    delete sv(state);
  };
  vt.num_qubits = [](void* state) -> size_t { return sv(state)->num_qubits(); };
  vt.grow = [](void* state, size_t n) { sv(state)->grow(n); };
  vt.apply = [](void* state, const double* matrix, size_t dim, const uint32_t* targets, size_t n_targets, const uint32_t* controls,
                const uint8_t* control_values, size_t n_controls) {
    g_backend_applies.fetch_add(1, std::memory_order_relaxed);
    quantum::Matrix u(dim);
    for (size_t r = 0; r < dim; ++r) {
      for (size_t c = 0; c < dim; ++c) u(r, c) = quantum::Complex(matrix[2 * (r * dim + c)], matrix[2 * (r * dim + c) + 1]);
    }
    std::vector<quantum::Control> cs;
    for (size_t i = 0; i < n_controls; ++i) cs.push_back(quantum::Control{controls[i], control_values[i] != 0});
    sv(state)->apply(u, std::span<const std::uint32_t>(targets, n_targets), cs);
  };
  vt.prob_one = [](void* state, uint32_t q) -> double { return sv(state)->prob_one(q); };
  vt.collapse = [](void* state, uint32_t q, int outcome) { sv(state)->collapse(q, outcome); };
  vt.expect_pauli = [](void* state, const char* paulis, const uint32_t* qubits, size_t n) -> double {
    return sv(state)->expect_pauli(paulis, std::span<const std::uint32_t>(qubits, n));
  };
  return vt;
}

}  // namespace

TEST(interop, plugin_metric_embedding_and_backend) {
  static double scale = 2.0;
  static const conforma_backend_vtable vt = statevector_vtable();
  CHECK_EQ(conforma_register_metric("test_chord", &chord_metric, &scale, 0), 1);
  CHECK_EQ(conforma_register_metric("test_chord", &chord_metric, &scale, 0), 0);  // taken
  CHECK_EQ(conforma_register_metric("midpoint", &chord_metric, &scale, 0), 0);    // built in
  CHECK_EQ(conforma_register_metric("bad name", &chord_metric, &scale, 0), 0);
  CHECK_EQ(conforma_register_embedding("test_bytes", &byte_embedding, nullptr), 1);
  CHECK_EQ(conforma_register_embedding("hash", &byte_embedding, nullptr), 0);
  CHECK_EQ(conforma_register_backend("test_sv", &vt, nullptr), 1);
  CHECK_EQ(conforma_register_backend("density", &vt, nullptr), 0);
  conforma_backend_vtable broken = vt;
  broken.apply = nullptr;
  CHECK_EQ(conforma_register_backend("test_broken", &broken, nullptr), 0);

  const int calls_before = g_metric_calls.load();
  const Outcome space = run_ok("space P { dim: 8, metric: test_chord, embedding: test_bytes }\n"
                               "for word in [\"aaaa\", \"abab\", \"bbbb\", \"cccc\"] { insert(P, word, embed(P, word)); }\n"
                               "let q = embed(P, \"aaab\");\n"
                               "let found = nearest(P, q, 2);\n"
                               "print(found[0].name, found[1].name, recall(found, exact(P, q, 2)));\n");
  CHECK_EQ(space.last(), std::string("aaaa abab 1"));
  CHECK(g_metric_calls.load() > calls_before);  // the index routed with the plugin's distance
  expect_runtime_error("space P { dim: 8, embedding: test_bytes }\nprint(embed(P, \"\"));", 2, "embedding plugin");
  expect_runtime_error("space P { dim: 8, metric: no_such_metric }", 1, "no metric named");
  expect_runtime_error("space P { dim: 8, embedding: no_such_embedding }", 1, "no embedding named");

  const int applies_before = g_backend_applies.load();
  const Outcome circuit = run_ok("quantum { backend: test_sv }\n"
                                 "let r = qreg(2);\nh r[0];\nctrl @ x r[0], r[1];\n"
                                 "print(round(expect(\"ZZ\", r), 9), round(prob(r[1]), 9));\n"
                                 "let m = measure r;\nprint(m[0] == m[1]);\n");
  CHECK_EQ(circuit.lines.size(), 2u);
  if (circuit.lines.size() == 2) {
    CHECK_EQ(circuit.lines[0], std::string("1 0.5"));
    CHECK_EQ(circuit.lines[1], std::string("true"));
  }
  CHECK(g_backend_applies.load() >= applies_before + 2);
  CHECK_EQ(g_backends_alive.load(), 0);  // every backend the engine made was destroyed with it
  expect_runtime_error("quantum { backend: test_sv }\nlet q = qubit();\nchannel depolarizing(0.1) q;", 3, "");
  expect_runtime_error("quantum { backend: no_such_backend }\nlet q = qubit();", 1, "no quantum backend named");
}

TEST(interop, hash_embedding) {
  const Vec a = interop::hash_embedding("Conformal Geometry", 32);
  const Vec b = interop::hash_embedding("conformal geometry", 32);
  const Vec c = interop::hash_embedding("conformal geometries", 32);
  const Vec d = interop::hash_embedding("zzz qqq xxx", 32);
  CHECK_EQ(a.size(), 32u);
  CHECK(a == b);
  const Manifold m{32, 1.0, Model::Elliptic};
  CHECK(m.geodesic(normalize(a), normalize(c)) < m.geodesic(normalize(a), normalize(d)));
  CHECK(interop::hash_embedding("", 4) == (Vec{1.0, 0.0, 0.0, 0.0}));
  CHECK(interop::hash_embedding("abc", 0).empty());
}

TEST(interop, the_c_engine_handle) {
  CHECK(std::string(conforma_version()) == kVersion);
  conforma_engine* engine = conforma_engine_new(3, 0);
  CHECK(engine != nullptr);
  if (engine == nullptr) return;
  CHECK_EQ(conforma_engine_run(engine, "let x = 6;\nprint(x * 7);\n"), 0);
  CHECK_EQ(std::string(conforma_engine_output(engine)), std::string("42\n"));
  CHECK_EQ(std::string(conforma_engine_diagnostics(engine)), std::string());
  CHECK_EQ(conforma_engine_run(engine, "print(x + );\n"), 1);
  const std::string diagnostics = conforma_engine_diagnostics(engine);
  CHECK(diagnostics.find("\"code\":\"E0210\"") != std::string::npos);
  CHECK_EQ(conforma_engine_run(engine, "print(x + 1);\n"), 0);
  CHECK_EQ(std::string(conforma_engine_output(engine)), std::string("42\n7\n"));
  CHECK_EQ(conforma_engine_run(nullptr, "print(1);"), 1);
  CHECK_EQ(conforma_engine_run(engine, nullptr), 1);
  conforma_engine_free(engine);
  conforma_engine_free(nullptr);
}

// --- benchmark: the same search through the language and the actors ---------------------------

BENCH(engine_query_through_actors) {
  Sink sink;
  EngineOptions options;
  options.out = sink.fn();
  Engine engine(std::move(options));
  std::vector<Diagnostic> d;
  const bool ok = engine.run("space S { dim: 16, M: 12, ef_construction: 96, ef_search: 64, seed: 3 }\n"
                             "var i = 0;\n"
                             "while (i < 3000) {\n"
                             "  let t = float(i);\n"
                             "  var v = [0.0];\n"
                             "  v = [sin(t * 1.7), cos(t * 2.3), sin(t * 0.9), cos(t * 3.1), sin(t * 4.3), cos(t * 0.37), sin(t * 5.9), cos(t * 7.7),\n"
                             "       sin(t * 0.13), cos(t * 1.31), sin(t * 2.71), cos(t * 0.57), sin(t * 3.3), cos(t * 6.1), sin(t * 8.3), cos(t * 9.1)];\n"
                             "  insert(S, \"p\" + str(i), v);\n"
                             "  i = i + 1;\n"
                             "}\n"
                             "var total = 0.0;\n"
                             "for j in 0 .. 200 {\n"
                             "  let t = float(j) + 0.5;\n"
                             "  let q = [cos(t * 1.1), sin(t * 2.9), cos(t * 0.7), sin(t * 1.9), cos(t * 3.3), sin(t * 0.21), cos(t * 4.1), sin(t * 6.3),\n"
                             "           cos(t * 0.33), sin(t * 1.77), cos(t * 2.05), sin(t * 0.81), cos(t * 5.5), sin(t * 3.9), cos(t * 7.3), sin(t * 8.8)];\n"
                             "  total = total + recall(nearest(S, q, 10), exact(S, q, 10));\n"
                             "}\n"
                             "print(\"language-level recall@10 over 200 queries on 3000 points:\", total / 200);\n",
                             d);
  CHECK(ok);
  for (const std::string& line : sink.lines) std::printf("    %s\n", line.c_str());
}

// --- structs, enums, Option, Result, fixed-width integers, maps, places -----------------

TEST(engine, structs_and_enums_are_values) {
  const Outcome out = run_ok("struct P { x: Float, y: Float }\n"
                             "enum Shape { Circle(Float), Rect(P, P), Empty }\n"
                             "def area(s: Shape) -> Float {\n"
                             "  match (s) {\n"
                             "    Circle(r) => { return 3 * r * r; }\n"
                             "    Rect(a, b) => { return (b.x - a.x) * (b.y - a.y); }\n"
                             "    Empty => { return 0; }\n"
                             "  }\n"
                             "}\n"
                             "var p = P(1, 2);\n"
                             "let q = p;\n"
                             "p.x += 4;\n"
                             "print(p, q, p == q, q == P(x: 1, y: 2));\n"
                             "print(area(Circle(2)), area(Rect(q, p)), area(Empty), [Circle(1), Empty]);\n");
  CHECK_EQ(out.lines.size(), 2u);
  if (out.lines.size() != 2) return;
  CHECK_EQ(out.lines[0], std::string("P(x: 5, y: 2) P(x: 1, y: 2) false true"));
  CHECK_EQ(out.lines[1], std::string("12 0 0 [Circle(1), Empty]"));
}

TEST(engine, try_hands_a_none_or_an_err_to_the_caller) {
  const Outcome out = run_ok("def digit(c: String) -> Result<Int, String> {\n"
                             "  if (c == \"1\") { return Ok(1); }\n"
                             "  if (c == \"2\") { return Ok(2); }\n"
                             "  return Err(\"not a digit: \" + c);\n"
                             "}\n"
                             "def sum(a: String, b: String) -> Result<Int, String> {\n"
                             "  let x = try digit(a);\n"
                             "  return Ok(x + try digit(b));\n"
                             "}\n"
                             "def first(xs: List<Int>) -> Option<Int> {\n"
                             "  if (len(xs) == 0) { return None; }\n"
                             "  return Some(xs[0]);\n"
                             "}\n"
                             "def twice(xs: List<Int>) -> Option<Int> { return Some(2 * try first(xs)); }\n"
                             "let none: List<Int> = [];\n"
                             "print(sum(\"1\", \"2\"), sum(\"x\", \"2\"), sum(\"1\", \"y\"));\n"
                             "print(twice([4]), twice(none), unwrap_or(twice(none), -1), is_err(sum(\"?\", \"1\")));\n");
  CHECK_EQ(out.lines.size(), 2u);
  if (out.lines.size() != 2) return;
  CHECK_EQ(out.lines[0], std::string("Ok(3) Err(not a digit: x) Err(not a digit: y)"));
  CHECK_EQ(out.lines[1], std::string("Some(8) None -1 true"));
}

TEST(engine, fixed_width_integers_wrap_in_their_own_width) {
  const Outcome out = run_ok("var a: U8 = 250;\n"
                             "a += 10;\n"
                             "let b: I8 = 127;\n"
                             "let c: U32 = 0xdeadbeef;\n"
                             "let d: U64 = 18446744073709551615;\n"
                             "print(a, b + 1, c >> 16, c << 8, ~c, d + 1, d / 3, int(d), u8(300), i8(200));\n"
                             "var h: U64 = 0xcbf29ce484222325;\n"
                             "for x in bytes(\"hello\") { h = (h ^ u64(x)) * 0x100000001b3; }\n"
                             "print(h, -1 >> 1, 1 << 40, 5 & 3, 5 | 3, 5 ^ 3, ~5);\n");
  CHECK_EQ(out.lines.size(), 2u);
  if (out.lines.size() != 2) return;
  CHECK_EQ(out.lines[0], std::string("4 -128 57005 2914971392 559038736 0 6148914691236517205 -1 44 -56"));
  CHECK_EQ(out.lines[1], std::string("11831194018420276491 -1 1099511627776 1 7 6 -6"));  // FNV-1a of "hello"
}

TEST(engine, the_number_functions_read_and_write_the_bits_and_the_text_of_numbers) {
  const Outcome out = run_ok("let b: U8 = 0x16;\n"
                             "let s: I16 = -1;\n"
                             "print(count_ones(b), leading_zeros(b), trailing_zeros(b), rotate_left(b, 3), rotate_right(b, 3), count_ones(s), "
                             "leading_zeros(1), trailing_zeros(0), rotate_right(1, 1));\n"
                             "print(float_bits(1.0), float_from_bits(0x400921fb54442d18), mantissa(48.0), exponent(48.0), ldexp(0.75, 6), "
                             "ldexp(1.0, -1075));\n"
                             "print(atan2(0.0, -1.0), hypot(3, 4), fmod(-7.5, 2.0), log2(1024), log10(0.001), is_nan(fmod(1.0, 0.0)));\n"
                             "print(str(1234.5678, 3), str(0.1, 17), fixed(1234.5678, 2), fixed(-0.001, 2), fixed(2.5, 0));\n"
                             "print(parse_float(\"-1e-3\"), parse_float(\"+.5\"), parse_float(\"1e999\"), parse_float(\" 1\"), "
                             "parse_float(\"0x10\"), parse_float(\".\"));\n");
  CHECK_EQ(out.lines.size(), 5u);
  if (out.lines.size() != 5) return;
  CHECK_EQ(out.lines[0], std::string("3 3 1 176 194 16 63 64 -9223372036854775808"));
  CHECK_EQ(out.lines[1], std::string("4607182418800017408 3.14159 0.75 6 48 0"));
  CHECK_EQ(out.lines[2], std::string("3.14159 5 -1.5 10 -3 true"));
  CHECK_EQ(out.lines[3], std::string("1.23e+03 0.10000000000000001 1234.57 0.00 2"));
  CHECK_EQ(out.lines[4], std::string("Some(-0.001) Some(0.5) Some(inf) None None None"));
}

TEST(engine, shortest_gives_the_fewest_digits_that_read_back_as_the_number) {
  // `slow` is what `shortest` gives, one count of digits at a time.
  const Outcome out = run_ok("def slow(x: Float) -> String {\n"
                             "  for d in 1 .. 17 {\n"
                             "    let t = str(x, d);\n"
                             "    if (parse_float(t) == Some(x)) {\n"
                             "      return t;\n"
                             "    }\n"
                             "  }\n"
                             "  return str(x, 17);\n"
                             "}\n"
                             "print(shortest(0.1), shortest(1.0 / 3.0), shortest(1e22), shortest(5e-324), shortest(-0.0), shortest(100.0), "
                             "shortest(7));\n"
                             "print(shortest(123456789012345680.0), shortest(float(f32(0.1))), shortest(float_from_bits(0x7ff0000000000000)), "
                             "shortest(-float_from_bits(0x7ff0000000000000)));\n"
                             "var s: U64 = 0x9e3779b97f4a7c15;\n"
                             "var finite = 0;\n"
                             "var same = 0;\n"
                             "var near = 0;\n"
                             "for i in 0 .. 3000 {\n"
                             "  s = s ^ s << 13;\n"
                             "  s = s ^ s >> 7;\n"
                             "  s = s ^ s << 17;\n"
                             "  let x = float_from_bits(s);\n"
                             "  if (is_finite(x)) {\n"
                             "    finite += 1;\n"
                             "    if (shortest(x) == slow(x)) {\n"
                             "      same += 1;\n"
                             "    }\n"
                             "  }\n"
                             "  let y = float(i) * 0.37 - 123.4;\n"
                             "  if (shortest(y) == slow(y)) {\n"
                             "    near += 1;\n"
                             "  }\n"
                             "}\n"
                             "print(finite, same == finite, near);\n");
  CHECK_EQ(out.lines.size(), 3u);
  if (out.lines.size() != 3) return;
  CHECK_EQ(out.lines[0], std::string("0.1 0.3333333333333333 1e+22 5e-324 -0 1e+02 7"));
  CHECK_EQ(out.lines[1], std::string("1.2345678901234568e+17 0.10000000149011612 inf -inf"));
  CHECK_EQ(out.lines[2], std::string("2999 true 3000"));  // 2999 random bit patterns are finite numbers
}

TEST(engine, an_i128_and_a_u128_wrap_around_in_128_bits) {
  const Outcome out = run_ok("let top: U128 = 340282366920938463463374607431768211455;\n"
                             "let low: I128 = -170141183460469231731687303715884105728;\n"
                             "let big: I128 = 3037000500;\n"
                             "print(top + 1, low - 1, -low, low / -1, low % -1, big * big, big * big * big, ~top, top >> 100);\n"
                             "let one: U128 = 1;\n"
                             "print(one << 127, low >> 127, count_ones(top), leading_zeros(one), trailing_zeros(u128(0)), rotate_right(one, 1));\n"
                             "print(i128(-1), u128(-1), int(top), u64(top), u8(top), float(top), i128(u64(-1)), low < 0, top > 0);\n"
                             "var m: Map<U128, I128> = map();\n"
                             "m[one << 100] = low;\n"
                             "m[1] = 5;\n"
                             "m[1] += 1;\n"
                             "let xs: List<I128> = [low, -1, 0];\n"
                             "let back: Result<List<I128>, String> = unpack(pack(xs));\n"
                             "print(m[one << 100], m[1], len(pack(xs)), back);\n");
  CHECK_EQ(out.lines.size(), 4u);
  if (out.lines.size() != 4) return;
  CHECK_EQ(out.lines[0], std::string("0 170141183460469231731687303715884105727 -170141183460469231731687303715884105728 "
                                     "-170141183460469231731687303715884105728 0 9223372037000250000 28011385488055777750125000000 0 268435455"));
  CHECK_EQ(out.lines[1], std::string("170141183460469231731687303715884105728 -1 128 127 128 170141183460469231731687303715884105728"));
  CHECK_EQ(out.lines[2], std::string("-1 340282366920938463463374607431768211455 -1 18446744073709551615 255 3.40282e+38 18446744073709551615 true true"));
  CHECK_EQ(out.lines[3], std::string("-170141183460469231731687303715884105728 6 22 Ok([-170141183460469231731687303715884105728, -1, 0])"));
}

TEST(engine, an_i128_shifted_by_128_places_or_more_is_an_error) {
  expect_runtime_error("let one: I128 = 1;\nlet n = 128;\nprint(one << n);\n", 3, "a shift count of 128 is outside 0 .. 127");
  expect_runtime_error("let one: U128 = 1;\nlet n = -1;\nprint(one >> n);\n", 3, "a shift count of -1 is outside 0 .. 127");
  expect_runtime_error("let a: I128 = 1;\nlet z: I128 = 0;\nprint(a / z);\n", 3, "division by zero");
}

TEST(engine, an_f32_rounds_to_32_bits_after_every_step) {
  const Outcome out = run_ok("let a: F32 = 0.1;\n"
                             "let b: F32 = 0.2;\n"
                             "let c = a + b;\n"
                             "print(str(c, 9), f32_bits(c), c == 0.3, str(float(a) + float(b), 17));\n"
                             "var acc: F32 = 0;\n"
                             "for i in 0 .. 10 { acc += 0.1; }\n"
                             "let big: F32 = 16777216;\n"
                             "let third: F32 = 1 / 3.0;\n"
                             "print(str(acc, 9), acc == 1.0, str(big + 1.0, 9), str(big + 2.0, 9), str(third, 9));\n"
                             "var sum: F32 = 0;\n"
                             "for i in 0 .. 1000 { sum += 0.001; }\n"
                             "print(str(sum, 9), pack(f32(1.0)), f32_bits(f32(1.0e-45)), str(sqrt(f32(2)), 9), f32_from_bits(0x3f800000));\n");
  CHECK_EQ(out.lines.size(), 3u);
  if (out.lines.size() != 3) return;
  CHECK_EQ(out.lines[0], std::string("0.300000012 1050253722 true 0.30000000447034836"));
  CHECK_EQ(out.lines[1], std::string("1.00000012 false 16777216 16777218 0.333333343"));
  CHECK_EQ(out.lines[2], std::string("0.999990702 [0, 0, 128, 63] 1 1.41421354 1"));
}

TEST(engine, maps_keep_the_order_of_insertion) {
  const Outcome out = run_ok("var m: Map<String, Int> = map();\n"
                             "for w in [\"b\", \"a\", \"c\", \"a\"] {\n"
                             "  if (has(m, w)) { m[w] += 1; } else { m[w] = 1; }\n"
                             "}\n"
                             "print(m, keys(m), values(m), len(m), get(m, \"a\"), get(m, \"z\"));\n"
                             "let gone = erase(m, \"b\");\n"
                             "m[\"b\"] = 9;\n"
                             "print(gone, m, m[\"c\"]);\n"
                             "var big: Map<Int, Int> = map();\n"
                             "for i in 0 .. 5000 { big[i * 7919 % 5003] = i; }\n"
                             "var hits = 0;\n"
                             "for i in 0 .. 5000 { if (big[i * 7919 % 5003] == i) { hits += 1; } }\n"
                             "print(len(big), hits, keys(big)[1], values(big)[4999]);\n");
  CHECK_EQ(out.lines.size(), 3u);
  if (out.lines.size() != 3) return;
  CHECK_EQ(out.lines[0], std::string("{b: 1, a: 2, c: 1} [b, a, c] [1, 2, 1] 3 Some(2) None"));
  CHECK_EQ(out.lines[1], std::string("true {a: 2, c: 1, b: 9} 1"));
  CHECK_EQ(out.lines[2], std::string("5000 5000 2916 4999"));
}

TEST(engine, places_change_where_they_are_and_copies_stay) {
  const Outcome out = run_ok("struct Cell { tags: List<String>, hits: Map<String, Int> }\n"
                             "var cells: List<Cell> = [Cell([], map()), Cell([\"x\"], map())];\n"
                             "append(cells[0].tags, \"first\");\n"
                             "cells[1].hits[\"a\"] = 1;\n"
                             "cells[1].hits[\"a\"] += 41;\n"
                             "let copy = cells;\n"
                             "cells[0] = cells[1];\n"
                             "let last = pop(cells[0].tags);\n"
                             "print(cells, last);\n"
                             "print(copy);\n");
  CHECK_EQ(out.lines.size(), 2u);
  if (out.lines.size() != 2) return;
  CHECK_EQ(out.lines[0], std::string("[Cell(tags: [], hits: {a: 42}), Cell(tags: [x], hits: {a: 42})] x"));
  CHECK_EQ(out.lines[1], std::string("[Cell(tags: [first], hits: {}), Cell(tags: [x], hits: {a: 42})]"));
}

TEST(engine, the_new_run_time_errors_carry_their_line) {
  expect_runtime_error("let o: Option<Int> = None;\nprint(unwrap(o));", 2, "unwrap of None");
  expect_runtime_error("let r: Result<Int, String> = Err(\"bad\");\nprint(unwrap(r));", 2, "unwrap of Err(bad)");
  expect_runtime_error("var m: Map<String, Int> = map();\nprint(m[\"k\"]);", 2, "no entry for the key k");
  expect_runtime_error("var m: Map<String, Int> = map();\nm[\"k\"] += 1;", 2, "no entry for the key k");
  expect_runtime_error("var xs: List<Int> = [];\nlet x = pop(xs);", 2, "pop from an empty list");
  expect_runtime_error("var xs: List<Int> = [1];\nxs[3] = 1;", 2, "index 3 is outside 0 .. 1");
  expect_runtime_error("let n = 64;\nprint(1 << n);", 2, "a shift count of 64 is outside 0 .. 63");
  expect_runtime_error("let a: U8 = 1;\nlet n = 8;\nprint(a << n);", 3, "a shift count of 8 is outside 0 .. 7");
  expect_runtime_error("print(slice(bytes(\"abc\"), 2, 5));", 1, "slice 2 .. 5 is outside 0 .. 3");
  expect_runtime_error("let a: U8 = 1;\nlet z: U8 = 0;\nprint(a / z);", 3, "division by zero");
}

TEST(engine, records_and_maps_travel_in_messages_and_snapshots) {
  const Outcome out = run_ok("struct Fact { subject: String, weight: U16 }\n"
                             "actor Shelf {\n"
                             "  state facts: List<Fact> = [];\n"
                             "  state seen: Map<String, Int> = map();\n"
                             "  on Add(f: Fact) -> Int {\n"
                             "    append(facts, f);\n"
                             "    if (has(seen, f.subject)) { seen[f.subject] += 1; } else { seen[f.subject] = 1; }\n"
                             "    return len(facts);\n"
                             "  }\n"
                             "  on Heaviest() -> Option<Fact> {\n"
                             "    if (len(facts) == 0) { return None; }\n"
                             "    var best = facts[0];\n"
                             "    for f in facts { if (f.weight > best.weight) { best = f; } }\n"
                             "    return Some(best);\n"
                             "  }\n"
                             "  on Seen() -> Map<String, Int> { return seen; }\n"
                             "}\n"
                             "let shelf = Shelf(\"one\");\n"
                             "print(await (shelf ? Heaviest()));\n"
                             "print(await (shelf ? Add(Fact(\"water\", 3))), await (shelf ? Add(Fact(\"ice\", 9))), await (shelf ? Add(Fact(\"water\", 1))));\n"
                             "print(await (shelf ? Heaviest()), await (shelf ? Seen()));\n");
  CHECK_EQ(out.lines.size(), 3u);
  if (out.lines.size() != 3) return;
  CHECK_EQ(out.lines[0], std::string("None"));
  CHECK_EQ(out.lines[1], std::string("1 2 3"));
  CHECK_EQ(out.lines[2], std::string("Some(Fact(subject: ice, weight: 9)) {water: 2, ice: 1}"));
}

namespace {

/// A directory of its own for a test, empty at the start.
std::filesystem::path fresh_directory(const std::string& name) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("conforma-" + name + "-" + std::to_string(::getpid()));
  std::filesystem::remove_all(dir);
  return dir;
}

/// One run of a program, as one process: run, then close (the state is written), then
/// the engine goes. The diagnostics of the run and of close are both kept.
Outcome run_and_close(const std::string& source, EngineOptions options = {}) {
  Sink sink;
  Outcome out;
  {
    options.out = sink.fn();
    Engine engine(std::move(options));
    out.ok = engine.run(source, out.diagnostics);
    out.ok = engine.close(out.diagnostics) && out.ok;
  }
  out.lines = sink.lines;
  return out;
}

/// The names of the files in a directory, sorted.
std::vector<std::string> files_in(const std::filesystem::path& dir) {
  std::vector<std::string> names;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) names.push_back(entry.path().filename().string());
  std::sort(names.begin(), names.end());
  return names;
}

}  // namespace

TEST(engine, the_state_of_actors_outlasts_the_run_in_the_store) {
  const std::filesystem::path dir = fresh_directory("store");
  const std::string program = "system { store: \"" + dir.string() + "\" }\n"
                              "struct Entry { who: String, amount: Int }\n"
                              "space S { dim: 2 }\n"
                              "actor Ledger {\n"
                              "  state total: Int = 0;\n"
                              "  state entries: List<Entry> = [];\n"
                              "  state by_name: Map<String, Int> = map();\n"
                              "  state peers: List<Actor<Ledger>> = [];\n"
                              "  state last: Option<Entry> = None;\n"
                              "  on Add(who: String, amount: Int) -> Int {\n"
                              "    total += amount;\n"
                              "    append(entries, Entry(who, amount));\n"
                              "    if (has(by_name, who)) { by_name[who] += amount; } else { by_name[who] = amount; }\n"
                              "    last = Some(Entry(who, amount));\n"
                              "    return total;\n"
                              "  }\n"
                              "  on Meet(other: Actor<Ledger>) { peers = push(peers, other); }\n"
                              "  on Show() -> String { return str(total) + \" \" + str(len(entries)) + \" \" + str(by_name) + \" \" + str(len(peers)) + \" \" + str(last); }\n"
                              "}\n"
                              "insert(S, \"p\", [1.0, 0.0]);\n"
                              "let book = Ledger(\"main\");\n"
                              "print(await (book ? Show()));\n"
                              "print(await (book ? Add(\"ann\", 5)), await (book ? Add(\"bob\", 7)));\n"
                              "book ! Meet(Ledger(\"spare\"));\n"
                              "print(await (book ? Show()));\n";
  const Outcome first = run_and_close(program);
  CHECK_MSG(first.ok, first.errors());
  CHECK_EQ(first.text(), std::string("0 0 {} 0 None\n5 12\n12 2 {ann: 5, bob: 7} 1 Some(Entry(who: bob, amount: 7))\n"));
  // One file for the actor that has state; spaces, entities and the runtime's own actors
  // keep theirs in memory.
  const std::vector<std::string> files = files_in(dir);
  CHECK_EQ(files.size(), 1u);
  if (!files.empty()) CHECK_EQ(files[0], std::string("Ledger@main.snap"));

  // The next run starts where the last one ended.
  const Outcome second = run_and_close(program);
  CHECK_MSG(second.ok, second.errors());
  CHECK_EQ(second.text(), std::string("12 2 {ann: 5, bob: 7} 1 Some(Entry(who: bob, amount: 7))\n17 24\n"
                                      "24 4 {ann: 10, bob: 14} 2 Some(Entry(who: bob, amount: 7))\n"));

  // Without the store the same program starts from nothing each time.
  std::string memory = program.substr(program.find('\n') + 1);
  const Outcome alone = run_and_close(memory);
  CHECK_EQ(alone.lines.size(), 3u);
  if (!alone.lines.empty()) CHECK_EQ(alone.lines[0], std::string("0 0 {} 0 None"));
  std::filesystem::remove_all(dir);
}

TEST(engine, a_stored_state_is_read_by_the_program_as_it_is_now) {
  const std::filesystem::path dir = fresh_directory("store-change");
  const std::string store = "system { store: \"" + dir.string() + "\" }\n";
  const Outcome first = run_and_close(store + "struct Mark { at: Int }\n"
                                              "actor Keeper {\n"
                                              "  state n: Int = 0;\n"
                                              "  state gone: String = \"old\";\n"
                                              "  state mark: Mark = Mark(0);\n"
                                              "  on Bump() -> Int { n += 1; mark = Mark(n); return n; }\n"
                                              "}\n"
                                              "print(await (Keeper(\"k\") ? Bump()), await (Keeper(\"k\") ? Bump()));\n");
  CHECK_MSG(first.ok, first.errors());
  CHECK_EQ(first.last(), std::string("1 2"));

  // A field the program no longer declares is dropped; a new one starts from its initialiser.
  const Outcome changed = run_and_close(store + "struct Mark { at: Int }\n"
                                                "actor Keeper {\n"
                                                "  state n: Int = 0;\n"
                                                "  state mark: Mark = Mark(0);\n"
                                                "  state fresh: Int = 7;\n"
                                                "  on Bump() -> String { n += 1; return str(n) + \" \" + str(mark) + \" \" + str(fresh); }\n"
                                                "}\n"
                                                "print(await (Keeper(\"k\") ? Bump()));\n");
  CHECK_MSG(changed.ok, changed.errors());
  CHECK_EQ(changed.last(), std::string("3 Mark(at: 2) 7"));

  // A field whose type changed is refused, the stored state left as it is.
  const Outcome retyped = run_and_close(store + "struct Mark { at: Int }\n"
                                                "actor Keeper {\n"
                                                "  state n: Float = 0.0;\n"
                                                "  on Bump() -> Float { n += 1.0; return n; }\n"
                                                "}\n"
                                                "print(await (Keeper(\"k\") ? Bump()));\n");
  CHECK(!retyped.ok);
  CHECK_MSG(retyped.errors().find("the stored state of `Keeper` holds `n` as `Int`, and the program declares it as `Float`") !=
                std::string::npos,
            retyped.errors());

  // So is a field whose struct has other fields now, under the same name.
  const Outcome reshaped = run_and_close(store + "struct Mark { at: Int, by: String }\n"
                                                 "actor Keeper {\n"
                                                 "  state n: Int = 0;\n"
                                                 "  state mark: Mark = Mark(0, \"\");\n"
                                                 "  on Bump() -> Int { n += 1; return n; }\n"
                                                 "}\n"
                                                 "print(await (Keeper(\"k\") ? Bump()));\n");
  CHECK(!reshaped.ok);
  CHECK_MSG(reshaped.errors().find("holds `mark` as a `Mark` of another shape") != std::string::npos, reshaped.errors());

  // Neither refusal wrote over the state: the program of the second run still reads it.
  const Outcome again = run_and_close(store + "struct Mark { at: Int }\n"
                                              "actor Keeper {\n"
                                              "  state n: Int = 0;\n"
                                              "  on Bump() -> Int { n += 1; return n; }\n"
                                              "}\n"
                                              "print(await (Keeper(\"k\") ? Bump()));\n");
  CHECK_MSG(again.ok, again.errors());
  CHECK_EQ(again.last(), std::string("4"));
  std::filesystem::remove_all(dir);
}

TEST(engine, the_store_option_overrides_the_program_and_close_reports_what_it_cannot_write) {
  const std::filesystem::path named = fresh_directory("store-named");
  const std::filesystem::path given = fresh_directory("store-given");
  const std::string program = "system { store: \"" + named.string() + "\" }\n"
                              "actor Counter { state n: Int = 0; on Add() -> Int { n += 1; return n; } }\n"
                              "print(await (Counter(\"c\") ? Add()));\n";
  EngineOptions options;
  options.store = given.string();
  const Outcome out = run_and_close(program, options);
  CHECK_MSG(out.ok, out.errors());
  CHECK(!std::filesystem::exists(named));
  CHECK_EQ(files_in(given).size(), 1u);
  CHECK_EQ(run_and_close(program, options).last(), std::string("2"));

  // The store is taken away while the program runs: close cannot write the state, and says so.
  Sink sink;
  EngineOptions lost;
  lost.out = sink.fn();
  lost.store = given.string();
  Engine engine(lost);
  std::vector<Diagnostic> diagnostics;
  CHECK(engine.run(program, diagnostics));
  std::filesystem::remove_all(given);
  std::ofstream(given.string()) << "not a directory";
  CHECK(!engine.close(diagnostics));
  bool reported = false;
  for (const Diagnostic& d : diagnostics) {
    reported = reported || (d.code == "E0900" && d.message.find("the state of Counter/c was not saved") != std::string::npos);
  }
  CHECK_MSG(reported, "no E0900 for the state that was not written");
  CHECK(engine.close(diagnostics));  // a second close has nothing left to do
  std::filesystem::remove_all(given);

  // A store that cannot be made is an error where the program names it.
  std::ofstream(named.string()) << "a file";
  const Outcome refused = run_and_close("system { store: \"" + named.string() + "/inside\" }\nprint(1);\n");
  CHECK(!refused.ok);
  CHECK_MSG(refused.errors().find("E0900 line 1: the store `" + named.string() + "/inside` cannot be made") != std::string::npos,
            refused.errors());
  std::filesystem::remove_all(named);
}

TEST(engine, constants_are_their_values_wherever_they_are_used) {
  const Outcome out = run_ok("const SIZE = STEP * 4;\nconst STEP = 16;\nconst MASK: U8 = 0x0f;\nconst RATE: Float = 2;\n"
                             "const NAME = \"unit\";\n"
                             "def low(x: U8) -> U8 { return x & MASK; }\n"
                             "actor Tally { state n: Int = SIZE; on Add(k: Int) -> Int { n += k * STEP; return n; } }\n"
                             "print(SIZE, low(0xab), RATE / 4, NAME + \"s\");\n"
                             "print(await (Tally(\"t\") ? Add(2)));\n");
  CHECK_EQ(out.lines.size(), 2u);
  if (out.lines.size() != 2) return;
  CHECK_EQ(out.lines[0], std::string("64 11 0.5 units"));
  CHECK_EQ(out.lines[1], std::string("96"));
}

TEST(engine, a_constant_list_is_built_once_when_the_program_starts) {
  const Outcome out = run_ok("const ROWS: List<List<Int>> = [BASE, [STEP], []];\nconst BASE: List<Int> = [1, STEP, STEP * 4];\n"
                             "const STEP = 16;\nconst NAMES = [\"zero\", \"one\"];\nconst WAVE = [0.5, 1, 2];\n"
                             "def total(xs: List<Int>) -> Int { var n = 0; for x in xs { n += x; } return n; }\n"
                             "def name(i: Int) -> String { if (i < len(NAMES)) { return NAMES[i]; } return \"many\"; }\n"
                             "actor Tally { state n: Int = 0; on Add(i: Int) -> Int { n += BASE[i]; return n; } }\n"
                             "var copy = BASE;\ncopy.append(5);\n"
                             "print(total(BASE), BASE, copy, ROWS, name(1), name(5), WAVE[0] + WAVE[2]);\n"
                             "print(await (Tally(\"t\") ? Add(2)), len(ROWS[2]));\n");
  CHECK_EQ(out.lines.size(), 2u);
  if (out.lines.size() != 2) return;
  CHECK_EQ(out.lines[0], std::string("81 [1, 16, 64] [1, 16, 64, 5] [[1, 16, 64], [16], []] one many 2.5"));
  CHECK_EQ(out.lines[1], std::string("64 0"));
  // An item that cannot be worked out stops the program before its first statement.
  expect_runtime_error("print(1);\nconst A = [1, 2 / ZERO];\nconst ZERO = 0;\nprint(A);\n", 2, "division by zero");
  const Outcome stopped = run("print(1);\nconst A = [1, 2 / ZERO];\nconst ZERO = 0;\nprint(A);\n");
  CHECK(stopped.lines.empty());
}

TEST(engine, a_map_literal_sets_its_entries_in_order_and_a_constant_map_is_built_once) {
  const Outcome out = run_ok("const PORTS: Map<String, Int> = [\"http\": 80, \"https\": HTTPS];\nconst HTTPS = 443;\n"
                             "const DEPTH = [\"a\": [\"x\": 1.5], \"b\": [:]];\n"
                             "def port(s: String) -> Int { return PORTS[s]; }\n"
                             "def say(s: String) -> String { print(s); return s; }\n"
                             "actor Desk { state n: Int = 0; on Add(s: String) -> Int { n += PORTS[s]; return n; } }\n"
                             "var m = [\"b\": 2, \"a\": 1, \"b\": 3];\nm[\"c\"] = 4;\n"
                             "let order = [say(\"k1\"): say(\"v1\"), say(\"k2\"): say(\"v2\")];\n"
                             "var copy = PORTS;\ncopy[\"ssh\"] = 22;\n"
                             "print(m, order, port(\"https\"), len(copy), len(PORTS), DEPTH, [\"o\": Some(1), \"n\": None]);\n"
                             "print(await (Desk(\"d\") ? Add(\"http\")), [[\"a\": 1], [:]]);\n");
  CHECK_EQ(out.lines.size(), 6u);
  if (out.lines.size() != 6) return;
  // Keys and values are worked out in the order they are written; a key written twice keeps
  // its first place and its last value.
  CHECK_EQ(out.lines[0], std::string("k1"));
  CHECK_EQ(out.lines[1], std::string("v1"));
  CHECK_EQ(out.lines[2], std::string("k2"));
  CHECK_EQ(out.lines[3], std::string("v2"));
  CHECK_EQ(out.lines[4], std::string("{b: 3, a: 1, c: 4} {k1: v1, k2: v2} 443 3 2 {a: {x: 1.5}, b: {}} {o: Some(1), n: None}"));
  CHECK_EQ(out.lines[5], std::string("80 [{a: 1}, {}]"));
  // An entry that cannot be worked out stops the program before its first statement.
  expect_runtime_error("print(1);\nconst M = [\"a\": 2 / ZERO];\nconst ZERO = 0;\nprint(M);\n", 2, "division by zero");
  const Outcome stopped = run("print(1);\nconst M = [\"a\": 2 / ZERO];\nconst ZERO = 0;\nprint(M);\n");
  CHECK(stopped.lines.empty());
}

TEST(engine, an_array_holds_its_items_and_packs_them_without_a_count) {
  const Outcome out = run_ok("def say(n: Int) -> Int { print(n); return n; }\n"
                             "def read(data: Bytes) -> Result<Array<Int, 3>, String> { return unpack(data); }\n"
                             "var a: Array<Int, 3> = [1, 2, 3];\na[1] = 20;\nlet b = [say(7); 2];\n"
                             "let fl: Array<Float, 2> = [1, 2.5];\nlet by: Array<U8, 3> = [1, 2, 255];\n"
                             "var copy = a;\ncopy[0] = -1;\n"
                             "print(a, b, copy, len(pack(a)), len(pack(fl)), len(pack(by)), read(pack(a)), push(a, 4), [0; 0]);\n"
                             "print(read(slice(pack(a), 0, 2)));\n");
  CHECK_EQ(out.lines.size(), 3u);
  if (out.lines.size() != 3) return;
  // The item of `[x; N]` is worked out once.
  CHECK_EQ(out.lines[0], std::string("7"));
  // An array packs its items alone: the type says how many.
  CHECK_EQ(out.lines[1], std::string("[1, 20, 3] [7, 7] [-1, 20, 3] 3 16 3 Ok([1, 20, 3]) [1, 20, 3, 4] []"));
  CHECK_EQ(out.lines[2], std::string("Err(cannot unpack: the data ends inside a number (it is 2 bytes long))"));
  // An index worked out when the program runs is checked then.
  expect_runtime_error("def at(xs: Array<Int, 3>, i: Int) -> Int { return xs[i]; }\nprint(at([0; 3], 3));\n", 1, "index 3 is outside");
}

TEST(engine, main_is_the_start_and_gives_the_exit_status) {
  Sink sink;
  EngineOptions options;
  options.out = sink.fn();
  options.args = {"alpha", "two words"};
  {
    Engine engine(options);
    std::vector<Diagnostic> diagnostics;
    CHECK(engine.run("def main(args: List<String>) -> Int {\n  for a in args { print(a); }\n  print(args() == args);\n  return len(args) + 40;\n}\n",
                     diagnostics));
    CHECK_EQ(engine.exit_status(), 42);
    CHECK(!engine.exit_error().has_value());
  }
  CHECK_EQ(sink.lines.size(), 3u);
  if (sink.lines.size() == 3) {
    CHECK_EQ(sink.lines[0], std::string("alpha"));
    CHECK_EQ(sink.lines[1], std::string("two words"));
    CHECK_EQ(sink.lines[2], std::string("true"));
  }
  {
    Engine engine(options);
    std::vector<Diagnostic> diagnostics;
    CHECK(engine.run("def step(n: Int) -> Result<Int, String> { if (n > 1) { return Err(\"too many: \" + str(n)); } return Ok(n); }\n"
                     "def main(args: List<String>) -> Result<Unit, String> {\n  let n = try step(len(args));\n  print(n);\n  return Ok();\n}\n",
                     diagnostics));
    CHECK_EQ(engine.exit_status(), 1);
    CHECK(engine.exit_error().has_value());
    if (engine.exit_error()) CHECK_EQ(*engine.exit_error(), std::string("too many: 2"));
  }
  {
    Engine engine(options);
    std::vector<Diagnostic> diagnostics;
    CHECK(engine.run("def main() { print(\"no status\"); }\n", diagnostics));
    CHECK_EQ(engine.exit_status(), 0);
  }
  expect_runtime_error("def main() -> Int {\n  return 300;\n}\n", 1, "an exit status is 0 .. 255");
}

TEST(engine, files_are_streams_read_and_written_in_pieces) {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / ("conforma-files-" + std::to_string(::getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir);
  EngineOptions options;
  options.args = {dir.string()};
  const Outcome out = run_ok(
      "def fill(path: String, n: Int) -> Result<Unit, String> with io {\n"
      "  let out = try create(path);\n"
      "  for i in 0 .. n { try write(out, \"row \" + str(i) + \"\\n\"); }\n"
      "  try write(out, bytes(\"end\"));\n"
      "  return close(out);\n"
      "}\n"
      "def gauge(path: String, piece: Int) -> Result<List<Int>, String> with io {\n"
      "  let f = try open(path);\n"
      "  var bytes_seen = 0;\n  var pieces = 0;\n  var rows = 0;\n"
      "  while (true) {\n"
      "    let chunk = try read(f, piece);\n"
      "    if (len(chunk) == 0) { break; }\n"
      "    pieces += 1;\n    bytes_seen += len(chunk);\n"
      "    for b in chunk { if (b == 10) { rows += 1; } }\n"
      "  }\n"
      "  try close(f);\n"
      "  return Ok([bytes_seen, pieces, rows]);\n"
      "}\n"
      "def lines(path: String) -> Result<List<String>, String> with io {\n"
      "  let f = try open(path);\n"
      "  var all: List<String> = [];\n"
      "  while (true) {\n"
      "    match (try read_line(f)) { Some(line) => { append(all, line); } None => { break; } }\n"
      "  }\n"
      "  return Ok(all);\n"
      "}\n"
      "def main(args: List<String>) -> Result<Unit, String> with io {\n"
      "  let path = args[0] + \"/rows.txt\";\n"
      "  try fill(path, 100);\n"
      "  print(try gauge(path, 64), try gauge(path, 100000));\n"
      "  let all = try lines(path);\n"
      "  print(len(all), all[0], all[99], all[100]);\n"
      "  let f = try open(path);\n"
      "  try seek(f, 4);\n"
      "  print(text(try read(f, 1)), try position(f), f == f);\n"
      "  try close(f);\n"
      "  try close(f);\n"
      "  print(is_err(read(f, 1)), is_err(write(f, \"x\")), is_err(open(args[0] + \"/absent/file\")));\n"
      "  let more = try open_append(path);\n"
      "  try write(more, \"!\");\n"
      "  try close(more);\n"
      "  print(try gauge(path, 4096));\n"
      "  let _ = write(stdout(), \"raw\");\n"
      "  return Ok();\n"
      "}\n",
      options);
  // "row 0\n" .. "row 99\n": 10 * 6 + 90 * 7 = 690 bytes, then "end".
  CHECK_EQ(out.lines.size(), 6u);
  if (out.lines.size() == 6) {
    CHECK_EQ(out.lines[0], std::string("[693, 11, 100] [693, 1, 100]"));
    CHECK_EQ(out.lines[1], std::string("101 row 0 row 99 end"));
    CHECK_EQ(out.lines[2], std::string("0 5 true"));
    CHECK_EQ(out.lines[3], std::string("true true true"));
    CHECK_EQ(out.lines[4], std::string("[694, 1, 100]"));
    CHECK_EQ(out.lines[5], std::string("raw"));  // what is written to stdout() reaches the host as it is
  }
  CHECK_EQ(read_file(dir / "rows.txt").size(), 694u);
  fs::remove_all(dir);
  expect_runtime_error("def main() with io {\n  let r = read(stdin(), 0);\n}\n", 2, "between 1 and 1073741824 bytes");
}

TEST(engine, directories_the_environment_and_random_bytes) {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / ("conforma-dirs-" + std::to_string(::getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir);
  ::setenv("CONFORMA_TEST_VALUE", "a=b c", 1);
  ::unsetenv("CONFORMA_TEST_ABSENT");
  EngineOptions options;
  options.args = {dir.string()};
  const Outcome out = run_ok(
      "def touch(path: String) -> Result<Unit, String> with io {\n"
      "  let f = try create(path);\n"
      "  try write(f, \"x\");\n"
      "  return close(f);\n"
      "}\n"
      "def main(args: List<String>) -> Result<Unit, String> with io {\n"
      "  let root = args[0];\n"
      "  try make_dir(root + \"/a/b/c\");\n"
      "  try make_dir(root + \"/a/b/c\");\n"
      "  try make_dir(root + \"/a/b/\");\n"
      "  try touch(root + \"/a/zeta.txt\");\n"
      "  try touch(root + \"/a/Alpha.txt\");\n"
      "  try touch(root + \"/a/beta\");\n"
      "  print(try list_dir(root + \"/a\"), try list_dir(root + \"/a/b/c\"));\n"
      "  print(is_dir(root + \"/a/b\"), is_dir(root + \"/a/beta\"), is_dir(root + \"/none\"), file_exists(root + \"/a/b\"));\n"
      "  let made = try modified_ms(root + \"/a/beta\");\n"
      "  let now = unix_ms();\n"
      "  print(made > now - 600000 && made <= now + 1000, is_err(modified_ms(root + \"/none\")));\n"
      "  print(is_err(make_dir(root + \"/a/beta/d\")), is_err(make_dir(root + \"/a/beta\")), is_err(make_dir(\"\")));\n"
      "  print(is_err(remove_dir(root + \"/a/b\")), is_err(list_dir(root + \"/none\")), is_err(list_dir(root + \"/a/beta\")));\n"
      "  try remove_dir(root + \"/a/b/c\");\n"
      "  try remove_dir(root + \"/a/b\");\n"
      "  print(try list_dir(root + \"/a\"), is_err(remove_dir(root + \"/a/b\")));\n"
      "  print(env(\"CONFORMA_TEST_VALUE\"), env(\"CONFORMA_TEST_ABSENT\"), env(\"CONFORMA_TEST_VALUE=a\"));\n"
      "  let k = random_bytes(32);\n"
      "  print(len(k), len(random_bytes(0)), k != random_bytes(32), len(random_bytes(1000)));\n"
      "  return Ok();\n"
      "}\n",
      options);
  CHECK_EQ(out.lines.size(), 8u);
  if (out.lines.size() == 8) {
    // In the order of the bytes of the names: capitals first.
    CHECK_EQ(out.lines[0], std::string("[Alpha.txt, b, beta, zeta.txt] []"));
    CHECK_EQ(out.lines[1], std::string("true false false true"));
    CHECK_EQ(out.lines[2], std::string("true true"));
    CHECK_EQ(out.lines[3], std::string("true true true"));
    CHECK_EQ(out.lines[4], std::string("true true true"));
    CHECK_EQ(out.lines[5], std::string("[Alpha.txt, beta, zeta.txt] true"));
    CHECK_EQ(out.lines[6], std::string("Some(a=b c) None None"));
    CHECK_EQ(out.lines[7], std::string("32 0 true 1000"));
  }
  CHECK(fs::is_directory(dir / "a"));
  CHECK(!fs::exists(dir / "a" / "b"));
  fs::remove_all(dir);
  ::unsetenv("CONFORMA_TEST_VALUE");
  expect_runtime_error("def main() with io {\n  let r = random_bytes(-1);\n}\n", 2, "between 0 and 1073741824 bytes");
}

TEST(engine, a_program_of_several_files_runs_as_one) {
  const std::map<std::string, std::string> disk = {
      {"main.conforma", "import \"lib/math.conforma\";\ndef main() -> Int {\n  print(scaled(4), LIMIT);\n  print(checked(0));\n  return 0;\n}\n"},
      {"lib/math.conforma", "const LIMIT = 10;\ndef scaled(n: Int) -> Int { return n * LIMIT; }\ndef checked(n: Int) -> Int {\n  return LIMIT / n;\n}\n"},
  };
  const FileReader read = [&disk](const std::string& path, std::string& text) {
    const auto found = disk.find(path);
    if (found == disk.end()) return false;
    text = found->second;
    return true;
  };
  SourceSet sources;
  std::vector<Diagnostic> diagnostics;
  auto program = load_program("main.conforma", read, sources, diagnostics);
  CHECK(diagnostics.empty());
  Sink sink;
  EngineOptions options;
  options.out = sink.fn();
  bool ok = true;
  {
    Engine engine(options);
    ok = engine.run(std::move(program), diagnostics);
  }
  // The division by zero happens in the imported file: the error names that file and its line.
  CHECK(!ok);
  CHECK_EQ(sink.lines.size(), 1u);
  if (!sink.lines.empty()) CHECK_EQ(sink.lines[0], std::string("40 10"));
  CHECK_EQ(diagnostics.size(), 1u);
  if (diagnostics.size() == 1) {
    CHECK_EQ(diagnostics[0].code, std::string("E0900"));
    CHECK_EQ(diagnostics[0].span.file, 1);
    CHECK_EQ(diagnostics[0].span.line, 4);
    const std::string shown = render(diagnostics[0], sources);
    CHECK_MSG(shown.find("lib/math.conforma:4:") == 0, "rendered as: " << shown);
  }
}

// --- the library --------------------------------------------------------------------------
// Modules written in Conforma and held in the compiler: `import "std:list";`.

TEST(library, every_module_is_in_canonical_form_and_holds_declarations_only) {
  CHECK(library_modules().size() >= 2);
  for (const LibraryModule& m : library_modules()) {
    std::vector<Diagnostic> diagnostics;
    const auto program = parse(m.text, diagnostics);
    CHECK_MSG(diagnostics.empty(), std::string(m.name) << " does not parse");
    CHECK_MSG(format(*program) == m.text, std::string(m.name) << " is not in canonical form");
    for (const ast::Item& item : program->items) {
      CHECK_MSG(item.kind != ast::Item::Kind::Stmt && item.kind != ast::Item::Kind::Config, std::string(m.name) << " holds a statement");
    }
    // Imported alone, it checks: its functions without type parameters are checked whole.
    std::vector<Diagnostic> found;
    CHECK_MSG(Engine::check("import \"" + std::string(m.name) + "\";\n", found), std::string(m.name) << " does not check");
  }
  // Side by side: no module declares a name another module has, so a program imports any of them together.
  std::string every;
  for (const LibraryModule& m : library_modules()) every += "import \"" + std::string(m.name) + "\";\n";
  std::vector<Diagnostic> clash;
  CHECK_MSG(Engine::check(every, clash), "two modules do not go together: " << (clash.empty() ? std::string() : clash[0].message));
}

TEST(library, a_program_imports_the_modules_it_uses) {
  const Outcome out = run_ok(
      "import \"std:list\";\nimport \"std:text\";\n"
      "var words = split(\"pear,fig,apple\", \",\");\n"
      "words.sort();\n"
      "print(words, join(words.collect(fn(w) => upper(w)), \"+\"), words.find(fn(w) => starts_with(w, \"f\")));\n"
      "let ints: List<Int> = [5, 3, 9];\n"
      "print(ints.sorted(), ints.fold(0, fn(sum, n) => sum + n), ints.largest(), parse_int(\"42\"), lines(\"a\\r\\nb\\n\"));\n");
  CHECK_EQ(out.text(), std::string("[apple, fig, pear] APPLE+FIG+PEAR Some(fig)\n[3, 5, 9] 17 Some(9) Some(42) [a, b]\n"));
  // A name the library does not have; a program that does not import a module keeps its names.
  std::vector<Diagnostic> found;
  CHECK(!Engine::check("import \"std:nothing\";\n", found));
  CHECK_EQ(found.size(), 1u);
  if (!found.empty()) CHECK_EQ(found[0].code, std::string("E0213"));
  found.clear();
  CHECK(Engine::check("def sort(n: Int) -> Int { return n; }\nprint(sort(1), join(2));\ndef join(n: Int) -> Int { return n; }\n", found));
  // With the module, the name is taken.
  found.clear();
  CHECK(!Engine::check("import \"std:text\";\ndef join(n: Int) -> Int { return n; }\n", found));
  CHECK_EQ(found.size(), 1u);
  if (!found.empty()) {
    CHECK_EQ(found[0].code, std::string("E0305"));
    CHECK_MSG(found[0].message.find("std:text") != std::string::npos, found[0].message);
  }
}

TEST(library, a_sort_keeps_the_order_of_equal_items) {
  // 5000 items sorted by a key with many repeats: within a key the items keep the order
  // they came in.
  const Outcome out = run_ok(
      "import \"std:list\";\n"
      "struct Row { key: Int, at: Int }\n"
      "var rows: List<Row> = [];\nvar seed = 7;\n"
      "for i in 0 .. 5000 {\n  seed = (seed * 1103515245 + 12345) % 2147483648;\n  rows.append(Row(seed % 50, i));\n}\n"
      "rows.sort_by(fn(a, b) => a.key < b.key);\n"
      "var ordered = true;\n"
      "for i in 1 .. len(rows) {\n"
      "  if (rows[i - 1].key > rows[i].key || (rows[i - 1].key == rows[i].key && rows[i - 1].at > rows[i].at)) {\n    ordered = false;\n  }\n}\n"
      "print(len(rows), ordered, rows[0].key, rows[4999].key);\n");
  CHECK_EQ(out.last(), std::string("5000 true 0 49"));
}

TEST(library, a_session_brings_a_module_once) {
  Sink sink;
  EngineOptions options;
  options.out = sink.fn();
  std::vector<Diagnostic> diagnostics;
  {
    Engine engine(options);
    CHECK(engine.run("import \"std:list\";\nlet a: List<Int> = [2, 1, 3];\nprint(a.sorted());", diagnostics));
    // Asked for again, it is there already; what the first chunk made is used again.
    CHECK(engine.run("import \"std:list\";\nprint(a.sorted(), a.reversed(), range(0, 3));", diagnostics));
    CHECK_MSG(diagnostics.empty(), "unexpected: " << (diagnostics.empty() ? std::string() : diagnostics[0].message));
    // A chunk that fails the check leaves nothing behind, the module it asked for included.
    CHECK(!engine.run("import \"std:text\";\nprint(upper(1));", diagnostics));
    diagnostics.clear();
    CHECK(engine.run("import \"std:text\";\nprint(upper(\"ok\"));", diagnostics));
    CHECK(diagnostics.empty());
  }
  CHECK_EQ(sink.lines.size(), 3u);
  if (sink.lines.size() == 3) {
    CHECK_EQ(sink.lines[0], std::string("[1, 2, 3]"));
    CHECK_EQ(sink.lines[1], std::string("[1, 2, 3] [3, 1, 2] [0, 1, 2]"));
    CHECK_EQ(sink.lines[2], std::string("OK"));
  }
}

TEST(library, a_program_of_files_holds_a_module_once_and_a_mistake_in_it_names_it) {
  const std::map<std::string, std::string> disk = {
      {"main.conforma", "import \"std:list\";\nimport \"lib/rows.conforma\";\ndef main() -> Int {\n  print(top([4, 9, 2]), shout(\"a b\"));\n  return 0;\n}\n"},
      {"lib/rows.conforma", "import \"std:list\";\nimport \"std:text\";\ndef top(xs: List<Int>) -> Option<Int> { return xs.largest(); }\n"
                            "def shout(s: String) -> String { return join(split(upper(s), \" \"), \"!\"); }\n"},
      {"bad.conforma", "import \"std:list\";\ndef double(n: Int) -> Int { return n * 2; }\ndef main() {\n  let fs: List<Fn(Int) -> Int> = [double];\n  print(fs.contains(double));\n}\n"},
      {"unordered.conforma", "import \"std:list\";\nstruct P { n: Int }\ndef main() {\n  var ps = [P(2), P(1)];\n  ps.sort();\n}\n"},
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
    auto program = load_program("main.conforma", read, sources, diagnostics);
    CHECK_MSG(diagnostics.empty(), "unexpected: " << (diagnostics.empty() ? std::string() : diagnostics[0].message));
    CHECK_EQ(sources.files.size(), 2u);  // the program's own files: a module is not one of them
    // What a compiled program does at start-up: the same declarations from the files it carries.
    std::vector<Diagnostic> again;
    const auto reparsed = parse_sources(sources, again);
    CHECK(again.empty());
    CHECK_EQ(reparsed->items.size(), program->items.size());
    Sink sink;
    EngineOptions options;
    options.out = sink.fn();
    {
      Engine engine(options);
      CHECK(engine.run(std::move(program), diagnostics));
    }
    CHECK_EQ(sink.lines.size(), 1u);
    if (!sink.lines.empty()) CHECK_EQ(sink.lines[0], std::string("Some(9) A!B"));
  }
  {
    // `contains` compares with `==`, and a function is not compared: the mistake is at the line
    // of the module that compares, shown with the module's own text and the name of what was made.
    SourceSet sources;
    std::vector<Diagnostic> diagnostics;
    const auto program = load_program("bad.conforma", read, sources, diagnostics);
    CHECK(diagnostics.empty());
    CHECK(!Engine::check(*program, diagnostics));
    CHECK(!diagnostics.empty());
    if (!diagnostics.empty()) {
      const std::string shown = render(diagnostics[0], sources);
      CHECK_MSG(shown.find("std:list:") == 0, "rendered as: " << shown);
      CHECK_MSG(shown.find("x == item") != std::string::npos, "rendered as: " << shown);
      CHECK_MSG(to_json(diagnostics[0], sources).find("\"file\":\"std:list\"") != std::string::npos, "as JSON: " << to_json(diagnostics[0], sources));
    }
    // A note follows it: the call in the program's own file that asked for the function.
    CHECK_EQ(diagnostics.size(), 2u);
    if (diagnostics.size() == 2) {
      CHECK(diagnostics[1].severity == Diagnostic::Severity::Note);
      CHECK_EQ(diagnostics[1].span.file, 0);
      CHECK_EQ(diagnostics[1].span.line, 5);
      CHECK_MSG(diagnostics[1].message.find("contains<Fn(Int) -> Int>") != std::string::npos, diagnostics[1].message);
    }
  }
  {
    // `sort` asks for `Ordered`, and a struct does not have it: the mistake is the call, in the
    // program's own file; the module's body was checked once, against what its `T` asks for.
    SourceSet sources;
    std::vector<Diagnostic> diagnostics;
    const auto program = load_program("unordered.conforma", read, sources, diagnostics);
    CHECK(diagnostics.empty());
    CHECK(!Engine::check(*program, diagnostics));
    CHECK_EQ(diagnostics.size(), 1u);
    if (!diagnostics.empty()) {
      CHECK_EQ(diagnostics[0].code, std::string("E0324"));
      CHECK_EQ(diagnostics[0].span.file, 0);
      CHECK_EQ(diagnostics[0].span.line, 5);
      CHECK_MSG(diagnostics[0].message.find("Ordered") != std::string::npos, diagnostics[0].message);
    }
  }
}

namespace {

/// Files on a disk of their own, read by path.
FileReader reader_of(const std::map<std::string, std::string>& disk) {
  return [&disk](const std::string& path, std::string& text) {
    const auto found = disk.find(path);
    if (found == disk.end()) return false;
    text = found->second;
    return true;
  };
}

/// A program and the packages it needs: `/w/app` holds its conforma.package, the packages
/// are in `/w/app/packages`. `geometry` offers its module `shapes` and keeps `text` to itself.
std::map<std::string, std::string> package_disk() {
  return {
      {"/w/app/conforma.package", "# the application\nname app\nversion 0.1.0\nneeds geometry 1.2\n"},
      {"/w/app/main.conforma",
       "import \"geometry:lib\" as geo;\nimport \"app:util/fmt\" as fmt;\n\ndef main() -> Int {\n"
       "  let c: geo.shapes.Circle = geo.shapes.Circle(r: 2.0);\n"
       "  print(geo.shapes.area(c), geo.label(), fmt.twice(geo.shapes.SIDES), c.grown().r);\n  return 0;\n}\n"},
      {"/w/app/util/fmt.conforma", "def twice(n: Int) -> Int {\n  return n * 2;\n}\n"},
      {"/w/app/packages/geometry/conforma.package", "name geometry\nversion 1.4.0\nneeds text 0.3\n"},
      {"/w/app/packages/geometry/lib.conforma",
       "import \"shapes.conforma\" as shapes;\nprivate import \"text:words\" as words;\n\ndef label() -> String {\n  return words.shout(\"circle\");\n}\n"},
      {"/w/app/packages/geometry/shapes.conforma",
       "const SIDES = 4;\n\nstruct Circle {\n  r: Float,\n}\n\ndef area(c: Circle) -> Float {\n  return 3.0 * c.r * c.r;\n}\n\n"
       "def Circle.grown(c: Circle) -> Circle {\n  return Circle(r: c.r + 1.0);\n}\n"},
      {"/w/app/packages/text/conforma.package", "name text\nversion 0.3.2\n"},
      {"/w/app/packages/text/words.conforma", "def shout(s: String) -> String {\n  return s + \"!\";\n}\n"},
  };
}

/// The diagnostics of loading `start` from `disk`, each as "E0215 message".
std::vector<std::string> load_problems(const std::map<std::string, std::string>& disk, const std::string& start) {
  SourceSet sources;
  std::vector<Diagnostic> diagnostics;
  const FileReader read = reader_of(disk);
  auto program = load_program(start, read, sources, diagnostics);
  if (!has_errors(diagnostics)) (void)Engine::check(*program, diagnostics);
  std::vector<std::string> out;
  for (const Diagnostic& d : diagnostics) out.push_back(d.code + " " + d.message);
  return out;
}

bool has_problem(const std::vector<std::string>& problems, const std::string& part) {
  return std::any_of(problems.begin(), problems.end(), [&part](const std::string& p) { return p.find(part) != std::string::npos; });
}

}  // namespace

TEST(engine, a_program_reaches_the_files_of_the_packages_it_needs) {
  const std::map<std::string, std::string> disk = package_disk();
  const FileReader read = reader_of(disk);
  SourceSet sources;
  std::vector<Diagnostic> diagnostics;
  auto program = load_program("/w/app/main.conforma", read, sources, diagnostics);
  CHECK_MSG(diagnostics.empty(), "unexpected: " << (diagnostics.empty() ? std::string() : diagnostics[0].message));
  // The program's own file, its own package's file, and the files of the two packages.
  CHECK_EQ(sources.files.size(), 5u);
  bool found = false;
  for (const SourceFile& file : sources.files) found = found || file.name == "/w/app/packages/geometry/shapes.conforma";
  CHECK(found);
  // Each import of a package keeps the file it names, so a compiled program, which reads no
  // manifest, parses the same program again.
  CHECK_EQ(sources.files[0].packages.size(), 2u);
  std::vector<Diagnostic> again;
  const auto reparsed = parse_sources(sources, again);
  CHECK_MSG(again.empty(), "unexpected: " << (again.empty() ? std::string() : again[0].message));
  CHECK_EQ(reparsed->items.size(), program->items.size());
  Sink sink;
  EngineOptions options;
  options.out = sink.fn();
  {
    Engine engine(options);
    CHECK(engine.run(std::move(program), diagnostics));
  }
  CHECK_EQ(sink.lines.size(), 1u);
  if (!sink.lines.empty()) CHECK_EQ(sink.lines[0], std::string("12 circle! 8 3"));

  // A program in a directory below the package's: the package is found above it.
  std::map<std::string, std::string> below = disk;
  below["/w/app/tools/check.conforma"] = "import \"geometry:shapes\" as shapes;\n\nprint(shapes.area(shapes.Circle(r: 1.0)));\n";
  CHECK(load_problems(below, "/w/app/tools/check.conforma").empty());
}

TEST(engine, the_packages_of_a_program_are_checked_against_what_it_needs) {
  const std::map<std::string, std::string> disk = package_disk();
  CHECK(load_problems(disk, "/w/app/main.conforma").empty());
  const auto with = [&disk](const std::string& path, const std::string& text) {
    std::map<std::string, std::string> changed = disk;
    changed[path] = text;
    return load_problems(changed, "/w/app/main.conforma");
  };
  const std::string app = "/w/app/conforma.package";
  // The versions a requirement takes: the one given and the later ones before the next that may
  // change what the package offers; `=` takes that one only.
  CHECK(with(app, "name app\nversion 0.1.0\nneeds geometry 1\n").empty());
  CHECK(with(app, "name app\nversion 0.1.0\nneeds geometry 1.4.0\n").empty());
  CHECK(with(app, "name app\nversion 0.1.0\nneeds geometry =1.4.0\n").empty());
  CHECK(has_problem(with(app, "name app\nversion 0.1.0\nneeds geometry 1.5\n"),
                    "E0215 `app` needs `geometry` 1.5 (/w/app/conforma.package:3), and /w/app/packages/geometry holds geometry 1.4.0"));
  CHECK(has_problem(with(app, "name app\nversion 0.1.0\nneeds geometry 2.0\n"), "needs `geometry` 2.0"));
  CHECK(has_problem(with(app, "name app\nversion 0.1.0\nneeds geometry =1.4.1\n"), "needs `geometry` =1.4.1"));
  const std::string geometry = "/w/app/packages/geometry/conforma.package";
  CHECK(with(geometry, "name geometry\nversion 1.4.0\nneeds text 0.3.2\n").empty());
  CHECK(has_problem(with(geometry, "name geometry\nversion 1.4.0\nneeds text 0.4\n"), "`geometry` needs `text` 0.4"));
  CHECK(has_problem(with(geometry, "name geometry\nversion 1.4.0\nneeds text 0.2\n"), "`geometry` needs `text` 0.2"));
  // What a manifest must say, and what it may not.
  CHECK(has_problem(with(geometry, "name geometry\nversion 1.4\n"), "/w/app/packages/geometry/conforma.package:2: `version` takes three whole numbers"));
  CHECK(has_problem(with(geometry, "version 1.4.0\n"), "the package has no name"));
  CHECK(has_problem(with(geometry, "name geometry\nversion 1.4.0\nlicense mit\n"), "`license` is not a line of a package"));
  CHECK(has_problem(with(geometry, "name shapes\nversion 1.4.0\n"), "names the package `shapes`, and it stands where `geometry` is looked for"));
  CHECK(has_problem(with(app, "name std\nversion 0.1.0\n"), "`name` takes one name"));
  // A package that is not needed, not there, or a path that leaves the package.
  CHECK(has_problem(with("/w/app/main.conforma", "import \"text:words\";\n"), "E0215 `text` is not among the packages `app` needs"));
  CHECK(has_problem(with("/w/app/main.conforma", "import \"geometry:../text/words\";\n"), "E0215 `geometry:../text/words` names no file inside the package"));
  CHECK(has_problem(with("/w/app/main.conforma", "import \"geometry:circles\";\n"), "E0213 the file `/w/app/packages/geometry/circles.conforma` cannot be read"));
  std::map<std::string, std::string> no_text = disk;
  no_text.erase("/w/app/packages/text/conforma.package");
  CHECK(has_problem(load_problems(no_text, "/w/app/main.conforma"),
                    "E0215 `geometry` needs the package `text`, and there is no /w/app/packages/text/conforma.package"));
  std::map<std::string, std::string> no_manifest = disk;
  no_manifest.erase(app);
  CHECK(has_problem(load_problems(no_manifest, "/w/app/main.conforma"),
                    "E0215 `geometry:` names a package, and there is no conforma.package in the directory of `/w/app/main.conforma` or above it"));
  // A manifest above a program that names no package changes nothing, broken or not.
  std::map<std::string, std::string> plain = {{"/w/conforma.package", "nothing here\n"}, {"/w/main.conforma", "print(1);\n"}};
  CHECK(load_problems(plain, "/w/main.conforma").empty());
  // `geometry` keeps `text` to itself: `geo.words` is not reached through it.
  CHECK(has_problem(with("/w/app/main.conforma", "import \"geometry:lib\" as geo;\n\nprint(geo.words.shout(\"x\"));\n"),
                    "E0300 `geo.words` is not declared"));
}

TEST(engine, an_inout_argument_is_changed_where_it_is) {
  const Outcome out = run_ok(
      "struct Tally { count: Int, names: List<String> }\n"
      "def fill(inout xs: List<Int>, n: Int) -> Int { for i in 0 .. n { append(xs, i * i); } return len(xs); }\n"
      "def bump(inout n: Int) -> Int { n += 1; return n; }\n"
      "def more(inout n: Int, limit: Int) -> Bool { n += 1; return n < limit; }\n"
      "def swap(inout a: Int, inout b: Int) { let t = a; a = b; b = t; }\n"
      "def note(inout t: Tally, name: String) { t.count += 1; append(t.names, name); }\n"
      "def grow(inout m: Map<String, Int>, key: String) { if (has(m, key)) { m[key] += 1; } else { m[key] = 1; } }\n"
      "def same(inout xs: List<Int>) -> List<Int> { append(xs, 7); return xs; }\n"
      "def flip(inout b: Bool) { b = !b; }\n"
      "def twice(inout xs: List<Int>) { let a = fill(inout xs, 1); let b = fill(inout xs, 1); }\n"
      "def checked(inout xs: List<Int>, n: Int) -> Result<Int, String> {\n"
      "  if (n < 0) { return Err(\"negative\"); }\n"
      "  append(xs, n);\n"
      "  return Ok(len(xs));\n"
      "}\n"
      "def all(inout xs: List<Int>) -> Result<Int, String> { try checked(inout xs, 1); let n = try checked(inout xs, -1); return Ok(n); }\n"
      "def main() {\n"
      "  var xs: List<Int> = [];\n"
      "  let n = fill(inout xs, 4);\n"
      "  print(n, xs);\n"
      "  var k = 0;\n"
      "  while (more(inout k, 3)) { }\n"
      "  var a = 1;\n  var b = 2;\n"
      "  swap(inout a, inout b);\n"
      "  print(k, a, b);\n"
      "  var t = Tally(0, []);\n"
      "  note(inout t, \"x\");\n  note(inout t, \"y\");\n"
      "  print(t.count, t.names);\n"
      "  var rows: List<List<Int>> = [[1], [2, 3]];\n"
      "  let m = fill(inout rows[1], 2);\n"
      "  print(m, rows);\n"
      "  var counts: Map<String, Int> = map();\n"
      "  grow(inout counts, \"a\");\n  grow(inout counts, \"a\");\n  grow(inout counts, \"b\");\n"
      "  let c = bump(inout counts[\"a\"]);\n"
      "  print(c, counts[\"a\"], counts[\"b\"]);\n"
      "  let copy = same(inout xs);\n"
      "  twice(inout xs);\n"
      "  print(copy, xs);\n"
      "  var flags = [true, false];\n"
      "  flip(inout flags[1]);\n  flip(inout flags[0]);\n"
      "  print(flags);\n"
      "  var ys: List<Int> = [5];\n"
      "  let r = all(inout ys);\n"
      "  print(is_err(r), ys);\n"
      "}\n");
  CHECK_EQ(out.lines.size(), 8u);
  if (out.lines.size() == 8) {
    CHECK_EQ(out.lines[0], std::string("4 [0, 1, 4, 9]"));
    CHECK_EQ(out.lines[1], std::string("3 2 1"));
    CHECK_EQ(out.lines[2], std::string("2 [x, y]"));
    CHECK_EQ(out.lines[3], std::string("4 [[1], [2, 3, 0, 1]]"));
    CHECK_EQ(out.lines[4], std::string("3 3 1"));
    CHECK_EQ(out.lines[5], std::string("[0, 1, 4, 9, 7] [0, 1, 4, 9, 7, 0, 0]"));
    CHECK_EQ(out.lines[6], std::string("[false, true]"));
    CHECK_EQ(out.lines[7], std::string("true [5, 1]"));  // what was changed before the Err stays changed
  }
  // An actor lends its own state; the top level lends its variables.
  const Outcome actors = run_ok(
      "def add(inout total: Int, n: Int) { total += n; }\n"
      "def keep(inout seen: List<Int>, n: Int) { append(seen, n); }\n"
      "actor Counter {\n"
      "  state total: Int = 0;\n"
      "  state seen: List<Int> = [];\n"
      "  on Add(n: Int) -> Int { add(inout total, n); keep(inout seen, n); return total; }\n"
      "  on Seen() -> List<Int> { return seen; }\n"
      "}\n"
      "let c = Counter(\"one\");\n"
      "print(await c ? Add(5), await c ? Add(7), await c ? Seen());\n"
      "var top: List<Int> = [1];\n"
      "keep(inout top, 2);\n"
      "print(top);\n");
  CHECK_EQ(actors.lines.size(), 2u);
  if (actors.lines.size() == 2) {
    CHECK_EQ(actors.lines[0], std::string("5 12 [5, 7]"));
    CHECK_EQ(actors.lines[1], std::string("[1, 2]"));
  }
  // A place that is not there is an error of the call, at its line; the values lent before it stay whole.
  expect_runtime_error("def f(inout n: Int) { n += 1; }\nvar m: Map<String, Int> = map();\nf(inout m[\"k\"]);", 3, "no entry for the key k");
  expect_runtime_error("def f(inout n: Int) { n += 1; }\nvar xs: List<Int> = [1];\nf(inout xs[4]);", 3, "index 4 is outside 0 .. 1");
  expect_runtime_error("def f(inout xs: List<Int>, n: Int) { xs[n] = 1; }\nvar xs: List<Int> = [1];\nf(inout xs, 2);", 1, "index 2 is outside 0 .. 1");
}

// --- values read where they are ---------------------------------------------------------

TEST(engine, a_collection_is_read_where_it_sits) {
  // Lists, maps, texts and records are not copied to be read or to be passed: a built-in
  // reads them in the variable, and a function gets the value itself for the length of the
  // call. What a program sees is the same as if every argument were a copy.
  const Outcome out = run_ok(
      "struct Grid { rows: List<List<Int>>, name: String }\n"
      "def total(xs: List<Int>) -> Int { var s = 0; for x in xs { s += x; } return s; }\n"
      "def same(xs: List<Int>) -> List<Int> { return xs; }\n"
      "def both(a: List<Int>, b: List<Int>) -> Int { return len(a) + total(b); }\n"
      "def deep(xs: List<Int>, n: Int) -> Int { if (n == 0) { return total(xs); } return deep(xs, n - 1) + len(xs); }\n"
      "def changed(xs: List<Int>) -> List<Int> { var ys = xs; append(ys, 0); return ys; }\n"
      "def pick(m: Map<String, List<Int>>, k: String) -> Int { return total(m[k]) + len(m); }\n"
      "def widest(g: Grid) -> Int { var w = 0; for r in g.rows { w = max(w, len(r)); } return w + len(g.name); }\n"
      "var m: Map<String, List<Int>> = map();\n"
      "m[\"a\"] = [1, 2, 3];\n"
      "var g = Grid([[1, 2], [3, 4, 5]], \"grid\");\n"
      "var xs: List<Int> = [4, 5, 6];\n"
      "print(len(m), len(m[\"a\"]), has(m, \"a\"), has(m, \"z\"), keys(m), m[\"a\"][1]);\n"
      "print(len(g.rows), len(g.rows[1]), g.rows[1][2], total(g.rows[1]), len(g.name), g.name);\n"
      "print(total(xs), same(xs), both(xs, xs), deep(xs, 40), changed(xs), xs);\n"
      "print(total(m[\"a\"]), pick(m, \"a\"), m, widest(g), g);\n"
      "def inside() -> Int {\n"
      "  var rows: List<List<Int>> = [[1], [2, 3]];\n"
      "  var names: Map<String, String> = map();\n"
      "  names[\"k\"] = \"value\";\n"
      "  let t = total(rows[1]) + len(rows[0]) + len(names[\"k\"]) + rows[1][0];\n"
      "  return t + total(rows[1]) + len(rows);\n"
      "}\n"
      "print(inside());\n");
  const std::vector<std::string> expected = {
      "1 3 true false [a] 2",
      "2 3 5 12 4 grid",
      "15 [4, 5, 6] 18 135 [4, 5, 6, 0] [4, 5, 6]",
      "6 7 {a: [1, 2, 3]} 7 Grid(rows: [[1, 2], [3, 4, 5]], name: grid)",
      "20",
  };
  CHECK_EQ(out.lines.size(), expected.size());
  for (std::size_t i = 0; i < expected.size() && i < out.lines.size(); ++i) CHECK_EQ(out.lines[i], expected[i]);

  // Actor state is read where it is, too.
  const Outcome actors = run_ok(
      "def total(xs: List<Int>) -> Int { var s = 0; for x in xs { s += x; } return s; }\n"
      "actor Shelf {\n"
      "  state items: List<Int> = [];\n"
      "  state by: Map<String, List<Int>> = map();\n"
      "  on Add(n: Int) -> Int {\n"
      "    append(items, n);\n"
      "    by[str(n % 2)] = items;\n"
      "    return total(items) + len(items) + len(by) + total(by[str(n % 2)]) + items[0];\n"
      "  }\n"
      "  on Has(k: String) -> Bool { return has(by, k); }\n"
      "  on Items() -> List<Int> { return items; }\n"
      "}\n"
      "let s = Shelf(\"one\");\n"
      "print(await s ? Add(3), await s ? Add(4), await s ? Has(\"1\"), await s ? Has(\"7\"), await s ? Items());\n");
  CHECK_EQ(actors.text(), std::string("11 21 true false [3, 4]\n"));

  // An error on the way to an argument is reported in the argument's turn, at its line.
  expect_runtime_error("var m: Map<String, List<Int>> = map();\nvar z = 0;\nprint(len(m[\"zz\"]),\n  1 / z);", 3,
                       "no entry for the key zz");
  expect_runtime_error("def f(xs: List<Int>, n: Int) -> Int { return n; }\nvar rows: List<List<Int>> = [[1]];\nvar z = 0;\n"
                       "print(f(rows[3],\n  1 / z));",
                       4, "index 3 is outside 0 .. 1");
  expect_runtime_error("def f(n: Int, xs: List<Int>) -> Int { return n; }\nvar rows: List<List<Int>> = [[1]];\nvar z = 0;\n"
                       "print(f(1 / z,\n  rows[3]));",
                       4, "division by zero");
  // A function that fails gives the value it was handed back whole.
  const Outcome kept = run(
      "def third(xs: List<Int>) -> Int { return xs[2]; }\n"
      "def outer(xs: List<Int>) -> Int { return third(xs); }\n"
      "var xs: List<Int> = [1, 2];\n"
      "print(outer(xs));\n");
  CHECK(!kept.ok);
  const Outcome after = run_ok(
      "def last(xs: List<Int>) -> Result<Int, String> { if (len(xs) == 0) { return Err(\"empty\"); } return Ok(xs[len(xs) - 1]); }\n"
      "var xs: List<Int> = [];\n"
      "print(is_err(last(xs)), xs);\n"
      "append(xs, 9);\n"
      "print(unwrap(last(xs)), xs);\n");
  CHECK_EQ(after.text(), std::string("true []\n9 [9]\n"));
}

TEST(engine, a_fn_changes_the_variables_of_the_function_around_it) {
  const Outcome out = run_ok(R"(def each<T>(xs: List<T>, f: Fn(T)) {
  for x in xs {
    f(x);
  }
}
def nest(n: Int, f: Fn(Int) -> Int) -> Int {
  return f(f(n));
}
def again<T>(xs: List<T>, f: Fn(T)) {
  each(xs, f);
  each(xs, fn(x) {
    f(x);
  });
}
let xs: List<Int> = [3, 1, 4];
var total = 0;
var big: List<Int> = [];
xs.each(fn(x) {
  total += x;
  if (x > 2) {
    big.append(x);
  }
});
print(total, big);
var calls = 0;
let n = nest(10, fn(k) {
  calls += 1;
  return k + calls;
});
print(n, calls);
var seen: Map<Int, Int> = map();
again(xs, fn(x) {
  if (seen.has(x)) {
    seen[x] += 1;
  } else {
    seen[x] = 1;
  }
});
var grid = 0;
each(xs, fn(a) {
  each(xs, fn(b) {
    grid += a * b;
  });
});
print(seen, grid);
)");
  CHECK_EQ(out.lines.size(), std::size_t{3});
  CHECK_EQ(out.lines[0], std::string("8 [3, 4]"));
  CHECK_EQ(out.lines[1], std::string("13 2"));
  CHECK_EQ(out.lines[2], std::string("{3: 2, 1: 2, 4: 2} 64"));
}

TEST(engine, a_fn_calls_a_function_kept_in_a_variable_around_it) {
  // The `fn` takes a copy of `f` and of `h`, which it calls: before, it took only the names it read.
  const Outcome out = run_ok("def twice(f: Fn(Int) -> Int) -> Fn(Int) -> Int {\n  return fn(x) => f(f(x));\n}\n"
                             "let g = twice(fn(x) => x + 1);\nlet h: Fn(Int) -> Int = fn(x) => x * 3;\n"
                             "let k = fn(x: Int) -> Int => h(h(x));\nprint(g(3), k(2));\n");
  CHECK_EQ(out.lines.size(), 1u);
  if (!out.lines.empty()) CHECK_EQ(out.lines[0], std::string("5 18"));
}

TEST(engine, a_struct_and_an_enum_with_type_parameters_hold_the_types_they_are_used_with) {
  const Outcome out = run_ok(R"(struct Pair<A, B> {
  first: A,
  second: B,
}
enum Tree<T> {
  Leaf,
  Node(Tree<T>, T, Tree<T>),
}
struct Stack<T> {
  items: List<T>,
}
def Stack.new<T>() -> Stack<T> {
  return Stack([]);
}
def Stack.push<T>(inout stack: Stack<T>, item: T) {
  stack.items.append(item);
}
def Tree.insert<T: Ordered>(tree: Tree<T>, value: T) -> Tree<T> {
  match (tree) {
    Leaf => {
      return Node(Leaf, value, Leaf);
    }
    Node(left, here, right) => {
      if (value < here) {
        return Node(left.insert(value), here, right);
      }
      return Node(left, here, right.insert(value));
    }
  }
}
def walk<T>(tree: Tree<T>, inout out: List<T>) {
  match (tree) {
    Leaf => {
    }
    Node(left, here, right) => {
      walk(left, inout out);
      out.append(here);
      walk(right, inout out);
    }
  }
}
def zip<A, B>(xs: List<A>, ys: List<B>) -> List<Pair<A, B>> {
  var out: List<Pair<A, B>> = [];
  var i = 0;
  while (i < len(xs) && i < len(ys)) {
    out.append(Pair(xs[i], ys[i]));
    i += 1;
  }
  return out;
}
var numbers: Tree<Int> = Leaf;
let picks: List<Int> = [5, 2, 8, 1];
for x in picks {
  numbers = numbers.insert(x);
}
var sorted: List<Int> = [];
walk(numbers, inout sorted);
print(sorted, numbers);
var words: Tree<String> = Leaf;
words = words.insert("pear").insert("fig");
print(words, words == Node(Node(Leaf, "fig", Leaf), "pear", Leaf), numbers == Leaf);
var stack: Stack<Pair<String, Float>> = Stack.new();
stack.push(Pair("a", 1));
stack.push(Pair(first: "b", second: 2.5));
print(stack, stack.items[1].second + 1);
let table = zip(["weir", "lock"], picks);
print(table, table[1].second, pack(table).len());
)");
  CHECK_EQ(out.lines.size(), std::size_t{4});
  CHECK_EQ(out.lines[0], std::string("[1, 2, 5, 8] Node(Node(Node(Leaf, 1, Leaf), 2, Leaf), 5, Node(Leaf, 8, Leaf))"));
  CHECK_EQ(out.lines[1], std::string("Node(Node(Leaf, fig, Leaf), pear, Leaf) true false"));
  CHECK_EQ(out.lines[2], std::string("Stack(items: [Pair(first: a, second: 1), Pair(first: b, second: 2.5)]) 3.5"));
  CHECK_EQ(out.lines[3], std::string("[Pair(first: weir, second: 5), Pair(first: lock, second: 2)] 2 13"));
}

TEST(engine, a_function_of_a_type_changes_the_value_in_front_where_it_sits) {
  const Outcome out = run_ok(R"(struct Tally {
  count: Int,
  names: List<String>
}
def Tally.new() -> Tally {
  return Tally(0, []);
}
def Tally.note(inout t: Tally, name: String) {
  t.count += 1;
  t.names.append(name);
}
def Tally.size(t: Tally) -> Int {
  return t.names.len();
}
def Int.half(n: Int) -> Int {
  return n >> 1;
}
var seen: Map<String, Tally> = map();
for word in ["b", "a", "b"] {
  if (!seen.has(word)) {
    seen[word] = Tally.new();
  }
  seen[word].note(word);
}
print(seen["b"], seen["a"].size(), seen.keys(), seen["b"].count.half());
var rows: List<Tally> = [Tally.new(), Tally.new()];
rows[1].note("x");
Tally.note(inout rows[1], "y");
print(rows[0].size(), rows[1].size(), rows.len().half());
)");
  CHECK_EQ(out.lines.size(), std::size_t{2});
  if (out.lines.size() == 2) {
    CHECK_EQ(out.lines[0], "Tally(count: 2, names: [b, b]) 1 [b, a] 1");
    CHECK_EQ(out.lines[1], "0 2 1");
  }
  // A method that fails names the line of the call, like any function.
  expect_runtime_error("struct Box {\n  items: List<Int>\n}\ndef Box.first(b: Box) -> Int {\n  return b.items[0];\n}\nlet b = Box([]);\nprint(b.first());\n", 5, "index");
}

TEST(engine, an_argument_that_keys_another_argument_stays_where_it_is) {
  // `word` finds the entry that the first argument is; it is copied into the call, not moved.
  const Outcome top = run_ok(R"(struct Tally {
  count: Int,
  names: List<String>
}
def note(inout t: Tally, name: String) {
  t.count += 1;
  append(t.names, name);
}
var seen: Map<String, Tally> = map();
for word in ["b", "a", "b"] {
  if (!has(seen, word)) {
    seen[word] = Tally(0, []);
  }
  note(inout seen[word], word);
}
print(seen, len(seen));
)");
  CHECK_EQ(top.lines.size(), std::size_t{1});
  if (!top.lines.empty()) CHECK_EQ(top.lines[0], "{b: Tally(count: 2, names: [b, b]), a: Tally(count: 1, names: [a])} 2");

  const Outcome inner = run_ok(R"(def pick(t: List<Int>, name: String) -> Int {
  return len(t) + len(name);
}
def last(rows: List<List<Int>>, at: List<Int>) -> Int {
  return len(rows) * 10 + len(at);
}
def main() {
  var m: Map<String, List<Int>> = map();
  m["ab"] = [1, 2, 3];
  for word in ["ab"] {
    print(pick(m[word], word), m, word);
  }
  var k = "ab";
  print(pick(m[k], k), m, k, len(m));
  let rows: List<List<Int>> = [[1], [2, 3]];
  print(last(rows, rows[1]), rows);
}
)");
  CHECK_EQ(inner.lines.size(), std::size_t{3});
  if (inner.lines.size() == 3) {
    CHECK_EQ(inner.lines[0], "5 {ab: [1, 2, 3]} ab");
    CHECK_EQ(inner.lines[1], "5 {ab: [1, 2, 3]} ab 1");
    CHECK_EQ(inner.lines[2], "22 [[1], [2, 3]]");
  }
}

TEST(engine, reading_a_large_map_does_not_copy_it) {
  // 60,000 look-ups in a map of 60,000 entries, at the top level and inside a function. Were
  // the map copied for each one (as an earlier interpreter did) this would be billions of
  // entry copies, minutes of work; read in place it is 120,000 look-ups.
  const auto start = std::chrono::steady_clock::now();
  const Outcome out = run_ok(
      "def hits(m: Map<Int, Int>, n: Int) -> Int { var h = 0; for i in 0 .. n { if (has(m, i * 2)) { h += 1; } } return h; }\n"
      "def size(m: Map<Int, Int>) -> Int { return len(m); }\n"
      "var m: Map<Int, Int> = map();\n"
      "for i in 0 .. 60000 { m[i] = i; }\n"
      "var top = 0;\n"
      "var sizes = 0;\n"
      "for i in 0 .. 60000 { if (has(m, i * 3)) { top += 1; } top += m[i] % 2; sizes += len(m) - size(m); }\n"
      "print(top, hits(m, 60000), sizes, len(m));\n");
  CHECK_EQ(out.text(), std::string("50000 30000 0 60000\n"));
  const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  CHECK_MSG(seconds < 60.0, "took " << seconds << " s");
}
