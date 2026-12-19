#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Builds the QuickJS guests: QuickJS-ng's amalgamation (scripts/tools.lock: quickjs.*) compiled by the pinned
# wasi-sdk's clang into core modules that use no WASI. Maintainer tooling: the guests are committed, so
# neither a build nor a test runs this.
#
#   build-guest.sh [<wasi-sdk directory>]
#       the conformance guest: tests/guests/quickjs/quickjs.wasm, whose one import is env.print, with the
#       scripts of scripts/ and the three benchmarks embedded; pinned in tests/guests/quickjs/guest.lock
#   build-guest.sh --benchmarks <directory> [<wasi-sdk directory>]
#       the benchmark guests js-splay.wasm, js-richards.wasm and js-json.wasm into <directory>, which
#       import nothing (the benchmark guest contract), and features.txt, the feature list they validate under;
#       benchmarks/build-guests.sh calls this and pins them
#
# (default wasi-sdk: $WASI_SDK_PATH, else ~/usr/opt/wasi-sdk-34.0-x86_64-linux)
#
# QuickJS needs malloc, the mem and str functions, libm and snprintf, which are taken from wasi-libc's
# libc.a: a static archive contributes only the members referenced, and src/shim.c shadows every member that
# would import from wasi_snapshot_preview1 (the clock, abort, the stdio sinks and the FILE lock). The import
# section is checked after every link, so no WASI import can slip in: nothing of WASI is supported, the guest
# reuses musl's pure functions.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "${here}/../../.." && pwd)"
benchmarks=""
if [[ "${1:-}" == "--benchmarks" ]]; then
    benchmarks="$(cd "${2:?--benchmarks takes a directory}" && pwd)"
    shift 2
fi
wasiSdk="${1:-${WASI_SDK_PATH:-${HOME}/usr/opt/wasi-sdk-34.0-x86_64-linux}}"
clang="${wasiSdk}/bin/clang"
# The wasi-sdk release the guests are pinned to (as benchmarks/build-guests.sh pins it); another is refused.
pinnedClang="clang version 23.1.0-wasi-sdk"

if [[ ! -x "${clang}" ]]; then
    echo "error: no clang at ${clang}; pass the wasi-sdk directory" >&2
    exit 2
fi
clangVersion="$("${clang}" --version | head -n 1)"
if [[ "${clangVersion}" != "${pinnedClang}"* ]]; then
    echo "error: ${clang} is '${clangVersion}', not the pinned '${pinnedClang}'" >&2
    exit 2
fi
wasmTools="$(python3 -I "${root}/scripts/fetch-tools.py" --tool wasm-tools)"

# A row of scripts/tools.lock.
lockRow() {
    local row
    row="$(grep -E "^$1 = " "${root}/scripts/tools.lock" | head -n 1)"
    if [[ -z "${row}" ]]; then
        echo "error: scripts/tools.lock has no $1 row" >&2
        exit 2
    fi
    echo "${row#* = }"
}

# Downloads $1 to $2 and checks it against the SHA-256 $3.
fetch() {
    curl --fail --silent --show-error --location --output "$2" "$1"
    local actual
    actual="$(sha256sum "$2" | cut -d ' ' -f 1)"
    if [[ "${actual}" != "$3" ]]; then
        echo "error: $1 has SHA-256 ${actual}, not the pinned $3" >&2
        exit 1
    fi
}

# The pinned feature list, the benchmark guests' (benchmarks/build-guests.sh): the MVP plus what Contour's
# WAMR is built with and every engine accepts, so that the benchmark guests run on every runner. libc.a is
# prebuilt for clang's default CPU, whose call_indirect encodes its table index in the reference-types form
# (call-indirect-overlong), so the validation adds reference-types, which Contour's WAMR has on too; the
# rest of what libc.a contributes is held to the list.
features=(-mcpu=mvp -mmutable-globals -msign-ext -mnontrapping-fptoint -mbulk-memory)
validateFeatures="mvp,mutable-global,sign-extension,saturating-float-to-int,bulk-memory,reference-types"
# wasm32-wasip1 for wasi-libc's headers and libc.a only; no entry point, no start files, a 1 MiB stack.
cc=("${clang}" --target=wasm32-wasip1 -O2 -DNDEBUG -fno-exceptions "${features[@]}")
# --no-wasm-opt: clang's link otherwise runs whatever wasm-opt is on the PATH over its output, which no pin
# covers.
link=(--no-wasm-opt -nostartfiles -Wl,--no-entry -Wl,-z,stack-size=1048576 -Wl,--strip-debug)

scratch="$(mktemp -d)"
trap 'rm -rf "${scratch}"' EXIT

quickjsRelease="$(lockRow quickjs.release)"
fetch "$(lockRow quickjs.source.url | sed "s/{release}/${quickjsRelease}/")" "${scratch}/quickjs-amalgam.zip" \
    "$(lockRow quickjs.source.sha256)"
mkdir "${scratch}/quickjs"
unzip -q "${scratch}/quickjs-amalgam.zip" -d "${scratch}/quickjs"
# QuickJS is third-party code built as it ships: its warnings are not this repository's (-w).
"${cc[@]}" -w -c "${scratch}/quickjs/quickjs-amalgam.c" -I "${scratch}/quickjs" -o "${scratch}/quickjs.o"
for unit in runtime shim conformance benchmark; do
    "${cc[@]}" -std=c17 -Wall -Wextra -Werror -c "${here}/src/${unit}.c" -I "${scratch}/quickjs" \
        -o "${scratch}/${unit}.o"
done

# Writes the script table of the scripts $2... into the C file $1: each one NUL-terminated (JS_Eval wants
# it), embedded with C23's #embed, under its file name.
scriptTable() {
    local table="$1"
    shift
    {
        echo '#include "runtime.h"'
        local index=0
        for script in "$@"; do
            echo "static char const s${index}[] = {"
            echo "#embed \"${script}\" suffix(, 0)"
            echo "};"
            index=$((index + 1))
        done
        echo 'struct guest_script const guest_scripts[] = {'
        index=0
        for script in "$@"; do
            echo "    { \"$(basename "${script}")\", s${index}, sizeof s${index} - 1 },"
            index=$((index + 1))
        done
        echo '};'
        echo "int32_t const guest_script_count = ${index};"
    } >"${table}"
}

# Links the guest $1 from the driver object $2 and the script table $3, exporting $4..., and checks it: it
# validates under the pinned features and imports exactly the functions its driver declares ($IMPORTS).
linkGuest() {
    local guest="$1" driver="$2" table="$3"
    shift 3
    "${cc[@]}" -std=c23 -c "${table}" -I "${here}/src" -o "${table%.c}.o"
    "${cc[@]}" "${link[@]}" "${@/#/-Wl,--export=}" "${scratch}/${driver}.o" "${scratch}/runtime.o" \
        "${scratch}/shim.o" "${table%.c}.o" "${scratch}/quickjs.o" -lm -o "${guest}"
    "${wasmTools}" validate --features "${validateFeatures}" "${guest}"
    local imports
    imports="$("${wasmTools}" print "${guest}" | grep -oE '\(import "[^"]*" "[^"]*"' | sed 's/(import //' || true)"
    if [[ "${imports}" != "${IMPORTS}" ]]; then
        echo "error: $(basename "${guest}") imports [${imports}], not [${IMPORTS}]" >&2
        exit 1
    fi
}

# The benchmarks, which both guests run: each Octane benchmark is the prelude, its pinned source and the
# driver; the JSON round trip is one file.
octaneCommit="$(lockRow octane.commit)"
for benchmark in splay richards; do
    url="$(lockRow octane.source.url | sed "s/{commit}/${octaneCommit}/; s/{file}/${benchmark}.js/")"
    fetch "${url}" "${scratch}/${benchmark}-source.js" "$(lockRow "octane.${benchmark}.sha256")"
    # A benchmark's size overrides (benchmarks/<benchmark>-size.js), where it has one, follow its source.
    overrides=()
    [[ -f "${here}/benchmarks/${benchmark}-size.js" ]] && overrides=("${here}/benchmarks/${benchmark}-size.js")
    cat "${here}/benchmarks/octane-prelude.js" "${scratch}/${benchmark}-source.js" "${overrides[@]}" \
        "${here}/benchmarks/octane-driver.js" >"${scratch}/${benchmark}.js"
done
cp "${here}/benchmarks/json.js" "${scratch}/json.js"

if [[ -n "${benchmarks}" ]]; then
    for benchmark in splay richards json; do
        scriptTable "${scratch}/${benchmark}-table.c" "${scratch}/${benchmark}.js"
        IMPORTS="" linkGuest "${scratch}/js-${benchmark}.wasm" benchmark "${scratch}/${benchmark}-table.c" run
        install -m 644 "${scratch}/js-${benchmark}.wasm" "${benchmarks}/js-${benchmark}.wasm"
    done
    # The feature list they were validated with, for the lock rows build-guests.sh writes.
    echo "${validateFeatures}" >"${benchmarks}/features.txt"
    echo "built js-splay.wasm, js-richards.wasm and js-json.wasm into ${benchmarks}"
    exit 0
fi

# The conformance scripts, then the three benchmarks at one iteration each (run() passes ITERATIONS = 1),
# numbered after them.
mkdir "${scratch}/scripts"
cp "${here}"/scripts/*.js "${scratch}/scripts/"
cp "${scratch}/splay.js" "${scratch}/scripts/09-splay.js"
cp "${scratch}/richards.js" "${scratch}/scripts/10-richards.js"
cp "${scratch}/json.js" "${scratch}/scripts/11-json-roundtrip.js"
scriptTable "${scratch}/scripts.c" "${scratch}"/scripts/*.js
IMPORTS='"env" "print"' linkGuest "${scratch}/quickjs.wasm" conformance "${scratch}/scripts.c" \
    run script_count script_name
install -m 644 "${scratch}/quickjs.wasm" "${here}/quickjs.wasm"
{
    echo "# The QuickJS conformance guest, as tests/guests/quickjs/build-guest.sh built it: quickjs.wasm = <SHA-256>,"
    echo "# and quickjs.wasm.features = the wasm-tools feature list it was validated with. The conformance test"
    echo "# refuses a guest whose bytes differ. Rebuild with build-guest.sh."
    echo "# compiler = ${clangVersion}"
    echo "# quickjs = ${quickjsRelease} (scripts/tools.lock)"
    echo "quickjs.wasm = $(sha256sum "${here}/quickjs.wasm" | cut -d ' ' -f 1)"
    echo "quickjs.wasm.features = ${validateFeatures}"
} >"${here}/guest.lock"
echo "built quickjs.wasm ($(stat -c %s "${here}/quickjs.wasm") bytes); pinned in ${here}/guest.lock"
