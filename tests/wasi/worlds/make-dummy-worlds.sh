#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Writes tests/wasi/worlds/<world>.dummy.wasm for each world of dummy.wit (P14a D11, Task 19): a component whose
# core module is wasm-tools's dummy for the world. `--dummy-names standard32` lowers every import synchronously, which
# is enough for Linker::resolve: an import's type comes from the WIT, not from its lowering.
#
#   tests/wasi/worlds/make-dummy-worlds.sh <wasm-tools>
#
# wasm-tools is the one scripts/tools.lock pins (1.264.0). The output is checked in; rerun after a WIT re-vendor.
set -eu
tool=${1:?usage: make-dummy-worlds.sh <wasm-tools>}
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/deps"
cp "$here/dummy.wit" "$work/"
for version in 0.3.3 0.2.9; do
    for package in "$root/wit/wasi/$version"/*/; do
        name=$(basename "$package")
        mkdir -p "$work/deps/$name-$version"
        cp "$package"/*.wit "$work/deps/$name-$version/"
    done
done
for world in p14a p14b wasi029; do
    "$tool" component embed --dummy-names standard32 --world "isoline:dummy/$world" "$work" -o "$work/$world.core.wasm"
    "$tool" component new "$work/$world.core.wasm" -o "$here/$world.dummy.wasm"
done
