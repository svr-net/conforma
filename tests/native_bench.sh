#!/bin/sh
# Times each program of bench/ three ways: the interpreter (`conforma run`), the
# ahead-of-time compiled executable (`conforma build`), and the same program written
# by hand in C++ (bench/<name>.cpp, g++ -O2). The three must print the same line.
# Best of three runs each; wall-clock time of the whole process.
#
#   tests/native_bench.sh <absolute path of conforma> <bench/>
set -u
bin=$1
dir=$2
tmp=$(mktemp -d)
failures=0

# best <command...>: the shortest of three runs in milliseconds, in $best; the output in $tmp/out.txt
best() {
  best=
  for _ in 1 2 3; do
    start=$(date +%s%N)
    "$@" > "$tmp/out.txt" 2> "$tmp/err.txt" || { echo "FAIL  $*: $(head -n 3 "$tmp/err.txt")"; failures=$((failures + 1)); }
    end=$(date +%s%N)
    ms=$(( (end - start) / 1000000 ))
    if [ -z "$best" ] || [ "$ms" -lt "$best" ]; then best=$ms; fi
  done
}

printf '%-12s %14s %12s %14s %12s %12s\n' program interpreter_ms native_ms handwritten_ms speedup vs_hand
for f in "$dir"/*.conforma; do
  name=$(basename "$f" .conforma)
  "$bin" build "$f" -o "$tmp/$name" > "$tmp/build.txt" 2>&1 || { echo "FAIL  build $name"; cat "$tmp/build.txt"; failures=$((failures + 1)); continue; }
  g++ -std=c++20 -O2 "$dir/$name.cpp" -o "$tmp/$name.hand" || { echo "FAIL  g++ $name.cpp"; failures=$((failures + 1)); continue; }
  best "$bin" run "$f"
  interp=$best
  cp "$tmp/out.txt" "$tmp/interp.txt"
  best "$tmp/$name"
  native=$best
  cp "$tmp/out.txt" "$tmp/native.txt"
  best "$tmp/$name.hand"
  hand=$best
  if ! cmp -s "$tmp/interp.txt" "$tmp/native.txt"; then echo "FAIL  $name: interpreter and native print different lines"; failures=$((failures + 1)); fi
  if ! cmp -s "$tmp/native.txt" "$tmp/out.txt"; then
    echo "FAIL  $name: the hand-written program prints $(cat "$tmp/out.txt"), the native one $(cat "$tmp/native.txt")"
    failures=$((failures + 1))
  fi
  speedup=$(awk -v a="$interp" -v b="$native" 'BEGIN { printf "%.1fx", a / (b < 1 ? 1 : b) }')
  ratio=$(awk -v a="$native" -v b="$hand" 'BEGIN { printf "%.2fx", a / (b < 1 ? 1 : b) }')
  printf '%-12s %14s %12s %14s %12s %12s   %s\n' "$name" "$interp" "$native" "$hand" "$speedup" "$ratio" "$(head -c 60 "$tmp/native.txt" | head -n 1)"
done
rm -rf "$tmp"
[ "$failures" -eq 0 ]
