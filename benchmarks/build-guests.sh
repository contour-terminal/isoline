#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Builds the benchmark guests into benchmarks/guests/*.wasm and pins them in benchmarks/guests.lock, which
# scripts/benchmark.py checks before it times one, and isoline_benchmark_test before it runs one. Maintainer
# tooling: the guests are committed, so neither a build nor a test runs this; CI's "The benchmark guests
# match their sources" job runs it with --check.
#
# Every guest imports nothing and exports run(i32) -> i64 (benchmarks/shim/benchmark.h). They are built five
# ways, with the pinned wasi-sdk (its clang's version is checked) and the pinned wasm-tools:
#
# - The C kernels (sources/*.c): one kernel and the shim (benchmarks/shim/), compiled freestanding for wasm32
#   and linked without libc. The feature list is pinned, and so is what it must stay within: every guest but
#   the SIMD one validates under the features of Contour's WAMR build (benchmarks/wamr/ContourOptions.cmake),
#   which BenchmarkGuests.validateUnderContoursWamrFeatures checks again on Isoline's validator.
# - P5b's kernels (sources/{simd,exceptions,tailcall,references,wide}/*.wat, docs/design/
#   p5b-compiler-language-completion.md D20, D28, D29) and P20's GC kernels (sources/gc/*.wat, D14):
#   WebAssembly text, assembled by wasm-tools. Each names the features it uses beyond the base list on a
#   line `;; build-guests: features = <list>`. Isoline's text format (`isoline compile`) assembles the GC
#   kernels to the same bytes.
# - The C++ kernels (sources/exceptions/*.cpp): exnref C++ (-fwasm-exceptions, legacy exceptions off),
#   linked with wasi-sdk's exception-enabled libc++abi and libunwind, libc.a's allocator, and
#   shim/cxx-runtime.c in place of the libc members that would import from WASI.
# - The Sightglass SIMD guests (sources/sightglass/): Sightglass's blake3-simd and intgemm-simd, their
#   third-party libraries fetched at the commits scripts/tools.lock pins and patched as Sightglass patches them.
# - The QuickJS guests (js-*.wasm), which take libc.a's members and the features they bring
#   (tests/guests/quickjs/build-guest.sh).
#
# Each guest built from a kernel in sources/ is frozen: the lock records the kernel's path and SHA-256, and
# isoline_benchmark_test checks them, so that an edited kernel cannot go unnoticed. Tuning never edits a
# frozen kernel (P5b D20); a new kernel is a new guest.
#
# Usage: benchmarks/build-guests.sh [--check] [<wasi-sdk directory>]
#        (default: $WASI_SDK_PATH, else ~/usr/opt/wasi-sdk-35.0-x86_64-linux)
#        --check builds every guest and compares it, and the lock, with the committed ones byte for byte,
#        writing nothing: it fails where a committed guest is not what its sources build.
#        The wasm-tools used is $WASM_TOOLS, else the pinned one scripts/fetch-tools.py fetches.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "${here}/.." && pwd)"
check=""
if [[ "${1:-}" == "--check" ]]; then
    check="yes"
    shift
fi
wasiSdk="${1:-${WASI_SDK_PATH:-${HOME}/usr/opt/wasi-sdk-35.0-x86_64-linux}}"
clang="${wasiSdk}/bin/clang"
# The wasi-sdk release the guests are pinned to; another one is refused, as it would change the guests.
pinnedClang="clang version 23.1.6-wasi-sdk"

if [[ ! -x "${clang}" ]]; then
    echo "error: no clang at ${clang}; pass the wasi-sdk directory" >&2
    exit 2
fi
clangVersion="$("${clang}" --version | head -n 1)"
if [[ "${clangVersion}" != "${pinnedClang}"* ]]; then
    echo "error: ${clang} is '${clangVersion}', not the pinned '${pinnedClang}'" >&2
    exit 2
fi
wasmTools="${WASM_TOOLS:-$(python3 -I "${root}/scripts/fetch-tools.py" --tool wasm-tools)}"

# The pinned feature list: the MVP plus what Contour's WAMR is built with and every engine accepts.
# Multi-value, reference types and the rest of clang's default CPU are off, so that a newer clang does
# not quietly start using them. The SIMD guest adds simd128 alone.
features=(-mcpu=mvp -mmutable-globals -msign-ext -mnontrapping-fptoint -mbulk-memory)
simdFeatures=(-msimd128)
# What wasm-tools validates each guest under: the same list, by its names.
validateFeatures="mvp,mutable-global,sign-extension,saturating-float-to-int,bulk-memory"
validateSimdFeatures="${validateFeatures},simd"

common=(--target=wasm32-unknown-unknown -O2 -std=c17 -nostdlib -nostdlibinc -I "${here}/shim")
# -nostdlibinc: the kernels take clang's own freestanding headers (stdint.h, stddef.h, limits.h); wasi-sdk 35's
# sysroot headers need a WASI target. The kernels keep the compiler's builtins (a struct copy may become memory.copy); the shim is
# freestanding, so that its own mem functions are not compiled into calls of themselves. --no-wasm-opt:
# clang's link otherwise runs whatever wasm-opt is on the PATH over its output, which no pin covers (a
# binaryen on the PATH changes every guest).
link=(--no-wasm-opt -Wl,--no-entry -Wl,--export=run -Wl,-z,stack-size=65536 -Wl,--strip-debug)
# compiler-rt's builtins, for what wasm32 has no instruction for (ed25519's 128-bit multiply): wasi-sdk
# ships them for its WASI targets only, and they are plain computation, which no WASI import enters.
# The validation below holds them to the feature list too.
builtins="$("${clang}" --target=wasm32-unknown-wasip1 --print-libgcc-file-name)"

# P5b's kernel directories, each a feature area of D20, and P20's GC kernels (D14).
watDirectories=(simd exceptions tailcall references wide gc)

# The C++ kernels: exnref only (no legacy try/catch: wasm-tools validates without legacy-exceptions). The
# exception-enabled libc++abi and libunwind are prebuilt for clang's default CPU, as libc.a is, so the list
# adds what that CPU brings and the libraries use: multi-value and reference types (call_indirect's
# reference-types encoding, as for the QuickJS guests).
cxxFeatures=(-mcpu=mvp -mmutable-globals -msign-ext -mnontrapping-fptoint -mbulk-memory -mmultivalue
             -mreference-types -mexception-handling)
validateCxxFeatures="${validateFeatures},multi-value,reference-types,exceptions"
sysroot="${wasiSdk}/share/wasi-sysroot/lib/wasm32-wasip1"
cxx=("${wasiSdk}/bin/clang++" --target=wasm32-wasip1 -O2 -std=c++23 -fwasm-exceptions "${cxxFeatures[@]}"
     -I "${here}/shim")
cxxRuntime=("${clang}" --target=wasm32-wasip1 -O2 -std=c17 -ffreestanding "${cxxFeatures[@]}")
cxxLink=(-nostdlib "${link[@]}" -L "${sysroot}/eh" -lc++abi -lunwind "${sysroot}/libc.a")

scratch="$(mktemp -d)"
trap 'rm -rf "${scratch}"' EXIT
built="${scratch}/guests"
mkdir "${built}"
lock="${scratch}/guests.lock"

{
    echo "# The benchmark guests, as benchmarks/build-guests.sh built them: <guest>.wasm = <SHA-256>, and"
    echo "# <guest>.wasm.features = the wasm-tools feature list it was built and validated with."
    echo "# scripts/benchmark.py refuses a guest whose bytes differ. Rebuild with build-guests.sh."
    echo "# A guest built from a kernel of benchmarks/sources is frozen: <guest>.wasm.source names the kernel"
    echo "# and <guest>.wasm.source-sha256 pins it, which isoline_benchmark_test checks."
    echo "# compiler = ${clangVersion}"
    echo "# features = ${features[*]} (simd: ${simdFeatures[*]})"
} >"${lock}"

# Validates the built guest $1 under the features $2, checks that it imports nothing, and pins it with
# its features and, where it has one, its kernel $3.
pin() {
    local guest="$1" guestFeatures="$2" kernel="${3:-}"
    local name
    name="$(basename "${guest}")"
    "${wasmTools}" validate --features "${guestFeatures}" "${guest}"
    if "${wasmTools}" print "${guest}" | grep -q '(import '; then
        echo "error: ${name} imports something; a guest imports nothing" >&2
        exit 1
    fi
    echo "${name} = $(sha256sum "${guest}" | cut -d ' ' -f 1)" >>"${lock}"
    echo "${name}.features = ${guestFeatures}" >>"${lock}"
    if [[ -n "${kernel}" ]]; then
        echo "${name}.source = ${kernel#"${here}/"}" >>"${lock}"
        echo "${name}.source-sha256 = $(sha256sum "${kernel}" | cut -d ' ' -f 1)" >>"${lock}"
    fi
}

for source in "${here}"/sources/*.c; do
    name="$(basename "${source}" .c)"
    if [[ "${name}" == *simd* ]]; then
        guestFeatures=("${features[@]}" "${simdFeatures[@]}")
        guestValidate="${validateSimdFeatures}"
    else
        guestFeatures=("${features[@]}")
        guestValidate="${validateFeatures}"
    fi
    "${clang}" "${common[@]}" "${guestFeatures[@]}" -ffreestanding -c "${here}/shim/benchmark.c" \
        -o "${scratch}/${name}-shim.o"
    "${clang}" "${common[@]}" "${guestFeatures[@]}" -c "${source}" -o "${scratch}/${name}.o"
    "${clang}" "${common[@]}" "${guestFeatures[@]}" "${link[@]}" "${scratch}/${name}.o" \
        "${scratch}/${name}-shim.o" "${builtins}" -o "${built}/${name}.wasm"
    pin "${built}/${name}.wasm" "${guestValidate}" "${source}"
done

for directory in "${watDirectories[@]}"; do
    for source in "${here}/sources/${directory}"/*.wat; do
        name="$(basename "${source}" .wat)"
        extra="$(sed -n 's/^;; build-guests: features = \(.*\)$/\1/p' "${source}")"
        if [[ -z "${extra}" ]]; then
            echo "error: ${source} has no ';; build-guests: features = <list>' line" >&2
            exit 1
        fi
        "${wasmTools}" parse "${source}" -o "${built}/${name}.wasm"
        pin "${built}/${name}.wasm" "${validateFeatures},${extra}" "${source}"
    done
done

"${cxxRuntime[@]}" -c "${here}/shim/cxx-runtime.c" -o "${scratch}/cxx-runtime.o"
for source in "${here}"/sources/exceptions/*.cpp; do
    name="$(basename "${source}" .cpp)"
    "${cxx[@]}" -mllvm -wasm-use-legacy-eh=false -Wall -Wextra -Werror -c "${source}" -o "${scratch}/${name}.o"
    "${cxx[@]}" "${scratch}/${name}.o" "${scratch}/cxx-runtime.o" "${cxxLink[@]}" -o "${built}/${name}.wasm"
    pin "${built}/${name}.wasm" "${validateCxxFeatures}" "${source}"
done

# The Sightglass SIMD guests (sources/sightglass/): Sightglass's blake3-simd and intgemm-simd, x86 SSE code
# whose intrinsics Sightglass's wasm_sse_compat.h lowers to Wasm SIMD, each third-party library fetched at the
# commit scripts/tools.lock pins and patched as Sightglass patches it, built with the SIMD guests' features.
sightglass="${here}/sources/sightglass"
sightglassFeatures=("${features[@]}" "${simdFeatures[@]}")

# The value of the scripts/tools.lock row $1.
lockRow() {
    local row
    row="$(grep -E "^$1 = " "${root}/scripts/tools.lock" | head -n 1)"
    if [[ -z "${row}" ]]; then
        echo "error: scripts/tools.lock has no $1 row" >&2
        exit 2
    fi
    echo "${row#* = }"
}

# Fetches the source archive of the scripts/tools.lock rows $1.* into $2/src, checked against its SHA-256 and
# patched with $3; and writes the x86 intrinsic headers $5... into $2/include, each including the
# wasm_sse_compat.h $4 beside them, as Sightglass's Dockerfiles substitute them.
fetchSightglassSource() {
    local name="$1" directory="$2" patch="$3" compat="$4"
    shift 4
    local url actual pinned
    url="$(lockRow "${name}.source.url" | sed "s/{commit}/$(lockRow "${name}.commit")/")"
    pinned="$(lockRow "${name}.source.sha256")"
    mkdir -p "${directory}/src" "${directory}/include"
    curl --fail --silent --show-error --location --output "${directory}/source.tar.gz" "${url}"
    actual="$(sha256sum "${directory}/source.tar.gz" | cut -d ' ' -f 1)"
    if [[ "${actual}" != "${pinned}" ]]; then
        echo "error: ${url} has SHA-256 ${actual}, not the pinned ${pinned}" >&2
        exit 1
    fi
    tar -xzf "${directory}/source.tar.gz" -C "${directory}/src" --strip-components=1
    patch --quiet --directory="${directory}/src" -p1 <"${patch}"
    cp "${compat}" "${directory}/include/"
    for header in "$@"; do
        echo '#include "wasm_sse_compat.h"' >"${directory}/include/${header}.h"
    done
}

# sightglass-blake3-simd: BLAKE3's C implementation, its SSE2 kernels only (Sightglass's -DBLAKE3_NO_*), and
# the driver, linked against the shim.
blake3="${scratch}/blake3"
fetchSightglassSource blake3 "${blake3}" "${sightglass}/blake3-simd/blake3-wasm-sse2.patch" \
    "${sightglass}/blake3-simd/wasm_sse_compat.h" immintrin emmintrin tmmintrin xmmintrin
blake3Flags=(--target=wasm32-wasip1 -O2 -std=c17 "${sightglassFeatures[@]}" -DNDEBUG -DBLAKE3_NO_SSE41
             -DBLAKE3_NO_AVX2 -DBLAKE3_NO_AVX512 -I "${blake3}/include" -I "${blake3}/src/c" -I "${here}/shim")
blake3Objects=()
for unit in blake3 blake3_dispatch blake3_portable blake3_sse2; do
    # Third-party code built as it ships: its warnings are not this repository's (-w).
    "${clang}" "${blake3Flags[@]}" -w -c "${blake3}/src/c/${unit}.c" -o "${blake3}/${unit}.o"
    blake3Objects+=("${blake3}/${unit}.o")
done
"${clang}" "${blake3Flags[@]}" -Wall -Wextra -Werror -c "${sightglass}/blake3-simd.c" -o "${blake3}/driver.o"
"${clang}" "${common[@]}" "${sightglassFeatures[@]}" -ffreestanding -c "${here}/shim/benchmark.c" \
    -o "${blake3}/shim.o"
"${clang}" "${common[@]}" "${sightglassFeatures[@]}" "${link[@]}" "${blake3}/driver.o" "${blake3Objects[@]}" \
    "${blake3}/shim.o" "${builtins}" -o "${built}/sightglass-blake3-simd.wasm"
pin "${built}/sightglass-blake3-simd.wasm" "${validateSimdFeatures}" "${sightglass}/blake3-simd.c"

# sightglass-intgemm-simd: intgemm's library and the driver, C++ without exceptions, linked with libc.a's
# allocator (intgemm's AlignedVector frees) and shim/cxx-runtime.c in place of what would import from WASI.
intgemm="${scratch}/intgemm"
fetchSightglassSource intgemm "${intgemm}" "${sightglass}/intgemm-simd/patch-intgemm.diff" \
    "${sightglass}/intgemm-simd/wasm_sse_compat.h" emmintrin tmmintrin xmmintrin smmintrin pmmintrin nmmintrin immintrin
# The intgemm_config.h its CMake writes where the compiler has no AVX2 or AVX-512 target, as wasi-sdk's has not.
mkdir -p "${intgemm}/config/intgemm"
sed 's/^#cmakedefine .*$//' "${intgemm}/src/intgemm/intgemm_config.h.in" >"${intgemm}/config/intgemm/intgemm_config.h"
intgemmFlags=(--target=wasm32-wasip1 -O2 "${sightglassFeatures[@]}" -fno-exceptions -DNDEBUG -DWASM
              -I "${intgemm}/include" -I "${intgemm}/config" -I "${intgemm}/src")
"${wasiSdk}/bin/clang++" "${intgemmFlags[@]}" -std=c++17 -w -c "${intgemm}/src/intgemm/intgemm.cc" \
    -o "${intgemm}/intgemm.o"
"${wasiSdk}/bin/clang++" "${intgemmFlags[@]}" -std=c++17 -Wall -Wextra -Werror -c "${sightglass}/intgemm-simd.cpp" \
    -o "${intgemm}/driver.o"
"${clang}" "${intgemmFlags[@]}" -std=c17 -ffreestanding -c "${here}/shim/cxx-runtime.c" -o "${intgemm}/runtime.o"
"${wasiSdk}/bin/clang++" "${intgemmFlags[@]}" -nostdlib "${link[@]}" "${intgemm}/driver.o" "${intgemm}/intgemm.o" \
    "${intgemm}/runtime.o" "${sysroot}/libc.a" -o "${built}/sightglass-intgemm-simd.wasm"
pin "${built}/sightglass-intgemm-simd.wasm" "${validateSimdFeatures}" "${sightglass}/intgemm-simd.cpp"

# The QuickJS guests (js-*.wasm): QuickJS-ng and one benchmark script each, built by the conformance guest's
# script (tests/guests/quickjs/build-guest.sh), which validates them and checks that they import nothing.
mkdir "${scratch}/quickjs"
"${root}/tests/guests/quickjs/build-guest.sh" --benchmarks "${scratch}/quickjs" "${wasiSdk}"
for guest in "${scratch}"/quickjs/js-*.wasm; do
    name="$(basename "${guest}")"
    install -m 644 "${guest}" "${built}/${name}"
    echo "${name} = $(sha256sum "${built}/${name}" | cut -d ' ' -f 1)" >>"${lock}"
    echo "${name}.features = $(cat "${scratch}/quickjs/features.txt")" >>"${lock}"
done

if [[ -n "${check}" ]]; then
    # Every guest built and every guest committed, each compared byte for byte, and the lock.
    status=0
    for name in $( (cd "${built}" && ls -- *.wasm) && (cd "${here}/guests" && ls -- *.wasm) | sort -u); do
        if ! cmp -s "${built}/${name}" "${here}/guests/${name}"; then
            echo "error: benchmarks/guests/${name} is not what its sources build" >&2
            status=1
        fi
    done
    if ! diff -u "${here}/guests.lock" "${lock}" >&2; then
        echo "error: benchmarks/guests.lock is not what build-guests.sh writes" >&2
        status=1
    fi
    if [[ "${status}" -ne 0 ]]; then
        echo "rebuild them with benchmarks/build-guests.sh and commit the result" >&2
        exit "${status}"
    fi
    echo "the $(ls "${built}"/*.wasm | wc -l) guests and their lock match their sources"
    exit 0
fi
install -m 644 "${built}"/*.wasm "${here}/guests/"
cp "${lock}" "${here}/guests.lock"
echo "built $(ls "${here}"/guests/*.wasm | wc -l) guests; pinned in ${here}/guests.lock"
