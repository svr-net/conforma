#!/bin/sh
# Compiles programs ahead of time and compares the native executable with the
# interpreter: the same standard output, the same messages on standard error, the
# same exit status. Covered: every example, every program of the language
# reference, and the programs in tests/native/ (run-time errors, programs of several
# files, files and standard streams, arguments and exit statuses among them).
# tests/native/compiled/ holds what only a compiled program does.
#
#   tests/native.sh <absolute path of conforma> <examples/> <docs/language.md> <tests/native/>
set -u
bin=$1
examples=$2
reference=$3
cases=$4
tmp=$(mktemp -d)
failures=0
compared=0

fail() {
  echo "FAIL  $*"
  failures=$((failures + 1))
}

# compare <name> <file>: interpreter against native, in the file's own directory.
# Beside the program, <name>.args holds its arguments (one line; @WORK@ is a directory
# that is empty at the start of each run) and <name>.stdin its standard input.
compare() {
  name=$1
  file=$2
  dir=$(dirname "$file")
  base=$(basename "$file")
  input=/dev/null
  if [ -f "${file%.conforma}.stdin" ]; then input="${file%.conforma}.stdin"; fi
  set --
  if [ -f "${file%.conforma}.args" ]; then
    eval "set -- $(sed "s|@WORK@|$tmp/work|g" "${file%.conforma}.args")"
  fi
  rm -rf "$tmp/work" && mkdir -p "$tmp/work"
  (cd "$dir" && timeout 120 "$bin" run "$base" -- "$@" < "$input" > "$tmp/i.out" 2> "$tmp/i.err")
  istatus=$?
  if ! (cd "$dir" && "$bin" build "$base" -o "$tmp/prog" > "$tmp/build.txt" 2>&1); then
    fail "build $name"
    head -n 30 "$tmp/build.txt"
    return
  fi
  rm -rf "$tmp/work" && mkdir -p "$tmp/work"
  (cd "$dir" && timeout 120 "$tmp/prog" -- "$@" < "$input" > "$tmp/n.out" 2> "$tmp/n.err")
  nstatus=$?
  compared=$((compared + 1))
  if [ "$istatus" -ne "$nstatus" ]; then
    fail "$name: the interpreter ended with $istatus, the native program with $nstatus"
    head -n 5 "$tmp/i.err" "$tmp/n.err"
  elif ! cmp -s "$tmp/i.out" "$tmp/n.out"; then
    fail "$name: the native program printed something else"
    diff "$tmp/i.out" "$tmp/n.out" | head -n 20
  elif ! cmp -s "$tmp/i.err" "$tmp/n.err"; then
    fail "$name: the native program reported something else"
    diff "$tmp/i.err" "$tmp/n.err" | head -n 20
  else
    echo "ok    native $name (exit $nstatus, $(wc -l < "$tmp/n.out" | tr -d ' ') lines)"
  fi
}

for f in "$examples"/*.conforma; do
  compare "examples/$(basename "$f")" "$f"
  if ! cmp -s "$tmp/n.out" "${f%.conforma}.expected"; then fail "examples/$(basename "$f"): not the expected output"; fi
done

mkdir -p "$tmp/doc"
awk -v dir="$tmp/doc" '
  /^```conforma$/ { n += 1; file = sprintf("%s/reference_%03d.conforma", dir, n); inside = 1; printf "" > file; next }
  /^```/ && inside { inside = 0; close(file); next }
  inside { print > file }
' "$reference"
for f in "$tmp"/doc/*.conforma; do
  compare "docs/language.md $(basename "$f" .conforma)" "$f"
done

for f in "$cases"/*.conforma; do
  compare "tests/native/$(basename "$f")" "$f"
  expected="${f%.conforma}.expected"
  if [ -f "$expected" ]; then
    cat "$tmp/n.out" "$tmp/n.err" > "$tmp/all.txt"
    echo "exit $nstatus" >> "$tmp/all.txt"
    if ! cmp -s "$tmp/all.txt" "$expected"; then
      fail "tests/native/$(basename "$f"): not the expected output"
      diff "$tmp/all.txt" "$expected" | head -n 20
    fi
  fi
done

# Where a compiled program is meant to differ from the interpreter (tests/native/compiled/):
# only the native executable runs, against the stated output.
for f in "$cases"/compiled/*.conforma; do
  name="tests/native/compiled/$(basename "$f")"
  if ! (cd "$cases/compiled" && "$bin" build "$(basename "$f")" -o "$tmp/prog" > "$tmp/build.txt" 2>&1); then
    fail "build $name"
    head -n 30 "$tmp/build.txt"
    continue
  fi
  (cd "$cases/compiled" && timeout 120 "$tmp/prog" > "$tmp/all.txt" 2>&1)
  if cmp -s "$tmp/all.txt" "${f%.conforma}.expected"; then
    echo "ok    native $name"
  else
    fail "$name: not the expected output"
    head -n 12 "$tmp/all.txt"
  fi
done

# A program the checker rejects is not compiled.
if (cd "$examples/errors" && "$bin" build space_mix.conforma -o "$tmp/rejected" > "$tmp/build.txt" 2>&1); then
  fail "build accepted a program the checker rejects"
elif [ -e "$tmp/rejected" ]; then
  fail "build left an executable for a rejected program"
elif grep -q "E0301" "$tmp/build.txt"; then
  echo "ok    build reports the checker's errors and writes nothing"
else
  fail "build did not report E0301"
fi

# The generated C++ is available on its own.
"$bin" emit-cpp "$examples/tour.conforma" > "$tmp/tour.cpp" 2> "$tmp/err.txt" || fail "emit-cpp"
if grep -q "int main(int argc, char\*\* argv)" "$tmp/tour.cpp"; then echo "ok    emit-cpp"; else fail "emit-cpp: no main"; fi

rm -rf "$tmp"
if [ "$failures" -ne 0 ]; then
  echo "$failures native check(s) failed"
  exit 1
fi
echo "all native checks passed ($compared programs compared with the interpreter)"
