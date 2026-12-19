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

// --- every module -----------------------------------------------------------------------------

TEST(library, the_reference_names_everything_a_module_offers) {
  // The library section of docs/language.md: every function, struct and constant a module
  // offers (what is not `private`) is written there. A function of a type is found as
  // `Type.name(` or, called on a value, as `.name(`.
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
