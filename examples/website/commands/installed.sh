#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# "Use Isoline from CMake": a project that finds an installed Isoline. Checked (scripts/check-site-pages.py), not
# run: every preset, script, option and label it names must exist. The install test install-examples builds
# examples/ this way, against an installed prefix.
set -eu
# --8<-- [start:configure]
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$HOME/.local"
cmake --build build
# --8<-- [end:configure]
