# Provenance of the threads benchmark guests

The guests here are small WebAssembly text kernels written for Isoline (`atomic-counter`, `atomic-cas-loop`,
`atomic-load-acquire-loop`, `shared-array-sum`, `shared-memory-copy`, `shared-memory-copy-backward`,
`shared-memory-fill`, `unshared-atomics`, `wait-notify-pingpong`, `contended-counter`, `spinlock-handoff`,
`spsc-ring`, and `start`, an agent that returns at once, whose instruction count is a column's process start,
which `benchmark.py` takes from each single-agent row's). Isoline's own text format builds them. They reproduce no third-party code and are under Apache-2.0.

## What they are measured against

Both references are pinned in `scripts/tools.lock`:

- **Wasmtime 50.0.3.** Single-agent rows run on its CLI (`wasmtime` rows) with `-W threads=y,shared-memory=y`.
  Multi-agent rows run through its C API (`wasmtime-c-api` rows, the release's prebuilt archives, Apache-2.0
  WITH LLVM-exception): each agent is a `wasmtime_store_t` on its own thread, and every agent imports one
  `wasmtime_sharedmemory_t`. The CLI cannot run several agents without wasi-threads, and Isoline does not
  implement wasi-threads.
- **WAMR at `wamr.commit`.** Built with Contour's patches and options (`benchmarks/wamr/`), plus
  `WAMR_BUILD_SHARED_MEMORY=1`. WAMR shares a memory only between instances of one module spawned from the same
  parent (`wasm_runtime_spawn_exec_env`), and only when the module carries an auxiliary stack: a mutable i32
  stack-pointer global and the `__data_end` and `__heap_base` exports. A multi-agent kernel is therefore one
  module that every agent runs, with its role passed as an argument.
