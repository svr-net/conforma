// The library that comes with the language. Its modules are written in Conforma and held
// here as text: `import "std:list";` joins one to a program like a file of the program's
// own, so its functions are checked, run and compiled like any others. Nothing of it is
// in a program that does not import it, and a function with type parameters is made only
// for the types a program uses it with.
//
// Each text is in canonical form (`conforma fmt`); `conforma lib std:list` prints one.
#include "conforma/ast.hpp"

namespace conforma {

namespace {

const char kList[] = R"conforma(// std:list - working on lists.
//
// Each function is made for the types and the functions it is used with, so a call costs
// what the loop written by hand costs. A function that gives a list back makes a new
// one; one that takes its list `inout` changes the caller's own.
//
// Calls `f` with each item, first to last.
def each<T>(xs: List<T>, f: Fn(T)) {
  for x in xs {
    f(x);
  }
}

// What `f` gives for each item, in order.
def collect<T, U>(xs: List<T>, f: Fn(T) -> U) -> List<U> {
  var out: List<U> = [];
  for x in xs {
    out.append(f(x));
  }
  return out;
}

// The items `test` holds for, in order.
def keep<T>(xs: List<T>, test: Fn(T) -> Bool) -> List<T> {
  var out: List<T> = [];
  for x in xs {
    if (test(x)) {
      out.append(x);
    }
  }
  return out;
}

// One value worked out of all items: `step(step(start, xs[0]), xs[1]) ...`.
def fold<T, A>(xs: List<T>, start: A, step: Fn(A, T) -> A) -> A {
  var acc = start;
  for x in xs {
    acc = step(acc, x);
  }
  return acc;
}

// Whether `test` holds for at least one item; stops at the first.
def any<T>(xs: List<T>, test: Fn(T) -> Bool) -> Bool {
  for x in xs {
    if (test(x)) {
      return true;
    }
  }
  return false;
}

// Whether `test` holds for every item; stops at the first it does not hold for.
def all<T>(xs: List<T>, test: Fn(T) -> Bool) -> Bool {
  for x in xs {
    if (!test(x)) {
      return false;
    }
  }
  return true;
}

// How many items `test` holds for.
def count<T>(xs: List<T>, test: Fn(T) -> Bool) -> Int {
  var n = 0;
  for x in xs {
    if (test(x)) {
      n += 1;
    }
  }
  return n;
}

// The first item `test` holds for.
def find<T>(xs: List<T>, test: Fn(T) -> Bool) -> Option<T> {
  for x in xs {
    if (test(x)) {
      return Some(x);
    }
  }
  return None;
}

// Where the first item `test` holds for stands.
def find_index<T>(xs: List<T>, test: Fn(T) -> Bool) -> Option<Int> {
  for i in 0 .. len(xs) {
    if (test(xs[i])) {
      return Some(i);
    }
  }
  return None;
}

// Where the first item equal to `item` stands.
def index_of<T>(xs: List<T>, item: T) -> Option<Int> {
  for i in 0 .. len(xs) {
    if (xs[i] == item) {
      return Some(i);
    }
  }
  return None;
}

// Whether an item equal to `item` is in the list.
def contains<T>(xs: List<T>, item: T) -> Bool {
  for x in xs {
    if (x == item) {
      return true;
    }
  }
  return false;
}

// The first item, the last item; `None` of an empty list.
def first<T>(xs: List<T>) -> Option<T> {
  if (len(xs) == 0) {
    return None;
  }
  return Some(xs[0]);
}

def last<T>(xs: List<T>) -> Option<T> {
  if (len(xs) == 0) {
    return None;
  }
  return Some(xs[len(xs) - 1]);
}

// The items of `a`, then those of `b`.
def concat<T>(a: List<T>, b: List<T>) -> List<T> {
  var out = a;
  for x in b {
    out.append(x);
  }
  return out;
}

// Turns the caller's list around where it is.
def reverse<T>(inout xs: List<T>) {
  var i = 0;
  var j = len(xs) - 1;
  while (i < j) {
    let kept = xs[i];
    xs[i] = xs[j];
    xs[j] = kept;
    i += 1;
    j -= 1;
  }
}

// The items last to first, as a new list.
def reversed<T>(xs: List<T>) -> List<T> {
  var out = xs;
  reverse(inout out);
  return out;
}

// The integers from `from` up to, not including, `to`.
def range(from: Int, to: Int) -> List<Int> {
  var out: List<Int> = [];
  for i in from .. to {
    out.append(i);
  }
  return out;
}

// Sorts the caller's list where it is, by `less(a, b)`: whether `a` comes before `b`.
// Items neither of which comes before the other keep the order they had (a merge sort:
// n log n calls of `less`, one copy of the list per pass).
def sort_by<T>(inout xs: List<T>, less: Fn(T, T) -> Bool) {
  let n = len(xs);
  var width = 1;
  while (width < n) {
    let from = xs;
    var lo = 0;
    while (lo < n) {
      let mid = min(lo + width, n);
      let hi = min(lo + 2 * width, n);
      var i = lo;
      var j = mid;
      var k = lo;
      while (i < mid && j < hi) {
        if (less(from[j], from[i])) {
          xs[k] = from[j];
          j += 1;
        } else {
          xs[k] = from[i];
          i += 1;
        }
        k += 1;
      }
      while (i < mid) {
        xs[k] = from[i];
        i += 1;
        k += 1;
      }
      while (j < hi) {
        xs[k] = from[j];
        j += 1;
        k += 1;
      }
      lo += 2 * width;
    }
    width *= 2;
  }
}

// Sorts the caller's list where it is, smallest first, by `<`.
def sort<T>(inout xs: List<T>) {
  sort_by(inout xs, fn(a, b) => a < b);
}

// The same as new lists.
def sorted<T>(xs: List<T>) -> List<T> {
  var out = xs;
  sort(inout out);
  return out;
}

def sorted_by<T>(xs: List<T>, less: Fn(T, T) -> Bool) -> List<T> {
  var out = xs;
  sort_by(inout out, less);
  return out;
}

// Whether no item is smaller than the one before it.
def is_sorted<T>(xs: List<T>) -> Bool {
  for i in 1 .. len(xs) {
    if (xs[i] < xs[i - 1]) {
      return false;
    }
  }
  return true;
}

// In a sorted list: where the first item not smaller than `item` stands (`len(xs)` if
// every item is smaller). Halves the list each step.
def lower_bound<T>(xs: List<T>, item: T) -> Int {
  var lo = 0;
  var hi = len(xs);
  while (lo < hi) {
    let mid = lo + (hi - lo) / 2;
    if (xs[mid] < item) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return lo;
}

// In a sorted list: where an item equal to `item` stands.
def binary_search<T>(xs: List<T>, item: T) -> Option<Int> {
  let at = lower_bound(xs, item);
  if (at < len(xs) && xs[at] == item) {
    return Some(at);
  }
  return None;
}

// The list without the items that repeat the one before them: of a sorted list, each
// value once.
def dedup<T>(xs: List<T>) -> List<T> {
  var out: List<T> = [];
  for i in 0 .. len(xs) {
    if (i == 0 || !(xs[i] == xs[i - 1])) {
      out.append(xs[i]);
    }
  }
  return out;
}

// The largest and the smallest item by `<`; `None` of an empty list.
def largest<T>(xs: List<T>) -> Option<T> {
  if (len(xs) == 0) {
    return None;
  }
  var best = xs[0];
  for x in xs {
    if (best < x) {
      best = x;
    }
  }
  return Some(best);
}

def smallest<T>(xs: List<T>) -> Option<T> {
  if (len(xs) == 0) {
    return None;
  }
  var best = xs[0];
  for x in xs {
    if (x < best) {
      best = x;
    }
  }
  return Some(best);
}
)conforma";

const char kText[] = R"conforma(// std:text - working on strings.
//
// A string is UTF-8. Positions and lengths count bytes, as `len` and `slice` do; the
// functions that look at letters (`upper`, `lower`, `trim`) know the ASCII ones.
//
// Whether `s` begins with `head`, ends with `tail`.
def starts_with(s: String, head: String) -> Bool {
  return len(head) <= len(s) && slice(s, 0, len(head)) == head;
}

def ends_with(s: String, tail: String) -> Bool {
  return len(tail) <= len(s) && slice(s, len(s) - len(tail), len(s)) == tail;
}

// Where `part` first stands in `s` at or after the byte `from`.
def find_from(s: String, part: String, from: Int) -> Option<Int> {
  let hay = bytes(s);
  let needle = bytes(part);
  let n = len(hay);
  let m = len(needle);
  var at = max(from, 0);
  while (at + m <= n) {
    var k = 0;
    while (k < m && hay[at + k] == needle[k]) {
      k += 1;
    }
    if (k == m) {
      return Some(at);
    }
    at += 1;
  }
  return None;
}

// Where `part` first stands in `s`; whether it does.
def find_text(s: String, part: String) -> Option<Int> {
  return find_from(s, part, 0);
}

def contains_text(s: String, part: String) -> Bool {
  return is_some(find_from(s, part, 0));
}

// The parts of `s` between each `sep`: one part more than there are separators, so
// "a,,b" gives "a", "" and "b". An empty `sep` gives `s` whole.
def split(s: String, sep: String) -> List<String> {
  var out: List<String> = [];
  if (len(sep) == 0) {
    out.append(s);
    return out;
  }
  var from = 0;
  var searching = true;
  while (searching) {
    match (find_from(s, sep, from)) {
      Some(at) => {
        out.append(slice(s, from, at));
        from = at + len(sep);
      }
      None => {
        out.append(slice(s, from, len(s)));
        searching = false;
      }
    }
  }
  return out;
}

// The lines of a text: split at each line end, a carriage return before it dropped; a
// last line without an end counts, an end at the very end starts no empty line.
def lines(s: String) -> List<String> {
  var out: List<String> = [];
  for line in split(s, "\n") {
    if (ends_with(line, "\r")) {
      out.append(slice(line, 0, len(line) - 1));
    } else {
      out.append(line);
    }
  }
  if (len(out) > 0 && len(out[len(out) - 1]) == 0) {
    let dropped = out.pop();
  }
  return out;
}

// The parts with `sep` between them.
def join(parts: List<String>, sep: String) -> String {
  var out: Bytes = [];
  let between = bytes(sep);
  for i in 0 .. len(parts) {
    if (i > 0) {
      for b in between {
        out.append(b);
      }
    }
    for b in bytes(parts[i]) {
      out.append(b);
    }
  }
  return text(out);
}

// `s` written `times` times.
def repeat(s: String, times: Int) -> String {
  var out: Bytes = [];
  let piece = bytes(s);
  for i in 0 .. times {
    for b in piece {
      out.append(b);
    }
  }
  return text(out);
}

// `s` with every `from` turned into `to`, left to right. An empty `from` changes nothing.
def replace(s: String, from: String, to: String) -> String {
  if (len(from) == 0) {
    return s;
  }
  return join(split(s, from), to);
}

// Whether a byte is a space, a tab, a line end or a carriage return; a digit; a letter.
def is_space(b: U8) -> Bool {
  return b == 32 || b == 9 || b == 10 || b == 13;
}

def is_digit(b: U8) -> Bool {
  return b >= 48 && b <= 57;
}

def is_letter(b: U8) -> Bool {
  return b >= 65 && b <= 90 || b >= 97 && b <= 122;
}

// `s` without the spaces, tabs and line ends at its start, at its end, at both.
def trim_start(s: String) -> String {
  let data = bytes(s);
  var from = 0;
  while (from < len(data) && is_space(data[from])) {
    from += 1;
  }
  return slice(s, from, len(s));
}

def trim_end(s: String) -> String {
  let data = bytes(s);
  var to = len(data);
  while (to > 0 && is_space(data[to - 1])) {
    to -= 1;
  }
  return slice(s, 0, to);
}

def trim(s: String) -> String {
  return trim_start(trim_end(s));
}

// `s` with its ASCII letters in upper case, in lower case; other bytes as they are.
def upper(s: String) -> String {
  var data = bytes(s);
  for i in 0 .. len(data) {
    if (data[i] >= 97 && data[i] <= 122) {
      data[i] = data[i] - 32;
    }
  }
  return text(data);
}

def lower(s: String) -> String {
  var data = bytes(s);
  for i in 0 .. len(data) {
    if (data[i] >= 65 && data[i] <= 90) {
      data[i] = data[i] + 32;
    }
  }
  return text(data);
}

// `s` with `fill` in front, or behind, until it is `width` bytes long. `fill` is one
// byte; a longer `s` is given back as it is.
def pad_left(s: String, width: Int, fill: String) -> String {
  if (len(fill) == 0 || len(s) >= width) {
    return s;
  }
  return repeat(slice(fill, 0, 1), width - len(s)) + s;
}

def pad_right(s: String, width: Int, fill: String) -> String {
  if (len(fill) == 0 || len(s) >= width) {
    return s;
  }
  return s + repeat(slice(fill, 0, 1), width - len(s));
}

// The integer a string of digits writes, with `-` or `+` in front if it has one. `None`
// for anything else: no digits, another character, spaces, a number outside `Int`.
def parse_int(s: String) -> Option<Int> {
  let data = bytes(s);
  let n = len(data);
  var at = 0;
  var negative = false;
  if (n > 0 && (data[0] == 45 || data[0] == 43)) {
    negative = data[0] == 45;
    at = 1;
  }
  if (at == n) {
    return None;
  }
  // Counted downwards: the most negative Int has no positive twin.
  let lowest = -9223372036854775807 - 1;
  var value = 0;
  while (at < n) {
    if (!is_digit(data[at])) {
      return None;
    }
    let digit = int(data[at]) - 48;
    if (value < (lowest + digit) / 10) {
      return None;
    }
    value = value * 10 - digit;
    at += 1;
  }
  if (negative) {
    return Some(value);
  }
  if (value == lowest) {
    return None;
  }
  return Some(-value);
}
)conforma";

}  // namespace

const std::vector<LibraryModule>& library_modules() {
  static const std::vector<LibraryModule> modules = {
      {"std:list", kList},
      {"std:text", kText},
  };
  return modules;
}

}  // namespace conforma
