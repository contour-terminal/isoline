#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Building against the C API (docs/c-api.md): installing its component, then compiling a C program through
# pkg-config or the CMake package. Checked (scripts/check-site-pages.py), not run: every preset, script, option and
# label it names must exist. The CTest c-install-layout builds and runs both pkg-config consumers this way, against an
# installed prefix (tests/c/CheckInstall.cmake).
set -eu
# --8<-- [start:install]
cmake -S . -B build/isoline -G Ninja -DCMAKE_BUILD_TYPE=Release -DISOLINE_C_API=ON
cmake --build build/isoline
cmake --install build/isoline --prefix <prefix> --component isoline-c
# --8<-- [end:install]
# --8<-- [start:pkg-config]
export PKG_CONFIG_PATH=<prefix>/lib/pkgconfig
cc -std=c11 quickstart.c $(pkg-config --cflags --libs isoline-c) -o quickstart
# --8<-- [end:pkg-config]
# --8<-- [start:static]
cc -std=c11 quickstart.c $(pkg-config --static --cflags --libs isoline-c) -o quickstart
# --8<-- [end:static]
