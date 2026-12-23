// The library's modules, one function at a time: each test imports a module the way a
// program does and compares what the interpreter prints. (That every module is in
// canonical form and checks alone is tested in test_engine.cpp; that a compiled program
// prints the same is tested by tests/native.sh on the programs of tests/native/.)
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "conforma/engine.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

/// Runs a program and gives back what it printed, a line each; a failure is reported
/// with its diagnostics.
std::vector<std::string> printed(const std::string& source) {
  SpinWord word;
  std::vector<std::string> lines;
  std::vector<Diagnostic> diagnostics;
  bool ok = false;
  {
    EngineOptions options;
    options.out = [&word, &lines](std::string_view line) {
      const SpinHold hold(word);
      lines.emplace_back(line);
    };
    Engine engine(std::move(options));
    ok = engine.run(source, diagnostics);
  }
  std::string errors;
  for (const Diagnostic& d : diagnostics) errors += d.code + " line " + std::to_string(d.span.line) + ": " + d.message + "\n";
  CHECK_MSG(ok, "the program failed:\n" << errors);
  return lines;
}

/// The lines a program printed against the lines it should print.
void expect_lines(const std::string& source, const std::vector<std::string>& want) {
  const std::vector<std::string> got = printed(source);
  CHECK_EQ(got.size(), want.size());
  for (std::size_t i = 0; i < got.size() && i < want.size(); ++i) CHECK_EQ(got[i], want[i]);
}

/// The first error the checker finds in a program: its code, or "" when it finds none.
std::string first_error(const std::string& source) {
  std::vector<Diagnostic> found;
  if (Engine::check(source, found)) return "";
  return found.empty() ? std::string("?") : found[0].code;
}

}  // namespace

// --- par_collect ----------------------------------------------------------------------------

TEST(library, par_collect_gives_what_collect_gives_in_the_order_of_the_items) {
  expect_lines(
      "import \"std:list\";\n"
      "struct P {\n  name: String,\n  n: Int,\n}\n"
      "def label(p: P) -> String {\n  return p.name + p.n.str();\n}\n"
      "let ps = [P(\"a\", 1), P(\"b\", 2), P(\"c\", 3)];\n"
      "let k = 10;\n"
      "print(par_collect(ps, label), par_collect(ps, fn(p) => p.n * k), collect(ps, fn(p) => p.n * k));\n"
      "print(par_collect(range(0, 5), fn(i) => i % 2 == 0), par_collect(par_collect(range(0, 4), fn(i) => range(0, i)), fn(r) => len(r)));\n"
      "let none: List<Int> = [];\n"
      "print(par_collect(none, fn(i) => i + 1));\n",
      {"[a1, b2, c3] [10, 20, 30] [10, 20, 30]", "[true, false, true, false, true] [0, 1, 2, 3]", "[]"});
}

TEST(library, par_collect_takes_a_function_that_gives_a_value_and_does_nothing_else) {
  const std::string head =
      "import \"std:list\";\n"
      "def shout(x: Int) -> Int {\n  print(x);\n  return x;\n}\n"
      "def twice(x: Int) -> Int {\n  return shout(x) * 2;\n}\n"
      "def stamp(x: Int) -> Int with io {\n  return x + clock_ns() * 0;\n}\n"
      "def flip(x: Int) -> Int {\n  let q = qubit();\n  h q;\n  return x;\n}\n"
      "def sq(x: Int) -> Int {\n  return x * x;\n}\n"
      "def each_way<T>(xs: List<T>, h: Fn(T) -> Int) -> List<Int> {\n  return par_collect(xs, h);\n}\n";
  const auto in_main = [&head](const std::string& body) {
    return head + "def main() {\n  let xs: List<Int> = [1, 2, 3];\n  var total = 0;\n" + body + "  print(total);\n}\n";
  };
  CHECK_EQ(first_error(in_main("  print(par_collect(xs, sq), par_collect(xs, fn(x) => sq(x) + total), each_way(xs, sq));\n")), std::string());
  // An effect; printing, here or in a function it calls; qubits; a function kept as a value,
  // handed in or called; a variable of the function around it changed.
  CHECK_EQ(first_error(head + "print(par_collect(range(1, 3), stamp));\n"), std::string("E0327"));
  CHECK_EQ(first_error(in_main("  print(par_collect(xs, shout));\n")), std::string("E0327"));
  CHECK_EQ(first_error(in_main("  print(par_collect(xs, twice));\n")), std::string("E0327"));
  CHECK_EQ(first_error(in_main("  print(par_collect(xs, fn(x) => twice(x) + 1));\n")), std::string("E0327"));
  CHECK_EQ(first_error(in_main("  print(each_way(xs, shout));\n")), std::string("E0327"));
  CHECK_EQ(first_error(in_main("  print(par_collect(xs, flip));\n")), std::string("E0327"));
  CHECK_EQ(first_error(in_main("  let g: Fn(Int) -> Int = sq;\n  print(par_collect(xs, g));\n")), std::string("E0327"));
  CHECK_EQ(first_error(in_main("  let g: Fn(Int) -> Int = sq;\n  print(par_collect(xs, fn(x) => g(x)));\n")), std::string("E0327"));
  CHECK_EQ(first_error(in_main("  let ys = par_collect(xs, fn(x: Int) -> Int {\n    total += x;\n    return x;\n  });\n  print(ys);\n")),
           std::string("E0327"));
  // The messages say what the function does, and where.
  std::vector<Diagnostic> found;
  (void)Engine::check(in_main("  print(par_collect(xs, fn(x) => twice(x) + 1));\n  let ys = par_collect(xs, fn(x: Int) -> Int {\n"
                              "    total += x;\n    return x;\n  });\n  print(ys);\n  print(par_collect(xs, flip));\n"),
                      found);
  std::string messages;
  for (const Diagnostic& d : found) messages += d.message + "\n";
  CHECK_MSG(messages.find("`par_collect` calls the function handed to it on several threads at once: the `fn` handed to it prints "
                          "(in `shout`, which it calls)") != std::string::npos,
            messages);
  CHECK_MSG(messages.find("the `fn` handed to it changes `total`, a variable of the function around it") != std::string::npos, messages);
  CHECK_MSG(messages.find("`flip` uses qubits") != std::string::npos, messages);
}

// --- std:map --------------------------------------------------------------------------------

// --- par_fold, par_for and the forms over a range -------------------------------------------

TEST(library, par_fold_folds_parts_decided_by_the_number_of_items_and_joins_them_in_order) {
  expect_lines(
      "import \"std:list\";\n"
      "let xs: List<Int> = [1, 2, 3, 4];\n"
      "print(par_fold(xs, 0, fn(a, x) => a + x, fn(a, b) => a + b), par_fold(xs, 10, fn(a, x) => a * x, fn(a, b) => a * b));\n"
      // Up to 1024 items make one part: `combine` is never called, and the value is fold's.
      "print(par_fold(range(0, 1024), \"\", fn(s, i) => s + \".\", fn(a, b) => a + \"|\" + b) == fold(range(0, 1024), \"\", fn(s, i) => s + \".\"));\n"
      // 3000 items: parts of 1024, 1024 and 952, joined first to last.
      "let marks = par_fold(range(0, 3000), \"\", fn(s, i) => s + \".\", fn(a, b) => a + \"|\" + b);\n"
      "print(len(marks), slice(marks, 1022, 1027), slice(marks, 2047, 2052));\n"
      // 2,000,000 items: at most 1024 parts, of 1954 items, the last one shorter.
      "print(par_fold(range(0, 2000000), 0, fn(c, i) => c, fn(a, b) => a + 1), par_fold(range(0, 2000000), 0, fn(c, i) => c + 1, fn(a, b) => a + b));\n"
      // An empty list, an empty range and a range that runs backwards give `init`.
      "let none: List<Int> = [];\n"
      "print(par_fold(none, 7, fn(a, x) => a + x, fn(a, b) => a + b), par_fold(range(4, 4), 7, fn(a, i) => a + i, fn(a, b) => a + b),"
      " par_fold(range(9, 2), 7, fn(a, i) => a + i, fn(a, b) => a + b));\n"
      "print(par_fold(range(-3, 3), 0, fn(a, i) => a * 10 + i + 4, fn(a, b) => a + b));\n",
      {"10 240", "true", "3002 ..|.. ..|..", "1023 2000000", "7 7 7", "123456"});
}

TEST(library, par_for_and_par_collect_over_a_range_count_in_atomics) {
  expect_lines(
      "import \"std:list\";\n"
      "let hits = atomic(0);\n"
      "par_for(range(0, 100), fn(i: Int) {\n  if (i % 4 == 0) {\n    hits.fetch_add(i);\n  }\n});\n"
      "let names = [\"a\", \"bb\", \"ccc\"];\n"
      "let length = atomic(0);\n"
      "par_for(names, fn(s) => length.fetch_add(len(s)));\n"
      "let calls = atomic(u64(0));\n"
      "print(hits.load(), length.load(), par_collect(range(2, 6), fn(i) => i * i + int(calls.fetch_add(1)) * 0), calls.load());\n",
      {"1200 6 [4, 9, 16, 25] 4"});
}

TEST(library, a_range_handed_to_a_par_function_makes_no_list) {
  SpinWord word;
  std::vector<std::string> lines;
  EngineOptions options;
  options.out = [&word, &lines](std::string_view line) {
    const SpinHold hold(word);
    lines.emplace_back(line);
  };
  Engine engine(std::move(options));
  std::vector<Diagnostic> diagnostics;
  CHECK(engine.run("import \"std:list\";\n"
                   "let n = 3000;\n"
                   "let hits = atomic(0);\n"
                   "par_for(range(0, n), fn(i) => hits.fetch_add(1));\n"
                   "print(par_fold(range(0, n), 0, fn(a, i) => a + i, fn(a, b) => a + b), len(par_collect(range(0, n), fn(i) => i)), hits.load());\n",
                   diagnostics));
  CHECK_EQ(lines.size(), std::size_t{1});
  if (!lines.empty()) CHECK_EQ(lines[0], std::string("4498500 3000 3000"));
  // The calls are those of the forms over a range, and `range` itself is never called.
  const std::string ir = engine.ir();
  CHECK_MSG(ir.find("callfn \"par_fold_range<") != std::string::npos && ir.find("callfn \"par_collect_range<") != std::string::npos &&
                ir.find("callfn \"par_for_range<") != std::string::npos,
            ir);
  CHECK_MSG(ir.find("callfn \"range\"") == std::string::npos, ir);
}

TEST(library, par_fold_and_par_for_take_functions_that_do_nothing_else) {
  const std::string head =
      "import \"std:list\";\n"
      "def shout(a: Int, x: Int) -> Int {\n  print(x);\n  return a + x;\n}\n"
      "def add(a: Int, b: Int) -> Int {\n  return a + b;\n}\n";
  const auto in_main = [&head](const std::string& body) {
    return head + "def main() {\n  let xs: List<Int> = [1, 2, 3];\n  var total = 0;\n" + body + "  print(total);\n}\n";
  };
  CHECK_EQ(first_error(in_main("  print(par_fold(xs, total, add, add), par_fold(range(0, 3), 0, fn(a, i) => a + i + total, add));\n")),
           std::string());
  CHECK_EQ(first_error(in_main("  print(par_fold(xs, 0, shout, add));\n")), std::string("E0327"));
  CHECK_EQ(first_error(in_main("  print(par_fold(range(0, 3), 0, add, shout));\n")), std::string("E0327"));
  CHECK_EQ(first_error(in_main("  par_for(xs, fn(x: Int) {\n    total += x;\n  });\n")), std::string("E0327"));
  CHECK_EQ(first_error(in_main("  par_for(range(0, 3), fn(i: Int) {\n    total += i;\n  });\n")), std::string("E0327"));
  CHECK_EQ(first_error(in_main("  par_for(range(0, 3), fn(i) => print(i));\n")), std::string("E0327"));
  // The message names the function as it was written, and says what to do instead.
  std::vector<Diagnostic> found;
  (void)Engine::check(in_main("  par_for(range(0, 3), fn(i: Int) {\n    total += i;\n  });\n"), found);
  std::string messages;
  for (const Diagnostic& d : found) messages += d.message + " / " + d.hint + "\n";
  CHECK_MSG(messages.find("`par_for` calls the function handed to it on several threads at once: the `fn` handed to it changes `total`") !=
                std::string::npos,
            messages);
  CHECK_MSG(messages.find("`n.fetch_add(1)`") != std::string::npos, messages);
}

// --- Atomic<Int> and Atomic<U64> ------------------------------------------------------------

TEST(library, an_atomic_is_one_integer_shared_by_its_copies) {
  expect_lines(
      "struct Tally {\n  name: String,\n  count: Atomic<Int>,\n}\n"
      "def bump(t: Tally, by: Int) -> Int {\n  return t.count.fetch_add(by);\n}\n"
      "let a = atomic(5);\n"
      "let b = a;\n"
      "print(b.fetch_add(2), a.load(), a.fetch_sub(10), b.load(), a.exchange(4), b.load());\n"
      "print(a.compare_exchange(3, 9), a.load(), a.compare_exchange(4, 9), a.load(), a, str(b));\n"
      "a.store(-1);\n"
      "let t = Tally(\"t\", a);\n"
      "print(bump(t, 3), b.load(), t.count);\n"
      "let u = atomic(u64(1));\n"
      "print(u.fetch_sub(2), u.load(), u.fetch_add(1), u.load());\n"
      "let cells: List<Atomic<Int>> = [atomic(0), atomic(0)];\n"
      "for i in 0 .. 5 {\n  cells[i % 2].fetch_add(i);\n}\n"
      "print(cells[0].load(), cells[1].load());\n",
      {"5 7 7 -3 -3 4", "4 4 4 9 Atomic(9) Atomic(9)", "-1 2 Atomic(2)", "1 18446744073709551615 18446744073709551615 0", "6 4"});
}

TEST(library, an_atomic_is_checked_where_it_is_made_used_kept_and_compared) {
  CHECK_EQ(first_error("let a = atomic(0);\nprint(a.fetch_add(1), a.load(), a.compare_exchange(1, 2));\n"), std::string());
  CHECK_EQ(first_error("let a = atomic(u64(0));\na.store(7);\nprint(a.exchange(3));\n"), std::string());
  CHECK_EQ(first_error("let a = atomic(1.5);\n"), std::string("E0302"));
  CHECK_EQ(first_error("let a = atomic(u8(1));\n"), std::string("E0302"));
  CHECK_EQ(first_error("let a: Atomic<Float> = atomic(0);\n"), std::string("E0302"));
  CHECK_EQ(first_error("let a: Atomic<U64> = atomic(0);\n"), std::string("E0302"));
  CHECK_EQ(first_error("let n = 3;\nprint(n.fetch_add(1));\n"), std::string("E0302"));
  CHECK_EQ(first_error("let a = atomic(0);\nprint(a.fetch_add(1.5));\n"), std::string("E0302"));
  CHECK_EQ(first_error("let a = atomic(0);\nprint(a.compare_exchange(1));\n"), std::string("E0303"));
  CHECK_EQ(first_error("let a = atomic(0);\nlet b = atomic(0);\nprint(a == b);\n"), std::string("E0302"));
  CHECK_EQ(first_error("let m: Map<Atomic<Int>, Int> = map();\n"), std::string("E0302"));
  CHECK_EQ(first_error("let a = atomic(0);\nprint(pack(a));\n"), std::string("E0302"));
  // An actor's state is written to snapshots: no Atomic in it. A message may carry one.
  CHECK_EQ(first_error("actor Keeper {\n  state cell: Atomic<Int> = atomic(0);\n}\n"), std::string("E0704"));
  CHECK_EQ(first_error("actor Adder {\n  on Add(cell: Atomic<Int>, n: Int) -> Int {\n    return cell.fetch_add(n);\n  }\n}\n"
                       "let c = atomic(0);\nprint(await Adder(\"a\") ? Add(c, 2), c.load());\n"),
           std::string());
}

// --- ParMap, ParSet and ParIndex -----------------------------------------------------------

TEST(library, a_par_map_puts_gets_removes_and_walks_its_keys_in_order_both_ways) {
  // Copies share the map. A walk stops where its function gives false; `walk_from`,
  // `walk_back_from`, `walk_between` and `walk_back_between` take their ends inclusively.
  expect_lines(
      "let m: ParMap<Int, String> = par_map();\n"
      "let n = m;\n"
      "print(m.put(3, \"c\"), m.put(1, \"a\"), n.put(2, \"b\"), m.put(3, \"C\"), m.put_new(1, \"x\"), m.put_new(4, \"d\"));\n"
      "print(m, n.size(), m.get(3), m.get(9), m.has(2), m.first(), m.last(), m.first_key(), m.last_key());\n"
      "print(m.keys_from(2, 10), m.values_from(0, 2), m.keys_from(5, 3), m.keys_from(0, 0));\n"
      "m.walk_from(2, fn(k, v) {\n"
      "  print(\"from\", k, v);\n"
      "  return k < 3;\n"
      "});\n"
      "m.walk_back_from(3, fn(k, v) {\n"
      "  print(\"back from\", k, v);\n"
      "  return true;\n"
      "});\n"
      "m.walk_between(2, 3, fn(k, v) {\n"
      "  print(\"between\", k, v);\n"
      "  return true;\n"
      "});\n"
      "m.walk_back_between(1, 3, fn(k, v) {\n"
      "  print(\"back between\", k, v);\n"
      "  return k > 2;\n"
      "});\n"
      "let count = atomic(0);\n"
      "m.walk(fn(k, v) => count.fetch_add(k) < 100);\n"
      "m.walk_back(fn(k, v) => count.fetch_add(10 * k) < 0);\n"
      "print(count.load(), m.remove(2), m.remove(2), m.pop_first(), m.pop_last(), m, str(n));\n"
      "let e: ParMap<String, Int> = par_map();\n"
      "print(e.first(), e.pop_last(), e.last_key(), e.size(), e.keys_from(\"\", 3), e);\n",
      {"None None None Some(c) false true",
       "ParMap{1: a, 2: b, 3: C, 4: d} 4 Some(C) None true Some(a) Some(d) Some(1) Some(4)",
       "[2, 3, 4] [a, b] [] []",
       "from 2 b",
       "from 3 C",
       "back from 3 C",
       "back from 2 b",
       "back from 1 a",
       "between 2 b",
       "between 3 C",
       "back between 3 C",
       "back between 2 b",
       "50 Some(b) None Some(a) Some(d) ParMap{3: C} ParMap{3: C}",
       "None None None 0 [] ParMap{}"});
}

TEST(library, the_keys_of_a_par_set_are_ordered_by_their_values) {
  // Numbers by value (a Float -0 is 0), texts byte by byte, lists item by item, a struct
  // field by field, an enum (Option and Result too) by its variant and then what it holds.
  expect_lines(
      "enum Shape {\n"
      "  Dot,\n"
      "  Line(Int),\n"
      "  Box(Int, Int),\n"
      "}\n"
      "struct Name {\n"
      "  last: String,\n"
      "  first: String,\n"
      "}\n"
      "let shapes: ParSet<Shape> = par_set();\n"
      "print(shapes.add(Box(1, 2)), shapes.add(Dot), shapes.add(Line(5)), shapes.add(Line(-3)), shapes.add(Box(1, 1)), shapes.add(Dot));\n"
      "print(shapes);\n"
      "let fs: ParSet<Float> = par_set();\n"
      "print(fs.add(-1.5), fs.add(0.0), fs.add(-0.0), fs.add(2.0), fs.add(-10.0), fs.add(1e300), fs);\n"
      "let ws: ParSet<String> = par_set();\n"
      "print(ws.add(\"b\"), ws.add(\"a\"), ws.add(\"ab\"), ws.add(\"\"), ws.add(\"a\"), ws);\n"
      "let os: ParSet<Option<Int>> = par_set();\n"
      "print(os.add(Some(3)), os.add(None), os.add(Some(-5)), os);\n"
      "let ls: ParSet<List<Int>> = par_set();\n"
      "print(ls.add([1]), ls.add([1, 2]), ls.add([]), ls.add([0, 5]), ls);\n"
      "let us: ParSet<U8> = par_set();\n"
      "print(us.add(u8(200)), us.add(u8(3)), us.add(u8(255)), us);\n"
      "let big: ParSet<U64> = par_set();\n"
      "let top: U64 = 18446744073709551615;\n"
      "let half: U64 = 9223372036854775808;\n"
      "print(big.add(top), big.add(u64(0)), big.add(half), big);\n"
      "let names: ParSet<Name> = par_set();\n"
      "print(names.add(Name(\"Lee\", \"Bo\")), names.add(Name(\"Ash\", \"Cy\")), names.add(Name(\"Lee\", \"Al\")), names);\n"
      "let rs: ParSet<Result<Unit, String>> = par_set();\n"
      "print(rs.add(Err(\"x\")), rs.add(Ok()), rs.add(Err(\"a\")), rs);\n",
      {"true true true true true false",
       "ParSet{Dot, Line(-3), Line(5), Box(1, 1), Box(1, 2)}",
       "true true false true true true ParSet{-10, -1.5, 0, 2, 1e+300}",
       "true true true true false ParSet{, a, ab, b}",
       "true true true ParSet{None, Some(-5), Some(3)}",
       "true true true true ParSet{[], [0, 5], [1], [1, 2]}",
       "true true true ParSet{3, 200, 255}",
       "true true true ParSet{0, 9223372036854775808, 18446744073709551615}",
       "true true true ParSet{Name(last: Ash, first: Cy), Name(last: Lee, first: Al), Name(last: Lee, first: Bo)}",
       "true true true ParSet{Ok, Err(a), Err(x)}"});
}

TEST(library, the_indexes_of_a_par_set_or_a_par_map_order_its_entries_other_ways) {
  // An entry is in every index at once; popping it from one takes it out of all of them.
  // A map is reached from its values by an index on them; `within` finds the points in a
  // box in Z order (and the keys between two numbers of an ordinary index).
  expect_lines(
      "struct Person {\n"
      "  name: String,\n"
      "  age: Int,\n"
      "  x: Float,\n"
      "  y: Float,\n"
      "}\n"
      "struct At {\n"
      "  x: Float,\n"
      "  y: Float,\n"
      "}\n"
      "struct Cell {\n"
      "  x: Int,\n"
      "  y: Int,\n"
      "  z: Int,\n"
      "}\n"
      "let people: ParSet<Person> = par_set();\n"
      "let by_age = people.index(fn(p) => p.age);\n"
      "let near = people.index_z(fn(p) => At(p.x, p.y));\n"
      "for i in 0 .. 12 {\n"
      "  people.add(Person(\"p\" + str(i), 30 + i % 3, float(i % 4), float(i / 4)));\n"
      "}\n"
      "print(people.size(), by_age.first(), by_age.last_key(), by_age.keys_from(31, 3));\n"
      "near.within(At(1.0, 1.0), At(2.0, 2.0), fn(p) {\n"
      "  print(\"box\", p.name, p.x, p.y);\n"
      "  return true;\n"
      "});\n"
      "by_age.walk_between(31, 31, fn(p) {\n"
      "  print(\"31\", p.name);\n"
      "  return p.name != \"p4\";\n"
      "});\n"
      "print(by_age.pop_last(), near.pop_first(), people.size(), people.has(Person(\"p0\", 30, 0.0, 0.0)), by_age.get(32));\n"
      "let ages: ParMap<String, Int> = par_map();\n"
      "let by_value = ages.index(fn(a) => a);\n"
      "print(ages.put(\"ann\", 31), ages.put(\"bob\", 25), ages.put(\"cy\", 31), ages.put(\"ann\", 20));\n"
      "print(by_value, by_value.first_key(), by_value.get(31), by_value.pop_first(), ages.get(\"ann\"), ages);\n"
      "let cells: ParMap<Cell, String> = par_map();\n"
      "let grid = cells.index_z(fn(v) => Cell(len(v), 0, 0));\n"
      "print(grid, grid.size(), cells.put(Cell(1, 2, 3), \"abc\"), grid);\n"
      "let pts: ParSet<Cell> = par_set();\n"
      "let z = pts.index_z(fn(c) => c);\n"
      "for i in 0 .. 64 {\n"
      "  pts.add(Cell(i % 4, i / 4 % 4, i / 16));\n"
      "}\n"
      "let found = atomic(0);\n"
      "z.within(Cell(1, 1, 1), Cell(2, 3, 2), fn(c) => found.fetch_add(1) >= 0);\n"
      "print(found.load(), z.first(), z.last(), z.keys_from(Cell(3, 3, 3), 2));\n"
      "let line: ParSet<Int> = par_set();\n"
      "for i in 0 .. 20 {\n"
      "  line.add(i * 7 % 20 - 10);\n"
      "}\n"
      "line.within(-2, 3, fn(i) {\n"
      "  print(\"in\", i);\n"
      "  return i < 1;\n"
      "});\n",
      {"12 Some(Person(name: p0, age: 30, x: 0, y: 0)) Some(Person(name: p11, age: 32, x: 3, y: 2)) [Person(name: p1, age: 31, x: 1, y: 0), Person(name: p4, age: 31, x: 0, y: 1), Person(name: p7, age: 31, x: 3, y: 1)]",
       "box p5 1 1",
       "box p9 1 2",
       "box p6 2 1",
       "box p10 2 2",
       "31 p1",
       "31 p4",
       "Some(Person(name: p11, age: 32, x: 3, y: 2)) Some(Person(name: p0, age: 30, x: 0, y: 0)) 10 false Some(Person(name: p2, age: 32, x: 2, y: 0))",
       "None None None Some(31)",
       "ParIndex{bob: 25, cy: 31} Some(ann) Some(31) Some(20) None ParMap{bob: 25, cy: 31}",
       "ParIndex{Cell(x: 1, y: 2, z: 3): abc} 0 None ParIndex{Cell(x: 1, y: 2, z: 3): abc}",
       "12 Some(Cell(x: 0, y: 0, z: 0)) Some(Cell(x: 3, y: 3, z: 3)) [Cell(x: 3, y: 3, z: 3)]",
       "in -2",
       "in -1",
       "in 0",
       "in 1"});
}

TEST(library, the_calls_of_par_for_put_add_and_pop_in_one_par_map) {
  // The interpreter makes the calls one after another; a compiled program shares them out
  // among four threads (tests/native/par_map.conforma), and par.four_threads_... runs the
  // store itself on four. 400 puts of one key: one finds no value, and each value but the
  // last one is given back by exactly one put (0 + 1 + ... + 399 = 79800). 1000 adds of 10
  // values: 10 are new. 20 pops of 10 entries: 10 find one.
  expect_lines(
      "import \"std:list\";\n"
      "system {\n"
      "  threads: 4,\n"
      "}\n"
      "let m: ParMap<Int, Int> = par_map();\n"
      "let by_value = m.index(fn(v) => -v);\n"
      "par_for(range(0, 2000), fn(i) => m.put(i, i * 2));\n"
      "let total = atomic(0);\n"
      "m.walk(fn(k, v) => total.fetch_add(v) >= 0);\n"
      "print(m.size(), total.load(), by_value.first(), m.last());\n"
      "let one: ParMap<Int, Int> = par_map();\n"
      "let none = atomic(0);\n"
      "let returned = atomic(0);\n"
      "par_for(range(0, 400), fn(i) {\n"
      "  let was = one.put(7, i);\n"
      "  if (is_none(was)) {\n"
      "    none.fetch_add(1);\n"
      "  }\n"
      "  returned.fetch_add(unwrap_or(was, 0));\n"
      "});\n"
      "print(one.size(), none.load(), returned.load() + unwrap(one.get(7)));\n"
      "let s: ParSet<Int> = par_set();\n"
      "let won = atomic(0);\n"
      "par_for(range(0, 1000), fn(i) {\n"
      "  if (s.add(i % 10)) {\n"
      "    won.fetch_add(1);\n"
      "  }\n"
      "});\n"
      "let popped = atomic(0);\n"
      "par_for(range(0, 20), fn(i) {\n"
      "  if (is_some(s.pop_first())) {\n"
      "    popped.fetch_add(1);\n"
      "  }\n"
      "});\n"
      "print(won.load(), popped.load(), s.size());\n",
      {"2000 3998000 Some(3998) Some(3998)",
       "1 1 79800",
       "10 10 0"});
}

TEST(library, a_par_map_is_checked_where_it_is_made_used_kept_and_compared) {
  CHECK_EQ(first_error(
      "let m = par_map();\n"),
           std::string("E0312"));
  CHECK_EQ(first_error(
      "let m: ParMap<Int> = par_map();\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let s: ParSet<Atomic<Int>> = par_set();\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let m: ParMap<Map<Int, Int>, Int> = par_map();\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let a: ParSet<Int> = par_set();\n"
      "let b = a;\n"
      "print(a == b);\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let k: Map<ParSet<Int>, Int> = map();\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let a: ParSet<Int> = par_set();\n"
      "print(pack(a));\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let m: ParMap<Int, Int> = par_map();\n"
      "print(m.put(1));\n"),
           std::string("E0303"));
  CHECK_EQ(first_error(
      "let m: ParMap<Int, Int> = par_map();\n"
      "print(m.put(\"a\", 1));\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let m: ParMap<Int, Int> = par_map();\n"
      "print(m.get(\"x\"));\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let m: ParMap<Int, Int> = par_map();\n"
      "print(m.keys_from(0, 1.5));\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let s: ParSet<Int> = par_set();\n"
      "print(s.put(1, 2));\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let m: ParMap<Int, Int> = par_map();\n"
      "print(m.add(1));\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let m: ParMap<Int, Int> = par_map();\n"
      "let ix = m.index(fn(v) => v);\n"
      "print(ix.put(1, 2));\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let m: ParMap<Int, Int> = par_map();\n"
      "let ix = m.index(fn(v) => v);\n"
      "print(ix.remove(1));\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let m: ParMap<Int, Int> = par_map();\n"
      "let ix = m.index(fn(v) => v);\n"
      "let iy = ix.index(fn(v) => v);\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let m: ParMap<Int, Int> = par_map();\n"
      "m.walk(fn(k) => true);\n"),
           std::string("E0303"));
  CHECK_EQ(first_error(
      "let m: ParMap<Int, Int> = par_map();\n"
      "let ix = m.index(fn(v) => print(v));\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let m: ParMap<Int, String> = par_map();\n"
      "let ix = m.index_z(fn(v) => v);\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let m: ParMap<String, Int> = par_map();\n"
      "m.within(\"a\", \"b\", fn(k, v) => true);\n"),
           std::string("E0302"));
  CHECK_EQ(first_error(
      "let m: ParMap<Int, Int> = par_map();\n"
      "let ix: ParIndex<Int, Int, Int> = m.index(fn(v) => v * 2);\n"
      "let iy: ParIndex<String, Int> = m.index(fn(v) => str(v));\n"),
           std::string("E0302"));
  // The key function of an index is called by the thread that puts a value: it does nothing else.
  CHECK_EQ(first_error(
      "def shout(v: Int) -> Int with io {\n"
      "  print(v);\n"
      "  return v;\n"
      "}\n"
      "let m: ParMap<Int, Int> = par_map();\n"
      "let ix = m.index(shout);\n"),
           std::string("E0327"));
  // A walk's function is kept: it changes no variable of the function around it.
  CHECK_EQ(first_error(
      "def main() {\n"
      "  let m: ParMap<Int, Int> = par_map();\n"
      "  var total = 0;\n"
      "  m.walk(fn(k, v) {\n"
      "    total += v;\n"
      "    return true;\n"
      "  });\n"
      "  print(total);\n"
      "}\n"),
           std::string("E0325"));
  // An actor's state is written to snapshots: no ParMap in it. A message may carry one.
  CHECK_EQ(first_error(
      "actor Keeper {\n"
      "  state m: ParMap<Int, Int> = par_map();\n"
      "}\n"),
           std::string("E0704"));
  CHECK_EQ(first_error(
      "actor Filler {\n"
      "  on Fill(m: ParMap<Int, Int>, n: Int) -> Int {\n"
      "    m.put(n, n * n);\n"
      "    return m.size();\n"
      "  }\n"
      "}\n"
      "let m: ParMap<Int, Int> = par_map();\n"
      "print(await Filler(\"a\") ? Fill(m, 3), await Filler(\"b\") ? Fill(m, 4), m);\n"),
           std::string(""));
  expect_lines(
      "actor Filler {\n"
      "  on Fill(m: ParMap<Int, Int>, n: Int) -> Int {\n"
      "    m.put(n, n * n);\n"
      "    return m.size();\n"
      "  }\n"
      "}\n"
      "let m: ParMap<Int, Int> = par_map();\n"
      "print(await Filler(\"a\") ? Fill(m, 3), await Filler(\"b\") ? Fill(m, 4), m);\n",
      {"1 2 ParMap{3: 9, 4: 16}"});
}

TEST(library, an_index_is_made_before_the_first_value_goes_in) {
  std::vector<Diagnostic> diagnostics;
  Engine engine;
  CHECK(!engine.run(
      "let m: ParMap<Int, Int> = par_map();\n"
      "m.put(1, 1);\n"
      "let ix = m.index(fn(v) => v);\n"
      "print(ix);\n",
      diagnostics));
  CHECK_EQ(diagnostics.size(), std::size_t{1});
  if (!diagnostics.empty()) {
    CHECK_EQ(diagnostics[0].code, std::string("E0900"));
    CHECK_EQ(diagnostics[0].span.line, 3);
    CHECK_EQ(diagnostics[0].message, std::string("an index is made before the first value goes in: make it right after the map or set"));
  }
}

TEST(library, a_map_is_read_entry_by_entry) {
  expect_lines(
      "import \"std:map\";\n"
      "var ages: Map<String, Int> = map();\n"
      "ages[\"ada\"] = 36;\nages[\"bo\"] = 7;\nages[\"cy\"] = 50;\n"
      "print(get_or(ages, \"bo\", -1), get_or(ages, \"zed\", -1), ages.get_or(\"ada\", 0));\n"
      "var seen: List<String> = [];\n"
      "ages.each_entry(fn(k, v) {\n  seen.append(k + \"=\" + v.str());\n});\n"
      "print(seen, fold_entries(ages, 0, fn(sum, k, v) => sum + v + len(k)));\n"
      "print(any_entry(ages, fn(k, v) => v > 40), any_entry(ages, fn(k, v) => v > 60), all_entries(ages, fn(k, v) => v > 6),\n"
      "      all_entries(ages, fn(k, v) => v > 7), count_entries(ages, fn(k, v) => len(k) == 2));\n"
      "print(find_key(ages, fn(k, v) => v < 40), find_key(ages, fn(k, v) => v > 100), key_of(ages, 50), key_of(ages, 1));\n"
      "let none: Map<Int, Bool> = map();\n"
      "print(get_or(none, 1, true), fold_entries(none, 5, fn(acc, k, v) => acc + k), any_entry(none, fn(k, v) => v),\n"
      "      all_entries(none, fn(k, v) => v), count_entries(none, fn(k, v) => v), find_key(none, fn(k, v) => v), key_of(none, true));\n",
      {"7 -1 36", "[ada=36, bo=7, cy=50] 100", "true false true false 2", "Some(ada) None Some(cy) None", "true 5 false true 0 None None"});
}

TEST(library, a_map_is_made_from_another) {
  // The entries a function holds for, each value changed, two maps in one: new maps, in the
  // order of the first map, and the maps they were made from are as they were.
  expect_lines(
      "import \"std:map\";\n"
      "var ages: Map<String, Int> = map();\n"
      "ages[\"ada\"] = 36;\nages[\"bo\"] = 7;\n"
      "var more: Map<String, Int> = map();\n"
      "more[\"cy\"] = 50;\nmore[\"bo\"] = 8;\n"
      "print(keep_entries(ages, fn(k, v) => v > 10), keep_entries(ages, fn(k, v) => k == \"zed\"));\n"
      "print(collect_values(ages, fn(v) => v.str() + \"y\"), collect_values(ages, fn(v) => v > 10));\n"
      "print(merge(ages, more), merge(more, ages), merge_with(ages, more, fn(a, b) => a + b));\n"
      "print(invert(ages), ages, more);\n"
      "let none: Map<String, Int> = map();\n"
      "print(merge(none, ages) == ages, merge(ages, none) == ages, merge(none, none), keep_entries(none, fn(k, v) => true), invert(none));\n",
      {"{ada: 36} {}", "{ada: 36y, bo: 7y} {ada: true, bo: false}",
       "{ada: 36, bo: 8, cy: 50} {cy: 50, bo: 7, ada: 36} {ada: 36, bo: 15, cy: 50}", "{36: ada, 7: bo} {ada: 36, bo: 7} {cy: 50, bo: 8}",
       "true true {} {} {}"});
}

TEST(library, a_map_is_built_from_lists) {
  expect_lines(
      "import \"std:map\";\n"
      "struct Reading { place: String, level: Int }\n"
      "let levels: List<Int> = [1, 2, 3, 4, 5];\n"
      "let ids: List<Int> = [7, 8];\n"
      "print(from_lists([\"a\", \"b\", \"c\", \"a\"], levels), from_lists(ids, [\"x\"]), len(from_lists(ids, levels)));\n"
      "let words = [\"pear\", \"fig\", \"plum\", \"apple\", \"peach\"];\n"
      "print(group_by(words, fn(w) => slice(w, 0, 1)), count_by(words, fn(w) => len(w)));\n"
      "let rs = [Reading(\"dam\", 71), Reading(\"weir\", 18), Reading(\"dam\", 44)];\n"
      "print(index_by(rs, fn(r) => r.place)[\"dam\"].level, keys(group_by(rs, fn(r) => r.level > 40)), len(group_by(rs, fn(r) => r.place)[\"dam\"]));\n"
      "let none: List<String> = [];\n"
      "print(group_by(none, fn(w) => len(w)), count_by(none, fn(w) => w), index_by(none, fn(w) => w), from_lists(none, none));\n",
      {"{a: 4, b: 2, c: 3} {7: x} 2", "{p: [pear, plum, peach], f: [fig], a: [apple]} {4: 2, 3: 1, 5: 2}", "44 [true, false] 2", "{} {} {} {}"});
}

TEST(library, a_map_function_is_made_for_the_types_it_is_used_with) {
  // Keys and values of a fixed width, bytes as a list of keys, a `fn` that changes a
  // variable of the function around it.
  expect_lines(
      "import \"std:map\";\n"
      "var n: Map<U8, U8> = map();\n"
      "n[1] = 200;\nn[2] = 100;\n"
      "print(merge_with(n, n, fn(a, b) => a + b), invert(n), get_or(n, 3, 7), fold_entries(n, 0, fn(acc, k, v) => acc + int(v)));\n"
      "let ks: Bytes = bytes(\"abca\");\n"
      "print(from_lists(ks, [\"x\", \"y\", \"z\", \"w\"]), count_by(ks, fn(b) => b), group_by(ks, fn(b) => b > 97));\n"
      "var total = 0;\n"
      "each_entry(n, fn(k, v) {\n  total += int(k) * int(v);\n});\n"
      "print(total);\n",
      {"{1: 144, 2: 200} {200: 1, 100: 2} 7 300", "{97: w, 98: y, 99: z} {97: 2, 98: 1, 99: 1} {false: [97, 97], true: [98, 99]}", "400"});
  // A value that cannot be a key cannot be turned into one: the mistake is found in the
  // module, for the types of the call. A list of integers is a key; a list of Floats is not.
  CHECK_EQ(first_error("import \"std:map\";\nvar m: Map<String, List<Float>> = map();\nprint(invert(m));\n"), std::string("E0302"));
  CHECK_EQ(first_error("import \"std:map\";\nvar m: Map<String, List<Int>> = map();\nprint(invert(m));\n"), std::string(""));
  // Beside std:list and std:text: no name is taken twice.
  CHECK_EQ(first_error("import \"std:list\";\nimport \"std:text\";\nimport \"std:map\";\n"
                       "var m: Map<String, Int> = map();\nprint(keep([1.5], fn(x) => x > 1), keep_entries(m, fn(k, v) => v > 1));\n"),
           std::string(""));
  // By name, the module keeps its names to itself.
  expect_lines("import \"std:map\" as maps;\ndef merge(n: Int) -> Int { return n + 1; }\n"
               "var m: Map<String, Int> = map();\nm[\"a\"] = 1;\nprint(merge(1), maps.merge(m, m), maps.get_or(m, \"b\", 0));\n",
               {"2 {a: 1} 0"});
}

// --- std:set --------------------------------------------------------------------------------

TEST(library, a_set_holds_each_value_once_in_the_order_first_added) {
  expect_lines(
      "import \"std:set\";\n"
      "struct P {\n  x: Int,\n  y: Int,\n}\n"
      "var s: Set<P> = empty_set();\n"
      "let a = s.add(P(1, 2));\nlet b = s.add(P(3, 4));\nlet c = s.add(P(1, 2));\n"
      "print(a, b, c, s.size(), s.has(P(3, 4)), s.has(P(4, 3)), s.values());\n"
      "let words = set_of([\"b\", \"a\", \"b\"]);\nlet more = set_of([\"a\", \"c\"]);\n"
      "print(words.union(more).values(), words.intersection(more).values(), words.difference(more).values());\n"
      "print(words == set_of([\"a\", \"b\"]), words.is_subset(words.union(more)), more.is_disjoint(set_of([\"b\"])));\n"
      "var w = words;\nlet gone = w.remove(\"a\");\nlet again = w.remove(\"a\");\nlet n = w.add_all([\"x\", \"b\", \"y\"]);\n"
      "print(gone, again, n, w.values(), words.values());\n"
      "w.clear();\nprint(w.is_empty(), w.size());\n",
      {"true true false 2 true false [P(x: 1, y: 2), P(x: 3, y: 4)]", "[b, a, c] [a] [b]", "true true true",
       "true false 2 [b, x, y] [b, a]", "true 0"});
}

TEST(library, a_set_of_a_type_that_is_no_key_is_refused_where_it_is_written) {
  CHECK_EQ(first_error("import \"std:set\";\nvar s: Set<Float> = empty_set();\n"), std::string("E0324"));
  CHECK_EQ(first_error("import \"std:set\";\nlet xs: List<Float> = [1.5];\nlet s = set_of(xs);\n"), std::string("E0324"));
  CHECK_EQ(first_error("import \"std:set\";\nstruct R {\n  level: Float,\n}\nvar s: Set<R> = empty_set();\n"), std::string("E0324"));
  CHECK_EQ(first_error("import \"std:set\";\ndef count<T>(xs: List<T>) -> Int {\n  return set_of(xs).size();\n}\n"),
           std::string("E0324"));
  CHECK_EQ(first_error("import \"std:set\";\ndef count<T: Key>(xs: List<T>) -> Int {\n  return set_of(xs).size();\n}\n"
                       "print(count([\"a\", \"a\"]));\n"),
           std::string());
}

// --- std:num --------------------------------------------------------------------------------

TEST(library, a_number_is_kept_in_bounds_and_its_sign_told) {
  expect_lines(
      "import \"std:num\";\n"
      "let b: U8 = 200;\n"
      "let low = -9223372036854775807 - 1;\n"
      "print(clamp(5, 0, 3), clamp(-5, 0, 3), clamp(2, 0, 3), clamp(3, 3, 3), clamp(2.5, 0.0, 1.0), clamp(b, 10, 100), clamp(\"m\", \"a\", \"f\"));\n"
      "print(sign(-3), sign(0), sign(7), sign(-0.5), sign(0.0), sign(2.5), sign(b), sign(low));\n",
      {"3 0 2 3 1 100 f", "-1 0 1 -1 0 1 1 -1"});
}

TEST(library, whole_numbers_are_divided_downwards) {
  // What `/` and `%` round towards zero, these round down: checked against the definition
  // for every pair of small numbers, then at the ends of Int.
  expect_lines(
      "import \"std:num\";\n"
      "var wrong = 0;\n"
      "for a in -30 .. 31 {\n"
      "  for b in -7 .. 8 {\n"
      "    if (b != 0) {\n"
      "      let q = div_floor(a, b);\n"
      "      let r = mod_floor(a, b);\n"
      "      let sign_fits = r == 0 || (r < 0) == (b < 0);\n"
      "      if (q * b + r != a || abs(r) >= abs(b) || !sign_fits) {\n        wrong += 1;\n      }\n"
      "    }\n"
      "  }\n"
      "}\n"
      "let big = 9223372036854775807;\n"
      "let low = -9223372036854775807 - 1;\n"
      "print(wrong, div_floor(7, 2), div_floor(-7, 2), div_floor(7, -2), div_floor(-7, -2), mod_floor(-7, 2), mod_floor(7, -2), mod_floor(-1, 86400));\n"
      "print(div_floor(low, 2), mod_floor(low, 2), div_floor(big, -2), mod_floor(big, -2), div_floor(low, big), mod_floor(low, big));\n",
      {"0 3 -4 -4 3 1 -1 86399", "-4611686018427387904 0 -4611686018427387904 -1 -2 9223372036854775806"});
}

TEST(library, the_common_divisor_the_common_multiple_and_whole_powers) {
  expect_lines(
      "import \"std:num\";\n"
      "let big = 9223372036854775807;\n"
      "let u: U32 = 4000000000;\n"
      "let w: U32 = 3000000000;\n"
      "let b: U8 = 200;\n"
      "print(gcd(12, 18), gcd(-12, 18), gcd(12, -18), gcd(-12, -18), gcd(0, 5), gcd(5, 0), gcd(0, 0), gcd(17, 5), gcd(big, big - 1), gcd(u, w));\n"
      "print(lcm(4, 6), lcm(-4, 6), lcm(4, -6), lcm(0, 6), lcm(6, 0), lcm(7, 13), lcm(21, 6), lcm(b, 150));\n"
      "print(ipow(2, 10), ipow(-3, 3), ipow(7, 0), ipow(0, 0), ipow(0, 5), ipow(2, 62), ipow(2, 63), ipow(2, 64), ipow(3, 39), ipow(-1, 1000001));\n"
      "print(ipow(1.5, 2), ipow(2.0, 0), ipow(10.0, 15), ipow(b, 2), ipow(u, 1));\n",
      {"6 6 6 6 5 5 0 1 1 1000000000", "12 12 12 0 0 91 42 88",
       "1024 -27 1 1 0 4611686018427387904 -9223372036854775808 0 4052555153018976267 -1", "2.25 1 1e+15 64 4000000000"});
  // A power with a negative exponent is not a whole number: a fault of the program.
  std::vector<Diagnostic> found;
  bool ok = true;
  {
    EngineOptions options;
    options.out = [](std::string_view) {};
    Engine engine(std::move(options));
    ok = engine.run("import \"std:num\";\nprint(ipow(2, -1));\n", found);
  }
  CHECK(!ok);
  CHECK_EQ(found.size(), 1u);
  if (!found.empty()) {
    CHECK_EQ(found[0].code, std::string("E0900"));
    CHECK_MSG(found[0].message.find("exponent") != std::string::npos, found[0].message);
  }
}

TEST(library, the_items_of_a_list_are_added_and_multiplied) {
  expect_lines(
      "import \"std:num\";\n"
      "let ns: List<Int> = [1, 2, 3, 4];\n"
      "let none: List<Int> = [];\n"
      "let nothing: List<Float> = [];\n"
      "let bs: Bytes = bytes(\"abc\");\n"
      "let wide: List<U64> = [18446744073709551615, 2];\n"
      "print(sum(ns), product(ns), sum(none), product(none), sum(nothing), product(nothing));\n"
      "print(sum([0.5, 0.25]), product([1.5, 2.0]), sum(bs), sum(wide), product(wide));\n",
      {"10 24 0 1 0 1", "0.75 3 38 1 18446744073709551614"});
}

TEST(library, checked_arithmetic_says_where_an_int_would_wrap) {
  expect_lines(
      "import \"std:num\";\n"
      "let big = 9223372036854775807;\n"
      "let low = -9223372036854775807 - 1;\n"
      "print(checked_add(1, 2), checked_add(big, 1), checked_add(low, -1), checked_add(big, low), checked_add(low, big), checked_add(big, 0), checked_add(low, 0));\n"
      "print(checked_sub(1, 2), checked_sub(low, 1), checked_sub(big, -1), checked_sub(0, low), checked_sub(-1, low), checked_sub(low, low), checked_sub(big, big));\n"
      "print(checked_mul(3, 4), checked_mul(-3, 4), checked_mul(big, 2), checked_mul(low, -1), checked_mul(-1, low), checked_mul(low, 1), checked_mul(1, low), checked_mul(0, low));\n"
      "print(checked_mul(3037000499, 3037000499), checked_mul(3037000500, 3037000500), checked_mul(-3037000500, 3037000500),\n"
      "      checked_mul(4611686018427387904, -2), checked_mul(4611686018427387904, 2), checked_mul(big, -1), checked_mul(-1, big));\n"
      // Against the answer worked out the long way: every pair of these numbers.
      "let edge: List<Int> = [low, low + 1, -4611686018427387904, -3037000500, -2, -1, 0, 1, 2, 3037000500, 4611686018427387904, big - 1, big];\n"
      "var wrong = 0;\n"
      "for a in edge {\n"
      "  for b in edge {\n"
      "    let fits_add = (b <= 0 || a <= big - b) && (b >= 0 || a >= low - b);\n"
      "    let fits_sub = (b >= 0 || a <= big + b) && (b <= 0 || a >= low + b);\n"
      "    if (is_some(checked_add(a, b)) != fits_add || is_some(checked_sub(a, b)) != fits_sub) {\n      wrong += 1;\n    }\n"
      "    if (fits_add && unwrap(checked_add(a, b)) != a + b) {\n      wrong += 1;\n    }\n"
      "    if (fits_sub && unwrap(checked_sub(a, b)) != a - b) {\n      wrong += 1;\n    }\n"
      "  }\n"
      "}\n"
      "print(wrong);\n",
      {"Some(3) None None Some(-1) Some(-1) Some(9223372036854775807) Some(-9223372036854775808)",
       "Some(-1) None None None Some(9223372036854775807) Some(0) Some(0)",
       "Some(12) Some(-12) None None None Some(-9223372036854775808) Some(-9223372036854775808) Some(0)",
       "Some(9223372030926249001) None None Some(-9223372036854775808) None Some(-9223372036854775807) Some(-9223372036854775807)", "0"});
}

TEST(library, a_checked_conversion_says_where_a_number_does_not_fit) {
  expect_lines(
      "import \"std:num\";\n"
      "let big = 9223372036854775807;\n"
      "let low = -9223372036854775807 - 1;\n"
      "print(to_u8(0), to_u8(255), to_u8(256), to_u8(-1), to_u16(65535), to_u16(65536), to_u16(-1), to_u32(4294967295), to_u32(4294967296), to_u32(-1));\n"
      "print(to_u64(0), to_u64(big), to_u64(-1), to_u64(low));\n"
      "print(to_i8(-128), to_i8(-129), to_i8(127), to_i8(128), to_i16(-32768), to_i16(-32769), to_i16(32767), to_i16(32768));\n"
      "print(to_i32(-2147483648), to_i32(-2147483649), to_i32(2147483647), to_i32(2147483648), to_i32(big), to_i32(low));\n"
      "let h: U64 = 18446744073709551615;\n"
      "print(to_int(h), to_int(9223372036854775807), to_int(9223372036854775808), to_int(0));\n"
      // A conversion gives a value exactly when the plain one loses nothing.
      "var wrong = 0;\n"
      "for n in -70000 .. 70000 {\n"
      "  if (is_some(to_u8(n)) != (int(u8(n)) == n) || is_some(to_i8(n)) != (int(i8(n)) == n)) {\n    wrong += 1;\n  }\n"
      "  if (is_some(to_u16(n)) != (int(u16(n)) == n) || is_some(to_i16(n)) != (int(i16(n)) == n)) {\n    wrong += 1;\n  }\n"
      "}\n"
      "print(wrong, unwrap(to_u8(200)) + 100, unwrap(to_i16(-300)) * 200);\n",
      {"Some(0) Some(255) None None Some(65535) None None Some(4294967295) None None", "Some(0) Some(9223372036854775807) None None",
       "Some(-128) None Some(127) None Some(-32768) None Some(32767) None", "Some(-2147483648) None Some(2147483647) None None None",
       "None Some(9223372036854775807) None Some(0)", "0 44 5536"});
}

TEST(library, a_float_is_cut_to_its_whole_part_where_it_has_one) {
  expect_lines(
      "import \"std:num\";\n"
      "let nan = 0.0 / 0.0;\n"
      "print(truncated(2.9), truncated(-2.9), truncated(0.0), truncated(-0.5), truncated(1e15), truncated(nan), truncated(1.0 / 0.0), truncated(-1.0 / 0.0));\n"
      "print(truncated(1e30), truncated(-1e30), truncated(9223372036854775808.0), truncated(-9223372036854775808.0), truncated(-9223372036854777856.0));\n"
      "print(truncated(9223372036854774784.0), truncated(9.1e18), truncated(-9.21e18), truncated(9007199254740993.0));\n",
      {"Some(2) Some(-2) Some(0) Some(0) Some(1000000000000000) None None None", "None None None Some(-9223372036854775808) None",
       "Some(9223372036854774784) Some(9100000000000000000) Some(-9210000000000000000) Some(9007199254740992)"});
}

// --- the clocks and std:time ------------------------------------------------------------------

TEST(library, a_clock_is_read_with_the_io_effect) {
  // Both clocks take nothing and give an Int. A reading is not a pure function: the
  // function that takes one says `with io`, as one that reads a file does.
  CHECK_EQ(first_error("def f() -> Int with io { return clock_ns() + unix_ms(); }\nprint(f() > 0);\n"), std::string(""));
  CHECK_EQ(first_error("def f() -> Int { return clock_ns(); }\n"), std::string("E0401"));
  CHECK_EQ(first_error("def f() -> Int { return unix_ms(); }\n"), std::string("E0401"));
  CHECK_EQ(first_error("def f() -> Int with actor_io { return unix_ms(); }\n"), std::string("E0401"));
  CHECK_EQ(first_error("def g() -> Int with io { return clock_ns(); }\ndef f() -> Int { return g(); }\n"), std::string("E0401"));
  CHECK_EQ(first_error("actor A { on Now() -> Int { return unix_ms(); } }\n"), std::string("E0401"));
  CHECK_EQ(first_error("actor A { on Now() -> Int with io { return unix_ms(); } }\n"), std::string(""));
  CHECK_EQ(first_error("let t = clock_ns(1);\n"), std::string("E0303"));
  CHECK_EQ(first_error("let t: String = unix_ms();\n"), std::string("E0302"));
  CHECK_EQ(first_error("const START = clock_ns();\n"), std::string("E0318"));
  // By properties only: a later reading is not smaller, and after some work it is larger;
  // the time of day is after 1970.
  expect_lines(
      "let first = clock_ns();\n"
      "let second = clock_ns();\n"
      "var spin = 0;\n"
      "for i in 0 .. 50000 {\n  spin += i % 7;\n}\n"
      "let third = clock_ns();\n"
      "let day = unix_ms();\n"
      "print(second >= first, third > first, day > 0, unix_ms() >= day - 60000, spin);\n",
      {"true true true true 149997"});
  // A program's own function of that name comes first, as for every built-in.
  expect_lines("def clock_ns() -> Int { return 7; }\ndef f() -> Int { return clock_ns(); }\nprint(f());\n", {"7"});
}

TEST(library, the_time_since_a_reading) {
  expect_lines(
      "import \"std:time\";\n"
      "def wait(rounds: Int) -> Int {\n  var spin = 0;\n  for i in 0 .. rounds {\n    spin += i % 7;\n  }\n  return spin;\n}\n"
      "def main() with io {\n"
      "  let start = clock_ns();\n"
      "  let early = elapsed_ns(start);\n"
      "  let spin = wait(50000);\n"
      "  let late = elapsed_ns(start);\n"
      "  let took = elapsed(start);\n"
      "  print(early >= 0, late > early, took >= late * 1ns, took > 0ns, took < 3600s, int(took) >= late, spin);\n"
      "  let now = DateTime.now();\n"
      "  print(now.is_valid(), now.year >= 1970, now.unix() <= unix_ms() / 1000);\n"
      "}\n",
      {"true true true true true true 149997", "true true true"});
  // They read a clock, so they need `io` from their caller.
  CHECK_EQ(first_error("import \"std:time\";\ndef f(start: Int) -> Int { return elapsed_ns(start); }\n"), std::string("E0401"));
  CHECK_EQ(first_error("import \"std:time\";\ndef f(start: Int) -> Duration { return elapsed(start); }\n"), std::string("E0401"));
  CHECK_EQ(first_error("import \"std:time\";\ndef f() -> Int { return DateTime.now().year; }\n"), std::string("E0401"));
  // The calendar reads none: a pure function may use it.
  CHECK_EQ(first_error("import \"std:time\";\ndef f(s: Int) -> String { return DateTime.from_unix(s).iso() + iso_of_unix(s + 1); }\n"), std::string(""));
}

TEST(library, a_unix_time_is_a_date_and_a_time_of_day) {
  // Fixed moments: the start of Unix time, a leap day, the second before 1970 and days
  // before it, the last second of a year and the first of the next, the ends of the
  // years that have four digits.
  expect_lines(
      "import \"std:time\";\n"
      "print(DateTime.from_unix(0), iso_of_unix(0));\n"
      "print(DateTime.from_unix(951825600), iso_of_unix(951825600), iso_of_unix(951782399), iso_of_unix(951868800));\n"
      "print(DateTime.from_unix(-1), iso_of_unix(-1), iso_of_unix(-86400), iso_of_unix(-86401), iso_of_unix(-2208988800));\n"
      "print(iso_of_unix(946684799), iso_of_unix(946684800), iso_of_unix(1798761599), iso_of_unix(2147483647), iso_of_unix(4107542400));\n"
      "print(iso_of_unix(253402300799), iso_of_unix(253402300800), iso_of_unix(-62135596800), iso_of_unix(-62167219200), iso_of_unix(-62167219201));\n"
      "print(DateTime(1970, 1, 1, 0, 0, 0).unix(), DateTime(2000, 2, 29, 12, 0, 0).unix(), DateTime(1969, 12, 31, 23, 59, 59).unix(),\n"
      "      DateTime(1999, 12, 31, 23, 59, 59).unix(), DateTime(1900, 1, 1, 0, 0, 0).unix(), DateTime(1, 1, 1, 0, 0, 0).unix(), DateTime(2100, 3, 1, 0, 0, 0).unix());\n"
      "print(DateTime(1970, 1, 1, 0, 0, 0).weekday(), DateTime(2000, 2, 29, 0, 0, 0).weekday(), DateTime(1969, 12, 31, 0, 0, 0).weekday(),\n"
      "      DateTime(2024, 9, 1, 0, 0, 0).weekday(), DateTime(1, 1, 1, 0, 0, 0).weekday(), DateTime(1999, 12, 31, 23, 59, 59).weekday());\n",
      {"DateTime(year: 1970, month: 1, day: 1, hour: 0, minute: 0, second: 0) 1970-01-01T00:00:00Z",
       "DateTime(year: 2000, month: 2, day: 29, hour: 12, minute: 0, second: 0) 2000-02-29T12:00:00Z 2000-02-28T23:59:59Z 2000-03-01T00:00:00Z",
       "DateTime(year: 1969, month: 12, day: 31, hour: 23, minute: 59, second: 59) 1969-12-31T23:59:59Z 1969-12-31T00:00:00Z 1969-12-30T23:59:59Z "
       "1900-01-01T00:00:00Z",
       "1999-12-31T23:59:59Z 2000-01-01T00:00:00Z 2026-12-31T23:59:59Z 2038-01-19T03:14:07Z 2100-03-01T00:00:00Z",
       "9999-12-31T23:59:59Z 10000-01-01T00:00:00Z 0001-01-01T00:00:00Z 0000-01-01T00:00:00Z -0001-12-31T23:59:59Z",
       "0 951825600 -1 946684799 -2208988800 -62135596800 4107542400", "4 2 3 7 1 5"});
}

TEST(library, leap_years_and_the_days_of_a_month) {
  expect_lines(
      "import \"std:time\";\n"
      "print(is_leap_year(2000), is_leap_year(1900), is_leap_year(2024), is_leap_year(2023), is_leap_year(2100), is_leap_year(0), is_leap_year(-4), is_leap_year(-100), is_leap_year(-400));\n"
      "var lengths: List<Int> = [];\n"
      "for month in 0 .. 14 {\n  lengths.append(days_in_month(2023, month));\n}\n"
      "print(lengths, days_in_month(2024, 2), days_in_month(1900, 2), days_in_month(2000, 2));\n"
      "print(days_from_date(1970, 1, 1), days_from_date(1970, 1, 2), days_from_date(1969, 12, 31), days_from_date(2000, 3, 1), days_from_date(2000, 2, 30),\n"
      "      days_from_date(1600, 3, 1), days_from_date(2000, 1, 1) - days_from_date(1600, 1, 1));\n"
      "print(DateTime(2000, 2, 29, 0, 0, 0).is_valid(), DateTime(2001, 2, 29, 0, 0, 0).is_valid(), DateTime(2000, 13, 1, 0, 0, 0).is_valid(),\n"
      "      DateTime(2000, 0, 1, 0, 0, 0).is_valid(), DateTime(2000, 4, 31, 0, 0, 0).is_valid(), DateTime(2000, 1, 0, 0, 0, 0).is_valid(),\n"
      "      DateTime(2000, 1, 1, 24, 0, 0).is_valid(), DateTime(2000, 1, 1, 0, 60, 0).is_valid(), DateTime(2000, 1, 1, 0, 0, 60).is_valid(),\n"
      "      DateTime(2000, 1, 1, -1, 0, 0).is_valid(), DateTime(-5, 12, 31, 23, 59, 59).is_valid());\n",
      {"true false true false false true true false true", "[0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31, 0] 29 28 29",
       "0 1 -1 11017 11017 -135080 146097", "true false false false false false false false false false true"});
}

TEST(library, the_calendar_agrees_with_itself_day_after_day) {
  // Every day from 1890 to 2110 follows the day before it by the rule of days_in_month;
  // and a Unix time taken apart and put together is the same, 1300 times over 317 years.
  expect_lines(
      "import \"std:time\";\n"
      "var wrong = 0;\n"
      "var before = DateTime.from_unix(days_from_date(1890, 1, 1) * 86400 - 1);\n"
      "var days = 0;\n"
      "for d in days_from_date(1890, 1, 1) .. days_from_date(2110, 1, 1) {\n"
      "  let t = DateTime.from_unix(d * 86400 + 86399);\n"
      "  var follows = t.day == before.day + 1 && t.month == before.month && t.year == before.year;\n"
      "  if (t.day == 1 && before.day == days_in_month(before.year, before.month)) {\n"
      "    follows = (t.month == before.month + 1 && t.year == before.year) || (t.month == 1 && before.month == 12 && t.year == before.year + 1);\n"
      "  }\n"
      "  if (!follows || t.hour != 23 || t.minute != 59 || t.second != 59 || t.weekday() != before.weekday() % 7 + 1 || !t.is_valid()) {\n"
      "    wrong += 1;\n"
      "  }\n"
      "  before = t;\n"
      "  days += 1;\n"
      "}\n"
      "print(wrong, days, before.iso());\n"
      "var s = -5000000000;\n"
      "var turns = 0;\n"
      "while (s < 5000000000) {\n"
      "  let t = DateTime.from_unix(s);\n"
      "  if (t.unix() != s || !t.is_valid() || DateTime.parse_iso(t.iso()) != Some(t)) {\n    wrong += 1;\n  }\n"
      "  s += 7654321;\n"
      "  turns += 1;\n"
      "}\n"
      "print(wrong, turns);\n",
      {"0 80353 2109-12-31T23:59:59Z", "0 1307"});
}

TEST(library, a_moment_is_written_and_read_as_iso_8601) {
  expect_lines(
      "import \"std:time\";\n"
      "print(DateTime(2000, 2, 29, 12, 0, 0).iso(), DateTime(7, 3, 4, 5, 6, 7).iso(), DateTime(-44, 3, 15, 0, 0, 0).iso(), DateTime(12345, 1, 1, 0, 0, 0).iso());\n"
      "print(DateTime.parse_iso(\"2000-02-29T12:00:00Z\"), DateTime.parse_iso(\"0001-01-01T00:00:00Z\"), DateTime.parse_iso(\"9999-12-31T23:59:59Z\"));\n"
      "let wrong = [\"\", \"2000-02-29\", \"2001-02-29T12:00:00Z\", \"2000-02-29 12:00:00Z\", \"2000-02-29T12:00:00\", \"2000-02-29T12:00:00z\",\n"
      "             \"2000-02-29T24:00:00Z\", \"2000-02-29T12:60:00Z\", \"2000-02-29T12:00:60Z\", \"2000-00-10T12:00:00Z\", \"2000-13-10T12:00:00Z\",\n"
      "             \"2000-04-31T12:00:00Z\", \"2000-04-00T12:00:00Z\", \"20x0-02-29T12:00:00Z\", \"2000-02-29T12:00:0 Z\", \"+2000-02-29T12:00:00Z\",\n"
      "             \"2000-02-29T12:00:00+00:00\", \"2000/02/29T12:00:00Z\", \"2000-02-29T12.00.00Z\", \"-001-02-28T12:00:00Z\"];\n"
      "var read = 0;\n"
      "for s in wrong {\n  if (is_some(DateTime.parse_iso(s))) {\n    read += 1;\n  }\n}\n"
      "print(len(wrong), read);\n",
      {"2000-02-29T12:00:00Z 0007-03-04T05:06:07Z -0044-03-15T00:00:00Z 12345-01-01T00:00:00Z",
       "Some(DateTime(year: 2000, month: 2, day: 29, hour: 12, minute: 0, second: 0)) Some(DateTime(year: 1, month: 1, day: 1, hour: 0, minute: 0, second: 0)) "
       "Some(DateTime(year: 9999, month: 12, day: 31, hour: 23, minute: 59, second: 59))",
       "20 0"});
  // By name, the type and its functions are reached through the module's name.
  expect_lines("import \"std:time\" as time;\nlet t: time.DateTime = time.DateTime.from_unix(951825600);\n"
               "print(t.iso(), t.unix(), time.DateTime(1999, 12, 31, 23, 59, 59).weekday(), time.is_leap_year(t.year), time.iso_of_unix(0));\n",
               {"2000-02-29T12:00:00Z 951825600 5 true 1970-01-01T00:00:00Z"});
}

// --- std:hash -------------------------------------------------------------------------------

TEST(library, fnv1a_gives_its_published_hashes) {
  expect_lines(
      "import \"std:hash\";\n"
      "print(fnv1a(bytes(\"\")), fnv1a(bytes(\"a\")), fnv1a(bytes(\"b\")), fnv1a(bytes(\"foobar\")));\n"
      "print(fnv1a(bytes(\"\")) == FNV1A_START, fnv1a(bytes(\"a\")) == 0xaf63dc4c8601ec8c, fnv1a(bytes(\"foobar\")) == 0x85944171f73967e8);\n"
      // Continued from the hash of what came before: the hash of the whole.
      "print(fnv1a_more(fnv1a(bytes(\"foo\")), bytes(\"bar\")) == fnv1a(bytes(\"foobar\")), fnv1a_more(FNV1A_START, bytes(\"\")) == FNV1A_START);\n",
      {"14695981039346656037 12638187200555641996 12638190499090526629 9625390261332436968", "true true true", "true true"});
}

TEST(library, sha1_gives_its_published_hashes) {
  // The vectors of the standard - nothing, "abc", the message of 448 bits, the message of
  // 896 bits - and a well-known sentence.
  expect_lines(
      "import \"std:hash\";\n"
      "print(hex(sha1(bytes(\"\"))));\n"
      "print(hex(sha1(bytes(\"abc\"))));\n"
      "print(hex(sha1(bytes(\"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq\"))));\n"
      "print(hex(sha1(bytes(\"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu\"))));\n"
      "print(hex(sha1(bytes(\"The quick brown fox jumps over the lazy dog\"))));\n"
      "print(len(sha1(bytes(\"abc\"))), hex(bytes(\"\\0\\x0f\\x10\\xff az\")), len(hex(bytes(\"\"))));\n",
      {"da39a3ee5e6b4b0d3255bfef95601890afd80709", "a9993e364706816aba3e25717850c26c9cd0d89d", "84983e441c3bd26ebaae4aa1f95129e5e54670f1",
       "a49b2446a02c645bf419f995b67091253a04a259", "2fd4e1c67a2d28fced849ee1bb76e7391b93eb12", "20 000f10ff20617a 0"});
  // Around the ends of a block of 64 bytes, where the padding changes shape: the hashes
  // another implementation gives for 1 .. 128 times "a".
  expect_lines(
      "import \"std:hash\";\n"
      "def many(b: U8, n: Int) -> Bytes {\n  var out: Bytes = [];\n  for i in 0 .. n {\n    out.append(b);\n  }\n  return out;\n}\n"
      "let sizes: List<Int> = [1, 55, 56, 57, 63, 64, 65, 119, 120, 128];\n"
      "for n in sizes {\n  print(n, hex(sha1(many(97, n))));\n}\n",
      {"1 86f7e437faa5a7fce15d1ddcb9eaeaea377667b8", "55 c1c8bbdc22796e28c0e15163d20899b65621d65a", "56 c2db330f6083854c99d4b5bfb6e8f29f201be699",
       "57 f08f24908d682555111be7ff6f004e78283d989a", "63 03f09f5b158a7a8cdad920bddc29b81c18a551f5", "64 0098ba824b5c16427bd7a1122a5a442a25ec644d",
       "65 11655326c708d70319be2610e8a57d9a5b959d3b", "119 ee971065aaa017e0632a8ca6c77bb3bf8b1dfc56", "120 f34c1488385346a55709ba056ddd08280dd4c6d6",
       "128 ad5b3fdbcb526778c2839d2f151ea753995e26a0"});
}

TEST(library, a_hash_takes_its_data_a_piece_at_a_time) {
  // Whatever the sizes of the pieces, the hash is that of the whole; and asking for it
  // does not end the work.
  expect_lines(
      "import \"std:hash\";\n"
      "var data: Bytes = [];\n"
      "for i in 0 .. 2000 {\n  data.append(u8((i * i * 31 + 7 * i + 3) % 256));\n}\n"
      "let whole = sha1(data);\n"
      "let steps: List<Int> = [1, 63, 64, 65, 2000];\n"
      "var same = 0;\n"
      "for step in steps {\n"
      "  var s = Sha1.start();\n"
      "  var h = FNV1A_START;\n"
      "  var at = 0;\n"
      "  while (at < len(data)) {\n"
      "    let to = min(at + step, len(data));\n"
      "    s.add(slice(data, at, to));\n"
      "    h = fnv1a_more(h, slice(data, at, to));\n"
      "    at = to;\n"
      "  }\n"
      "  if (s.finish() == whole && h == fnv1a(data)) {\n    same += 1;\n  }\n"
      "}\n"
      "var s = Sha1.start();\n"
      "s.add(bytes(\"ab\"));\n"
      "let early = s.finish();\n"
      "s.add(bytes(\"\"));\n"
      "s.add(bytes(\"c\"));\n"
      "print(hex(whole), fnv1a(data), same, early == sha1(bytes(\"ab\")), s.finish() == sha1(bytes(\"abc\")), Sha1.start().finish() == sha1(bytes(\"\")));\n",
      {"ccadf62eaf49f10b65a1006dde7d6c682d20855e 3730956261521910981 5 true true true"});
  // By name: the type, its functions and the constant are reached through the module's name.
  expect_lines("import \"std:hash\" as hash;\nvar s = hash.Sha1.start();\ns.add(bytes(\"abc\"));\n"
               "print(hash.hex(s.finish()), hash.fnv1a(bytes(\"a\")) == hash.fnv1a_more(hash.FNV1A_START, bytes(\"a\")));\n",
               {"a9993e364706816aba3e25717850c26c9cd0d89d true"});
}

TEST(library, sha256_and_sha512_give_their_published_hashes) {
  // The vectors of the standard: nothing, "abc", the message of 448 bits and the one of 896.
  expect_lines(
      "import \"std:hash\";\n"
      "print(hex(sha256(bytes(\"\"))));\n"
      "print(hex(sha256(bytes(\"abc\"))));\n"
      "print(hex(sha256(bytes(\"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq\"))));\n"
      "print(hex(sha512(bytes(\"\"))));\n"
      "print(hex(sha512(bytes(\"abc\"))));\n"
      "print(hex(sha512(bytes(\"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu\"))));\n"
      "print(len(sha256(bytes(\"abc\"))), len(sha512(bytes(\"abc\"))), Sha256.start().finish() == sha256(bytes(\"\")), Sha512.start().finish() == sha512(bytes(\"\")));\n",
      {"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
       "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
       "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
       "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e",
       "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
       "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909",
       "32 64 true true"});
  // Around the ends of a block of 64 bytes and of one of 128, where the padding changes
  // shape: the first 8 bytes of the hashes another implementation gives for n times "a".
  expect_lines(
      "import \"std:hash\";\n"
      "def many(b: U8, n: Int) -> Bytes {\n  var out: Bytes = [];\n  for i in 0 .. n {\n    out.append(b);\n  }\n  return out;\n}\n"
      "let sizes: List<Int> = [1, 55, 56, 57, 63, 64, 65, 111, 112, 113, 127, 128, 129, 239, 240, 256];\n"
      "for n in sizes {\n  print(n, hex(slice(sha256(many(97, n)), 0, 8)), hex(slice(sha512(many(97, n)), 0, 8)));\n}\n",
      {"1 ca978112ca1bbdca 1f40fc92da241694", "55 9f4390f8d30c2dd9 b0220c772cbf6c18", "56 b35439a4ac6f0948 962b64aae357d2a4",
       "57 f13b2d724659eb3b d3115798e872fc1c", "63 7d3e74a05d7db15b c1b0f5c6d3b03dfe", "64 ffe054fe7ae0cb6d 01d35c10c6c38c2d",
       "65 635361c48bb9eab1 b83086cd8494e557", "111 6374f73208854473 fa9121c7b32b9e01", "112 f54353008a255326 c01d080efd492776",
       "113 ba02731ae695aae5 55ddd8ac210a6e18", "127 c57e9278af78fa3c 828613968b501dc0", "128 6836cf13bac400e9 b73d1929aa615934",
       "129 c12cb024a2e5551c 4f681e0bd53cda4b", "239 064b3d122abe25c3 52c853cb8d907f3d", "240 9b3043905ca79556 4c296d90c61052a6",
       "256 02d7160d77e18c64 6a9169eb662f136d"});
}

TEST(library, sha256_sha512_and_crc32_take_their_data_a_piece_at_a_time) {
  // Whatever the sizes of the pieces, the hash is that of the whole; and asking for it
  // does not end the work.
  expect_lines(
      "import \"std:hash\";\n"
      "var data: Bytes = [];\n"
      "for i in 0 .. 2000 {\n  data.append(u8((i * i * 31 + 7 * i + 3) % 256));\n}\n"
      "let steps: List<Int> = [1, 63, 64, 65, 127, 128, 129, 2000];\n"
      "var same = 0;\n"
      "for step in steps {\n"
      "  var a = Sha256.start();\n"
      "  var b = Sha512.start();\n"
      "  var c: U32 = 0;\n"
      "  var at = 0;\n"
      "  while (at < len(data)) {\n"
      "    let to = min(at + step, len(data));\n"
      "    a.add(slice(data, at, to));\n"
      "    b.add(slice(data, at, to));\n"
      "    c = crc32_more(c, slice(data, at, to));\n"
      "    at = to;\n"
      "  }\n"
      "  if (a.finish() == sha256(data) && b.finish() == sha512(data) && c == crc32(data)) {\n    same += 1;\n  }\n"
      "}\n"
      "print(hex(sha256(data)));\n"
      "print(hex(sha512(data)));\n"
      "var s = Sha512.start();\n"
      "s.add(bytes(\"ab\"));\n"
      "let early = s.finish();\n"
      "s.add(bytes(\"c\"));\n"
      "print(crc32(data), same, len(steps), early == sha512(bytes(\"ab\")), s.finish() == sha512(bytes(\"abc\")));\n",
      {"a7ef5ee37e3e7bfc9114432eeabf93d6c7e175f3f358cdee96a5c5b247fc5d64",
       "e6ecd2551015b7ab0b008c1acb7f824bf69bd046c7029f48e21f2dd80694f0b41da03afdc4f4f2c89a4a25c2db631515f87e9e3f32da580f2153106a27767f17",
       "191632000 8 8 true true"});
}

TEST(library, hmac_gives_the_values_of_rfc_4231) {
  // Test cases 1, 2 and 6 of RFC 4231; the key of case 6 is longer than a block, so it is
  // hashed first.
  expect_lines(
      "import \"std:hash\";\n"
      "def many(b: U8, n: Int) -> Bytes {\n  var out: Bytes = [];\n  for i in 0 .. n {\n    out.append(b);\n  }\n  return out;\n}\n"
      "let long = bytes(\"Test Using Larger Than Block-Size Key - Hash Key First\");\n"
      "print(hex(hmac_sha256(many(0x0b, 20), bytes(\"Hi There\"))));\n"
      "print(hex(hmac_sha256(bytes(\"Jefe\"), bytes(\"what do ya want for nothing?\"))));\n"
      "print(hex(hmac_sha256(many(0xaa, 131), long)));\n"
      "print(hex(hmac_sha512(many(0x0b, 20), bytes(\"Hi There\"))));\n"
      "print(hex(hmac_sha512(bytes(\"Jefe\"), bytes(\"what do ya want for nothing?\"))));\n"
      "print(hex(hmac_sha512(many(0xaa, 131), long)));\n",
      {"b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7",
       "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843",
       "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54",
       "87aa7cdea5ef619d4ff0b4241a1d6cb02379f4e2ce4ec2787ad0b30545e17cdedaa833b7d6b8a702038b274eaea3f4e4be9d914eeb61f1702e696c203a126854",
       "164b7a7bfcf819e2e395fbe73b56e0a387bd64222e831fd610270cd7ea2505549758bf75c05a994a6d034f65f8f0e6fdcaeab1a34d4a6b4b636e070a38bce737",
       "80b24263c7c1a3ebb71493c1dd7be8b49b46d1f41b4aeec1121b013783f8f3526b56d037e05f2598bd0fd2215d6a1e5295e64f73f63f0aec8b915a985d786598"});
}

TEST(library, crc32_gives_its_check_value) {
  // 0xcbf43926 is the check value of CRC-32: the CRC of "123456789".
  expect_lines(
      "import \"std:hash\";\n"
      "print(crc32(bytes(\"123456789\")), crc32(bytes(\"123456789\")) == 0xcbf43926, crc32(bytes(\"\")));\n"
      "print(crc32(bytes(\"a\")), crc32(bytes(\"abc\")), crc32(bytes(\"The quick brown fox jumps over the lazy dog\")));\n"
      "print(crc32_more(crc32(bytes(\"12345\")), bytes(\"6789\")) == crc32(bytes(\"123456789\")), crc32_more(0, bytes(\"\")));\n",
      {"3421780262 true 0", "3904355907 891568578 1095738169", "true 0"});
}

// --- every module -----------------------------------------------------------------------------

// The program text that turns hex into bytes, for the Ed25519 tests.
const char kUnhex[] =
    "def digit(c: U8) -> U8 {\n  if (c < 0x3a) {\n    return c - 0x30;\n  }\n  return c - 0x57;\n}\n"
    "def unhex(s: String) -> Bytes {\n  let b = bytes(s);\n  var out: Bytes = [];\n"
    "  for i in 0 .. len(b) / 2 {\n    out.append(digit(b[2 * i]) * 16 + digit(b[2 * i + 1]));\n  }\n  return out;\n}\n";

TEST(library, ed25519_gives_the_keys_and_signatures_of_rfc_8032) {
  // Tests 1, 2 and 3 of RFC 8032, section 7.1: the seed, the message, the public key and
  // the signature; each signature checks, and checks for no other message.
  expect_lines(std::string("import \"std:sign\";\nimport \"std:hash\";\n") + kUnhex +
                   "let seeds = [\"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60\", "
                   "\"4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb\", "
                   "\"c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7\"];\n"
                   "let messages = [\"\", \"72\", \"af82\"];\n"
                   "for i in 0 .. 3 {\n"
                   "  let seed = unhex(seeds[i]);\n"
                   "  let message = unhex(messages[i]);\n"
                   "  let key = ed25519_public_key(seed);\n"
                   "  let signature = ed25519_sign(seed, message);\n"
                   "  print(hex(key));\n"
                   "  print(hex(signature));\n"
                   "  print(ed25519_verify(key, message, signature), ed25519_verify(key, bytes(\"x\"), signature));\n"
                   "}\n",
               {"d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
                "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
                "true false",
                "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
                "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00",
                "true false",
                "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
                "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a",
                "true false"});
}

TEST(library, ed25519_verify_turns_down_what_was_not_signed) {
  // A bit changed in the message, in either half of the signature or in the key; the second
  // half plus L, the order of the base point, which names the same point but is not the
  // signature (RFC 8032 checks that it is below L); lengths other than 32 and 64; a key whose
  // y is p, which names no point. A seed made at random signs and checks.
  expect_lines(std::string("import \"std:sign\";\n") + kUnhex +
                   "def flip(b: Bytes, at: Int) -> Bytes {\n  var out = b;\n  out[at] = out[at] ^ 1;\n  return out;\n}\n"
                   "let seed = unhex(\"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60\");\n"
                   "let key = ed25519_public_key(seed);\n"
                   "let message = bytes(\"pay 10\");\n"
                   "let signature = ed25519_sign(seed, message);\n"
                   "print(ed25519_verify(key, message, signature), ed25519_verify(key, bytes(\"pay 11\"), signature));\n"
                   "print(ed25519_verify(key, message, flip(signature, 0)), ed25519_verify(key, message, flip(signature, 40)), "
                   "ed25519_verify(flip(key, 3), message, signature));\n"
                   "let empty = unhex(\"e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b\");\n"
                   "let past = unhex(\"e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901554c8c7872aa064e049dbb3013fbf29380d25bf5f0595bbe24655141438e7a101b\");\n"
                   "print(ed25519_verify(key, [], empty), ed25519_verify(key, [], past));\n"
                   "print(ed25519_verify(slice(key, 0, 31), message, signature), ed25519_verify(key, message, slice(signature, 0, 63)), "
                   "ed25519_verify(unhex(\"edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f\"), message, signature));\n"
                   "let other = random_bytes(32);\n"
                   "let signed = ed25519_sign(other, message);\n"
                   "print(len(signed), ed25519_verify(ed25519_public_key(other), message, signed), ed25519_verify(key, message, signed));\n",
               {"true false", "false false false", "true false", "false false false", "64 true false"});
}

TEST(library, an_ed25519_seed_is_32_bytes) {
  for (const char* call : {"ed25519_public_key(seed)", "ed25519_sign(seed, [])"}) {
    std::vector<Diagnostic> diagnostics;
    EngineOptions options;
    options.out = [](std::string_view) {};
    Engine engine(std::move(options));
    const bool ok = engine.run(std::string("import \"std:sign\";\nlet seed: Bytes = [1, 2, 3];\nprint(") + call + ");\n", diagnostics);
    CHECK_MSG(!ok, call << " did not fail");
    bool found = false;
    for (const Diagnostic& d : diagnostics) found = found || d.message.find("an Ed25519 seed is 32 bytes, not 3") != std::string::npos;
    CHECK_MSG(found, call << " failed otherwise: " << (diagnostics.empty() ? std::string() : diagnostics[0].message));
  }
}

TEST(library, inflate_reads_what_zlib_and_gzip_write) {
  // Streams written by zlib (Python's zlib and gzip modules): a stored block (level 0), the
  // fixed codes, codes of the block's own, raw DEFLATE, a gzip file of two members and one
  // whose header names a file. Each line: the length and the CRC-32 of what comes out, as
  // Python's zlib.crc32 gives them for the bytes that went in.
  expect_lines(std::string("import \"std:deflate\";\nimport \"std:hash\";\n") + kUnhex +
                   "def show(r: Result<Bytes, String>) {\n  match (r) {\n    Ok(b) => {\n      print(len(b), crc32(b));\n    }\n"
                   "    Err(e) => {\n      print(e);\n    }\n  }\n}\n"
                   "show(zlib_decompress(unhex(\"7801010d00f2ff68656c6c6f2c2073746f726564224a04f2\"), 1000));\n"
                   "show(zlib_decompress(unhex(\"78dacb48cdc9c957c8402701680308b1\"), 1000));\n"
                   "show(zlib_decompress(unhex(\"78da2594cb01c330084357c908e667f0fe8b558f5e1a37012c24c1f9eccbef7d763faf2fee97efbbf98d7d76ce67ae67a6be2ae22944315e7acefbc253f1ca565ca69e935ff9fbaaef771577f56cfd6fbd1f7d7f8a7b97ba4ab4a30a662a65d43457710b6e49ae2beebd00b8206921b2493008a11f501888fdbccfe3e4e7794cc894e19753f36ef8fa14176484ea035ac843f5225539b8235ab7c5e8de7842904758125419c29729a47985399b6e69a38efa29a3e1a0637df98a9eab393dbdbb475f9565625319b7947b5b55eea85e9f821c65b4eefcba746fb710f4139681fa71e19b448b2bcc3342ffe843113a09a5d854976fce6a0559c7f79c0782af2244b382cdc833f3e09cf068174a6d60d7ff4a079c7b41bf374af85b51569fc85a81502d1e02a6ddf506b942c97906e994a7df1011b69c580de7bbef6f107337fe42a5f5d6e9a4666ffd7edc357baf44e7bc78de01db5b9c6fcdf1c0af9ed58b1ffaf2d318c4fe0e092c62f0e024cb2ef0e37f9b38bc7918ef23d7474d7c6e6e067512e6e518ea177ac8fbe4162ab9d4d5fb8b762ee08a5f45bd8b09697476758111515f3343eec313fe4a3c8860712273361685ab388fb3e12aa1574c385e936d31aae3c00863f2025f46a8b4acccbd92e871c6c351819d6b9d7dd157965fbf0fd6ef9d82be0cc4ec6c684039333192f7ec289c9d6da6fbe49e47efd39839c46748c89572ac0d673e335cf5f55f776927ec666096a58df06431e159cd80dd9db07b19b1661b64d70e193b42bb84dc616fe45369fdb24bea1803b65c951dceb63b475660fbb087f49f110d7653c5a86625fb4a53aabbaab8570a3d4696bd5672a3629a5da7dd45ee686cf45beaa5641cc53c41d74cd3ef3da5de2155536e5a051af3237eeefaeac69e63dfe7c6e4c6d7e6d6d6b9d4a475c53477ddbd57ac090312e9fd039b50b21ece6e8a037ec1647f187db5d3636fbf1df4ae6d221e3ae1a40b7e7a6750bee17c771f377c76c36d2fcf3d70aeb153cd396831075d6677f3187a8da3dd383a4ea0e9acbeda50eca942f7293c20f8ea719a7e35b8ea7d06cfcce09fd1e6b21ff2af3933\"), 10000));\n"
                   "show(inflate(unhex(\"f32c51284f2c5628c94855484a2d2e51c84f5328c9cc4d2dd651c844c894e717e1924a4c4f0549946716a7e4e7629349cbcfcfc92ccec84b2d2ed653f01cc6b60100\"), 1000));\n"
                   "show(gunzip(unhex(\"1f8b08000000000002ff4bafca2c50c84dcd4d4a2d52c8cf4be50200390c84dd100000001f8b08000000000002ff4bcc4b512829cfe70200d4fd1d4708000000\"), 1000));\n"
                   "show(gunzip(unhex(\"1f8b08080000000002ff6e6f7465732e74787400cb4bcc4d4d51c84dcd4d4a2de20200e7d2f4ed0d000000\"), 1000));\n",
               {"13 2136993008", "23 2369606115", "1653 2971917357", "330 1898568537", "24 4001051344", "13 3992244967"});
}

TEST(library, deflate_gives_back_what_it_took) {
  // Each input, its length, the length of its DEFLATE stream, whether inflate gives it back,
  // and its Adler-32 (Python's zlib.adler32). Random bytes are stored (5 bytes more than they
  // are); a repeating pattern of 70000 bytes takes 88. zlib_compress's bytes are those
  // Python's zlib.decompress reads back as the squares, and are as long as zlib's at level 9.
  expect_lines(
      "import \"std:deflate\";\nimport \"std:hash\";\n"
      "def squares() -> Bytes {\n  var t = \"0\";\n  for i in 1 .. 300 {\n    t = t + \" \" + str(i * i);\n  }\n  return bytes(t);\n}\n"
      "def noise(n: Int) -> Bytes {\n  var x: U64 = 88172645463325252;\n  var out: Bytes = [];\n  for i in 0 .. n {\n"
      "    x ^= x << 13;\n    x ^= x >> 7;\n    x ^= x << 17;\n    out.append(u8(x));\n  }\n  return out;\n}\n"
      "def same(r: Result<Bytes, String>, want: Bytes) -> Bool {\n  match (r) {\n    Ok(b) => {\n      return b == want;\n    }\n"
      "    Err(e) => {\n      print(e);\n      return false;\n    }\n  }\n}\n"
      "let text = bytes(\"It was the best of times, it was the worst of times, it was the age of wisdom, it was the age of foolishness. \");\n"
      "var three: Bytes = [];\nfor i in 0 .. 3 {\n  for x in text {\n    three.append(x);\n  }\n}\n"
      "var pattern: Bytes = [];\nfor i in 0 .. 70000 {\n  pattern.append(u8(97 + i % 3));\n}\n"
      "let inputs: List<Bytes> = [[], bytes(\"a\"), three, squares(), noise(3000), pattern];\n"
      "for x in inputs {\n  let c = deflate(x);\n  print(len(x), len(c), same(inflate(c, len(x)), x), adler32(x));\n}\n"
      "let z = zlib_compress(squares());\n"
      "print(len(z), hex(slice(z, 0, 8)), hex(slice(z, len(z) - 8, len(z))), same(zlib_decompress(z, 2000), squares()));\n"
      "print(hex(gzip(three)), same(gunzip(gzip(three), 1000), three));\n"
      "print(adler32_more(adler32(bytes(\"Wiki\")), bytes(\"pedia\")) == adler32(bytes(\"Wikipedia\")), adler32(bytes(\"Wikipedia\")) == 0x11e60398);\n",
      {"0 2 true 1", "1 3 true 6422626", "330 65 true 1287287552", "1653 770 true 4071569715", "3000 3005 true 78826522",
       "70000 88 true 2967974648", "776 789c2594cb01c330 da5cf603f2af3933 true",
       "1f8b08000000000000fff32c51284f2c5628c94855484a2d2e51c84f5328c9cc4d2dd651c844c894e717e1924a4c4f0549946716a7e4e7629349cbcfcfc92ccec84b2d2ed65318ceb6010059db29714a010000 true",
       "true true"});
}

TEST(library, deflate_and_inflate_go_a_piece_at_a_time) {
  // The squares compressed 500 bytes at a time, each piece with the bytes before it as its
  // window and a sync flush at its end: the pieces joined are one stream. The same pieces
  // made by par_collect. The stream read back 7 bytes at a time by an Inflate, which gives
  // bytes after three of the four pieces and the rest at finish; then a piece read with its
  // window as a stream of its own, and the bytes kept after the end of a stream.
  expect_lines(
      "import \"std:deflate\";\nimport \"std:list\";\n"
      "def squares() -> Bytes {\n  var t = \"0\";\n  for i in 1 .. 300 {\n    t = t + \" \" + str(i * i);\n  }\n  return bytes(t);\n}\n"
      "let sq = squares();\n"
      "var stream: Bytes = [];\nvar at = 0;\n"
      "while (at < len(sq)) {\n  let to = min(len(sq), at + 500);\n"
      "  for x in deflate_piece(slice(sq, 0, at), slice(sq, at, to), to == len(sq)) {\n    stream.append(x);\n  }\n  at = to;\n}\n"
      "let parts = par_collect(range(0, 4), fn(k) => deflate_piece(slice(sq, 0, k * 500), slice(sq, k * 500, min(len(sq), k * 500 + 500)), k == 3));\n"
      "var together: Bytes = [];\nfor part in parts {\n  for x in part {\n    together.append(x);\n  }\n}\n"
      "match (inflate(stream, 2000)) {\n  Ok(b) => {\n    print(len(stream), b == sq, together == stream);\n  }\n  Err(e) => {\n    print(e);\n  }\n}\n"
      "var s = Inflate.start(2000);\nvar back: Bytes = [];\nvar pieces = 0;\nat = 0;\n"
      "while (at < len(stream)) {\n  let to = min(len(stream), at + 7);\n"
      "  match (s.add(slice(stream, at, to))) {\n    Ok(b) => {\n      if (len(b) > 0) {\n        pieces += 1;\n      }\n"
      "      for x in b {\n        back.append(x);\n      }\n    }\n    Err(e) => {\n      print(e);\n    }\n  }\n  at = to;\n}\n"
      "print(pieces, s.ended(), len(back));\n"
      "match (s.finish()) {\n  Ok(b) => {\n    for x in b {\n      back.append(x);\n    }\n  }\n  Err(e) => {\n    print(e);\n  }\n}\n"
      "print(back == sq, s.ended());\n"
      "let window = slice(sq, 0, 500);\nlet next = slice(sq, 500, 1000);\n"
      "match (inflate_after(window, deflate_piece(window, next, true), 1000)) {\n  Ok(b) => {\n    print(b == next);\n  }\n  Err(e) => {\n    print(e);\n  }\n}\n"
      "var t = Inflate.start(100);\nlet more: Bytes = [1, 2, 3];\nvar both = deflate(bytes(\"abc\"));\nfor x in more {\n  both.append(x);\n}\n"
      "match (t.add(both)) {\n  Ok(b) => {\n    print(text(b), t.ended(), t.rest());\n  }\n  Err(e) => {\n    print(e);\n  }\n}\n",
      {"813 true true", "3 false 1500", "true true", "true", "abc true [1, 2, 3]"});
}

TEST(library, inflate_reads_codes_longer_than_it_looks_up_at_once) {
  // Bytes whose counts grow as the Fibonacci numbers, shuffled so that few repeat: the block's
  // own codes for the rare ones are longer than the 9 bits inflate looks up in one step, so
  // those are read bit by bit. Read back whole, and 3 bytes at a time by an Inflate.
  expect_lines(
      "import \"std:deflate\";\n"
      "var x: U64 = 88172645463325252;\nvar data: Bytes = [];\nvar a = 1;\nvar b = 1;\n"
      "for s in 0 .. 20 {\n  for k in 0 .. a {\n    data.append(u8(s * 11 + 7));\n  }\n  let c = a + b;\n  a = b;\n  b = c;\n}\n"
      "for i in 0 .. len(data) {\n  x ^= x << 13;\n  x ^= x >> 7;\n  x ^= x << 17;\n"
      "  let j = i + int(x % u64(len(data) - i));\n  let t = data[i];\n  data[i] = data[j];\n  data[j] = t;\n}\n"
      "let c = deflate(data);\n"
      "match (inflate(c, len(data))) {\n  Ok(back) => {\n    print(len(data), back == data);\n  }\n  Err(e) => {\n    print(e);\n  }\n}\n"
      "var s = Inflate.start(len(data));\nvar back: Bytes = [];\nvar at = 0;\n"
      "while (at < len(c)) {\n  let to = min(len(c), at + 3);\n"
      "  match (s.add(slice(c, at, to))) {\n    Ok(got) => {\n      for y in got {\n        back.append(y);\n      }\n    }\n"
      "    Err(e) => {\n      print(e);\n    }\n  }\n  at = to;\n}\n"
      "match (s.finish()) {\n  Ok(got) => {\n    for y in got {\n      back.append(y);\n    }\n  }\n  Err(e) => {\n    print(e);\n  }\n}\n"
      "print(back == data, s.ended());\n",
      {"17710 true", "true true"});
}

TEST(library, inflate_turns_down_what_is_not_a_stream) {
  // Each with the reason it gives: more bytes than the limit, a stream cut short, a block of
  // type 3, a zlib stream with a wrong Adler-32 or a wrong header or bytes after it, a gzip
  // file with a wrong CRC-32 or cut short, a stored block whose length and check differ.
  expect_lines(std::string("import \"std:deflate\";\n") + kUnhex +
                   "def show(r: Result<Bytes, String>) {\n  match (r) {\n    Ok(b) => {\n      print(len(b));\n    }\n"
                   "    Err(e) => {\n      print(e);\n    }\n  }\n}\n"
                   "let one = deflate(bytes(\"a line that is long enough, a line that is long enough\"));\n"
                   "show(inflate(one, 10));\n"
                   "show(inflate(slice(one, 0, len(one) - 2), 1000));\n"
                   "show(inflate(unhex(\"07\"), 100));\n"
                   "show(zlib_decompress(unhex(\"78dacb48cdc9c957c8402701680308b2\"), 1000));\n"
                   "show(zlib_decompress(unhex(\"78dbcb48cdc9c957c8402701680308b1\"), 1000));\n"
                   "show(zlib_decompress(unhex(\"78dacb48cdc9c957c8402701680308b100\"), 1000));\n"
                   "show(gunzip(unhex(\"1f8b08000000000002ff4bcc4b512829cfe70200d4fd1d4808000000\"), 1000));\n"
                   "show(gunzip(unhex(\"1f8b08000000000002ff4bcc4b512829cfe70200d4fd\"), 1000));\n"
                   "show(inflate(unhex(\"010300fcff616263\"), 100));\n"
                   "show(inflate(unhex(\"010300fdff616263\"), 100));\n",
               {"inflated data longer than the limit of 10 bytes", "the deflate stream ends before its last block",
                "a deflate block of type 3, which no block is", "a zlib stream whose Adler-32 does not match", "not a zlib header",
                "bytes after the end of the zlib stream", "a gzip member whose CRC-32 or length does not match",
                "a gzip member without its CRC-32 and length", "3", "a stored deflate block whose length does not match its check"});
}

TEST(library, json_reads_and_writes_as_python_does) {
  // What Python's json.loads read and json.dumps wrote, compact and with indent=2 (its lines
  // joined by `|` here), when this was written: a name given twice, every escape, the
  // largest and smallest Int and numbers past them, Floats at the edges of their digits,
  // spaces around a value, UTF-8 as it is, empty arrays and objects, and a byte order mark
  // (which Python was told to pass over).
  expect_lines(R"cf(import "std:json";
import "std:text";
def show(s: String) {
  match (parse_json(s)) {
    Ok(v) => {
      print(json_text(v));
      print(replace(json_pretty(v, 2), "\n", "|"));
    }
    Err(e) => {
      print(e);
    }
  }
}
show("{\"a\": [1, 2.5, -0.0, 1e2, true, null], \"b\": {\"c\": \"d\"}, \"a\": 7}");
show("\"\\u00e9\\ud83d\\ude00\\/\\b\\f\\n\\r\\t\\u0001\\\"\\\\\"");
show("[9223372036854775807, -9223372036854775808, 9223372036854775808, 12345678901234567890, 1E400, -0]");
show("[-0.0, 1e2, 0.1, 0.30000000000000004, 1e15, 1e16, 1e-4, 1e-5, 5e-324, 1.7976931348623157e308, 123456789.0, 1.5e300, -2.5e-7]");
show(" \t{\"text\": \"caf\u{E9} \u{2013} \u{1F600}\", \"n\": 0}\r\n ");
show("[[[]], {}, [{}], \"\"]");
show("\u{FEFF}[1]");
)cf",
               {"{\"a\":7,\"b\":{\"c\":\"d\"}}",
                "{|  \"a\": 7,|  \"b\": {|    \"c\": \"d\"|  }|}",
                "\"\303\251\360\237\230\200/\\b\\f\\n\\r\\t\\u0001\\\"\\\\\"",
                "\"\303\251\360\237\230\200/\\b\\f\\n\\r\\t\\u0001\\\"\\\\\"",
                "[9223372036854775807,-9223372036854775808,9.223372036854776e+18,1.2345678901234567e+19,null,0]",
                "[|  9223372036854775807,|  -9223372036854775808,|  9.223372036854776e+18,|  1.2345678901234567e+19,|  null,|  0|]",
                "[-0.0,100.0,0.1,0.30000000000000004,1000000000000000.0,1e+16,0.0001,1e-05,5e-324,1.7976931348623157e+308,123456789.0,1.5e+300,-2.5e-07]",
                "[|  -0.0,|  100.0,|  0.1,|  0.30000000000000004,|  1000000000000000.0,|  1e+16,|  0.0001,|  1e-05,|  5e-324,|  1.7976931348623157e+308,|  123456789.0,|  1.5e+300,|  -2.5e-07|]",
                "{\"text\":\"caf\303\251 \342\200\223 \360\237\230\200\",\"n\":0}",
                "{|  \"text\": \"caf\303\251 \342\200\223 \360\237\230\200\",|  \"n\": 0|}",
                "[[[]],{},[{}],\"\"]",
                "[|  [|    []|  ],|  {},|  [|    {}|  ],|  \"\"|]",
                "[1]",
                "[|  1|]"});
}

TEST(library, parse_json_says_what_is_wrong_and_where) {
  // A text cut short, a comma too many, separators missing, numbers JSON does not write,
  // a string not closed, a control character, escapes that are none, half a UTF-16 pair,
  // bytes that are not UTF-8 (one cut short, a surrogate, a longer form than needed, past
  // U+10FFFF), more after the value, words JSON does not have, and nesting past 128.
  expect_lines(R"cf(import "std:json";
def show(s: String) {
  match (parse_json(s)) {
    Ok(v) => {
      print("ok", json_text(v));
    }
    Err(e) => {
      print(e);
    }
  }
}
def nested(n: Int) -> String {
  var b: Bytes = [];
  for i in 0 .. n {
    b.append(91);
  }
  for i in 0 .. n {
    b.append(93);
  }
  return text(b);
}
let cases: List<String> = ["", "[1,]", "[1 2]", "{\"a\" 1}", "{\"a\":1,}", "01", "1.", "1e+", "-x", ".5", "\"abc", "\"a\tb\"", "\"\\x\"", "\"\\u12g4\"", "\"\\ud800x\"", "\"\\udc00\"", "\"\xc3\x28\"", "\"\xed\xa0\x80\"", "\"\xc0\xaf\"", "\"\xf4\x90\x80\x80\"", "[1] x", "tru", "NaN", "\x01", "[\n1,\n  ]"];
for s in cases {
  show(s);
}
match (parse_json(nested(128))) {
  Ok(v) => {
    print("128 deep", len(json_text(v)));
  }
  Err(e) => {
    print(e);
  }
}
show(nested(129));
)cf",
               {"a value expected, found the end of the text at line 1, column 1", "a value expected, found `]` at line 1, column 4",
                "`,` or `]` expected, found `2` at line 1, column 4", "`:` expected after the name, found `1` at line 1, column 6",
                "a name in quotes expected, found `}` at line 1, column 8", "a number with a 0 in front of its digits at line 1, column 1",
                "a digit expected after the point, found the end of the text at line 1, column 3",
                "a digit expected in the exponent, found the end of the text at line 1, column 4",
                "a digit expected after `-`, found `x` at line 1, column 2", "a value expected, found `.` at line 1, column 1",
                "a string without its closing quote at line 1, column 1",
                "a control character (0x09) inside a string, which JSON writes as \\u0009 at line 1, column 3",
                "a backslash before `x`, which is no escape of JSON at line 1, column 2",
                "a \\u escape without four hexadecimal digits at line 1, column 2",
                "a \\u escape of half a UTF-16 pair without its other half at line 1, column 2",
                "a \\u escape of half a UTF-16 pair without its other half at line 1, column 2",
                "bytes that are not UTF-8 inside a string at line 1, column 2", "bytes that are not UTF-8 inside a string at line 1, column 2",
                "bytes that are not UTF-8 inside a string at line 1, column 2", "bytes that are not UTF-8 inside a string at line 1, column 2",
                "the text goes on after its value with `x` at line 1, column 5", "a value expected, found `t` at line 1, column 1",
                "a value expected, found `N` at line 1, column 1", "a value expected, found the byte 0x01 at line 1, column 1",
                "a value expected, found `]` at line 3, column 3", "128 deep 256",
                "arrays and objects nested more than 128 deep at line 1, column 129"});
}

TEST(library, a_json_value_is_read_by_its_names_and_items) {
  // What is missing is `Null`, and the `as_` functions give `None` for a value of another
  // kind; a Number that is a whole number an Int holds is an Int too. Values made by the
  // program are written as read ones are.
  expect_lines(R"cf(import "std:json";
import "std:text";
let v = match (parse_json("{\"name\": \"x\", \"list\": [1, 2.5, \"three\", null, true, 7.0], \"big\": 1e300, \"n\": {}}")) {
  Ok(v) => v,
  Err(e) => Null,
};
let list = v.field("list");
print(v.field("name").as_text(), list.item(1).as_float(), list.item(0).as_float(), list.item(0).as_int(), list.item(5).as_int());
print(v.field("big").as_int(), list.item(2).as_int(), list.item(3).is_null(), v.field("nothing").is_null(), list.item(4).as_bool());
print(list.item(9), list.item(-1), v.has("n"), v.has("z"), list.has("n"), v.field("name").field("x"));
print(v.size(), list.size(), v.field("n").size(), v.field("name").size(), v.names(), len(list.items()), len(v.items()));
print(json_quote("a\"b\\c\n\x01\u{E9}"), json_text(Number(0.1 + 0.2)), json_text(Number(1.0 / 0.0)), json_text(Integer(-9223372036854775807 - 1)));
var m: Map<String, Json> = map();
m["id"] = Integer(7);
m["tags"] = Array([Text("a"), Boolean(false), Null]);
m["empty"] = Object(map());
print(json_text(Object(m)));
print(replace(json_pretty(Object(m), 4), "\n", "|"));
print(json_pretty(Array([]), 2), json_pretty(Integer(3), 2), parse_json(json_text(Object(m))) == Ok(Object(m)));
)cf",
               {"Some(x) Some(2.5) Some(1) Some(1) Some(7)", "None None true true Some(true)", "Null Null true false false Null",
                "4 6 0 0 [name, list, big, n] 6 0", "\"a\\\"b\\\\c\\n\\u0001\303\251\" 0.30000000000000004 null -9223372036854775808",
                "{\"id\":7,\"tags\":[\"a\",false,null],\"empty\":{}}",
                "{|    \"id\": 7,|    \"tags\": [|        \"a\",|        false,|        null|    ],|    \"empty\": {}|}",
                "[] 3 true"});
}

TEST(library, a_program_with_variants_of_the_same_names_imports_json_by_a_name) {
  expect_lines(R"cf(import "std:json" as json;
enum Shape {
  Text(String),
  Dot
}
let v = json.Array([json.Integer(1), json.Text("a"), json.Null]);
print(json.json_text(v), Text("own"), v.item(1).as_text());
match (v.item(0)) {
  Integer(i) => {
    print("integer", i);
  }
  _ => {
    print("other");
  }
}
)cf",
               {"[1,\"a\",null] Text(own) Some(a)", "integer 1"});
}

TEST(library, a_grammar_is_learned_loaded_and_read_with_and_says_what_is_wrong) {
  // The bank: two sentences, in CoNLL-U. Everything a grammar built-in can say, in the interpreter (a compiled program
  // prints the same: tests/native/grammar.conforma).
  expect_lines(R"cf(import "std:grammar";
let bank = "# text = Dogs bark.\n1\tDogs\tdog\tNOUN\tNNS\t_\t2\tnsubj\t_\t_\n2\tbark\tbark\tVERB\tVBP\t_\t0\troot\t_\tSpaceAfter=No\n3\t.\t.\tPUNCT\t.\t_\t2\tpunct\t_\t_\n\n# text = Cats sleep.\n1\tCats\tcat\tNOUN\tNNS\t_\t2\tnsubj\t_\t_\n2\tsleep\tsleep\tVERB\tVBP\t_\t0\troot\t_\tSpaceAfter=No\n3\t.\t.\tPUNCT\t.\t_\t2\tpunct\t_\t_\n\n";
let text = "Dogs bark. Cats sleep. Dogs sleep. Cats bark. Dogs bark. Cats sleep. Dogs sleep. Cats bark. Dogs bark. Cats sleep.";
match (grammar_learn(bank, text)) {
  Ok(g) => {
    print(grammar_load("lib-test", g));
    print(grammar_load("lib-test", g));
    print(grammar_load("lib-test", bytes("12345678")));
    print(grammar_load("lib-other", bytes("12345678")));
    print(grammar_relations("lib-test"), grammar_tags("lib-test"));
    print(grammar_relations("lib-none"), grammar_tags("lib-none"));
    match (sentences("lib-test", "Dogs sleep")) {
      Ok(found) => {
        for s in found {
          for w in s.words {
            print(w.form, w.lemma, w.upos, w.xpos, w.head, w.rel, w.start, w.end, w.group);
          }
        }
      }
      Err(e) => {
        print(e);
      }
    }
    print(sentences("lib-none", "x"));
    match (scores("lib-test", bank)) {
      Ok(sc) => {
        print(sc.words, sc.upos, sc.xpos, sc.lemma, sc.uas);
      }
      Err(e) => {
        print(e);
      }
    }
    print(scores("lib-none", bank));
    print(scores("lib-test", "1\tx\n"));
    print(grammar_read("lib-test", ""));
    print(grammar_scores("lib-test", ""));
  }
  Err(e) => {
    print(e);
  }
}
print(grammar_learn("x", ""));
print(grammar_learn("# only a comment\n", text));
)cf",
               {"Ok", "Ok", "Err(the name `lib-test` holds another grammar already)", "Err(not a grammar: the bytes do not begin as a grammar's at byte 0)", "Ok([nsubj, punct]) Ok([NOUN, PUNCT, VERB])",
                "Err(no grammar is loaded under the name `lib-none`) Err(no grammar is loaded under the name `lib-none`)",
                "Dogs dog NOUN NNS 2 nsubj 0 4 6", "sleep sleep VERB VBP 0 root 5 10 3",
                "Err(no grammar is loaded under the name `lib-none`)", "6 1 1 1 1",
                "Err(no grammar is loaded under the name `lib-none`)", "Err(line 1: a word is 10 fields separated by tabs, not 2)", "Ok([0])",
                "Ok([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0])",
                "Err(line 1: a word is 10 fields separated by tabs, not 1)", "Err(a grammar learns from sentences, and there are none)"});
  CHECK_EQ(first_error("def f() -> Bool {\n  return is_ok(grammar_load(\"a\", bytes(\"b\")));\n}\n"), std::string("E0401"));
  CHECK_EQ(first_error("let g = grammar_read(1, \"b\");\n"), std::string("E0302"));
}

TEST(library, a_link_grammar_is_compiled_loaded_put_in_its_space_and_read_with_and_says_what_is_wrong) {
  // A dictionary of five words and a class. Everything a links built-in can say, and a text read from the dictionary's
  // space, in the interpreter (a compiled program prints the same: tests/native/links.conforma).
  expect_lines(R"cf(import "std:links";

var f: Map<String, String> = map();
f["xx/4.0.dict"] = "LEFT-WALL: Wd+;\n<noun>: {D-} & (Wd- & Ss+);\nthe: D+;\ndog: <noun>;\nruns: Ss-;\n<NUMBERS>: D+;\n";
f["xx/4.0.regex"] = "<NUMBERS>: /^[0-9]+$/\n";
match (links_compile(f, "xx")) {
  Ok(g) => {
    print(links_load("lib-links", g));
    print(links_load("lib-links", g));
    print(links_load("lib-links", bytes("12345678")));
    print(links_load("lib-links-other", bytes("12345678")));
    print(links_names("lib-links"), links_names("lib-links-none"));
    print(links_entries("lib-links", "dog"), links_entries("lib-links", "cat"), links_entries("lib-links-none", "dog"));
    print(links_class("lib-links", "12"), links_class("lib-links", "dog"), links_class("lib-links-none", "12"));
    print(links_acceptable("lib-links", 4, [0, 1, 2], [2, 2, 3], ["Wd", "D", "Ss"]), links_acceptable("lib-links", 4, [0], [2, 3], ["Wd"]));
    print(links_acceptable("lib-links-none", 1, [], [], []), len(unwrap_or(links_dictionary("lib-links"), [])) > 0, links_dictionary("lib-links-none"));
    print(len(unwrap_or(links_sentences("lib-links", "the dog runs"), [])) > 0, links_sentences("lib-links-none", "x"));
    print(links_reader("lib-links"));
    print(links_space("lib-links-none"));
    print(links_space("lib-links"));
    match (links_reader("lib-links")) {
      Ok(r) => {
        match (read_links(r, "the dog runs\n12 dog runs")) {
          Ok(found) => {
            for s in found {
              print(s.start, s.end, s.left_out, s.cost, s.read, s.passes, s.checked, s.whole);
              for w in s.words {
                print(w.form, w.start, w.end, w.entries, w.guessed);
              }
              for l in s.links {
                print(l.left, l.right, l.label, l.head, l.sure);
              }
            }
          }
          Err(e) => {
            print(e);
          }
        }
      }
      Err(e) => {
        print(e);
      }
    }
  }
  Err(e) => {
    print(e);
  }
}
f["xx/4.0.dict"] = "x: (A+";
print(links_compile(f, "xx"));
)cf",
               {"Ok",
                "Ok",
                "Err(the name `lib-links` holds another link grammar already)",
                "Err(not a link grammar: it does not begin as one at byte 0)",
                "Ok([W, D, S]) Err(no link grammar is loaded under the name `lib-links-none`)",
                "Ok([dog]) Ok([]) Err(no link grammar is loaded under the name `lib-links-none`)",
                "Ok(<NUMBERS>) Ok() Err(no link grammar is loaded under the name `lib-links-none`)",
                "Ok(true) Err(`links_acceptable` needs two ends and a name for each link)",
                "Err(no link grammar is loaded under the name `lib-links-none`) true Err(no link grammar is loaded under the name `lib-links-none`)",
                "true Err(no link grammar is loaded under the name `lib-links-none`)",
                "Err(the space LinkDictionary holds no dictionary: `links_space` puts one in, `load_bytes` a saved one)",
                "Err(no link grammar is loaded under the name `lib-links-none`)",
                "Ok(42)",
                "0 12 [] 0 true true true true",
                "LEFT-WALL 0 0 [LEFT-WALL] false",
                "the 0 3 [the] false",
                "dog 4 7 [dog] false",
                "runs 8 12 [runs] false",
                "0 2 Wd 0 true",
                "1 2 D 0 true",
                "2 3 Ss 0 true",
                "13 24 [] 0 true true true true",
                "LEFT-WALL 13 13 [LEFT-WALL] false",
                "12 13 15 [<NUMBERS>] true",
                "dog 16 19 [dog] false",
                "runs 20 24 [runs] false",
                "0 2 Wd 0 true",
                "1 2 D 0 true",
                "2 3 Ss 0 true",
                "Err(xx/4.0.dict, line 1: a formula that ends without ;)"});
  CHECK_EQ(first_error("def f() -> Bool {\n  return is_ok(links_load(\"a\", bytes(\"b\")));\n}\n"), std::string("E0401"));
  CHECK_EQ(first_error("let g = links_sentences(1, \"b\");\n"), std::string("E0302"));
  CHECK_EQ(first_error("let g = links_compile(1, \"b\");\n"), std::string("E0302"));
  CHECK_EQ(first_error("let g = links_names(1);\n"), std::string("E0302"));
  CHECK_EQ(first_error("let g = links_entries(\"a\", 1);\n"), std::string("E0302"));
  CHECK_EQ(first_error("let g = links_class(\"a\", 1);\n"), std::string("E0302"));
  CHECK_EQ(first_error("let g = links_dictionary(1);\n"), std::string("E0302"));
  CHECK_EQ(first_error("let g = links_acceptable(\"a\", 1, [1], [2], [3]);\n"), std::string("E0302"));
}

TEST(library, the_reference_names_everything_a_module_offers) {
  // The library section of docs/language.md: every function, struct and constant a module
  // offers (what is not `private`) is written there: functions, structs, enums and constants.
  // A function of a type is found as `Type.name(` or, called on a value, as `.name(`.
  std::ifstream in(std::filesystem::path(CONFORMA_DOCS_DIR) / "language.md", std::ios::binary);
  const std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const std::size_t from = all.find("\n## The library\n");
  const std::size_t to = all.find("\n## Files and streams\n");
  CHECK_MSG(from != std::string::npos && to != std::string::npos && from < to, "the library section of docs/language.md was not found");
  if (from == std::string::npos || to == std::string::npos || from >= to) return;
  const std::string text = all.substr(from, to - from);
  std::size_t names = 0;
  for (const LibraryModule& m : library_modules()) {
    CHECK_MSG(text.find("`" + std::string(m.name) + "`") != std::string::npos, std::string(m.name) << " is not in the reference");
    std::vector<Diagnostic> diagnostics;
    const auto program = parse(m.text, diagnostics);
    for (const ast::Item& item : program->items) {
      bool found = true;
      std::string name;
      if (item.kind == ast::Item::Kind::Func || item.kind == ast::Item::Kind::Generic) {
        if (item.func->is_private) continue;
        name = item.func->name;
        const std::size_t dot = name.find('.');
        found = text.find("`" + name + "(") != std::string::npos ||
                (dot != std::string::npos && text.find(name.substr(dot) + "(") != std::string::npos);
      } else if (item.kind == ast::Item::Kind::Struct) {
        if (item.record->is_private) continue;
        name = item.record->name;
        found = text.find("`" + name + "`") != std::string::npos;
      } else if (item.kind == ast::Item::Kind::Enum) {
        if (item.choice->is_private) continue;
        name = item.choice->name;
        found = text.find("`" + name + "`") != std::string::npos;
      } else if (item.kind == ast::Item::Kind::Const) {
        if (item.constant->is_private) continue;
        name = item.constant->name;
        found = text.find("`" + name + "`") != std::string::npos;
      } else {
        continue;
      }
      ++names;
      CHECK_MSG(found, "`" << name << "` of " << std::string(m.name) << " is not in the reference");
    }
  }
  CHECK(names >= 100);
}
