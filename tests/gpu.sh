#!/bin/sh
# The chains `gpu` and `qpu` of the math backend in a build with a Vulkan GPU (-DCONFORMA_GPU=ON).
# The Dockerfile runs it (target gpu) on Mesa's lavapipe, a Vulkan device in software on the
# CPU: every unit test, the math tests on that device, the time each level takes, and programs
# that name `gpu` and `qpu` against the same programs on the CPU. Its output is gpu.txt.
#
#   tests/gpu.sh <absolute path of the build directory>
set -u
build=$1
tmp=$(mktemp -d)
failures=0

fail() {
  echo "FAIL  $*"
  failures=$((failures + 1))
}

# Every unit test (one process for each processor), the math tests among them, which say
# here which levels they ran.
if sh "$(dirname "$0")/run_tests.sh" "$build/test_conforma" > "$tmp/test.txt" 2>&1; then
  echo "ok    test_conforma: $(grep ' passed, ' "$tmp/test.txt" | tail -n 1 | sed 's/^ *//')"
  grep "measured: \|not verified" "$tmp/test.txt"
else
  cat "$tmp/test.txt"
  fail "test_conforma"
fi
grep -q "gpu (Vulkan: " "$tmp/test.txt" || fail "the tests did not run on a Vulkan GPU"

# How long each level takes, measured.
"$build/test_conforma" --bench --filter=math_levels > "$tmp/bench.txt" 2>&1 || fail "the bench of the levels"
grep "^    " "$tmp/bench.txt"

# A program on each backend: what the CPU prints, `gpu` prints (the CPU's digits), and `qpu`
# prints for norms and distances (the CPU's digits, X * X) and close to it for the dots.
cat > "$tmp/program.conforma" <<'PROGRAM'
math { backend: BACKEND }
var a: Vec = [];
var b: Vec = [];
var m: List<Vec> = [];
for i in 0 .. 5000 {
  a = push(a, sin(float(i)) * 1000.0);
  b = push(b, cos(float(i) * 0.5));
}
for r in 0 .. 9 {
  m = push(m, a * float(r) - b);
}
print(str(norm(a), 17), str(norm(a + b * 3.0), 17));
print(distances(m, b));
print(str(dot(a, b), 17), matvec(m, b));
print(a * 2.0 - b == a + a - b);
PROGRAM
for backend in cpu gpu qpu; do
  sed "s/BACKEND/$backend/" "$tmp/program.conforma" > "$tmp/$backend.conforma"
  if "$build/conforma" run --verbose "$tmp/$backend.conforma" > "$tmp/$backend.txt" 2> "$tmp/$backend.err"; then
    echo "ok    run, backend $backend: $(cat "$tmp/$backend.err")"
  else
    fail "run, backend $backend: $(head -n 3 "$tmp/$backend.err")"
  fi
done
cmp -s "$tmp/cpu.txt" "$tmp/gpu.txt" && echo "ok    gpu prints what cpu prints" || fail "gpu printed something else than cpu"
head -n 2 "$tmp/cpu.txt" > "$tmp/cpu_xx.txt"
head -n 2 "$tmp/qpu.txt" > "$tmp/qpu_xx.txt"
cmp -s "$tmp/cpu_xx.txt" "$tmp/qpu_xx.txt" && echo "ok    qpu prints the CPU's norms and distances" || fail "qpu printed other norms or distances"
sed -n 4p "$tmp/qpu.txt" | grep -q '^true$' && echo "ok    qpu: maps handed back to the CPU" || fail "qpu: a map"
echo "cpu: $(sed -n 3p "$tmp/cpu.txt" | cut -c 1-60)"
echo "qpu: $(sed -n 3p "$tmp/qpu.txt" | cut -c 1-60)"
grep -q "handed back to the CPU" "$tmp/qpu.err" || fail "run --verbose, backend qpu: no report"

rm -rf "$tmp"
if [ "$failures" -ne 0 ]; then
  echo "$failures failed"
  exit 1
fi
echo "all gpu checks passed"
