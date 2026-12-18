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

"$bin" nonsense > /dev/null 2>&1
[ $? -eq 2 ] && echo "ok    an unknown command exits with 2" || fail "an unknown command must exit with 2"

rm -rf "$tmp"
if [ "$failures" -ne 0 ]; then
  echo "$failures failed"
  exit 1
fi
echo "all command-line checks passed"
