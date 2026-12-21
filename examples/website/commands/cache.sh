#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The commands of docs/cache.md, each section one of its blocks. Checked (scripts/check-site-pages.py), not run:
# every preset, script, option and label they name must exist, and each block of the page must be its section.
set -eu
# --8<-- [start:benchmark]
cmake --preset clang-release && cmake --build --preset clang-release --target isoline_cache_benchmark
python3 -I scripts/make-compile-time-module.py        # the pinned 16 MiB smith module, out/corpus/compile-time/
taskset -c <cores> out/clang-release/benchmarks/isoline_cache_benchmark --samples 30 \
    --module richards=benchmarks/guests/js-richards.wasm \
    --load-only smith16=out/corpus/compile-time/smith-16mib.wasm
# --8<-- [end:benchmark]
