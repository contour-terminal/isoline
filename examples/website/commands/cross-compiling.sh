#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# The commands of docs/cross-compiling.md, each section one of its blocks. Checked (scripts/check-site-pages.py),
# not run: every preset, script, option and label they name must exist, and each block of the page must be its
# section. Each section is a separate recipe; the file is not one to run from top to bottom.
set -eu
# --8<-- [start:msvc-wine-script]
scripts/install-msvc-wine.sh                 # CI's MSVC 14.52 and SDK 10.0.26100, into ~/.local/share/msvc-wine
export MSVC_WINE_ROOT=~/.local/share/msvc-wine
# --8<-- [end:msvc-wine-script]
# --8<-- [start:msvc-wine-by-hand]
git clone https://github.com/mstorsjo/msvc-wine && cd msvc-wine
./vsdownload.py --accept-license --major 18 --msvc-version 14.52 --sdk-version 10.0.26100 \
    --architecture x64 --host-arch x64 --dest ~/.local/share/msvc-wine
./install.sh ~/.local/share/msvc-wine
# --8<-- [end:msvc-wine-by-hand]
# --8<-- [start:clangcl]
cmake --preset clangcl-cross-debug
cmake --build --preset clangcl-cross-debug
ctest --preset clangcl-cross-debug -L unit
# --8<-- [end:clangcl]
# --8<-- [start:msvc-wine]
cmake --preset msvc-wine-debug      # or msvc-wine-modules
cmake --build --preset msvc-wine-debug
ctest --preset msvc-wine-debug
# --8<-- [end:msvc-wine]
# --8<-- [start:aarch64]
scripts/make-aarch64-sysroot.sh            # a no-op when the sysroot is complete; --refresh recreates it
cmake --preset clang-aarch64-cross
cmake --build --preset clang-aarch64-cross
QEMU_CPU=max ctest --preset clang-aarch64-cross -L unit
QEMU_CPU=cortex-a53 ctest --preset clang-aarch64-cross -L unit
# --8<-- [end:aarch64]
# --8<-- [start:arm64-cross]
scripts/arm64-cross.sh --cpu max -- -L unit          # QEMU_CPU=max,pauth-impdef=on
scripts/arm64-cross.sh --cpu cortex-a53 -- -L unit   # QEMU_CPU=cortex-a53
# --8<-- [end:arm64-cross]
# --8<-- [start:arm64-probe]
scripts/arm64-cross.sh --cpu max --probe
# --8<-- [end:arm64-probe]
# --8<-- [start:s390x]
cmake --preset gcc-s390x
cmake --build --preset gcc-s390x
ctest --preset gcc-s390x
# --8<-- [end:s390x]
