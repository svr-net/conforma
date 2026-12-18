# Conforma is built and tested through this file only.
#
#   docker build --target test     -o out .   g++ Release, warnings are errors; runs test_conforma, then the binary on
#                                             every example and command (tests/cli.sh)
#   docker build --target clang    -o out .   the same with clang++
#   docker build --target sanitize -o out .   AddressSanitizer + UndefinedBehaviorSanitizer run of the tests
#   docker build --target tsan     -o out .   ThreadSanitizer run of the tests
#   docker build --target bench    -o out .   EC-HNSW recall / hops / latency and circuit benchmarks (measured in the build)
#   docker build --target native-bench -o out .  bench/: interpreter, native executable and hand-written C++, timed
#   docker build --target cli      -o out .   the conforma binary alone
#   docker build --target direct   -o out .   the plain g++ command of the README, then one example
#   docker build --target native   -o out .   `conforma build`: every example, every program of docs/language.md and
#                                             tests/native/ compiled ahead of time, compared with the interpreter
#
# Each target writes what it measured into the output directory (test.txt, cli.txt, bench.txt, ...).
# The base image is pinned by digest and taken from Google's mirror of Docker Hub.
FROM mirror.gcr.io/library/ubuntu:24.04@sha256:b70dd3c4c01054b2d52f59986b17a9b070612a0a8eee1bc8a8dde885bd120e18 AS toolchain
RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends g++ clang cmake make \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /app

FROM toolchain AS sources
COPY CMakeLists.txt ./
COPY include/ include/
COPY src/ src/
COPY tests/ tests/
COPY examples/ examples/
COPY docs/ docs/
COPY bench/ bench/

# --- g++ Release -------------------------------------------------------------
FROM sources AS gcc-build
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCONFORMA_WERROR=ON > /dev/null \
 && { cmake --build build -j"$(nproc)" > /build.txt 2>&1; s=$?; cat /build.txt; [ $s -eq 0 ]; } \
 && ! grep -q 'warning:' /build.txt

FROM gcc-build AS gcc-run
RUN mkdir -p /out && cp /build.txt /out/build.txt \
 && { build/test_conforma > /out/test.txt 2>&1; s=$?; if [ $s -eq 0 ]; then tail -n 60 /out/test.txt; else cat /out/test.txt; fi; exit $s; }
# The binary itself: every example, every rejected program, one pass over each command.
RUN { sh tests/cli.sh /app/build/conforma /app/examples > /out/cli.txt 2>&1; s=$?; cat /out/cli.txt; exit $s; }

FROM scratch AS test
COPY --from=gcc-run /out/ /

FROM scratch AS cli
COPY --from=gcc-build /app/build/conforma /conforma

# --- clang++ Release ---------------------------------------------------------
FROM sources AS clang-build
RUN cmake -S . -B build -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release -DCONFORMA_WERROR=ON > /dev/null \
 && { cmake --build build -j"$(nproc)" > /build.txt 2>&1; s=$?; cat /build.txt; [ $s -eq 0 ]; } \
 && ! grep -q 'warning:' /build.txt
RUN mkdir -p /out && cp /build.txt /out/build.txt \
 && { build/test_conforma > /out/test.txt 2>&1; s=$?; if [ $s -eq 0 ]; then tail -n 60 /out/test.txt; else cat /out/test.txt; fi; exit $s; }

FROM scratch AS clang
COPY --from=clang-build /out/ /

# --- sanitizers ----------------------------------------------------------------
FROM sources AS sanitize-build
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=ASanUBSan > /dev/null && cmake --build build -j"$(nproc)" --target test_conforma
RUN mkdir -p /out \
 && { ASAN_OPTIONS=detect_leaks=1 build/test_conforma > /out/test.txt 2>&1; s=$?; if [ $s -eq 0 ]; then tail -n 60 /out/test.txt; else cat /out/test.txt; fi; exit $s; }

FROM scratch AS sanitize
COPY --from=sanitize-build /out/ /

FROM sources AS tsan-build
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=TSan > /dev/null && cmake --build build -j"$(nproc)" --target test_conforma
RUN mkdir -p /out \
 && { TSAN_OPTIONS=halt_on_error=1 build/test_conforma > /out/test.txt 2>&1; s=$?; if [ $s -eq 0 ]; then tail -n 60 /out/test.txt; else cat /out/test.txt; fi; exit $s; }

FROM scratch AS tsan
COPY --from=tsan-build /out/ /

# --- the plain g++ command of the README, without CMake -----------------------------
FROM sources AS direct-build
RUN g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror -Iinclude -Isrc src/*.cpp -o conforma -pthread \
 && mkdir -p /out && ./conforma run examples/tour.conforma > /out/direct.txt \
 && cmp /out/direct.txt examples/tour.expected && cat /out/direct.txt

FROM scratch AS direct
COPY --from=direct-build /out/ /

# --- ahead-of-time compiled programs against the interpreter ---------------------------
FROM gcc-build AS native-run
RUN cmake --install build --prefix /opt/conforma > /dev/null
RUN mkdir -p /out \
 && { sh tests/native.sh /opt/conforma/bin/conforma /app/examples /app/docs/language.md /app/tests/native > /out/native.txt 2>&1; s=$?; cat /out/native.txt; exit $s; }

FROM scratch AS native
COPY --from=native-run /out/ /

FROM native-run AS native-bench-run
RUN { sh tests/native_bench.sh /opt/conforma/bin/conforma /app/bench > /out/native_bench.txt 2>&1; s=$?; cat /out/native_bench.txt; exit $s; }

FROM scratch AS native-bench
COPY --from=native-bench-run /out/ /

# --- benchmarks ------------------------------------------------------------------
FROM gcc-build AS bench-run
RUN mkdir -p /out && { build/test_conforma --bench --filter=bench > /out/bench.txt 2>&1; s=$?; tail -n 80 /out/bench.txt; exit $s; }

FROM scratch AS bench
COPY --from=bench-run /out/ /
