#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Installs Microsoft's MSVC toolset and Windows SDK the way msvc-wine lays them out
# (https://github.com/mstorsjo/msvc-wine), at the versions CI's Windows MSVC job compiles with, for the local
# Windows gate (scripts/windows-gate.sh) and the msvc-wine-debug preset. No root: the install goes under the
# user's home, and msvc-wine's install.sh writes the cl/link/lib wrappers into <dest>/bin/x64.
#
# Usage: scripts/install-msvc-wine.sh [<dest>]
#
#   <dest>   where to install; default $MSVC_WINE_ROOT, else ~/.local/share/msvc-wine
#
# Then point the build at it: export MSVC_WINE_ROOT=<dest> (cmake/toolchains/msvc-wine-common.cmake reads it).
# Needs python3, git, msiextract (msitools) and wine; downloads about 1.1 GB and installs about 3.9 GB.
# Running it accepts Microsoft's Visual Studio license (vsdownload.py --accept-license): read it first,
# https://visualstudio.microsoft.com/license-terms/.
#
# @see docs/cross-compiling.md

set -eu

# The pins. CI's job runs on the windows-2025-vs2026 image, Visual Studio 18: VCToolsVersion 14.52.37025 and
# the Windows SDK 10.0.26100.0 (Build run 48527915217, job 149094899914, 2026-12-10). vsdownload.py selects a
# toolset by its minor version from Microsoft's current channel manifest: on 2026-12-10 that installed
# vc/tools/msvc/14.52.37025, CI's exact toolset. A later channel may serve a newer 14.52 servicing build; the
# script prints the one it installed.
msvcWineRepository="https://github.com/mstorsjo/msvc-wine"
msvcWineCommit="5dd115047b7ddcbb53cbc8b5b14163a20f4334fe"  # 2026-11-12
vsMajor=18
msvcVersion=14.52
sdkVersion=10.0.26100

dest="${1:-${MSVC_WINE_ROOT:-$HOME/.local/share/msvc-wine}}"

for tool in python3 git msiextract wine; do
    command -v "$tool" >/dev/null 2>&1 || {
        echo "install-msvc-wine: $tool is not installed (Fedora: dnf install python3 git msitools wine)" >&2
        exit 1
    }
done

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT INT TERM
git -c advice.detachedHead=false clone --quiet "$msvcWineRepository" "$work/msvc-wine"
git -C "$work/msvc-wine" checkout --quiet "$msvcWineCommit"

# The download runs in the scratch directory, never in the clone: the script's own directory stays off the
# module path (-I).
mkdir -p "$dest"
(cd "$work" && python3 -I msvc-wine/vsdownload.py --accept-license --major "$vsMajor" \
    --msvc-version "$msvcVersion" --sdk-version "$sdkVersion" --architecture x64 --host-arch x64 \
    --dest "$dest")
(cd "$work" && msvc-wine/install.sh "$dest")

toolset=$(ls "$dest/vc/tools/msvc" | grep -E "^$(echo "$msvcVersion" | sed 's/\./\\./')\." | sort -V | tail -n 1)
[ -n "$toolset" ] || { echo "install-msvc-wine: no $msvcVersion toolset under $dest/vc/tools/msvc" >&2; exit 1; }
[ -x "$dest/bin/x64/cl" ] || { echo "install-msvc-wine: install.sh wrote no $dest/bin/x64/cl" >&2; exit 1; }
echo "install-msvc-wine: MSVC $toolset and SDK $sdkVersion in $dest"
echo "install-msvc-wine: export MSVC_WINE_ROOT=$dest"
