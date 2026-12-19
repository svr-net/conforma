#!/bin/sh
# Uses the conforma binary the way a person would: every example against its expected
# output, every rejected program against its expected diagnostics, and one pass over each
# command. The Dockerfile runs it; its output is written to cli.txt.
#
#   tests/cli.sh <absolute path of conforma> <absolute path of examples/>
set -u
bin=$1
examples=$2
tmp=$(mktemp -d)
failures=0

fail() {
  echo "FAIL  $*"
  failures=$((failures + 1))
}

for f in "$examples"/*.conforma; do
  name=$(basename "$f")
  "$bin" fmt --check "$f" > /dev/null 2>&1 || fail "$name is not in canonical form"
  if "$bin" run "$f" > "$tmp/out.txt" 2> "$tmp/err.txt"; then
    if cmp -s "$tmp/out.txt" "${f%.conforma}.expected"; then echo "ok    run $name"; else fail "run $name printed something else"; fi
  else
    fail "run $name: $(head -n 3 "$tmp/err.txt")"
  fi
done

cd "$examples/errors" || exit 1
for f in *.conforma; do
  if "$bin" check "$f" > "$tmp/out.txt" 2>&1; then
    fail "check $f accepted a program it must reject"
  elif cmp -s "$tmp/out.txt" "${f%.conforma}.expected"; then
    echo "ok    check errors/$f"
  else
    fail "check errors/$f reported something else"
  fi
done

# has <text> <file> <what>: the file contains the text.
has() {
  if grep -q -- "$1" "$2"; then echo "ok    $3"; else fail "$3: no \"$1\" in the output"; fi
}

"$bin" check --json space_mix.conforma > "$tmp/json.txt" 2>&1
has '"code":"E0301"' "$tmp/json.txt" "check --json"

"$bin" explain "$examples/semantic_search.conforma" > "$tmp/explain.txt" 2>&1 || fail "explain semantic_search"
has "nearest in Docs: descend -> beam -> take" "$tmp/explain.txt" "explain: the route plan"
has "beam layer 0" "$tmp/explain.txt" "explain: the layers of a route"
"$bin" explain "$examples/actors.conforma" > "$tmp/explain.txt" 2>&1 || fail "explain actors"
has "Account/alice                activated" "$tmp/explain.txt" "explain: actor lifecycle"
has "ask Account/alice Balance" "$tmp/explain.txt" "explain: messages"
"$bin" explain --ir "$examples/quantum.conforma" > "$tmp/explain.txt" 2>&1 || fail "explain --ir quantum"
has "measure p1=" "$tmp/explain.txt" "explain: quantum instructions"
"$bin" explain --json "$examples/effects.conforma" > "$tmp/explain.txt" 2>&1 || fail "explain --json effects"
has '"kind":"route"' "$tmp/explain.txt" "explain --json"

"$bin" export-qasm "$examples/quantum.conforma" -o "$tmp/out.qasm" > /dev/null 2>&1 || fail "export-qasm"
has "OPENQASM 3.0;" "$tmp/out.qasm" "export-qasm: header"
has "ctrl @ x" "$tmp/out.qasm" "export-qasm: modifiers"

printf 'let x = 2;\nactor A { on M(n: Int) -> Int { return n * x0; } }\nprint(x * 21);\n:quit\n' | "$bin" repl > "$tmp/repl.txt" 2>&1
has "42" "$tmp/repl.txt" "repl: a chunk sees the one before"
has "E0300" "$tmp/repl.txt" "repl: an error does not end the session"

"$bin" run --threads 2 "$examples/semantic_search.conforma" > "$tmp/out.txt" 2>&1 || fail "run --threads 2"
if cmp -s "$tmp/out.txt" "$examples/semantic_search.expected"; then echo "ok    run --threads 2 prints the same"; else fail "run --threads 2 printed something else"; fi

"$bin" run --seed 1 "$examples/quantum.conforma" > "$tmp/a.txt" 2>&1
"$bin" run --seed 1 "$examples/quantum.conforma" > "$tmp/b.txt" 2>&1
if cmp -s "$tmp/a.txt" "$tmp/b.txt"; then echo "ok    the same seed prints the same"; else fail "two runs with one seed differ"; fi

printf 'print(6 * 7);\n' | "$bin" run - > "$tmp/out.txt" 2>&1
has "42" "$tmp/out.txt" "run - reads standard input"

# run --verbose: the level the chain of the math backend resolved to, on stderr. Without a
# Vulkan GPU in the build (here) `qpu` is simulated on the gpu simulated on the CPU.
printf 'math { backend: qpu }\nprint(dot([1.0, 2.0, 3.0], [4.0, 5.0, 6.0]), math_backend());\n' > "$tmp/qpu.conforma"
"$bin" run --verbose "$tmp/qpu.conforma" > "$tmp/out.txt" 2> "$tmp/err.txt" || fail "run --verbose"
has "^32 qpu simulated on the gpu" "$tmp/out.txt" "run: math_backend() names the level"
has "^math backend: qpu simulated on the gpu.* (1 kernel ran there, 0 handed back to the CPU)$" "$tmp/err.txt" "run --verbose: the level and what it ran"

"$bin" bench --n 300 --queries 10 > "$tmp/bench.txt" 2>&1 || fail "bench"
has "recall@10=" "$tmp/bench.txt" "bench"

# A program of several files, with its own arguments and an exit status.
mkdir -p "$tmp/app/lib"
printf 'import "lib/words.conforma";\n\ndef main(args: List<String>) -> Int {\n  print(greeting(args[0]), len(args));\n  return LIMIT;\n}\n' > "$tmp/app/main.conforma"
printf 'const LIMIT = 7;\n\ndef greeting(name: String) -> String {\n  return "hello, " + name;\n}\n' > "$tmp/app/lib/words.conforma"
"$bin" run "$tmp/app/main.conforma" world again -- -x --seed > "$tmp/out.txt" 2>&1
status=$?
has "hello, world 4" "$tmp/out.txt" "run: imports, and the program's own arguments"
[ "$status" -eq 7 ] && echo "ok    run: the exit status is what main returns" || fail "run: main returned 7, the status was $status"
"$bin" check "$tmp/app/main.conforma" > "$tmp/out.txt" 2>&1 || fail "check of a program of two files"
has "no errors" "$tmp/out.txt" "check: a program of two files"
"$bin" fmt --check "$tmp/app/main.conforma" > /dev/null 2>&1 && "$bin" fmt --check "$tmp/app/lib/words.conforma" > /dev/null 2>&1 \
  && echo "ok    fmt keeps imports and constants" || fail "fmt changed an import or a constant"

# An error in an imported file is shown in that file, with its line.
printf 'const LIMIT = 7;\n\ndef greeting(name: String) -> String {\n  return len(name);\n}\n' > "$tmp/app/lib/words.conforma"
if "$bin" check "$tmp/app/main.conforma" > "$tmp/out.txt" 2>&1; then fail "check accepted a wrong imported file"; fi
has "lib/words.conforma:4:10: error\[E0309\]" "$tmp/out.txt" "check: an error names its own file"
has "  return len(name);" "$tmp/out.txt" "check: and shows that file's line"
"$bin" check --json "$tmp/app/main.conforma" > "$tmp/json.txt" 2>&1
has 'lib/words.conforma","line":4' "$tmp/json.txt" "check --json: the file of each error"
printf 'import "nowhere.conforma";\n' > "$tmp/app/alone.conforma"
"$bin" check "$tmp/app/alone.conforma" > "$tmp/out.txt" 2>&1
has "E0213" "$tmp/out.txt" "check: an import that cannot be read"

# A main that returns an Err ends with the message and the status 1.
printf 'def main() -> Result<Unit, String> {\n  return Err("nothing to do");\n}\n' | "$bin" run - > "$tmp/out.txt" 2>&1
status=$?
has "error: nothing to do" "$tmp/out.txt" "run: the Err of main is reported"
[ "$status" -eq 1 ] && echo "ok    run: an Err of main exits with 1" || fail "run: an Err of main exited with $status"

# The library: its modules are listed, printed in canonical form, and imported by name.
"$bin" lib > "$tmp/lib.txt" 2>&1 || fail "lib"
has "std:list - working on lists." "$tmp/lib.txt" "lib: the modules"
for module in $(sed 's/ .*//' "$tmp/lib.txt"); do
  "$bin" lib "$module" > "$tmp/module.conforma" 2> /dev/null && "$bin" fmt --check "$tmp/module.conforma" > /dev/null 2>&1 \
    && echo "ok    lib $module is in canonical form" || fail "lib $module is not in canonical form"
done
"$bin" lib std:nothing > /dev/null 2>&1 && fail "lib printed a module the library does not have"
printf 'import "std:list";\nimport "std:text";\n\ndef main() -> Int {\n  var words = split("pear fig apple", " ");\n  words.sort();\n  print(join(words, ","), words.collect(fn(w) => len(w)));\n  return 0;\n}\n' > "$tmp/uses.conforma"
"$bin" run "$tmp/uses.conforma" > "$tmp/out.txt" 2>&1 || fail "run of a program that imports the library"
has "apple,fig,pear \[5, 3, 4\]" "$tmp/out.txt" "run: a program that imports the library"
"$bin" fmt --check "$tmp/uses.conforma" > /dev/null 2>&1 && echo "ok    fmt keeps an import of the library" || fail "fmt changed an import of the library"
# A mistake that shows inside a module: the module's own line, and the call that asked.
printf 'import "std:list";\n\ndef double(n: Int) -> Int {\n  return n * 2;\n}\n\ndef main() {\n  let fs: List<Fn(Int) -> Int> = [double];\n  print(fs.contains(double));\n}\n' > "$tmp/wrong.conforma"
if "$bin" check "$tmp/wrong.conforma" > "$tmp/out.txt" 2>&1; then fail "check accepted a compare of functions"; fi
has "^std:list:[0-9]*:[0-9]*: error\[E0302\]" "$tmp/out.txt" "check: a mistake inside a module names the module"
has "wrong.conforma:9:9: note\[E0302\]: \`contains<Fn(Int) -> Int>\` is made for this call" "$tmp/out.txt" "check: and the call that asked for it"
# A type that lacks the trait a library function asks for: the call is the mistake, not the module.
printf 'import "std:list";\n\nstruct P {\n  n: Int,\n}\n\ndef main() {\n  var ps = [P(2), P(1)];\n  ps.sort();\n}\n' > "$tmp/unordered.conforma"
if "$bin" check "$tmp/unordered.conforma" > "$tmp/out.txt" 2>&1; then fail "check accepted a sort of structs"; fi
has "unordered.conforma:9:3: error\[E0324\]: \`T\` of \`sort\` asks for \`Ordered\`, and P does not have it" "$tmp/out.txt" "check: a sort of structs is refused at the call"
grep -q "^std:list:" "$tmp/out.txt" && fail "check: a sort of structs named a line of the module" || echo "ok    check: and no line of the module is shown"
# An escape a string does not know is an error, not the character without its backslash.
printf 'print("a\\qb");\n' > "$tmp/escape.conforma"
if "$bin" check "$tmp/escape.conforma" > "$tmp/out.txt" 2>&1; then fail "check accepted an unknown escape"; fi
has "error\[E0105\]" "$tmp/out.txt" "check: an unknown escape in a string"

# The store of the reference ("State that outlasts the program" in docs/language.md): the
# program there, run twice, prints what the reference says each run prints. The three
# blocks after the marker are the program and the output of the first and the second run.
reference="$examples/../docs/language.md"
mkdir -p "$tmp/store"
awk -v dir="$tmp/store" '
  BEGIN { n = 0 }
  /^<!-- the store example/ { on = 1; next }
  on && /^```$/ { if (inside) { inside = 0; n += 1; if (n == 3) exit } else { inside = 1 }; next }
  on && inside { print > (dir "/block" n ".txt") }
' "$reference"
cp "$tmp/store/block0.txt" "$tmp/store/tally.conforma"
(cd "$tmp/store" && "$bin" run tally.conforma > "$tmp/store/run1.txt" 2>&1 && "$bin" run tally.conforma > "$tmp/store/run2.txt" 2>&1)
if cmp -s "$tmp/store/run1.txt" "$tmp/store/block1.txt" && cmp -s "$tmp/store/run2.txt" "$tmp/store/block2.txt"; then
  echo "ok    run: the store of the reference keeps the state from one run to the next"
else
  fail "run: the store of the reference: $(head -n 2 "$tmp/store/run1.txt") / $(head -n 2 "$tmp/store/run2.txt")"
fi
[ -f "$tmp/store/tally.state/Tally@main.snap" ] && echo "ok    run: one file for the actor in the store" || fail "run: no file for Tally(\"main\") in the store"
# --store names another directory for one run: it starts from nothing, the store of the
# program is left as it was.
(cd "$tmp/store" && "$bin" run --store elsewhere tally.conforma > "$tmp/store/run3.txt" 2>&1)
if cmp -s "$tmp/store/run3.txt" "$tmp/store/block1.txt" && [ -f "$tmp/store/elsewhere/Tally@main.snap" ]; then
  echo "ok    run --store names another store"
else
  fail "run --store: $(head -n 2 "$tmp/store/run3.txt")"
fi
# A field whose type changed is refused, and the run fails with the field named.
sed 's/state count: Int = 0;/state count: Float = 0.0;/; s/on Note(word: String) -> Int {/on Note(word: String) -> Float {/; s/count += 1;/count += 1.0;/' \
  "$tmp/store/tally.conforma" > "$tmp/store/changed.conforma"
(cd "$tmp/store" && "$bin" run changed.conforma > "$tmp/store/run4.txt" 2>&1)
status=$?
has "holds \`count\` as \`Int\`, and the program declares it as \`Float\`" "$tmp/store/run4.txt" "run: a stored field of another type is refused"
[ "$status" -eq 1 ] && echo "ok    run: and the run exits with 1" || fail "run: a refused stored state exited with $status"
(cd "$tmp/store" && "$bin" run tally.conforma > "$tmp/store/run5.txt" 2>&1)
has "^5 6$" "$tmp/store/run5.txt" "run: the refused run left the stored state as it was"

# The log of the store: a process killed with SIGKILL at a random point loses nothing it
# acknowledged. The program asks Add(i) again and again and prints each answer (the
# acknowledgement); after the kill, a second program reads the count and the sum back: the
# count is at least the last answer printed, and the sum is that of every count up to it
# (each Add adds the count it makes, so a lost or doubled change shows). The interpreter on
# one thread and on two, and the program compiled ahead of time, ten times each.
mkdir -p "$tmp/kill"
cat > "$tmp/kill/counter.conforma" <<'END'
system {
  store: "kill.state",
}

actor Counter {
  state count: Int = 0;
  state sum: Int = 0;

  on Add(i: Int) -> Int {
    count += 1;
    sum += i;
    return count;
  }

  on Count() -> Int {
    return count;
  }

  on Sum() -> Int {
    return sum;
  }
}
END
cp "$tmp/kill/counter.conforma" "$tmp/kill/acks.conforma"
cat >> "$tmp/kill/acks.conforma" <<'END'

let c = Counter("main");
let start = await c ? Count();
var i = 0;
while (i < 100000000) {
  i += 1;
  print("ack", await c ? Add(start + i));
}
END
cp "$tmp/kill/counter.conforma" "$tmp/kill/read.conforma"
cat >> "$tmp/kill/read.conforma" <<'END'

let c = Counter("main");
print(await c ? Count(), await c ? Sum());
END
line_buffered=""
command -v stdbuf > /dev/null 2>&1 && line_buffered="stdbuf -oL"
kill_runs() {  # <label> <command that runs acks.conforma ...>
  label=$1
  shift
  rm -rf "$tmp/kill/kill.state"
  lost=0
  most=0
  for r in 1 2 3 4 5 6 7 8 9 10; do
    (cd "$tmp/kill" && exec $line_buffered "$@" > "$tmp/kill/acks.txt" 2>&1) &
    pid=$!
    sleep "0.$(( $(od -An -N2 -tu2 /dev/urandom) % 8 + 2 ))"
    kill -9 "$pid" 2> /dev/null
    wait "$pid" 2> /dev/null
    acked=$(grep '^ack ' "$tmp/kill/acks.txt" | tail -n 1 | cut -d' ' -f2)
    acked=${acked:-0}
    (cd "$tmp/kill" && "$bin" run read.conforma > "$tmp/kill/read.txt" 2>&1)
    got=$(cut -d' ' -f1 "$tmp/kill/read.txt")
    sum=$(cut -d' ' -f2 "$tmp/kill/read.txt")
    if [ -z "$got" ] || [ "$got" -lt "$acked" ] || [ "$sum" != "$(( got * (got + 1) / 2 ))" ]; then
      lost=$((lost + 1))
      echo "      run $r: acknowledged $acked, read back $(cat "$tmp/kill/read.txt")"
    fi
    most=$acked
  done
  if [ "$lost" -eq 0 ] && [ "$most" -gt 0 ]; then
    echo "ok    $label: killed ten times, every acknowledged change was there ($most acknowledged by the last run)"
  else
    fail "$label: $lost of ten kills lost an acknowledged change (or nothing was acknowledged: $most)"
  fi
}
kill_runs "run: the log of the store" "$bin" run acks.conforma
kill_runs "run --threads 2: the log of the store" "$bin" run --threads 2 acks.conforma
if "$bin" build "$tmp/kill/acks.conforma" -o "$tmp/kill/acks" > "$tmp/kill/build.txt" 2>&1; then
  kill_runs "build: the log of the store in a compiled program" "$tmp/kill/acks"
else
  fail "build of the kill test: $(head -n 3 "$tmp/kill/build.txt")"
fi

# A package: the program's directory holds conforma.package, the packages it needs are in
# packages/<name>; a version its manifest does not take is refused before anything runs.
mkdir -p "$tmp/pkg/packages/geometry" "$tmp/pkg/tools"
printf 'name app\nversion 0.1.0\nneeds geometry 1.0\n' > "$tmp/pkg/conforma.package"
printf 'name geometry\nversion 1.3.0\n' > "$tmp/pkg/packages/geometry/conforma.package"
printf 'def area(side: Float) -> Float {\n  return side * side;\n}\n' > "$tmp/pkg/packages/geometry/shapes.conforma"
printf 'import "geometry:shapes" as shapes;\n\nprint(shapes.area(2.0));\n' > "$tmp/pkg/tools/main.conforma"
(cd "$tmp/pkg/tools" && "$bin" run main.conforma > "$tmp/out.txt" 2>&1)
has "^4$" "$tmp/out.txt" "run: a program of a package uses the package it needs"
printf 'name app\nversion 0.1.0\nneeds geometry 2.0\n' > "$tmp/pkg/conforma.package"
(cd "$tmp/pkg/tools" && "$bin" check main.conforma > "$tmp/out.txt" 2>&1)
status=$?
has "error\[E0215\]: \`app\` needs \`geometry\` 2.0 (../conforma.package:3), and ../packages/geometry holds geometry 1.3.0" "$tmp/out.txt" "check: a version the program does not take is refused"
[ "$status" -eq 1 ] && echo "ok    check: and exits with 1" || fail "check: a refused package version exited with $status"

# `build --target wasm` refuses what a WebAssembly program does not have before it looks for
# Emscripten or the runtime (neither is here); a target that does not exist is a wrong command line.
printf 'system {\n  threads: 3,\n}\n\nprint("one");\n' > "$tmp/pool.conforma"
"$bin" build --target wasm "$tmp/pool.conforma" -o "$tmp/pool" > "$tmp/out.txt" 2>&1
status=$?
has "pool.conforma:2:3: error\[E0801\]: \`threads: 3\`: a WebAssembly program has no pool of threads" "$tmp/out.txt" "build --target wasm: a pool of threads is refused"
[ "$status" -eq 1 ] && [ ! -e "$tmp/pool.js" ] && [ ! -e "$tmp/pool.cpp" ] && echo "ok    build --target wasm: a refused program exits with 1 and writes nothing" \
  || fail "build --target wasm: a refused program exited with $status"
"$bin" build --target mips "$examples/tour.conforma" -o "$tmp/tour" > "$tmp/out.txt" 2>&1
[ $? -eq 2 ] && echo "ok    build: an unknown target exits with 2" || fail "build: an unknown target must exit with 2"
has "target is native or wasm, not mips" "$tmp/out.txt" "build: an unknown target is named"

# A program that calls C++: `run` builds it in a directory of its own, runs it with its
# arguments, gives its exit status and removes the directory; a C++ file of the block is
# compiled with it, an object named with --link is linked in. The interpreter refuses it.
mkdir -p "$tmp/cpp/work"
cat > "$tmp/cpp/twice.hpp" <<'END'
#include <cstdint>
std::int64_t twice(std::int64_t x);
std::int64_t thrice(std::int64_t x);
END
printf '#include "twice.hpp"\nstd::int64_t twice(std::int64_t x) { return 2 * x; }\n' > "$tmp/cpp/twice.cpp"
printf '#include "twice.hpp"\nstd::int64_t thrice(std::int64_t x) { return 3 * x; }\n' > "$tmp/cpp/thrice.cpp"
cat > "$tmp/cpp/calls.conforma" <<'END'
extern "twice.hpp", "twice.cpp" {
  def twice(x: Int) -> Int;
  def thrice(x: Int) -> Int;
}

def main(args: List<String>) -> Int {
  print(twice(len(args)), thrice(len(args)));
  return 3;
}
END
if ${CXX:-c++} -c "$tmp/cpp/thrice.cpp" -o "$tmp/cpp/thrice.o" 2> "$tmp/out.txt"; then
  (cd "$tmp/cpp/work" && TMPDIR="$tmp/cpp/work" "$bin" run --link "$tmp/cpp/thrice.o" ../calls.conforma a b > "$tmp/cpp/run.txt" 2>&1)
  status=$?
  has "^4 6$" "$tmp/cpp/run.txt" "run: a program that calls C++ is built and runs compiled, with its arguments"
  [ "$status" -eq 3 ] && echo "ok    run: and exits with what its main returns" || fail "run: a program that calls C++ exited with $status: $(head -n 3 "$tmp/cpp/run.txt")"
  [ -z "$(ls -A "$tmp/cpp/work")" ] && echo "ok    run: the directory it was built in is removed" || fail "run: left $(ls -A "$tmp/cpp/work")"
else
  fail "run: no C++ compiler to make the object of thrice.cpp: $(head -n 3 "$tmp/out.txt")"
fi
(cd "$tmp/cpp/work" && TMPDIR="$tmp/cpp/work" "$bin" run ../calls.conforma > "$tmp/cpp/run.txt" 2>&1)
status=$?
[ "$status" -ne 0 ] && grep -q "thrice" "$tmp/cpp/run.txt" && echo "ok    run: a C++ function that is not linked in is reported by the linker" \
  || fail "run: without the object of thrice.cpp exited with $status"
[ -z "$(ls -A "$tmp/cpp/work")" ] && echo "ok    run: a build that failed leaves no directory" || fail "run: a failed build left $(ls -A "$tmp/cpp/work")"
"$bin" run - < "$tmp/cpp/calls.conforma" > "$tmp/out.txt" 2>&1
[ $? -eq 2 ] && echo "ok    run: a program that calls C++ is not taken from standard input" || fail "run: a program that calls C++ from standard input must exit with 2"
has "is built before it runs: give it as a file" "$tmp/out.txt" "run: and says why"
"$bin" explain "$tmp/cpp/calls.conforma" > "$tmp/out.txt" 2>&1
status=$?
has "calls.conforma:2:7: error\[E0802\]: \`twice\` is written in C++: a program that calls C++ runs compiled" "$tmp/out.txt" "explain: the interpreter refuses a program that calls C++"
[ "$status" -eq 1 ] && echo "ok    explain: and exits with 1" || fail "explain: a program that calls C++ exited with $status"
"$bin" build "$tmp/cpp/calls.conforma" --link > "$tmp/out.txt" 2>&1
[ $? -eq 2 ] && echo "ok    build: --link without a value exits with 2" || fail "build: --link without a value must exit with 2"

# A library (`build --lib`): the functions a program exports, for C and JavaScript.
# tests/native.sh builds one and calls it from C and from JavaScript.
mkdir -p "$tmp/lib"
printf 'export def add(a: Int, b: Int) -> Int {\n  return a + b;\n}\n' > "$tmp/lib/add.conforma"
"$bin" emit-cpp --lib "$tmp/lib/add.conforma" > "$tmp/lib/add.cpp" 2> "$tmp/out.txt"
[ $? -eq 0 ] && grep -q '^extern "C" std::int64_t add(std::int64_t p_a, std::int64_t p_b) {$' "$tmp/lib/add.cpp" && ! grep -q "int main(" "$tmp/lib/add.cpp" \
  && echo "ok    emit-cpp --lib: a C function for each exported function, and no main" || fail "emit-cpp --lib: $(head -n 3 "$tmp/out.txt")"
"$bin" emit-cpp "$tmp/lib/add.conforma" > "$tmp/lib/add.cpp" 2> "$tmp/out.txt"
grep -q "int main(" "$tmp/lib/add.cpp" && ! grep -q 'extern "C"' "$tmp/lib/add.cpp" \
  && echo "ok    emit-cpp: a program that exports functions is still a program" || fail "emit-cpp: of a program that exports functions"
(cd "$tmp/lib" && "$bin" build --lib "$examples/tour.conforma" -o none > "$tmp/out.txt" 2>&1)
[ $? -eq 1 ] && echo "ok    build --lib: a program that exports nothing exits with 1" || fail "build --lib: a program that exports nothing must exit with 1"
has "exports no function: a library is what C and JavaScript call, its \`export def\`s" "$tmp/out.txt" "build --lib: and says why"
[ -z "$(ls "$tmp/lib" | grep none)" ] && echo "ok    build --lib: and writes nothing" || fail "build --lib: wrote $(ls "$tmp/lib")"
"$bin" build --lib --link -lz "$tmp/lib/add.conforma" > "$tmp/out.txt" 2>&1
[ $? -eq 2 ] && echo "ok    build --lib: --link exits with 2" || fail "build --lib: --link must exit with 2"
has "goes to the program that links the library" "$tmp/out.txt" "build --lib: and says where --link goes"

# What the command reads and writes: a directory given as the program, a file it cannot
# write, a build that stops before the compiler. `ulimit -f 0` lets no byte be written to a
# file (and SIGXFSZ, ignored, turns that into an error of the write). A build for coverage
# says on stderr that it cannot write its counts there: those lines (gcov's) are dropped.
io="$tmp/io"
mkdir -p "$io"
"$bin" run "$io" > "$tmp/out.txt" 2>&1
status=$?
[ "$status" -eq 2 ] && [ "$(cat "$tmp/out.txt")" = "conforma: cannot read $io" ] && echo "ok    run: a directory is not a program, it cannot be read" \
  || fail "run of a directory: exit $status: $(head -n 2 "$tmp/out.txt")"
"$bin" fmt "$io" > "$tmp/out.txt" 2>&1
status=$?
[ "$status" -eq 2 ] && [ "$(cat "$tmp/out.txt")" = "conforma: cannot read $io" ] && echo "ok    fmt: a directory cannot be read" \
  || fail "fmt of a directory: exit $status: $(head -n 2 "$tmp/out.txt")"
mkdir "$io/part.conforma"
printf 'import "part.conforma";\n\nprint(1);\n' > "$io/main.conforma"
"$bin" check "$io/main.conforma" > "$tmp/out.txt" 2>&1
status=$?
[ "$status" -eq 1 ] && has "main.conforma:1:1: error\[E0213\]" "$tmp/out.txt" "check: an import of a directory cannot be read" \
  || fail "check of an import of a directory: exit $status"
printf 'print( 1+2 );\n' > "$io/ugly.conforma"
out=$( (trap '' XFSZ; ulimit -f 0; "$bin" fmt --write "$io/ugly.conforma" 2>&1; echo "exit $?") | grep -v -e '^profiling:' -e '^libgcov profiling error:')
if [ "$out" = "conforma: cannot write $io/ugly.conforma
exit 2" ] && [ "$(cat "$io/ugly.conforma")" = "print( 1+2 );" ] && [ "$(ls "$io" | tr '\n' ' ')" = "main.conforma part.conforma ugly.conforma " ]; then
  echo "ok    fmt --write: a file it cannot write is reported, with the status 2, and left as it was"
else
  fail "fmt --write without room to write: $out / $(cat "$io/ugly.conforma") / $(ls "$io" | tr '\n' ' ')"
fi
"$bin" fmt --write "$io/ugly.conforma" > "$tmp/out.txt" 2>&1
status=$?
[ "$status" -eq 0 ] && [ ! -s "$tmp/out.txt" ] && [ "$(cat "$io/ugly.conforma")" = "print(1 + 2);" ] \
  && echo "ok    fmt --write: the file in canonical form" || fail "fmt --write: exit $status, the file holds $(cat "$io/ugly.conforma")"
printf 'let q = qubit();\nh q;\nlet b = measure q;\n' > "$io/coin.conforma"
out=$( (trap '' XFSZ; ulimit -f 0; "$bin" export-qasm "$io/coin.conforma" -o "$io/out.qasm" 2>&1; echo "exit $?") | grep -v -e '^profiling:' -e '^libgcov profiling error:')
if [ "$out" = "conforma: cannot write $io/out.qasm
exit 2" ]; then
  echo "ok    export-qasm -o: a file it cannot write is reported, with the status 2"
else
  fail "export-qasm -o without room to write: $out"
fi
# A runtime of empty files gets `build` past looking for one (--runtime); a directory stands
# where the archive of a library, or the loader of a WebAssembly program, is to be written.
mkdir -p "$io/rt/include/conforma" "$io/rt/lib/wasm" "$io/b/four.a"
: > "$io/rt/include/conforma/native.hpp"
: > "$io/rt/lib/libconforma.a"
: > "$io/rt/lib/wasm/libconforma.a"
printf 'export def four() -> Int {\n  return 4;\n}\n' > "$io/b/four.conforma"
(cd "$io/b" && "$bin" build --lib --runtime "$io/rt" four.conforma -o four > "$tmp/out.txt" 2>&1)
status=$?
[ "$status" -eq 2 ] && grep -q "^conforma: cannot write four.a: " "$tmp/out.txt" \
  && echo "ok    build --lib: an archive it cannot write is reported, with the status 2" || fail "build --lib over a directory: exit $status: $(head -n 2 "$tmp/out.txt")"
[ "$(ls "$io/b" | tr '\n' ' ')" = "four.a four.conforma " ] && echo "ok    build --lib: and the C++ and the header it wrote are removed" \
  || fail "build --lib that stopped left $(ls "$io/b" | tr '\n' ' ')"
rmdir "$io/b/four.a"
mkdir "$io/b/four.loader.js"
(cd "$io/b" && "$bin" build --target wasm --runtime "$io/rt" four.conforma -o four > "$tmp/out.txt" 2>&1)
status=$?
[ "$status" -eq 2 ] && [ "$(cat "$tmp/out.txt")" = "conforma: cannot write four.loader.js" ] \
  && echo "ok    build --target wasm: a loader it cannot write is reported, with the status 2" || fail "build --target wasm over a directory: exit $status: $(head -n 2 "$tmp/out.txt")"
[ "$(ls "$io/b" | tr '\n' ' ')" = "four.conforma four.loader.js " ] && echo "ok    build --target wasm: and the C++ it wrote is removed" \
  || fail "build --target wasm that stopped left $(ls "$io/b" | tr '\n' ' ')"
(cd "$io/b" && "$bin" build --target wasm --keep-cpp --runtime "$io/rt" four.conforma -o four > /dev/null 2>&1)
[ "$(ls "$io/b" | tr '\n' ' ')" = "four.conforma four.cpp four.loader.js " ] && echo "ok    build --keep-cpp: a build that stopped keeps the C++" \
  || fail "build --keep-cpp that stopped left $(ls "$io/b" | tr '\n' ' ')"

"$bin" nonsense > /dev/null 2>&1
[ $? -eq 2 ] && echo "ok    an unknown command exits with 2" || fail "an unknown command must exit with 2"

rm -rf "$tmp"
if [ "$failures" -ne 0 ]; then
  echo "$failures failed"
  exit 1
fi
echo "all command-line checks passed"
