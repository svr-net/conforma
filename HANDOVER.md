# Handover: how to continue the work on Conforma

Written on 2026-12-18 for whoever continues this work in a new session. It says what the
owner asked for, the rules of the work, where the work stands, and what comes next, in
order. `CLAUDE.md` holds the rules that do not change; this file holds the state.

**Keep this file current.** Every pull request that finishes an item updates the sections
"Where the work stands" and "What comes next" in the same pull request.

## In one minute

1. Read `CLAUDE.md`, `README.md` (its last section, "What it is not yet", is the list of
   limits) and `docs/language.md`.
2. Run `git log --oneline -8 origin/main` and read `CHANGELOG.md` under `## Unreleased`:
   that is what is really done. Trust it over the lists below if they disagree.
3. Take the first item of "What comes next" that is not on `main`.
4. Build and test only with `docker build`. Before pushing, the `test` and `native`
   targets pass on the exact tree you commit. Open a pull request; merge it when all of
   its checks are green.

## What the owner asked for

The owner's own words, in the order they were given. They are the task.

- "In parallel in the svr-net/conforma repo fevelop prototype based on attached" (a
  specification of a language of conformal spaces, virtual actors and quantum kernels;
  what was built from it is described in `README.md` and `docs/`).
- "Use docker build"
- "Conforma should address the issues the meaning engine facing now not to enforce them.
  The idea is to develop programming language to provide basis to build on it. Address
  Conforma limitations to become modern non-scrpting  programming language with native
  aot capabilities."
- "No mutex no locks. Only spin-wait and compare-exchange."
- "Open PR and merge it on green. Start making releases at some point."
- "Is it possible to accelerate full implementation" - answered with: parallel workers on
  independent pieces, fewer local checks, a pull request merged on green per finished
  item. The owner answered "Go ahead".
- "Do you need to run all checks every single time you change something." - answered
  with the check policy in `CLAUDE.md`: two targets locally before a push, all six on the
  pull request.

What this adds up to: Conforma is to become the language the owner's meaning engine
(repository `svr-net/meaning`) is built on. So a limit of Conforma that the engine would
run into is removed in the language, not worked around in the engine. The language is
compiled ahead of time to a native executable and is not a scripting language.

The owner has said that the work is taking long. Keep updates short, give measured
results, and do not stop to ask what the order of work is: it is the order below.

## How the work is done

- **Branch.** Work on the branch your session is told to use, never on `main` directly,
  no force push. The repository deletes a branch when its pull request merges: after a
  merge, `git fetch origin main` and restart the branch from `origin/main` before the
  next commit.
- **Pull request and merge.** One pull request per finished item. Its body says what
  changes, what is not in it, every existing test whose expectation changed and why, and
  what was measured before pushing. Merge with a merge commit when every check is green:

      gh api repos/svr-net/conforma/commits/<sha>/check-runs?per_page=100 --jq '.check_runs[] | "\(.name) \(.status) \(.conclusion)"'
      gh api -X PUT repos/svr-net/conforma/pulls/<n>/merge -f merge_method=merge -f sha=<sha>

  The owner's "merge it on green" was said to an earlier session. If your session's
  permissions refuse the merge, do not get it done another way: the owner decides.
- **Checks.** `.github/workflows/ci.yml` runs the docker targets `test`, `native`,
  `clang`, `sanitize`, `tsan`, `direct`, `dist` on every pull request, and `release-plan`.
- **Releases.** `.github/release.sh` releases the version in
  `include/conforma/common.hpp` (`kVersion`) after a push to `main` passes every target,
  if that version has no release yet. To release: in one pull request, change `kVersion`
  and the version in `CMakeLists.txt` to the new number and rename `## Unreleased` in
  `CHANGELOG.md` to `## <version>` (leave a new empty `## Unreleased` above it). Version
  0.1.0 is released; everything since is under `## Unreleased`. From the next version
  on, a release carries the tarball and checksum that the `dist` target built in the
  same run (`conforma-<version>-linux-x86_64.tar.gz`); release 0.1.0 has the source only.
  The upload itself has never run on GitHub: `tests/release.sh` runs the script against a
  stand-in for `gh`. Look at the first release that should carry files.
- **Reporting.** Say only what was measured, and copy the measured lines (`230 passed, 0
  failed, 230 total`). Say "not verified" for the rest.

## The machine (cloud session)

- If `docker info` fails, start the daemon: `(nohup dockerd > dockerd.log 2>&1 &)`, wait
  25 seconds, check again (a second start is sometimes needed).
- Docker Hub answers 429 here. Images come from `mirror.gcr.io`, pinned by digest, as the
  `Dockerfile` does.
- A foreground command is cut off after 10 minutes: run a docker build in the background
  and read its log when it ends. One build at a time unless the machine has cores to
  spare (it had 4).
- Only `gh api` (REST) works for GitHub; `gh pr ...` does not.
- A binary exported with `docker build --target cli -o out .` runs on the host for
  `run`, `check`, `fmt`, `emit-cpp`, `lib`. `conforma build` does not work on the host
  (the runtime library is not installed there): compiled programs are checked by the
  `native` target only.
- Building from a copy of the tree (`git ls-files -co --exclude-standard -z | tar --null
  -T - -cf - | tar -xf - -C <copy>`) lets you keep editing while a build runs; commit the
  tree that was verified, not a later one.

## Where the work stands

`main` is at the merge of pull request 7. Merged so far:

| Pull request | What it brought |
|---|---|
| 1 | the language, both back ends, the actor runtime without locks, CI, release 0.1.0 |
| 2 | a `fn` changes the `var`s around it; structs and enums with type parameters |
| 3 | `private` declarations; `import "file" as name;` |
| 4 | `match` on whole numbers, strings and Bools, `|` and ranges in a case, `match` as an expression; `tests/native.sh` runs its programs in parallel |
| 5 | this file and `CLAUDE.md` |
| 6 | traits and bounds on type parameters, checked at the use (step A below); the library modules `std:map`, `std:num`, `std:time`, `std:hash` and the clocks `clock_ns()` and `unix_ms()` |
| 7 | release binaries: the docker target `dist` (a tarball for Linux x86_64 with a statically linked `conforma`, the headers and the library; unpacked and used on another system before it is let out), and `.github/release.sh` attaches it to a release |

Measured on the tree of pull request 7, through `docker build`:

- `test`: 254 of 254 unit tests, 48 of 48 command-line checks.
- `native`: 87 programs give the same standard output, standard error and exit status
  compiled as in the interpreter.
- `dist`: the tarball is made (3.7 MB; `bin/conforma` 4.9 MB, statically linked), then on
  Debian 13: 35 checks with no compiler on the system, 7 examples built with its g++
  14.2.0 and compared, 23 checks of the release script against a stand-in for `gh`.
- On GitHub, all seven targets passed on that commit (a pull request is merged only then).

Not verified, as `README.md` also says: the AVX2 kernel (`-DCONFORMA_SIMD=ON`), the
WebAssembly flags of the library (`-DCONFORMA_WASM=ON`), and the items under "Not
measured" in the README.

### One piece that was in progress and may be lost

When this file was last edited, one piece existed only in the earlier session's own
machine, on a local branch that was never pushed. If `CHANGELOG.md` on `main` does not
mention it, it does not exist any more: build it again from this description.

**WebAssembly target.** `conforma build --target wasm`, a docker target `wasm` with a
pinned toolchain from a mirror that answers here, and a mode of `tests/native.sh` that
runs each compiled program under Node.js and compares it with the interpreter. What
cannot work there (threads of the actor pool, files) is said plainly in the docs. It was
partly written and never checked.

What the library still lacks because the language lacks it (found while writing the
modules): a function cannot be declared on a type of the language (`def Map.keep<K, V>`
is E0321), so the map and list helpers are plain functions; there is no
pair type and `for` does not walk a map; the built-in `abs` takes only Int and Float;
`conforma fmt` drops a comment written between the fields of a struct; with a module
imported by name, its plain functions are not reachable as `x.name()`.

## What comes next, in order

Each item removes a limit listed in `README.md` under "What it is not yet"; when an item
merges, that list is edited in the same pull request.

### 1. Traits and bounds on type parameters

Today a function with type parameters is a pattern: for each set of types it is used
with, the checker makes a copy with the types put in (`largest<U8>`) and checks that copy
(`typecheck.cpp`: `bind`, `put_types`, the code that builds `made` and pushes it to
`fresh`). A body can do with a `T` whatever the types it is used with can do; a generic
function that is never called is not checked. Nothing is dispatched at run time, and that
stays so.

Designed in two pull requests (a recommendation; the owner has not ruled on it). **A is
done** (`trait`, bounds on functions, structs and enums, `Ordered` and `Number`, E0324;
see "Traits" in `docs/language.md`). **B is what remains.**

**A. Traits and bounds checked at the use.**

    trait Shape {
      def area(s: Self) -> Float;
      def scaled(s: Self, by: Float) -> Self;
    }
    def total<T: Shape>(xs: List<T>) -> Float { ... x.area() ... }
    def largest<T: Ordered>(xs: List<T>, least: T) -> T { ... }

- A trait lists functions of a type; `Self` stands for the type that has the trait.
- A type has a trait when it has each of those functions as a function of the type
  (`def Circle.area(c: Circle) -> Float`) with the same parameters, `inout` marks and
  result, and no effect the trait does not name. No `impl` declaration: having the
  functions is having the trait. For a function of a generic type (`def Box.area<T>(b:
  Box<T>)`), bind its parameters to the wanted types and compare, without making a copy.
- Built-in traits for the operators: `Ordered` (`<`, `<=`, `>`, `>=`: whole numbers,
  Float, String) and `Number` (`+ - * /`: Int, the fixed-width integers, Float).
- Bounds on the type parameters of functions, structs and enums; several with `+`.
- A use with a type that lacks the trait is an error at the call or at the written type,
  naming the function that is missing or differs. A new diagnostic code; add its row to
  the table in `docs/language.md`.
- Parser: the item `trait`, bounds in `<...>`, the formatter, `private trait`, the
  `Namer` (module names) and the `copy_*` helpers. No change in `ir.cpp`, `codegen.cpp`
  or `engine.cpp`: a trait leaves nothing in a checked program.

**B. The body is checked once, where it is written.** Make one copy of each pattern with
a stand-in type per type parameter and check it, without lowering it. A stand-in can be
copied, compared with `==`, printed and put in a collection, plus what its bounds say. A
type parameter without a bound then has no operators and no functions, so the generic
functions that use `<` or `+` on a `T` get a bound: in `src/stdlib.cpp` these are `sort`,
`sorted`, `is_sorted`, `lower_bound`, `binary_search`, `largest`, `smallest`; also the
programs of `docs/language.md` and several tests (each changed test is listed in the
pull request). Things to get right: a copy made for a stand-in, a struct or enum made
with a stand-in, and a `fn` lifted inside such a copy are never handed to `ir.cpp` or
`codegen.cpp`; a copy made for real types from inside a stand-in body is still a real
one; a parameter of type `Fn(...)` gets a stand-in function with that signature.

### 2. Functions kept in variables and fields

Today a function is not a value: a parameter of type `Fn(T) -> Bool` makes its function a
pattern, and a copy is made for each function handed in. That is the fast path and
stays. To add: `Fn(...) -> R` as the type of a variable, a field and an item of a list.

- A function value is a function plus the values it took from around it, copied when it
  is made. A `fn` that changes a `var` around it is lent that variable for one call only,
  so it cannot be kept (an error where it is stored).
- Effects are part of the type (`Fn(String) -> Unit with io`); a function with more
  effects than the type names does not fit.
- Interpreter: a value kind holding the function's index and the taken values, and an
  indirect call. Native: a small callable in `include/conforma/native.hpp` (a pointer to
  a function and a shared block of taken values; no locks).
- Handing a kept function to a pattern makes the copy of the pattern that calls through
  the value. Not in messages between actors at first; say so in the docs.

### 3. Release 0.2.0

When items 1 and 2 and the WebAssembly target are on `main`: the version pull request
described under "Releases". Check afterwards that the release exists and, since release
binaries are in, that the tarball is attached and works when unpacked.

### 4. After that

Smaller limits from the README list: patterns inside patterns in `match` (`Some(Circle(r))`)
and a condition on a case; private fields; nested modules and packages; a network
transport for actors; actor state that survives the process (the runtime has a snapshot
store and a write-ahead log that the language does not expose yet).

### 5. Moving the meaning engine onto Conforma

A separate project in `svr-net/meaning`; not started. Its state and rules are in that
repository's `CLAUDE.md` and `HANDOVER.md`. Start with a list of what the engine needs
from the language (reading and writing its binary program format in bounded memory,
actors on fused kernels without locks, the geometric-algebra kernels) against what
Conforma has, and turn each gap into a language item here before porting code there.

## The code in one page

    source -> lexer -> parser -> checker -+-> IR -> interpreter (actors)
                                          +-> typed C++20 -> the C++ compiler -> executable

- `src/parser.cpp`: parser and formatter, the `Namer` that gives module-private names
  (`name$<file index>`; `plain_name()` for display), `copy_*` helpers for the syntax tree.
- `src/typecheck.cpp`: the checker; makes the copies of patterns; fills types in.
- `src/ir.cpp`, `src/engine.cpp`: the IR and the interpreter. `src/codegen.cpp`,
  `include/conforma/native.hpp`: generated C++ and what it calls. A new construct is
  added to both back ends and compared by the `native` target.
- `src/stdlib.cpp`: the library, as Conforma text. `src/actor.cpp`: the actor runtime.
- Tests: `tests/test_*.cpp` (`TEST(group, name)`, `CHECK`, `CHECK_EQ`, `CHECK_MSG`,
  `CHECK_REJECTS(source, "E0311")`, `CHECK_ACCEPTS(source)`, `formatted(source)`; engine
  tests print through a `Sink`), `tests/cli.sh`, `tests/native.sh` with `tests/native/`
  (`name.conforma` and `name.expected`: standard output, standard error, a line `exit N`).
  Every ```conforma block in `docs/language.md` is run by the tests, and compared with
  the block after the word `prints` when there is one.
- The counts table in `README.md` ("Measured") is filled from the final logs of `test`
  and `native`.
