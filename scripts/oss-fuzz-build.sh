#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Builds the fuzz targets as OSS-Fuzz does and puts them into $OUT (docs/fuzzing.md, "OSS-Fuzz"): what the build.sh of
# an OSS-Fuzz project calls. OSS-Fuzz gives every variable read here:
#
#   CC, CXX, CFLAGS, CXXFLAGS  the compiler and its flags, the sanitizer's and the coverage's among them
#   LIB_FUZZING_ENGINE         what each fuzzer links as its engine
#   SANITIZER                  address, undefined or coverage: which rows of tests/fuzz/targets.txt it fuzzes
#   WORK, OUT                  the build's directory, and where the fuzzers go
#
# The build type is empty, so that CMake adds no flag of its own to those.
set -euo pipefail

: "${CC:?}" "${CXX:?}" "${LIB_FUZZING_ENGINE:?}" "${SANITIZER:?}" "${WORK:?}" "${OUT:?}"
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
build="$WORK/isoline"

# The build runs its own instrumented seed writers, and LeakSanitizer needs ptrace, which a container may refuse.
export ASAN_OPTIONS="${ASAN_OPTIONS:+$ASAN_OPTIONS:}detect_leaks=0"

cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE= -DISOLINE_OSS_FUZZ=ON -DISOLINE_TESTING=ON \
  -DISOLINE_CORE_CPP=fetch -DISOLINE_FETCH_DEPS=ON
cmake --build "$build" --target isoline_oss_fuzz
python3 -I "$root/scripts/oss-fuzz.py" stage --build "$build" --out "$OUT" --sanitizer "$SANITIZER"
