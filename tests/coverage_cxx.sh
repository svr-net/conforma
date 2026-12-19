#!/bin/sh
# The C++ compiler of `conforma build` in the docker target `coverage` (CXX=<this file>):
# g++ with --coverage and no optimisation (the -O0 comes after the -O2 `conforma build`
# gives), so that what a compiled program runs of include/conforma/native.hpp, and of the
# library (built for coverage too), is counted line by line. The notes of each compile
# (.gcno), and the counts its program writes when it runs (.gcda), go into a directory of
# their own under $CONFORMA_COVERAGE_DIR, where gcovr finds them after the program and its
# generated C++ are gone. Linking with --coverage adds gcov's library, which the library's
# counters need.
set -eu
notes=$(mktemp -d "${CONFORMA_COVERAGE_DIR:?the directory of the programs notes}/program.XXXXXX")
exec g++ "$@" -O0 --coverage -fprofile-update=atomic -fprofile-abs-path -dumpdir "$notes/"
