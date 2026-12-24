#!/bin/sh
# Compiles programs ahead of time and compares the native executable with the
# interpreter: the same standard output, the same messages on standard error, the
# same exit status. Covered: every example, every program of the language
# reference, and the programs in tests/native/ (run-time errors, programs of several
# files, files and standard streams, arguments and exit statuses among them).
# tests/native/compiled/ holds what only a compiled program does; tests/native/exported/
# libraries (`conforma build --lib`) and the programs that call them, in C and JavaScript.
#
#   tests/native.sh <absolute path of conforma> <examples/> <docs/language.md> <tests/native/>
#
# With CONFORMA_TARGET=wasm the programs are compiled to WebAssembly (`conforma build
# --target wasm`, which needs em++) and run by Node.js: the same comparison, of the
# same programs. Those it leaves out are listed below, with the reason for each.
#
# The programs are compiled and compared side by side, one job for each processor
# (CONFORMA_JOBS sets another number). Each job has a directory of its own, and what the
# jobs report is printed in the order of the programs.
#
# CONFORMA_SHARD=i/n takes part i of n: every n-th program from the i-th, so that n runs
# (on n machines) cover each program once. The checks after the programs run in part 1.
#
# CONFORMA_TIMEOUT: the seconds each run of a program may take (120 by default; the
# coverage target, where nothing is optimised, gives more).
set -u
target=${CONFORMA_TARGET:-native}
limit=${CONFORMA_TIMEOUT:-120}

# --- one program: tests/native.sh --one <conforma> <job directory> ---------------------
# A job of the run below. <job directory>/spec holds, a line each: what the program is
# (example, doc, case, compiled or exported), its name in the report, and its file. What it reports
# goes to report.txt; a line in `failed` for each failure; `compared` once the native
# program ran.
if [ "${1:-}" = "--one" ]; then
  bin=$2
  job=$3
  kind=$(sed -n 1p "$job/spec")
  name=$(sed -n 2p "$job/spec")
  file=$(sed -n 3p "$job/spec")
  exec > "$job/report.txt" 2>&1
  # What was built and the program's files are removed when the job ends: only its report is
  # read after it (a build for coverage makes programs of tens of megabytes).
  trap 'rm -rf "$job/prog" "$job/prog.js" "$job/prog.wasm" "$job/host" "$job/host.o" "$job/lib" "$job/work"' EXIT
  fail() {
    echo "FAIL  $*"
    echo "$*" >> "$job/failed"
  }
  dir=$(dirname "$file")
  base=$(basename "$file")
  expected="${file%.conforma}.expected"
  # How a program is built and started on the target: the executable itself, or Node.js
  # with the module's loader. A WebAssembly build that makes the compiler warn has failed.
  if [ "$target" = wasm ]; then
    build() {
      "$bin" build --target wasm "$1" -o "$job/prog" && ! grep -q "warning:" "$job/build.txt"
    }
    start="node $job/prog.js"
  else
    build() {
      "$bin" build "$1" -o "$job/prog"
    }
    start="$job/prog"
  fi

  # Where a compiled program is meant to differ from the interpreter (tests/native/compiled/):
  # only the native executable runs, against the stated output.
  if [ "$kind" = compiled ]; then
    if ! (cd "$dir" && build "$base" > "$job/build.txt" 2>&1); then
      fail "build $name"
      head -n 30 "$job/build.txt"
      exit 0
    fi
    (cd "$dir" && timeout "$limit" $start > "$job/all.txt" 2>&1)
    if cmp -s "$job/all.txt" "$expected"; then
      echo "ok    $target $name"
    else
      fail "$name: not the expected output"
      head -n 12 "$job/all.txt"
    fi
    exit 0
  fi

  # A library (tests/native/exported/): its functions are called by the program beside it,
  # <name>.c natively and <name>.js in WebAssembly, which prints what <name>.expected says
  # (in WebAssembly <name>.wasm.expected, if there is one: what the C library's functions
  # give in the last digits is the build's, as the QPU simulated on the GPU shows).
  # Natively the library is <out>.a and <out>.h, and the C program compiles without a
  # warning; in WebAssembly it is <out>.wasm and <out>.js, the loader the program requires.
  # The build leaves nothing else.
  if [ "$kind" = exported ]; then
    stem=$(basename "$file" .conforma)
    mkdir -p "$job/lib"
    if [ "$target" = wasm ]; then
      made="$stem.js $stem.wasm"
      (cd "$dir" && "$bin" build --target wasm --lib "$base" -o "$job/lib/$stem" > "$job/build.txt" 2>&1 && ! grep -q "warning:" "$job/build.txt")
    else
      made="$stem.a $stem.h"
      (cd "$dir" && "$bin" build --lib "$base" -o "$job/lib/$stem" > "$job/build.txt" 2>&1 &&
        ${CC:-cc} -std=c11 -Wall -Wextra -Werror -I"$job/lib" -c "$stem.c" -o "$job/host.o" >> "$job/build.txt" 2>&1 &&
        ${CXX:-c++} "$job/host.o" "$job/lib/$stem.a" -pthread -o "$job/host" >> "$job/build.txt" 2>&1)
    fi
    if [ $? -ne 0 ]; then
      fail "build $name"
      head -n 30 "$job/build.txt"
      exit 0
    fi
    if [ "$(ls "$job/lib" | tr '\n' ' ')" != "$made " ]; then fail "$name: the build left $(ls "$job/lib" | tr '\n' ' ')"; fi
    if [ "$target" = wasm ]; then
      if [ -f "$dir/$stem.wasm.expected" ]; then expected="$dir/$stem.wasm.expected"; fi
      (cd "$dir" && timeout "$limit" node "$stem.js" "$job/lib/$stem.js" > "$job/all.txt" 2>&1)
    else
      (cd "$dir" && timeout "$limit" "$job/host" > "$job/all.txt" 2>&1)
    fi
    if cmp -s "$job/all.txt" "$expected"; then
      echo "ok    $target $name"
    else
      fail "$name: not the expected output"
      diff "$job/all.txt" "$expected" | head -n 20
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
  (cd "$dir" && timeout "$limit" "$bin" run "$base" -- "$@" < "$input" > "$job/i.out" 2> "$job/i.err")
  istatus=$?
  if ! (cd "$dir" && build "$base" > "$job/build.txt" 2>&1); then
    fail "build $name"
    head -n 30 "$job/build.txt"
    exit 0
  fi
  rm -rf "$job/work" && mkdir -p "$job/work"
  (cd "$dir" && timeout "$limit" $start -- "$@" < "$input" > "$job/n.out" 2> "$job/n.err")
  nstatus=$?
  : > "$job/compared"
  if [ "$istatus" -ne "$nstatus" ]; then
    fail "$name: the interpreter ended with $istatus, the $target program with $nstatus"
    head -n 5 "$job/i.err" "$job/n.err"
  elif ! cmp -s "$job/i.out" "$job/n.out"; then
    fail "$name: the $target program printed something else"
    diff "$job/i.out" "$job/n.out" | head -n 20
  elif ! cmp -s "$job/i.err" "$job/n.err"; then
    fail "$name: the $target program reported something else"
    diff "$job/i.err" "$job/n.err" | head -n 20
  else
    echo "ok    $target $name (exit $nstatus, $(wc -l < "$job/n.out" | tr -d ' ') lines)"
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
left=0
seen=0
flags=""
if [ "$target" = wasm ]; then flags="--target wasm"; fi
shard=${CONFORMA_SHARD:-1/1}
part=${shard%/*}
parts=${shard#*/}
case "$part/$parts" in
  *[!0-9/]* | /* | */) echo "CONFORMA_SHARD=$shard: give i/n"; exit 2 ;;
esac
if [ "$parts" -lt 1 ] || [ "$part" -lt 1 ] || [ "$part" -gt "$parts" ]; then
  echo "CONFORMA_SHARD=$shard: give i/n with 1 <= i <= n"
  exit 2
fi

# What the WebAssembly comparison leaves out: a line for each program, its name as the
# report shows it, a colon and the reason.
left_out="tests/native/links.conforma: it sets \`threads: 4\`, and a WebAssembly program has no pool of threads (links_one_thread.conforma is the same on one)
tests/native/par_collect.conforma: it sets \`threads: 4\`, and a WebAssembly program has no pool of threads
tests/native/par_fold.conforma: it sets \`threads: 4\`, and a WebAssembly program has no pool of threads
tests/native/par_map.conforma: it sets \`threads: 4\`, and a WebAssembly program has no pool of threads
tests/native/par_nested.conforma: it sets \`threads: 4\`, and a WebAssembly program has no pool of threads
tests/native/space_threads.conforma: it sets \`threads: 4\`, and a WebAssembly program has no pool of threads
tests/native/vectors_threads.conforma: it sets \`threads: 4\`, and a WebAssembly program has no pool of threads"

fail() {
  echo "FAIL  $*"
  failures=$((failures + 1))
}

# add <kind> <name> <file>: one more program to compile and compare (in this part).
add() {
  seen=$((seen + 1))
  if [ $(((seen - 1) % parts)) -ne $((part - 1)) ]; then return; fi
  if [ "$target" = wasm ]; then
    reason=$(printf '%s\n' "$left_out" | sed -n "s|^$2: ||p")
    if [ -n "$reason" ]; then
      echo "left  wasm $2: $reason"
      left=$((left + 1))
      return
    fi
  fi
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

for f in "$cases"/exported/*.conforma; do
  add exported "tests/native/exported/$(basename "$f")" "$f"
done

workers=${CONFORMA_JOBS:-$(nproc 2> /dev/null || echo 2)}
if [ "$jobs" -gt 0 ]; then
  ls -d "$tmp"/job/* | xargs -P "$workers" -n 1 sh "$0" --one "$bin"
  for job in "$tmp"/job/*; do
    if [ -f "$job/report.txt" ]; then cat "$job/report.txt"; else fail "$(sed -n 2p "$job/spec"): the job did not run"; fi
    if [ -f "$job/failed" ]; then failures=$((failures + $(wc -l < "$job/failed"))); fi
    if [ -f "$job/compared" ]; then compared=$((compared + 1)); fi
  done
fi

if [ "$part" -eq 1 ]; then

# A program the checker rejects is not compiled.
if (cd "$examples/errors" && "$bin" build $flags space_mix.conforma -o "$tmp/rejected" > "$tmp/build.txt" 2>&1); then
  fail "build accepted a program the checker rejects"
elif [ -e "$tmp/rejected" ] || [ -e "$tmp/rejected.wasm" ] || [ -e "$tmp/rejected.js" ]; then
  fail "build left an executable for a rejected program"
elif grep -q "E0301" "$tmp/build.txt"; then
  echo "ok    build reports the checker's errors and writes nothing"
else
  fail "build did not report E0301"
fi

# The generated C++ is available on its own.
"$bin" emit-cpp "$examples/tour.conforma" > "$tmp/tour.cpp" 2> "$tmp/err.txt" || fail "emit-cpp"
if grep -q "int main(int argc, char\*\* argv)" "$tmp/tour.cpp"; then echo "ok    emit-cpp"; else fail "emit-cpp: no main"; fi

if [ "$target" = wasm ]; then
  # What a WebAssembly program does not have is refused when it is built, with the line:
  # a pool of threads.
  printf 'system {\n  threads: 2,\n}\n\nprint("never built");\n' > "$tmp/pool.conforma"
  if "$bin" build --target wasm "$tmp/pool.conforma" -o "$tmp/pool" > "$tmp/build.txt" 2>&1; then
    fail "build --target wasm accepted a pool of threads"
  elif [ -e "$tmp/pool.wasm" ] || [ -e "$tmp/pool.js" ]; then
    fail "build --target wasm left a module for a refused program"
  elif grep -q "pool.conforma:2:3: error\[E0801\]" "$tmp/build.txt"; then
    echo "ok    build --target wasm refuses a pool of threads, with the line"
  else
    fail "build --target wasm did not report E0801 at pool.conforma:2:3"
    head -n 8 "$tmp/build.txt"
  fi
  # Asked for when the program is started, the pool is an error of the command line; the
  # same program runs on one thread, and its files are the two that were named.
  if "$bin" build --target wasm "$examples/tour.conforma" -o "$tmp/tour.js" > "$tmp/build.txt" 2>&1; then
    node "$tmp/tour.js" --threads 2 > "$tmp/out.txt" 2> "$tmp/err.txt"
    status=$?
    if [ "$status" -eq 2 ] && [ ! -s "$tmp/out.txt" ] && grep -q "error: --threads 2: a WebAssembly program has no pool of threads" "$tmp/err.txt"; then
      echo "ok    a WebAssembly program refuses --threads 2"
    else
      fail "a WebAssembly program given --threads 2 ended with $status"
      head -n 5 "$tmp/out.txt" "$tmp/err.txt"
    fi
    node "$tmp/tour.js" --threads 0 --seed 1 > "$tmp/out.txt" 2> "$tmp/err.txt" || fail "a WebAssembly program given --threads 0"
    if cmp -s "$tmp/out.txt" "$examples/tour.expected"; then echo "ok    a WebAssembly program runs with --threads 0"; else fail "--threads 0: not the expected output"; fi
    echo "      tour.wasm: $(wc -c < "$tmp/tour.wasm" | tr -d ' ') bytes, tour.js: $(wc -c < "$tmp/tour.js" | tr -d ' ') bytes"
    if [ "$(ls "$tmp" | grep -c '^tour\.')" -ne 2 ]; then fail "build --target wasm left more than tour.wasm and tour.js"; ls "$tmp"; fi
  else
    fail "build --target wasm examples/tour.conforma"
    head -n 30 "$tmp/build.txt"
  fi
fi

fi  # the checks of part 1

rm -rf "$tmp"
of=""
if [ "$parts" -gt 1 ]; then of="; part $part of $parts"; fi
if [ "$failures" -ne 0 ]; then
  echo "$failures $target check(s) failed"
  exit 1
fi
if [ "$target" = wasm ]; then
  echo "all wasm checks passed ($compared programs compared with the interpreter, $left left out$of)"
else
  echo "all native checks passed ($compared programs compared with the interpreter$of)"
fi
