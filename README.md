# Conforma

A prototype of a programming language in which three things are built in:

- **curved similarity spaces** - points on an elliptic or spherical manifold, a conformal
  scale field that stretches chosen regions, and an approximate nearest-neighbour index
  over them (EC-HNSW);
- **virtual actors** - every entity and every declared actor has an identity that always
  exists, a mailbox handled one message at a time, lazy activation, passivation with
  snapshots, and supervision;
- **quantum operations** - gates with OpenQASM 3 style modifiers, mid-circuit
  measurement, timing, noise, and swap-test kernels, run on built-in simulators.

The checker knows which of these a function touches. A function's signature says whether
its answer is exact, approximate (`approx_route`), a random draw (`quantum_stochastic`)
or involves messages (`actor_io`); points of different spaces cannot be mixed; a
measured qubit cannot be used again until it is reset.

It is written in C++20 with no dependency beyond the standard library. The
specification it was built from is in [docs/specification.md](docs/specification.md).

## A program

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

## Build and test

Everything is built and tested through the Dockerfile:

```
docker build --target test     -o out .   # g++, warnings are errors: the test suite, then the binary on every example
docker build --target clang    -o out .   # the same suite with clang++
docker build --target sanitize -o out .   # AddressSanitizer + UndefinedBehaviorSanitizer
docker build --target tsan     -o out .   # ThreadSanitizer
docker build --target bench    -o out .   # recall, hops, latency; simulator speed
docker build --target cli      -o out .   # out/conforma
docker build --target direct   -o out .   # the plain g++ command below
```

Each target writes what it ran into `out/` (`test.txt`, `cli.txt`, `bench.txt`). Without
CMake the compiler alone is enough:

```
g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -Iinclude -Isrc src/*.cpp -o conforma -pthread
```

CMake build types: `Debug`, `Release`, `ASan`, `UBSan`, `ASanUBSan`, `TSan`;
`-DCONFORMA_CXX_STANDARD=23` selects C++23.

## The command line

```
conforma run <file> [--seed N] [--threads N]    run a program
conforma check <file> [--json]                  report problems; nothing runs
conforma fmt <file> [--write | --check]         the canonical form
conforma explain <file> [--ir] [--json]         run and print the trace
conforma export-qasm <file> [-o out.qasm]       run and write the executed circuit as OpenQASM 3
conforma repl [--seed N]                        one statement or declaration at a time
conforma bench [--n N] [--dim D] [--queries Q] [--k K] [--seed N]
```

## How it is built

```
source -> lexer -> parser -> checker -> high-level IR -> route plans + scheduled quantum blocks -> engine
          (syntax tree)      (types, spaces, effects,                                              (actors)
                              qubits, messages)
```

| Part | Files |
|---|---|
| manifold math, conformal field, EC-HNSW index | `include/conforma/geometry.hpp`, `src/geometry.cpp` |
| virtual actor runtime | `include/conforma/actor.hpp`, `src/actor.cpp` |
| simulators, gates and modifiers, timing, noise, kernels, OpenQASM 3 export | `include/conforma/quantum.hpp`, `src/quantum.cpp` |
| lexer, parser and formatter, checker | `include/conforma/ast.hpp`, `src/lexer.cpp`, `src/parser.cpp`, `src/typecheck.cpp` |
| intermediate form: route plans, quantum blocks, the schedule | `src/ir.hpp`, `src/ir.cpp` |
| interpreter and the engine's actors | `include/conforma/engine.hpp`, `src/engine.cpp` |
| plugins (metrics, embeddings, quantum backends) and the C ABI | `include/conforma/interop.hpp`, `src/interop.cpp` |
| command line | `src/main.cpp` |

At run time a space is two actors - `SpaceCoordinator` (the field and the names) and
`LayerRouter` (the index) - each entity is an `Entity` actor, searches are run by a
`Query` actor, and all quantum instructions go to one `QuantumExecutor`. No state is
shared between actors; see [docs/concurrency.md](docs/concurrency.md).

## Documentation

- [docs/language.md](docs/language.md) - the language reference; the programs on that
  page are run by the test suite.
- [docs/concurrency.md](docs/concurrency.md) - who owns what, the two ways to run, what
  takes a lock, waiting inside a handler.
- [docs/tradeoffs.md](docs/tradeoffs.md) - why the conformal distance is not a metric,
  what the index can miss, what is random.

## Measured

On the machine this was developed on, through the Docker targets above:

| What | Result |
|---|---|
| test suite, g++ / clang++ / ASan+UBSan / TSan | 164 of 164 tests pass in each of the four builds |
| command-line checks (`tests/cli.sh`) | 26 of 26 pass |
| EC-HNSW, 20,000 points, 32 dimensions, k = 10, elliptic | recall@10 0.9324; 329.4 us per query against 2,289 us for the exact scan; 71.84 node expansions per query |
| the same, spherical | recall@10 0.9624; 354.5 us per query against 2,510 us; 71.28 node expansions per query |
| search through the language and the actors, 3,000 points, 200 queries | recall@10 of 1 |
| statevector simulator, 8 qubits | 821,663 gates per second |
| statevector simulator, 12 qubits | 60,982 gates per second |
| statevector simulator, 16 qubits | 3,838 gates per second |
| statevector simulator, 20 qubits | 211 gates per second |
| density-matrix simulator, 4 qubits | 595,016 gates per second |
| density-matrix simulator, 6 qubits | 41,831 gates per second |
| density-matrix simulator, 8 qubits | 2,517 gates per second |
| density-matrix simulator, 10 qubits | 100 gates per second |
| swap-test kernel, vectors of dimension 8 | 31.0 us each; value 0.808838 against cos^2 0.808838 |
| swap-test kernel, vectors of dimension 32 | 622.9 us each; value 0.060177 against cos^2 0.060177 |
| swap-test kernel, vectors of dimension 128 | 20,846.5 us each; value 0.000485 against cos^2 0.000485 |

## What this prototype is not

- One process. Actors are addressed by identity, but there is no network transport and
  no cluster.
- Programs do not keep state between runs: snapshots live in memory. (The runtime has a
  file snapshot store and a write-ahead log with replay, both tested, but the language
  does not expose them.)
- The simulators are the only quantum backends. `export-qasm` writes the instructions
  that ran, with the branches that were taken - not the program with its `if`s.
- A `defcal` sets a gate's duration and noise; pulses are not simulated.
- The AVX2 kernel (`-DCONFORMA_SIMD=ON`) and the WebAssembly flags (`-DCONFORMA_WASM=ON`)
  exist as build options and have not been verified.
- Not measured: recall after large changes to the field, message overhead per search,
  fairness of the pool under load.
