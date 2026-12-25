# Contour's clock extension as a component

Contour's migration path (plan P11 Task 22): one of the status-line extensions Contour bundles, built exactly as
Contour builds it, turned into a component, and hosted on Isoline as Contour's extension host (P9) would host it.
The host side is `ContourClock_test.cpp`; the WASI 0.2 the component imports is bound by a test double,
`Wasi02Subset`, because Isoline ships no WASI 0.2.

| File | What it is |
|---|---|
| `clock.wasm` | The component: Contour's `extensions/bundled/clock` crate, a `wasm32-wasip1` core module, componentized with the preview-1 reactor adapter. Prebuilt. |
| `build-clock.sh` | Rebuilds `clock.wasm` from Contour's sources; `--check` compares instead. |
| `Wasi02Subset.hpp`, `Wasi02Subset.cpp` | The test double of the WASI 0.2 interfaces `clock.wasm` imports. |
| `wasi-subset.wat` | A component that imports those interfaces and re-exports each, so that the tests call the double as a guest does. |
| `contour-engine-features.txt` | Contour's `EngineFeatures` rows and their states: what the tests configure the engine from, and what `build-clock.sh` holds Contour's table to. |
| `ContourClock_test.cpp` | The tests (`isoline_component_contour_test`). |

## How it is built

The crate is Contour's at commit `54387ba8140a81e62e92a2b1beb9a76b591be04f` (`extension.contour.commit` in
`scripts/tools.lock`), built as Contour's `cmake/ContourCargo.cmake` builds it: `cargo build --release --locked
--target wasm32-wasip1 -p clock` in its `extensions/` workspace, with Contour's `Cargo.lock` (whose `wit-bindgen` crate is
0.63.0, which `extension.contour.wit-bindgen` records) and the Rust `rust.version` pins, 1.101.0 (Contour pins its own,
`scripts/install-rust-wasm.sh` there).
Rust builds a reactor: a core module that exports `_initialize` and imports `wasi_snapshot_preview1`. `wasm-tools
component new --adapt wasi_snapshot_preview1=<adapter>` turns it into a component, the adapter being Wasmtime
52.0.1's `wasi_snapshot_preview1.reactor.wasm`: it implements the preview-1 functions the module imports
(`environ_get`, `environ_sizes_get`, `clock_time_get`, `fd_write`, `proc_exit`) over WASI 0.2, and wit-component keeps
only what those reach.

The build is reproducible: `build-clock.sh` remaps the paths of the machine it runs on (the work directory, the Rust
installation, the cargo home), and cargo hashes the workspace's crates by their paths in it, so a build anywhere
gives the same bytes. No build of Isoline runs it, and no test needs its tools. After a change of a pin, rebuild it
with the tools `scripts/tools.lock` pins, and update the digest below:

```sh
fetch() { python3 -I scripts/fetch-tools.py --tool "$1"; }
WASM_TOOLS="$(fetch wasm-tools)" RUST_INSTALLER="$(fetch rust)" \
RUST_STD_INSTALLER="$(fetch rust-std-wasm32-wasip1)" WASI_ADAPTER="$(fetch wasi-preview1-adapter)" \
    tests/component/contour-clock/build-clock.sh
```

It fetches the Contour sources at the commit from `extension.contour.repository` (or `$CONTOUR_REPOSITORY`, a local
clone, say), checks their `extensions/` and `wit/` trees against the ones the lock records, and checks Contour's
`src/vtextension/wasm/EngineFeatures.hpp` against `contour-engine-features.txt`: a change of Contour's feature table
fails the build until the list (and so the tests' engine) follows it. The crates come from crates.io into a cargo home
of the build's own, so no configuration of the caller's applies; `$CARGO_REGISTRY_CACHE` names a directory to keep
the downloaded crates in. CI runs it with `--check` (the `extension-guests` job, which caches the pinned tools and the
crates by `scripts/tools.lock`).

### Re-pinning

What `clock.wasm` is built from is two trees of Contour's, not a commit: `extensions/` (`extension.contour.tree.extensions`)
and `wit/` (`extension.contour.tree.wit`). Any commit whose two trees are those builds the same bytes, so when the
pinned commit can no longer be fetched (a branch rebased away from it), re-pin `extension.contour.commit` to such a
commit, without rebuilding: `git rev-parse <commit>:extensions <commit>:wit` must print the recorded trees, which
`build-clock.sh` checks too (and `--check` says so when the commit is gone). A commit of other trees is a change of
the extension: rebuild, and update the trees, the digest below and what the tests pin.

### Re-deriving the tests' numbers

A rebuilt `clock.wasm` moves what the tests read of its layout. `ContourClock.fixtureMatchesItsDigest` fails first;
then re-derive, from `wasm-tools print clock.wasm`:

1. `InitializeGuardAddress`: in the main module's `_initialize`, the address of its first `i32.load` (after
   `global.get $__memory_base`, which is 0): wasi-libc's reactor guard, in the `.bss` past the last data segment.
2. `AdapterBytes`: the `i32.const` sizes the adapter's `allocate_stack` and `State::new` pass to `cabi_realloc`
   (65,536 each).
3. `CanonicalTabBytes` and `RustTabBytes`: the canonical ABI's size of `tab` (a string and a bool, 12) and Rust's
   `Tab` on wasm32 (a `String` and a `bool`, 16), which the stderr case's message (`memory allocation of 16 × n bytes
   failed`) reads. The tab count and the grow allowance are derived from these, the guard and the memory's size, and
   have a twofold margin.
4. `PinnedImports` and `Wasi02Subset`'s rows: `wasm-tools component wit clock.wasm`.

| File | Built by | SHA-256 |
|---|---|---|
| `clock.wasm` | Rust 1.101.0, `wasm-tools component new` 1.264.0, Wasmtime 52.0.1's reactor adapter | `1648922e4dab3b640bfeb5fca923544730bc6e8d749ad3c32d010223ec6cecac` |

## What the component is

- **Four core modules:** the crate's, the adapter, and wit-component's shim and fixup modules.
- **One memory.** The adapter imports the main module's memory instead of defining one, so the component fits
  Contour's provision of one memory per extension (A9: `ContourClock.embedderMemory`). At its first preview-1 call
  that needs it (here `fd_write`) the adapter allocates a 64 KiB stack and its 64 KiB state through the main module's
  `cabi_realloc`.
- **`_initialize` runs once, at instantiation.** wit-component makes the reactor's `_initialize` the start function of
  its fixup module, the last core instance the component makes, so instantiating the component runs it before any
  export can be called; no export reaches it. wasi-libc's guard word (at 1,054,608 in the main module's memory) is set
  by it and traps a second run (`ContourClock.initializeRunsOnce`).
- **The features it needs** of Contour's `EngineFeatures` On rows: reference-types (and so bulk-memory, which it is
  built on) and sign-extension. It loads without saturating-float-to-int, multi-value or extended-const, and needs
  none of the component model's gates. Contour's own `component-model` row is Off while it runs core modules;
  hosting components turns it On for its Wasmtime engine (P9).
- **More than Contour's stores allow.** Contour's Wasmtime store allows one instance, one memory and one table
  (`WasmtimeInstance.cpp`'s `wasmtime_store_limiter`). The component makes four core instances (shim, main module,
  adapter, fixup) and two tables (the shim's and the main module's), so those caps refuse it; under all three the
  second table is the first refusal (`ContourClock.contourStoreCaps`). P9 raises them for a component's store.
- **Its stderr.** Rust writes nothing to a standard stream in normal operation. An allocation of its own that fails
  is reported on stderr (`fd_write`, which the adapter writes to `wasi:cli/stderr`'s stream), and the guest aborts. An
  allocation of wit-bindgen's `cabi_realloc` that fails (the canonical ABI's, for an argument or a result) is a bare
  `unreachable` in a release build and writes nothing.

## P9's to-do: the WASI 0.2 Contour's extension host binds

`clock.wasm` imports these eleven interfaces of WASI 0.2.12, besides the world's
`terminal-extensions:statusline/types@0.1.0` and `/host@0.1.0` (whose `request-frame` and `state` it calls). Contour's
extension host binds them in its own `Linker`, as it keeps its preview-1 shim today; `Wasi02Subset` is the test-double
version of the same rows, and `ContourClock.importsAreTheAdapterSubset` pins the list.

| Interface | What the adapter imports of it |
|---|---|
| `wasi:cli/environment` | `get-environment` |
| `wasi:cli/exit` | `exit` |
| `wasi:io/error` | the resource `error` |
| `wasi:io/streams` | the resources `output-stream` and `input-stream`; `output-stream`'s `check-write`, `write`, `blocking-write-and-flush`, `blocking-flush` |
| `wasi:cli/stdin`, `wasi:cli/stdout`, `wasi:cli/stderr` | `get-stdin`, `get-stdout`, `get-stderr` |
| `wasi:clocks/monotonic-clock`, `wasi:clocks/wall-clock` | `now` each |
| `wasi:filesystem/types` | the resource `descriptor`; its `write-via-stream`, `append-via-stream`, `get-type`, `stat`; `filesystem-error-code` |
| `wasi:filesystem/preopens` | `get-directories` |

The double: output streams capture what is written to them, stdout and stderr apart; both clocks read a fake clock
the test advances; `get-environment` answers what it is given; `exit` never returns to the guest: its host function
fails with the double's `Exited`, which ends the guest's call as a trap would and locks the store down; `write` takes
no more than the last `check-write` permitted, and `blocking-write-and-flush` no more than 4,096 bytes, as
`wasi:io/streams` documents, a write past either failing the same way; no directory is preopened, and every
descriptor method answers `bad-descriptor`. The adapter imports no random source.
