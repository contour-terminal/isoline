#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The local Windows gate (CONTRIBUTING.md, "Merge flow"): when scripts/windows-affected.py says a change affects
# Windows, builds it with Microsoft's own compiler (the msvc-wine-debug preset: msvc-wine's cl.exe under wine,
# cmake/toolchains/windows-msvc-wine-cross.cmake) and runs the share of the suite CI's quick lane runs on Windows
# MSVC (scripts/ctest-shards.py --lane quick over scripts/msvc-x64-test-times.txt), the tests under wine. Windows
# MSVC is no required check since 2026-12-10, so this is what stands in for it before a merge.
#
# Usage: scripts/windows-gate.sh [--force] [--jobs <n>] [<base>..<head>]
#
#   <base>..<head>  the change to decide on (scripts/windows-affected.py); default origin/master...HEAD. The
#                   gate builds and tests the checkout, so check out <head> first.
#   --force         run the gate whatever the change: to prove the gate itself, or a change no rule names
#   --jobs <n>      build and test with n jobs; default $ISOLINE_GATE_JOBS, else 8
#
# Environment:
#   MSVC_WINE_ROOT        the msvc-wine install; default ~/.local/share/msvc-wine when it exists, else the
#                         toolchain's /opt/msvc. scripts/install-msvc-wine.sh installs CI's MSVC there.
#   ISOLINE_GATE_MIN_GB   the available memory (GB, /proc/meminfo's MemAvailable) the gate waits for before it
#                         builds; default 20. cl.exe under wine takes about 1 GB a job.
#   ISOLINE_GATE_CPUS     a CPU list to pin the build and tests to (taskset -c), e.g. 0-5,7-15; default unpinned
#
# Exit status: 0 when the gate passed or was not needed, 1 when the build or a test failed, 2 when the change could
# not be read or the gate could not run. Runs at nice 10. The build tree is out/msvc-wine-debug; a later run
# builds incrementally.
#
# @see docs/cross-compiling.md, docs/ci.md ("Windows MSVC is a group")

set -eu

cd "$(dirname "$0")/.."

force=0
jobs="${ISOLINE_GATE_JOBS:-8}"
range=""
while [ $# -gt 0 ]; do
    case "$1" in
        --force) force=1 ;;
        --jobs) jobs="$2"; shift ;;
        -h | --help) sed -n '3,29p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        -*) echo "windows-gate: unknown option $1" >&2; exit 2 ;;
        *) range="$1" ;;
    esac
    shift
done

if [ "$force" = 0 ]; then
    status=0
    python3 -I scripts/windows-affected.py ${range:+"$range"} || status=$?
    case "$status" in
        0) ;;
        1) echo "windows-gate: skipped, Windows is not affected"; exit 0 ;;
        *) exit 2 ;;
    esac
fi

if [ -z "${MSVC_WINE_ROOT:-}" ] && [ -d "$HOME/.local/share/msvc-wine/vc/tools/msvc" ]; then
    MSVC_WINE_ROOT="$HOME/.local/share/msvc-wine"
fi
if [ -n "${MSVC_WINE_ROOT:-}" ]; then
    export MSVC_WINE_ROOT
fi

minimum="${ISOLINE_GATE_MIN_GB:-20}"
while :; do
    available=$(awk '/^MemAvailable:/ { printf "%d", $2 / 1048576 }' /proc/meminfo)
    [ "$available" -ge "$minimum" ] && break
    echo "windows-gate: $available GB of memory available, waiting for $minimum (ISOLINE_GATE_MIN_GB)"
    sleep 60
done

# Every heavy step runs at nice 10, pinned when asked.
run() {
    if [ -n "${ISOLINE_GATE_CPUS:-}" ]; then
        nice -n 10 taskset -c "$ISOLINE_GATE_CPUS" "$@"
    else
        nice -n 10 "$@"
    fi
}

preset=msvc-wine-debug
tree="out/$preset"
started=$(date +%s)
echo "windows-gate: configuring and building $preset with $jobs jobs (MSVC_WINE_ROOT=${MSVC_WINE_ROOT:-/opt/msvc})"
run cmake --preset "$preset" >/dev/null || { echo "windows-gate: the configure failed" >&2; exit 2; }
if ! run cmake --build --preset "$preset" --parallel "$jobs"; then
    echo "windows-gate: FAILED: the build" >&2
    exit 1
fi
built=$(date +%s)

# The quick lane's share, as CI's Windows MSVC x64 shards pick it (.github/actions/ctest-shard), in one shard.
ctest --preset "$preset" --show-only=json-v1 > "$tree/gate-tests.json"
python3 -I scripts/ctest-shards.py shard --tests "$tree/gate-tests.json" --times scripts/msvc-x64-test-times.txt \
    --lane quick --shard 1 --shards 1 > "$tree/gate-tests.txt"
test -s "$tree/gate-tests.txt"
status=0
run ctest --preset "$preset" --tests-from-file "$PWD/$tree/gate-tests.txt" --output-on-failure --no-tests=error \
    --parallel "$jobs" --output-junit gate-junit.xml || status=$?
finished=$(date +%s)
echo "windows-gate: build $(( (built - started) / 60 )) min, tests $(( (finished - built) / 60 )) min," \
    "$(wc -l < "$tree/gate-tests.txt") entries"
if [ "$status" -ne 0 ]; then
    echo "windows-gate: FAILED: a test (the report: $tree/gate-junit.xml)" >&2
    exit 1
fi
echo "windows-gate: passed"
