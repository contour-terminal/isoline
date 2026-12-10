#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The local Windows gate (CONTRIBUTING.md, "Merge flow"): when scripts/windows-affected.py says a change affects
# Windows, builds it with Microsoft's own compiler (the msvc-wine-debug preset: msvc-wine's cl.exe under wine,
# cmake/toolchains/windows-msvc-wine-cross.cmake) and runs the share of the suite CI's quick lane runs on Windows
# MSVC (scripts/ctest-shards.py --lane quick over scripts/msvc-x64-test-times.txt), the tests under wine. Windows
# MSVC is no required check since 2026-12-10, so this is what stands in for it before a merge.
#
# Usage: scripts/windows-gate.sh [--force] [--build-only] [--jobs <n>] [<base>..<head>]
#
#   <base>..<head>  the change to decide on (scripts/windows-affected.py); default origin/master...HEAD. The gate
#                   builds and tests <head>'s commit: uncommitted changes are not gated.
#   --force         run the gate whatever the change: to prove the gate itself, or a change no rule names
#   --build-only    build, run no test: whether it compiles, which is no pass of the gate
#   --jobs <n>      build and test with n jobs; default $ISOLINE_GATE_JOBS, else 8
#
# One persistent tree: the gate checks <head> out into a worktree of this repository of its own,
# $ISOLINE_GATE_HOME/tree (default ~/.cache/isoline-windows-gate/tree), and builds it there, in
# tree/out/msvc-wine-debug, every run. A checkout rewrites only the files that differ, so a run after the last one
# recompiles what the change touched. It configures only when the tree has no build yet, or the presets, the
# toolchain files or MSVC_WINE_ROOT changed since it last did (the configure takes about 20 minutes under wine); a
# changed CMakeLists.txt reconfigures through the build itself. One run at a time: a second waits for the first.
#
# The compile cache: sccache, when installed (cargo install sccache --version 0.15.0 --locked), as the compiler
# launcher, with a cache and a server of the gate's own ($ISOLINE_GATE_HOME/sccache, port 4229). pace-cc, which
# CMake's compile-cache module would pick, caches nothing for cl.exe under wine ("no worker serves this toolchain").
# sccache caches MSVC by its preprocessed text, which names no path, and replays a hit's /showIncludes with the
# paths of the build that stored it: shared with another checkout, an edited header would rebuild nothing
# (cmake/portable/CompileCache.cmake). Only this one tree, at one path, reads and writes this cache, so the paths it
# replays are its own. ISOLINE_GATE_CACHE=off builds without it.
#
# Environment:
#   MSVC_WINE_ROOT        the msvc-wine install; default ~/.local/share/msvc-wine when it exists, else the
#                         toolchain's /opt/msvc. scripts/install-msvc-wine.sh installs CI's MSVC there.
#   ISOLINE_GATE_HOME     the gate's tree, cache and lock; default ~/.cache/isoline-windows-gate
#   ISOLINE_GATE_MIN_GB   the available memory (GB, /proc/meminfo's MemAvailable) the gate waits for before it
#                         builds; default 20. cl.exe under wine takes about 1 GB a job.
#   ISOLINE_GATE_CPUS     a CPU list to pin the build and tests to (taskset -c), e.g. 0-5,7-15; default unpinned
#   ISOLINE_GATE_CACHE    off: no compile cache
#
# Exit status: 0 when the gate passed or was not needed, 1 when the build or a test failed, 2 when the change could
# not be read or the gate could not run. Runs at nice 10.
#
# @see docs/windows-gate.md, docs/cross-compiling.md

set -eu

force=0
buildOnly=0
jobs="${ISOLINE_GATE_JOBS:-8}"
range=""
while [ $# -gt 0 ]; do
    case "$1" in
        --force) force=1 ;;
        --build-only) buildOnly=1 ;;
        --jobs) jobs="$2"; shift ;;
        -h | --help) sed -n '3,44p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        -*) echo "windows-gate: unknown option $1" >&2; exit 2 ;;
        *) range="$1" ;;
    esac
    shift
done

source=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
cd "$source"

if [ "$force" = 0 ]; then
    status=0
    python3 -I scripts/windows-affected.py ${range:+"$range"} || status=$?
    case "$status" in
        0) ;;
        1) echo "windows-gate: skipped, Windows is not affected"; exit 0 ;;
        *) exit 2 ;;
    esac
fi

head="${range:-HEAD}"
case "$head" in *...*) head="${head#*...}" ;; *..*) head="${head#*..}" ;; esac
commit=$(git rev-parse --verify "$head^{commit}") || { echo "windows-gate: no commit $head" >&2; exit 2; }
if [ "$head" = HEAD ] && [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    echo "windows-gate: the checkout has uncommitted changes; the gate builds $commit without them"
fi

if [ -z "${MSVC_WINE_ROOT:-}" ] && [ -d "$HOME/.local/share/msvc-wine/vc/tools/msvc" ]; then
    MSVC_WINE_ROOT="$HOME/.local/share/msvc-wine"
fi
if [ -n "${MSVC_WINE_ROOT:-}" ]; then
    export MSVC_WINE_ROOT
fi

home="${ISOLINE_GATE_HOME:-$HOME/.cache/isoline-windows-gate}"
tree="$home/tree"
preset=msvc-wine-debug
build="$tree/out/$preset"
mkdir -p "$home"

# One run at a time, the whole run: the tree, its build and the cache's server are one.
exec 9>"$home/lock"
if ! flock -n 9; then
    echo "windows-gate: another gate run holds $home/lock, waiting"
    flock 9
fi

minimum="${ISOLINE_GATE_MIN_GB:-20}"
while :; do
    available=$(awk '/^MemAvailable:/ { printf "%d", $2 / 1048576 }' /proc/meminfo)
    [ "$available" -ge "$minimum" ] && break
    echo "windows-gate: $available GB of memory available, waiting for $minimum (ISOLINE_GATE_MIN_GB)"
    sleep 60
done

# The tree: a worktree of this repository, at the change's commit. --force discards what a killed run left.
if [ ! -e "$tree/.git" ]; then
    git worktree add --detach "$tree" "$commit" >/dev/null
else
    git -C "$tree" checkout --quiet --force --detach "$commit"
fi

# Every heavy step runs at nice 10, pinned when asked.
run() {
    if [ -n "${ISOLINE_GATE_CPUS:-}" ]; then
        nice -n 10 taskset -c "$ISOLINE_GATE_CPUS" "$@"
    else
        nice -n 10 "$@"
    fi
}

launcher=""
if [ "${ISOLINE_GATE_CACHE:-on}" != off ] && command -v sccache >/dev/null 2>&1; then
    launcher=$(command -v sccache)
    export SCCACHE_DIR="$home/sccache" SCCACHE_SERVER_PORT="${ISOLINE_GATE_SCCACHE_PORT:-4229}"
    export SCCACHE_CACHE_SIZE="${SCCACHE_CACHE_SIZE:-30G}" SCCACHE_IDLE_TIMEOUT=3600
    sccache --zero-stats >/dev/null 2>&1 || true
elif [ "${ISOLINE_GATE_CACHE:-on}" != off ]; then
    echo "windows-gate: sccache is not installed: building without a compile cache"
fi

# What the configure depends on that the build does not watch: the presets, the toolchain files, the install, the
# launcher.
stamp=$(cat "$tree/CMakePresets.json" "$tree"/cmake/toolchains/*msvc-wine*.cmake | cksum)
stamp="$stamp ${MSVC_WINE_ROOT:-/opt/msvc} $launcher"
started=$(date +%s)
if [ ! -f "$build/build.ninja" ] || [ "$(cat "$build/gate-configure.stamp" 2>/dev/null)" != "$stamp" ]; then
    echo "windows-gate: configuring $preset in $tree (MSVC_WINE_ROOT=${MSVC_WINE_ROOT:-/opt/msvc})"
    (cd "$tree" && run cmake --preset "$preset" -DCMAKE_CXX_COMPILER_LAUNCHER="$launcher" \
        -DCMAKE_C_COMPILER_LAUNCHER="$launcher" >/dev/null) || { echo "windows-gate: the configure failed" >&2; exit 2; }
    echo "$stamp" > "$build/gate-configure.stamp"
fi
configured=$(date +%s)
echo "windows-gate: building $(git -C "$tree" log -1 --format='%h %s' | cut -c1-80) with $jobs jobs"
# Once more on a failure: under load, a cl.exe under wine has failed with no diagnostic and passed when run again
# (the proof run of 2026-12-10, isoline/object/Payload.hpp's header check, exit 1 after 44 s, then three passes). A
# real error fails the second build too, which compiles only what the first left unbuilt.
if ! (cd "$tree" && run cmake --build --preset "$preset" --parallel "$jobs"); then
    echo "windows-gate: the build failed; building once more, to tell an error from a flake under wine"
    if ! (cd "$tree" && run cmake --build --preset "$preset" --parallel "$jobs"); then
        echo "windows-gate: FAILED: the build" >&2
        exit 1
    fi
    echo "windows-gate: the second build passed: the first failure was not the change's"
fi
built=$(date +%s)
if [ -n "$launcher" ]; then
    sccache --show-stats 2>/dev/null | grep -E "^(Compile requests executed|Cache hits|Cache misses) " | tr -s ' ' |
        sed 's/^/windows-gate: sccache: /'
fi

if [ "$buildOnly" = 1 ]; then
    echo "windows-gate: configure $(( (configured - started) / 60 )) min, build $(( (built - configured) / 60 )) min" \
        "$(( (built - configured) % 60 )) s; built only, no test ran: not a pass of the gate"
    exit 0
fi

# The quick lane's share, as CI's Windows MSVC x64 shards pick it (.github/actions/ctest-shard), in one shard.
cd "$tree"
ctest --preset "$preset" --show-only=json-v1 > "$build/gate-tests.json"
python3 -I scripts/ctest-shards.py shard --tests "$build/gate-tests.json" --times scripts/msvc-x64-test-times.txt \
    --lane quick --shard 1 --shards 1 > "$build/gate-tests.txt"
test -s "$build/gate-tests.txt"
status=0
run ctest --preset "$preset" --tests-from-file "$build/gate-tests.txt" --output-on-failure --no-tests=error \
    --parallel "$jobs" --output-junit gate-junit.xml || status=$?
finished=$(date +%s)
minutes() { echo "$(( $1 / 60 )) min $(( $1 % 60 )) s"; }
echo "windows-gate: configure $(minutes $((configured - started))), build $(minutes $((built - configured)))," \
    "tests $(minutes $((finished - built))), $(wc -l < "$build/gate-tests.txt") entries"
if [ "$status" -ne 0 ]; then
    echo "windows-gate: FAILED: a test (the report: $build/gate-junit.xml)" >&2
    exit 1
fi
echo "windows-gate: passed"
