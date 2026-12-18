#!/bin/sh
# Compiles programs ahead of time and compares the native executable with the
# interpreter: the same standard output, the same messages on standard error, the
# same exit status. Covered: every example, every program of the language
# reference, and the programs in tests/native/ (run-time errors, programs of several
# files, files and standard streams, arguments and exit statuses among them).
# tests/native/compiled/ holds what only a compiled program does.
#
#   tests/native.sh <absolute path of conforma> <examples/> <docs/language.md> <tests/native/>
#
# The programs are compiled and compared side by side, one job for each processor
# (CONFORMA_JOBS sets another number). Each job has a directory of its own, and what the
# jobs report is printed in the order of the programs.
set -u

# --- one program: tests/native.sh --one <conforma> <job directory> ---------------------
# A job of the run below. <job directory>/spec holds, a line each: what the program is
# (example, doc, case or compiled), its name in the report, and its file. What it reports
# goes to report.txt; a line in `failed` for each failure; `compared` once the native
# program ran.
if [ "${1:-}" = "--one" ]; then
  bin=$2
  job=$3
  kind=$(sed -n 1p "$job/spec")
  name=$(sed -n 2p "$job/spec")
  file=$(sed -n 3p "$job/spec")
  exec > "$job/report.txt" 2>&1
  fail() {
    echo "FAIL  $*"
    echo "$*" >> "$job/failed"
  }
  dir=$(dirname "$file")
  base=$(basename "$file")
  expected="${file%.conforma}.expected"

  # Where a compiled program is meant to differ from the interpreter (tests/native/compiled/):
  # only the native executable runs, against the stated output.
  if [ "$kind" = compiled ]; then
    if ! (cd "$dir" && "$bin" build "$base" -o "$job/prog" > "$job/build.txt" 2>&1); then
      fail "build $name"
      head -n 30 "$job/build.txt"
      exit 0
    fi
    (cd "$dir" && timeout 120 "$job/prog" > "$job/all.txt" 2>&1)
    if cmp -s "$job/all.txt" "$expected"; then
      echo "ok    native $name"
    else
      fail "$name: not the expected output"
      head -n 12 "$job/all.txt"
    fi
    exit 0
  fi

  # Interpreter against native, in the file's own directory. Beside the program,
  # <name>.args holds its arguments (one line; @WORK@ is a directory that is empty at the
  # start of each run) and <name>.stdin its standard input.
  input=/dev/null
  if [ -f "${file%.conforma}.stdin" ]; then input="${file%.conforma}.stdin"; fi
  set --
  if [ -f "${file%.conforma}.args" ]; then
    eval "set -- $(sed "s|@WORK@|$job/work|g" "${file%.conforma}.args")"
  fi
  rm -rf "$job/work" && mkdir -p "$job/work"
  (cd "$dir" && timeout 120 "$bin" run "$base" -- "$@" < "$input" > "$job/i.out" 2> "$job/i.err")
  istatus=$?
  if ! (cd "$dir" && "$bin" build "$base" -o "$job/prog" > "$job/build.txt" 2>&1); then
    fail "build $name"
    head -n 30 "$job/build.txt"
    exit 0
  fi
  rm -rf "$job/work" && mkdir -p "$job/work"
  (cd "$dir" && timeout 120 "$job/prog" -- "$@" < "$input" > "$job/n.out" 2> "$job/n.err")
  nstatus=$?
  : > "$job/compared"
  if [ "$istatus" -ne "$nstatus" ]; then
    fail "$name: the interpreter ended with $istatus, the native program with $nstatus"
    head -n 5 "$job/i.err" "$job/n.err"
  elif ! cmp -s "$job/i.out" "$job/n.out"; then
    fail "$name: the native program printed something else"
    diff "$job/i.out" "$job/n.out" | head -n 20
  elif ! cmp -s "$job/i.err" "$job/n.err"; then
    fail "$name: the native program reported something else"
    diff "$job/i.err" "$job/n.err" | head -n 20
  else
    echo "ok    native $name (exit $nstatus, $(wc -l < "$job/n.out" | tr -d ' ') lines)"
  fi
  # An example also prints what its .expected file says; a program of tests/native/ prints
  # and reports it, and ends with the status in its last line.
  if [ "$kind" = example ] && ! cmp -s "$job/n.out" "$expected"; then fail "$name: not the expected output"; fi
  if [ "$kind" = case ] && [ -f "$expected" ]; then
    cat "$job/n.out" "$job/n.err" > "$job/all.txt"
    echo "exit $nstatus" >> "$job/all.txt"
    if ! cmp -s "$job/all.txt" "$expected"; then
      fail "$name: not the expected output"
      diff "$job/all.txt" "$expected" | head -n 20
    fi
  fi
  exit 0
fi

# --- the run ----------------------------------------------------------------------------
bin=$1
examples=$2
reference=$3
cases=$4
tmp=$(mktemp -d)
failures=0
compared=0
jobs=0

fail() {
  echo "FAIL  $*"
  failures=$((failures + 1))
}

# add <kind> <name> <file>: one more program to compile and compare.
add() {
  jobs=$((jobs + 1))
  job=$(printf '%s/job/%04d' "$tmp" "$jobs")
  mkdir -p "$job"
  printf '%s\n%s\n%s\n' "$1" "$2" "$3" > "$job/spec"
}

for f in "$examples"/*.conforma; do
  add example "examples/$(basename "$f")" "$f"
done

# Each program of the reference, in a directory of its own: one that writes a file does
# not meet another's.
mkdir -p "$tmp/doc"
awk -v dir="$tmp/doc" '
  /^```conforma$/ { n += 1; file = sprintf("%s/reference_%03d.conforma", dir, n); inside = 1; printf "" > file; next }
  /^```/ && inside { inside = 0; close(file); next }
  inside { print > file }
' "$reference"
for f in "$tmp"/doc/*.conforma; do
  one=$(basename "$f" .conforma)
  mkdir -p "$tmp/doc/$one"
  mv "$f" "$tmp/doc/$one/$one.conforma"
  add doc "docs/language.md $one" "$tmp/doc/$one/$one.conforma"
done

for f in "$cases"/*.conforma; do
  add case "tests/native/$(basename "$f")" "$f"
done

for f in "$cases"/compiled/*.conforma; do
  add compiled "tests/native/compiled/$(basename "$f")" "$f"
done

workers=${CONFORMA_JOBS:-$(nproc 2> /dev/null || echo 2)}
ls -d "$tmp"/job/* | xargs -P "$workers" -n 1 sh "$0" --one "$bin"
for job in "$tmp"/job/*; do
  if [ -f "$job/report.txt" ]; then cat "$job/report.txt"; else fail "$(sed -n 2p "$job/spec"): the job did not run"; fi
  if [ -f "$job/failed" ]; then failures=$((failures + $(wc -l < "$job/failed"))); fi
  if [ -f "$job/compared" ]; then compared=$((compared + 1)); fi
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
