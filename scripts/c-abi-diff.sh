#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# The C API's ABI against a baseline (plan P17a, D8, D9): libabigail's abidw describes a shared library's ABI from
# its DWARF, its public headers' types alone (--headers-dir, --drop-private-types), and abidiff compares two such
# descriptions. A removed or changed symbol, or a type that changed its layout, is a difference.
#
# Before 1.0 the gates are layout.def and c-exported-symbols; this runs on demand, and becomes the CTest c-abi-diff
# from the first 1.0 release candidate (ISOLINE_ABI_VERSION_MAJOR >= 1, or ISOLINE_C_ABI_GATE=ON), when the baseline
# is first written (tests/c/AbiCheck.cmake). No baseline is checked in before then.
#
#   c-abi-diff.sh write <library> <header dir> <baseline.abi>      describe the library: the baseline
#   c-abi-diff.sh check <library> <header dir> <baseline.abi>      compare the library with the baseline
#   c-abi-diff.sh compare <old library> <new library> <header dir> compare two libraries (the selftest)
#
# Exit status: 0 when the ABIs agree, 1 on a difference, 2 on a usage or tool error.
set -euo pipefail

ABIDW=${ABIDW:-abidw}
ABIDIFF=${ABIDIFF:-abidiff}

usage() {
    sed -n '/^#   c-abi-diff.sh/p' "$0" >&2
    exit 2
}

describe() {
    # $1 library, $2 header directory, $3 output
    "$ABIDW" --headers-dir "$2" --drop-private-types --no-show-locs --out-file "$3" "$1"
}

compare() {
    # $1 old description, $2 new description. abidiff's status is a bit field: bit 0 a tool error, bit 1 a usage
    # error, bit 2 an ABI change, bit 3 an incompatible one.
    local status=0
    "$ABIDIFF" --no-show-locs "$1" "$2" || status=$?
    if (( status & 3 )); then
        echo "c-abi-diff: abidiff failed (status $status)" >&2
        exit 2
    fi
    if (( status & 12 )); then
        echo "c-abi-diff: the ABI differs from its baseline" >&2
        exit 1
    fi
    echo "c-abi-diff: the ABI is its baseline's"
}

[[ $# -ge 1 ]] || usage
command=$1
shift
case "$command" in
    write)
        [[ $# -eq 3 ]] || usage
        describe "$1" "$2" "$3"
        ;;
    check)
        [[ $# -eq 3 ]] || usage
        scratch=$(mktemp -d)
        trap 'rm -rf "$scratch"' EXIT
        describe "$1" "$2" "$scratch/current.abi"
        compare "$3" "$scratch/current.abi"
        ;;
    compare)
        [[ $# -eq 3 ]] || usage
        scratch=$(mktemp -d)
        trap 'rm -rf "$scratch"' EXIT
        describe "$1" "$3" "$scratch/old.abi"
        describe "$2" "$3" "$scratch/new.abi"
        compare "$scratch/old.abi" "$scratch/new.abi"
        ;;
    *)
        usage
        ;;
esac
