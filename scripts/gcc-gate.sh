#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The local GCC gate: compiles the checkout with CI's minimum GCC, 14, in the gcc-debug and the gcc-release preset,
# and runs no test. CI's GCC jobs run at night (the `gcc` group, docs/ci.md), so this is what keeps a change that GCC
# refuses, a warning of its optimizer above all, off master by day (CONTRIBUTING.md, "Merge flow", rule 5).
#
# Usage: scripts/gcc-gate.sh [--jobs <n>] [--build-dir <directory>]
#
#   --jobs <n>               compile with n jobs; default: every processor
#   --build-dir <directory>  where the two build trees are kept between runs; default
#                            $ISOLINE_GCC_GATE_DIR, else ~/.cache/isoline-gcc-gate
#
# Exit 0: both presets compile. The toolchain is Ubuntu 24.04's g++-14, in a container image built once and kept as
# $GCC14_CHECK_IMAGE (default localhost/isoline-gcc14-check:2), the image our GCC 14 runners are built from. The source
# tree is mounted read-only. Needs podman, and the network for a tree's first configure.

set -eu

image="${GCC14_CHECK_IMAGE:-localhost/isoline-gcc14-check:2}"
buildDirectory="${ISOLINE_GCC_GATE_DIR:-$HOME/.cache/isoline-gcc-gate}"
jobs="$(nproc)"
while [ $# -gt 0 ]; do
    case "$1" in
        --jobs) [ $# -ge 2 ] || { echo "gcc-gate: --jobs needs a number" >&2; exit 2; }
                jobs="$2"; shift 2 ;;
        --build-dir) [ $# -ge 2 ] || { echo "gcc-gate: --build-dir needs a directory" >&2; exit 2; }
                     buildDirectory="$2"; shift 2 ;;
        -h|--help) sed -n '4,20p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "gcc-gate: unknown argument $1" >&2; exit 2 ;;
    esac
done
command -v podman > /dev/null || { echo "gcc-gate: podman is not installed" >&2; exit 2; }

source="$(cd "$(dirname "$0")/.." && pwd -P)"
if ! podman image exists "$image"; then
    podman build -t "$image" - <<'CONTAINERFILE'
FROM docker.io/library/ubuntu:24.04@sha256:33ceb71981b602c1a7443a53469e4dba065f7503eab3078a2d7a57a2ab987517
RUN apt-get update && apt-get install -y --no-install-recommends g++-14 ninja-build python3 python3-pip git \
        ca-certificates binutils pkgconf \
 && pip3 install --break-system-packages cmake==3.31.6 && rm -rf /var/lib/apt/lists/*
CONTAINERFILE
fi

# A linked worktree's git directory lies in the main checkout, which the build identity reads.
repository="$(git -C "$source" rev-parse --path-format=absolute --git-common-dir)"
mkdir -p "$buildDirectory"
buildDirectory="$(cd "$buildDirectory" && pwd -P)"

status=0
for preset in gcc-debug gcc-release; do
    tree="$buildDirectory/$preset"
    # A tree configured for another checkout is made anew: CMake refuses to move one.
    if [ -f "$tree/CMakeCache.txt" ] && ! grep -qxF "CMAKE_HOME_DIRECTORY:INTERNAL=$source" "$tree/CMakeCache.txt"; then
        rm -rf "$tree"
    fi
    started="$(date +%s)"
    if podman run --rm --security-opt label=disable -v "$source:$source:ro" -v "$repository:$repository:ro" \
        -v "$buildDirectory:$buildDirectory" -w "$source" "$image" sh -c '
            git config --global --add safe.directory "*" &&
            cmake --preset "$1" -B "$2" -DCMAKE_C_COMPILER=gcc-14 -DCMAKE_CXX_COMPILER=g++-14 \
                  -DISOLINE_EXPECT_LANGUAGE_FEATURES=fallback -DISOLINE_FETCH_DEPS=ON &&
            cmake --build "$2" --parallel "$3" -- -k 0' sh "$preset" "$tree" "$jobs" > "$tree.log" 2>&1; then
        result=passed
    else
        result=failed
        status=1
        grep -E 'error:|CMake Error' "$tree.log" | sort -u | head -20 >&2 || true
        echo "gcc-gate: the whole log is $tree.log" >&2
    fi
    echo "gcc-gate: $preset $result in $((($(date +%s) - started) / 60)) min"
done
exit "$status"
