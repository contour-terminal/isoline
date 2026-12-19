# A same-instance caller's context is kept by default, on x86-64 and arm64

*Ruled 2026-12-17 on #396; applied by the pull request of branch `perf/396-keep-same-instance-context`.
Supersedes the default of the [2026-12-15 ruling](2026-12-15-row-context-always-loaded.md), and extends it to
x86-64.*

**Ruling:** a call or tail call through a dispatch row (`call_indirect`, `call_ref`, and their tail forms) moves
the row's context into the context register only where it differs (`RowContextEntry::SameInstanceKept`), by
default, on x86-64 and arm64. Under the strict speculation policy (`SpeculationBarrier::AfterClamp`) it loads the
context every time, on both. — **why:** everything the callee does starts from that register, so loading it from
the row makes each dispatched call wait for the last one's load. Measured on `tailcall-threaded-interpreter`,
time over Wasmtime's: x86-64 from 1.09 to 0.57, arm64 from 0.966 to 0.469. The cells are judged by instruction
count, which the check costs two instructions a call on arm64, and still meets: 0.971 to 0.994 there, 0.968 on
x86-64. — **cost if wrong:** a mispredicted comparison runs another instance's callee speculatively with its
caller's context, within the caller's own memories and tables. A host that runs untrusted code in several
instances of one process closes that window with `SpeculationBarrier::AfterClamp`, or with
`RowContextEntry::AlwaysLoaded` alone. If the window turns out to matter more widely, the default returns to
`AlwaysLoaded`, one enumerator in `EngineConfig`.

## What it changes

- `compiler/RowContextEntry.hpp`: the default, and `RowContextEntryTable` with `rowContextEntryOf()`, which were
  arm64's and are every backend's now.
- `compiler/x86_64/Lowering.cpp`: `enterRowContext()` emits `cmp r14, [row]; je; mov r14, [row]`, or the load
  alone. x86-64 ignored both `rowContextEntry` and `speculationBarrier` before.
- `docs/embedding.md` names the strict policy to embedders.
