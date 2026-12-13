# A call through a dispatch row keeps a same-instance caller's context; the strict policy reloads it

*Ruled 2026-12-13 on #81; applied by the pull request of branch `perf/arm64-p5b-a-kernels`.*

**Ruling:** on arm64, a call or tail call through a dispatch row (`call_indirect`, `call_ref`, and their tail
forms) loads the row's context into x17 and moves it into x27 only where it differs from x27
(`ldr x17, [x9, #8]; cmp x17, x27; b.eq 1f; mov x27, x17`) by default. Under the existing strict policy,
`SpeculationBarrier::AfterClamp` (the `csdb` opt-in of the
[2026-12-12 ruling](2026-12-12-arm64-clamp-without-csdb.md), already part of the engine identity and so of
the cache key), x27 is loaded from the row unconditionally (`ldr x27, [x9, #8]`), as before. The choice is one
row per policy of `arm64::RowContextEntryTable`. Fast by default, strict as the opt-in. — **why:** loading x27
from the row made everything the callee derives from it (memory 0's base, its tables, the next dispatch) wait
on that load. In a chain of tail calls through rows, such as a threaded interpreter, every step's context,
table and memory loads were carried on the step before: about 40 cycles of dependent loads per handler, even
with every branch predicted. A same-instance call, the common case, now leaves x27 untouched and breaks the
chain. On an M1 Max, Isoline compiled over Wasmtime 50.0.3 (explicit bounds checks, min of 3–5 runs,
indicative) went from 1.448 to 0.589 on `tailcall-threaded-interpreter`. `callref-dispatch`, whose caller
restores x27 from a callee-saved register, is unchanged. — **cost if wrong:** under a mispredicted `b.eq`, a
callee of another instance runs speculatively with its caller's x27. Its accesses then stay within the
caller's own memories and tables, whose bounds and clamps they use, but a cross-instance speculation window
opens. If that window turns out to be exploitable (a gadget in one instance's code that leaks another
instance's memory through the cache), the default has to flip to `AlwaysLoaded`; an embedder that cannot
accept the window today sets `SpeculationBarrier::AfterClamp`.

## What it changes

- `compiler/arm64/Lowering.hpp`: `RowContextEntry` and `RowContextEntryTable`, one row per
  `SpeculationBarrier`; `LoweringFrame.cpp`'s `enterRowContext()` emits each.
- `machine::MachineFunction` carries the compile's speculation policy (`None` under `SpectreGuard::Disabled`),
  which the arm64 lowering reads.
- `Arm64TailCall.rowContextMovesOnlyWhereItDiffers` pins both sequences for `return_call_indirect`,
  `return_call_ref` and `call_indirect`.
- `docs/compiler.md`'s *arm64: bounds checks and the Spectre guard* names the policy's second effect. The
  2026-12-12 ruling's opt-in now also closes this window; that ruling is not edited, as rulings are not after
  they merge.
