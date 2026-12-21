#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The commands of docs/conformance.md, each section one of its blocks. Checked (scripts/check-site-pages.py), not
# run: every preset, script, option and label they name must exist, and each block of the page must be its
# section.
set -eu
# --8<-- [start:spec-files]
repo="$PWD" && spec="$(cd ../spec && pwd)" && cd "$(mktemp -d)"
git -C "$spec" ls-tree -r --name-only 9d36019973201a19f9c9ebb0f10828b2fe2374aa test/core test/custom \
  | sed -n 's|^test/\(.*\)\.wast$|\1|p' | LC_ALL=C sort > pinned.txt
awk '$1 == "wasm3" { print $2 }' "$repo/tests/spec/files.txt" | LC_ALL=C sort > listed.txt
comm -3 pinned.txt listed.txt
# --8<-- [end:spec-files]
# --8<-- [start:oracle]
wasm-tools validate --features=wasm3,threads,wide-arithmetic,compact-imports,custom-page-sizes <module.wasm>
# --8<-- [end:oracle]
