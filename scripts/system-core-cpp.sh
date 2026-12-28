#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Builds Isoline as a distribution does (docs/design/external-core-cpp.md): against an installed core-cpp, with every
# download blocked, and tests what depends on where core-cpp comes from.
#
#   scripts/system-core-cpp.sh [--build-dir <dir>] [--core-cpp <source tree>] [--jobs <n>]
#
# 1. libunicode (the release core-cpp pins) and core-cpp (the pinned release, or --core-cpp's tree) are built with
#    position-independent code and installed into <build-dir>/prefix.
# 2. Isoline is configured with ISOLINE_CORE_CPP=system in a network namespace without a network, C API on.
# 3. The cache's tests, which cover the build identity, and the C API's run; then the install tests, whose consumers
#    find the installed Isoline and core-cpp from C++ and from C, the C API shared and static.
#
# The compiler is CC's and CXX's, else CMake's choice. Catch2 v3, Ninja and pkg-config have to be installed: nothing is
# fetched for Isoline. The build directory defaults to out/system-core-cpp and is kept, so a rerun
# compiles only what changed; every configure starts afresh, so no option of an earlier run stays behind.
set -euo pipefail

source="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)"
buildDirectory="$source/out/system-core-cpp"
coreCpp=""
jobs="$(getconf _NPROCESSORS_ONLN)"
while [ $# -gt 0 ]; do
    case "$1" in
        --build-dir) buildDirectory="$2"; shift 2 ;;
        --core-cpp) coreCpp="$2"; shift 2 ;;
        --jobs) jobs="$2"; shift 2 ;;
        *) echo "usage: $0 [--build-dir <dir>] [--core-cpp <source tree>] [--jobs <n>]" >&2; exit 2 ;;
    esac
done
mkdir -p "$buildDirectory"
buildDirectory="$(cd "$buildDirectory" && pwd -P)"
prefix="$buildDirectory/prefix"

# Runs a command without a network: in a namespace of its own, which root makes where users may not.
offline() {
    if unshare --map-root-user --net true 2> /dev/null; then
        unshare --map-root-user --net "$@"
    elif sudo -n unshare --net true 2> /dev/null; then
        sudo -n --preserve-env=CC,CXX,PATH unshare --net setpriv --reuid "$(id -u)" --regid "$(id -g)" --init-groups "$@"
    else
        echo "system-core-cpp: no network namespace to block downloads with (unshare --net)" >&2
        return 1
    fi
}

if [ -z "$coreCpp" ]; then
    cmake "-DARCHIVE_DIR=$buildDirectory" -P "$source/cmake/IsolineCoreCppArchive.cmake"
    version="$(sed -n 's/^set(ISOLINE_CORE_CPP_VERSION \(.*\))$/\1/p' "$source/cmake/IsolineCoreCppPin.cmake")"
    tar -xzf "$buildDirectory/core-cpp-v$version-vendor.tar.gz" -C "$buildDirectory"
    coreCpp="$buildDirectory/core-cpp-v$version"
fi

echo "== libunicode"
# The tag of core-cpp's own row, so that the pin stays core-cpp's.
unicodeTag="$(sed -n '/GITHUB_REPOSITORY contour-terminal\/libunicode/,/GIT_TAG/s/.*GIT_TAG \(v[0-9.]*\).*/\1/p' \
    "$coreCpp/cmake/CoreCppDependencies.cmake")"
[ -n "$unicodeTag" ] || { echo "system-core-cpp: core-cpp pins no libunicode tag" >&2; exit 1; }
if [ ! -d "$buildDirectory/libunicode-$unicodeTag" ]; then
    git clone --quiet --depth 1 --branch "$unicodeTag" https://github.com/contour-terminal/libunicode \
        "$buildDirectory/libunicode-$unicodeTag"
fi
unicodeData() {
    python3 -I "$source/scripts/fetch-tools.py" --tool "$1" \
        ${ISOLINE_UNICODE_DATA_CACHE:+--cache "$ISOLINE_UNICODE_DATA_CACHE"}
}
mkdir -p "$buildDirectory/idna"
cp "$(unicodeData unicode-idna-mapping)" "$(unicodeData unicode-idna-test)" "$buildDirectory/idna/"
# Marked for the architecture's control-flow protection, as distributions compile everything: a shared library that
# links one unmarked object is unmarked itself, and Isoline's C API marks its own (install-control-flow-marked).
case "$(uname -m)" in
    x86_64) marking=-fcf-protection=full ;;
    aarch64) marking=-mbranch-protection=standard ;;
    *) marking= ;;
esac
common=(-G Ninja "-DCMAKE_CXX_FLAGS=$marking" -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON "-DCMAKE_PREFIX_PATH=$prefix")
cmake --fresh -S "$buildDirectory/libunicode-$unicodeTag" -B "$buildDirectory/libunicode" "${common[@]}" \
      -DLIBUNICODE_TESTING=OFF -DLIBUNICODE_BENCHMARK=OFF -DLIBUNICODE_TOOLS=OFF -DLIBUNICODE_EXAMPLES=OFF \
      -DBUILD_SHARED_LIBS=OFF "-DLIBUNICODE_UCD_DIR=$(dirname "$(unicodeData unicode-ucd)")" \
      "-DLIBUNICODE_IDNA_DIR=$buildDirectory/idna"
cmake --build "$buildDirectory/libunicode" --parallel "$jobs"
cmake --install "$buildDirectory/libunicode" --prefix "$prefix"

echo "== core-cpp"
cmake --fresh -S "$coreCpp" -B "$buildDirectory/core-cpp" "${common[@]}" -DCORE_CPP_TESTING=OFF -DCORE_CPP_CATCH2_MAIN=OFF \
      -DCORE_CPP_BUILD_EXAMPLES=OFF -DCORE_CPP_FETCH_DEPS=OFF -DCORE_CPP_WITH_TUI=OFF -DCORE_CPP_WITH_TEXT=ON \
      -DCORE_CPP_WITH_SYSTEMD=OFF
cmake --build "$buildDirectory/core-cpp" --parallel "$jobs"
cmake --install "$buildDirectory/core-cpp" --prefix "$prefix" --component core-cpp

echo "== Isoline, without a network"
tree="$buildDirectory/isoline"
offline cmake --fresh -S "$source" -B "$tree" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$prefix" \
      -DISOLINE_CORE_CPP=system -DISOLINE_WERROR=ON | tee "$buildDirectory/configure.log"
grep -q '^-- \[isoline\] core-cpp: installed ' "$buildDirectory/configure.log" \
    || { echo "system-core-cpp: Isoline did not take the installed core-cpp" >&2; exit 1; }
# The libraries the package installs, the cache's tests and everything of the C API's.
cmake --build "$tree" --parallel "$jobs" --target isoline_identity isoline_core isoline_text isoline_cache \
      isoline_dwarf isoline_json isoline_symbols isoline_dap isoline_cache_test src/isoline/c/all tests/c/all
# The prefix's shared libraries (libunicode's) are found as a distribution's are, in a directory the linker and the
# loader search by themselves: a consumer of the C API's shared library names only that one.
export LD_LIBRARY_PATH="$prefix/lib64:$prefix/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
# Both runs, whatever the first finds.
status=0
ctest --test-dir "$tree" --output-on-failure --no-tests=error --parallel "$jobs" -L '^(c-api|install)$' || status=1
ctest --test-dir "$tree" --output-on-failure --no-tests=error --parallel "$jobs" \
      -R '^(isoline_cache_test.*|c-install-layout|c-pic-twins|build-identity-(complete|configured))$' || status=1
exit "$status"
