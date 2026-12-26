# The Conforma language

This is the reference for the language in this repository. Every program on this page is
run by `tests/test_engine.cpp` (`docs.the_programs_in_the_reference_run`) and compiled
ahead of time and compared with the interpreter by `tests/native.sh`, so what is written
here is what both back ends do.

- [A program](#a-program)
- [Values and types](#values-and-types)
- [Statements](#statements)
- [Functions and effects](#functions-and-effects)
- [Structs and enums](#structs-and-enums)
- [Missing values and errors](#missing-values-and-errors)
- [Integers of a fixed width, bytes](#integers-of-a-fixed-width-bytes)
- [Numbers: their bits and their text](#numbers-their-bits-and-their-text)
- [32-bit floats: F32](#32-bit-floats-f32)
- [128-bit integers: I128 and U128](#128-bit-integers-i128-and-u128)
- [Maps, and changing a value where it is](#maps-and-changing-a-value-where-it-is)
- [Arrays of a fixed length](#arrays-of-a-fixed-length)
- [Functions of a type](#functions-of-a-type)
- [Functions with type parameters](#functions-with-type-parameters)
- [Traits](#traits)
- [Functions handed to functions](#functions-handed-to-functions)
- [Functions kept as values](#functions-kept-as-values)
- [Several files, constants, main](#several-files-constants-main)
- [The library](#the-library)
- [Ordered maps and sets shared by threads](#ordered-maps-and-sets-shared-by-threads)
- [Files and streams](#files-and-streams)
- [Packed records](#packed-records)
- [Compiling ahead of time](#compiling-ahead-of-time)
- [Calling C++](#calling-c)
- [Calling Conforma from C and JavaScript](#calling-conforma-from-c-and-javascript)
- [Spaces](#spaces)
- [Actors](#actors)
- [Quantum operations](#quantum-operations)
- [Diagnostics](#diagnostics)
- [Command line](#command-line)

## A program

A program is a list of declarations (`import`, `const`, `struct`, `enum`, `space`,
`quantum`, `system`, `actor`, `def`, `gate`, `defcal`) and statements. Statements at the
top level run in order; a program that declares `main` starts there instead and has no
statements of its own (see [main](#several-files-constants-main)). Comments start with
`//` and run to the end of the line.

```conforma
space Words { dim: 3, model: elliptic }

insert(Words, "north", [0.0, 1.0, 0.0]);
insert(Words, "east", [1.0, 0.0, 0.0]);

let q = point(Words, [0.2, 0.9, 0.1]);
for hit in nearest(Words, q, 2) {
  print(hit.name, round(hit.dist, 3));
}
```

prints

```
north 0.244
east 1.353
```

A run has four stages: the lexer and the parser build the syntax tree; the checker
verifies types, spaces, effects, qubit use and messages; the program is lowered to an
intermediate form in which every search is a route plan and every run of quantum
statements is one scheduled block; the engine executes it on the actor runtime. A program
with a static error does not start. `conforma build` takes the same checked program and
makes a native executable of it instead ([compiling](#compiling-ahead-of-time)).

## Values and types

| Type | Values |
|---|---|
| `Int`, `Float`, `Bool`, `String`, `Unit` | `42`, `0.5`, `true`, `"text"`, the value of a function that returns nothing |
| `Angle` | `90deg`, `1.5rad`; `pi` is a Float, `deg(x)` and `rad(x)` make an angle from a number |
| `Duration` | `50ns`, `20us`, `3ms`, `2s`, and `4dt` (steps of the device clock, see `quantum { dt }`) |
| `Stretch` | a duration the scheduler chooses, see [timing](#timing) |
| `I8 I16 I32 I64`, `U8 U16 U32 U64` | integers of a fixed width, see [integers](#integers-of-a-fixed-width-bytes); `Int` is `I64` |
| `I128`, `U128` | integers of 128 bits, see [128-bit integers](#128-bit-integers-i128-and-u128) |
| `F32`, `F64` | a 32-bit float, see [32-bit floats](#32-bit-floats-f32); `Float` is `F64` |
| `Vec` | `[0.5, 0.5, 0.0]`: a list of numbers |
| `List<T>` | `["a", "b"]`, a list of hits, ... |
| `Array<T, N>` | `[1, 2, 3]`, `[0.0; 4]`: exactly `N` items, `N` known before the program runs, see [arrays](#arrays-of-a-fixed-length) |
| `Bytes` | another name of `List<U8>`: `bytes("text")`, what `read` gives |
| `Map<K, V>` | `["a": 1, "b": 2]`, `[:]`: values by key, in the order the keys were first set; a key is made of integers, Strings and Bools, see [maps](#maps-and-changing-a-value-where-it-is) |
| a `struct`, an `enum` | declared by the program, see [structs and enums](#structs-and-enums) |
| `Option<T>`, `Result<T, E>` | `Some(v)` or `None`; `Ok(v)` or `Err(e)`, see [errors](#missing-values-and-errors) |
| `File` | an open file or a standard stream, see [files](#files-and-streams) |
| `Point<S>` | a point of the space `S` (a unit vector) |
| `Hit<S>` | one search result: `.name`, `.dist`, `.label`, `.entity` |
| `Route<S>` | the state of a search between stages: `.layer`, `.size`, `.refined` |
| `Qubit`, `QReg<N>` | one qubit, a register of `N` qubits |
| `CBit`, `CReg<N>` | the result of measuring a qubit, a register |
| `Actor<A>` | a reference to an actor of the declared type `A` |
| `Future<T>` | the pending reply of an ask |

In a string, `\n` `\t` `\r` `\0` are a line end, a tab, a carriage return and a zero
byte; `\\` and `\"` a backslash and a quote; `\xHH` is one byte given by two hexadecimal
digits, and `\u{20AC}` a character given by its number, stored as UTF-8. Any other
character after a backslash is an error (E0105). A string holds bytes: `len` counts them.

A list literal whose items are all numbers is a `Vec`, and its items are `Float`, unless
the place it goes to says otherwise: `var xs: List<Int> = [1, 2];`, or an argument of a
parameter declared `List<Int>`. `let` infers the type; a type may be written
(`let n: Int = 3;`).

Every value is a value: assigning a list, a map or a struct, passing it to a function or
sending it in a message gives the receiver its own. Nothing is shared, so nothing changes
behind a name. Where a copy would cost, a function takes the caller's own value with
[`inout`](#maps-and-changing-a-value-where-it-is).

```conforma
let quarter = 90deg;
let wait = 1us + 500ns;
print(quarter / 1deg, wait, 10ns / 5ns, int(2us));
print([1, 2, 3], len("abc"), "a" + "b", 7 / 2, 7.0 / 2, 7 % 3);
```

prints

```
90 1.5us 2 2000
[1, 2, 3] 3 ab 3 3.5 1
```

Dividing two angles or two durations gives a number; `int(d)` is a duration in
nanoseconds. `print` writes its arguments separated by one space, numbers with six
significant digits.

Operators, loosest first: `||`, `&&`, `==` `!=`, `<` `<=` `>` `>=`, `~` (conformal
proximity of two points), `|`, `^`, `&`, `<<` `>>`, `+` `-`, `*` `/` `%`, unary `-` `!`
`~` and `try`, then calls, `[index]`, `.field`, and the ask `actor ? Message(...)`. The
`..` of a `for` takes a whole expression on each side. `&&` and `||` do not evaluate
their right side when the left side decides. `==` and `!=` compare whole values: lists item by item, structs field by field,
maps entry by entry.

Built-in functions on plain values: `sqrt sin cos tan asin acos atan exp log abs floor
ceil`, `round(x)` (an Int) and `round(x, decimals)` (a Float), `min max pow`, `int float
str len`, `deg rad`, `dot norm normalize` on vectors and `matvec dots distances` on matrices
(see [math](#math-on-vectors-and-matrices)), `push(list, item)` (a new list with
the item added), `slice(list or string, from, to)`, `assert(condition, message)` and
`fail(message)`. More on numbers - `atan2`, `log2`, the bits of a Float or an integer,
a number as text and back - is in [numbers](#numbers-their-bits-and-their-text).

## Statements

```conforma
let fixed = 3;         // cannot be assigned again
var total = 0;         // can
for i in 0 .. 5 {      // 0, 1, 2, 3, 4
  total = total + i;
}
while (total < 20) {
  total = total * 2;
}
if (total == 20) {
  print("twenty");
} else {
  print(total, fixed);
}
for word in ["a", "b"] {
  print(word);
}
```

`if` and `while` take their condition in parentheses. A block opens a scope; a name
declared in it ends with it. `break` leaves the nearest loop, `continue` goes to its next
round. `x += 1;` and the other `op=` forms (`-= *= /= %= &= |= ^= <<= >>=`) change a
variable, a field, an item or a map entry where it is; `let _ = value;` computes a value
and drops it. A `for` over a list or a map's `keys` walks the list as it was when the
loop started, so the body may change the variable it came from.

## Functions and effects

```conforma
space Map { dim: 3 }

def halfway(a: Point<Map>, b: Point<Map>) -> Float {
  return dist(a, b) / 2;
}

def closest(q: Point<Map>) -> String with approx_route {
  return nearest(Map, q, 1)[0].name;
}

def coin() -> Int with quantum_stochastic {
  let q = qubit();
  h q;
  return int(measure q);
}

def place(name: String, v: Vec) -> Int with actor_io {
  return insert(Map, name, v);
}

place("x", [1.0, 0.0, 0.0]);
place("y", [0.0, 1.0, 0.0]);
let p = point(Map, [0.9, 0.2, 0.0]);
print(round(halfway(p, lookup(Map, "x")), 3), closest(p), coin() < 2);
```

A function's effects are part of its signature. There are four:

| Effect | What needs it |
|---|---|
| (none: the function is pure) | arithmetic, exact geometry (`dist`, `angle`, `point`), gates, `qubit()`, `print` |
| `approx_route` | anything that reads the conformal field or routes through the index: `~`, `cdist`, `pathdist`, `omega`, `hop`, `refine`, `take`, `nearest`, `within`, `arc` |
| `quantum_stochastic` | a random draw: `measure`, `reset`, `expect`, `prob`, `channel`, `q_angle_sim`, `q_swap_kernel` |
| `actor_io` | messages (`!`, `?`, `await`) and everything owned by an actor: `insert`, `update`, `remove`, `lookup`, `exact`, `embed`, `anchor`, `zoom`, `adapt`, `size`, ... |
| `io` | files, directories, the standard streams, the clocks, the environment and random bytes: `open`, `create`, `read`, `write`, `stdin`, `file_size`, `list_dir`, ..., `clock_ns`, `unix_ms`, `env`, `random_bytes` |

A `def` without `with` is pure. A function may only do what its effects allow, including
through the functions it calls; the checker reports the first thing that goes beyond
them (E0401) and says what to add. A handler of an actor has `actor_io` unless it
declares its own list. The top level may do everything.

A function sees its parameters, its own variables, the constants, the declared spaces,
functions and actors - not the variables of the top level. A pure function's answer
therefore depends on its arguments alone.

## Structs and enums

A `struct` is a record with named fields. It is built by position or by name, read and
changed field by field, compared with `==`, and copied when it is assigned.

An `enum` is a value that is one of its variants; a variant may hold values. `match`
takes a value apart, and must have a case for every variant (or `_` for the rest): a
variant added later is an error at every `match` that forgot it (E0311), not a surprise
at run time. `match` works on `Option` and `Result` in the same way.

```conforma
struct Fact {
  subject: String,
  relation: U16,
  weight: Int
}

enum Shape {
  Circle(Float),
  Rect(Float, Float),
  Empty
}

def area(s: Shape) -> Float {
  match (s) {
    Circle(r) => {
      return pi * r * r;
    }
    Rect(w, h) => {
      return w * h;
    }
    Empty => {
      return 0;
    }
  }
}

var f = Fact("water", 3, 5);
f.weight += 10;
let g = Fact(subject: "ice", relation: 3, weight: 9);
print(f, g.subject, f == g);
print(area(Rect(3, 4.5)), round(area(Circle(1)), 3), Empty);
```

prints

```
Fact(subject: water, relation: 3, weight: 15) ice false
13.5 3.142 Empty
```

`match` also takes whole numbers, strings and Bools, by the value written out. A case may
take several values with `|` between them (several variants too, when the case names
none of the values they hold), and a range of whole numbers, `48 .. 58`, whose end is not
part of it - as in `for`. The cases are tried in order and the first that takes the
value runs. A `match` on a number or a string ends with `_`, the case for every other
value; on a Bool, `true` and `false` are enough.

Where a value is used, `match` gives one: each case is then an expression with a `,`
after it instead of a block, and all cases give one type.

```conforma
enum Token {
  Number(Int),
  Word(String),
  Space,
  Newline,
  Other
}

def kind(b: U8) -> String {
  return match (b) {
    48 .. 58 => "digit",
    65 .. 91 | 97 .. 123 => "letter",
    9 | 10 | 32 => "space",
    _ => "other",
  };
}

def width(t: Token) -> Int {
  return match (t) {
    Number(n) => len(str(n)),
    Word(w) => len(w),
    Space | Newline => 1,
    Other => 0,
  };
}

def month(name: String) -> Option<Int> {
  match (name) {
    "january" | "jan" => {
      return Some(1);
    }
    "february" | "feb" => {
      return Some(2);
    }
    _ => {
      return None;
    }
  }
}

let n = 7;
let parity = match (n % 2 == 0) {
  true => "even",
  false => "odd",
};
print(kind(55), kind(104), kind(10), kind(200));
print(width(Number(1024)), width(Word("ice")), width(Newline), month("feb"), month("mai"));
print(str(n) + " is " + parity);
```

prints

```
digit letter space other
4 3 1 Some(2) None
7 is odd
```

A case may have a condition, after `if`: `Level(x) if x < floor => ...`. The condition is
read once the names of the case are bound, and when it does not hold the next case is
tried. A case with a condition takes its variant or its value only when the condition
holds, so it does not count when the checker looks for a case of every value; it stands
before the case of the same variant or value that has none (after it, it would never be
reached: E0311). `_ if ...` takes every value for which its condition holds. The
condition is a Bool (E0302 otherwise).

```conforma
enum Reading {
  Level(Float),
  Missing,
}

def label(r: Reading, floor: Float) -> String {
  return match (r) {
    Level(x) if x < floor => "low",
    Level(x) if x > 2.0 * floor => "high",
    Level(x) => "normal " + str(x),
    Missing => "missing",
  };
}

def size(n: Int) -> String {
  return match (n) {
    0 => "none",
    _ if n < 0 => "less than none",
    _ if n < 10 => "a few",
    _ => "many",
  };
}

print(label(Level(0.5), 1.0), label(Level(3.0), 1.0), label(Level(1.5), 1.0), label(Missing, 1.0));
print(size(0), size(-2), size(3), size(40));
```

prints

```
low high normal 1.5 missing
none less than none a few many
```

A case may look inside the value a variant holds. Inside the parentheses each place has a
pattern of its own: a name, `_`, a value or a range written out, or a variant with what it
holds, at any depth (`Some(Circle(r))`, `Add(Num(0), x)`, `Ok(1 .. 10)`). A name there is
the variant of that name when the value at that place has one (`Dot` in `Some(Dot)`), and
otherwise it names the value. Such a case takes only some of the values of its variant,
so the checker reads the cases of a variant together: a `match` whose cases leave a value
out is E0311, and the message names a value no case takes (`no case for: Some(Dot)`); a
case whose values the cases before it take already is never reached (E0311). A case that
looks inside its variant stands before the case that takes all of it.

```conforma
enum Expr {
  Num(Int),
  Neg(Expr),
  Add(Expr, Expr),
}

def simplify(e: Expr) -> Expr {
  return match (e) {
    Add(Num(0), x) => x,
    Add(x, Num(0)) => x,
    Neg(Neg(x)) => x,
    _ => e,
  };
}

def show(e: Expr) -> String {
  return match (e) {
    Num(n) => str(n),
    Neg(x) => "-" + show(x),
    Add(a, b) => "(" + show(a) + " + " + show(b) + ")",
  };
}

def amount(r: Result<Int, String>) -> String {
  return match (r) {
    Ok(0) => "none",
    Ok(1 .. 10) => "a few",
    Ok(_) => "many",
    Err(message) => message,
  };
}

print(show(simplify(Add(Num(0), Neg(Neg(Num(7)))))), show(simplify(Add(Num(2), Num(3)))));
print(amount(Ok(0)), amount(Ok(4)), amount(Ok(40)), amount(Err("no file")));
```

prints

```
--7 (2 + 3)
none a few many no file
```

A place inside the parentheses may take one of several patterns, with `|` between them
(`Some(1 | 2)`, `Some(Circle(_) | Dot)`, `Ok(0 .. 10 | 100)`), at any depth. The case then
takes the value in one way for each choice: `Some(1 | 2)` is `Some(1) | Some(2)`. A case
takes a value in at most 256 ways; each `|` inside parentheses multiplies them (E0311 past
that).

A case with `|` may name values when each of its ways names the same ones, each of one
type: `Circle(r) | Ring(_, r) => r`. The body reads them from the way that took the
value. A way that names a value the others do not, or names it with another type, is
E0311, and so is a way that the ways and cases before it take already.

```conforma
enum Shape {
  Circle(Float),
  Ring(Float, Float),
  Dot,
}

def outer(s: Shape) -> Float {
  return match (s) {
    Circle(r) | Ring(_, r) => r,
    Dot => 0.0,
  };
}

def kind(o: Option<Shape>) -> String {
  return match (o) {
    Some(Circle(r) | Ring(_, r)) if r > 2.0 => "big",
    Some(Circle(_) | Ring(_, _)) => "round",
    Some(Dot) | None => "none",
  };
}

def size(r: Result<Int, String>) -> String {
  return match (r) {
    Ok(0 | 1 | 2) => "few",
    Ok(3 .. 10 | 100) => "some",
    Ok(_) => "many",
    Err("" | "none") => "no message",
    Err(message) => message,
  };
}

print(outer(Circle(1.5)), outer(Ring(1.0, 3.0)), outer(Dot));
print(kind(Some(Ring(1.0, 3.0))), kind(Some(Circle(1.0))), kind(None));
print(size(Ok(2)), size(Ok(100)), size(Ok(40)), size(Err("none")), size(Err("no file")));
```

prints

```
1.5 3 0
big round none
few some many no message no file
```

A field is of any type that holds data - numbers, strings, lists, maps, other structs
and enums, `Option` - but not a qubit, a file or an actor's future (E0314). A struct may
hold its own type where the chain can end: in a `List`, a `Map` or an `Option`. An enum
may hold itself directly (`Add(Expr, Expr)`). Structs and enums travel in messages and
live in actor state like any other value.

## Missing values and errors

Nothing is thrown and nothing is null. A value that may be missing is an `Option<T>`:
`Some(v)` or `None`. Something that may fail gives a `Result<T, E>`: `Ok(v)` or
`Err(e)`. The caller sees both in the signature and has to look.

`try` in front of an `Option` or a `Result` gives the value inside, or leaves the
function at once with the `None` or the `Err`. The function must itself return an
`Option`, or a `Result` with the same type of error (E0313).

```conforma
def digit(c: String) -> Result<Int, String> {
  let digits = ["0", "1", "2", "3", "4", "5", "6", "7", "8", "9"];
  for i in 0 .. 10 {
    if (digits[i] == c) {
      return Ok(i);
    }
  }
  return Err("not a digit: " + c);
}

def number(cs: List<String>) -> Result<Int, String> {
  var n = 0;
  for c in cs {
    let d = try digit(c);
    n = n * 10 + d;
  }
  return Ok(n);
}

def first_even(ns: List<Int>) -> Option<Int> {
  for n in ns {
    if (n % 2 == 0) {
      return Some(n);
    }
  }
  return None;
}

print(number(["4", "0", "7"]), number(["4", "x"]));
print(first_even([3, 8, 5]), unwrap_or(first_even([3, 5]), -1));
match (number(["1", "2"])) {
  Ok(n) => {
    print("twice:", n * 2);
  }
  Err(why) => {
    print(why);
  }
}
```

prints

```
Ok(407) Err(not a digit: x)
Some(8) -1
twice: 24
```

A `Result` cannot be dropped without a look (E0316): a call whose result is a `Result`
is not a statement by itself. `try f();` passes a failure on, `let _ = f();` says the
outcome does not matter. `is_some is_none is_ok is_err` ask which case a value is,
`unwrap_or(value, otherwise)` gives the inside or the second argument, and `unwrap`
stops the program with an error when the value is the other case. `Ok()` is
the success of a `Result<Unit, E>`.

What still stops a program while it runs is a fault of the program, not of its input: an
index outside a list, a key that a map does not have, a division by zero, `unwrap` of
the wrong case, `assert` and `fail`. It is reported as E0900 with the line, and the
exit status is 1.

## Integers of a fixed width, bytes

`I8 I16 I32 I64` and `U8 U16 U32 U64` wrap in their own width: `U8` 250 plus 10 is 4
(`I128` and `U128`, [below](#128-bit-integers-i128-and-u128), too).
`Int` is `I64`. A literal takes the type the place asks for (`var h: U64 = 0xcbf2...;`),
`u8(x)`, `u16(x)`, `u32(x)`, `u64(x)`, `i8(x)`, `i16(x)`, `i32(x)` and `int(x)` (for `I64`)
convert and wrap, and two different widths do not mix without a conversion.
`& | ^ ~ << >>` work on the bits; `>>` of a signed integer keeps the sign.
Literals may be written in hexadecimal.

`Bytes` is `List<U8>`. `bytes(text)` gives the UTF-8 bytes of a string, `text(bytes)`
the string of them, `slice(data, from, to)` a part.

```conforma
def fnv1a(data: Bytes) -> U64 {
  var h: U64 = 0xcbf29ce484222325;
  for b in data {
    h = (h ^ u64(b)) * 0x100000001b3;
  }
  return h;
}

var small: U8 = 250;
small += 10;
let wide: U32 = 0xdeadbeef;
print(small, wide >> 16, wide & 0xff, ~u8(1), 1 << 40);
print(fnv1a(bytes("hello")), text(slice(bytes("conformal"), 0, 4)));
```

prints

```
4 57005 239 254 1099511627776
11831194018420276491 conf
```

## Numbers: their bits and their text

These are built into the language, like `sqrt`, and need no `import`. They are the same
in the interpreter, in a compiled program and in WebAssembly: a Float is an IEEE 754
double, and each function gives what the C library's function of that name gives.

| Function | Gives |
|---|---|
| `atan2(y, x)` | the angle of the point (x, y) from the x axis, in radians, -pi .. pi |
| `hypot(x, y)` | the square root of x² + y², without overflow on the way |
| `fmod(x, y)` | the remainder of x / y with the sign of x (`%` is for integers) |
| `log2(x)`, `log10(x)` | logarithms to the base 2 and 10 |
| `is_finite(x)`, `is_nan(x)` | a `Bool`: neither an infinity nor not a number; not a number |
| `mantissa(x)`, `exponent(x)` | the parts of x = mantissa · 2^exponent, the mantissa's size in 0.5 .. 1, the exponent an `Int`; 0, an infinity and not a number give themselves and 0 |
| `ldexp(x, e)` | x · 2^e, exact where the result fits a Float |
| `float_bits(x)` | the 64 bits of a Float as a `U64` |
| `float_from_bits(b)` | the Float of 64 bits: the reverse |
| `count_ones(n)` | how many bits of an integer are 1, as an `Int` |
| `leading_zeros(n)`, `trailing_zeros(n)` | how many bits are 0 above the highest 1, below the lowest 1; of 0, the width |
| `rotate_left(n, by)`, `rotate_right(n, by)` | the bits turned round by `by` places (any `Int`, a negative one turns the other way), in the type of `n` |
| `str(x, digits)` | a number as text with `digits` significant digits (C's `%.*g`), 1 .. 17: 17 gives every Float back through `parse_float` |
| `shortest(x)` | a number as text with the fewest significant digits that give the same Float back through `parse_float`, written as `str(x, digits)` writes them: `shortest(0.1)` is `0.1`, `shortest(1.0 / 3.0)` is `0.3333333333333333`, `shortest(100.0)` is `1e+02`; an infinity is `inf` |
| `fixed(x, decimals)` | a number as text with `decimals` digits after the point (C's `%.*f`), 0 .. 40; a value that comes out as zero has no minus sign |
| `parse_float(s)` | the Float a text writes, as an `Option`: digits with a point and an exponent (`-1.5e-3`, `.5`, `5.`), or `inf`, `infinity` or `nan` in any case, after an optional sign; `None` for anything else, spaces included. Too large a number is an infinity, too small one 0 |

The bit functions count in the width of the type: a `U8` has 8 bits, an `I16` 16, an
`Int` 64; a signed integer counts the bits of its two's complement. `print` and `str(x)`
write six significant digits; `str(x, 17)` writes all a Float holds, and `shortest(x)` no
more digits than that takes.

```conforma
let flags: U8 = 0x16;
print(count_ones(flags), leading_zeros(flags), trailing_zeros(flags), rotate_left(flags, 3));
let x = 1234.5678;
print(float_bits(1.0), mantissa(x), exponent(x), ldexp(mantissa(x), exponent(x)) == x);
print(atan2(1.0, -1.0), hypot(5, 12), fmod(-7.5, 2.0), log2(4096), is_nan(fmod(1.0, 0.0)));
print(str(x, 3), str(0.1, 17), fixed(x, 2), fixed(-0.004, 2));
print(parse_float("-2.5e3"), parse_float("1,5"), parse_float(str(x, 17)) == Some(x));
```

prints

```
3 3 1 176
4607182418800017408 0.602816 11 true
2.35619 13 -1.5 12 true
1.23e+03 0.10000000000000001 1234.57 0.00
Some(-2500) None true
```

## 32-bit floats: F32

`F32` is the IEEE 754 single: 24 bits of mantissa (about 7 decimal digits), the largest
about 3.4e38. It takes half the room of a `Float` in a list, a struct or a packed record,
and it is C++'s `float`: a compiled program holds an F32 as one.

- `+ - * /`, `-x` and the comparisons work on two F32 values and round the result to 32
  bits after each step, as C++ does on two floats. The interpreter works a step out as a
  Float and rounds it; for `+ - * /` and `sqrt` that is the same result, bit for bit.
- An F32 does not mix with a Float, an `Int` or an integer of a fixed width by itself:
  `f32(x)` converts a number (or a `Bool`) to the nearest F32, by way of a Float;
  `float(x)` and `int(x)` convert back. `%` is for integers; `fmod(x, y)` takes two F32.
- A literal beside an F32 is an F32, and so is each part of an expression of literals
  (`let third: F32 = 1 / 3.0;`): each literal is the nearest F32, which is to be finite
  (E0102 otherwise).
- The math functions give an F32 for an F32 (two F32 for those of two numbers): `sqrt`,
  `exp`, `log`, `log2`, `log10`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `abs`,
  `min`, `max`, `pow`, `atan2`, `hypot`, `fmod`, `round(x, decimals)`, `mantissa`,
  `ldexp`; each is worked out as a Float and rounded. `floor`, `ceil`, `round(x)` and
  `exponent` give an `Int`, `is_finite` and `is_nan` a `Bool`, `str` and `fixed` text.
- `f32_bits(x)` gives the 32 bits of an F32 as a `U32`, `f32_from_bits(b)` the F32 of
  them. Packed, an F32 is four bytes, low byte first.
- `F32` has the traits `Number` and `Ordered`, so a function with a `T: Number` takes it;
  it is not a map key, as a Float is not. `print` and `str(x)` write six significant
  digits, as for a Float; `str(x, 9)` writes all an F32 holds.

```conforma
let a: F32 = 0.1;
let b: F32 = 0.2;
let c = a + b;
print(c == 0.3, str(c, 9), str(float(a) + float(b), 17), f32_bits(c));
var acc: F32 = 0;
for i in 0 .. 10 {
  acc += 0.1;
}
let big: F32 = 16777216;
print(str(acc, 9), str(big + 1.0, 9), str(sqrt(f32(2)), 9), pack(f32(1.0)));
let xs: List<F32> = [0.5, 1.25, 2];
print(xs, len(pack(xs)), f32(1.0e-50), float(f32(0.1)) == 0.1);
```

prints

```
true 0.300000012 0.30000000447034836 1050253722
1.00000012 16777216 1.41421354 [0, 0, 128, 63]
[0.5, 1.25, 2] 13 0 false
```

## 128-bit integers: I128 and U128

`I128` and `U128` are integers of 128 bits, with a sign and without one: exact products
of two 64-bit numbers, sums of squares that would overflow an `Int`, identifiers and
hashes of 128 bits. A compiled program holds them as the compiler's `__int128` and
`unsigned __int128`.

- They work as the other widths do: `+ - * / %` wrap around in 128 bits, `& | ^ ~ << >>`
  work on the bits (a shift by 128 places or more is a run-time error), the comparisons,
  `min`, `max`, the bit functions (`count_ones`, `leading_zeros`, `trailing_zeros`,
  `rotate_left`, `rotate_right`) and `match` on values and ranges take them.
- A literal beside one is one, up to 39 digits (or 32 hexadecimal ones):
  `let top: U128 = 0xffffffffffffffffffffffffffffffff;`. Written alone, a literal of
  more than 64 bits is an error (E0102), since an `Int` holds 64.
- They do not mix with another number by themselves. `i128(x)` and `u128(x)` convert an
  integer or a `Bool`: an `Int` carries its sign up (`u128(-1)` is the largest `U128`), a
  `U64` does not. `int(x)` and `u64(x)` keep the low 64 bits, `float(x)` gives the nearest
  Float.
- They have the traits `Number`, `Ordered`, `Integer` and `Key`: a generic function takes
  them, and a map is keyed by them. Packed, each is a varint of up to 19 bytes (an `I128`
  in the zigzag form, as an `Int`).

```conforma
let top: U128 = 0xffffffffffffffffffffffffffffffff;
let big: I128 = 3037000500;
print(top, top + 1, big * big * big, -big * big > 0);
let one: U128 = 1;
print(one << 100, count_ones(top), leading_zeros(one), int(top), u64((one << 64) + 7));
var seen: Map<U128, String> = map();
seen[one << 64] = "far";
let xs: List<I128> = [-1, 170141183460469231731687303715884105727];
print(seen, len(pack(xs)), i128(top), u128(-2));
```

prints

```
340282366920938463463374607431768211455 0 28011385488055777750125000000 false
1267650600228229401496703205376 128 127 -1 7
{18446744073709551616: far} 21 -1 340282366920938463463374607431768211454
```

## Maps, and changing a value where it is

`Map<K, V>` maps keys to values. A key is an integer, a `String` or a `Bool`, or a struct,
an enum, an `Option`, a `Result` or a `List` made of them all the way down (`Bytes` is a
`List<U8>`): it is hashed and compared part by part. A `Float` is not a key, nor is anything
that holds one, a function or a map (E0302, which names the part). `m[k] = v` sets an
entry, `m[k]` reads one that is there (a missing key stops the program; ask first with
`has(m, k)`, or use `get(m, k)`, which gives an `Option`), `erase(m, k)` removes one and
says whether it was there, `keys(m)` and `values(m)` are lists, `len(m)` the number of
entries. Entries keep the order in which their keys were first set, in both back ends,
so a program prints the same on every run.

A map is written with its entries, `["http": 80, "https": 443]`, and an empty one as
`[:]` (`map()` is the same). The keys have one type and the values one: an `Int` among
`Float`s becomes a `Float`, and a key or a value that only its place can type - `None`,
`[:]` - takes the type of the others (`["a": Some(1), "b": None]`). Where the place says
the type (`let e: Map<Int, String> = [:];`, a parameter, a result), the entries take it;
`[:]` alone, with nothing to say what it holds, is E0312. Keys and values are worked out
in the order they are written, each key before its value; a key written twice keeps its
first place and its last value, as two `m[k] = v` would.

```conforma
struct Cell {
  row: Int,
  col: Int
}

let ports = ["http": 80, "https": 443];
let grid = [Cell(0, 0): "start", Cell(2, 1): "goal"];
let found: Map<String, Option<Int>> = ["a": Some(1), "b": None];
var tally = ["b": 1, "a": 2, "b": 3];
tally["c"] = 0;
print(ports["https"], grid[Cell(2, 1)], found, tally, len([[1: 2], [:]]));
```

prints

```
443 goal {a: Some(1), b: None} {b: 3, a: 2, c: 0} 2
```

Lists and maps are changed where they are: `append(list, item)`, `pop(list)` (the last
item), `clear(list or map)`, `erase(map, key)`, and assignment to an item, a field or an
entry at any depth (`shelf.facts[0].weight += 10;`). These take a variable, a field, an
item or an entry as their first argument, and stand alone in their statement (E0315).

A function that should change the caller's value declares the parameter `inout`; the
call says `inout` too. The function then works on the caller's own list, map, struct or
number: nothing is copied in, nothing is copied back.

```conforma
struct Tally {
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
print(seen["b"], len(seen), keys(seen), get(seen, "z"));
let gone = erase(seen, "a");
print(gone, has(seen, "a"));
```

prints

```
Tally(count: 2, names: [b, b]) 2 [b, a] None
true false
```

The rules of `inout` (E0320) keep one owner at a time: the argument is a variable, a
field, an item or an entry; one call does not hold the same variable twice; a call with
an `inout` argument is the statement, or the whole value of a `let`, an assignment, a
`return` or a condition; messages never carry `inout` (an actor's state is changed by
its own handlers only). The interpreter moves the value into the call and back, a
compiled program passes a reference.

Reading never copies the container either: `m[k]`, `has(m, k)`, `len(xs)`, `xs[i].field`
and a value passed to a function that only reads it are served where the value sits.
What is copied is what the program asks for: `let ys = xs;`. A compiled program copies
even that only when `xs` is read again afterwards (see [Compiling ahead of
time](#compiling-ahead-of-time)).

## Arrays of a fixed length

`Array<T, N>` holds exactly `N` items of the type `T`, and `N` is known before the program
runs: a whole number or a whole-number constant (`Array<U32, 8>`, `Array<Float, DIM>`), 0 to
65536. `[x; N]` is `N` copies of `x`, which is worked out once; its `N` may also be operators
on numbers and constants (`[0.0; DIM * 2]`). A list written with its items, where an array
is wanted, has `N` of them (E0302).

An array is read as a list is - `a[i]`, `len(a)`, `for x in a`, `slice(a, from, to)` - and
its items change where they are (`a[i] = v`, `a[i] += 1`, `inout a[i]`), but its length
never does: `append`, `pop` and `clear` refuse it (E0302). It goes where a list of its items
is wanted, as a copy (`let xs: List<Float> = a;`, a parameter `List<T>` of a generic
function, `push(a, x)` and `slice`, which give lists), but a list is never an array, nor is
an array of another length: their lengths are not known to be `N`. An index known before
the run is checked then (E0328); any other when the program runs, as a list's is.

A compiled program holds an array where it is, as a `std::array`: in a variable, a field
or another array, with nothing allocated, and a copy is a copy of the items. `pack` writes
the items alone, with no count: the type says how many.

```conforma
const DIM = 3;

struct Body {
  at: Array<Float, DIM>,
  hits: Array<U8, 4>,
}

def moved(b: Body, by: Array<Float, DIM>) -> Body {
  var out = b;
  for i in 0 .. DIM {
    out.at[i] += by[i];
  }
  return out;
}

def main() {
  var b = Body([0.0; DIM], [0; 4]);
  b.hits[2] = 7;
  let m = moved(b, [1, 2, 3]);
  let items: List<Float> = m.at;
  print(m.at, b.at, b.hits, len(pack(m)), push(items, 4), slice(m.at, 1, 3));
}
```

prints

```
[1, 2, 3] [0, 0, 0] [0, 0, 7, 0] 28 [1, 2, 3, 4] [2, 3]
```

## Functions of a type

A function can belong to a type: `def Account.deposit(...)` is the function `deposit` of
`Account`. It is called on a value, `a.deposit(1250)`, and the value in front is its
first argument. When the first parameter is `inout`, the call changes the value in front
where it is; that value is then a variable, a field, an item or an entry, as for any
`inout` argument. A function with nothing in front (`def Account.open(owner: String)`)
is called on the type: `Account.open("ada")`. Every function of a type can be called
that way: `a.deposit(5)` is `Account.deposit(inout a, 5)`.

The types that own functions are the structs, the enums, and the built-in types that
take no parameter: `Int`, `Float`, `Bool`, `String`, `Bytes`, `Vec`, `Angle`,
`Duration`, `File` and the integers of a fixed width (E0321).

`x.name(args)` is also a way to write `name(x, args)`: when the type of `x` has no
function `name` of its own, the function or the built-in of that name is called with `x`
first. So `xs.len()`, `m.has(key)`, `xs.append(3)` and `text.slice(0, 3).len()` read
from left to right. A type's own function comes before a built-in of the same name.

```conforma
struct Account {
  owner: String,
  cents: Int,
  log: List<String>
}

def Account.open(owner: String) -> Account {
  return Account(owner, 0, []);
}

def Account.deposit(inout a: Account, cents: Int) {
  a.cents += cents;
  a.log.append("in " + cents.str());
}

def Account.withdraw(inout a: Account, cents: Int) -> Result<Int, String> {
  if (cents > a.cents) {
    return Err(a.owner + " has only " + a.cents.str());
  }
  a.cents -= cents;
  a.log.append("out " + cents.str());
  return Ok(a.cents);
}

def Account.rich(a: Account) -> Bool {
  return a.cents >= 1000;
}

def Int.euros(cents: Int) -> String {
  return (cents / 100).str() + "." + (cents % 100 + 100).str().slice(1, 3);
}

var a = Account.open("ada");
a.deposit(1250);
let left = a.withdraw(300);
let refused = a.withdraw(5000);
print(left, refused);
print(a.cents.euros(), a.rich(), a.log.len(), a.log);

var book: Map<String, Account> = map();
book["bo"] = Account.open("bo");
book["bo"].deposit(75);
Account.deposit(inout book["bo"], 5);
print(book["bo"].cents.euros(), book.has("bo"), book.keys().len());
```

prints

```
Ok(950) Err(ada has only 950)
9.50 false 2 [in 1250, out 300]
0.80 true 1
```

Nothing is hidden in such a call: there is no implicit receiver, no inheritance and
nothing looked up while the program runs. The checker settles which function a call
means from the type of the value in front, and both back ends call that function
directly.

## Functions with type parameters

A function can leave types open: `def largest<T>(xs: List<T>, least: T) -> T` works on
a list of anything, and gives back one of its items. The names between `<` and `>` stand
for types in the parameters, the result and the body.

A call does not write the types: they are told from the arguments. The first argument
whose parameter names a type decides it (a bare number comes last, so `largest(raw, 0)`
on `Bytes` is a call with `U8`); the other arguments are then checked against it like
those of any function. A name that no argument tells is told by the place the result
goes to, when the result names it and that place has a type: `let xs: List<Int> =
empty();` for a `def empty<T>() -> List<T>`. A call that leaves a name open either way -
`first([])` alone, `let xs = empty();` - is an error (E0322).

The body is checked once, where it is written, for whatever types it will be used with.
Each name stands for a type of its own, of which the body knows only what every type
shares: a value of it is copied, compared with `==` and `!=`, printed, and kept in a
list, a map, an `Option` or a struct. Anything more - ordering it with `<`, adding, a
function of its type - is asked for with a trait, as `T: Ordered` above (see "Traits").
A body that does more with a `T` than its traits give is an error at that line (E0302),
whether the function is called or not; a call then only has to give types that have
what the names ask for (E0324).

For each set of types a function is used with, the checker makes one ordinary function:
a copy with the types put in, named after them (`largest<U8>`, `get_or<String, Int>`).
Both back ends run or compile those: a compiled `largest<U8>` works on bytes, not on
boxed values. The copy is checked again, which finds the two things the check of the
body cannot know: `==` on a type that holds a function (a function is never compared),
and a type that is no key where a name is the key of a map. Either is an error at the
line of the body, naming the copy, with a note at the call that asked for it.

```conforma
def largest<T: Ordered>(xs: List<T>, least: T) -> T {
  var best = least;
  for x in xs {
    if (x > best) {
      best = x;
    }
  }
  return best;
}

def sort<T: Ordered>(inout xs: List<T>) {
  var i = 1;
  while (i < xs.len()) {
    var j = i;
    while (j > 0 && xs[j] < xs[j - 1]) {
      let kept = xs[j];
      xs[j] = xs[j - 1];
      xs[j - 1] = kept;
      j -= 1;
    }
    i += 1;
  }
}

def get_or<K, V>(m: Map<K, V>, key: K, otherwise: V) -> V {
  if (m.has(key)) {
    return m[key];
  }
  return otherwise;
}

var words = ["pear", "apple", "fig"];
words.sort();
var raw: Bytes = bytes("conforma");
sort(inout raw);
var ages: Map<String, Int> = map();
ages["ada"] = 36;
print(words, largest(words, ""), raw[0], largest(raw, 0), largest([2.5, 9.25], 0.0));
print(ages.get_or("ada", 0), get_or(ages, "zed", -1));
```

prints

```
[apple, fig, pear] pear 97 114 9.25
36 -1
```

A function of a type takes type parameters in the same way (`def Tally.pick<T>(...)`),
and `xs.sort()` is the call `sort(inout xs)`. A function with type parameters that is
never called is checked all the same.

## Structs and enums with type parameters

A struct or an enum can leave types open as well: `struct Pair<A, B>` holds two values of
any two types, `enum Tree<T>` is a tree of anything. Where one is written as a type, the
types are written with it: `Pair<Int, String>`, `List<Tree<String>>`,
`Tree<Pair<Int, Int>>`.

A value is built as that of any struct or enum, without the types: `Pair(1, "one")`,
`Node(Leaf, 3, Leaf)`. Which `Pair` or `Tree` it is, the place the value goes to says,
when that place has a type - a declared variable, a parameter, a field, the result of the
function. Otherwise the values say it, the first that names a type deciding it as for a
function. So `let t: Tree<Int> = Leaf;` is an empty tree of integers and `let half:
Pair<Float, Tree<Int>> = Pair(1, Leaf);` holds 1.0 and such a tree, while `let t = Leaf;`
says nothing about `T` and is an error (E0322).

For each set of types the checker makes one ordinary struct or enum, as it makes one
function: a `Pair<Int, String>` is a struct of an Int and a String - laid out as that in a
compiled program, with no boxed values - and a different type from a `Pair<String, Int>`.
`print` shows a value as it is built. A function takes type parameters to work on all of
them (`zip` below), and a function of the type is declared on the name alone: `def
Tree.insert<T>(tree: Tree<T>, value: T)`, called `words.insert(w)`.

```conforma
struct Pair<A, B> {
  first: A,
  second: B
}

enum Tree<T> {
  Leaf,
  Node(Tree<T>, T, Tree<T>)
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

def Tree.walk<T>(tree: Tree<T>, inout out: List<T>) {
  match (tree) {
    Leaf => {
    }
    Node(left, here, right) => {
      left.walk(inout out);
      out.append(here);
      right.walk(inout out);
    }
  }
}

def zip<A, B>(xs: List<A>, ys: List<B>) -> List<Pair<A, B>> {
  var out: List<Pair<A, B>> = [];
  var i = 0;
  while (i < xs.len() && i < ys.len()) {
    out.append(Pair(xs[i], ys[i]));
    i += 1;
  }
  return out;
}

var words: Tree<String> = Leaf;
for w in ["pear", "apple", "fig"] {
  words = words.insert(w);
}
var sorted: List<String> = [];
words.walk(inout sorted);
let depths: List<Int> = [3, 7, 12];
let table = zip(sorted, depths);
let half: Pair<Float, Tree<Int>> = Pair(1, Leaf);
print(sorted, words);
print(table[1], table[1].second + 1, half, half.second == Leaf);
```

prints

```
[apple, fig, pear] Node(Node(Leaf, apple, Node(Leaf, fig, Leaf)), pear, Leaf)
Pair(first: fig, second: 7) 8 Pair(first: 1, second: Leaf) true
```

The types one is used with are types that hold data, as a field's are (E0302). The rules
of a struct and an enum hold for each one made: a struct that would hold its own type in
every value is an error (E0314), and so is an enum that needs a larger type at every level
(`More(Grow<List<T>>)`, E0322). A variant's name is still declared once in a program, and
a struct or an enum with type parameters that is never used is read but not checked. Its
type parameters may ask for traits (see "Traits"); an actor takes no type parameters.

## Traits

A name that stands for a type may ask something of its type. A **trait** says what: it
lists functions, with what each takes and gives, and `Self` stands for the type that has
the trait.

A type has a trait when it has each of those functions as a function of its own
(`def Circle.area(c: Circle) -> Float`): the same parameters, the same `inout` marks, the
same result, and no effect that the trait's function does not name. Nothing more is
written - having the functions is having the trait. A struct, an enum, a struct or an
enum with type parameters, and the types of the language that take functions (`Int`,
`String`, ...) can all have one.

`<T: Shape>` asks for the trait; `+` asks for several (`<T: Shape + Named>`). A function,
a struct and an enum can ask. A use with a type that does not have the trait is an error
at that use - the call, or the type as it is written - and says which function is
missing or differs (E0324).

Three traits belong to the language for the operators: a type is `Ordered` when two of
its values are compared with `<`, `<=`, `>` and `>=` (the whole numbers, `Float`, `F32`,
`String`, `Duration`, `Angle`); a `Number` when `+`, `-`, `*` and `/` on two of its values
give one more and `-x` is its negative (the whole numbers, `Float` and `F32`); and an `Integer`
when `%`, the bit operators `&`, `|`, `^`, `~` and the shifts `<<`, `>>` work on it too
(`Int` and the integers of a fixed width). Every `Integer` is a `Number` and every
`Number` is `Ordered`, so a `T: Number` is also compared. Both sides of an operator are
of the one type: a `T` does not mix with an `Int`. A whole number from 0 to 127 written
where a `T: Number` goes is a `T` (`var total: T = 0;`), since it fits every such type,
an `I8` and a `U8` too; a number with a decimal point is not.

A fourth is for maps: a type is a `Key` when it can be a map's key - an integer, a
`String`, a `Bool`, or a struct, an enum, an `Option`, a `Result` or a `List` made of
them (every `Integer` is one). `struct Set<T: Key>` of `std:set` asks for it, so
`Set<Float>` is refused where it is written.

```conforma
trait Shape {
  def area(s: Self) -> Float;
  def scaled(s: Self, by: Float) -> Self;
}

trait Named {
  def name(x: Self) -> String;
}

struct Circle {
  r: Float,
}

struct Square {
  side: Float,
}

def Circle.area(c: Circle) -> Float {
  return 3.0 * c.r * c.r;
}

def Circle.scaled(c: Circle, by: Float) -> Circle {
  return Circle(c.r * by);
}

def Circle.name(c: Circle) -> String {
  return "circle";
}

def Square.area(s: Square) -> Float {
  return s.side * s.side;
}

def Square.scaled(s: Square, by: Float) -> Square {
  return Square(s.side * by);
}

def Square.name(s: Square) -> String {
  return "square";
}

def total<T: Shape>(xs: List<T>) -> Float {
  var sum = 0.0;
  for x in xs {
    sum += x.area();
  }
  return sum;
}

def describe<T: Shape + Named>(x: T) -> String {
  return x.name() + " of area " + str(x.scaled(2.0).area());
}

def largest_of<T: Ordered>(xs: List<T>, least: T) -> T {
  var best = least;
  for x in xs {
    if (x > best) {
      best = x;
    }
  }
  return best;
}

def sum_of<T: Number>(xs: List<T>, zero: T) -> T {
  var all = zero;
  for x in xs {
    all = all + x;
  }
  return all;
}

struct Sorted<T: Ordered> {
  items: List<T>,
}

print(total([Circle(1.0), Circle(2.0)]), total([Square(2.0)]));
print(describe(Circle(1.0)), describe(Square(1.5)));
let ns: List<Int> = [3, 9, 4];
print(largest_of(ns, 0), largest_of(["pear", "apple"], ""), sum_of(ns, 0), sum_of([1.5, 2.25], 0.0));
let kept: Sorted<Int> = Sorted(ns);
print(kept.items.len());
```

prints

```
15 4
circle of area 12 square of area 9
9 pear 16 3.75
3
```

`total([1, 2])` is an error at that call: `T` of `total` asks for `Shape`, and Int does
not have it: it has no function `area`. So is `Sorted<Circle>`, where it is written.

A function of the type with the type in front is called through the name: with
`trait Fresh { def fresh() -> Self; }`, a `def make<T: Fresh>(like: T) -> T` returns
`T.fresh()`.

A trait is read by the checker and leaves nothing in the program. The body of `total` is
checked once, where `T` is a type that has `area` and `scaled` and nothing else; then for
each set of types the function is made once, and `x.area()` in it is a plain call of
`Circle.area`. A value is not kept "as a `Shape`": a list holds one type of shape, and
nothing is looked up while the program runs.
`private trait` is known in its own file; a trait of a file imported by name is written
`shapes.Shape`.

## Functions handed to functions

A parameter can take a function: `def keep<T>(xs: List<T>, test: Fn(T) -> Bool)`. The
type `Fn(A, B) -> R` says what the function is called with and what it gives; without
`-> R` it gives nothing. Inside, the parameter is called like any function: `test(x)`.

What is handed in is one of three things:

- the name of a function: `keep(readings, is_high)`, or `Reading.place_of` for a function
  of a type;
- a `fn` written in place: `fn(r) => r.level < floor` gives the value of one expression,
  `fn(r: Reading) -> Bool { ... }` has a body with statements and `return`. Types left
  out are taken from the parameter the `fn` is given to; the result of a `=>` form may
  be what tells an open type (`collect(xs, fn(x) => x.str())` gives a `List<String>`);
- a function parameter of the function around the call, handed on.

A `fn` reads and changes the variables of the function around it. Of a variable it only
reads it takes a copy when the call is made. A variable it changes - assigns to, appends
to, hands on with `inout` - must be a `var` there (E0307), and is lent to the `fn` for
the length of the call, the way an `inout` argument is: the call that hands the `fn` in
stands on its own, and nothing else in that call uses the variable, neither another
argument nor another `fn` (E0320). A `fn` may do what the function around it may do, and
a function made for an `io` function needs `io` from its caller like any other (E0401).

Functions handed in are settled before the program runs. For each function handed in,
the checker makes one copy of the function that takes it, with every call of the
parameter turned into a direct call (`keep<Reading, is_high>`); what a `fn` uses from the
function around it travels as ordinary arguments, a copy of what it reads and, `inout`,
the variable it changes. So the interpreter runs plain calls, and the compiled program
calls typed C++ functions the C++ compiler can put in line. A function that changes an
argument where it is (`inout`) is not handed in (E0323). To keep a function in a
variable or a field, or to give one back, see the next section.

```conforma
struct Reading {
  place: String,
  level: Int,
}

def keep<T>(xs: List<T>, test: Fn(T) -> Bool) -> List<T> {
  var out: List<T> = [];
  for x in xs {
    if (test(x)) {
      out.append(x);
    }
  }
  return out;
}

def collect<T, U>(xs: List<T>, f: Fn(T) -> U) -> List<U> {
  var out: List<U> = [];
  for x in xs {
    out.append(f(x));
  }
  return out;
}

def fold<T, A>(xs: List<T>, start: A, step: Fn(A, T) -> A) -> A {
  var acc = start;
  for x in xs {
    acc = step(acc, x);
  }
  return acc;
}

def each<T>(xs: List<T>, f: Fn(T)) {
  for x in xs {
    f(x);
  }
}

def sort_by<T>(inout xs: List<T>, less: Fn(T, T) -> Bool) {
  var i = 1;
  while (i < xs.len()) {
    var j = i;
    while (j > 0 && less(xs[j], xs[j - 1])) {
      let kept = xs[j];
      xs[j] = xs[j - 1];
      xs[j - 1] = kept;
      j -= 1;
    }
    i += 1;
  }
}

def Reading.place_of(r: Reading) -> String {
  return r.place;
}

def is_high(r: Reading) -> Bool {
  return r.level > 40;
}

var readings = [Reading("dam", 71), Reading("weir", 18), Reading("lock", 44)];
let floor = 20;
print(readings.keep(is_high).collect(Reading.place_of), readings.keep(fn(r) => r.level < floor).len());
readings.sort_by(fn(a, b) => a.level < b.level);
print(readings.collect(fn(r) => r.place + ":" + r.level.str()));
print(fold(readings, 0, fn(sum, r) => sum + r.level), fold(readings, "", fn(text: String, r: Reading) -> String {
  if (text == "") {
    return r.place;
  }
  return text + "," + r.place;
}));
var above = 0;
var places: List<String> = [];
readings.each(fn(r) {
  if (r.level > 40) {
    above += 1;
    places.append(r.place);
  }
});
print(above, places);
```

prints

```
[dam, lock] 1
[weir:18, lock:44, dam:71]
133 weir,lock,dam
2 [lock, dam]
```

A function with open types of its own is handed in through a `fn` that calls it:
`collect(rows, fn(row) => largest(row, 0))`. Like any function with type parameters, one
that takes functions is checked once where it is written - there, a parameter that takes
a function holds one, which is called, handed on or kept - and made for each set of
functions it is used with, which bring their effects along.

## Functions kept as values

`Fn(A, B) -> R` is also the type of a value: of a variable, a field, an item of a list or
a map, the value of a variant, the result of a function. Such a value is a function and a
copy of each variable it reads, taken when the value is made. It is made from:

- the name of a function: `let d: Fn(Int) -> Int = double;`, `Tally.size`;
- a `fn`: `fn(x) => x + n` takes a copy of `n`. Its parameter types are written or come
  from the place it goes to; the place, or the body, tells what it gives and may do;
- a function with type parameters, where the place says the types:
  `let m: Fn(Int, Int) -> Int = largest;`;
- a function handed to the function around it, kept as it is.

It is called like a function: `f(x)`, `b.on_click(x)` for a field (when the type has no
function of that name, which is called instead), `steps[i](x)`, `adder(1)(2)`.

Effects are part of the type: `Fn(String) with io` may do `io`, and calling it needs
`io`. A pure function fits where one with effects is taken, not the other way round
(E0302). `with` after a function type belongs to that type; where a `def` with effects
gives back a pure function, parentheses say so: `def make() -> (Fn(Int) -> Int) with io`.

What cannot be kept is E0325: a `fn` that changes a `var` of the function around it
(it is lent the variable for one call, and a kept value outlives the call), a function
with `inout` parameters, one that takes or gives a qubit or a file. A value that holds a
function does not travel in a message and is not actor state, is not packed, is not a
map's key, and is not compared: `==` on it is an error, and a function prints as `<fn>`.

A variable that holds a function can be handed to a parameter of type `Fn(...)`: one
copy of the function that takes it is made per function type, and it calls through the
value. Any other expression of a function type there goes into a variable first (E0323).
In the compiled program a kept function is a small object holding a pointer to the code
and the copied values; calling it is a call through that pointer.

```conforma
struct Button {
  label: String,
  on_click: Fn(Int) -> Int,
}

def double(x: Int) -> Int {
  return x * 2;
}

def adder(n: Int) -> Fn(Int) -> Int {
  return fn(x) => x + n;
}

def run_all(fs: List<Fn(Int) -> Int>, start: Int) -> Int {
  var acc = start;
  for f in fs {
    acc = f(acc);
  }
  return acc;
}

def keep(xs: List<Int>, test: Fn(Int) -> Bool) -> List<Int> {
  var out: List<Int> = [];
  for x in xs {
    if (test(x)) {
      out.append(x);
    }
  }
  return out;
}

let k = 10;
let steps = [double, adder(3), fn(x) => x * k];
print(run_all(steps, 1), steps[1](1), adder(1)(2));
let b = Button("ok", fn(x) => x - 1);
print(b.label, b.on_click(5), b);
var table: Map<String, Fn(Int, Int) -> Int> = map();
table["add"] = fn(a, b) => a + b;
table["max"] = fn(a, b) => match (a > b) {
  true => a,
  false => b,
};
print(table["add"](2, 3), table["max"](2, 3));
let even = fn(x: Int) => x % 2 == 0;
let xs: List<Int> = [1, 2, 3, 4];
print(keep(xs, even), xs.keep(fn(x) => x > 2));
```

prints

```
50 4 3
ok 4 Button(label: ok, on_click: <fn>)
5 3
[2, 4] [3, 4]
```

## Several files, constants, main

`import "path.conforma";` joins another file's declarations to the program. The path is
taken from the directory of the file that holds the import; a file imported from several
places is read once. An imported file holds declarations only (E0212). Declarations are
known in every file, in whatever order they are written, and every diagnostic names its
own file and line.

```
// main.conforma
import "lib/geometry.conforma";

def main() -> Int {
  print(area(Rect(3.0, 4.0)), LIMIT);
  return 0;
}
```

Two things keep a name out of the way of the other files.

`private` in front of a `def`, a `const`, a `struct` or an `enum` makes it known in its
own file only. Another file may declare the same name, and each file means its own. The
variants of a `private enum` go with it; a `private def Tally.note(...)` is a function of
the type that only its own file calls.

`private` in front of a field of a struct keeps the field to the file that declares the
struct: there it is read, changed and built like any other; in another file reading it,
changing it, or building the struct (which names every field) is E0326. The struct
itself, its other fields, its functions, `==`, `print` and `pack` work everywhere. A file
keeps what holds its values together this way, and offers functions that keep it so:

```conforma
struct Tally {
  private counts: Map<String, Int>,
  private total: Int,
}

def Tally.new() -> Tally {
  return Tally(counts: map(), total: 0);
}

def Tally.note(inout t: Tally, word: String) {
  if (has(t.counts, word)) {
    t.counts[word] += 1;
  } else {
    t.counts[word] = 1;
  }
  t.total += 1;
}

def Tally.share(t: Tally, word: String) -> Float {
  if (t.total == 0 || !has(t.counts, word)) {
    return 0.0;
  }
  return float(t.counts[word]) / float(t.total);
}

var tally = Tally.new();
for word in ["a", "b", "a", "c"] {
  tally.note(word);
}
print(tally.share("a"), tally.share("z"));
```

prints

```
0.5 0
```

`import "path.conforma" as name;` reaches the file's declarations by that name -
`name.area(...)`, `name.LIMIT`, `name.Circle(r: 1.5)`, the type `name.Circle` - in the
file that holds the import. When every import of a file is written this way, its `def`s,
`const`s, `struct`s and `enum`s are not among the names every file knows, so they clash
with no other file's. (A file that some import names without `as` is known everywhere, as
before, and `name.` reaches it too.)

A value needs no name in front. The functions of its type are called on it
(`c.grown()`), and the cases of a `match` name the variants as they are declared: the
value's type says which enum it is. What a file does not offer - a `private` name, or a
name it does not declare - is E0300 at the place that asks for it. Actors, spaces and
gates are the program's: each has one name in every file, and `private` does not stand in
front of one (E0214).

```conforma
import "std:list" as list;

private def sort(n: Int) -> Int {
  return n * 2;
}

def main() -> Int {
  var ns: List<Int> = [3, 1, 2];
  list.sort(inout ns);
  print(sort(4), ns, list.keep(ns, fn(n) => n > 1));
  return 0;
}
```

prints

```
8 [1, 2, 3] [2, 3]
```

A file offers the files it imports by name, too. When `geo.conforma` holds
`import "shapes.conforma" as shapes;`, a file that imports it as `geo` reaches
`geo.shapes.area(c)`, `geo.shapes.SIDES`, the type `geo.shapes.Circle` and the trait
`geo.shapes.Shape`, as deep as the files go. `private import "words.conforma" as words;`
keeps the name to its own file: `geo.words` is E0300 elsewhere. `private` goes only in
front of an import with a name (E0214): a plain import joins its declarations to every
file.

### Packages

A package is a directory with a file `conforma.package`, one line for each thing it says:

```
# the application: `#` starts a note
name app
version 0.1.0
needs geometry 1.2
needs text =0.3.1
```

- `name`: letters, digits and `_`. `std` is the library's name.
- `version`: three whole numbers.
- `needs NAME VERSIONS`: a package the files of this one import, and the versions it takes.
  - `1.2` takes 1.2.0 and the later versions before 2.0.0.
  - Before 1.0 the second number is the one that may change what a package offers: `0.3`
    takes 0.3.0 up to before 0.4.0.
  - `0.0.3` and `=1.2.3` take that one version only.

`import "geometry:shapes" as shapes;` imports the file `shapes.conforma` of the package
`geometry`. What follows the `:` is a path inside the package's directory:
`geometry:io/read` is `io/read.conforma`. A file names its own package the same way
(`app:util/fmt`), or imports by a path as before.

**Where packages are found.**

- The package of a program is the nearest directory with a `conforma.package`, from the
  directory of the file it starts in upwards.
- The packages it needs are the directories `packages/NAME` beside that manifest, each with
  a `conforma.package` of its own.
- The packages those need are looked for in the same place. So a program holds one version
  of each package, and every `needs` line of every package is checked against it.

**What is refused** (E0215, at the import that names a package):

- a version that a `needs` line does not take (the message names the line and the version
  found);
- a package that the importing file's own package does not need;
- a path that leaves the package's directory;
- a manifest that says something it may not, or leaves out its name or its version.

Nothing of this is read until an import names a package, so a program that names none needs
no manifest. A compiled program carries its files with it: it reads neither the manifests
nor the packages' directories when it runs.

```
app/
  conforma.package            name app, version 0.1.0, needs geometry 1.2
  main.conforma               import "geometry:lib" as geo;  ...  geo.shapes.area(c)
  packages/geometry/
    conforma.package          name geometry, version 1.4.0, needs text 0.3
    lib.conforma              import "shapes.conforma" as shapes;
                              private import "text:words" as words;
    shapes.conforma
  packages/text/
    conforma.package          name text, version 0.3.2
    words.conforma
```

`const NAME = value;` (or `const NAME: Type = value;`) names a number, a Bool, a String,
an angle, a duration, or a list, an array or a map of them (lists of lists and maps of
lists too), that never changes. Its value is built from literals, lists, maps, other constants,
operators and number conversions (E0318), and it is known in every function, handler and
file. Nothing changes a constant: not `=`, not `append`, not an index, not `inout` (E0307);
`var xs = K;` makes a copy that can change. A list or a map constant is built once, when
the program starts, before its first statement - an item that cannot be worked out, such
as a division by zero, stops the program there - and a function reads it where it is:
`K[i]` and `f(K)` copy nothing. The interpreter reads it the same way, from a register each
call fills once. `conforma fmt` writes a list or a map too long for one line with as many
items to a line as fit in 100 columns.

```conforma
private const ROUND: List<U32> = [
  0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
  0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174
];
const ROWS: List<List<Int>> = [[1, 2], [3], []];
const PORTS: Map<String, Int> = ["http": 80, "https": 443];
const ZERO: Array<Float, 4> = [0.0; 4];
```

A program that declares `main` starts there. `main` takes nothing or the program's
arguments (`args: List<String>`), and returns nothing, an `Int` - the exit status,
0 .. 255 - or a `Result<Unit, String>`: an `Err` is reported on standard error and the
status is 1. `args()` gives the arguments anywhere.

```conforma
const KIB = 1024;
const CHUNK = 64 * KIB;

def chunks(bytes: Int) -> Int {
  return (bytes + CHUNK - 1) / CHUNK;
}

def main(args: List<String>) -> Int {
  print(len(args), chunks(1), chunks(CHUNK + 1));
  return 0;
}
```

prints

```
0 1 2
```

## The library

The language comes with modules written in Conforma itself. `import "std:list";` joins
one to a program, from a file or from a single piece of text, exactly as a file of the
program's own would be joined: its functions are checked with the program, run by the
interpreter and compiled by `conforma build` like any others. A program that imports
nothing holds nothing of it; `conforma lib` lists the modules and `conforma lib std:list`
prints the source of one.

`std:list` works on lists. Every function has type parameters, so it is made for the
types - and the functions - a program uses it with, and a call costs what the loop
written by hand costs.

| Function | Gives |
|---|---|
| `each(xs, f)` | nothing: calls `f` with each item, first to last |
| `collect(xs, f)` | a list of what `f` gives for each item |
| `par_collect(xs, f)` | the list `collect` gives; a compiled program shares the calls out among its threads (below) |
| `par_fold(xs, init, step, combine)` | one value: the items folded in parts by `step` from `init`, the parts joined first to last by `combine`; a compiled program folds the parts on its threads (below) |
| `par_for(xs, f)` | nothing: calls `f` with each item; a compiled program shares the calls out among its threads, in no fixed order (below) |
| `par_collect_range(a, b, f)`, `par_fold_range(a, b, init, step, combine)`, `par_for_range(a, b, f)` | the same over the integers `a .. b`: `par_collect(range(a, b), f)` and the others are these calls, so no list is made |
| `keep(xs, test)` | a list of the items `test` holds for |
| `fold(xs, start, step)` | one value: `step(step(start, xs[0]), xs[1])` and so on |
| `any(xs, test)`, `all(xs, test)`, `count(xs, test)` | whether `test` holds for one item, for every item; for how many |
| `find(xs, test)`, `find_index(xs, test)` | the first item `test` holds for, as an `Option`; where it stands |
| `contains(xs, item)`, `index_of(xs, item)` | whether an item equal to `item` is there; where the first stands |
| `first(xs)`, `last(xs)`, `largest(xs)`, `smallest(xs)` | an `Option`: `None` of an empty list; the last two compare with `<` |
| `concat(a, b)`, `reversed(xs)`, `range(from, to)` | new lists; `range` the integers from `from` up to, not including, `to` |
| `reverse(inout xs)` | nothing: turns the caller's list around |
| `sort(inout xs)`, `sort_by(inout xs, less)` | nothing: sorts the caller's list, by `<` or by `less(a, b)`. A merge sort: n log n comparisons, and items that compare the same keep their order |
| `sorted(xs)`, `sorted_by(xs, less)` | the same as new lists |
| `is_sorted(xs)` | whether no item is smaller than the one before |
| `lower_bound(xs, item)`, `binary_search(xs, item)` | in a sorted list, by halving: where the first item not smaller than `item` stands; where an equal one stands, as an `Option` |
| `dedup(xs)` | the list without items that repeat the one before: of a sorted list, each value once |

`par_collect(xs, f)` gives what `collect(xs, f)` gives, and a compiled program with a pool
of threads (`system { threads: 4 }`, or `--threads 4`) shares the calls out among them: the
thread that comes to the call and the threads of the pool that have no message to handle
take a few items at a time until none is left, and each result goes to the place of its own
item, so the list is the same, in the same order, whichever thread ran which call. The
interpreter, a program with `threads: 0` and a WebAssembly program make the calls one after
another. Of calls that fail, the one reported is that of the first item, as on one thread. A
`par_collect` inside `f` is shared out in the same way: a thread that finds no item left of
the outer list takes items of the inner one, so that one long item does not keep the others
waiting.

So `f` gives a value and does nothing else, and the checker sees to it (E0327): `f` is pure
(no `with`); neither `f` nor a function it calls prints, uses qubits or calls a function
kept as a value; and a `fn` reads the variables around it but changes none. The items, and
whatever `f` reads, are only read while the calls run. What the calls may change together is
an `Atomic` (below).

```conforma
import "std:list";

def steps(n: Int) -> Int {
  var x = n;
  var count = 0;
  while (x != 1) {
    if (x % 2 == 0) {
      x = x / 2;
    } else {
      x = 3 * x + 1;
    }
    count += 1;
  }
  return count;
}

let counts = par_collect(range(1, 10001), steps);
let limit = 100;
print(largest(counts), count(counts, fn(c) => c > limit));
print(par_collect(range(1, 6), fn(n) => steps(n) * limit), par_collect(["a", "bb"], fn(s) => len(s) + limit));
```

prints

```
Some(261) 3748
[0, 100, 700, 200, 500] [101, 102]
```

`par_fold(xs, init, step, combine)` works one value out of the items in parts. The parts
are decided by the number of items alone, never by the number of threads: up to 1024 items
make one part, and more make at most 1024 parts of equal size, the last one shorter. Each
part is folded by `step` from `init`, as `fold` does it, and the values of the parts are
joined first to last by `combine`. So the value is the same on one thread and on many,
Floats included, digit for digit; with one part it is what `fold` gives, and `combine` is
not called. For the value to be the fold of all items, `combine` joins two values the way
`step` goes on, and `init` changes nothing (`0` and `+`, `1` and `*`, `""` and `+` on Strings).
A compiled program with a pool of threads folds the parts on its threads and joins them on
the thread that called; the interpreter, a program with `threads: 0` and a WebAssembly
program fold them one after another. All parts are folded before any is joined: of steps
that fail, the one reported is that of the first item, as on one thread.

`par_for(xs, f)` calls `f` with each item, the calls shared out in no fixed order. `step`,
`combine` and the `f` of `par_for` are checked as the `f` of `par_collect` is (E0327): what
`par_for` does, it does to an `Atomic` (below).

`range(a, b)` handed to `par_collect`, `par_fold` or `par_for` makes no list: the call is
read as `par_collect_range(a, b, f)`, `par_fold_range(a, b, init, step, combine)` or
`par_for_range(a, b, f)`, which go over the integers from `a` up to, not including, `b`
(none when `b <= a`), in the interpreter and in a compiled program alike. A `for i in a .. b`
loop makes no list either.

```conforma
import "std:list";

def square(acc: Int, i: Int) -> Int {
  return acc + i * i;
}

def add(a: Int, b: Int) -> Int {
  return a + b;
}

let n = 1000000;
print(par_fold(range(0, n), 0, square, add));
let harmonic = par_fold(range(1, n + 1), 0.0, fn(acc: Float, i: Int) -> Float => acc + 1.0 / float(i), fn(a: Float, b: Float) -> Float => a + b);
print(str(harmonic, 17));
let marks = par_fold(range(0, 3000), "", fn(s, i) => s + ".", fn(a, b) => a + "|" + b);
print(len(marks), slice(marks, 1020, 1030));
```

prints

```
333332833333500000
14.392726722865737
3002 ....|.....
```

`Atomic<Int>` and `Atomic<U64>` hold one integer that every copy of the value shares, read
and changed by atomic instructions - lock-free `std::atomic` in a compiled program, the same
operations on the same kind of cell in the interpreter - so the calls of a `par_` function,
and actors, can count and keep a largest value together without a lock. `atomic(x)` makes
one from an Int or a U64. The operations are written as methods:

| Operation | Gives |
|---|---|
| `a.load()` | the value |
| `a.store(x)` | nothing: the value becomes `x` |
| `a.exchange(x)` | the value before, which becomes `x` |
| `a.fetch_add(x)`, `a.fetch_sub(x)` | the value before `x` was added, taken away; the sum wraps as an Int's does |
| `a.compare_exchange(expected, x)` | the value it found; when that is `expected` the value became `x` |

Each is sequentially consistent. A copy of an Atomic - a `let`, an argument, a field, an
item of a list, what a `fn` takes along - is the same cell, which is how the calls of
`par_for` reach it although they change no variable around them. An Atomic travels in a
message, and the actor that gets it shares the cell. It is not kept in an actor's state
(E0704): a snapshot holds values, and the cell would be gone. Two Atomics are not compared
(compare what `load` gives), and an Atomic is no map key and has no packed form (E0302).
`print` shows `Atomic(5)`, the value the cell holds when the line is printed, after every
argument of the `print` has been worked out. Where several calls
change one Atomic, the values they see on the way depend on the order the threads take, and
only the end value is fixed (for additions, it is their sum).

```conforma
import "std:list";

let hits = atomic(0);
par_for(range(0, 3000), fn(i: Int) {
  if (i % 3 == 0) {
    hits.fetch_add(1);
  }
});
let best = atomic(-1);
par_for(range(0, 1000), fn(i: Int) {
  let v = (i * 37) % 1001;
  var seen = best.load();
  while (v > seen) {
    let got = best.compare_exchange(seen, v);
    if (got == seen) {
      break;
    }
    seen = got;
  }
});
let copy = hits;
copy.fetch_add(1);
let down = atomic(u64(0));
down.fetch_sub(1);
print(hits.load(), best.load(), hits, down.load(), down.exchange(7), down.compare_exchange(7, 8), down);
```

prints

```
1001 1000 Atomic(1001) 18446744073709551615 18446744073709551615 7 Atomic(8)
```

`std:text` works on strings. Positions and lengths count bytes, as `len` and `slice` do;
`upper`, `lower` and `trim` know the ASCII letters and spaces and leave other bytes alone.

| Function | Gives |
|---|---|
| `starts_with(s, head)`, `ends_with(s, tail)` | a `Bool` |
| `find_text(s, part)`, `find_from(s, part, from)`, `contains_text(s, part)` | where `part` first stands, as an `Option`; the same from a position on; whether it does |
| `split(s, sep)` | the parts between each `sep`: `"a,,b"` gives `a`, an empty string and `b` |
| `lines(s)` | the lines of a text, without their ends; a carriage return before a line end goes too |
| `join(parts, sep)` | the parts with `sep` between them |
| `replace(s, from, to)`, `repeat(s, times)` | new strings |
| `trim(s)`, `trim_start(s)`, `trim_end(s)` | `s` without the spaces, tabs and line ends at its ends |
| `upper(s)`, `lower(s)` | `s` with its ASCII letters in the other case |
| `pad_left(s, width, fill)`, `pad_right(s, width, fill)` | `s` filled up to `width` bytes with the byte `fill` |
| `parse_int(s)` | the `Int` a string of digits writes, with a sign if it has one; `None` for anything else, a number outside `Int` included |
| `is_space(b)`, `is_digit(b)`, `is_letter(b)` | a `Bool` for one byte |

```conforma
import "std:list";
import "std:text";

struct Reading {
  place: String,
  level: Int,
}

def reading_of(line: String) -> Option<Reading> {
  let parts = split(line, "=");
  if (len(parts) != 2) {
    return None;
  }
  let level = parse_int(trim(parts[1]));
  if (is_none(level)) {
    return None;
  }
  return Some(Reading(trim(parts[0]), unwrap(level)));
}

var readings: List<Reading> = [];
for line in lines("dam = 71\nweir = 18\n\nlock = 44\nsluice = high\n") {
  let r = reading_of(line);
  if (is_some(r)) {
    readings.append(unwrap(r));
  }
}
readings.sort_by(fn(a, b) => a.level > b.level);
print(join(readings.collect(fn(r) => upper(r.place) + ":" + pad_left(r.level.str(), 3, "0")), " "));
print(readings.collect(fn(r) => r.level).fold(0, fn(sum, n) => sum + n), readings.find(fn(r) => r.level < 20).is_some());
```

prints

```
DAM:071 LOCK:044 WEIR:018
133 true
```

`std:map` works on maps. A map keeps its entries in the order their keys were first set,
and these functions walk them in that order; one that gives a map back makes a new one.
Where `std:list` has the plain name, the name here ends with what it works on
(`keep_entries`, `collect_values`), so the two are imported side by side. What is built
in is not here again: `has`, `get`, `keys`, `values`, `len`, `erase` and `clear` (see
[maps](#maps-and-changing-a-value-where-it-is)).

| Function | Gives |
|---|---|
| `get_or(m, key, otherwise)` | the value at `key`, or `otherwise` when the map has no such key |
| `each_entry(m, f)` | nothing: calls `f(key, value)` with each entry |
| `keep_entries(m, test)` | a map of the entries `test(key, value)` holds for |
| `collect_values(m, f)` | a map with the same keys, each with what `f` gives for its value |
| `fold_entries(m, start, step)` | one value: `step(step(start, k0, v0), k1, v1)` and so on |
| `any_entry(m, test)` | whether `test(key, value)` holds for at least one entry |
| `all_entries(m, test)` | whether it holds for every entry |
| `count_entries(m, test)` | for how many entries it holds |
| `find_key(m, test)` | the key of the first entry `test` holds for, as an `Option` |
| `key_of(m, value)` | the key of the first entry whose value equals `value`, as an `Option` |
| `merge(a, b)` | the entries of both, those of `a` first; where both have a key, the value of `b` |
| `merge_with(a, b, both)` | the same, with `both(value in a, value in b)` where both have a key |
| `invert(m)` | the values as keys and the keys as values; a value that comes twice keeps its last key |
| `from_lists(ks, vs)` | a map from `ks[i]` to `vs[i]`, as far as the shorter list goes |
| `group_by(xs, key)` | the items of a list under what `key` gives for each: a `Map<K, List<T>>` |
| `count_by(xs, key)` | how many items of a list give each key: a `Map<K, Int>` |
| `index_by(xs, key)` | the items of a list by their key, the later of two with one key: a `Map<K, T>` |

```conforma
import "std:list";
import "std:map";

struct Reading {
  place: String,
  level: Int,
}

let readings = [Reading("dam", 71), Reading("weir", 18), Reading("dam", 44), Reading("lock", 44)];
let by_place = group_by(readings, fn(r) => r.place);
let highest = collect_values(by_place, fn(rs) => unwrap_or(largest(collect(rs, fn(r) => r.level)), 0));
print(highest, keep_entries(highest, fn(place, level) => level > 40), count_by(readings, fn(r) => r.level > 40));
var limits: Map<String, Int> = map();
limits["dam"] = 80;
limits["sluice"] = 30;
print(get_or(limits, "weir", 50), merge(highest, limits), find_key(highest, fn(place, level) => level < 20));
print(from_lists(["a", "b"], keys(highest)), fold_entries(highest, 0, fn(sum, place, level) => sum + level));
```

prints

```
{dam: 71, weir: 18, lock: 44} {dam: 71, lock: 44} {true: 3, false: 1}
50 {dam: 80, weir: 18, lock: 44, sluice: 30} Some(weir)
{a: dam, b: weir} 133
```

`std:set` holds values, each once, in the order they were first added. A value is what a
map's key may be, and a map holds them, so adding one, looking one up and taking one out
take about the same time whatever the size. `Set` (as a type, `Set<T>`) is a struct of
the module whose field is private: a program makes one with `empty_set()` or `set_of(xs)`
and works on it with the functions below. Two sets are equal (`==`) when they hold the same values;
`print` shows the map inside (`Set(held: {3: true})`), and `s.values()` the values.

| Function | Gives |
|---|---|
| `empty_set()`, `set_of(xs)` | a set with no values; with the items of a list, each once |
| `s.add(x)`, `s.add_all(xs)` | puts in `x`, true when it was not there; puts in each item, how many were new |
| `s.remove(x)`, `s.clear()` | takes out `x`, true when it was there; takes out every value |
| `s.has(x)`, `s.size()`, `s.is_empty()` | whether `x` is there; how many values; whether there are none |
| `s.values()` | the values, as a list, in the order they were first added |
| `a.union(b)`, `a.intersection(b)`, `a.difference(b)` | a new set: the values of either; of both; of `a` and not `b`. In the order of `a`, then of `b` |
| `a.is_subset(b)`, `a.is_disjoint(b)` | whether `b` holds every value of `a`; whether they share none |

```conforma
import "std:set";

struct Cell {
  row: Int,
  col: Int,
}

var visited: Set<Cell> = empty_set();
for step in [Cell(0, 0), Cell(0, 1), Cell(0, 0), Cell(1, 1)] {
  let fresh = visited.add(step);
  if (!fresh) {
    print("back at", step);
  }
}
let walls = set_of([Cell(1, 1), Cell(2, 2)]);
print(visited.size(), visited.intersection(walls).values(), visited.is_disjoint(walls));
```

prints

```
back at Cell(row: 0, col: 0)
3 [Cell(row: 1, col: 1)] false
```

`std:num` works on numbers. `Int` wraps when a result does not fit, as the integers of a
fixed width do; the `checked_` functions and the `to_` conversions say so with `None`
instead. A function with a type parameter is made for the number type it is used with -
`Int`, `Float`, `F32` or an integer of a fixed width - and wraps in that type: `clamp` takes an
`Ordered` type, `gcd` and `lcm` an `Integer`, the others a `Number`. Built in and not
here again: `abs`, `min`, `max`, `pow` (of Floats), `floor`, `ceil`, `round`; the
smallest and the largest item of a list are `smallest` and `largest` of `std:list`.

| Function | Gives |
|---|---|
| `clamp(x, lo, hi)` | `x` kept within `lo` and `hi`: `lo` if it is smaller, `hi` if it is larger |
| `sign(x)` | -1, 0 or 1 |
| `div_floor(a, b)` | the quotient rounded down (`/` rounds towards zero): `div_floor(-7, 2)` is -4 |
| `mod_floor(a, b)` | the remainder that goes with it, 0 or of the sign of `b`: `mod_floor(-7, 2)` is 1 |
| `gcd(a, b)` | the largest number that divides both; never negative, 0 of 0 and 0 |
| `lcm(a, b)` | the smallest number above zero that both divide; 0 if one of them is 0 |
| `ipow(base, exponent)` | `base` multiplied by itself `exponent` times, by squaring; an `exponent` below zero stops the program |
| `sum(xs)` | all items of a list added up; 0 of an empty list |
| `product(xs)` | all items of a list multiplied; 1 of an empty list |
| `checked_add(a, b)` | `a + b` as an `Option<Int>`: `None` where the sum does not fit an `Int` |
| `checked_sub(a, b)` | `a - b` in the same way |
| `checked_mul(a, b)` | `a * b` in the same way |
| `to_u8(n)` | an `Int` as a `U8`, as an `Option`: `None` where it is outside 0 .. 255 (`u8(n)` keeps the low bits instead) |
| `to_u16(n)` | the same for `U16`: 0 .. 65535 |
| `to_u32(n)` | the same for `U32`: 0 .. 4294967295 |
| `to_u64(n)` | the same for `U64`: `None` below 0 |
| `to_i8(n)` | the same for `I8`: -128 .. 127 |
| `to_i16(n)` | the same for `I16`: -32768 .. 32767 |
| `to_i32(n)` | the same for `I32`: -2147483648 .. 2147483647 |
| `to_int(n)` | a `U64` as an `Int`, as an `Option`: `None` above the largest `Int` |
| `truncated(x)` | the whole part of a `Float` as an `Int`; `None` where `int(x)` stops the program: outside `Int`, an infinity, not a number |

```conforma
import "std:num";

let sizes: List<Int> = [4096, 1500, 9000, 64];
print(sum(sizes), clamp(9000, 0, 4096), sign(-12), gcd(4096, 1500), lcm(4, 6), ipow(2, 40));
print(div_floor(-7, 2), mod_floor(-7, 2), -7 / 2, -7 % 2);
let big = 9223372036854775807;
print(big + 1, checked_add(big, 1), checked_mul(1 << 31, 1 << 31), checked_mul(1 << 32, 1 << 31));
print(to_u8(200), to_u8(300), u8(300), to_i32(-2147483649), truncated(-2.9), truncated(1e30));
```

prints

```
14660 4096 -1 4 12 1099511627776
-4 1 -3 -1
-9223372036854775808 None Some(4611686018427387904) None
Some(200) None 44 None Some(-2) None
```

`std:time` works on time. Two clocks are built into the language; both take nothing, give
an `Int` and need the `io` effect, because a reading is not a pure function:

| Call | Gives |
|---|---|
| `clock_ns()` | nanoseconds on a clock that never goes back, counted from a start of its own: two readings say how long something took |
| `unix_ms()` | the machine's time of day, in milliseconds since 1970-01-01T00:00:00Z; whoever sets the machine's clock can set it back |

They are the machine's clocks in the interpreter and in a compiled program, and no seed
replays them. The module adds the time since a reading, and the calendar, which needs no
clock and no effect: arithmetic on a Unix time - seconds since 1970-01-01T00:00:00Z,
negative before - in UTC, in the Gregorian calendar carried back before its start, every
day 86400 seconds long (a Unix time has no leap seconds). A moment by the calendar is a
`DateTime`, a struct of `year`, `month` (1 .. 12), `day`, `hour`, `minute` and `second`;
year 0 is the year before year 1.

| Function | Gives |
|---|---|
| `elapsed_ns(since)` | the nanoseconds since the reading `since` of `clock_ns()`; needs `io` |
| `elapsed(since)` | the same as a `Duration` (`elapsed(start) > 2s`, `elapsed(start) / 1ms`); needs `io` |
| `DateTime.now()` | the moment `unix_ms()` shows; needs `io` |
| `DateTime.from_unix(seconds)` | the date and the time of day of a Unix time |
| `t.unix()` | the Unix time of a `DateTime`: the reverse |
| `t.iso()` | the ISO 8601 text `2000-02-29T12:00:00Z`; a year takes four digits, more if it needs them, and `-` in front before year 0 |
| `iso_of_unix(seconds)` | that text of a Unix time |
| `DateTime.parse_iso(s)` | the `DateTime` a text of exactly that form names, as an `Option`: `None` for another form and for a date or a time that does not exist |
| `t.is_valid()` | whether every part is in its range and the day one its month has |
| `t.weekday()` | the day of the week: 1 for Monday up to 7 for Sunday |
| `is_leap_year(year)` | whether the year has 366 days |
| `days_in_month(year, month)` | 28 .. 31; 0 for a month that is not 1 .. 12 |
| `days_from_date(year, month, day)` | the days from 1970-01-01 to a date, negative before it |

```conforma
import "std:time";

def main() with io {
  let start = clock_ns();
  let landing = DateTime(1969, 7, 20, 20, 17, 40);
  print(landing.unix(), landing.iso(), landing.weekday(), iso_of_unix(0), iso_of_unix(-1));
  print(DateTime.from_unix(951825600), iso_of_unix(946684799));
  print(is_leap_year(1900), days_in_month(2000, 2), days_from_date(2000, 3, 1));
  print(DateTime.parse_iso("2000-02-29T12:00:00Z") == Some(DateTime.from_unix(951825600)), DateTime.parse_iso("2001-02-29T12:00:00Z"));
  print(elapsed_ns(start) >= 0, elapsed(start) < 3600s, DateTime.now().unix() <= unix_ms() / 1000);
}
```

prints

```
-14182940 1969-07-20T20:17:40Z 7 1970-01-01T00:00:00Z 1969-12-31T23:59:59Z
DateTime(year: 2000, month: 2, day: 29, hour: 12, minute: 0, second: 0) 1999-12-31T23:59:59Z
false 29 11017
true None
true true true
```

`std:hash` hashes bytes. `fnv1a` and `crc32` are short and fast, for tables and for
checks against accidents; `crc32` is the one of zip, gzip and PNG. `sha1` is the 160-bit
hash that names a content - what a store keeps as the name of a source - and is no longer
safe against someone who makes two contents with one hash on purpose; `sha256` and
`sha512` are. `hmac_sha256` and `hmac_sha512` sign data with a secret key (RFC 2104):
only someone who holds the key makes the same 32 or 64 bytes. All are written in Conforma,
and every hash takes its data whole or a piece at a time, so a file is hashed without
being held.

| Function | Gives |
|---|---|
| `fnv1a(data)` | the 64-bit FNV-1a hash of `Bytes`, a `U64` |
| `fnv1a_more(h, data)` | the same continued from the hash `h` of what came before; `FNV1A_START` is the hash of no bytes |
| `sha1(data)` | the SHA-1 hash of `Bytes`: 20 bytes |
| `Sha1.start()` | a `Sha1`: a hash being worked out, of nothing yet |
| `s.add(data)` | nothing: takes the next piece of the data into the caller's `Sha1`, which holds on to less than 64 bytes of it |
| `s.finish()` | the hash of everything taken, 20 bytes; `s` is as it was, so more may be added |
| `sha256(data)`, `sha512(data)` | the SHA-256 hash of `Bytes`, 32 bytes, and the SHA-512 hash, 64 bytes |
| `Sha256.start()`, `Sha512.start()` | a `Sha256` or a `Sha512`, with `add` and `finish` as a `Sha1` has; each holds on to less than one block of 64 or 128 bytes |
| `hmac_sha256(key, data)`, `hmac_sha512(key, data)` | the HMAC of `data` under `key`: 32 bytes with SHA-256, 64 with SHA-512; a key longer than a block is hashed first |
| `crc32(data)` | the CRC-32 of `Bytes`, a `U32`: `crc32(bytes("123456789"))` is `0xcbf43926` |
| `crc32_more(crc, data)` | the same continued from the CRC-32 `crc` of what came before; the CRC-32 of no bytes is 0 |
| `hex(data)` | `Bytes` as text, two digits `0` .. `9`, `a` .. `f` a byte |

```conforma
import "std:hash";

def sha1_of_file(path: String) -> Result<String, String> with io {
  let f = try open(path);
  var s = Sha1.start();
  while (true) {
    let piece = try read(f, 4096);
    if (len(piece) == 0) {
      break;
    }
    s.add(piece);
  }
  try close(f);
  return Ok(hex(s.finish()));
}

def main() -> Result<Unit, String> with io {
  let path = "hash_example.txt";
  let out = try create(path);
  for i in 0 .. 2000 {
    try write(out, "line " + str(i) + "\n");
  }
  try close(out);
  print(try sha1_of_file(path), try file_size(path));
  print(hex(sha1(bytes("abc"))), fnv1a(bytes("abc")), fnv1a_more(fnv1a(bytes("a")), bytes("bc")));
  print(hex(sha256(bytes("abc"))), crc32(bytes("123456789")) == 0xcbf43926);
  print(hex(hmac_sha256(bytes("key"), bytes("The quick brown fox jumps over the lazy dog"))));
  return remove_file(path);
}
```

prints

```
64ac91e567086f207f305f7ceece02e5c289758f 18890
a9993e364706816aba3e25717850c26c9cd0d89d 16654208175385433931 16654208175385433931
ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad true
f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8
```

`std:sign` signs data with Ed25519 (RFC 8032). A seed is 32 secret bytes -
`random_bytes(32)` makes one - and gives a public key of 32 bytes that can be handed to
anyone. A signature over a message is 64 bytes: only the holder of the seed makes it, and
anyone with the public key checks that it was made with that seed over exactly that
message. With `hmac_sha256` whoever checks must hold the secret too; a signature is
checked with the public key alone. The module is written in Conforma on `sha512`: a number
of the curve's field is five limbs of 51 bits, multiplied in 128 bits, and a multiple of a
point is worked out with the same steps for every value of the secret number. Whether
compiled code takes the same time for every seed has not been measured.

| Function | Gives |
|---|---|
| `ed25519_public_key(seed)` | the public key of a seed of 32 bytes: 32 bytes |
| `ed25519_sign(seed, message)` | the signature of `message` with the seed: 64 bytes, the same each time for the same seed and message |
| `ed25519_verify(public_key, message, signature)` | whether `signature` was made over `message` with the seed of `public_key`; `false` also for a key or a signature of the wrong length, a key that names no point of the curve, and a signature whose second half is not below the order of the base point |

A seed of any other length than 32 bytes stops the program with an error. In this example
the seed is the hash of a phrase, so that the example prints the same lines on every run;
a real seed comes from `random_bytes(32)` and is kept secret.

```conforma
import "std:hash";
import "std:sign";

def main() -> Int {
  let seed = sha256(bytes("a seed"));
  let key = ed25519_public_key(seed);
  let message = bytes("The quick brown fox jumps over the lazy dog");
  let signature = ed25519_sign(seed, message);
  print(hex(key));
  print(hex(slice(signature, 0, 16)), len(signature));
  print(ed25519_verify(key, message, signature), ed25519_verify(key, bytes("The quick brown fox jumps over the lazy dog."), signature));
  return 0;
}
```

prints

```
6ee961ff5bf2b5d1e867b93c7fa50a6e634053e9a95b77294580bafa10b3abb2
3a0ab663fb90951ef49ff7c7f8a7e79b 64
true false
```

`std:deflate` compresses bytes with DEFLATE (RFC 1951), the compression of zip, gzip, zlib
and PNG, and reads them back, with the zlib (RFC 1950) and gzip (RFC 1952) formats around
it. `deflate` finds repeats of 3 to 258 bytes up to 32768 bytes back and writes each block
of up to 16384 of them with Huffman codes of its own, with the fixed codes or stored,
whichever is the shortest. On 1 MiB of generated text of common English words it gave
302,608 bytes, where zlib gives 302,107 at its default level and 297,127 at its best;
compiled, it took about 195 ms to compress (in docker, on the machine these lines were
written on). `inflate` reads any DEFLATE stream; it looks a code of up to 9 bits up in a
table of the block's codes, in one step, and reads a longer one a bit at a time. Compiled,
1 MiB of 64 common words drawn at random came back in 5 to 6 ms, and 149 MB of binary data
from a stream of 75 MB in 1.2 to 1.6 s, where reading every code a bit at a time took 8 to
15 ms and 4.2 to 5.3 s (in docker, with another build running). Whatever reads a
stream takes a `limit`: a stream that would give more bytes than that is an error, so a
small input cannot fill the memory.

Both work a piece at a time, so a file is compressed or read without being held whole.
`deflate_piece(window, data, last)` compresses a piece with the bytes before it as its
window and, unless it is the last, ends it on a byte with an empty stored block (a sync
flush): the pieces joined are one stream. Each piece needs only the bytes before it, so
`par_collect` compresses them on many threads at once. An `Inflate` takes a stream in
pieces and gives back the bytes of each block as the block is completed, holding the input
it has not read yet and the last 32768 bytes it gave.

| Function | Gives |
|---|---|
| `deflate(data)` | the DEFLATE stream of `Bytes` |
| `deflate_piece(window, data, last)` | the stream of `data`, with the last 32768 bytes of `window` as the bytes before it; when `last` is `false` it ends on a sync flush, and the stream of the bytes that follow may be joined to it |
| `inflate(data, limit)` | the bytes of a DEFLATE stream, as a `Result`: an error when the stream is not whole or not DEFLATE, or would give more than `limit` bytes; bytes after its last block are not read |
| `inflate_after(window, data, limit)` | the same, for a stream made with `window` as the bytes before it |
| `Inflate.start(limit)`, `Inflate.after(window, limit)` | an `Inflate`: a stream being read, which gives at most `limit` bytes in all |
| `s.add(piece)` | the bytes of the blocks the next piece of the stream completes, maybe none, as a `Result` |
| `s.finish()` | the bytes of the blocks still held; an error when the stream has not ended |
| `s.ended()`, `s.rest()` | whether the last block has been read; the bytes taken after it |
| `adler32(data)`, `adler32_more(a, data)` | the Adler-32 of `Bytes`, a `U32`, whole or continued from the Adler-32 `a` of what came before; that of no bytes is 1 |
| `zlib_compress(data)`, `zlib_decompress(data, limit)` | the zlib format: a header of 2 bytes, the DEFLATE stream, the Adler-32; reading it is an error when the check does not match or bytes follow it |
| `gzip(data)`, `gunzip(data, limit)` | the gzip format: a header of 10 bytes, the DEFLATE stream, the CRC-32 and the length; `gunzip` reads every member of a file, one after another |

```conforma
import "std:deflate";
import "std:list";

def main() -> Int {
  var text: Bytes = [];
  for i in 0 .. 1000 {
    for x in bytes("line " + str(i % 7) + " of the example\n") {
      text.append(x);
    }
  }
  let packed = gzip(text);
  match (gunzip(packed, 100000)) {
    Ok(back) => {
      print(len(text), len(packed), back == text);
    }
    Err(e) => {
      print(e);
    }
  }
  // Pieces of 4096 bytes, each compressed with the bytes before it as its window, on the
  // threads of the pool; joined, they are one stream.
  let starts = range(0, (len(text) + 4095) / 4096);
  let parts = par_collect(starts, fn(k) => deflate_piece(slice(text, 0, k * 4096), slice(text, k * 4096, min(len(text), k * 4096 + 4096)), k == len(starts) - 1));
  var stream: Bytes = [];
  for part in parts {
    for x in part {
      stream.append(x);
    }
  }
  // Read back 100 bytes at a time.
  var s = Inflate.start(100000);
  var got = 0;
  var at = 0;
  while (at < len(stream)) {
    match (s.add(slice(stream, at, min(len(stream), at + 100)))) {
      Ok(b) => {
        got += len(b);
      }
      Err(e) => {
        print(e);
      }
    }
    at += 100;
  }
  match (s.finish()) {
    Ok(b) => {
      got += len(b);
    }
    Err(e) => {
      print(e);
    }
  }
  print(len(parts), len(stream), got, s.ended());
  return 0;
}
```

prints

```
22000 163 true
6 242 22000 true
```

`std:json` reads JSON (RFC 8259) into a value and writes a value as JSON. A `Json` is
`Null`, `Boolean(Bool)`, `Integer(Int)`, `Number(Float)`, `Text(String)`,
`Array(List<Json>)` or `Object(Map<String, Json>)`. A number without a point or an
exponent that an Int holds is read as an `Integer`, any other number as a `Number`; an
object keeps its names in the order of the text, and a name given twice keeps its first
place and its last value. `parse_json` is strict: one value with nothing after it but
spaces, no comments, no comma after the last item, strings in UTF-8 without control
characters, and arrays and objects nested at most 128 deep. Its error says what is wrong
and where, by line and column (in bytes); a byte order mark in front is passed over.

A value is written as Python's `json.dumps` writes it - `json_text` as with
`separators=(",", ":")`, `json_pretty` as with `indent` - and a `Number` with the fewest
digits that give the same Float back, always with a point or an exponent so that it is
read back as a `Number`. A Float that is not finite, which JSON cannot write, is written
`null`. Compiled, it read 18.3 MB of JSON lines (10,000 records, each with a text of about
1,700 bytes) and took each record's text in 122-130 ms, and read an array of 100,000 small
objects (6.4 MB) in 162-175 ms and wrote it back in 66-75 ms (three runs each); Python's
`json`, which is written in C, took 41, 98 and 68 ms (in docker, on the machine these
lines were written on).

| Function | Gives |
|---|---|
| `parse_json(text)` | the `Json` a text writes, as a `Result`: the error says what is wrong, at which line and column |
| `json_text(v)` | `v` as JSON on one line, without spaces |
| `json_pretty(v, indent)` | `v` as JSON with each item of an array or an object on a line of its own, `indent` spaces further in than the line that holds it |
| `json_quote(s)` | a `String` as a JSON string, in quotes |
| `v.field(name)`, `v.item(i)` | the value of the name `name` of an object, the item `i` of an array (from 0); `Null` when there is none, so that they chain: `v.field("a").item(0)` |
| `v.has(name)`, `v.size()` | whether `v` is an object with the name `name`; how many items an array has, how many names an object (0 for any other value) |
| `v.items()`, `v.names()` | the items of an array; the names of an object, in their order; none for any other value |
| `v.is_null()`, `v.as_bool()`, `v.as_int()`, `v.as_float()`, `v.as_text()` | whether `v` is `Null`; its value as an `Option`, `None` for a value of another kind: `as_int` takes a `Number` that is a whole number an Int holds too, `as_float` an `Integer` |

The variants are names of the program: one that has a variant `Text` of its own imports
the module by a name (`import "std:json" as json;`) and makes `json.Text("a")`, while the
cases of a `match` name the variants as they are, `Text(s) =>`.

```conforma
import "std:json";

def main() -> Int {
  let lines: List<String> = ["{\"id\": 1, \"text\": \"caf\\u00e9\", \"score\": 4.5}", "{\"id\": 2, \"text\": \"tea\", \"tags\": [\"hot\"]}", "{\"id\": 3, \"text\": }"];
  var texts: List<Json> = [];
  for line in lines {
    match (parse_json(line)) {
      Ok(record) => {
        print(record.field("id").as_int(), record.field("text").as_text(), record.field("score").as_float(), record.field("tags").item(0));
        texts.append(record.field("text"));
      }
      Err(e) => {
        print(e);
      }
    }
  }
  var summary: Map<String, Json> = map();
  summary["count"] = Integer(len(texts));
  summary["texts"] = Array(texts);
  summary["share"] = Number(2.0 / 3.0);
  print(json_text(Object(summary)));
  print(json_pretty(Array([Null, Boolean(true)]), 2));
  return 0;
}
```

prints

```
Some(1) Some(café) Some(4.5) Null
Some(2) Some(tea) None Text(hot)
a value expected, found `}` at line 1, column 19
{"count":2,"texts":["café","tea"],"share":0.6666666666666666}
[
  null,
  true
]
```

`std:grammar` reads text by a grammar learned from a treebank: sentences that people have
read, each word with its lemma, its part of speech and the relation that joins it to the
word it depends on, written in CoNLL-U (the format of the Universal Dependencies
treebanks, universaldependencies.org). `grammar_learn(treebank, text)` learns from it where
words and sentences begin, each word's part of speech (`upos`, and the treebank's own
`xpos`), its lemma and features, and the relation from each word to its head. The
relations are the treebank's - in a Universal Dependencies treebank `nsubj` (the
subject), `obj`, `appos` (a noun that names the same thing as the one before it), `conj`
(an item of a list), `case` ("in", "of") and the others `grammar_relations` lists - so
the grammar, not the program, says what kinds of relation a text holds.

A treebank is small: the words it shows are a few of those a text uses. So a grammar
first learns groups of words from the plain `text` it is given (any amount, the more the
better; `""` learns none). It reads the text into words, and places each word seen at
least 5 times (the 100,000 most frequent) by the words around it: which of the text's
1,000 most frequent words stand two before it, one before, one after and two after. Then
it splits the words in two by where they are placed (2-means by the cosine, from the most
frequent word and the word least like it), and each half in two again, 12 times. A
word's `group` is the path of its splits, bit l the side of split l, so words that share
their first bits are used alike. Learned from 300 MB of English web text, "tennis" and
"soccer" share all 12 bits, as do "occur" and "happen", "dog", "cat" and "horse", and
"Paris" and "London"; "golf" shares 5 with "tennis". The tagger and the parser read a
word's group with the word, and a word the treebank does not show is read like the words
of its group. The dot
products of the splits are fused kernels (`math`), run on the math backend the program
runs with: the CPU, the GPU or the QPU. The perceptrons' sums are of a few weights looked
up for each word, not of numbers in rows, and run on the CPU.

A grammar is bytes, the same bytes from the same treebank on every machine: a program
learns it once, stores it, and loads it where it runs. `grammar_load(name, grammar)`
gives a name its grammar for the rest of the program; loading the same bytes under the
name again does nothing, and other bytes under it are an error, so that what a name reads
never changes. Reading is then a function of the name and the text: `sentences` may run
in `par_collect`. A grammar keeps nothing of the text it reads.

What it learns, in five parts, each an averaged perceptron over features of the words
around (the word, its suffixes, its shape, the parts of speech and relations found so
far): where words begin inside a run of characters without spaces ("don't" is "do" and
"n't", "U.S." one word), where sentences end, each word's tag, its lemma (from the
treebank's own pairs of word and lemma, and for a word it does not hold, the change of
ending the treebank makes most often for that tag), and the relations, read left to
right by the arc-hybrid transitions with a dynamic oracle (Goldberg and Nivre, 2012),
which give one tree with one root. A grammar's weights are saved in two bytes each, as
whole steps of a scale each part has.

Learned from the 12,544 sentences of the English Web Treebank (UD_English-EWT, release
2.15), the grammar was 24.3 MB; with the groups of 300 MB of English web text as well
(from FineWeb-Edu), 25.3 MB. On the treebank's 2,077
test sentences (25,094 words), none of which it learned from, they gave:

| | Right, without groups | Right, with groups |
|---|---:|---:|
| the part of speech of a word | 94.56% | 95.00% |
| its lemma | 96.64% | 96.74% |
| its head | 84.60% | 85.27% |
| its head and relation | 81.35% | 82.09% |
| the words of the text (F1) | 98.79% | 98.79% |
| its sentences (F1) | 87.61% | 87.61% |

Learning the grammar with groups took 863 s on one thread, while other builds ran.
Reading 5.0 MB of English web text (944,809 words in 48,209 sentences) on one thread
took 13.7 to 16.9 s over three runs without groups, 56,000 to 69,000 words a second, and
15.4 s in one run with them, 61,000 words a second (in docker, on the machine these lines
were written on).

| Function | Gives |
|---|---|
| `grammar_learn(treebank, text)` | the grammar a treebank in CoNLL-U teaches, with the groups of words of a plain text, as bytes, or why not |
| `grammar_load(name, grammar)` | gives `name` the grammar of the bytes for the rest of the program (the effect `io`) |
| `sentences(name, text)` | the `Sentence`s of a text, read by the grammar of `name` |
| `scores(name, treebank)` | the `Scores` of the grammar of `name` on the sentences of a treebank in CoNLL-U |
| `grammar_relations(name)`, `grammar_tags(name)` | the relations the grammar of `name` gives, and its parts of speech |
| `grammar_read(name, text)`, `grammar_scores(name, treebank)` | what `sentences` and `scores` unpack: their values packed |

A `Word` is its `form` as written, its `lemma`, `upos`, `xpos` and `feats`
("Number=Plur|Person=3"), its `head` - the number of the word it depends on in its
sentence, 1 the first, 0 for the word the sentence hangs from - the relation `rel` it has
to that word, where it is in the text, `start` and `end` in bytes - the words of one
token ("don't") share the token's - and its `group` (-1 for a word that has none). A `Sentence` is its `start`, its `end` and its
`words`. `Scores` holds how many `words` it was scored on, the share of them given the
right `upos`, `xpos`, `lemma`, head (`uas`) and head and relation (`las`), and how well
the words (`tokens`) and the sentences it finds in the treebank's text match the
treebank's (F1).

A grammar learned from two sentences reads little: here it takes the full stop for a
sentence of its own, which the grammar of the English Web Treebank does not.

```conforma
import "std:grammar";

def treebank() -> String {
  let a = "# text = Tennis is a sport.\n1\tTennis\ttennis\tNOUN\tNN\tNumber=Sing\t4\tnsubj\t_\t_\n2\tis\tbe\tAUX\tVBZ\t_\t4\tcop\t_\t_\n3\ta\ta\tDET\tDT\t_\t4\tdet\t_\t_\n4\tsport\tsport\tNOUN\tNN\tNumber=Sing\t0\troot\t_\tSpaceAfter=No\n5\t.\t.\tPUNCT\t.\t_\t4\tpunct\t_\t_\n\n";
  let b = "# text = Dogs are animals.\n1\tDogs\tdog\tNOUN\tNNS\tNumber=Plur\t3\tnsubj\t_\t_\n2\tare\tbe\tAUX\tVBP\t_\t3\tcop\t_\t_\n3\tanimals\tanimal\tNOUN\tNNS\tNumber=Plur\t0\troot\t_\tSpaceAfter=No\n4\t.\t.\tPUNCT\t.\t_\t3\tpunct\t_\t_\n\n";
  return a + b;
}

def run() -> Result<Unit, String> with io {
  let grammar = try grammar_learn(treebank(), "");
  try grammar_load("tiny", grammar);
  print(try grammar_relations("tiny"));
  let found = try sentences("tiny", "Tennis is a sport.");
  for s in found {
    for w in s.words {
      print(w.form, w.lemma, w.upos, w.head, w.rel);
    }
  }
  return Ok();
}

def main() -> Int with io {
  match (run()) {
    Ok => {
      return 0;
    }
    Err(e) => {
      print(e);
      return 1;
    }
  }
}
```

prints

```
[nsubj, cop, det, punct]
Tennis tennis NOUN 4 nsubj
is be AUX 4 cop
a a DET 4 det
sport sport NOUN 0 root
. . PUNCT 0 root
```

`std:links` reads text by a link grammar: a dictionary that people write, which says, for
each word, which links it can make to the words on its left and on its right, and what each
choice costs. Nothing is learned and nothing is counted from text: what a text says is read
the way the dictionary says it is read. A sentence is read when each word takes one of its
choices, every link of it is joined to a matching link of another word, and the links
neither cross nor leave a word apart. Such a set of links is a linkage. The links' labels
are the dictionary's own, so the dictionary, not the program, says what kinds of relation a
text holds: in the English dictionary of the Link Grammar project, `S` joins a subject to
its verb, `O` a verb to its object, `D` a determiner to its noun, `A` an adjective to its
noun, `J` a preposition to its object and `MV` a verb to what modifies it, among some 100
others.

`links_compile(files, language)` compiles a dictionary from its files, a map from each
file's path to its text, in the format of the Link Grammar project's dictionaries
(github.com/opencog/link-grammar, `data/<language>/`). `<language>/4.0.dict` is required:
entries `words: formula;`, where a formula joins connectors with `&` (and) and `or`; `{}`
makes a part optional, `()` groups, `[]` adds a cost of 1 (or the number after it, or the
cost a dialect name after it is given), `@` marks a connector that joins one or more links,
and `h` and `d` mark the head and the dependent. A connector is upper-case letters, then a
subscript of lower-case letters and `*`, then `+` (a link to a word on the right) or `-`
(on the left); two connectors match when their upper-case parts are the same and their
subscripts agree letter by letter. Entries may name macros (`<noun>`), word files
(`/en/words/words.n.1`) and idioms (`kind_of`); `#define`, `UNLIMITED-CONNECTORS` and
`LENGTH-LIMIT-n` are read too. Beside it, when given: `4.0.affix` (the punctuation and
suffixes split off words, quotation marks and bullets), `4.0.regex` (the classes of the
words the dictionary does not list: numbers, capitalized words, words ending in "-ing"; the
patterns are those of ECMAScript without what looks around itself or back to a group, and `\X`
is one character of UTF-8),
`4.0.dialect` (the costs of the named brackets) and `4.0.knowledge` (the checks of a whole
linkage: which links start a domain, and the links a domain must hold, may not hold, must
close in a cycle or may not reach past). What is wrong is said with the file and the line.

A grammar is bytes, the same from the same files on every machine; `links_load(name,
grammar)` gives a name its grammar for the rest of the program, as `grammar_load` does;
`links_names(name)` lists its links' upper-case parts, and `links_entries(name, word)` the
entries its dictionary lists for a word as written ("dogs" gives `[dogs.n]`, a word it does
not list none: its class is not looked at).

The dictionary is read from a space. `links_space(name)` puts the dictionary of the grammar
of `name` into the space `LinkDictionary`, which the module declares: each kind of word (the
words with the same entries) and each kind of link a sphere; each word and each end of a
connector a point inside its kind; each two connectors that join a pair, tagged with the
name of the link they make; each definition (a formula, which many entries share) a point,
with edges to the ends of connectors it links by; and each rule of the knowledge file a
point, with edges to the kinds of link it names. A definition is compiled as it is put in:
its formula becomes a template of two small automata, one that takes the links to the left,
the nearest first, and one that takes those to the right, and which end of the one goes with
which end of the other at what cost. The template is a tag of the definition's point, so what
is read is a program made once from the dictionary, and a sentence's words only say which of
its parts run. `links_space` gives the number of entries it put in. The space is saved and
loaded as any space is (`save_bytes`, `load_bytes`), so a program puts the dictionary in
once. `links_reader(name)` reads the parser's tables back from the space alone; it fails when
the space holds no dictionary, or that of another grammar.

`read_links(reader, text)` splits the text into sentences (at the end of a line, and after a
full stop, a question or exclamation mark or an ellipsis, before a word that may begin a
sentence) and each sentence into words by the affix file, and reads the sentences on every
thread of the program. Each word is given its entries: the dictionary's, or its class's when
the dictionary does not list it, or those of `<UNKNOWN-WORD>` (the patterns of all classes are
looked for at once, in one pass over the word's bytes); a capitalized word where
capitals are a convention (first, or after a full stop, a colon or a quotation mark) is read
as its lower-case word too. The words' templates are trimmed to the links some other word
could take, and the sentence is read from its shortest stretches up: what a stretch of words
can link depends on them alone, so a longer one is made from shorter ones, each worked out
once. The knowledge file's rules are of clauses (the links that hang together from where a
clause starts), and are checked in the stretch where a clause closes, so a sentence is read
into every linkage of the least cost among those that keep the rules: none is put before
another, and none is left out by a count. Such a linkage may cost up to 8 more than the least
there is when rules are left aside, and a phrase's up to 3; past that the sentence is read as
phrases, or the phrase as smaller ones.

Where no linkage links every word, the sentence is read as its largest phrases. A phrase is
a stretch of words that all hang together from one of them, its head, which alone may have
links still to make farther out; none lies inside another, though two may share words where
the sentence can be read both ways. A word that hangs together with nothing next to it is
set aside, and the others are read again as if it were not there: first those next to a
phrase, since what lies behind one may hang on once it is gone. Where the phrases can be made
in more ways than are worked out at once (2,097,152; a heading of two hundred capitalized
words can have over thirty million), the sentence is cut in two after the punctuation nearest
its middle, or at its middle, and each half is resolved by itself, cut again if it has to be:
no phrase reaches over such a cut. A sentence of more than 252
tokens is cut in two at the punctuation (a comma, semicolon, colon or dash) nearest its
middle, or at its middle, and each part is read the same way. The same text gives the same
linkages. Reading is a function of the reader and the text: `read_links` may run in
`par_collect`.

A text need not come whole. `link_span(reader, text, opens)` reads a stretch of a text and
keeps what each run of its words can link; `join_spans(reader, a, b)` makes one of two that
follow each other, in which what lies in either is kept and only what spans the seam is
worked out; and `read_span(reader, span)` reads the stretch as a sentence. So a stretch
grows on either side, by a word or by another stretch, and however it was put together it is
read as the whole is. The texts are cut at blanks; `opens` says whether a stretch's first
word may be capitalized because of where it stands.

The English dictionary of the Link Grammar project (release 5.12.5: 80,699 words in 102,874
entries) compiled to 3.15 MB in 0.2 s. `links_space` put it into 100,933 entries in 46 s;
those saved to 33.1 MB, which loaded in 0.5 to 0.7 s. On 100 KB of English web text
(FineWeb-Edu), reading took 3.3 to 3.8 s on one thread and 0.9 to 1.2 s on four, with the same
linkages. Of its 832 sentences and parts, 619 are linked by linkages that keep the knowledge
file's rules, and of all 20,243 words, 121 are set aside. A sentence of 250 words with no
punctuation took 0.9 s: what stretches can link grows with the cube of a sentence's length.
A heading of 231 words, nearly all capitalized, took 11.6 s and 594 MiB, loading the
dictionary included.
(All in docker, on the machine these lines were written on.)

| Function | Gives |
|---|---|
| `links_compile(files, language)` | the grammar of a link-grammar dictionary's files, by their paths, as bytes, or why not |
| `links_load(name, grammar)` | gives `name` the grammar of the bytes for the rest of the program (the effect `io`) |
| `links_names(name)` | the upper-case parts of the links of the grammar of `name` |
| `links_entries(name, word)` | the entries the dictionary of the grammar of `name` lists for a word as written |
| `links_space(name)` | puts the dictionary of the grammar of `name` into the space `LinkDictionary`: the number of entries (the effect `actor_io`) |
| `links_reader(name)` | a `LinkReader` of the dictionary in `LinkDictionary`, which must be that of `name` (the effect `actor_io`) |
| `read_links(reader, text)` | the `Linkage`s of the sentences of a text, or of their parts |
| `link_span(reader, text, opens)` | a `LinkSpan`: a stretch of a text with what its words can link, to be joined with others |
| `join_spans(reader, a, b)` | two stretches, the second right after the first, as one |
| `read_span(reader, span)` | the stretch as a sentence: its `Linkage`, its places those in the stretch |
| `links_sentences(name, text)` | the sentences of a text as tokens, packed: what `read_links` reads |
| `links_class(name, word)` | the first word class of the dictionary whose patterns a word matches, "" when none does |
| `links_acceptable(name, words, lefts, rights, labels)` | whether a linkage of a sentence of `words` words passes the knowledge file's checks |
| `links_dictionary(name)` | the whole dictionary, packed: what `links_space` puts into the space |

A `Linkage` is one sentence, or one part of a sentence that was cut: its `start` and `end` in
the text, in bytes, its `words`, the `links` of the kept linkages of its phrases, its
`phrases` by their first word, the words set `aside` (by their numbers), whether one linkage
links every word but those (`linked`: it is then the only phrase), and whether it is a
`whole` sentence. A `LinkPhrase` is its `first` and `last` word, its `heads` (the head in each
kept linkage; none when it is a whole linkage), the `cost` its kept linkages share, and its
`readings`: each is a list of `Link`s, those of one kept linkage. Of the kept linkages only those
whose links are the shortest in all give one: "a cat in the park on a hill" may hang "on" from
"cat", from "park" or from the verb at the same cost, and the reading hangs it from "park", the
nearest. Linkages that join the same words by links of the same types - the capital letters a
link's name begins with - are one reading, which has the links of each. What a phrase says in
every one of its `readings` holds however it is read; of a phrase with more than 64, 64 are given. A
`LinkedWord` is its `form` as written, its `start` and `end` (the walls take no bytes), the
`entries` some kept linkage reads it as, and whether it was `guessed` (read by its class or as
unknown). A `Link` joins the words `left` and `right` (their numbers in the sentence, 0 the
first) with its `label` ("Ss", "MVp"), says which end is the `head` when its connectors mark
one (1 the left word, -1 the right, 0 unmarked), and whether every kept linkage of the
phrases around it has it (`sure`) or only some do. A `LinkReader` is the grammar's `name`;
what it holds besides is the module's, as is what a `LinkSpan` holds.

```conforma
import "std:links";

def run() -> Result<Unit, String> with actor_io, io {
  var files: Map<String, String> = map();
  files["xx/4.0.dict"] = "LEFT-WALL: Wd+;\n<noun>: {@A-} & {D-} & ((Wd- & Ss+) or O-);\nthe a: D+;\ndog cat: <noun>;\nbig: A+;\nsees: Ss- & {O+};\nsaw: [Ss- & {O+}] or (A+ & O-);\n";
  let grammar = try links_compile(files, "xx");
  try links_load("tiny", grammar);
  print(try links_names("tiny"));
  print(try links_space("tiny"), "entries in LinkDictionary");
  let reader = try links_reader("tiny");
  for s in try read_links(reader, "the big dog sees a cat\nthe cat saw a dog\nthe dog the sees a cat") {
    print(s.linked, s.phrases[0].cost, s.aside);
    for l in s.links {
      var mark = "";
      if (!l.sure) {
        mark = " (some linkages)";
      }
      print("  " + s.words[l.left].form + " " + l.label + " " + s.words[l.right].form + mark);
    }
  }
  // a stretch read, and grown by the one after it
  let left = try link_span(reader, "the big dog", true);
  let right = try link_span(reader, " sees a cat", false);
  let both = read_span(reader, try join_spans(reader, left, right));
  print(both.linked, len(both.links), both.words[5].start);
  return Ok();
}

def main() -> Int with actor_io, io {
  match (run()) {
    Ok() => {
      return 0;
    }
    Err(e) => {
      print(e);
      return 1;
    }
  }
}
```

prints

```
[W, A, D, S, O]
58 entries in LinkDictionary
true 0 []
  LEFT-WALL Wd dog
  the D dog
  big A dog
  dog Ss sees
  sees O cat
  a D cat
true 1 []
  LEFT-WALL Wd cat
  the D cat
  cat Ss saw
  saw O dog
  a D dog
true 0 [3]
  LEFT-WALL Wd dog
  the D dog
  dog Ss sees
  sees O cat
  a D cat
true 6 17
```

The names of a module are the program's names once it is imported with a plain
`import "std:list";`: such a program does not declare a `sort` of its own (E0305) unless
that one is `private`. Imported by name - `import "std:list" as list;` - the module
keeps its names to itself and the program calls `list.sort(inout xs)`. A mistake that shows only inside a module - sorting a list of
structs with `sort`, which compares with `<` - is reported at the module's line, under
the module's name, and a note points to the call in the program that asked for the
function (`sort<Row>` is made for this call).

## Ordered maps and sets shared by threads

`ParMap<K, V>` and `ParSet<T>` keep their entries in the order of their keys, and can keep
them in other orders too - by a part of each value, or by a point in a Z order - each
order walked forwards and backwards, from a key, between two keys, stopping where the
program says. `par_map()` and `par_set()` make an empty one, of the type the place it goes
to says (E0312 where nothing says it). Like an Atomic, every copy - a `let`, an argument, a
field, what a `fn` takes along, a message - is the same map, and every operation but the
making of an index is lock-free: the calls of `par_for`, `par_fold` and `par_collect` on
several threads, and actors, put, take out and walk one map at once without a lock (a
thread that finds another halfway through a change helps it along or goes round it).

A key is ordered by its value: numbers as numbers (a Float `-0.0` is `0.0`, and a NaN comes
after every other Float), a String byte by byte (a prefix first), `false` before `true`, a
list item by item (a shorter list first where one is the start of the other), a struct
field by field, an enum by its variant - in the order the enum declares them; `None` before
`Some`, `Ok` before `Err` - and then by what it holds. A key that is a function, an Atomic, a
map or something holding one has no order (E0302).

| Operation | Gives |
|---|---|
| `m.put(k, v)` | the value `k` had, as an `Option`; `v` takes its place |
| `m.put_new(k, v)` | whether `k` was new: a key that is there keeps its value |
| `s.add(x)` | whether `x` was new |
| `m.remove(k)`, `s.remove(x)` | the value taken out, as an `Option`; whether `x` was there |
| `m.size()` | the number of entries |
| `m.get(k)`, `m.has(k)` | the value of the key, as an `Option`; whether there is one |
| `m.first()`, `m.last()` | the value with the lowest, the highest key, as an `Option` |
| `m.first_key()`, `m.last_key()` | the key of that entry (a set's value) |
| `m.pop_first()`, `m.pop_last()` | the value with the lowest, the highest key, taken out |
| `m.walk(f)`, `m.walk_back(f)` | nothing: `f` is called with each entry, lowest key first, highest first, until it gives `false` |
| `m.walk_from(k, f)`, `m.walk_back_from(k, f)` | the same from `k` on: the keys from `k` up, from `k` down |
| `m.walk_between(lo, hi, f)`, `m.walk_back_between(lo, hi, f)` | the same for the keys from `lo` to `hi`, both included |
| `m.keys_from(k, n)`, `m.values_from(k, n)` | a `List` of at most `n` keys, values, from `k` up |
| `m.within(lo, hi, f)` | nothing: `f` is called with each entry whose key lies in the box from `lo` to `hi` (below) |
| `m.index(f)`, `m.index_z(f)` | a new order of the same entries: a `ParIndex` (below) |

The function a walk calls takes a map's key and value - `fn(k, v)` - or a set's value -
`fn(x)` - and gives a `Bool`: `false` stops the walk. It runs on the thread that walks.
It is a function kept as a value (it changes no `var` around it, E0325), so it changes an
Atomic or another map, or the walk is a `keys_from` that gives a list.

An index orders the same entries by a key its function works out from each value:
`m.index(fn(v) => v.age)` is a `ParIndex<Int, K, V>` of a `ParMap<K, V>`, `s.index(f)` a
`ParIndex<I, T>` of a `ParSet<T>`. It reads as the map or set does - `get`, `has`, the
firsts and lasts, the pops, the walks, `keys_from` and `values_from` take its key and give
the map's keys and values - and it changes only through them (E0302): an entry goes into
every order at one moment and leaves every order at one moment, so a walk of an index never
sees an entry its map no longer has, and `pop_first` of an index takes the entry out of the
map and of every other index. Entries with the same key in an index come in the order
they were put. A map is reached from its values this way. The key function is called by
each thread that puts a value, so it gives the key and does nothing else (E0327). An index
is made before the first value goes in (E0900 after it), and a map or set has at most 7.

`index_z(f)` orders the entries by a point - a struct of 1 to 16 numbers, each an integer
of at most 64 bits, a Float or an F32 - in Z order: the bits of the coordinates interleaved,
the highest first, the first field first where two coordinates differ at the same bit.
`within(lo, hi, f)` calls `f` with the entries whose point lies in the box between `lo` and
`hi` (each coordinate from the one of `lo` to the one of `hi`, both included), in Z order;
where the order leaves the box it jumps to the next point of the order that is in it
(BIGMIN), so the stretches of the order outside the box are not read. On an ordinary order
whose key is a number or a struct of numbers, `within` walks the keys from `lo` to `hi`
and calls `f` with those in the box.

Two threads that put one key at once take effect one after the other, as if one had come
first: the first finds the value that was there (`None` where there was none), the other
finds the first one's value, and the value that stays is the one no `put` gave back. Of
any number of threads, one finds what was there before them all. A walk sees each entry
that is in the map from its start to its end, and may or may not see those put or taken
out while it walks; in the order of the keys it sees a key once, in an index it may see a
key whose value was replaced while it walked once with each value.

`print` shows `ParMap{apple: 7, pear: 12}`, `ParSet{1, 2}` and `ParIndex{...}` with the
entries in their order, as they are when the line is printed, after every argument of the
`print` has been worked out. Two maps are not compared (E0302), and a map is no map key
and has no packed form (E0302). A map travels in a message, and the actor that gets it
shares it. It is not kept in an actor's state (E0704): a snapshot holds values. An entry
taken out is freed once no thread can still be reading it (epoch-based reclamation). Each
order keeps its keys in sorted chunks of up to 64 under a lock-free skip list. The word
of a chunk's header holds the chunk and how many of its cells are in use: a new key at the
end of a chunk with room is written in the next cell and counted in by one
compare-exchange of that word, so keys that come in rising order, from one thread or from
several, fill chunks without copying them; any other change installs a copy of the chunk
by one compare-exchange. A full chunk is split in two by steps that any thread can finish,
and a walk reads a chunk as an array. Each cell keeps the first 8 bytes of its key (in Z
order the first 64 bits of the interleaved coordinates), so most comparisons in a search
load no key. A new key, its entry and its places in the indexes are one allocation. A compiled program and a
WebAssembly one keep the same store as the interpreter.

```conforma
let stock: ParMap<String, Int> = par_map();
let by_count = stock.index(fn(n) => n);
print(stock.put("pear", 12), stock.put("fig", 3), stock.put("apple", 7), stock.put("fig", 30), stock.put_new("pear", 1));
print(stock, by_count, stock.get("fig"), by_count.first_key(), by_count.keys_from(10, 5));
by_count.walk_back(fn(name, n) {
  print(name, n);
  return n > 10;
});
stock.walk_between("b", "g", fn(name, n) {
  print("between", name, n);
  return true;
});
print(by_count.pop_first(), stock.has("apple"), stock.remove("fig"), stock);
```

prints

```
None None None Some(3) false
ParMap{apple: 7, fig: 30, pear: 12} ParIndex{apple: 7, pear: 12, fig: 30} Some(30) Some(apple) [pear, fig]
fig 30
pear 12
apple 7
between fig 30
Some(7) false Some(30) ParMap{pear: 12}
```

A set of places, a Z order of where they are and an order of their names, filled by 100
calls on the program's threads; then 1000 puts of one key, of which one finds none:

```conforma
import "std:list";

struct At {
  x: Float,
  y: Float,
}

struct Place {
  name: String,
  at: At,
}

let places: ParSet<Place> = par_set();
let grid = places.index_z(fn(p) => p.at);
let by_name = places.index(fn(p) => p.name);
par_for(range(0, 100), fn(i) => places.add(Place("p" + str(i), At(float(i % 10), float(i / 10)))));
grid.within(At(2.0, 3.0), At(3.0, 4.0), fn(p) {
  print(p.name, p.at.x, p.at.y);
  return true;
});
let one: ParMap<Int, Int> = par_map();
let found_none = atomic(0);
par_for(range(0, 1000), fn(i) {
  if (is_none(one.put(0, i))) {
    found_none.fetch_add(1);
  }
});
print(places.size(), by_name.first_key(), by_name.last_key(), grid.pop_last(), places.size(), found_none.load(), one.size());
```

prints

```
p32 2 3
p33 3 3
p42 2 4
p43 3 4
100 Some(Place(name: p0, at: At(x: 0, y: 0))) Some(Place(name: p99, at: At(x: 9, y: 9))) Some(Place(name: p99, at: At(x: 9, y: 9))) 99 1 1
```

## Files and streams

A file is read and written a piece at a time, of a size the program chooses, so the
memory a program uses does not grow with the file it works on. Every operation needs the
`io` effect and answers with a `Result`, whose error is a sentence naming the file and
what the operating system said.

| Call | Gives |
|---|---|
| `open(path)`, `create(path)`, `open_append(path)` | `Result<File, String>`: for reading; for writing, emptied first; for writing at the end |
| `stdin()`, `stdout()`, `stderr()` | the `File` of a standard stream |
| `read(f, most)` | `Result<Bytes, String>`: at most `most` bytes, none at the end of the file |
| `read_line(f)` | `Result<Option<String>, String>`: the next line without its end, `None` at the end of the file |
| `write(f, data)` | `data` is a `String` or `Bytes`; `Result<Unit, String>` |
| `flush(f)`, `sync(f)`, `close(f)` | hands what was written to the operating system; forces it to the device; ends the use of the file. `flush(stdout())` hands over what was printed and written to `stdout()` before it |
| `seek(f, at)`, `position(f)` | moves to a byte position from the start; tells the position |
| `file_exists(path)`, `file_size(path)` | a `Bool`; `Result<Int, String>` |
| `rename_file(from, to)`, `remove_file(path)` | `Result<Unit, String>`; a rename within one file system replaces `to` in one step |

```conforma
def save(path: String, lines: Int) -> Result<Unit, String> with io {
  let part = path + ".part";
  let out = try create(part);
  for i in 0 .. lines {
    try write(out, "line " + str(i) + "\n");
  }
  try sync(out);
  try close(out);
  return rename_file(part, path);
}

def count(path: String) -> Result<Int, String> with io {
  let f = try open(path);
  var newlines = 0;
  while (true) {
    let chunk = try read(f, 4096);
    if (len(chunk) == 0) {
      break;
    }
    for b in chunk {
      if (b == 10) {
        newlines += 1;
      }
    }
  }
  try close(f);
  return Ok(newlines);
}

def main() -> Result<Unit, String> with io {
  let path = "language_example.txt";
  try save(path, 1000);
  print(try count(path), try file_size(path), is_err(open("no/such/file")));
  return remove_file(path);
}
```

prints

```
1000 8890 true
```

`save` is how a file is replaced safely: written under another name, forced to the
device, then given its name. A reader sees the old file or the new one, never half of
one. A `File` stays in the function or handler that opened it, or goes to a function as
an argument; it is not a field, not an item of a map and not part of a message.

What `print` gives and what is written to `stdout()` go out through one writer, in the order
the program gave them, and the operating system gets them when the writer gets to them:
at the latest when the program ends. `flush(stdout())` returns once everything given before
it is handed over, and reading `stdin()` does the same before it waits. So a program that
answers what it reads, one line at a time, is read as it answers, while its input is still
open. `answer` is such a program, given `stdin()`; here it is given a file:

```conforma
def answer(input: File) -> Result<Int, String> with io {
  var answered = 0;
  while (true) {
    match (try read_line(input)) {
      None => {
        break;
      }
      Some(line) => {
        print("got", line);
        try flush(stdout());
        answered += 1;
      }
    }
  }
  return Ok(answered);
}

def main() -> Result<Unit, String> with io {
  print("ready");
  let path = "language_answers.txt";
  let out = try create(path);
  try write(out, "pear\nfig\n");
  try close(out);
  let input = try open(path);
  print("answered", try answer(input));
  try close(input);
  return remove_file(path);
}
```

prints

```
ready
got pear
got fig
answered 2
```

Directories, the environment and the operating system's random bytes need `io` too:

| Call | Gives |
|---|---|
| `list_dir(path)` | `Result<List<String>, String>`: the names in a directory, without `.` and `..`, in the order of their bytes, so that every machine lists a directory alike |
| `make_dir(path)` | `Result<Unit, String>`: makes each directory of the path that is not there yet; one that is there is kept, a file in the way is an error |
| `remove_dir(path)` | `Result<Unit, String>`: removes an empty directory |
| `is_dir(path)` | a `Bool`: there is a directory at `path` |
| `modified_ms(path)` | `Result<Int, String>`: when the file or directory was last changed, in milliseconds since 1970-01-01T00:00:00Z, as `unix_ms()` counts |
| `env(name)` | `Option<String>`: the variable of the environment the program was started with; a WebAssembly program has the same as a native one |
| `random_bytes(n)` | `Bytes`: `n` bytes from the operating system's source of randomness (`/dev/urandom`), for keys and nonces; at most 1073741824 at a time |

```conforma
// A directory and everything in it, or a file.
def remove_all(path: String) -> Result<Unit, String> with io {
  if (!is_dir(path)) {
    return remove_file(path);
  }
  let names = try list_dir(path);
  for name in names {
    try remove_all(path + "/" + name);
  }
  return remove_dir(path);
}

def main() -> Result<Unit, String> with io {
  let root = "dir_example";
  try make_dir(root + "/objects/ab");
  for name in ["HEAD", "objects/ab/12", "objects/ab/03"] {
    let f = try create(root + "/" + name);
    try close(f);
  }
  print(try list_dir(root), try list_dir(root + "/objects/ab"), is_dir(root + "/HEAD"));
  print(len(random_bytes(32)), env("DIR_EXAMPLE_UNSET"));
  return remove_all(root);
}
```

prints

```
[HEAD, objects] [03, 12] false
32 None
```

## Packed records

`pack(value)` gives the bytes of a value; `unpack(bytes)` gives the value back, as a
`Result`. The bytes hold no names and no type descriptions: the layout is the type,
which both sides know from the program. A record is therefore as small as its content,
and there is no text to parse.

```conforma
enum Shape {
  Circle(Float),
  Rect(Float, Float),
  Empty
}

struct Fact {
  subject: String,
  relation: U16,
  weight: Int,
  shape: Shape
}

def read(data: Bytes) -> Result<Fact, String> {
  return unpack(data);
}

def main() -> Result<Unit, String> {
  let f = Fact("water", 3, -5, Rect(1.5, 2));
  let data = pack(f);
  let back = try read(data);
  print(len(data), back == f, back);
  print(read(slice(data, 0, 10)));
  return Ok();
}
```

prints

```
25 true Fact(subject: water, relation: 3, weight: -5, shape: Rect(1.5, 2))
Err(cannot unpack: the data ends inside a Float (it is 10 bytes long))
```

`unpack` reads the type that the place it goes to names: a `let` with a type, a
`return`, an argument - or, behind `try`, the type of the value (`let f: Fact = try
unpack(data);`). Where nothing names it, that is an error (E0312).

| Type | Packed as |
|---|---|
| `Int`, `I8`, `I16`, `I32` | a varint of the zigzag form: -64 .. 63 take one byte |
| `U16`, `U32`, `U64` | a varint: seven bits a byte, low bits first |
| `U8`, `Bool` | one byte |
| `Float` | eight bytes, IEEE 754, low byte first |
| `F32` | four bytes, IEEE 754, low byte first |
| `String`, `Bytes` | the length in bytes as a varint, then the bytes |
| `Vec`, `List<T>` | the count as a varint, then the items (a `Vec` item is eight bytes) |
| `Array<T, N>` | the `N` items alone, with no count |
| `Map<K, V>` | the count as a varint, then key and value of each entry, in the map's order |
| `Option<T>` | one byte, 0 for `None` or 1 for `Some`, then the value |
| `Result<T, E>` | one byte, 0 for `Ok` or 1 for `Err`, then the value |
| a struct | its fields, in the order they are declared |
| an enum | the number of the variant as a varint, then what it holds |

Everything else - a point, a qubit, a file, an actor, an angle - has no packed form
(E0302). A value has one packed form, so equal values are equal bytes, on every machine.

`unpack` trusts nothing. A count larger than the bytes that follow, a number that does
not fit its type or is not in its shortest form, a variant that the enum does not have,
a key twice in a map, bytes left over, data nested more than 512 deep: each is an `Err`
that says what and at which byte, and none of them makes the program reserve memory for
what is not there.

The layout is the type: a field added to a struct changes the bytes. A program that has
to read what an older version wrote keeps the older struct and converts, or packs a
version number first.

## Compiling ahead of time

```
conforma build program.conforma -o program
./program first second
```

`build` checks the program and translates it to one C++20 translation unit with static
types - an `Int` is a 64-bit integer in a register, a struct is a struct, a
`List<Fact>` is a vector of structs, `match` is a switch - and compiles that with the
system's C++ compiler at `-O2`, linked with the runtime library for actors, spaces and
the quantum simulators. It is compiled with `-ffp-contract=off`: each `*`, `+` and `-`
of a Float or an F32 rounds on its own, as in the interpreter, and none is fused with
the next into one multiply-add (which rounds once, and so can give another number:
`big * 10.0 - big * 10.0` with `big = 1e308` is not a number, but -inf fused). `conforma emit-cpp` prints the translation unit. The executable starts in `main` (or at the first
statement), takes its arguments from the command line, and exits with the status `main`
returns.

The executable carries what the program uses. There is no compiler and no interpreter in it,
and of the program's text only the lines a run-time error can point at. Its spaces, gates and
settings are set up from a few bytes `build` wrote, with nothing parsed when it starts. The
runtime comes in parts - spaces, the quantum machine, the geometric algebra, grammars, link
dictionaries - and a program is linked with those it uses; the linker leaves out every
function and table nothing reaches, and the names of the rest (`--keep-cpp` keeps those, for
a debugger). A program that prints a line is 0.67 MB, and one that searches a space 1.3 MB,
where both were 5.5 MB with everything in them (Linux on x86-64, g++ 13).

A value is moved, not copied, where a variable is read for the last time. When a `let`,
an assignment, a `return`, `append`, a list, a constructor (`Some`, `Ok`, `Err`, a
variant, a struct) or a built-in function keeps the value of a variable declared with
`let` or `var`, and nothing reads that variable again on any path, the list, string or
map changes owner and nothing is copied. The value inside a `try`'s result moves out of
it too, and so do the parts of a value that a `match` statement looks into when that
value is its own - what a call gave, not a variable or a part of one - and no case has a
condition: a name the case gives, read for the last time, takes its part. Everywhere else
the value is copied, as the language says:

- a variable declared outside a loop and read inside it is read again each time round;
- a name a case of `match` gives, when the `match` looks into a variable or a case has a
  condition, and a loop variable, can look into the value the `match` or the loop looks
  into, so that value stays as long as the name is read;
- a variable read twice in one statement (`[row, row]`) is copied;
- a parameter belongs to the caller and is never moved.

What is small and lives for one call stays on the stack; what grows goes on the heap once,
at its size where that is known. The arguments of a built-in are made where the call
stands and read there, with nothing allocated to pass them (and up to six are pointed to
from the stack); an `Array<T, N>` is held where it is declared, as the hashes of
`std:hash` hold their schedules; `unpack` gives a list or a map, whose count it reads first,
all its room at once - a map's table the smallest power of two that keeps it at most half
full, 2^ceil(log2 2n) slots for n entries - where growing one entry at a time doubles it
and copies it each time.

The program does the same either way: only copies are left out. Reading the 6.4 MB
document of the `std:json` measurement in [the library](#the-library) took 436-459 ms
when these values were copied and takes 162-175 ms now.

A loop over `bytes(s)`, `keys(m)` or `values(m)` makes no list: it walks the bytes of the
string or the entries of the map where they are, and in a loop over `keys(m)`, `m[k]` with
`k` the loop's key is the entry the loop is at, found without a lookup. When the body
changes `s` or `m`, the loop walks a copy of the string, or of the map's keys or values,
made before it starts, as the language says. Writing the same document went from 177-199
ms to 154-172 ms with this.

A loop over a range whose every statement appends what is the same each time round - a number,
a `Bool`, a variable that holds one, an empty list - to a list of its own (`for i in 0 .. n {
xs.append(0); t.rows.append(-1); }`) gives each list its copies at once, with room made for all of
them, instead of asking for room one item at a time.

The compiler needs a C++20 compiler on the machine that builds (`--cxx`, `$CXX` or
`c++`) and the runtime (`--runtime DIR`, `$CONFORMA_HOME`, or beside the `conforma`
binary). The machine that runs the executable needs neither. Conforma does not emit
machine code itself.

Both back ends are held to the same behaviour: every program on this page, every
example and every program of `tests/native/` is run by the interpreter and as a compiled
executable, and standard output, standard error and the exit status are compared.
Measured times are in the [README](../README.md#measured).

### WebAssembly

```
conforma build --target wasm program.conforma -o program
node program.js first second
```

With `--target wasm` the same translation unit is compiled by Emscripten's `em++`
(`--cxx`, `$EMXX` or `em++`) and linked with the runtime compiled for WebAssembly,
`lib/wasm/libconforma.a` beside the native library (`docker build --target wasm` shows
the two commands that make it). The program is compiled with `-O2`, as the runtime is;
the link is Emscripten's quick one (`-O1`), without its pass over the whole module, which
would make the module an eighth smaller and the build more than twice as long (measured
on the programs of `bench/`). The result is two files: `program.wasm`, the module, and
`program.js`, which loads and starts it. `node program.js` takes the program's arguments
and `--seed N` as the executable does, reads standard input, writes standard output and
standard error, and ends with the status `main` returns. Files are the files of the
machine, under the names the program gives, and the two clocks are the machine's:
`clock_ns()` never goes back, `unix_ms()` is the time of day. A run-time error is
reported with its line, and so are calls nested too deep: the module's stack is as large
as the stack of a native program's main thread (8 MiB).

A WebAssembly program runs on one thread. Its actors take their messages in the order the
seed gives, as with `threads: 0`. A pool of threads is refused: `system { threads: 4 }`
when the program is built (E0801, with the line), `--threads 4` when it is started (an
error, exit status 2).

The comparison above is made for WebAssembly too: the same programs, compiled with
`--target wasm` and run by Node.js, against the interpreter.

## Calling C++

A program calls functions written in C++ through an `extern` block. The block names a
header, and the C++ files to compile with the program, if any; each `def` in it says how
the program calls a function, and the C++ name it has, after `=`, when that is not the
same name:

```
extern "<cmath>" {
  def root(x: Float) -> Float = "std::sqrt";
}

extern "geo.hpp", "geo.cpp" {
  // Changes the caller's list in place.
  def scale(inout xs: List<Float>, by: Float) = "geo::scale";
  def shout(text: String) -> String = "geo::shout";
  def checked(x: Int) -> Int with io = "geo::checked";
}

def main() -> Int with io {
  var xs: List<Float> = [1.0, 2.0, 3.0];
  scale(inout xs, root(4.0));
  print(xs, shout("done"), checked(4));
  return 0;
}
```

with `geo.hpp`:

```
#include <cstdint>
#include <string>
#include <vector>

namespace geo {
void scale(std::vector<double>& xs, double by);
std::string shout(const std::string& text);
std::int64_t checked(std::int64_t x);  // throws std::invalid_argument when x < 0
}
```

A header in angle brackets is one of the system's. Any other header, and each C++ file, is
a path from the directory of the file that holds the block, as an `import` is. `conforma
build` compiles the C++ files with the program, with the same compiler and options, and
links them in; `--link ARG` (as often as needed) hands the linker a library (`--link
-lz`, `--link -L/opt/lib`) or an object file. With `--target wasm` the C++ files are
compiled by `em++` as the program is.

What a function written in C++ takes and gives crosses as it is, with no conversion and
no copy: a parameter is the C++ type the program has for it, a `const&` for a string, a
list or an array, and a reference for an `inout` one, which the C++ function changes in
place.

| Conforma | C++ |
|---|---|
| `Bool`, `Int`, `Float` | `bool`, `std::int64_t`, `double` |
| `F32`, `U8` - `U64`, `I8` - `I32` | `float`, `std::uint8_t` - `std::uint64_t`, `std::int8_t` - `std::int32_t` |
| `U128`, `I128` | `unsigned __int128`, `__int128` |
| `String` | `std::string` |
| `Vec` | `std::vector<double>` |
| `List<T>`, `Bytes` | `std::vector<T>`, `std::vector<std::uint8_t>` |
| `Array<T, N>` | `std::array<T, N>` |

A function that gives nothing (no `->`) may be a `void` one in C++. Other types - an
`Option`, a `Result`, a map, a struct, a function, a qubit - do not cross (E0329). A
function written in C++ has the effects its `def` says, as any other: one that reads or
writes files, or prints, is declared `with io`. It is a plain function: not a function of
a type, with no type parameters, and not `main`. It is called, kept as a value and handed
to functions as one written in Conforma is.

An exception the C++ function throws is an error of the program, at the `def`. Called with
`-2`, `checked` throws, and the program ends with:

```
geo.conforma:9:7: error[E0900]: the C++ function `geo::checked` failed: a negative number: -2
 9 |   def checked(x: Int) -> Int with io = "geo::checked";
   |       ^^^^^^^
```

The interpreter has no C++ to call, so a program with an `extern` block runs compiled:
`conforma run` builds it in a directory of its own, runs it with the same arguments,
returns its exit status and removes the directory; `explain`, `export-qasm` and the
`repl` refuse it (E0802). The checker, `fmt` and `emit-cpp` take it as any program.
`tests/native/compiled/extern.conforma` calls the system's `std::sqrt` and `std::hypot`,
and a header and a C++ file beside it, with every type above, natively and in
WebAssembly.

## Calling Conforma from C and JavaScript

A program offers functions to C and JavaScript with `export def`. `conforma build --lib`
builds it as a library: natively `geo.a` and `geo.h`, which a C or C++ program includes
and links, and with `--target wasm` `geo.wasm` and `geo.js`, which a page, a worker or
Node.js loads.

```
// geo.conforma
print("geo is ready");  // once, at the first call

export def add(a: Int, b: Int) -> Int {
  return a + b;
}

export def greet(name: String) -> String {
  return "hello, " + name + "!";
}

export def scaled(xs: List<F32>, by: F32) -> List<F32> {
  var out: List<F32> = [];
  for x in xs {
    out.append(x * by);
  }
  return out;
}
```

From C, each is a function of its name, declared in `geo.h`:

```
// conforma build --lib geo.conforma
// cc -c main.c && c++ main.o geo.a -pthread -o main
#include <stdio.h>
#include "geo.h"

int main(void) {
  printf("%lld\n", (long long)add(40, 2));
  size_t n = greet("C", 1);
  printf("%.*s\n", (int)n, (const char*)conforma_result());
  if (conforma_error() != NULL) fputs(conforma_error(), stderr);
  conforma_close();
  return 0;
}
```

From JavaScript, `conformaLoad()` gives a promise of an object with a function for each:

```
// conforma build --target wasm --lib geo.conforma
const conformaLoad = require('./geo.js');  // or a <script src="geo.js">
conformaLoad().then((geo) => {
  console.log(geo.add(40n, 2n));             // 42n
  console.log(geo.greet('JavaScript'));      // hello, JavaScript!
  console.log(geo.scaled([0.5, 1.5], 2));    // Float32Array [ 1, 3 ]
});
```

What crosses, and how each side holds it:

| Conforma | C | JavaScript |
|---|---|---|
| `Bool` | `bool` | a boolean |
| `Int`, `U64` | `int64_t`, `uint64_t` | a BigInt (a number is taken too) |
| `Float`, `F32` | `double`, `float` | a number |
| `U8` - `U32`, `I8` - `I32` | `uint8_t` - `uint32_t`, `int8_t` - `int32_t` | a number |
| `String` | `const char* s, size_t s_size`: the bytes, in UTF-8 | a string |
| `Bytes` | `const uint8_t* b, size_t b_count` | a `Uint8Array` |
| `List<T>` of numbers, `Vec` | `const T* xs, size_t xs_count` | a typed array (`Float32Array`, `BigInt64Array`, ...); an array is taken too |

A function that gives a String, Bytes or a list gives C its length (bytes or items) and
leaves what it gave at `conforma_result()`, until the next call on the thread; JavaScript
gets the string or a typed array of its own. A function that gives nothing is a `void`
one. Other types - an `Option`, a `Result`, a map, a struct, a list of strings, an array,
a 128-bit number, a function, a qubit - do not cross (E0330); neither does an `inout`
parameter, since C and JavaScript hand over copies. An exported function is a plain
function: not `main`, not a function of a type, without type parameters or functions as
parameters. Its name is its C name, so it is not a word of C or C++ (`double`), a function
of the C library (`free`), or one that starts with `conforma_`, and two functions are not
exported by the same name.

The first call starts the program: its declarations are applied and its statements
outside functions run, once. Then the program stays, with its actors, for the calls that
follow, until `conforma_close()` (JavaScript: `close()`) passivates the actors and writes
their state, as the end of a program does; a call after that starts it again. Calls run
one at a time: a call made while another runs, from another thread, waits for it, spinning
on an atomic flag (no lock); one made from inside a call, by C++ the program calls, fails
with an error instead of waiting for itself. After each call the actors work until none has anything left
to do.

An error in a call - a run-time error, or an actor that failed while it worked - makes the
function give 0 (nothing, a `false`, an empty result). `conforma_error()` then gives the
message, with the line, as `conforma run` reports it, until the next call on the thread,
and null after a call that went well; in JavaScript the function throws an `Error` with
that message. The library's next call works as before.

A WebAssembly library's files are in memory (Emscripten's), not the machine's, so that it
loads in a browser as well as in Node.js; its program has no pool of threads.
`tests/native/exported/exported.conforma` is built as a library and called from C,
natively, and from JavaScript in Node.js and in a page that Chromium shows
(`tests/browser.sh`), with every type above, an actor, an error and a `close()`.

A library whose math backend is `gpu` or `qpu` runs its kernels on the browser's GPU where
the browser has WebGPU and JavaScript Promise Integration (see "The chains `gpu` and `qpu`"
below). Its functions then give Promises, run one after another, and the object's `async` is
`true`; elsewhere `async` is `false` and each function gives its result. `await` takes both:

```
const geo = await conformaLoad({ math: 'gpu' });  // or { webgpu: false }: no WebGPU
console.log(geo.async, await geo.add(40n, 2n));  // true 42n, in a browser with WebGPU
```

## Math on vectors and matrices

Arithmetic on vectors is done by fused kernels. An expression of `+ - * /` and unary `-`
whose value is a `Vec`, with `Vec` and number operands, is one kernel: one pass over the
items that makes no list in between. `dot(x, y)` and `norm(x)` are kernels that sum, and so
are three built-ins on matrices, a matrix being a `List<Vec>` of rows:

| Built-in | Gives |
|---|---|
| `matvec(m, x)` | a `Vec`: the dot of each row of `m` with `x` |
| `dots(a, b)` | a `List<Vec>`: row `r` holds the dot of row `r` of `a` with each row of `b` |
| `distances(m, q)` | a `Vec`: the distance from each row of `m` to the point `q` |

The operands of a kernel may be expressions of any kind (`dot(a + b, a - b)` is one kernel
over `a` and `b`); they are evaluated once, left to right. Vectors of different sizes are an
error at the operation that joins them (E0900 "the two vectors have different sizes"), and a
row of a matrix that is not the size of the vector at the call that takes it. `v / s`
divides each item by `s`, and `v += w`, `v -= w`, `v *= s` and `v /= s` are kernels that
write into `v`.

`abs`, `sqrt`, `exp`, `acos` and `asin` of a `Vec` work on each item, and they are
operations of the kernel too: `sqrt(abs(a - b) * 0.5)` over two `Vec`s is one kernel. `abs` and `sqrt` are exact or correctly rounded; `exp`, `acos` and `asin` are the C
library's. `acos` and `asin` of a `Vec` first clip each item to `[-1, 1]` (so `acos` of
1.0000000001, a cosine rounded past 1, is 0, not NaN); of a single number they do not.

```conforma
let d = [0.0, 1.0, 2.0];
print(exp(d * 0.0), sqrt(abs([-4.0, 9.0])), abs(d - [1.0, 1.0, 1.0]));
print(acos([1.0, 2.0, -3.0]), asin([1.5, 0.0]));
```

prints

```
[1, 1, 1] [2, 3] [1, 0, 1]
[0, 0, 3.14159] [1.5708, 0]
```

```conforma
let a = [1.0, 2.0, 3.0];
let b = [0.5, -1.0, 4.0];
print(a + b * 2.0, a / 4.0, dot(a, b), norm([3.0, 4.0]));
let m = [[1.0, 0.0, 0.0], [0.0, 2.0, 0.0], [1.0, 1.0, 1.0]];
print(matvec(m, a), distances([[0.0, 0.0], [3.0, 4.0]], [0.0, 0.0]));
print(dots(m, [a, b]));
```

prints

```
[2, 0, 11] [0.25, 0.5, 0.75] 10.5 5
[1, 4, 6] [0, 5]
[[1, 0.5], [4, -2], [6, 3.5]]
```

`dot_accurate(x, y)` and `norm_accurate(x)` are `dot` and `norm` summed as if in about twice
the precision of a double and rounded once (the [accurate sum](#the-accurate-sum) below):
where the items cancel, they keep the digits a plain sum loses.

```conforma
let x = [1e17, 1.0, -1e17];
let ones = [1.0, 1.0, 1.0];
print(dot(x, ones), dot_accurate(x, ones), norm_accurate([3.0, 4.0]));
```

prints

```
0 1 5
```

**The order of a sum is part of the language**, so that every target and every backend
gives the same digits. The items are taken in blocks of 4096, in order. In a block, item
`i` goes to lane `i mod 8`; each lane adds its items in order from `+0.0`, and the block's
sum is `((l0 + l1) + (l2 + l3)) + ((l4 + l5) + (l6 + l7))`. The sum is `+0.0`, plus block 0,
plus block 1, and so on. Each operation on an item is rounded to a double: there is no fused
multiply-add (except in an [accurate sum](#the-accurate-sum), which asks for one). So for 4 items or more, `dot` and `norm` may differ in the last digits from a
loop that adds the items one after the other, and the interpreter, a native program, a
WebAssembly program and a program with a pool of threads print the same.

On the CPU a kernel is a compiled loop: the eight lanes of a sum are unrolled, a map takes
four items a step, a matrix kernel (`matvec`, `dots`, `distances`) is tiled four rows by
four columns by 256 items (four rows at a time when it has one column), and a kernel of 65,536 items or more (for a matrix kernel,
rows times columns times items) is shared out among the program's threads
(`system { threads: N }`) by blocks, the blocks still added in their order.

### The accurate sum

`dot_accurate`, `norm_accurate` and the products of [geometric algebra](#geometric-algebra)
are accurate sums (Ogita, Rump and Oishi's Dot2 and Sum2), in the same lanes and blocks.
An item that is a product `x * y` is taken exactly: `h = x * y` and its rounding error
`e = fma(x, y, -h)`, by the C library's fused multiply-add. Each lane holds a pair `(s, c)`
from `(+0.0, +0.0)`; an item adds `h` to `s` and the rounding error of that addition (TwoSum)
plus `e` to `c`. Pairs join as `(a.s + b.s, (a.c + b.c) + t)`, `t` the rounding error of
`a.s + b.s`, in the tree of a block and then block by block, and the result is `s + c` (or `s`
when `s` is infinite or NaN). The result is as accurate as a sum done in twice the
precision, then rounded once: within one rounding of the exact value, plus about
`(n u)^2` of the sum of the items' sizes (`u = 2^-53`).

### Backends

Every kernel has a description that every backend reads in the same way: its inputs, its
scalars, and what is done to one item, as operations in postfix order on a stack. The C
header `include/conforma/math.h` gives it (`conforma_math_kernel`), with the order of a sum
written down as above. The operations are `+ - * /` and negation, and on one value `ABS`,
`SQRT`, `EXP`, `ACOS` and `ASIN` (the last two clip to `[-1, 1]`); a kernel is a map, a sum,
a sum then its square root, an accurate sum, or an accurate sum then its square root. The geometry of the
[spaces](#spaces) (their distances, the field `omega`, the index's searches) and
[geometric algebra](#geometric-algebra) are kernels of the same kind, offered to the same
backend. A backend is a function that takes a description and either runs it,
writing the result, or hands it back to the CPU:

```c
int run(void* user, const conforma_math_kernel* kernel, double* out);
int conforma_register_math(const char* name, const conforma_math_vtable* vtable, void* user);
int conforma_math_cpu(const conforma_math_kernel* kernel, double* out);
```

A backend is registered by name by C or C++ code in the program's process: the host of a
library (`conforma build --lib`), a C++ function the program calls (`extern`), or a host that
embeds the engine. A program picks a backend by name in its settings: `backend: fpga` for
one registered as `fpga`, or here the engine's own `shared`:

```conforma
math {
  backend: shared,
}

print(dot([1.0, 2.0, 3.0], [4.0, 5.0, 6.0]), [1.0, 2.0] * 3.0);
```

prints

```
32 [3, 6]
```

Then every kernel is offered to that backend first; one it hands back runs on the CPU. A
backend that is not registered when the program starts is an error (E0900 "no math backend
named `fpga` is registered"). Four names are the engine's own: `cpu` (the compiled loops,
the default), `shared` (the CPU running the description itself, as another backend
would, with the same digits as `cpu`), and the chains `gpu` and `qpu` (below). `conforma_math_cpu` runs a description on the CPU,
for a backend that hands a kernel back by doing it itself, or that compares its results. A
backend is called from several threads at once when several actors compute, so it must be
re-entrant. The registry takes no lock: a backend is added with a compare-exchange.

### The chains `gpu` and `qpu`

`gpu` and `qpu` are chains of levels. When a program that names one starts, the engine
takes the first level that is available, and the program runs on it:

| `math { backend: ... }` | its levels, in order |
|---|---|
| `gpu` | 1. the host's GPU device; 2. the engine's Vulkan GPU; 3. the browser's WebGPU (WebAssembly); 4. the GPU simulated on the CPU |
| `qpu` | 1. the host's QPU device; 2. the QPU simulated on the level `gpu` takes (1, 2, 3 or 4) |

- **A device of the host** is one that C or C++ code in the process puts at the head of a
  chain, one of each kind, with `conforma_register_math_device("gpu" or "qpu", &device,
  user)`. Its `available(user)` is asked each time a program names the chain; its
  `run(user, kernel, out)` is a backend's `run`.
- **The engine's Vulkan GPU** is in a build made with `-DCONFORMA_GPU=ON` (CMake; it
  needs the Vulkan headers and `glslangValidator`, which compiles the compute shader
  `src/math_gpu.comp` to SPIR-V into the engine). Vulkan is opened at run time, so the
  binary runs where there is none; the chain takes the first device that does 64-bit
  floats, a discrete GPU before an integrated one before a software one.
  `conforma_math_use_vulkan(0)` keeps the chain off it from then on (1 lets it back) and
  says whether there is one. The Dockerfile's target `gpu` builds it and runs it on Mesa's
  lavapipe, a Vulkan device in software on the CPU.
  The shader runs `NEG` and `ABS`, exact in any double; a kernel with `SQRT`, `EXP`,
  `ACOS` or `ASIN` is handed back to the CPU, since Vulkan's doubles have no `exp`, `acos`
  or `asin` and its double `sqrt` is not correctly rounded. An accurate sum is handed back
  too: Vulkan does not promise a correctly rounded double `fma`, which its digits need.
- **The browser's WebGPU** is the level of a WebAssembly library (`conforma build --target
  wasm --lib`) in a browser that has WebGPU and JavaScript Promise Integration (JSPI:
  `WebAssembly.Suspending` and `WebAssembly.promising`). When the backend is `gpu` or `qpu`
  (the host's choice, else the program's own), the library's loader asks the browser for an
  adapter and a device and compiles the engine's shader in WGSL, the shader of the Vulkan
  level with each double operation worked out exactly on pairs of 32-bit integers (WGSL has
  no 64-bit float): `+`, `-`, `*` and `/` as IEEE 754 binary64 rounds them, to nearest, ties to
  even, subnormals, infinities and NaN included. The module then waits for the GPU at each
  kernel: JSPI suspends it while the device runs the kernel and its results are read back,
  so every function of the library gives a Promise and the loader runs the calls one after
  another (the library's `async` is `true`). `conformaLoad({ webgpu: false })` keeps to the
  GPU simulated on the CPU, and so does a browser without WebGPU or JSPI, Node.js, or a
  device the browser does not give; then each function gives its result, as before. Like the
  Vulkan level it hands back `SQRT`, `EXP`, `ACOS`, `ASIN` and an accurate sum, and a kernel
  larger than the device's storage buffers. The Dockerfile's target `browser` runs it in
  Chromium's headless shell on SwiftShader, a GPU in software on the CPU
  (`tests/native/exported/webgpu.conforma` and `webgpu_qpu.conforma`).
- **The GPU simulated on the CPU** runs what the compute shader runs, invocation by
  invocation, on the CPU's threads, and the operations on one value as the CPU computes
  them; it is always there.
- **The QPU simulated on the gpu** takes a sum whose item is a product `X * Y` (`dot`,
  `norm`, `matvec`, `dots`, `distances`) of at most 65,536 items and 256 results. For each
  result it amplitude-encodes the items of X and of Y (an RY tree each, on a register of up
  to 16 qubits), runs a Hadamard test between them (an ancilla, H, the two encodings each
  controlled by one value of the ancilla, H) and reads the overlap off the probability of
  the ancilla; the result is that times the two lengths. The state vector is held on the CPU,
  and every gate on it and every sum of it is a kernel run by the level `gpu` takes, as are
  the items of X and of Y (`X` may be `acos(b)` or `sqrt(abs(a))`: a kernel the Vulkan GPU
  hands back goes to the GPU simulated on the CPU). A map, any other sum (an accurate one
  among them), or one too large is handed back to the CPU.

**Digits.** Every level of `gpu` gives the digits of `cpu`: the shader takes the items in
the lanes and blocks of the order above, each operation rounded on its own (the tests
compare every level bit for bit, on the device they run on). Every simulated level of
`qpu` gives the same digits as the others. Where X and Y are one description (`norm`,
`distances`) those are the digits of `cpu` too, since the overlap of a state with itself
comes out as exactly 1. Otherwise (`dot`, `matvec`, `dots`) they are the circuit's: the
vectors go through angles and back through their sines and cosines, so they differ from
`cpu`'s by a few units of 2^-52 of the product of the two lengths. The angles, sines and
cosines are the C library's (`atan2`, `sin`, `cos`), so those last digits are the build's:
a WebAssembly build, on Emscripten's C library, can give others than a native one, the same
on each of its levels. A device of the host gives its own digits.

**Which level ran** is never hidden: `math_backend()` gives it as a `String`, and
`conforma run --verbose` prints it on stderr after the run, with how many kernels it ran
and how many it handed back to the CPU, e.g. `math backend: qpu simulated on the gpu
simulated on the CPU (3 kernels ran there, 1 handed back to the CPU)`. The levels are
named `gpu (the host's device)`, `gpu (Vulkan: <device>)`, `gpu (WebGPU: <adapter>)`, `gpu simulated on the CPU`,
`qpu (the host's device)`, and `qpu simulated on the gpu ...` with the level of `gpu`.
`math_backend()` gives `cpu`, `shared` or a registered backend's name for the others.

```conforma
import "std:text";

math {
  backend: qpu,
}

print(norm([3.0, 4.0]), distances([[0.0, 0.0], [3.0, 4.0]], [0.0, 0.0]), [1.0, 2.0] * 2.0);
print(starts_with(math_backend(), "qpu simulated on the gpu"));
```

prints

```
5 [0, 5] [2, 4]
true
```

### The host's choice

A program's kernels are the same whatever runs them, so the backend need not be the
program's to name: the host that starts it may choose one, and every program it starts
from then on offers its kernels to that backend in place of the one it names. The host
chooses with

```c
int conforma_math_choose(const char* name);
```

in C or C++ (a library's host, a program's `extern` function before it starts another), or,
without that, with the environment variable `CONFORMA_MATH`, for a program that
`conforma run` runs and for a built one. A WebAssembly library's loader takes it as
`conformaLoad({ math: "gpu" })`. The name is `cpu`, `shared`, `gpu`, `qpu` (each chain
taking, when the program starts, the first level that is available) or a registered
backend's; `NULL` or `""` withdraws the choice. A name that is none of those is refused
(`conforma_math_choose` gives 0 and changes nothing, and the loader's promise is rejected);
`CONFORMA_MATH` set to such a name stops the program as it starts, with E0900 "no math
backend named `x` is registered (the host's choice, CONFORMA_MATH)". With neither, the
program's own `math { backend }` is the backend, and without that `cpu`.

```conforma
math {
  backend: shared,
}

print(math_backend(), dot([1.0, 2.0], [3.0, 4.0]));
```

prints

```
shared 11
```

and, run as `CONFORMA_MATH=qpu conforma run program.conforma` on a machine with neither a
QPU nor a GPU, `qpu simulated on the gpu simulated on the CPU 11`. The host's choice is not
a setting of the program: `conforma check` and the compiled code are the same either way.

## Spaces

```conforma
space Docs {
  dim: 16,              // coordinates of a point (required)
  model: elliptic,      // elliptic: u and -u are one point; spherical: they differ
  kappa: 1.0,           // curvature; the radius is 1/sqrt(kappa)
  omega0: 1.0,          // the conformal scale where no anchor acts
  M: 8,                 // links per node on the upper layers
  ef_construction: 64,  // beam width while inserting
  ef_search: 32,        // beam width while searching
  seed: 7,              // seed of the index (layer assignment)
  embedding: hash,      // how embed(Docs, text) places a text
}

for title in ["curved space", "actor mailbox", "qubit register"] {
  insert(Docs, title, embed(Docs, title));
}
print(nearest(Docs, embed(Docs, "Qubit Registers"), 1)[0].name, size(Docs), layers(Docs) >= 1);
```

All settings: `dim`, `kappa`, `model`, `omega0`, `M`, `M_max` (links on layer 0),
`ef_construction`, `ef_search`, `alpha` (how strongly a large conformal scale lifts a
point to upper layers), `gamma` and `min_angle_deg` and `prune_mode` (`point` or `edge`)
and `backfill` (neighbour selection), `max_level`, `seed`, `metric` (`midpoint`, `path`,
or a registered plugin), `path_steps`, `embedding` (`hash` or a registered plugin),
`channels` (`one`, the default, or `grade`: a graph for each grade, see
[Channels by grade](#channels-by-grade)), `memory` (MiB the space keeps in memory, see
[A space larger than memory](#a-space-larger-than-memory)).

### Points and distances

A position is a `Vec` of `dim` coordinates; it is normalised to a unit vector. Where a
function takes a position, a `Vec` or a `Point<S>` may be given. Points of two spaces
never mix (E0301), and a literal of the wrong length is an error (E0308).

```conforma
space S { dim: 3, model: elliptic }

let u = point(S, [1.0, 2.0, 2.0]);
let v = point(S, [-1.0, -2.0, -2.0]);
print(u == v, dist(u, v));                 // antipodes are one point

let a = point(S, [1.0, 0.0, 0.0]);
let b = point(S, [1.0, 1.0, 0.0]);
print(round(dist(a, b), 4), angle(a, b) / 1deg);

let id = anchor(S, a, 2.0, 0.5);           // the field: weight 2, width 0.5, centred on a
print(omega(a), round(omega(b), 4));
print(round(a ~ b, 4), round(dist(a, b), 4));
zoom(S, 2.0);
print(round(a ~ b, 4));
```

prints

```
true 0
0.7854 45
3 1.5824
1.7995 0.7854
3.599
```

- `dist(a, b)` is the geodesic distance, `acos(|<a, b>|) / sqrt(kappa)` in an elliptic
  space (without the absolute value in a spherical one); an angle under about 2.6 degrees
  (a cosine above 0.999) is taken from the chord, `2 asin(|a -+ b| / 2)`, where `acos`
  would lose half of its digits. It is exact and pure.
- `omega(p)` is the conformal scale at `p`: `omega0` plus one Gaussian bump per anchor,
  `w exp(-dist^2 / (2 width^2))`, times the zoom. The bumps are summed in the order of a
  kernel's sum (lanes, then blocks), then added to `omega0`.
- `a ~ b`, also written `cdist(a, b)`, is the conformal distance
  `(omega(a) + omega(b)) / 2 * dist(a, b)`. `pathdist(a, b, steps)` integrates the scale
  along the arc instead. Neither is a metric; see [trade-offs](tradeoffs.md).
- `anchor(S, position, weight, width)` adds a bump and returns its index;
  `set_anchor(S, index, weight, width)` changes it; `zoom(S, factor)` scales the whole
  field; `adapt(S, position, target, rate)` moves the field at a position towards a
  target value and returns the new value.

### Searching

```conforma
space S { dim: 4, M: 6, ef_search: 32, seed: 3 }

for i in 0 .. 200 {
  let t = float(i);
  insert(S, "p" + str(i), [sin(t), cos(t * 1.3), sin(t * 0.7), cos(t * 2.1)]);
}
let q = point(S, [0.3, 0.5, -0.2, 0.7]);

let found = nearest(S, q, 5);                   // approximate
let truth = exact(S, q, 5);                     // the full scan
print(recall(found, truth));

let coarse = hop(S, q, 1);                      // descend to layer 1
let fine = refine(coarse, 32);                  // beam search on layer 0
let staged = take(fine, 5);                     // the best five
print(coarse.layer, fine.refined, staged[0].name == found[0].name);

print(len(within(S, q, 0.3)) <= 200, len(arc(S, q, lookup(S, "p7"), 4, 1)) >= 1);
```

| Call | Result |
|---|---|
| `nearest(S, q, k)` | the `k` nearest by conformal distance, found through the index: approximate |
| `exact(S, q, k)` | the same by scanning every point: exact, and costs a pass over the space |
| `hop(S, q, layer)` | a `Route`: greedy descent from the top layer down to `layer` |
| `refine(route, ef)` | the route continued down to layer 0 with a beam of `ef` |
| `take(route, k)` | the best `k` hits of a route |
| `within(S, q, radius)` | every point found within a conformal radius |
| `arc(S, a, b, steps, k)` | the `k` nearest to each of `steps + 1` points along the arc from `a` to `b`, without repeats |
| `recall(found, truth)` | the share of `truth` that is in `found` |

`nearest(S, q, k)` is `take(refine(hop(S, q, 1), ef_search), k)`. Entities are managed
with `insert(S, name, position)`, `update(S, name, position)`, `remove(S, name)`,
`lookup(S, name)`, `size(S)`, `layers(S)`, `layer(S, name)`; `repair(S)` relinks around
removed entries and `compact(S)` drops them.

The index keeps the entries' points side by side in one block of memory, and a search
takes the distances from a point to the neighbours it has not seen in one batch: one
kernel of dot products, then one of the distances. Once the beam is full, only a neighbour
that comes closer than its farthest member counts, so a kernel first gives a lower bound
of each distance (`acos(c) >= 2 (h + h^3 / 6 + 3 h^5 / 40)` with `h^2 = (1 - c) / 2`,
squared, so no root is taken), and a neighbour whose bound is beyond the farthest member,
with a margin a thousand times the rounding, is passed over without its `acos`. The
hits, their digits and the graph are those of computing every distance.

### Entities

Every inserted name is also a virtual actor, reached through a hit's `.entity`:

```conforma
space S { dim: 3 }

insert(S, "a", [1.0, 0.0, 0.0]);
let e = nearest(S, [1.0, 0.1, 0.0], 1)[0].entity;
print(is_active(e));                         // nothing has been created yet
e ! Set("colour", "red");
print(await e ? Get("colour"), await e ? Name(), await e ? Touch(), is_active(e));
```

prints

```
false
red a 1 true
```

An entity answers `Vector()`, `Name()`, `Space()`, `Touch()` (how often it was touched),
`Set(key, value)` and `Get(key)`. It is created by its first message, passivated when
idle (`system { entity_idle: 30s }`) and restored with its data by the next message.
### Tags and filtered search

An entry can carry tags, given at insert (`insert(S, name, position, tags)`) or later
(`tag`, `untag`). `nearest_where(S, q, k, tag)` filters inside the search, so `k` matches
come back where a filter on the hits afterwards would leave few or none. It takes one of
two ways, whichever evaluates fewer distances. For a tag on `m` of the space's `n`
entries, the beam on layer 0 still routes through every entry, but only entries with the
tag fill its results, and it goes on until it holds `ef` of them, `ef` being the larger of
`k` and `ef_search` (or until it has reached every entry it can): about
`ef * M_max * n / m` distances, approximate. The other way scans the `m` entries with the
tag (the index keeps a list for each tag): `m` distances, exact, the hits of
`exact_where`. It scans when `m * m <= ef * M_max * n`.

```conforma
space S { dim: 4, M: 6, ef_search: 24, seed: 5 }

for i in 0 .. 400 {
  let t = float(i);
  let at: Vec = [sin(t), cos(t * 1.3), sin(t * 0.7), cos(t * 2.1)];
  if (i % 40 == 0) {
    insert(S, "p" + str(i), at, ["rare"]);
  } else {
    insert(S, "p" + str(i), at);
  }
}
let q: Vec = [1.0, 0.0, 0.0, 0.0];
let found = nearest_where(S, q, 5, "rare");      // through the index
let truth = exact_where(S, q, 5, "rare");        // the full scan
print(len(found), recall(found, truth), tags(S, found[0].name));

var kept = 0;                                    // a filter on the hits afterwards
for h in nearest(S, q, 5) {
  if (len(tags(S, h.name)) > 0) {
    kept += 1;
  }
}
print(kept);

print(tag(S, "p1", "rare"), tag(S, "p1", "rare"), untag(S, "p0", "rare"), tag(S, "nobody", "rare"));
print(len(exact_where(S, q, 100, "rare")));
```

prints

```
5 1 [rare]
0
true false true false
10
```

`tag` and `untag` give `false` when nothing changed (the tag was already there, or was
not) and when the name is unknown. A tag no entry carries finds nothing. Here the tag is
on 10 of 400 entries, so `nearest_where` scanned them; on 100000 entries of 32
coordinates, a tag on every second entry goes through the beam (see the measurements in
the changelog).

### Concepts as caps

`insert_cap(S, name, centre, radius)` inserts a cap: the closed ball of the space around
`centre` whose geodesic radius is the concept's scope. A cap is an entry like a point (it
is found by `nearest`, has a name, tags and an entity); a point is a cap of radius 0. How
two entries meet is read from the distance `d` between their centres and their radii
`ra` and `rb`, and is exact, because the geodesic distance is a metric and a geodesic
reaches every distance up to the diameter:

| `cap_relation(S, a, b)` | when |
|---|---|
| `"equal"` | the same centre and radius |
| `"contains"` | `d + rb <= ra` (or `ra` is the diameter): `a` holds `b` - `b` is an `a` |
| `"inside"` | `b` holds `a` |
| `"overlaps"` | `d < ra + rb`, neither holds the other: some `a` are `b` |
| `"touches"` | `d == ra + rb`: the boundaries meet at one point |
| `"disjoint"` | `d > ra + rb`: no `a` is a `b` |

```conforma
space Kinds { dim: 3, seed: 1 }

def names(hits: List<Hit<Kinds>>) -> List<String> {
  var out: List<String> = [];
  for h in hits {
    out = push(out, h.name);
  }
  return out;
}

insert_cap(Kinds, "animal", [1.0, 0.0, 0.0], 0.8);
insert_cap(Kinds, "mammal", [1.0, 0.2, 0.0], 0.4);
insert_cap(Kinds, "dog", [1.0, 0.25, 0.05], 0.1, ["species"]);
insert_cap(Kinds, "pet", [1.0, 0.6, 0.3], 0.3);
insert_cap(Kinds, "plant", [0.0, 0.0, 1.0], 0.5);
insert(Kinds, "rex", [1.0, 0.26, 0.05]);

print(cap_relation(Kinds, "animal", "dog"), cap_relation(Kinds, "dog", "mammal"),
      cap_relation(Kinds, "mammal", "pet"), cap_relation(Kinds, "animal", "plant"));
print(names(caps_over(Kinds, "rex")));           // what rex is, the most specific first
print(names(caps_under(Kinds, "mammal")));       // what is inside mammal, the nearest first
print(names(caps_overlapping(Kinds, "mammal")), names(caps_disjoint(Kinds, "dog", 1)));
print(names(caps_containing(Kinds, [1.0, 0.25, 0.05])));
print(str(cap_depth(Kinds, "animal", "dog"), 6), str(cap_lens(Kinds, "mammal", "pet"), 6),
      str(cap_gap(Kinds, "dog", "plant"), 6));
print(cap_radius(Kinds, "rex"), set_radius(Kinds, "pet", 0.01), cap_relation(Kinds, "mammal", "pet"));
```

prints

```
contains inside overlaps disjoint
[dog, mammal, animal]
[dog, rex]
[pet] [plant]
[dog, mammal, animal]
0.450367 0.277453 0.922327
0 true disjoint
```

| Call | Gives |
|---|---|
| `insert_cap(S, name, centre, radius)`, `insert_cap(S, name, centre, radius, tags)` | the entry's top layer, as `insert` does; a radius over the diameter is the diameter, a negative one or one not finite is an error |
| `cap_radius(S, name)`, `set_radius(S, name, r)` | the radius (0 for a point); `set_radius` gives `false` for an unknown name, and 0 makes a cap a point again |
| `cap_relation(S, a, b)` | how `a` meets `b`, from the table above |
| `cap_gap(S, a, b)` | `max(0, d - ra - rb)`: how far apart the boundaries are |
| `cap_depth(S, a, b)` | `ra - d - rb`: at least 0 exactly when `a` contains `b`, and how deep |
| `cap_lens(S, a, b)` | `max(0, min(ra + rb - d, 2 min(ra, rb)))`: the length of the lens along the line of the centres |
| `caps_containing(S, q)` | the caps that hold the position `q`, the smallest radius first (`.dist` is the radius) |
| `caps_over(S, name)` | the caps that hold the entry, itself left out, the smallest radius first: its kinds, the most specific first |
| `caps_under(S, name)` | the entries (points and caps) the cap holds, itself left out, nearest its centre first (`.dist` is `d`) |
| `caps_overlapping(S, name)` | the caps that cross the entry without either holding the other, the deepest lens first (`.dist` is `d - ra - rb`, below 0) |
| `caps_disjoint(S, name, k)` | the `k` caps nearest the entry that do not meet it, the smallest gap first (`.dist` is the gap) |
| `insert_caps(S, names, centres, radii)` | many caps in one message, inserted in the order given as `insert_cap` inserts each (a radius of 0 is a point); every name or none: a name the space holds, or one given twice, is an error before anything changes. Gives the number inserted |
| `fit_caps(S, names, centres, radii, within[, tags])` | many spheres in one message, each put where it fits, in the order given, with channels only, crossing no sphere past its centre: at its centre and radius when that fits and lies in every sphere of its list `within`; else in the lens of as many of them as can hold it together, the list taken as a set (the sphere that meets the fewest of the rest left out first). Gives, for each name, the spheres of its list it lies in; none for a name it found no place for, which is not put in. A radius of 0 fits a point the same way; the points that follow each other in the lists look for their places on the space's threads, and find the same ones on any number. `tags` gives each a list of tags. See below |
| `remove_all(S, names)` | the entries of those names removed in one message, as `remove` removes each; a name the space does not hold is left out. Gives the number removed |

`insert_caps` and `remove_all` are for many entries at once: each `insert_cap` or `remove` is
a message to the space's actors and a reply, and a batch is one. In a space with channels
each cap of a batch meets those before it as it comes in, so the links are those of the caps
inserted one at a time:

```conforma
space Many { dim: 3, model: spherical, channels: grade, seed: 1 }

print(insert_caps(Many, ["outer", "inner", "dot"], [[0.0, 0.0, 1.0], [0.0, 0.0, 1.0], [0.0, 0.05, 1.0]], [0.8, 0.3, 0.0]));
print(meets(Many, "dot", "inside"), meets(Many, "inner", "inside"), size(Many));
print(remove_all(Many, ["inner", "nobody"]), meets(Many, "dot", "inside"), size(Many));
```

prints

```
3
[inner] [outer] 3
1 [outer] 2
```

`fit_caps` puts a sphere in a space with channels where it fits, so that what holds it is
what it is given to lie in: it lies in one sphere of its list `within` at least, in no sphere
but those of the list and the spheres that hold them, and it holds no entry. A sphere it crosses
it crosses no deeper than to the centre: neither holds the centre of the other, so that a
sphere crossed is never left almost all inside another, with no room for what it is to hold.
A sphere that is to
lie in two spheres that cross goes in their lens, and needs no copy in each. It goes at the
centre and radius proposed when that fits and lies in every sphere of the list. Otherwise it
goes in the lens of the whole list when there is room; else of all of the list but one, and
so on, as long as that is more spheres than the proposal lies in. The one left out is the one
that meets the fewest of the rest, missing them by most; when each meets every other, the one
the point deepest inside them lies furthest out of; then the smallest. In none of them
together, it goes in one alone, the widest first. Which spheres of the list it lies in is
decided by where they are, not by their order in the list: the list is a set. A radius of 0
is a point (as with `insert_caps`), put in the spheres in the same way: where it is proposed
when it lies in each of them there, else at the point deepest inside as many of them as it can
lie in together, never in another sphere and never on an entry. In a lens it
goes about the point deepest inside the
spheres, no wider than its radius nor than half of how deep that point is, or about that point
in one of the directions of the space, nearer, then smaller, where it would lie in another
sphere or hold an entry: 48 directions drawn from its label, which fall between the axes and
their diagonals, then each axis both ways. A sphere of the list may be one of the batch, fitted before it.
A name it found no place for is let go:

```conforma
space Lens { dim: 3, model: spherical, channels: grade, seed: 1 }

insert_cap(Lens, "a", [0.479425538604203, 0.0, 0.8775825618903728], 0.6);
insert_cap(Lens, "b", [-0.479425538604203, 0.0, 0.8775825618903728], 0.6);
print(fit_caps(Lens, ["both", "one"], [[0.0, 0.0, 1.0], [0.3, 0.3, 0.9]], [0.2, 0.05], [["a", "b"], ["a"]]));
print(meets(Lens, "both", "inside"), meets(Lens, "a", "overlaps"), cap_radius(Lens, "both") < 0.051);
print(fit_caps(Lens, ["dot"], [[0.4, 0.0, 0.9]], [0.0], [["a", "b"]]), grade(Lens, "dot"), meets(Lens, "dot", "inside"));
```

prints

```
[[a, b], [a]]
[a, b] [b] true
[[a, b]] 1 [a, b]
```

The cap queries are exact: each is one pass over the caps (`caps_under` over every
entry), its distances worked out in batches by the kernels. They do not go through the
index. A removed entry is left out of every answer. Names that are not in the space are
an error, as with `lookup`.

### Channels by grade

A space declared with `channels: grade` keeps a router channel for each grade of entry, the
grades of conformal geometric algebra's round objects: points (grade 1), point pairs (2),
circles and lines (3), spheres and planes (4). Each channel is a graph of its own: an
entry links only to entries of its grade, each channel has its own entry point and its own
levels, and an entry's level comes from a hash of its name, so the same names make the
same levels in any order. Where entries meet, they are linked across the channels, and the
links are found exactly when an entry comes in:

| How `a` meets `b` | When |
|---|---|
| `"inside"` / `"holds"` | `a` is in the closed ball of the sphere `b`: a point, a pair (both its points), a circle (all of it), or a sphere (`d + ra <= rb`; of two equal spheres the older holds the newer) |
| `"on"` / `"through"` | `a` is a point on the boundary of the sphere `b`, a point on the circle `b`, or a pair whose points are both on the circle `b` |
| `"end"` / `"joins"` | `a` is one of the points the pair or circle `b` was made from: it still is after it moves, and no longer once it is removed |
| `"overlaps"` | `a` and `b` are spheres that cross: they share more than a point (`d < ra + rb`, beyond the 1e-9 of the diameter that "on" allows) and neither holds the other. It is its own converse |

Containment is kept as its direct links only: an entry links to the smallest spheres that
hold it, and a sphere to what it holds directly. So `over` and `under`, which walk those
links, give every sphere that holds an entry and everything a sphere holds, without
scanning the space. A new sphere between two takes what it holds from the outer one, and a
removed sphere gives what it held to the spheres that held it. "On" allows 1e-9 of the
diameter. Spheres that cross are linked to each other as a sphere comes in: a sphere that
crosses the new one meets it, and so does every sphere that holds it, so it is found down the
links from a holder of the new sphere through the spheres that meet it, or, when it lies
outside that holder, among the spheres that cross the holder. Nothing is scanned. `insert` makes a point, `insert_cap` with a radius above 0 a sphere (a radius
of a quarter turn, pi / (2 sqrt(kappa)), is a plane), and `insert_pair` and `insert_circle`
make pairs and circles from points that are there. A pair is routed at the middle of the
arc between its points; a circle at its centre on the sphere (a great circle, a line, at
its first point). A pair or a circle stays where it was made when its points move or go: a
pair reads its points' coordinates while they are where they were, and keeps a copy of its
two ends before one of them moves or is removed, so a space of many pairs between few points
holds no coordinates twice. A new point is checked against the circles only, not the pairs.

```conforma
space Shapes { dim: 3, model: spherical, channels: grade, seed: 1 }

def names(hits: List<Hit<Shapes>>) -> List<String> {
  var out: List<String> = [];
  for h in hits {
    out = push(out, h.name);
  }
  return out;
}

insert_cap(Shapes, "near", [0.0, 0.0, 1.0], 0.9);   // a sphere: grade 4
insert(Shapes, "e", [1.0, 0.0, 1.0]);                // points: grade 1
insert(Shapes, "n", [0.0, 1.0, 1.0]);
insert(Shapes, "w", [-1.0, 0.0, 1.0]);
insert(Shapes, "s", [0.0, -1.0, 1.0]);
insert(Shapes, "pole", [0.0, 0.0, 1.0]);
insert(Shapes, "far", [0.0, 0.0, -1.0]);
insert_pair(Shapes, "e-n", "e", "n");                // grade 2
insert_circle(Shapes, "ring", "e", "n", "w");        // grade 3

print(grade(Shapes, "pole"), grade(Shapes, "e-n"), grade(Shapes, "ring"), grade(Shapes, "near"), grade(Shapes, "nobody"));
print(meets(Shapes, "ring", "through"));             // s lies on it too, and so does the pair
print(meets(Shapes, "e", "end"), meets(Shapes, "e-n", "joins"), meets(Shapes, "ring", "inside"));
print(names(over(Shapes, "pole")), names(under(Shapes, "near")));
insert_cap(Shapes, "top", [0.0, 0.0, 1.0], 0.2);     // between near and the pole
print(meets(Shapes, "pole", "inside"), names(over(Shapes, "pole")));
print(names(nearest_grade(Shapes, 1, [0.0, 0.1, 1.0], 2)), names(nearest_grade(Shapes, 4, [0.0, 0.0, 1.0], 5)));
print(names(nearest_across(Shapes, [1.0, 0.1, 1.0], 1, 3, 5)));
print(remove(Shapes, "top"), meets(Shapes, "pole", "inside"));
```

prints

```
1 2 3 4 0
[e, n, w, s, e-n]
[e-n] [e, n] [near]
[near] [pole, ring, e-n, e, n, w, s]
[top] [top, near]
[pole, n] [near, top]
[ring]
true [near]
```

| Call | Gives |
|---|---|
| `insert_pair(S, name, a, b)`, `insert_pair(S, name, a, b, tags)` | the pair of the points `a` and `b`, as an entry: its top layer. An error when `a` or `b` is no point, when they are one point, or when they are antipodal (no one arc joins them) |
| `insert_circle(S, name, a, b, c)`, `insert_circle(S, name, a, b, c, tags)` | the circle through the points `a`, `b` and `c`: its top layer. An error when two of them are one point |
| `insert_pairs(S, names, as, bs)`, `insert_pairs(S, names, as, bs, tags)` | many pairs in one message, the pair `names[i]` of the points `as[i]` and `bs[i]` (with the tags `tags[i]`), in the order given; every one or none: each is checked before any is put in. The number inserted |
| `insert_circles(S, names, as, bs, cs)`, `insert_circles(S, names, as, bs, cs, tags)` | many circles in one message, the same way |
| `ends(S, name)` | the points the pair or circle was made from, in the order given when it was made, those still there; none for a point or a sphere |
| `insert_edges(S, froms, tos, tags)` | the edges `froms[i]` → `tos[i]` with the tags `tags[i]`, in the order given; every one or none: an error for a name the space does not hold or an edge from an entry to itself. The number made |
| `remove_edges(S, froms, tos, tags)` | removes every edge `froms[i]` → `tos[i]` with the tag `tags[i]`: the number removed |
| `edges_out(S, name, tag)`, `edges_in(S, name, tag)` | the other ends of the entry's edges with the tag, out of it or into it, in the order made |
| `edges_of(S, name)` | every edge of the entry as `[from, tag, to]`: those out of it, then those into it, each in the order made |
| `edges_within(S, from, tag, to)` | every edge as `[from, tag, to]` that comes from the entry `from` or one that lies in it, goes to `to` or one that lies in it, and has the tag; `""` for any. A tag that is the name of an entry stands for it and for every tag that is the name of an entry that lies in it. By the entry it comes from, then the one it goes to, in the order they were put in |
| `edge_count(S)` | the number of edges |
| `space_spans(S)` | `[spans, in memory, written out, read back]`: how the space's entries are kept (see [A space larger than memory](#a-space-larger-than-memory)) |
| `grade(S, name)` | 1 for a point, 2 a pair, 3 a circle or a line, 4 a sphere or a plane; 0 for a name the space does not hold |
| `meets(S, name, how)` | the names the entry meets as `how` (`"inside"`, `"holds"`, `"on"`, `"through"`, `"end"`, `"joins"` or `"overlaps"`), directly, in the order they came in |
| `over(S, name)` | every sphere that holds the entry, the smallest radius first (`.dist` is the radius) |
| `under(S, name)` | everything inside the sphere, nearest its centre first (`.dist` is `d`); nothing for an entry that is no sphere |
| `nearest_grade(S, g, q, k)` | the `k` entries of grade `g` nearest `q`, searched in that channel only |
| `nearest_across(S, q, from, to, k)` | the entries of grade `to` that the entries of grade `from` nearest `q` meet, the `k` nearest `q` |
| `level_up(S, name)` | the entry of the same channel that a search for this one reaches one level above its top: the express lane over it (itself on the channel's top level) |
| `level_down(S, name)` | the entry's links one level below its top (none on level 0) |

`grade`, `meets`, `over` and `under` need `actor_io`; the searches and the levels,
`approx_route`. In a space with channels, `nearest` and the routes (`hop`, `refine`) go
through the points' channel (the first channel with entries, when there are no points);
`nearest_grade` searches any other. What meets a new point is found on the threads when a
batch comes in with `insert_all`. A new sphere with no sphere around it, or a new circle,
looks at every entry no sphere holds, or at every point; the rest walks the links. A space
with channels is saved and loaded as any other; loading it into a space declared without
them, or the other way round, is an error that says so. `channels: one`, the default, is
the one graph of every entry.

Many pairs or circles come in one message with `insert_pairs` and `insert_circles`, each
with its tags, and `ends` gives the points each was made from, in their order. A pair whose
point moves stays where it was made, and the point still ends it:

```conforma
space Map { dim: 3, model: spherical, channels: grade, seed: 1 }

insert_cap(Map, "north", [0.0, 0.0, 1.0], 0.9);
insert_all(Map, ["a", "b", "c", "d"], [[1.0, 0.0, 1.0], [0.0, 1.0, 1.0], [-1.0, 0.0, 1.0], [0.0, 0.0, -1.0]]);
print(insert_pairs(Map, ["a-b", "b-c", "c-d"], ["a", "b", "c"], ["b", "c", "d"], [["road"], ["road"], ["ferry"]]));
print(insert_circles(Map, ["ring"], ["a"], ["b"], ["c"]));
print(ends(Map, "b-c"), ends(Map, "ring"), tags(Map, "c-d"));
print(meets(Map, "b", "end"), meets(Map, "north", "holds"), meets(Map, "ring", "through"));
update(Map, "c", [0.0, -1.0, 0.0]);                 // c moves out of north
print(meets(Map, "c", "end"), meets(Map, "b-c", "inside"), meets(Map, "c", "inside"));
```

prints

```
3
1
[b, c] [a, b, c] [ferry]
[a-b, b-c] [a, b, c, a-b, b-c, ring] [a, b, c, a-b, b-c]
[b-c, c-d] [north] []
```

### Edges

An edge goes from one entry to another and carries a tag: `insert_edges(S, froms, tos,
tags)` makes `froms[i]` → `tos[i]` with the tag `tags[i]`, in the order given, every one
or none. An edge has no name, no place in the search graph and no shape, so it costs a
few bytes at each of its two ends, and it joins entries of any grade, in a space with
channels or without. `edges_out` and `edges_in` find the other ends from either end by
tag, `edges_of` lists every edge of an entry as `[from, tag, to]`, those out of it first,
each in the order made. An edge made twice is there twice; `remove_edges` removes every
edge of each `(from, to, tag)` and gives how many went. An entry that is removed takes its
edges with it. A saved space keeps its edges, and an append writes only the edges made and
removed since the last save:

```conforma
space Towns { dim: 3, seed: 1 }

insert_all(Towns, ["Ayr", "Barr", "Crail", "Dunoon"], [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0], [1.0, 1.0, 0.0]]);
print(insert_edges(Towns, ["Ayr", "Barr", "Ayr", "Dunoon"], ["Barr", "Crail", "Crail", "Ayr"], ["road", "road", "ferry", "road"]));
print(edges_out(Towns, "Ayr", "road"), edges_in(Towns, "Crail", "road"), edges_in(Towns, "Crail", "ferry"));
print(edges_of(Towns, "Ayr"));
print(remove_edges(Towns, ["Ayr"], ["Crail"], ["ferry"]), edge_count(Towns));
print(remove(Towns, "Barr"), edge_count(Towns), edges_of(Towns, "Ayr"));
```

prints

```
4
[Barr] [Barr] [Ayr]
[[Ayr, road, Barr], [Ayr, ferry, Crail], [Dunoon, road, Ayr]]
1 3
true 1 [[Dunoon, road, Ayr]]
```

`edges_within` asks of edges what the spheres ask of entries: which go from what lies in one
entry to what lies in another. In a space with channels, an entry stands for all that lies in
it (`under`), and so does a tag that is an entry's name: kinds of edge put in the space as
spheres and points, each tag in the kinds it is of, are asked for at any level.
The space keeps the edges of each tag in a list, from the first time a tag is asked for, and
goes along the least of the three: the entries of the one end, those of the other, the edges
of the tags:

```conforma
space Roads { dim: 3, model: spherical, channels: grade, seed: 1 }

insert_caps(Roads, ["north", "south", "way", "rail"], [[0.0, 0.0, 1.0], [0.0, 0.0, -1.0], [1.0, 0.0, 0.0], [1.0, 0.0, 0.0]], [0.5, 0.5, 0.5, 0.2]);
print(fit_caps(Roads, ["Ayr", "Barr", "Crail", "road", "tram"],
               [[0.1, 0.0, 1.0], [0.0, 0.2, 1.0], [0.0, 0.0, -1.0], [1.0, 0.4, 0.0], [1.0, 0.0, 0.1]], [0.0, 0.0, 0.0, 0.0, 0.0],
               [["north"], ["north"], ["south"], ["way"], ["rail"]], [["port"], [], ["port"], [], []]));
print(insert_edges(Roads, ["Ayr", "Barr", "Crail", "Ayr"], ["Barr", "Crail", "Ayr", "Crail"], ["road", "tram", "road", "ferry"]));
print(edges_within(Roads, "north", "", "south"));
print(edges_within(Roads, "", "rail", ""), edges_within(Roads, "", "way", "Barr"));
print(edges_within(Roads, "Crail", "road", "north"), edges_within(Roads, "south", "rail", ""));
```

prints

```
[[north], [north], [south], [way], [rail]]
4
[[Ayr, ferry, Crail], [Barr, tram, Crail]]
[[Barr, tram, Crail]] [[Ayr, road, Barr]]
[[Crail, road, Ayr]] []
```

### A space larger than memory

A space keeps its entries in spans of 256: each entry's point, links, meets and edges lie in
its span. With `memory: N`, a space keeps at most about N MiB of spans in memory: after each
call on the space (and within a long one, such as `insert_all`, `save` or `load`) the spans
used least lately are written out to a file of the space's own, made in `TMPDIR` and gone
with the program, and a span is read back when an entry of it is needed, by whichever
thread needs it first, with no lock. The limit is the only reason a span leaves memory, and
the space answers as the same space without one, to the bit. What stays in memory whatever
the limit: each entry's name and label and where its span is, the tags, and the edges of each tag once
`edges_within` has been asked for one (8 bytes an edge).

`insert_edges` puts in a batch span by span: the spans it needs next are read back ahead on
the space's threads, so a span is read once a batch, not once an edge. A search walks the
graph wherever it leads, and pays for each span it reads back.
`space_spans(S)` gives `[spans, in memory, written out, read back]`:

```conforma
space Big { dim: 8, seed: 1, memory: 1 }
space Free { dim: 8, seed: 1 }

def point_of(i: Int) -> List<Float> {
  var v: List<Float> = [];
  for k in 0..8 {
    v = push(v, sin(float(i * 31 + k * 7) * 0.37));
  }
  return v;
}

var names: List<String> = [];
var points: List<List<Float>> = [];
for i in 0..5000 {
  names = push(names, "p" + str(i));
  points = push(points, point_of(i));
}
print(insert_all(Big, names, points), insert_all(Free, names, points));
let spans = space_spans(Big);
print(spans[0], spans[1] < spans[0], spans[2] > 0, space_spans(Free)[1]);
let a = nearest(Big, lookup(Big, "p7"), 5);
let b = nearest(Free, lookup(Free, "p7"), 5);
var same = true;
for i in 0..5 {
  if (a[i].name != b[i].name || a[i].dist != b[i].dist) {
    same = false;
  }
}
print(a[0].name, same, space_spans(Big)[3] > spans[3]);
```

prints

```
5000 5000
20 true true 20
p7 true true
```

Measured (`docker build --target gcc-tree`, a program in C++ against the library, 4 cores): 1,000,000
points of 16 numbers and 5,000,000 edges, in batches of 10,000 points and 100,000 edges.

| Limit | Peak resident memory | Points | Edges | 10,000 `edges_out` | 1,000 searches |
|---|---:|---:|---:|---:|---:|
| none | 659 MB | 45.4 s | 1.8 s | 16 ms | 85 ms |
| 256 MiB | 414 MB | 48.8 s | 32.5 s | 1,786 ms | 12,559 ms |
| 128 MiB | 281 MB | 98.8 s | 35.4 s | 2,807 ms | 17,372 ms |

Above the limit, what stays in memory: each entry's name and label, a slot for each span, the
tags and, once the space has been saved or loaded, the list of edges made since the last save, which is let go when it outgrows an
eighth of the limit (the next save then writes every edge).

### The graph

The index is a graph, and a reasoning engine can walk it: `neighbors(S, name, layer)` is
the entry's links on a layer (none above its top layer), `expand(S, name, hops, limit)` a
breadth-first walk of layer 0 as one call, and `graph_path(S, from, to, max_hops)` the
fewest links between two entries. Removed entries are passed over. The hits of `expand`
are those one link away first, then two, each hop by its routing distance from the
start (`.dist`), at most `limit` of them; the start is left out.

```conforma
space S { dim: 4, M: 6, ef_search: 24, seed: 5 }

for i in 0 .. 200 {
  let t = float(i);
  insert(S, "p" + str(i), [sin(t), cos(t * 1.3), sin(t * 0.7), cos(t * 2.1)]);
}
let links = neighbors(S, "p10", 0);
print(len(links) > 0, len(neighbors(S, "p10", layers(S))));

let ring = expand(S, "p10", 2, 6);               // two hops, at most six entries
for h in ring {
  print(h.name, str(h.dist, 6));
}
let path = graph_path(S, "p10", "p150", 16);
print(path[0], path[len(path) - 1], len(path) <= 17, graph_path(S, "p10", "p10", 0));
```

prints

```
true 0
p51 0.196403
p73 0.197524
p114 0.204
p29 0.233033
p177 0.300098
p136 0.343319
p10 p150 true [p10]
```

`graph_path` gives both ends, and nothing when `to` is more than `max_hops` links away;
of several shortest paths, the one breadth-first order reaches first. Each actor of a
pool can take a part of what `expand` gave and walk on from there: the calls only read the
index, and the router answers them one after another.

### Batches

`insert_all(S, names, positions)` inserts many entries in one message, and
`nearest_all(S, queries, k)` answers many queries. Both share their work out among the
program's threads (`system { threads: 4 }`; one without it), those that have no message to
handle meanwhile: a batch starts no threads of its own. Each thread searches with
state of its own, each list of links is changed by one thread at a time, and no thread
waits on a lock: the others spin until the last one is done. What they give does not
depend on the number of threads: `nearest_all` gives what `nearest` gives for each query,
and `insert_all` builds the same graph on one thread or many.

```conforma
space S { dim: 4, M: 6, ef_search: 24, seed: 5 }

var names: List<String> = [];
var places: List<Vec> = [];
for i in 0 .. 1000 {
  let t = float(i);
  names = push(names, "p" + str(i));
  places = push(places, [sin(t), cos(t * 1.3), sin(t * 0.7), cos(t * 2.1)]);
}
print(insert_all(S, names, places), size(S));

let queries: List<Vec> = [[1.0, 0.0, 0.0, 0.0], [0.0, 1.0, 0.0, 0.0], [0.3, 0.5, -0.2, 0.7]];
let all = nearest_all(S, queries, 10);
var hits = 0.0;
for i in 0 .. len(queries) {
  hits += recall(all[i], exact(S, queries[i], 10));
}
print(len(all), hits / float(len(queries)) >= 0.9, all[2][0].name == nearest(S, queries[2], 1)[0].name);
print(space_bytes(S) / size(S) > 4 * 8);
```

prints

```
1000 1000
3 true true
true
```

`insert_all` takes the names in parts of 256: each entry of a part is searched for in the
graph as it was before the part, then chooses its links from what it found and from the
earlier entries of its part (both on the threads: a choice reads only the points, which
linking does not change). Then each entry's own lists are written, and the links back to
each list are made in the order of the entries, the lists on the threads, so that every
list comes out as when the entries are linked one after the other. That graph is not the
one that `insert` one name at a time builds, but its recall is as high (see the
measurements in the changelog). All the names, or none, are inserted: a name that is already there is an
error before anything changes. `space_bytes(S)` is what the index and the directory of
names hold in memory, in bytes.

### Saving and loading

`save(S, path)` writes the space to a file: its settings, its field, every entry with its
links, tags, radius and removal, and the names. `load(S, path)` reads it into an empty
space declared with the same `dim`, `model`, `kappa`, `metric` and `path_steps`, and then
searches give the same hits with the same digits. Both need `io` and give a `Result`:
the number of bytes written, and the number of entries loaded.

```conforma
space S { dim: 4, M: 6, ef_search: 24, seed: 5 }
space Again { dim: 4, M: 6, ef_search: 24, seed: 5 }

def main() -> Result<Unit, String> with io, actor_io, approx_route {
  for i in 0 .. 500 {
    let t = float(i);
    insert(S, "p" + str(i), [sin(t), cos(t * 1.3), sin(t * 0.7), cos(t * 2.1)]);
  }
  insert_cap(S, "near_x", [1.0, 0.0, 0.0, 0.0], 0.3, ["concept"]);
  let path = "space_example.space";
  let whole = try save(S, path);                 // the first save writes it all
  insert(S, "late", [0.3, 0.5, -0.2, 0.7]);
  let added = try save(S, path);                 // the next one appends what changed
  print(added < whole / 10, try file_size(path) == whole + added);

  print(try load(Again, path), size(Again), tags(Again, "near_x"));
  let q: Vec = [0.3, 0.5, -0.2, 0.7];
  print(nearest(S, q, 3)[2].name == nearest(Again, q, 3)[2].name,
        str(nearest(S, q, 3)[2].dist, 17) == str(nearest(Again, q, 3)[2].dist, 17));
  match (load(Again, path)) {
    Ok(n) => { print(n); }
    Err(e) => { print(e); }
  }
  return remove_file(path);
}
```

prints

```
true true
502 502 [concept]
true true
`load` needs an empty space: `Again` holds 502 entries
```

The file is binary (no JSON): a header (`CFSPACE`, the version of the format) and then
records, each a type, a length, the payload and a CRC-32 of the three; a commit record
ends each save. A save to the file the last save or load of the space left, unchanged
since, appends only what changed: the new entries, the lists, tags, radii and removals
that changed, the new names (and, with channels, each changed entry's grade, shape and
meets, and the channels' entry points). Otherwise, and after `compact`, which renumbers the
entries, it writes the whole space to `path.part` and renames that over `path` in one
step, so the file is always a whole save. Once the file is larger than twice what the
index holds in memory plus 1 MiB, the next save writes it whole again, so the file stays
in proportion to the space however often it is appended to.

A load applies the records up to the last commit. A file cut short in its last save (the
program stopped while writing) loads to the save before; a record whose CRC does not
match anywhere else, a record that does not fit the space (an id out of order, a link to
no entry, names that are not the labels of the entries) and a file of another format are
errors, and the space stays empty: the index and the names load together or not at all.
A load reads the file a record at a time, three times over (to find the last commit, to
build the index, to read the names), and never holds the whole file: besides the space it
builds, it holds one record, which is one entry with its links, or at most 4096 names or
tag names (about 1 MiB).

`save_bytes(S)` gives the same save as bytes, with no file: the header, the records of the
whole space and a commit. `load_bytes(S, data)` loads them into an empty space as `load`
loads a file, checked the same way, all or nothing. Neither needs `io`: they serve where
there is no file system (a program compiled to WebAssembly, in a browser), and a program
that keeps a space inside a file of its own. The same space gives the same bytes, the
commit's token included. The bytes are a space file: written to a file, `load` reads them,
and `load_bytes` takes the bytes of a file `save` wrote. `save_bytes` holds the whole save
in memory, beside the space; after it, the next `save` to a file writes the whole space.

```conforma
space S { dim: 3, seed: 2 }
space Again { dim: 3, seed: 2 }
space Other { dim: 3, seed: 2 }

def main() with actor_io, approx_route {
  insert(S, "a", [1.0, 0.0, 0.0]);
  insert(S, "b", [0.0, 1.0, 0.0]);
  insert_cap(S, "near_a", [1.0, 0.1, 0.0], 0.4, ["concept"]);
  let data = save_bytes(S);
  print(len(data) > 100, save_bytes(S) == data);
  print(load_bytes(Again, data), size(Again), tags(Again, "near_a"));
  print(save_bytes(Again) == data);
  print(load_bytes(Other, slice(data, 0, len(data) - 1)), size(Other));
}
```

prints

```
true true
Ok(3) 3 [concept]
true
Err(the data holds no complete save) 0
```

`renew(S)` puts the space back as it was declared, empty: no entries and no names, labels
from 1 again, the declared field and the random state of its seed. What a program does to
it next it does as to a fresh space, so the same steps give the same space and the same
bytes. Removing every entry and `compact` empty a space too, but the labels and the random
state go on from where they were. An entity reached through a hit before is forgotten, as
a removed one is.

```conforma
space S { dim: 3, seed: 4 }

def build() -> Bytes with actor_io {
  insert(S, "a", [1.0, 0.0, 0.0]);
  insert(S, "b", [0.0, 1.0, 0.0]);
  remove(S, "a");
  insert(S, "c", [0.0, 0.0, 1.0]);
  return save_bytes(S);
}

def main() with actor_io {
  let first = build();
  renew(S);
  print(size(S));
  print(build() == first);
}
```

prints

```
0
true
```

| Call | Gives |
|---|---|
| `save(S, path)` | `Result<Int, String>`: the bytes this save wrote (the whole file, or what it appended) |
| `load(S, path)` | `Result<Int, String>`: the entries loaded; an error if `S` is not empty or the file does not fit it |
| `save_bytes(S)` | `Bytes`: the whole space, saved as a file holds it |
| `load_bytes(S, data)` | `Result<Int, String>`: the entries loaded; an error if `S` is not empty or the bytes do not fit it |
| `renew(S)` | `Unit`: the space put back as declared, empty |
| `space_bytes(S)` | `Int`: the bytes the index and its names hold in memory |


## Geometric algebra

Elliptic conformal geometric algebra puts the points of an n-dimensional space (and the
unit sphere in it, where the points of an elliptic space live), spheres, planes, lines and
circles into one algebra, in which rotations, translations and dilations are products. A
multivector is a `Vec` of 2^(n+2) coordinates, for n from 1 to 10: 32 for n = 3, 4096 for
n = 10. Coordinate
`i` is the basis blade whose vectors are the bits set in `i`:

| Bit of `i` | Vector | Squares to |
|---|---|---|
| `k` (for `k < n`) | `e(k+1)` | 1 |
| `n` | `e+` | 1 |
| `n + 1` | `e-` | -1 |

A blade is the product of its vectors in the order of their bits. For n = 3, coordinate 0
is the scalar, 1, 2 and 4 are `e1`, `e2`, `e3`, 8 is `e+`, 16 is `e-`, 3 is `e1 e2`, 24 is
`e+ e-` and 31 is the pseudoscalar `I`. The origin is `e0 = (e- - e+) / 2` and infinity is
`einf = e+ + e-`, so that `e0 . einf = -1` and both square to 0. A point `x` is the null
vector `x + |x|^2 / 2 einf + e0`: the inner product of two points is `-|x - y|^2 / 2`, and
for two points of the unit sphere it is `cos(angle) - 1`.

Every `ga_` built-in is listed below with its signature. `Vec` is a multivector (2^(n+2)
coordinates) or a point (n coordinates), as the column says; `List<Vec>` is a list of points.

### Points, products and versors

| Built-in | Signature | Gives |
|---|---|---|
| `ga_point` | `(x: Vec) -> Vec` | the point `x` (a `Vec` of n) as a null vector |
| `ga_unpoint` | `(X: Vec) -> Vec` | the `Vec` of n of a point, its `e(k)` coordinates over `-X . einf` |
| `ga_euclid` | `(X: Vec) -> Vec` | the `e1 .. en` coordinates of any multivector (n of them) |
| `ga_e0`, `ga_einf` | `(n: Int) -> Vec` | the origin, infinity |
| `ga_blade` | `(n: Int, i: Int) -> Vec` | the blade of coordinate `i` |
| `ga_gp` | `(a: Vec, b: Vec) -> Vec` | the geometric product `a b` |
| `ga_outer` | `(a: Vec, b: Vec) -> Vec` | the outer product `a ^ b` |
| `ga_inner` | `(a: Vec, b: Vec) -> Vec` | the inner product, as the left contraction: `e_A . e_B` is `e_A e_B` when the vectors of `A` are among those of `B`, else 0 |
| `ga_rev` | `(a: Vec) -> Vec` | the reverse (grade `g` times `(-1)^(g (g - 1) / 2)`) |
| `ga_grade` | `(a: Vec, k: Int) -> Vec` | the part of grade `k` |
| `ga_norm` | `(a: Vec) -> Float` | `sqrt(abs(<a ~a>_0))` |
| `ga_dual`, `ga_undual` | `(a: Vec) -> Vec` | `a I^-1` and `a I` |
| `ga_sphere` | `(c: Vec, r: Float) -> Vec` | the sphere of centre `c` and radius `r` as a vector `S`: a point `P` is on it when `P . S` is 0, inside when it is above 0 |
| `ga_plane` | `(n: Vec, d: Float) -> Vec` | the plane `n . x = d` (n of unit length: `d` is its distance from the origin), the vector `n + d einf`; the side `n . x > d` is its inside |
| `ga_meet` | `(a: Vec, b: Vec) -> Vec` | the meet `undual(dual(a) ^ dual(b))`: the intersection of two subspaces spanned by points |
| `ga_join` | `(a: Vec, b: Vec) -> Vec` | the join `a ^ b`: the span of two subspaces that share no direction (0 when they share one) |
| `ga_rotor` | `(B: Vec, angle: Float) -> Vec` | `cos(angle / 2) - sin(angle / 2) B / norm(B)`: the rotation by `angle` in the plane of the bivector `B` |
| `ga_translator` | `(t: Vec) -> Vec` | `1 - t einf / 2`: the move by `t` |
| `ga_dilator` | `(n: Int, s: Float) -> Vec` | `cosh(l / 2) - sinh(l / 2) e+ e-`, `l = ln(s)`: the scaling by `s` about the origin |
| `ga_apply` | `(V: Vec, X: Vec) -> Vec` | `V X ~V`: an even versor of norm 1 applied to `X` (`ga_sandwich` applies any versor) |
| `ga_apply_all` | `(V: Vec, xs: List<Vec>) -> List<Vec>` | `V X ~V` for each `X` of `xs`, as one kernel |
| `ga_gp_all` | `(a: Vec, xs: List<Vec>) -> List<Vec>` | the geometric product `a X` for each `X` of `xs`, as one kernel |
| `ga_dist` | `(X: Vec, Y: Vec) -> Float` | the elliptic geodesic distance between the points of the unit sphere that `X` and `Y` give (each normalised): the same as `dist` in an elliptic space of dim n |

```conforma
let x = ga_point([1.0, 2.0, 3.0]);
let y = ga_point([0.0, 1.0, 1.0]);
print(len(x), ga_inner(x, y)[0], ga_inner(x, x)[0]);
print(ga_unpoint(ga_apply(ga_translator([0.5, -1.0, 2.0]), x)));
let big = ga_unpoint(ga_apply(ga_dilator(3, 2.0), x));
print(round(big[0], 9), round(big[1], 9), round(big[2], 9));
let quarter = ga_rotor(ga_outer(ga_blade(3, 1), ga_blade(3, 2)), 1.5707963267948966);
let p = ga_unpoint(ga_apply(quarter, ga_point([2.0, 0.0, 0.0])));
print(round(p[0], 9), round(p[1], 9), round(p[2], 9));
let unit_sphere = ga_sphere([0.0, 0.0, 0.0], 1.0);
print(ga_inner(ga_point([0.0, 1.0, 0.0]), unit_sphere)[0], ga_inner(ga_point([0.0, 0.0, 2.0]), unit_sphere)[0]);
let a = ga_point([1.0, 0.0, 0.0]);
print(ga_dist(a, ga_point([0.0, 0.0, 1.0])), ga_dist(a, ga_point([-1.0, 0.0, 0.0])));
```

prints

```
32 -3 0
[1.5, 1, 5]
2 4 6
0 2 0
0 -1.5
1.5708 0
```

A product is a sparse fused kernel: its items are the coordinates of `a` that are not 0, in
increasing order, and its rows the coordinates of the result that can be other than 0 (`i
xor j` for `a[i]` and `b[j]` not 0). Coordinate `k` of `a b` is the
[accurate sum](#the-accurate-sum) over those `i` of `a[i] * s * b[i xor k]`, where `s` is the
sign that the pair of blades gives (and 0 where `b[i xor k]` is 0 or an outer or inner product
drops the pair); every other coordinate is exactly 0. So the product of two points, or a
rotor applied to a point, takes time in proportion to the coordinates they hold, not to
2^(n+2) squared: about a microsecond for n = 3 (measured), and a product whose rows by items
pass 32,768 runs as several kernels, each a run of its rows, with the same digits. The
reverse, the part of a grade and the constructors are map kernels, a norm and the `|x|^2` of
a point are accurate sums, and `ga_dist` runs the kernels of `dist`.

`ga_apply_all(V, xs)` builds the matrix of the map `X -> V X ~V` once (its columns the images
of the blades that are not 0 in some `X`, two products each) and applies it to every `X` in
one kernel of the matrix's rows by the multivectors, each coordinate an accurate sum over
those blades in increasing order: a rotation of 100,000 points is a handful of kernels, not
200,000 products. Its digits can differ from `ga_apply`'s in the last place. A map whose
matrix would pass 2^20 entries (dense multivectors of a large base) is applied to each `X`
on its own, with `ga_apply`'s digits. `ga_gp_all(a, xs)` is the matrix of `X -> a X` (each
entry a coordinate of `a` times a sign, exact) by the multivectors, in one kernel.

```conforma
let quarter = ga_rotor(ga_outer(ga_blade(3, 1), ga_blade(3, 2)), 1.5707963267948966);
let moved = ga_apply_all(quarter, [ga_point([2.0, 0.0, 0.0]), ga_point([0.0, 3.0, 0.0])]);
for m in moved {
  let p = ga_unpoint(m);
  print(round(p[0], 9) + 0.0, round(p[1], 9) + 0.0, round(p[2], 9) + 0.0);
}
```

prints

```
0 2 0
-3 0 0
```

n goes up to 10 because a multivector is dense: every operation also walks its 2^(n+2)
coordinates. A point by a point, a rotor applied to a point and the meet of two spheres take
0.6, 1.0 and 0.8 microseconds at n = 3, and 10, 24 and 33 at n = 10; at n = 12 (16,384
coordinates, 128 KB a multivector) they take 28, 147 and 199 (measured on one core).

All of them are offered to the program's math backend like any other kernel, and the
interpreter and a compiled program run the same code, so they print the same. No coordinate
of a result is `-0`. A multivector of another size, or two of different sizes, is an error
(E0900 "a multivector has 2^(n+2) of them").

### Objects and relations

The objects a meaning engine reads are spheres, planes, caps and points: a scope with a
centre and a radius, and its members. Each is a vector `X` in its dual form, and each is
also a region, the points `P` with `P . X >= 0`: the inside of a sphere, the side of a plane
its normal points to, a cap of the unit sphere. `-X` is the other region of the same
boundary (the outside of a ball). The relation of two regions is read off their inner
product: `X . Y / sqrt(X^2 Y^2)` is above 1 when one ball holds the other, below -1 when
they are apart, and between when their boundaries cross. The direct form of an object is
the outer product of points: `ga_round` (a point pair, a circle, a sphere...) and `ga_flat`
(a flat point, a line, a plane...). These work in every dimension n.

| Built-in | Signature | Gives |
|---|---|---|
| `ga_relation` | `(a: Vec, b: Vec) -> String` | how the regions of two dual objects lie: `"equal"`, `"inside"` (`a`'s region in `b`'s: is-a), `"contains"`, `"overlap"` (some `a` are `b`), `"cover"` (they overlap and every point is in one), `"disjoint"` (no `a` is `b`); with `" touching"` added when the boundaries touch |
| `ga_lens` | `(a: Vec, b: Vec) -> Vec` | where the boundaries of two dual objects meet, as a direct round: the rim of the lens of two overlapping balls (imaginary when they do not meet) |
| `ga_radical` | `(a: Vec, b: Vec) -> Vec` | the radical plane of two spheres (unit normal): the points of equal power to both, `a`'s side inside |
| `ga_signed_distance` | `(p: Vec, X: Vec) -> Float` | the distance from the point `p` (n coordinates) to the boundary of `X`'s region: above 0 inside, below 0 outside |
| `ga_gap` | `(a: Vec, b: Vec) -> Float` | `abs(c_a - c_b) - r_a - r_b` of two spheres: the room between them, below 0 how far they reach into each other |
| `ga_inversive` | `(a: Vec, b: Vec) -> Float` | `<a ~b>_0 / sqrt(abs(<a ~a>_0 <b ~b>_0))`: the cosine of the angle between two objects of one grade (kept by every conformal map) |
| `ga_angle` | `(a: Vec, b: Vec) -> Float` | the angle between two objects: `acos` of `ga_inversive`, clipped to `[-1, 1]` |
| `ga_cap` | `(u: Vec, alpha: Float) -> Vec` | the cap of the unit sphere about the direction `u` of angular radius `alpha` (0 to pi): `u / abs(u) + cos(alpha) e-` |
| `ga_cap_center`, `ga_cap_radius` | `(a: Vec) -> Vec`, `(a: Vec) -> Float` | a cap's centre (a unit vector) and angular radius |
| `ga_cap_distance` | `(x: Vec, a: Vec) -> Float` | `alpha - angle(x, centre)`: above 0 inside the cap |
| `ga_round` | `(points: List<Vec>) -> Vec` | `P1 ^ ... ^ Pk` of 1 to n + 1 points: a point, a point pair, a circle, a sphere... |
| `ga_flat` | `(points: List<Vec>) -> Vec` | `P1 ^ ... ^ Pk ^ einf` of 1 to n points: a flat point, a line, a plane... |
| `ga_center` | `(X: Vec) -> Vec` | the centre of a round: a dual sphere (a vector) or a direct round of any grade (`X einf X`) |
| `ga_radius2` | `(X: Vec) -> Float` | the signed squared radius of a round, below 0 for an imaginary one: `S^2 / (S . einf)^2` of a dual sphere, `<X X^>_0 / (einf _| X)^2` of a direct round |
| `ga_direction` | `(X: Vec) -> Vec` | the direction of a flat: `(q - p) ^ (r - p) ^ ...` of the flat through `p, q, r, ...`; the normal of a dual plane |
| `ga_location` | `(X: Vec) -> Vec` | the point of a flat nearest the origin; the centre of a round |
| `ga_ends` | `(T: Vec) -> List<Vec>` | the two points of the point pair `P ^ Q`, in that order |
| `ga_other_end` | `(T: Vec, p: Vec) -> Vec` | the end of the point pair that is not `p` |
| `ga_kind` | `(X: Vec) -> String` | what `X` is: `"point"`, `"sphere"`, `"imaginary sphere"`, `"plane"`, `"infinity"`, `"point pair"`, `"circle"`, `"sphere of dimension 3"`, `"flat point"`, `"line"`, `"flat of dimension 3"`, `"tangent"`, `"direction"`, `"scalar"`, `"pseudoscalar"`, `"zero"`, `"mixed grades"` (grade 1 is read as a dual object, higher grades as direct ones) |

```conforma
let a = ga_sphere([0.0, 0.0, 0.0], 2.0);
let b = ga_sphere([3.0, 0.0, 0.0], 2.0);
let small = ga_sphere([0.5, 0.0, 0.0], 1.0);
print(ga_relation(small, a), ga_relation(a, small), ga_relation(a, b), ga_relation(a, ga_sphere([4.0, 0.0, 0.0], 2.0)));
let rim = ga_lens(a, b);
print(ga_kind(rim), ga_center(rim), ga_radius2(rim), ga_gap(a, b));
print(ga_relation(ga_point([1.0, 0.0, 0.0]), a), ga_signed_distance([1.0, 0.0, 0.0], a), ga_relation(a * -1.0, ga_sphere([9.0, 0.0, 0.0], 1.0)));
let pair = ga_round([[1.0, 2.0, 3.0], [0.0, 1.0, 0.0]]);
print(ga_kind(pair), ga_ends(pair), ga_other_end(pair, [0.0, 1.0, 0.0]));
let line = ga_flat([[1.0, 1.0, 0.0], [1.0, 1.0, 2.0]]);
print(ga_kind(line), ga_euclid(ga_direction(line)), ga_location(line));
```

prints

```
inside contains overlap disjoint touching
circle [1.5, 0, 0] 1.75 -1
inside 1 contains
point pair [[1, 2, 3], [0, 1, 0]] [1, 2, 3]
line [0, 0, 2] [1, 1, 0]
```

### Conformal maps

A conformal map keeps angles; each is a versor `V`, applied to any object `X` (a point, a
sphere, a plane, a circle...) by the sandwich `V^ X V^-1`, where `V^` is the grade
involution: for an even versor (a rotation, a move, a scaling) that is `V X V^-1`, for an odd
one (a reflection, an inversion) `-V X V^-1`. Composition is the geometric product:
`ga_sandwich(ga_gp(W, V), X)` is `ga_sandwich(W, ga_sandwich(V, X))`, V first.

| Built-in | Signature | Gives |
|---|---|---|
| `ga_sandwich` | `(V: Vec, X: Vec) -> Vec` | `V^ X V^-1`: the versor `V` (even or odd, of any norm) applied to `X` |
| `ga_dilator_at` | `(c: Vec, s: Float) -> Vec` | the scaling by `s` about the point `c` |
| `ga_inversion` | `(c: Vec, r: Float) -> Vec` | the inversion in the sphere of centre `c` and radius `r`: `x -> c + r^2 (x - c) / abs(x - c)^2` |
| `ga_reflection` | `(n: Vec, d: Float) -> Vec` | the reflection in the plane `n . x = d` |
| `ga_transversor` | `(b: Vec) -> Vec` | `1 - b e0`, the special conformal map `x -> (x + b abs(x)^2) / (1 + 2 b . x + abs(b)^2 abs(x)^2)` |
| `ga_motor` | `(c: Vec, B: Vec, angle: Float) -> Vec` | the rotation by `angle` in the plane of the bivector `B` about the point `c` |
| `ga_sphere_rotor` | `(u: Vec, v: Vec) -> Vec` | the rotation of the unit sphere that takes the direction `u` to `v` along the great circle through them |
| `ga_boost` | `(d: Vec, t: Float) -> Vec` | `cosh(t / 2) - sinh(t / 2) d e-`: a conformal (Moebius) map of the unit sphere onto itself, toward `d`; a point at right angles to `d` goes to the one at `tanh(t)` along it |

The maps of the unit sphere (the space of an elliptic manifold, the dual sphere `-e+`) are
the versors that keep `e+`: its rotations (`ga_rotor`, `ga_sphere_rotor`), which keep the
geodesic distance, and its boosts, which keep angles.

### Grades, products and inverses

| Built-in | Signature | Gives |
|---|---|---|
| `ga_involute` | `(a: Vec) -> Vec` | the grade involution: grade `g` times `(-1)^g` |
| `ga_conjugate` | `(a: Vec) -> Vec` | the Clifford conjugate: grade `g` times `(-1)^(g (g + 1) / 2)` |
| `ga_scalar` | `(a: Vec) -> Float` | the scalar part |
| `ga_grades` | `(a: Vec) -> List<Int>` | the grades with a coordinate that is not 0, in increasing order |
| `ga_even`, `ga_odd` | `(a: Vec) -> Vec` | the parts of even and of odd grade |
| `ga_rcontract` | `(a: Vec, b: Vec) -> Vec` | the right contraction `a |_ b`: `e_A e_B` when the vectors of `B` are among those of `A`, else 0 |
| `ga_scalar_product` | `(a: Vec, b: Vec) -> Float` | `<a b>_0` |
| `ga_commutator` | `(a: Vec, b: Vec) -> Vec` | `(a b - b a) / 2` |
| `ga_vee` | `(a: Vec, b: Vec) -> Vec` | the regressive product `undual(dual(a) ^ dual(b))` |
| `ga_versor_inverse` | `(v: Vec) -> Vec` | `~v / <v ~v>_0` of a versor or a blade; an error when `v ~v` is not a number or is 0 |
| `ga_inverse` | `(a: Vec) -> Vec` | the inverse of any multivector that has one, from the matrix of its left product by LU with partial pivoting and one step of refinement; an error when it is singular |
| `ga_normalize` | `(a: Vec) -> Vec` | `a / sqrt(abs(<a ~a>_0))` |
| `ga_project`, `ga_reject` | `(a: Vec, B: Vec) -> Vec` | the projection `(a _| B) _| B^-1` onto the blade `B`, and the rejection `a` minus it |

### Exponential and logarithm

| Built-in | Signature | Gives |
|---|---|---|
| `ga_exp` | `(B: Vec) -> Vec` | `exp(B)` of a bivector: closed forms when `B` is at most two commuting planes (rotations, boosts, moves, scalings, transversions, screws, a rotation with a scaling), else the series scaled and squared, to the last digits |
| `ga_log` | `(V: Vec) -> Vec` | a bivector `B` with `exp(B) = V`, of the smallest angle, for a rotor, a translator, a dilator, a boost, a motor (one rotation, boost or scaling plane and a move that commutes with it) or two commuting planes (a turn with a scaling or a boost, two turns at right angles, isoclinic turns too); an error at a half turn in a plane, where there are many, and for any other versor |
| `ga_sqrt` | `(V: Vec) -> Vec` | `exp(log(V) / 2)` |
| `ga_interp` | `(V1: Vec, V2: Vec, t: Float) -> Vec` | `exp(t log(V2 V1^-1)) V1`: `V1` at `t = 0`, `V2` at `t = 1`, the motion between at constant speed |

```conforma
let p = ga_point([1.0, 2.0, 0.5]);
let mirror = ga_reflection([0.0, 0.0, 1.0], 1.0);
let ball = ga_inversion([0.0, 0.0, 0.0], 3.0);
print(ga_unpoint(ga_sandwich(mirror, p)), ga_unpoint(ga_sandwich(ball, p)));
let turn = ga_motor([1.0, 1.0, 0.0], ga_outer(ga_blade(3, 1), ga_blade(3, 2)), pi / 2.0);
let q = ga_unpoint(ga_sandwich(turn, p));
let both = ga_unpoint(ga_sandwich(ga_gp(turn, mirror), p));
print(round(q[0], 9), round(q[1], 9), round(q[2], 9), round(both[0], 9), round(both[1], 9), round(both[2], 9));
let half = ga_interp(ga_translator([0.0, 0.0, 0.0]), ga_translator([2.0, 4.0, 6.0]), 0.5);
print(ga_unpoint(ga_sandwich(half, ga_point([0.0, 0.0, 0.0]))), ga_log(ga_translator([2.0, 0.0, 0.0]))[9]);
```

prints

```
[1, 2, 1.5] [1.71429, 3.42857, 0.857143]
0 1 0.5 0 1 1.5
[1, 2, 3] -1
```

## Actors

```conforma
actor Account [idle: 5s] {
  state balance: Int = 0;

  on activate {
    print("  activated", self.key);
  }

  on Deposit(amount: Int) -> Int {
    balance = balance + amount;
    return balance;
  }

  on Withdraw(amount: Int) -> Int {
    assert(amount <= balance, "not enough money");
    balance = balance - amount;
    return balance;
  }
}

actor Teller {
  on Move(source: Actor<Account>, target: Actor<Account>, amount: Int) -> Int {
    let left = await source ? Withdraw(amount);
    target ! Deposit(amount);
    return left;
  }
}

let alice = Account("alice");                // a reference; no actor exists yet
alice ! Deposit(100);                        // tell: send and go on
let left = await Teller("desk") ? Move(alice, Account("bob"), 30);   // ask: wait for the reply
settle();                                    // let every sent message be handled
print(left, await Account("bob") ? Deposit(0));
```

prints

```
  activated alice
  activated bob
70 30
```

- `Name("key")` is a reference to the actor of type `Name` with that key. An actor always
  exists; its object is created by the first message it handles (`on activate` runs
  then) and removed again when it is passivated (`on passivate` runs then). Its `state`
  survives passivation as a snapshot.
- `actor ! Message(args)` sends without waiting. `actor ? Message(args)` gives a
  `Future`; `await` waits for it. An actor handles one message at a time, in the order
  they arrive, and nothing but its own handlers can read or write its state.
- Messages are checked against the handlers of the actor type: an unknown message is
  E0701, wrong arguments are E0702. Qubits cannot be sent (E0703).
- `self` is the running actor (`self.key`, `self.type`).

Options, in brackets after the name: `idle` (passivate after this long without a
message), `on_failure` (`restart`, `stop` or `escalate`), `max_restarts`, `mailbox` (the
most messages that may wait), `pinned` (never passivated), `restore` (whether a restart
starts from the last snapshot), `supervisor`.

### Failure and supervision

A handler fails when it reaches a run-time error (`assert`, `fail`, a wrong index, ...).
The asker, if there is one, gets the error; the actor then follows its policy.

```conforma
actor Office {
  state seen: Int = 0;

  on failure(child, error) {
    seen = seen + 1;
    if (seen > 2) {
      return "stop";
    }
    return "restart";
  }

  on Seen() -> Int {
    return seen;
  }
}

actor Clerk [supervisor: Office("main"), max_restarts: 10] {
  state done: Int = 0;

  on Work(n: Int) -> Int {
    assert(n >= 0, "negative work");
    done = done + n;
    checkpoint();                 // the state a restart returns to
    return done;
  }
}

let clerk = Clerk("c");
print(await clerk ? Work(5));
clerk ! Work(-1);
settle();
print(restarts(clerk), await clerk ? Work(1));
clerk ! Work(-1);
clerk ! Work(-1);
settle();
print(state_of(clerk), await Office("main") ? Seen());
```

prints

```
5
1 6
stopped 3
```

- `restart` (the default): the actor starts again from its last snapshot - the last
  `checkpoint()` or passivation - or from its initial state when there is none. After
  `max_restarts` restarts it is stopped.
- `stop`: the actor is stopped; messages to it are refused.
- `escalate`: the supervisor's `on failure(child, error)` handler decides by returning
  `"restart"`, `"stop"` or `"escalate"`. Naming a `supervisor` implies this policy.

Built-ins about actors: `is_active(a)`, `state_of(a)` (`idle`, `active`, `passive`,
`stopped`), `activations(a)`, `passivations(a)`, `restarts(a)`, `passivate(a)`,
`checkpoint()` (inside a handler), `settle()` (top level: run until no message is left),
`sweep()` (passivate what has been idle long enough; returns how many), `advance(d)`
(move the clock of a deterministic run).

### State that outlasts the program

<!-- the store example: tests/cli.sh runs the program below twice and compares -->
```
system {
  store: "tally.state",
}

actor Tally {
  state count: Int = 0;
  state words: Map<String, Int> = map();

  on Note(word: String) -> Int {
    count += 1;
    if (has(words, word)) {
      words[word] += 1;
    } else {
      words[word] = 1;
    }
    return count;
  }

  on Words() -> Map<String, Int> {
    return words;
  }
}

let t = Tally("main");
print(await t ? Note("pear"), await t ? Note("fig"));
print(await t ? Words());
```

The first run prints

```
1 2
{pear: 1, fig: 1}
```

and the second starts where the first ended:

```
3 4
{pear: 2, fig: 2}
```

- `system { store: "dir" }` keeps the state of each actor the program declares in a file
  of its own in the directory `dir`, which is made when it is not there: `Tally@main.snap`
  for `Tally("main")`. A relative path is taken from the directory the program runs in.
  `conforma run --store DIR`, and `--store DIR` given to a compiled program, name another
  directory for one run.
- Every change a handled message makes to an actor's state is written to the store's log
  before anything acknowledges the message: its answer (what `await` gets) and every
  message its handler sends (`!` and `?`) wait until the log holds the fields it changed.
  A handler that asks, or sends to an actor with a bounded `mailbox`, has what it changed
  so far written first. A process that is killed - even with SIGKILL - loses nothing it
  acknowledged. A message that changes nothing writes nothing; a handler that fails writes
  nothing, and what it sent before it failed still goes out, as without a store.
- The actor's own file is written when the actor is passivated - when it has been idle for
  its `idle` time, by `passivate(a)`, and for every active actor when the program ends -
  and at `checkpoint()`. The next message to the actor reads it back, in the same run or a
  later one. When a file cannot be written at the end, the run ends with an error that
  names the actor (E0900) and exit status 1.
- When the program starts, each actor's state is its file with the log after it replayed:
  the store writes the files and removes the log before the first message. A record of the
  log that a killed process wrote only in part is told by its checksum and dropped (it was
  not acknowledged); a wrong checksum before the last record is damage, and the program
  stops with the name of the file. When the log grows past `log_bytes` (64 MiB if not
  set) it is checkpointed: the file of every actor it changed is written and the log is
  removed, a new one having started. So the disk the log takes and the time a start takes
  are bounded by `log_bytes`.
- With a log, a restart after a failure starts from the state after the last message the
  actor handled (its last change in the log), not from the last `checkpoint()`.
- `durability` says how far a change goes before the message is acknowledged:
  `"flush"` (the default) - written to the operating system, so a killed process loses
  nothing it acknowledged, and a machine that loses power may lose the last changes;
  `"sync"` - written and on the device (fdatasync); `"none"` - no log, as in 0.7.0: the
  files are written only when an actor is passivated, at `checkpoint()` and at the end,
  and a killed process loses what changed since. The records of many actors that come in
  while the log is being written go out in the next write, and with `"sync"` share one
  fdatasync.

```
system {
  store: "accounts.state",
  durability: "sync",
  log_bytes: 16777216,
}
```

- A WebAssembly program keeps the store as before (`durability` is taken as `"none"`): its
  files are written when an actor is passivated, at `checkpoint()` and at the end.
- What a message changed is found by packing the actor's state after it and comparing each
  field with the field the log holds, so a message costs a pack of the state (also a big
  map in it), and a record holds the fields whose bytes changed, each whole (a map field
  that gained an entry is written whole). The changed fields of one message, and one field
  in the file, are at most 64 MiB.
- The files of a store, all made of records each followed by its CRC-32 (one byte of type,
  the length as four bytes, the payload, the CRC-32 of the three; integers little-endian),
  after a header of 16 bytes (eight bytes of magic, the version 1 as four bytes, four
  zero bytes). `log-<n>.wal` (magic `CFSTLOG` and a zero byte): FIELDS (1) holds the actor
  type and key (each a length of four bytes and the bytes), the record's number (eight
  bytes: the count of that actor's records), the number of fields and each field;
  WHOLE (2) is the same with every field the program declares; EMPTIED (3), type, key and
  number, empties the state (`restore: false` after a failure). `Type@key.snap` (magic
  `CFSTATE`): HEAD (1), the number of the last record the file holds and the number of
  fields, then FIELD (2) for each field. A field is its name, its type as the program
  writes it, the hash of its shape and its value, in the binary form of snapshots (no
  JSON, no text). A file of 0.7.0, the stored state without a header, is read as number 0.
- An actor that is not in use need not be in memory: with `idle`, it is passivated and
  waits in its file until its next message.
- Each field is stored with its type. A later version of the program reads back the
  fields it still declares with the same type; a field it adds starts from its
  initialiser, and a field it no longer declares is dropped. A field whose type changed -
  also a struct or enum in it that now has other fields or variants - is refused: the
  message to the actor fails with the field named, and the file stays as it was. Give the
  field another name, or remove the actor's file.
- Only the actors the program declares are stored. Spaces and their entities, and the
  quantum machine, are built again by each run.
- A store belongs to one process at a time: nothing stops two processes that share one
  from writing the same actor's file or the same log.

### The system

```conforma
system {
  seed: 42,          // seed of the schedule, the index seeds and the measurements
  threads: 0,        // 0: one thread, replayed exactly by seed; N: a pool of N threads;
                     // all: a pool with a thread for each processor of the machine
  ask_timeout: 5s,   // how long an await waits
  entity_idle: 30s,  // idle time after which an entity is passivated
}

print("configured");
```

With `threads: 0` the same seed gives the same run: the same order of messages, the
same index, the same measurement results. See [concurrency](concurrency.md).
A compiled program also shares the calls of `par_collect`, `par_fold` and `par_for` out
among the threads of the pool (see [the library](#the-library)).
`store: "dir"` keeps the state of the actors in files, `durability` (`"flush"`, `"sync"` or
`"none"`) and `log_bytes` say how its log is kept: see
[State that outlasts the program](#state-that-outlasts-the-program).

## Quantum operations

```conforma
quantum { seed: 5 }

gate bell(a, b) {
  h a;
  cx a, b;
}

let pair = qreg(2);
bell pair[0], pair[1];
print(round(expect("ZZ", pair), 6), round(expect("XX", pair), 6), prob(pair[0]));

let bits = measure pair;         // collapses the pair
print(bits[0] == bits[1]);
reset pair;                      // usable again

let c = qubit();
let t = qubit();
x c;
ctrl @ x c, t;                   // controlled: fires because c is 1
negctrl @ x c, t;                // fires when the control is 0: not here
inv @ s t;                       // the inverse gate
pow(0.5) @ x t;                  // a power of a gate: twice makes one x
pow(0.5) @ x t;
ctrl(2) @ z c, t, pair[0];       // two controls
print(round(prob(t), 6));
```

prints

```
1 1 0.5
true
0
```

- `qubit()` and `qreg(n)` allocate qubits in state 0. They are released at the end of
  their scope, and also when a function, a handler or a top-level chunk ends in an
  error.
- Gates are statements: `h x y z s sdg t tdg id`, `rx(a) ry(a) rz(a) p(a)`, `u(a, b, c)`,
  `cx` (also `cnot`), `cz`, `swap`, `iswap`, `ccx` (also `toffoli`), `gphase(a)`, and the
  gates a program declares with `gate name(parameters, qubits) { ... }`. A gate takes
  single qubits (`r[0]`); `measure`, `reset`, `delay`, `barrier` and `expect` also take a
  whole register.
- Modifiers stand before a gate and combine: `ctrl @`, `ctrl(n) @`, `negctrl @`, `inv @`,
  `pow(k) @`. The controls are the first operands.
- `measure q` gives a `CBit` (compare it with `0` or `1`, or use `int(...)`), `measure r`
  a `CReg`. The result can steer what happens next (`if (bit == 1) { x t; }`).
- `prob(q)` is the probability of reading 1; `expect("ZZ", r)` is the expectation value
  of a Pauli string. Both are read from the simulated state, so they are exact numbers
  (of a noisy state, when noise is configured).

### Qubits are affine

A qubit is a resource with one owner; the checker follows each one:

- after `measure` a qubit must be `reset` before a gate touches it again (E0501);
- `let b = a;` moves the qubit: `a` no longer names it (E0502);
- one qubit cannot be two operands of the same gate (E0503);
- a function that takes a qubit borrows it and must leave it usable: it cannot return
  with the parameter measured (E0504);
- a qubit measured on one branch of an `if`, or in an earlier pass of a loop, counts as
  "maybe measured" afterwards (E0505);
- a qubit cannot be put in a list or printed (E0506), nor sent in a message (E0703).

Indices the checker cannot follow (`r[i]` with a computed `i`) are checked when the
program runs, with the same rules.

### Timing

```conforma
defcal h [duration: 30ns];

let q = qubit();
let p = qubit();
print(durationof({ h q; }), durationof({ h q; cx q, p; }));

let pad: Stretch;
box [duration: 400ns] {
  delay[pad] q;
  h q;
  delay[pad] q;
}
delay[100ns] q;
barrier q, p;
print("scheduled");
```

prints

```
30ns 330ns
scheduled
```

Each run of quantum statements is scheduled as soon as possible per qubit. Durations
come from the timing model (50 ns for a one-qubit gate, 300 ns for two qubits, 600 ns
for three, 1 us for measure and reset) unless a `defcal` gives a gate its own.
`delay[d] q;` idles a qubit, `barrier` aligns its operands, `box [duration: d] { }`
fixes the length of a block - a `Stretch` delay in it takes up the slack, and a box
that is too short for its content is an error. `durationof({ ... })` gives the length
of a block without running it.

### Noise

```conforma
quantum {
  backend: density,       // noise needs the density-matrix backend
  seed: 9,
  depolarizing: 0.01,     // after every gate, per qubit
  readout_p01: 0.02,      // a 0 read as 1
  readout_p10: 0.03,      // a 1 read as 0
  t1: 50us,               // relaxation while a qubit idles
  t2: 70us,               // dephasing while a qubit idles
}

let r = qreg(2);
h r[0];
cx r[0], r[1];
print(expect("ZZ", r) < 1.0);
delay[20us] r;
channel amplitude_damping(0.1) r[0];
print(expect("ZZ", r) < 0.9);
```

`channel name(p) q;` applies one of the channels `depolarizing`, `amplitude_damping` and
`phase_damping` with strength `p`. The statevector backend (the default) holds pure
states only, so it refuses them instead of ignoring them: a `channel` statement is
E0604 at check time, and noise settings stop the program when it starts.
A `defcal` can also give one gate its own noise:
`defcal cx(a, b) [duration: 220ns, depolarizing: 0.02];`.

### Quantum kernels

```conforma
space S { dim: 4 }
quantum { seed: 3, shots: 2000 }

let u = point(S, [0.5, 0.1, 0.8, 0.2]);
let v = point(S, [0.6, 0.0, 0.7, 0.3]);
let estimate = q_swap_kernel(u, v, S);
print(abs(estimate - cos(dist(u, v)) * cos(dist(u, v))) < 0.1);
```

`q_swap_kernel(u, v, S)` encodes two points as quantum states and estimates their
overlap `|<u|v>|^2` with a swap test; in an elliptic space that is `cos^2` of their
geodesic distance, so `u` and `-u` have kernel 1. `q_angle_sim(a, b)` does the same for
two registers of equal size. With `shots: 0` (the default) the value is the exact
probability; with `shots: N` it is an estimate from `N` runs.

## Diagnostics

Every problem is reported with a code, the place, and usually a hint:

```
space_mix.conforma:14:26: error[E0301]: the position is a point of the space `Images`, but the operation works in `Words`
 14 | insert(Words, "picture", i);
    |                          ^
    = hint: values of two spaces never mix; convert explicitly with point(Words, ...) from coordinates
```

`conforma check --json` prints one JSON object per diagnostic (`severity`, `code`,
`message`, `file`, `line`, `col`, `len`, `hint`).

| Codes | Meaning |
|---|---|
| E0101 - E0105 | characters, numbers and strings the lexer cannot read; an escape a string does not know |
| E0201 - E0211 | syntax: a missing token, a reserved word, an unclosed block, a missing type or expression, a left side that cannot be assigned |
| E0212, E0213 | an imported file with statements; an import that cannot be read, or a module the library does not have |
| E0214 | `private` in front of something that has one name in every file (an actor, a space, a gate, `main`) |
| E0215 | a package: one its own package does not need, a version a `needs` line does not take, a path that leaves the package, a manifest that says what it may not, no `conforma.package` for an import that names a package |
| E0216 | an `extern` block: a header or a C++ file it cannot name, a C++ name that is not one (names joined by `::`), a function of a type, with type parameters or with a body, no function at all |
| E0300, E0302 - E0305, E0307, E0309 | names, types, arity, fields, redeclaration, assignment to `let`, `return` |
| E0310 | `break` or `continue` outside a loop |
| E0311 | `match`: a value that has no cases (a Float, a list), a variant or a value without a case (a case with `if` does not count), a case or a way of a case that is never reached or takes nothing, a pattern inside a case that does not fit the value there, ways of a case with `|` that name different values or one value with two types, a case of more than 256 ways |
| E0312, E0313 | a `None`, `Ok`, `Err`, `[:]`, `map()`, `par_map()`, `par_set()` or `unpack(...)` whose type is not known; a `try` where the function cannot leave with it |
| E0314 | a struct or an enum that cannot hold what it declares, or never ends |
| E0315 | `append`, `pop`, `clear`, `erase` inside a larger expression |
| E0316 | a `Result` dropped without a look |
| E0317, E0318 | a constant defined through itself; a constant whose value is not known before the run |
| E0319 | a `main` of the wrong shape, or statements beside it |
| E0320 | `inout`: not a place, the same variable twice, a call that does not stand on its own |
| E0321 | a function declared on something that is not a struct, an enum or a simple built-in type |
| E0322 | a call that does not tell what a type parameter stands for; a function used with types that keep growing |
| E0323 | a value handed in where a function belongs; a function with `inout` parameters handed in; an expression of a function type handed in that is no variable |
| E0324 | a type parameter asks for a trait (`<T: Shape>`) that the type it is used with does not have; a name after `:` that is no trait. (A body that does more with a `T` than its traits give is E0302, or E0300 for a function its type does not have.) |
| E0325 | a function that cannot be kept as a value: a `fn` that changes a `var` around it, a function with `inout` parameters or one that takes or gives a qubit or a file, a function handed in that was lent a variable |
| E0326 | a `private` field of a struct read, changed or built outside the file that declares the struct |
| E0327 | a function handed to `par_collect`, `par_fold` or `par_for` that does more than give a value or change an `Atomic`: one with effects; one that prints, uses qubits or calls a function kept as a value, or calls a function that does; a `fn` that changes a variable around it; a function kept as a value; the key function of an index of a `ParMap` or a `ParSet` with effects |
| E0328 | an index of an array, known before the program runs, outside the array: `[0; 3][3]` |
| E0329 | a function written in C++ that takes or gives a type that does not cross to C++ (an `Option`, a `Result`, a map, a struct, a function, a qubit), or is `main` |
| E0330 | an exported function (`export def`) that takes or gives a type that does not cross to C and JavaScript (an `Option`, a `Result`, a map, a struct, a list of strings, Bools or lists, an array, a 128-bit number, a function, a qubit), takes an `inout` parameter, has type parameters or takes a function, is `main` or a function of a type, or is named as a word of C or C++, a function of the C library or the runtime (`conforma_...`), or as another exported function |
| E0301, E0308 | a value of another space; the wrong number of coordinates |
| E0306 | a setting that does not exist or has a wrong value |
| E0401 | an effect that the signature does not declare |
| E0501 - E0506 | qubit use: measured and not reset, moved, used twice, not handed back, maybe measured, put in a list |
| E0601 - E0606 | gates, their operands, boxes and stretches, channels and backends, register indices, observables |
| E0701 - E0705 | messages: unknown actor type or message, wrong arguments, a qubit in a message, state types, misplaced `await`/`settle`/`checkpoint` |
| E0801 | `conforma build --target wasm`: what a WebAssembly program does not have (a pool of threads) |
| E0802 | a program that calls C++ (`extern`) given to the interpreter (`explain`, `export-qasm`, the `repl`, the engine): it runs compiled |
| E0900 | an error while the program runs, with the line it happened on |

## Command line

```
conforma run <file> [--seed N] [--threads N|all] [--] [arguments]
                                                run a program; what follows the file are its own arguments;
                                                one that calls C++ is built first and run compiled
conforma build <file> [-o program] [--runtime DIR] [--cxx COMPILER] [--keep-cpp] [--link ARG]...
                                                compile ahead of time to a native executable; ARG goes to
                                                the linker (a library or an object file)
conforma build --target wasm <file> [-o program]
                                                compile to WebAssembly: program.wasm and program.js,
                                                run by `node program.js [arguments]`
conforma build --lib <file> [-o name] [--target wasm]
                                                a library of the functions the program exports (`export def`):
                                                name.a and name.h, or name.wasm and name.js
conforma emit-cpp <file> [-o out.cpp] [--lib]   the C++ translation unit `build` compiles
conforma check <file> [--json]                  report problems; nothing runs
conforma fmt <file> [--write | --check]         the canonical form
conforma explain <file> [--ir] [--json]         run and print the trace
conforma export-qasm <file> [-o out.qasm]       run and write the executed circuit as OpenQASM 3
conforma repl [--seed N]                        one statement or declaration at a time
conforma lib [module]                           the modules of the library, or the source of one
conforma bench [--n N] [--dim D] [--queries Q] [--k K] [--seed N]
```

`explain` prints, in order, every route (the plan, each layer with its hops and distance
evaluations, the result and whether it is approximate), every quantum block as it was
scheduled, every actor's activation, passivation and failure, every message and every
printed line. `explain --ir` prints the lowered program first. The exit status is 0 on
success, 1 when the program has errors, 2 for a wrong command line; `run` and a built
program exit with what `main` returns.

In the `repl`, each statement or declaration is checked and run on its own, and sees
everything before it. One that has a static error changes nothing. One that fails while
running declares no variables and gives back its qubits; what it had already done to
spaces and actors, and assignments to earlier variables, stay.
