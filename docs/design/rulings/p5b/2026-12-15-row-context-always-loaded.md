# A call through a dispatch row loads the callee's context unconditionally on arm64

*Ruled 2026-12-15 on #81; applied by the pull request of branch `perf/p5b-a-arm64-icount`. Supersedes the
default of the [2026-12-13 ruling](2026-12-13-same-instance-calls-keep-the-context.md).*

**Ruling:** on arm64, a call or tail call through a dispatch row (`call_indirect`, `call_ref`, and their tail
forms) loads the row's context into x27 unconditionally (`ldr x27, [x9, #8]`, `RowContextEntry::AlwaysLoaded`)
by default, under `SpeculationBarrier::None` as under `AfterClamp`. The same-instance skip of the 2026-12-13
ruling (`ldr x17; cmp x17, x27; b.eq; mov x27, x17`) stays available as an opt-in row of
`arm64::RowContextEntryTable`. x86-64's default is unchanged; this ruling answers an arm64 question only.
— **why:** the arm64 cells are judged by callgrind instruction count
([2026-12-14 ruling](2026-12-14-arm64-cells-counted-by-instructions.md)), not by wall clock. The skip costs
three instructions per dispatched call where the unconditional load costs one, as Wasmtime's code does, and
those two instructions per handler are what `tailcall-threaded-interpreter` needs to meet the bar with margin.
It also closes the cross-instance speculation window the 2026-12-13 ruling's *cost if wrong* named, so the
default is now also the more conservative one. — **cost if wrong:** the callee's memory-base, table and next
dispatch loads wait on the row's load again. On a chain of same-instance tail calls through rows this can cost
wall-clock time on out-of-order cores (the 2026-12-13 ruling measured 1.448 against 0.589 on an M1 Max for
`tailcall-threaded-interpreter`, indicative). Wall clock is published beside the counts and decides nothing,
but a large regression there would show in the published arm64 numbers. An embedder who wants the old
behaviour selects the skip row.

## What it changes

- `compiler/RowContextEntry.hpp`: `compiler::RowContextEntry` (`AlwaysLoaded`, the default, and
  `SameInstanceKept`), the embedder's choice: `EngineConfig::rowContextEntry`, carried by
  `CompileConfig::rowContextEntry` into `machine::MachineFunction`, and part of the engine's identity
  (`EngineIdentity::rowContextEntry`, its own field of the identity encoding, and so of the cache key).
- `compiler/arm64/Lowering.hpp`: `RowContextEntryTable` holds one rule per `SpeculationBarrier`: `None` takes
  the compile's choice, `AfterClamp` forces `AlwaysLoaded`; `rowContextEntryOf()` resolves the two, and
  `LoweringFrame.cpp`'s `enterRowContext()` emits the entry.
- `Arm64TailCall.rowContextEntersAsConfigured` pins the default sequence, the opt-in's, and the strict
  policy's override of the opt-in; `Identity.rowContextEntryIsPartOfTheIdentity` holds the two choices to two
  identities.
- `docs/compiler.md`'s *arm64: bounds checks and the Spectre guard* states the new default and the opt-in.
  The 2026-12-13 ruling is not edited, as rulings are not after they merge.
