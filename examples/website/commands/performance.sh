#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The commands of docs/performance.md, each section one of its blocks. Checked (scripts/check-site-pages.py), not run:
# every preset, script, option and label they name must exist, and each block of the page must be its section.
set -eu
# --8<-- [start:combine]
python3 -I scripts/benchmark.py combine benchmarks/results/2026-11-29/isoline-interpreter-tailcall.json \
    benchmarks/results/2026-11-29/isoline-interpreter-tailcall-gcc.json \
    benchmarks/results/2026-11-29/isoline-interpreter-threaded-gcc14.json \
    benchmarks/results/2026-11-29/isoline-interpreter-switch-msvc.json --json out/combined.json
# --8<-- [end:combine]
# --8<-- [start:merge]
python3 -I scripts/benchmark.py merge benchmarks/results/2026-11-28/run.json \
    benchmarks/results/2026-11-28/rerun-1.json benchmarks/results/2026-11-28/rerun-2.json \
    --json out/benchmark.json
python3 -I scripts/benchmark.py report --json out/benchmark.json
# --8<-- [end:merge]
# --8<-- [start:javascript]
python3 -I scripts/benchmark.py instructions --update --guests javascript \
    --runners isoline-interpreter-tailcall,isoline-interpreter-threaded,isoline-interpreter-switch,wamr-contour,wamr-classic
python3 -I scripts/benchmark.py run --guests javascript --runners isoline-interpreter-tailcall,wamr-contour
# --8<-- [end:javascript]
# --8<-- [start:p20a-gc]
python3 -I scripts/benchmark.py build
python3 -I scripts/benchmark.py instructions --cells p20a-gc
python3 -I scripts/benchmark.py run --cells p20a-gc
# --8<-- [end:p20a-gc]
# --8<-- [start:p20b-gc]
python3 -I scripts/benchmark.py build
python3 -I scripts/benchmark.py instructions --cells p20b-gc --json out/p20b-gc-instructions.json
python3 -I scripts/benchmark.py run --cells p20b-gc
python3 -I scripts/benchmark.py gate --cells p20b-gc --instructions out/p20b-gc-instructions.json
python3 -I scripts/benchmark.py report --cells p20b-gc --instructions out/p20b-gc-instructions.json
python3 -I scripts/benchmark.py instructions --compare
# --8<-- [end:p20b-gc]
# --8<-- [start:collection-latency]
ISOLINE_COLLECTION_LATENCY_LIVE_MIB=512 ISOLINE_COLLECTION_LATENCY_INTERRUPTS=10000 \
    out/clang-release/benchmarks/isoline_benchmark_test "CollectionLatency.interruptP99"
# --8<-- [end:collection-latency]
# --8<-- [start:serve-instantiation]
out/clang-release/benchmarks/isoline-benchmark-serve-instantiation \
    --component out/clang-release/wasi-testsuite/prebuilt/http-service.wasm --engine compiled
# --8<-- [end:serve-instantiation]
