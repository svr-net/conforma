# Changes

A version is released when its number changes on `main` and every check has passed; the
notes of a release are its section here (see `.github/release.sh`).

## Unreleased

- A `fn` changes the `var`s of the function around it: `each(xs, fn(x) { total += x; });`.
  The variable is lent to the `fn` for the length of the call, as an `inout` argument is:
  the call stands on its own and uses the variable nowhere else. Before, a `fn` took a
  copy and could not change it (E0307).
- The names a block inside a `fn` declares end with that block: a variable of the
  function around it with the same name is seen again after it.
- Structs and enums take type parameters: `struct Pair<A, B>`, `enum Tree<T>`, written as
  types with the types they hold (`Pair<Int, String>`, `List<Tree<String>>`). A value is
  built without them - `Pair(1, "one")`, `Node(Leaf, 3, Leaf)` - and which one it is, the
  place it goes to says, or else its values. The checker makes one ordinary struct or enum
  for each set of types, so a compiled program holds typed fields, not boxed values.
- A type parameter of a function that no argument names is told by the place the result
  goes to: `let xs: List<Int> = empty();` for a `def empty<T>() -> List<T>`. Before, such
  a call was an error (E0322); it still is where no place says the type.
- `private` in front of a `def`, a `const`, a `struct` or an `enum` makes it known in its
  own file only: two files may each have a `helper` of their own.
- `import "shapes.conforma" as shapes;` reaches a file's declarations by name -
  `shapes.area(c)`, `shapes.Circle(r: 1.5)`, the type `shapes.Circle` - without joining
  them to the names every file knows. The library too: with `import "std:list" as list;`
  a program has a `sort` of its own and calls `list.sort(inout xs)`.
- `match` takes whole numbers, strings and Bools by the value written out: `0 => { ... }`,
  `"red" => { ... }`, `true => { ... }`. A case takes several values or variants with `|`
  between them (`9 | 10 | 32`, `Space | Newline`) and ranges of whole numbers
  (`48 .. 58`, the end not part of it). A `match` on a number or a string ends with `_`.
  Before, `match` took enums, `Option` and `Result` only.
- `match` gives a value where one is used: `let kind = match (b) { 48 .. 58 => "digit",
  _ => "other", };`. Each case is an expression, and all cases give one type.
- Traits: `trait Shape { def area(s: Self) -> Float; }` lists the functions a type has
  to have, and a name that stands for a type asks for it - `def total<T: Shape>(...)`,
  `struct Sorted<T: Ordered>`, several with `+`. A type has a trait when it has those
  functions as functions of its own; nothing else is declared. `Ordered` and `Number`
  are the traits of the operators. A use with a type that lacks the trait is an error at
  the call or at the written type, naming the function that is missing or differs
  (E0324). The body of such a function is still checked for each set of types.

## 0.1.0

The first release: the language, its checker, an interpreter, an ahead-of-time compiler,
the actor runtime, and a small library.

**Language**

- Static types, checked before a program starts: `Int`, `Float`, `Bool`, `String`,
  integers of a fixed width (`I8` ... `I64`, `U8` ... `U64`), `Bytes`, `List`, `Map`
  (insertion order kept), `Option`, `Result` with `try`, `struct`, and `enum` with a
  `match` that must cover every case. No null and no exceptions.
- Functions with effects in the signature (`approx_route`, `quantum_stochastic`,
  `actor_io`, `io`); `inout` parameters that change the caller's value where it is;
  functions of a type (`def Tally.note(...)`, `t.note("a")`); functions with type
  parameters (`def largest<T>(...)`); functions handed to functions (`Fn(T) -> Bool`
  parameters, `fn(x) => ...`). Type parameters and handed functions are settled by the
  checker: nothing is dispatched or boxed at run time.
- Programs of several files (`import`), constants, `main` with arguments and an exit
  status, files and standard streams read a piece at a time, `pack` and `unpack` of typed
  records as bytes.
- A library written in Conforma, held by the compiler: `import "std:list";` and
  `import "std:text";` (`conforma lib` lists them).
- Built in: points in elliptic and spherical spaces with a conformal scale field and an
  approximate nearest-neighbour index (EC-HNSW); virtual actors with mailboxes,
  passivation, snapshots and supervision; quantum gates, measurement, timing and noise on
  built-in simulators.

**Tools**

- `conforma run`, `check`, `fmt`, `explain`, `export-qasm`, `repl`, `lib`, `bench`.
- `conforma build` compiles a program ahead of time to a native executable by way of
  generated C++ (`emit-cpp` shows it); it needs a C++20 compiler on the machine that
  builds. The tests compile every example and every program of the reference and compare
  each with the interpreter: standard output, standard error and exit status.
- The actor runtime holds no mutex: compare-exchange and spin-wait, and a parked wait on
  the Linux futex.

**Not in this release**

Generic types written by the user, traits, functions as values, private and qualified
names in modules, `match` on numbers and strings, a WebAssembly target, a network
transport for actors. `README.md` has the full list under "What it is not yet" and what
was measured under "Measured".

This release is the source: no built binaries are attached. `docker build --target cli -o out .`
builds the `conforma` binary.
