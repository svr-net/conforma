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
// dictionary's costs say which readings are less usual, and its checks of a whole linkage (its
// knowledge file) say which are not English, or not the dictionary's language. What the links
// are, and so what kinds of relation a text holds, is the dictionary's.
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
// that join a pair tagged with the link they make, each part of a formula a point with edges to
// its parts, and the settings and the knowledge file's rules points with edges to what they
// name. The space is saved and loaded as any space is (`save_bytes`, `load_bytes`), so a program
// puts the dictionary in once. `links_reader(name)` reads the parser's tables back from the
// space alone, and `read_links(reader, text)` reads text with them. Reading is a function of the
// reader and the text: it may run in `par_collect`, and it reads the sentences of a text on
// every thread of the program. Nothing in the text is kept by the grammar or the reader.
//
// A sentence is read into every linkage of the least cost: none is put before another, and
// none is left out by a count. Where no linkage links every word, a linkage may leave words out:
// each set of words left out that holds no other such set is kept, with the linkages that leave
// it out, all at the least cost. A sentence whose linkages are too many to find within the
// reader's `work` is cut in two at the punctuation nearest its middle, and its parts are read
// the same way.
// The dictionary of the grammar `links_space` was given: a space of 16 dimensions whose
// entries are found by grade.
private import "std:list" as list;
private import "std:text" as txt;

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
// and whether every kept linkage has it (`sure`) or some do.
struct Link {
  left: Int,
  right: Int,
  label: String,
  head: Int,
  sure: Bool,
}

// A sentence, or a part of one, as read: where it is in the text, its words and the links of its
// kept linkages, the sets of words they leave out (each by the words' numbers; none when every
// word is linked), the cost they share, whether it was read (`false` when it took more work than
// the reader's `work`, or has more than 254 words, and has no punctuation to cut it at: its words
// are then those of the text, without walls, and it has no links), whether some kept linkage
// passes the dictionary's checks of a whole linkage, whether every one was checked (`false` when
// there were too many), and whether it is a whole sentence or a part of one.
struct Linkage {
  start: Int,
  end: Int,
  words: List<LinkedWord>,
  links: List<Link>,
  left_out: List<List<Int>>,
  cost: Float,
  read: Bool,
  passes: Bool,
  checked: Bool,
  whole: Bool,
}

// What `read_links` reads with: the grammar's name, the most work a sentence may take before it
// is cut (the regions of the search and the sets of words left out that it may hold), and the
// dictionary's tables read from the space, with the ways of each formula worked out for the
// words around it so far, kept for the sentences to come and shared by every thread.
struct LinkReader {
  name: String,
  work: Int,
  private tables: Tables,
  private store: Prep,
}

// The work a sentence may take, unless the reader says otherwise.
const LINKS_WORK: Int = 262144;

// Puts the dictionary of the grammar loaded under `name` into the space `LinkDictionary`, which
// holds no other: the number of entries it put in.
def links_space(name: String) -> Result<Int, String> with actor_io {
  if (grade(LinkDictionary, "=SETTINGS") != 0) {
    return Err("the space LinkDictionary holds a dictionary already: `renew(LinkDictionary)` empties it");
  }
  let d: Dict = try unpack(try links_dictionary(name));
  let b = build(d, name);
  return Ok(b.kinds + len(d.uppers) + b.words + b.ends + b.nodes + b.pairs + 1 + len(d.rules));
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
  return Ok(LinkReader(name, LINKS_WORK, tables_from_space(), prep()));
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

private def cuts_after(form: String) -> Bool {
  return form == "," || form == ";" || form == ":" || form == "--" || form == "—" || form == "–";
}

// A sentence read whole, or, where its linkages are too many to find, in two parts cut at the
// punctuation nearest its middle, each read the same way.
private def read_part(r: LinkReader, toks: List<LinkToken>, whole: Bool) -> List<Linkage> {
  let none: List<Linkage> = [];
  if (len(toks) == 0) {
    return none;
  }
  if (len(toks) <= MOST_WORDS) {
    let p = prepare_tokens(r.tables, r.store, r.name, toks);
    let f = read_sentence(p, r.name, r.work);
    if (f.read) {
      return [linkage_of(p, f, whole)];
    }
  }
  var cut = 0;
  let mid = len(toks) / 2;
  for k in 1 .. len(toks) {
    if (cuts_after(toks[k - 1].form)) {
      if (cut == 0 || abs(k - mid) < abs(cut - mid)) {
        cut = k;
      }
    }
  }
  if (cut == 0) {
    return [unread(toks, whole)];
  }
  let a = read_part(r, slice(toks, 0, cut), false);
  let b = read_part(r, slice(toks, cut, len(toks)), false);
  var out = a;
  for x in b {
    out.append(x);
  }
  return out;
}

// Which end of a link is the head, by the marks of its connectors: 1 the left word, -1 the right.
private def head_of(p: Prepared, ca: Int, cb: Int) -> Int {
  let a = p.connectors[ca].head;
  let b = p.connectors[cb].head;
  if (a == "h" || b == "d") {
    return 1;
  }
  if (a == "d" || b == "h") {
    return 0 - 1;
  }
  return 0;
}

private def linkage_of(p: Prepared, f: Found, whole: Bool) -> Linkage {
  var words: List<LinkedWord> = [];
  for i in 0 .. len(p.words) {
    let w = p.words[i];
    var used: List<Int> = [];
    if (i < len(f.uses)) {
      used = f.uses[i];
    }
    list.sort(inout used);
    var entries: List<String> = [];
    for e in used {
      entries.append(p.entries[e]);
    }
    words.append(LinkedWord(w.form, w.start, w.end, entries, w.guessed));
  }
  var sure: Map<Int, Bool> = [:];
  var ties: Map<Int, Bool> = [:];
  for t in f.sure {
    sure[t] = true;
    ties[t] = true;
  }
  for t in f.some {
    ties[t] = true;
  }
  var all = keys(ties);
  list.sort(inout all);
  var links: List<Link> = [];
  for t in all {
    let ca = tie_ca(t);
    let cb = tie_cb(t);
    links.append(Link(tie_a(t), tie_b(t), label(p, ca, cb), head_of(p, ca, cb), has(sure, t)));
  }
  return Linkage(p.start, p.end, words, links, f.outs, f.cost, true, f.passes, f.checked, whole);
}

private def unread(toks: List<LinkToken>, whole: Bool) -> Linkage {
  var words: List<LinkedWord> = [];
  for x in toks {
    words.append(LinkedWord(x.form, x.start, x.end, [], false));
  }
  let no_links: List<Link> = [];
  let no_outs: List<List<Int>> = [];
  return Linkage(toks[0].start, toks[len(toks) - 1].end, words, no_links, no_outs, 0.0, false, false, false, whole);
}

private struct DConnector {
  name: String,
  upper: Int,
  lower: String,
  head: String,
  limit: Int,
}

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

private struct DRule {
  trigger: String,
  connectors: List<Int>,
  pairs: List<Int>,
}

private struct Dict {
  uppers: List<String>,
  connectors: List<DConnector>,
  nodes: List<DNode>,
  entries: List<DEntry>,
  words: List<DWord>,
  classes: List<String>,
  left_wall: List<Int>,
  right_wall: List<Int>,
  unknown: List<Int>,
  joins: List<Int>,
  max_cost: Float,
  short_length: Int,
  empty_con: Int,
  empty_left: List<Bool>,
  common_entity: List<Bool>,
  entity: List<Bool>,
  quotes: List<String>,
  bullets: List<String>,
  rules: List<DRule>,
}

private const DIM: Int = 16;
private const RADIUS: Float = 0.3;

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

private def node_name(i: Int) -> String {
  return "f:" + str(i);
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

private struct Built {
  kinds: Int,
  words: Int,
  ends: Int,
  nodes: Int,
  pairs: Int,
  edges: Int,
}

// How many entries one call puts into the space: each call is answered well within the program's ask timeout (5
// seconds unless the program says otherwise) on a machine whose every thread is busy. A sphere costs more than a point.
private const CHUNK: Int = 1024;
private const CAP_CHUNK: Int = 128;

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

private def build(d: Dict, grammar: String) -> Built with actor_io {
  let words = word_list(d);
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
  // The points: words in their kinds, the ends of the connectors in their kinds of link, the nodes in places of their own.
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
  for i in 0 .. len(d.nodes) {
    pn.append(node_name(i));
    pv.append(about(place(groups + i / 64), i, 4));
    if (len(pn) >= CHUNK) {
      flush_points(inout pn, inout pv);
    }
  }
  flush_points(inout pn, inout pv);
  // The pairs: the right end of a connector and the left end of one it joins.
  var qn: List<String> = [];
  var qa: List<String> = [];
  var qb: List<String> = [];
  var qt: List<List<String>> = [];
  var pairs = 0;
  var j = 0;
  while (j < len(d.joins)) {
    let a = d.joins[j];
    let b = d.joins[j + 1];
    qn.append("j:" + d.connectors[a].name + "|" + d.connectors[b].name);
    qa.append(end_name(d, a, 1));
    qb.append(end_name(d, b, -1));
    qt.append([link_label(d, a, b)]);
    pairs += 1;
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
  // The edges: kinds to the formulas of their entries; nodes to their operands; connectors to their ends.
  var ef: List<String> = [];
  var et: List<String> = [];
  var eg: List<String> = [];
  var edges = 0;
  for k in 0 .. kinds {
    let w = words[first[k]];
    for e in w.entries {
      ef.append("k:" + str(k));
      et.append(node_name(d.entries[e].root));
      eg.append(suffix(w.form, d.entries[e].name));
    }
    if (len(ef) >= CHUNK) {
      edges += len(ef);
      flush_edges(inout ef, inout et, inout eg);
    }
  }
  for i in 0 .. len(d.nodes) {
    let n = d.nodes[i];
    if (n.kind == 0) {
      ef.append(node_name(i));
      et.append(end_name(d, n.con, n.dir));
      if (n.multi) {
        eg.append("@");
      } else {
        eg.append("1");
      }
      tag(LinkDictionary, node_name(i), "con");
    } else {
      for x in n.kids {
        ef.append(node_name(i));
        et.append(node_name(x));
        eg.append("kid");
      }
      if (n.kind == 1) {
        tag(LinkDictionary, node_name(i), "and");
      } else {
        tag(LinkDictionary, node_name(i), "or");
      }
    }
    if (n.cost != 0.0) {
      tag(LinkDictionary, node_name(i), "cost:" + str(n.cost));
    }
    if (len(ef) >= CHUNK) {
      edges += len(ef);
      flush_edges(inout ef, inout et, inout eg);
    }
  }
  edges += len(ef);
  flush_edges(inout ef, inout et, inout eg);
  // What the dictionary says of itself: a point of its own, with its settings as tags and edges to every kind of word,
  // every kind of link and every rule.
  insert_all(LinkDictionary, ["=SETTINGS"], [place(groups + len(d.nodes) / 64 + 1)]);
  tag(LinkDictionary, "=SETTINGS", "grammar:" + grammar);
  tag(LinkDictionary, "=SETTINGS", "short:" + str(d.short_length));
  tag(LinkDictionary, "=SETTINGS", "max_cost:" + str(d.max_cost));
  if (d.empty_con >= 0) {
    tag(LinkDictionary, "=SETTINGS", "empty:" + d.connectors[d.empty_con].name);
  }
  for q in d.quotes {
    tag(LinkDictionary, "=SETTINGS", "quote:" + q);
  }
  for q in d.bullets {
    tag(LinkDictionary, "=SETTINGS", "bullet:" + q);
  }
  for c in 0 .. len(d.connectors) {
    var r = d.connectors[c].limit;
    if (r < 0) {
      r = 255;
    }
    tag(LinkDictionary, end_name(d, c, 1), "reach:" + str(r));
  }
  for k in 0 .. kinds {
    ef.append("=SETTINGS");
    et.append("k:" + str(k));
    eg.append("kind");
  }
  for u in 0 .. len(d.uppers) {
    ef.append("=SETTINGS");
    et.append("u:" + d.uppers[u]);
    eg.append("link kind");
  }
  // The rules: a point each, tagged with its trigger, with edges to the connectors it names and to the links it needs.
  var joined: Map<String, Bool> = [:];
  var jj = 0;
  while (jj < len(d.joins)) {
    joined["j:" + d.connectors[d.joins[jj]].name + "|" + d.connectors[d.joins[jj + 1]].name] = true;
    jj += 2;
  }
  var rn: List<String> = [];
  var rv: List<Vec> = [];
  for r in 0 .. len(d.rules) {
    rn.append("q:" + str(r));
    rv.append(about(place(groups + len(d.nodes) / 64 + 2), r, 5));
  }
  if (len(rn) > 0) {
    insert_all(LinkDictionary, rn, rv);
  }
  for r in 0 .. len(d.rules) {
    let q = "q:" + str(r);
    tag(LinkDictionary, q, "trigger:" + d.rules[r].trigger);
    ef.append("=SETTINGS");
    et.append(q);
    eg.append("rule");
    for c in d.rules[r].connectors {
      ef.append(q);
      et.append(end_name(d, c, 1));
      eg.append("trigger");
    }
    var i = 0;
    while (i < len(d.rules[r].pairs)) {
      let pn2 = "j:" + d.connectors[d.rules[r].pairs[i]].name + "|" + d.connectors[d.rules[r].pairs[i + 1]].name;
      // A pair the rule names that no two connectors make is a link no linkage has.
      if (has(joined, pn2)) {
        ef.append(q);
        et.append(pn2);
        eg.append("needs");
      }
      i += 2;
    }
  }
  edges += len(ef);
  flush_edges(inout ef, inout et, inout eg);
  return Built(kinds, len(words), 2 * len(d.connectors), len(d.nodes), pairs, edges);
}

private struct Tables {
  uppers: List<String>,
  cname: List<String>,
  cupper: List<Int>,
  clower: List<String>,
  chead: List<String>,
  creach: List<Int>,
  nc: Int,
  stride: Int,
  mbits: List<U64>,
  labels: Map<Int, String>,
  nkind: List<Int>,
  ndir: List<Int>,
  nmulti: List<Bool>,
  ncost: List<Float>,
  ncon: List<Int>,
  nk0: List<Int>,
  nkids: List<Int>,
  word_kind: Map<String, Int>,
  ksuf: List<List<String>>,
  kroot: List<List<Int>>,
  rcommon: List<Bool>,
  rentity: List<Bool>,
  rempty: List<Bool>,
  rkeys: Map<Int, List<Int>>,
  max_cost: Float,
  short_length: Int,
  empty_con: Int,
  quotes: List<String>,
  bullets: List<String>,
  rtrigger: List<String>,
  rcons: List<List<Int>>,
  rpairs: List<List<Int>>,
  left_wall: Int,
  right_wall: Int,
  unknown: Int,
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

private def is_lower_byte(b: U8) -> Bool {
  return b >= 97 && b <= 122;
}

private def is_upper_byte(b: U8) -> Bool {
  return b >= 65 && b <= 90;
}

private def joins(t: Tables, a: Int, b: Int) -> Bool {
  return t.mbits[a * t.stride + b / 64] >> u64(b % 64) & u64(1) != u64(0);
}

// Whether a formula holds a connector of the name `name` (any side), or the connector `con` on the left.
private def holds_name(t: Tables, root: Int, name: String) -> Bool {
  var stack: List<Int> = [root];
  var seen: Map<Int, Bool> = [:];
  while (len(stack) > 0) {
    let id = stack.pop();
    if (has(seen, id)) {
      continue;
    }
    seen[id] = true;
    if (t.nkind[id] == 0) {
      if (t.cname[t.ncon[id]] == name) {
        return true;
      }
    } else {
      for k in t.nk0[id] .. t.nk0[id + 1] {
        stack.append(t.nkids[k]);
      }
    }
  }
  return false;
}

private def holds_left(t: Tables, root: Int, con: Int) -> Bool {
  var stack: List<Int> = [root];
  var seen: Map<Int, Bool> = [:];
  while (len(stack) > 0) {
    let id = stack.pop();
    if (has(seen, id)) {
      continue;
    }
    seen[id] = true;
    if (t.nkind[id] == 0) {
      if (t.ncon[id] == con && t.ndir[id] < 0) {
        return true;
      }
    } else {
      for k in t.nk0[id] .. t.nk0[id + 1] {
        stack.append(t.nkids[k]);
      }
    }
  }
  return false;
}

private def keys_of(t: Tables, root: Int) -> List<Int> {
  var stack: List<Int> = [root];
  var seen: Map<Int, Bool> = [:];
  var keys: Map<Int, Bool> = [:];
  while (len(stack) > 0) {
    let id = stack.pop();
    if (has(seen, id)) {
      continue;
    }
    seen[id] = true;
    if (t.nkind[id] == 0) {
      var k = t.ncon[id] * 2;
      if (t.ndir[id] > 0) {
        k += 1;
      }
      keys[k] = true;
    } else {
      for k in t.nk0[id] .. t.nk0[id + 1] {
        stack.append(t.nkids[k]);
      }
    }
  }
  var out = keys(keys);
  list.sort(inout out);
  return out;
}

private def node_of(name: String) -> Int {
  return unwrap_or(txt.parse_int(after(name, "f:")), -1);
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
  // The kinds of link and their connectors: each connector is the right end inside the sphere of its kind of link.
  var uppers: List<String> = [];
  var cname: List<String> = [];
  var cupper: List<Int> = [];
  var clower: List<String> = [];
  var chead: List<String> = [];
  var creach: List<Int> = [];
  var cid: Map<String, Int> = [:];
  var pairs: List<String> = [];
  for u in edges_out(LinkDictionary, "=SETTINGS", "link kind") {
    let ui = len(uppers);
    uppers.append(after(u, "u:"));
    for h in under(LinkDictionary, u) {
      if (txt.starts_with(h.name, "r:")) {
        let name = after(h.name, "r:");
        cid[name] = len(cname);
        cname.append(name);
        cupper.append(ui);
        // The connector's name is its head mark (h or d, when it has one), its upper part, then its subscript.
        let b = bytes(name);
        let ub = bytes(uppers[ui]);
        var head = "";
        var at = 0;
        if (len(b) > len(ub) && is_lower_byte(b[0]) && slice(b, 1, 1 + len(ub)) == ub) {
          head = text([b[0]]);
          at = 1;
        }
        clower.append(text(slice(b, at + len(ub), len(b))));
        chead.append(head);
        creach.append(unwrap_or(txt.parse_int(tag_value(tags(LinkDictionary, h.name), "reach:")), 16));
      } else if (txt.starts_with(h.name, "j:")) {
        pairs.append(h.name);
      }
    }
  }
  let nc = len(cname);
  let stride = (nc + 63) / 64;
  var mbits: List<U64> = [];
  for i in 0 .. nc * stride {
    mbits.append(u64(0));
  }
  var labels: Map<Int, String> = [:];
  for p in pairs {
    let two = ends(LinkDictionary, p);
    let a = cid[after(two[0], "r:")];
    let b = cid[after(two[1], "l:")];
    mbits[a * stride + b / 64] = mbits[a * stride + b / 64] | u64(1) << u64(b % 64);
    labels[a * nc + b] = tags(LinkDictionary, p)[0];
  }
  // The kinds of word: the words inside each sphere, and the formulas of its entries by its edges.
  var word_kind: Map<String, Int> = [:];
  var ksuf: List<List<String>> = [];
  var kroot: List<List<Int>> = [];
  var roots: List<Int> = [];
  for k in edges_out(LinkDictionary, "=SETTINGS", "kind") {
    let ki = len(ksuf);
    for h in under(LinkDictionary, k) {
      if (txt.starts_with(h.name, "w:")) {
        word_kind[after(h.name, "w:")] = ki;
      }
    }
    var sufs: List<String> = [];
    var rs: List<Int> = [];
    for e in edges_of(LinkDictionary, k) {
      if (e[0] == k) {
        sufs.append(e[1]);
        rs.append(node_of(e[2]));
        roots.append(node_of(e[2]));
      }
    }
    ksuf.append(sufs);
    kroot.append(rs);
  }
  // The rules.
  var rtrigger: List<String> = [];
  var rcons: List<List<Int>> = [];
  var rpairs: List<List<Int>> = [];
  for q in edges_out(LinkDictionary, "=SETTINGS", "rule") {
    rtrigger.append(tag_value(tags(LinkDictionary, q), "trigger:"));
    var cs: List<Int> = [];
    for x in edges_out(LinkDictionary, q, "trigger") {
      cs.append(cid[after(x, "r:")]);
    }
    rcons.append(cs);
    var ps: List<Int> = [];
    for p in edges_out(LinkDictionary, q, "needs") {
      let two = ends(LinkDictionary, p);
      ps.append(cid[after(two[0], "r:")]);
      ps.append(cid[after(two[1], "l:")]);
    }
    rpairs.append(ps);
  }
  // The formulas: every node reached from a root, by its tags and edges.
  var kind_of: Map<Int, Int> = [:];
  var dir_of: Map<Int, Int> = [:];
  var multi_of: Map<Int, Bool> = [:];
  var cost_of: Map<Int, Float> = [:];
  var con_of: Map<Int, Int> = [:];
  var kids_of: Map<Int, List<Int>> = [:];
  var most = 0;
  var stack = roots;
  while (len(stack) > 0) {
    let id = stack.pop();
    if (has(kind_of, id)) {
      continue;
    }
    if (id > most) {
      most = id;
    }
    let name = node_name(id);
    let ts = tags(LinkDictionary, name);
    cost_of[id] = cost_tag(ts);
    if (list.contains(ts, "con")) {
      kind_of[id] = 0;
      var to = edges_out(LinkDictionary, name, "1");
      multi_of[id] = false;
      if (len(to) == 0) {
        to = edges_out(LinkDictionary, name, "@");
        multi_of[id] = true;
      }
      if (txt.starts_with(to[0], "r:")) {
        dir_of[id] = 1;
        con_of[id] = cid[after(to[0], "r:")];
      } else {
        dir_of[id] = 0 - 1;
        con_of[id] = cid[after(to[0], "l:")];
      }
    } else {
      if (list.contains(ts, "and")) {
        kind_of[id] = 1;
      } else {
        kind_of[id] = 2;
      }
      var ks: List<Int> = [];
      for x in edges_out(LinkDictionary, name, "kid") {
        let kid = node_of(x);
        ks.append(kid);
        stack.append(kid);
      }
      kids_of[id] = ks;
    }
  }
  var nkind: List<Int> = [];
  var ndir: List<Int> = [];
  var nmulti: List<Bool> = [];
  var ncost: List<Float> = [];
  var ncon: List<Int> = [];
  var nk0: List<Int> = [];
  var nkids: List<Int> = [];
  for id in 0 .. most + 1 {
    nk0.append(len(nkids));
    if (has(kind_of, id)) {
      nkind.append(kind_of[id]);
      ncost.append(cost_of[id]);
      if (kind_of[id] == 0) {
        ndir.append(dir_of[id]);
        nmulti.append(multi_of[id]);
        ncon.append(con_of[id]);
      } else {
        ndir.append(0);
        nmulti.append(false);
        ncon.append(0 - 1);
        for x in kids_of[id] {
          nkids.append(x);
        }
      }
    } else {
      nkind.append(1);
      ncost.append(0.0);
      ndir.append(0);
      nmulti.append(false);
      ncon.append(0 - 1);
    }
  }
  nk0.append(len(nkids));
  var empty_con = 0 - 1;
  let en = tag_value(st, "empty:");
  if (en != "") {
    empty_con = cid[en];
  }
  var t = Tables(uppers, cname, cupper, clower, chead, creach, nc, stride, mbits, labels, nkind, ndir, nmulti, ncost, ncon, nk0, nkids, word_kind, ksuf, kroot, [], [], [], [:], unwrap_or(parse_float(tag_value(st, "max_cost:")), 10.0), unwrap_or(txt.parse_int(tag_value(st, "short:")), 16), empty_con, quotes, bullets, rtrigger, rcons, rpairs, 0, 0, 0);
  var rcommon: List<Bool> = [];
  var rentity: List<Bool> = [];
  var rempty: List<Bool> = [];
  for id in 0 .. most + 1 {
    rcommon.append(false);
    rentity.append(false);
    rempty.append(false);
  }
  var rkeys: Map<Int, List<Int>> = [:];
  for r in roots {
    if (!has(rkeys, r)) {
      rcommon[r] = holds_name(t, r, "XXXGIVEN");
      rentity[r] = holds_name(t, r, "XXXENTITY");
      if (empty_con >= 0) {
        rempty[r] = holds_left(t, r, empty_con);
      }
      rkeys[r] = keys_of(t, r);
    }
  }
  t.rcommon = rcommon;
  t.rentity = rentity;
  t.rempty = rempty;
  t.rkeys = rkeys;
  t.left_wall = unwrap_or(get(word_kind, "=LEFT-WALL"), 0 - 1);
  t.right_wall = unwrap_or(get(word_kind, "=RIGHT-WALL"), 0 - 1);
  t.unknown = unwrap_or(get(word_kind, "=UNKNOWN"), 0 - 1);
  return t;
}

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

private struct PConnector {
  upper: String,
  lower: String,
  head: String,
}

private struct PList {
  con: Int,
  next: Int,
  multi: Bool,
  reach: Int,
  nearest: Int,
}

private struct PDisjunct {
  word: Int,
  entry: Int,
  left: Int,
  right: Int,
  cost: Float,
}

private struct Prepared {
  start: Int,
  end: Int,
  words: List<PWord>,
  connectors: List<PConnector>,
  lists: List<PList>,
  disjuncts: List<PDisjunct>,
  entries: List<String>,
  fits: Bool,
}

private const INF: Float = 1.0e30;
private const SAME: Float = 0.001;

private def fmin(a: Float, b: Float) -> Float {
  if (a < b) {
    return a;
  }
  return b;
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

// The sentence as flat lists.
private struct S {
  n: Int,
  lcon: List<Int>,
  lnext: List<Int>,
  lmulti: List<Bool>,
  lreach: List<Int>,
  lnear: List<Int>,
  lup: List<Int>,
  nc: Int,
  join: List<Bool>,
  dw: List<Int>,
  de: List<Int>,
  dl: List<Int>,
  dr: List<Int>,
  dc: List<Float>,
  nu: Int,
  bl0: List<Int>,
  bl: List<Int>,
  br0: List<Int>,
  br: List<Int>,
  st0: List<Int>,
  st: List<Int>,
}

// Whether two connectors join: the same upper part, subscripts that agree letter by letter (`*` agrees with any), and
// not both heads nor both dependents.
private def agree(a: PConnector, b: PConnector) -> Bool {
  if (a.head != "" && b.head != "" && a.head == b.head) {
    return false;
  }
  if (a.upper != b.upper) {
    return false;
  }
  let x = bytes(a.lower);
  let y = bytes(b.lower);
  var i = 0;
  while (i < len(x) && i < len(y)) {
    if (x[i] != 42 && y[i] != 42 && x[i] != y[i]) {
      return false;
    }
    i += 1;
  }
  return true;
}

// Numbers smallest first: a merge sort between two lists, with no call per comparison.
private def sort_ints(xs: List<Int>) -> List<Int> {
  let n = len(xs);
  var a = xs;
  var b = xs;
  var width = 1;
  var into_b = true;
  while (width < n) {
    var i = 0;
    while (i < n) {
      let mid = imin(i + width, n);
      let hi = imin(i + 2 * width, n);
      var p = i;
      var q = mid;
      var k = i;
      if (into_b) {
        while (p < mid && q < hi) {
          if (a[q] < a[p]) {
            b[k] = a[q];
            q += 1;
          } else {
            b[k] = a[p];
            p += 1;
          }
          k += 1;
        }
        while (p < mid) {
          b[k] = a[p];
          p += 1;
          k += 1;
        }
        while (q < hi) {
          b[k] = a[q];
          q += 1;
          k += 1;
        }
      } else {
        while (p < mid && q < hi) {
          if (b[q] < b[p]) {
            a[k] = b[q];
            q += 1;
          } else {
            a[k] = b[p];
            p += 1;
          }
          k += 1;
        }
        while (p < mid) {
          a[k] = b[p];
          p += 1;
          k += 1;
        }
        while (q < hi) {
          a[k] = b[q];
          q += 1;
          k += 1;
        }
      }
      i += 2 * width;
    }
    into_b = !into_b;
    width *= 2;
  }
  if (into_b) {
    return a;
  }
  return b;
}

// Groups `ids` by word and upper part: `starts[w * nu + u] .. starts[w * nu + u + 1]` in the list it gives.
private def grouped(n: Int, nu: Int, words: List<Int>, uppers: List<Int>, ids: List<Int>, inout starts: List<Int>) -> List<Int> {
  var counts: List<Int> = [];
  for i in 0 .. n * nu + 1 {
    counts.append(0);
  }
  for i in 0 .. len(ids) {
    counts[words[i] * nu + uppers[i] + 1] += 1;
  }
  for i in 1 .. n * nu + 1 {
    counts[i] += counts[i - 1];
  }
  starts = counts;
  var at = counts;
  var out: List<Int> = [];
  for i in 0 .. len(ids) {
    out.append(0);
  }
  for i in 0 .. len(ids) {
    let slot = words[i] * nu + uppers[i];
    out[at[slot]] = ids[i];
    at[slot] += 1;
  }
  return out;
}

// A group's ways in the order of one of their lists, so the ways that share it are together: the groups keep their
// places, as (word, upper part, list, way) sorts.
private def by_list(ids: List<Int>, dw: List<Int>, lists: List<Int>, lup: List<Int>, nu: Int, left: Bool) -> List<Int> {
  var keys: List<Int> = [];
  for d in ids {
    keys.append(((dw[d] * nu + lup[lists[d]]) * 1048576 + lists[d]) * 1048576 + d);
  }
  let sorted = sort_ints(keys);
  var out: List<Int> = [];
  for k in sorted {
    out.append(k % 1048576);
  }
  return out;
}

private def sentence_of(p: Prepared) -> S {
  var ups: Map<String, Int> = [:];
  var cup: List<Int> = [];
  for c in p.connectors {
    if (!has(ups, c.upper)) {
      ups[c.upper] = len(ups);
    }
    cup.append(ups[c.upper]);
  }
  let nu = imax(1, len(ups));
  let nc = len(p.connectors);
  var join: List<Bool> = [];
  for i in 0 .. nc * nc {
    join.append(false);
  }
  for a in 0 .. nc {
    for b in 0 .. nc {
      if (cup[a] == cup[b] && agree(p.connectors[a], p.connectors[b])) {
        join[a * nc + b] = true;
      }
    }
  }
  var lcon: List<Int> = [];
  var lnext: List<Int> = [];
  var lmulti: List<Bool> = [];
  var lreach: List<Int> = [];
  var lnear: List<Int> = [];
  var lup: List<Int> = [];
  for l in p.lists {
    lcon.append(l.con);
    lnext.append(l.next);
    lmulti.append(l.multi);
    lreach.append(l.reach);
    lnear.append(l.nearest);
    if (l.con < len(cup)) {
      lup.append(cup[l.con]);
    } else {
      // the empty list, of a sentence none of whose ways is left
      lup.append(0);
    }
  }
  var dw: List<Int> = [];
  var de: List<Int> = [];
  var dl: List<Int> = [];
  var dr: List<Int> = [];
  var dc: List<Float> = [];
  var lw: List<Int> = [];
  var lu: List<Int> = [];
  var li: List<Int> = [];
  var rw: List<Int> = [];
  var ru: List<Int> = [];
  var ri: List<Int> = [];
  var sw: List<Int> = [];
  var sz: List<Int> = [];
  var si: List<Int> = [];
  for i in 0 .. len(p.disjuncts) {
    let d = p.disjuncts[i];
    dw.append(d.word);
    de.append(d.entry);
    dl.append(d.left);
    dr.append(d.right);
    dc.append(d.cost);
    if (d.left != 0) {
      lw.append(d.word);
      lu.append(lup[d.left]);
      li.append(i);
    } else {
      sw.append(d.word);
      sz.append(0);
      si.append(i);
    }
    if (d.right != 0) {
      rw.append(d.word);
      ru.append(lup[d.right]);
      ri.append(i);
    }
  }
  let n = len(p.words);
  var bl0: List<Int> = [];
  let bl_any = grouped(n, nu, lw, lu, li, inout bl0);
  let bl = by_list(bl_any, dw, dl, lup, nu, true);
  var br0: List<Int> = [];
  let br_any = grouped(n, nu, rw, ru, ri, inout br0);
  let br = by_list(br_any, dw, dr, lup, nu, false);
  var st0: List<Int> = [];
  let st = grouped(n, 1, sw, sz, si, inout st0);
  return S(n, lcon, lnext, lmulti, lreach, lnear, lup, nc, join, dw, de, dl, dr, dc, nu, bl0, bl, br0, br, st0, st);
}

// The most words a sentence read has: a region keeps a word's place in 8 bits, and a set of words left out is 256 bits.
private const MOST_WORDS: Int = 254;

// A region as one number: words below 256, lists below 2^20.
private def key(l: Int, r: Int, le: Int, re: Int) -> Int {
  return ((l * 256 + r) * 1048576 + le) * 1048576 + re;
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

// Words left out, as bits.
private def bset(b: Array<U64, 4>, i: Int) -> Array<U64, 4> {
  var o = b;
  o[i >> 6] = o[i >> 6] | u64(1) << u64(i & 63);
  return o;
}

private def bhas(b: Array<U64, 4>, i: Int) -> Bool {
  return b[i >> 6] >> u64(i & 63) & u64(1) != u64(0);
}

private def bor(a: Array<U64, 4>, b: Array<U64, 4>) -> Array<U64, 4> {
  var o = a;
  for k in 0 .. 4 {
    o[k] = a[k] | b[k];
  }
  return o;
}

private def bwithin(a: Array<U64, 4>, b: Array<U64, 4>) -> Bool {
  for k in 0 .. 4 {
    if (a[k] & ~b[k] != u64(0)) {
      return false;
    }
  }
  return true;
}

private def bsame(a: Array<U64, 4>, b: Array<U64, 4>) -> Bool {
  return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

private def bempty(a: Array<U64, 4>) -> Bool {
  return a[0] | a[1] | a[2] | a[3] == u64(0);
}

private const NONE_BITS: Array<U64, 4> = [0; 4];

// The words of `b` from `a` to `c`, both excluded.
private def between(b: Array<U64, 4>, a: Int, c: Int) -> Array<U64, 4> {
  var o = NONE_BITS;
  for i in a + 1 .. c {
    if (bhas(b, i)) {
      o = bset(o, i);
    }
  }
  return o;
}

// What the search keeps: the least cost of each region read with every word linked, and the readings of each region
// that may leave words out (every set left out that holds no other, each at its least cost), in one pool.
private struct Search {
  gaps: Bool,
  least: Table,
  costs: List<Float>,
  reads: Table,
  rstart: List<Int>,
  rcount: List<Int>,
  pbits: List<Array<U64, 4>>,
  pcost: List<Float>,
  work: Int,
  used: Int,
  over: Bool,
}

private def search(work: Int) -> Search {
  return Search(false, table(12), [], table(12), [], [], [], [], work, 0, false);
}

// Adds a reading to an antichain of sets left out.
private def add_reading(inout xb: List<Array<U64, 4>>, inout xc: List<Float>, b: Array<U64, 4>, c: Float) {
  for i in 0 .. len(xb) {
    if (bsame(xb[i], b)) {
      if (c < xc[i]) {
        xc[i] = c;
      }
      return;
    }
    if (bwithin(xb[i], b)) {
      return;
    }
  }
  var k = 0;
  for i in 0 .. len(xb) {
    if (!bwithin(b, xb[i])) {
      xb[k] = xb[i];
      xc[k] = xc[i];
      k += 1;
    }
  }
  while (len(xb) > k) {
    xb.pop();
    xc.pop();
  }
  xb.append(b);
  xc.append(c);
}

// Whether the right connector list `cr` of the word at `w` links to the left list `re` of `r`.
private def links_right(s: S, w: Int, r: Int, cr: Int, re: Int) -> Bool {
  return re != 0 && cr != 0 && s.lnear[cr] <= r && s.lnear[re] >= w && r - w <= s.lreach[cr] && r - w <= s.lreach[re] && s.join[s.lcon[cr] * s.nc + s.lcon[re]];
}

// The least cost of linking a region with every word between its ends linked; INF when it cannot be.
private def least(s: S, inout q: Search, l: Int, r: Int, le: Int, re: Int) -> Float {
  if (r == l + 1) {
    if (le == 0 && re == 0) {
      return 0.0;
    }
    return INF;
  }
  if (le == 0 && re == 0 || q.over) {
    return INF;
  }
  let k = key(l, r, le, re);
  let at = slot(q.least, k);
  if (q.least.keys[at] == k) {
    return q.costs[q.least.vals[at]];
  }
  var best = INF;
  if (le != 0) {
    let far = imin(r - 1, l + s.lreach[le]);
    let ca = s.lcon[le];
    let ne = s.lnext[le];
    let me = s.lmulti[le];
    var w = imax(l + 1, s.lnear[le]);
    while (w <= far) {
      let g = w * s.nu + s.lup[le];
      var last_b = 0 - 1;
      var lc = INF;
      for i in s.bl0[g] .. s.bl0[g + 1] {
        let d = s.bl[i];
        let b = s.dl[d];
        if (b != last_b) {
          last_b = b;
          lc = INF;
          if (s.lnear[b] >= l && w - l <= s.lreach[b] && s.join[ca * s.nc + s.lcon[b]]) {
            let nb = s.lnext[b];
            lc = least(s, inout q, l, w, ne, nb);
            if (me) {
              let got1 = least(s, inout q, l, w, le, nb);
              lc = fmin(lc, got1);
            }
            if (s.lmulti[b]) {
              let got2 = least(s, inout q, l, w, ne, b);
              lc = fmin(lc, got2);
            }
            if (me && s.lmulti[b]) {
              let got3 = least(s, inout q, l, w, le, b);
              lc = fmin(lc, got3);
            }
          }
        }
        if (lc < INF) {
          let cr = s.dr[d];
          var rc = least(s, inout q, w, r, cr, re);
          if (links_right(s, w, r, cr, re)) {
            let got4 = least(s, inout q, w, r, s.lnext[cr], s.lnext[re]);
            rc = fmin(rc, got4);
            if (s.lmulti[cr]) {
              let got5 = least(s, inout q, w, r, cr, s.lnext[re]);
              rc = fmin(rc, got5);
            }
            if (s.lmulti[re]) {
              let got6 = least(s, inout q, w, r, s.lnext[cr], re);
              rc = fmin(rc, got6);
            }
            if (s.lmulti[cr] && s.lmulti[re]) {
              let got7 = least(s, inout q, w, r, cr, re);
              rc = fmin(rc, got7);
            }
          }
          if (rc < INF) {
            best = fmin(best, s.dc[d] + lc + rc);
          }
        }
      }
      w += 1;
    }
  } else {
    let far = imin(r - 1, s.lnear[re]);
    let ce = s.lcon[re];
    var w = imax(l + 1, r - s.lreach[re]);
    while (w <= far) {
      let g = w * s.nu + s.lup[re];
      // The ways that share a right list are together: what is right of the word is found once for them.
      var last_cr = 0 - 1;
      var fits = false;
      var known = false;
      var rc = INF;
      for i in s.br0[g] .. s.br0[g + 1] {
        let d = s.br[i];
        let cr = s.dr[d];
        if (cr != last_cr) {
          last_cr = cr;
          fits = s.lnear[cr] <= r && r - w <= s.lreach[cr] && s.join[s.lcon[cr] * s.nc + ce];
          known = false;
        }
        if (fits) {
          let lc = least(s, inout q, l, w, 0, s.dl[d]);
          if (lc < INF) {
            if (!known) {
              known = true;
              rc = least(s, inout q, w, r, s.lnext[cr], s.lnext[re]);
              if (s.lmulti[cr]) {
                let got8 = least(s, inout q, w, r, cr, s.lnext[re]);
                rc = fmin(rc, got8);
              }
              if (s.lmulti[re]) {
                let got9 = least(s, inout q, w, r, s.lnext[cr], re);
                rc = fmin(rc, got9);
              }
              if (s.lmulti[cr] && s.lmulti[re]) {
                let got10 = least(s, inout q, w, r, cr, re);
                rc = fmin(rc, got10);
              }
            }
            if (rc < INF) {
              best = fmin(best, s.dc[d] + lc + rc);
            }
          }
        }
      }
      w += 1;
    }
  }
  if (q.least.size >= q.work) {
    q.over = true;
    return INF;
  }
  q.costs.append(best);
  let slot_at = len(q.costs) - 1;
  put(inout q.least, k, slot_at);
  return best;
}

// The readings of a region that may leave words out: its slot in the pool (`rstart`, `rcount`).
private def reads(s: S, inout q: Search, l: Int, r: Int, le: Int, re: Int) -> Int {
  let k = key(l, r, le, re);
  let at = slot(q.reads, k);
  if (q.reads.keys[at] == k) {
    return q.reads.vals[at];
  }
  var fb: List<Array<U64, 4>> = [];
  var fc: List<Float> = [];
  if (q.over) {
    // nothing: the search stopped
  } else if (r == l + 1) {
    if (le == 0 && re == 0) {
      fb.append(NONE_BITS);
      fc.append(0.0);
    }
  } else if (le == 0 && re == 0) {
    var b = NONE_BITS;
    for i in l + 1 .. r {
      b = bset(b, i);
    }
    fb.append(b);
    fc.append(0.0);
  } else if (le != 0) {
    let far = imin(r - 1, l + s.lreach[le]);
    let ca = s.lcon[le];
    let ne = s.lnext[le];
    let me = s.lmulti[le];
    var w = imax(l + 1, s.lnear[le]);
    while (w <= far) {
      let g = w * s.nu + s.lup[le];
      // The ways that share a left list are together: what is left of the word is found once for them.
      var last_b = 0 - 1;
      var ab: List<Array<U64, 4>> = [];
      var ac: List<Float> = [];
      for i in s.bl0[g] .. s.bl0[g + 1] {
        let d = s.bl[i];
        let b = s.dl[d];
        if (b != last_b) {
          last_b = b;
          ab = [];
          ac = [];
          if (s.lnear[b] >= l && w - l <= s.lreach[b] && s.join[ca * s.nc + s.lcon[b]]) {
            let nb = s.lnext[b];
            gather(s, inout q, l, w, ne, nb, inout ab, inout ac);
            if (me) {
              gather(s, inout q, l, w, le, nb, inout ab, inout ac);
            }
            if (s.lmulti[b]) {
              gather(s, inout q, l, w, ne, b, inout ab, inout ac);
            }
            if (me && s.lmulti[b]) {
              gather(s, inout q, l, w, le, b, inout ab, inout ac);
            }
          }
        }
        if (len(ab) > 0) {
          let cr = s.dr[d];
          var bb: List<Array<U64, 4>> = [];
          var bc: List<Float> = [];
          gather(s, inout q, w, r, cr, re, inout bb, inout bc);
          if (links_right(s, w, r, cr, re)) {
            gather_pairs(s, inout q, w, r, cr, re, inout bb, inout bc);
          }
          for x in 0 .. len(ab) {
            for y in 0 .. len(bb) {
              add_reading(inout fb, inout fc, bor(ab[x], bb[y]), s.dc[d] + ac[x] + bc[y]);
            }
          }
        }
      }
      w += 1;
    }
  } else {
    let far = imin(r - 1, s.lnear[re]);
    let ce = s.lcon[re];
    var w = imax(l + 1, r - s.lreach[re]);
    while (w <= far) {
      let g = w * s.nu + s.lup[re];
      // The ways that share a right list are together: what is right of the word is found once for them.
      var last_cr = 0 - 1;
      var fits = false;
      var known = false;
      var bb: List<Array<U64, 4>> = [];
      var bc: List<Float> = [];
      for i in s.br0[g] .. s.br0[g + 1] {
        let d = s.br[i];
        let cr = s.dr[d];
        if (cr != last_cr) {
          last_cr = cr;
          fits = s.lnear[cr] <= r && r - w <= s.lreach[cr] && s.join[s.lcon[cr] * s.nc + ce];
          known = false;
        }
        if (fits) {
          var ab: List<Array<U64, 4>> = [];
          var ac: List<Float> = [];
          gather(s, inout q, l, w, 0, s.dl[d], inout ab, inout ac);
          if (len(ab) > 0) {
            if (!known) {
              known = true;
              bb = [];
              bc = [];
              gather_pairs(s, inout q, w, r, cr, re, inout bb, inout bc);
            }
            for x in 0 .. len(ab) {
              for y in 0 .. len(bb) {
                add_reading(inout fb, inout fc, bor(ab[x], bb[y]), s.dc[d] + ac[x] + bc[y]);
              }
            }
          }
        }
      }
      w += 1;
    }
  }
  q.used += len(fb) + 1;
  if (q.used >= q.work) {
    q.over = true;
  }
  let at2 = len(q.rstart);
  q.rstart.append(len(q.pbits));
  q.rcount.append(len(fb));
  for i in 0 .. len(fb) {
    q.pbits.append(fb[i]);
    q.pcost.append(fc[i]);
  }
  put(inout q.reads, k, at2);
  return at2;
}

// Adds a region's readings to an antichain.
private def gather(s: S, inout q: Search, l: Int, r: Int, le: Int, re: Int, inout xb: List<Array<U64, 4>>, inout xc: List<Float>) {
  let at = reads(s, inout q, l, r, le, re);
  let from = q.rstart[at];
  for i in from .. from + q.rcount[at] {
    add_reading(inout xb, inout xc, q.pbits[i], q.pcost[i]);
  }
}

// Adds the readings of the regions right of a word that links to `r`, each way the two connectors may link.
private def gather_pairs(s: S, inout q: Search, w: Int, r: Int, cr: Int, re: Int, inout xb: List<Array<U64, 4>>, inout xc: List<Float>) {
  gather(s, inout q, w, r, s.lnext[cr], s.lnext[re], inout xb, inout xc);
  if (s.lmulti[cr]) {
    gather(s, inout q, w, r, cr, s.lnext[re], inout xb, inout xc);
  }
  if (s.lmulti[re]) {
    gather(s, inout q, w, r, s.lnext[cr], re, inout xb, inout xc);
  }
  if (s.lmulti[cr] && s.lmulti[re]) {
    gather(s, inout q, w, r, cr, re, inout xb, inout xc);
  }
}

// The least cost of linking a region leaving out just the words `out`; INF when it cannot be.
private def cost_of(s: S, inout q: Search, l: Int, r: Int, le: Int, re: Int, out: Array<U64, 4>) -> Float {
  if (!q.gaps) {
    if (bempty(out)) {
      return least(s, inout q, l, r, le, re);
    }
    return INF;
  }
  let at = reads(s, inout q, l, r, le, re);
  let from = q.rstart[at];
  for i in from .. from + q.rcount[at] {
    if (bsame(q.pbits[i], out)) {
      return q.pcost[i];
    }
  }
  return INF;
}
)conforma";
const char kLinks1[] = R"conforma(
// One way a region of the least cost is linked: the word it links to and its disjunct, whether it links to `l`, the
// words left out on each side, and the regions on each side at their least cost (with, for each right one, whether the
// word links to `r` there).
private struct Step {
  w: Int,
  d: Int,
  to_l: Bool,
  lo: Array<U64, 4>,
  ro: Array<U64, 4>,
  lefts: List<Array<Int, 4>>,
  rights: List<Array<Int, 4>>,
  both: List<Bool>,
}

private def steps_of(s: S, inout q: Search, l: Int, r: Int, le: Int, re: Int, out: Array<U64, 4>) -> List<Step> {
  var steps: List<Step> = [];
  let whole = cost_of(s, inout q, l, r, le, re, out);
  if (whole >= INF) {
    return steps;
  }
  // The ways: (w, d, to_l, left regions, right regions with whether they link w to r).
  var ws: List<Int> = [];
  var ds: List<Int> = [];
  var tl: List<Bool> = [];
  var lr: List<List<Array<Int, 4>>> = [];
  var rr: List<List<Array<Int, 4>>> = [];
  var rb: List<List<Bool>> = [];
  if (le != 0) {
    let far = imin(r - 1, l + s.lreach[le]);
    let ca = s.lcon[le];
    let ne = s.lnext[le];
    let me = s.lmulti[le];
    var w = imax(l + 1, s.lnear[le]);
    while (w <= far) {
      let g = w * s.nu + s.lup[le];
      for i in s.bl0[g] .. s.bl0[g + 1] {
        let d = s.bl[i];
        let b = s.dl[d];
        if (s.lnear[b] >= l && w - l <= s.lreach[b] && s.join[ca * s.nc + s.lcon[b]]) {
          let nb = s.lnext[b];
          var lefts: List<Array<Int, 4>> = [[l, w, ne, nb]];
          if (me) {
            lefts.append([l, w, le, nb]);
          }
          if (s.lmulti[b]) {
            lefts.append([l, w, ne, b]);
          }
          if (me && s.lmulti[b]) {
            lefts.append([l, w, le, b]);
          }
          let cr = s.dr[d];
          var rights: List<Array<Int, 4>> = [[w, r, cr, re]];
          var both: List<Bool> = [false];
          if (links_right(s, w, r, cr, re)) {
            pairs_into(s, w, r, cr, re, inout rights, inout both);
          }
          ws.append(w);
          ds.append(d);
          tl.append(true);
          lr.append(lefts);
          rr.append(rights);
          rb.append(both);
        }
      }
      w += 1;
    }
  } else if (re != 0) {
    let far = imin(r - 1, s.lnear[re]);
    let ce = s.lcon[re];
    var w = imax(l + 1, r - s.lreach[re]);
    while (w <= far) {
      let g = w * s.nu + s.lup[re];
      for i in s.br0[g] .. s.br0[g + 1] {
        let d = s.br[i];
        let cr = s.dr[d];
        if (s.lnear[cr] <= r && r - w <= s.lreach[cr] && s.join[s.lcon[cr] * s.nc + ce]) {
          var rights: List<Array<Int, 4>> = [];
          var both: List<Bool> = [];
          pairs_into(s, w, r, cr, re, inout rights, inout both);
          ws.append(w);
          ds.append(d);
          tl.append(false);
          lr.append([[l, w, 0, s.dl[d]]]);
          rr.append(rights);
          rb.append(both);
        }
      }
      w += 1;
    }
  }
  for k in 0 .. len(ws) {
    let w = ws[k];
    if (bhas(out, w)) {
      continue;
    }
    let lo = between(out, l, w);
    let ro = between(out, w, r);
    var lc = INF;
    var lcs: List<Float> = [];
    for x in lr[k] {
      let c = cost_of(s, inout q, x[0], x[1], x[2], x[3], lo);
      lcs.append(c);
      lc = fmin(lc, c);
    }
    if (lc >= INF) {
      continue;
    }
    var rc = INF;
    var rcs: List<Float> = [];
    for x in rr[k] {
      let c = cost_of(s, inout q, x[0], x[1], x[2], x[3], ro);
      rcs.append(c);
      rc = fmin(rc, c);
    }
    if (rc >= INF || s.dc[ds[k]] + lc + rc > whole + SAME) {
      continue;
    }
    var lefts: List<Array<Int, 4>> = [];
    for i in 0 .. len(lcs) {
      if (lcs[i] <= lc + SAME) {
        lefts.append(lr[k][i]);
      }
    }
    var rights: List<Array<Int, 4>> = [];
    var both: List<Bool> = [];
    for i in 0 .. len(rcs) {
      if (rcs[i] <= rc + SAME) {
        rights.append(rr[k][i]);
        both.append(rb[k][i]);
      }
    }
    steps.append(Step(w, ds[k], tl[k], lo, ro, lefts, rights, both));
  }
  return steps;
}

private def pairs_into(s: S, w: Int, r: Int, cr: Int, re: Int, inout rights: List<Array<Int, 4>>, inout both: List<Bool>) {
  rights.append([w, r, s.lnext[cr], s.lnext[re]]);
  both.append(true);
  if (s.lmulti[cr]) {
    rights.append([w, r, cr, s.lnext[re]]);
    both.append(true);
  }
  if (s.lmulti[re]) {
    rights.append([w, r, s.lnext[cr], re]);
    both.append(true);
  }
  if (s.lmulti[cr] && s.lmulti[re]) {
    rights.append([w, r, cr, re]);
    both.append(true);
  }
}

// A link as one number: the words it joins and the connectors that join there.
private def tie(a: Int, b: Int, ca: Int, cb: Int) -> Int {
  return ((a * 256 + b) * 1048576 + ca) * 1048576 + cb;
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

// What the shared structure of the least-cost linkages gives: the links each has (per region and set left out), the
// links some has, and the entries some reads each word as.
private struct Forest {
  sure: Map<List<Int>, List<Int>>,
  some: Map<Int, Bool>,
  uses: Map<Int, Bool>,
  nodes: Int,
}

private def node_key(l: Int, r: Int, le: Int, re: Int, out: Array<U64, 4>) -> List<Int> {
  return [key(l, r, le, re), int(out[0]), int(out[1]), int(out[2]), int(out[3])];
}

// The links every least-cost linkage of a region has; adds the links some of them has, and the entries they read the
// words as, to the forest. No linkage is walked one by one.
private def sure_of(s: S, inout q: Search, inout f: Forest, l: Int, r: Int, le: Int, re: Int, out: Array<U64, 4>) -> List<Int> {
  if (le == 0 && re == 0) {
    return [];
  }
  let nk = node_key(l, r, le, re, out);
  if (has(f.sure, nk)) {
    return f.sure[nk];
  }
  var sure: List<Int> = [];
  var first = true;
  let steps = steps_of(s, inout q, l, r, le, re, out);
  for st in steps {
    f.uses[st.w * 1048576 + s.de[st.d]] = true;
    var mine: List<Int> = [];
    if (st.to_l) {
      let t = tie(l, st.w, s.lcon[le], s.lcon[s.dl[st.d]]);
      mine.append(t);
      f.some[t] = true;
    }
    var left: List<Int> = [];
    var lfirst = true;
    for x in st.lefts {
      let got = sure_of(s, inout q, inout f, x[0], x[1], x[2], x[3], st.lo);
      if (lfirst) {
        left = got;
        lfirst = false;
      } else {
        left = meet(left, got);
      }
    }
    var right: List<Int> = [];
    var rfirst = true;
    for j in 0 .. len(st.rights) {
      let x = st.rights[j];
      var one = sure_of(s, inout q, inout f, x[0], x[1], x[2], x[3], st.ro);
      if (st.both[j]) {
        let t = tie(st.w, r, s.lcon[s.dr[st.d]], s.lcon[re]);
        one = join_sorted(one, [t]);
        f.some[t] = true;
      }
      if (rfirst) {
        right = one;
        rfirst = false;
      } else {
        right = meet(right, one);
      }
    }
    let all = join_sorted(join_sorted(mine, left), right);
    if (first) {
      sure = all;
      first = false;
    } else {
      sure = meet(sure, all);
    }
  }
  f.nodes += 1;
  f.sure[nk] = sure;
  return sure;
}

// Every least-cost linkage, one by one, for the knowledge file's checks: those that pass, gathered as sets.
private struct Walk {
  steps: Int,
  most: Int,
  over: Bool,
  any: Bool,
  passed: Bool,
  sure: List<Int>,
  some: List<Int>,
  uses: Map<Int, Bool>,
  labels: Map<Int, String>,
}

private def tie_a(t: Int) -> Int {
  return t / (256 * 1048576 * 1048576);
}

private def tie_b(t: Int) -> Int {
  return t / (1048576 * 1048576) % 256;
}

private def tie_ca(t: Int) -> Int {
  return t / 1048576 % 1048576;
}

private def tie_cb(t: Int) -> Int {
  return t % 1048576;
}

private def label(p: Prepared, ca: Int, cb: Int) -> String {
  let a = p.connectors[ca];
  let b = p.connectors[cb];
  let x = bytes(a.lower);
  let y = bytes(b.lower);
  var out = a.upper;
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

private struct Todo {
  r: Array<Int, 4>,
  out: Array<U64, 4>,
}

private def walk(p: Prepared, s: S, inout q: Search, inout k: Walk, grammar: String, inout todo: List<Todo>, inout links: List<Int>, inout uses: List<Int>) {
  k.steps += 1;
  if (k.steps >= k.most) {
    k.over = true;
  }
  if (k.over) {
    return;
  }
  if (len(todo) == 0) {
    var as: List<Int> = [];
    var bs: List<Int> = [];
    var labels: List<String> = [];
    for t in links {
      as.append(tie_a(t));
      bs.append(tie_b(t));
      let pair = tie_ca(t) * len(p.connectors) + tie_cb(t);
      match (get(k.labels, pair)) {
        Some(x) => {
          labels.append(x);
        }
        None => {
          let x = label(p, tie_ca(t), tie_cb(t));
          k.labels[pair] = x;
          labels.append(x);
        }
      }
    }
    var ok = false;
    match (links_acceptable(grammar, s.n, as, bs, labels)) {
      Ok(b) => {
        ok = b;
      }
      Err(e) => {
      }
    }
    if (ok) {
      k.passed = true;
      var sorted = links;
      list.sort(inout sorted);
      if (!k.any) {
        k.any = true;
        k.sure = sorted;
      } else {
        k.sure = meet(k.sure, sorted);
      }
      k.some = join_sorted(k.some, sorted);
      for w in 0 .. s.n {
        if (uses[w] >= 0) {
          k.uses[w * 1048576 + uses[w]] = true;
        }
      }
    }
    return;
  }
  let t = todo.pop();
  let x = t.r;
  if (x[2] == 0 && x[3] == 0) {
    walk(p, s, inout q, inout k, grammar, inout todo, inout links, inout uses);
    todo.append(t);
    return;
  }
  let steps = steps_of(s, inout q, x[0], x[1], x[2], x[3], t.out);
  for st in steps {
    let before = uses[st.w];
    uses[st.w] = s.de[st.d];
    for lf in st.lefts {
      for j in 0 .. len(st.rights) {
        let mark = len(links);
        if (st.to_l) {
          links.append(tie(x[0], st.w, s.lcon[x[2]], s.lcon[s.dl[st.d]]));
        }
        if (st.both[j]) {
          links.append(tie(st.w, x[1], s.lcon[s.dr[st.d]], s.lcon[x[3]]));
        }
        todo.append(Todo(lf, st.lo));
        todo.append(Todo(st.rights[j], st.ro));
        walk(p, s, inout q, inout k, grammar, inout todo, inout links, inout uses);
        todo.pop();
        todo.pop();
        while (len(links) > mark) {
          links.pop();
        }
        if (k.over) {
          uses[st.w] = before;
          todo.append(t);
          return;
        }
      }
    }
    uses[st.w] = before;
  }
  todo.append(t);
}

// A sentence read with sets: the words some kept linkage leaves out, the links every kept linkage has and the links
// some has (as `tie` numbers), the entries some kept linkage reads each word as, whether the kept linkages pass the
// knowledge file's checks and whether they were each checked. `read` is false when the search took more than its
// bound on work.
// What reading a prepared sentence gave: whether it was read (not when it took more work than allowed), each set of
// words a kept linkage leaves out that holds no other such set, the links every kept linkage has and those some one
// has (as ties), the entries each word is read as by some kept linkage, the kept linkages' cost, whether some kept
// linkage passes the knowledge file's checks, and whether every kept linkage was checked.
private struct Found {
  read: Bool,
  outs: List<List<Int>>,
  sure: List<Int>,
  some: List<Int>,
  uses: List<List<Int>>,
  cost: Float,
  passes: Bool,
  checked: Bool,
}

private struct Top {
  out: Array<U64, 4>,
  cost: Float,
  f: Int,
  d: Int,
}

private def read_sentence(p: Prepared, grammar: String, work: Int) -> Found {
  let none: List<List<Int>> = [];
  if (!p.fits || len(p.words) > MOST_WORDS) {
    // Its words' formulas have more ways than are written out, or it has more words than a region or a set of words
    // left out holds: it is not read.
    return Found(false, none, [], [], none, 0.0, false, false);
  }
  let s = sentence_of(p);
  var q = search(work);
  var tops: List<Top> = [];
  for stage in 0 .. 2 {
    if (len(tops) > 0 || q.over) {
      break;
    }
    q.gaps = stage == 1;
    var all: List<Top> = [];
    var bb: List<Array<U64, 4>> = [];
    var bc: List<Float> = [];
    var last = 0;
    if (q.gaps) {
      last = s.n - 1;
    }
    for f in 0 .. last + 1 {
      var before = NONE_BITS;
      for i in 0 .. f {
        before = bset(before, i);
      }
      for i in s.st0[f] .. s.st0[f + 1] {
        let d = s.st[i];
        if (!q.gaps) {
          let c = least(s, inout q, f, s.n, s.dr[d], 0);
          if (c < INF) {
            all.append(Top(before, c + s.dc[d], f, d));
            add_reading(inout bb, inout bc, before, c + s.dc[d]);
          }
        } else {
          let at = reads(s, inout q, f, s.n, s.dr[d], 0);
          let from = q.rstart[at];
          for j in from .. from + q.rcount[at] {
            let o = bor(q.pbits[j], before);
            all.append(Top(o, q.pcost[j] + s.dc[d], f, d));
            add_reading(inout bb, inout bc, o, q.pcost[j] + s.dc[d]);
          }
        }
      }
    }
    for t in all {
      for j in 0 .. len(bb) {
        if (bsame(bb[j], t.out) && t.cost <= bc[j] + SAME) {
          tops.append(t);
        }
      }
    }
  }
  if (q.over) {
    return Found(false, none, [], [], none, 0.0, false, false);
  }
  if (len(tops) == 0) {
    var out: List<Int> = [];
    for i in 0 .. s.n {
      out.append(i);
    }
    return Found(true, [out], [], [], none, 0.0, false, true);
  }
  // Every least-cost linkage, from the shared structure.
  var f = Forest([:], [:], [:], 0);
  var sure: List<Int> = [];
  var first = true;
  for t in tops {
    f.uses[t.f * 1048576 + s.de[t.d]] = true;
    let got = sure_of(s, inout q, inout f, t.f, s.n, s.dr[t.d], 0, between(t.out, t.f, s.n));
    if (first) {
      sure = got;
      first = false;
    } else {
      sure = meet(sure, got);
    }
  }
  // The knowledge file's checks, linkage by linkage, within the bound on work.
  var k = Walk(0, work, false, false, false, [], [], [:], [:]);
  var uses: List<Int> = [];
  for i in 0 .. s.n {
    uses.append(-1);
  }
  var passing: List<Bool> = [];
  for t in tops {
    uses[t.f] = s.de[t.d];
    var todo: List<Todo> = [Todo([t.f, s.n, s.dr[t.d], 0], between(t.out, t.f, s.n))];
    var links: List<Int> = [];
    k.passed = false;
    walk(p, s, inout q, inout k, grammar, inout todo, inout links, inout uses);
    passing.append(k.passed);
    uses[t.f] = -1;
  }
  let checked = !k.over;
  let passes = checked && k.any;
  // The sets of words the kept linkages leave out, each once (none when they link every word), and their cost: the
  // linkages that pass the checks when some do, else every one.
  var outs: List<List<Int>> = [];
  var cost = INF;
  var seen_outs: List<Array<U64, 4>> = [];
  for ti in 0 .. len(tops) {
    let t = tops[ti];
    if (passes && !passing[ti]) {
      continue;
    }
    cost = fmin(cost, t.cost);
    var known = false;
    for o in seen_outs {
      if (bsame(o, t.out)) {
        known = true;
      }
    }
    if (!known) {
      seen_outs.append(t.out);
      var ws: List<Int> = [];
      for i in 0 .. s.n {
        if (bhas(t.out, i)) {
          ws.append(i);
        }
      }
      if (len(ws) > 0) {
        outs.append(ws);
      }
    }
  }
  var some: List<Int> = [];
  var picked: Map<Int, Bool> = f.uses;
  if (passes) {
    sure = k.sure;
    some = k.some;
    picked = k.uses;
  } else {
    for t in keys(f.some) {
      some.append(t);
    }
    list.sort(inout some);
  }
  var by_word: List<List<Int>> = [];
  for w in 0 .. s.n {
    by_word.append([]);
  }
  for u in keys(picked) {
    by_word[u / 1048576].append(u % 1048576);
  }
  return Found(true, outs, sure, some, by_word, cost, passes, checked);
}

private struct Pruned {
  cost: List<Float>,
  at: List<Int>,
  lefts: List<Int>,
  conns: List<Int>,
  lid: List<Int>,
  rid: List<Int>,
  ls0: List<Int>,
  lsn: List<Int>,
  lside: List<Int>,
}

// What is kept from one sentence to the next: each formula's ways for each pattern met, shared by every thread that
// reads (a copy is the same map).
private struct Prep {
  store: ParMap<List<Int>, Pruned>,
}

private def prep() -> Prep {
  return Prep(par_map());
}

private const MOST_DRAFTS: Int = 1048576;

// The ways of one sentence, word by word: each way's entry, cost, and its left and right connectors (con * 2 + 1 when
// it may link many times) with the nearest word each may link, in `wc` and `wn`; ways pruned are marked dead.
private struct Work {
  n: Int,
  ents: List<List<Int>>,
  plus: List<U64>,
  minus: List<U64>,
  ws0: List<Int>,
  wentry: List<Int>,
  wcost: List<Float>,
  wl0: List<Int>,
  wln: List<Int>,
  wr0: List<Int>,
  wrn: List<Int>,
  wc: List<Int>,
  wn: List<Int>,
  alive: List<Bool>,
  too: Bool,
  wli: List<Int>,
  wri: List<Int>,
  ls0: List<Int>,
  lsn: List<Int>,
  lw: List<Int>,
  lside: List<Int>,
  lalive: List<Bool>,
  lused: List<Bool>,
  lmap: Map<List<Int>, Int>,
}

// Formulas written out: each way (draft) a cost and a run of connectors in `conns` (its left ones first), which ways
// may share; `r0` and `rn` name runs of ways, the ways of a formula's node.
private struct Pool {
  cost: List<Float>,
  at: List<Int>,
  lefts: List<Int>,
  len: List<Int>,
  conns: List<Int>,
  r0: List<Int>,
  rn: List<Int>,
}

private def pool() -> Pool {
  return Pool([], [], [], [], [], [], []);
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

// The entries a spelling has, as names and formulas, appended to `names` and `roots`; false when the dictionary has it not.
private def entries_of(t: Tables, spelling: String, inout names: List<String>, inout roots: List<Int>) -> Bool {
  match (get(t.word_kind, spelling)) {
    Some(k) => {
      for i in 0 .. len(t.ksuf[k]) {
        let s = t.ksuf[k][i];
        if (txt.starts_with(s, "=")) {
          names.append(after(s, "="));
        } else {
          names.append(spelling + s);
        }
        roots.append(t.kroot[k][i]);
      }
      return true;
    }
    None => {
      return false;
    }
  }
}

private def in_list(xs: List<String>, x: String) -> Bool {
  for y in xs {
    if (y == x) {
      return true;
    }
  }
  return false;
}

private def any_flag(flags: List<Bool>, roots: List<Int>) -> Bool {
  for r in roots {
    if (flags[r]) {
      return true;
    }
  }
  return false;
}

// The words of a run of tokens, walls included, each with its entries (by number in `enames`), as the dictionary gives
// them: a capitalized word where a sentence may begin is also read as its lower-case word, and a word not in the
// dictionary by its class, else as an unknown word.
private def words_of(t: Tables, grammar: String, toks: List<LinkToken>, inout words: List<PWord>, inout went: List<List<Int>>, inout enames: List<String>, inout eroots: List<Int>) {
  var index: Map<String, Int> = [:];
  let start = toks[0].start;
  let end = toks[len(toks) - 1].end;
  var wall_names: List<String> = [];
  var wall_roots: List<Int> = [];
  let lw = entries_of(t, "=LEFT-WALL", inout wall_names, inout wall_roots);
  if (lw && len(wall_names) > 0) {
    words.append(PWord("LEFT-WALL", start, start, false));
    let got = interned(wall_names, wall_roots, inout index, inout enames, inout eroots);
    went.append(got);
  }
  var before = "";
  var first = true;
  for tk in toks {
    var names: List<String> = [];
    var roots: List<Int> = [];
    var guessed = false;
    let known = entries_of(t, tk.form, inout names, inout roots);
    let b = bytes(tk.form);
    let capital = len(b) > 0 && b[0] >= 65 && b[0] <= 90;
    let conventional = first || before == ":" || before == "." || before == "..." || before == "…" || before == "?" || before == "!" || before == "？" || before == "！" || in_list(t.bullets, before) || in_list(t.quotes, before);
    var lower = false;
    if (capital && conventional) {
      var ln: List<String> = [];
      var lr: List<Int> = [];
      if (entries_of(t, lower_ascii(tk.form), inout ln, inout lr)) {
        lower = true;
        let common = any_flag(t.rcommon, lr);
        for i in 0 .. len(ln) {
          names.append(ln[i]);
          roots.append(lr[i]);
        }
        if (!known) {
          let c = unwrap_or(links_class(grammar, tk.form), "");
          if (c != "") {
            var cn: List<String> = [];
            var cr: List<Int> = [];
            let found = entries_of(t, c, inout cn, inout cr);
            if (found && (common || any_flag(t.rentity, cr))) {
              for i in 0 .. len(cn) {
                names.append(cn[i]);
                roots.append(cr[i]);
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
          roots = cr;
          guessed = true;
        }
      }
    }
    if (len(names) == 0) {
      let ok = entries_of(t, "=UNKNOWN", inout names, inout roots);
      guessed = ok;
    }
    before = tk.form;
    first = false;
    words.append(PWord(tk.form, tk.start, tk.end, guessed));
    let got = interned(names, roots, inout index, inout enames, inout eroots);
    went.append(got);
  }
  wall_names = [];
  wall_roots = [];
  let rw = entries_of(t, "=RIGHT-WALL", inout wall_names, inout wall_roots);
  if (rw && len(wall_names) > 0) {
    words.append(PWord("RIGHT-WALL", end, end, false));
    let got = interned(wall_names, wall_roots, inout index, inout enames, inout eroots);
    went.append(got);
  }
}

// The sentence's numbers of entries, each entry (name and formula) numbered once, sorted and each once.
private def interned(names: List<String>, roots: List<Int>, inout index: Map<String, Int>, inout enames: List<String>, inout eroots: List<Int>) -> List<Int> {
  var out: List<Int> = [];
  for i in 0 .. len(names) {
    let k = names[i] + "\x01" + str(roots[i]);
    if (!has(index, k)) {
      index[k] = len(enames);
      enames.append(names[i]);
      eroots.append(roots[i]);
    }
    out.append(index[k]);
  }
  list.sort(inout out);
  var once: List<Int> = [];
  for x in out {
    if (len(once) == 0 || once[len(once) - 1] != x) {
      once.append(x);
    }
  }
  return once;
}

// --- the connectors each word's formulas hold, and whether one could join anything in reach -----------------------
private def bit_set(inout bits: List<U64>, at: Int, c: Int) {
  bits[at + c / 64] = bits[at + c / 64] | u64(1) << u64(c % 64);
}

private def takes_empty(t: Tables, wk: Work, eroots: List<Int>, w: Int, has_left_wall: Bool) -> Bool {
  if (t.empty_con < 0 || w + 1 >= wk.n || w == 0 && has_left_wall) {
    return false;
  }
  for e in wk.ents[w + 1] {
    if (t.rempty[eroots[e]]) {
      return true;
    }
  }
  return false;
}

private def gather_cons(t: Tables, inout wk: Work, eroots: List<Int>, has_left_wall: Bool) {
  var plus: List<U64> = [];
  var minus: List<U64> = [];
  for i in 0 .. wk.n * t.stride {
    plus.append(u64(0));
    minus.append(u64(0));
  }
  for w in 0 .. wk.n {
    if (takes_empty(t, wk, eroots, w, has_left_wall)) {
      bit_set(inout plus, w * t.stride, t.empty_con);
    }
    var seen: Map<Int, Bool> = [:];
    var stack: List<Int> = [];
    for e in wk.ents[w] {
      stack.append(eroots[e]);
    }
    while (len(stack) > 0) {
      let id = stack.pop();
      if (has(seen, id)) {
        continue;
      }
      seen[id] = true;
      if (t.nkind[id] == 0) {
        if (t.ndir[id] > 0) {
          bit_set(inout plus, w * t.stride, t.ncon[id]);
        } else {
          bit_set(inout minus, w * t.stride, t.ncon[id]);
        }
      } else {
        for k in t.nk0[id] .. t.nk0[id + 1] {
          stack.append(t.nkids[k]);
        }
      }
    }
  }
  wk.plus = plus;
  wk.minus = minus;
  // Again and again: a connector that nothing in reach could join is no part of any linkage, nor is a part of a formula
  // that needs it, nor the connectors only such parts hold; until nothing more goes.
  for round in 0 .. 16 {
    var np: List<U64> = [];
    var nm: List<U64> = [];
    for i in 0 .. wk.n * t.stride {
      np.append(u64(0));
      nm.append(u64(0));
    }
    for w in 0 .. wk.n {
      if (takes_empty(t, wk, eroots, w, has_left_wall)) {
        bit_set(inout np, w * t.stride, t.empty_con);
      }
      var cache: Map<Int, Bool> = [:];
      var memo: Map<Int, Bool> = [:];
      var seen: Map<Int, Bool> = [:];
      for e in wk.ents[w] {
        let ok = node_alive(t, wk, w, eroots[e], inout memo, inout cache);
        if (ok) {
          collect_cons(t, wk, w, eroots[e], inout memo, inout cache, inout seen, inout np, inout nm);
        }
      }
    }
    if (np == wk.plus && nm == wk.minus) {
      break;
    }
    wk.plus = np;
    wk.minus = nm;
  }
}

// Whether a part of a formula could be in a linkage as the word's neighbours stand: a connector something in reach
// could join, every part of an `and`, some part of an `or`.
private def node_alive(t: Tables, wk: Work, w: Int, id: Int, inout memo: Map<Int, Bool>, inout cache: Map<Int, Bool>) -> Bool {
  match (get(memo, id)) {
    Some(b) => {
      return b;
    }
    None => {
    }
  }
  var ok = false;
  let kind = t.nkind[id];
  if (kind == 0) {
    var key = t.ncon[id] * 2;
    if (t.ndir[id] > 0) {
      key += 1;
    }
    let v = alive_of(t, wk, inout cache, w, key);
    ok = v && t.ncost[id] <= t.max_cost;
  } else if (kind == 1) {
    ok = true;
    for k in t.nk0[id] .. t.nk0[id + 1] {
      let kid = node_alive(t, wk, w, t.nkids[k], inout memo, inout cache);
      if (!kid) {
        ok = false;
        break;
      }
    }
  } else {
    for k in t.nk0[id] .. t.nk0[id + 1] {
      let kid = node_alive(t, wk, w, t.nkids[k], inout memo, inout cache);
      if (kid) {
        ok = true;
        break;
      }
    }
  }
  memo[id] = ok;
  return ok;
}

// The connectors of the parts of a formula that could be in a linkage, into the word's bits.
private def collect_cons(t: Tables, wk: Work, w: Int, id: Int, inout memo: Map<Int, Bool>, inout cache: Map<Int, Bool>, inout seen: Map<Int, Bool>, inout plus: List<U64>, inout minus: List<U64>) {
  if (has(seen, id)) {
    return;
  }
  seen[id] = true;
  let kind = t.nkind[id];
  if (kind == 0) {
    if (t.ndir[id] > 0) {
      bit_set(inout plus, w * t.stride, t.ncon[id]);
    } else {
      bit_set(inout minus, w * t.stride, t.ncon[id]);
    }
    return;
  }
  for k in t.nk0[id] .. t.nk0[id + 1] {
    let kid = t.nkids[k];
    let ok = node_alive(t, wk, w, kid, inout memo, inout cache);
    if (ok) {
      collect_cons(t, wk, w, kid, inout memo, inout cache, inout seen, inout plus, inout minus);
    }
  }
}

private def viable(t: Tables, wk: Work, w: Int, con: Int, right: Bool) -> Bool {
  let r = t.creach[con];
  let row = con * t.stride;
  if (!right) {
    var v = w - 1;
    while (v >= imax(0, w - r)) {
      let at = v * t.stride;
      for k in 0 .. t.stride {
        if (wk.plus[at + k] & t.mbits[row + k] != u64(0)) {
          return true;
        }
      }
      v -= 1;
    }
  } else {
    var v = w + 1;
    while (v <= imin(wk.n - 1, w + r)) {
      let at = v * t.stride;
      for k in 0 .. t.stride {
        if (wk.minus[at + k] & t.mbits[row + k] != u64(0)) {
          return true;
        }
      }
      v += 1;
    }
  }
  return false;
}

private def alive_of(t: Tables, wk: Work, inout alive: Map<Int, Bool>, w: Int, key: Int) -> Bool {
  match (get(alive, key)) {
    Some(b) => {
      return b;
    }
    None => {
      let b = viable(t, wk, w, key / 2, key % 2 == 1);
      alive[key] = b;
      return b;
    }
  }
}

// --- formulas written out ------------------------------------------------------------------------------------------
private def run_of(inout pl: Pool, first: Int) -> Int {
  pl.r0.append(first);
  pl.rn.append(len(pl.cost) - first);
  return len(pl.r0) - 1;
}

private def copy_way(inout pl: Pool, from: Int, cost: Float) {
  pl.cost.append(cost);
  pl.at.append(pl.at[from]);
  pl.lefts.append(pl.lefts[from]);
  pl.len.append(pl.len[from]);
}

// The way of `a` and `b` together: the left connectors of `a` then of `b`, then the right ones of `a` then of `b`.
private def joined_way(inout pl: Pool, a: Int, b: Int, cost: Float) {
  pl.cost.append(cost);
  if (pl.len[a] == 0) {
    pl.at.append(pl.at[b]);
    pl.lefts.append(pl.lefts[b]);
    pl.len.append(pl.len[b]);
    return;
  }
  if (pl.len[b] == 0) {
    pl.at.append(pl.at[a]);
    pl.lefts.append(pl.lefts[a]);
    pl.len.append(pl.len[a]);
    return;
  }
  let start = len(pl.conns);
  let aa = pl.at[a];
  let al = pl.lefts[a];
  let an = pl.len[a];
  let ba = pl.at[b];
  let bl = pl.lefts[b];
  let bn = pl.len[b];
  for k in aa .. aa + al {
    let c = pl.conns[k];
    pl.conns.append(c);
  }
  for k in ba .. ba + bl {
    let c = pl.conns[k];
    pl.conns.append(c);
  }
  for k in aa + al .. aa + an {
    let c = pl.conns[k];
    pl.conns.append(c);
  }
  for k in ba + bl .. ba + bn {
    let c = pl.conns[k];
    pl.conns.append(c);
  }
  pl.at.append(start);
  pl.lefts.append(al + bl);
  pl.len.append(an + bn);
}

// The ways of a node of a formula, as a run of the pool; each node once for a word.
private def expand(t: Tables, wk: Work, id: Int, w: Int, inout memo: Map<Int, Int>, inout alive: Map<Int, Bool>, inout pl: Pool, inout too: Bool) -> Int {
  match (get(memo, id)) {
    Some(r) => {
      return r;
    }
    None => {
    }
  }
  let kind = t.nkind[id];
  var rid = 0;
  if (kind == 0) {
    var key = t.ncon[id] * 2;
    if (t.ndir[id] > 0) {
      key += 1;
    }
    let ok = alive_of(t, wk, inout alive, w, key);
    let first = len(pl.cost);
    if (ok && t.ncost[id] <= t.max_cost) {
      var c = t.ncon[id] * 2;
      if (t.nmulti[id]) {
        c += 1;
      }
      pl.cost.append(t.ncost[id]);
      pl.at.append(len(pl.conns));
      pl.conns.append(c);
      if (t.ndir[id] > 0) {
        pl.lefts.append(0);
      } else {
        pl.lefts.append(1);
      }
      pl.len.append(1);
    }
    rid = run_of(inout pl, first);
  } else if (kind == 2) {
    var kids: List<Int> = [];
    for k in t.nk0[id] .. t.nk0[id + 1] {
      let r = expand(t, wk, t.nkids[k], w, inout memo, inout alive, inout pl, inout too);
      kids.append(r);
    }
    let first = len(pl.cost);
    for r in kids {
      let a = pl.r0[r];
      let b = a + pl.rn[r];
      for i in a .. b {
        let c = pl.cost[i] + t.ncost[id];
        if (c > t.max_cost) {
          continue;
        }
        copy_way(inout pl, i, c);
      }
    }
    rid = run_of(inout pl, first);
  } else {
    var first = len(pl.cost);
    pl.cost.append(t.ncost[id]);
    pl.at.append(len(pl.conns));
    pl.lefts.append(0);
    pl.len.append(0);
    var cur = run_of(inout pl, first);
    for k in t.nk0[id] .. t.nk0[id + 1] {
      if (pl.rn[cur] == 0 || too) {
        break;
      }
      let part = expand(t, wk, t.nkids[k], w, inout memo, inout alive, inout pl, inout too);
      first = len(pl.cost);
      let a0 = pl.r0[cur];
      let a1 = a0 + pl.rn[cur];
      let b0 = pl.r0[part];
      let b1 = b0 + pl.rn[part];
      for a in a0 .. a1 {
        for b in b0 .. b1 {
          let c = pl.cost[a] + pl.cost[b];
          if (c > t.max_cost) {
            continue;
          }
          joined_way(inout pl, a, b, c);
        }
      }
      cur = run_of(inout pl, first);
      if (pl.rn[cur] > MOST_DRAFTS) {
        too = true;
      }
    }
    rid = cur;
  }
  memo[id] = rid;
  return rid;
}

// Ways compared by their left connectors, then their right ones (each in order, a shorter run first when one begins
// the other), then their cost.
private def run_cmp(pl: Pool, a0: Int, an: Int, b0: Int, bn: Int) -> Int {
  var i = 0;
  while (i < an && i < bn) {
    let x = pl.conns[a0 + i];
    let y = pl.conns[b0 + i];
    if (x < y) {
      return 0 - 1;
    }
    if (x > y) {
      return 1;
    }
    i += 1;
  }
  if (an < bn) {
    return 0 - 1;
  }
  if (an > bn) {
    return 1;
  }
  return 0;
}

private def ways_cmp(pl: Pool, x: Int, y: Int) -> Int {
  let l = run_cmp(pl, pl.at[x], pl.lefts[x], pl.at[y], pl.lefts[y]);
  if (l != 0) {
    return l;
  }
  return run_cmp(pl, pl.at[x] + pl.lefts[x], pl.len[x] - pl.lefts[x], pl.at[y] + pl.lefts[y], pl.len[y] - pl.lefts[y]);
}

private def way_cmp(pl: Pool, x: Int, y: Int) -> Int {
  let c = ways_cmp(pl, x, y);
  if (c != 0) {
    return c;
  }
  if (pl.cost[x] < pl.cost[y]) {
    return 0 - 1;
  }
  if (pl.cost[x] > pl.cost[y]) {
    return 1;
  }
  return 0;
}

// The ways `xs` in order, merged bottom up.
private def sorted_ways(pl: Pool, xs: List<Int>) -> List<Int> {
  var a = xs;
  var b = xs;
  let n = len(a);
  var width = 1;
  var into_b = true;
  while (width < n) {
    var i = 0;
    while (i < n) {
      let mid = imin(i + width, n);
      let hi = imin(i + 2 * width, n);
      var p = i;
      var q = mid;
      var k = i;
      if (into_b) {
        while (p < mid && q < hi) {
          if (way_cmp(pl, a[q], a[p]) < 0) {
            b[k] = a[q];
            q += 1;
          } else {
            b[k] = a[p];
            p += 1;
          }
          k += 1;
        }
        while (p < mid) {
          b[k] = a[p];
          p += 1;
          k += 1;
        }
        while (q < hi) {
          b[k] = a[q];
          q += 1;
          k += 1;
        }
      } else {
        while (p < mid && q < hi) {
          if (way_cmp(pl, b[q], b[p]) < 0) {
            a[k] = b[q];
            q += 1;
          } else {
            a[k] = b[p];
            p += 1;
          }
          k += 1;
        }
        while (p < mid) {
          a[k] = b[p];
          p += 1;
          k += 1;
        }
        while (q < hi) {
          a[k] = b[q];
          q += 1;
          k += 1;
        }
      }
      i += 2 * width;
    }
    into_b = !into_b;
    width *= 2;
  }
  if (into_b) {
    return a;
  }
  return b;
}

// The ways of a run of the pool in order, each (left, right) once at its least cost, as a `Pruned`.
private def pruned_of(pl: Pool, xs: List<Int>) -> Pruned {
  let order = sorted_ways(pl, xs);
  var made = Pruned([], [], [], [], [], [], [], [], []);
  var last = 0 - 1;
  for x in order {
    if (last >= 0 && ways_cmp(pl, x, last) == 0) {
      continue;
    }
    last = x;
    made.cost.append(pl.cost[x]);
    made.at.append(len(made.conns));
    made.lefts.append(pl.lefts[x]);
    for k in pl.at[x] .. pl.at[x] + pl.len[x] {
      made.conns.append(pl.conns[k]);
    }
  }
  made.at.append(len(made.conns));
  // Each side's distinct lists, once: the ways name theirs.
  var seen: Map<List<Int>, Int> = [:];
  for i in 0 .. len(made.cost) {
    let a = made.at[i];
    let m = a + made.lefts[i];
    let b = made.at[i + 1];
    var kl: List<Int> = [0];
    for k in a .. m {
      kl.append(made.conns[k]);
    }
    var kr: List<Int> = [1];
    for k in m .. b {
      kr.append(made.conns[k]);
    }
    let l = list_in(inout made, inout seen, kl, a, m - a);
    let r = list_in(inout made, inout seen, kr, m, b - m);
    made.lid.append(l);
    made.rid.append(r);
  }
  return made;
}

private def list_in(inout made: Pruned, inout seen: Map<List<Int>, Int>, key: List<Int>, at: Int, n: Int) -> Int {
  match (get(seen, key)) {
    Some(j) => {
      return j;
    }
    None => {
      let j = len(made.ls0);
      seen[key] = j;
      made.ls0.append(at);
      made.lsn.append(n);
      made.lside.append(key[0]);
      return j;
    }
  }
}

// A word's list of connectors on one side, kept once: every way of the word with the same list shares it, and pruning
// checks it once for them all.
private def intern_list(inout wk: Work, w: Int, side: Int, cons: List<Int>, near: Int) -> Int {
  var key: List<Int> = [w, side];
  for c in cons {
    key.append(c);
  }
  match (get(wk.lmap, key)) {
    Some(id) => {
      return id;
    }
    None => {
      let id = len(wk.ls0);
      wk.lmap[key] = id;
      wk.ls0.append(len(wk.wc));
      wk.lsn.append(len(cons));
      wk.lw.append(w);
      wk.lside.append(side);
      wk.lalive.append(true);
      wk.lused.append(true);
      for c in cons {
        wk.wc.append(c);
        wk.wn.append(near);
      }
      return id;
    }
  }
}

// The word's lists for each distinct list of `p`.
private def word_lists(inout wk: Work, w: Int, p: Pruned) -> List<Int> {
  var out: List<Int> = [];
  for j in 0 .. len(p.ls0) {
    var cons: List<Int> = [];
    for k in p.ls0[j] .. p.ls0[j] + p.lsn[j] {
      cons.append(p.conns[k]);
    }
    var near = w + 1;
    if (p.lside[j] == 0) {
      near = w - 1;
    }
    let id = intern_list(inout wk, w, p.lside[j], cons, near);
    out.append(id);
  }
  return out;
}

private def keep_way(inout wk: Work, e: Int, cost: Float, li: Int, ri: Int) {
  wk.wentry.append(e);
  wk.wcost.append(cost);
  wk.wl0.append(wk.ls0[li]);
  wk.wln.append(wk.lsn[li]);
  wk.wr0.append(wk.ls0[ri]);
  wk.wrn.append(wk.lsn[ri]);
  wk.wli.append(li);
  wk.wri.append(ri);
  wk.alive.append(true);
}

// Which lists some live way has.
private def used_lists(inout wk: Work) {
  for li in 0 .. len(wk.lused) {
    wk.lused[li] = false;
  }
  for i in 0 .. len(wk.alive) {
    if (wk.alive[i]) {
      wk.lused[wk.wli[i]] = true;
      wk.lused[wk.wri[i]] = true;
    }
  }
}

private def expand_word(t: Tables, inout wk: Work, pp: Prep, eroots: List<Int>, w: Int, has_left_wall: Bool) {
  var alive: Map<Int, Bool> = [:];
  var memo: Map<Int, Int> = [:];
  var pl = pool();
  let empty = takes_empty(t, wk, eroots, w, has_left_wall);
  for e in wk.ents[w] {
    let root = eroots[e];
    let keys = t.rkeys[root];
    var pattern: List<Int> = [root];
    var word: Int = 0;
    for k in 0 .. len(keys) {
      let ok = alive_of(t, wk, inout alive, w, keys[k]);
      if (ok) {
        word = word | 1 << k % 62;
      }
      if (k % 62 == 61) {
        pattern.append(word);
        word = 0;
      }
    }
    pattern.append(word);
    var hit = Pruned([], [], [], [], [], [], [], [], []);
    match (pp.store.get(pattern)) {
      Some(p) => {
        hit = p;
      }
      None => {
        var too = false;
        let r = expand(t, wk, root, w, inout memo, inout alive, inout pl, inout too);
        if (too) {
          wk.too = true;
          return;
        }
        var xs: List<Int> = [];
        for i in pl.r0[r] .. pl.r0[r] + pl.rn[r] {
          xs.append(i);
        }
        let made = pruned_of(pl, xs);
        let was = pp.store.put(pattern, made);
        hit = made;
      }
    }
    if (!empty) {
      let wl = word_lists(inout wk, w, hit);
      for i in 0 .. len(hit.cost) {
        if (hit.at[i] == hit.at[i + 1]) {
          continue;
        }
        keep_way(inout wk, e, hit.cost[i], wl[hit.lid[i]], wl[hit.rid[i]]);
      }
    } else {
      // The next word may link left to this one by the empty connector: each way also with it, first on the right.
      var ep = pool();
      var xs: List<Int> = [];
      for i in 0 .. len(hit.cost) {
        let a = hit.at[i];
        let m = a + hit.lefts[i];
        let b = hit.at[i + 1];
        xs.append(len(ep.cost));
        ep.cost.append(hit.cost[i]);
        ep.at.append(len(ep.conns));
        ep.lefts.append(m - a);
        ep.len.append(b - a + 1);
        for k in a .. m {
          ep.conns.append(hit.conns[k]);
        }
        ep.conns.append(t.empty_con * 2);
        for k in m .. b {
          ep.conns.append(hit.conns[k]);
        }
        if (a != b) {
          xs.append(len(ep.cost));
          ep.cost.append(hit.cost[i]);
          ep.at.append(len(ep.conns));
          ep.lefts.append(m - a);
          ep.len.append(b - a);
          for k in a .. b {
            ep.conns.append(hit.conns[k]);
          }
        }
      }
      let all = pruned_of(ep, xs);
      let wl = word_lists(inout wk, w, all);
      for i in 0 .. len(all.cost) {
        keep_way(inout wk, e, all.cost[i], wl[all.lid[i]], wl[all.rid[i]]);
      }
    }
  }
}

// --- pruning -------------------------------------------------------------------------------------------------------
// The connectors of one side of every word's live ways, as sorted keys (word, upper part, connector, whether it is the
// last of its side) with the nearest word each may link on that side, merged over all ways: the least nearest for a
// right side, the most for a left side.
private struct Marks {
  key: List<Int>,
  near: List<Int>,
}

private def marks_of(t: Tables, wk: Work, right_side: Bool) -> Marks {
  let nu = len(t.uppers);
  var all: List<Int> = [];
  var side = 0;
  if (right_side) {
    side = 1;
  }
  for li in 0 .. len(wk.ls0) {
    if (!wk.lalive[li] || !wk.lused[li] || wk.lside[li] != side) {
      continue;
    }
    let v = wk.lw[li];
    let a = wk.ls0[li];
    let n = wk.lsn[li];
    for k in 0 .. n {
      let con = wk.wc[a + k] / 2;
      var shallow = 0;
      if (k + 1 == n) {
        shallow = 1;
      }
      all.append((((v * nu + t.cupper[con]) * t.nc + con) * 2 + shallow) * 256 + wk.wn[a + k]);
    }
  }
  all = sort_ints(all);
  var m = Marks([], []);
  var i = 0;
  while (i < len(all)) {
    let key = all[i] / 256;
    var j = i;
    while (j < len(all) && all[j] / 256 == key) {
      j += 1;
    }
    m.key.append(key);
    if (right_side) {
      m.near.append(all[i] % 256);
    } else {
      m.near.append(all[j - 1] % 256);
    }
    i = j;
  }
  return m;
}

// The first mark at or past a key.
private def first_mark(m: Marks, key: Int) -> Int {
  var lo = 0;
  var hi = len(m.key);
  while (lo < hi) {
    let mid = (lo + hi) / 2;
    if (m.key[mid] < key) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return lo;
}

// Whether word `v`'s formulas hold a connector (of the side `bits` gathers) that joins `con`.
private def power_pass(t: Tables, inout wk: Work, left_side: Bool) -> Bool {
  let other = marks_of(t, wk, left_side);
  let nu = len(t.uppers);
  var changed = false;
  var died = false;
  var side = 1;
  if (left_side) {
    side = 0;
  }
  for li in 0 .. len(wk.ls0) {
    if (!wk.lalive[li] || !wk.lused[li] || wk.lside[li] != side) {
      continue;
    }
    let w = wk.lw[li];
    let a = wk.ls0[li];
    let n = wk.lsn[li];
    var prev = w;
    var ok = true;
    var k = 0;
    while (k < n && ok) {
      let con = wk.wc[a + k] / 2;
      let shallow = k + 1 == n;
      let reach = t.creach[con];
      let up = t.cupper[con];
      let near = wk.wn[a + k];
      var found = 0 - 1;
      if (left_side) {
        var v = imin(near, prev - 1);
        while (v >= imax(0, w - reach) && found < 0) {
          let lo = (v * nu + up) * t.nc * 2;
          var x = first_mark(other, lo);
          while (x < len(other.key) && other.key[x] < lo + t.nc * 2) {
            let mc = other.key[x] / 2 % t.nc;
            let ms = other.key[x] % 2 == 1;
            if ((shallow || ms) && other.near[x] <= w && w - v <= t.creach[mc] && joins(t, mc, con)) {
              found = v;
              break;
            }
            x += 1;
          }
          v -= 1;
        }
        if (found >= 0 && found < near) {
          wk.wn[a + k] = found;
          changed = true;
        }
      } else {
        var v = imax(near, prev + 1);
        while (v <= imin(wk.n - 1, w + reach) && found < 0) {
          let lo = (v * nu + up) * t.nc * 2;
          var x = first_mark(other, lo);
          while (x < len(other.key) && other.key[x] < lo + t.nc * 2) {
            let mc = other.key[x] / 2 % t.nc;
            let ms = other.key[x] % 2 == 1;
            if ((shallow || ms) && other.near[x] >= w && v - w <= t.creach[mc] && joins(t, con, mc)) {
              found = v;
              break;
            }
            x += 1;
          }
          v += 1;
        }
        if (found >= 0 && found > near) {
          wk.wn[a + k] = found;
          changed = true;
        }
      }
      ok = found >= 0;
      prev = found;
      k += 1;
    }
    if (!ok) {
      wk.lalive[li] = false;
      died = true;
      changed = true;
    }
  }
  if (died) {
    for i in 0 .. len(wk.alive) {
      if (wk.alive[i] && (!wk.lalive[wk.wli[i]] || !wk.lalive[wk.wri[i]])) {
        wk.alive[i] = false;
      }
    }
    used_lists(inout wk);
  }
  return changed;
}

private def bit_has(bits: List<U64>, c: Int) -> Bool {
  return bits[c / 64] >> u64(c % 64) & u64(1) != u64(0);
}

private def strip_head(name: String) -> String {
  let b = bytes(name);
  if (len(b) > 0 && b[0] >= 97 && b[0] <= 122) {
    return text(slice(b, 1, len(b)));
  }
  return name;
}

private def rule_pass(t: Tables, inout wk: Work) -> Bool {
  if (len(t.rtrigger) == 0) {
    return false;
  }
  var plus: List<U64> = [];
  var minus: List<U64> = [];
  var barred: List<U64> = [];
  for i in 0 .. t.stride {
    plus.append(u64(0));
    minus.append(u64(0));
    barred.append(u64(0));
  }
  for li in 0 .. len(wk.ls0) {
    if (!wk.lalive[li] || !wk.lused[li]) {
      continue;
    }
    for k in wk.ls0[li] .. wk.ls0[li] + wk.lsn[li] {
      if (wk.lside[li] == 0) {
        bit_set(inout minus, 0, wk.wc[k] / 2);
      } else {
        bit_set(inout plus, 0, wk.wc[k] / 2);
      }
    }
  }
  var any = false;
  for r in 0 .. len(t.rtrigger) {
    var triggered = false;
    for c in t.rcons[r] {
      if (bit_has(plus, c) || bit_has(minus, c)) {
        triggered = true;
        break;
      }
    }
    if (!triggered) {
      continue;
    }
    var met = false;
    var i = 0;
    while (i < len(t.rpairs[r])) {
      if (bit_has(plus, t.rpairs[r][i]) && bit_has(minus, t.rpairs[r][i + 1])) {
        met = true;
        break;
      }
      i += 2;
    }
    if (met) {
      continue;
    }
    let sel = bytes(t.rtrigger[r]);
    var wild = false;
    for b in sel {
      if (b == 42) {
        wild = true;
      }
    }
    for c in t.rcons[r] {
      if (!(bit_has(plus, c) || bit_has(minus, c))) {
        continue;
      }
      if (wild) {
        var unsure = false;
        for x in 0 .. t.nc {
          if (unsure) {
            break;
          }
          if (!(bit_has(plus, c) && bit_has(minus, x) || bit_has(minus, c) && bit_has(plus, x))) {
            continue;
          }
          if (!joins(t, c, x)) {
            continue;
          }
          let name = bytes(strip_head(t.cname[x]));
          var j = 0;
          while (j < len(sel) && !unsure) {
            unsure = sel[j] == 42 && j < len(name) && name[j] != 42;
            j += 1;
          }
        }
        if (unsure) {
          continue;
        }
      }
      bit_set(inout barred, 0, c);
      any = true;
    }
  }
  if (!any) {
    return false;
  }
  var bad: List<Bool> = [];
  for li in 0 .. len(wk.ls0) {
    var b = false;
    if (wk.lalive[li] && wk.lused[li]) {
      for k in wk.ls0[li] .. wk.ls0[li] + wk.lsn[li] {
        if (bit_has(barred, wk.wc[k] / 2)) {
          b = true;
        }
      }
    }
    bad.append(b);
  }
  var dropped = false;
  for i in 0 .. len(wk.alive) {
    if (wk.alive[i] && (bad[wk.wli[i]] || bad[wk.wri[i]])) {
      wk.alive[i] = false;
      dropped = true;
    }
  }
  return dropped;
}

private def power(t: Tables, inout wk: Work) -> Int {
  var rounds = 0;
  for round in 0 .. 64 {
    rounds += 1;
    var changed = power_pass(t, inout wk, true);
    let more = power_pass(t, inout wk, false);
    changed = changed || more;
    if (!changed) {
      break;
    }
  }
  return rounds;
}

// --- the ways as lists of connectors -------------------------------------------------------------------------------
private def prepare_tokens(t: Tables, pp: Prep, grammar: String, toks: List<LinkToken>) -> Prepared {
  var words: List<PWord> = [];
  var went: List<List<Int>> = [];
  var enames: List<String> = [];
  var eroots: List<Int> = [];
  words_of(t, grammar, toks, inout words, inout went, inout enames, inout eroots);
  let has_left_wall = len(words) > 0 && words[0].form == "LEFT-WALL" && words[0].end == words[0].start;
  var wk = Work(len(words), went, [], [], [], [], [], [], [], [], [], [], [], [], false, [], [], [], [], [], [], [], [], [:]);
  gather_cons(t, inout wk, eroots, has_left_wall);
  for w in 0 .. wk.n {
    wk.ws0.append(len(wk.alive));
    expand_word(t, inout wk, pp, eroots, w, has_left_wall);
    if (wk.too) {
      break;
    }
  }
  wk.ws0.append(len(wk.alive));
  var none: List<PConnector> = [];
  var empty_lists: List<PList> = [PList(0, 0, false, 0, 0)];
  var no_dis: List<PDisjunct> = [];
  var no_entries: List<String> = [];
  if (wk.too) {
    return Prepared(toks[0].start, toks[len(toks) - 1].end, words, none, empty_lists, no_dis, no_entries, false);
  }
  let r1 = power(t, inout wk);
  let ruled = rule_pass(t, inout wk);
  if (ruled) {
    used_lists(inout wk);
    let r2 = power(t, inout wk);
  }
  // Lists of connectors, farthest first, each (connector, nearest, rest) once; connectors and entries numbered in the
  // order they are first met.
  var lists: List<PList> = [PList(0, 0, false, 0, 0)];
  var interned_at: Map<Int, Int> = [:];
  var local: Map<Int, Int> = [:];
  var cons: List<PConnector> = [];
  var dis: List<PDisjunct> = [];
  var entry_of: Map<Int, Int> = [:];
  var entries: List<String> = [];
  var hl: List<Int> = [];
  var hr: List<Int> = [];
  for i in 0 .. len(wk.alive) {
    hl.append(0);
    hr.append(0);
    if (!wk.alive[i]) {
      continue;
    }
    var l = 0;
    for k in wk.wl0[i] .. wk.wl0[i] + wk.wln[i] {
      let key = (wk.wc[k] * 256 + wk.wn[k]) * 4294967296 + l;
      match (get(interned_at, key)) {
        Some(id) => {
          l = id;
        }
        None => {
          let id = len(lists);
          interned_at[key] = id;
          lists.append(PList(wk.wc[k] / 2, l, wk.wc[k] % 2 == 1, t.creach[wk.wc[k] / 2], wk.wn[k]));
          l = id;
        }
      }
    }
    var r = 0;
    for k in wk.wr0[i] .. wk.wr0[i] + wk.wrn[i] {
      let key = (wk.wc[k] * 256 + wk.wn[k]) * 4294967296 + r;
      match (get(interned_at, key)) {
        Some(id) => {
          r = id;
        }
        None => {
          let id = len(lists);
          interned_at[key] = id;
          lists.append(PList(wk.wc[k] / 2, r, wk.wc[k] % 2 == 1, t.creach[wk.wc[k] / 2], wk.wn[k]));
          r = id;
        }
      }
    }
    hl[i] = l;
    hr[i] = r;
  }
  // The connectors numbered as the lists come, the lists made local.
  for i in 1 .. len(lists) {
    let g = lists[i].con;
    if (!has(local, g)) {
      local[g] = len(cons);
      cons.append(PConnector(t.uppers[t.cupper[g]], t.clower[g], t.chead[g]));
    }
    lists[i].con = local[g];
  }
  for w in 0 .. wk.n {
    for i in wk.ws0[w] .. wk.ws0[w + 1] {
      if (!wk.alive[i]) {
        continue;
      }
      let e = wk.wentry[i];
      if (!has(entry_of, e)) {
        entry_of[e] = len(entries);
        entries.append(enames[e]);
      }
      dis.append(PDisjunct(w, entry_of[e], hl[i], hr[i], wk.wcost[i]));
    }
  }
  return Prepared(toks[0].start, toks[len(toks) - 1].end, words, cons, lists, dis, entries, true);
}

// A part of a formula's cost, from its tags: 0 where it has none.
private def cost_tag(ts: List<String>) -> Float {
  for t in ts {
    if (txt.starts_with(t, "cost:")) {
      return float(f32(unwrap_or(parse_float(slice(t, 5, len(t))), -1.0)));
    }
  }
  return 0.0;
}
)conforma";
const std::string& links_source() {
  static const std::string text = std::string(kLinks0) + kLinks1;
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
