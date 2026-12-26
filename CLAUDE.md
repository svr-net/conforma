# Rules for working on Conforma

Read `HANDOVER.md` first: it says what the owner asked for, where the work stands and
what comes next. These are the rules that do not change.

## From the owner (verbatim)

- "Use docker build"
- "No mutex no locks. Only spin-wait and compare-exchange."
- "Conforma should address the issues the meaning engine facing now not to enforce them.
  The idea is to develop programming language to provide basis to build on it. Address
  Conforma limitations to become modern non-scrpting  programming language with native
  aot capabilities."
- "Open PR and merge it on green. Start making releases at some point."
- "Just to present the idea about what  Conforma would become like adaptive operating space
  for given grammar on one side and operating system on the other side with both firm
  defined rules of engagement, so Confirma provides the most optimum space for meaning
  programs." (A direction, not a task: a grammar is held as a space, `std:links` the first;
  the runtime meets the machine on the other side; and each side keeps to the border below.)
- "Can we make conforma more compact now that we know more about space it operates and fused
  kernels required. As well make pages more compact." (settled as: a compiled program is linked
  with the parts of the runtime it uses, and a space and a map keep the same in less memory; the
  website says the same in fewer words, a program beside what it prints, details left to the
  reference)
- "consolidate the menu / tabs better and use page spaces more intuitive / inteligent" (settled
  as: the website has one menu, at the side: its pages in five groups, the open page's sections
  under it; what a program prints stands beside it where both fit, else under it)

## What belongs in Conforma (agreed with the owner)

The border between Conforma and the programs written in it - the meaning engine
(svr-net/meaning) first among them - stays sharp.

- A change goes into Conforma only when a program that has nothing to do with meaning would
  use it, and it can be explained, shown and tested without mentioning meaning: a language
  feature, the runtime, a file format, or an operation on a space (its geometry, its index,
  how its entries meet, saving and loading it).
- Conforma knows nothing of what a program's entries stand for: no facts, kinds, relations
  ("is a", "located in"), sources or text. What follows from what the entries mean is the
  program's to work out, in Conforma.
- Its docs, tests and examples are its own programs, not meaning's.
- A need that comes from meaning is put in the pull request as the general need it is (to
  save a space where there is no file system), not as meaning's.

## Build and test

- Build and test only with `docker build` and the targets of the `Dockerfile`. No
  `docker run ... g++`, no compiler or CMake on the host. A binary exported by the `cli`
  target may be run on the host to try a program.
- While writing a change: build the `cli` target and try programs with it.
- Before pushing: the `test` target passes on the exact tree that is committed. The
  other targets (`native` among them) run on the pull request, on GitHub's machines, in
  parallel; nothing merges unless they are green. While writing a change, rebuild only what
  changed and run only the tests it touches (`test_conforma --filter=...`): the cloud
  machine has 4 processors, and a full `native` run there takes about ten minutes alone.
- The pull request runs all ten targets (`test`, `native`, `clang`, `sanitize`, `tsan`,
  `direct`, `dist`, `wasm`, `browser`, `gpu`) as twelve jobs: `native` and `wasm` in two parts
  each (`--build-arg CONFORMA_SHARD=i/2`). Nothing merges unless all are green there.
- CI keeps each job's layers in the registry cache `ghcr.io/svr-net/conforma-cache:<job>`
  (every stage, `mode=max`): a layer whose files have not changed is not made again. A
  stage copies only the files it reads; keep it that way when adding one.
- Each stage of the `Dockerfile` installs only what it uses (clang only for `clang`,
  Emscripten only for WebAssembly, Chromium's headless shell only for `browser`), and a
  tool is installed in a stage below the sources, so that a change to the sources does
  not install it again. Local builds keep docker's layer cache.
- Warnings are errors with g++ and clang++.

## Code

- No mutexes and no locks anywhere, in the runtime or in generated code.
- A feature comes with unit tests, a section in `docs/language.md` with a program that
  runs and its output after the word `prints`, a bullet under `## Unreleased` in
  `CHANGELOG.md`, and a program in `tests/native/` with its `.expected` file where it
  reaches the compiled back end. When it removes a limit, the list "What it is not yet"
  in `README.md` is edited too.
- Tests are never skipped, disabled or weakened. A test that locks in behaviour the
  language is moving away from is rewritten to test the new behaviour, and every such
  test is listed in the pull request with the reason.
- Comments say what the code is for, in plain words. Keep the style of the code around.

## Reporting and git

- Report only what was measured; say "not verified" for anything else.
- One pull request per finished item; merge commit; never push to `main`; no force push.
- No personal names, e-mail addresses or model names in code, comments, docs, commit
  messages or pull requests, apart from the attribution lines the session itself gives.
- Nothing about the owner or the project goes into a request to an outside service.

## Facts of the language that trip people up

- `if (cond) {` needs the parentheses. `match` is the conditional expression:
  `let x = match (n) { 0 => "none", _ => "some", };`.
- An untyped list of numbers is a `Vec` of Floats: write `let ns: List<Int> = [1, 2];`.
- `self` is a reserved word. `for i in a .. b` does not include `b`.
- A call that lends (`inout`) stands alone as a statement (E0320): `sort(inout ns);` or
  `ns.sort();`.
- Functions do not see top-level variables.
- A function with type parameters is made, and checked, once for each set of types it is
  used with.
- Library modules are Conforma text in `src/stdlib.cpp`, in the form `conforma fmt`
  prints; `conforma lib std:list` prints one.
