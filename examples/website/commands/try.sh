#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The README's "Try it": fetch, build the tool, run a guest. Checked (scripts/check-site-pages.py), not run: every
# preset, script, option and label it names must exist, and the README's block must be this section.
set -eu
# --8<-- [start:try]
git clone https://github.com/contour-terminal/isoline.git
cd isoline
cmake -S . -B out/try -G Ninja -DCMAKE_BUILD_TYPE=Release -DISOLINE_TESTING=OFF
cmake --build out/try --target isoline
out/try/src/isoline/cli/isoline run tests/cli/fib.wat --invoke fib 10   # prints 55
# --8<-- [end:try]
