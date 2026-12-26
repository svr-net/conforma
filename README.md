# Conforma

Website: https://svr-net.github.io/conforma/ - the language explained page by page, with
every example run by the tests (`site/`, `tests/site.sh`), and every function explained on
one page (`site/reference.html`), which the tests hold to the language.

A statically typed, compiled programming language. Programs are checked before they
start, and `conforma build` turns one into a native executable ahead of time; the same
program also runs in an interpreter, and the two are held to the same output.

The language is built around what a data engine keeps running into:

| Problem | What the language does about it |
|---|---|
| shared state behind locks | no shared state: values are values, state lives in actors, and the runtime itself holds no mutex - compare-exchange and spin-wait only ([docs/concurrency.md](docs/concurrency.md)) |
| a document that does not fit in memory | files are streams read a piece at a time; the compiled scan of a 1 GiB file peaks at 4.4 MiB of memory ([measured](#measured)); a space with `memory: N` keeps about N MiB of its entries in memory and the rest in a file of its own, read back when needed ([docs](docs/language.md#a-space-larger-than-memory)) |
| errors that surface far from their cause | no exceptions and no null: `Option`, `Result`, `try`; a `Result` cannot be dropped without a look |
| untyped records passed as text | `struct` and `enum` with `match` that must cover every case; integers of a fixed width; bytes; arrays of a fixed length (`Array<Float, 32>`), held in place with nothing allocated in a compiled program; a struct or an enum is a map's key or a set's value as it is (`Map<Cell, Int>`, `Set<Edge>`), with no key made of text; `pack` and `unpack` store a record as bytes with no names and no text to parse |
| a large program in one heap of names | a module is a file that keeps what it marks `private`, offers the files it imports by name (`geo.shapes.area(c)`), and belongs to a package that names its version and the versions of the packages it needs (`conforma.package`, `import "geometry:shapes";`) |
| the same loops written again in every program | functions with type parameters, functions handed to functions, and a library written in Conforma itself (`import "std:list";`): sorting, searching, folding, splitting. All of it is settled before the program runs, into direct calls of typed functions. `par_collect(xs, f)` shares a loop out among the threads of a compiled program, with no lock, and gives the results in list order; `par_fold` folds in parts that give the same value on any number of threads, and `Atomic<Int>` counts across them |
| copies of large values | a function changes the caller's own value with `inout`; reads never copy the container |
| answers that differ from run to run | maps keep insertion order, a seed replays a run, and effects in a signature say whether a function is exact, approximate, random, or does I/O |
| speed | ahead-of-time compilation to native code: 18x to 270x the interpreter on eight programs of `bench/`, between 0.83x and 1.93x the time of the same program written by hand in C++ ([measured](#measured)) |
| code already written in C++ | an `extern` block declares C++ functions (`def root(x: Float) -> Float = "std::sqrt";`) and `conforma build` compiles and links the C++ files with the program; numbers, strings, bytes, lists and arrays cross as the C++ types the program already has, with no conversion, and a C++ exception is an error at the declaration ([docs](docs/language.md#calling-c)) |
| a program other languages cannot call | `export def` offers a function to C and JavaScript: `conforma build --lib` builds the program as a static library with a C header, or as a WebAssembly module whose loader gives each function as a JavaScript function; strings, bytes and lists of numbers cross as C pointers or typed arrays, and an error is a message with the line ([docs](docs/language.md#calling-conforma-from-c-and-javascript)) |

Three things are built in beyond that:

- **curved similarity spaces** - points on an elliptic or spherical manifold, a conformal
  scale field that stretches chosen regions, and an approximate nearest-neighbour index
  over them (EC-HNSW), with what a meaning engine builds on: concepts as caps whose radius
  is their scope (containment, overlap, gaps, exact), searches kept to a tag inside the
  beam, walks over the neighbour graph, batches on the program's threads, and spaces saved
  to a binary file that later saves append to and a later run loads;
- **virtual actors** - every entity and every declared actor has an identity that always
  exists, a mailbox handled one message at a time, lazy activation, passivation with
  snapshots, supervision, and state kept in files from one run to the next, every change
  logged before the message is acknowledged (`system { store: "state" }`);
- **quantum operations** - gates with OpenQASM 3 style modifiers, mid-circuit
  measurement, timing, noise, and swap-test kernels, run on built-in simulators.

The checker knows which of these a function touches. A function's signature says whether
its answer is exact, approximate (`approx_route`), a random draw (`quantum_stochastic`),
involves messages (`actor_io`), or the operating system - files, directories, a clock, the
environment, random bytes - (`io`); points of different spaces cannot be mixed; a measured
qubit cannot be used again until it is reset.

It is written in C++20 with no dependency beyond the standard library. The
specification the first prototype was built from is in
[docs/specification.md](docs/specification.md); where that text asks for mutexes,
condition variables and promises, the runtime has none.

## A compiled program

```
const CHUNK = 65536;

struct Scan {
  bytes: Int,
  lines: Int,
  hash: U64,
}

def scan(path: String) -> Result<Scan, String> with io {
  let f = try open(path);
  var s = Scan(0, 0, 0xcbf29ce484222325);
  while (true) {
    let chunk = try read(f, CHUNK);
    if (len(chunk) == 0) {
      break;
    }
    s.bytes += len(chunk);
    for b in chunk {
      if (b == 10) {
        s.lines += 1;
      }
      s.hash = (s.hash ^ u64(b)) * 0x100000001b3;
    }
  }
  try close(f);
  return Ok(s);
}

def main(args: List<String>) -> Result<Unit, String> with io {
  if (len(args) != 1) {
    return Err("usage: scan <file>");
  }
  let s = try scan(args[0]);
  print(s.bytes, s.lines, s.hash);
  return Ok();
}
```

```
conforma build bench/scan.conforma -o scan
./scan big.txt
```

This is [bench/scan.conforma](bench/scan.conforma): one pass over a file of any size in
the memory of one piece.

## A program with a space, an actor and a quantum kernel

```
space Notes {
  dim: 32,
  model: elliptic,
  embedding: hash,
  seed: 7,
}

actor Reader {
  state seen: Int = 0;

  on Look(title: String) -> Int {
    seen = seen + 1;
    return seen;
  }
}

for title in ["curved space", "actor mailbox", "qubit register", "conformal map"] {
  insert(Notes, title, embed(Notes, title));
}

let q = embed(Notes, "conformal maps");
let hits = nearest(Notes, q, 2);
for hit in hits {
  let kernel = q_swap_kernel(q, lookup(Notes, hit.name), Notes);
  print(hit.name, "- distance", round(hit.dist, 3), "- quantum kernel", round(kernel, 3));
}
print("looked", await Reader("me") ? Look(hits[0].name), "time(s)");
```

prints

```
conformal map - distance 0.427 - quantum kernel 0.828
curved space - distance 1.387 - quantum kernel 0.033
looked 1 time(s)
```

and `conforma explain` shows how the search went:

```
nearest in Notes: descend -> beam -> take   [approximate: the index may miss true neighbours; the distance is not a metric]
  descend layer 1: entry #4, exit #4, hops 1, distance evaluations 0, best 0.427073
  beam layer 0: entry #4, exit #4, hops 4, distance evaluations 3, best 0.427073
  result: conformal map 0.427073; curved space 1.38719;
```

This is [examples/tour.conforma](examples/tour.conforma). More in [examples/](examples/): semantic search with anchors and zoom, actor lifecycle
and supervision, gates and modifiers with teleportation, a quantum kernel re-ranking
search hits, noise, and effects - plus three programs the checker rejects.

## Install

A release carries a build for Linux x86_64 beside the source (releases 0.1.0 and 0.2.0
are the source alone; 0.2.1 is the first with the build): `conforma-<version>-linux-x86_64.tar.gz` and its checksum,
`conforma-<version>-linux-x86_64.tar.gz.sha256`. Download both from the page of the
release, then, in the directory they are in:

```
sha256sum -c conforma-<version>-linux-x86_64.tar.gz.sha256
tar -xzf conforma-<version>-linux-x86_64.tar.gz
export PATH="$PWD/conforma-<version>/bin:$PATH"
conforma --version
```

The tree is used from wherever it is unpacked, and a link to `bin/conforma` from a
directory of the `PATH` does as well: `conforma build` finds its headers (`include/`) and
its library (`lib/libconforma.a`) from the place of the binary itself.

- `bin/conforma` is linked statically: it asks for no library of the system it runs on,
  the C++ library included.
- `conforma build` alone needs more, because it hands generated C++ to the compiler of the
  machine: a C++20 compiler there, called as `c++` (or `$CXX`, or `--cxx COMPILER`), and C
  and C++ libraries that have what the library in the tarball was built against - g++
  13.3.0 and glibc 2.39, on Ubuntu 24.04.

`docker build --target dist` makes the tarball, then uses it in an image that did not
build it, unpacked in a directory the build never knew. What that showed:

| System | As the image comes, with no compiler | With the g++ of that system added |
|---|---|---|
| Debian 13, glibc 2.41 | the checksum holds; `--version`, and `run`, `check` and `fmt --check` on every example, are as expected | g++ 14.2.0: `conforma build` compiles every example, and each program prints what is expected |
| Debian 12, glibc 2.36 (tried once by hand, with `--build-arg DIST_CHECK_IMAGE=`) | the same | g++ 12.2.0: `conforma build` fails at the link. The library asks for `__isoc23_strtoull` and for `std::string::_M_replace_cold`, which the C and C++ libraries of that system do not have |

Not verified: other distributions, clang++ as the compiler of `conforma build`, a C
library other than glibc. There is no build for other processors or other operating
systems.

## Build and test

Everything is built and tested through the Dockerfile:

```
docker build --target test     -o out .   # g++, warnings are errors: the test suite (one process for each
                                          #   processor, tests/run_tests.sh), then the binary on every example
docker build --target clang    -o out .   # the same suite with clang++
docker build --target sanitize -o out .   # AddressSanitizer + UndefinedBehaviorSanitizer
docker build --target tsan     -o out .   # ThreadSanitizer
docker build --target gpu      -o out .   # built with the Vulkan level of `gpu` (-DCONFORMA_GPU=ON) and run on
                                          #   Mesa's lavapipe (Vulkan in software): every test, the levels timed
docker build --target bench    -o out .   # recall, hops, latency; simulator speed
docker build --target cli      -o out .   # out/conforma
docker build --target direct   -o out .   # the plain g++ command below
docker build --target native   -o out .   # every example, every program of the reference and of tests/native/:
                                          #   compiled ahead of time and compared with the interpreter
                                          #   (--build-arg CONFORMA_SHARD=1/2 takes part 1 of 2; so does wasm)
docker build --target native-bench -o out .  # bench/: interpreter, compiled, hand-written C++ - time and peak memory
docker build --target dist     -o out .   # the release build: the tarball for Linux x86_64 and its .sha256, made,
                                          #   then unpacked and used on another system (see Install)
docker build --target wasm     -o out .   # the programs of `native`, compiled to WebAssembly (Emscripten) and run
                                          #   by Node.js, compared with the interpreter
docker build --target browser  -o out .   # the WebAssembly libraries of tests/native/exported/, called from a page
                                          #   in Chromium's headless shell
docker build --target coverage -o out .   # the lines, functions and branches of src/ and include/ that the unit
                                          #   tests, tests/cli.sh, tests/site.sh and tests/native.sh run (gcovr)
```

Each target writes what it ran into `out/` (`test.txt`, `cli.txt`, `bench.txt`,
`native.txt`, `native_bench.txt`, `dist.txt`). A stage copies only the files it reads, so
docker makes a layer again only when they change: `native`, `wasm` and `browser` compile
the command and the library alone, without the unit tests. CI runs ten of the targets as
twelve jobs on every pull request (`native` and `wasm` in two parts each), and `coverage` after
a push to `main`, and keeps every job's layers in a
registry cache, `ghcr.io/svr-net/conforma-cache`, which pull requests and `main` share. Without CMake the compiler alone is enough:

```
g++ -std=c++20 -O2 -ffp-contract=off -Wall -Wextra -Wpedantic -Iinclude -Isrc src/*.cpp -o conforma -pthread
```

CMake build types: `Debug`, `Release`, `ASan`, `UBSan`, `ASanUBSan`, `TSan`, `Coverage`;
`-DCONFORMA_CXX_STANDARD=23` selects C++23.

Test coverage: `docker build --target coverage -o out .` builds the library, the command
and the unit tests with the build type `Coverage` (`-O0 --coverage`) and runs on them what
`test` and `native` run: the unit tests, `tests/cli.sh`, `tests/site.sh` and
`tests/native.sh`, whose programs are compiled with `--coverage` too (`tests/coverage_cxx.sh`), so that what they run
of `native.hpp` and of the library counts. gcovr then counts the lines, the functions and
the branches of `src/` and `include/` that ran: `out/summary.txt` has the totals,
`out/files.txt` each file, `out/missing.txt` the lines and functions no run reached,
`out/exclusions.txt` what is left out and why, `out/lines.txt` gcovr's own table. A line
that holds no code is not counted (`--exclude-noncode-lines`); a line that cannot run in
docker (a real GPU or QPU device) is marked in the source with `GCOVR_EXCL_LINE`, or
`GCOVR_EXCL_START` ... `GCOVR_EXCL_STOP`, and the reason in the same comment. Branches are
counted without the edges an exception takes, and are measured, not held to a floor. The CI
job `coverage` (after a push to `main`, not on pull requests) fails when the lines or the functions covered, in percent, fall below
`tests/coverage-floor.txt` (`tests/coverage_floor.sh`): the floor is what was last measured,
rounded down to a tenth, and is raised as tests are added, up to 100. The target took 37
minutes on 4 processors that other builds shared (the unit tests, the longest run, 31; the
other runs beside them); `--build-arg CONFORMA_TIMEOUT=<seconds>` sets how long one program
may run there (3600 s by default).

Every pull request runs `test`, `native`, `clang`, `sanitize`, `tsan`, `direct`, `dist`
and `wasm` as its checks (`.github/workflows/ci.yml`). A version is released when its
number changes on `main` and those checks pass: the tag `v<version>` and a release whose
notes are that version's section of [CHANGELOG.md](CHANGELOG.md), and which carries the
tarball and the checksum that `dist` made in the same run (`.github/release.sh`). The
release is made as a draft, given the two files and then published, because a published
release of this repository takes no more files.

## The command line

```
conforma run <file> [--seed N] [--threads N|all] [--store DIR] [--] [arguments]
                                                run a program in the interpreter; --store DIR keeps
                                                the state of its actors in DIR (as `system { store }`)
conforma build <file> [-o program]              compile ahead of time to a native executable
conforma build --target wasm <file> [-o program]
                                                compile to WebAssembly (needs Emscripten): program.wasm and
                                                program.js, run by `node program.js [arguments]`
conforma emit-cpp <file> [-o out.cpp]           the C++ translation unit `build` compiles
conforma check <file> [--json]                  report problems; nothing runs
conforma fmt <file> [--write | --check]         the canonical form
conforma explain <file> [--ir] [--json]         run and print the trace
conforma export-qasm <file> [-o out.qasm]       run and write the executed circuit as OpenQASM 3
conforma repl [--seed N]                        one statement or declaration at a time
conforma lib [module]                           the modules of the library, or the source of one
conforma bench [--n N] [--dim D] [--queries Q] [--k K] [--seed N]
```

## How it is built

```
source -> lexer -> parser -> checker -+-> high-level IR -> route plans + scheduled quantum blocks -> interpreter
files     (syntax tree)      (types, spaces, effects,  |                                              (actors)
                              qubits, messages)        +-> typed C++20 -> the system's C++ compiler -> native executable
                                                           (conforma build)                           + runtime library
```

`conforma build` does not emit machine code itself: it writes one C++ translation unit
with static types and hands it to the C++ compiler at `-O2` (with `-ffp-contract=off`, so
each step of a Float rounds as in the interpreter). The executable carries
the parts of the runtime the program uses and the source lines a run-time error can point at.

| Part | Files |
|---|---|
| manifold math, conformal field, EC-HNSW index (with tags, caps, the graph walk and batches) | `include/conforma/geometry.hpp`, `src/geometry.cpp` |
| the file of a saved space (records with CRC-32, appended to) | `include/conforma/space_file.hpp`, `src/space_file.cpp` |
| virtual actor runtime | `include/conforma/actor.hpp`, `src/actor.cpp` |
| simulators, gates and modifiers, timing, noise, kernels, OpenQASM 3 export | `include/conforma/quantum.hpp`, `src/quantum.cpp` |
| lexer, parser and formatter, checker | `include/conforma/ast.hpp`, `src/lexer.cpp`, `src/parser.cpp`, `src/typecheck.cpp` |
| intermediate form: route plans, quantum blocks, the schedule | `src/ir.hpp`, `src/ir.cpp` |
| interpreter and the engine's actors | `include/conforma/engine.hpp`, `src/engine.cpp` |
| ahead-of-time compiler: C++ generation and what generated code calls | `src/codegen.hpp`, `src/codegen.cpp`, `include/conforma/native.hpp` |
| typed binary records (`pack`, `unpack`) | `src/pack.hpp`, `src/pack.cpp` |
| the library, written in Conforma: `std:list`, `std:text`, `std:map`, `std:set`, `std:num`, `std:time`, `std:hash`, `std:sign`, `std:deflate`, `std:json` | `src/stdlib.cpp` |
| fused math kernels: the description every backend reads (C), the CPU loops, the registry of backends and the chains `gpu` and `qpu` | `include/conforma/math.h`, `include/conforma/math.hpp`, `src/math.cpp` |
| the levels of the chains: the GPU simulated on the CPU, the engine's Vulkan GPU and its compute shader (`-DCONFORMA_GPU=ON`), the QPU's circuit simulated on a level of `gpu` | `src/math_levels.hpp`, `src/math_gpu.cpp`, `src/math_vulkan.cpp`, `src/math_gpu.comp`, `src/math_qpu.cpp` |
| elliptic conformal geometric algebra on the kernels (`ga_` built-ins) | `include/conforma/ecga.hpp`, `src/ecga.cpp`; objects, relations, maps, grades, inverses, exp and log in `include/conforma/ecga_ops.hpp`, `src/ecga_ops.cpp` |
| the planner that makes one kernel of an expression on vectors (interpreter and C++ back end) | `src/fuse.hpp` |
| spin-wait, the signal threads spin on | `include/conforma/common.hpp`, `src/common.cpp` |
| the pool of threads that runs a loop shared out (`par_collect`, `par_fold`, `par_for`) | `include/conforma/kernel.hpp`, `src/kernel.cpp` |
| plugins (metrics, embeddings, quantum backends) and the C ABI | `include/conforma/interop.hpp`, `src/interop.cpp` |
| command line | `src/main.cpp` |

At run time a space is two actors - `SpaceCoordinator` (the field and the names) and
`LayerRouter` (the index) - each entity is an `Entity` actor, searches are run by a
`Query` actor, and all quantum instructions go to one `QuantumExecutor`. No state is
shared between actors; see [docs/concurrency.md](docs/concurrency.md).

## Documentation

- [docs/language.md](docs/language.md) - the language reference; the programs on that
  page are run by the test suite, in the interpreter and compiled.
- [docs/concurrency.md](docs/concurrency.md) - who owns what, the two ways to run, how
  the runtime works without locks, waiting inside a handler.
- [docs/tradeoffs.md](docs/tradeoffs.md) - why the conformal distance is not a metric,
  what the index can miss, what is random.

## Measured

On the machine this was developed on, through the Docker targets above (one run; times
move by some per cent from run to run):

| What | Result |
|---|---|
| test suite, g++ / clang++ / ASan+UBSan / TSan | 351 of 351 tests pass in each of the four builds (0.3.1); 357 of 357 with g++ after the math backends `gpu` and `qpu` (the other three builds not yet run on them) |
| command-line checks (`tests/cli.sh`) | 86 of 86 pass |
| compiled programs against the interpreter (`tests/native.sh`) | 136 programs: the same standard output, standard error and exit status |
| the same programs compiled to WebAssembly (`docker build --target wasm`) | 133 programs under Node.js 18.19.1, built with Emscripten 3.1.6: the same standard output, standard error and exit status; two left out, `tests/native/par_collect.conforma` and `tests/native/vectors_threads.conforma`, which set `threads: 4` (a WebAssembly program has no pool of threads) |
| a WebAssembly library in a browser (`docker build --target browser`) | `tests/native/exported/exported.conforma`, built with `--target wasm --lib` and called from a page in Chromium 156 (the headless shell of Debian 13): the page shows the lines of `exported.expected`, as the C program and Node.js print them |
| math backends `gpu` and `qpu` (`docker build --target gpu`, Mesa's lavapipe) | the Vulkan level and the GPU simulated on the CPU give the CPU's digits bit for bit on 25 kernels; the simulated QPU's levels give the same digits as each other, the CPU's for `norm` and `distances`, at most 2.3 x 2^-52 of the product of the lengths away for `dot`, `matvec`, `dots`; a dot of 2^20 items takes 0.83 ms on `cpu`, 5.2 ms on the GPU simulated on the CPU, 21.9 ms on lavapipe (a software device on the same CPU) |
| `par_fold` compiled, the sum of the squares of 0 .. 10^8 over `range(0, n)` (4 cores, shared) | 44.0 ms on one thread, 18.6 ms on four, the plain loop `for i in 0 .. n` 36.1 ms, best of three, the same value; peak resident memory 6.8 MiB, against 1,031 MiB when the list `range(0, n)` is made and folded |
| `par_collect` compiled, one thread against four (4 cores) | the Collatz steps of 1 to 3,000,000: 876 ms with `threads: 1`, 254 ms with `threads: 4` (3.4x), best of three, the same output |
| `read_links` of `std:links` compiled: 100 KB of web text (20,243 words) by the Link Grammar project's English dictionary (4 cores, shared) | 2.3 to 3.7 s on one thread, 0.93 to 1.06 s on four, three runs each, the same linkages; loading the compiled dictionary takes 0.6 to 0.9 s before that |
| release build (`docker build --target dist`) | the tarball unpacked on Debian 13: 35 of 35 checks with no compiler there; 7 of 7 examples built with its g++ 14.2.0 print what is expected; 29 of 29 checks of the release script |

`docker build --target native-bench`: each program of `bench/` run by the interpreter, as
a compiled executable, and as the same program written by hand in C++ (`g++ -O2`). Best
of three runs, wall-clock time of the whole process; peak resident memory.

| Program | Interpreter | Compiled | Hand-written C++ | Compiled against interpreter | Compiled against hand-written | Peak memory: interpreter / compiled / hand-written |
|---|---|---|---|---|---|---|
| `fib` - recursion, fib(35) | 9,882 ms | 35 ms | 17 ms | 282x | 2.06x | 6.3 / 4.3 / 1.6 MiB |
| `loops` - arithmetic in nested loops | 7,572 ms | 160 ms | 156 ms | 47x | 1.03x | 6.7 / 4.4 / 2.0 MiB |
| `lists` - 300,000 items appended, changed, summed | 1,154 ms | 10 ms | 8 ms | 115x | 1.25x | 116.1 / 8.0 / 7.1 MiB |
| `maps` - 400,000 inserts, 800,000 lookups, erases, a word count | 1,474 ms | 101 ms | 116 ms | 15x | 0.87x | 278.0 / 14.6 / 24.5 MiB |
| `records` - 400,000 enum values matched ten times, struct fields changed in place | 6,999 ms | 32 ms | 29 ms | 219x | 1.10x | 639.6 / 20.0 / 19.1 MiB |
| `inout` - a list of 100,000 changed through `inout`, 5,000 calls | 58 ms | 2 ms | 2 ms | 29x | 1.00x | 43.0 / 5.1 / 4.2 MiB |
| `byvalue` - the same work without `inout`: a new list each call | 14,831 ms | 121 ms | 109 ms | 123x | 1.11x | 55.3 / 5.9 / 5.2 MiB |
| `scan` - a 32 MiB file read 64 KiB at a time: bytes, lines, FNV-1a | 8,468 ms | 60 ms | 55 ms | 141x | 1.09x | 6.9 / 4.5 / 3.7 MiB |
| `vectors` - a map of four operations and a dot over a million items, 100 times (fused kernels) | 1,284 ms | 384 ms | 254 ms | 3.3x | 1.51x | 52.2 / 34.6 / 26.2 MiB |
| `hello` - start and stop | 2 ms | 1 ms | 1 ms | - | - | 6.1 / 4.3 / 1.5 MiB |

`vectors` before the fused kernels (the tree of `88779fc`, the same machine, the same
program): 2,538 ms interpreted and 4,778 ms compiled, 82.0 / 88.7 MiB. The compiled program
made a list for each operation, through the boxed operators of the runtime.

The compiled `scan` on files of growing size - the memory does not grow with the file:

| File | Time | Peak memory |
|---|---|---|
| 32 MiB | 56 ms | 4.4 MiB |
| 256 MiB | 431 ms | 4.4 MiB |
| 1 GiB | 1,645 ms | 4.4 MiB |

`docker build --target bench`:

| What | Result |
|---|---|
| EC-HNSW, 20,000 points, 32 dimensions, k = 10, elliptic | recall@10 0.9324; 330.1 us per query against 2,272 us for the exact scan; 71.84 node expansions per query |
| the same, spherical | recall@10 0.9624; 349.6 us per query against 2,377 us; 71.28 node expansions per query |
| search through the language and the actors, 3,000 points, 200 queries | recall@10 of 1 |
| statevector simulator, 8 / 12 / 16 / 20 qubits | 587,015 / 46,750 / 3,518 / 193 gates per second |
| density-matrix simulator, 4 / 6 / 8 / 10 qubits | 390,027 / 26,616 / 2,009 / 102 gates per second |
| swap-test kernel, vectors of dimension 8 / 32 / 128 | 29.9 / 483.8 / 14,375.1 us each; value equal to cos^2 to six digits |

Not measured: the throughput of the actor runtime before and after it lost its locks.

## What it is not yet

- Router channels by grade (`channels: grade`) find what a new entry meets by testing the
  round objects' own coordinates (inner products on the kernels), not through the meet and
  outer products of the geometric algebra. A new circle looks at every point, and a new
  sphere that no sphere holds at every entry no sphere holds; the rest walks the links.
  Pairs and circles are made from points only: no tangent objects, no flat points, and no
  entry made where two objects meet (the circle where two spheres cross). A pair or a circle
  stays where it was made when its points move. `insert_all` makes points only. `nearest`
  routes through the points' channel; `nearest_grade` searches the others.
- The compiler goes through C++: `conforma build` needs a C++20 compiler on the machine
  that builds (Emscripten's for `--target wasm`). It does not emit machine code or
  WebAssembly itself. A WebAssembly program runs on one thread and under Node.js: a pool
  of threads (`threads: N`) is refused. A WebAssembly library (`--lib`) loads in Node.js
  and in a page (`docker build --target browser` calls one in Chromium); its files are in
  memory (no OPFS yet), its calls block the page (but where its kernels run on the browser's
  WebGPU: then each call gives a Promise, through JSPI), and in a worker it has not been run.
- A program calls C++ (`extern`), and C and JavaScript call the functions it exports
  (`export def`), one call at a time; only numbers, Bool, String, Bytes, Vec, and lists
  (and, to C++, arrays) of them cross. The interpreter has no
  C++ to call: such a program runs compiled (`conforma run` builds it first).
- Loops are shared out among threads by `par_collect`, `par_fold` and `par_for`
  (`import "std:list";`), over a list or over a range (`range(a, b)` there makes no list),
  and only in a compiled program with `threads` above 1; the interpreter runs them in
  order, on one thread. The atomics are `Atomic<Int>` and `Atomic<U64>`, every operation
  sequentially consistent; no narrower width, and an actor does not keep one in its state.
- A type parameter asks for traits (`def total<T: Shape>(...)`, `<T: Ordered>`): the
  body is checked once, where it is written, against what they ask for, and a use with a
  type that lacks one is an error at the call. A value is not kept "as a `Shape`" (no
  dispatch at run time). Functions take type parameters
  (`def largest<T>(xs: List<T>, least: T) -> T`), and so do structs and enums
  (`struct Pair<A, B>`, `enum Tree<T>`); a type has functions of its own
  (`def Tally.note(...)`, called `t.note("a")`); a function is handed to a function
  (`readings.keep(fn(r) => r.level < floor)`, a parameter of type `Fn(T) -> Bool`). All
  of it is settled before the program runs - the checker makes one ordinary function,
  struct or enum per set of types and functions used - so nothing is dispatched or boxed
  at run time.
  A function is also a value (`let f: Fn(Int) -> Int = double;`, a field of type
  `Fn(Event) with io`, a `fn` given back by a function): that is a call through a
  pointer, with a copy of the variables the `fn` reads. A kept function does not travel
  in a message, is not actor state, is not packed and is not compared; a `fn` that
  changes a `var` around it is lent that variable for one call and is not kept.
- A module is a file. Its declarations join the program's names, or - imported by name,
  `import "shapes.conforma" as shapes;` - are reached as `shapes.area(c)`; a `private`
  declaration is known in its own file only, and so is a `private` field of a struct.
  A file offers the files it imports by name (`geo.shapes.area(c)`), unless it imports
  them with `private import`. A package is a directory with a `conforma.package` (its
  name, its version, the versions of the packages it needs). The packages a program needs
  are directories `packages/NAME` beside its manifest: nothing fetches them from a
  network, and a program holds one version of each. The library is twelve modules:
  lists, strings, maps, sets, numbers, time (UTC only: no time zones and no leap seconds),
  hashes (FNV-1a, CRC-32, SHA-1, SHA-256, SHA-512 and their HMACs), signatures (Ed25519),
  compression (DEFLATE, zlib, gzip), JSON, and text read by a grammar learned from a treebank
  or by a link grammar; there is no module yet for the network. A map
  keeps its keys in the order they were first set, and so does a set. `ParMap` and
  `ParSet` keep theirs in the order of the keys, and in more orders - by a part of each
  value, or by a point in a Z order with box queries - shared by threads without a lock;
  their indexes are made before the first value goes in (at most 7), and an actor does not
  keep one in its state.
- Numbers are `Int`, `Float` (an IEEE 754 double, also named `F64`), `F32` (a 32-bit
  float, C++'s `float` in a compiled program) and integers of a fixed width from 8 to 128
  bits (`I128` and `U128` are the compiler's `__int128`). The bits of a Float or an
  integer (`float_bits`, `count_ones`, `rotate_left`, ...), `frexp` and `ldexp`, and text
  with the precision asked for (`str(x, 17)`, `fixed(x, 2)`, `parse_float`) are built in.
- `match` takes enums, `Option`, `Result`, whole numbers, strings and Bools, as a
  statement or as an expression; a case may look inside the values a variant holds
  (`Some(Circle(r))`), take one of several values at a place there (`Some(1 | 2)`), name
  values in each of its ways (`Circle(r) | Ring(_, r)`) and have a condition
  (`Circle(r) if r > 2.0`). A case takes a value in at most 256 ways.
- One process. Actors are addressed by identity, but there is no network transport and
  no cluster.
- Actor state outlasts the process only when the program names a store
  (`system { store: "dir" }` or `--store DIR`). Its log keeps every acknowledged change
  through a kill, but finding what a message changed packs the actor's whole state, and a
  changed field is logged whole (a map that gained one entry is written again). One
  process at a time uses a store, and a WebAssembly program keeps no log (its state is
  written when an actor is passivated and when the program ends).
- The simulators are the only quantum backends. `export-qasm` writes the instructions
  that ran, with the branches that were taken - not the program with its `if`s.
- A `defcal` sets a gate's duration and noise; pulses are not simulated.
- `-DCONFORMA_SIMD=ON` (the library built with `-mavx2`) and the CMake option
  `-DCONFORMA_WASM=ON` of the library exist as build options and have not been verified.
  (`--target wasm` does not use that option: its runtime is built by the two commands of
  the `wasm` docker target.)
- Math backends `gpu` and `qpu`: the Vulkan level has run only on Mesa's lavapipe, a Vulkan
  device in software on the CPU (`docker build --target gpu`); no hardware GPU, and no real
  QPU, is in the docker stages, so the digits of a hardware device are not verified. The QPU
  is a simulation of its circuit (a state vector), run on the levels of `gpu`.
- Not measured: recall after large changes to the field, message overhead per search,
  fairness of the pool under load.
