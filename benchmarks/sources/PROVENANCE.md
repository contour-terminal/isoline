# Provenance of the benchmark guests

Every `shootout-*.c` here is Sightglass's `benchmarks/shootout/src/<kernel>.c` at commit
f0d2040f1b4c521be5b763241f5c3b1146efff97, adapted to `run(iterations)` and the shim. Each kernel's licence
chain, from the Sightglass history:

1. **Written.** Frank Denis added every kernel in Sightglass's initial import (eb97061395, 2019-02-05),
   except seqhash, which he added in 4796febee7 (2019-04-03). The repository was then licensed
   Apache-2.0 or MIT (its `LICENSE-APACHE` and `LICENSE-MIT`).
2. **Relicensed in Sightglass.** Nick Fitzgerald added The Computer Language Benchmarks Game's 3-clause BSD
   licence as `LICENSE.md` beside every shootout kernel (51af9b5bac, 2021-01-28). The directory still carries it
   (36748a7d09 moved it in 2022, 76769a5e92 in 2023 into `benchmarks/shootout/src/LICENSE.md`). That is how
   Sightglass distributes these files, so each one's SPDX header says `BSD-3-Clause`.
3. **Reproduced code.** Where a kernel reproduces a function of libsodium or libhydrogen (Copyright (c)
   2013-2026 Frank Denis, ISC), its header adds `ISC` and names the function. Here, "reproduces" means the
   function's code itself, not code written in the same style.

| guest | first commit | author | licence | reproduces (ISC) |
|---|---|---|---|---|
| shootout-ackermann | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-base64 | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause AND ISC | libsodium's `sodium_bin2base64()`, `sodium_base642bin()` (`sodium/codecs.c`) |
| shootout-ctype | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-ed25519 | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause AND ISC | libsodium's `ge25519_scalarmult()` and the `fe25519` field arithmetic (`crypto_core/ed25519/ref10`) |
| shootout-fib2 | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-gimli | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause AND ISC | libhydrogen's `gimli_core()` (`impl/gimli-core/portable.h`) |
| shootout-heapsort | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-keccak | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-matrix | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-memmove | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-minicsv | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-nestedloop | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-random | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-ratelimit | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-seqhash | 4796febee7, 2019-04-03 | Frank Denis | BSD-3-Clause | – |
| shootout-sieve | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-switch | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-xblabla20 | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause | – |
| shootout-xchacha20 | eb97061395, 2019-02-05 | Frank Denis | BSD-3-Clause AND ISC | libsodium's ChaCha20 and HChaCha20 cores (`crypto_stream/chacha20/ref`, `crypto_core/hchacha20`) |

The micro-kernels (`micro-*.c`) and the shim (`benchmarks/shim/`, `cxx-runtime.c` included) are Isoline's, under
Apache-2.0.

## The P5b guests

The cells of P5b's performance bar (`docs/design/p5b-compiler-language-completion.md` D20, D28, D29) run these.
Each kernel is frozen: `benchmarks/guests.lock` pins its SHA-256, and tuning never edits it.

- **`.wat` kernels** in `simd/`, `exceptions/`, `tailcall/`, `references/` and `wide/`, and the C++ exnref guest
  `exceptions/eh-cxx-expressions.cpp`: written for Isoline, Apache-2.0. They reproduce no third-party code.
- **Sightglass's SIMD guests** in `sightglass/`: `blake3-simd` and `intgemm-simd` at Sightglass commit
  f0d2040f1b4c521be5b763241f5c3b1146efff97. Sightglass is Apache-2.0 WITH LLVM-exception.
  - Taken unchanged from Sightglass's `benchmarks/<benchmark>/`: each `wasm_sse_compat.h` (x86 SSE intrinsics
    over `<wasm_simd128.h>`) and patch (`blake3-wasm-sse2.patch`, `patch-intgemm.diff`).
  - Adapted from Sightglass's `benchmark.c` and `benchmark.cpp`: the drivers `blake3-simd.c` and
    `intgemm-simd.cpp`. They take `run(iterations)` and generate their input, where Sightglass reads a file
    through WASI, prints and times. They keep Sightglass's licence.
  - The libraries are fetched by `build-guests.sh` at the commits `scripts/tools.lock` pins (`blake3.*`,
    `intgemm.*`, Sightglass's own pins), and are not committed.

| part | pin | licence |
|---|---|---|
| BLAKE3's C implementation (`c/blake3.c`, `blake3_dispatch.c`, `blake3_portable.c`, `blake3_sse2.c`) | `blake3.*`, commit 8aa51450 | CC0-1.0 OR Apache-2.0 OR Apache-2.0 WITH LLVM-exception |
| intgemm (`intgemm/intgemm.cc` and its headers) | `intgemm.*`, commit be305351 | MIT |
| wasi-libc `libc.a` members of `sightglass-intgemm-simd` and `eh-cxx-expressions`: `dlmalloc`, `sbrk`, `strlen`, `strcmp` (the C++ guest only), `exit`, `_Exit`, `__wasilibc_real` | wasi-sdk 34 | as for the QuickJS guests, below |
| libc++abi and libunwind (`eh-cxx-expressions`), the exception-enabled builds wasi-sdk 34 ships | wasi-sdk 34 | Apache-2.0 WITH LLVM-exception |

## The QuickJS guests

`js-splay`, `js-richards` and `js-json` have no source here. `tests/guests/quickjs/build-guest.sh --benchmarks`
builds them from pinned third-party code and Isoline's driver (`tests/guests/quickjs/src/`, Apache-2.0),
which also builds the conformance guest `tests/guests/quickjs/quickjs.wasm` from the same parts. They are not
freestanding against the shim: QuickJS needs a real allocator, libm and `snprintf`, which they take from
wasi-sdk's `libc.a`.

| part | pin | licence |
|---|---|---|
| QuickJS-ng 0.18.0, `quickjs-amalgam.zip` | `scripts/tools.lock` `quickjs.*` (SHA-256 of the release asset) | MIT; its Unicode tables Unicode-3.0 |
| Octane Richards, `richards.js` | `scripts/tools.lock` `octane.*` (commit 570ad1cc, SHA-256 of the file) | BSD-3-Clause (the V8 project authors, its file header) |
| Octane Splay, `splay.js` | the same | BSD-3-Clause (the V8 project authors, its file header) |
| `json.js`, the Octane prelude and driver, `splay-size.js` (Splay at 2000 nodes, not 8000) | `tests/guests/quickjs/benchmarks/` | Apache-2.0 (Isoline's) |
| wasi-libc `libc.a` members | wasi-sdk 34 (`clang 23.1.0-wasi-sdk`, checked by its version string) | see below |

`js-splay` runs a modified Splay, as BSD-3-Clause permits: `splay.js` itself is taken unchanged, and
`splay-size.js`, evaluated after it, sets `kSplayTreeSize` to 2,000 nodes instead of Octane's 8,000. At the
full size the tree's setup alone takes the interpreter minutes per engine under AddressSanitizer, which the
test suites run under; a quarter of the tree keeps the benchmark's allocation and collection pattern, and
Splay checks the tree's size against the same value. Its timings are therefore not Octane Splay scores.

The `libc.a` members linked (wasm-ld's `--why-extract`, the same for all four guests), by licence:

- **musl, MIT** (Copyright (c) 2005-2020 Rich Felker, et al.): `exit`, `_Exit`, `__stdio_exit`, `stdout`,
  `printf`, `fprintf`, `snprintf`, `vfprintf`, `vsnprintf`, `fputc`, `fputs`, `fwrite`, `__overflow`,
  `__uflow`, `__toread`, `__towrite`, `ofl`, `floatscan`, `shgetc`, `strtod`, `wcrtomb`, `wctomb`, `memchr`,
  `memcmp`, `memrchr`, `strchr`, `strchrnul`, `strcmp`, `strlen`, `strnlen`, `strrchr`, `strstr`, `strerror`,
  `__lctrans`, `localtime_r`, `__secs_to_tm`, `__tz`, `lrint`, `round`, `scalbn`, `frexp`, `fmod`, and the
  `__math_divzero`, `__math_invalid`, `__math_oflow`, `__math_uflow`, `__math_xflow` helpers.
- **musl's libm from FreeBSD msun**, under Sun Microsystems' notice (`NOTICE`): `acos`, `acosh`, `asin`,
  `asinh`, `atan`, `atan2`, `atanh`, `cbrt`, `cos`, `__cos`, `cosh`, `__expo2`, `expm1`, `hypot`, `log10`,
  `log1p`, `__rem_pio2`, `__rem_pio2_large`, `sin`, `__sin`, `sinh`, `tan`, `__tan`, `tanh`.
- **Arm optimized-routines, MIT** (Copyright (c) 2018-2019, Arm Limited): `exp`, `exp_data`, `log`,
  `log_data`, `log2`, `log2_data`, `pow`, `pow_data`.
- **dlmalloc**, public domain (CC0, Doug Lea): `dlmalloc`.
- **wasi-libc's own**, Apache-2.0 WITH LLVM-exception OR Apache-2.0 OR MIT: `sbrk`, `__wasilibc_real`,
  `CLOCK_MONOTONIC`.

`tests/guests/quickjs/src/shim.c` replaces the members that would import WASI (the clock, `abort`, the stdio
sinks and the `FILE` lock), so they are not linked.

**Follow-up: the `libc.a` pin is weak.** The guests are pinned by their own SHA-256, and wasi-sdk by the
version string of its clang, but nothing pins `libc.a` itself: a rebuilt or patched wasi-sdk 34 with the same
version string would link other members, or other code, silently, until the guests' hashes changed. The fix
is a `wasi-sdk` row in `scripts/tools.lock`, the release archive by SHA-256, fetched by `fetch-tools.py`, as
wasm-tools is, so that every build script takes the pinned toolchain rather than one on the machine.
