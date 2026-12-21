#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The commands of docs/modules.md, each section one of its blocks. Checked (scripts/check-site-pages.py), not run:
# every preset, script, option and label they name must exist, and each block of the page must be its section.
set -eu
# --8<-- [start:configure]
cmake -B build -G Ninja -DISOLINE_MODULES=ON
# --8<-- [end:configure]
# --8<-- [start:consume]
cmake -S app -B app/build -G Ninja -DCMAKE_PREFIX_PATH=<prefix>
# --8<-- [end:consume]
