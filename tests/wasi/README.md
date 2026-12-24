# The wasi-testsuite

Isoline runs the upstream [wasi-testsuite](https://github.com/WebAssembly/wasi-testsuite)'s WASI 0.3 guests, pinned
in `scripts/tools.lock` (`wasi-testsuite.*`, `wasi-testsuite-prebuilt.*`) and fetched into the build tree by the
target `wasi-testsuite-fetch` (`scripts/fetch-wasi-testsuite.py`): never committed, and never needed by a default
build or an offline `ctest`. The runner's Python packages are pinned by hash in `requirements.lock`.

## What the pinned guests import

`wasm-tools component wit` (the pinned 1.263.0) over each of the 55 guests of
`tests/rust/testsuite/wasm32-wasip3/` at `prod/testsuite-base` `de056c60`, recorded on 2026-12-19. Interfaces are
named without their `wasi:` prefix; every WASI 0.3 one is `@0.3.2`.

**Every guest also imports WASI 0.2.9 interfaces and exports `wasi:cli/run@0.2.0`**, besides its WASI 0.3 ones:
Rust's `wasm32-wasip3` target still reaches its standard library through WASI 0.2. The 0.2.9 imports are the same
set in every guest: `wasi:io/{error,poll,streams}`, `wasi:clocks/monotonic-clock`, `wasi:cli/{environment,exit,stdin,
stdout,stderr,terminal-input,terminal-output,terminal-stdin,terminal-stdout,terminal-stderr}`. No guest of the
local packages' groups (cli, clocks, random, filesystem) imports `wasi:sockets`, `wasi:http` or
`wasi:clocks/timezone`. The guests that export `http/handler` are of the `wasi:http/service` world, the http-client
ones included: the adapter (`isoline_adapter.py`) runs them under `isoline serve`, the rest under `isoline run`, and
grants the network by proposal (`sockets`: `--inherit-network`; `http`: the runner's loopback servers and
`localhost`).

| Guest | Exports (0.3.2) | Imports (0.3.2) | 0.2.x imports | 0.2.x exports |
|---|---|---|---|---|
| `cli-env` | cli/run | cli/environment | 14 | cli/run@0.2.0 |
| `cli-exit` | cli/run | cli/exit | 14 | cli/run@0.2.0 |
| `cli-stdio-roundtrip` | cli/run | cli/stderr, cli/stdin, cli/stdout, cli/types | 14 | cli/run@0.2.0 |
| `cli-stdio` | cli/run | cli/stderr, cli/stdin, cli/stdout, cli/types | 14 | cli/run@0.2.0 |
| `cli-stdout-flush` | cli/run | cli/stdin, cli/stdout, cli/types | 14 | cli/run@0.2.0 |
| `cli-terminal` | cli/run | cli/terminal-input, cli/terminal-output, cli/terminal-stderr, cli/terminal-stdin, cli/terminal-stdout | 14 | cli/run@0.2.0 |
| `filesystem-advise` | cli/run | clocks/system-clock, filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `filesystem-dotdot` | cli/run | filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `filesystem-flags-and-type` | cli/run | filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `filesystem-hard-links` | cli/run | filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `filesystem-io` | cli/run | clocks/system-clock, filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `filesystem-is-same-object` | cli/run | filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `filesystem-metadata-hash` | cli/run | clocks/system-clock, filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `filesystem-mkdir-rmdir` | cli/run | filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `filesystem-open-errors` | cli/run | filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `filesystem-read-directory` | cli/run | filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `filesystem-rename` | cli/run | filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `filesystem-set-size` | cli/run | clocks/system-clock, filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `filesystem-stat` | cli/run | clocks/system-clock, filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `filesystem-unlink-errors` | cli/run | filesystem/preopens, filesystem/types | 14 | cli/run@0.2.0 |
| `http-client-chunked` | http/handler | cli/environment, http/client, http/types | 14 | cli/run@0.2.0 |
| `http-client-headers` | http/handler | cli/environment, http/client, http/types | 14 | cli/run@0.2.0 |
| `http-client-method` | http/handler | cli/environment, http/client, http/types | 14 | cli/run@0.2.0 |
| `http-client-path-none` | http/handler | cli/environment, http/client, http/types | 14 | cli/run@0.2.0 |
| `http-client-path` | http/handler | cli/environment, http/client, http/types | 14 | cli/run@0.2.0 |
| `http-client-send-errors` | http/handler | cli/environment, http/client, http/types | 14 | cli/run@0.2.0 |
| `http-client-sent` | http/handler | cli/environment, http/client, http/types | 14 | cli/run@0.2.0 |
| `http-client-status` | http/handler | cli/environment, http/client, http/types | 14 | cli/run@0.2.0 |
| `http-client-trailer-error` | http/handler | cli/environment, http/client, http/types | 14 | cli/run@0.2.0 |
| `http-client-trailers` | http/handler | cli/environment, http/client, http/types | 14 | cli/run@0.2.0 |
| `http-client` | http/handler | cli/environment, http/client, http/types | 14 | cli/run@0.2.0 |
| `http-fields` | cli/run | http/types | 14 | cli/run@0.2.0 |
| `http-request-options` | cli/run | clocks/types, http/types | 14 | cli/run@0.2.0 |
| `http-request` | cli/run | http/types | 14 | cli/run@0.2.0 |
| `http-response` | cli/run | http/types | 14 | cli/run@0.2.0 |
| `http-service-echo` | http/handler | http/types | 14 | cli/run@0.2.0 |
| `http-service-uri` | http/handler | http/types | 14 | cli/run@0.2.0 |
| `http-service` | http/handler | http/types | 14 | cli/run@0.2.0 |
| `monotonic-clock` | cli/run | clocks/monotonic-clock, clocks/types | 14 | cli/run@0.2.0 |
| `multi-clock-wait` | cli/run | clocks/monotonic-clock | 14 | cli/run@0.2.0 |
| `random` | cli/run | random/insecure, random/insecure-seed, random/random | 14 | cli/run@0.2.0 |
| `run-with-err` | cli/run |  | 14 | cli/run@0.2.0 |
| `sockets-echo` | cli/run | sockets/types | 14 | cli/run@0.2.0 |
| `sockets-tcp-bind` | cli/run | sockets/types | 14 | cli/run@0.2.0 |
| `sockets-tcp-connect` | cli/run | sockets/types | 14 | cli/run@0.2.0 |
| `sockets-tcp-listen` | cli/run | clocks/types, sockets/types | 14 | cli/run@0.2.0 |
| `sockets-tcp-properties` | cli/run | clocks/types, sockets/types | 14 | cli/run@0.2.0 |
| `sockets-tcp-receive` | cli/run | sockets/types | 14 | cli/run@0.2.0 |
| `sockets-tcp-send` | cli/run | sockets/types | 14 | cli/run@0.2.0 |
| `sockets-udp-bind` | cli/run | sockets/types | 14 | cli/run@0.2.0 |
| `sockets-udp-connect` | cli/run | sockets/types | 14 | cli/run@0.2.0 |
| `sockets-udp-properties` | cli/run | sockets/types | 14 | cli/run@0.2.0 |
| `sockets-udp-receive` | cli/run | sockets/types | 14 | cli/run@0.2.0 |
| `sockets-udp-send` | cli/run | sockets/types | 14 | cli/run@0.2.0 |
| `wall-clock` | cli/run | clocks/system-clock, clocks/types | 14 | cli/run@0.2.0 |

## Running the suite

`run-wasi-testsuite.py` runs the fetched guests against `isoline run`, one CTest per group (label `wasi-suite`):
`ctest --preset clang-asan -L wasi-suite`. It stages one directory per guest from `SuiteGroups.py` (every guest listed
once; `SuiteGroups.complete`), each with its own copy of the guest's root, because the upstream runner shares a root
between a directory's guests and its cleanup leaves the `*.cleanup` symbolic links they make; it loads each guest once with `isoline run --prepare-only`, then runs the upstream runner
from the fetched venv with `isoline_adapter.py` (`isoline run [--env K=V]… [--dir <root>::/] [--wasi-call-log <log>]
<test.wasm> -- <args…>`), each test's timeout 30 s times `ISOLINE_WASI_SUITE_TIMEOUT_SCALE`. The report
(`out/<preset>/wasi-suite/report-<group>.json`) records every guest's outcome. A failure whose standard error carries
the markers of a `SKIP_REASONS` row is reported as that skip; `wasi-suite-skips-are-zero` fails on any skip.

The 14 WASI 0.2.9 interfaces are D13's exception (`docs/conformance.md`), served from the 0.3 host; a guest that
stopped at a 0.2 import outside it would be held as `NeedsWasi029Layer`. `isoline run` calls `wasi:cli/run@0.3.2`
only, never the `run@0.2.0` export beside it.
