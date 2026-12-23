#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Builds the wasm-tools oracle of the vendored WASI WIT (tests/wit/oracle/<package>.wit.wasm): each package encoded
# as a component by the pinned wasm-tools (`component wit <dir> --wasm`), which needs the package's dependencies in
# <dir>/deps/. A temporary tree holds one copy of every package with every other package as a dependency; the
# binaries are committed, so a build needs no wasm-tools. Run from the repository root after a re-vendor:
#
#   tests/wit/make-oracle.sh
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
wasmTools="$(python3 -I "$root/scripts/fetch-tools.py" --tool wasm-tools)"
release=0.3.2
packages=(cli clocks filesystem http random sockets)
tree="$(mktemp -d)"
trap 'rm -rf "$tree"' EXIT

for package in "${packages[@]}"; do
    mkdir -p "$tree/$package/deps"
    cp "$root/wit/wasi/$release/$package/"*.wit "$tree/$package/"
    for dependency in "${packages[@]}"; do
        if [ "$dependency" != "$package" ]; then
            mkdir -p "$tree/$package/deps/$dependency"
            cp "$root/wit/wasi/$release/$dependency/"*.wit "$tree/$package/deps/$dependency/"
        fi
    done
    "$wasmTools" component wit "$tree/$package" --wasm -o "$root/tests/wit/oracle/$package.wit.wasm"
done
