# Handover: how to continue the work on Conforma

Written on 2026-12-18 for whoever continues this work in a new session. It says what the
owner asked for, the rules of the work, where the work stands, and what comes next, in
order. `CLAUDE.md` holds the rules that do not change; this file holds the state.

Last edited on 2026-12-19, at release 0.7.0 (pull request 47); the owner's corrections after 0.6.0 (a parallel multidirectional map and set; no `.synprog`, Conforma's own binary format) stand.
Work that is not on `main` is listed under "Work that is not on `main`".

**Keep this file current.** Every pull request that finishes an item updates the sections
"Where the work stands" and "What comes next" in the same pull request.

## In one minute

1. Read `CLAUDE.md`, `README.md` (its last section, "What it is not yet", is the list of
   limits) and `docs/language.md`.
2. Run `git log --oneline -8 origin/main` and read `CHANGELOG.md` under `## Unreleased`
   and the latest version: that is what is really done. Trust it over the lists below if
   they disagree.
3. Look for unfinished work before you start anything: "Work that is not on `main`"
   below says where it is and how to tell whether it still exists.
4. Take the first item of "What comes next" that is not on `main`.
5. Build and test only with `docker build`. Before pushing, the `test` and `native`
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
  with the check policy in `CLAUDE.md`: two targets locally before a push, all of them on the
  pull request.
- "Any math goes to optimised fused kernels with Injectable CPU, GPU and QPU backends";
  "Optimise fused kernels by using vector enroll and matrix tailing and make fuused kernels
  shearable across backends" (pull request 38).
- "When QPU backend is not available fallback on GPU simulated QPU and further if GPU
  backend is not available fallback to CPU simulated GPU" (pull request 40).
- "Extend test coverage to 100%" (started, then paused by the next instruction; given
  again, twice, after release 0.7.0 and resumed: see "Work that is not on `main`").
- "btw I presume we have elliptic conformal geometric algebra math in the fused kernels as
  well"; "Did I instruct you that all math goes to fused kernel? Can we accelerate work
  please!" (pull request 41).
- "After release focus solely hot to utilise full functionality of ecga with all grades and
  conformal mappings on multiple dimensions in order to have the best accurate and
  performing programmatic language code." Then: "I meant hnsw functionality surrounded and
  supported with all extra features should make this programmatic language universal basis
  for writing meaning extraction and reasoning performing engines." And: "Yes the conforma
  programmatic language will be back bone to svr-net/meaning and svr-net/synaptic engines.
  First complete svr-net/conforma development so we can continue with the rest." - read
  together as: Conforma is the backbone of the owner's engines `svr-net/meaning` and
  `svr-net/synaptic`, and Conforma is completed first. After release 0.5.0 that means,
  first, the spaces' EC-HNSW index with everything a meaning-extraction and reasoning engine
  builds on (persistence that just loads and runs, filtered search, concept spheres as
  entries with containment and overlap, graph walks, batches without locks), supported by
  the elliptic conformal geometric algebra in full (every grade and involution, inverses,
  exp and log, conformal objects and their relations, every conformal map, in every
  dimension the kernels allow, as fast and as accurate as the kernels can be made); then the
  rest of "What comes next".
- After release 0.6.0, on the plan: "COTRECTIONS: It will be parallel multidirectional map
  and set. No more .synprog as Conforma has it's own binary format." - read as: (1) the
  container item is not a map and a set ordered by their keys but a parallel
  multidirectional map and set: shared by the threads of a parallel loop and by actors
  without a lock (compare-exchange only, readers never wait), and reached from every side:
  by key and by value, by any field of a struct kept in it (more than one index on one
  collection), walked either way in each index (ascending and descending, ranges between
  two keys), and by keys of several coordinates (a range box on any of them); (2) the
  meaning engine does not keep `.synprog`: what it stores is written in Conforma's own
  binary format (`pack` / `unpack` records, the CRC-32 record files of spaces and actor
  stores), so writing `.synprog` from Conforma is dropped from the list. The owner gave
  the meaning engine's own rule as "Meaning is not only one ordered direction it is
  multivectorised multidirectional multidimensional", which this reading follows.
- After release 0.8.0, on the multidirectional walks of ParMap and the EC-HNSW index: "The
  multidirectional walks could start from anywhere into either direction. I have imagined
  conforma ec-hnsw to go further and provide multilevel grade level "skip list like" router
  channels." Asked what a grade level is and what a walk goes along, the owner chose:
  "One level per object grade" - points (grade 1), point pairs (grade 2), circles and lines
  (grade 3), spheres and planes (grade 4) each get a router channel of their own; channels
  are linked where objects meet (a point on a circle, a point inside a sphere); inside each
  channel the skip-list express lanes are chosen deterministically, not by a random seed -
  and "Across levels and grades" - from any entry a walk moves up or down the levels
  (coarser or finer), across to other grades through the objects the entry meets, and
  sideways along its own level. The plan is item (4a) of "What comes next".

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
  `clang`, `sanitize`, `tsan`, `direct`, `dist`, `wasm`, `browser`, `gpu` on every pull
  request, as twelve jobs (`native` and `wasm` in two parts each, `CONFORMA_SHARD=i/2`), and
  `release-plan`. The unit tests run as one process for each processor
  (`tests/run_tests.sh`, `test_conforma --shard=i/n`); a test that writes a file puts the
  process id in its name. Each job keeps its layers in the registry cache
  `ghcr.io/svr-net/conforma-cache:<job>`, shared by pull requests and `main`.
- **Docker images and cache.** Keep the layer cache between local builds: do not run
  `docker builder prune` without a filter (when the disk runs short, `docker builder prune
  -f --filter until=24h` drops only what no recent build used). Each stage installs only
  what it uses, below the sources. Measured with apt (installed size of the packages, on
  the base image of about 80 MB): g++, cmake, make 326 MB (with clang it was 558 MB);
  clang alone 377 MB; Emscripten with Node.js 1304 MB on Ubuntu 24.04 (2258 MB on Debian
  13); Chromium's headless shell with busybox 539 MB on Debian 13 (the whole browser 736
  MB). Alpine (an 8 MB base) is not used: its C library computes `sin`, `exp` and the
  others with different last digits than glibc's, which the `.expected` files and the
  release, made for glibc systems, would show.
  The stages that compile the project run `ccache` with its directory in a BuildKit cache
  mount (`--mount=type=cache,id=conforma-ccache`), so a changed file in `src/` recompiles
  only the files whose preprocessed text changed, where it used to recompile every file.
  The mount stays on the machine that builds: CI's registry layer cache does not carry it,
  so CI jobs still compile every file when the sources change.
- **Releases.** `.github/release.sh` releases the version in
  `include/conforma/common.hpp` (`kVersion`) after a push to `main` passes every target,
  if that version has no release yet. To release: in one pull request, change `kVersion`
  and the version in `CMakeLists.txt` to the new number and rename `## Unreleased` in
  `CHANGELOG.md` to `## <version>` (leave a new empty `## Unreleased` above it). Versions
  0.1.0, 0.2.0, 0.2.1, 0.3.0, 0.3.1, 0.4.0, 0.5.0, 0.6.0, 0.7.0, 0.8.0, 0.9.0, 0.10.0, 0.11.0, 0.12.0, 0.12.1, 0.13.0, 0.14.0, 1.0.0, 1.1.0, 1.2.0, 1.3.0, 1.4.0, 1.5.0, 2.0.0, 3.0.0, 3.0.1, 3.1.0, 3.2.0, 3.3.0, 3.4.0, 3.5.0, 3.6.0 and 3.7.0 are released (3.7.0 by
  pull request 113: a program linked with the parts of the runtime it uses, spaces and maps in less memory; 3.6.0 by
  pull request 112: batches on the program's own threads, handed over in one piece; 3.5.0 by
  pull request 110: `edges_within`, and `fit_caps` on every thread and with tags; 3.4.0 by
  pull request 109: the readings of a phrase in `std:links`; 3.3.0 by
  pull request 107: a loop that appends the same each time round fills its lists at once; 3.2.0 by
  pull request 106: loops inside loops shared out among the threads, `threads: all`; 3.1.0 by
  pull request 105: `std:links` twice as fast, word classes found in one pass over a word's bytes; 3.0.1 by
  pull request 104: a sentence of too many ways resolved part by part; 3.0.0 by
  pull request 103: link grammars read from compiled templates, phrase by phrase; 2.0.0 by
  pull request 101: the link grammars read from a space by a parser in Conforma; 1.5.0 by
  pull request 100: the link grammars of pull request 99; 1.4.0 by
  pull request 95: the points fitted where spheres overlap of pull request 94, the edge order of
  pull request 96 and the faster DEFLATE decoding of pull request 97; 1.3.0 by
  pull request 93: the pairs and circles of pull request 90, the edges of 91 and the spaces larger than memory of 92; 1.2.0 by
  pull request 89: the grammars of pull requests 87 and 88 and the WebGPU libraries' CPU runs of 86; 1.1.0 by
  pull request 85: the browser's WebGPU of pull request 84; 1.0.0 by
  pull request 83: the host's choice of math backend of pull request 82 and the fewer copies and
  allocations of 81; 0.14.0 by
  pull request 80: the space saved into bytes of pull request 77, standard output handed over of 78 and
  the actors of an opened program that keep their own fields of 79; 0.13.0 by pull request 76: the fitted spheres whose list is a set of pull request 75; 0.12.1 by
  pull request 74: the fitted spheres that cross no sphere past its centre of pull request 73;
  0.12.0 by pull request 72: the crossing links of pull request 70 and `fit_caps` of 71; 0.11.0 by pull
  request 69: the message left behind of pull request 67 and the cheaper meets of 68; 0.10.0 by pull
  request 66: the caps in batches of pull request 65; 0.9.0 by pull request
  64: the router channels by grade of pull request 60, the page of every function of 61, the
  website in the meaning page's format of 62 and the coverage of 63; 0.8.0 by pull request
  52: ParMap, ParSet and ParIndex of pull request 48 in the chunks of pull request 51, and the
  write-ahead log of actor state of pull request 50; 0.7.0 by pull request
  47: the parallel fold, range loops and atomics of pull request 46 and the faster EC-HNSW index;
  0.6.0 by pull request 44: the geometric algebra in full and spaces as the basis of a meaning engine; 0.5.0 by pull request
  41: elliptic conformal geometry on the fused kernels; 0.4.0 by pull request 40: the math
  backends `gpu` and `qpu`; 0.3.0 by pull request 38: pull
  requests 13 to 37; 0.3.1 by pull request 39, which made CI faster); everything since is
  under `## Unreleased`. A release carries the tarball and checksum that the `dist` target
  built in the same run (`conforma-<version>-linux-x86_64.tar.gz`). **This repository's
  releases are immutable once published**: GitHub refuses a file sent to a published
  release ("gh: Cannot upload assets to an immutable release. (HTTP 422)"). So the script
  makes the release as a draft, attaches the two files, and then publishes it. 0.1.0 and
  0.2.0 were published before their files and have the source only; they cannot be given
  files any more, and the script says so instead of failing. Whether 0.2.1 got its files
  is under "Where the work stands".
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

`main` is at the merge of pull request 112 once it is merged (111 before it). Merged so far:

| Pull request | What it brought |
|---|---|
| 1 | the language, both back ends, the actor runtime without locks, CI, release 0.1.0 |
| 2 | a `fn` changes the `var`s around it; structs and enums with type parameters |
| 3 | `private` declarations; `import "file" as name;` |
| 4 | `match` on whole numbers, strings and Bools, `|` and ranges in a case, `match` as an expression; `tests/native.sh` runs its programs in parallel |
| 5 | this file and `CLAUDE.md` |
| 6 | traits and bounds on type parameters, checked at the use (step A below); the library modules `std:map`, `std:num`, `std:time`, `std:hash` and the clocks `clock_ns()` and `unix_ms()` |
| 7 | release binaries: the docker target `dist` (a tarball for Linux x86_64 with a statically linked `conforma`, the headers and the library; unpacked and used on another system before it is let out), and `.github/release.sh` attaches it to a release |
| 8 | this file brought up to date; no change to the language |
| 9 | functions kept as values: `Fn(...) -> R` as the type of a variable, a field, a list item, a result (item 2 below) |
| 10 | the WebAssembly target: `conforma build --target wasm`, run by Node.js; the docker target and CI job `wasm` |
| 11 | release 0.2.0: the version number and the section `## 0.2.0` of `CHANGELOG.md`; no change to the language |
| 12 | release 0.2.1: `.github/release.sh` attaches the files to a draft and then publishes it (0.2.0 was published without them); no change to the language |
| 13 | traits step B: the body of a function with type parameters is checked once, where it is written, against its traits (item 1 below); the trait `Integer`; bounds on the library's functions |
| 14 | a condition on a `match` case: `Circle(r) if r > 2.0 => ...` (item 4 below) |
| 15 | patterns inside patterns in `match`: `Some(Circle(r))`, `Add(Num(0), x)`, `Ok(1 .. 10)`; coverage read from a table of the cases (item 4 below) |
| 16 | private fields: `private` in front of a field of a struct keeps it to the struct's file (E0326) (item 4 below) |
| 17 | actor state that outlasts the process: `system { store: "dir" }` and `--store DIR` keep each actor's fields in a file (item 4 below) |
| 18 | packages (`conforma.package`, `import "geometry:shapes";`, versions checked) and nested module names (`geo.shapes.area(c)`, `private import`) (item 4 below) |
| 19 | `|` inside the parentheses of a pattern (`Some(1 | 2)`), and a case with `|` that names values in each of its ways (`Circle(r) | Ring(_, r)`) (item 4 below) |
| 20 | `par_collect(xs, f)` of `std:list`: a compiled program shares the calls out among its threads, on a pool without locks; the checker sees that `f` gives a value and does nothing else (E0327) (item 4 below) |
| 21 | a map's key may be a struct, an enum, an Option, a Result or a List made of integers, Strings and Bools; the trait `Key`; `std:set` (`Set<T: Key>`, written in Conforma) (item 4 below) |
| 22 | number functions built into the language: `atan2`, `log2`, `fmod`, `frexp`/`ldexp` (`mantissa`, `exponent`, `ldexp`), the bits of a Float and of an integer, `str(x, digits)`, `fixed`, `parse_float` (item 4 below) |
| 23 | the type `F32`, the 32-bit float (C++'s `float` in a compiled program), `f32(x)`, `f32_bits`, `f32_from_bits`; `F64` is another name of `Float` (item 4 below) |
| 24 | the types `I128` and `U128` (`__int128` in a compiled program), literals of up to 128 bits, `i128(x)`, `u128(x)` (item 4 below) |
| 25 | `std:hash`: `sha256`, `sha512`, `Sha256`, `Sha512`, `hmac_sha256`, `hmac_sha512`, `crc32`, `crc32_more`, written in Conforma (item 4 below) |
| 26 | built-ins with `io`: `list_dir`, `make_dir`, `remove_dir`, `is_dir`, `modified_ms`, `env`, `random_bytes`; a WebAssembly program has the process's environment (item 4 below) |
| 27 | `std:sign`: `ed25519_public_key`, `ed25519_sign`, `ed25519_verify` (RFC 8032), written in Conforma (item 4 below) |
| 28 | `std:deflate`: `deflate`, `deflate_piece`, `inflate`, `inflate_after`, `Inflate`, `adler32`, `zlib_compress`, `zlib_decompress`, `gzip`, `gunzip`, written in Conforma (item 4 below) |
| 29 | `std:json`: `Json`, `parse_json`, `json_text`, `json_pretty`, `json_quote`, `field`, `item`, `as_text` and the others, written in Conforma; a variant named as a type no longer hides the type; `conforma fmt` writes bytes that only look like UTF-8 as `\xHH` (item 4 below) |
| 30 | the C++ back end moves a value where a variable is read for the last time (item 8 below); reading 6.4 MB of JSON went from 436-459 ms to 162-175 ms |
| 31 | a compiled loop over `bytes(s)`, `keys(m)` or `values(m)` walks the string or the map where it is; `shortest(x)`; `std:json` writes numbers with it (item 9 below); writing 6.4 MB of JSON went from 177-199 ms to 66-75 ms |
| 32 | constant lists (`const K: List<U32> = [...]`), built once when the program starts and read where they are, in both back ends; `conforma fmt` wraps a long one; `std:hash`, `std:sign` and `std:deflate` keep their tables as constants (item 5 below) |
| 33 | map literals (`["http": 80, "https": 443]`, `[:]`) in both back ends and `conforma fmt`; constant maps, built once like constant lists; `None` and `[:]` in a list or a map take the type of the other items (item 5 below) |
| 34 | arrays of a fixed length: `Array<T, N>` and `[x; N]` in both back ends, a `std::array` in a compiled program, packed with no count; E0328 for an index known to be outside (item 5 below) |
| 35 | calling C++: `extern "h.hpp", "f.cpp" { def f(...) -> T = "ns::f"; }`, compiled and linked by `conforma build` (native and WebAssembly), `--link`; `conforma run` builds such a program and runs it compiled; E0216, E0329, E0802 (item 6 below) |
| 36 | `export def`: functions C and JavaScript call; `conforma build --lib` builds a static library and a C header, or with `--target wasm` a module and its JavaScript loader (`conformaLoad()`); E0330 (item 7 below, part one) |
| 37 | the docker target `browser`: the WebAssembly library of `tests/native/exported/` called from a page in Chromium's headless shell (item 7 (a) below); each docker stage installs only what it uses (clang only for the `clang` target) |
| 38 | release 0.3.0: the version number and the section `## 0.3.0` of `CHANGELOG.md`; nothing in the runtime blocks (spin-wait and compare-exchange only); arithmetic on vectors and matrices on fused kernels, with backends registered by name (item 10 below, part one) |
| 104 | release 3.0.1: `std:links` cuts a sentence whose phrases can be made in too many ways in two at the punctuation nearest its middle, and resolves each half by itself |
| 114 | the website's one menu, at the side, in place of a row of 17 links and a list "On this page" on every page: the pages in five groups, the open page's sections under it, the one being read marked; on a narrow screen a button opens it. What a program prints stands beside it where both fit, else under it. `tests/site.sh` holds the menu the same on every page, with every page and every section in it, and an id to one use a page |
| 113 | release 3.7.0: a compiled program carries what it uses - the parts of the runtime (`native::Parts`), its declarations as bytes (`src/declared.cpp`), the source lines an error can be at - and the library is compiled at `-O2`; `SlotTable`, `NameTable` and `ShortList` in `include/conforma/map.hpp` under maps and spaces; the website in fewer words. The same answers and the same space files. Left: the operations of a space are one part, so that a program that only searches also carries fitting and edges |
| 112 | release 3.6.0: the batches of a space on the program's own threads (`EcHnsw::set_loops`), handed to its actors and back as typed payloads (`EntryBatch`, `EdgeBatch`, `Names`, `Labels` in `src/engine.cpp`), the best few kept without sorting all, the directory of names a hash table; the names of built-ins compared as views; a list not read again moved into its box. The same space, byte for byte. Left: `fit_sphere` places spheres one after another (each has to clear those before it), and a boxed value is 128 bytes |
| 111 | the website's page of spaces shows `fit_caps`, edges with `edges_within`, and `memory: N`, each with a program its tests run; the times of placing entries and of a limit on memory on the page of performance |
| 110 | release 3.5.0: the edges of a space found by what their ends and their tags lie in (`edges_within`), each tag's edges in a list of its own; the points of a `fit_caps` fitted on every thread, with tags; the walks over spheres ask 64 distances at a time in the fused kernels; dot products in AVX-512 or AVX2 registers |
| 109 | release 3.4.0: `std:links` gives the readings of a phrase, each kept linkage by itself, those whose links are the shortest in all (`readings_of` in the module) |
| 107 | release 3.3.0: `fill_loop` in `src/codegen.cpp` compiles a loop over a range whose every statement appends what is the same each time round to `cf::append_copies`, one step per list |
| 106 | release 3.2.0: the loops of a compiled program (`include/conforma/kernel.hpp`) have no threads of their own: the actor pool's idle threads take their parts, also of a loop inside a part of another; `threads: all` is a thread for each processor |
| 105 | release 3.1.0: `std:links` reads twice as fast on four threads with the same linkages; `src/byte_scan.hpp` compiles the patterns of a dictionary's word classes into tables of states |
| 103 | release 3.0.0: `std:links` compiles each definition into a template kept in `LinkDictionary`, reads a sentence from its shortest stretches up into the least-cost linkages that keep the rules, else into its largest phrases, and in stretches that grow on either side (`link_span`, `join_spans`, `read_span`) |
| 101 | release 2.0.0: `std:links` reads the dictionary from the space `LinkDictionary` (`links_space`, `links_reader`) with a parser written in Conforma, every least-cost linkage kept with no count or order; the C++ search and `links_read` removed; `list.par_collect` runs on the program's threads |
| 100 | release 1.5.0: the version number and the section `## 1.5.0` of `CHANGELOG.md` (pull request 99); the website describes 1.5.0 |
| 99 | `std:links`: link grammars read by a dictionary people write (`links_compile`, `links_load`, `read_links`, `links_entries`), at most 3 unlinked words a sentence and a longer one cut after punctuation |
| 98 | the website describes the current release only |
| 97 | `inflate` looks a Huffman code of up to 9 bits up in a table in one step, a longer one a bit at a time: the same bytes, about three times as fast compiled |
| 96 | a space saved whole writes its edges in an order that keeps each entry's edges in, as well as out, in the order they were made |
| 95 | release 1.4.0: the version number and the section `## 1.4.0` of `CHANGELOG.md` (pull requests 94, 96 and 97); the website describes 1.4.0 (its header, the download links and commands, the releases page, the page of limits) |
| 94 | `fit_caps` takes a radius of 0 and puts a point where it lies in the spheres of its list, as many of them as it can lie in together, chosen by where they are (`fit_sphere` with radius 0 inserts a point) |
| 93 | release 1.3.0: the version number and the section `## 1.3.0` of `CHANGELOG.md` (pull requests 90, 91 and 92); the website describes 1.3.0 (its header, the download links and commands, the releases page, the page of limits) |
| 92 | a space larger than memory: entries kept in spans of 256; `memory: N` lets the spans used least lately go to a file of the index's own (a clock over the spans in memory), read back with pread by whichever thread needs one and published by compare-exchange; `insert_edges` fills lists span by span, reading ahead on the space's threads; `space_spans`; `CONFORMA_SPACE_MEMORY` for every index that sets no limit |
| 91 | edges: tagged links between entries of any grade, found from either end, with no name and no place in the search graph; `insert_edges`, `remove_edges`, `edges_out`, `edges_in`, `edges_of`, `edge_count`; the EDGES record of the space file |
| 90 | many pairs and circles in one message (`insert_pairs`, `insert_circles`), with tags; `ends`; pairs that read their points' coordinates while they stay put |
| 89 | release 1.2.0: the version number and the section `## 1.2.0` of `CHANGELOG.md` (pull requests 86, 87 and 88); the website describes 1.2.0 (its header, the download links and commands, the releases page, the page of limits) |
| 88 | groups of words learned from plain text (`grammar_learn(treebank, text)`): words split in two by the cosine of their contexts 12 times, a word's group the path of its splits (`Word.group`), read by the tagger and the parser; the splits' products fused kernels on the program's math backend, the same bytes on every level; grammar format 3 |
| 87 | grammars learned from treebanks: CoNLL-U read and written; words, sentences, parts of speech, lemmas, features and relations each learned by an averaged perceptron, the relations by arc-hybrid transitions with a dynamic oracle; `grammar_learn`, `grammar_load` (a list that only grows, by compare-exchange), `grammar_read`, `grammar_scores`, `grammar_relations`, `grammar_tags`, `std:grammar`; format 2 (two-byte weights) |
| 86 | the WebGPU libraries' tests run their kernels on the CPU too (`conforma_close()` and a new choice in C, `{ math: 'cpu' }` in JavaScript), bringing the coverage of functions back over its floor |
| 85 | release 1.1.0: the version number and the section `## 1.1.0` of `CHANGELOG.md` (pull request 84); the website describes 1.1.0 (its header, the download links and commands, the releases page, the page of limits) |
| 84 | the browser's WebGPU, a level of `gpu` (and `qpu` on it) in a WebAssembly library: the engine's shader in WGSL with each double `+`, `-`, `*`, `/` worked out exactly on 32-bit integers, the module waiting for the GPU through JSPI (the library's functions give Promises, `async` is `true`), `conformaLoad({ webgpu: false })`; the Vulkan and WebGPU levels lay a kernel out alike (`gpu_layout`, `gpu_fill`, `gpu_finish`); `tests/browser.sh` with WebGPU on SwiftShader, every number the CPU's; a library's WebAssembly digits in `<name>.wasm.expected` |
| 83 | release 1.0.0: the version number and the section `## 1.0.0` of `CHANGELOG.md` (pull requests 81 and 82); the website describes 1.0.0 (its header, the download links and commands, the releases page, the page of limits) |
| 82 | the host chooses the math backend of the programs it starts: `conforma_math_choose` (math.h), `CONFORMA_MATH` for `conforma run` and built programs, `conformaLoad({ math })` for a WebAssembly library; an unknown name is refused |
| 81 | fewer copies and allocations in compiled programs: a built-in's arguments read where the call stands (six in the interpreter on the stack), a last read moved into a built-in or out of a `match`, `unpack` sized from its counts (`OrderedMap::reserve`: a table of 2^ceil(log2 4n) once), the hashes of `std:hash` with their schedules in arrays |
| 80 | release 0.14.0: the version number and the section `## 0.14.0` of `CHANGELOG.md` (pull requests 77, 78 and 79); the website describes 0.14.0 (its header, the download links and commands, the releases page, the page of limits) |
| 79 | the actors of a program opened for calls (`--lib`, WebAssembly) keep their own list of fields: they kept a pointer into a copy of the program freed once it had opened, and the first ask after the memory was used again could fail ("activation failed: vector"); a test that AddressSanitizer fails without the fix |
| 78 | standard output handed over when asked: `flush(stdout())` returns once the console has given the operating system all that was printed before it, and reading `stdin()` does the same first, so a program can answer on a pipe |
| 77 | a space saved into bytes and loaded from them, with no file (`save_bytes`, `load_bytes`: into an empty space, all of it or nothing), and put back as declared (`renew`) |
| 76 | release 0.13.0: the version number and the section `## 0.13.0` of `CHANGELOG.md` (pull request 75); the website describes 0.13.0 (its header, the download links and commands, the releases page, the page of limits) |
| 75 | the spheres `fit_caps` fits a sphere in are a set: no first sphere it must lie in; of the list, the one that meets the fewest of the rest is left out first (then the one the deepest point lies furthest out of, then the smallest), and in none together, one alone, the widest first; test `channels.the_spheres_a_fitted_sphere_lies_in_do_not_depend_on_their_order` |
| 74 | release 0.12.1: the version number and the section `## 0.12.1` of `CHANGELOG.md` (pull request 73); the website describes 0.12.1 (its header, the download links and commands, the releases page, the page of limits) |
| 73 | fitted spheres cross no sphere past its centre: of a sphere `fit_caps` puts in and one it crosses, neither holds the centre of the other, so a sphere crossed keeps room for what it holds (the meaning engine's 828 spheres with no place, of 195,018 at 10 GiB, all placed); the check in `ball_fits`, over the walk down from the smallest holder and its linked crossings; test `channels.a_fitted_sphere_crosses_no_sphere_past_its_centre` |
| 72 | release 0.12.0: the version number and the section `## 0.12.0` of `CHANGELOG.md` (pull requests 70 and 71); the website describes 0.12.0 (its header, the download links and commands, the releases page, the page of limits) |
| 71 | spheres fitted where they lie: `fit_caps(S, names, centres, radii, within)` and `EcHnsw::fit_sphere`. A sphere goes where it lies in the first sphere of its list, in no sphere but those of the list and those above them, and holds nothing: at its proposed centre and radius when that lies in the whole list, else in the lens of the whole list, or of the first and each of the rest in turn that can join (`deepest_point`, `fit_in`), checked by the walks of the links (`ball_fits`). Gives the spheres of the list each lies in; a name with no place is let go (`UnreserveAll`, now sent for it). Asked for by svr-net/meaning, to put a name with two holders that cross in their lens instead of a copy under each |
| 70 | spheres that cross, linked: `Meet::Overlaps` (its own converse) between two spheres that share more than a point with neither holding the other, `meets(S, name, "overlaps")`. Found as a sphere comes in (`cross_new`): the spheres the walk of `gather_inside` passed through that the new sphere crosses, and the crossings of the holder that walk started from; no scan. Asked for by svr-net/meaning, whose names with two holders that do not hold one another (mammal and pet) were copied, a sphere under each holder: 376,696 of the 554,479 spheres of a 10 GiB program |
| 69 | release 0.11.0: the version number and the section `## 0.11.0` of `CHANGELOG.md` (pull requests 67 and 68); the website describes 0.11.0 (its header, the download links and commands, the releases page, the page of limits) |
| 68 | a new sphere's meets found from the sphere that holds it: `gather_inside` walks down from the holder with the fewest links, not from the roots (what a sphere holds lies inside every sphere that holds it), so among nested spheres it passes over the new sphere's siblings only; `holders_of`, `gather_inside`, `over` and `under` mark what they have seen in `WalkMarks` (a list for each thread, numbered by walk), not in hash sets. The links are the same: `channels.the_links_inside_are_those_a_scan_of_every_pair_finds` checks them against a scan of every pair. Measured in svr-net/meaning on 1.58 million facts, three runs each: `ask water` 16.4-17.8 s, then 9.6-11.0 s; `impact water` 6.2-7.8 s, then 5.4-6.2 s; `ask Paris` unchanged (8.0-9.4 s, then 8.2-8.6 s) |
| 67 | no message left behind in an actor's mailbox: an actor gives up its turn with an exchange of its `scheduled` flag, not a store (`run_cell` in `src/actor.cpp`). With the store, a message sent just as the actor read its mailbox empty could stay there with nobody to run it, and `run_until_idle` never return: seen in svr-net/meaning, whose `findings` over 1.58 million facts did its work and never exited (its process: one message in the user lane of `SpaceCoordinator`, `scheduled` 0, `pending` 1). Test: `actor.no_message_is_left_behind_when_an_actor_hands_back_its_turn` (1.2 million messages, three senders, 64 actors). It did not fail before the fix on the cloud machine (12 runs): the race needs a send to land in the few cycles a store waits in the store buffer |
| 66 | release 0.10.0: the version number and the section `## 0.10.0` of `CHANGELOG.md` (pull request 65); the website describes 0.10.0 (its header, the download links and commands, the releases page, the page of limits) |
| 65 | caps in batches: `insert_caps(S, names, centres, radii)` and `remove_all(S, names)`, each one message to the space's actors where `insert_cap` and `remove` are two for each entry; in a space with channels each cap of a batch meets those before it, as one at a time |
| 64 | release 0.9.0: the version number and the section `## 0.9.0` of `CHANGELOG.md` (pull requests 60, 61, 62 and 63); the website describes 0.9.0 (its header, the download links and commands, the releases page, and on the page of limits the README's limit of the router channels) |
| 63 | test coverage: `main.cpp` (66 lines left by pull request 56) by checks in `tests/cli.sh` - no command, `help`, `version`, each option without its value, `bench`'s errors (one thrown: more points than a list holds), `fmt` of a program it cannot parse, `--check` and to standard output, `export-qasm` to standard output, `emit-cpp -o`, an actor that fails with no restart left, the REPL's commands and brackets in strings and comments, `build` with no runtime, from standard input, of a name with no stem, with an `extern` C++ file in a library and in WebAssembly when the compiler (`--cxx false`) fails, `run` with no temporary directory and of a program that aborts; unit tests for the order keys of every kind of ParMap key (through the interpreter: a compiled program of six key types added 474 template functions, most never called, and took the functions under the floor), an empty index with channels, `memory_bytes` with shapes, and six accessors nothing called. `space_threads` gets `ask_timeout: 120s`: it failed under coverage on CI (d030172) as it did locally. Left out with the reason beside each marker: the Vulkan lines of `math.cpp` and the stubs of `math_vulkan.cpp` (a build without `CONFORMA_GPU`), `insert_all`'s rollback and the coordinator's `UnreserveAll` (reached before only by `space_threads` timing out). Measured (docker target `coverage`, 4 processors): lines 28874 of 28912 (99.8%), functions 5625 of 6128 (91.7%), branches 46071 of 52498; before, CI on d030172: 28791 of 28929, 5619 of 6133. Left: 24 lines of `par.hpp` and 11 of `native.hpp` (compare-exchange retries reached only by a race; cases the checker does not let through), `actor.cpp` 1471-1472 (a race), `main.cpp` 653 (a shell that is itself killed by the signal: `/bin/sh` here reports 128 + the signal as its exit). The floor rises to lines 99.5, functions 91.6 |
| 62 | the website in the format of the page of svr-net/meaning: every page of `site/` as dark bands, one per section, under a sticky header with the name, the version and a link to every page; the title, a lede and "On this page" open each page, a pager and a map of the site close it; the sidebar and its menu button are gone. `site/assets/site.css` takes the meaning page's colours; `site/assets/site.js` colours the code and, on a narrow screen, scrolls the header's links to this page's. `tests/site.sh` checks the pages as before (every example run, every link inside the site, nothing from another site) |
| 61 | the website's page of every function, `site/reference.html`: each of the 277 built-in functions, the 24 methods of `ParMap`, `ParSet` and `ParIndex`, the 20 gates and the 173 library functions, with its signature, what it does and its effect. `tests/site.sh` takes `src/` as a third argument and checks the page has an entry for each name the checker takes as a built-in (`fn == "..."` and the tables `unary_math`, the integer casts and the algebra's), each Par method, each gate and each `def` of `conforma lib`, and none for anything else. The page was written from `docs/language.md`, the checker and the library's own comments; `unwrap_err` and `i64(x)`, which the reference and the site named but which do not exist, are gone from both |
| 60 | router channels by grade in the EC-HNSW index (item (4a) of "What comes next"): `space S { channels: grade }` keeps a graph for each grade of entry - points, point pairs, circles and lines, spheres and planes - each with its own entry point and levels drawn from a hash of the entry's name (`key_level`); entries that meet are linked across the channels, found exactly at the insert (inside a sphere, on a boundary or a circle, a pair on a circle, the ends of a pair), containment kept as its direct links so `over` and `under` walk it. New built-ins `insert_pair`, `insert_circle`, `grade`, `meets`, `over`, `under`, `nearest_grade`, `nearest_across`, `level_up`, `level_down`; the setting is saved (one byte after the others, only when on) and the index writes record types 11 (grade, shape, meets) and 12 (the channels' entry points). `channels: one` writes the same bytes as before. Tests: `tests/test_channels.cpp` (24), `tests/native/space_channels` |
| 59 | test coverage, group D (second part): every line and function of `src/actor.cpp` (1400 of 1553 lines and 194 of 206 functions before; 1476 of 1476 and 165 of 165 after, the totals smaller because code was removed and moved) and `include/conforma/actor.hpp` (23 of 23, 19 of 19) is run by a test. New tests `tests/test_cov_d_actor.cpp` (actors, supervisors, bounded mailboxes, logged actors, many threads) and `tests/test_cov_d_actor_log.cpp` (snapshot and log formats, damaged records, `/dev/full`, directories in place of files, `RLIMIT_FSIZE`), whose threads use only compare-exchange and spin-wait. No exclusions. `IdTrie` moved to `src/id_trie.hpp` with a hash parameter (a test forces ids into one chain); the log's put no longer waits on a buffer the flusher sealed (the flusher installs the other buffer first). Two bugs fixed: a write-ahead log that refused an append let the exception escape a pool worker and end the process (and in deterministic mode leaked the message): now the asker gets an error, a `DeadLetter` "not logged: ..." is sent and the message is not handled; a step that threw (an event hook) dropped the cell from the run queue with `scheduled` still set, so the actor never ran again: it now hands the cell back. `docker build --target tsan` passed on the branch (552/552). Under the slow coverage build `library_hash`, `library_sha2`, `library_sign` and `par_fold` time out and `space_threads` gives a wrong output, in the baseline as after |
| 58 | test coverage, group B (second part): every line and function of `src/engine.cpp` (3719 of 3719 lines, 374 of 374 functions; 3273 lines before group B), `src/value.cpp` (483 of 483), `include/conforma/value.hpp`, `src/interop.cpp` and `src/stdlib.cpp` is run by a test (gcovr with `--exclude-noncode-lines` over the unit tests, `cli.sh` and `native.sh`; branches measured, not aimed at: engine 6686 of 11609). New tests in `tests/test_cov_b_{engine,native,value}.cpp`: calls through function values nested past 200, `restore: false` with a store, a message to a stopped actor, a space of more than 4096 names saved in parts, Vecs through compiled `*`, `-`, `sqrt` and `dot`, an exported call on a 320 KB stack, another thread's call and `conforma_close` while a call runs. Removed as unreachable: the `BlockError` catches in `guarded()` and `Vm::run` (only `Vm::exec` sends the failing instructions and turns the reply into a `RuntimeError`), `create_space`'s catch (the checker and `validate()` refuse both cases first), the declaration loop's catch-all (only `DefineGate` can fail, so only it is wrapped). Excluded with the reason beside each marker: the `Jump`/`Return` cases of `step()`, catches and rollbacks taken only when memory runs out (`leave_failed`, the `Unreserve` rollbacks in `insert`/`insert_with`, the `run_until_idle` catches), `readdir` failing part-way, the exception clean-up lines of two lambdas and of `option_type`/`result_type`'s static guard (inferred from the code, not from gcov's block data). No change to the language. The floor `tests/coverage-floor.txt` is raised to lines 97.7, functions 90.9, from the first run of the CI job `coverage` on `main` (091fdd6, with groups A, B's first part and D: lines 27539 of 28159, functions 5486 of 6032, branches 43658 of 51193; 29 minutes on GitHub's runner, unit tests 1362 s, `native.sh` 1203 s beside them, `site.sh` 229 s). Functions sit at 90.95% because gcovr counts each template instance a compiled program makes (group E works on `par.hpp` and `native.hpp`) |
| 57 | test coverage, group C: every line and function of `src/codegen.cpp` (2800 of 2877 lines before, 2846 of 2846 after; functions 180 of 182, then 182 of 182), `src/ir.cpp` (1428 of 1525, then 1531 of 1531; 95 of 99, then 100 of 100), `src/parser.cpp` (2545 of 2592, then 2590 of 2590; 167 of 170, then 169 of 169) and `src/wasm.cpp` (32 of 46, then 47 of 47) is run by a test, and `include/conforma/native.hpp` outside its ParMap part (lines 544 of 544; the ParMap part is group E's). gcovr counts a template function once per compiled program that instantiates it, so by that count `native.hpp`'s functions cannot all be reached (1626 of 1848); counted by source line, 251 of 252 (the lambda `MathSplit` hands to `ctx.parallel`, whose line runs). No exclusions. Lines no input reaches removed or made an `assert` of the invariant (the checker or parser refuses the case first): `inout` and lambda cases of `expr_raw` and `gen()`, the non-fused `dot`/`norm` path (always fused kernels), and others listed in the branch's commits; `Ctx::parallel` and `Ctx::math_backend` are pure virtual. Bug fixed: the IR listing printed the fused kernels `abs`, `sqrt`, `exp`, `acos` and `asin` as `neg`. New tests `tests/test_cov_c_{front,codegen,native}.cpp` and `tests/native/cov_c_{codegen_paths,loops}` |
| 56 | test coverage, group A: every line and function of `src/typecheck.cpp` (5276 of 5655 lines before, 5628 of 5628 after; functions 255 of 258, then 260 of 260), `src/lexer.cpp` (309 of 313, then 313 of 313), `src/common.cpp` (184 of 193, then 193 of 193), `include/conforma/ast.hpp` (45 of 48, then 55 of 55), `common.hpp` and `map.hpp` is run by a test (gcovr with `--exclude-noncode-lines` over the unit tests, `cli.sh` and `native.sh`; branches measured, not aimed at: typecheck 13577 of 22328). Two new unit test files `tests/test_cov_a1.cpp` (checker diagnostics, 40 tests) and `tests/test_cov_a2.cpp` (6 tests). No exclusions. Lines no input reaches removed (listed in the message of a68a8fc): returns after a switch where every case returns, `par_call`'s guards for a receiver that is not a Par type, `KernelLook::stmt`'s loops over operands, `lambda_value`'s null guard and its inout refusal (the parser refuses it), the refusal to change actor state outside a handler (state is in scope only in handlers; `Var::is_state` removed); two `static std::map` tables became `constexpr` tables. No change to the language. Under the slow coverage build `tests/native/space_threads.conforma` failed in both the baseline and the final run (ask timeout); it passes in the test target. The same pull request brings the docker target `coverage` and the CI floor: CMake build type `Coverage` (`-O0 --coverage -fprofile-update=atomic -fprofile-abs-path`, `tests/coverage_headers.cpp` with `-fkeep-inline-functions` so an inline function nothing calls counts as missing); stages `coverage-build`, `coverage-run` (unit tests beside `cli.sh` and `native.sh`, compiled programs through `tests/coverage_cxx.sh`), a layer for `site.sh`, `coverage-report` (gcovr 7.0, `tests/coverage_report.py` writes `summary.txt`, `files.txt`, `missing.txt`, `exclusions.txt`, `totals.txt`); `tests/native.sh` reads `CONFORMA_TIMEOUT` (120 by default, 3600 under coverage). The CI job `coverage` is a job of its own after a push to `main` (not on pull requests, and a release does not wait for it), held to `tests/coverage-floor.txt`: lines 96.4, functions 90.9, measured on 726b47a with the target added (27116 of 28115 lines, 5440 of 5983 functions, 42308 of 51221 branches; 37 minutes on 4 shared processors), before group A. Four mistakes of the command fixed, each with a check in `cli.sh`: `fmt --write` emptied the file and exited 0 (now a file beside it renamed into place, exit 2 on failure; the file gets a new inode), `export-qasm -o` did not check its write, a directory read as a program (now "cannot read", exit 2; an import of a directory E0213), `build` left its `.cpp` and `.h` behind when it stopped early. Functions are counted once per template instance: 107 of the 543 missing are header templates instantiated from compiled test programs |
| 55 | the ParMap store appends in place (the slow 4-thread ascending put left by pull request 51): the header word of a chunk holds the count of cells in use (bits 48-54 on 64-bit, bits 1-7 on 32-bit with 256-aligned chunks); a put at the end of a chunk with room claims the next empty cell by compare-exchange, writes it, and publishes it with one compare-exchange on the header word, without copying the chunk; a copy that puts a key at the end gets room for 64 cells, and a thread continuing its own run in a full chunk splits it at its new key. Z-order keys get a real head word (the first 64 bits of the interleaved coordinates, the order `z_compare` gives). Fixed: a split that found a redirect already pending linked a second one, leaving chunks filled by 4 threads at 21 and 43 cells (1,025-2,253 headers for 40,000 keys, 640-664 now). Cell reads are relaxed atomic loads (ThreadSanitizer counts a failed compare-exchange as a write). Measured (compiled, 10^6 Int keys, ns, 3 runs each, old then new): 4 threads put ascending 298-468 / 43-150; other rows within the noise of these runs (the `Map` rows, the same code in both, differ by up to 20%), except a median 35 to 42.5 on the forward walk of the whole map in 4 extra rounds, not resolved. New tests: `z_order_heads_keep_the_order_of_the_points`, `four_threads_put_rising_runs_in_blocks_while_they_walk`, `four_threads_append_at_one_end_at_once`; no test changed. Not verified: the 32-bit count (WebAssembly), keys of mixed length in one Z order |
| 54 | test coverage, group B (first part): every line and function of `src/interop.cpp`, `src/stdlib.cpp` and `include/conforma/value.hpp` is run by a test; `src/value.cpp` 450 of 452 lines (the two left are the `static const ... = [] {` lines of `option_type` and `result_type`, whose functions run), every function; `src/engine.cpp` from 3273 to 3556 of its lines and 270 to 310 of its functions with the unit tests and `cli.sh` (gcovr with `--exclude-noncode-lines`; `native.sh` not rerun under coverage on the final code). Four new unit test files `tests/test_cov_b_{value,interop,engine,native}.cpp`. Lines no input reaches removed, or made into a check on the live path (listed in the commit messages of 96126b5, a6f0c6c and 17d0a42); one exclusion: the `Jump` and `Return` cases of `Vm::step`'s switch, listed only for `-Wswitch` (`run()` handles them). No change to the language. The rest of `engine.cpp` is being written on `claude/coverage-b-interp`. The same pull request brought the website: `site/` (16 pages, 94 example programs whose output is checked), `tests/site.sh` in the test target, and `.github/workflows/pages.yml` (built on pull requests, deployed from `main`), live at https://svr-net.github.io/conforma/ |
| 53 | test coverage, group D: every line and function of `quantum.cpp`, `geometry.cpp`, `pack.cpp`, `math.cpp`, `math_gpu.cpp`, `math_qpu.cpp`, `math_vulkan.cpp`, `ecga.cpp`, `space_file.cpp` and `include/conforma/math.hpp` is run by a test (gcovr with `--exclude-noncode-lines`: lines of the group 6448 of 6790 before, 6768 of 6768 after; functions 838 of 913 before, 979 of 979 after; branches 7107 of 10875, measured, not aimed at). Seven new unit test files `tests/test_cov_d_*.cpp`; `test_math.cpp` and `test_ecga_kernels.cpp` changed by additions only. Lines no test can reach were removed, not excluded (trailing returns after an exhaustive switch in `quantum.cpp` and `pack.cpp`; `math.cpp`'s `ASIN` became the default case; `math.hpp`'s single-thread path is a tag type read by `if constexpr`, `offer_grid` removed). Excluded with a reason written beside each `GCOVR_EXCL` marker: the catch of a thread the system refuses (geometry's `parallel_for`, `math_gpu`), the QPU running out of memory, the Vulkan paths a software device never takes (device kind, a refused map, a lost device), and `fclose`/`fstat` failures in `space_file.cpp`. No change to the language |
| 52 | release 0.8.0: the version number and the section `## 0.8.0` of `CHANGELOG.md` (pull requests 48, 50 and 51) |
| 51 | the ParMap store in chunks (the speed left by item (4) of "Next, after release 0.6.0"): each order of a ParMap, ParSet and ParIndex is a lock-free skip list of headers over immutable chunks of up to 64 cells (a key's first 8 bytes as one word, and the item); a put or remove installs a copied chunk by one compare-exchange; a full chunk splits through a redirect header, a frozen chunk and a plan agreed by compare-exchange, three steps any thread can finish; links carry the first key word of the header they point to; a new key's slot, entry and index slots are one block; retired memory collected every 32 retirements. Measured (compiled, 10^6 Int keys, ns, before then after): one thread put scattered 2036-2123 / 683-724, get scattered 2376-2792 / 684-768; walks 4 to 20 times faster; 87.5 bytes an entry against 112.8 (170 with an index against 213). Slower: ascending puts on 4 threads, 238-269 / 608-661 ns (each put copies its chunk); being fixed by appending in place. Left: Z-order heads are 0, so Z searches get no head speed-up; an index made after the first value; a ParMap in actor state |
| 50 | the write-ahead log of actor state (item (3) of "Next, after release 0.6.0"): `system { store: "dir", durability: "flush" | "sync" | "none", log_bytes: N }` (default `"flush"`, written to the OS before the message is acknowledged; `"sync"` adds `fdatasync`; `"none"` is the store of 0.7.0; `log_bytes` 64 MiB by default, at least 4096; E0306 for a wrong value); an ask's answer and the tells of a handler wait until the fields it changed are in the log; a record holds only the fields whose packed bytes changed, each whole; `log-<n>.wal` and `Type@key.snap` framed with CRC-32 like the spaces' files (format in `docs/language.md`; 0.7.0 snapshots still read); start = snapshot + the log after it, a torn last record dropped by its checksum; a log past `log_bytes` is checkpointed (at most two logs on disk); group commit by fetch-add into two buffers and a flusher chosen by compare-exchange; `StateLog` in `include/conforma/actor.hpp` and `src/actor.cpp`, wrapped by `ProgramStore` in `src/engine.cpp`; WebAssembly keeps `"none"`. A kill test in `tests/cli.sh` (SIGKILL at a random point, ten times each: interpreter on one and two threads, compiled) lost no acknowledged change. Measured (compiled, 4 shared cores): one actor, 10^6 asks one after another, 327-344 ms without a store, 1135-1271 ms with `"flush"`; `"sync"` about 7,000 asks a second on docker's overlay; open after a kill at 10^6 messages 68-86 ms with the default `log_bytes`. Left: each message packs the whole state; a changed map field is logged whole; a checkpoint writes the snapshots on the thread that triggers it; tells from `par_for` bodies on pool threads are not held; two processes on one store are not prevented; `"sync"` on a real disk not measured |
| 49 | local builds compile through `ccache`, kept in a BuildKit cache mount (`id=conforma-ccache`) by every stage that compiles the project (`cli-build`, `gcc-build`, `clang-build`, `sanitize-build`, `tsan-build`, `gpu-build`); `docker build --target test` with an empty cache 594 s, after a change to one line of code in `src/value.cpp` 123 s (7 s of it compiling, 115 s running the tests), on 4 cores shared with other builds |
| 48 | the parallel multidirectional map and set (item (4) of "Next, after release 0.6.0", the owner's correction): `include/conforma/par.hpp`, entries shared by several lock-free skip lists, one per order, freed by epoch-based reclamation; `par_map()`, `par_set()` (copies share one store); `put`, `put_new`, `add`, `remove`, `get`, `has`, `size`, `first`, `last`, `first_key`, `last_key`, `pop_first`, `pop_last` (a priority queue on any order); `walk`, `walk_back`, `walk_from`, `walk_back_from`, `walk_between`, `walk_back_between` (a `Fn` returning false stops), `keys_from`, `values_from`; `index(f)` (an order by a key function, so a map is reached from its values or from any field; at most 7, made before the first value, E0900 after) and `index_z(f)` (Z order over a struct of 1 to 16 numbers) with `within(lo, hi, f)` (a box, BIGMIN jumps); an entry enters and leaves every order by one compare-exchange; keys ordered by value, Strings by bytes, structs field by field, enums by variant then contents; a ParMap travels in messages and is refused in actor state (E0704); E0302, E0325, E0327 for misuses. Every operation but making an index is lock-free (making one waits by spinning). Measured compiled on 4 shared cores at 10^6 Int keys: put 2.0-2.8 us and get 2.6-3.7 us in a scattered order against 95-100 ns and 35-42 ns for `Map`; on 4 threads put 0.75-0.80 us and get 0.90-1.0 us a key of wall time; a box of 10^4 of 10^6 points in 2D 2.1-3.4 ms in Z order against 247-256 ms for a full walk (3D: 4.0-5.0 ms against 232-307 ms); 121 bytes an entry, 221 with one index, against 33 for `Map` |
| 47 | release 0.7.0 and a faster EC-HNSW index with the same graph and the same digits (item (2) of "Next, after release 0.6.0"): the points side by side in one cache-aligned block, Omega, tombstones and the links of layer 0 in flat arrays; `math::dot_rows` keeps the eight lanes of a sum in registers (the same order of sums) and asks rows into the cache ahead; per-thread buffers, heaps and 16-bit visit stamps; a squared lower bound of `acos` as a fused kernel lets a full beam and the diversity rule skip distances that cannot count (margin 1e-12); `insert_all` chooses links on the threads and links back one task a list in the order of the entries; `exact` sorts only the k nearest; `point_of` copies a point and keeps nothing; a saved list on layer 0 longer than `M_max0` is refused on load. Measured at 100000 entries of 32 coordinates on 4 shared cores, 0.6.0 and this build one after the other: inserts one after another 207.3 s to 61.6 s, a query 484.3 us to 114.9 us, `insert_batch` on 4 threads 131.0 s to 16.7 s, 1000 queries on 4 threads 0.095 s to 0.029 s, resident bytes an entry 616 to 539; recall@10 0.8510 both; digests of the graphs (serial, batch on 1 and 4 threads), the hits and the exact answers equal at 20000 and 100000 entries |
| 46 | a parallel fold, loops over a range without a list, and atomics (item (1) of "Next, after release 0.6.0"): `par_fold(xs, init, step, combine)` and `par_fold(range(a, b), ...)` (parts of `max(1024, ceil(n/1024))` items, decided by the count alone, folded in order and combined in order on the caller, so a result is the same bit for bit on any number of threads, Floats included); `par_for(xs, f)` and `par_for(range(a, b), f)`; `par_collect`, `par_fold` and `par_for` over `range(a, b)` written in the call make no list (the checker rewrites them to `*_range` forms); `Atomic<Int>` and `Atomic<U64>` (`atomic(x)`, `load`, `store`, `exchange`, `fetch_add`, `fetch_sub`, `compare_exchange` returning the value it saw; seq_cst, wrapping; a lock-free `std::atomic<uint64_t>` in a compiled program), shared by copies and by messages between actors; E0704 (an Atomic in an actor's state) and E0302 for its misuses. Measured compiled on 4 shared cores: the sum of i*i to 10^9 took 327-368 ms as a plain loop, 395-401 ms as `par_fold` on one thread and 152-154 ms on four; peak memory 6.7-6.9 MiB over a range at 10^7 to 10^9, against 1,031 MiB for a made list of 10^8 |
| 45 | this file: the owner's corrections after 0.6.0 (a parallel multidirectional map and set; no `.synprog`, the meaning engine stores in Conforma's own binary format) and the order of the work after 0.6.0 |
| 44 | release 0.6.0: spaces as the basis of a meaning engine (part C after 0.5.0, `src/geometry.cpp`, `include/conforma/space_file.hpp`, `src/space_file.cpp`): tags at insert or later and `nearest_where` (a scan of the tag's entries when that costs fewer distances, otherwise the filter inside the beam on layer 0), `exact_where`; concepts as caps (`insert_cap`, `set_radius`, `cap_relation`: equal, contains, inside, overlaps, touches, disjoint; gap, depth, lens; `caps_containing`, `caps_over`, `caps_under`, `caps_overlapping`, `caps_disjoint`); the graph (`neighbors`, `expand`, `graph_path`); `insert_all` and `nearest_all` on the program's threads (thread-local search state, fetch-add claims, a spin until done); `save` and `load` of a binary file of CRC-32 records with a commit record per save, a save appending what changed; `space_bytes` |
| 43 | the rest of elliptic conformal geometric algebra in the language (part B after 0.5.0, `include/conforma/ecga_ops.hpp`, `src/ecga_ops.cpp`): objects and relations a meaning engine reads (caps of the unit sphere, rounds and flats with their centre, radius, direction and location, `ga_relation` of two regions: equal, inside, contains, overlap, cover, disjoint, touching; lens, radical plane, signed distance, gap, angle); the conformal maps (sandwich, dilation about a centre, inversion, reflection, transversion, motors, rotors and boosts of the unit sphere); every grade and involution, right contraction, scalar, commutator and regressive products; inverses (of versors, and of any multivector by LU on its product matrix); exp, log, sqrt and interpolation of versors; projection and rejection. 48 `ga_` built-ins, each in the docs' table |
| 42 | the geometric algebra's kernels: sparse products (only nonzero coordinates and the result blades that can be nonzero), the compensated sums `CONFORMA_MATH_SUM_ACCURATE` / `_ACCURATE_SQRT` in `math.h` (`dot_accurate`, `norm_accurate`), base dimensions up to 10, batches `ga_apply_all` and `ga_gp_all` (part A of the geometric algebra after 0.5.0) |
| 41 | release 0.5.0: elliptic conformal geometry on the fused kernels: the operations on one value `ABS`, `SQRT`, `EXP`, `ACOS`, `ASIN` in `math.h` on every level (Vulkan runs `ABS` and hands back the others); the geometry of the spaces and the index in batches of kernels; the `ga_` built-ins of elliptic conformal geometric algebra (item 10 below, part three) |
| 40 | release 0.4.0: the math backends `gpu` and `qpu` as chains of fallback levels (`gpu`: host GPU device, Vulkan, the GPU simulated on the CPU; `qpu`: host QPU device, the QPU's circuit simulated on the level `gpu` takes); `math_backend()`; the docker target and CI job `gpu` (Vulkan on lavapipe) (item 10 below, part two) |
| 39 | release 0.3.1: faster CI. Each job keeps its layers in the registry cache `ghcr.io/svr-net/conforma-cache`; stages copy only what they read (`native`, `wasm` and `browser` compile the command without the unit tests, `CONFORMA_TESTS=OFF`); the unit tests run as one process for each processor (`tests/run_tests.sh`); `native` and `wasm` run in two parts each (`CONFORMA_SHARD`) |

Measured through `docker build`: `test`, `native` and `wasm` on the tree of pull request
38 (from 13 to 21 `wasm` ran only on GitHub, whose job log gives the count); `dist` on the tree of
pull request 12, which changed the release script:

- `test`: 351 of 351 unit tests, 84 of 84 command-line checks.
- `native`: 135 programs give the same standard output, standard error and exit status
  compiled as in the interpreter; the 2 programs of `tests/native/compiled/` (a recursion
  without an end, and calls to C++) give the output their `.expected` holds, natively and
  in WebAssembly; the library of `tests/native/exported/`, called from C natively and
  from JavaScript in Node.js, gives the output its `.expected` holds.
- `wasm`: the same programs but two, compiled to WebAssembly with Emscripten 3.1.6 and run
  by Node.js 18.19.1, give the same as in the interpreter; `tests/native/par_collect.conforma`
  and `tests/native/vectors_threads.conforma` are left out (they set `threads: 4`, and a
  WebAssembly program has no pool of threads).
- `par_collect`, compiled, in docker on 4 cores: the Collatz steps of 1 to 3,000,000 took
  665 ms with `threads: 1` and 203 ms with `threads: 4` (3.3x), best of three, the same
  output (`counts = par_collect(range(1, 3000001), steps)`, then its length, `largest` and
  `sum`; the program is not kept in the repository).
- `dist`: the tarball is made (3.7 MB; `bin/conforma` 4.9 MB, statically linked), then on
  Debian 13: 35 checks with no compiler on the system, 7 examples built with its g++
  14.2.0 and compared, 29 checks of the release script against a stand-in for `gh`.
- On GitHub, all eight targets passed on that commit (a pull request is merged only then).
- Release 0.2.0 on GitHub: made by the run on `main` after pull request 11 (commit
  7994c14), with the notes of `## 0.2.0`, and published **without files**: every docker
  target of that run passed, then the release job failed at the first upload with "gh:
  Cannot upload assets to an immutable release. (HTTP 422)". Pull request 12 is the fix.
- Release 0.2.1 on GitHub: made by the run on `main` after pull request 12 (commit
  9347fe7), every job green. The release job's lines: "a draft on this commit ...,
  published once it holds the files", two "attached ...", then "released on this commit".
  The release is immutable and holds `conforma-0.2.1-linux-x86_64.tar.gz` (3,787,908
  bytes) and its `.sha256`; the tag v0.2.1 is on 9347fe7. Downloaded and unpacked on
  Debian 13 in docker, with no compiler there: the checksum matched, `conforma --version`
  printed `conforma 0.2.1`, and `examples/actors.conforma` printed what
  `examples/actors.expected` holds.

Not verified, as `README.md` also says: the AVX2 kernel (`-DCONFORMA_SIMD=ON`), the
WebAssembly flags of the library (`-DCONFORMA_WASM=ON`), and the items under "Not
measured" in the README.

### Work that is not on `main`

**Test coverage to 100% (resumed after release 0.7.0, when the owner asked for it again).**
The target, as decided: 100% of the lines and functions of `src/` and `include/`, measured by
gcovr with `--exclude-noncode-lines`; code that cannot run in CI's docker (a real GPU behind
Vulkan, a real QPU host) is excluded with a `GCOVR_EXCL` marker and its reason; branches are
measured, not aimed at; a line no test can reach is removed, not excluded. The files are
shared out in groups, each written by its own session on a branch `claude/coverage-<x>`:
group D (quantum, geometry, pack, the math files, ecga, space_file) is merged in pull
request 53, group B's interop, stdlib and value files in pull request 54 (with most of
`engine.cpp`), group A (the checker, lexer and common) in pull request 56, group C (the parser, IR,
the C++ back end, wasm) in pull request 57, the rest of group B (`engine.cpp`) in pull
request 58, and `actor.cpp` (group D's second part) in pull request 59; the docker target `coverage`, the CI floor and the four fixes to `main.cpp` below are in
pull request 56 (the rest of `main.cpp`, but one line, in pull request 63), and `par.hpp` with the ParMap part of `native.hpp` can start now that the ParMap
append-in-place work is merged (pull request 55). Look for those branches before starting a group again. What was
learned before the pause:
- A coverage target (CMake build type `Coverage`: `-O0 -g --coverage
  -fprofile-update=atomic`; gcovr from Ubuntu's packages) measured 91.1% of the lines of
  `src/` and `include/` (19,315 of 21,196), 88.0% of functions, 55.6% of branches, before
  any test was added. The most lines left: `engine.cpp` 562, `typecheck.cpp` 391,
  `value.cpp` 129, `ir.cpp` 116, `main.cpp` 102, `codegen.cpp` 84, `quantum.cpp` 79,
  `pack.cpp` 78, `actor.cpp` 77, `parser.cpp` 74.
- Compiled programs must not link the instrumented library unless they are compiled with
  `--coverage` too (else `__gcov_init` is undefined). To count `native.hpp`, compile them
  through a wrapper: `g++ "$@" -O0 --coverage -fprofile-update=atomic -dumpdir <a fresh
  directory>/`, set as `CXX` for `cli.sh` and `native.sh`, and run gcovr with that directory
  as a search path and `--gcov-ignore-errors=source_not_found
  --gcov-ignore-errors=no_working_dir_found` (the generated `.cpp` is deleted). One more
  file that only includes `native.hpp`, compiled with `-fkeep-inline-functions`, makes the
  inline functions no program calls count as missing.
- At `-O0` the crypto programs of `tests/native` need more than 120 s: `native.sh` should
  take its time limit from a variable.
- About 130 of the missing lines are a lone `}` reached only when an exception unwinds;
  gcovr's `--exclude-noncode-lines` drops them.
- Bugs found in `src/main.cpp` while writing the tests (fixed in a branch that was never
  run, so fix them again): `fmt --write` truncates the file when the write fails and still
  exits 0; `export-qasm -o` does not check its write; a directory given as the program is
  read as an empty program; `build` leaves its `.cpp` and `.h` behind when it stops early.

**Where to look** for other work: the earlier session could
push to one branch only, `ccr-775d47c4-dq9w4i`:

    git fetch origin ccr-775d47c4-dq9w4i && git log --oneline origin/main..FETCH_HEAD

If that branch exists and is ahead of `main`, **its `HANDOVER.md` is newer than this one:
read that one first**, and continue from its commits.

### The WebAssembly target, as it was built

`conforma build --target wasm program.conforma -o program` gives `program.wasm` and
`program.js`, run by `node program.js [arguments]`.

- The translation unit is the one a native build compiles (`codegen::emit_cpp`);
  Emscripten's `em++` compiles it (`-O2`) and links it (`-O1`) with the runtime compiled
  for WebAssembly (`lib/wasm/libconforma.a`, built by two `em++` commands in the
  `Dockerfile`, not by CMake; `cmake --install` does not install it, so the release
  tarball has no WebAssembly runtime). Code: `src/wasm.cpp`, `src/wasm.hpp`,
  `tests/test_wasm.cpp`, the `wasm` mode of `tests/native.sh`.
- C++ exceptions are WebAssembly's own (`-fwasm-exceptions`); files and the standard
  streams are the machine's (`-sNODERAWFS=1`); `-sWASM_ASYNC_COMPILATION=0`, because
  Node 18 could not load the module file otherwise.
- The end of `program.js` runs the module on a thread with a 128 MiB stack, so that
  calls nested too deep are stopped by the check in `native::enter` with the line, not
  by the JavaScript engine.
- One thread only: `system { threads: N }` is refused when the program is built (E0801),
  `--threads N` when it is started (exit 2).
- Emscripten 3.1.6 with clang 15, from Ubuntu 24.04's packages: its standard library has
  no `operator<=>` for `std::string` (so `ActorId` orders itself by hand), and it never
  calls a `main` that takes arguments (a weak `main` in `src/engine.cpp` hands over).
  The whole library is compiled with it, and two things that g++ and newer clang take
  fail there (found in pull request 19): a lambda that uses a name from a structured
  binding (`for (const auto& [name, type] : ...)` then `[&] { ... name ... }`), and
  `std::size_t{1} << 40`, since `size_t` is 32 bits in WebAssembly. Nor has it
  `std::bit_cast` (found in pull request 22: `float_bits` copies the bytes with `memcpy`,
  `conforma::float_bits` in `src/common.cpp`). Local `test` and `native` do not see
  these; `docker build --target wasm-build` does, in a few minutes.
- Fused multiply-add (found in pull request 23): clang contracts `a * b - c` into one
  multiply-add by default (`-ffp-contract=on`), which rounds once. Emscripten's did so
  where it worked a constant out: `big * 10.0 - big * 10.0` with `big = 1e308` gave -inf
  in WebAssembly and not a number in the interpreter. g++'s default (`-ffp-contract=fast`)
  allows the same where the machine has the instruction (`-mfma`, ARM; not measured). Everything is now compiled with `-ffp-contract=off`:
  a program by `conforma build` (`src/main.cpp`), the library and the interpreter by CMake
  (`conforma_configure`), and the `direct` and `wasm-build` targets of the Dockerfile.
  `tests/native/number_functions.conforma` has the case that showed it.
- Not verified: other versions of Emscripten and Node.js, a whole program (not a
  library) in a browser, a pool of threads, speed against native beyond `bench/`.

What the library still lacks because the language lacks it (found while writing the
modules): a function cannot be declared on a type of the language (`def Map.keep<K, V>`
is E0321), so the map and list helpers are plain functions; there is no
pair type and `for` does not walk a map; the built-in `abs` takes only Int and Float;
`conforma fmt` drops a comment written between the fields of a struct; with a module
imported by name, its plain functions are not reachable as `x.name()`.

## What comes next, in order

Each item removes a limit listed in `README.md` under "What it is not yet"; when an item
merges, that list is edited in the same pull request.

**Next, after release 0.6.0 (the geometric algebra and the EC-HNSW basis are done), in
order:** (1) a parallel fold, loops over a range without a list, and atomics (done in pull
request 46; left: `for x in range(a, b)` still makes a list where `a .. b` does not, the
method form `range(a, b).par_fold(...)` is not read, only Int and U64 atomics, and an
Atomic in a message to an actor whose state is kept in a store is not verified);
(2) the speed of the EC-HNSW index (done in pull request 47: an insert from about 2.1 ms to
0.62 ms and a query from 484 to 115 us at 100000 entries, same graph and digits; left:
storing rows in chunks to bound the doubling slack, an AVX2 path, the `search_layer_tagged`
change, the speed of custom route metrics, and the README's bench table at 20000 points);
released as 0.7.0 with pull request 47;
(3) the write-ahead log of actor state, so a killed process loses nothing it acknowledged
(done in pull request 50: `durability: "flush" | "sync" | "none"` and `log_bytes`; left:
each message packs the whole state, a changed map field is logged whole, a checkpoint
writes snapshots on the thread that triggers it, tells from `par_for` bodies on pool threads
are not held, and two processes on one store are not prevented);
(4) a parallel multidirectional map and set (the owner's correction above, which replaces
"a map sorted by its keys" in item 2 below), and a priority queue (done in pull request 48:
`ParMap`, `ParSet`, `ParIndex`; left: its speed on one thread, 20 to 60 times behind `Map`,
and 121 bytes an entry against 33, with a walk downwards a search a step (pull request 51:
chunks of 64 keys, one thread about 3 times faster, walks 4 to 20 times, 87.5 bytes an entry;
ascending puts on 4 threads slower, 608-661 ns against 238-269, fixed in pull request 55 by
appending in place: 43-150 ns); a ParMap in the
state of an actor, refused even without a store; an index made after the first value);
(4a) the EC-HNSW index's router channels by grade, the owner's design after release 0.8.0
(done in pull request 60: `channels: grade`; left: what meets a new entry is found by inner
products of the objects' own coordinates, not the meet and outer products of `ecga`; a new
circle tests every point, and a sphere no sphere holds every entry no sphere holds; no
tangent objects, flat points, or entries made where two objects meet; pairs and circles
stay where they were made when their points move; `insert_all` makes points only; `nearest`
routes the points' channel; walks along a level are `neighbors(S, name, layer)`, whose
links stay in their channel)
(see "What the owner asked for"): a channel each for points, point pairs, circles and
lines, spheres and planes, each a stack of levels like a skip list whose express lanes are
chosen by a rule of the entry (its key, not a random draw), so the same entries always give
the same channels; links between channels where objects meet (a point on a circle or a
line, a point inside a sphere or on a plane, a point pair on a circle) found by the
incidence and meet of the geometric algebra on the fused kernels; and walks that start at
any entry of any channel and go finer or coarser (down or up a level), across to the
channels of other grades through the objects the entry meets, and along a level either
way; with nearest search in a channel, a search that starts in one grade and answers in
another, saving and loading like the rest of a space, and batches without locks;
(5) WebAssembly threads,
files in the browser's storage (OPFS) and calls from a worker (item 7 below); (6) the math
still outside the fused kernels and the GPU's own `SQRT`, `EXP`, `ACOS`, `ASIN` (item 10
below); (7) the geometric algebra's gaps (the log of a versor of more than two planes, the
half turn, the general inverse's speed at n = 10); (8) the copies left in compiled
programs (item 9 below); (9) complex amplitudes and control of the heap; then the network
transport and module, test coverage to 100% (resumed: see "Work that is not on `main`"), and a compiler that
writes machine code itself. Writing `.synprog` from Conforma is not on the list: the
meaning engine stores what it keeps in Conforma's own binary format.

**First, by the owner's instruction after release 0.5.0: the elliptic conformal geometric
algebra, and nothing else, until it is complete** (see "What the owner asked for"). Two
parts were started at once after 0.5.0: (A) the kernels: sparse products (only the nonzero
coordinates and the result blades that can be nonzero), more dimensions than 6, batches
(one versor applied to many points in one kernel), and a compensated sum in `math.h` for
the sums that cancel (the inner product of close points); (B) the functions: every grade
and involution, right contraction, scalar, commutator and regressive products, inverses,
exp, log and sqrt of versors, projection and rejection, the sandwich with the grade
involution, conformal objects from points and their readouts (centre, radius, direction,
location, the points of a point pair, the angle between objects), and the conformal maps
(dilation about a centre, inversion, reflection, transversion, motors; rotations and
boosts of the unit sphere). Look for them under "Where the work stands" first.

(A) merged in pull request 42 and (B) in pull request 43. Left of (B): the logarithm of a
versor of more than two planes, the half turn (refused), and the general inverse above n = 6
(an LU of 2^(n+2) rows: not measured there). (C), the EC-HNSW index with everything around it,
merged in pull request 44. Its measurements (100000 entries of 32 coordinates, on 4 shared
cores, rough) are in `CHANGELOG.md`: one insert after another 273 s, recall@10 0.851,
519 us a query; `insert_all` 177 s on four threads; `nearest_all` 0.315 s for 1000 queries
on four. Left: inserts are slow (about 2.7 ms each at that size) and the query time before
and after this change was measured at different loads (769 and 932 us); the scan of a
rare tag was not timed at that size. Released as 0.6.0 with pull request 44.

### 1. Traits and bounds on type parameters

**Done in pull requests 6 (step A) and 13 (step B).** A function with type parameters is
a pattern: for each set of types it is used with, the checker makes a copy with the types
put in (`largest<U8>`) and checks that copy (`typecheck.cpp`: `bind`, `put_types`, the
code that builds `made` and pushes it to `fresh`). Before step B, a body could do with a
`T` whatever the types it was used with could do, and a generic function that was never
called was not checked. Nothing is dispatched at run time, and that stays so.

Designed in two pull requests (a recommendation; the owner has not ruled on it). **A is
done** (`trait`, bounds on functions, structs and enums, `Ordered` and `Number`, E0324;
see "Traits" in `docs/language.md`). **B is done**; how it was built is after its plan.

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

**B as it was built** (`typecheck.cpp`: `check_pattern`, `check_pattern_here`,
`standin_operator`, `standin_of`, `standin_has`):

- Each pattern is checked once, before the bodies of the program, on a copy of the
  checker's state (`Impl work = *this`), which is then dropped: nothing made there
  reaches `ir.cpp` or `codegen.cpp`. Only its errors come back, recorded in
  `instance_reports` (the flag `once`), so that the copies made for real types do not
  report them again. `info.expr_types` is moved out before the copy and back after, so
  that it is not copied.
- A type parameter `T` is a stand-in struct named `T$` with no fields (no program can
  write that name; `plain_name` shows `T`), registered with the functions of its traits
  (`T$.area`, `Self` put to `T$`). `standins` maps a stand-in to its traits. A parameter
  of type `Fn(...)` keeps its type, with no effects.
- On a stand-in: `Ordered` gives `< <= > >=`; `Number` adds `+ - * /` and unary `-`, and
  takes whole-number literals 0 to 127; `Integer` (new) adds `% & | ^ << >>` and `~`.
  Both sides of an operator have the same type; a shift count is any whole number.
  Building a value of a stand-in (`T(...)`) is E0302, reading a field E0304, a function
  its traits do not have E0300 (the hint names a trait that has it). A stand-in may be a
  map key; a use with a type that cannot be one is reported in the copy for real types.
- The `fn`s lifted in the pattern's body are checked with it; other patterns it calls
  are not (each is checked at its own declaration).
- Bounds added in `src/stdlib.cpp`: `Ordered` on `sort`, `sorted`, `is_sorted`,
  `lower_bound`, `binary_search`, `largest`, `smallest`, `clamp`; `Number` on `sign`,
  `ipow`, `sum`, `product`; `Integer` on `gcd`, `lcm`.
- Found on the way and fixed: a `fn` took copies only of the names it read, not of a
  function variable it calls, so `fn(x) => f(f(x))` with `f` a variable of a function
  type failed with "there is no function named `f`" (since pull request 9).
  `outside_names(..., calls)` and `taken_names` take them.
- What it costs, measured with the binary of the `cli` target on the session's machine:
  `conforma check` of a program that imports all six library modules (50 functions with
  type parameters) took 8.5 ms (median of 30 runs) with step B, against 5.9 ms with a
  build from before it (pull request 9). Each pattern copies the checker's state once;
  one copy for all patterns would cost less, and was not tried.

### 2. Functions kept in variables and fields

**Done in pull request 9.** See "Functions kept as values" in `docs/language.md`. As it
was built:

- A function value is a function plus copies of the variables it reads, taken when the
  value is made: from the name of a function, from a `fn`, from the function handed to
  the pattern around it, or from a function with type parameters where the place says
  the types. What cannot be kept is E0325.
- Effects are part of the type; `with` after a function type belongs to it, and
  parentheses group a type (`def make() -> (Fn(Int) -> Int) with io`).
- A call of a value (`f(x)`, `s.field(x)`, `xs[i](x)`, `f(1)(2)`) is
  `Expr::Kind::Apply` after the checker; `calls_value` turns `f(x)` into one when `f` is
  a variable of a function type.
- A variable that holds a function, handed to a pattern parameter: one made function
  per function type, `call#<type>`, calls through the value.
- A `fn` handed to a function gets the effects its body has (`effects_of`, a quiet check
  of the body that puts back the state of the statement around it), no longer every
  effect of the function around it.
- Code: `include/conforma/ast.hpp` (`Type::Kind::Fn`, `Expr::Kind::Apply`,
  `ProgramInfo::fn_values`), `src/typecheck.cpp` (section "functions kept as values";
  `holds_fn`, `travels`), `src/ir.cpp` and `src/engine.cpp` (`MakeFn`, `CallValue`;
  `FnV` and `FnBlock` in `include/conforma/value.hpp`), `src/codegen.cpp` (`make_fn`,
  `cf::Fn` in `include/conforma/native.hpp`, a `std::function` without locks).

Not done: a kept function in a message between actors (it would need the function's
name and its copied values packed), and a call through a value made as fast as a direct
call (not measured).

### 3. Release 0.2.0

**Done in pull requests 11 and 12** (put before item 1 step B by the session that wrote
this: eight pull requests of features waited unreleased since 0.1.0). 0.2.0 was published
without its build; 0.2.1, the same language, carries it. What is left is the check under
"Where the work stands". Item 1 step B followed in pull request 13, and the first pieces of item 4 in pull requests 14 (a condition on a case), 15 (patterns inside patterns), 16 (private fields), 17 (actor state in a store), 18 (packages and nested modules) and 19 (`|` inside a pattern). **Next is the rest of item 4.**

### 4. After that

The owner's instruction of 2026-12-19: "Conforma should address the issues the meaning
engine facing now not to enforce them." A survey of the meaning engine (`svr-net/meaning`,
`src/`: 43,378 lines in 24 files; read only, nothing changed there) against Conforma
ranked what the engine uses that Conforma lacks. The engine uses no networking, so these
come before a network transport, in this order:

1. A parallel kernel: **done in pull request 20** (`par_collect`, below). Still missing for
   the engine's `parallel_for`, `fused_for` and `ordered_for` (about 100 places in 11
   files): a loop that folds as it goes (a parallel `fold` with an associative step),
   loops over an index range without making a list, and atomics.
2. Containers: structs as keys of a map and a set: **done in pull request 21** (below).
   Still missing: a map sorted by its keys (with range reads: first, last, the keys
   between two), which needs a list insert or a tree in the library.
3. Numbers: the functions are **done in pull request 22**, the type F32 **in pull request
   23**, the types I128 and U128 **in pull request 24** (below). Nothing is missing here.
4. The library: SHA-256, SHA-512, HMAC and CRC-32 are **done in pull request 25**;
   directories, `stat` (`is_dir`, `modified_ms`, `file_size`), environment variables and
   random bytes **in pull request 26**; Ed25519 **in pull request 27**; DEFLATE, zlib and
   gzip **in pull request 28**; JSON **in pull request 29** (below). Nothing is missing
   here for the engine's own needs.
5. Constant lists and maps; arrays of a fixed length. Constant lists are **done in pull
   request 32**, map literals and constant maps **in pull request 33**, arrays of a fixed
   length **in pull request 34** (below). Nothing is missing here.
6. Calling C++ (`extern`): **done in pull request 35** (below).
7. A browser build: functions exported to JavaScript, a loader, threads, OPFS (the
   engine has about 45 C exports, `meaning.js` and `qpu.js`). Part one, functions that
   C and JavaScript call (`export def`, `conforma build --lib`), is **done in pull
   request 36** (below); (a) a library run in a browser **in pull request 37** (below).
   The rest, after item 10: (b) files a library keeps in the browser's storage (OPFS), not in memory;
   (c) a pool of threads in WebAssembly (`-pthread`, a `SharedArrayBuffer`, which a page
   gets only with cross-origin isolation); (d) a call that does not block the page (the
   library in a worker, the functions giving promises).
8. Moves at the last use in the C++ back end: **done in pull request 30** (below).
   Reading 6.4 MB of JSON went from 436-459 ms to 162-175 ms.
9. Copies left in the compiled program: **done in pull request 31** for loops over
   `bytes(s)`, `keys(m)` and `values(m)`, and for the digits of a Float (`shortest`,
   below). Writing 6.4 MB of JSON went from 177-199 ms to 66-75 ms (Python's C writer:
   68 ms). Still open, found by reading what `conforma emit-cpp` writes:
   there is no built-in that adds a string's bytes to a `Bytes` (`out.append` takes one
   byte, so `std:json`'s `put` appends byte by byte); a part of a variable read for the
   last time is not moved (`node = node.next` copies `next` out first), nor the value a
   `match` looks into, into the names its case gives, when the variable is not read
   again, nor the left side of a String `+` (`s + t` could reuse `s`'s buffer). Reading
   the 6.4 MB takes 162-175 ms against Python's 98 ms.
10. **Part one done in pull request 38** (see "Fused math kernels" below); **part two
   done** (see "The math backends `gpu` and `qpu`" below): the chains `gpu` and `qpu`
   on `include/conforma/math.h`, with their fallback levels; **part three done in pull
   request 41** (see "Elliptic conformal geometry on the fused kernels" below). **Next**:
   the math still outside the kernels (the Simpson sum of `PathIntegralConformalMetric`,
   the scalar `cos`, `sin`, `cosh`, `log` of a rotor's or a dilator's parameter), and the
   GPU's own `SQRT`, `EXP`, `ACOS`, `ASIN` with the CPU's digits (today handed back). The owner's
   instructions of 2026-12-19: "Any math goes to optimised fused kernels with Injectable
   CPU, GPU and QPU backends", and "Optimise fused kernels by using vector enroll and
   matrix tailing and make fuused kernels shearable across backends" (read as: unrolled
   vector lanes, tiled matrices, one description of a kernel for every backend). What was
   there before part one:
   the quantum machine already takes a backend registered by name through the C ABI
   (`conforma_backend_vtable` in `include/conforma/interop.hpp`; built in: `statevector`,
   `density`), and so do a space's metric and embedding; `par_collect` shares a loop out
   on `KernelPool` (`include/conforma/kernel.hpp`); the numeric kernels of the spaces are
   the namespace `kernels` of `include/conforma/geometry.hpp` (`dot`, with an AVX2 version
   behind `-DCONFORMA_SIMD=ON`, not verified). What is missing: (i) one table of numeric
   kernels (a vtable like the quantum one: dot, axpy, scale, norms, the distances of one
   vector to many, a matrix by a vector, reductions, the products of the conformal
   algebra) that every math path of the interpreter, the compiled program and the spaces
   calls, with the CPU kernels built in and a GPU or another CPU set registered by name
   (`system { math: "name" }` or the C ABI), and the quantum backends kept as the QPU one;
   (ii) fusion: an expression over vectors and lists (`a * x + y`, a map then a sum)
   compiled into one pass of one kernel, with no list in between; (iii) the same digits
   whichever CPU backend runs, in the order the language defines (a backend that sums in
   another order says so, and the tests give its tolerance). No GPU is in the docker
   stages, so a GPU backend can only be built against the C ABI and run on a CPU stand-in
   here; on a GPU it stays not verified.

After them: a network transport for actors and a module for the network. Actor state
in a store has a write-ahead log since pull request 50 (see "Actor state in a store" below).

**A condition on a case: done in pull request 14** (`Circle(r) if r > 2.0 => ...`). As it
was built: `MatchArm::guard` in `ast.hpp`, read by the parser after the patterns and
printed by the formatter; the checker reads it with the names of the case bound, needs a
Bool (E0302), and leaves a case with a condition out of the cases that cover the value
(`seen`, `wildcard`), so such a case stands before the case of its variant without one
(E0311 after it). The IR tests it after binding the names and jumps to the next case when
it fails. The C++ back end keeps its `if` / `else if` chain for a `match` without
conditions; with one, each case is an `if` of its own, tried in turn, and the case that
runs ends with `goto` to the end of the `match` (a statement) or `return` (an
expression, which ends with `__builtin_unreachable()`).

**Patterns inside patterns: done in pull request 15** (`Some(Circle(r))`, `Add(Num(0), x)`,
`Ok(1 .. 10)`, `Some(Some(true))`). As it was built:
- `ast::Pattern` holds `held` (one pattern per value the variant holds) and `name` (a name
  at a place inside the parentheses); `MatchArm::binds` is gone, `MatchArm::names()` gives
  the names of a case. The parser reads a pattern at each place; the formatter prints it.
- A name inside the parentheses is the variant of that name where the value there has one
  (`Dot` in `Some(Dot)`), and names the value otherwise. The checker settles it
  (`check_inner`), by the type of the place. The Namer gives such a name the variant's
  program name when it is one of the file's own renamed variants (`ModuleNames::variants`),
  so that the case's body reads it by the same name either way.
- Coverage (`typecheck.cpp`, "what the cases of a `match` cover"): a case that looks inside
  its variant does not count as covering the variant on its own. Its places go as a row
  into a table per variant (`partly`); `of_use` says whether a row takes a value no row
  above it takes (else E0311 "never reached"), and `not_taken` gives a value no row takes,
  printed in the "no case for" message (`Some(Dot)`, `Ok(_)`). Values and ranges of numbers
  and Strings never cover their type: only a name or `_` does.
- The IR tests a pattern with `test_pattern`: the tag first, then each value the variant
  holds (`Part`), so a value is read only from the variant it is in. The C++ back end
  builds the same test as one `&&` chain (`pattern_cond`), and binds each name to the
  expression that reads it.
- `|` inside the parentheses and a case with `|` that names values: done in pull
  request 19 (below).

**Private fields: done in pull request 16** (`struct Tally { private counts: Map<String,
Int>, ... }`). `ast::Param::is_private`, read by the parser in front of a field's name
(a field may still be named `private`), printed by the formatter. The checker compares the
file of the place that reads (`check_expr`, `Field`), changes (`check_place`, `Field`) or
builds (`construct_struct`) the struct with the file of its declaration (`StructInfo::decl`,
also for an instance of a generic struct): E0326 when they differ. A generic function keeps
the file it is written in, so the library's own generic functions reach the library's
private fields. Nothing changes after the checker: the field is an ordinary field in the
interpreter and in C++. `print`, `==` and `pack` show and compare every field.

**Actor state in a store: done in pull request 17** (`system { store: "state" }`,
`conforma run --store DIR`, `--store DIR` on a compiled program); its write-ahead log in
pull request 50 (row 50 of the table above; the files' format is in `docs/language.md`).
As it was built in pull request 17:
- The form of a stored state (`save_state` / `load_state` in `src/value.cpp`): the text
  "conforma state 1", the number of fields, then per field its name, its type as text, a
  64-bit hash of its shape, and its value, each written by `serialize`. The shape
  (`state_shape` in `src/pack.cpp`) spells a type out, structs and enums included, down
  to their fields and variants (`@depth` for a recursive one), so a struct that changed
  is told apart from one that did not. `state_fields` gives the fields of an actor in
  the order they are declared; the IR keeps them in `ActorCode::fields`, the C++ back end
  in `ActorEntry::fields`.
- Reading a stored state: a field the program no longer declares is skipped; a field it
  declares and the file does not hold starts from its initializer (the interpreter's
  `on_activate` runs only the missing ones; a compiled actor's `init(ctx, restored)`
  takes which fields were read); a field whose type text or shape differs throws, and
  the activation fails with that message (E0900 at the `ask`).
- `ProgramStore` (in `src/engine.cpp`) sends the runtime's own actor types (the
  coordinator, routers, entities, queries, the quantum executor, console, trace) to
  memory and the program's actors to a `FileSnapshotStore` (`Type@key.snap`, written to a
  `.tmp` file and renamed). The directory is made at the start; a store that cannot be
  made is an error at the `store` setting, or at the start for `--store`.
- `Engine::close()` passivates every active actor and saves it (`ActorSystem::shutdown()`
  now returns the actors whose state was not saved); `conforma run` and `native::run`
  call it before they exit, and each failure is E0900 "the state of X/key was not
  saved: ...", with exit status 1.
- The checker: `store` must be a non-empty string (E0306 with a hint).
- Tests: `checker.the_store_of_the_actors_is_named_by_a_string`; in `test_engine.cpp`
  three (a second run continues from the first, a changed program reads the state as it
  is now, `--store` and the failures of `close`); `tests/native/actor_store.conforma`
  (also run by `wasm`); `tests/cli.sh` (6 checks) runs the example of `docs/language.md` twice, `--store`, and a
  changed field type.
- Not done: messages are not logged, so a process that is killed loses what changed
  since an actor was last written; one process at a time uses a store (nothing stops a
  second one); there is no way to name the file of one actor or to list a store.

**Packages and nested modules: done in pull request 18.** As it was built:
- `src/parser.cpp`, "packages":
  - `read_manifest` reads `conforma.package` line by line (`name`, `version`,
    `needs NAME VERSIONS`, `#` notes): no JSON and no TOML.
  - `takes(wanted, version)` is the version rule: caret as in Cargo, `=` exact.
  - `Packages` finds the program's package the first time an import names one, from the
    starting file's directory upwards (`std::filesystem::absolute` gives how far up it
    may go). It then reads every package needed, transitively, from `packages/NAME`
    beside the root manifest, and checks every `needs` line against the version found.
    So a manifest above a program that names no package is never read.
  - Each problem is E0215 at the import that first named a package; the message names
    the manifest and its line.
- `load_program`:
  - each pending file carries its package (-1 for the program's own);
  - `name:path` resolves against that package's own name or its needs.
- Nested names, in the Namer:
  - `module_in_front` follows a chain of `.`s through `ModuleNames::aliases` of each
    file; `nested()` refuses an alias in `ModuleNames::hidden` (a `private import`).
  - Types and trait bounds with dots (`geo.shapes.Circle`) go through `module_path`;
    the parser takes any number of dots in a type or a bound.
  - `ImportDecl::is_private` is parsed and printed; `private import "x";` without `as`
    is E0214.
- Tests:
  - `engine.a_program_reaches_the_files_of_the_packages_it_needs` and
    `engine.the_packages_of_a_program_are_checked_against_what_it_needs` (an in-memory
    disk under `/w/app`);
  - `format.imports_of_packages_and_names_through_modules_are_printed_as_they_are_written`;
  - `checker.a_private_import_names_the_file_it_imports`;
  - `tests/native/packages.conforma`: `tests/native` is a package with
    `packages/geometry` and `packages/text` beside it, so it is compiled, run and run
    as WebAssembly like the others;
  - `tests/cli.sh` adds 3 checks.
- Not done:
  - nothing fetches packages (no registry, no network);
  - a program holds one version of each package (no two versions side by side);
  - there is no lock file: the versions in `packages/` are the ones used.

**`|` inside a pattern, and names in a case with `|`: done in pull request 19**
(`Some(1 | 2)`, `Some(Circle(_) | Dot)`, `Circle(r) | Ring(_, r) => r`). As it was built:
- `ast::Pattern::either` holds the choices at a place written with `|` inside
  parentheses; only `MatchArm::written` holds such a place. The parser
  (`parse_inner_pattern`, `ways`, `expand`) makes of each written pattern one whole
  pattern per choice, into `MatchArm::alts`, so the checker, the IR and the C++ back end
  read whole patterns only, as before. `kMostWays` (256) bounds the ways of one case
  (E0311 from the parser past it). The formatter prints `written` when it is there.
- The checker checks each way on its own (`patterns` in `check_match`), then
  `same_names` compares its names with the first way's: the same names, each of one type
  (by `Type::str()`), else E0311. A way that the ways and cases before it take is E0311
  with the way written out (`way_text`). `once_in_case` reports a problem in a part the
  ways share once.
- The IR gives the names of a case with several ways registers of their own
  (`move_to_fresh` for the first way, `Move` into them for each later one). The C++ back
  end (`case_cond`) binds each name to `(way 1) ? read 1 : (way 2) ? read 2 : read 3`;
  each test only reads the value, so reading it again changes nothing.
- Tests: `checker.a_case_takes_one_of_several_values_at_a_place_and_each_way_names_the_same_values`,
  `format.a_case_with_several_values_at_a_place_is_printed_as_it_is_written`,
  `tests/native/match_ways.conforma` (interpreter, native and WebAssembly), and a
  program in `docs/language.md`. The comment of one check in
  `checker.a_case_looks_inside_the_value_a_variant_holds` was changed (the check is the
  same: `Some(Circle(r)) | None` is still E0311, now because only one way names `r`).
- Not done: a way is a whole copy of the pattern, so a case of many ways repeats its
  tests (at most 256); the tests are not merged into a decision tree.

**`par_collect`: done in pull request 20** (`par_collect(xs, f)` of `std:list`). As it was
built:
- The library writes it in Conforma with `collect`'s loop, so the interpreter, the types
  of a `fn` handed to it and the instances are those of any function of the library.
  `FuncDecl::kernel` marks it; `library_for` (`parser.cpp`) sets the mark when it parses
  `std:list`, so no program declares a kernel; `copy` keeps it in the instances.
- The checker (`check_kernel`, run once every instance has been checked) looks at the
  function each kernel instance was handed (`fn_bindings`): its effects must be none, it
  lends no variable (a `fn` that changes a `var` around it), and `KernelLook` walks it and
  every function it calls for `print`, qubits and gates, and calls through a function
  value (`Apply`). A function kept as a value (`call#...`) is refused outright. E0327,
  told at the call that made the instance.
- The C++ back end (`kernel_body`) compiles the instance as one call of
  `cf::par_collect<U>(ctx, xs, [&](cf::Ctx& ctx, const T& x) { return f(x); })`; the
  expression `f(x)` is compiled as in the loop. `cf::par_collect` (`native.hpp`) writes
  each result to its item's place (a Bool to a byte of its own) through
  `Ctx::parallel`, which runs on one thread unless the engine overrides it.
- `KernelPool` (`kernel.hpp`, `kernel.cpp`): `threads - 1` threads of its own and the
  caller; a loop takes the pool by compare-exchange, parts are claimed by fetch-add,
  idle threads sleep on a `Signal`; a loop that finds the pool taken (from inside a part,
  or from another actor's thread) is left to its caller. Of parts that throw, the one
  that starts first is rethrown, after every thread has left. The engine makes the pool
  in `run_native` when `threads` is above 1; `NativeCtx::parallel` gives each thread of
  the pool a `NativeCtx` of its own (its own stack limit).
- `cf::Box` makes its value on first use by compare-exchange, so threads that read one
  value at once do not race.
- Tests: `library.par_collect_gives_what_collect_gives_in_the_order_of_the_items`,
  `library.par_collect_takes_a_function_that_gives_a_value_and_does_nothing_else`,
  `kernel.a_loop_is_shared_out_and_each_item_runs_once`,
  `kernel.the_error_told_is_that_of_the_first_part_that_throws`,
  `kernel.a_loop_started_while_the_pool_is_busy_runs_on_its_caller` (these three also
  under ThreadSanitizer in `tsan`), `tests/native/par_collect.conforma` (`threads: 4`;
  native against the interpreter; left out of the WebAssembly comparison, which refuses
  a pool of threads), and a program in `docs/language.md` (no pool: every target).
- Not done: a parallel fold; loops over a range without a list; a function kept as a
  value handed to `par_collect` (refused, as what it does is not known before the run).

**Map keys, `Key` and `std:set`: done in pull request 21.** As it was built:
- The checker (`key_parts`, `composite_key`, `pending_keys` in `typecheck.cpp`): a key
  that is an integer, a String or a Bool is taken where `Map<K, V>` is written, as before;
  one that is a struct, an enum, an Option, a Result or a List is recorded and looked at
  once every type is declared (a field may name a struct declared further down), at the
  end of `run`. E0302 names the part: "`Event` holds a Float: the field `level` of
  `Reading`". A name that stands for a type is still taken as a key, unasked; the error,
  if any, comes where the type is put in.
- `Key` is a trait of the language (`builtin_trait`, `has_builtin_trait`): `key_parts`
  decides it, and every `Integer` has it. `std:set` asks for it on `Set<T: Key>` and on
  each of its functions, so `Set<Float>` is E0324 where the program writes it, not an
  error inside the library.
- The interpreter (`ValueKeyHash`, `value.cpp`) hashes a record by its tag and fields, a
  list and Bytes item by item, with `hash_join` (`map.hpp`). Equality was already part
  by part. The order of a map is the order of insertion, so a hash never shows.
- Compiled code: `cf::key_hash` (`native.hpp`) takes strings, Bools, integers, Bytes,
  lists, Options, Results and `cf::Box`; for a struct or an enum of the program it calls
  `cf_key_hash`, which `types()` in `codegen.cpp` writes, after all the type definitions,
  for each struct and enum that can be a key (`keyable`).
- `std:set` is Conforma (`kSet` in `stdlib.cpp`, last in the module list so the numbers of
  the files of the other modules do not move): a generic struct with one private field,
  `held: Map<T, Bool>`, and functions of the type (`s.add(x)`). `print` shows that field.
- Tests: `checker.a_key_is_made_of_integers_strings_and_bools_all_the_way_down`,
  `library.a_set_holds_each_value_once_in_the_order_first_added`,
  `library.a_set_of_a_type_that_is_no_key_is_refused_where_it_is_written`,
  `tests/native/map_keys.conforma` (struct, enum, recursive enum, list, Option and Result
  keys; `erase`, `pack`/`unpack`, actor state and a reply keyed by a struct; a missing key
  stops the program with the same error), `tests/native/library_set.conforma`, and the
  program of `std:set` in `docs/language.md`. Rewritten: `checker.maps_have_typed_keys_and_values`
  refused `Map<List<Int>, Int>`; it now refuses `Map<List<Float>, Int>`, as a List of
  integers is a key; `library.a_map_function_is_made_for_the_types_it_is_used_with`
  refused `invert` of a `Map<String, List<Int>>`; it now refuses one of
  `Map<String, List<Float>>` and takes the `List<Int>` one.
- Fixed on the way: `x.name()` where `x` has no type (its own error) took the language's
  function of that name (`size` of a space) and reported that one's errors, so the real
  error was lost; `settle_call` now leaves such a call alone (`lost_receivers`), and the
  receiver's error is the one reported (`set_of(xs).size()` in a body whose `T` is not
  a `Key` is E0324).
- Found while testing, not changed: a list written with whole numbers only (`[3, 1, 2]`)
  is a `List<Float>` when nothing names its type (a `Vec`), so `set_of([3, 1, 2])` is a
  `Set<Float>` and refused; `let xs: List<Int> = [3, 1, 2];` is the way. A call that
  changes an `inout` argument stands on its own, so `if (!s.add(x))` is E0320; `let fresh
  = s.add(x);` first.

**Number functions: done in pull request 22.** As it was built:
- Built into the language, beside `sqrt` (`call_type` in `typecheck.cpp`, `builtin` in
  `engine.cpp`, the plain-C++ part of `codegen.cpp`): `atan2 hypot fmod log2 log10
  is_finite is_nan mantissa exponent ldexp float_bits float_from_bits count_ones
  leading_zeros trailing_zeros rotate_left rotate_right parse_float fixed`, and
  `str(x, digits)` beside `str(x)`. A compiled program calls `<cmath>` and `<bit>`
  directly (`cf::bits_of`, `cf::rotate`, `cf::parse_float` in `native.hpp`).
- The bit functions count in the width of the integer's type. The interpreter keeps a
  `U8` .. `I32` as an `Int` in range and a `U64` as a value of its own, so the IR (`call`
  in `ir.cpp`) adds the width and sign as a last argument, coded as `Wrap` codes them
  (`Int` is -64), and the engine masks, counts or turns, then wraps the result back.
- Text and parts of a Float are shared by both (`float_text`, `fixed_text`,
  `parse_float_text`, `float_mantissa`, `float_exponent`, `float_scaled` in `common.cpp`).
  `parse_float` checks the whole text against a decimal number (or `inf`, `infinity`,
  `nan`) first, then lets `strtod` round it, so a text the language does not write is
  `None` (`" 1"`, `"0x10"`, `"1,5"`), and the nearest double comes back for the rest.
  `ldexp` holds the power within -2200 .. 2200 before the C call: past that every double
  is an infinity or zero already, and the `int` of the C function cannot overflow.
- Tests: `checker.the_number_functions_take_the_numbers_they_work_on`,
  `engine.the_number_functions_read_and_write_the_bits_and_the_text_of_numbers`,
  `tests/native/number_functions.conforma` (every function, its edges: infinities, not a number,
  subnormals, widths 8 to 64, negative turns, text that is no number), and the program
  of the new section "Numbers: their bits and their text" of `docs/language.md`. No test
  was rewritten. Every value of `number_functions.conforma` was checked by hand against IEEE 754
  and C (`frexp`, `printf`, `strtod`).
- Also: the row of `Map<K, V>` in the table of types in `docs/language.md` still said a
  key is an integer, a `Bool` or a `String` (pull request 21 had not changed it).

**The type F32: done in pull request 23.** As it was built:
- `Type::Kind::F32` is the last kind (after `Fn`); `F32` and `F64` (= `Float`) are type
  names. An F32 is held as the double of the same value in the interpreter (no new kind
  of runtime value, so nothing stored changes), and as a `float` in a compiled program
  (`ctype`, `Boxer<float>` in `native.hpp`: boxed, it is that double).
- Rounding: the IR rounds each new F32 value with `Wrap` index 0 (`narrowed` and `wrap`
  in `ir.cpp`, beside the wrapping of `U8` .. `I32`): after `+ - * /` and unary `-`, after
  a compound assignment, after every built-in call whose type is F32, and literals are
  rounded where they are made. `f32_rounded` (`common.cpp`) is `static_cast<float>` with
  the overflow to an infinity said explicitly. A compiled program does the arithmetic on
  two `float`s, and math as `static_cast<float>(std::f(static_cast<double>(x)))`, so both
  give the same bits: for `+ - * /` and `sqrt` a double rounded to a float is the float
  result (53 >= 2 * 24 + 2), and for the rest both do the same double call and rounding.
  A literal is written `static_cast<float>(<the double>)`, never `1.5f`, since the
  interpreter also rounds the double.
- The checker: `operator_type` lets two F32 values meet and nothing else (E0302 with a
  hint naming `f32(...)` and `float(...)`); `number_literal_only` and `flow_f32_literals`
  give a literal, or an expression of literals, beside an F32 the type F32, and refuse
  one whose nearest F32 is an infinity (E0102); `pair_types` also does it when the
  literal stands on the left (`1.5 * x`). `numeric_arg` takes an F32, and `f32_pair`
  types the two numbers of `atan2`, `hypot`, `fmod`, `min`, `max`, `pow` together. F32
  has `Number` and `Ordered`; it is no map key.
- Packed: four bytes, low byte first; its layout letter is `g` (`pack.cpp`).
- Tests: `checker.an_f32_works_with_f32_values_and_literals_only`,
  `engine.an_f32_rounds_to_32_bits_after_every_step`, `tests/native/f32_type.conforma`
  (arithmetic, literals, rounding cases such as 0.1 + 0.2, sums of 0.1 and 0.001, 2^24 + 1,
  the smallest subnormal and half of it, overflow to an infinity, math, places: fields,
  list items, map values, Option, functions kept as values, generic functions, `std:num`,
  `pack`), and the program of the new section "32-bit floats: F32" of
  `docs/language.md`. No test was rewritten. The values were checked by hand against
  IEEE 754 single precision.

**The types I128 and U128: done in pull request 24.** As it was built:
- `Type::Kind` has `U128` after `U64` and `I128` after `I32`; nothing depends on the order
  of the kinds but `fixed()` (`U8` .. `I128`) and `is_unsigned()` (`U8` .. `U128`).
  `Type::wide()` is true for the two, and `bits()` is 128. `int128` and `uint128` are
  typedefs of `common.hpp` (made with `__extension__`, so `-Wpedantic` accepts them), with
  `u128_text`, `i128_text` and `i128_of_double`.
- Literals: a token and an `Expr` keep bits 64 .. 127 in `high`. The lexer reads decimal
  and hexadecimal literals of up to 128 bits. `wide_literal` (ast.hpp) reads a literal of
  any width, `int_literal` only one that fits 64 bits, so every older use is unchanged. The
  checker's `adapt_literal`, `literal_only` and `case_number` read wide literals; an Int
  literal with `high` set is E0102 with a hint naming I128 and U128.
- Interpreter: two new kinds of runtime value at the end of the variant, `I128V` (tag 23)
  and `U128V` (tag 24); serialized as the low and then the high 64 bits. `wide_binary`
  (engine.cpp) does every operator on them (one side may be an Int); `to_wide` reads any
  integer as 128 bits (an Int with its sign carried up, a U64 without); `wrap_int` codes
  +-128 make them. `narrowed` in the IR skips 128 as it skips 64: the values are made at
  their width. The bit functions, `min`, `max`, `unary`, `equal`, map-key hashing and
  `to_int` (the low 64 bits) and `to_double` take them.
- Compiled: `cf::int128` and `cf::uint128`. libstdc++ in strict `-std=c++20` does not count
  `__int128` as integral (`is_integral_v`, `make_unsigned_t`, `std::popcount` refuse it)
  while libc++ (Emscripten) does, so `NarrowInt`, `AnyInt` and `is_narrow_int` leave the two
  out explicitly and `native.hpp` has its own `WideInt` templates (`add` .. `shr`, `min2`,
  `max2`), `wide_count_ones` and the other bit functions, `wide_rotate`, `Boxer`s, `str`,
  `key_hash` and a branch in `conv`. C++ has no 128-bit literal: `fixed_literal` writes the
  high and low 64 bits.
- Packed: a varint of up to 19 bytes (an I128 in the zigzag form); layout letters `x`
  (I128) and `X` (U128).
- Tests: `checker.an_i128_and_a_u128_hold_128_bits_and_never_mix_by_themselves`,
  `engine.an_i128_and_a_u128_wrap_around_in_128_bits`,
  `engine.an_i128_shifted_by_128_places_or_more_is_an_error`,
  `tests/native/int128.conforma` (the ends of both ranges and wrapping around them, the
  smallest I128 divided by -1, products beyond 64 bits, shifts, the bit functions,
  conversions both ways, comparisons, `min`, `max`, `match` with ranges past 64 bits, a
  generic function, a map keyed by U128, a struct, lists, `pack`), and the program of the
  new section "128-bit integers: I128 and U128" of `docs/language.md`. No test was
  rewritten. The values were worked out separately in Python.

**SHA-256, SHA-512, HMAC and CRC-32: done in pull request 25.** As it was built:
- All in `std:hash` (`kHash` in `src/stdlib.cpp`), written in Conforma; nothing changed in
  the compiler. `Sha256` and `Sha512` are built as `Sha1` is: `start`, `add` (holds less
  than a block: 64 bytes, or 128 for SHA-512), and `finish`, which works on a copy so more
  may be added afterwards. The state is `h: List<U32>` or `h: List<U64>`; the round
  functions use `rotate_right`. SHA-512's count of bits is a `U128`.
- The round constants: a module holds no `const` list yet (item 5), so `sha256_k()` and
  `sha512_k()` build them, a row at a time (`put32`, `put64`), because the formatter
  prints a list literal on one line and every module is in canonical form. `add` builds
  them only when a whole block is there to work on, `finish` once.
- `hmac_sha256` and `hmac_sha512` (RFC 2104): a key longer than a block is hashed first;
  `hmac_key` makes the padded key xor-ed with 0x36 or 0x5c. There is no HMAC that takes
  its data a piece at a time; one is made from `Sha256` as `hmac_sha256` does it.
- `crc32_more(crc, data)` and `crc32(data)`: the reflected polynomial 0xedb88320, a bit at
  a time (no table), so `crc32_more(crc32(a), b)` is the CRC-32 of `a` then `b`.
- Tests: `library.sha256_and_sha512_give_their_published_hashes` (FIPS 180-4's vectors,
  and n times "a" around the ends of blocks), `library.sha256_sha512_and_crc32_take_their_data_a_piece_at_a_time`,
  `library.hmac_gives_the_values_of_rfc_4231` (test cases 1, 2 and 6),
  `library.crc32_gives_its_check_value`, `tests/native/library_sha2.conforma` (the same,
  10,000 bytes in pieces of 1 to 10,000, and 100,000 times "a"), and three more lines in
  the program of the `std:hash` section of `docs/language.md`. No test was rewritten. The
  values were worked out separately with Python's `hashlib`, `hmac` and `zlib`.

**Directories, the environment and random bytes: done in pull request 26.** As it was
built:
- Seven built-ins, each needing `io`: the checker's cases sit before "the clocks" in
  `typecheck.cpp`, the interpreter's after `file_exists` in `engine.cpp`. A compiled
  program reaches them through `ctx.builtin`, as it reaches the file built-ins, so
  `codegen.cpp` and `native.hpp` did not change.
- `list_dir`: `opendir`/`readdir`, without `.` and `..`, sorted by the bytes of the names.
  `make_dir`: `mkdir` on each prefix of the path that ends before a `/`, then the whole
  path; `EEXIST` is kept when `stat` says it is a directory (else `ENOTDIR`). `remove_dir`:
  `rmdir`. `is_dir` and `modified_ms`: `stat` (`st_mtim` in milliseconds).
- `env`: `getenv`; a name with `=` in it is never set. `random_bytes(n)`: read from
  `/dev/urandom`; `n` from 0 to 2^30, else a run-time error.
- WebAssembly: Emscripten gives a module a made-up environment (USER, LOGNAME, PATH, PWD,
  HOME, LANG, `_`). The loader's `preRun` (`wasm.cpp`) takes those away and copies
  `process.env` into `ENV`, which `-sEXPORTED_RUNTIME_METHODS=ENV` makes reachable.
  `/dev/urandom` is the machine's under `NODERAWFS`.
- Tests: `engine.directories_the_environment_and_random_bytes` (a variable set by the test
  with `setenv`), more lines in `checker.files_need_the_io_effect_and_stay_where_they_are_opened`,
  `tests/native/system.conforma` (a walk and a removal
  of a tree, written in Conforma, with `@WORK@`), `tests/native/environment.conforma`
  (HOME and PATH; no `.expected`, because the values are the machine's: the three runs are
  compared with each other), and the program after the new table in "Files and streams"
  of `docs/language.md`. No test was rewritten.

**Ed25519: done in pull request 27.** As it was built:
- A new module `std:sign` (`kSign` in `src/stdlib.cpp`), written in Conforma; nothing
  changed in the compiler. It is the first module that imports another: `private import
  "std:hash" as hash;` for `hash.sha512` and `hash.Sha512` (a plain `private import`
  without `as` is refused, E0214). The "modules go together" test imports every module
  at once, `std:hash` twice over.
- Field numbers modulo 2^255 - 19: `Fe25519`, five `U64` limbs of 51 bits; `fe_mul`
  multiplies in `U128` and folds the top back times 19; `fe_sub` adds 4p first; `fe_bytes`
  brings a number below p with the "+19" step and a mask; the inverse is a^(p-2) and the
  square root of the decoding a^((p-5)/8), both by `fe_pow` over the bytes of the exponent.
- Points: extended coordinates (`EdPoint`, X, Y, Z, T) and one addition formula for every
  pair (add-2008-hwcd-3 with 2d), doubling included. `ed_times` is a ladder over all 256
  bits that swaps its two points with masks (`ed_pick`), not with a branch.
- Scalars modulo L: `sc_reduce`, a bit at a time over eight `U32` words (also the check
  S < L of `ed25519_verify`: `sc_reduce(s) == s`); `sc_muladd` gives (r + k a) mod L.
- `ed25519_verify` decodes the key (refusing y >= p and x = 0 with the sign bit set),
  works out [S]B + [k](-A) and compares its 32 bytes with the first half of the signature.
- The limb constants (d, 2d, the root of -1, the base point) and the extra test values
  came from a Python reference written from RFC 8032 that reproduced tests 1 to 3 of the
  RFC; the reference is not kept in the repository.
- Measured in docker (`conforma run` and `conforma build` of a program that makes the
  keys and signatures of RFC 8032 tests 1 to 3 and checks each twice): 1063 ms in the
  interpreter, 13 ms compiled, the same output. Timing side channels: not measured.
- Tests: `library.ed25519_gives_the_keys_and_signatures_of_rfc_8032`,
  `library.ed25519_verify_turns_down_what_was_not_signed` (a changed message, signature
  and key; S + L; wrong lengths; a key with y = p; a random seed),
  `library.an_ed25519_seed_is_32_bytes`, `tests/native/library_sign.conforma`, and the
  program of the `std:sign` section of `docs/language.md`. No test was rewritten.

**DEFLATE, zlib and gzip: done in pull request 28.** As it was built:
- A new module `std:deflate` (`kDeflate` in `src/stdlib.cpp`), written in Conforma; nothing
  changed in the compiler. It imports `std:hash` (for `crc32`) and `std:list` (for `sort`),
  both with `private import ... as`.
- The encoder follows the meaning engine's (`progcore.cpp`, `deflate_from`): hash chains of
  3 bytes over a 32768-byte window (128 links at most), one lazy step for repeats shorter
  than 32, blocks of 16384 tokens, each written with codes of its own, the fixed codes or
  stored, whichever is the shortest. Code lengths: Huffman by two queues, then limited to
  15 bits (7 for the code of code lengths) as miniz does. A token is one `Int`: a byte, or
  length * 65536 + distance. Length and distance codes are worked out, not looked up (no
  constant lists yet, item 5).
- `deflate_piece(window, data, last)` is the engine's `deflate_dict` chunk: the window is
  matched into and not written; a piece that is not the last ends on a sync flush. The
  pieces are pure, so `par_collect` runs them (the sort was changed from `sort_by` with a
  `fn` to `sort` of `frequency * 512 + symbol` for that: `par_collect`'s function may not
  call a function value, E0327).
- The decoder is canonical decoding, as zlib's `puff` (and the engine's `inflate_into`), with
  a table for each block's codes (since 1.4.0): the next 9 bits as read give the symbol and the
  length of a code up to 9 bits in one step; a longer code is read a bit at a time. Where a
  stored block starts on a byte, the whole bytes read ahead are given back. Compiled, in docker
  with another build running: 149 MB of binary data from a 75 MB stream in 1.2-1.6 s (4.2-5.3 s
  a bit at a time; Python's zlib 0.69 s), 1 MiB of 64 common words drawn at random in 5-6 ms
  (8-15 ms). Looking 10 or 11 bits up did no better than 9 there. An `Inflate` keeps the input not yet read, the bit it stopped at and the
  last 32768 bytes; `add` reads the blocks the input holds whole, and a block cut short is
  read again once the input has doubled (so pieces of any size cost at most about twice).
- Measured in docker, compiled, on 1 MiB of generated text (64 common words; the program is
  not kept): 302,608 bytes (zlib, same data: 302,107 at level 6, 297,127 at level 9),
  194-198 ms to compress and 9-10 ms to read back over three runs; in the interpreter, 64 KiB
  took 1176 ms and 171 ms. Our zlib and gzip output was read back by Python's `zlib` and
  `gzip` (not kept as a test: no Python in the docker targets).
- Tests: `library.inflate_reads_what_zlib_and_gzip_write` (streams from Python's zlib:
  stored, fixed, dynamic, raw, gzip of two members, gzip with a file name),
  `library.deflate_gives_back_what_it_took`, `library.deflate_and_inflate_go_a_piece_at_a_time`,
  `library.inflate_turns_down_what_is_not_a_stream`, `tests/native/library_deflate.conforma`,
  and the program of the `std:deflate` section of `docs/language.md`. No test was rewritten.
- Not done: a streaming encoder with state (`deflate_piece` is the way to stream), levels,
  preset dictionaries in the zlib format (FDICT is refused), zip archives.

**JSON: done in pull request 29.** As it was built:
- A new module `std:json` (`kJson` in `src/stdlib.cpp`), written in Conforma. `enum Json {
  Null, Boolean(Bool), Integer(Int), Number(Float), Text(String), Array(List<Json>),
  Object(Map<String, Json>) }`. The variants are not named `Bool`, `Int` and `Float`: a
  program reads `Int(3)` as a conversion more easily than as a JSON value.
- `parse_json` is a recursive descent over the bytes of the text, one call per level of
  nesting, at most 128 levels (serde_json's default; the interpreter allows 200 nested
  calls, `kMaxCallDepth` in `engine.cpp`, so a deeper limit would make the two back ends
  differ). Strings are checked as UTF-8 by RFC 3629 and `\u` escapes joined into pairs; a
  lone half is an error, as are control characters. A number without a point or an
  exponent is an `Integer` when it fits (19 digits compared with the largest Int as text),
  else it goes to `parse_float`. Errors give the line and the column in bytes.
- Writing: `json_text` and `json_pretty` write what Python's `json.dumps` writes with
  `ensure_ascii=False` (compact separators; `indent`). A Float: the fewest digits of
  `str(x, d)` for d = 1 .. 17 that `parse_float` reads back, then, for an exponent 0 .. 15,
  `str(x, e + 1)` to write it without one, then `.0` when there is no point or exponent:
  this is Python's `repr`. Not finite: `null`.
- Two fixes in the compiler, found while writing it. `parser.cpp`, `type()`: a name that is
  one of the file's own variants is no longer renamed in a type, so `Int(Int)` in a file
  imported by a name (or a `private enum`) leaves the type `Int` alone (before: "`Int` is
  not a type" everywhere in that file). `parser.cpp`, `is_utf8`: strict by RFC 3629, so
  `conforma fmt` writes `"\xed\xa0\x80"` (a surrogate), `"\xc0\xaf"` (a longer form) and
  bytes past U+10FFFF as `\xHH`, not as raw bytes that make the file not UTF-8.
- Checked in docker against Python 3's `json` (the generator and the 414 texts are not
  kept: no Python in the docker targets): 414 texts of random values (every escape, raw and
  `\u` UTF-8, Ints over the whole range, random Float bits, nesting up to 6 levels, three kinds of
  spacing) are read and written back, compact and with `indent=2`, exactly as Python wrote
  them, in the interpreter and compiled.
- Measured in docker, compiled (the program and its data are not kept): 18.3 MB of JSON
  lines (10,000 records, a text of 100 to 500 words each) read and each record's text taken
  in 132-135 ms over three runs; an array of 100,000 small objects (6.4 MB) read in 463-490
  ms and written back in 174-180 ms, the same bytes. Python 3.13's `json` (C): 41, 98 and
  68 ms. In the interpreter: 1.87 MB of the lines in 814 ms, a 297 KB array read in 701 ms
  and written in 291 ms. Most of the compiled reading time was copies (item 8 above, done
  in pull request 30: 162-175 ms now).
- Tests: `library.json_reads_and_writes_as_python_does`,
  `library.parse_json_says_what_is_wrong_and_where`,
  `library.a_json_value_is_read_by_its_names_and_items`,
  `library.a_program_with_variants_of_the_same_names_imports_json_by_a_name`,
  `tests/native/library_json.conforma`, the program of the `std:json` section of
  `docs/language.md`; in `test_language.cpp`, cases added to
  `checker.a_private_name_is_its_files_own_and_a_file_is_reached_by_name` (a file with
  `Int(Int)` imported by a name) and `format.a_string_is_written_so_that_it_reads_back_the_same`
  (bytes that only look like UTF-8). `library.the_reference_names_everything_a_module_offers`
  now asks for enums too. No test was rewritten.
- Not done: a reader that streams (a document is read whole; JSON lines are read a line at
  a time with `read_line`), `\u` escapes on output (`ensure_ascii`), a nesting limit the
  program chooses, and integers past 64 bits (they are read as Floats).

**Moves at the last use: done in pull request 30.** As it was built:

- `src/codegen.cpp`, "moves at the last use": before a function is written,
  `plan_moves` reads its body twice. Forward, it gives each variable a number (scopes as
  the back end keeps them: a block, a loop with its variable, a case of `match` with its
  names) and notes, for each statement, the variables it reads, the variable a `let` or
  `var` declares and the one `x = v` ends. A name a case gives, and a loop variable, is
  noted as a reference into the variable the `match` or loop looks into (`root_name`), so
  a read of it is a read of that variable too. Names inside a `fn`, the variables a `fn`
  value takes along, and `inout` arguments are reads that never move. Backward, it works
  out what is read after each statement: `return` reads nothing after it, `break` what
  follows the loop, `continue` the loop's head; a loop's head reads every variable from
  outside the loop that the loop reads (more than the exact answer, never less). A read
  moves (`moves_`) when it is the only read of its variable in its statement and nothing
  reads the variable after it, and the variable was declared by `let` or `var`.
- `take(e, type)` writes `std::move(v_x)` for such a read where the value is kept: the
  value of a `let` or `var`, an assignment to a variable or a place (`m[k] = v`, which
  then needs no copy first), `append` and `xs = push(xs, v)`, a list's items, the values
  of a struct, a variant, `Some`, `Ok` and `Err`, and `return` (a plain `return x;` of
  the function's own type is left to C++, which moves it already). It checks that the
  variable in scope is the one planned (`Local::decl`), owned (not the top level of a
  program), not a qubit and not a plain number. `x = x;` is never moved (a vector moved
  into itself is emptied: the native test caught that).
- `try`: the result of a call is held in a variable of its own (`auto tN`) and its value
  or error moves out (`cf::held(std::move(tN))`, `cf::leave<R>(std::move(tN))`);
  `native.hpp` has `held` and `leave` for a value that moves, and `cf::pass` (a `try`
  inside an expression) forwards what it is given.
- Measured in docker, the JSON program of item 4 built by the compiler before and after,
  three runs each: the 6.4 MB array read in 436-459 ms before, 162-175 ms after; written
  in 172-177 and 177-199 ms (nothing there was moved: item 9); the 18.3 MB of lines in
  129-140 and 122-130 ms. Python 3.13 (C): 98, 68 and 41 ms. `emit-cpp` of the program
  has 33 `std::move` against 1 before.
- Tests: `codegen.a_variable_read_for_the_last_time_moves_and_is_copied_everywhere_else`
  (`test_language.cpp`: the C++ written for a program, where each `std::move` is and is
  not), `tests/native/moves.conforma` (values read after every place a move would be
  wrong: a loop, a case's name, a `fn` that took the value along, a branch, `break` and
  `continue`, `x = x`, `t = Node([t])`, a name declared again in a block). No test was
  rewritten.

**Loops that walk where the value is, and `shortest`: done in pull request 31.** As it
was built:

- `src/codegen.cpp`, the `ForIn` case: a loop over a call of the built-in `bytes` with a
  String, or `keys` or `values` with a `Map` (no function or variable of that name in
  scope), makes no list. `bytes(s)` binds the string (`const std::string&` when `s` is a
  place the body does not change, by `written_roots`; a copy when it does, or the
  temporary the expression gives) and reads `static_cast<std::uint8_t>(s[i])`. A map the
  body does not change, or one the expression makes for the loop, is walked by position
  (`positions()`, `gone(i)`, `key_at(i)`, `value_at(i)`, added to `OrderedMap` in
  `include/conforma/map.hpp`); a map in a place the body changes walks `keys()` or
  `values()` as before. In a walk of `keys(m)` in place, `entries_at_` remembers the
  map's C++ text, the loop variable and the entry's value, and the `Index` case writes
  `m[k]`, with `k` that loop variable (compared by its C++ name, so a `k` declared again
  in a block is not it), as that value instead of `cf::map_at`.
- `shortest(x)` (`typecheck.cpp`, `engine.cpp`, `codegen.cpp`; `shortest_text` in
  `src/common.cpp`): `str(x, d)` for the least `d` from 1 to 17 that `parse_float` reads
  back as `x`, infinities and not-a-number as 17 digits write them. The search starts at
  the digits of `std::to_chars(..., std::chars_format::scientific)`, which is the
  shortest that reads back, so no fewer can do (when the library defines
  `__cpp_lib_to_chars`; otherwise it starts at 1). `std:json`'s `float_text` calls it
  instead of trying `str(x, d)` itself.
- Measured in docker, the JSON program of item 4 (its copy of the module changed the same
  way), three runs each: written in 177-199 ms before, 154-172 ms with the loops alone,
  66-75 ms with `shortest`; the bytes are the same (`back == s`). `float_text` alone, for
  100,000 halves, took 114-117 ms before. Reading: 167-171 ms (162-175 before).
- Tests: `codegen.a_loop_walks_a_string_or_a_map_where_it_is_unless_the_body_changes_it`
  (the C++ written for each loop), `engine.shortest_gives_the_fewest_digits_that_read_back_as_the_number`
  (2,999 random finite Floats and 3,000 decimals give what trying each count of digits
  gives), `checker.shortest_takes_one_number_and_gives_a_string`,
  `tests/native/walks.conforma` (a body that changes the string or the map, `break`,
  `continue`, a removed entry, a key declared again in a block, nested walks). No test was
  rewritten.

**Constant lists: done in pull request 32.** As it was built:

- `src/typecheck.cpp`: `constant_value` takes a list literal, item by item; `constant_type`
  allows a list (or a `Vec`) of what a constant may be, lists of lists too. A constant is
  already never changed (E0307 for `=`, `append`, an index and `inout`, as for a `let`);
  a non-constant item or `map()` is E0318; `[]` without a type and a list of mixed items
  are E0318 too (their type is `List<Any>`).
- `src/ir.cpp`: `Lowerer::constants` lowers `Module::constants`, a function that builds
  every list constant once, one another names first, and gives them back as one list;
  each has a slot in `Module::consts` (`constant_slots`, with the name, which the listing
  prints). `Lowerer::constant_lists` reads, at the start of each function, handler and
  `main`, the slot of each list constant the body names into a register (`names_in`
  leaves out a `fn` written inside: the checker makes it a function of its own), and an
  `Ident` reads that register. An actor's state initializer, which reads no slots, builds
  a list constant it names where it names it, as a scalar constant is written out.
- `src/engine.cpp`: `load_and_run` runs `Module::constants` before `main` and puts each
  list in its slot (`load` gives a `Module*` now). An error there is a run-time error of
  the chunk, reported at the item, before the first statement.
- `src/codegen.cpp`: `constant_lists` declares one vector per list constant at namespace
  scope, before the functions (`k<N>_<name>`, `cpp_safe`), and `build_constant_lists`
  fills them at the start of `program_main`, so the error of an item is reported as the
  interpreter reports it (a `const` vector built during static initialisation would
  end the process without the message). An `Ident` that names one is that vector.
- `src/parser.cpp`, the formatter: a constant whose one line is over 100 columns and
  whose value is a list is written one `[` line, rows of items that fit in 100 columns,
  and `];`.
- `src/stdlib.cpp`: `K256`, `K512` (`std:hash`), `ORDER` (`std:sign`) and `LENGTH_ORDER`
  (`std:deflate`) replace the functions that built them. A function that runs once per
  block still takes `K256` as a parameter, so the interpreter reads it from the caller's
  register instead of the slot each call.
- Tests: `checker.a_constant_list_is_built_from_constants_and_never_changes`,
  `format.a_long_constant_list_is_written_as_many_items_to_a_line_as_fit`,
  `ir.a_constant_list_is_built_once_before_the_program_and_read_where_it_is`,
  `codegen.a_constant_list_is_one_vector_built_when_the_program_starts`,
  `engine.a_constant_list_is_built_once_when_the_program_starts`,
  `tests/native/const_lists.conforma` and `tests/native/const_list_error.conforma`.
  Rewritten: in `checker.constants_are_known_everywhere_and_never_change`,
  `CHECK_REJECTS("const A = [1, 2];", "E0318")` became
  `CHECK_REJECTS("const A: Map<String, Int> = map();", "E0318")`, since a list is now a
  constant and a map is still not one.

**Map literals and constant maps: done in pull request 33.** As it was built:

- The syntax is `["a": 1, "b": 2]` and `[:]`, not `{...}`: a `{` after an expression
  already opens a block (`if (x) {`, `match (m) {`), and `[` already opens a list, so a
  `:` after the first item is all that tells the two apart. `map()` still works.
- `include/conforma/ast.hpp`: `Expr::Kind::Map`, after `List`; `args` hold each key and
  then its value.
- `src/parser.cpp`: in `primary`, `[:]` is an empty map, `[]` an empty list; otherwise
  the first item is parsed, and a `:` after it makes a map (trailing comma allowed;
  E0201 "expected `:` between a key of the map and its value" and "expected `]` to close
  the map"). The formatter prints `[k: v, ...]` and `[:]`, and wraps a long constant
  map as it wraps a list, two parts to an item.
- `src/typecheck.cpp`: `flow` gives a map literal the key and value types of a wanted
  `Map<K, V>`. `expr_type` unifies the keys and the values on their own (an `Int` among
  `Float`s is widened, `info.widen`); `waits_for_type` (a `says_type` of 0 other than
  `[]`: `None`, `Ok`, `Err`, `map()`, `[:]`) marks a key, value or list item that is
  then flowed the type of the others, in lists too. `check_key` (also used for
  `Map<K, V>` in a type) refuses a key that cannot be one; E0506 for a qubit; E0312 for
  `[:]` alone. `constant_value` takes a map literal, `constant_type` a map of constant
  types.
- `src/ir.cpp`: a map literal is `constant(MapV{})` into a register, then for each entry
  the key, the value and a `Store` to `Place{root, Key}`, in writing order, so a key
  written twice keeps its first place and its last value. A map constant is a slot of
  `Module::constants`, as a list constant is (`list_constant` takes a map).
- `src/codegen.cpp`: `[:]` is `Map<K, V>()`; a literal is a lambda that makes the map
  and sets each entry with `made.slot(key) = value`, key first, with `take` moving a
  variable read for the last time. A map constant is one `cf::Map` at namespace scope,
  filled at the start of `program_main`.
- Tests: `checker.a_map_is_written_with_its_entries`,
  `checker.a_constant_map_is_built_from_constants_and_never_changes`,
  `format.a_map_is_printed_as_it_is_written`,
  `ir.a_map_literal_sets_its_entries_in_order_and_a_constant_map_is_built_once`,
  `codegen.a_map_literal_sets_its_entries_and_a_constant_map_is_built_when_the_program_starts`,
  `engine.a_map_literal_sets_its_entries_in_order_and_a_constant_map_is_built_once`,
  `tests/native/map_literals.conforma`, and the example in the section "Maps" of
  `docs/language.md`. No test was rewritten: `CHECK_REJECTS("const A: Map<String, Int> =
  map();", "E0318")` still holds, since `map()` is a call.

**Arrays of a fixed length: done in pull request 34.** As it was built:

- There is no new kind of type: an array is a `Type::Kind::List` whose `n` (the field
  that holds the size of a `QReg<N>`) is its length, `n >= 0`; a list has `n == -1`.
  `operator==` on types compares `n` for lists, so an array of another length, or a list,
  is another type. `Type::str` writes `Array<T, N>`; `written()` gives back a `TypeRef`
  named `Array`. Everything that works on a list works on an array unless it looks at
  `n`; what gives a list (`slice`, `push`) returns `as_list(t)`.
- `include/conforma/ast.hpp`: `Expr::Kind::Repeat` (`[x; N]`, args = the item and the
  count); `TypeRef::arg` holds the constant an `Array<T, NAME>` names, `TypeRef::n` a
  written number; `ProgramInfo::repeat_counts` gives each `[x; N]` its count for the
  back ends.
- `src/parser.cpp`: `Array<T, N>` in `parse_type` (N a number up to 2^30 or a name with
  `.` parts; the namer renames a constant of a module); in `primary`, a `;` after the
  first item of `[` makes a `Repeat` ("expected `]` to close the array"). The formatter
  prints `[x; N]`.
- `src/typecheck.cpp`: `resolve` makes an array (`array_length`: 0 to `kMaxArray` =
  65536; `constant_count` for a named length). `count_of` works out a whole number from
  literals, whole-number constants, unary `-`, the integer conversions and `+ - * / % <<
  >> & | ^`; `repeat_count` checks `N` of `[x; N]` with it. A struct or an enum is
  declared before the constants are checked, so `whole_constant` also looks in
  `early_consts` (every `const` of the program, by name, filled at the start of `run`)
  and trusts a declared integer type or no type. `fits` lets an array go where a list or
  a `Vec` is wanted (`same_shape(as_list(from), to)`), never the other way; `flow`
  checks the count of a list literal against a wanted array and flows `[x; N]` the item
  type of a wanted list, array or `Vec`. `array_index` reports E0328 for an index
  `count_of` can work out. `append`, `pop` and `clear` refuse an array; `bind` binds `T`
  of `Array<T, N>` from a list, an array or a `Vec`; `inout` needs the same type, so an
  array is never lent to a `List<T>`.
- `src/ir.cpp`: `[x; N]` is `OpCode::List` with `args = {x}` and `tag = N` (the item is
  worked out once; `index` 1 / 2 / 0 for a `Vec`, `Bytes` or a list as for a literal);
  `ir::print` writes `list (r1) x N`. `src/engine.cpp` fills N copies.
- `src/codegen.cpp`: `ctype` of an array is `std::array<T, N>`; `is_vector` takes
  `std::array<` too, so indexing, `len`, `slice`, `push` and `for` take the typed path;
  `kernel_body` (`par_collect`) still wants a `std::vector`. `[x; N]` is
  `cf::filled<T, N>(x)` for an array and `std::vector<T>(N, x)` for a list. `==` of two
  arrays of one type is C++'s; of an array and a list, the boxed comparison.
- `include/conforma/native.hpp`: `Boxer<std::array<T, N>>` (boxed as the list the
  interpreter holds; read back only with N items), `IsArray`, `IsList` and `key_hash` for
  arrays (an array of `U8` hashes as `Bytes` does), `conv` array to vector and array to
  array, `at`, `at_mut`, `len`, `push` and `slice` for `std::array`, `filled`.
- `src/pack.cpp`: the layout `A<N>;<T>`; the items are written with no count and read
  as the interpreter holds them (a `Vec` for `Float`, `Bytes` for `U8`, else a list);
  `state_shape` writes `Array<T,N>`.
- Tests: `checker.an_array_holds_a_number_of_items_known_before_the_program_runs`,
  `format.an_array_is_printed_as_it_is_written`,
  `ir.an_array_of_copies_works_out_its_item_once`,
  `codegen.an_array_is_a_std_array_and_its_copies_are_made_in_place`,
  `engine.an_array_holds_its_items_and_packs_them_without_a_count`,
  `tests/native/arrays.conforma`, and the example in the section "Arrays of a fixed
  length" of `docs/language.md`. No test was rewritten.
- Left as they were: a numeric list literal with no type around it is still a `Vec`
  (`let m = [[1, 2]: "a"];` makes `Vec` keys, which are refused; write the map's type);
  the length in a type is a number or a constant's name, not an expression (`[x; N]`
  takes one); there is no way to turn a list into an array but building one (`[x; N]`
  and setting the items).

**Calling C++: done in pull request 35.** As it was built:

- `include/conforma/ast.hpp`: `ExternDecl` (the header, the C++ files, the span of
  `extern`); a `FuncDecl` of a block holds it in `external` (shared by the block's
  functions) and the C++ name in `cpp_name`. There is no new kind of item: each `def` of
  the block is an ordinary function item with no body.
- `src/parser.cpp`: `extern` is not a keyword; `program()` reads a block when the word
  is followed by a string (`parse_extern`), so `let extern = 1;` still works. E0216 for a
  header that is neither `<...>` nor a path without `<>"\`, an empty C++ file name, a C++
  name that is not names joined by `::` (`cpp_name_ok`), a `def T.f` or `def f<T>`, a
  body, and an empty block. The formatter prints consecutive functions of one block as
  that block, and ` = "name"` only when the C++ name is not the function's own.
- `src/typecheck.cpp`: `check_external`, called where functions are declared: every
  parameter and the result must `crosses_to_cpp` (numbers, Bool, String, Vec, and lists
  and arrays of them; a result may be Unit), and `main` is never external (E0329). The
  bodies are not checked (there are none); effects are those the `def` declares.
- `src/engine.cpp`: `Engine::run` refuses a program with an external function after
  checking it (E0802, at the first one); `explain`, `export-qasm` and the `repl` go
  through it.
- `src/codegen.cpp`: the headers are included, once each, before `conforma/native.hpp`
  (`extern_blocks`; a path is made absolute from the declaring file's directory by
  `extern_path`). Each external function is a function `fn_<name>` of the program
  (`external`) that calls the C++ name with its parameters as the program holds them
  (`const&` for strings, lists and arrays, `&` for `inout`), `static_cast`s the result to
  the declared type, and turns a `std::exception` into `cf::fail` at the declaration
  (`cf::Failure` passes through). So calls, function values, `inout` and moves need
  nothing new. `cpp_sources` gives the C++ files to compile; `calls_cpp` says whether a
  program has an external function.
- `src/main.cpp`: `build` adds the C++ files after the translation unit on the native
  command line and `--link` arguments after the runtime library; for WebAssembly each
  file is compiled to an object of its own with the program's options and linked with
  it, and the objects are removed. `run` of a program that `calls_cpp` builds it in a new
  `conforma-run-XXXXXX` directory under the system's temporary directory, runs it with
  `std::system` (the same `--seed`, `--threads`, `--store` and arguments), removes the
  directory and returns the program's status (128 + the signal when one ended it);
  standard input as the program is refused (exit 2).
- Tests: `checker.a_function_written_in_cpp_takes_and_gives_what_crosses_to_cpp`,
  `format.an_extern_block_is_printed_as_it_is_written`,
  `codegen.a_function_written_in_cpp_is_called_through_a_function_that_turns_its_exceptions_into_errors`,
  `engine.a_program_that_calls_cpp_runs_compiled`, and
  `tests/native/compiled/extern.conforma` with `extern_geo.hpp` and `extern_geo.cpp`
  (only the compiled program runs, natively and in WebAssembly, against
  `extern.expected`). The example in "Calling C++" of `docs/language.md` is in a plain
  code block, not a `conforma` one: every `conforma` block is run by the interpreter,
  which refuses it. No test was rewritten.
- Left as they were: no Option, Result, map, struct or function crosses (a struct would
  need a C++ type the header agrees on); C++ cannot call back into Conforma; nothing
  checks that the header's declaration matches the `def` beyond what the C++ compiler
  reports when it compiles the call.

**Functions C and JavaScript call: done in pull request 36.** As it was built:

- `include/conforma/ast.hpp`: `FuncDecl::export_name`, the name written after `export
  def` (kept when a module's names are given their file); empty for other functions.
- `src/parser.cpp`: `export` in front of `def` (and only there, so `let export = 1;`
  works) sets it; the formatter prints `export ` in front of the `def`.
- `src/typecheck.cpp`: `check_export` (E0330): `main`, a function of a type, a name
  that is a word of C or C++, `malloc`, `free`, `exit`, `abort`, `Span`, `Value`, `cf`
  (names of the generated unit) or starts with `conforma_`, two exports of one name, an
  `inout` parameter, and a parameter or result that does not `crosses_to_c` (numbers up
  to 64 bits, Bool, String, Vec, and lists of numbers, so Bytes). A generic function or
  one that takes a function is refused where generic items are declared.
- `include/conforma/native.hpp`, `src/engine.cpp`: `native::ExportCall`, made at the start
  of each exported function. It takes the flag `export_busy` with compare-exchange and
  `spin_pause` (no lock), or fails at once when the thread is already in a call
  (`export_inside`); the first call builds the `Program` with the generated
  `conforma_program` and opens an `Engine` on it (`Engine::open_native`: the declarations
  applied, the actors registered, the statements outside functions run in a `NativeCtx`
  that is kept); `ctx()` is that context, with `stack_limit` set for the calling thread.
  `done()` lets the actors work until idle (`Engine::settle_native`); `failed()` abandons
  the call and renders the error with the program's sources. `conforma_error()` and
  `conforma_result()` read thread-local strings; `conforma_close()` closes the engine
  (actors passivated, state written) and drops it. `give()` copies a String's or a list's
  bytes to the result. In WebAssembly the destructor flushes `stdout`.
- `src/codegen.cpp`: the program's setup is the function `conforma_program`, which
  `main` calls; with `library` there is no `main` and no call of `fn_main`, and
  `exports()` writes an `extern "C"` function for each export that turns its C
  arguments into the program's types (a `std::string` from pointer and size, a
  `std::vector` from pointer and count), calls `fn_<name>`, and gives its result
  (through `cf::give` for a String or a list, then the length). `exports_header` writes
  the C header, `exports_js` the end of the WebAssembly loader (`conformaLoad`, with
  `TextEncoder`, typed arrays, `_malloc`/`_free` for the arguments and a `BigInt` for
  64-bit integers), `export_names` the names `em++` exports. Under Node.js the loader
  reads `name.wasm` from beside itself and hands Emscripten the bytes (`wasmBinary`):
  Emscripten 3.1.6 `fetch()`es the module wherever there is a `fetch`, and the one of
  Node.js 18 takes no file (the first run failed so: "Failed to parse URL").
- `src/wasm.cpp`: `library_link_options`: `--no-entry`, `-sENVIRONMENT=web,worker,node`
  (no `NODERAWFS`, so files are in memory), `-sWASM_BIGINT=1`,
  `-sEXPORTED_FUNCTIONS` with `_malloc`, `_free`, the three `conforma_` functions and
  each export, `-sEXPORTED_RUNTIME_METHODS=HEAPU8`.
- `src/main.cpp`: `build --lib` (refused with `--link`, exit 2; a program with no
  export, exit 1): natively the translation unit and each `extern` C++ file are compiled
  to objects and added with `ar rs` to a copy of `libconforma.a` named `name.a`, beside
  `name.h`, so a C program links one archive with `-pthread`; with `--target wasm`,
  `name.wasm` and `name.js` with the exports' loader. `emit-cpp --lib` writes the unit
  of a library.
- Tests: `checker.an_exported_function_takes_and_gives_what_crosses_to_c_and_javascript`,
  `format.an_exported_function_is_printed_as_it_is_written`,
  `codegen.an_exported_function_is_called_from_c_by_its_name`, seven checks in
  `tests/cli.sh` (`emit-cpp --lib`, a program that exports nothing, `--lib` with
  `--link`), and `tests/native/exported/exported.conforma`, a new kind in
  `tests/native.sh`: built with `--lib`, then called by `exported.c` (natively, compiled
  with `-Wall -Wextra -Werror`) and by `exported.js` (WebAssembly, in Node.js), both
  printing `exported.expected`: every type that crosses, an actor whose state stays
  between calls, a run-time error and the call after it, `close()` and a call after it.
  The build may leave nothing in the library's directory but its two files. No test was
  rewritten.
- Not verified: calls from
  several threads at once (the flag is there, no test makes two threads call); a call
  that nests deeper than the stack in WebAssembly (the program's loader catches the
  JavaScript engine's own stack end, the library's does not).

### A library in a browser: done in pull request 37

- `docker build --target browser`: `tests/browser.sh build` (in the stage of Emscripten)
  builds each program of `tests/native/exported/` with `--target wasm --lib` and writes a
  page that loads the library's loader and the program's JavaScript caller
  (`exported.js`, which now runs in Node.js and in a page: `calls(lib, put)`);
  `tests/browser.sh run` (in a Debian 13 stage with `chromium-headless-shell` and
  `busybox`) serves the pages with busybox's httpd on 127.0.0.1 (`.wasm` as
  `application/wasm`), loads each in Chromium's headless shell (`--dump-dom`,
  `--virtual-time-budget`) and compares the text of the page's `<pre id="out">` with
  `exported.expected`. Measured: Chromium 156.0.8078.149, `exported.conforma` ok.
- The docker stages install only what they use: `toolchain` has g++, cmake and make;
  clang is installed in `clang-toolchain`, a stage only the `clang` target uses. Installed
  sizes are in "Docker images and cache" above.
- No test was rewritten; `exported.js` was changed to run in a page as well, and prints
  the same lines under Node.js (the `wasm` target compares them).
- Not verified: Firefox and Safari; a page served from another origin than its library;
  a library in a worker.

### Nothing blocks: done in pull request 38

The owner's instruction of 2026-12-19: "Make sure no locks / blocks have been used for
paralle actors and parallel fused kernels only spin-wait and compare-exchange."
- `include/conforma/common.hpp`, `src/common.cpp`: `spin_while(word, seen, at_most)`
  spins (`backoff`: 64 `spin_pause`, then `std::this_thread::yield()`); no futex wait or
  wake (`park`/`unpark` are gone). `Signal::raise()` is a `fetch_add`; a waiter spins until
  the count moves.
- `src/value.cpp`: `Reply::wait_for` spins until the answer or the deadline (no
  `kParked` state).
- `src/actor.cpp`, `src/kernel.cpp`: no timed sleep and no `join`. A pool counts its
  `running` threads; on shutdown it raises the stop word, spins until `running` is 0 and
  detaches the threads.
- What it costs: an idle thread of a pool spins and yields, so it keeps asking for a core.
- Tests changed: `common.a_parked_thread_sleeps_until_the_word_changes` was rewritten as
  `common.a_spinning_thread_waits_until_the_word_changes`; `common.a_signal_never_loses_a_wake_up`
  now raises the signal with `raise()`; `actor.a_thread_asleep_on_a_reply_is_woken_by_the_answer`
  was renamed `actor.a_thread_spinning_on_a_reply_sees_the_answer` (same body).
- Measured: `test` 335 of 335, `tsan` 335 of 335 (ThreadSanitizer), `native` 130 programs,
  on that change alone.

### Fused math kernels: done in pull request 38 (item 10, part one)

- `include/conforma/math.h`: the C description of a kernel, the same for every backend:
  inputs (`VECTOR` `data[i]`, `BY_ROW` `rows[r][i]`, `BY_COL` `rows[c][i]`), scalars, the
  operations on one item in postfix order (`INPUT k`, `SCALAR k`, `ADD`, `SUB`, `MUL`,
  `DIV`, `NEG`), the shape (`MAP`, `SUM`, `SUM_SQRT`), `n`, `rows`, `cols`; the order of
  a sum written down (blocks of 4096 in order, 8 lanes, lanes added in pairs, no FMA);
  `conforma_register_math`, `conforma_math_cpu`.
- `include/conforma/math.hpp`: the CPU loops the compiled code and the interpreter call:
  `math::sum` (8 lanes unrolled), `math::map` (4 a step), `math::grid` (tiles of 4 x 4
  results by 256 items), shared out through a `Split` above `kParallelItems` (65,536)
  items, by blocks.
- `src/math.cpp`: the registry (a list grown by compare-exchange; `cpu` and `shared`
  reserved), `check` (a description that is not well formed is refused, with the reason),
  and the machine that runs a description (a stack of at most 64 places, tiles of 256).
- `src/fuse.hpp`: the planner the IR and the C++ back end share. An expression whose type
  is `Vec` made of `+ - * /` and unary `-` is a `MAP`; `dot` is a `SUM` of `x * y`, `norm`
  a `SUM_SQRT` of `x * x`; `matvec(m, x)`, `dots(a, b)`, `distances(m, q)` are sums over a
  grid. Its leaves (anything else) are evaluated once, left to right; the size checks
  (`joins`) run in postfix order, each at its operation's span.
- Interpreter: `OpCode::Fused` (`Module::kernels`), run by `run_kernel` in
  `src/engine.cpp`, which offers the kernel to the program's backend and else runs the
  CPU loops. The built-ins `dot`, `norm`, `matvec`, `dots`, `distances` go the same way.
- C++ back end: `kernel()` in `src/codegen.cpp` writes a lambda per kernel that checks
  the sizes, holds the description as constants (`static constexpr` code), and calls
  `cf::fused_map` / `fused_sum` / `fused_grid` / `fused_rows` (`include/conforma/native.hpp`)
  with the item written out as C++ (`p[i] * s0 + r[1][i]`), so the CPU loop is compiled,
  not interpreted. Compound `v += w` etc. go through `vector_operate`.
- `math { backend: name }`: parser, checker (E0306), engine (`Shared::math`; an unknown name
  is E0900 at the start).
- Behaviour changed: `v / s` divides each item (it multiplied by `1 / s`); `dot` and
  `norm` (and `kernels::dot` of the spaces) sum in the lane order; `-DCONFORMA_SIMD=ON`
  only adds `-mavx2` (the AVX2/FMA `dot` is gone).
- Measured (`docker build --target native-bench` with only `bench/vectors` in `bench/`, 4
  cores, best of three): compiled 240 ms (before, on `88779fc`: 4,778 ms), interpreted
  704 ms (before: 2,538 ms), hand-written C++ 176 ms; the same output, 402.881. On GitHub,
  pull request 38: `test`, `clang`, `sanitize` and `tsan` 351 of 351 each.
- New tests: `tests/test_math.cpp` (15), `codegen.arithmetic_on_vectors_is_a_fused_kernel_in_compiled_code`,
  `tests/native/vectors.conforma`, `vector_sizes_error.conforma`, `vectors_threads.conforma`
  (`threads: 4`; left out of the WebAssembly comparison like `par_collect.conforma`). No
  existing test was changed by this part.
- Part two, not done: a GPU backend (WebGPU in a page or a native GPU API; no GPU is in
  the docker stages, so it can be run only on a CPU stand-in here), a QPU backend (the
  quantum machine's backends are separate, `conforma_backend_vtable`), and the conformal
  algebra's products as kernels.

### The math backends `gpu` and `qpu` (item 10, part two)

The owner's instruction for the fallback, verbatim: "When QPU backend is not available
fallback on GPU simulated QPU and further if GPU backend is not available fallback to CPU
simulated GPU".

- `math { backend: gpu }` / `qpu` resolve, when the program starts, to the first available
  level (`resolve_gpu`, `resolve_qpu` in `src/math.cpp`):
  `gpu`: the host's GPU device -> the engine's Vulkan GPU -> the GPU simulated on the CPU;
  `qpu`: the host's QPU device -> the QPU's circuit simulated on whatever `gpu` resolves to.
  Each level is a `math::Backend` of its own with a `level` text and `Counts` (kernels run
  and handed back); `math::level_of` names it. A kernel a level of the QPU's simulation
  hands back (too large for the host's GPU device, say) is run by the GPU simulated on the
  CPU, with the same digits.
- Devices of the host: `conforma_register_math_device("gpu" | "qpu", {available, run},
  user)`, one of each kind, set once by compare-exchange; `available` is asked at each
  resolution. `conforma_math_use_vulkan(0 | 1)` keeps the chain off the Vulkan GPU (the
  tests use it to force "not available").
- The GPU simulated on the CPU (`src/math_gpu.cpp`) runs the compute shader's work,
  invocation by invocation (one item of a map; one lane of one block of a sum), on
  detached helper threads that claim runs of 64 by `fetch_add` (from 65,536 items up); the
  caller spins until they count themselves out. `join_lanes` joins the lanes and blocks in
  math.h's order: the Vulkan level calls the same function.
- The Vulkan GPU (`src/math_vulkan.cpp`, `src/math_gpu.comp`; `-DCONFORMA_GPU=ON`): the
  shader is compiled to SPIR-V by `glslangValidator` at build time (`math_gpu_spirv.h` in the
  build tree) and only loaded at run time. Vulkan is opened with `dlopen("libvulkan.so.1")`;
  the device must do `shaderFloat64`. Every value of the shader is `precise` (no
  contraction). Each call makes its own buffers, descriptor set, command pool and fence; the
  queue is taken by `SpinHold` for `vkQueueSubmit` only; the fence is polled with
  `vkGetFenceStatus` and `Backoff`. Without `CONFORMA_GPU` the file is three stubs (the
  plain g++ command and the WebAssembly library compile it).
- The QPU simulated (`src/math_qpu.cpp`): a sum of `X * Y`, at most 65,536 items and 256
  results. Per result: the items of X and Y are maps on the gpu level, |x|^2 and |y|^2 sums;
  the RY-tree angles of the two amplitude encodings (as `prepare_real_amplitudes`) on the
  CPU; the state of an ancilla and m <= 16 qubits held on the CPU; H on the ancilla, the
  tree of x on its |0> branch and of y on its |1> branch (one level of both trees at a time),
  H again, all as `gate` = two map kernels on the gpu level; P(ancilla = 1) a sum kernel;
  overlap = 1 - 2 P(1); result = |x| |y| overlap, or |x|^2 overlap when X and Y are one
  description (`norm`, `distances`: overlap exactly 1, so the CPU's digits). A map, another
  sum, a non-finite square or too large a kernel is handed back.
  `QuantumMachine::hadamard_kernel` is the same test on the quantum machine; the tests
  check the two agree to 1e-12.
- `math_backend()` (typecheck + engine built-in; compiled programs reach it through
  `ctx.builtin`), `Engine::math_report()`, `conforma run --verbose` (stderr line).
- Tests (`tests/test_math.cpp`): `the_chains_take_devices_of_the_host_one_of_each_kind`,
  `qpu_falls_back_to_the_gpu_and_the_gpu_to_the_cpu` (each step, forced through the test
  devices' `available` and `conforma_math_use_vulkan`), `a_program_and_the_report_say_which_level_ran`,
  `every_level_of_gpu_gives_the_digits_of_the_cpu` (25 kernels: maps, sums across blocks,
  70,000 items on threads, grids by row and by column, division, subnormals, infinities;
  bit for bit; the Vulkan level when there is one), `every_simulated_level_of_qpu_gives_the_same_digits`,
  `the_simulated_qpu_is_the_hadamard_test_of_the_quantum_machine`, `BENCH(math_levels)`.
  Changed: `a_backend_needs_a_free_name` (also refuses `gpu` and `qpu`, finds both).
  `tests/cli.sh`: `run --verbose` and `math_backend()`. `tests/gpu.sh` and the docker
  target `gpu` (lavapipe).
- Measured (docker, this machine, 4 processors, one run): target `test` 357 of 357 tests
  and 86 of 86 command-line checks; target `native` 136 programs the same compiled as
  interpreted; target `gpu` (lavapipe: "llvmpipe (LLVM 20.1.2, 256 bits)") 357 of 357
  tests, the Vulkan level bit for bit the CPU's on the 25 kernels of the test, the
  three simulated levels of `qpu` (on the GPU simulated on the CPU, on a host device, on
  Vulkan) bit for bit the same, at most 2.3 x 2^-52 of |x| |y| from the CPU's digits
  (matvec 7 x 5000), `norm` and `distances` the CPU's digits. `BENCH(math_levels)`, ms
  per kernel: dot of 2^20 items: cpu 0.83, gpu simulated 5.2, Vulkan on lavapipe 21.9;
  matvec 256 x 4096: 0.53, 5.7, 16.0; qpu, dot of 2^16: 128 on the simulated GPU, 147 on
  Vulkan; matvec 16 x 4096: 36, 151. (lavapipe runs on the same CPU, and each call makes
  and fills its buffers: a speed of a hardware GPU is not measured.)
- Not verified: a hardware GPU (only lavapipe, a software Vulkan device, has run the Vulkan
  level; on another device the digits are the tests' to check), a real QPU (no device of
  the host exists in this repository; the tests use one that runs on the CPU). CI runs the
  target `gpu` as a job of its own (pull request 40).

### Elliptic conformal geometry on the fused kernels (item 10, part three)

The owner's words, verbatim: "btw I presume we have elliptic conformal geometric algebra
math in the fused kernels as well" and "Did I instruct you that all math goes to fused
kernel?".

- `math.h`: operations on one value `ABS` = 8, `SQRT` = 9, `EXP` = 10, `ACOS` = 11, `ASIN` =
  12 (the last two clip to [-1, 1]); `math::one_value` and `math::apply` in `math.hpp` are
  what every CPU path computes. The compiled loops, `shared`, the fusion planner
  (`src/fuse.hpp`) and the C++ back end run them; `abs`, `sqrt`, `exp`, `acos`, `asin` of a
  `Vec` fuse with the arithmetic around them.
- The levels: the GPU simulated on the CPU runs them with `apply` (the CPU's digits); the
  shader (`src/math_gpu.comp`) runs `ABS` (8), and `vulkan_run` hands back a kernel with
  `SQRT` to `ASIN` (Vulkan has no double `exp`, `acos`, `asin`; its double `sqrt` is not
  correctly rounded); the QPU's `split_of` counts them as taking one value, so `X` and `Y`
  of a sum of `X * Y` may hold them (their items run on the gpu level, a kernel Vulkan
  hands back going to the simulated GPU).
- The geometry (`src/geometry.cpp`, `include/conforma/geometry.hpp`): distances in batches
  (one kernel for the dot products, one for the clipped `acos`, chord kernels for close
  pairs), `omega` one sum kernel over its anchors, `adapt` two map kernels, a batch `d_EC`;
  the index's search, candidate lists, reselection, refinement, brute force and pruning use
  the batches. Summing order changed: `omega` with two or more anchors sums the anchors in
  lane order, then adds `omega0`; the chord of close points (cosine above 0.999) is summed in
  lane order. No expected output changed.
- Elliptic conformal geometric algebra (`include/conforma/ecga.hpp`, `src/ecga.cpp`): 22
  `ga_` built-ins, each a kernel offered to the program's backend. A multivector is a `Vec` of
  2^(n+2) coordinates, n from 1 to 6 (the blade layout is in docs/language.md, "Geometric
  algebra"): points as null vectors, `e0`, `einf`, geometric, outer and inner products,
  reversion, grades, dual, norm, spheres and planes, meet and join, rotors, translators,
  dilators, applying a versor, the elliptic distance.
- Tests: `tests/test_ecga.cpp` (new), `tests/native/ecga.conforma` with `.expected`,
  `the_levels_run_the_operations_on_one_value` in `tests/test_math.cpp`, two examples in
  docs/language.md.
- Measured: see the pull request and CHANGELOG. `BENCH` of the index (20,000 points, dim
  32, 500 queries): recall, hops and distance evaluations unchanged; mean latency 425.6 ->
  316.8 us (elliptic), 382.4 -> 244.8 us (spherical), with other builds sharing the machine,
  so part of it is load.
- Not verified: a hardware GPU for the new operations; `wasm`, `clang`, `sanitize`, `tsan`,
  `direct`, `dist` before CI runs them.

### 5. Moving the meaning engine onto Conforma

A separate project in `svr-net/meaning`; not started. What the engine needs from the
language is item 4's list above. Besides it, the survey found: Conforma already covers
error values, function values, streaming files, arguments and standard input, sorting
(no priority queue), UTF-8 at the byte level, Bytes, U8 .. U128 and bit operations;
`pack` cannot write the engine's `.synprog` (its layout is fixed), which no longer
matters: by the owner's correction after 0.6.0 the engine keeps no `.synprog` and stores in
Conforma's own binary format; parts of the engine
are graphs of pointers and globals that would become values (about 22,000 lines); and
two smaller needs, complex amplitudes for the quantum parts and control of the heap, are
not on the list yet. Its state and rules are in that
repository's `CLAUDE.md` and `HANDOVER.md`. Start with a list of what the engine needs
from the language (what it stores, in Conforma's own binary format, read and written in
bounded memory,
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
- What a compiled program carries (`native::Program`): the parts of the runtime it uses, its
  declarations and the source lines an error can be at.
  - A part (`native::spaces`, `qubits`, `algebra`, `grammars`, `links` in `engine.cpp`) sets
    the pointers of `native::Parts` to its operations; nothing else in the runtime names
    them, so the linker (`--gc-sections`) leaves the code of a part out of a program that
    does not list it. `Generator::parts_used` finds the parts from the built-ins and the
    declarations. The interpreter has every part. A new group of built-ins that is large and
    that few programs use is a new part; what the rest of the engine calls directly is in
    every program.
  - `src/declared.cpp` writes the settings, spaces, gates, calibrations and actors' options
    as bytes and reads them back when the program starts. A new field of those declarations
    that the runtime reads is written there too.
  - `Generator::span` notes each line that it writes into the code; the others are left empty.
- `include/conforma/map.hpp`: `OrderedMap` (the language's maps), `NameTable` (names and their
  labels: a space's directory, the tags), both on `SlotTable`, and `ShortList`, the lists an
  index keeps for each entry.
- `src/stdlib.cpp`: the library, as Conforma text. `src/actor.cpp`: the actor runtime.
- Tests: `tests/test_*.cpp` (`TEST(group, name)`, `CHECK`, `CHECK_EQ`, `CHECK_MSG`,
  `CHECK_REJECTS(source, "E0311")`, `CHECK_ACCEPTS(source)`, `formatted(source)`; engine
  tests print through a `Sink`), `tests/cli.sh`, `tests/native.sh` with `tests/native/`
  (`name.conforma` and `name.expected`: standard output, standard error, a line `exit N`).
  Every ```conforma block in `docs/language.md` is run by the tests, and compared with
  the block after the word `prints` when there is one.
- The counts table in `README.md` ("Measured") is filled from the final logs of `test`
  and `native`.
