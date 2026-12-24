#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The commands the website's "Get started" page gives, run by scripts/site-gate.sh as they stand, in a directory
# whose `isoline` is a checkout.
set -eu
# --8<-- [start:build]
cmake -S isoline -B isoline-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DISOLINE_TESTING=OFF
cmake --build isoline-build --target isoline
# --8<-- [end:build]
# --8<-- [start:path]
export PATH="$PWD/isoline-build/src/isoline/cli:$PATH"
isoline version
# --8<-- [end:path]
