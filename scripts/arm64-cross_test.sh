#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Tests scripts/arm64-cross.sh's refusals, offline: without the qemu binfmt registration it refuses before
# building, naming the package that installs it; an unknown CPU and an unknown option are refused too.
# --probe needs no binfmt registration: without a sysroot it is refused for that (or for a missing qemu)
# instead, before any configure.

set -eu

script="$(dirname "$0")/arm64-cross.sh"
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
failures=0

expect() { # <name> <expected text> <command...>
    name="$1"; text="$2"; shift 2
    status=0
    "$@" > "$scratch/out" 2>&1 || status=$?
    if [ "$status" -eq 0 ] || ! grep -qF "$text" "$scratch/out"; then
        echo "FAIL $name: exited $status, expected a refusal naming '$text'" >&2; cat "$scratch/out" >&2
        failures=$((failures + 1))
    else
        echo "ok $name"
    fi
}

# The binfmt refusal names the registration it looked for; the package name alone would also match the
# refusal for a missing qemu.
expect "no binfmt" "$scratch/missing is absent" env ISOLINE_BINFMT_PATH="$scratch/missing" "$script" -- -N
expect "no binfmt, the package" "qemu-user-static-aarch64 (Fedora)" \
    env ISOLINE_BINFMT_PATH="$scratch/missing" "$script" -- -N
expect "unknown cpu" "unknown CPU" "$script" --cpu pentium -- -N
expect "unknown option" "unknown option" "$script" --frobnicate

# --probe skips the binfmt check, so its refusal is the sysroot's (or qemu's) and never the registration's.
status=0
env ISOLINE_BINFMT_PATH="$scratch/missing" ISOLINE_AARCH64_SYSROOT="$scratch/no-sysroot" "$script" --probe \
    > "$scratch/out" 2>&1 || status=$?
if [ "$status" -eq 0 ] || grep -qF "is absent" "$scratch/out" \
    || ! grep -qE "make-aarch64-sysroot|qemu-aarch64-static" "$scratch/out"; then
    echo "FAIL probe: exited $status, expected a sysroot or qemu refusal without the binfmt check" >&2; cat "$scratch/out" >&2
    failures=$((failures + 1))
else
    echo "ok probe skips the binfmt check"
fi

[ "$failures" -eq 0 ] || { echo "$failures failed" >&2; exit 1; }
