#!/bin/sh
# Runs test_conforma as several processes side by side, one for each processor
# (CONFORMA_JOBS sets another number): process i of n runs every n-th test from the i-th
# (--shard=i/n), so each test runs once. It prints what each process printed, in turn,
# then the totals of all of them, in the form test_conforma prints its own:
#   <passed> passed, <failed> failed, <total> total
# and the name of each test that failed. The exit status is 1 when a test failed or a
# process ended without its totals (a sanitizer that stopped it, a crash), else 0.
#
#   tests/run_tests.sh <test_conforma> [its arguments...]
set -u
bin=$1
shift
n=${CONFORMA_JOBS:-$(nproc 2> /dev/null || echo 2)}
tmp=$(mktemp -d)

i=1
pids=
while [ "$i" -le "$n" ]; do
  "$bin" "$@" --shard="$i/$n" > "$tmp/$i.txt" 2>&1 &
  pids="$pids $!"
  i=$((i + 1))
done

# The exit status of each process, in the order they were started.
i=1
for pid in $pids; do
  wait "$pid"
  echo $? > "$tmp/$i.status"
  i=$((i + 1))
done

passed=0
failed=0
broken=0
i=1
while [ "$i" -le "$n" ]; do
  echo "== part $i of $n"
  cat "$tmp/$i.txt"
  line=$(grep -E '^[0-9]+ passed, [0-9]+ failed, [0-9]+ total$' "$tmp/$i.txt" | tail -n 1)
  if [ -z "$line" ]; then
    echo "part $i of $n ended with status $(cat "$tmp/$i.status") before its totals"
    broken=$((broken + 1))
  else
    passed=$((passed + $(echo "$line" | cut -d' ' -f1)))
    failed=$((failed + $(echo "$line" | cut -d' ' -f3)))
    if [ "$(cat "$tmp/$i.status")" -ne 0 ] && [ "$(echo "$line" | cut -d' ' -f3)" -eq 0 ]; then
      echo "part $i of $n ended with status $(cat "$tmp/$i.status")"
      broken=$((broken + 1))
    fi
  fi
  i=$((i + 1))
done

echo
echo "$passed passed, $failed failed, $((passed + failed)) total ($n processes)"
cat "$tmp"/*.txt | grep '^  failed: ' || true
rm -rf "$tmp"
if [ "$failed" -ne 0 ] || [ "$broken" -ne 0 ]; then exit 1; fi
exit 0
