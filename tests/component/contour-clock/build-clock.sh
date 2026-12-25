#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Rebuilds clock.wasm (plan P11 Task 22): Contour's bundled clock extension (extensions/bundled/clock) at the commit
# scripts/tools.lock records, built as Contour builds it (cargo, release, wasm32-wasip1, Contour's Cargo.lock), then
# componentized with the preview-1 reactor adapter by `wasm-tools component new --adapt`.
#
# No build of Isoline runs it: clock.wasm is committed, with its SHA-256 in README.md, so that the tests need none of
# these tools. The tools are the versions scripts/tools.lock pins, each given by its path (scripts/fetch-tools.py
# fetches every one): $WASM_TOOLS, the installers $RUST_INSTALLER and $RUST_STD_INSTALLER (each archive's install.sh),
# and the adapter module $WASI_ADAPTER. The Contour sources are fetched from the lock's repository, or from
# $CONTOUR_REPOSITORY (a local clone, say), and checked against the trees the lock records; the crates come from
# crates.io, into a cargo home of the build's own whose registry may be the caller's cache ($CARGO_REGISTRY_CACHE).
#
# The build is reproducible: every path of this machine it would embed (the work directory, the Rust installation,
# the cargo home) is remapped to a fixed one, and cargo hashes the workspace's crates by their paths in it.
#
# Usage: build-clock.sh [--check]
#   --check  rebuilds into a temporary directory and compares with the committed clock.wasm instead.

set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
scripts="${here}/../../../scripts"
lock="${scripts}/tools.lock"

pinned() {
    sed -n "s/^$1 = //p" "${lock}"
}

# The SHA-256 of a file, by whichever of the two common tools the host has.
digest() {
    if command -v sha256sum > /dev/null; then
        sha256sum "$1" | cut -d ' ' -f 1
    else
        shasum -a 256 "$1" | cut -d ' ' -f 1
    fi
}

fail() {
    echo "build-clock.sh: $*" >&2
    exit 1
}

check=0
if [[ "${1:-}" == "--check" ]]; then
    check=1
fi

wasm_tools="${WASM_TOOLS:-wasm-tools}"
rust_installer="${RUST_INSTALLER:?set RUST_INSTALLER to the install.sh of the Rust $(pinned rust.version) archive}"
rust_std_installer="${RUST_STD_INSTALLER:?set RUST_STD_INSTALLER to the install.sh of rust-std-wasm32-wasip1}"
adapter="${WASI_ADAPTER:?set WASI_ADAPTER to the preview-1 reactor adapter (wasi-preview1-adapter)}"
repository="${CONTOUR_REPOSITORY:-$(pinned extension.contour.repository)}"
commit="$(pinned extension.contour.commit)"
extensions_tree="$(pinned extension.contour.tree.extensions)"
wit_tree="$(pinned extension.contour.tree.wit)"
features_header="src/vtextension/wasm/EngineFeatures.hpp"

python3 -I "${scripts}/fetch-tools.py" --check-version "${wasm_tools}" --tool wasm-tools > /dev/null
# The adapter is a module, which names no version: it is the pinned one if it has the pinned digest.
if [[ "$(digest "${adapter}")" != "$(pinned wasi-preview1-adapter.sha256.x86_64-linux)" ]]; then
    fail "${adapter} is not the adapter of Wasmtime $(pinned wasi-preview1-adapter.version) (scripts/tools.lock)"
fi

work="$(mktemp -d)"
trap 'rm -rf "${work}"' EXIT

# The toolchain: the host's rustc, cargo and standard library (which build scripts and wit-bindgen's macros run
# on), and the wasm32-wasip1 standard library beside them.
host_std="$(cd "$(dirname "${rust_installer}")" && ls -d rust-std-*)"
"${rust_installer}" --prefix="${work}/rust" --disable-ldconfig --components="rustc,cargo,${host_std}" > /dev/null
"${rust_std_installer}" --prefix="${work}/rust" --disable-ldconfig > /dev/null
python3 -I "${scripts}/fetch-tools.py" --check-version "${work}/rust/bin/rustc" --tool rust > /dev/null

# The sources: the crate's workspace (extensions/), the WIT it generates its bindings from (wit/), and the feature
# table Contour's engines are configured from, at the commit.
git init -q "${work}/contour"
git -C "${work}/contour" sparse-checkout set --no-cone /extensions/ /wit/ "/${features_header}"
if ! git -C "${work}/contour" fetch -q --depth 1 --filter=blob:none "${repository}" "${commit}"; then
    fail "Contour commit ${commit} cannot be fetched from ${repository} (gone after a force-push?). Any commit whose" \
        "extensions/ tree is ${extensions_tree} and whose wit/ tree is ${wit_tree} builds the same clock.wasm:" \
        "re-pin extension.contour.commit in scripts/tools.lock to one, with no rebuild (README.md, Re-pinning)."
fi
git -C "${work}/contour" -c advice.detachedHead=false checkout -q FETCH_HEAD

# What is built is the trees, not the commit: each must be the one the lock records.
for tree in extensions wit; do
    expected="$(pinned "extension.contour.tree.${tree}")"
    actual="$(git -C "${work}/contour" rev-parse "HEAD:${tree}")"
    if [[ "${actual}" != "${expected}" ]]; then
        fail "Contour ${commit}'s ${tree}/ is tree ${actual}, scripts/tools.lock records ${expected}"
    fi
done

# Contour's EngineFeatures rows must be the ones contour-engine-features.txt lists, which ContourClock_test configures
# its engine from: a change of Contour's table fails here.
python3 -I - "${work}/contour/${features_header}" "${here}/contour-engine-features.txt" <<'PYTHON' ||
import pathlib, re, sys
header = pathlib.Path(sys.argv[1]).read_text(encoding="utf-8")
rows = [f"{name} {state}" for state, name in re.findall(
    r'\{\s*\.feature\s*=\s*EngineFeature::\w+,\s*\.state\s*=\s*FeatureState::(\w+),\s*\.name\s*=\s*"([^"]+)"', header)]
listed = [line for line in pathlib.Path(sys.argv[2]).read_text(encoding="utf-8").splitlines()
          if line and not line.startswith("#")]
if rows != listed:
    for row in sorted(set(rows) ^ set(listed)) or ["(the same rows, in another order)"]:
        print(f"  {row}", file=sys.stderr)
    sys.exit(1)
PYTHON
    fail "Contour's EngineFeatures (${features_header}) differs from contour-engine-features.txt, above"

# The crate's bindings are those of the wit-bindgen release Contour's Cargo.lock names, as the lock records it.
locked="$(sed -n '/^name = "wit-bindgen"$/{n;s/^version = "\(.*\)"$/\1/p;}' "${work}/contour/extensions/Cargo.lock")"
if [[ "${locked}" != "$(pinned extension.contour.wit-bindgen)" ]]; then
    fail "Contour's Cargo.lock has wit-bindgen ${locked}, scripts/tools.lock $(pinned extension.contour.wit-bindgen)"
fi

# A cargo home of its own, so that no configuration of the caller's (config.toml, credentials) reaches the build. Only
# the crates' cache may be shared: $CARGO_REGISTRY_CACHE, a directory of the caller's, becomes its registry.
cargo_home="${work}/cargo-home"
mkdir -p "${cargo_home}"
if [[ -n "${CARGO_REGISTRY_CACHE:-}" ]]; then
    mkdir -p "${CARGO_REGISTRY_CACHE}"
    ln -s "$(cd "${CARGO_REGISTRY_CACHE}" && pwd)" "${cargo_home}/registry"
fi
# CARGO_ENCODED_RUSTFLAGS separates the flags by 0x1f, so that a path with a space stays one flag.
rustflags="$(printf '%s\x1f' \
    "--remap-path-prefix=${work}/contour=/contour" \
    "--remap-path-prefix=${cargo_home}=/cargo" \
    "--remap-path-prefix=${work}/rust=/rust")"
(
    cd "${work}/contour/extensions"
    env -i PATH="${work}/rust/bin:/usr/bin:/bin" HOME="${work}" CARGO_HOME="${cargo_home}" \
        CARGO_TARGET_DIR="${work}/target" CARGO_ENCODED_RUSTFLAGS="${rustflags%$'\x1f'}" \
        cargo build --quiet --release --locked --target wasm32-wasip1 -p clock
)

"${wasm_tools}" component new "${work}/target/wasm32-wasip1/release/clock.wasm" \
    --adapt "wasi_snapshot_preview1=${adapter}" -o "${work}/clock.wasm"
"${wasm_tools}" validate --features component-model "${work}/clock.wasm"

status=0
if [[ ${check} -eq 1 ]]; then
    if ! cmp -s "${work}/clock.wasm" "${here}/clock.wasm"; then
        echo "build-clock.sh: clock.wasm differs from what Contour ${commit} builds" >&2
        status=1
    fi
else
    cp "${work}/clock.wasm" "${here}/clock.wasm"
fi
echo "$(digest "${work}/clock.wasm")  clock.wasm"
exit ${status}
