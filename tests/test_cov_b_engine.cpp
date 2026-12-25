// The interpreter's less travelled paths: run-time errors, values of the rarer kinds,
// files that fail, settings, and the engine used as a session of several chunks.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "conforma/engine.hpp"
#include "conforma/space_file.hpp"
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

/// Runs each chunk in turn on one engine (as the REPL does); the outcome of the last.
Outcome run_chunks(const std::vector<std::string>& chunks, EngineOptions options = {}) {
  Sink sink;
  Outcome out;
  {
    options.out = sink.fn();
    Engine engine(std::move(options));
    for (const std::string& chunk : chunks) {
      out.diagnostics.clear();
      out.ok = engine.run(chunk, out.diagnostics);
    }
  }
  out.lines = sink.lines;
  return out;
}

Outcome run(const std::string& source, EngineOptions options = {}) { return run_chunks({source}, std::move(options)); }

/// Runs and expects these printed lines.
void expect_out(const std::string& source, const std::string& expected, EngineOptions options = {}) {
  const Outcome out = run(source, std::move(options));
  CHECK_MSG(out.ok, "the program failed:\n" << out.errors() << "source:\n" << source);
  CHECK_MSG(out.text() == expected, "printed:\n" << out.text() << "expected:\n" << expected << "source:\n" << source);
}

/// Expects `code` on `line` with `part` in its message (a run-time error is E0900).
void expect_error_chunks(const std::vector<std::string>& chunks, const std::string& code, int line, const std::string& part) {
  const Outcome out = run_chunks(chunks);
  bool found = false;
  for (const Diagnostic& d : out.diagnostics) {
    found = found || (d.code == code && d.span.line == line && d.message.find(part) != std::string::npos);
  }
  CHECK_MSG(!out.ok && found, "expected " << code << " on line " << line << " containing \"" << part << "\", found:\n"
                                          << out.errors() << "printed:\n" << out.text() << "source:\n" << chunks.back());
}
void expect_error(const std::string& source, const std::string& code, int line, const std::string& part) {
  expect_error_chunks({source}, code, line, part);
}
}  // namespace

TEST(cov_b_engine, settings_written_as_constant_expressions) {
  expect_out("system { seed: 1 + 2 * 3 - 4 / 2, sweep: 10ms }\nquantum { seed: -(-3), dt: 2ns }\nprint(1);\n", "1\n");
  expect_out("space S { dim: 3, omega0: pi }\nspace T { dim: 3, omega0: -(-2.0) * 2.0 / 1.0 - 1.0 + 1.0 }\nprint(1);\n", "1\n");
  expect_out("space S { dim: 3, metric: path }\ninsert(S, \"a\", [1.0, 0.0, 0.0]);\nprint(size(S));\n", "1\n");
}

TEST(cov_b_engine, a_later_chunk_cannot_undo_what_an_earlier_one_set) {
  expect_error_chunks({"let q = qubit();\n", "quantum { seed: 3 }\nprint(1);\n"}, "E0900", 1,
               "the quantum settings cannot change while qubits are allocated");
  expect_error_chunks({"print(1);\n", "system { seed: 3 }\nprint(2);\n"}, "E0900", 1, "the actor system is already running");
  expect_error_chunks({"gate g(a) { h a; }\n", "gate g(a) { x a; }\nprint(2);\n"}, "E0900", 1, "gate 'g' is already defined");
  const Outcome calibrated = run_chunks({"defcal h [duration: 30ns];\n", "defcal h [duration: 40ns];\nprint(2);\n"});
  CHECK(calibrated.ok);
}

TEST(cov_b_engine, integers_of_128_bits_and_u64_in_min_max_and_operators) {
  expect_out("let a = i128(-7);\nlet b = i128(2);\n"
             "print(a / b, a % b, a >= b, u128(5) ^ u128(3), min(u128(4), u128(9)), max(i128(-1), i128(3)));\n"
             "let x: U64 = 4;\nlet y: U64 = 9;\nprint(min(x, y), max(x, y));\n",
             "-3 -1 false 6 4 3\n4 9\n");
}

TEST(cov_b_engine, values_of_the_rarer_kinds) {
  expect_out("space S { dim: 3 }\nlet p = point(S, [1.0, 0.0, 0.0]);\nprint(p.space);\n", "S\n");
  expect_out("var s = \"a\";\ns += \"b\";\nprint(s);\n", "ab\n");
  expect_out("let b: Bytes = [1];\nprint(push(b, 2));\nlet e: Bytes = [];\nprint(e, len(e), push(e, 1));\n", "[1, 2]\n[] 0 [1]\n");
  expect_out("def main() with io { print(stdout()); }\n", "<file stdout>\n");
  expect_out("let xs: List<Float> = [3.0, 4.0];\nprint(normalize(xs));\nprint(norm(xs));\nprint(dot(xs, xs));\n", "[0.6, 0.8]\n5\n25\n");
  expect_out("let v: Vec = [1.0];\nprint(matvec([], v));\n", "[]\n");
  expect_out("let quarter = ga_rotor(ga_outer(ga_blade(3, 1), ga_blade(3, 2)), 1.5707963267948966);\n"
             "print(len(ga_apply_all(quarter, [])), len(ga_gp_all(quarter, [])));\n",
             "0 0\n");
  expect_out("struct P { x: Int, y: Int }\nlet p = P(1, 2);\nprint(p.y);\n", "2\n");
  expect_out("let r: Result<Int, String> = unpack([]);\nprint(r);\n", "Err(cannot unpack: the data ends inside a number (it is 0 bytes long))\n");
}

TEST(cov_b_engine, lists_of_numbers_and_bytes_change_in_place) {
  expect_out("var v = [1.0, 2.0];\nlet x = v.pop();\nprint(x);\nv.clear();\nprint(len(v));\n"
             "var b: Bytes = [1, 2];\nlet y = b.pop();\nprint(y);\nb.clear();\nprint(len(b));\n"
             "var xs: List<Int> = [1, 2];\nxs.clear();\nprint(len(xs));\n",
             "2\n0\n2\n0\n0\n");
  expect_out("def inc(inout x: Float) { x = x + 1.0; }\nvar v = [1.0, 2.0];\ninc(inout v[0]);\nprint(v);\n"
             "var b: Bytes = [1, 2];\ndef incb(inout x: U8) { x = x + 1; }\nincb(inout b[1]);\nprint(b);\n",
             "[2, 2]\n[1, 3]\n");
  expect_error("var e: Bytes = [];\nlet z = e.pop();\nprint(z);\n", "E0900", 2, "pop from an empty list");
  expect_error("var v: Vec = [];\nlet z = v.pop();\nprint(z);\n", "E0900", 2, "pop from an empty list");
}

TEST(cov_b_engine, caps_inserted_and_removed_in_batches) {
  // In a space without channels: the caps answer as caps inserted one at a time, and a removal of names the space does not
  // hold leaves them out. A batch that fails inserts nothing.
  expect_out("space S { dim: 3, seed: 1 }\n"
             "print(insert_caps(S, [\"animal\", \"dog\", \"rex\"], [[1.0, 0.0, 0.0], [1.0, 0.1, 0.0], [1.0, 0.11, 0.0]], [0.8, 0.2, 0.0]));\n"
             "var names: List<String> = [];\n"
             "for h in caps_over(S, \"rex\") {\n  names = push(names, h.name);\n}\n"
             "print(names, cap_radius(S, \"dog\"), size(S));\n"
             "print(remove_all(S, [\"dog\", \"cat\", \"rex\"]), size(S), remove_all(S, []));\n"
             "let none: List<String> = [];\nlet nowhere: List<Vec> = [];\nlet zero: List<Float> = [];\n"
             "print(insert_caps(S, none, nowhere, zero), size(S));\n",
             "3\n[dog, animal] 0.2 3\n2 1 0\n0 1\n");
}

TEST(cov_b_engine, pairs_and_circles_inserted_in_batches) {
  // Many pairs and circles in one message, with tags or without; each pair's and circle's
  // points in the order given. A batch is checked before any of it is put in.
  const std::string points =
      "space S { dim: 3, model: spherical, channels: grade, seed: 1 }\n"
      "insert(S, \"e\", [1.0, 0.0, 1.0]);\ninsert(S, \"n\", [0.0, 1.0, 1.0]);\n"
      "insert(S, \"w\", [-1.0, 0.0, 1.0]);\ninsert(S, \"s\", [0.0, -1.0, 1.0]);\n";
  expect_out(points +
                 "print(insert_pairs(S, [\"e-n\", \"w-n\"], [\"e\", \"w\"], [\"n\", \"n\"], [[\"road\"], []]), "
                 "insert_circles(S, [\"ring\"], [\"s\"], [\"n\"], [\"w\"]), size(S));\n"
                 "print(ends(S, \"w-n\"), ends(S, \"ring\"), ends(S, \"e\"), tags(S, \"e-n\"), tags(S, \"w-n\"), meets(S, \"n\", \"end\"));\n"
                 "print(insert_pair(S, \"w-s\", \"w\", \"s\", [\"path\"]) >= 0, tags(S, \"w-s\"), "
                 "insert_circle(S, \"ring2\", \"e\", \"w\", \"s\", [\"loop\"]) >= 0, tags(S, \"ring2\"));\n"
                 "let none: List<String> = [];\nprint(insert_pairs(S, none, none, none), insert_circles(S, none, none, none, none), size(S));\n"
                 "print(remove(S, \"w\"), ends(S, \"w-n\"), ends(S, \"ring\"), meets(S, \"w-n\", \"joins\"));\n",
             "2 1 7\n[w, n] [s, n, w] [] [road] [] [e-n, w-n]\ntrue [path] true [loop]\n0 0 9\ntrue [n] [s, n] [n]\n");
  expect_error(points + "print(insert_pairs(S, [\"x\"], [\"e\"], [\"nobody\"]));\n", "E0900", 6,
               "the space `S` holds no entity named \"nobody\"");
  expect_error(points + "print(insert_pairs(S, [\"x\", \"y\"], [\"e\", \"n\"], [\"n\", \"n\"]));\n", "E0900", 6,
               "`y`: the two points of a pair are one point");
  expect_error(points + "print(insert_circles(S, [\"c\"], [\"e\"], [\"n\"], [\"e\"]));\n", "E0900", 6,
               "`c`: two of the points of a circle are one point");
  expect_error(points + "print(insert_pairs(S, [\"x\", \"y\"], [\"e\"], [\"n\", \"w\"]));\n", "E0900", 6,
               "`insert_pairs` needs one point of each list for each name: 2 names, 1 points in a list");
  expect_error(points + "print(insert_pairs(S, [\"x\"], [\"e\"], [\"n\"], [[\"a\"], [\"b\"]]));\n", "E0900", 6,
               "`insert_pairs` needs a list of tags for each name: 1 names, 2 lists of tags");
  expect_error(points + "print(insert_pairs(S, [\"x\", \"x\"], [\"e\", \"w\"], [\"n\", \"n\"]));\n", "E0900", 6,
               "the space `S` already holds an entity named \"x\"");
  expect_error(points + "print(ends(S, \"nobody\"));\n", "E0900", 6, "the space `S` holds no entity named \"nobody\"");
  expect_error("space P { dim: 3, seed: 1 }\ninsert(P, \"e\", [1.0, 0.0, 1.0]);\ninsert(P, \"n\", [0.0, 1.0, 1.0]);\n"
               "print(insert_pairs(P, [\"x\"], [\"e\"], [\"n\"]));\n",
               "E0900", 4, "`x`: pairs and circles need a space with channels (channels: grade)");
}

TEST(cov_b_engine, edges_made_walked_saved_and_removed) {
  // Tagged edges between entries of any grade, in a space with channels or without; found from
  // either end, kept when the space is saved into bytes and loaded.
  const std::string towns =
      "space S { dim: 3, seed: 1 }\nspace T { dim: 3, seed: 1 }\n"
      "insert_all(S, [\"a\", \"b\", \"c\"], [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]]);\n";
  expect_out(towns +
                 "print(insert_edges(S, [\"a\", \"a\", \"b\"], [\"b\", \"c\", \"c\"], [\"road\", \"ferry\", \"road\"]), edge_count(S));\n"
                 "print(edges_of(S, \"a\"), edges_of(S, \"c\"));\n"
                 "print(edges_out(S, \"a\", \"road\"), edges_in(S, \"c\", \"road\"), edges_in(S, \"c\", \"bridge\"));\n"
                 "let bytes = save_bytes(S);\nprint(load_bytes(T, bytes), edge_count(T), edges_of(T, \"b\"));\n"
                 "print(remove_edges(S, [\"a\", \"a\", \"nobody\"], [\"b\", \"b\", \"c\"], [\"road\", \"road\", \"road\"]), edge_count(S));\n"
                 "print(remove(S, \"c\"), edge_count(S), edges_of(S, \"a\"));\n",
             "3 3\n[[a, road, b], [a, ferry, c]] [[a, ferry, c], [b, road, c]]\n[b] [b] []\nOk(3) 3 [[b, road, c], [a, road, b]]\n1 2\n"
             "true 0 []\n");
  expect_error(towns + "print(insert_edges(S, [\"a\"], [\"b\", \"c\"], [\"road\"]));\n", "E0900", 4,
               "`insert_edges` needs one entry it goes to and one tag for each entry it comes from: 1 from, 2 to, 1 tags");
  expect_error(towns + "print(insert_edges(S, [\"a\"], [\"nobody\"], [\"road\"]));\n", "E0900", 4,
               "the space `S` holds no entity named \"nobody\"");
  expect_error(towns + "print(insert_edges(S, [\"a\", \"b\"], [\"c\", \"b\"], [\"road\", \"road\"]), edge_count(S));\n", "E0900", 4,
               "an edge joins two entries, not an entry to itself");
  expect_error(towns + "print(edges_of(S, \"nobody\"));\n", "E0900", 4, "the space `S` holds no entity named \"nobody\"");
}

TEST(cov_b_engine, edges_found_by_what_their_ends_lie_in_and_by_a_tag_or_what_lies_in_it) {
  // Two regions with a town or two in each, and a region of the kinds of way: a tag that is the name of an entry stands for
  // that entry and all that lies in it.
  const std::string regions =
      "space R { dim: 3, model: spherical, channels: grade, seed: 1 }\n"
      "insert_caps(R, [\"north\", \"south\", \"by land\", \"a\", \"b\", \"c\", \"road\", \"rail\"], [[0.0, 0.0, 1.0], [0.0, 0.0, -1.0], [1.0, 0.0, 0.0], "
      "[0.1, 0.0, 1.0], [0.0, 0.1, 1.0], [0.0, 0.0, -1.0], [1.0, 0.1, 0.0], [1.0, 0.0, 0.1]], [0.5, 0.5, 0.5, 0.0, 0.0, 0.0, 0.0, 0.0]);\n"
      "insert_edges(R, [\"a\", \"b\", \"c\", \"a\"], [\"c\", \"c\", \"a\", \"b\"], [\"road\", \"ferry\", \"rail\", \"road\"]);\n";
  expect_out(regions +
                 "print(edges_within(R, \"north\", \"\", \"south\"));\nprint(edges_within(R, \"\", \"by land\", \"\"));\n"
                 "print(edges_within(R, \"north\", \"by land\", \"south\"), edges_within(R, \"\", \"ferry\", \"\"));\n"
                 "print(edges_within(R, \"\", \"canal\", \"\"), edges_within(R, \"a\", \"\", \"north\"), len(edges_within(R, \"\", \"\", \"\")));\n",
             "[[a, road, c], [b, ferry, c]]\n[[a, road, b], [a, road, c], [c, rail, a]]\n[[a, road, c]] [[b, ferry, c]]\n[] [[a, road, b]] 4\n");
  expect_error(regions + "print(edges_within(R, \"nobody\", \"\", \"\"));\n", "E0900", 4, "the space `R` holds no entity named \"nobody\"");
}

TEST(cov_b_engine, spheres_fitted_in_batches) {
  // On a circle: a, and q1 and q2, which cross it and between them cover it. x fits nowhere in a alone and is let go; y
  // is to lie in x, of the batch, which found no place, and in a: it finds none either; z lies in all three.
  const std::string circle =
      "space C { dim: 2, model: spherical, channels: grade, seed: 1 }\n"
      "insert_cap(C, \"a\", [1.0, 0.0], 0.5);\n"
      "insert_cap(C, \"q1\", [0.9800665778412416, -0.19866933079506122], 0.6);\n"
      "insert_cap(C, \"q2\", [0.9800665778412416, 0.19866933079506122], 0.6);\n"
      "insert(C, \"dot\", [0.0, -1.0]);\n";
  expect_out(circle +
                 "print(fit_caps(C, [\"x\", \"y\", \"z\"], [[1.0, 0.0], [1.0, 0.0], [-1.0, 0.0]], [0.25, 0.1, 0.1], "
                 "[[\"a\"], [\"x\", \"a\"], [\"a\", \"q1\", \"q2\"]]), size(C));\n"
                 "print(insert_cap(C, \"x\", [-1.0, 0.0], 0.1) >= 0, size(C), meets(C, \"z\", \"inside\"));\n",
             "[[], [], [a, q1, q2]] 5\ntrue 6 [a, q1, q2]\n");
  // With tags, for spheres and for points; a point whose only sphere found no place is let go with it.
  expect_out(circle +
                 "print(fit_caps(C, [\"x\", \"z\", \"p\", \"q\"], [[1.0, 0.0], [-1.0, 0.0], [1.0, 0.0], [1.0, 0.0]], [0.25, 0.1, 0.0, 0.0], "
                 "[[\"a\"], [\"a\", \"q1\", \"q2\"], [\"a\", \"q1\", \"q2\"], [\"x\"]], [[\"arc\"], [\"arc\", \"lens\"], [\"dot\"], [\"dot\"]]));\n"
                 "print(tags(C, \"z\"), tags(C, \"p\"), grade(C, \"p\"), grade(C, \"q\"), size(C));\n",
             "[[], [a, q1, q2], [a, q1, q2], []]\n[arc, lens] [dot] 1 0 6\n");
  expect_error(circle + "print(fit_caps(C, [\"x\"], [[1.0, 0.0]], [0.1], [[\"a\"]], [[\"b\"], [\"c\"]]));\n", "E0900", 6,
               "`fit_caps` needs one list of tags for each name: 1 names, 2 lists of tags");
  expect_error(circle + "let n: List<String> = [\"x\", \"y\"];\nlet c: List<Vec> = [[1.0, 0.0], [1.0, 0.0]];\nlet r: List<Float> = [0.1, 0.1];\n"
                        "let w: List<List<String>> = [[\"a\"]];\nprint(fit_caps(C, n, c, r, w));\n",
               "E0900", 10, "`fit_caps` needs one centre, one radius and one list of spheres to lie in for each name: 2 names, 2 centres, 2 radii, 1 lists");
  expect_error(circle + "print(fit_caps(C, [\"x\"], [[1.0, 0.0]], [-0.1], [[\"a\"]]));\n", "E0900", 6,
               "a radius must be a finite number of 0 or more (0: a point)");
  expect_error(circle + "let w: List<List<String>> = [[]];\nprint(fit_caps(C, [\"x\"], [[1.0, 0.0]], [0.1], w));\n", "E0900", 7,
               "`fit_caps` fits each sphere within one sphere at least");
  expect_error(circle + "print(fit_caps(C, [\"x\"], [[1.0, 0.0]], [0.1], [[\"nobody\"]]));\n", "E0900", 6,
               "the space `C` holds no entity named \"nobody\"");
  expect_error(circle + "print(fit_caps(C, [\"x\"], [[1.0, 0.0]], [0.1], [[\"dot\"]]));\n", "E0900", 6,
               "`fit_caps` fits a sphere within spheres, of the space or of the batch before it");
  expect_error("space P { dim: 2, seed: 1 }\ninsert_cap(P, \"a\", [1.0, 0.0], 0.5);\nprint(fit_caps(P, [\"x\"], [[1.0, 0.0]], [0.1], [[\"a\"]]));\n",
               "E0900", 3, "`fit_caps` needs a space with channels (channels: grade)");
}

TEST(cov_b_engine, run_time_errors_of_numbers_spaces_and_observables) {
  expect_error("print(floor(1e300));\n", "E0900", 1, "the number 1e+300 has no integer value");
  expect_error("print(int(1e300));\n", "E0900", 1, "has no integer value");
  expect_error("space S { dim: 2 }\nlet n: List<String> = [\"a\", \"b\"];\nlet p: List<Vec> = [[1.0, 0.0]];\nprint(insert_all(S, n, p));\n",
               "E0900", 4, "`insert_all` needs one position for each name: 2 names, 1 positions");
  expect_error("space S { dim: 2 }\nlet n: List<String> = [\"a\", \"a\"];\nlet p: List<Vec> = [[1.0, 0.0], [0.0, 1.0]];\nprint(insert_all(S, n, p));\n",
               "E0900", 4, "the space `S` already holds an entity named \"a\"");
  expect_error("space S { dim: 2 }\nlet n: List<String> = [\"a\", \"b\"];\nlet c: List<Vec> = [[1.0, 0.0], [0.0, 1.0]];\n"
               "let r: List<Float> = [0.5];\nprint(insert_caps(S, n, c, r));\n",
               "E0900", 5, "`insert_caps` needs one centre and one radius for each name: 2 names, 2 centres, 1 radii");
  expect_error("space S { dim: 2 }\nlet n: List<String> = [\"a\"];\nlet c: List<Vec> = [[1.0, 0.0]];\nlet r: List<Float> = [-1.0];\n"
               "print(insert_caps(S, n, c, r));\n",
               "E0900", 5, "a radius must be a finite number of 0 or more");
  expect_error("space S { dim: 2 }\ninsert(S, \"a\", [1.0, 0.0]);\nlet n: List<String> = [\"b\", \"a\"];\n"
               "let c: List<Vec> = [[1.0, 0.0], [0.0, 1.0]];\nlet r: List<Float> = [0.5, 0.5];\nprint(insert_caps(S, n, c, r), size(S));\n",
               "E0900", 6, "the space `S` already holds an entity named \"a\"");
  expect_error("space S { dim: 3 }\nlet v: Vec = [1.0, 0.0];\ninsert(S, \"a\", v);\n", "E0900", 3,
               "the vector has 2 coordinates, but the space `S` has dim 3");
  expect_error("let o = \"Z\";\nlet r = qreg(2);\nprint(expect(o, r));\n", "E0900", 3, "the observable \"Z\" has 1 letters for 2 qubit(s)");
  expect_error("let o = \"AB\";\nlet r = qreg(2);\nprint(expect(o, r));\n", "E0900", 3, "an observable is a string of the letters I, X, Y and Z");
}

TEST(cov_b_engine, calls_nested_too_deep_through_walks_and_function_values) {
  // A walk calls its function without the check of a call: the 198th nested call walks, and
  // the walk inside the function of that walk goes one deeper than any call may.
  expect_error("def deep(n: Int, s: ParSet<Int>) -> Bool {\n  if (n > 0) { return deep(n - 1, s); }\n"
               "  s.walk(fn(x: Int) -> Bool { s.walk(fn(y: Int) -> Bool { return false; }); return false; });\n  return true;\n}\n"
               "let s: ParSet<Int> = par_set();\ns.add(1);\nprint(deep(198, s));\n",
               "E0900", 0, "calls are nested too deeply");
  expect_out("def deep(n: Int, s: ParSet<Int>) -> Bool {\n  if (n > 0) { return deep(n - 1, s); }\n"
             "  s.walk(fn(x: Int) -> Bool { s.walk(fn(y: Int) -> Bool { return false; }); return false; });\n  return true;\n}\n"
             "let s: ParSet<Int> = par_set();\ns.add(1);\nprint(deep(197, s));\n",
             "true\n");
}

TEST(cov_b_engine, actors_supervisors_and_qubits_in_functions) {
  expect_out("actor A [on_failure: escalate] {\n on Hi() { print(1); } }\nA(\"x\") ! Hi();\n", "1\n");
  expect_out("actor Boss {\n on failure(child, error) { return \"escalate\"; }\n on Go() { }\n}\n"
             "actor W [supervisor: Boss(\"b\")] {\n on Go() { assert(false, \"no\"); }\n}\nW(\"w\") ! Go();\nprint(1);\n",
             "1\n");
  expect_out("def f() with quantum_stochastic { let q = qubit(); h q; let r = q; let m = measure r; print(len(str(m))); }\nf();\n", "1\n");
  expect_out("space S { dim: 2 }\ninsert(S, \"a\", [1.0, 0.0]);\ninsert(S, \"b\", [0.0, 1.0]);\n"
             "let q: List<Vec> = [[1.0, 0.0], [0.0, 1.0]];\nlet all = nearest_all(S, q, 1);\nprint(all[0][0].name, all[1][0].name);\n",
             "a b\n");
}

TEST(cov_b_engine, saving_and_loading_a_space_with_a_removal) {
  const std::string path = (std::filesystem::temp_directory_path() / "cov_b_remove_save_load.space").string();
  expect_out("space S { dim: 2 }\nspace T { dim: 2 }\ndef main() -> Result<Unit, String> with io, actor_io, approx_route {\n"
             "  insert(S, \"a\", [1.0, 0.0]);\n  insert(S, \"b\", [0.0, 1.0]);\n  let p = \"" + path + "\";\n  print(try save(S, p) > 0);\n"
             "  remove(S, \"a\");\n  print(try save(S, p) > 0);\n  print(try load(T, p), size(T));\n  print(load(T, p));\n  return remove_file(p);\n}\n",
             "true\ntrue\n1 1\nErr(`load` needs an empty space: `T` holds 1 entries)\n");
  expect_out("space S { dim: 2 }\ndef main() with io, actor_io { insert(S, \"a\", [1.0, 0.0]);\n print(save(S, \"/no/such/dir/x.space\")); }\n",
             "Err(cannot create /no/such/dir/x.space.part: No such file or directory)\n");
}

namespace {

/// Copies the space file `from` to `to` record by record, the checksums made anew: with
/// the field's omega0 made negative, or with the first record of names written twice.
void copy_space_file(const std::string& from, const std::string& to, bool bad_field, bool names_twice) {
  spacefile::Reader in;
  std::string why;
  if (!in.open(from, why)) throw std::runtime_error(why);
  spacefile::Writer out;
  if (!out.open(to, true)) throw std::runtime_error(out.why());
  std::uint8_t type = 0;
  std::vector<std::uint8_t> payload;
  bool doubled = false;
  while (in.next(type, payload) == spacefile::Reader::Next::Record) {
    spacefile::Out record;
    std::size_t at = 0;
    if (bad_field && type == spacefile::kField) {
      record.f64(-1.0);
      at = 8;
    }
    for (; at < payload.size(); ++at) record.u8(payload[at]);
    (void)out.record(type, record);
    if (names_twice && type == spacefile::kNames && !doubled) {
      (void)out.record(type, record);
      doubled = true;
    }
  }
  if (!out.close(false)) throw std::runtime_error(out.why());
}

}  // namespace

TEST(cov_b_engine, a_saved_space_that_does_not_fit) {
  const std::string saved = (std::filesystem::temp_directory_path() / "cov_b_fit.space").string();
  const std::string tampered = saved + ".bad";
  expect_out("space S { dim: 2 }\ndef main() with io, actor_io {\n"
             "  insert(S, \"a\", [1.0, 0.0]);\n  insert(S, \"b\", [0.0, 1.0]);\n  print(is_ok(save(S, \"" + saved + "\")));\n}\n",
             "true\n");
  const std::string load = "space T { dim: 2 }\ndef main() with io, actor_io, approx_route {\n  print(load(T, \"" + tampered + "\"));\n}\n";
  copy_space_file(saved, tampered, true, false);
  const Outcome field = run(load);
  CHECK_MSG(field.text().find("the saved field does not fit: omega0 and zoom must be positive") != std::string::npos, field.text() << field.errors());
  copy_space_file(saved, tampered, false, true);
  const Outcome names = run(load);
  CHECK_MSG(names.text().find("does not fit: a name or a label used twice") != std::string::npos, names.text() << names.errors());
  std::filesystem::remove(saved);
  std::filesystem::remove(tampered);
}

TEST(cov_b_engine, a_space_saved_into_bytes_loads_from_them) {
  const std::string path = (std::filesystem::temp_directory_path() / "cov_b_bytes.space").string();
  // The same space gives the same bytes; another space loads them and saves the same bytes;
  // the bytes are a space file, and a space file's bytes load.
  expect_out("space S { dim: 2 }\nspace T { dim: 2 }\nspace U { dim: 2 }\nspace V { dim: 2 }\n"
             "def main() -> Result<Unit, String> with io, actor_io, approx_route {\n"
             "  insert(S, \"a\", [1.0, 0.0]);\n  insert(S, \"b\", [0.0, 1.0]);\n  remove(S, \"b\");\n  insert(S, \"c\", [0.6, 0.8]);\n"
             "  let b = save_bytes(S);\n  print(len(b) > 0, save_bytes(S) == b);\n"
             "  print(try load_bytes(T, b), size(T), nearest(T, [0.0, 1.0], 1)[0].name, save_bytes(T) == b);\n"
             "  print(load_bytes(T, b));\n"
             "  let p = \"" + path + "\";\n  let out = try create(p);\n  try write(out, b);\n  try close(out);\n"
             "  print(try load(U, p), size(U));\n  print(try save(U, p) > 0);\n"
             "  let f = try open(p);\n  let data = try read(f, 1 << 20);\n  try close(f);\n  print(try load_bytes(V, data), size(V));\n"
             "  return remove_file(p);\n}\n",
             "true true\n2 2 c true\nErr(`load` needs an empty space: `T` holds 2 entries)\n2 2\ntrue\n2 2\n");
}

TEST(cov_b_engine, bytes_that_are_not_a_whole_saved_space_do_not_load) {
  expect_out("space S { dim: 2 }\nspace T { dim: 2 }\n"
             "def main() with io, actor_io, approx_route {\n"
             "  let none: List<U8> = [];\n  print(load_bytes(T, none));\n"
             "  let v2: List<U8> = [67, 70, 83, 80, 65, 67, 69, 0, 2, 0, 0, 0, 0, 0, 0, 0];\n  print(load_bytes(T, v2));\n"
             "  let empty: List<U8> = [67, 70, 83, 80, 65, 67, 69, 0, 1, 0, 0, 0, 0, 0, 0, 0];\n  print(load_bytes(T, empty));\n"
             "  insert(S, \"a\", [1.0, 0.0]);\n  var b = save_bytes(S);\n"
             "  print(load_bytes(T, slice(b, 0, len(b) - 1)));\n"
             "  if (b[30] == 7) { b[30] = 8; } else { b[30] = 7; }\n  print(load_bytes(T, b));\n  print(size(T));\n}\n",
             "Err(the data is not a saved space)\n"
             "Err(the data is a saved space of version 2; this build reads version 1)\n"
             "Err(the data holds no complete save)\n"
             "Err(the data holds no complete save)\n"
             "Err(the data is damaged: the record at byte 16 does not match its checksum)\n"
             "0\n");
}

TEST(cov_b_engine, bytes_whose_names_do_not_fit_load_nothing) {
  // The bytes are a space file: written out, their names doubled, they are refused whole, and
  // the space loads the good bytes after.
  const std::string saved = (std::filesystem::temp_directory_path() / "cov_b_bytes_fit.space").string();
  const std::string tampered = saved + ".bad";
  expect_out("space S { dim: 2 }\ndef main() -> Result<Unit, String> with io, actor_io {\n"
             "  insert(S, \"a\", [1.0, 0.0]);\n  insert(S, \"b\", [0.0, 1.0]);\n  let out = try create(\"" + saved + "\");\n"
             "  try write(out, save_bytes(S));\n  return close(out);\n}\n",
             "");
  copy_space_file(saved, tampered, false, true);
  expect_out("space T { dim: 2 }\n"
             "def all(path: String) -> Result<Bytes, String> with io {\n  let f = try open(path);\n  let data = try read(f, 1 << 20);\n"
             "  try close(f);\n  return Ok(data);\n}\n"
             "def main() -> Result<Unit, String> with io, actor_io, approx_route {\n"
             "  print(load_bytes(T, try all(\"" + tampered + "\")));\n  print(size(T));\n"
             "  print(load_bytes(T, try all(\"" + saved + "\")));\n  print(size(T));\n  return Ok();\n}\n",
             "Err(the data does not fit: a name or a label used twice)\n0\nOk(2)\n2\n");
  std::filesystem::remove(saved);
  std::filesystem::remove(tampered);
}

TEST(cov_b_engine, a_save_to_a_file_after_a_save_into_bytes_is_whole) {
  // Without it the next save would append only what changed since the bytes, and the file
  // would lack what changed between the file's last save and the bytes.
  const std::string path = (std::filesystem::temp_directory_path() / "cov_b_bytes_then_file.space").string();
  expect_out("space S { dim: 2 }\nspace T { dim: 2 }\n"
             "def main() -> Result<Unit, String> with io, actor_io, approx_route {\n"
             "  let p = \"" + path + "\";\n"
             "  insert(S, \"a\", [1.0, 0.0]);\n  print(try save(S, p) > 0);\n"
             "  insert(S, \"b\", [0.0, 1.0]);\n  print(len(save_bytes(S)) > 0);\n"
             "  print(try save(S, p) > 0);\n  print(try load(T, p), size(T));\n  return remove_file(p);\n}\n",
             "true\ntrue\ntrue\n2 2\n");
}

TEST(cov_b_engine, a_renewed_space_is_as_declared) {
  // Emptied by removals and compact, the labels and the random state go on; renewed, the same
  // steps give the same bytes. An entity woken before is forgotten.
  expect_out("space S { dim: 2, seed: 3 }\n"
             "def build() -> Bytes with actor_io {\n  insert(S, \"a\", [1.0, 0.0]);\n  insert(S, \"b\", [0.0, 1.0]);\n"
             "  return save_bytes(S);\n}\n"
             "def main() with actor_io, approx_route {\n  let first = build();\n"
             "  let e = nearest(S, [1.0, 0.0], 1)[0].entity;\n  e ! Set(\"k\", 1);\n  print(await e ? Get(\"k\"));\n"
             "  remove(S, \"a\");\n  remove(S, \"b\");\n  compact(S);\n  print(size(S), build() == first);\n"
             "  renew(S);\n  print(size(S));\n  print(build() == first);\n  renew(S);\n  renew(S);\n  print(size(S));\n}\n",
             "1\n0 false\n0\ntrue\n0\n");
}

TEST(cov_b_engine, files_the_operating_system_refuses) {
  // A directory opens for reading and refuses to be read; /dev/full takes no bytes.
  expect_out(
      "def main() -> Result<Unit, String> with io {\n"
      "  let dir = try open(\"/tmp\");\n"
      "  print(is_err(read(dir, 16)), is_err(read_line(dir)));\n"
      "  let full = try open_append(\"/dev/full\");\n"
      "  print(is_ok(write(full, \"x\")), is_err(flush(full)));\n"
      "  var big = \"x\";\n"
      "  for i in 0 .. 17 {\n"
      "    big = big + big;\n"
      "  }\n"
      "  print(is_err(write(full, big)));\n"
      "  let ns: List<U8> = [104, 105, 10];\n"
      "  print(is_ok(write(stderr(), ns)));\n"
      "  return flush(stderr());\n"
      "}\n",
      "true true\ntrue true\ntrue\ntrue\n");
}

TEST(cov_b_engine, flushing_stdout_keeps_what_was_printed_and_written_in_order) {
  // A host that takes the lines (each write one of them) has nothing to hand over: flush answers ok, and what was
  // printed and written before it comes before what comes after.
  expect_out(
      "def main() -> Result<Unit, String> with io {\n"
      "  print(\"one\");\n"
      "  try write(stdout(), \"two\");\n"
      "  print(is_ok(flush(stdout())));\n"
      "  print(\"three\");\n"
      "  try write(stdout(), \"four\");\n"
      "  return flush(stdout());\n"
      "}\n",
      "one\ntwo\ntrue\nthree\nfour\n");
}

TEST(cov_b_engine, calls_through_a_function_value_nested_too_deep) {
  const std::string down = "def down(n: Int) -> Int {\n  let g: Fn(Int) -> Int = down;\n  if (n == 0) {\n    return 0;\n  }\n  return g(n - 1) + 1;\n}\n";
  expect_out(down + "print(down(150));\n", "150\n");
  expect_error(down + "print(down(400));\n", "E0900", 6, "calls are nested more than 200 deep");
}

TEST(cov_b_engine, a_restart_without_the_snapshot_forgets_the_stored_state) {
  // With a store, `restore: false` makes a restart begin from the initial state: the
  // stored snapshot is erased.
  const std::string dir = (std::filesystem::temp_directory_path() / "cov_b_erase_store").string();
  std::filesystem::remove_all(dir);
  expect_out("system { store: \"" + dir + "\" }\n"
             "actor C [restore: false] {\n  state n: Int = 0;\n"
             "  on Work(k: Int) -> Int {\n    assert(k >= 0, \"negative\");\n    n = n + k;\n    checkpoint();\n    return n;\n  }\n}\n"
             "let c = C(\"c\");\nprint(await c ? Work(5));\nc ! Work(-1);\nsettle();\nprint(await c ? Work(1));\n",
             "5\n1\n");
  std::filesystem::remove_all(dir);
}

TEST(cov_b_engine, a_stopped_actor_refuses_a_message) {
  expect_error("actor A [on_failure: stop] {\n  on Boom() {\n    fail(\"no\");\n  }\n  on M() { }\n}\n"
               "let a = A(\"a\");\na ! Boom();\nsettle();\na ! M();\n",
               "E0900", 10, "was not accepted");
}

TEST(cov_b_engine, declarations_the_runtime_refuses) {
  // An embedding nobody registered; a gate defined again in a later chunk; a log of
  // messages that cannot be written.
  const Outcome embedding = run("space S { dim: 2, embedding: nobody }\nprint(1);\n");
  CHECK_MSG(embedding.errors().find("no embedding named `nobody` is registered") != std::string::npos, embedding.errors());
  const Outcome gate = run_chunks({"gate g(a) {\n  h a;\n}\n", "gate g(a) {\n  x a;\n}\n"});
  CHECK_MSG(gate.errors().find("already defined") != std::string::npos, gate.errors());
  EngineOptions wal;
  wal.wal_path = "/dev/null/cov_b.wal";
  const Outcome log = run("print(1);\n", wal);
  CHECK_MSG(!log.ok, log.errors());
}

TEST(cov_b_engine, a_space_of_many_names_saves_them_in_parts) {
  // More than 4096 names: the record of names is written in more than one part.
  const std::string path = (std::filesystem::temp_directory_path() / "cov_b_many.space").string();
  expect_out("space S { dim: 2 }\nspace T { dim: 2 }\ndef main() with io, actor_io, approx_route {\n"
             "  for i in 0 .. 4100 {\n    insert(S, \"e\" + str(i), [1.0, float(i)]);\n  }\n"
             "  print(is_ok(save(S, \"" + path + "\")));\n  print(load(T, \"" + path + "\"), size(T));\n}\n",
             "true\nOk(4100) 4100\n");
  std::filesystem::remove(path);
}

TEST(cov_b_engine, keys_of_every_kind_keep_the_order_of_their_values) {
  // A parallel map orders its keys by bytes made from each value (par::order_key): a Bool, a
  // list of numbers (a shorter list first where it is the start of a longer), bytes, integers
  // of 128 bits signed and unsigned, and a point of unsigned words in Z order.
  expect_out(R"(struct At {
  x: U64,
  y: U64,
}

let flags: ParMap<Bool, String> = par_map();
flags.put(true, "yes");
flags.put(false, "no");
print(flags);

let lists: ParMap<List<Float>, Int> = par_map();
lists.put([1.0, 2.0], 1);
lists.put([1.0], 2);
lists.put([-0.5, 9.0], 3);
lists.put([], 4);
print(lists.keys_from([], 10));

let raw: ParMap<Bytes, Int> = par_map();
raw.put(bytes("b"), 1);
raw.put(bytes("ab"), 2);
raw.put(bytes("a"), 3);
print(raw.values_from(bytes(""), 10));

let wide: ParMap<I128, Int> = par_map();
wide.put(i128(-5), 1);
wide.put(i128(7), 2);
wide.put(i128(0), 3);
print(wide.values_from(i128(-100), 10));

let uwide: ParMap<U128, Int> = par_map();
uwide.put(u128(9), 1);
uwide.put(u128(1) << 100, 2);
uwide.put(u128(3), 3);
print(uwide.values_from(u128(0), 10));

let words: ParMap<U64, String> = par_map();
let by_point = words.index_z(fn(s) => At(u64(len(s)), u64(len(s)) * u64(2)));
words.put(u64(3), "ccc");
words.put(u64(1), "a");
words.put(u64(2), "bb");
by_point.within(At(u64(1), u64(0)), At(u64(2), u64(9)), fn(k, v) {
  print(k, v);
  return true;
});
print(by_point.keys_from(At(u64(2), u64(0)), 10));
)",
             R"(ParMap{false: no, true: yes}
[[], [-0.5, 9], [1], [1, 2]]
[3, 2, 1]
[1, 3, 2]
[3, 1, 2]
1 a
2 bb
[2, 3]
)");
}
