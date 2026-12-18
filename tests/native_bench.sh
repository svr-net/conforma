#!/bin/sh
# Times each program of bench/ three ways: the interpreter (`conforma run`), the
# ahead-of-time compiled executable (`conforma build`), and the same program written
# by hand in C++ (bench/<name>.cpp, g++ -O2). The three must print the same line.
# Best of three runs each: wall-clock time of the whole process, and its peak resident
# memory as the operating system accounts it (bench/tools/peak.cpp).
#
# bench/<name>.args holds the program's arguments; @DATA@ stands for a text file of
# 32 MiB that this script writes. After the table, the compiled `scan` reads files of
# 32 MiB, 256 MiB and 1 GiB: its memory is the same for all three.
#
#   tests/native_bench.sh <absolute path of conforma> <bench/>
set -u
bin=$1
dir=$2
tmp=$(mktemp -d)
failures=0

g++ -std=c++20 -O2 "$dir/tools/peak.cpp" -o "$tmp/peak" || { echo "FAIL  g++ tools/peak.cpp"; exit 1; }

# text <file> <MiB>: a file of that size, lines of 58 bytes
text() {
  yes 'the quick brown fox jumps over the lazy dog 0123456789 abc' | head -c $(($2 * 1048576)) > "$1"
}
text "$tmp/data.txt" 32

# best <command...>: the shortest of three runs in milliseconds, in $best; the largest
# peak memory in MiB, in $peak; the output in $tmp/out.txt
best() {
  best=
  kib=0
  for _ in 1 2 3; do
    "$tmp/peak" "$tmp/stat.txt" "$@" > "$tmp/out.txt" 2> "$tmp/err.txt" || { echo "FAIL  $*: $(head -n 3 "$tmp/err.txt")"; failures=$((failures + 1)); }
    read -r ms rss < "$tmp/stat.txt"
    if [ -z "$best" ] || [ "$ms" -lt "$best" ]; then best=$ms; fi
    if [ "$rss" -gt "$kib" ]; then kib=$rss; fi
  done
  peak=$(awk -v k="$kib" 'BEGIN { printf "%.1f", k / 1024 }')
}

printf '%-10s %8s %8s %8s %9s %8s   %8s %8s %8s\n' program interp native hand speedup vs_hand interp native hand
printf '%-10s %8s %8s %8s %9s %8s   %8s %8s %8s\n' '' ms ms ms '' '' MiB MiB MiB
for f in "$dir"/*.conforma; do
  name=$(basename "$f" .conforma)
  args=
  if [ -f "$dir/$name.args" ]; then args=$(sed "s|@DATA@|$tmp/data.txt|g" "$dir/$name.args"); fi
  "$bin" build "$f" -o "$tmp/$name" > "$tmp/build.txt" 2>&1 || { echo "FAIL  build $name"; cat "$tmp/build.txt"; failures=$((failures + 1)); continue; }
  g++ -std=c++20 -O2 "$dir/$name.cpp" -o "$tmp/$name.hand" || { echo "FAIL  g++ $name.cpp"; failures=$((failures + 1)); continue; }
  # shellcheck disable=SC2086  # the arguments are words
  best "$bin" run "$f" $args
  interp=$best
  interp_peak=$peak
  cp "$tmp/out.txt" "$tmp/interp.txt"
  # shellcheck disable=SC2086
  best "$tmp/$name" $args
  native=$best
  native_peak=$peak
  cp "$tmp/out.txt" "$tmp/native.txt"
  # shellcheck disable=SC2086
  best "$tmp/$name.hand" $args
  hand=$best
  hand_peak=$peak
  if ! cmp -s "$tmp/interp.txt" "$tmp/native.txt"; then echo "FAIL  $name: interpreter and native print different lines"; failures=$((failures + 1)); fi
  if ! cmp -s "$tmp/native.txt" "$tmp/out.txt"; then
    echo "FAIL  $name: the hand-written program prints $(cat "$tmp/out.txt"), the native one $(cat "$tmp/native.txt")"
    failures=$((failures + 1))
  fi
  speedup=$(awk -v a="$interp" -v b="$native" 'BEGIN { printf "%.1fx", a / (b < 1 ? 1 : b) }')
  ratio=$(awk -v a="$native" -v b="$hand" 'BEGIN { printf "%.2fx", a / (b < 1 ? 1 : b) }')
  printf '%-10s %8s %8s %8s %9s %8s   %8s %8s %8s   %s\n' "$name" "$interp" "$native" "$hand" "$speedup" "$ratio" \
    "$interp_peak" "$native_peak" "$hand_peak" "$(head -c 60 "$tmp/native.txt" | head -n 1)"
done

# A stream stays a stream: the compiled scan on files of growing size.
if [ -x "$tmp/scan" ]; then
  echo
  printf '%-22s %10s %10s   %s\n' 'scan (native), file' ms 'peak MiB' output
  for mib in 32 256 1024; do
    text "$tmp/big.txt" "$mib"
    best "$tmp/scan" "$tmp/big.txt"
    printf '%-22s %10s %10s   %s\n' "$mib MiB" "$best" "$peak" "$(head -n 1 "$tmp/out.txt")"
  done
  rm -f "$tmp/big.txt"
fi
rm -rf "$tmp"
[ "$failures" -eq 0 ]
