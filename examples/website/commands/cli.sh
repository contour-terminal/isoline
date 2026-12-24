#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The commands of docs/cli.md, each section one of its blocks. Checked (scripts/check-site-pages.py), not run:
# every preset, script, option and label they name must exist, and each block of the page must be its section.
set -eu
# --8<-- [start:verbs]
isoline compile app.wat -o app.wasm       # text to a binary
isoline disassemble app.wasm -o app.wat   # a binary to text
isoline aot app.wasm -o app.isoline       # compile once, to an object sealed under the per-user key
isoline run app.isoline                   # load that code: no compile; runs _start
isoline run app.wasm                      # compile and cache the first time, load from the cache after
isoline run app.wasm --invoke add 2 3     # call an export with arguments, print its results
isoline run app.wasm --no-cache           # neither read nor write the cache
# --8<-- [end:verbs]
