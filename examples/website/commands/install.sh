#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Installing Isoline, with core-cpp, its one dependency, installed beside it (docs/modules.md, website/platforms.md).
# Checked (scripts/check-site-pages.py), not run: every preset, script, option and label they name must exist, and
# each block of a page must be its section.
set -eu
# --8<-- [start:install]
cmake -DARCHIVE_DIR=build -P cmake/IsolineCoreCppArchive.cmake
tar -xzf build/core-cpp-v0.28.0-vendor.tar.gz -C build
cmake -S build/core-cpp-v0.28.0 -B build/core-cpp -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_CXX_COMPILER=<the consumer's compiler> \
      -DCORE_CPP_INSTALL=ON -DCORE_CPP_TESTING=OFF -DCORE_CPP_CATCH2_MAIN=OFF \
      -DCORE_CPP_BUILD_EXAMPLES=OFF -DCORE_CPP_FETCH_DEPS=OFF \
      -DCORE_CPP_WITH_TUI=OFF -DCORE_CPP_WITH_TUI_OUTPUT=OFF -DCORE_CPP_WITH_TUI_CORE=OFF \
      -DCORE_CPP_WITH_TLS=OFF -DCORE_CPP_WITH_TEXT=OFF -DCORE_CPP_WITH_SYSTEMD=OFF
cmake --build build/core-cpp
cmake --install build/core-cpp --prefix <prefix> --component core-cpp

cmake -S . -B build/isoline -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_CXX_COMPILER=<the consumer's compiler> -DISOLINE_MODULES=ON
cmake --build build/isoline
cmake --install build/isoline --prefix <prefix> --component isoline
# --8<-- [end:install]
