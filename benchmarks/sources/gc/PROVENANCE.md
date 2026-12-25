# Provenance of the GC benchmark guests

Two kinds of guest measure garbage collection.

**The kernels** (`gc-*.wat`) are written by hand for Isoline, under Apache-2.0. They reproduce no other
program, are built by Isoline's own text format, and are frozen by their SHA-256 in `benchmarks/guests.lock`
once they land. A kernel changes only by a new row with a new name. They are the blocking rows.

**The toolchain guests** are programs in a GC language, built by that language's compiler. They run
against Wasmtime's checksum as conformance rows, and their timings are published as information. The
programs are Isoline's too, under Apache-2.0. Their compilers are pinned in `scripts/tools.lock`
(`kotlin.*`, `dart.*`) and fetched only by the guest build, never by a build of Isoline.

A guest may import only what a test-only host shim can provide. One that needs JavaScript (a JS host, JS
string builtins) can never be a row, and neither can one that needs a proposal Isoline excludes (custom
descriptors, stack switching).

| toolchain | pin | target | imports of a kernel | runs on Wasmtime 50.0.3 | status |
|---|---|---|---|---|---|
| Kotlin/Wasm | 2.5.0 | `kotlinc-wasm -Xwasm-target=wasm-wasi` | `wasi_snapshot_preview1`: `fd_write`, `poll_oneoff`, `random_get` | yes with 2.4.21, checksum matched; 2.5.0 not run yet | row |
| dart2wasm | Dart SDK 3.14.5 | `dart compile wasm --standalone` | nine `dart` host functions (print, strings as `externref`, stack traces); experimental, may change between SDK releases | needs the shim, not yet run | row, once the shim runs it |
| wasm_of_ocaml | none | `--enable wasi` (WASI 0.1, js_of_ocaml ≥ 6.4.0) | WASI 0.1 only, by its documentation | not built | not verified: it needs an opam-built OCaml toolchain and Binaryen, which is no quick build |
| J2Wasm | none | J2CL's Wasm backend | JavaScript: its JRE implements natives in JavaScript (`jre/java/super-wasm/*.js`), and it has no WASI or standalone mode | not built | not a row: needs JavaScript, is built by Bazel from source only, and exercises custom descriptors |

Both built kernels (Kotlin and Dart, a binary-trees program each) validate with the pinned wasm-tools under
`wasm3`, use `try_table`/`exnref` exceptions, and fail validation without GC or without exceptions. Kotlin's
kernel also uses SIMD. Kotlin's `wasm-wasi` target uses the standard (exnref) exception proposal by default.

The ten kernels landed with P20 Task 18 (`gc-binary-trees`, `gc-linked-list`, `gc-array-sum`, `gc-casts`, `gc-i31`,
`gc-array-copy`, `gc-struct-fields`, `gc-vtable-dispatch`, `gc-packed-strings`, `gc-large-retained-heap`); each
returns Wasmtime 50.0.3's checksum on Isoline's reference interpreter and on the `wamr-gc` build. The toolchain
guests are not in `benchmarks/guests` yet: every guest there imports nothing, while each toolchain's kernel
imports what a test-only shim has to provide, which the guest runners do not have.
