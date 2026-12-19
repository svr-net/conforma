#!/bin/sh
# Holds the coverage the docker target `coverage` measured to the floor kept in
# tests/coverage-floor.txt: fails (exit 1) when the lines or the functions of src/ and
# include/ that ran are, in percent, below the floor. The CI job `coverage` runs it on what
# the target wrote; the target prints it too, without failing.
#
#   tests/coverage_floor.sh <what the target wrote (totals.txt)> <tests/coverage-floor.txt>
set -u
out=$1
floor=$2
failed=0
for metric in lines functions; do
  want=$(sed -n "s/^$metric \([0-9]*\.[0-9]\)$/\1/p" "$floor")
  got=$(sed -n "s/^$metric \([0-9]* [0-9]*\)$/\1/p" "$out/totals.txt")
  if [ -z "$want" ] || [ -z "$got" ]; then
    echo "coverage floor: no $metric in $floor (a percent with one decimal) or in $out/totals.txt"
    failed=1
    continue
  fi
  # covered / total >= floor / 100, in integers: covered * 1000 >= floor in tenths * total.
  tenths=$(echo "$want" | tr -d .)
  if awk -v c="${got% *}" -v t="${got#* }" -v w="$tenths" 'BEGIN { exit !(t > 0 && c * 1000 >= w * t) }'; then
    verdict="not below the floor"
  else
    verdict="BELOW THE FLOOR"
    failed=1
  fi
  awk -v m="$metric" -v c="${got% *}" -v t="${got#* }" -v w="$want" -v v="$verdict" \
    'BEGIN { p = t > 0 ? int(1000 * c / t) / 10 : 0; printf "coverage floor: %-9s %5.1f%% (%d of %d), floor %s%%: %s\n", m, p, c, t, w, v }'
done
exit $failed
