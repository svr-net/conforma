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

"$bin" nonsense > /dev/null 2>&1
[ $? -eq 2 ] && echo "ok    an unknown command exits with 2" || fail "an unknown command must exit with 2"

rm -rf "$tmp"
if [ "$failures" -ne 0 ]; then
  echo "$failures failed"
  exit 1
fi
echo "all command-line checks passed"
