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

// What `f` gives for each item, in order, as `collect` gives it. A compiled program with a
// pool of threads (`system { threads: 4 }`) shares the calls out among them, so `f` gives a
// value and does nothing else: it has no effect, does not print, uses no qubit, changes no
// variable around it and calls no function kept as a value (E0327).
def par_collect<T, U>(xs: List<T>, f: Fn(T) -> U) -> List<U> {
  var out: List<U> = [];
  for x in xs {
    out.append(f(x));
  }
  return out;
}

// What `f` gives for each integer from `from` up to, not including, `to`, in order: what
// `par_collect(range(from, to), f)` gives, and that call is this one, so the list of the
// integers is never made. Its calls are shared out as those of `par_collect` are.
def par_collect_range<U>(from: Int, to: Int, f: Fn(Int) -> U) -> List<U> {
  var out: List<U> = [];
  for i in from .. to {
    out.append(f(i));
  }
  return out;
}

// One value worked out of all items, in parts. The parts are decided by the number of items
// alone: up to 1024 items make one part; more make at most 1024 parts of equal size, the
// last one shorter. Each part is folded with `step` from `init`, and the values of the parts
// are joined first to last with `combine`. A compiled program with a pool of threads folds
// the parts on its threads, and the value is the same on any number of threads, Floats
// included. `step` and `combine` give a value and do nothing else (E0327).
def par_fold<T, A>(xs: List<T>, init: A, step: Fn(A, T) -> A, combine: Fn(A, A) -> A) -> A {
  let n = len(xs);
  let size = max(1024, (n + 1023) / 1024);
  var parts: List<A> = [];
  var start = 0;
  while (start < n) {
    var acc = init;
    for i in start .. min(n, start + size) {
      acc = step(acc, xs[i]);
    }
    parts.append(acc);
    start += size;
  }
  var total = init;
  var first = true;
  for part in parts {
    if (first) {
      total = part;
      first = false;
    } else {
      total = combine(total, part);
    }
  }
  return total;
}

// `par_fold` over the integers from `from` up to, not including, `to`: what
// `par_fold(range(from, to), init, step, combine)` gives, and that call is this one, so the
// list of the integers is never made.
def par_fold_range<A>(from: Int, to: Int, init: A, step: Fn(A, Int) -> A, combine: Fn(A, A) -> A) -> A {
  let n = max(0, to - from);
  let size = max(1024, (n + 1023) / 1024);
  var parts: List<A> = [];
  var start = 0;
  while (start < n) {
    var acc = init;
    for i in from + start .. from + min(n, start + size) {
      acc = step(acc, i);
    }
    parts.append(acc);
    start += size;
  }
  var total = init;
  var first = true;
  for part in parts {
    if (first) {
      total = part;
      first = false;
    } else {
      total = combine(total, part);
    }
  }
  return total;
}

// Calls `f` with each item. A compiled program with a pool of threads shares the calls out
// among them, in no fixed order, so `f` does nothing but give a value it drops, or change an
// `Atomic` (E0327).
def par_for<T>(xs: List<T>, f: Fn(T)) {
  for x in xs {
    f(x);
  }
}

// `par_for` over the integers from `from` up to, not including, `to`: what
// `par_for(range(from, to), f)` does, and that call is this one, so the list of the integers
// is never made.
def par_for_range(from: Int, to: Int, f: Fn(Int)) {
  for i in from .. to {
    f(i);
  }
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
def sort<T: Ordered>(inout xs: List<T>) {
  sort_by(inout xs, fn(a, b) => a < b);
}

// The same as new lists.
def sorted<T: Ordered>(xs: List<T>) -> List<T> {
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
def is_sorted<T: Ordered>(xs: List<T>) -> Bool {
  for i in 1 .. len(xs) {
    if (xs[i] < xs[i - 1]) {
      return false;
    }
  }
  return true;
}

// In a sorted list: where the first item not smaller than `item` stands (`len(xs)` if
// every item is smaller). Halves the list each step.
def lower_bound<T: Ordered>(xs: List<T>, item: T) -> Int {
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
def binary_search<T: Ordered>(xs: List<T>, item: T) -> Option<Int> {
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
def largest<T: Ordered>(xs: List<T>) -> Option<T> {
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

def smallest<T: Ordered>(xs: List<T>) -> Option<T> {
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

const char kMap[] = R"conforma(// std:map - working on maps.
//
// A map keeps its entries in the order their keys were first set, and every function here
// walks them in that order. A function that gives a map back makes a new one. The names
// follow std:list, with what they work on at the end where a list has the plain name
// (`keep_entries`, `collect_values`), so both modules can be imported side by side.
//
// The value at `key`, or `otherwise` when the map has no such key.
def get_or<K, V>(m: Map<K, V>, key: K, otherwise: V) -> V {
  if (has(m, key)) {
    return m[key];
  }
  return otherwise;
}

// Calls `f` with each key and its value.
def each_entry<K, V>(m: Map<K, V>, f: Fn(K, V)) {
  for k in keys(m) {
    f(k, m[k]);
  }
}

// The entries `test` holds for.
def keep_entries<K, V>(m: Map<K, V>, test: Fn(K, V) -> Bool) -> Map<K, V> {
  var out: Map<K, V> = map();
  for k in keys(m) {
    if (test(k, m[k])) {
      out[k] = m[k];
    }
  }
  return out;
}

// The same keys, each with what `f` gives for its value.
def collect_values<K, V, U>(m: Map<K, V>, f: Fn(V) -> U) -> Map<K, U> {
  var out: Map<K, U> = map();
  for k in keys(m) {
    out[k] = f(m[k]);
  }
  return out;
}

// One value worked out of all entries: `step(step(start, k0, v0), k1, v1) ...`.
def fold_entries<K, V, A>(m: Map<K, V>, start: A, step: Fn(A, K, V) -> A) -> A {
  var acc = start;
  for k in keys(m) {
    acc = step(acc, k, m[k]);
  }
  return acc;
}

// Whether `test` holds for at least one entry, for every entry; for how many.
def any_entry<K, V>(m: Map<K, V>, test: Fn(K, V) -> Bool) -> Bool {
  for k in keys(m) {
    if (test(k, m[k])) {
      return true;
    }
  }
  return false;
}

def all_entries<K, V>(m: Map<K, V>, test: Fn(K, V) -> Bool) -> Bool {
  for k in keys(m) {
    if (!test(k, m[k])) {
      return false;
    }
  }
  return true;
}

def count_entries<K, V>(m: Map<K, V>, test: Fn(K, V) -> Bool) -> Int {
  var n = 0;
  for k in keys(m) {
    if (test(k, m[k])) {
      n += 1;
    }
  }
  return n;
}

// The key of the first entry `test` holds for.
def find_key<K, V>(m: Map<K, V>, test: Fn(K, V) -> Bool) -> Option<K> {
  for k in keys(m) {
    if (test(k, m[k])) {
      return Some(k);
    }
  }
  return None;
}

// The key of the first entry whose value equals `value`.
def key_of<K, V>(m: Map<K, V>, value: V) -> Option<K> {
  for k in keys(m) {
    if (m[k] == value) {
      return Some(k);
    }
  }
  return None;
}

// The entries of `a` and of `b` in one map: those of `a` first, then the keys only `b`
// has. Where both have a key, the value is that of `b`.
def merge<K, V>(a: Map<K, V>, b: Map<K, V>) -> Map<K, V> {
  var out = a;
  for k in keys(b) {
    out[k] = b[k];
  }
  return out;
}

// The same, but where both have a key the value is `both(value in a, value in b)`.
def merge_with<K, V>(a: Map<K, V>, b: Map<K, V>, both: Fn(V, V) -> V) -> Map<K, V> {
  var out = a;
  for k in keys(b) {
    if (has(a, k)) {
      out[k] = both(a[k], b[k]);
    } else {
      out[k] = b[k];
    }
  }
  return out;
}

// A map from two lists: `ks[i]` to `vs[i]`, as far as the shorter list goes. A key that
// comes twice keeps its first place and its last value.
def from_lists<K, V>(ks: List<K>, vs: List<V>) -> Map<K, V> {
  var out: Map<K, V> = map();
  for i in 0 .. min(len(ks), len(vs)) {
    out[ks[i]] = vs[i];
  }
  return out;
}

// The values as keys and the keys as values. A value that comes twice keeps its last key.
def invert<K, V>(m: Map<K, V>) -> Map<V, K> {
  var out: Map<V, K> = map();
  for k in keys(m) {
    out[m[k]] = k;
  }
  return out;
}

// The items of a list under what `key` gives for each: every key with the list of its
// items, in the order they came.
def group_by<T, K>(xs: List<T>, key: Fn(T) -> K) -> Map<K, List<T>> {
  var out: Map<K, List<T>> = map();
  for x in xs {
    let k = key(x);
    if (!has(out, k)) {
      out[k] = [];
    }
    out[k].append(x);
  }
  return out;
}

// How many items of a list give each key.
def count_by<T, K>(xs: List<T>, key: Fn(T) -> K) -> Map<K, Int> {
  var out: Map<K, Int> = map();
  for x in xs {
    let k = key(x);
    if (has(out, k)) {
      out[k] += 1;
    } else {
      out[k] = 1;
    }
  }
  return out;
}

// The items of a list by what `key` gives for each. Of two items with one key the later
// one stays.
def index_by<T, K>(xs: List<T>, key: Fn(T) -> K) -> Map<K, T> {
  var out: Map<K, T> = map();
  for x in xs {
    out[key(x)] = x;
  }
  return out;
}
)conforma";

const char kSet[] = R"conforma(// std:set - a set of values, each held once.
//
// A set keeps its values in the order they were first added, and every function here
// walks them in that order. A value is what a map's key may be: an integer, a String, a
// Bool, or a struct, an enum, an Option, a Result or a List made of them. A map holds the
// values, so adding one, looking one up and taking one out take about the same time
// however large the set is. `T: Key` says so: a set of a type that cannot be a map's key is
// refused where it is written (E0324). Two sets are equal (`==`) when they hold the same values, in
// whatever order.
//
// `var seen: Set<String> = empty_set();`, then `seen.add("a")`, `seen.has("a")`.
struct Set<T: Key> {
  private held: Map<T, Bool>,
}

// A set with no values.
def empty_set<T: Key>() -> Set<T> {
  return Set(map());
}

// The items of a list, each once, in the order of their first place in it.
def set_of<T: Key>(xs: List<T>) -> Set<T> {
  var out: Set<T> = empty_set();
  for x in xs {
    out.held[x] = true;
  }
  return out;
}

// Puts `x` in the set: true when it was not there before.
def Set.add<T: Key>(inout s: Set<T>, x: T) -> Bool {
  if (has(s.held, x)) {
    return false;
  }
  s.held[x] = true;
  return true;
}

// Puts each item of `xs` in the set: how many were not there before.
def Set.add_all<T: Key>(inout s: Set<T>, xs: List<T>) -> Int {
  var added = 0;
  for x in xs {
    if (!has(s.held, x)) {
      s.held[x] = true;
      added += 1;
    }
  }
  return added;
}

// Takes `x` out of the set: true when it was there.
def Set.remove<T: Key>(inout s: Set<T>, x: T) -> Bool {
  return erase(s.held, x);
}

// Takes every value out.
def Set.clear<T: Key>(inout s: Set<T>) {
  clear(s.held);
}

// Is `x` in the set?
def Set.has<T: Key>(s: Set<T>, x: T) -> Bool {
  return has(s.held, x);
}

// How many values the set holds.
def Set.size<T: Key>(s: Set<T>) -> Int {
  return len(s.held);
}

def Set.is_empty<T: Key>(s: Set<T>) -> Bool {
  return len(s.held) == 0;
}

// The values, in the order they were first added.
def Set.values<T: Key>(s: Set<T>) -> List<T> {
  return keys(s.held);
}

// The values of `a`, then those of `b` that `a` does not hold.
def Set.union<T: Key>(a: Set<T>, b: Set<T>) -> Set<T> {
  var out = a;
  for x in keys(b.held) {
    out.held[x] = true;
  }
  return out;
}

// The values of `a` that `b` holds too, in the order of `a`.
def Set.intersection<T: Key>(a: Set<T>, b: Set<T>) -> Set<T> {
  var out: Set<T> = empty_set();
  for x in keys(a.held) {
    if (has(b.held, x)) {
      out.held[x] = true;
    }
  }
  return out;
}

// The values of `a` that `b` does not hold, in the order of `a`.
def Set.difference<T: Key>(a: Set<T>, b: Set<T>) -> Set<T> {
  var out: Set<T> = empty_set();
  for x in keys(a.held) {
    if (!has(b.held, x)) {
      out.held[x] = true;
    }
  }
  return out;
}

// Does `b` hold every value of `a`?
def Set.is_subset<T: Key>(a: Set<T>, b: Set<T>) -> Bool {
  for x in keys(a.held) {
    if (!has(b.held, x)) {
      return false;
    }
  }
  return true;
}

// Do `a` and `b` hold no value in common?
def Set.is_disjoint<T: Key>(a: Set<T>, b: Set<T>) -> Bool {
  for x in keys(a.held) {
    if (has(b.held, x)) {
      return false;
    }
  }
  return true;
}
)conforma";

const char kNum[] = R"conforma(// std:num - working on numbers.
//
// `Int` wraps when a result does not fit, as the integers of a fixed width do; the
// `checked_` functions and the `to_` conversions say so with `None` instead. A function
// with a type parameter is made for the number type it is used with: `Int`, `Float`,
// `F32`, or an integer of a fixed width. Built in, and so not here: `abs`, `min`, `max`, `pow`
// (of Floats), `floor`, `ceil`, `round`; `smallest` and `largest` of a list are in
// std:list.
//
// `x` kept within `lo` and `hi`: `lo` if it is smaller, `hi` if it is larger.
def clamp<T: Ordered>(x: T, lo: T, hi: T) -> T {
  if (x < lo) {
    return lo;
  }
  if (hi < x) {
    return hi;
  }
  return x;
}

// -1, 0 or 1: whether `x` is below zero, zero, or above it.
def sign<T: Number>(x: T) -> Int {
  if (x < 0) {
    return -1;
  }
  if (x > 0) {
    return 1;
  }
  return 0;
}

// The quotient rounded down, and the remainder that goes with it: it is 0 or has the
// sign of `b`. (`/` rounds towards zero and `%` has the sign of `a`.) So `div_floor(-7,
// 2)` is -4 and `mod_floor(-7, 2)` is 1. `b` is not zero.
def div_floor(a: Int, b: Int) -> Int {
  let q = a / b;
  if (a % b != 0 && (a < 0) != (b < 0)) {
    return q - 1;
  }
  return q;
}

def mod_floor(a: Int, b: Int) -> Int {
  let r = a % b;
  if (r != 0 && (r < 0) != (b < 0)) {
    return r + b;
  }
  return r;
}

// The largest whole number that divides both; never negative, and `gcd(0, 0)` is 0.
def gcd<T: Integer>(a: T, b: T) -> T {
  var x = a;
  var y = b;
  while (y != 0) {
    let r = x % y;
    x = y;
    y = r;
  }
  if (x < 0) {
    return 0 - x;
  }
  return x;
}

// The smallest number above zero that both divide; 0 if one of them is 0.
def lcm<T: Integer>(a: T, b: T) -> T {
  if (a == 0 || b == 0) {
    return 0;
  }
  let m = a / gcd(a, b) * b;
  if (m < 0) {
    return 0 - m;
  }
  return m;
}

// `base` multiplied by itself `exponent` times, by squaring: about log2(exponent)
// multiplications. `ipow(x, 0)` is 1. A negative `exponent` stops the program.
def ipow<T: Number>(base: T, exponent: Int) -> T {
  assert(exponent >= 0, "ipow takes an exponent of 0 or more");
  var result: T = 1;
  var square = base;
  var left = exponent;
  while (left > 0) {
    if (left % 2 == 1) {
      result = result * square;
    }
    left = left / 2;
    if (left > 0) {
      square = square * square;
    }
  }
  return result;
}

// All items added up, multiplied; 0 and 1 of an empty list.
def sum<T: Number>(xs: List<T>) -> T {
  var total: T = 0;
  for x in xs {
    total = total + x;
  }
  return total;
}

def product<T: Number>(xs: List<T>) -> T {
  var total: T = 1;
  for x in xs {
    total = total * x;
  }
  return total;
}

// `a + b`, `a - b`, `a * b` where the result is an `Int`; `None` where it does not fit.
def checked_add(a: Int, b: Int) -> Option<Int> {
  let r = a + b;
  if ((b >= 0) != (r >= a)) {
    return None;
  }
  return Some(r);
}

def checked_sub(a: Int, b: Int) -> Option<Int> {
  let r = a - b;
  if ((b >= 0) != (r <= a)) {
    return None;
  }
  return Some(r);
}

def checked_mul(a: Int, b: Int) -> Option<Int> {
  if (a == 0 || b == 0) {
    return Some(0);
  }
  let r = a * b;
  // The lowest Int times -1 wraps to itself, and dividing it back by -1 does too.
  if (r / b != a || (r < 0) != ((a < 0) != (b < 0))) {
    return None;
  }
  return Some(r);
}

// An `Int` as an integer of a fixed width; `None` where it is outside that width.
// (`u8(n)` and the others keep the low bits instead.)
def to_u8(n: Int) -> Option<U8> {
  if (n < 0 || n > 255) {
    return None;
  }
  return Some(u8(n));
}

def to_u16(n: Int) -> Option<U16> {
  if (n < 0 || n > 65535) {
    return None;
  }
  return Some(u16(n));
}

def to_u32(n: Int) -> Option<U32> {
  if (n < 0 || n > 4294967295) {
    return None;
  }
  return Some(u32(n));
}

def to_u64(n: Int) -> Option<U64> {
  if (n < 0) {
    return None;
  }
  return Some(u64(n));
}

def to_i8(n: Int) -> Option<I8> {
  if (n < -128 || n > 127) {
    return None;
  }
  return Some(i8(n));
}

def to_i16(n: Int) -> Option<I16> {
  if (n < -32768 || n > 32767) {
    return None;
  }
  return Some(i16(n));
}

def to_i32(n: Int) -> Option<I32> {
  if (n < -2147483648 || n > 2147483647) {
    return None;
  }
  return Some(i32(n));
}

// A `U64` as an `Int`; `None` above the largest `Int`. Every other integer of a fixed
// width fits: `int(x)`.
def to_int(n: U64) -> Option<Int> {
  if (n > 9223372036854775807) {
    return None;
  }
  return Some(int(n));
}

// The whole part of a `Float` as an `Int`: 2.9 gives 2 and -2.9 gives -2, as `int(x)`
// does. `None` for what `int(x)` stops the program on: a number outside `Int`, an
// infinity, not-a-number.
def truncated(x: Float) -> Option<Int> {
  if (x != x || x >= 9223372036854775808.0 || x < -9223372036854775808.0) {
    return None;
  }
  // So large that it is an even whole number: halved, converted and doubled, since `int`
  // itself takes numbers below 9.2e18 only.
  if (x >= 9.0e18 || x <= -9.0e18) {
    return Some(int(x / 2.0) * 2);
  }
  return Some(int(x));
}
)conforma";

const char kTime[] = R"conforma(// std:time - clocks and the calendar.
//
// Two clocks are built into the language, both read with the `io` effect. `clock_ns()`
// counts nanoseconds from a start of its own and never goes back: it says how long
// something took. `unix_ms()` is the time of day, in milliseconds since
// 1970-01-01T00:00:00Z; whoever sets the machine's clock can set it back.
//
// The calendar needs no clock. It is arithmetic on a Unix time - seconds since
// 1970-01-01T00:00:00Z, negative before - in UTC, in the Gregorian calendar carried back
// before its start, every day 86400 seconds long (a Unix time has no leap seconds).
//
// How long ago the reading `since` of `clock_ns()` was taken: in nanoseconds, and as a
// Duration (`elapsed(start) > 2s`, `elapsed(start) / 1ms`).
def elapsed_ns(since: Int) -> Int with io {
  return clock_ns() - since;
}

def elapsed(since: Int) -> Duration with io {
  return (clock_ns() - since) * 1ns;
}

// A moment in UTC by the calendar: `month` 1 .. 12, `day` 1 .. 31, `hour` 0 .. 23,
// `minute` and `second` 0 .. 59. Year 0 is the year before year 1, -1 the one before it.
struct DateTime {
  year: Int,
  month: Int,
  day: Int,
  hour: Int,
  minute: Int,
  second: Int,
}

// `a / b` and `a % b` rounded down, for a `b` above zero: what a count of days or of
// seconds before 1970 needs.
private def floor_div(a: Int, b: Int) -> Int {
  if (a % b < 0) {
    return a / b - 1;
  }
  return a / b;
}

private def floor_mod(a: Int, b: Int) -> Int {
  if (a % b < 0) {
    return a % b + b;
  }
  return a % b;
}

// Whether a year has 366 days: every fourth year, but of the years that end a century
// only every fourth.
def is_leap_year(year: Int) -> Bool {
  return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

// How many days a month has; 0 for a month that is not 1 .. 12.
def days_in_month(year: Int, month: Int) -> Int {
  if (month < 1 || month > 12) {
    return 0;
  }
  if (month == 2) {
    if (is_leap_year(year)) {
      return 29;
    }
    return 28;
  }
  if (month == 4 || month == 6 || month == 9 || month == 11) {
    return 30;
  }
  return 31;
}

// The days from 1970-01-01 to a date: 0 for that day, negative before it. A `day` past
// the end of its month counts on into the next month.
def days_from_date(year: Int, month: Int, day: Int) -> Int {
  // Years are counted from March, so that a leap day is the last day of its year, and in
  // spans of 400 years, each of which has 146097 days.
  var y = year;
  if (month <= 2) {
    y -= 1;
  }
  let era = floor_div(y, 400);
  let year_of_era = y - era * 400;
  let day_of_year = (153 * floor_mod(month + 9, 12) + 2) / 5 + day - 1;
  let day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  return era * 146097 + day_of_era - 719468;
}

// The date and the time of day of a Unix time.
def DateTime.from_unix(seconds: Int) -> DateTime {
  let days = floor_div(seconds, 86400);
  let rest = floor_mod(seconds, 86400);
  let z = days + 719468;
  let era = floor_div(z, 146097);
  let day_of_era = z - era * 146097;
  let year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
  let day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
  let shifted = (5 * day_of_year + 2) / 153;
  let day = day_of_year - (153 * shifted + 2) / 5 + 1;
  var month = shifted + 3;
  var year = year_of_era + era * 400;
  if (month > 12) {
    month -= 12;
    year += 1;
  }
  return DateTime(year, month, day, rest / 3600, rest % 3600 / 60, rest % 60);
}

// The Unix time of a moment: the reverse of `DateTime.from_unix`.
def DateTime.unix(t: DateTime) -> Int {
  return days_from_date(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.minute * 60 + t.second;
}

// Whether every part is in its range, and the day one that its month has.
def DateTime.is_valid(t: DateTime) -> Bool {
  return t.month >= 1 && t.month <= 12 && t.day >= 1 && t.day <= days_in_month(t.year, t.month) && t.hour >= 0 && t.hour <= 23 && t.minute >= 0 && t.minute <= 59 && t.second >= 0 && t.second <= 59;
}

// The day of the week: 1 for Monday up to 7 for Sunday.
def DateTime.weekday(t: DateTime) -> Int {
  // 1970-01-01 was a Thursday.
  return floor_mod(days_from_date(t.year, t.month, t.day) + 3, 7) + 1;
}

// `n` in decimal digits, with zeros in front up to `width` digits.
private def digits(n: Int, width: Int) -> String {
  var out = str(n);
  while (len(out) < width) {
    out = "0" + out;
  }
  return out;
}

// The ISO 8601 text of a moment: `2000-02-29T12:00:00Z`. The year has four digits, more
// if it needs them, and `-` in front if it is before year 0.
def DateTime.iso(t: DateTime) -> String {
  var year = digits(abs(t.year), 4);
  if (t.year < 0) {
    year = "-" + year;
  }
  return year + "-" + digits(t.month, 2) + "-" + digits(t.day, 2) + "T" + digits(t.hour, 2) + ":" + digits(t.minute, 2) + ":" + digits(t.second, 2) + "Z";
}

// The same of a Unix time.
def iso_of_unix(seconds: Int) -> String {
  return DateTime.from_unix(seconds).iso();
}

// The number the bytes `from` up to `to` of `data` write in decimal digits; `None` if
// one of them is not a digit.
private def number_at(data: Bytes, from: Int, to: Int) -> Option<Int> {
  var n = 0;
  for i in from .. to {
    if (data[i] < 48 || data[i] > 57) {
      return None;
    }
    n = n * 10 + int(data[i]) - 48;
  }
  return Some(n);
}

// The moment a text of exactly the form `2000-02-29T12:00:00Z` names: a year of four
// digits, whole seconds, UTC. `None` for any other text, and for a date or a time that
// does not exist (a 30th of February, an hour 24).
def DateTime.parse_iso(s: String) -> Option<DateTime> {
  let data = bytes(s);
  if (len(data) != 20 || data[4] != 45 || data[7] != 45 || data[10] != 84 || data[13] != 58 || data[16] != 58 || data[19] != 90) {
    return None;
  }
  let t = DateTime(try number_at(data, 0, 4), try number_at(data, 5, 7), try number_at(data, 8, 10), try number_at(data, 11, 13), try number_at(data, 14, 16), try number_at(data, 17, 19));
  if (!t.is_valid()) {
    return None;
  }
  return Some(t);
}

// The moment the machine's clock shows, in UTC.
def DateTime.now() -> DateTime with io {
  return DateTime.from_unix(unix_ms() / 1000);
}
)conforma";

const char kHash[] = R"conforma(// std:hash - hashes of bytes.
//
// `fnv1a` and `crc32` are fast and short, for tables and checks against accidents; `sha1`
// is the 160-bit hash that names a content (it is no longer safe against someone who makes
// two contents with one hash on purpose); `sha256` and `sha512` are safe against that, and
// `hmac_sha256` and `hmac_sha512` sign data with a secret key. Each can take its data a
// piece at a time, so a file is hashed without holding it.
//
// Where FNV-1a starts: the hash of no bytes.
const FNV1A_START: U64 = 0xcbf29ce484222325;

// The 64-bit FNV-1a hash of `data`, continued from the hash `h` of what came before.
def fnv1a_more(h: U64, data: Bytes) -> U64 {
  var out = h;
  for b in data {
    out = (out ^ u64(b)) * 0x100000001b3;
  }
  return out;
}

// The 64-bit FNV-1a hash of `data`.
def fnv1a(data: Bytes) -> U64 {
  return fnv1a_more(FNV1A_START, data);
}

// A SHA-1 hash being worked out: `Sha1.start()`, then `add` for each piece of the data in
// order, then `finish`. `rest` holds the bytes taken that do not fill a block of 64 yet,
// `taken` how many bytes were taken in all.
struct Sha1 {
  h0: U32,
  h1: U32,
  h2: U32,
  h3: U32,
  h4: U32,
  rest: Bytes,
  taken: Int,
}

private def rotl(x: U32, n: Int) -> U32 {
  return x << n | x >> 32 - n;
}

// Works the 64 bytes of `data` that start at `at` into the state.
// The schedule is an array of 80 words: a compiled program holds it where the function runs, so a block
// allocates nothing.
private def sha1_block(inout s: Sha1, data: Bytes, at: Int) {
  var w: Array<U32, 80> = [0; 80];
  for i in 0 .. 16 {
    let j = at + 4 * i;
    w[i] = u32(data[j]) << 24 | u32(data[j + 1]) << 16 | u32(data[j + 2]) << 8 | u32(data[j + 3]);
  }
  for i in 16 .. 80 {
    w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  }
  var a = s.h0;
  var b = s.h1;
  var c = s.h2;
  var d = s.h3;
  var e = s.h4;
  for i in 0 .. 80 {
    var f: U32 = b ^ c ^ d;
    var k: U32 = 0x6ed9eba1;
    if (i < 20) {
      f = b & c | ~b & d;
      k = 0x5a827999;
    } else {
      if (i >= 40 && i < 60) {
        f = b & c | b & d | c & d;
        k = 0x8f1bbcdc;
      }
      if (i >= 60) {
        k = 0xca62c1d6;
      }
    }
    let t = rotl(a, 5) + f + e + k + w[i];
    e = d;
    d = c;
    c = rotl(b, 30);
    b = a;
    a = t;
  }
  s.h0 += a;
  s.h1 += b;
  s.h2 += c;
  s.h3 += d;
  s.h4 += e;
}

def Sha1.start() -> Sha1 {
  return Sha1(0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0, [], 0);
}

// Takes the next piece of the data. What it holds on to is less than one block.
def Sha1.add(inout s: Sha1, data: Bytes) {
  s.taken += len(data);
  var at = 0;
  if (len(s.rest) > 0) {
    while (at < len(data) && len(s.rest) < 64) {
      s.rest.append(data[at]);
      at += 1;
    }
    if (len(s.rest) < 64) {
      return;
    }
    let block = s.rest;
    sha1_block(inout s, block, 0);
    s.rest = [];
  }
  while (at + 64 <= len(data)) {
    sha1_block(inout s, data, at);
    at += 64;
  }
  while (at < len(data)) {
    s.rest.append(data[at]);
    at += 1;
  }
}

// The hash of everything taken: 20 bytes. The state itself is not changed, so more may
// be added to it afterwards.
def Sha1.finish(s: Sha1) -> Bytes {
  var last = s;
  // The end of the data: a 1 bit, zeros up to 8 bytes before the end of a block, then
  // the count of bits in those 8 bytes, high byte first.
  var tail = s.rest;
  tail.append(0x80);
  while (len(tail) % 64 != 56) {
    tail.append(0);
  }
  let bits = u64(s.taken) * 8;
  for i in 0 .. 8 {
    tail.append(u8(bits >> 56 - 8 * i));
  }
  var at = 0;
  while (at < len(tail)) {
    sha1_block(inout last, tail, at);
    at += 64;
  }
  var out: Bytes = [];
  for word in [last.h0, last.h1, last.h2, last.h3, last.h4] {
    out.append(u8(word >> 24));
    out.append(u8(word >> 16));
    out.append(u8(word >> 8));
    out.append(u8(word));
  }
  return out;
}

// The SHA-1 hash of `data`: 20 bytes.
def sha1(data: Bytes) -> Bytes {
  var s = Sha1.start();
  s.add(data);
  return s.finish();
}

// A SHA-256 hash being worked out, as `Sha1` is: `Sha256.start()`, `add` for each piece,
// `finish`. `h` is the state, eight words.
struct Sha256 {
  h: List<U32>,
  rest: Bytes,
  taken: Int,
}

// The 64 round constants of SHA-256.
private const K256: List<U32> = [
  0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
  0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
  0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
  0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
  0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
  0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
  0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
  0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
];

// Works the 64 bytes of `data` that start at `at` into the state. The schedule is an array of
// 64 words, held where the function runs, and the state changes where it is: a block allocates
// nothing.
private def sha256_block(inout s: Sha256, k: List<U32>, data: Bytes, at: Int) {
  var w: Array<U32, 64> = [0; 64];
  for i in 0 .. 16 {
    let j = at + 4 * i;
    w[i] = u32(data[j]) << 24 | u32(data[j + 1]) << 16 | u32(data[j + 2]) << 8 | u32(data[j + 3]);
  }
  for i in 16 .. 64 {
    let x = w[i - 15];
    let y = w[i - 2];
    let s0 = rotate_right(x, 7) ^ rotate_right(x, 18) ^ x >> 3;
    let s1 = rotate_right(y, 17) ^ rotate_right(y, 19) ^ y >> 10;
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  var a = s.h[0];
  var b = s.h[1];
  var c = s.h[2];
  var d = s.h[3];
  var e = s.h[4];
  var f = s.h[5];
  var g = s.h[6];
  var hh = s.h[7];
  for i in 0 .. 64 {
    let t1 = hh + (rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25)) + (e & f ^ ~e & g) + k[i] + w[i];
    let t2 = (rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22)) + (a & b ^ a & c ^ b & c);
    hh = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }
  s.h[0] += a;
  s.h[1] += b;
  s.h[2] += c;
  s.h[3] += d;
  s.h[4] += e;
  s.h[5] += f;
  s.h[6] += g;
  s.h[7] += hh;
}

def Sha256.start() -> Sha256 {
  let h: List<U32> = [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19];
  return Sha256(h, [], 0);
}

// Takes the next piece of the data. What it holds on to is less than one block.
def Sha256.add(inout s: Sha256, data: Bytes) {
  s.taken += len(data);
  var at = 0;
  if (len(s.rest) + len(data) < 64) {
    for b in data {
      s.rest.append(b);
    }
    return;
  }
  if (len(s.rest) > 0) {
    while (len(s.rest) < 64) {
      s.rest.append(data[at]);
      at += 1;
    }
    let block = s.rest;
    sha256_block(inout s, K256, block, 0);
    s.rest = [];
  }
  while (at + 64 <= len(data)) {
    sha256_block(inout s, K256, data, at);
    at += 64;
  }
  while (at < len(data)) {
    s.rest.append(data[at]);
    at += 1;
  }
}

// The hash of everything taken: 32 bytes. The state itself is not changed, so more may
// be added to it afterwards.
def Sha256.finish(s: Sha256) -> Bytes {
  var last = s;
  // As for SHA-1: a 1 bit, zeros up to 8 bytes before the end of a block, the count of bits.
  var tail = s.rest;
  tail.append(0x80);
  while (len(tail) % 64 != 56) {
    tail.append(0);
  }
  let bits = u64(s.taken) * 8;
  for i in 0 .. 8 {
    tail.append(u8(bits >> 56 - 8 * i));
  }
  var at = 0;
  while (at < len(tail)) {
    sha256_block(inout last, K256, tail, at);
    at += 64;
  }
  var out: Bytes = [];
  for word in last.h {
    out.append(u8(word >> 24));
    out.append(u8(word >> 16));
    out.append(u8(word >> 8));
    out.append(u8(word));
  }
  return out;
}

// The SHA-256 hash of `data`: 32 bytes.
def sha256(data: Bytes) -> Bytes {
  var s = Sha256.start();
  s.add(data);
  return s.finish();
}

// A SHA-512 hash being worked out, as `Sha256` is, on words of 64 bits and blocks of 128
// bytes.
struct Sha512 {
  h: List<U64>,
  rest: Bytes,
  taken: Int,
}

// The 80 round constants of SHA-512.
private const K512: List<U64> = [
  0x428a2f98d728ae22, 0x7137449123ef65cd, 0xb5c0fbcfec4d3b2f, 0xe9b5dba58189dbbc,
  0x3956c25bf348b538, 0x59f111f1b605d019, 0x923f82a4af194f9b, 0xab1c5ed5da6d8118,
  0xd807aa98a3030242, 0x12835b0145706fbe, 0x243185be4ee4b28c, 0x550c7dc3d5ffb4e2,
  0x72be5d74f27b896f, 0x80deb1fe3b1696b1, 0x9bdc06a725c71235, 0xc19bf174cf692694,
  0xe49b69c19ef14ad2, 0xefbe4786384f25e3, 0x0fc19dc68b8cd5b5, 0x240ca1cc77ac9c65,
  0x2de92c6f592b0275, 0x4a7484aa6ea6e483, 0x5cb0a9dcbd41fbd4, 0x76f988da831153b5,
  0x983e5152ee66dfab, 0xa831c66d2db43210, 0xb00327c898fb213f, 0xbf597fc7beef0ee4,
  0xc6e00bf33da88fc2, 0xd5a79147930aa725, 0x06ca6351e003826f, 0x142929670a0e6e70,
  0x27b70a8546d22ffc, 0x2e1b21385c26c926, 0x4d2c6dfc5ac42aed, 0x53380d139d95b3df,
  0x650a73548baf63de, 0x766a0abb3c77b2a8, 0x81c2c92e47edaee6, 0x92722c851482353b,
  0xa2bfe8a14cf10364, 0xa81a664bbc423001, 0xc24b8b70d0f89791, 0xc76c51a30654be30,
  0xd192e819d6ef5218, 0xd69906245565a910, 0xf40e35855771202a, 0x106aa07032bbd1b8,
  0x19a4c116b8d2d0c8, 0x1e376c085141ab53, 0x2748774cdf8eeb99, 0x34b0bcb5e19b48a8,
  0x391c0cb3c5c95a63, 0x4ed8aa4ae3418acb, 0x5b9cca4f7763e373, 0x682e6ff3d6b2b8a3,
  0x748f82ee5defb2fc, 0x78a5636f43172f60, 0x84c87814a1f0ab72, 0x8cc702081a6439ec,
  0x90befffa23631e28, 0xa4506cebde82bde9, 0xbef9a3f7b2c67915, 0xc67178f2e372532b,
  0xca273eceea26619c, 0xd186b8c721c0c207, 0xeada7dd6cde0eb1e, 0xf57d4f7fee6ed178,
  0x06f067aa72176fba, 0x0a637dc5a2c898a6, 0x113f9804bef90dae, 0x1b710b35131c471b,
  0x28db77f523047d84, 0x32caab7b40c72493, 0x3c9ebe0a15c9bebc, 0x431d67c49c100d4c,
  0x4cc5d4becb3e42b6, 0x597f299cfc657e2a, 0x5fcb6fab3ad6faec, 0x6c44198c4a475817
];

// Works the 128 bytes of `data` that start at `at` into the state. The schedule is an array of
// 80 words, held where the function runs, and the state changes where it is: a block allocates
// nothing.
private def sha512_block(inout s: Sha512, k: List<U64>, data: Bytes, at: Int) {
  var w: Array<U64, 80> = [0; 80];
  for i in 0 .. 16 {
    let j = at + 8 * i;
    var word: U64 = 0;
    for m in 0 .. 8 {
      word = word << 8 | u64(data[j + m]);
    }
    w[i] = word;
  }
  for i in 16 .. 80 {
    let x = w[i - 15];
    let y = w[i - 2];
    let s0 = rotate_right(x, 1) ^ rotate_right(x, 8) ^ x >> 7;
    let s1 = rotate_right(y, 19) ^ rotate_right(y, 61) ^ y >> 6;
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  var a = s.h[0];
  var b = s.h[1];
  var c = s.h[2];
  var d = s.h[3];
  var e = s.h[4];
  var f = s.h[5];
  var g = s.h[6];
  var hh = s.h[7];
  for i in 0 .. 80 {
    let t1 = hh + (rotate_right(e, 14) ^ rotate_right(e, 18) ^ rotate_right(e, 41)) + (e & f ^ ~e & g) + k[i] + w[i];
    let t2 = (rotate_right(a, 28) ^ rotate_right(a, 34) ^ rotate_right(a, 39)) + (a & b ^ a & c ^ b & c);
    hh = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }
  s.h[0] += a;
  s.h[1] += b;
  s.h[2] += c;
  s.h[3] += d;
  s.h[4] += e;
  s.h[5] += f;
  s.h[6] += g;
  s.h[7] += hh;
}

def Sha512.start() -> Sha512 {
  let h: List<U64> = [0x6a09e667f3bcc908, 0xbb67ae8584caa73b, 0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1, 0x510e527fade682d1, 0x9b05688c2b3e6c1f, 0x1f83d9abfb41bd6b, 0x5be0cd19137e2179];
  return Sha512(h, [], 0);
}

// Takes the next piece of the data. What it holds on to is less than one block.
def Sha512.add(inout s: Sha512, data: Bytes) {
  s.taken += len(data);
  var at = 0;
  if (len(s.rest) + len(data) < 128) {
    for b in data {
      s.rest.append(b);
    }
    return;
  }
  if (len(s.rest) > 0) {
    while (len(s.rest) < 128) {
      s.rest.append(data[at]);
      at += 1;
    }
    let block = s.rest;
    sha512_block(inout s, K512, block, 0);
    s.rest = [];
  }
  while (at + 128 <= len(data)) {
    sha512_block(inout s, K512, data, at);
    at += 128;
  }
  while (at < len(data)) {
    s.rest.append(data[at]);
    at += 1;
  }
}

// The hash of everything taken: 64 bytes. The state itself is not changed, so more may
// be added to it afterwards.
def Sha512.finish(s: Sha512) -> Bytes {
  var last = s;
  // A 1 bit, zeros up to 16 bytes before the end of a block, then the count of bits in
  // those 16 bytes, high byte first.
  var tail = s.rest;
  tail.append(0x80);
  while (len(tail) % 128 != 112) {
    tail.append(0);
  }
  let bits = u128(s.taken) * 8;
  for i in 0 .. 16 {
    tail.append(u8(bits >> 120 - 8 * i));
  }
  var at = 0;
  while (at < len(tail)) {
    sha512_block(inout last, K512, tail, at);
    at += 128;
  }
  var out: Bytes = [];
  for word in last.h {
    for m in 0 .. 8 {
      out.append(u8(word >> 56 - 8 * m));
    }
  }
  return out;
}

// The SHA-512 hash of `data`: 64 bytes.
def sha512(data: Bytes) -> Bytes {
  var s = Sha512.start();
  s.add(data);
  return s.finish();
}

// The key of HMAC made the size of a block: hashed first when it is longer, then filled
// with zeros, each byte xor-ed with `pad`.
private def hmac_key(key: Bytes, block: Int, pad: U8) -> Bytes {
  var k = key;
  if (len(k) > block) {
    if (block == 64) {
      k = sha256(k);
    } else {
      k = sha512(k);
    }
  }
  var out: Bytes = [];
  for b in k {
    out.append(b ^ pad);
  }
  while (len(out) < block) {
    out.append(pad);
  }
  return out;
}

// The HMAC of `data` under `key` with SHA-256 (RFC 2104): 32 bytes, which only someone
// holding the key can make.
def hmac_sha256(key: Bytes, data: Bytes) -> Bytes {
  var inner = Sha256.start();
  inner.add(hmac_key(key, 64, 0x36));
  inner.add(data);
  var outer = Sha256.start();
  outer.add(hmac_key(key, 64, 0x5c));
  outer.add(inner.finish());
  return outer.finish();
}

// The HMAC of `data` under `key` with SHA-512: 64 bytes.
def hmac_sha512(key: Bytes, data: Bytes) -> Bytes {
  var inner = Sha512.start();
  inner.add(hmac_key(key, 128, 0x36));
  inner.add(data);
  var outer = Sha512.start();
  outer.add(hmac_key(key, 128, 0x5c));
  outer.add(inner.finish());
  return outer.finish();
}

// The CRC-32 of `data` (the one of zip, gzip and PNG), continued from the CRC-32 `crc` of
// what came before; the CRC-32 of no bytes is 0.
def crc32_more(crc: U32, data: Bytes) -> U32 {
  var c = ~crc;
  for b in data {
    c ^= u32(b);
    for i in 0 .. 8 {
      if (c & 1 == 1) {
        c = c >> 1 ^ 0xedb88320;
      } else {
        c = c >> 1;
      }
    }
  }
  return ~c;
}

// The CRC-32 of `data`.
def crc32(data: Bytes) -> U32 {
  return crc32_more(0, data);
}

// Bytes as text: two hexadecimal digits a byte, `0` .. `9` and `a` .. `f`.
def hex(data: Bytes) -> String {
  let digits = bytes("0123456789abcdef");
  var out: Bytes = [];
  for b in data {
    out.append(digits[int(b >> 4)]);
    out.append(digits[int(b & 15)]);
  }
  return text(out);
}
)conforma";

const char kSign[] = R"conforma(// std:sign - signatures with Ed25519 (RFC 8032).
//
// A seed is 32 secret bytes (`random_bytes(32)` makes one); its public key is 32 bytes and
// a signature 64. `ed25519_verify` says whether a signature was made with the seed of a
// public key over exactly that message. Written in Conforma: a number of the curve's field
// is five limbs of 51 bits, multiplied in 128 bits, and a multiple of a point takes the
// same steps whatever the bits of the number are.
private import "std:hash" as hash;

// A number modulo p = 2^255 - 19: l0 + l1 * 2^51 + l2 * 2^102 + l3 * 2^153 + l4 * 2^204.
// Between steps a limb may hold a few bits more than 51.
private struct Fe25519 {
  l0: U64,
  l1: U64,
  l2: U64,
  l3: U64,
  l4: U64,
}

// A point of the curve in extended coordinates: x = X / Z, y = Y / Z, x * y = T / Z.
private struct EdPoint {
  x: Fe25519,
  y: Fe25519,
  z: Fe25519,
  t: Fe25519,
}

private const MASK51: U64 = 0x7ffffffffffff;

private def fe(n: U64) -> Fe25519 {
  return Fe25519(n, 0, 0, 0, 0);
}

// d of the curve, -121665 / 121666; 2 d; and a square root of -1.
private def fe_d() -> Fe25519 {
  return Fe25519(929955233495203, 466365720129213, 1662059464998953, 2033849074728123, 1442794654840575);
}

private def fe_d2() -> Fe25519 {
  return Fe25519(1859910466990425, 932731440258426, 1072319116312658, 1815898335770999, 633789495995903);
}

private def fe_sqrtm1() -> Fe25519 {
  return Fe25519(1718705420411056, 234908883556509, 2233514472574048, 2117202627021982, 765476049583133);
}

// The limbs brought back to 51 bits; what is carried out of the top comes back in at the
// bottom times 19, because 2^255 is 19 modulo p.
private def fe_carry(a: Fe25519) -> Fe25519 {
  var l0 = a.l0;
  var l1 = a.l1 + (l0 >> 51);
  l0 &= MASK51;
  var l2 = a.l2 + (l1 >> 51);
  l1 &= MASK51;
  var l3 = a.l3 + (l2 >> 51);
  l2 &= MASK51;
  var l4 = a.l4 + (l3 >> 51);
  l3 &= MASK51;
  l0 += (l4 >> 51) * 19;
  l4 &= MASK51;
  l1 += l0 >> 51;
  l0 &= MASK51;
  return Fe25519(l0, l1, l2, l3, l4);
}

private def fe_add(a: Fe25519, b: Fe25519) -> Fe25519 {
  return fe_carry(Fe25519(a.l0 + b.l0, a.l1 + b.l1, a.l2 + b.l2, a.l3 + b.l3, a.l4 + b.l4));
}

// a - b, with 4 p added first so that no limb goes below 0.
private def fe_sub(a: Fe25519, b: Fe25519) -> Fe25519 {
  let l0 = a.l0 + 0x1fffffffffffb4 - b.l0;
  let l1 = a.l1 + 0x1ffffffffffffc - b.l1;
  let l2 = a.l2 + 0x1ffffffffffffc - b.l2;
  let l3 = a.l3 + 0x1ffffffffffffc - b.l3;
  let l4 = a.l4 + 0x1ffffffffffffc - b.l4;
  return fe_carry(Fe25519(l0, l1, l2, l3, l4));
}

private def fe_neg(a: Fe25519) -> Fe25519 {
  return fe_sub(fe(0), a);
}

private def fe_mul(a: Fe25519, b: Fe25519) -> Fe25519 {
  let a0 = u128(a.l0);
  let a1 = u128(a.l1);
  let a2 = u128(a.l2);
  let a3 = u128(a.l3);
  let a4 = u128(a.l4);
  let b0 = u128(b.l0);
  let b1 = u128(b.l1);
  let b2 = u128(b.l2);
  let b3 = u128(b.l3);
  let b4 = u128(b.l4);
  // A limb beyond the top comes back in at the bottom times 19.
  let c1 = b1 * 19;
  let c2 = b2 * 19;
  let c3 = b3 * 19;
  let c4 = b4 * 19;
  let t0 = a0 * b0 + a1 * c4 + a2 * c3 + a3 * c2 + a4 * c1;
  let t1 = a0 * b1 + a1 * b0 + a2 * c4 + a3 * c3 + a4 * c2;
  let t2 = a0 * b2 + a1 * b1 + a2 * b0 + a3 * c4 + a4 * c3;
  let t3 = a0 * b3 + a1 * b2 + a2 * b1 + a3 * b0 + a4 * c4;
  let t4 = a0 * b4 + a1 * b3 + a2 * b2 + a3 * b1 + a4 * b0;
  let s1 = t1 + (t0 >> 51);
  let s2 = t2 + (s1 >> 51);
  let s3 = t3 + (s2 >> 51);
  let s4 = t4 + (s3 >> 51);
  let r0 = (t0 & 0x7ffffffffffff) + (s4 >> 51) * 19;
  let l1 = u64(s1 & 0x7ffffffffffff) + u64(r0 >> 51);
  return Fe25519(u64(r0 & 0x7ffffffffffff), l1, u64(s2 & 0x7ffffffffffff), u64(s3 & 0x7ffffffffffff), u64(s4 & 0x7ffffffffffff));
}

// a to the power e, e as 32 bytes with the lowest first.
private def fe_pow(a: Fe25519, e: Bytes) -> Fe25519 {
  var r = fe(1);
  var i = 255;
  while (i >= 0) {
    r = fe_mul(r, r);
    if (e[i / 8] >> i % 8 & 1 == 1) {
      r = fe_mul(r, a);
    }
    i -= 1;
  }
  return r;
}

// 32 bytes: `low`, then 30 times 0xff, then `high`.
private def exponent(low: U8, high: U8) -> Bytes {
  var e: Bytes = [low];
  for i in 0 .. 30 {
    e.append(0xff);
  }
  e.append(high);
  return e;
}

// 1 / a, as a^(p - 2).
private def fe_invert(a: Fe25519) -> Fe25519 {
  return fe_pow(a, exponent(0xeb, 0x7f));
}

// The number below p, as 32 bytes with the lowest first.
private def fe_bytes(a: Fe25519) -> Bytes {
  let c = fe_carry(fe_carry(a));
  // c is below 2^255; it is p or more when c + 19 reaches 2^255, and then c - p is t.
  var t0 = c.l0 + 19;
  var t1 = c.l1 + (t0 >> 51);
  t0 &= MASK51;
  var t2 = c.l2 + (t1 >> 51);
  t1 &= MASK51;
  var t3 = c.l3 + (t2 >> 51);
  t2 &= MASK51;
  var t4 = c.l4 + (t3 >> 51);
  t3 &= MASK51;
  let take: U64 = 0 - (t4 >> 51);
  t4 &= MASK51;
  let limbs: List<U64> = [c.l0 ^ take & (c.l0 ^ t0), c.l1 ^ take & (c.l1 ^ t1), c.l2 ^ take & (c.l2 ^ t2), c.l3 ^ take & (c.l3 ^ t3), c.l4 ^ take & (c.l4 ^ t4)];
  var out: Bytes = [];
  var held: U128 = 0;
  var bits = 0;
  for limb in limbs {
    held |= u128(limb) << bits;
    bits += 51;
    while (bits >= 8) {
      out.append(u8(held));
      held >>= 8;
      bits -= 8;
    }
  }
  out.append(u8(held));
  return out;
}

// The number of 32 bytes with the lowest first, but for the top bit (the sign of x).
private def fe_from(b: Bytes) -> Fe25519 {
  var limbs: List<U64> = [];
  var held: U128 = 0;
  var bits = 0;
  for i in 0 .. 32 {
    held |= u128(b[i]) << bits;
    bits += 8;
    if (bits >= 51 && len(limbs) < 4) {
      limbs.append(u64(held) & MASK51);
      held >>= 51;
      bits -= 51;
    }
  }
  limbs.append(u64(held) & MASK51);
  return Fe25519(limbs[0], limbs[1], limbs[2], limbs[3], limbs[4]);
}

// a when `mask` is 0, b when it is all ones: the same steps either way.
private def fe_pick(a: Fe25519, b: Fe25519, mask: U64) -> Fe25519 {
  return Fe25519(a.l0 ^ mask & (a.l0 ^ b.l0), a.l1 ^ mask & (a.l1 ^ b.l1), a.l2 ^ mask & (a.l2 ^ b.l2), a.l3 ^ mask & (a.l3 ^ b.l3), a.l4 ^ mask & (a.l4 ^ b.l4));
}

private def ed_pick(a: EdPoint, b: EdPoint, mask: U64) -> EdPoint {
  return EdPoint(fe_pick(a.x, b.x, mask), fe_pick(a.y, b.y, mask), fe_pick(a.z, b.z, mask), fe_pick(a.t, b.t, mask));
}

private def ed_zero() -> EdPoint {
  return EdPoint(fe(0), fe(1), fe(1), fe(0));
}

// The base point B of Ed25519: y = 4 / 5, x even.
private def ed_base() -> EdPoint {
  let x = Fe25519(1738742601995546, 1146398526822698, 2070867633025821, 562264141797630, 587772402128613);
  let y = Fe25519(1801439850948184, 1351079888211148, 450359962737049, 900719925474099, 1801439850948198);
  let t = Fe25519(1841354044333475, 16398895984059, 755974180946558, 900171276175154, 1821297809914039);
  return EdPoint(x, y, fe(1), t);
}

// p + q; the formula holds for every two points, p = q among them.
private def ed_add(p: EdPoint, q: EdPoint) -> EdPoint {
  let a = fe_mul(fe_sub(p.y, p.x), fe_sub(q.y, q.x));
  let b = fe_mul(fe_add(p.y, p.x), fe_add(q.y, q.x));
  let c = fe_mul(fe_mul(p.t, q.t), fe_d2());
  let d = fe_mul(fe_add(p.z, p.z), q.z);
  let e = fe_sub(b, a);
  let f = fe_sub(d, c);
  let g = fe_add(d, c);
  let h = fe_add(b, a);
  return EdPoint(fe_mul(e, f), fe_mul(g, h), fe_mul(f, g), fe_mul(e, h));
}

private def ed_neg(p: EdPoint) -> EdPoint {
  return EdPoint(fe_neg(p.x), p.y, p.z, fe_neg(p.t));
}

// n times p, n as 32 bytes with the lowest first. Each bit of n takes the same steps: the
// two running points are swapped by a mask, not by a branch.
private def ed_times(n: Bytes, p: EdPoint) -> EdPoint {
  var r0 = ed_zero();
  var r1 = p;
  var i = 255;
  while (i >= 0) {
    let mask: U64 = 0 - u64(n[i / 8] >> i % 8 & 1);
    let s0 = ed_pick(r0, r1, mask);
    let s1 = ed_pick(r1, r0, mask);
    let sum = ed_add(s0, s1);
    let twice = ed_add(s0, s0);
    r0 = ed_pick(twice, sum, mask);
    r1 = ed_pick(sum, twice, mask);
    i -= 1;
  }
  return r0;
}

// The 32 bytes of a point: y, and the lowest bit of x in the top bit.
private def ed_bytes(p: EdPoint) -> Bytes {
  let zi = fe_invert(p.z);
  let x = fe_bytes(fe_mul(p.x, zi));
  var out = fe_bytes(fe_mul(p.y, zi));
  out[31] = out[31] | (x[0] & 1) << 7;
  return out;
}

// The point of 32 bytes, or None when they name none: y is p or more, or no x has it.
private def ed_from(b: Bytes) -> Option<EdPoint> {
  if (len(b) != 32) {
    return None;
  }
  let y = fe_from(b);
  var plain = b;
  plain[31] = plain[31] & 0x7f;
  if (fe_bytes(y) != plain) {
    return None;
  }
  // x^2 = u / v; x = u v^3 (u v^7)^((p - 5) / 8), times the root of -1 if that squares to -u / v.
  let yy = fe_mul(y, y);
  let u = fe_sub(yy, fe(1));
  let v = fe_add(fe_mul(yy, fe_d()), fe(1));
  let v3 = fe_mul(fe_mul(v, v), v);
  let v7 = fe_mul(fe_mul(v3, v3), v);
  var x = fe_mul(fe_mul(u, v3), fe_pow(fe_mul(u, v7), exponent(0xfd, 0x0f)));
  let vxx = fe_bytes(fe_mul(v, fe_mul(x, x)));
  if (vxx != fe_bytes(u)) {
    if (vxx != fe_bytes(fe_neg(u))) {
      return None;
    }
    x = fe_mul(x, fe_sqrtm1());
  }
  let sign = b[31] >> 7;
  let xb = fe_bytes(x);
  if (xb == fe_bytes(fe(0)) && sign == 1) {
    return None;
  }
  if (xb[0] & 1 != sign) {
    x = fe_neg(x);
  }
  return Some(EdPoint(x, y, fe(1), fe_mul(x, y)));
}

// The 8 words of 32 bytes, the lowest first; and back.
private def words(b: Bytes) -> List<U32> {
  var out: List<U32> = [];
  for i in 0 .. len(b) / 4 {
    out.append(u32(b[4 * i]) | u32(b[4 * i + 1]) << 8 | u32(b[4 * i + 2]) << 16 | u32(b[4 * i + 3]) << 24);
  }
  return out;
}

private def words_bytes(w: List<U32>) -> Bytes {
  var out: Bytes = [];
  for x in w {
    out.append(u8(x));
    out.append(u8(x >> 8));
    out.append(u8(x >> 16));
    out.append(u8(x >> 24));
  }
  return out;
}

// L = 2^252 + 27742317777372353535851937790883648493, the order of the base point, as 32-bit
// words, the lowest first.
private const ORDER: List<U32> = [
  0x5cf5d3ed, 0x5812631a, 0xa2f79cd6, 0x14def9de, 0, 0, 0, 0x10000000
];

// The number of `b` (bytes, the lowest first) modulo L: 32 bytes. A bit at a time, the same
// steps for every number.
private def sc_reduce(b: Bytes) -> Bytes {
  var r: List<U32> = [0, 0, 0, 0, 0, 0, 0, 0];
  var i = len(b) * 8 - 1;
  while (i >= 0) {
    var carry = u32(b[i / 8] >> i % 8 & 1);
    for j in 0 .. 8 {
      let w = r[j];
      r[j] = w << 1 | carry;
      carry = w >> 31;
    }
    var borrow: U64 = 0;
    var less: List<U32> = [];
    for j in 0 .. 8 {
      let x = u64(r[j]) - u64(ORDER[j]) - borrow;
      less.append(u32(x));
      borrow = x >> 63;
    }
    let take = u32(borrow) - 1;
    for j in 0 .. 8 {
      r[j] = r[j] ^ take & (r[j] ^ less[j]);
    }
    i -= 1;
  }
  return words_bytes(r);
}

// (r + k a) modulo L; k, a and r are 32 bytes each.
private def sc_muladd(k: Bytes, a: Bytes, r: Bytes) -> Bytes {
  let x = words(k);
  let y = words(a);
  var t: List<U64> = [];
  for w in words(r) {
    t.append(u64(w));
  }
  for i in 0 .. 8 {
    t.append(0);
  }
  for i in 0 .. 8 {
    var carry: U64 = 0;
    for j in 0 .. 8 {
      let v = t[i + j] + u64(x[i]) * u64(y[j]) + carry;
      t[i + j] = v & 0xffffffff;
      carry = v >> 32;
    }
    t[i + 8] += carry;
  }
  var w: List<U32> = [];
  for v in t {
    w.append(u32(v));
  }
  return sc_reduce(words_bytes(w));
}

// The secret number of a seed: the first half of its SHA-512 hash, with the bits of RFC 8032
// set and cleared.
private def secret_number(h: Bytes) -> Bytes {
  var a = slice(h, 0, 32);
  a[0] = a[0] & 248;
  a[31] = a[31] & 127 | 64;
  return a;
}

private def hash_of(parts: List<Bytes>) -> Bytes {
  var s = hash.Sha512.start();
  for part in parts {
    s.add(part);
  }
  return s.finish();
}

// The public key of a seed of 32 bytes: 32 bytes, which others use to check what the seed
// signs.
def ed25519_public_key(seed: Bytes) -> Bytes {
  if (len(seed) != 32) {
    fail("an Ed25519 seed is 32 bytes, not " + str(len(seed)));
  }
  return ed_bytes(ed_times(secret_number(hash.sha512(seed)), ed_base()));
}

// The signature of `message` with a seed of 32 bytes: 64 bytes.
def ed25519_sign(seed: Bytes, message: Bytes) -> Bytes {
  if (len(seed) != 32) {
    fail("an Ed25519 seed is 32 bytes, not " + str(len(seed)));
  }
  let h = hash.sha512(seed);
  let a = secret_number(h);
  let own = ed_bytes(ed_times(a, ed_base()));
  let r = sc_reduce(hash_of([slice(h, 32, 64), message]));
  var out = ed_bytes(ed_times(r, ed_base()));
  let k = sc_reduce(hash_of([out, own, message]));
  for b in sc_muladd(k, a, r) {
    out.append(b);
  }
  return out;
}

// Whether `signature` was made over `message` with the seed of `public_key`.
def ed25519_verify(public_key: Bytes, message: Bytes, signature: Bytes) -> Bool {
  if (len(public_key) != 32 || len(signature) != 64) {
    return false;
  }
  let first = slice(signature, 0, 32);
  let s = slice(signature, 32, 64);
  if (sc_reduce(s) != s) {
    return false;
  }
  match (ed_from(public_key)) {
    Some(a) => {
      let k = sc_reduce(hash_of([first, public_key, message]));
      let back = ed_add(ed_times(s, ed_base()), ed_times(k, ed_neg(a)));
      return ed_bytes(back) == first;
    }
    None => {
      return false;
    }
  }
}
)conforma";

const char kDeflate[] = R"conforma(// std:deflate - DEFLATE (RFC 1951), the compression of zip, gzip, zlib and PNG, with the
// zlib (RFC 1950) and gzip (RFC 1952) wrappers.
//
// `deflate` finds repeats of 3 to 258 bytes up to 32768 bytes back (hash chains and a lazy
// step) and writes each block of up to 16384 of them with codes of its own, with the fixed
// codes or stored, whichever is the shortest. `inflate` reads any DEFLATE stream, looking a
// code of up to 9 bits up in one step and a longer one bit by bit. Both work a piece at a
// time: `deflate_piece` compresses a piece with the bytes before it as its window, and the
// pieces joined are one stream; an `Inflate` takes a stream in pieces and gives back the
// bytes as they come, holding the last 32768 of them.
private import "std:hash" as hash;
private import "std:list" as list;

private def zeros(n: Int) -> List<Int> {
  var out: List<Int> = [];
  for i in 0 .. n {
    out.append(0);
  }
  return out;
}

private def bit(b: Bool) -> Int {
  if (b) {
    return 1;
  }
  return 0;
}

private def joined(a: Bytes, b: Bytes) -> Bytes {
  var out = a;
  for x in b {
    out.append(x);
  }
  return out;
}

// The last `n` bytes of `b`, or all of them.
private def last_of(b: Bytes, n: Int) -> Bytes {
  if (len(b) <= n) {
    return b;
  }
  return slice(b, len(b) - n, len(b));
}

private def bit_length(v: Int) -> Int {
  return 64 - leading_zeros(v);
}

private def length_code(n: Int) -> Int {
  if (n == 258) {
    return 28;
  }
  let v = n - 3;
  if (v < 8) {
    return v;
  }
  let e = bit_length(v) - 3;
  return 4 * e + (v >> e);
}

private def length_extra(code: Int) -> Int {
  if (code < 8 || code == 28) {
    return 0;
  }
  return code / 4 - 1;
}

private def length_base(code: Int) -> Int {
  if (code == 28) {
    return 258;
  }
  if (code < 8) {
    return code + 3;
  }
  return 3 + (4 + code % 4 << code / 4 - 1);
}

private def distance_code(d: Int) -> Int {
  let v = d - 1;
  if (v < 4) {
    return v;
  }
  let e = bit_length(v) - 2;
  return 2 * e + 2 + (v >> e & 1);
}

private def distance_extra(code: Int) -> Int {
  if (code < 4) {
    return 0;
  }
  return code / 2 - 1;
}

private def distance_base(code: Int) -> Int {
  if (code < 4) {
    return code + 1;
  }
  return (2 + code % 2 << code / 2 - 1) + 1;
}

// The order in which a block's header gives the lengths of the code of code lengths.
private const LENGTH_ORDER: List<Int> = [
  16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
];

// The lengths of the fixed codes: 288 literals and lengths, 30 distances.
private def fixed_literal_lengths() -> List<Int> {
  var out: List<Int> = [];
  for k in 0 .. 288 {
    if (k < 144) {
      out.append(8);
    } else if (k < 256) {
      out.append(9);
    } else if (k < 280) {
      out.append(7);
    } else {
      out.append(8);
    }
  }
  return out;
}

private def fixed_distance_lengths() -> List<Int> {
  var out: List<Int> = [];
  for k in 0 .. 30 {
    out.append(5);
  }
  return out;
}

// Bits written lowest first, as DEFLATE packs them.
private struct BitWriter {
  out: Bytes,
  held: Int,
  count: Int,
}

private def put_bits(inout w: BitWriter, value: Int, bits: Int) {
  w.held = w.held | value << w.count;
  w.count += bits;
  while (w.count >= 8) {
    w.out.append(u8(w.held & 0xff));
    w.held = w.held >> 8;
    w.count -= 8;
  }
}

private def align(inout w: BitWriter) {
  if (w.count > 0) {
    let pad = 8 - w.count;
    put_bits(inout w, 0, pad);
  }
}

// The lengths of a Huffman code for `freq`, none longer than `most` bits: each symbol seen
// gets a code, the least frequent the longest. A code that comes out longer than `most` is
// moved to `most` and shorter codes are split until the code is whole again.
private def code_lengths(freq: List<Int>, most: Int) -> List<Int> {
  var lengths = zeros(len(freq));
  // The symbols seen, the least frequent first and, among those as frequent, the lowest:
  // sorted by their frequency times 512 plus the symbol.
  var keys: List<Int> = [];
  for s in 0 .. len(freq) {
    if (freq[s] > 0) {
      keys.append(freq[s] * 512 + s);
    }
  }
  if (len(keys) == 0) {
    return lengths;
  }
  if (len(keys) == 1) {
    lengths[keys[0] % 512] = 1;
    return lengths;
  }
  list.sort(inout keys);
  var used: List<Int> = [];
  for key in keys {
    used.append(key % 512);
  }
  // Two queues, both by weight: the leaves, and the nodes made from two of them.
  let n = len(used);
  var weight: List<Int> = [];
  var parent: List<Int> = [];
  for s in used {
    weight.append(freq[s]);
    parent.append(0);
  }
  var leaf = 0;
  var node = n;
  while (len(weight) < 2 * n - 1) {
    let made = len(weight);
    var sum = 0;
    for k in 0 .. 2 {
      var take = node;
      if (leaf < n && (node >= made || weight[leaf] <= weight[node])) {
        take = leaf;
        leaf += 1;
      } else {
        node += 1;
      }
      sum += weight[take];
      parent[take] = made;
    }
    weight.append(sum);
    parent.append(0);
  }
  var depth = zeros(2 * n - 1);
  var i = 2 * n - 3;
  while (i >= 0) {
    depth[i] = depth[parent[i]] + 1;
    i -= 1;
  }
  var count = zeros(most + 1);
  for k in 0 .. n {
    count[min(depth[k], most)] += 1;
  }
  var total = 0;
  for l in 1 .. most + 1 {
    total += count[l] << most - l;
  }
  while (total != 1 << most) {
    count[most] -= 1;
    var l = most - 1;
    while (l > 0) {
      if (count[l] > 0) {
        count[l] -= 1;
        count[l + 1] += 2;
        break;
      }
      l -= 1;
    }
    total -= 1;
  }
  var k = 0;
  var l = most;
  while (l >= 1) {
    for c in 0 .. count[l] {
      lengths[used[k]] = l;
      k += 1;
    }
    l -= 1;
  }
  return lengths;
}

// The codes of a canonical Huffman code with these lengths, each with its bits reversed, as
// DEFLATE writes them.
private def codes_of(lengths: List<Int>) -> List<Int> {
  var count = zeros(16);
  for l in lengths {
    count[l] += 1;
  }
  count[0] = 0;
  var next = zeros(16);
  var c = 0;
  for b in 1 .. 16 {
    c = c + count[b - 1] << 1;
    next[b] = c;
  }
  var out: List<Int> = [];
  for l in lengths {
    var r = 0;
    if (l > 0) {
      var v = next[l];
      next[l] += 1;
      for i in 0 .. l {
        r = r << 1 | v & 1;
        v = v >> 1;
      }
    }
    out.append(r);
  }
  return out;
}

private def hash3(s: Bytes, i: Int) -> Int {
  let v = int(s[i]) | int(s[i + 1]) << 8 | int(s[i + 2]) << 16;
  return (v * 2654435761 & 0xffffffff) >> 17;
}

private def insert(s: Bytes, i: Int, inout head: List<Int>, inout prev: List<Int>) {
  if (i + 2 < len(s)) {
    let h = hash3(s, i);
    prev[i] = head[h];
    head[h] = i;
  }
}

// The longest earlier repeat of the bytes at `i`, at most 32768 bytes back: its length
// times 65536 plus its distance, or 0 when none is 3 bytes long.
private def longest(s: Bytes, i: Int, head: List<Int>, prev: List<Int>) -> Int {
  let n = len(s);
  if (i + 2 >= n) {
    return 0;
  }
  let most = min(258, n - i);
  var best = 0;
  var best_at = 0;
  var chain = 128;
  var j = head[hash3(s, i)];
  while (j >= 0 && chain > 0 && i - j <= 32768) {
    chain -= 1;
    if (j < i && s[j + best] == s[i + best]) {
      var l = 0;
      while (l < most && s[j + l] == s[i + l]) {
        l += 1;
      }
      if (l > best) {
        best = l;
        best_at = i - j;
        if (l == most) {
          break;
        }
      }
    }
    j = prev[j];
  }
  if (best < 3) {
    return 0;
  }
  return best << 16 | best_at;
}

// The bytes of `s` from `start` on as tokens: a byte below 256, or a repeat as its length
// times 65536 plus its distance. The bytes before `start` are the window: repeats reach
// back into them.
private def tokens(s: Bytes, start: Int) -> List<Int> {
  let n = len(s);
  var head: List<Int> = [];
  for k in 0 .. 32768 {
    head.append(-1);
  }
  var prev: List<Int> = [];
  for k in 0 .. n {
    prev.append(-1);
  }
  var w = max(0, start - 32768);
  while (w < start) {
    insert(s, w, inout head, inout prev);
    w += 1;
  }
  var out: List<Int> = [];
  var i = start;
  while (i < n) {
    let m = longest(s, i, head, prev);
    let l = m >> 16;
    if (l > 0 && l < 32 && i + 1 < n) {
      // A longer repeat one byte on wins.
      insert(s, i, inout head, inout prev);
      if (longest(s, i + 1, head, prev) >> 16 > l) {
        out.append(int(s[i]));
        i += 1;
      } else {
        out.append(m);
        for k in 1 .. l {
          insert(s, i + k, inout head, inout prev);
        }
        i += l;
      }
    } else if (l > 0) {
      out.append(m);
      for k in 0 .. l {
        insert(s, i + k, inout head, inout prev);
      }
      i += l;
    } else {
      insert(s, i, inout head, inout prev);
      out.append(int(s[i]));
      i += 1;
    }
  }
  return out;
}

// The bits of tokens from..to and the end of the block, with these code lengths.
private def data_bits(toks: List<Int>, from: Int, to: Int, lit: List<Int>, dist: List<Int>) -> Int {
  var b = lit[256];
  for t in from .. to {
    let x = toks[t];
    if (x < 256) {
      b += lit[x];
    } else {
      let lc = length_code(x >> 16);
      let dc = distance_code(x & 0xffff);
      b += lit[257 + lc] + length_extra(lc) + dist[dc] + distance_extra(dc);
    }
  }
  return b;
}

private def put_tokens(inout w: BitWriter, toks: List<Int>, from: Int, to: Int, lit: List<Int>, dist: List<Int>) {
  let lit_code = codes_of(lit);
  let dist_code = codes_of(dist);
  for t in from .. to {
    let x = toks[t];
    if (x < 256) {
      put_bits(inout w, lit_code[x], lit[x]);
    } else {
      let n = x >> 16;
      let d = x & 0xffff;
      let lc = length_code(n);
      put_bits(inout w, lit_code[257 + lc], lit[257 + lc]);
      put_bits(inout w, n - length_base(lc), length_extra(lc));
      let dc = distance_code(d);
      put_bits(inout w, dist_code[dc], dist[dc]);
      put_bits(inout w, d - distance_base(dc), distance_extra(dc));
    }
  }
  put_bits(inout w, lit_code[256], lit[256]);
}

// Writes tokens from..to, which stand for the bytes of `s` from `at` on, as one block:
// with codes of its own, with the fixed codes or stored, whichever is the shortest. Gives
// the number of bytes they stand for.
private def put_block(inout w: BitWriter, s: Bytes, at: Int, toks: List<Int>, from: Int, to: Int, last: Bool) -> Int {
  var lf = zeros(286);
  var df = zeros(30);
  var bytes = 0;
  for t in from .. to {
    let x = toks[t];
    if (x < 256) {
      lf[x] += 1;
      bytes += 1;
    } else {
      lf[257 + length_code(x >> 16)] += 1;
      df[distance_code(x & 0xffff)] += 1;
      bytes += x >> 16;
    }
  }
  lf[256] = 1;
  let ll = code_lengths(lf, 15);
  var dl = code_lengths(df, 15);
  var no_distance = true;
  for l in dl {
    if (l > 0) {
      no_distance = false;
    }
  }
  if (no_distance) {
    dl[0] = 1;
  }
  var hlit = 286;
  while (hlit > 257 && ll[hlit - 1] == 0) {
    hlit -= 1;
  }
  var hdist = 30;
  while (hdist > 1 && dl[hdist - 1] == 0) {
    hdist -= 1;
  }
  let all = joined_lengths(slice(ll, 0, hlit), slice(dl, 0, hdist));
  // The lengths in runs: a symbol, then the bits that follow it and their value.
  var rle: List<Int> = [];
  var a = 0;
  while (a < len(all)) {
    var b = a;
    while (b < len(all) && all[b] == all[a]) {
      b += 1;
    }
    var run = b - a;
    if (all[a] == 0) {
      while (run >= 11) {
        let k = min(run, 138);
        rle.append(18 | 7 << 8 | k - 11 << 16);
        run -= k;
      }
      if (run >= 3) {
        rle.append(17 | 3 << 8 | run - 3 << 16);
        run = 0;
      }
    } else {
      rle.append(all[a]);
      run -= 1;
      while (run >= 3) {
        let k = min(run, 6);
        rle.append(16 | 2 << 8 | k - 3 << 16);
        run -= k;
      }
    }
    while (run > 0) {
      rle.append(all[a]);
      run -= 1;
    }
    a = b;
  }
  var cf = zeros(19);
  for x in rle {
    cf[x & 0xff] += 1;
  }
  var cl = code_lengths(cf, 7);
  // A code of code lengths with one symbol is not whole: a second one of length 1 makes it so.
  var symbols = 0;
  var one = 0;
  for k in 0 .. 19 {
    if (cl[k] > 0) {
      symbols += 1;
      one = k;
    }
  }
  if (symbols == 1) {
    if (one == 0) {
      cl[1] = 1;
    } else {
      cl[0] = 1;
    }
  }
  var hclen = 19;
  while (hclen > 4 && cl[LENGTH_ORDER[hclen - 1]] == 0) {
    hclen -= 1;
  }
  var dynamic = 17 + 3 * hclen + data_bits(toks, from, to, ll, dl);
  for x in rle {
    dynamic += cl[x & 0xff] + (x >> 8 & 0xff);
  }
  let fl = fixed_literal_lengths();
  let fd = fixed_distance_lengths();
  let fixed = 3 + data_bits(toks, from, to, fl, fd);
  let stored = (bytes / 65535 + 1) * 40 + bytes * 8 + 8;
  if (stored < dynamic && stored < fixed) {
    var off = 0;
    while (true) {
      let k = min(65535, bytes - off);
      put_bits(inout w, bit(last && off + k == bytes), 1);
      put_bits(inout w, 0, 2);
      align(inout w);
      put_bits(inout w, k, 16);
      put_bits(inout w, k ^ 0xffff, 16);
      for q in 0 .. k {
        w.out.append(s[at + off + q]);
      }
      off += k;
      if (off >= bytes) {
        break;
      }
    }
  } else if (dynamic <= fixed) {
    put_bits(inout w, bit(last), 1);
    put_bits(inout w, 2, 2);
    put_bits(inout w, hlit - 257, 5);
    put_bits(inout w, hdist - 1, 5);
    put_bits(inout w, hclen - 4, 4);
    for k in 0 .. hclen {
      put_bits(inout w, cl[LENGTH_ORDER[k]], 3);
    }
    let cc = codes_of(cl);
    for x in rle {
      let sym = x & 0xff;
      put_bits(inout w, cc[sym], cl[sym]);
      put_bits(inout w, x >> 16, x >> 8 & 0xff);
    }
    put_tokens(inout w, toks, from, to, ll, dl);
  } else {
    put_bits(inout w, bit(last), 1);
    put_bits(inout w, 1, 2);
    put_tokens(inout w, toks, from, to, fl, fd);
  }
  return bytes;
}

private def joined_lengths(a: List<Int>, b: List<Int>) -> List<Int> {
  var out = a;
  for x in b {
    out.append(x);
  }
  return out;
}

// The DEFLATE stream of `data`, compressed with `window` - the bytes that come before it -
// as the history its repeats may reach back into; only the last 32768 bytes of `window` are
// used. When `last` is false the stream does not end: it stops on a byte with an empty
// stored block (a sync flush), and the stream of the bytes that follow, compressed with
// these as their window, may be joined to it. The pieces of a stream may so be compressed
// one after another, holding one at a time, or at once on many threads.
def deflate_piece(window: Bytes, data: Bytes, last: Bool) -> Bytes {
  let before = last_of(window, 32768);
  let s = joined(before, data);
  let start = len(before);
  let toks = tokens(s, start);
  var w = BitWriter([], 0, 0);
  if (len(toks) == 0 && last) {
    // One empty block with the fixed codes.
    put_bits(inout w, 1, 1);
    put_bits(inout w, 1, 2);
    put_bits(inout w, 0, 7);
  }
  var at = start;
  var t = 0;
  while (t < len(toks)) {
    let to = min(len(toks), t + 16384);
    let covered = put_block(inout w, s, at, toks, t, to, last && to == len(toks));
    at += covered;
    t = to;
  }
  if (!last) {
    put_bits(inout w, 0, 3);
    align(inout w);
    put_bits(inout w, 0, 16);
    put_bits(inout w, 0xffff, 16);
  }
  align(inout w);
  return w.out;
}

// The DEFLATE stream of `data`.
def deflate(data: Bytes) -> Bytes {
  return deflate_piece([], data, true);
}

private struct BitReader {
  at: Int,
  held: Int,
  count: Int,
  short: Bool,
}

private def take_bits(inout r: BitReader, data: Bytes, n: Int) -> Int {
  while (r.count < n) {
    if (r.at >= len(data)) {
      r.short = true;
      return 0;
    }
    r.held = r.held | int(data[r.at]) << r.count;
    r.at += 1;
    r.count += 8;
  }
  let v = r.held & (1 << n) - 1;
  r.held = r.held >> n;
  r.count -= n;
  return v;
}

// The bits a code is looked up by at once: a code no longer than this is found in one step.
private const FAST: Int = 9;

// A canonical code as read: how many codes of each length, the symbols in code order, and by
// the next FAST bits as read, the symbol they start times 16 plus its length (0: a longer code).
private struct Huff {
  count: List<Int>,
  symbol: List<Int>,
  fast: List<Int>,
}

// The code with these lengths, or None when they give more codes than there are.
private def huff(lengths: List<Int>) -> Option<Huff> {
  var count = zeros(16);
  for l in lengths {
    count[l] += 1;
  }
  var symbol = zeros(len(lengths));
  var left = 1;
  for l in 1 .. 16 {
    left = left * 2 - count[l];
    if (left < 0) {
      return None;
    }
  }
  var offs = zeros(16);
  for l in 1 .. 15 {
    offs[l + 1] = offs[l] + count[l];
  }
  for s in 0 .. len(lengths) {
    let l = lengths[s];
    if (l > 0) {
      symbol[offs[l]] = s;
      offs[l] += 1;
    }
  }
  // Each code of at most FAST bits, at every index whose low bits are its bits in the order
  // they are read (the code's highest bit first).
  var fast = zeros(1 << FAST);
  var code = 0;
  var index = 0;
  for l in 1 .. 16 {
    for k in 0 .. count[l] {
      if (l <= FAST) {
        var turned = 0;
        for b in 0 .. l {
          turned = turned | (code >> b & 1) << l - 1 - b;
        }
        var at = turned;
        while (at < 1 << FAST) {
          fast[at] = symbol[index] * 16 + l;
          at += 1 << l;
        }
      }
      code += 1;
      index += 1;
    }
    code = code << 1;
  }
  return Some(Huff(count, symbol, fast));
}

// The next symbol, or -1 when the bits are not a code of `h` or the data ran out.
private def decode(inout r: BitReader, data: Bytes, h: Huff) -> Int {
  // FAST bits held when the data has them, and a code that short found in one step.
  while (r.count < FAST && r.at < len(data)) {
    r.held = r.held | int(data[r.at]) << r.count;
    r.at += 1;
    r.count += 8;
  }
  let e = h.fast[r.held & (1 << FAST) - 1];
  let length = e % 16;
  if (length > 0 && length <= r.count) {
    r.held = r.held >> length;
    r.count -= length;
    return e / 16;
  }
  var code = 0;
  var first = 0;
  var index = 0;
  for l in 1 .. 16 {
    let b = take_bits(inout r, data, 1);
    code = code | b;
    if (r.short) {
      return -1;
    }
    let c = h.count[l];
    if (code - c < first) {
      return h.symbol[index + code - first];
    }
    index += c;
    first = first + c << 1;
    code = code << 1;
  }
  return -1;
}

private const READ: Int = 0;
private const READ_LAST: Int = 1;
private const SHORT: Int = 2;

private def too_long(limit: Int) -> String {
  return "inflated data longer than the limit of " + str(limit) + " bytes";
}

// The codes of a block up to its end: READ, SHORT when the data runs out first, or an error.
private def read_codes(inout r: BitReader, data: Bytes, inout out: Bytes, top: Int, limit: Int, lit: Huff, dist: Huff) -> Result<Int, String> {
  while (true) {
    let sym = decode(inout r, data, lit);
    if (sym < 0) {
      if (r.short) {
        return Ok(SHORT);
      }
      return Err("a deflate code that the block's codes do not have");
    }
    if (sym < 256) {
      if (len(out) >= top) {
        return Err(too_long(limit));
      }
      out.append(u8(sym));
    } else if (sym == 256) {
      return Ok(READ);
    } else {
      let lc = sym - 257;
      if (lc >= 29) {
        return Err("a deflate length code of 286 or 287");
      }
      let more = take_bits(inout r, data, length_extra(lc));
      let n = length_base(lc) + more;
      let dc = decode(inout r, data, dist);
      if (dc < 0) {
        if (r.short) {
          return Ok(SHORT);
        }
        return Err("a deflate code that the block's codes do not have");
      }
      if (dc >= 30) {
        return Err("a deflate distance code of 30 or 31");
      }
      let back = take_bits(inout r, data, distance_extra(dc));
      let d = distance_base(dc) + back;
      if (r.short) {
        return Ok(SHORT);
      }
      if (d > len(out)) {
        return Err("a deflate distance that reaches back before the start of the data");
      }
      if (len(out) + n > top) {
        return Err(too_long(limit));
      }
      let from = len(out) - d;
      for k in 0 .. n {
        out.append(out[from + k]);
      }
    }
  }
  return Ok(READ);
}

// One block: READ, READ_LAST for the last block of the stream, SHORT when the data runs out
// first, or an error. `out` holds the window and grows by the block's bytes, to `top` at most.
private def read_block(inout r: BitReader, data: Bytes, inout out: Bytes, top: Int, limit: Int) -> Result<Int, String> {
  let last = take_bits(inout r, data, 1);
  let kind = take_bits(inout r, data, 2);
  if (r.short) {
    return Ok(SHORT);
  }
  var done = READ;
  if (last == 1) {
    done = READ_LAST;
  }
  if (kind == 0) {
    // Stored: from the next byte, its length, the length's complement, the bytes. Whole bytes
    // read ahead into `held` are given back.
    r.at -= r.count / 8;
    r.held = 0;
    r.count = 0;
    if (r.at + 4 > len(data)) {
      return Ok(SHORT);
    }
    let n = int(data[r.at]) | int(data[r.at + 1]) << 8;
    let check = int(data[r.at + 2]) | int(data[r.at + 3]) << 8;
    if (n ^ check != 0xffff) {
      return Err("a stored deflate block whose length does not match its check");
    }
    if (r.at + 4 + n > len(data)) {
      return Ok(SHORT);
    }
    if (len(out) + n > top) {
      return Err(too_long(limit));
    }
    for k in 0 .. n {
      out.append(data[r.at + 4 + k]);
    }
    r.at += 4 + n;
    return Ok(done);
  }
  if (kind == 1) {
    var lit = Huff([], [], []);
    var dist = Huff([], [], []);
    match (huff(fixed_literal_lengths())) {
      Some(h) => {
        lit = h;
      }
      None => {
        return Err("the fixed codes");
      }
    }
    match (huff(fixed_distance_lengths())) {
      Some(h) => {
        dist = h;
      }
      None => {
        return Err("the fixed codes");
      }
    }
    let got = try read_codes(inout r, data, inout out, top, limit, lit, dist);
    if (got == SHORT) {
      return Ok(SHORT);
    }
    return Ok(done);
  }
  if (kind == 3) {
    return Err("a deflate block of type 3, which no block is");
  }
  // Codes of its own: how many of each, the code of their lengths, their lengths.
  let hlit = take_bits(inout r, data, 5);
  let hdist = take_bits(inout r, data, 5);
  let hclen = take_bits(inout r, data, 4);
  let nlen = hlit + 257;
  let ndist = hdist + 1;
  let ncode = hclen + 4;
  if (r.short) {
    return Ok(SHORT);
  }
  if (nlen > 286 || ndist > 30) {
    return Err("a deflate header with more codes than there are");
  }
  var lengths = zeros(19);
  for k in 0 .. ncode {
    lengths[LENGTH_ORDER[k]] = take_bits(inout r, data, 3);
  }
  if (r.short) {
    return Ok(SHORT);
  }
  var code = Huff([], [], []);
  match (huff(lengths)) {
    Some(h) => {
      code = h;
    }
    None => {
      return Err("a deflate header whose code lengths do not make a code");
    }
  }
  var all: List<Int> = [];
  while (len(all) < nlen + ndist) {
    let sym = decode(inout r, data, code);
    if (sym < 0) {
      if (r.short) {
        return Ok(SHORT);
      }
      return Err("a deflate header whose code lengths do not make a code");
    }
    if (sym < 16) {
      all.append(sym);
    } else {
      var value = 0;
      var repeat = 0;
      if (sym == 16) {
        if (len(all) == 0) {
          return Err("a deflate header that repeats a length before the first");
        }
        value = all[len(all) - 1];
        repeat = take_bits(inout r, data, 2);
        repeat += 3;
      } else if (sym == 17) {
        repeat = take_bits(inout r, data, 3);
        repeat += 3;
      } else {
        repeat = take_bits(inout r, data, 7);
        repeat += 11;
      }
      if (r.short) {
        return Ok(SHORT);
      }
      if (len(all) + repeat > nlen + ndist) {
        return Err("a deflate header with more code lengths than codes");
      }
      for k in 0 .. repeat {
        all.append(value);
      }
    }
  }
  if (all[256] == 0) {
    return Err("a deflate header without a code for the end of the block");
  }
  var lit = Huff([], [], []);
  var dist = Huff([], [], []);
  match (huff(slice(all, 0, nlen))) {
    Some(h) => {
      lit = h;
    }
    None => {
      return Err("a deflate header whose code lengths do not make a code");
    }
  }
  match (huff(slice(all, nlen, nlen + ndist))) {
    Some(h) => {
      dist = h;
    }
    None => {
      return Err("a deflate header whose code lengths do not make a code");
    }
  }
  let got = try read_codes(inout r, data, inout out, top, limit, lit, dist);
  if (got == SHORT) {
    return Ok(SHORT);
  }
  return Ok(done);
}

// A DEFLATE stream being read a piece at a time.
struct Inflate {
  private input: Bytes,
  private skip: Int,
  private window: Bytes,
  private given: Int,
  private limit: Int,
  private ended: Bool,
  private wait_for: Int,
}

// An `Inflate` that gives at most `limit` bytes in all.
def Inflate.start(limit: Int) -> Inflate {
  return Inflate([], 0, [], 0, limit, false, 0);
}

// An `Inflate` for a stream compressed with `window` as the bytes before it (`deflate_piece`).
def Inflate.after(window: Bytes, limit: Int) -> Inflate {
  return Inflate([], 0, last_of(window, 32768), 0, limit, false, 0);
}

// Reads the blocks the input holds whole; gives their bytes.
private def inflate_run(inout s: Inflate) -> Result<Bytes, String> {
  var r = BitReader(0, 0, 0, false);
  take_bits(inout r, s.input, s.skip);
  var out = s.window;
  let base = len(out);
  let top = base + s.limit - s.given;
  var short = false;
  while (!s.ended && !short) {
    let mark = r;
    let mark_len = len(out);
    let got = try read_block(inout r, s.input, inout out, top, s.limit);
    if (got == SHORT) {
      r = mark;
      if (len(out) > mark_len) {
        out = slice(out, 0, mark_len);
      }
      short = true;
    } else if (got == READ_LAST) {
      s.ended = true;
    }
  }
  var used = r.at * 8 - r.count;
  if (s.ended) {
    used = (used + 7) / 8 * 8;
  }
  s.input = slice(s.input, used / 8, len(s.input));
  s.skip = used % 8;
  if (short) {
    s.wait_for = 2 * len(s.input) + 1;
  } else {
    s.wait_for = 0;
  }
  let fresh = slice(out, base, len(out));
  s.given += len(fresh);
  s.window = last_of(out, 32768);
  return Ok(fresh);
}

// Takes the next piece of the stream; gives the bytes of the blocks it completes, which may
// be none. After the last block, the bytes that follow it are kept (`s.rest()`).
def Inflate.add(inout s: Inflate, piece: Bytes) -> Result<Bytes, String> {
  for x in piece {
    s.input.append(x);
  }
  if (s.ended || len(s.input) < s.wait_for) {
    return Ok([]);
  }
  return inflate_run(inout s);
}

// The bytes of the blocks still held; an error when the stream has not ended.
def Inflate.finish(inout s: Inflate) -> Result<Bytes, String> {
  let fresh = try inflate_run(inout s);
  if (!s.ended) {
    return Err("the deflate stream ends before its last block");
  }
  return Ok(fresh);
}

// Whether the last block of the stream has been read.
def Inflate.ended(s: Inflate) -> Bool {
  return s.ended;
}

// The bytes taken after the end of the stream.
def Inflate.rest(s: Inflate) -> Bytes {
  if (s.ended) {
    return s.input;
  }
  return [];
}

// The bytes of a DEFLATE stream, at most `limit` of them.
def inflate(data: Bytes, limit: Int) -> Result<Bytes, String> {
  return inflate_after([], data, limit);
}

// The bytes of a DEFLATE stream compressed with `window` as the bytes before it.
def inflate_after(window: Bytes, data: Bytes, limit: Int) -> Result<Bytes, String> {
  var s = Inflate.after(window, limit);
  s.input = data;
  return s.finish();
}

// The Adler-32 of `data` continued from the Adler-32 `adler` of what came before; that of no
// bytes is 1.
def adler32_more(adler: U32, data: Bytes) -> U32 {
  var a = int(adler & 0xffff);
  var b = int(adler >> 16);
  var i = 0;
  while (i < len(data)) {
    let stop = min(len(data), i + 65536);
    while (i < stop) {
      a += int(data[i]);
      b += a;
      i += 1;
    }
    a = a % 65521;
    b = b % 65521;
  }
  return u32(b << 16 | a);
}

def adler32(data: Bytes) -> U32 {
  return adler32_more(1, data);
}

private def put_be32(inout out: Bytes, x: U32) {
  out.append(u8(x >> 24));
  out.append(u8(x >> 16));
  out.append(u8(x >> 8));
  out.append(u8(x));
}

private def put_le32(inout out: Bytes, x: U32) {
  out.append(u8(x));
  out.append(u8(x >> 8));
  out.append(u8(x >> 16));
  out.append(u8(x >> 24));
}

private def le32(b: Bytes, at: Int) -> U32 {
  return u32(b[at]) | u32(b[at + 1]) << 8 | u32(b[at + 2]) << 16 | u32(b[at + 3]) << 24;
}

// `data` in the zlib format: a header of 2 bytes, the DEFLATE stream, the Adler-32.
def zlib_compress(data: Bytes) -> Bytes {
  var out: Bytes = [0x78, 0x9c];
  for x in deflate(data) {
    out.append(x);
  }
  put_be32(inout out, adler32(data));
  return out;
}

// The bytes of a zlib stream, at most `limit` of them; an error when the stream is not whole,
// its check value does not match, or bytes follow it.
def zlib_decompress(data: Bytes, limit: Int) -> Result<Bytes, String> {
  if (len(data) < 2) {
    return Err("a zlib stream shorter than its header");
  }
  let cmf = int(data[0]);
  let flg = int(data[1]);
  if (cmf & 0x0f != 8 || cmf >> 4 > 7 || (cmf * 256 + flg) % 31 != 0) {
    return Err("not a zlib header");
  }
  if (flg & 0x20 != 0) {
    return Err("a zlib stream that needs a preset dictionary");
  }
  var s = Inflate.start(limit);
  s.input = slice(data, 2, len(data));
  let out = try s.finish();
  let rest = s.rest();
  if (len(rest) < 4) {
    return Err("a zlib stream without its check value");
  }
  let want = u32(rest[0]) << 24 | u32(rest[1]) << 16 | u32(rest[2]) << 8 | u32(rest[3]);
  if (adler32(out) != want) {
    return Err("a zlib stream whose Adler-32 does not match");
  }
  if (len(rest) > 4) {
    return Err("bytes after the end of the zlib stream");
  }
  return Ok(out);
}

// `data` in the gzip format: a header of 10 bytes (no name, no time), the DEFLATE stream, the
// CRC-32 and the length.
def gzip(data: Bytes) -> Bytes {
  var out: Bytes = [0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0xff];
  for x in deflate(data) {
    out.append(x);
  }
  put_le32(inout out, hash.crc32(data));
  put_le32(inout out, u32(len(data)));
  return out;
}

// The bytes of a gzip file, every member of it one after another, at most `limit` of them;
// an error when a member is not whole or its CRC-32 or length does not match.
def gunzip(data: Bytes, limit: Int) -> Result<Bytes, String> {
  var out: Bytes = [];
  var at = 0;
  while (at < len(data) || at == 0) {
    if (at + 10 > len(data) || data[at] != 0x1f || data[at + 1] != 0x8b || data[at + 2] != 8) {
      return Err("not a gzip header");
    }
    let flags = int(data[at + 3]);
    if (flags & 0xe0 != 0) {
      return Err("a gzip header with flags that are not defined");
    }
    var p = at + 10;
    if (flags & 4 != 0) {
      if (p + 2 > len(data)) {
        return Err("a gzip header cut short");
      }
      p += 2 + (int(data[p]) | int(data[p + 1]) << 8);
    }
    let names: List<Int> = [8, 16];
    for flag in names {
      if (flags & flag != 0) {
        while (p < len(data) && data[p] != 0) {
          p += 1;
        }
        p += 1;
      }
    }
    if (flags & 2 != 0) {
      p += 2;
    }
    if (p > len(data)) {
      return Err("a gzip header cut short");
    }
    var s = Inflate.start(limit - len(out));
    s.input = slice(data, p, len(data));
    let member = try s.finish();
    let rest = s.rest();
    if (len(rest) < 8) {
      return Err("a gzip member without its CRC-32 and length");
    }
    if (le32(rest, 0) != hash.crc32(member) || le32(rest, 4) != u32(len(member))) {
      return Err("a gzip member whose CRC-32 or length does not match");
    }
    for x in member {
      out.append(x);
    }
    at = len(data) - len(rest) + 8;
  }
  return Ok(out);
}
)conforma";

const char kJson[] = R"conforma(// std:json - JSON (RFC 8259): a text read into a value, and a value written as a text.
//
// A `Json` is one of seven variants. A number without a point or an exponent that an Int
// holds is read as an `Integer`, any other number as a `Number` (a Float). An `Object`
// keeps its names in the order of the text; a name given twice keeps its first place and
// its last value. A program that has a variant of these names of its own imports the module
// by a name (`import "std:json" as json;`), and its variants are `json.Text(...)` there.
//
// `parse_json` is strict: one value with nothing after it but spaces, no comments, no comma
// after the last item, strings in UTF-8 without control characters, and arrays and objects
// nested at most 128 deep. An error says what was wrong and where: the line, and the column
// counted in bytes. A byte order mark in front of the text is passed over.
//
// `json_text` writes a value on one line, `json_pretty` with each item on a line of its own,
// both as Python's `json.dumps` writes them (with `separators=(",", ":")`, and with
// `indent`): a `Number` with the fewest digits that give the same Float back, and with a
// point or an exponent, so that it is read back as a `Number`. A Float that is not finite,
// which JSON cannot write, is written `null`.
enum Json {
  Null,
  Boolean(Bool),
  Integer(Int),
  Number(Float),
  Text(String),
  Array(List<Json>),
  Object(Map<String, Json>),
}

private const DEPTH: Int = 128;
private const HEX: String = "0123456789abcdef";

private def place(b: Bytes, at: Int) -> String {
  var line = 1;
  var column = 1;
  for i in 0 .. min(at, len(b)) {
    if (b[i] == 10) {
      line += 1;
      column = 1;
    } else {
      column += 1;
    }
  }
  return "line " + str(line) + ", column " + str(column);
}

private def problem(b: Bytes, at: Int, what: String) -> String {
  return what + " at " + place(b, at);
}

private def hex2(c: U8) -> String {
  let n = int(c);
  return slice(HEX, n >> 4, (n >> 4) + 1) + slice(HEX, n & 15, (n & 15) + 1);
}

// What stands at `at`, for an error.
private def shown(b: Bytes, at: Int) -> String {
  if (at >= len(b)) {
    return "the end of the text";
  }
  let c = b[at];
  if (c > 32 && c < 127) {
    let one: Bytes = [c];
    return "`" + text(one) + "`";
  }
  return "the byte 0x" + hex2(c);
}

private def skip(b: Bytes, inout at: Int) {
  while (at < len(b)) {
    let c = b[at];
    if (c == 32 || c == 10 || c == 13 || c == 9) {
      at += 1;
    } else {
      return;
    }
  }
}

private def digit(c: U8) -> Bool {
  return c >= 48 && c <= 57;
}

// Whether the bytes at `at` spell `w`.
private def spells(b: Bytes, at: Int, w: String) -> Bool {
  let ws = bytes(w);
  if (at + len(ws) > len(b)) {
    return false;
  }
  for k in 0 .. len(ws) {
    if (b[at + k] != ws[k]) {
      return false;
    }
  }
  return true;
}

// The number four hexadecimal digits at `at` write, or -1.
private def hex4(b: Bytes, at: Int) -> Int {
  if (at + 4 > len(b)) {
    return -1;
  }
  var v = 0;
  for k in 0 .. 4 {
    let c = int(b[at + k]);
    var d = -1;
    if (c >= 48 && c <= 57) {
      d = c - 48;
    } else if (c >= 97 && c <= 102) {
      d = c - 87;
    } else if (c >= 65 && c <= 70) {
      d = c - 55;
    }
    if (d < 0) {
      return -1;
    }
    v = v * 16 + d;
  }
  return v;
}

// How many bytes the UTF-8 character at `at` takes (RFC 3629: no longer form than it
// needs, no surrogate, nothing above U+10FFFF), or 0 when they are not one.
private def utf8_size(b: Bytes, at: Int) -> Int {
  let c = b[at];
  var size = 0;
  var low: U8 = 0x80;
  var high: U8 = 0xbf;
  if (c >= 0xc2 && c <= 0xdf) {
    size = 2;
  } else if (c == 0xe0) {
    size = 3;
    low = 0xa0;
  } else if (c == 0xed) {
    size = 3;
    high = 0x9f;
  } else if (c >= 0xe1 && c <= 0xef) {
    size = 3;
  } else if (c == 0xf0) {
    size = 4;
    low = 0x90;
  } else if (c == 0xf4) {
    size = 4;
    high = 0x8f;
  } else if (c >= 0xf1 && c <= 0xf3) {
    size = 4;
  } else {
    return 0;
  }
  if (at + size > len(b) || b[at + 1] < low || b[at + 1] > high) {
    return 0;
  }
  for k in 2 .. size {
    if (b[at + k] < 0x80 || b[at + k] > 0xbf) {
      return 0;
    }
  }
  return size;
}

private def put_utf8(inout out: Bytes, code: Int) {
  if (code < 0x80) {
    out.append(u8(code));
  } else if (code < 0x800) {
    out.append(u8(0xc0 | code >> 6));
    out.append(u8(0x80 | code & 0x3f));
  } else if (code < 0x10000) {
    out.append(u8(0xe0 | code >> 12));
    out.append(u8(0x80 | code >> 6 & 0x3f));
    out.append(u8(0x80 | code & 0x3f));
  } else {
    out.append(u8(0xf0 | code >> 18));
    out.append(u8(0x80 | code >> 12 & 0x3f));
    out.append(u8(0x80 | code >> 6 & 0x3f));
    out.append(u8(0x80 | code & 0x3f));
  }
}

// The string whose opening quote is at `at`; `at` goes past its closing quote.
private def string(b: Bytes, inout at: Int) -> Result<String, String> {
  let start = at;
  at += 1;
  var out: Bytes = [];
  while (at < len(b)) {
    let c = b[at];
    if (c == 34) {
      at += 1;
      return Ok(text(out));
    }
    if (c == 92) {
      if (at + 1 >= len(b)) {
        break;
      }
      let e = b[at + 1];
      if (e == 34 || e == 92 || e == 47) {
        out.append(e);
      } else if (e == 98) {
        out.append(8);
      } else if (e == 102) {
        out.append(12);
      } else if (e == 110) {
        out.append(10);
      } else if (e == 114) {
        out.append(13);
      } else if (e == 116) {
        out.append(9);
      } else if (e == 117) {
        let u = hex4(b, at + 2);
        if (u < 0) {
          return Err(problem(b, at, "a \\u escape without four hexadecimal digits"));
        }
        var code = u;
        if (u >= 0xd800 && u <= 0xdfff) {
          var low = -1;
          if (u <= 0xdbff && spells(b, at + 6, "\\u")) {
            low = hex4(b, at + 8);
          }
          if (low < 0xdc00 || low > 0xdfff) {
            return Err(problem(b, at, "a \\u escape of half a UTF-16 pair without its other half"));
          }
          code = 0x10000 + (u - 0xd800 << 10) + low - 0xdc00;
          at += 6;
        }
        put_utf8(inout out, code);
        at += 4;
      } else {
        return Err(problem(b, at, "a backslash before " + shown(b, at + 1) + ", which is no escape of JSON"));
      }
      at += 2;
    } else if (c < 32) {
      return Err(problem(b, at, "a control character (0x" + hex2(c) + ") inside a string, which JSON writes as \\u00" + hex2(c)));
    } else if (c < 128) {
      out.append(c);
      at += 1;
    } else {
      let size = utf8_size(b, at);
      if (size == 0) {
        return Err(problem(b, at, "bytes that are not UTF-8 inside a string"));
      }
      for k in 0 .. size {
        out.append(b[at + k]);
      }
      at += size;
    }
  }
  return Err(problem(b, start, "a string without its closing quote"));
}

// Whether the 19 digits at `first` are at most the largest Int (or, after a minus, the
// smallest).
private def fits(b: Bytes, first: Int, negative: Bool) -> Bool {
  var most = bytes("9223372036854775807");
  if (negative) {
    most = bytes("9223372036854775808");
  }
  for k in 0 .. 19 {
    if (b[first + k] != most[k]) {
      return b[first + k] < most[k];
    }
  }
  return true;
}

private def number(b: Bytes, inout at: Int) -> Result<Json, String> {
  let start = at;
  let n = len(b);
  let negative = b[at] == 45;
  if (negative) {
    at += 1;
  }
  let first = at;
  if (at >= n || !digit(b[at])) {
    return Err(problem(b, at, "a digit expected after `-`, found " + shown(b, at)));
  }
  if (b[at] == 48) {
    at += 1;
    if (at < n && digit(b[at])) {
      return Err(problem(b, start, "a number with a 0 in front of its digits"));
    }
  } else {
    while (at < n && digit(b[at])) {
      at += 1;
    }
  }
  let digits = at - first;
  var whole = true;
  if (at < n && b[at] == 46) {
    whole = false;
    at += 1;
    if (at >= n || !digit(b[at])) {
      return Err(problem(b, at, "a digit expected after the point, found " + shown(b, at)));
    }
    while (at < n && digit(b[at])) {
      at += 1;
    }
  }
  if (at < n && (b[at] == 101 || b[at] == 69)) {
    whole = false;
    at += 1;
    if (at < n && (b[at] == 43 || b[at] == 45)) {
      at += 1;
    }
    if (at >= n || !digit(b[at])) {
      return Err(problem(b, at, "a digit expected in the exponent, found " + shown(b, at)));
    }
    while (at < n && digit(b[at])) {
      at += 1;
    }
  }
  if (whole && (digits < 19 || digits == 19 && fits(b, first, negative))) {
    var v = 0;
    for i in first .. at {
      v = v * 10 - (int(b[i]) - 48);
    }
    if (!negative) {
      v = -v;
    }
    return Ok(Integer(v));
  }
  return match (parse_float(text(slice(b, start, at)))) {
    Some(x) => Ok(Number(x)),
    None => Err(problem(b, start, "a number that is not one")),
  };
}

private def value(b: Bytes, inout at: Int, depth: Int) -> Result<Json, String> {
  skip(b, inout at);
  if (at >= len(b)) {
    return Err(problem(b, at, "a value expected, found the end of the text"));
  }
  let c = b[at];
  if (c == 34) {
    let s = try string(b, inout at);
    return Ok(Text(s));
  }
  if (c == 45 || digit(c)) {
    return number(b, inout at);
  }
  if (c == 91 || c == 123) {
    if (depth >= DEPTH) {
      return Err(problem(b, at, "arrays and objects nested more than " + str(DEPTH) + " deep"));
    }
    at += 1;
    skip(b, inout at);
    if (c == 91) {
      var items: List<Json> = [];
      if (at < len(b) && b[at] == 93) {
        at += 1;
        return Ok(Array(items));
      }
      while (true) {
        let item = try value(b, inout at, depth + 1);
        items.append(item);
        skip(b, inout at);
        if (at < len(b) && b[at] == 44) {
          at += 1;
        } else if (at < len(b) && b[at] == 93) {
          at += 1;
          return Ok(Array(items));
        } else {
          return Err(problem(b, at, "`,` or `]` expected, found " + shown(b, at)));
        }
      }
    }
    var fields: Map<String, Json> = map();
    if (at < len(b) && b[at] == 125) {
      at += 1;
      return Ok(Object(fields));
    }
    while (true) {
      skip(b, inout at);
      if (at >= len(b) || b[at] != 34) {
        return Err(problem(b, at, "a name in quotes expected, found " + shown(b, at)));
      }
      let name = try string(b, inout at);
      skip(b, inout at);
      if (at >= len(b) || b[at] != 58) {
        return Err(problem(b, at, "`:` expected after the name, found " + shown(b, at)));
      }
      at += 1;
      let item = try value(b, inout at, depth + 1);
      fields[name] = item;
      skip(b, inout at);
      if (at < len(b) && b[at] == 44) {
        at += 1;
      } else if (at < len(b) && b[at] == 125) {
        at += 1;
        return Ok(Object(fields));
      } else {
        return Err(problem(b, at, "`,` or `}` expected, found " + shown(b, at)));
      }
    }
  }
  if (spells(b, at, "true")) {
    at += 4;
    return Ok(Boolean(true));
  }
  if (spells(b, at, "false")) {
    at += 5;
    return Ok(Boolean(false));
  }
  if (spells(b, at, "null")) {
    at += 4;
    return Ok(Null);
  }
  return Err(problem(b, at, "a value expected, found " + shown(b, at)));
}

// The value the JSON text `s` writes. A byte order mark at its start is passed over.
def parse_json(s: String) -> Result<Json, String> {
  let b = bytes(s);
  var at = 0;
  if (len(b) >= 3 && b[0] == 0xef && b[1] == 0xbb && b[2] == 0xbf) {
    at = 3;
  }
  let v = try value(b, inout at, 0);
  skip(b, inout at);
  if (at < len(b)) {
    return Err(problem(b, at, "the text goes on after its value with " + shown(b, at)));
  }
  return Ok(v);
}

private def put(inout out: Bytes, s: String) {
  for c in bytes(s) {
    out.append(c);
  }
}

private def put_quoted(inout out: Bytes, s: String) {
  out.append(34);
  for c in bytes(s) {
    if (c == 34 || c == 92) {
      out.append(92);
      out.append(c);
    } else if (c >= 32) {
      out.append(c);
    } else if (c == 10) {
      put(inout out, "\\n");
    } else if (c == 13) {
      put(inout out, "\\r");
    } else if (c == 9) {
      put(inout out, "\\t");
    } else if (c == 8) {
      put(inout out, "\\b");
    } else if (c == 12) {
      put(inout out, "\\f");
    } else {
      put(inout out, "\\u00" + hex2(c));
    }
  }
  out.append(34);
}

// A Float as JSON writes it: the fewest digits that give it back, as Python's `repr`.
private def float_text(x: Float) -> String {
  if (!is_finite(x)) {
    return "null";
  }
  var s = shortest(x);
  let bs = bytes(s);
  var mark = -1;
  for i in 0 .. len(bs) {
    if (bs[i] == 101) {
      mark = i;
    }
  }
  if (mark >= 0 && bs[mark + 1] == 43) {
    var e = 0;
    for i in mark + 2 .. len(bs) {
      e = e * 10 + int(bs[i]) - 48;
    }
    if (e < 16) {
      s = str(x, e + 1);
      mark = -1;
    }
  }
  if (mark < 0) {
    for c in bytes(s) {
      if (c == 46) {
        return s;
      }
    }
    return s + ".0";
  }
  return s;
}

private def line(inout out: Bytes, indent: Int, depth: Int) {
  if (indent > 0) {
    out.append(10);
    for i in 0 .. indent * depth {
      out.append(32);
    }
  }
}

private def put_value(inout out: Bytes, v: Json, indent: Int, depth: Int) {
  match (v) {
    Null => {
      put(inout out, "null");
    }
    Boolean(t) => {
      if (t) {
        put(inout out, "true");
      } else {
        put(inout out, "false");
      }
    }
    Integer(i) => {
      put(inout out, str(i));
    }
    Number(x) => {
      put(inout out, float_text(x));
    }
    Text(s) => {
      put_quoted(inout out, s);
    }
    Array(xs) => {
      out.append(91);
      for i in 0 .. len(xs) {
        if (i > 0) {
          out.append(44);
        }
        line(inout out, indent, depth + 1);
        put_value(inout out, xs[i], indent, depth + 1);
      }
      if (len(xs) > 0) {
        line(inout out, indent, depth);
      }
      out.append(93);
    }
    Object(m) => {
      out.append(123);
      var first = true;
      for name in keys(m) {
        if (!first) {
          out.append(44);
        }
        first = false;
        line(inout out, indent, depth + 1);
        put_quoted(inout out, name);
        out.append(58);
        if (indent > 0) {
          out.append(32);
        }
        put_value(inout out, m[name], indent, depth + 1);
      }
      if (len(m) > 0) {
        line(inout out, indent, depth);
      }
      out.append(125);
    }
  }
}

// `v` as a JSON text on one line, without spaces.
def json_text(v: Json) -> String {
  var out: Bytes = [];
  put_value(inout out, v, 0, 0);
  return text(out);
}

// `v` as a JSON text with each item of an array or an object on a line of its own, `indent`
// spaces further in than the line of the array or object that holds it.
def json_pretty(v: Json, indent: Int) -> String {
  var out: Bytes = [];
  put_value(inout out, v, max(indent, 1), 0);
  return text(out);
}

// `s` as a JSON string, in quotes.
def json_quote(s: String) -> String {
  var out: Bytes = [];
  put_quoted(inout out, s);
  return text(out);
}

// The value of the name `name` of an object; `Null` when there is none.
def Json.field(v: Json, name: String) -> Json {
  return match (v) {
    Object(m) if has(m, name) => m[name],
    _ => Null,
  };
}

// The item `i` of an array, counted from 0; `Null` when there is none.
def Json.item(v: Json, i: Int) -> Json {
  return match (v) {
    Array(xs) if i >= 0 && i < len(xs) => xs[i],
    _ => Null,
  };
}

// Whether `v` is an object with the name `name`.
def Json.has(v: Json, name: String) -> Bool {
  return match (v) {
    Object(m) => has(m, name),
    _ => false,
  };
}

// How many items an array has, how many names an object; 0 for any other value.
def Json.size(v: Json) -> Int {
  return match (v) {
    Array(xs) => len(xs),
    Object(m) => len(m),
    _ => 0,
  };
}

// The items of an array; none for any other value.
def Json.items(v: Json) -> List<Json> {
  var none: List<Json> = [];
  return match (v) {
    Array(xs) => xs,
    _ => none,
  };
}

// The names of an object, in their order; none for any other value.
def Json.names(v: Json) -> List<String> {
  var none: List<String> = [];
  return match (v) {
    Object(m) => keys(m),
    _ => none,
  };
}

def Json.is_null(v: Json) -> Bool {
  return match (v) {
    Null => true,
    _ => false,
  };
}

def Json.as_bool(v: Json) -> Option<Bool> {
  return match (v) {
    Boolean(t) => Some(t),
    _ => None,
  };
}

// An `Int`, or a `Float` that is a whole number an Int holds.
def Json.as_int(v: Json) -> Option<Int> {
  return match (v) {
    Integer(i) => Some(i),
    Number(x) if x >= -9223372036854775808.0 && x < 9223372036854775808.0 && float(int(x)) == x => Some(int(x)),
    _ => None,
  };
}

// A `Float`, or an `Int` as a Float.
def Json.as_float(v: Json) -> Option<Float> {
  return match (v) {
    Number(x) => Some(x),
    Integer(i) => Some(float(i)),
    _ => None,
  };
}

def Json.as_text(v: Json) -> Option<String> {
  return match (v) {
    Text(s) => Some(s),
    _ => None,
  };
}
)conforma";

const char kGrammar[] = R"conforma(// std:grammar - text read by a grammar learned from a treebank.
//
// A treebank is sentences that people have read: each word with its lemma, its part of speech
// and the relation that joins it to the word it depends on, in CoNLL-U (universaldependencies.org).
// `grammar_learn(treebank, text)` learns from it how to read text: where words and sentences
// begin, each word's part of speech, lemma and features, and the relation from each word to its
// head. From the plain text it learns groups of words first: words used alike, by the words seen
// around them, so that a word the treebank does not have is read like the words it is used like
// ("" learns none). The grammar is bytes, the same bytes from the same treebank and text on
// every machine, so a program learns it once, stores it, and loads it when it runs.
//
// `grammar_load(name, grammar)` gives a name its grammar for the rest of the program;
// `sentences` reads text with it. Reading is a function of the name and the text, so it may run
// in `par_collect`. Nothing in the text is kept by the grammar.
//
// A word as the grammar read it. `form` is the word as written, `lemma` its base form, `upos`
// its part of speech (the universal tags: NOUN, VERB, PROPN, ...), `xpos` the treebank's own
// tag, `feats` its features ("Number=Plur|Person=3"), `head` the number of the word it depends
// on in its sentence (1 the first; 0 for the root) and `rel` the relation it has to that word
// (nsubj, obj, appos, conj, ...: the relations the treebank uses, which `grammar_relations`
// lists). `start` and `end` are where it is in the text, in bytes; words written as one token
// ("don't": "do", "n't") share the token's. `group` is the word's group: bit l is the side of
// split l it went to (the first split in bit 0), so words whose first bits are the same are
// used alike; -1 for a word the grammar learned no group for.
struct Word {
  form: String,
  lemma: String,
  upos: String,
  xpos: String,
  feats: String,
  head: Int,
  rel: String,
  start: Int,
  end: Int,
  group: Int,
}

// A sentence: where it is in the text, in bytes, and its words.
struct Sentence {
  start: Int,
  end: Int,
  words: List<Word>,
}

// How well a grammar reads a treebank's sentences: the share of words given the right part of
// speech, treebank tag and lemma; the share given the right head (`uas`) and the right head
// and relation (`las`); and how well the words and sentences found in the treebank's text
// match its own (the F1 score).
struct Scores {
  words: Int,
  upos: Float,
  xpos: Float,
  lemma: Float,
  uas: Float,
  las: Float,
  tokens: Float,
  sentences: Float,
}

// The sentences of `text`, read by the grammar loaded under `name`.
def sentences(name: String, text: String) -> Result<List<Sentence>, String> {
  let packed = try grammar_read(name, text);
  let sentences: List<Sentence> = try unpack(packed);
  return Ok(sentences);
}

// How well the grammar loaded under `name` reads the sentences of `treebank` (CoNLL-U).
def scores(name: String, treebank: String) -> Result<Scores, String> {
  let packed = try grammar_scores(name, treebank);
  let s: Scores = try unpack(packed);
  return Ok(s);
}
)conforma";

// std:links is longer than the 65,536 bytes a C++ compiler must take in one string literal, so it is
// written in pieces, cut at line ends, and joined once.
const char kLinks0[] = R"conforma(// std:links - text read by a grammar written as rules: a link grammar.
//
// A link grammar is a dictionary: each word with a formula of the links it can make to the
// words on its left and on its right. A sentence is read when every word is linked and no two
// links cross; such a set of links is a linkage. Nothing is learned and nothing is counted: the
// dictionary's costs say which readings are less usual, and the rules of its knowledge file say
// what the links of a clause must hold and may not hold. What the links are, and so what kinds
// of relation a text holds, is the dictionary's.
//
// `links_compile(files, language)` compiles a dictionary in the format of the Link Grammar
// project's (data/<language>/4.0.dict and the files beside it): `files` maps each file's path
// ("en/4.0.dict", "en/words/words.n.1") to its text. The grammar is bytes, the same bytes from
// the same files on every machine, so a program compiles it once, stores it, and loads it when
// it runs. `links_load(name, grammar)` gives a name its grammar for the rest of the program;
// `links_names(name)` lists the grammar's links, and `links_entries(name, word)` the entries its
// dictionary lists for a word as written.
//
// The dictionary is read from a space: `links_space(name)` puts the dictionary of the grammar
// loaded under `name` into the space `LinkDictionary` - each kind of word and each kind of link
// a sphere, each word and each end of a connector a point inside its kind, each two connectors
// that join a pair tagged with the link they make, each definition (the formula many entries
// share) a point with edges to the ends it links by and with its template, and each rule a point
// with edges to the kinds of link it names. A template is the definition compiled: two small
// automata, one for the links to the left and one for those to the right, and which end of the
// one goes with which end of the other. The words of a sentence are placeholders of
// definitions: their templates are run, and nothing is written out for them.
//
// The space is saved and loaded as any space is (`save_bytes`, `load_bytes`), so a program puts
// the dictionary in once. `links_reader(name)` reads the parser's tables back from the space
// alone, and `read_links(reader, text)` reads text with them. Reading is a function of the
// reader and the text: it may run in `par_collect`, and it reads the sentences of a text on
// every thread of the program. Nothing in the text is kept by the grammar or the reader.
//
// A sentence is read from the shortest stretches of its words up. What a stretch can link
// depends on its own words alone, so a longer one is made from shorter ones, and the rules of a
// clause are checked where the clause closes. A sentence is read into every linkage of the least
// cost whose clauses keep the rules: none is put before another, and none is left out by a
// count. Where no linkage links every word, the sentence is read as its largest phrases: a
// phrase is a stretch of words that all hang together from one of them, its head, which alone may
// have links still to make farther out. A word that hangs together with nothing next to it is
// set aside, and the others are read again as if it were not there: first those next to a
// phrase, since what lies behind one may hang on once it is gone.
//
// `link_span(reader, text, opens)` reads a stretch of a text that need not be a sentence, and
// `join_spans(reader, a, b)` makes one of two that follow each other: what each can link is kept,
// and only what spans the seam is worked out. So a text grows by a word or a stretch on either
// side. `read_span(reader, span)` reads the stretch as a sentence.
private import "std:list" as list;
private import "std:text" as txt;

// The dictionary of the grammar `links_space` was given: a space of 16 dimensions whose
// entries are found by grade.
space LinkDictionary {
  dim: 16,
  model: spherical,
  channels: grade,
  seed: 1,
  M: 4,
  M_max: 8,
  ef_construction: 16,
}

// A word of a sentence as read: `form` as written, `start` and `end` where it is in the text in
// bytes (the walls the dictionary puts at a sentence's ends take none), `entries` the
// dictionary's entries some kept linkage reads it as ("dog.n"), and `guessed` whether the
// dictionary lists no entry for it (read by its class, or as an unknown word).
struct LinkedWord {
  form: String,
  start: Int,
  end: Int,
  entries: List<String>,
  guessed: Bool,
}

// A link of the kept linkages: the words it joins by their number in the sentence (`left` <
// `right`), its name (its connectors' upper-case part and subscript: "Ss", "MVp", "Js"), which
// end is the head where the dictionary marks one (1 the left word, -1 the right one, 0 neither),
// and whether every kept linkage of the words around it has it (`sure`) or some do.
struct Link {
  left: Int,
  right: Int,
  label: String,
  head: Int,
  sure: Bool,
}

// A stretch of a sentence whose words, but for those set aside, all hang together: its first and
// last word, the words it can hang from (its heads: one in each kept linkage, with links still to
// make farther out; none when it is a whole linkage), what its kept linkages cost, and its readings:
// of the kept linkages, each by its links, those whose links are the shortest in all. Linkages that
// join the same words by links of the same types (the capital letters a name begins with) are one
// reading, which has the links of each. Of a phrase with more than 64, 64 are given.
struct LinkPhrase {
  first: Int,
  last: Int,
  heads: List<Int>,
  cost: Float,
  readings: List<List<Link>>,
}

// A sentence, or a part of one, as read: where it is in the text, its words, the links of the
// kept linkages of its phrases, its phrases by their first word (none lies inside another, but
// two may share words), the words set aside, whether one linkage links every word but those set
// aside (`linked`: it is then the only phrase), and whether it is a whole sentence or a part of
// one (a sentence of more than 252 tokens is cut in two at the punctuation nearest its middle).
struct Linkage {
  start: Int,
  end: Int,
  words: List<LinkedWord>,
  links: List<Link>,
  phrases: List<LinkPhrase>,
  aside: List<Int>,
  linked: Bool,
  whole: Bool,
}

// What `read_links` reads with: the grammar's name, and the dictionary's tables, templates and
// rules read from the space.
struct LinkReader {
  name: String,
  private tables: Tables,
  private templates: Templates,
  private rules: RuleBook,
}

// A stretch of a text and what its words can link, to be joined with those around it: the bytes of
// text it covers, its words with their entries, and its tables. The first word of the tables is an
// empty one, before the first of the stretch.
struct LinkSpan {
  private size: Int,
  private words: List<PWord>,
  private entries: List<String>,
  private defs: List<Int>,
  private went: List<List<Int>>,
  private sent: Sent,
  private spans: Spans,
}

// The most words a sentence is read whole with, its walls among them.
private const MOST_WORDS: Int = 254;

// Puts the dictionary of the grammar loaded under `name` into the space `LinkDictionary`, which
// holds no other: the number of entries it put in.
def links_space(name: String) -> Result<Int, String> with actor_io {
  if (grade(LinkDictionary, "=SETTINGS") != 0) {
    return Err("the space LinkDictionary holds a dictionary already: `renew(LinkDictionary)` empties it");
  }
  let d: Dict = try unpack(try links_dictionary(name));
  return Ok(build(d, name));
}

// A reader of the dictionary in the space `LinkDictionary`, which must be the dictionary of the
// grammar loaded under `name`.
def links_reader(name: String) -> Result<LinkReader, String> with actor_io {
  if (grade(LinkDictionary, "=SETTINGS") == 0) {
    return Err("the space LinkDictionary holds no dictionary: `links_space` puts one in, `load_bytes` a saved one");
  }
  let held = tag_value(tags(LinkDictionary, "=SETTINGS"), "grammar:");
  if (held != name) {
    return Err("the space LinkDictionary holds the dictionary of `" + held + "`, not of `" + name + "`");
  }
  let known = try links_names(name);
  let t = tables_from_space();
  return Ok(LinkReader(name, t, templates_from_space(t), rules_from_space(t)));
}

// The sentences of `text` with their linkages, read by `reader`, the sentences on every thread.
def read_links(reader: LinkReader, text: String) -> Result<List<Linkage>, String> {
  let sentences: List<List<LinkToken>> = try unpack(try links_sentences(reader.name, text));
  let parts = list.par_collect(sentences, fn(toks: List<LinkToken>) => read_part(reader, toks, true));
  var out: List<Linkage> = [];
  for ps in parts {
    for x in ps {
      out.append(x);
    }
  }
  return Ok(out);
}

// The words of a text as a stretch, whatever sentences it holds. `opens`: whether its first word
// may be capitalized because of where it stands (it begins a sentence, or follows a colon or a
// quotation mark), and so is read as its lower-case word too. An error when it has no word, or
// more than a sentence is read whole with.
def link_span(reader: LinkReader, text: String, opens: Bool) -> Result<LinkSpan, String> {
  let sentences: List<List<LinkToken>> = try unpack(try links_sentences(reader.name, text));
  var toks: List<LinkToken> = [];
  for s in sentences {
    for x in s {
      toks.append(x);
    }
  }
  if (len(toks) == 0) {
    return Err("a stretch of a text needs a word");
  }
  if (len(toks) > MOST_WORDS - 2) {
    return Err("a stretch of a text has at most " + str(MOST_WORDS - 2) + " words");
  }
  var x = no_words();
  add_words(reader.tables, reader.name, toks, opens, inout x);
  return Ok(span_of(reader, x, len(bytes(text))));
}

// Two stretches, `b` right after `a`, as one: the places of its words are those in the two texts
// put together. An error when they have more words than a sentence is read whole with.
def join_spans(reader: LinkReader, a: LinkSpan, b: LinkSpan) -> Result<LinkSpan, String> {
  if (len(a.words) + len(b.words) > MOST_WORDS - 2) {
    return Err("a stretch of a text has at most " + str(MOST_WORDS - 2) + " words");
  }
  return Ok(joined(reader, a, b));
}

// A stretch read as a sentence: the walls joined at its ends, and its linkages, or its phrases.
def read_span(reader: LinkReader, span: LinkSpan) -> Linkage {
  var x = span;
  var left = no_words();
  add_wall(reader.tables, "=LEFT-WALL", "LEFT-WALL", 0, inout left);
  if (len(left.words) > 0) {
    x = joined(reader, span_of(reader, left, 0), x);
  }
  var right = no_words();
  add_wall(reader.tables, "=RIGHT-WALL", "RIGHT-WALL", 0, inout right);
  if (len(right.words) > 0) {
    // it stands at the end of the last word
    x = joined(reader, x, span_of(reader, right, 0));
    x.words[len(x.words) - 1] = PWord("RIGHT-WALL", span.words[len(span.words) - 1].end, span.words[len(span.words) - 1].end, false);
  }
  if (len(left.words) > 0) {
    x.words[0] = PWord("LEFT-WALL", span.words[0].start, span.words[0].start, false);
  }
  var c = clauses();
  return phrases_in(reader, x, false, true, inout c);
}

private def cuts_after(form: String) -> Bool {
  return form == "," || form == ";" || form == ":" || form == "--" || form == "—" || form == "–";
}

// A sentence read whole, or, where it has too many words, in two parts cut at the punctuation
// nearest its middle (at its middle where it has none), each read the same way.
private def read_part(r: LinkReader, toks: List<LinkToken>, whole: Bool) -> List<Linkage> {
  if (len(toks) == 0) {
    return [];
  }
  if (len(toks) <= MOST_WORDS - 2) {
    return [read_sentence(r, toks, whole)];
  }
  let mid = len(toks) / 2;
  var cut = 0;
  for k in 1 .. len(toks) {
    if (cuts_after(toks[k - 1].form) && (cut == 0 || abs(k - mid) < abs(cut - mid))) {
      cut = k;
    }
  }
  if (cut == 0) {
    cut = mid;
  }
  var out = read_part(r, slice(toks, 0, cut), false);
  for x in read_part(r, slice(toks, cut, len(toks)), false) {
    out.append(x);
  }
  return out;
}

// A sentence, first as a whole: a link that is part of no whole linkage is let go early, which
// leaves little to look at. Where no whole linkage keeps the rules, its phrases.
private def read_sentence(r: LinkReader, toks: List<LinkToken>, whole: Bool) -> Linkage {
  var x = no_words();
  add_wall(r.tables, "=LEFT-WALL", "LEFT-WALL", toks[0].start, inout x);
  add_words(r.tables, r.name, toks, true, inout x);
  add_wall(r.tables, "=RIGHT-WALL", "RIGHT-WALL", toks[len(toks) - 1].end, inout x);
  var c = clauses();
  let s = sentence_in(r.tables, r.templates, x.went, x.defs, empties(r.tables, x.defs, x.went, walled(x.words), 0), false, []);
  if (all_have_ways(s)) {
    let k = kept_whole(r, s, spans_of(r.tables, s), 0, inout c);
    if (k.found) {
      var at: List<Int> = [];
      for i in 0 .. len(x.words) {
        at.append(i);
      }
      return linkage_of(r.tables, x.words, x.entries, [KeptPhrase(0, len(x.words) - 1, k)], at, true, whole);
    }
  }
  let open = open_sentence(r, x.went, x.defs, walled(x.words));
  let out = phrases_in(r, LinkSpan(0, x.words, x.entries, x.defs, x.went, open, no_spans(0)), true, whole, inout c);
  return out;
}

private def all_have_ways(s: Sent) -> Bool {
  for w in 0 .. s.n {
    if (s.w0[w] == s.w0[w + 1]) {
      return false;
    }
  }
  return true;
}

// The linkages of a stretch, or its largest phrases. Words that hang together with nothing are set
// aside and the others are read again: at once those that no other word can link to, then those
// next to a phrase. `tried`: that no whole linkage of all its words keeps the rules is known already.
private def phrases_in(r: LinkReader, x: LinkSpan, tried: Bool, whole: Bool, inout c: Clauses) -> Linkage {
  // each word of the tables by its number in the stretch; the first is an empty one
  var at: List<Int> = [-1];
  for i in 0 .. len(x.words) {
    at.append(i);
  }
  let wall = walled(x.words);
  var went = x.went;
  var s = x.sent;
  var p = x.spans;
  var known = tried;
  var parts: List<KeptPhrase> = [];
  while (len(went) > 0) {
    // the words that stay
    var stay: List<Bool> = [false];
    for i in 1 .. s.n {
      stay.append(s.l.s0[i + 1] - s.l.s0[i] > 1 || s.r.s0[i + 1] - s.r.s0[i] > 1);
    }
    if (!list.contains(slice(stay, 1, s.n), false)) {
      if (p.n != s.n) {
        p = spans_of(r.tables, s);
      }
      if (!known) {
        let k = kept_whole(r, s, p, 1, inout c);
        if (k.found) {
          return linkage_of(r.tables, x.words, x.entries, [KeptPhrase(1, s.n - 1, k)], at, true, whole);
        }
      }
      var stops: List<Bool> = [false];
      for i in 1 .. s.n {
        stops.append(cuts_after(x.words[at[i]].form));
      }
      parts = kept_phrases(r, s, p, stops, inout c);
      var held: List<Bool> = [];
      for i in 0 .. s.n + 1 {
        held.append(false);
      }
      for k in parts {
        if (k.last > k.first) {
          for i in k.first .. k.last + 1 {
            held[i] = true;
          }
        }
      }
      // where some words hang together, only those next to them go now: what lies behind one may hang on once it is gone
      let some = list.contains(held, true);
      for i in 1 .. s.n {
        stay[i] = held[i] || some && !held[i - 1] && !held[i + 1];
      }
      if (!list.contains(slice(stay, 1, s.n), false)) {
        return linkage_of(r.tables, x.words, x.entries, parts, at, false, whole);
      }
    }
    known = false;
    var at2: List<Int> = [-1];
    var went2: List<List<Int>> = [];
    for i in 1 .. s.n {
      if (stay[i]) {
        at2.append(at[i]);
        went2.append(went[i - 1]);
      }
    }
    at = at2;
    went = went2;
    if (len(went) > 0) {
      s = open_sentence(r, went, x.defs, wall && at[1] == 0);
      p = no_spans(0);
    }
  }
  return linkage_of(r.tables, x.words, x.entries, [], at, false, whole);
}

private def linkage_of(t: Tables, words: List<PWord>, entries: List<String>, parts: List<KeptPhrase>, at: List<Int>, linked: Bool, whole: Bool) -> Linkage {
  let nn = len(t.kname);
  // the links of all the phrases, each with whether every phrase around it has it in every linkage
  var ties: Map<Int, Bool> = [:];
  var uses: List<Map<Int, Bool>> = [];
  for w in words {
    uses.append([:]);
  }
  for k in parts {
    var sure: Map<Int, Bool> = [:];
    for x in k.kept.sure {
      sure[x] = true;
    }
    for x in k.kept.some {
      ties[x] = unwrap_or(get(ties, x), true) && has(sure, x);
    }
    for u in k.kept.uses {
      uses[at[u % 256]][u / 256] = true;
    }
  }
  var all = keys(ties);
  list.sort(inout all);
  var links: List<Link> = [];
  for x in all {
    let l = x / nn / 256;
    let r = x / nn % 256;
    var sure = ties[x];
    if (sure) {
      for k in parts {
        if (k.first <= l && r <= k.last && !holds(k.kept.sure, x)) {
          sure = false;
        }
      }
    }
    links.append(Link(at[l], at[r], t.kname[x % nn], t.khead[x % nn], sure));
  }
  var out: List<LinkedWord> = [];
  for w in 0 .. len(words) {
    var used = keys(uses[w]);
    list.sort(inout used);
    var names: List<String> = [];
    for e in used {
      names.append(entries[e]);
    }
    out.append(LinkedWord(words[w].form, words[w].start, words[w].end, names, words[w].guessed));
  }
  var phrases: List<LinkPhrase> = [];
  var place: Map<Int, Int> = [:];
  for i in 0 .. len(all) {
    place[all[i]] = i;
  }
  for k in parts {
    var heads: List<Int> = [];
    for h in k.kept.heads {
      heads.append(at[h]);
    }
    var readings: List<List<Link>> = [];
    for one in k.kept.readings {
      var ls: List<Link> = [];
      for x in one {
        ls.append(links[unwrap_or(get(place, x), 0)]);
      }
      readings.append(ls);
    }
    phrases.append(LinkPhrase(at[k.first], at[k.last], heads, float(k.kept.cost) / 1000.0, readings));
  }
  phrases = list.sorted_by(phrases, fn(a: LinkPhrase, b: LinkPhrase) => a.first < b.first);
  var there: Map<Int, Bool> = [:];
  for i in at {
    there[i] = true;
  }
  var aside: List<Int> = [];
  for w in 0 .. len(words) {
    if (!has(there, w)) {
      aside.append(w);
    }
  }
  return Linkage(words[0].start, words[len(words) - 1].end, out, links, phrases, aside, linked, whole);
}

// Whether a sorted list holds a number.
private def holds(xs: List<Int>, x: Int) -> Bool {
  var a = 0;
  var b = len(xs);
  while (a < b) {
    let m = (a + b) / 2;
    if (xs[m] < x) {
      a = m + 1;
    } else {
      b = m;
    }
  }
  return a < len(xs) && xs[a] == x;
}

// --- the dictionary, put into its space ------------------------------------------------------------------------------
private struct DConnector {
  name: String,
  upper: Int,
  lower: String,
  head: String,
  reach: Int,
}

// A part of a formula: a connector (kind 0) to the left (`dir` -1) or to the right (1), or all of its parts (1), or any
// one of them (2).
private struct DNode {
  kind: Int,
  dir: Int,
  multi: Bool,
  cost: Float,
  con: Int,
  kids: List<Int>,
}

private struct DEntry {
  name: String,
  root: Int,
}

private struct DWord {
  form: String,
  entries: List<Int>,
}

// What `links_dictionary` packs. `empty_left`, `common`, `named`: per entry whether it can link left by the empty
// connector, is a common word that may name something when capitalized, or names something.
private struct Dict {
  uppers: List<String>,
  connectors: List<DConnector>,
  nodes: List<DNode>,
  entries: List<DEntry>,
  words: List<DWord>,
  left_wall: List<Int>,
  right_wall: List<Int>,
  unknown: List<Int>,
  joins: List<Int>,
  max_cost: Float,
  empty_con: Int,
  empty_left: List<Bool>,
  common: List<Bool>,
  named: List<Bool>,
  quotes: List<String>,
  bullets: List<String>,
  rules: List<String>,
}

private const DIM: Int = 16;
private const RADIUS: Float = 0.3;
// How many entries one call puts into the space: each call is answered well within the program's ask timeout (5
// seconds unless the program says otherwise) on a machine whose every thread is busy. A sphere costs more than a point.
private const CHUNK: Int = 1024;
private const CAP_CHUNK: Int = 128;

// The k-th place for a sphere or a group of nodes: the k-th vector with four coordinates of 1 or -1 and the rest 0. Two
// of them are at least 0.72 apart (a cosine of at most 3/4), so spheres of radius 0.3 about them never meet.
private def place(k: Int) -> Vec {
  var v: Vec = [0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0];
  var n = k / 16;
  let signs = k % 16;
  var picked = 0;
  for a in 0 .. DIM {
    for b in a + 1 .. DIM {
      for c in b + 1 .. DIM {
        for d in c + 1 .. DIM {
          if (picked == n) {
            v[a] = 1.0;
            v[b] = 1.0;
            v[c] = 1.0;
            v[d] = 1.0;
            if (signs % 2 == 1) {
              v[a] = -1.0;
            }
            if (signs / 2 % 2 == 1) {
              v[b] = -1.0;
            }
            if (signs / 4 % 2 == 1) {
              v[c] = -1.0;
            }
            if (signs / 8 % 2 == 1) {
              v[d] = -1.0;
            }
            return v * 0.5;
          }
          picked += 1;
        }
      }
    }
  }
  return v;
}

// A number from 0 to 1 drawn from `x` (splitmix64): the same `x`, the same number.
private def drawn(x: Int) -> Float {
  var z: U64 = u64(x) + 0x9E3779B97F4A7C15;
  z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9;
  z = (z ^ z >> 27) * 0x94D049BB133111EB;
  z = z ^ z >> 31;
  return float(int(z >> 11)) / 9007199254740992.0;
}

// The i-th point about centre `c`, at an angle of 0.02 to 0.27 from it, in a direction drawn from `i` and `salt`.
private def about(c: Vec, i: Int, salt: Int) -> Vec {
  var t: Vec = c * 0.0;
  for k in 0 .. DIM {
    t[k] = drawn(i * 64 + salt * 1000003 + k) - 0.5;
  }
  t = t - c * dot(t, c);
  t = t * (1.0 / norm(t));
  let a = 0.02 + 0.25 * drawn(i * 64 + salt * 1000003 + 63);
  return c * cos(a) + t * sin(a);
}

// What an entry adds to the spelling of its word: ".n" for "dog.n" of "dog"; the whole name after "=" when it does not
// begin with the spelling.
private def suffix(form: String, name: String) -> String {
  if (txt.starts_with(name, form)) {
    return slice(name, len(form), len(name));
  }
  return "=" + name;
}

private def kind_key(d: Dict, w: DWord) -> String {
  var key = "";
  for e in w.entries {
    key += suffix(w.form, d.entries[e].name) + "\x01" + str(d.entries[e].root) + "\x02";
  }
  return key;
}

private def word_list(d: Dict) -> List<DWord> {
  var all = d.words;
  all.append(DWord("=LEFT-WALL", d.left_wall));
  all.append(DWord("=RIGHT-WALL", d.right_wall));
  all.append(DWord("=UNKNOWN", d.unknown));
  return all;
}

private def end_name(d: Dict, c: Int, dir: Int) -> String {
  if (dir > 0) {
    return "r:" + d.connectors[c].name;
  }
  return "l:" + d.connectors[c].name;
}

// The name of the link two connectors make: the upper part, then letter by letter the subscript of either where the
// other has none or '*'.
private def link_label(d: Dict, a: Int, b: Int) -> String {
  let x = bytes(d.connectors[a].lower);
  let y = bytes(d.connectors[b].lower);
  var out = d.uppers[d.connectors[a].upper];
  var i = 0;
  while (i < len(x) || i < len(y)) {
    var cx: U8 = 42;
    var cy: U8 = 42;
    if (i < len(x)) {
      cx = x[i];
    }
    if (i < len(y)) {
      cy = y[i];
    }
    if (cx == 42) {
      out += text([cy]);
    } else {
      out += text([cx]);
    }
    i += 1;
  }
  return out;
}

private def flush_points(inout names: List<String>, inout vecs: List<Vec>) with actor_io {
  if (len(names) > 0) {
    insert_all(LinkDictionary, names, vecs);
    names = [];
    vecs = [];
  }
}

private def flush_edges(inout froms: List<String>, inout tos: List<String>, inout tags: List<String>) with actor_io {
  if (len(froms) > 0) {
    insert_edges(LinkDictionary, froms, tos, tags);
    froms = [];
    tos = [];
    tags = [];
  }
}

private def def_name(k: Int) -> String {
  return "d:" + str(k);
}

// The dictionary put into the space: how many entries.
private def build(d: Dict, grammar: String) -> Int with actor_io {
  let words = word_list(d);
  // The definitions: the formulas the entries have, in the order their first entry comes.
  var def_of: Map<Int, Int> = [:];
  var roots: List<Int> = [];
  var empty: List<Bool> = [];
  var common: List<Bool> = [];
  var named: List<Bool> = [];
  for e in 0 .. len(d.entries) {
    let root = d.entries[e].root;
    if (!has(def_of, root)) {
      def_of[root] = len(roots);
      roots.append(root);
      empty.append(d.empty_left[e]);
      common.append(d.common[e]);
      named.append(d.named[e]);
    }
  }
  // Kinds of word: the words with the same entries, up to their spelling, in the order their first word comes.
  var kind_of: Map<String, Int> = [:];
  var first: List<Int> = [];
  var word_kind: List<Int> = [];
  for i in 0 .. len(words) {
    let key = kind_key(d, words[i]);
    if (!has(kind_of, key)) {
      kind_of[key] = len(first);
      first.append(i);
    }
    word_kind.append(kind_of[key]);
  }
  let kinds = len(first);
  // The spheres: kinds of word, then kinds of link.
  var names: List<String> = [];
  var centres: List<Vec> = [];
  var radii: List<Float> = [];
  for k in 0 .. kinds {
    names.append("k:" + str(k));
    centres.append(place(k));
    radii.append(RADIUS);
  }
  for u in 0 .. len(d.uppers) {
    names.append("u:" + d.uppers[u]);
    centres.append(place(kinds + u));
    radii.append(RADIUS);
  }
  var at = 0;
  while (at < len(names)) {
    let to = min(at + CAP_CHUNK, len(names));
    insert_caps(LinkDictionary, slice(names, at, to), slice(centres, at, to), slice(radii, at, to));
    at = to;
  }
  // The points: words in their kinds, the ends of the connectors in their kinds of link, the definitions, the rules and
  // what the dictionary says of itself in places of their own.
  var pn: List<String> = [];
  var pv: List<Vec> = [];
  for i in 0 .. len(words) {
    pn.append("w:" + words[i].form);
    pv.append(about(place(word_kind[i]), i, 1));
    if (len(pn) >= CHUNK) {
      flush_points(inout pn, inout pv);
    }
  }
  for c in 0 .. len(d.connectors) {
    let centre = place(kinds + d.connectors[c].upper);
    pn.append(end_name(d, c, 1));
    pv.append(about(centre, c, 2));
    pn.append(end_name(d, c, -1));
    pv.append(about(centre, c, 3));
    if (len(pn) >= CHUNK) {
      flush_points(inout pn, inout pv);
    }
  }
  let groups = kinds + len(d.uppers);
  for k in 0 .. len(roots) {
    pn.append(def_name(k));
    pv.append(about(place(groups + k / 64), k, 4));
    if (len(pn) >= CHUNK) {
      flush_points(inout pn, inout pv);
    }
  }
  let last = groups + len(roots) / 64 + 1;
  for i in 0 .. len(d.rules) {
    pn.append("q:" + str(i));
    pv.append(about(place(last), i, 5));
  }
  pn.append("=SETTINGS");
  pv.append(place(last + 1));
  flush_points(inout pn, inout pv);
  let points = len(words) + 2 * len(d.connectors) + len(roots) + len(d.rules) + 1;
  // The pairs: the right end of a connector and the left end of one it joins.
  var qn: List<String> = [];
  var qa: List<String> = [];
  var qb: List<String> = [];
  var qt: List<List<String>> = [];
  var j = 0;
  while (j < len(d.joins)) {
    let a = d.joins[j];
    let b = d.joins[j + 1];
    qn.append("j:" + d.connectors[a].name + "|" + d.connectors[b].name);
    qa.append(end_name(d, a, 1));
    qb.append(end_name(d, b, -1));
    qt.append([link_label(d, a, b)]);
    if (len(qn) >= CHUNK) {
      insert_pairs(LinkDictionary, qn, qa, qb, qt);
      qn = [];
      qa = [];
      qb = [];
      qt = [];
    }
    j += 2;
  }
  if (len(qn) > 0) {
    insert_pairs(LinkDictionary, qn, qa, qb, qt);
  }
  // The edges: kinds of word to the definitions of their entries.
  var ef: List<String> = [];
  var et: List<String> = [];
  var eg: List<String> = [];
  for k in 0 .. kinds {
    let w = words[first[k]];
    for e in w.entries {
      ef.append("k:" + str(k));
      et.append(def_name(def_of[d.entries[e].root]));
      eg.append(suffix(w.form, d.entries[e].name));
    }
    if (len(ef) >= CHUNK) {
      flush_edges(inout ef, inout et, inout eg);
    }
  }
  // Definitions, compiled, to the ends they link by.
  let most = min(thousandths(d.max_cost), WAY_COST - NO_COST - 1);
  let nodes = d.nodes;
  let parts = list.par_collect_range(0, PARTS, fn(p: Int) => templates_of(nodes, roots, most, p));
  for k in 0 .. len(roots) {
    let x = parts[k % PARTS][k / PARTS];
    let name = def_name(k);
    tag(LinkDictionary, name, "template:" + x.packed);
    if (empty[k]) {
      tag(LinkDictionary, name, "empty");
    }
    if (common[k]) {
      tag(LinkDictionary, name, "common");
    }
    if (named[k]) {
      tag(LinkDictionary, name, "name");
    }
    for c in x.lefts {
      ef.append(name);
      et.append(end_name(d, c, -1));
      eg.append("links by");
    }
    for c in x.rights {
      ef.append(name);
      et.append(end_name(d, c, 1));
      eg.append("links by");
    }
    if (len(ef) >= CHUNK) {
      flush_edges(inout ef, inout et, inout eg);
    }
  }
  // What the dictionary says of itself: its settings as tags of a point of its own, with edges to every kind of word,
  // every kind of link and every rule.
  tag(LinkDictionary, "=SETTINGS", "grammar:" + grammar);
  tag(LinkDictionary, "=SETTINGS", "definitions:" + str(len(roots)));
  tag(LinkDictionary, "=SETTINGS", "connectors:" + str(len(d.connectors)));
  if (d.empty_con >= 0) {
    tag(LinkDictionary, "=SETTINGS", "empty:" + str(d.empty_con));
  }
  for q in d.quotes {
    tag(LinkDictionary, "=SETTINGS", "quote:" + q);
  }
  for q in d.bullets {
    tag(LinkDictionary, "=SETTINGS", "bullet:" + q);
  }
  for c in 0 .. len(d.connectors) {
    var reach = d.connectors[c].reach;
    if (reach < 0) {
      reach = 255;
    }
    tag(LinkDictionary, end_name(d, c, 1), "number:" + str(c));
    tag(LinkDictionary, end_name(d, c, 1), "reach:" + str(reach));
  }
  for k in 0 .. kinds {
    ef.append("=SETTINGS");
    et.append("k:" + str(k));
    eg.append("kind");
  }
  for u in d.uppers {
    ef.append("=SETTINGS");
    et.append("u:" + u);
    eg.append("link kind");
  }
  // The rules of the knowledge file: each as written, with edges to the kinds of link it names.
  for i in 0 .. len(d.rules) {
    let name = "q:" + str(i);
    tag(LinkDictionary, name, "rule:" + d.rules[i]);
    ef.append("=SETTINGS");
    et.append(name);
    eg.append("rule");
    var named_kinds: Map<String, Bool> = [:];
    for x in slice(txt.split(d.rules[i], " "), 1, len(txt.split(d.rules[i], " "))) {
      let u = "u:" + upper_part(x);
      if (!has(named_kinds, u) && list.contains(d.uppers, upper_part(x))) {
        named_kinds[u] = true;
        ef.append(name);
        et.append(u);
        eg.append("names");
      }
    }
  }
  flush_edges(inout ef, inout et, inout eg);
  return len(names) + points + len(d.joins) / 2;
}

private def upper_part(pattern: String) -> String {
  let b = bytes(pattern);
  var n = 0;
  while (n < len(b) && (is_upper_byte(b[n]) || b[n] == 95)) {
    n += 1;
  }
  return text(slice(b, 0, n));
}

// Into how many parts the definitions are shared out to be compiled, each part by one thread.
private const PARTS: Int = 16;

// --- templates: each definition compiled ------------------------------------------------------------------------------
// A definition - the formula an entry has, which many entries share - says which links a word may
// make. Written out it is a list of ways, tens of thousands for a verb. Compiled, it is two small
// automata, one for the links to the left and one for those to the right, each read from the
// nearest link outward, and a table of which end of the one goes with which end of the other, at
// which cost. The ways are worked out here once, when the dictionary is put into its space. Lists
// of links written as paths of a tree: a list is the number of its last link, whose `up` is the
// list without it. `con` is the connector * 2, + 1 when it may link many times.
private struct Paths {
  up: List<Int>,
  con: List<Int>,
  kids: Table,
  after: Table,
}

private def paths() -> Paths {
  return Paths([0], [-1], table(12), table(12));
}

private def with_link(inout p: Paths, x: Int, con: Int) -> Int {
  let k = x * 65536 + con + 1;
  let spot = slot(p.kids, k);
  if (p.kids.keys[spot] == k) {
    return p.kids.vals[spot];
  }
  let id = len(p.up);
  p.up.append(x);
  p.con.append(con);
  put(inout p.kids, k, id);
  return id;
}

// The list `x` with the list `y` after it (its links farther out).
private def with_list(inout p: Paths, x: Int, y: Int) -> Int {
  if (y == 0) {
    return x;
  }
  if (x == 0) {
    return y;
  }
  let k = x * 4294967296 + y;
  let spot = slot(p.after, k);
  if (p.after.keys[spot] == k) {
    return p.after.vals[spot];
  }
  let yu = p.up[y];
  let yc = p.con[y];
  let up = with_list(inout p, x, yu);
  let made = with_link(inout p, up, yc);
  put(inout p.after, k, made);
  return made;
}

// A way in one number: its list to the left, its list to the right and its cost in thousandths, so that sorted ways
// come by their lists, the cheapest first. A cost may be below zero: it is kept as so many above `NO_COST`.
private const WAY_COST: Int = 32768;
private const NO_COST: Int = 8192;
private const WAY_LIST: Int = 16777216;

// What a formula is compiled with: `most`, the costliest way a word may be read in, in thousandths;
// `known`, the ways of each part worked out so far.
private struct Compiler {
  nodes: List<DNode>,
  most: Int,
  l: Paths,
  r: Paths,
  known: Map<Int, List<Int>>,
}

private def thousandths(c: Float) -> Int {
  return int(round(c * 1000.0));
}

// Each two lists once, at the least cost.
private def once(inout ways: List<Int>) {
  list.sort(inout ways);
  var at = 0;
  var last = -1;
  for i in 0 .. len(ways) {
    let two = ways[i] / WAY_COST;
    if (two != last) {
      ways[at] = ways[i];
      at += 1;
      last = two;
    }
  }
  ways = slice(ways, 0, at);
}

private def ways_of(inout c: Compiler, id: Int) -> List<Int> {
  match (get(c.known, id)) {
    Some(ws) => {
      return ws;
    }
    None => {
    }
  }
  let n = c.nodes[id];
  let own = max(thousandths(n.cost), -NO_COST);
  var out: List<Int> = [];
  if (n.kind == 0) {
    var con = n.con * 2;
    if (n.multi) {
      con += 1;
    }
    if (own <= c.most) {
      if (n.dir < 0) {
        let x = with_link(inout c.l, 0, con);
        out.append(x * WAY_LIST * WAY_COST + own + NO_COST);
      } else {
        let x = with_link(inout c.r, 0, con);
        out.append(x * WAY_COST + own + NO_COST);
      }
    }
  } else if (n.kind == 2) {
    for x in n.kids {
      let ws = ways_of(inout c, x);
      for w in ws {
        let k = w % WAY_COST + own;
        if (k <= c.most + NO_COST) {
          out.append(w - w % WAY_COST + max(k, 0));
        }
      }
    }
    once(inout out);
  } else {
    if (own <= c.most) {
      out.append(own + NO_COST);
    }
    for x in n.kids {
      let ws = ways_of(inout c, x);
      var next: List<Int> = [];
      for a in out {
        let ac = a % WAY_COST;
        let al = a / WAY_COST / WAY_LIST;
        let ar = a / WAY_COST % WAY_LIST;
        for b in ws {
          let k = max(ac + b % WAY_COST - NO_COST, 0);
          if (k > c.most + NO_COST) {
            continue;
          }
          let l = with_list(inout c.l, al, b / WAY_COST / WAY_LIST);
          let r = with_list(inout c.r, ar, b / WAY_COST % WAY_LIST);
          next.append((l * WAY_LIST + r) * WAY_COST + k);
        }
      }
      once(inout next);
      out = next;
    }
  }
  c.known[id] = out;
  return out;
}

// One side of a definition: `ends` its lists, each with the class of its end and what the end costs. Two states that go
// on alike are one; costs are met as early as they can be; a link that may be made many times leads from its state back
// to it.
// An edge is from, to, connector and cost; an end is state, class and cost.
private struct Lane {
  states: Int,
  edges: List<List<Int>>,
  ends: List<List<Int>>,
}

private def lane(p: Paths, ends: List<Int>, classes: List<Int>, costs: List<Int>) -> Lane {
  var fin: Map<Int, Int> = [:];
  var all: List<Int> = [0];
  var seen: Map<Int, Bool> = [0: true];
  for i in 0 .. len(ends) {
    fin[ends[i]] = i;
    var x = ends[i];
    while (!has(seen, x)) {
      seen[x] = true;
      all.append(x);
      x = p.up[x];
    }
  }
  list.sort(inout all);
  // from the farthest out inward: a list comes after the one it is made of
  var kids: Map<Int, List<Int>> = [:];
  var class_of: Map<Int, Int> = [:];
  var least: Map<Int, Int> = [:];
  var made: Map<List<Int>, Int> = [:];
  var first: List<Int> = [];
  var i = len(all) - 1;
  while (i >= 0) {
    let x = all[i];
    i -= 1;
    var ks = unwrap_or(get(kids, x), []);
    // by connector
    list.sort(inout ks);
    let f = unwrap_or(get(fin, x), -1);
    var m = 1000000000;
    if (f >= 0) {
      m = costs[f];
    }
    for k in ks {
      m = min(m, least[k % 4294967296]);
    }
    least[x] = m;
    var loop = -1;
    if (x == 0) {
      loop = -2;
    } else if (p.con[x] % 2 == 1) {
      loop = p.con[x] / 2;
    }
    var key: List<Int> = [loop, -1, 0];
    if (f >= 0) {
      key[1] = classes[f];
      key[2] = costs[f] - m;
    }
    for k in ks {
      let y = k % 4294967296;
      key.append(k / 4294967296);
      key.append(class_of[y]);
      key.append(least[y] - m);
    }
    match (get(made, key)) {
      Some(c) => {
        class_of[x] = c;
      }
      None => {
        class_of[x] = len(first);
        made[key] = len(first);
        first.append(x);
      }
    }
    if (x != 0) {
      let u = p.up[x];
      let mine = p.con[x] / 2 * 4294967296 + x;
      match (get(kids, u)) {
        Some(ys) => {
          var zs = ys;
          zs.append(mine);
          kids[u] = zs;
        }
        None => {
          kids[u] = [mine];
        }
      }
    }
  }
  // the start is state 0, and a link leads to a later state
  let n = len(first);
  var out = Lane(n, [], []);
  let start = least[0];
  for s in 0 .. n {
    let x = first[n - 1 - s];
    let f = unwrap_or(get(fin, x), -1);
    if (f >= 0) {
      out.ends.append([s, classes[f], costs[f] - least[x] + start]);
    }
    if (x != 0 && p.con[x] % 2 == 1) {
      out.edges.append([s, s, p.con[x] / 2, 0]);
    }
    var ks = unwrap_or(get(kids, x), []);
    list.sort(inout ks);
    for k in ks {
      let y = k % 4294967296;
      out.edges.append([s, n - 1 - class_of[y], k / 4294967296, least[y] - least[x]]);
    }
  }
  return out;
}

// A definition compiled: its two lanes, and per class of left ends the classes of right ends each
// goes with and the cost.
private struct Template {
  l: Lane,
  r: Lane,
  rows: List<List<Int>>,
}

private def template_of(inout c: Compiler, root: Int) -> Template {
  let ways = ways_of(inout c, root);
  // the left lists, each with its right lists and costs; those with the same right lists, but for a cost, are one class
  var lefts: List<Int> = [];
  var lclass: List<Int> = [];
  var lcost: List<Int> = [];
  var rows: List<List<Int>> = [];
  var row_of: Map<List<Int>, Int> = [:];
  var i = 0;
  while (i < len(ways)) {
    let l = ways[i] / WAY_COST / WAY_LIST;
    var j = i;
    var m = WAY_COST;
    while (j < len(ways) && ways[j] / WAY_COST / WAY_LIST == l) {
      m = min(m, ways[j] % WAY_COST);
      j += 1;
    }
    var row: List<Int> = [];
    for x in i .. j {
      row.append(ways[x] % (WAY_COST * WAY_LIST) - m);
    }
    lefts.append(l);
    lcost.append(m - NO_COST);
    match (get(row_of, row)) {
      Some(k) => {
        lclass.append(k);
      }
      None => {
        lclass.append(len(rows));
        row_of[row] = len(rows);
        rows.append(row);
      }
    }
    i = j;
  }
  // the right lists the same way
  var cols: List<Int> = [];
  for a in 0 .. len(rows) {
    for x in rows[a] {
      cols.append((x / WAY_COST * 4194304 + a) * WAY_COST + x % WAY_COST);
    }
  }
  list.sort(inout cols);
  var rights: List<Int> = [];
  var rclass: List<Int> = [];
  var rcost: List<Int> = [];
  var col_of: Map<List<Int>, Int> = [:];
  var table_rows: List<List<Int>> = [];
  for a in 0 .. len(rows) {
    table_rows.append([]);
  }
  i = 0;
  while (i < len(cols)) {
    let r = cols[i] / WAY_COST / 4194304;
    var j = i;
    var m = WAY_COST;
    while (j < len(cols) && cols[j] / WAY_COST / 4194304 == r) {
      m = min(m, cols[j] % WAY_COST);
      j += 1;
    }
    var col: List<Int> = [];
    for x in i .. j {
      col.append(cols[x] % (WAY_COST * 4194304) - m);
    }
    rights.append(r);
    rcost.append(m);
    match (get(col_of, col)) {
      Some(k) => {
        rclass.append(k);
      }
      None => {
        let k = len(col_of);
        rclass.append(k);
        col_of[col] = k;
        for x in col {
          table_rows[x / WAY_COST].append(k);
          table_rows[x / WAY_COST].append(x % WAY_COST);
        }
      }
    }
    i = j;
  }
  return Template(lane(c.l, lefts, lclass, lcost), lane(c.r, rights, rclass, rcost), table_rows);
}

// A definition as it is put into the space: the connectors it links by on each side, each once, and its template as
// text.
private struct Compiled {
  lefts: List<Int>,
  rights: List<Int>,
  packed: String,
}

// The definitions `part`, `part + PARTS`, .. compiled: a part of a formula that several of them
// hold is worked out once.
private def templates_of(nodes: List<DNode>, roots: List<Int>, most: Int, part: Int) -> List<Compiled> {
  var c = Compiler(nodes, most, paths(), paths(), [:]);
  var out: List<Compiled> = [];
  var k = part;
  while (k < len(roots)) {
    let x = template_of(inout c, roots[k]);
    var ns: Bytes = [];
    lane_packed(x.l, inout ns);
    lane_packed(x.r, inout ns);
    number_packed(len(x.rows), inout ns);
    for row in x.rows {
      number_packed(len(row) / 2, inout ns);
      for v in row {
        number_packed(v, inout ns);
      }
    }
    out.append(Compiled(connectors_of(x.l), connectors_of(x.r), text(ns)));
    k += PARTS;
  }
  return out;
}

private def connectors_of(x: Lane) -> List<Int> {
  var seen: Map<Int, Bool> = [:];
  for e in x.edges {
    seen[e[2]] = true;
  }
  var out = keys(seen);
  list.sort(inout out);
  return out;
}

private def lane_packed(x: Lane, inout out: Bytes) {
  number_packed(x.states, inout out);
  number_packed(len(x.edges), inout out);
  for e in x.edges {
    for v in e {
      number_packed(v, inout out);
    }
  }
  number_packed(len(x.ends), inout out);
  for e in x.ends {
    for v in e {
      number_packed(v, inout out);
    }
  }
}

// A number as characters of the 64 from '0' to 'o': five bits each, the lowest first, and a sixth
// that says more follow; the sign is the lowest bit.
private def number_packed(v: Int, inout out: Bytes) {
  var x = v * 2;
  if (v < 0) {
    x = -1 - v * 2;
  }
  while (x >= 32) {
    out.append(u8(48 + 32 + x % 32));
    x = x / 32;
  }
  out.append(u8(48 + x));
}

private def number_at(b: Bytes, inout at: Int) -> Int {
  var x = 0;
  var shift = 0;
  while (b[at] >= 80) {
    x += int(b[at]) - 80 << shift;
    shift += 5;
    at += 1;
  }
  x += int(b[at]) - 48 << shift;
  at += 1;
  if (x % 2 == 1) {
    return -(x / 2) - 1;
  }
  return x / 2;
}

// --- the reader's tables, read back from the space --------------------------------------------------------------------
// The kinds of link and the connectors, by their numbers in the dictionary; which join (`mbits`: a
// row of bits per right connector, `stride` words of 64), and the link they make: one of the links
// by name and head mark (`kname`, `khead`: 1 the left word, -1 the right one, 0 neither), its
// number in `kind_of` by right connector * `nc` + left connector; the connectors each joins (`j`,
// from `j0`); and the words, by kind, with the entries of each kind. Per kind of word, `ksuf` is
// what each of its entries adds to the word's spelling and `kdef` its definition; per definition,
// `empty`, `common` and `named` say whether it can link left by the empty connector, is a common
// word's, or a name's.
private struct Tables {
  cupper: List<Int>,
  creach: List<Int>,
  uppers: Int,
  nc: Int,
  stride: Int,
  mbits: List<U64>,
  kind_of: Table,
  kname: List<String>,
  khead: List<Int>,
  j0: List<Int>,
  j: List<Int>,
  word_kind: Map<String, Int>,
  ksuf: List<List<String>>,
  kdef: List<List<Int>>,
  empty: List<Bool>,
  common: List<Bool>,
  named: List<Bool>,
  empty_con: Int,
  quotes: List<String>,
  bullets: List<String>,
}

private def after(t: String, head: String) -> String {
  return slice(t, len(head), len(t));
}

private def tag_value(ts: List<String>, head: String) -> String {
  for t in ts {
    if (txt.starts_with(t, head)) {
      return after(t, head);
    }
  }
  return "";
}

private def tag_number(ts: List<String>, head: String, other: Int) -> Int {
  return unwrap_or(txt.parse_int(tag_value(ts, head)), other);
}

private def is_lower_byte(b: U8) -> Bool {
  return b >= 97 && b <= 122;
}

private def is_upper_byte(b: U8) -> Bool {
  return b >= 65 && b <= 90;
}

private def joins(t: Tables, a: Int, b: Int) -> Bool {
  return t.mbits[a * t.stride + b / 64] >> u64(b % 64) & u64(1) != u64(0);
}

// Which end of a link is the head, by the marks of its connectors: 1 the left word, -1 the right one, 0 neither.
private def head_of(a: String, b: String) -> Int {
  if (a == "h" || b == "d") {
    return 1;
  }
  if (a == "d" || b == "h") {
    return -1;
  }
  return 0;
}

private def tables_from_space() -> Tables with actor_io {
  let st = tags(LinkDictionary, "=SETTINGS");
  var quotes: List<String> = [];
  var bullets: List<String> = [];
  for x in st {
    if (txt.starts_with(x, "quote:")) {
      quotes.append(after(x, "quote:"));
    }
    if (txt.starts_with(x, "bullet:")) {
      bullets.append(after(x, "bullet:"));
    }
  }
  // The connectors: each has its right end inside the sphere of its kind of link, and so have the pairs that join.
  let nc = tag_number(st, "connectors:", 0);
  var cupper: List<Int> = [];
  var chead: List<String> = [];
  var creach: List<Int> = [];
  for c in 0 .. nc {
    cupper.append(0);
    chead.append("");
    creach.append(0);
  }
  var cid: Map<String, Int> = [:];
  var pairs: List<String> = [];
  let kinds = edges_out(LinkDictionary, "=SETTINGS", "link kind");
  for ui in 0 .. len(kinds) {
    let ub = bytes(after(kinds[ui], "u:"));
    for h in under(LinkDictionary, kinds[ui]) {
      if (txt.starts_with(h.name, "r:")) {
        let name = after(h.name, "r:");
        let ts = tags(LinkDictionary, h.name);
        let c = tag_number(ts, "number:", 0);
        cid[name] = c;
        cupper[c] = ui;
        creach[c] = tag_number(ts, "reach:", 0);
        // A connector's name is its head mark (h or d, when it has one), its upper part, then its subscript.
        let b = bytes(name);
        if (len(b) > len(ub) && is_lower_byte(b[0]) && slice(b, 1, 1 + len(ub)) == ub) {
          chead[c] = text([b[0]]);
        }
      } else if (txt.starts_with(h.name, "j:")) {
        pairs.append(h.name);
      }
    }
  }
  let stride = (nc + 63) / 64;
  var mbits = zeros(nc * stride);
  // the links by name, then head mark
  var made: Map<String, Bool> = [:];
  var pair_of: List<Int> = [];
  var made_of: List<String> = [];
  for p in pairs {
    let two = ends(LinkDictionary, p);
    let a = cid[after(two[0], "r:")];
    let b = cid[after(two[1], "l:")];
    bit_set(inout mbits, a * stride, b);
    let link = tags(LinkDictionary, p)[0] + " " + str(head_of(chead[a], chead[b]) + 1);
    made[link] = true;
    pair_of.append(a * nc + b);
    made_of.append(link);
  }
  var links = keys(made);
  list.sort(inout links);
  var number: Map<String, Int> = [:];
  var kname: List<String> = [];
  var khead: List<Int> = [];
  for x in links {
    let two = txt.split(x, " ");
    number[x] = len(kname);
    kname.append(two[0]);
    khead.append(unwrap_or(txt.parse_int(two[1]), 1) - 1);
  }
  var kind_of = table(12);
  for i in 0 .. len(pair_of) {
    put(inout kind_of, pair_of[i] + 1, number[made_of[i]]);
  }
  var j0: List<Int> = [];
  var j: List<Int> = [];
  for a in 0 .. nc {
    j0.append(len(j));
    for z in 0 .. stride {
      var b = mbits[a * stride + z];
      while (b != u64(0)) {
        j.append(z * 64 + trailing_zeros(b));
        b = b & b - u64(1);
      }
    }
  }
  j0.append(len(j));
  // The kinds of word: the words inside each sphere, and the definitions of its entries by its edges.
  var word_kind: Map<String, Int> = [:];
  var ksuf: List<List<String>> = [];
  var kdef: List<List<Int>> = [];
  for k in edges_out(LinkDictionary, "=SETTINGS", "kind") {
    for h in under(LinkDictionary, k) {
      if (txt.starts_with(h.name, "w:")) {
        word_kind[after(h.name, "w:")] = len(ksuf);
      }
    }
    var sufs: List<String> = [];
    var defs: List<Int> = [];
    for e in edges_of(LinkDictionary, k) {
      if (e[0] == k) {
        sufs.append(e[1]);
        defs.append(unwrap_or(txt.parse_int(after(e[2], "d:")), 0));
      }
    }
    ksuf.append(sufs);
    kdef.append(defs);
  }
  var empty: List<Bool> = [];
  var common: List<Bool> = [];
  var named: List<Bool> = [];
  for k in 0 .. tag_number(st, "definitions:", 0) {
    let ts = tags(LinkDictionary, def_name(k));
    empty.append(list.contains(ts, "empty"));
    common.append(list.contains(ts, "common"));
    named.append(list.contains(ts, "name"));
  }
  return Tables(cupper, creach, len(kinds), nc, stride, mbits, kind_of, kname, khead, j0, j, word_kind, ksuf, kdef, empty, common, named, tag_number(st, "empty:", -1), quotes, bullets);
}

private def zeros(n: Int) -> List<U64> {
  var xs: List<U64> = [];
  for i in 0 .. n {
    xs.append(u64(0));
  }
  return xs;
}

private def bit_set(inout bits: List<U64>, at: Int, i: Int) {
  bits[at + i / 64] = bits[at + i / 64] | u64(1) << u64(i % 64);
}

private def bit(bits: List<U64>, at: Int, i: Int) -> Bool {
  return bits[at + i / 64] >> u64(i % 64) & u64(1) != u64(0);
}

// --- the templates ----------------------------------------------------------------------------------------------------
// One lane of every definition. Per definition how many states it has and where its links and its
// ends start; per link the state it leads from and to (nearer links first), its connector and cost;
// per end its state, class and cost. Per definition, `c0` is where its connectors start in `cs`,
// each once, and `g0` where its states start in `go`, which has for each the right ends that lie on
// from it as bits (from a left state: those that go with a left end that lies on).
private struct Side {
  states: List<Int>,
  e0: List<Int>,
  f0: List<Int>,
  from: List<Int>,
  to: List<Int>,
  con: List<Int>,
  cost: List<Int>,
  fstate: List<Int>,
  fclass: List<Int>,
  fcost: List<Int>,
  c0: List<Int>,
  cs: List<Int>,
  g0: List<Int>,
  go: List<U64>,
}

// `most` is the most states a lane has, and `wide` the 64-bit words of a set of a definition's
// right ends. Per definition, `a0` is where the rows of its left ends start; per row, `p0` is where
// its pairs start (right end `pb`, cost `pc`), the same as bits in `pw`. Per definition, `r0` is
// where its right ends start, and per right end `rf0` where in the right lane's ends (`rf`) it is
// met.
private struct Templates {
  l: Side,
  r: Side,
  most: Int,
  wide: Int,
  a0: List<Int>,
  p0: List<Int>,
  pb: List<Int>,
  pc: List<Int>,
  pw: List<U64>,
  r0: List<Int>,
  rf0: List<Int>,
  rf: List<Int>,
}

private def side() -> Side {
  return Side([], [], [], [], [], [], [], [], [], [], [], [], [], []);
}

private def lane_at(b: Bytes, inout at: Int, inout s: Side) {
  let states = number_at(b, inout at);
  s.states.append(states);
  s.e0.append(len(s.from));
  s.c0.append(len(s.cs));
  let links = number_at(b, inout at);
  var seen: Map<Int, Bool> = [:];
  for k in 0 .. links {
    let from = number_at(b, inout at);
    let to = number_at(b, inout at);
    let con = number_at(b, inout at);
    let cost = number_at(b, inout at);
    s.from.append(from);
    s.to.append(to);
    s.con.append(con);
    s.cost.append(cost);
    if (!has(seen, con)) {
      seen[con] = true;
      s.cs.append(con);
    }
  }
  s.f0.append(len(s.fstate));
  let ends = number_at(b, inout at);
  for k in 0 .. ends {
    let state0 = number_at(b, inout at);
    let class = number_at(b, inout at);
    let cost = number_at(b, inout at);
    s.fstate.append(state0);
    s.fclass.append(class);
    s.fcost.append(cost);
  }
}

private def side_closed(inout s: Side) {
  s.e0.append(len(s.from));
  s.f0.append(len(s.fstate));
  s.c0.append(len(s.cs));
}

private def templates_from_space(t: Tables) -> Templates with actor_io {
  var ls = side();
  var rs = side();
  var a0: List<Int> = [];
  var p0: List<Int> = [];
  var pb: List<Int> = [];
  var pc: List<Int> = [];
  var classes = 1;
  let n = len(t.empty);
  for k in 0 .. n {
    let b = bytes(tag_value(tags(LinkDictionary, def_name(k)), "template:"));
    var at = 0;
    lane_at(b, inout at, inout ls);
    lane_at(b, inout at, inout rs);
    a0.append(len(p0));
    let rows = number_at(b, inout at);
    for a in 0 .. rows {
      p0.append(len(pb));
      let pairs = number_at(b, inout at);
      for q in 0 .. pairs {
        let end = number_at(b, inout at);
        let cost = number_at(b, inout at);
        pb.append(end);
        pc.append(cost);
        classes = max(classes, end + 1);
      }
    }
  }
  a0.append(len(p0));
  p0.append(len(pb));
  side_closed(inout ls);
  side_closed(inout rs);
  var most = 1;
  for k in 0 .. n {
    most = max(most, max(ls.states[k], rs.states[k]));
  }
  let wide = (classes + 63) / 64;
  var pw = zeros((len(p0) - 1) * wide);
  for row in 0 .. len(p0) - 1 {
    for q in p0[row] .. p0[row + 1] {
      bit_set(inout pw, row * wide, pb[q]);
    }
  }
  // the right ends by their number
  var r0: List<Int> = [];
  var rf0: List<Int> = [];
  var rf: List<Int> = [];
  for k in 0 .. n {
    r0.append(len(rf0));
    var lists: List<List<Int>> = [];
    for i in rs.f0[k] .. rs.f0[k + 1] {
      while (len(lists) <= rs.fclass[i]) {
        lists.append([]);
      }
      lists[rs.fclass[i]].append(i);
    }
    for xs in lists {
      rf0.append(len(rf));
      for x in xs {
        rf.append(x);
      }
    }
  }
  rf0.append(len(rf));
  // the ends that lie on from each state
  for k in 0 .. n {
    ls.g0.append(len(ls.go));
    for i in 0 .. ls.states[k] * wide {
      ls.go.append(u64(0));
    }
    for i in ls.f0[k] .. ls.f0[k + 1] {
      let at = ls.g0[k] + ls.fstate[i] * wide;
      let row = (a0[k] + ls.fclass[i]) * wide;
      for z in 0 .. wide {
        ls.go[at + z] = ls.go[at + z] | pw[row + z];
      }
    }
    lies_on(inout ls, k, wide);
    rs.g0.append(len(rs.go));
    for i in 0 .. rs.states[k] * wide {
      rs.go.append(u64(0));
    }
    for i in rs.f0[k] .. rs.f0[k + 1] {
      let at = rs.g0[k] + rs.fstate[i] * wide;
      let end = rs.fclass[i];
      bit_set(inout rs.go, at, end);
    }
    lies_on(inout rs, k, wide);
  }
  return Templates(ls, rs, most, wide, a0, p0, pb, pc, pw, r0, rf0, rf);
}

// What lies on from a state lies on from those that lead to it.
private def lies_on(inout s: Side, k: Int, wide: Int) {
  var i = s.e0[k + 1] - 1;
  while (i >= s.e0[k]) {
    let to = s.g0[k] + s.to[i] * wide;
    let from = s.g0[k] + s.from[i] * wide;
    for z in 0 .. wide {
      s.go[from + z] = s.go[from + z] | s.go[to + z];
    }
    i -= 1;
  }
}

// --- the rules of a clause --------------------------------------------------------------------------------------------
// The knowledge file says what the links of a clause must hold (one of its rules: a link of this
// name needs one of those in its clause) and may not hold (a link of this name bars those), which
// links start a clause, which must lie on a loop, and which clauses may not link back past where
// they start.
//
// Per link (its number in the tables' `kname`): the rules it is the trigger of and those it meets,
// and what it does to clauses. `start`: 0 nothing; 1 the right word starts a clause; 2 a clause
// that holds the left word too; 3 the left word starts one that lies between the two; 4 the left
// word's side is the clause. Per rule, `bars` says whether it bars (else it needs). Per connector,
// `rtrig` and `ltrig` are the rules its links can be the trigger of, as a right one and as a left
// one: bits, `wide` words of 64 each.
private struct RuleBook {
  bars: List<Bool>,
  trig: List<List<Int>>,
  meets: List<List<Int>>,
  start: List<Int>,
  inside: List<Bool>,
  ignored: List<Bool>,
  cycle: List<Bool>,
  bounded: List<Bool>,
  wide: Int,
  rtrig: List<U64>,
  ltrig: List<U64>,
}

// Whether a link's name is one a pattern of the knowledge file names: the same upper-case part, and the pattern's
// subscript letter by letter, where '#' stands for any letter and a name's missing letter is '*'.
private def pattern_is(pattern: String, name: String) -> Bool {
  let p = bytes(pattern);
  let q = bytes(name);
  let n = len(bytes(upper_part(pattern)));
  if (upper_part(pattern) != upper_part(name)) {
    return false;
  }
  for i in n .. len(p) {
    var c: U8 = 42;
    if (i < len(q)) {
      c = q[i];
    }
    if (p[i] != 35 && p[i] != c) {
      return false;
    }
  }
  return true;
}

private def any_is(ps: List<String>, from: Int, name: String) -> Bool {
  for i in from .. len(ps) {
    if (pattern_is(ps[i], name)) {
      return true;
    }
  }
  return false;
}
)conforma";
const char kLinks1[] = R"conforma(
private def rules_from_space(t: Tables) -> RuleBook with actor_io {
  var rules: List<List<String>> = [];
  var bars: List<Bool> = [];
  var sets: Map<String, List<String>> = [:];
  for q in edges_out(LinkDictionary, "=SETTINGS", "rule") {
    let x = txt.split(tag_value(tags(LinkDictionary, q), "rule:"), " ");
    if (x[0] == "needs" || x[0] == "bars") {
      rules.append(x);
      bars.append(x[0] == "bars");
    } else {
      sets[x[0]] = x;
    }
  }
  let wide = (len(rules) + 63) / 64;
  var b = RuleBook(bars, [], [], [], [], [], [], [], wide, zeros(t.nc * wide), zeros(t.nc * wide));
  let starts = ["starts", "holds", "between", "left"];
  let types = unwrap_or(get(sets, "types"), []);
  let bounded = unwrap_or(get(sets, "bounded"), []);
  // the rules that name each kind of link
  var naming: Map<String, List<Int>> = [:];
  for r in 0 .. len(rules) {
    for x in slice(rules[r], 1, len(rules[r])) {
      let u = upper_part(x);
      var rs = unwrap_or(get(naming, u), []);
      if (len(rs) == 0 || rs[len(rs) - 1] != r) {
        rs.append(r);
        naming[u] = rs;
      }
    }
  }
  for name in t.kname {
    var trig: List<Int> = [];
    var meets: List<Int> = [];
    for r in unwrap_or(get(naming, upper_part(name)), []) {
      if (pattern_is(rules[r][1], name)) {
        trig.append(r);
      }
      if (any_is(rules[r], 2, name)) {
        meets.append(r);
      }
    }
    b.trig.append(trig);
    b.meets.append(meets);
    var start = 0;
    for i in 0 .. len(starts) {
      if (start == 0 && any_is(unwrap_or(get(sets, starts[i]), []), 1, name)) {
        start = i + 1;
      }
    }
    b.start.append(start);
    b.inside.append(any_is(unwrap_or(get(sets, "inside"), []), 1, name));
    b.ignored.append(any_is(unwrap_or(get(sets, "ignored"), []), 1, name));
    b.cycle.append(any_is(unwrap_or(get(sets, "loop"), []), 1, name));
    // the type of the clause a link starts is that of the first pattern that names it
    var type_of = "";
    var i = 1;
    while (i + 1 < len(types) && type_of == "") {
      if (pattern_is(types[i], name)) {
        type_of = types[i + 1];
      }
      i += 2;
    }
    b.bounded.append(type_of != "" && list.contains(slice(bounded, 1, len(bounded)), type_of));
  }
  for ca in 0 .. t.nc {
    for i in t.j0[ca] .. t.j0[ca + 1] {
      for x in b.trig[value(t.kind_of, ca * t.nc + t.j[i])] {
        bit_set(inout b.rtrig, ca * wide, x);
        bit_set(inout b.ltrig, t.j[i] * wide, x);
      }
    }
  }
  return b;
}

private def value(t: Table, k: Int) -> Int {
  return t.vals[slot(t, k + 1)];
}

// A table from regions to numbers: open addressing, keys never 0 (a region's right end is past its left one).
private struct Table {
  keys: List<Int>,
  vals: List<Int>,
  size: Int,
  mask: Int,
}

private def table(bits: Int) -> Table {
  var keys: List<Int> = [];
  var vals: List<Int> = [];
  for i in 0 .. 1 << bits {
    keys.append(0);
    vals.append(0);
  }
  return Table(keys, vals, 0, (1 << bits) - 1);
}

private def slot(t: Table, k: Int) -> Int {
  let h: U64 = u64(k) * 0x9E3779B97F4A7C15;
  var i = int(h >> 24) & t.mask;
  while (t.keys[i] != 0 && t.keys[i] != k) {
    i = i + 1 & t.mask;
  }
  return i;
}

private def put(inout t: Table, k: Int, v: Int) {
  if ((t.size + 1) * 2 > t.mask + 1) {
    let old_keys = t.keys;
    let old_vals = t.vals;
    var bits = 0;
    while (1 << bits < (t.mask + 1) * 2) {
      bits += 1;
    }
    t = table(bits);
    for i in 0 .. len(old_keys) {
      if (old_keys[i] != 0) {
        let at = slot(t, old_keys[i]);
        t.keys[at] = old_keys[i];
        t.vals[at] = old_vals[i];
        t.size += 1;
      }
    }
  }
  let at = slot(t, k);
  if (t.keys[at] == 0) {
    t.size += 1;
  }
  t.keys[at] = k;
  t.vals[at] = v;
}

// --- the words of a sentence and their entries -----------------------------------------------------------------------
private struct LinkToken {
  form: String,
  start: Int,
  end: Int,
}

private struct PWord {
  form: String,
  start: Int,
  end: Int,
  guessed: Bool,
}

// Words with their entries, each word's by their numbers: `entries` their names, `defs` their definitions.
private struct Words {
  words: List<PWord>,
  went: List<List<Int>>,
  entries: List<String>,
  defs: List<Int>,
  index: Map<String, Int>,
}

private def no_words() -> Words {
  return Words([], [], [], [], [:]);
}

private def walled(words: List<PWord>) -> Bool {
  return words[0].form == "LEFT-WALL" && words[0].start == words[0].end;
}

private def imin(a: Int, b: Int) -> Int {
  if (a < b) {
    return a;
  }
  return b;
}

private def imax(a: Int, b: Int) -> Int {
  if (a > b) {
    return a;
  }
  return b;
}

// --- words and their entries -----------------------------------------------------------------------------------------
private def lower_ascii(s: String) -> String {
  var b = bytes(s);
  for i in 0 .. len(b) {
    if (b[i] >= 65 && b[i] <= 90) {
      b[i] = b[i] + 32;
    }
  }
  return text(b);
}

// The entries a spelling has, as names and definitions, appended to `names` and `defs`; false when
// the dictionary has it not.
private def entries_of(t: Tables, spelling: String, inout names: List<String>, inout defs: List<Int>) -> Bool {
  match (get(t.word_kind, spelling)) {
    Some(k) => {
      for i in 0 .. len(t.ksuf[k]) {
        let s = t.ksuf[k][i];
        if (txt.starts_with(s, "=")) {
          names.append(after(s, "="));
        } else {
          names.append(spelling + s);
        }
        defs.append(t.kdef[k][i]);
      }
      return true;
    }
    None => {
      return false;
    }
  }
}

private def any_flag(flags: List<Bool>, defs: List<Int>) -> Bool {
  for r in defs {
    if (flags[r]) {
      return true;
    }
  }
  return false;
}

// A wall of a sentence, where the dictionary has one.
private def add_wall(t: Tables, spelling: String, form: String, at: Int, inout x: Words) {
  var names: List<String> = [];
  var defs: List<Int> = [];
  let there = entries_of(t, spelling, inout names, inout defs);
  if (there && len(names) > 0) {
    x.words.append(PWord(form, at, at, false));
    let got = interned(names, defs, inout x);
    x.went.append(got);
  }
}

// The words of a run of tokens, each with its entries, as the dictionary gives them: a word
// capitalized where capitals are a convention (`opens`: where the run begins) is also read as its
// lower-case word, and a word not in the dictionary by its class, else as an unknown word.
private def add_words(t: Tables, grammar: String, toks: List<LinkToken>, opens: Bool, inout x: Words) {
  var before = "";
  var first = opens;
  for tk in toks {
    var names: List<String> = [];
    var defs: List<Int> = [];
    var guessed = false;
    let known = entries_of(t, tk.form, inout names, inout defs);
    let b = bytes(tk.form);
    let capital = len(b) > 0 && b[0] >= 65 && b[0] <= 90;
    let conventional = first || before == ":" || before == "." || before == "..." || before == "…" || before == "?" || before == "!" || before == "？" || before == "！" || list.contains(t.bullets, before) || list.contains(t.quotes, before);
    var lower = false;
    if (capital && conventional) {
      var ln: List<String> = [];
      var lr: List<Int> = [];
      if (entries_of(t, lower_ascii(tk.form), inout ln, inout lr)) {
        lower = true;
        let common = any_flag(t.common, lr);
        for i in 0 .. len(ln) {
          names.append(ln[i]);
          defs.append(lr[i]);
        }
        if (!known) {
          let c = unwrap_or(links_class(grammar, tk.form), "");
          if (c != "") {
            var cn: List<String> = [];
            var cr: List<Int> = [];
            let found = entries_of(t, c, inout cn, inout cr);
            if (found && (common || any_flag(t.named, cr))) {
              for i in 0 .. len(cn) {
                names.append(cn[i]);
                defs.append(cr[i]);
              }
            }
          }
        }
      }
    }
    if (!known && !lower) {
      let c = unwrap_or(links_class(grammar, tk.form), "");
      if (c != "") {
        var cn: List<String> = [];
        var cr: List<Int> = [];
        if (entries_of(t, c, inout cn, inout cr)) {
          names = cn;
          defs = cr;
          guessed = true;
        }
      }
    }
    if (len(names) == 0) {
      let ok = entries_of(t, "=UNKNOWN", inout names, inout defs);
      guessed = ok;
    }
    before = tk.form;
    first = false;
    x.words.append(PWord(tk.form, tk.start, tk.end, guessed));
    let got = interned(names, defs, inout x);
    x.went.append(got);
  }
}

// The sentence's numbers of entries, each entry (name and definition) numbered once, sorted and each once.
private def interned(names: List<String>, defs: List<Int>, inout x: Words) -> List<Int> {
  var out: List<Int> = [];
  for i in 0 .. len(names) {
    let k = names[i] + "\x01" + str(defs[i]);
    if (!has(x.index, k)) {
      x.index[k] = len(x.entries);
      x.entries.append(names[i]);
      x.defs.append(defs[i]);
    }
    out.append(x.index[k]);
  }
  list.sort(inout out);
  var single: List<Int> = [];
  for e in out {
    if (len(single) == 0 || single[len(single) - 1] != e) {
      single.append(e);
    }
  }
  return single;
}

// --- the links that some other word could take -----------------------------------------------------------------------
// One side of every word of a sentence: its states numbered apart (state 0: no link made yet), and its edges grouped by
// the state they lead to.
// `deep` is the least number of links nearer than each edge's.
private struct Half {
  s0: List<Int>,
  in0: List<Int>,
  from: List<Int>,
  con: List<Int>,
  cost: List<Int>,
  deep: List<Int>,
  to: List<Int>,
}

// The ways a word's two sides end together: per word a list of (left state, right state, cost, entry).
// Per word, `e0` is where its entries that are left start: the definition `ek`, the first left and
// right state, and `ee`, whether its next word may be empty. Per left and right state, `le` and
// `re` are its entry (as `ek`; -1: state 0, which all share), `lt` and `rt` its state in its
// definition (a right state 0 of an entry: after the empty connector).
private struct Sent {
  n: Int,
  l: Half,
  r: Half,
  w0: List<Int>,
  wu: List<Int>,
  wv: List<Int>,
  wc: List<Int>,
  we: List<Int>,
  e0: List<Int>,
  ek: List<Int>,
  ee: List<Int>,
  le: List<Int>,
  lt: List<Int>,
  re: List<Int>,
  rt: List<Int>,
}

private def half() -> Half {
  return Half([], [], [], [], [], [], []);
}

// The links still alive on one side of a sentence's words, in the order of their templates (nearer links first): each
// as its two states and its connector (`link`, as `packed` puts them), and its cost and the least number of links
// nearer than it (`cd`: cost * FIELD + number).
private struct Alive {
  link: List<Int>,
  cd: List<Int>,
}

// What is left of one entry of one word: where its live links start and end, left and right.
private struct Live {
  e: Int,
  k: Int,
  l0: Int,
  l1: Int,
  r0: Int,
  r1: Int,
  dead: Bool,
}

// How often a sentence's links are gone over: what is left after that is found out by the tables.
private const ROUNDS: Int = 12;

// Room for one template at a time: which states are reached, over how many links at least, and which lead to an end.
private struct Room {
  met: List<Int>,
  deep: List<Int>,
  good: List<Int>,
  turn: Int,
}

// The connectors on one side of a sentence's words, as sets of words, `wide` 64-bit words each: `has`, the words that
// have one alive; `to`, those with one that joins it. For the word looked at (`mark`) `far` says how far off the farthest
// word lies that a connector may link to (0: none), worked out when it is asked for (`at`). `lost` and `moved`: the round
// in which a connector's `has` and its `to` last changed. `used`: the connectors there are; `cons`, from `c0` to `c1` per
// word: those of each word; `seen`: the word a connector was last met in.
private struct Reach {
  right: Bool,
  n: Int,
  wide: Int,
  has: List<U64>,
  to: List<U64>,
  far: List<Int>,
  at: List<Int>,
  lost: List<Int>,
  moved: List<Int>,
  seen: List<Int>,
  used: List<Int>,
  cons: List<Int>,
  c0: List<Int>,
  c1: List<Int>,
}

private def reach_of(right: Bool, n: Int, nc: Int) -> Reach {
  let wide = (n + 63) / 64;
  var o = Reach(right, n, wide, zeros(nc * wide), zeros(nc * wide), [], [], [], [], [], [], [], [], []);
  for i in 0 .. nc {
    o.far.append(0);
    o.at.append(-1);
    o.lost.append(-1);
    o.moved.append(-1);
    o.seen.append(-1);
  }
  return o;
}

private def brings(inout x: Reach, c: Int, w: Int) {
  let i = c * x.wide + w / 64;
  if (x.has[i] == u64(0)) {
    x.used.append(c);
  }
  x.has[i] = x.has[i] | u64(1) << u64(w % 64);
}

// The words that the connectors of `x` may link to, from those that have the others: what changed in round `round`.
private def look_across(t: Tables, other: Reach, round: Int, inout x: Reach) {
  for c in x.used {
    var again = round == 0;
    if (!again) {
      for q in t.j0[c] .. t.j0[c + 1] {
        if (other.lost[t.j[q]] == round) {
          again = true;
        }
      }
    }
    if (again) {
      for z in 0 .. x.wide {
        var b = u64(0);
        for q in t.j0[c] .. t.j0[c + 1] {
          b = b | other.has[t.j[q] * x.wide + z];
        }
        if (x.to[c * x.wide + z] != b) {
          x.to[c * x.wide + z] = b;
          x.moved[c] = round;
        }
      }
    }
  }
}

private def far_of(t: Tables, w: Int, mark: Int, c: Int, inout x: Reach) -> Int {
  if (x.at[c] != mark) {
    x.at[c] = mark;
    if (x.right) {
      x.far[c] = far_right(x.to, c * x.wide, w, t.creach[c], x.n);
    } else {
      x.far[c] = far_left(x.to, c * x.wide, w, t.creach[c]);
    }
  }
  return x.far[c];
}

// A link's two states and its connector as one number.
private const FIELD: Int = 1048576;

private def packed(from: Int, to: Int, con: Int) -> Int {
  return (con * FIELD + to) * FIELD + from;
}

private def link_from(k: Int) -> Int {
  return k & FIELD - 1;
}

private def link_to(k: Int) -> Int {
  return k >> 20 & FIELD - 1;
}

private def link_con(k: Int) -> Int {
  return k >> 40;
}

// The links of a template that still have a word to reach, from its start outward.
private def begin_links(t: Tables, s: Side, k: Int, w: Int, mark: Int, inout x: Reach, inout a: Alive, inout m: Room) {
  m.turn += 1;
  let turn = m.turn;
  m.met[0] = turn;
  m.deep[0] = 0;
  for i in s.e0[k] .. s.e0[k + 1] {
    let f = s.from[i];
    if (m.met[f] != turn) {
      continue;
    }
    let d = m.deep[f];
    let c = s.con[i];
    let far = far_of(t, w, mark, c, inout x);
    if (far <= d) {
      continue;
    }
    let g = s.to[i];
    if (m.met[g] != turn) {
      m.met[g] = turn;
      m.deep[g] = d + 1;
    } else if (d + 1 < m.deep[g]) {
      m.deep[g] = d + 1;
    }
    a.link.append(packed(f, g, c));
    a.cd.append(s.cost[i] * FIELD + d);
  }
}

// The same for links taken before: those that have no word any more are dropped. Gives where they now end.
private def keep_links(t: Tables, a0: Int, a1: Int, w: Int, mark: Int, inout x: Reach, inout a: Alive, inout m: Room) -> Int {
  m.turn += 1;
  let turn = m.turn;
  m.met[0] = turn;
  m.deep[0] = 0;
  var at = a0;
  for i in a0 .. a1 {
    let k = a.link[i];
    let f = link_from(k);
    if (m.met[f] != turn) {
      continue;
    }
    let d = m.deep[f];
    let far = far_of(t, w, mark, link_con(k), inout x);
    if (far <= d) {
      continue;
    }
    let g = link_to(k);
    if (m.met[g] != turn) {
      m.met[g] = turn;
      m.deep[g] = d + 1;
    } else if (d + 1 < m.deep[g]) {
      m.deep[g] = d + 1;
    }
    a.link[at] = k;
    a.cd[at] = (a.cd[i] >> 20) * FIELD + d;
    at += 1;
  }
  return at;
}

// Drops the links that lead to no end marked in `m.good`. Gives where they now end.
private def drop_loose(a0: Int, a1: Int, inout a: Alive, inout m: Room) -> Int {
  let turn = m.turn;
  var i = a1 - 1;
  var lost = 0;
  while (i >= a0) {
    let k = a.link[i];
    if (m.good[link_to(k)] == turn) {
      m.good[link_from(k)] = turn;
    } else {
      a.link[i] = -1;
      lost += 1;
    }
    i -= 1;
  }
  if (lost == 0) {
    return a1;
  }
  var at = a0;
  for i in a0 .. a1 {
    if (a.link[i] >= 0) {
      a.link[at] = a.link[i];
      a.cd[at] = a.cd[i];
      at += 1;
    }
  }
  return at;
}

private def room(n: Int) -> Room {
  var a: List<Int> = [];
  var b: List<Int> = [];
  var c: List<Int> = [];
  for i in 0 .. n {
    a.append(0);
    b.append(0);
    c.append(0);
  }
  return Room(a, b, c, 0);
}

// How far right of word `w` the farthest word in a set lies, no farther than `reach` (0: there is none).
private def far_right(bits: List<U64>, at: Int, w: Int, reach: Int, n: Int) -> Int {
  let last = imin(n - 1, w + reach);
  var z = last / 64;
  while (z >= w / 64) {
    var b = bits[at + z];
    if (z == last / 64 && last % 64 != 63) {
      b = b & (u64(1) << u64(last % 64 + 1)) - u64(1);
    }
    if (b != u64(0)) {
      return imax(0, z * 64 + 63 - leading_zeros(b) - w);
    }
    z -= 1;
  }
  return 0;
}

private def far_left(bits: List<U64>, at: Int, w: Int, reach: Int) -> Int {
  let first = imax(0, w - reach);
  for z in first / 64 .. w / 64 + 1 {
    var b = bits[at + z];
    if (z == first / 64) {
      b = b >> u64(first % 64) << u64(first % 64);
    }
    if (b != u64(0)) {
      return imax(0, w - z * 64 - trailing_zeros(b));
    }
  }
  return 0;
}

// What a word's entries have left after a round: a connector that none of them has any more is let go.
private def word_left(live: List<Live>, v0: Int, v1: Int, a: Alive, w: Int, round: Int, empty: Int, inout x: Reach) {
  for vi in v0 .. v1 {
    if (live[vi].dead) {
      continue;
    }
    let from = match (x.right) {
      true => live[vi].r0,
      false => live[vi].l0,
    };
    let to = match (x.right) {
      true => live[vi].r1,
      false => live[vi].l1,
    };
    for i in from .. to {
      x.seen[link_con(a.link[i])] = w;
    }
    if (empty >= 0) {
      x.seen[empty] = w;
    }
  }
  let i0 = w / 64;
  let bit = u64(1) << u64(w % 64);
  var at = x.c0[w];
  for i in x.c0[w] .. x.c1[w] {
    let c = x.cons[i];
    if (x.seen[c] == w) {
      x.cons[at] = c;
      at += 1;
      // (another word may meet it next, and this one again in a later round)
      x.seen[c] = -1;
    } else {
      x.has[c * x.wide + i0] = x.has[c * x.wide + i0] & ~bit;
      x.lost[c] = round + 1;
    }
  }
  x.c1[w] = at;
}

private def any_moved(x: Reach, w: Int, round: Int) -> Bool {
  for i in x.c0[w] .. x.c1[w] {
    if (x.moved[x.cons[i]] == round) {
      return true;
    }
  }
  return false;
}

private def links_moved(a: Alive, a0: Int, a1: Int, x: Reach, round: Int) -> Bool {
  for i in a0 .. a1 {
    if (x.moved[link_con(a.link[i])] == round) {
      return true;
    }
  }
  return false;
}

// The words of a stretch with the links of their templates that some other word could take. A link
// with no word left to reach is dropped, then a word's ways on that need it, and with them the
// links they alone would have made, and so on until nothing more goes: a word is gone over again only
// where what its links may reach has changed. `ents`: each word's entries,
// `defs` their definitions; `empty`: whether the word after may be linked by the empty connector;
// `open`: that words may still join the stretch, so that a way on needs no partner yet; `before`:
// the stretches this one is made of, whose states keep their numbers.
private def sentence_in(t: Tables, tp: Templates, ents: List<List<Int>>, defs: List<Int>, empty: List<Bool>, open: Bool, before: List<Sent>) -> Sent {
  let n = len(ents);
  let zero = u64(0);
  var live: List<Live> = [];
  var v0: List<Int> = [];
  var x = reach_of(false, n, t.nc);
  var y = reach_of(true, n, t.nc);
  for w in 0 .. n {
    v0.append(len(live));
    x.c0.append(len(x.cons));
    y.c0.append(len(y.cons));
    for e in ents[w] {
      let k = defs[e];
      live.append(Live(e, k, 0, 0, 0, 0, false));
      for i in tp.l.c0[k] .. tp.l.c0[k + 1] {
        let c = tp.l.cs[i];
        if (x.seen[c] != w) {
          x.seen[c] = w;
          x.cons.append(c);
          brings(inout x, c, w);
        }
      }
      for i in tp.r.c0[k] .. tp.r.c0[k + 1] {
        let c = tp.r.cs[i];
        if (y.seen[c] != w) {
          y.seen[c] = w;
          y.cons.append(c);
          brings(inout y, c, w);
        }
      }
    }
    if (empty[w] && y.seen[t.empty_con] != w) {
      y.cons.append(t.empty_con);
      brings(inout y, t.empty_con, w);
    }
    x.c1.append(len(x.cons));
    y.c1.append(len(y.cons));
  }
  v0.append(len(live));
  for c in x.used {
    x.seen[c] = -1;
  }
  for c in y.used {
    y.seen[c] = -1;
  }
  var a = Alive([], []);
  var b = Alive([], []);
  var m = room(tp.most);
  let tw = tp.wide;
  var ends = zeros(tw);
  var got = zeros(tw);
  var lmet: List<Int> = [];
  var round = 0;
  var changed = true;
  while (changed && round < ROUNDS) {
    changed = false;
    look_across(t, y, round, inout x);
    look_across(t, x, round, inout y);
    for w in 0 .. n {
      if (round > 0 && !any_moved(x, w, round) && !any_moved(y, w, round)) {
        continue;
      }
      let mark = round * 256 + w;
      var less = round == 0;
      for vi in v0[w] .. v0[w + 1] {
        let v = live[vi];
        if (v.dead || round > 0 && !links_moved(a, v.l0, v.l1, x, round) && !links_moved(b, v.r0, v.r1, y, round)) {
          continue;
        }
        let k = v.k;
        var l0 = v.l0;
        var l1 = v.l1;
        if (round == 0) {
          l0 = len(a.link);
          begin_links(t, tp.l, k, w, mark, inout x, inout a, inout m);
          l1 = len(a.link);
        } else {
          l1 = keep_links(t, l0, l1, w, mark, inout x, inout a, inout m);
        }
        var dead = false;
        if (!open) {
          // the right ends that go with a left end that is reached
          let turn = m.turn;
          for z in 0 .. tw {
            ends[z] = zero;
            got[z] = zero;
          }
          clear(lmet);
          for i in tp.l.f0[k] .. tp.l.f0[k + 1] {
            if (m.met[tp.l.fstate[i]] == turn) {
              lmet.append(i);
              let row = (tp.a0[k] + tp.l.fclass[i]) * tw;
              for z in 0 .. tw {
                ends[z] = ends[z] | tp.pw[row + z];
              }
            }
          }
          dead = len(lmet) == 0;
        }
        var r0 = v.r0;
        var r1 = v.r1;
        if (dead) {
          l1 = l0;
          r1 = r0;
        } else {
          if (round == 0) {
            r0 = len(b.link);
            begin_links(t, tp.r, k, w, mark, inout y, inout b, inout m);
            r1 = len(b.link);
          } else {
            r1 = keep_links(t, r0, r1, w, mark, inout y, inout b, inout m);
          }
          if (!open) {
            let turn = m.turn;
            for i in tp.r.f0[k] .. tp.r.f0[k + 1] {
              let f = tp.r.fstate[i];
              let c = tp.r.fclass[i];
              if (m.met[f] == turn && ends[c / 64] >> u64(c % 64) & u64(1) != zero) {
                m.good[f] = turn;
                got[c / 64] = got[c / 64] | u64(1) << u64(c % 64);
              }
            }
            r1 = drop_loose(r0, r1, inout b, inout m);
            dead = m.good[0] != turn;
            m.turn += 1;
            for i in lmet {
              let row = (tp.a0[k] + tp.l.fclass[i]) * tw;
              for z in 0 .. tw {
                if (tp.pw[row + z] & got[z] != zero) {
                  m.good[tp.l.fstate[i]] = m.turn;
                }
              }
            }
            l1 = drop_loose(l0, l1, inout a, inout m);
            dead = dead || m.good[0] != m.turn;
          }
        }
        if (l1 != v.l1 || r1 != v.r1 || dead) {
          less = true;
        }
        live[vi] = Live(v.e, k, l0, l1, r0, r1, dead);
      }
      if (less) {
        changed = true;
        word_left(live, v0[w], v0[w + 1], a, w, round, -1, inout x);
        word_left(live, v0[w], v0[w + 1], b, w, round, match (empty[w]) {
          true => t.empty_con,
          false => -1,
        }, inout y);
      }
    }
    round += 1;
  }
  return numbered(t, tp, live, v0, empty, a, b, n, before);
}

// The words' states numbered one after another, and their links by the state they lead to. The
// states that the stretches `before` had keep their numbers, and new ones come after.
private def numbered(t: Tables, tp: Templates, live: List<Live>, v0: List<Int>, empty: List<Bool>, a: Alive, b: Alive, n: Int, before: List<Sent>) -> Sent {
  var l = half();
  var r = half();
  var w0: List<Int> = [];
  var wu: List<Int> = [];
  var wv: List<Int> = [];
  var wc: List<Int> = [];
  var we: List<Int> = [];
  var e0: List<Int> = [];
  var ek: List<Int> = [];
  var ee: List<Int> = [];
  var tl: List<Int> = [];
  var tr: List<Int> = [];
  var el: List<Int> = [];
  var er: List<Int> = [];
  var part = 0;
  var pw = 0;
  l.s0.append(0);
  r.s0.append(0);
  // a template's state to the word's, for one entry at a time
  var nl: List<Int> = [];
  var nr: List<Int> = [];
  for i in 0 .. tp.most {
    nl.append(-1);
    nr.append(-1);
  }
  var got = zeros(tp.wide);
  var la = Alive([], []);
  var ra = Alive([], []);
  var count: List<Int> = [];
  var order: List<Int> = [];
  for w in 0 .. n {
    var cl = 1;
    var cr = 1;
    w0.append(len(wu));
    e0.append(len(ek));
    tl.append(0);
    tr.append(0);
    el.append(-1);
    er.append(-1);
    // the numbers this word's states have already
    if (len(before) > 0) {
      if (pw == before[part].n) {
        part += 1;
        // (the first word of a stretch is an empty one)
        pw = 1;
      }
      let o = before[part];
      let shift = len(ek) - o.e0[pw];
      for i in o.l.s0[pw] + 1 .. o.l.s0[pw + 1] {
        tl.append(o.lt[i]);
        el.append(o.le[i] + shift);
        cl += 1;
      }
      for i in o.r.s0[pw] + 1 .. o.r.s0[pw + 1] {
        tr.append(o.rt[i]);
        er.append(o.re[i] + shift);
        cr += 1;
      }
      pw += 1;
    }
    let old_l = cl;
    let old_r = cr;
    clear(la.link);
    clear(la.cd);
    clear(ra.link);
    clear(ra.cd);
    for vi in v0[w] .. v0[w + 1] {
      let v = live[vi];
      if (v.dead) {
        continue;
      }
      let k = v.k;
      let me = len(ek);
      ek.append(k);
      ee.append(v.e);
      nl[0] = 0;
      nr[0] = 0;
      // After the empty connector: a copy of the start.
      var after = -1;
      for i in 1 .. old_l {
        if (el[l.s0[w] + i] == me) {
          nl[tl[l.s0[w] + i]] = i;
        }
      }
      for i in 1 .. old_r {
        if (er[r.s0[w] + i] == me) {
          if (tr[r.s0[w] + i] == 0) {
            after = i;
          } else {
            nr[tr[r.s0[w] + i]] = i;
          }
        }
      }
      for i in v.l0 .. v.l1 {
        let x = a.link[i];
        let g = link_to(x);
        if (nl[g] < 0) {
          nl[g] = cl;
          cl += 1;
          tl.append(g);
          el.append(me);
        }
        la.link.append(packed(nl[link_from(x)], nl[g], link_con(x)));
        la.cd.append(a.cd[i]);
      }
      for i in v.r0 .. v.r1 {
        let x = b.link[i];
        let g = link_to(x);
        if (nr[g] < 0) {
          nr[g] = cr;
          cr += 1;
          tr.append(g);
          er.append(me);
        }
        ra.link.append(packed(nr[link_from(x)], nr[g], link_con(x)));
        ra.cd.append(b.cd[i]);
      }
      if (empty[w]) {
        if (after < 0) {
          after = cr;
          tr.append(0);
          er.append(me);
          cr += 1;
        }
        ra.link.append(packed(0, after, t.empty_con));
        ra.cd.append(0);
        for i in v.r0 .. v.r1 {
          let x = b.link[i];
          if (link_from(x) == 0) {
            ra.link.append(packed(after, nr[link_to(x)], link_con(x)));
            ra.cd.append((b.cd[i] >> 20) * FIELD + 1);
          }
        }
      }
      // the right ends that lie at a state there is
      for z in 0 .. tp.wide {
        got[z] = u64(0);
      }
      for i in tp.r.f0[k] .. tp.r.f0[k + 1] {
        if (nr[tp.r.fstate[i]] >= 0) {
          bit_set(inout got, 0, tp.r.fclass[i]);
        }
      }
      for i in tp.l.f0[k] .. tp.l.f0[k + 1] {
        let f = nl[tp.l.fstate[i]];
        if (f < 0) {
          continue;
        }
        let row = tp.a0[k] + tp.l.fclass[i];
        var some = u64(0);
        for z in 0 .. tp.wide {
          some = some | tp.pw[row * tp.wide + z] & got[z];
        }
        if (some == u64(0)) {
          continue;
        }
        for q in tp.p0[row] .. tp.p0[row + 1] {
          if (!bit(got, 0, tp.pb[q])) {
            continue;
          }
          let rx = tp.r0[k] + tp.pb[q];
          for y in tp.rf0[rx] .. tp.rf0[rx + 1] {
            let j = tp.rf[y];
            let g = nr[tp.r.fstate[j]];
            if (g < 0) {
              continue;
            }
            let c = tp.l.fcost[i] + tp.pc[q] + tp.r.fcost[j];
            if (f != 0 || g != 0) {
              wu.append(f);
              wv.append(g);
              wc.append(c);
              we.append(v.e);
            }
            if (after >= 0 && g == 0) {
              wu.append(f);
              wv.append(after);
              wc.append(c);
              we.append(v.e);
            }
          }
        }
      }
      // the next entry's states are its own
      for i in v.l0 .. v.l1 {
        nl[link_to(a.link[i])] = -1;
      }
      for i in v.r0 .. v.r1 {
        nr[link_to(b.link[i])] = -1;
      }
      if (len(before) > 0) {
        for i in 1 .. old_l {
          nl[tl[l.s0[w] + i]] = -1;
        }
        for i in 1 .. old_r {
          nr[tr[r.s0[w] + i]] = -1;
        }
      }
    }
    grouped_edges(cl, la, inout count, inout order, inout l);
    grouped_edges(cr, ra, inout count, inout order, inout r);
    l.s0.append(l.s0[w] + cl);
    r.s0.append(r.s0[w] + cr);
  }
  w0.append(len(wu));
  e0.append(len(ek));
  l.in0.append(len(l.from));
  r.in0.append(len(r.from));
  return Sent(n, l, r, w0, wu, wv, wc, we, e0, ek, ee, el, tl, er, tr);
}

// A word's edges by the state they lead to. `count` and `order` are room to work in.
private def grouped_edges(ns: Int, a: Alive, inout count: List<Int>, inout order: List<Int>, inout h: Half) {
  clear(count);
  clear(order);
  for i in 0 .. ns + 1 {
    count.append(0);
  }
  for x in a.link {
    count[link_to(x) + 1] += 1;
    order.append(0);
  }
  for i in 1 .. ns + 1 {
    count[i] += count[i - 1];
  }
  let base = len(h.from);
  for i in 0 .. ns {
    h.in0.append(base + count[i]);
  }
  for i in 0 .. len(a.link) {
    let g = link_to(a.link[i]);
    order[count[g]] = i;
    count[g] += 1;
  }
  for i in order {
    let x = a.link[i];
    h.from.append(link_from(x));
    h.con.append(link_con(x));
    h.cost.append(a.cd[i] >> 20);
    h.deep.append(a.cd[i] & FIELD - 1);
    h.to.append(link_to(x));
  }
}

// --- what stretches of words can link, from the shortest up ----------------------------------------------------------
// For every two words of a stretch, whether everything strictly between them can be linked, for each state of the left
// word's links to the right (rows) and each state of the right word's links to the left (bits): `r`. `p`: the same with
// the two words linked to each other by their last links. `m`: given what lies between two words (and, but for state 0
// of the left one, a link between them), the right ends the right one may go on with. A table is worked out once and
// depends only on the words it spans, so a stretch grows on either side, or by another stretch, by the tables that span
// the seam alone. The word after the last (and, with an empty first word, the one before the first) is a word of no
// links.
// Per pair of words (left * (n + 1) + right), `at` is where its table starts (-1: not worked out), `rows` its rows and
// `wide` the 64-bit words of a row; `mat` is where its `m` starts and `mwide` the words of a row of it (after its rows
// stands one that has every bit some row has); and `some` and `somep`, `swide` words each at `sat`, are the rows that
// have a bit in `r` or `p`, and in `p`.
private struct Spans {
  n: Int,
  at: List<Int>,
  rows: List<Int>,
  wide: List<Int>,
  mat: List<Int>,
  mwide: List<Int>,
  r: List<U64>,
  p: List<U64>,
  m: List<U64>,
  sat: List<Int>,
  swide: List<Int>,
  some: List<U64>,
  somep: List<U64>,
}

// What the words of a stretch bring: per left end the right ends it goes with, as bits (`pairs`, from `pat` for a word,
// `rwide` words a left end); each word's links to the left by the kind of link (`ge`, from `g0` for a group, which is
// `gof` of the word * `kinds` + the kind as numbered here, -1: none); and its links to the right by the state they lead
// from (`out`, from `o0` for a state, each with its kind in `ok`: -1 when no word has a link of it to the left).
private struct Seats {
  pat: List<Int>,
  rwide: List<Int>,
  pairs: List<U64>,
  g0: List<Int>,
  ge: List<Int>,
  kinds: Int,
  gof: List<Int>,
  o0: List<Int>,
  out: List<Int>,
  ok: List<Int>,
}

private def seats_of(t: Tables, s: Sent) -> Seats {
  var o = Seats([], [], [], [], [], 0, [], [], [], []);
  for w in 0 .. s.n {
    let rw = (s.r.s0[w + 1] - s.r.s0[w] + 63) / 64;
    o.rwide.append(rw);
    o.pat.append(len(o.pairs));
    for k in 0 .. (s.l.s0[w + 1] - s.l.s0[w]) * rw {
      o.pairs.append(u64(0));
    }
    for i in s.w0[w] .. s.w0[w + 1] {
      let a = o.pat[w] + s.wu[i] * rw + s.wv[i] / 64;
      o.pairs[a] = o.pairs[a] | u64(1) << u64(s.wv[i] % 64);
    }
  }
  // the kinds of the links to the left, numbered as they come
  var kind_of: List<Int> = [];
  for i in 0 .. t.uppers {
    kind_of.append(-1);
  }
  for c in s.l.con {
    if (kind_of[t.cupper[c]] < 0) {
      kind_of[t.cupper[c]] = o.kinds;
      o.kinds += 1;
    }
  }
  var count: List<Int> = [];
  for i in 0 .. o.kinds {
    count.append(0);
  }
  var ups: List<Int> = [];
  for w in 0 .. s.n {
    for i in 0 .. o.kinds {
      o.gof.append(-1);
    }
    clear(ups);
    let i0 = s.l.in0[s.l.s0[w]];
    let i1 = s.l.in0[s.l.s0[w + 1]];
    for i in i0 .. i1 {
      let u = kind_of[t.cupper[s.l.con[i]]];
      if (count[u] == 0) {
        ups.append(u);
      }
      count[u] += 1;
      o.ge.append(0);
    }
    var at = i0;
    for u in ups {
      o.gof[w * o.kinds + u] = len(o.g0);
      o.g0.append(at);
      at += count[u];
      count[u] = at - count[u];
    }
    for i in i0 .. i1 {
      let u = kind_of[t.cupper[s.l.con[i]]];
      o.ge[count[u]] = i;
      count[u] += 1;
    }
    for u in ups {
      count[u] = 0;
    }
  }
  o.g0.append(len(o.ge));
  // the links to the right by the state they lead from
  var n0: List<Int> = [];
  for i in 0 .. s.r.s0[s.n] + 1 {
    n0.append(0);
  }
  for w in 0 .. s.n {
    for i in s.r.in0[s.r.s0[w]] .. s.r.in0[s.r.s0[w + 1]] {
      n0[s.r.s0[w] + s.r.from[i] + 1] += 1;
      o.out.append(0);
      o.ok.append(0);
    }
  }
  for i in 1 .. len(n0) {
    n0[i] += n0[i - 1];
  }
  o.o0 = n0;
  for w in 0 .. s.n {
    for i in s.r.in0[s.r.s0[w]] .. s.r.in0[s.r.s0[w + 1]] {
      let q = s.r.s0[w] + s.r.from[i];
      o.out[n0[q]] = i;
      o.ok[n0[q]] = kind_of[t.cupper[s.r.con[i]]];
      n0[q] += 1;
    }
  }
  return o;
}

private def no_spans(n: Int) -> Spans {
  var c = Spans(n, [], [], [], [], [], [], [], [], [], [], [], []);
  for i in 0 .. n * (n + 1) {
    c.at.append(-1);
    c.rows.append(0);
    c.wide.append(0);
    c.mat.append(0);
    c.mwide.append(0);
    c.sat.append(0);
    c.swide.append(0);
  }
  return c;
}

// Works out the tables of words `l` and `r` from those of the words between them.
private def span_words(t: Tables, s: Sent, o: Seats, inout c: Spans, l: Int, r: Int) {
  let zero = u64(0);
  let one = u64(1);
  let n1 = s.n + 1;
  let gap = r - l;
  let cell = l * n1 + r;
  let nrows = s.r.s0[l + 1] - s.r.s0[l];
  var wr = 1;
  if (r < s.n) {
    wr = (s.l.s0[r + 1] - s.l.s0[r] + 63) / 64;
  }
  let base = len(c.r);
  let sw = (nrows + 63) / 64;
  let sb = len(c.some);
  c.at[cell] = base;
  c.rows[cell] = nrows;
  c.wide[cell] = wr;
  c.sat[cell] = sb;
  c.swide[cell] = sw;
  for k in 0 .. nrows * wr {
    c.r.append(zero);
    c.p.append(zero);
  }
  for k in 0 .. sw {
    c.some.append(zero);
    c.somep.append(zero);
  }
  if (gap == 1) {
    c.r[base] = one;
    c.some[sb] = one;
  } else {
    for w in l + 1 .. r {
      let mc = l * n1 + w;
      let wcell = w * n1 + r;
      let ws = c.sat[wcell];
      let mw = c.mwide[mc];
      let rw = imin(mw, c.swide[wcell]);
      // most often no state of the one goes on to a state of the other
      let every = c.mat[mc] + c.rows[mc] * mw;
      var hit = zero;
      for z in 0 .. rw {
        hit = hit | c.m[every + z] & c.some[ws + z];
      }
      if (hit == zero) {
        continue;
      }
      let wb = c.at[wcell];
      let ww = c.wide[wcell];
      let ms = c.sat[mc];
      for xz in 0 .. sw {
        var xs = c.some[ms + xz];
        while (xs != zero) {
          let x = xz * 64 + trailing_zeros(xs);
          xs = xs & xs - one;
          let mrow = c.mat[mc] + x * mw;
          let dst = base + x * wr;
          for z in 0 .. rw {
            if (x == 0) {
              var b = c.m[mrow + z] & c.somep[ws + z];
              while (b != zero) {
                let src = wb + (z * 64 + trailing_zeros(b)) * ww;
                b = b & b - one;
                for q in 0 .. ww {
                  c.r[dst + q] = c.r[dst + q] | c.p[src + q];
                }
              }
            } else {
              var b = c.m[mrow + z] & c.some[ws + z];
              while (b != zero) {
                let src = wb + (z * 64 + trailing_zeros(b)) * ww;
                b = b & b - one;
                for q in 0 .. ww {
                  c.r[dst + q] = c.r[dst + q] | c.p[src + q] | c.r[src + q];
                }
              }
            }
          }
        }
      }
    }
    for x in 0 .. nrows {
      var a = zero;
      for q in 0 .. wr {
        a = a | c.r[base + x * wr + q];
      }
      if (a != zero) {
        c.some[sb + x / 64] = c.some[sb + x / 64] | one << u64(x % 64);
      }
    }
  }
  if (r == s.n) {
    return;
  }
  // the two words linked, over what is between
  for xz in 0 .. sw {
    var xs = c.some[sb + xz];
    while (xs != zero) {
      let x = xz * 64 + trailing_zeros(xs);
      xs = xs & xs - one;
      let src = base + x * wr;
      for h in o.o0[s.r.s0[l] + x] .. o.o0[s.r.s0[l] + x + 1] {
        if (o.ok[h] < 0) {
          continue;
        }
        let g = o.gof[r * o.kinds + o.ok[h]];
        if (g < 0) {
          continue;
        }
        let i = o.out[h];
        let a = s.r.con[i];
        if (gap > t.creach[a] || gap <= s.r.deep[i]) {
          continue;
        }
        let to = s.r.to[i];
        let dst = base + to * wr;
        for j in o.g0[g] .. o.g0[g + 1] {
          let f = o.ge[j];
          let y0 = s.l.from[f];
          if (c.r[src + y0 / 64] >> u64(y0 % 64) & one != zero && gap <= t.creach[s.l.con[f]] && joins(t, a, s.l.con[f])) {
            let y = s.l.to[f];
            c.p[dst + y / 64] = c.p[dst + y / 64] | one << u64(y % 64);
            c.somep[sb + to / 64] = c.somep[sb + to / 64] | one << u64(to % 64);
          }
        }
      }
    }
  }
  for z in 0 .. sw {
    c.some[sb + z] = c.some[sb + z] | c.somep[sb + z];
  }
  go_on(s, o, inout c, l, r);
}

// What word `r` may go on with, given what lies between it and word `l`.
private def go_on(s: Sent, o: Seats, inout c: Spans, l: Int, r: Int) {
  let zero = u64(0);
  let cell = l * (s.n + 1) + r;
  let rw = o.rwide[r];
  let wr = c.wide[cell];
  let mb = len(c.m);
  c.mat[cell] = mb;
  c.mwide[cell] = rw;
  for k in 0 .. (c.rows[cell] + 1) * rw {
    c.m.append(zero);
  }
  let every = mb + c.rows[cell] * rw;
  for xz in 0 .. c.swide[cell] {
    var xs = c.some[c.sat[cell] + xz];
    while (xs != zero) {
      let x = xz * 64 + trailing_zeros(xs);
      xs = xs & xs - u64(1);
      let dst = mb + x * rw;
      let row = c.at[cell] + x * wr;
      for q in 0 .. wr {
        var ys = c.p[row + q];
        if (x == 0) {
          ys = c.r[row + q];
        }
        while (ys != zero) {
          let src = o.pat[r] + (q * 64 + trailing_zeros(ys)) * rw;
          ys = ys & ys - u64(1);
          for z in 0 .. rw {
            c.m[dst + z] = c.m[dst + z] | o.pairs[src + z];
          }
        }
      }
      for z in 0 .. rw {
        c.m[every + z] = c.m[every + z] | c.m[dst + z];
      }
    }
  }
}

// Works out every table of a stretch that is not there yet, the shorter ones first.
private def span_rest(t: Tables, s: Sent, o: Seats, inout c: Spans) {
  for gap in 1 .. s.n + 1 {
    for l in 0 .. s.n - gap + 1 {
      if (c.at[l * (s.n + 1) + l + gap] < 0) {
        span_words(t, s, o, inout c, l, l + gap);
      }
    }
  }
}

private def spans_of(t: Tables, s: Sent) -> Spans {
  var c = no_spans(s.n);
  span_rest(t, s, seats_of(t, s), inout c);
  return c;
}

// Whether what lies between two words can be linked, for a state of each (`r`), and with the two linked (`p`).
private def has_state(c: Spans, l: Int, r: Int, x: Int, y: Int) -> Bool {
  let cell = l * (c.n + 1) + r;
  return x < c.rows[cell] && y / 64 < c.wide[cell] && bit(c.r, c.at[cell] + x * c.wide[cell], y);
}

private def has_linked(c: Spans, l: Int, r: Int, x: Int, y: Int) -> Bool {
  let cell = l * (c.n + 1) + r;
  return x < c.rows[cell] && y / 64 < c.wide[cell] && bit(c.p, c.at[cell] + x * c.wide[cell], y);
}

private def nothing_after(t: Tables, defs: List<Int>, went: List<List<Int>>, w: Int) -> Bool {
  if (t.empty_con < 0 || w + 1 >= len(went) || len(went[w]) == 0) {
    return false;
  }
  for e in went[w + 1] {
    if (t.empty[defs[e]]) {
      return true;
    }
  }
  return false;
}

// Per word whether the word after it may be linked to it by the empty connector (never to a left wall, `wall`, which is
// the word `first`).
private def empties(t: Tables, defs: List<Int>, went: List<List<Int>>, wall: Bool, first: Int) -> List<Bool> {
  var out: List<Bool> = [];
  for w in 0 .. len(went) {
    out.append(!(wall && w == first) && nothing_after(t, defs, went, w));
  }
  return out;
}

// Words as the first of a stretch that may grow: an empty word before them.
private def after_none(went: List<List<Int>>) -> List<List<Int>> {
  var out: List<List<Int>> = [[]];
  for x in went {
    out.append(x);
  }
  return out;
}

private def open_sentence(r: LinkReader, went: List<List<Int>>, defs: List<Int>, wall: Bool) -> Sent {
  let ents = after_none(went);
  return sentence_in(r.tables, r.templates, ents, defs, empties(r.tables, defs, ents, wall, 1), true, []);
}

private def span_of(r: LinkReader, x: Words, size: Int) -> LinkSpan {
  let s = open_sentence(r, x.went, x.defs, walled(x.words));
  return LinkSpan(size, x.words, x.entries, x.defs, x.went, s, spans_of(r.tables, s));
}

// Two stretches as one: the tables each has are kept, and only those that span the seam are worked out.
private def joined(r: LinkReader, a: LinkSpan, b: LinkSpan) -> LinkSpan {
  var words = a.words;
  for w in b.words {
    words.append(PWord(w.form, w.start + a.size, w.end + a.size, w.guessed));
  }
  var entries = a.entries;
  for e in b.entries {
    entries.append(e);
  }
  var defs = a.defs;
  for d in b.defs {
    defs.append(d);
  }
  var went = a.went;
  for xs in b.went {
    var ys: List<Int> = [];
    for e in xs {
      ys.append(e + len(a.entries));
    }
    went.append(ys);
  }
  let ents = after_none(went);
  let s = sentence_in(r.tables, r.templates, ents, defs, empties(r.tables, defs, ents, walled(words), 1), true, [a.sent, b.sent]);
  var c = no_spans(s.n);
  take_tables(a.spans, 0, a.spans.n, 0, inout c);
  take_tables(b.spans, 1, b.spans.n + 1, a.spans.n - 1, inout c);
  let o = seats_of(r.tables, s);
  for q in 1 .. s.n {
    for l in 0 .. q {
      if (c.at[l * (s.n + 1) + q] >= 0) {
        go_on(s, o, inout c, l, q);
      }
    }
  }
  span_rest(r.tables, s, o, inout c);
  return LinkSpan(a.size + b.size, words, entries, defs, went, s, c);
}

// Copies the tables of the words `first` .. `last` (`last` not in it) of a stretch, `shift` words on.
private def take_tables(from: Spans, first: Int, last: Int, shift: Int, inout c: Spans) {
  let rb = len(c.r);
  let sb = len(c.some);
  for x in from.r {
    c.r.append(x);
  }
  for x in from.p {
    c.p.append(x);
  }
  for x in from.some {
    c.some.append(x);
  }
  for x in from.somep {
    c.somep.append(x);
  }
  for l in first .. last {
    for r in l + 1 .. last {
      let i = l * (from.n + 1) + r;
      let j = (l + shift) * (c.n + 1) + r + shift;
      c.at[j] = from.at[i] + rb;
      c.rows[j] = from.rows[i];
      c.wide[j] = from.wide[i];
      c.sat[j] = from.sat[i] + sb;
      c.swide[j] = from.swide[i];
    }
  }
}

// --- the least-cost linkages, from the top down ----------------------------------------------------------------------
// The parts of the linkages of a sentence, each once: 0, what lies between two words, for a state of each; 1, the same
// with the two words linked; 2, that together with the right word's own way (what its right side goes on with). `cost`
// is the least cost of the part; its makings - the parts it is made of and what they add - are `da`, `db` (-1: none),
// `dc` and `dt` (a link's connectors, or the entry a word is read as) from `d0` to `d1`.
// `v0` and `vi` are each word's ways by their right end. `sa` .. `st`: the makings of the parts being worked out, one
// inside the other.
private struct Items {
  index: Table,
  kind: List<Int>,
  l: List<Int>,
  r: List<Int>,
  cost: List<Int>,
  d0: List<Int>,
  d1: List<Int>,
  da: List<Int>,
  db: List<Int>,
  dc: List<Int>,
  dt: List<Int>,
  v0: List<Int>,
  vi: List<Int>,
  sa: List<Int>,
  sb: List<Int>,
  sc: List<Int>,
  st: List<Int>,
}

private const FAR: Int = 1000000000;

private def items_of(s: Sent) -> Items {
  var v0: List<Int> = [];
  var vi: List<Int> = [];
  for w in 0 .. s.n {
    let ns = s.r.s0[w + 1] - s.r.s0[w];
    var count: List<Int> = [];
    for i in 0 .. ns + 1 {
      count.append(0);
    }
    for i in s.w0[w] .. s.w0[w + 1] {
      count[s.wv[i] + 1] += 1;
    }
    for i in 1 .. ns + 1 {
      count[i] += count[i - 1];
    }
    let base = len(vi);
    for i in 0 .. ns {
      v0.append(base + count[i]);
    }
    for i in s.w0[w] .. s.w0[w + 1] {
      vi.append(0);
    }
    for i in s.w0[w] .. s.w0[w + 1] {
      vi[base + count[s.wv[i]]] = i;
      count[s.wv[i]] += 1;
    }
  }
  v0.append(len(vi));
  return Items(table(12), [], [], [], [], [], [], [], [], [], [], v0, vi, [], [], [], []);
}

private def part(t: Tables, s: Sent, c: Spans, inout q: Items, kind: Int, l: Int, r: Int, x: Int, y: Int) -> Int {
  let k = (((kind * 256 + l) * 256 + r) * 1048576 + x) * 1048576 + y + 1;
  let spot = slot(q.index, k);
  if (q.index.keys[spot] == k) {
    return q.index.vals[spot];
  }
  let mine = len(q.sa);
  var best = FAR;
  if (kind == 0) {
    if (r == l + 1) {
      best = 0;
    } else {
      for w in l + 1 .. r {
        let mc = l * (s.n + 1) + w;
        let wc = w * (s.n + 1) + r;
        if (x >= c.rows[mc]) {
          continue;
        }
        let mrow = c.mat[mc] + x * c.mwide[mc];
        for z in 0 .. imin(c.mwide[mc], c.swide[wc]) {
          var b = c.m[mrow + z] & c.some[c.sat[wc] + z];
          while (b != u64(0)) {
            let v = z * 64 + trailing_zeros(b);
            b = b & b - u64(1);
            let hasp = has_linked(c, w, r, v, y);
            let hasr = x != 0 && has_state(c, w, r, v, y);
            if (!hasp && !hasr) {
              continue;
            }
            let f = part(t, s, c, inout q, 2, l, w, x, v);
            let fc = q.cost[f];
            if (hasp) {
              let g = part(t, s, c, inout q, 1, w, r, v, y);
              q.sa.append(f);
              q.sb.append(g);
              q.sc.append(0);
              q.st.append(-1);
              best = imin(best, fc + q.cost[g]);
            }
            if (hasr) {
              let g = part(t, s, c, inout q, 0, w, r, v, y);
              q.sa.append(f);
              q.sb.append(g);
              q.sc.append(0);
              q.st.append(-1);
              best = imin(best, fc + q.cost[g]);
            }
          }
        }
      }
    }
  } else if (kind == 1) {
    for i in s.r.in0[s.r.s0[l] + x] .. s.r.in0[s.r.s0[l] + x + 1] {
      let a = s.r.con[i];
      if (r - l > t.creach[a]) {
        continue;
      }
      for j in s.l.in0[s.l.s0[r] + y] .. s.l.in0[s.l.s0[r] + y + 1] {
        let b = s.l.con[j];
        if (has_state(c, l, r, s.r.from[i], s.l.from[j]) && r - l <= t.creach[b] && joins(t, a, b)) {
          let g = part(t, s, c, inout q, 0, l, r, s.r.from[i], s.l.from[j]);
          let more = s.r.cost[i] + s.l.cost[j];
          q.sa.append(g);
          q.sb.append(-1);
          q.sc.append(more);
          q.st.append(a * t.nc + b);
          best = imin(best, q.cost[g] + more);
        }
      }
    }
  } else {
    // kind 2: `y` is the right word's right end
    let g0 = q.v0[s.r.s0[r] + y];
    let g1 = q.v0[s.r.s0[r] + y + 1];
    for g in g0 .. g1 {
      let i = q.vi[g];
      let u = s.wu[i];
      var ok = false;
      var under = 1;
      if (x == 0) {
        ok = has_state(c, l, r, x, u);
        under = 0;
      } else {
        ok = has_linked(c, l, r, x, u);
      }
      if (ok) {
        let h = part(t, s, c, inout q, under, l, r, x, u);
        q.sa.append(h);
        q.sb.append(-1);
        q.sc.append(s.wc[i]);
        q.st.append(s.we[i]);
        best = imin(best, q.cost[h] + s.wc[i]);
      }
    }
  }
  let id = len(q.kind);
  q.kind.append(kind);
  q.l.append(l);
  q.r.append(r);
  q.cost.append(best);
  q.d0.append(len(q.da));
  for i in mine .. len(q.sa) {
    q.da.append(q.sa[i]);
    q.db.append(q.sb[i]);
    q.dc.append(q.sc[i]);
    q.dt.append(q.st[i]);
  }
  while (len(q.sa) > mine) {
    pop(q.sa);
    pop(q.sb);
    pop(q.sc);
    pop(q.st);
  }
  q.d1.append(len(q.da));
  put(inout q.index, k, id);
  return id;
}

// A part that is the whole of a phrase: 3 - a phrase whose head word may have links open, 4 - a whole sentence.
private def top_part(inout q: Items, kind: Int, l: Int, r: Int, da: List<Int>, db: List<Int>, dc: List<Int>, dt: List<Int>) -> Int {
  var best = FAR;
  q.kind.append(kind);
  q.l.append(l);
  q.r.append(r);
  q.d0.append(len(q.da));
  for i in 0 .. len(da) {
    q.da.append(da[i]);
    q.db.append(db[i]);
    q.dc.append(dc[i]);
    q.dt.append(dt[i]);
    var k = q.cost[da[i]] + dc[i];
    if (db[i] >= 0) {
      k += q.cost[db[i]];
    }
    best = imin(best, k);
  }
  q.d1.append(len(q.da));
  q.cost.append(best);
  return len(q.kind) - 1;
}

// The part that is the whole sentence, from its first word: -1 when it does not link.
private def whole_part(t: Tables, s: Sent, c: Spans, first: Int, inout q: Items) -> Int {
  var da: List<Int> = [];
  var db: List<Int> = [];
  var dc: List<Int> = [];
  var dt: List<Int> = [];
  for i in s.w0[first] .. s.w0[first + 1] {
    if (s.wu[i] == 0 && has_state(c, first, c.n, s.wv[i], 0)) {
      let g = part(t, s, c, inout q, 0, first, s.n, s.wv[i], 0);
      da.append(g);
      db.append(-1);
      dc.append(s.wc[i]);
      dt.append(s.we[i]);
    }
  }
  if (len(da) == 0) {
    return -1;
  }
  let id = top_part(inout q, 4, first, s.n, da, db, dc, dt);
  return id;
}

// Whether some left end that lies on from a left state of a definition goes with some right end
// that lies on from a right state.
private def meet_on(tp: Templates, k: Int, u: Int, v: Int) -> Bool {
  let lg = tp.l.g0[k] + u * tp.wide;
  let rg = tp.r.g0[k] + v * tp.wide;
  for z in 0 .. tp.wide {
    if (tp.l.go[lg + z] & tp.r.go[rg + z] != u64(0)) {
      return true;
    }
  }
  return false;
}

// The parts of a phrase's head word: (left state, right state, entry) that may go together, with links still open
// farther out than those made.
private def open_pairs(tp: Templates, s: Sent, c: Spans, before: Int, w: Int, last: Int) -> List<Int> {
  var vs: List<Int> = [];
  for v in 0 .. s.r.s0[w + 1] - s.r.s0[w] {
    if (has_state(c, w, last + 1, v, 0)) {
      vs.append(v);
    }
  }
  var out: List<Int> = [];
  let l0 = s.l.s0[w];
  let r0 = s.r.s0[w];
  for u in 0 .. s.l.s0[w + 1] - l0 {
    if (!has_state(c, before, w, 0, u)) {
      continue;
    }
    for v in vs {
      let a = s.le[l0 + u];
      let b = s.re[r0 + v];
      var e0 = imax(a, b);
      var e1 = e0 + 1;
      if (e0 < 0) {
        // no link made: any entry
        e0 = s.e0[w];
        e1 = s.e0[w + 1];
      } else if (a >= 0 && b >= 0 && a != b) {
        continue;
      }
      for e in e0 .. e1 {
        let k = s.ek[e];
        if (meet_on(tp, k, s.lt[l0 + u], s.rt[r0 + v])) {
          out.append(u);
          out.append(v);
          out.append(e);
        }
      }
    }
  }
  return out;
}

// The left ends of a definition that a left state leads on to, each once.
private def ends_on(tp: Templates, k: Int, from: Int) -> List<Int> {
  var ahead: List<Bool> = [];
  for i in 0 .. tp.l.states[k] {
    ahead.append(i == from);
  }
  for i in tp.l.e0[k] .. tp.l.e0[k + 1] {
    if (ahead[tp.l.from[i]]) {
      ahead[tp.l.to[i]] = true;
    }
  }
  var out: List<Int> = [];
  for i in tp.l.f0[k] .. tp.l.f0[k + 1] {
    if (ahead[tp.l.fstate[i]] && !list.contains(out, tp.l.fclass[i])) {
      out.append(tp.l.fclass[i]);
    }
  }
  return out;
}

// The part that is the phrase from word `a` to word `b`, over its heads: -1 when no word can be its head. `heads`: as
// `heads_of` gives them.
private def phrase_part(t: Tables, tp: Templates, s: Sent, c: Spans, inout q: Items, a: Int, b: Int, heads: Heads) -> Int {
  var da: List<Int> = [];
  var db: List<Int> = [];
  var dc: List<Int> = [];
  var dt: List<Int> = [];
  for w in a .. b + 1 {
    let z = w / 64;
    if (heads.left[a * heads.wide + z] & heads.right[b * heads.wide + z] & u64(1) << u64(w % 64) == u64(0)) {
      continue;
    }
    let ps = open_pairs(tp, s, c, a - 1, w, b);
    var i = 0;
    while (i < len(ps)) {
      let k = s.ek[ps[i + 2]];
      let lg = tp.l.g0[k] + s.lt[s.l.s0[w] + ps[i]] * tp.wide;
      let rg = tp.r.g0[k] + s.rt[s.r.s0[w] + ps[i + 1]] * tp.wide;
      // what this kind of word costs at least with such ends
      var least = FAR;
      for end in ends_on(tp, k, s.lt[s.l.s0[w] + ps[i]]) {
        let row = tp.a0[k] + end;
        for p in tp.p0[row] .. tp.p0[row + 1] {
          let z = tp.pb[p] / 64;
          if (tp.pc[p] < least && (tp.l.go[lg + z] & tp.r.go[rg + z]) >> u64(tp.pb[p] % 64) & u64(1) != u64(0)) {
            least = tp.pc[p];
          }
        }
      }
      let g = part(t, s, c, inout q, 0, a - 1, w, 0, ps[i]);
      let h = part(t, s, c, inout q, 0, w, b + 1, ps[i + 1], 0);
      da.append(g);
      db.append(h);
      dc.append(least);
      dt.append(s.ee[ps[i + 2]]);
      i += 3;
    }
  }
  if (len(da) == 0) {
    return -1;
  }
  let id = top_part(inout q, 3, a, b, da, db, dc, dt);
  return id;
}

// The words a phrase may hang from, as bits, `wide` words each: per first word of it (`left`) those that can link all from
// there, and per last word (`right`) those that can link all up to there.
private struct Heads {
  wide: Int,
  left: List<U64>,
  right: List<U64>,
}

private def heads_of(s: Sent, c: Spans) -> Heads {
  let n = s.n;
  let wide = (n + 63) / 64;
  var out = Heads(wide, zeros(n * wide), zeros(n * wide));
  for w in 1 .. n {
    for a in 1 .. w + 1 {
      if (c.some[c.sat[(a - 1) * (n + 1) + w]] & u64(1) != u64(0)) {
        bit_set(inout out.left, a * wide, w);
      }
    }
    for b in w .. n {
      let cell = w * (n + 1) + b + 1;
      var any = u64(0);
      for v in 0 .. c.rows[cell] {
        any = any | c.r[c.at[cell] + v * c.wide[cell]];
      }
      if (any & u64(1) != u64(0)) {
        bit_set(inout out.right, b * wide, w);
      }
    }
  }
  return out;
}

// What a part of a linkage, between two words, still leaves open for the rules: `lt`, `lq` the rules triggered and met
// so far in the left word's clause by what hangs on it here, `rt`, `rq` in the right word's; whether the two are
// connected here (`joined`), and then whether the right word is in a clause of its own (`own`: 1, or 2 when that clause
// may not reach back left); whether the two must be connected around the outside (`need`: a link that must lie on a
// loop) or must not be (`apart`); and whether the left word's right side is a clause of its own (`right`).
private struct Open {
  joined: Bool,
  own: Int,
  need: Bool,
  apart: Bool,
  right: Bool,
  lt: U64,
  lq: U64,
  rt: U64,
  rq: U64,
}

// What is met while a sentence's clauses are followed. `bit_of` numbers the rules a sentence can
// break as bits, and `bars` says which of the bits bar; `known` gives each class of facts met so
// far the number of its bits, `t` and `q`.
private struct Clauses {
  bit_of: List<Int>,
  bars: U64,
  known: Table,
  t: List<U64>,
  q: List<U64>,
  open: List<Open>,
  index: Table,
  links: Table,
  joins: Table,
}

private def clauses() -> Clauses {
  return Clauses([], u64(0), table(6), [], [], [], table(8), table(6), table(6));
}

private def keeps(c: Clauses, t: U64, q: U64) -> Bool {
  // a clause that closes: every rule triggered in it is met in it
  return t & ~q & ~c.bars == u64(0);
}

private def clear_of(c: Clauses, t: U64, q: U64) -> Bool {
  // no rule that bars is both triggered and met
  return t & q & c.bars == u64(0);
}

private def open_id(inout c: Clauses, o: Open) -> Int {
  var f = o.own * 16;
  if (o.joined) {
    f += 1;
  }
  if (o.need) {
    f += 2;
  }
  if (o.apart) {
    f += 4;
  }
  if (o.right) {
    f += 8;
  }
  // its place by its bits mixed; the few that share one follow each other
  var h = mixed(mixed(mixed(mixed(u64(f), o.lt), o.lq), o.rt), o.rq);
  var k = int(h >> u64(2)) + 1;
  while (true) {
    let spot = slot(c.index, k);
    if (c.index.keys[spot] != k) {
      break;
    }
    let i = c.index.vals[spot];
    if (same_open(c.open[i], o)) {
      return i;
    }
    k += 1;
  }
  let i = len(c.open);
  put(inout c.index, k, i);
  c.open.append(o);
  return i;
}

private def mixed(h: U64, x: U64) -> U64 {
  let y = (h ^ x) * u64(-7046029254386353131);
  return y ^ y >> u64(29);
}

private def same_open(a: Open, b: Open) -> Bool {
  return a.lt == b.lt && a.lq == b.lq && a.rt == b.rt && a.rq == b.rq && a.own == b.own && a.joined == b.joined && a.need == b.need && a.apart == b.apart && a.right == b.right;
}

// A trigger that is met needs no more keeping: it is dropped, so that parts that differ in it alone are one.
private def settled(c: Clauses, t: U64, q: U64) -> U64 {
  return t & (~q | c.bars);
}

// The part with its two words linked by a link of class `f`: -1 when a rule is broken.
private def linked(b: RuleBook, inout c: Clauses, id: Int, f: Int) -> Int {
  let k = id * 1048576 + f + 1;
  let spot = slot(c.links, k);
  if (c.links.keys[spot] == k) {
    return c.links.vals[spot] - 1;
  }
  let made = linked_new(b, inout c, id, f);
  put(inout c.links, k, made + 1);
  return made;
}

// The rules a class of facts is the trigger of and those it meets, as the sentence's bits.
private def facts(b: RuleBook, inout c: Clauses, f: Int) -> Int {
  let spot = slot(c.known, f + 1);
  if (c.known.keys[spot] == f + 1) {
    return c.known.vals[spot];
  }
  var t = u64(0);
  var q = u64(0);
  for r in b.trig[f] {
    if (c.bit_of[r] >= 0) {
      t = t | u64(1) << u64(c.bit_of[r]);
    }
  }
  for r in b.meets[f] {
    if (c.bit_of[r] >= 0) {
      q = q | u64(1) << u64(c.bit_of[r]);
    }
  }
  let m = len(c.t);
  c.t.append(t);
  c.q.append(q);
  put(inout c.known, f + 1, m);
  return m;
}

private def linked_new(b: RuleBook, inout c: Clauses, id: Int, f: Int) -> Int {
  var o = c.open[id];
  let m = facts(b, inout c, f);
  let ft = c.t[m];
  let fq = c.q[m];
  let must = b.cycle[f] && !o.joined;
  if (b.ignored[f]) {
    o.need = o.need || must;
    let same = open_id(inout c, o);
    return same;
  }
  if (o.apart) {
    return -1;
  }
  o.need = must;
  if (b.start[f] == 1 || b.start[f] == 4) {
    // the link parts two clauses: its own is that of the word it starts, or the other
    o.own = 1;
    if (b.bounded[f] && b.start[f] == 1) {
      o.own = 2;
    }
    if (b.inside[f] == (b.start[f] == 1)) {
      o.rt = o.rt | ft;
      o.rq = o.rq | fq;
    } else {
      o.lt = o.lt | ft;
      o.lq = o.lq | fq;
    }
  } else {
    if (!o.joined) {
      o.own = 0;
    }
    if (b.start[f] == 3) {
      if (!keeps(c, o.lt, o.lq)) {
        return -1;
      }
      o.lt = u64(0);
      o.lq = u64(0);
    }
    o.rt = o.rt | ft;
    o.rq = o.rq | fq;
    if (b.start[f] == 2) {
      o.right = true;
    }
  }
  o.joined = true;
  if (!clear_of(c, o.lt, o.lq) || !clear_of(c, o.rt, o.rq)) {
    return -1;
  }
  o.lt = settled(c, o.lt, o.lq);
  o.rt = settled(c, o.rt, o.rq);
  let id2 = open_id(inout c, o);
  return id2;
}

// Two parts that meet at a word, `i` left of it and `j` right of it, as one: -1 when a rule is broken.
private def met(inout c: Clauses, i: Int, j: Int) -> Int {
  let k = i * 1048576 + j + 1;
  let spot = slot(c.joins, k);
  if (c.joins.keys[spot] == k) {
    return c.joins.vals[spot] - 1;
  }
  let made = met_new(inout c, i, j);
  put(inout c.joins, k, made + 1);
  return made;
}

private def met_new(inout c: Clauses, i: Int, j: Int) -> Int {
  let a = c.open[i];
  let b = c.open[j];
  var o = Open(false, 0, false, false, a.right, a.lt, a.lq, b.rt, b.rq);
  // the clause of the word they meet at
  var t = a.rt;
  var q = a.rq;
  if (b.right) {
    if (!keeps(c, b.lt, b.lq)) {
      return -1;
    }
  } else {
    t = t | b.lt;
    q = q | b.lq;
  }
  if (a.joined && b.joined) {
    o.joined = true;
    o.need = a.need || b.need;
    o.apart = a.apart || b.apart || b.own == 2;
    if (b.own == 0) {
      o.rt = o.rt | t;
      o.rq = o.rq | q;
      o.own = a.own;
    } else {
      o.own = 1;
      if (a.own == 0) {
        o.lt = o.lt | t;
        o.lq = o.lq | q;
      } else if (!keeps(c, t, q)) {
        return -1;
      }
    }
  } else if (a.joined) {
    if (a.need) {
      return -1;
    }
    o.need = b.need;
    o.apart = b.apart;
    if (a.own == 0) {
      o.lt = o.lt | t;
      o.lq = o.lq | q;
    } else if (!keeps(c, t, q)) {
      return -1;
    }
  } else if (!b.joined) {
    // the word they meet at hangs on ignored links alone: no clause reaches it
    if (a.need || b.need) {
      return -1;
    }
    o.apart = a.apart || b.apart;
  } else {
    if (b.need) {
      return -1;
    }
    o.need = a.need;
    o.apart = a.apart || b.own == 2;
    if (b.own == 0) {
      o.rt = o.rt | t;
      o.rq = o.rq | q;
    } else if (!keeps(c, t, q)) {
      return -1;
    }
  }
  if (!clear_of(c, o.lt, o.lq) || !clear_of(c, o.rt, o.rq) || !clear_of(c, t, q)) {
    return -1;
  }
  o.lt = settled(c, o.lt, o.lq);
  o.rt = settled(c, o.rt, o.rq);
  let id = open_id(inout c, o);
  return id;
}

// Whether a whole linkage keeps the rules: nothing left open that something further out would have to close.
private def closes(c: Clauses, id: Int) -> Bool {
  let o = c.open[id];
  return !o.need && (!o.right || keeps(c, o.lt, o.lq));
}
)conforma";
const char kLinks2[] = R"conforma(
// Two parts that meet at a phrase's head, which may have links open: -1 when a clause inside breaks a rule, or the
// head's own clause has what it may not have. What it still needs may come with its open links.
private def headed(c: Clauses, i: Int, j: Int) -> Int {
  let a = c.open[i];
  let b = c.open[j];
  if (a.need || b.need) {
    return -1;
  }
  var t = a.rt;
  var q = a.rq;
  if (b.right) {
    if (!keeps(c, b.lt, b.lq)) {
      return -1;
    }
  } else {
    t = t | b.lt;
    q = q | b.lq;
  }
  if (!clear_of(c, t, q)) {
    return -1;
  }
  return 0;
}

// The rules a sentence's links can break, each given a bit.
private def number_rules(b: RuleBook, s: Sent, inout c: Clauses) {
  let zero = u64(0);
  var rs: List<U64> = [];
  var ls: List<U64> = [];
  for z in 0 .. b.wide {
    rs.append(zero);
    ls.append(zero);
  }
  for x in s.r.con {
    for z in 0 .. b.wide {
      rs[z] = rs[z] | b.rtrig[x * b.wide + z];
    }
  }
  for x in s.l.con {
    for z in 0 .. b.wide {
      ls[z] = ls[z] | b.ltrig[x * b.wide + z];
    }
  }
  c.bars = zero;
  c.bit_of = [];
  var nb = 0;
  for x in 0 .. len(b.bars) {
    c.bit_of.append(-1);
    if ((rs[x / 64] & ls[x / 64]) >> u64(x % 64) & u64(1) != zero && nb < 64) {
      c.bit_of[x] = nb;
      if (b.bars[x]) {
        c.bars = c.bars | u64(1) << u64(nb);
      }
      nb += 1;
    }
  }
  c.known = table(6);
  c.t = [];
  c.q = [];
  c.open = [];
  c.index = table(8);
  c.links = table(8);
  c.joins = table(8);
}

// --- the least-cost linkages whose clauses keep the rules --------------------------------------------------------------
// What the kept linkages of a part say: whether there are any, their cost in thousandths, the links
// each has and those some has (as (left * 256 + right) * the number of links there are + the
// link's), the entries words are read as (entry * 256 + word), the heads, and the readings, each
// by its links.
private struct Kept {
  found: Bool,
  cost: Int,
  sure: List<Int>,
  some: List<Int>,
  uses: List<Int>,
  heads: List<Int>,
  readings: List<List<Int>>,
}

// Per item, `n0` is where its nodes start; per node, `open` is what it leaves open, `cost` its
// least cost, and `ma`, `mb` and `mt` its makings, from `m0`.
private struct Nodes {
  n0: List<Int>,
  open: List<Int>,
  cost: List<Int>,
  m0: List<Int>,
  ma: List<Int>,
  mb: List<Int>,
  mt: List<Int>,
}

private def nodes() -> Nodes {
  return Nodes([], [], [], [0], [], [], []);
}

// The nodes of the parts up to `upto` that have none yet. Those of a part that cost more than
// `slack` above its least are let go, and with `out` (what the rest costs at least around each
// part) those that make the whole cost more than `most`. `front`: only what the least cost is made
// of is sought, so that of two nodes that cost the same the one that asks no more of what lies
// around it is enough.
private def grow(t: Tables, b: RuleBook, q: Items, inout cl: Clauses, inout n: Nodes, upto: Int, slack: Int, out: List<Int>, most: Int, front: Bool) {
  let shut = open_id(inout cl, Open(false, 0, false, false, false, u64(0), u64(0), u64(0), u64(0)));
  var ids: List<Int> = [];
  var least: List<Int> = [];
  var xo: List<Int> = [];
  var xk: List<Int> = [];
  var xa: List<Int> = [];
  var xb: List<Int> = [];
  var xt: List<Int> = [];
  for i in len(n.n0) .. upto + 1 {
    n.n0.append(len(n.open));
    var lim = q.cost[i] + slack;
    if (len(out) > 0) {
      lim = most - out[i];
    }
    if (q.cost[i] > lim) {
      continue;
    }
    if (q.d0[i] == q.d1[i]) {
      // two words side by side
      n.open.append(shut);
      n.cost.append(0);
      n.m0.append(len(n.ma));
      continue;
    }
    clear(ids);
    clear(least);
    clear(xo);
    clear(xk);
    clear(xa);
    clear(xb);
    clear(xt);
    let kind = q.kind[i];
    for d in q.d0[i] .. q.d1[i] {
      let a = q.da[d];
      let g = q.db[d];
      var k = q.dc[d] + q.cost[a];
      if (g >= 0) {
        k += q.cost[g];
      }
      if (k > lim) {
        continue;
      }
      // what the making says: a link, or the entry a word is read as (from -2 down), or nothing
      var f = 0;
      var says = -1;
      if (kind == 1) {
        f = value(t.kind_of, q.dt[d]);
        says = (q.l[i] * 256 + q.r[i]) * len(t.kname) + f;
      } else if (kind == 2) {
        says = -2 - (q.dt[d] * 256 + q.r[i]);
      } else if (kind == 3) {
        says = -2 - (q.dt[d] * 256 + q.l[g]);
      } else if (kind == 4) {
        says = -2 - (q.dt[d] * 256 + q.l[i]);
      }
      let a1 = nodes_end(n, a);
      for x in n.n0[a] .. a1 {
        if (g >= 0) {
          let g1 = nodes_end(n, g);
          for y in n.n0[g] .. g1 {
            let w = n.cost[x] + n.cost[y] + q.dc[d];
            if (w > lim) {
              continue;
            }
            var z = 0;
            if (kind == 0) {
              z = met(inout cl, n.open[x], n.open[y]);
            } else {
              z = headed(cl, n.open[x], n.open[y]);
            }
            if (z >= 0) {
              xo.append(z);
              xk.append(w);
              xa.append(x);
              xb.append(y);
              xt.append(says);
            }
          }
        } else {
          let w = n.cost[x] + q.dc[d];
          if (w > lim) {
            continue;
          }
          var z = n.open[x];
          if (kind == 1) {
            z = linked(b, inout cl, z, f);
          } else if (kind == 4) {
            if (closes(cl, z)) {
              z = 0;
            } else {
              z = -1;
            }
          }
          if (z >= 0) {
            xo.append(z);
            xk.append(w);
            xa.append(x);
            xb.append(-1);
            xt.append(says);
          }
        }
      }
    }
    for e in 0 .. len(xo) {
      var at = 0;
      while (at < len(ids) && ids[at] != xo[e]) {
        at += 1;
      }
      if (at == len(ids)) {
        ids.append(xo[e]);
        least.append(xk[e]);
      } else {
        least[at] = imin(least[at], xk[e]);
      }
    }
    for at in 0 .. len(ids) {
      if (needless(cl, ids, least, at, front)) {
        continue;
      }
      n.open.append(ids[at]);
      n.cost.append(least[at]);
      for e in 0 .. len(xo) {
        if (xo[e] == ids[at] && xk[e] == least[at]) {
          n.ma.append(xa[e]);
          n.mb.append(xb[e]);
          n.mt.append(xt[e]);
        }
      }
      n.m0.append(len(n.ma));
    }
  }
}

// Whether one of the states `ids` asks no more of what lies around it than the one at `at` and
// costs less (or, `front`, no more): no least-cost linkage holds that one.
private def needless(c: Clauses, ids: List<Int>, least: List<Int>, at: Int, front: Bool) -> Bool {
  for i in 0 .. len(ids) {
    if ((least[i] < least[at] || front && i != at && least[i] == least[at]) && asks_no_more(c, ids[i], ids[at])) {
      return true;
    }
  }
  return false;
}

private def asks_no_more(c: Clauses, i: Int, j: Int) -> Bool {
  let a = c.open[i];
  let b = c.open[j];
  if (a.joined != b.joined || a.own != b.own || a.right != b.right || a.need && !b.need || a.apart && !b.apart) {
    return false;
  }
  // what is triggered in it is in the other, what it has met of the rules that need holds the other's, and what it has
  // met of those that bar is in the other's
  let more = a.lt & ~b.lt | a.rt & ~b.rt | (b.lq & ~a.lq | b.rq & ~a.rq) & ~c.bars | (a.lq & ~b.lq | a.rq & ~b.rq) & c.bars;
  return more == u64(0);
}

private def nodes_end(n: Nodes, i: Int) -> Int {
  if (i + 1 < len(n.n0)) {
    return n.n0[i + 1];
  }
  return len(n.open);
}

private def kept_none() -> Kept {
  return Kept(false, FAR, [], [], [], [], []);
}

private def kept_top(t: Tables, q: Items, top: Int, n: Nodes) -> Kept {
  let last = n.n0[top];
  if (last >= nodes_end(n, top)) {
    return kept_none();
  }
  var heads: List<Int> = [];
  if (q.kind[top] == 3) {
    for d in n.m0[last] .. n.m0[last + 1] {
      let h = (-2 - n.mt[d]) % 256;
      if (!list.contains(heads, h)) {
        heads.append(h);
      }
    }
    list.sort(inout heads);
  }
  var res = Kept(true, n.cost[last], [], [], [], heads, []);
  shared_links(n, last, inout res);
  res.readings = readings_of(t, n, last, res.some);
  return res;
}

// What the rest of the linkages from `top` costs at least around each part.
private def around(q: Items, top: Int) -> List<Int> {
  var out: List<Int> = [];
  for i in 0 .. top + 1 {
    out.append(FAR);
  }
  out[top] = 0;
  var i = top;
  while (i >= 0) {
    if (out[i] < FAR) {
      for d in q.d0[i] .. q.d1[i] {
        let g = q.db[d];
        var k = out[i] + q.dc[d];
        if (g >= 0) {
          out[g] = imin(out[g], k + q.cost[q.da[d]]);
          k += q.cost[g];
        }
        out[q.da[d]] = imin(out[q.da[d]], k);
      }
    }
    i -= 1;
  }
  return out;
}

private def has_node(n: Nodes, i: Int) -> Bool {
  return n.n0[i] < nodes_end(n, i);
}

// How much more than the least a linkage may cost for the rules to be kept, in thousandths: a whole one, and a phrase.
private const WHOLE_SLACK: Int = 8000;
private const PHRASE_SLACK: Int = 3000;
// The most that is worked out while the phrases of a part of a sentence are sought, in ways a part of one is made. The
// sentences of four megabytes of web pages take less than half of it each; a heading of two hundred capitalized words, any
// of which may hang together, takes seventeen times it.
private const MOST_WORK: Int = 2097152;

// The least-cost linkages of a whole sentence, from its word `first`, whose clauses keep the rules: first those of the
// least cost of all; when none of them does, the least cost at which one does is sought, and all of that cost are kept.
private def kept_whole(r: LinkReader, s: Sent, c: Spans, first: Int, inout cl: Clauses) -> Kept {
  var q = items_of(s);
  let top = whole_part(r.tables, s, c, first, inout q);
  if (top < 0) {
    return kept_none();
  }
  let out = around(q, top);
  number_rules(r.rules, s, inout cl);
  var n = nodes();
  grow(r.tables, r.rules, q, inout cl, inout n, top, 0, out, q.cost[top], false);
  if (has_node(n, top)) {
    return kept_top(r.tables, q, top, n);
  }
  var f = nodes();
  grow(r.tables, r.rules, q, inout cl, inout f, top, 0, out, q.cost[top] + WHOLE_SLACK, true);
  if (!has_node(f, top)) {
    return kept_none();
  }
  n = nodes();
  grow(r.tables, r.rules, q, inout cl, inout n, top, 0, out, f.cost[f.n0[top]], false);
  return kept_top(r.tables, q, top, n);
}

// A phrase: its first and last word, and its kept linkages.
private struct KeptPhrase {
  first: Int,
  last: Int,
  kept: Kept,
}

// The largest phrases of a sentence whose clauses keep the rules, for a sentence whose first word is an empty one: a
// phrase is a stretch of words that all hang together from one of them, its head, which alone may have links still
// open. None lies inside another. `stops`: the words after which a part that takes too much is cut.
private def kept_phrases(r: LinkReader, s: Sent, c: Spans, stops: List<Bool>, inout cl: Clauses) -> List<KeptPhrase> {
  var out: List<KeptPhrase> = [];
  let heads = heads_of(s, c);
  number_rules(r.rules, s, inout cl);
  // per first word the last word of the farthest phrase that starts there or before
  var far: List<Int> = [];
  for i in 0 .. s.n + 1 {
    far.append(0);
  }
  phrases_between(r, s, c, heads, stops, 1, s.n - 1, inout cl, inout far, inout out);
  return out;
}

// Those from word `from` to word `to`, resolved part by part: where a part takes too much it is cut in two and each half is
// read by itself, cut again if it has to be. No phrase reaches over a cut.
private def phrases_between(r: LinkReader, s: Sent, c: Spans, heads: Heads, stops: List<Bool>, from: Int, to: Int, inout cl: Clauses, inout far: List<Int>, inout out: List<KeptPhrase>) {
  let resolved = phrases_of_part(r, s, c, heads, from, to, inout cl, inout far, inout out);
  if (!resolved) {
    let cut = middle_stop(stops, from, to);
    phrases_between(r, s, c, heads, stops, from, cut, inout cl, inout far, inout out);
    phrases_between(r, s, c, heads, stops, cut + 1, to, inout cl, inout far, inout out);
  }
}

// The largest phrases of a part, from the longest down: false when that takes more than MOST_WORK, with those found so far.
private def phrases_of_part(r: LinkReader, s: Sent, c: Spans, heads: Heads, from: Int, to: Int, inout cl: Clauses, inout far: List<Int>, inout out: List<KeptPhrase>) -> Bool {
  var q = items_of(s);
  // the nodes of the least cost, and what the least cost that keeps the rules is made of: phrases share them
  var n = nodes();
  var f = nodes();
  var long = to - from + 1;
  while (long >= 1) {
    for a in from .. to - long + 2 {
      let e = a + long - 1;
      if (far[a] >= e) {
        continue;
      }
      if (long > 1 && len(q.da) + len(n.ma) + len(f.ma) > MOST_WORK) {
        return false;
      }
      let top = phrase_part(r.tables, r.templates, s, c, inout q, a, e, heads);
      if (top < 0) {
        continue;
      }
      grow(r.tables, r.rules, q, inout cl, inout n, top, 0, [], 0, false);
      if (has_node(n, top)) {
        out.append(KeptPhrase(a, e, kept_top(r.tables, q, top, n)));
      } else {
        grow(r.tables, r.rules, q, inout cl, inout f, top, PHRASE_SLACK, [], 0, true);
        if (!has_node(f, top)) {
          continue;
        }
        var m = nodes();
        grow(r.tables, r.rules, q, inout cl, inout m, top, 0, around(q, top), f.cost[f.n0[top]], false);
        out.append(KeptPhrase(a, e, kept_top(r.tables, q, top, m)));
      }
      for i in a .. s.n {
        far[i] = imax(far[i], e);
      }
    }
    long -= 1;
  }
  return true;
}

// The word after which the part from `from` to `to` is cut: the punctuation nearest its middle, or its middle where none
// stands in the half around it.
private def middle_stop(stops: List<Bool>, from: Int, to: Int) -> Int {
  var cut = (from + to) / 2;
  var off = (to - from) / 2;
  for k in from .. to {
    if (stops[k] && abs(2 * k - from - to) < off) {
      off = abs(2 * k - from - to);
      cut = k;
    }
  }
  return cut;
}

// The links of every linkage under a node, those of some, and the entries their words are read as.
private def shared_links(n: Nodes, end: Int, inout res: Kept) {
  var need: List<Bool> = [];
  let nn = len(n.open);
  for i in 0 .. nn {
    need.append(false);
  }
  need[end] = true;
  var some: Map<Int, Bool> = [:];
  var uses: Map<Int, Bool> = [:];
  var i = nn - 1;
  while (i >= 0) {
    if (need[i]) {
      for d in n.m0[i] .. n.m0[i + 1] {
        need[n.ma[d]] = true;
        if (n.mb[d] >= 0) {
          need[n.mb[d]] = true;
        }
        if (n.mt[d] >= 0) {
          some[n.mt[d]] = true;
        } else if (n.mt[d] < -1) {
          uses[-2 - n.mt[d]] = true;
        }
      }
    }
    i -= 1;
  }
  var sures: List<List<Int>> = [];
  for i in 0 .. nn {
    var got: List<Int> = [];
    if (need[i]) {
      for d in n.m0[i] .. n.m0[i + 1] {
        var mine = sures[n.ma[d]];
        if (n.mb[d] >= 0) {
          mine = join_sorted(mine, sures[n.mb[d]]);
        }
        if (n.mt[d] >= 0) {
          mine = join_sorted(mine, [n.mt[d]]);
        }
        if (d == n.m0[i]) {
          got = mine;
        } else {
          got = meet(got, mine);
        }
      }
    }
    sures.append(got);
  }
  res.sure = sures[end];
  var all = keys(some);
  list.sort(inout all);
  res.some = all;
  res.uses = keys(uses);
}

// Per link of `some` the first of them that joins the same words by the same type: the capital letters its name begins with.
private def by_type(t: Tables, some: List<Int>) -> Map<Int, Int> {
  let nn = len(t.kname);
  var out: Map<Int, Int> = [:];
  var first: Map<String, Int> = [:];
  for x in some {
    let b = bytes(t.kname[x % nn]);
    var k = 0;
    while (k < len(b) && (b[k] >= 65 && b[k] <= 90 || b[k] == 95)) {
      k += 1;
    }
    let key = str(x / nn) + slice(t.kname[x % nn], 0, k);
    if (!has(first, key)) {
      first[key] = x;
    }
    out[x] = unwrap_or(get(first, key), x);
  }
  return out;
}

// The most readings of a phrase that are given.
private const MOST_READINGS: Int = 64;

// The readings under a node whose linkages have the links `some`: the sets of links that are the shortest in all, each with
// every link of `some` that is one of its own but for the rest of the name.
private def readings_of(t: Tables, n: Nodes, end: Int, some: List<Int>) -> List<List<Int>> {
  let nn = len(t.kname);
  var need: List<Bool> = [];
  for i in 0 .. end + 1 {
    need.append(false);
  }
  need[end] = true;
  var i = end;
  while (i >= 0) {
    if (need[i]) {
      for d in n.m0[i] .. n.m0[i + 1] {
        need[n.ma[d]] = true;
        if (n.mb[d] >= 0) {
          need[n.mb[d]] = true;
        }
      }
    }
    i -= 1;
  }
  let one_of = by_type(t, some);
  // per node the least length of the links under it, and the sets that have it
  var least: List<Int> = [];
  var sets: List<List<List<Int>>> = [];
  for i in 0 .. end + 1 {
    var mine: List<List<Int>> = [];
    var short = FAR;
    if (need[i] && n.m0[i] == n.m0[i + 1]) {
      mine.append([]);
      short = 0;
    } else if (need[i]) {
      var long: List<Int> = [];
      for d in n.m0[i] .. n.m0[i + 1] {
        var k = least[n.ma[d]];
        if (n.mb[d] >= 0) {
          k += least[n.mb[d]];
        }
        if (n.mt[d] >= 0) {
          k += n.mt[d] / nn % 256 - n.mt[d] / nn / 256;
        }
        long.append(k);
        short = imin(short, k);
      }
      for d in n.m0[i] .. n.m0[i + 1] {
        if (long[d - n.m0[i]] > short) {
          continue;
        }
        var link: List<Int> = [];
        if (n.mt[d] >= 0) {
          link = [unwrap_or(get(one_of, n.mt[d]), 0)];
        }
        for a in sets[n.ma[d]] {
          let left = join_sorted(a, link);
          if (n.mb[d] < 0) {
            add_reading(left, inout mine);
          } else {
            for b in sets[n.mb[d]] {
              add_reading(join_sorted(left, b), inout mine);
            }
          }
        }
      }
    }
    least.append(short);
    sets.append(mine);
  }
  var out: List<List<Int>> = [];
  for one in sets[end] {
    var links: List<Int> = [];
    for x in some {
      if (holds(one, unwrap_or(get(one_of, x), x))) {
        links.append(x);
      }
    }
    out.append(links);
  }
  return out;
}

private def add_reading(links: List<Int>, inout to: List<List<Int>>) {
  if (len(to) < MOST_READINGS && !list.contains(to, links)) {
    to.append(links);
  }
}

private def meet(a: List<Int>, b: List<Int>) -> List<Int> {
  var out: List<Int> = [];
  var i = 0;
  var j = 0;
  while (i < len(a) && j < len(b)) {
    if (a[i] == b[j]) {
      out.append(a[i]);
      i += 1;
      j += 1;
    } else if (a[i] < b[j]) {
      i += 1;
    } else {
      j += 1;
    }
  }
  return out;
}

private def join_sorted(a: List<Int>, b: List<Int>) -> List<Int> {
  var out: List<Int> = [];
  var i = 0;
  var j = 0;
  while (i < len(a) || j < len(b)) {
    if (j >= len(b) || i < len(a) && a[i] < b[j]) {
      out.append(a[i]);
      i += 1;
    } else if (i >= len(a) || b[j] < a[i]) {
      out.append(b[j]);
      j += 1;
    } else {
      out.append(a[i]);
      i += 1;
      j += 1;
    }
  }
  return out;
}
)conforma";
const std::string& links_source() {
  static const std::string text = std::string(kLinks0) + kLinks1 + kLinks2;
  return text;
}

}  // namespace

const std::vector<LibraryModule>& library_modules() {
  static const std::vector<LibraryModule> modules = {
      {"std:list", kList},
      {"std:text", kText},
      {"std:map", kMap},
      {"std:num", kNum},
      {"std:time", kTime},
      {"std:hash", kHash},
      {"std:set", kSet},
      {"std:sign", kSign},
      {"std:deflate", kDeflate},
      {"std:json", kJson},
      {"std:grammar", kGrammar},
      {"std:links", links_source()},
  };
  return modules;
}

}  // namespace conforma
