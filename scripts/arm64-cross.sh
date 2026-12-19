#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Builds the aarch64 cross tree once and runs its tests under qemu-user on one emulated CPU: the local
# route to executing arm64 code on an x86-64 Linux host (docs/cross-compiling.md).
#
# Usage: scripts/arm64-cross.sh [--cpu max|cortex-a53] [--preset <preset>] [--probe] [-- <ctest arguments>]
#
#   --cpu      the emulated CPU (default max): max is every extension qemu implements (PAC, BTI, CSSC,
#              FEAT_AFP, ...), with pauth-impdef so that PAC costs a few host instructions, not QARMA5's
#              hundreds; cortex-a53 is a baseline ARMv8.0 core, on which the hint-space instructions are NOPs
#   --preset   the configure, build and test preset (default clang-aarch64-cross-release)
#   --probe    print what the guest CPU reports (the lines below) and exit: no configure, build or test,
#              and no binfmt registration needed, only qemu and the sysroot
#
# Prints the qemu version, QEMU_CPU, ISOLINE_EXPECT_ARM64_HARDENING and the guest's AT_HWCAP and AT_HWCAP2,
# then exits with ctest's status.
# Programs a test starts itself run through the kernel's binfmt registration, which honours the exported
# QEMU_CPU and QEMU_LD_PREFIX, so the script refuses to run without it. Each test runs under a 6 GiB
# data cap, which is per process: ctest runs no more tests at once than MemAvailable holds 6 GiB caps, so
# that together they stay within the host's memory too.
#
# Environment: ISOLINE_AARCH64_SYSROOT (the sysroot, as the toolchain file reads it), ISOLINE_CONFIGURE_ARGS
# (added to a first configure, e.g. -DPACE_SCHEDULER=...), ISOLINE_BUILD_JOBS (default: every core),
# ISOLINE_BINFMT_PATH (default /proc/sys/fs/binfmt_misc/qemu-aarch64; tests point it elsewhere).

set -eu

cpu=max
preset=clang-aarch64-cross-release
probe=no
while [ $# -gt 0 ]; do
    case "$1" in
        --cpu) [ $# -ge 2 ] || { echo "arm64-cross: --cpu needs a value" >&2; exit 2; }; cpu="$2"; shift 2 ;;
        --preset) [ $# -ge 2 ] || { echo "arm64-cross: --preset needs a value" >&2; exit 2; }; preset="$2"; shift 2 ;;
        --) shift; break ;;
        --probe) probe=yes; shift ;;
        -h|--help) sed -n '4,25p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "arm64-cross: unknown option $1" >&2; exit 2 ;;
    esac
done

# The emulated CPUs, one row each: the name the script takes, qemu's QEMU_CPU for it, and what the arm64
# hardening tests may require of it (ISOLINE_EXPECT_ARM64_HARDENING): max PAC and enforced BTI, cortex-a53
# neither, so that a lane whose PAC or BTI went missing fails rather than skips.
case "$cpu" in
    max) qemuCpu="max,pauth-impdef=on"; hardening="pac-bti" ;;
    cortex-a53) qemuCpu="cortex-a53"; hardening="none" ;;
    *) echo "arm64-cross: unknown CPU $cpu (max or cortex-a53)" >&2; exit 2 ;;
esac

binfmt="${ISOLINE_BINFMT_PATH:-/proc/sys/fs/binfmt_misc/qemu-aarch64}"
if [ "$probe" = no ] && [ ! -e "$binfmt" ]; then
    echo "arm64-cross: $binfmt is absent: aarch64 programs a test starts would not run. Install" \
         "qemu-user-static-aarch64 (Fedora) or qemu-user-static (Debian, Ubuntu), which registers it." >&2
    exit 1
fi
qemu=$(command -v qemu-aarch64-static || command -v qemu-aarch64 || true)
[ -n "$qemu" ] || { echo "arm64-cross: qemu-aarch64-static is not installed (qemu-user-static-aarch64)" >&2; exit 1; }

source=$(cd "$(dirname "$0")/.." && pwd)
sysroot="${ISOLINE_AARCH64_SYSROOT:-$HOME/.cache/isoline/sysroot-aarch64-trixie}"
"$source/scripts/make-aarch64-sysroot.sh" --check "$sysroot" \
    || { echo "arm64-cross: create the sysroot with scripts/make-aarch64-sysroot.sh" >&2; exit 1; }
export ISOLINE_AARCH64_SYSROOT="$sysroot"
export QEMU_LD_PREFIX="$sysroot"
export QEMU_CPU="$qemuCpu"
export ISOLINE_EXPECT_ARM64_HARDENING="$hardening"

echo "arm64-cross: $("$qemu" --version | head -n 1)"
echo "arm64-cross: QEMU_CPU=$QEMU_CPU ISOLINE_EXPECT_ARM64_HARDENING=$ISOLINE_EXPECT_ARM64_HARDENING"
# The guest's hardware capabilities, as glibc's loader reports them for any program of the sysroot.
LD_SHOW_AUXV=1 "$qemu" "$sysroot/usr/bin/true" | grep -E '^AT_HWCAP2?:' | sed 's/^/arm64-cross: /'
[ "$probe" = no ] || exit 0

cd "$source"
# A configured tree keeps the sysroot it was configured with; the tests must load the one checked above.
if [ -f "out/$preset/CMakeCache.txt" ]; then
    configured=$(sed -n 's/^ISOLINE_AARCH64_SYSROOT:PATH=//p' "out/$preset/CMakeCache.txt")
    if [ "$configured" != "$sysroot" ]; then
        echo "arm64-cross: out/$preset was configured with the sysroot $configured, not $sysroot;" \
             "remove the tree or set ISOLINE_AARCH64_SYSROOT" >&2
        exit 1
    fi
else
    cmake --preset "$preset" ${ISOLINE_CONFIGURE_ARGS:-}
fi
cmake --build --preset "$preset" -j "${ISOLINE_BUILD_JOBS:-$(nproc)}"

status=0
# The cap is on data (private writable mappings), not on the address space: a guard-page memory reserves
# 4 GiB + 32 MiB of inaccessible pages, which qemu maps as the guest does, and a spec script holds dozens of
# instances at once, so that any address-space cap refuses reservations no byte of which is ever written.
# The cap is per process, so the tests at once are bounded by the memory available for that many caps.
capGiB=6
fitting=$(awk -v cap="$capGiB" '/^MemAvailable:/ { n = int($2 / (cap * 1024 * 1024)); print (n < 1 ? 1 : n) }' /proc/meminfo)
testJobs="${ISOLINE_BUILD_JOBS:-$(nproc)}"
[ "$testJobs" -le "$fitting" ] || testJobs="$fitting"
echo "arm64-cross: ctest -j $testJobs, each test's data capped at $capGiB GiB"
prlimit --data=$((capGiB * 1024 * 1024 * 1024)) -- ctest --preset "$preset" -j "$testJobs" "$@" \
    || status=$?
exit "$status"
