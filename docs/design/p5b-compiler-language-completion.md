# P5b: compiler language completion — design and decisions

This note records how roadmap row P5b completes the compiled engine: the decisions it rests on (D1–D29),
what P20 (garbage collection) asked of it and the answers, the files it touches, and what it leaves out.
The work itself is tracked as GitHub issues: one Feature issue for the phase and one sub-issue per task,
linked by *blocked by* relations. Each task issue links the decisions it implements into this page.

## Goal

The compiled engine, on x86-64 and on arm64, compiles every feature P5 deferred:

- 128-bit SIMD and relaxed SIMD;
- exception handling (`exnref`, the finished Wasm 3.0 form only);
- tail calls;
- typed function references;
- wide arithmetic.

It keeps the reference interpreter's semantics: the same results, traps, poll sites and step charges, and the same depth, stack and exception-arena limit points. Per-site stack maps report every Wasm local and operand of every compiled frame to the exception sweep, which is P3's exception-roots contract; P20b extends these maps for GC. Afterwards `compiler::compiledFeatures()` = `FeatureSet::all() − {GC, Threads}`, and `docs/conformance.md` lists no compiled-engine deviation except GC and threads (P20b, P21b).

**Architecture.**
- **Nulls first.** Every engine stores a null as its hierarchy's bottom (`nofunc`, `noextern`, `noexn`) with `typeIndex` 0 (Task 1, the P20 ruling extended to all values). A reference's head then depends only on its static type, and P5's one-word RefWord `kind | heap.kind<<8 | address<<32` is exact. No reference is split in two.
- **Shared IR and translation next.** `Type::V128` is added. Tail calls get their own terminators. Calls gain exception edges and safepoint root operands. Wide arithmetic gets its rows, and the SIMD rows are generated from `Opcodes.def`.
- **Then lowering, per feature:** x86-64 first, then arm64, as rows in each target's `Selection.def`/`Encodings.def`.
- **Exceptions unwind through tables, with no cost on the normal path.** A C++ unwinder runs inside a status-returning stub. It walks the frame-pointer chain and counts unwind items exactly as the interpreters do, then returns a `ResumeTarget`. Generated code resets `fp`/`sp` and jumps to the landing pad, so no C++ frame is ever skipped (P5's trap-exit rule).
- **Spill slots are the stack-map roots.** Every `exnref` in the reference's root set (dead ones included) has a dedicated one-word spill slot at a frame-pointer-relative offset, its root cell. An opaque count covers the values the reference visits without reading.

**Tech stack.**
- C++23, CMake ≥ 3.25 + Ninja, Catch2 v3, core-cpp (vendored), libFuzzer.
- Pinned tools from `scripts/tools.lock`, which holds every tool's version and every pinned tool flag
  (`wasmtime.flags.*`); where this page and the lock disagree, the lock wins. `scripts/fetch-tools.py --tool <name>`
  downloads one and prints its path:
  - `wasm-tools`;
  - Wasmtime, as both oracle and performance reference;
  - `llvm-mc`, with `-mattr=+ssse3,+sse4.2,+avx2,+fma,+avxvnni,+avx512f,+avx512vl,+avx512bw,+avx512dq,+avx512vbmi,+avx512bitalg,+avx512vnni` for x86-64 and `+neon` for arm64;
  - Intel SDE (D27), pinned by Task 0a (`sde.*`; `scripts/fetch-tools.py --tool sde`);
  - wasi-sdk, bumped by Task 0a if it cannot emit `exnref`, tail calls or wide arithmetic.

## Phase names used here

The repository's docs name work by roadmap row. The rows this note refers to, roughly:

| Row | What it is |
|---|---|
| P3 | the runtime API and the reference interpreter, including the exception-roots contract (`IExceptionRoots`) |
| P4 | the fast interpreter, the differential harness and the performance-bar rule |
| P5 | the optimizing compiler on x86-64: IR, register allocation, the one-word reference (RefWord), conventions, traps |
| P6 | the arm64 back end |
| P7 | code memory and platform: frame descriptions and unwind records, shadow stacks (CET, GCS), guard mode, PAC stripping |
| P8 | the ahead-of-time cache and object format (`ObjectFormatVersion`, payload sections) |
| P9 | the Contour integration |
| P12 | the component model's asynchronous half (fibers) |
| P15a | fuzzing for the Contour milestone (`fuzz-campaign.py`) |
| P16 | the documentation site (doc fences) |
| P17a | the C API core |
| P19 | the contract and table checks (`EnumTables.def`, `ISOLINE_LAYOUT_TABLE`, `ISOLINE_PRECONDITION`) |
| P20 (P20a, P20b) | garbage collection, in the interpreters (a) and the compilers (b) |
| P21, P21b | threads, and threads in compiled code (P21b also adds the AVX-512 `CpuFeature` rows) |

## How the work lands (trunk)

*Added 2026-12-09 for the move to GitHub issues; it amends D1 and D2, and the owner accepted it on 2026-12-09
(Rulings log).*

- **One pull request per task, into `master`.** No long-lived phase branches. A task branches from the latest
  `master`, rebases before every push, and never merges `master` in.
- **Features stay behind their `CompilerFeatureTable` rows** (`src/isoline/compiler/CompilerFeatureTable.hpp`,
  checked by `FeatureSupport.cpp`). A feature is `Deferred` until its translation lands, then `Staged` (its
  modules compile, but `compiledFeatures()` does not offer it), and `Compiled` only when both targets compile
  it and its spec files pass on both, in both modes (D2).
- **The gate travels with the flip.** The pull request that flips a row to `Compiled` carries that feature's
  gate: the spec counts, the performance bar (D20) and the fuzz campaign (D21). The flips therefore move from
  the arm64 tasks (7, 15, 26) to the gate tasks (9, 17, 28).
- **Every P5b pull request carries the `ci:full` label**, so CI runs the full lane (gcc, arm64, qemu, coverage,
  the encoding oracles) on it, not only the quick lane (`docs/ci.md`).
- **Per-target staging.** A feature row can be staged for one target while the other's lowering is still open, so
  the x86-64 and arm64 tasks of a feature land separately (its own task issue, after the landing of Tasks 2–5).
- **Who measures.** arm64 performance cells are measured on Linux arm64 CI (`benchmark-arm64.yml`, and
  `benchmark-threads-arm64.yml` once P21b lands it). The final measurements of a gate and the ≥ 100-CPU-hour fuzz
  dispatches are maintainer steps; a contributor brings the gate PR to the point where they are the only open items.
- **Decisions are settled.** A contributor who finds one wrong raises it on the task's issue; the owner rules
  there, and the PR that applies the ruling adds it as one file in [`rulings/p5b/`](rulings/p5b/README.md)
  (the Rulings log below is the history up to 2026-12-09).

## Decisions

### D1: Three PRs, a first, then b ∥ c

Three PRs, a first, then b ∥ c a = value model and control; b = exceptions and stack maps; c = SIMD.
- *Why:* b and c both need a's null normalization, frame and convention changes (spill classes, the context slot, callee-pop), but barely overlap with each other. P20b needs a and b, not c. SIMD alone is about 500 rows per target.
- *Rejected:* one PR (unreviewable, and it serializes everything); six PRs (six campaigns and six bars for features that share the convention and frame changes).
- *Amended 2026-12-09 (trunk, accepted):* the three PRs become one PR per task into `master`; "b and c branch after a merges" becomes the *blocked by* relations between the task issues (b and c need Task 5's context slot and callee-pop convention, not all of a).

### D2: A feature's row flips to `Compiled` only when both targets compile it

A feature's row flips to `Compiled` only when both targets compile it and its spec files pass on both, in both modes.
- The flip lands in the feature's arm64 task. It shrinks `tests/spec/compiled-skips.txt` and the `conformance.md` listing, and deletes the derived spec scripts that are now redundant (the typed-reference and exception derivations).
- `compiledFeatures()` remains one constexpr set on every host. GC stays P20b's. P9's `static_assert` is unaffected.
- *Amended 2026-12-09 (trunk, accepted):* the flip moves to the gate task of each sub-phase (9, 17, 28), so the PR that flips a row carries its gate. Until then the arm64 task leaves the row `Staged` with zero spec skips.

### D3: Every null is its hierarchy's bottom; a reference stays P5's one-word RefWord

(ruling 2026-11-30, extending P20's D2 from heap fields to all values).
- `ref.null t`, a defaulted local, table element or global, `table.grow`/`table.fill` with a null, a host-supplied null and a null exception payload all carry `NoFunc`, `NoExtern` or `NoExn`, with `typeIndex` 0. One table, `runtime::bottomOf(HeapType)` (one row per abstract heap; `Concrete` maps through its composite kind, which is always func before P20), decides it. P20a adopts it, and if P20a lands first its spelling wins.
- A non-null head depends only on the kind (P3's `functionReference` is `{Func, Func, 0}`). A null head depends only on the static type's hierarchy. So the RefWord `kind | heap.kind<<8 | address<<32` round-trips exactly, and `RawValue` decode needs no immediate.
- It is visible at the API: a null funcref reads back as `nofunc`. `docs/embedding.md` says so. Spec `assert_return` matching already compares nulls by hierarchy (`tests/spec/SpecCheck.cpp`), and Task 1 pins that with a test.
- Tables, globals, host scratch and spills keep P5's one word. Registers, conventions and block parameters are unchanged from P5.
- *Rejected:* the earlier two-word split into head and address. It doubled argument-register pressure, needed a head through every path, and conflicted with P20's `RefWord` heap fields.

### D4: V128 is `Type::V128` in the existing Float register class

- `TypeRow` gains `bytes`: 16 for spills, stack slots and the frame rule.
- Clobbers are tracked per (row, type) through `ConventionRow::preservedWidth` with values `{None, Low64, Full}`. AAPCS64 v8–v15 are `Low64`, so a V128 live across a call is spilled. Microsoft x64 xmm6–15 are `Full`. `WasmInternal` preserves no V128 on either target; on arm64 d8–d15 stay preserved for F32/F64, as in P6 (Task 2 asserts both).
- V128 values travel in the float argument and result registers.
- At the host boundary a V128 is a RawValue cell; stubs keep word-only signatures (P5 I8).
- Spills use unaligned moves, so frames need no extra alignment.
- *Rejected:* a separate Vector class aliasing Float, which needs alias checks on every allocator query.

### D5: The frame rule gets a wide rate

`FrameRule{bytesPerStackValue, bytesPerWideStackValue, frameOverhead}` = `{32, 64, 256}` on both targets.
- The 64 covers, per value, 16 bytes each of spill, outgoing argument, result and slack.
- A function involving any V128 uses the wide rate for its whole frame cost. A Ref is one word, as in P5.
- `CompiledCode::wideValues` (`WideValues{No,Yes}`) records this, and `requiredNativeStack(rule, limits, WideValues)` takes it.
- `create` keeps the narrow check. In Deterministic mode a wide module whose grant is short is refused with `InstantiationError::NativeGrantBelowRequired`, never in `prepareInstance`, which is `void noexcept`. The refusal lives in a new fallible hook, `ICodeExecutor::admitModule(Store const&, uint32_t module) -> std::expected<void, InstantiationError>`. `runtime::instantiate` calls it before anything is allocated, beside `checkInstanceDemand`, and the default admits. If the executor already has a fallible module-load step on master at Task 2, the check goes there instead.
- *Why:* scalar modules, and Contour, keep P5's numbers.
- *Rejected:* making 64 universal (it doubles every Deterministic grant).

### D6: `CompileConfig` gains `FeatureSet features`

Site tables and stack maps exist only when `ExceptionHandling` is in the set. The context slot and reloads are a per-module bit, `CompiledCode::contextReload`, set only for a module that contains `return_call_indirect`, `return_call_ref` or a `return_call` to an import (D7). `TailCall` alone does not set it. `EngineIdentity` already hashes the feature set. ~~`Compiler` requires `features ⊆ compiledFeatures()`.~~
- *Amended 2026-12-10 (P5b Tasks 14 and 15, shared core):* a module with a `try_table` sets `contextReload` too (`translation::ContextSlotReaders`). The unwinder matches a frame's catch clauses through the instance it reads from the frame's context slot (D15), and only a module that reloads its context keeps that slot: in any other the word there is a saved register (`[rbp−8]` on x86-64, `[x29+16]` on arm64). `execution::unwind()`'s `contextOf()` holds every frame it reads to `contextReload` with an invariant (`Contract.Unwind.contextSlotOnlyWhereTheCodeKeepsIt`).
- *Amended 2026-12-09 ([ruling](rulings/p5b/2026-12-09-planned-features-and-intermediate-support.md)):* `Compiler` requires `features ⊆ plannedFeatures()`, the rows planned for P5 or P5b. A module that uses a feature not compiled yet is refused by use (`checkModule()`), and an engine narrows its features to `compiledFeatures()` before it makes a `Compiler`.

### D7: Tail calls

- **Order.** The countdown is stored first, as for a call. Then the indirect checks (bounds, null, type) trap with the frame still charged, as in P3's `indirectCallee`, then `leaveFrame`, then the terminator; the callee's poll and `enterFrame` follow, matching the reference's `tailCall`. Storing before the checks gives the reference's result: a check that traps finds the countdown already stored, and nothing between the store and `leaveFrame` changes it. *Reworded 2026-12-09 (#118's review) to the code's order; the result is unchanged.*
- **Tail call to an import.**
  - A **Wasm** import's row is jumped through as `return_call_indirect` does: a true tail call in constant native stack, with r14/x27 taken from the row.
  - Only a **host** row (code null) takes call-then-return: `leaveFrame`, then the out-of-line `CallHost`, then `Return`. That `CallHost` return address is an `ExceptionSite` marked `SiteKind::Discarded`. It has no labels, no frame item and no second release, its enclosing `try_table` does not catch, and it has zero roots under P20. The unwinder pops it physically but not logically (D15).
- **Stack arguments.** `ConventionRow` gains `StackArgumentCleanup{Caller, Callee}`, and the `WasmInternal` rows become callee-pop: `ret imm16` on x86-64, `add sp` before `ret` on arm64. Callers re-subtract after a call that used stack arguments. Calls whose arguments all fit in registers produce exactly the bytes P5 produces.
  - *Amended 2026-12-11 (Task 6's review, #205):* the targets' popped-bytes limits differ. x86-64's `ret imm16` pops at most 65'535 bytes (`x86_64::X64PoppedBytesLimit`): a function whose stack-argument area is larger (some 8'190 parameters, past the default `DecodeLimits`) is refused `FrameTooLarge`, an implementation limit, never a `Require`. arm64 pops any size (`movz`/`movk w17; add sp, sp, w17, uxtw`), so it has no such limit.
- **Register pressure, with one-word refs.** A reference takes one integer register, so stack arguments arise only beyond 6 integer-class values on x86-64 (5 when `rdi` carries the hidden result pointer) and 8 on arm64 (x8 is separate), or beyond 8 float values. That is rare but real: the spec's `tail-call` files and the `tailcall-threaded-interpreter` guest both exceed it. So stack-argument tail calls are supported, not refused.
- **The shuffle** (decided here, not in Task 6):
  1. The outgoing arguments are evaluated into the frame's own outgoing area, as for a call.
  2. The callee-saved registers are restored first, from their slots by `mov`/`ldp`, never `pop`.
  3. A hidden result pointer is forwarded unchanged: the callee's results are the caller's, so the incoming `rdi`/x8 is passed on.
  4. Areas are sized in 16-byte units, so a resize moves the frame link (saved fp and return address) by a multiple of 16 and never partly overlaps it. On x86-64 the link is copied to its new slot, then `rbp` is switched to it; this starts a new code range whose `FrameDescription` is "link only" (P7's frames-are-code-ranges rule).
  5. The outgoing area is copied as a memmove into the incoming area above the new link, in the direction the resize's sign requires. Every write is at or above `sp`, and nothing is ever written below `sp`.
  6. The canonical epilogue follows, then the jump. On Windows x64 that is `lea rsp, [rbp]; pop rbp; rex.w jmp reg`, which P7's UNWIND_INFO v1 and its canonical-epilogue single-stepping accept. A self-tail call takes the same path through `rex.w jmp` to the function's entry, because a `jmp rel32` inside the function's own range would not read as an epilogue.
  - On arm64 the link is restored into x29/x30 at step 2. The range after it is described as "frame restored" for DWARF and Windows arm64, and `autiasp` runs at the entry `sp` before `sp` moves.
    - *Amended 2026-12-10 (#79's review, Task 7):* where a tail call passes stack arguments, `sp` never rises past the callee's entry, so that no argument is below `sp` at any instruction (a handler without `SA_ONSTACK` writes there). `sp` goes from the frame's bottom to the callee's entry in one move. Under PAC the entry `sp` is therefore never `sp` again: x30 is authenticated against it in x16 (`add x16, sp, #frame`; `mov x17, x30`; `autia1716`; `mov x30, x17`, all HINT space). Without stack arguments the canonical epilogue's `autiasp` at the entry `sp` stays. The machine verifier accepts both forms before `br x16` and before a direct tail call's `b`, which the lowering names to it.
    - The "frame restored" range starts once `sp` is the callee's entry (x29/x30 the caller's, x30 authenticated) and ends at the branch. The words before it lie in the function's range, which is exact while x29 still points at the frame record: the record is read after the arguments are moved unless there are more of them than came in (they may then overwrite the saves and the record, so it is read first). In that case, and between the record's read and the range's start (the authentication and one `sp` move), an asynchronous unwinder sees x29 as the caller's while the range describes the frame. Nothing faults there, and POSIX walkers follow x29 only from a trap or a call.
    - On a core without FEAT_FPAC, a failed `autiasp` or `autia1716` before a tail branch does not trap there: it poisons x30, the callee's `paciasp` signs the poisoned value, and the fault comes at a later `ret` (or that callee's own tail branch). This is accepted, as it is LLVM's default for `-mbranch-protection=standard` tail calls.
  - *Amended 2026-12-10 (P5b Task 15, #79's review note):* on arm64 the host tail path keeps its frame: it calls `CallHost` from inside it, x8 pushed 16 bytes below the body, and leaves the frame afterwards. Its `CallHost` return address is the `Discarded` site, whose frame record is this frame's own: the walk pops it physically (one `physicalFrames`, one GCS entry) and reads nothing of it, so the `sp` 16 bytes below the body is never resumed to. Its Wasm frame was released before the terminator, as D7 orders.
  - *Amended 2026-12-11 (P5b Task 14, #79's review note):* on x86-64 too the host tail path keeps its frame: it calls `CallHost` from inside it, the forwarded result pointer kept in the outgoing area, and leaves the frame afterwards by the canonical epilogue (`tailHostCallPath()`). Its `CallHost` return address is the `Discarded` site, whose frame is this frame's own (`rbp` its, the return address the call's): the walk pops it physically (one `physicalFrames`, one CET entry) and reads nothing of it, so its `rsp` is never resumed to. Its Wasm frame was released before the terminator, as D7 orders.
  - **arm64 scratch.** P6's encoder uses x16/x17 as scratch for large immediates. The target is therefore computed into an allocatable scratch register and moved into x16 as the last instruction before `br x16`. The machine verifier refuses any other write to x16/x17 in between.
- **Context.** In a module whose `contextReload` bit is set (D6), r14/x27 is not callee-saved in `WasmInternal`: each function stores it to a fixed fp-relative `contextSlot` at entry and reloads it after every call. A cross-instance tail call would otherwise return to the caller with the wrong context. Other modules keep P5's bytes, because a dispatched call already restores r14/x27 (`RestoreInstanceContext`), and a direct call only reaches the same module. Both `Registers.hpp` `static_assert`s that every convention preserves the pinned registers are amended to exempt `InstanceContext` in the context-reload `WasmInternal` row.
- **Indirect branches.** x86-64 uses `rex.w jmp rax`. arm64 runs `autiasp` at entry `sp`, then `br x16` or `br x17` (BTYPE 01, which `paciasp`/`bti c` accept).
- **Records.** Tail-call epilogues and the link-only ranges are recorded through P7's seam. If P7 has none, Task 6 stops and asks P7. CET needs nothing.
- *Rejected:* an overflow-argument buffer in `ExecutionState` (an observer re-entering would clobber it); a module-wide maximum outgoing area (cross-module callees are unknown); refusing tail calls with stack arguments (the spec suite needs them); call-then-return for Wasm imports (it grows the native stack per call, which breaks the 10⁷-call test).

### D8: Typed function references

- `call_ref`: `checkFunctionReference(refWord)` traps `NullFunctionReference`, then returns the guarded dispatch-row address. This reuses P5's Spectre clamp with no trap branch, because addresses are store-issued. No type check is needed, since the validator has typed the reference.
- `ref.as_non_null` traps `NullReference`. `br_on_null` and `br_on_non_null` test the RefWord's kind byte.
- Non-defaultable locals get a bottom-null placeholder that is never read.
- `call_indirect` keeps TypeId equality; subtyping is P20's.

### D9: Wide arithmetic

One IR row per opcode with `Multiple` results, folded through `numerics::add128`/`sub128`/`mulWide*`.
- x86-64: one emitter keeps the `add/adc` or `sub/sbb` flags chain; the multiplies use one-operand `mul`/`imul` with fixed `rax:rdx`.
- arm64: `adds/adc`, `subs/sbc`, and `mul` with `umulh`/`smulh`.

### D10: x86-64 SIMD

- Every row has an SSE2 fallback, either a sequence or a stub.
- `CpuFeature` appends `Ssse3` and `Fma` after P21's `CpuFeature::Lse`. Whichever of P5b-c and P21b rebases second appends after the other's rows. The probe reports `Avx`, `Avx2` and `Fma` only when OSXSAVE is set and `XGETBV` shows XCR0 bits 1 and 2 enabled.
- Rows are gated on `Ssse3`, `Sse41`, `Sse42` (`pcmpgtq`), `Avx`/`Avx2` and `Fma`.
- **When `Avx` is enabled, every XMM row selects its VEX form, scalar float rows included.** This removes copies and transition penalties; a scan test enforces it.
- `Encodings.def` gains a VEX prefix column: map, `pp`, `L`, `W`, and a `vvvv` operand role.
- ~~EVEX/AVX-512 rows are added only in Task 28's tuning.~~ *Amended 2026-12-08:* AVX-512 is a first-class tier with its own rows (D23–D28, Tasks 23a–23d), not a tuning afterthought.
- The probe is injected, so the spec suite and lane 1 also run with it masked to {SSE2} and to {SSE4.1}, the latter with the features below it (Tasks 23 and 27), and to every row of `SimdTierTable` (D25).
- *Rejected:* requiring SSE4.1 (it breaks the baseline rule: SSE2 is the x86-64 baseline every row must run on).

### D11: Vector constants

- Zero uses `pxor`/`movi`; all-ones uses `pcmpeqd`/`mvni`.
- arm64 encodable values come from a generated, checked-in `VectorModifiedImmediates.def`.
- Everything else goes to one per-module pool in `dataRanges`. x86-64 reaches it RIP-relative; arm64 reaches it with `adrp` + `ldr q, [xN, #:lo12:]` (±4 GiB). There are no literal islands, so no function-size limit and no island placement.
- Constants are deduplicated in first-use order. P6's "no literal pools" stays for scalars and is amended for V128, because synthesizing one costs 4–6 instructions.
- *Amended 2026-12-13:* on x86-64 a pool constant, a sequence's or a `v128.const` operand's, is the rip-relative memory operand of each instruction whose form has a memory form reading it from ModRM.rm (the pool's 16-byte alignment admits legacy SSE's aligned operands), and is loaded into a register only for an instruction that reads it elsewhere: Wasmtime's code, one load or none where a splat was three instructions and a constant read in a loop a load per use.

### D12: A `ShufflePatternTable` per target

Each row is `{predicate over 16 indices, requires, cost, emitter}`; the cheapest match wins and ties go to the earlier row.
- x86-64: `pshufd`, `shufps`, `punpck*`, `palignr`, `pshuf{l,h}w`, blends, `pshufb`, and an SSE2 fallback through a 16-byte stack scratch.
- arm64: `dup`, `zip`, `uzp`, `trn`, `ext`, `rev*`, `ins`, and `tbl` (one or two registers). The two-register `tbl` takes the fixed pair v30/v31 through fixed constraints.

### D13: Vector float semantics follow `numerics::` lane by lane

- In Deterministic mode, `canonicalizeNanVector(shape)` follows every NaN-producing vector operation.
- `min`/`max` are dedicated sequences on x86-64 (in Cranelift's form). On arm64 they are `fmin`/`fmax`, which are correct under AH=0.
- Rounding uses explicit immediates; without SSE4.1 it goes through the `VectorFloatRound` stub.

### D14: Relaxed SIMD

- Deterministic mode = the `numerics::` Wasmtime-deterministic profile, bit for bit.
- Production mode = the fastest row for the CPU features, computing one of the allowed choices.
- `RelaxedTranslationTable` maps each opcode to `{deterministic op, production op}`, so selection has no mode column.
- x86-64 without `Fma`, in Deterministic mode, uses the leaf stub `VectorFusedMultiplyAdd` (`Settles::No`, scratch cells).
- **Choices, not sets.** `numerics/RelaxedResults.hpp` enumerates each opcode's allowed results as numbered choice kernels, each citing the pinned `wg-3.0` text. Choice 0 is the deterministic profile. The production table has one row per (opcode, `CpuFeatures` subset) and names the `choice` index its lowering computes.
- Differential compliance: lane 2 runs the reference with each relaxed opcode fixed at the row's choice index for the run's `CpuFeatures`, and compares exactly on `RelaxedOperands::Any`. Executed tests check each production row against its choice kernel. `Unambiguous` stays only for the Wasmtime participant, whose choices are not ours.
- *Rejected:* checking set membership end to end (a set cannot be propagated through a program); lane 2 on `Unambiguous` operands only (it never exercises the operands where lowerings differ).
- *Amended 2026-12-09:* Deterministic mode computes the wg-3.0 text's deterministic profile, every relaxed parameter at 0 (`RelaxedChoicePolicy::deterministic()`: unfused `madd`/`nmadd`, signed saturating dot products), not choice 0, which stays `numerics::`' kernels; the `VectorFusedMultiplyAdd` stub for Deterministic mode is moot. Production rows name only choices that are results of the normative text, each parameter at one value per policy (`checkNormative()`) ([ruling](rulings/p5b/2026-12-09-relaxed-simd-deterministic-profile-is-the-texts.md)).
- *Amended 2026-12-10:* the interpreter and `numerics::`' kernels compute `RelaxedChoicePolicy::deterministic()` in both modes, `madd`/`nmadd` unfused included, and the reference's default follows; choice 0 is the spec's reference interpreter's and Wasmtime's deterministic profile (`RelaxedChoicePolicy::wasmtimeDeterministic()`), no longer `numerics::`' kernels. Fused `madd` stays permitted for compiled code where the profile is not selected ([ruling](rulings/p5b/2026-12-10-interpreted-relaxed-simd-is-the-deterministic-profile.md)).
- *Amended 2026-12-11:* Production `madd`/`nmadd` are fused on every target (choice 0); x86-64 without `Fma` lowers them through `VectorFusedMultiplyAdd` in Production mode, never through an unfused `*_production` row ([ruling](rulings/p5b/2026-12-11-production-relaxed-madd-is-fused-everywhere.md)).

### D15: Exceptions unwind through tables, at no cost on the normal path

- **Exception edges.**
  - A call inside a `try_table` carries an `ExceptionEdges` immediate: one `(block, args)` per clause, in unwind order, whose args are the locals' current values.
  - It is followed only by its block's `jump`, which the verifier enforces.
  - It clobbers every allocatable register, so the prologue saves every callee-saved register. This is Cranelift's `try_call` model, and it gives the catching frame's callers their registers back.
  - `Throw` and `ThrowReference` are terminators.
- **Landing pads.** Each (site, clause) gets its own split edge block. It receives the payload through `hostScratch`, whose capacity covers the store's largest tag arity, not just the largest host signature. It reloads `InstanceContext` from `contextSlot`, every `ContextValueTable` row the function reads (memory base and bound, table views) and the dispatch view, then jumps to the label. A catch whose label is a `loop` polls `PollSite::LoopBackEdge` first, as the reference does for that branch.
- **Throw.** The stub `Throw(tag)` calls `Store::addException`, whose sweep walks the stack maps, and then unwinds.
- **The unwinder** (`execution::unwind`):
  - walks the fp chain from `ExecutionState::exitFramePointer/exitReturnAddress`;
  - binary-searches each return address's `ExceptionSite`;
  - matches clause tags through each frame's own instance (its `contextSlot` → `InstanceContext::tags`), never the thrower's;
  - counts items through `runtime::UnwindItems`, which is hoisted from the fast interpreter and shared with it;
  - releases each logically discarded frame's depth and stack charge. A `Discarded` site (D7) is popped physically only: it has no labels, no frame item, no second release, and its handlers never catch;
  - writes `ExecutionState::resume{fp, sp, pad, physicalFrames, logicalFrames}` and returns `StubStatus::Resume`. `physicalFrames` counts native frames, the CET `incssp`/GCS `gcspopm` count, `Discarded` ones included. `logicalFrames` counts Wasm frames released.
- **Resume.** Generated code pops `physicalFrames` from the shadow stack (P7's `ShadowStackRow`, extended with a pop-N sequence), sets `fp`/`sp`, and jumps.
- **Uncaught and host-crossing exceptions.** An uncaught exception becomes `pending = Thrown` and leaves through the trap exit. When a host returns `Thrown`, `CallHost` unwinds from the `CallDispatched` site that took the host path.
- **Sites.** Site tables cover every call site when the feature is in the set. That means every `CallDispatched` return address too: a call to an import may reach another module's compiled code, which throws through it and sweeps under it. The one exclusion is `hostCallPath`'s inner `CallHost` stub call (until P20a; see Dependencies).
- Functions are not inlined, so one Wasm frame is one native frame; a future inliner must add virtual frames.
- **Payload delivery** (*amended 2026-12-10, P5b Tasks 14 and 15, shared core*). Where a clause catches, `execution::unwind()` writes its landing pad's values to `hostScratch` before it returns `Resume`, since only the runtime still holds the exception there: the payload, one value per cell, where the clause catches by tag, then the exnref in the next cell where it hands it (`catch_ref`; a `catch_all_ref`'s in cell 0), each encoded as the stubs encode values (`runtime::encodeValue()`). The three resume paths, `Throw`, `ThrowReference` and a `CallHost` whose host threw, all reach it through the stubs' one `unwound()`. `coverHostScratch()` sizes the scratch for every tag's parameters **plus one** (`compiler::caughtScratchCellsOf()`), for every tag of the store: a clause of any module may catch a tag of any other, so no one module's `_ref` clauses could decide it, and the cost is one 16-byte cell per executor.
- **Frames without sites** (*amended 2026-12-10, same*). Site tables exist only in code compiled with `ExceptionHandling` in its features (#196), which every module of one engine shares. A frame of code compiled without it (`execution::exceptionSiteOf()` is null) has no handlers: the unwinder leaves it as a Wasm frame (its frame item counted, its depth and its own function's stack charge given back, found by its return address), never reads its context slot, and `CompiledRoots` adds no root and no opaque item for it, which is exact for roots, since validation refuses `exnref` without the feature. What it cannot reproduce is the reference's counts at such a frame: its labels at the call (Unwind items) and its locals and operands (Sweep items) are recorded nowhere. Within the api that arises only in an engine without `ExceptionHandling`, crossed by a host's exception, and only once generated code there records an exit frame; exact poll parity there needs a site (`labelDepth`, `opaqueCount`) at every call of every module, which the P5 corpus's metadata would then carry. Open for Tasks 14 and 15 to decide.
- *Rejected:* handler chains pushed at every `try_table` entry; a pending-flag test after every call; C++ exceptions.
- *Amended 2026-12-10 (P5b Task 15, arm64):*
  - **Exception edges at the machine level.** A call or throw with exception edges gives its block one `machine::EdgeKind::Exceptional` edge per clause to its landing pad (the pad's only predecessor), beside the jump's normal edge (split where its target has other predecessors). Its clobber is `ClobberScope::Everything`, so every value a pad reads is in a slot at the call; the allocator reads an exceptional edge's sources at that instruction (`machine::exceptionSourceOf()`), never at the terminator, and places its moves at the pad's entry. A pad's offset is recorded per site in edge order (`CodeBuffer::recordLandingPad()`).
  - **Landing pads on arm64** start with `bti j` where the row pads (P6's `JumpTarget` placement), then `ldr x27, [x29, #16]`, before the edge's moves.
  - **Resume on arm64:** `cmp w0, #2; b.ne pending`; `ldr w17, [x28, #resume.physicalFrames]`; P7's GCS row's new `pop` sequence (`ArmGcsPop`: `chkfeat`-guarded `gcspopm` once per frame); `ldr x16, sp; mov sp, x16; ldr x29, fp; ldr x17, pad; br x17` (BTYPE 01).
  - **Frames without sites:** decided as #196 left them: the walk leaves such a frame without handlers. The unwinder now tells site tables by their presence (`CompiledCode::exceptionSites` empty), as the translation decides them by the features or the module's own use.
- *Amended 2026-12-11 (P5b Task 14, x86-64):*
  - **Exception edges at the machine level** are Task 15's, shared; a pad the passes threaded away gets a split block of its own, as on arm64.
  - **Throw sites on x86-64.** `throw` stores its payload to `hostScratch`, one cell a value (a Ref's two words, any other value zero-extended in word 0), then calls `Throw` of its tag, `throw_ref` calls `ThrowReference` of its exnref, each a `CallStub` whose call is the site, then `Pseudo::ThrowExit`, a terminator that jumps to the resume sequence's test: a throw's stub never returns `StubSucceeded`.
  - **Landing pads on x86-64** start with `endbr64` (on every row, as a function's entry does: a NOP where IBT is off), then `mov r14, [rbp − 8]`, before the edge's moves. A pad always emits its entry, so no jump ever falls through to the block after it.
  - **Resume on x86-64:** `cmp rax, 2; jne <pending exit>`; `mov eax, dword [r15 + resume.physicalFrames]`; P7's CET row's new `pop` sequence (`IntelCetPop`: nothing where `rdsspq` reads 0 or for no entry, else `incsspq` at most 255 entries at a time); `mov rbp, [r15 + resume.framePointer]`; `mov rsp, [r15 + resume.stackPointer]`; `mov rax, [r15 + resume.landingPad]; jmp rax` (an IBT-tracked jump, which the pad's `endbr64` accepts). One per function, after its body's out-of-line paths, in its range.
  - **Roots on x86-64.** A root's register must have one definition, whose store writes its root cell (`machine::verifyRootCells()`): x86-64's two-address forms and a Ref read from a cell define a register more than once, so the selection binds a root to a copy of one definition (`mov`), which the allocator coalesces where it can.

### D16: Per-site stack maps

- **Sites:** every `Call`, `CallIndirect`, `CallReference` and `CallDispatched` (calls to imports included), every `Throw`, and every `Discarded` host site (D7), keyed by the return-address offset. Only `hostCallPath`'s inner `CallHost` call is excluded, since no sweep runs under a host before P20a.
- **Roots and counts.** Each safepoint carries:
  - `Roots`: every `exnref` in the reference's root set (all locals, plus the operands below the arguments or payload), dead ones included, in both modes;
  - `opaqueCount`: the rest. A constant-null exnref counts as opaque.

  Only `exnref` can hold an exception without GC, so the visit count equals the reference's.
- **Cells are spill slots.** A root-set `exnref`'s root cell is its own one-word RefWord spill slot (fp-relative), reserved while the value is in the reference's root set, dead or not. A local is written to its cell at `local.set`/`local.tee` and at entry, and an operand at its definition, so a safepoint adds no stores. Values not in a root set are allocated as in P5.
- **Record:** `StackMapEntry{uint32_t codeOffset; uint32_t firstSlot; uint32_t slotCount; uint32_t opaqueCount;}` over `std::vector<int32_t> stackMapSlots` (all one form, the RefWord), sorted.
- **Spill range.** `FrameDescription` gains `spillOffset` and `spillBytes` (fp-relative, from `FrameLayout`), answering P20's ask 4. P8's loader checks every slot against it.
- **Root source.** `execution::CompiledRoots` decodes the cells with P5's RefWord decoder and adds the opaque count.
- *Why spill slots:* exceptions never move, no second copy is stored, and the cost is about zero outside handlers.
- *Rejected:* live-only roots in Production (lane 2 would diverge at `ExceptionLimitExceeded`); separate root cells copied at each safepoint (one store per root per call).

### D17: Exit frame recording

`ExecutionState` gains `exitFramePointer` and `exitReturnAddress`. Generated code writes both before every `Settles::Yes` stub call, `CallHost` included, using `lea` or `adr` for the return label.
- **Nesting.** A host function may re-enter guest code. Every entry adapter saves the outer `exitFramePointer`/`exitReturnAddress` on entry and restores them on every exit (return, trap exit, uncaught `Thrown`), so a walk after the inner invocation returns still starts at the outer exit.
- *Amended 2026-12-10 (Task 13):* `CompiledExecutor::enter()` saves and restores the outer exit frame (`execution::ExitFrameScope`), not the entry adapters. Every invocation of compiled code, nested ones included, enters through `enter()`, and every way it ends comes back through it (a return, and the trap exit, an uncaught `Thrown` among them), so one scope there covers each case the adapters would each have had to; the adapters stay free of it. Task 14 adds no second copy to the adapters.
- *Amended 2026-12-11 (P5b Task 14, x86-64):* only the stub calls that may walk the frames record the exit frame, `Throw`, `ThrowReference` and `CallHost` (a sweep runs only under them), and only in code that records sites (a function with safepoints), so P5's code compiled without exception handling stays byte-identical. A dispatched call's host path records the in-line call's return address (its site) as the exit, as D15 says it unwinds from there; a host tail call's `CallHost` records its own, a `Discarded` site. On x86-64: `lea rax, [rip + <return>]; mov [r15 + exitReturnAddress], rax; mov [r15 + exitFramePointer], rbp`, right before the stub table's load into rax, and a status other than `StubSucceeded` goes on to the resume sequence's test rather than straight to the pending exit.
- *Rejected:* C++ `__builtin_return_address`/`_ReturnAddress()`. Both exist (MSVC has `_ReturnAddress()`), but on arm64 with PAC they yield the signed LR of the stub's caller, which the walker would have to authenticate against an unknown modifier.
- *Amended 2026-12-10 (P5b Task 15):* only the stub calls that may walk the frames record the exit frame: `Throw`, `ThrowReference` and `CallHost` (a sweep runs only under them), and only in code that records sites, so P5's code stays byte-identical. A dispatched call's host path records the in-line call's return address (its site) as the exit, as D15 says it unwinds from there; a host tail call's `CallHost` records its own, a `Discarded` site. On arm64: `adr x17, <return>; stp x29, x17, [x28, #exitFramePointer]` before the call. Nothing else pays: in a module of an engine with the feature but no exception handling of its own, a direct call and a dispatched call's in-line path are unchanged (Arm64Exceptions.noHostPathNoCost holds the core suite's import-free modules byte-identical); a host call executes 2 more instructions (the pair above), and each function with a host path carries 15 more words out of line (its resume sequence), 17 in all, measured on an M1 (2 µs per host call either way, within noise; Wasm-to-Wasm calls 4.3 ns either way). *Owner ruling 2026-12-11: accepted* (#206): the 2 instructions per host call, in an engine with the feature, are the one cost exception handling adds outside a throw; D15's "no cost on the normal path" holds for every compiled-to-compiled call. Each stub that records an exit spends it when it returns (zeroes the pair), so code that records none, a module compiled without the feature, never meets a pair naming a frame that has returned: its host's exception leaves as Thrown.

### D18: The walker finds modules through `execution::CompiledCodeIndex`

It is executor-owned: a sorted `{begin, end, CompiledCode const*}` list, appended in `prepareInstance`.
- A return address inside an entry adapter ends the walk; any other unknown address is an `ISOLINE_INVARIANT` failure.
- A frame of code without site tables is walked like any other; what the unwinder and the roots make of it is D15's ("Frames without sites").
- arm64 return addresses are stripped through P7's `platform` helper (`xpaclri`).
- *Rejected:* P7's `CodeRegistry` (guard mode only; built for async-signal use).

### D19: Artifact format

Each PR adds its `CompiledCode` members as P8 payload rows and sets `ObjectFormatVersion` to master's version + 1 at its rebase; no absolute number is planned. Loader validation:
- sites and stack maps sorted, unique, and inside `FrameDescription` ranges;
- landing pads inside the same function;
- every handler's `parent < index` (so the chain is acyclic and walks iteratively);
- every clause, tag, `labelDepth`, landing-pad and stack-map index in bounds;
- slots inside the function's spill range (`spillOffset`, `spillBytes`);
- pools inside data ranges.

### D20: The performance bar blocks the merge per cell

- **Cells:** (guest, architecture), for each guest using a P5b feature. *Amended 2026-12-08:* SIMD guests on x86-64 have two cells, one per tier (D28).
- **Rule (P4's):** ratio plus A/A spread ≤ 1.00 against Wasmtime at the lock's pin, with all features on, Production mode, Spectre on in both, and P5's flag-table row.
- **Baseline.** P5b measures against the same like-for-like baseline P5 uses: the `wasmtime` runner row of `scripts/benchmark.py` (explicit bounds checks, signals-based traps kept on because Wasmtime refuses heap Spectre masking without them), with `wasmtime.flags.p5b-features` of `scripts/tools.lock` added. Those two are the source of truth for the flags; this page does not repeat them. P5 itself is currently at 1.74× Wasmtime by instructions and still in tuning; P5b's cells are judged on their own, and the no-regression rule below covers P5's.
- **Machines:** the reference machine for x86-64 (an AMD Ryzen 9 9950X3D: Zen 5, Linux). For arm64, Task 0b names one machine per cell, either the owner's Apple Silicon or `ubuntu-24.04-arm` (A/A rule), and the cell is always measured there. An unmeasured cell counts as not met. *Amended 2026-12-09:* every arm64 cell is measured on Linux arm64 CI (Rulings log). *Amended 2026-12-14 (owner ruling, [rulings/p5b/2026-12-14-arm64-cells-counted-by-instructions.md](rulings/p5b/2026-12-14-arm64-cells-counted-by-instructions.md)):* there, every arm64 cell is judged by its callgrind instruction count, as x86-64's are; wall clock is published beside it and decides nothing.
- **Frozen kernels.** Task 0b freezes the `.wat` kernel sources and records their hashes in `benchmarks/guests.lock`. Tuning never edits a kernel.
- **Floor:** each feature guest runs no slower compiled than on the fast interpreter.
- **No regression** on existing cells, judged by `baseline-instructions.json`.
- A miss is tuned within the PR (owner rulings of 2026-11-28 and 2026-11-30). Arm64 cells blocking is stricter than P20 D13; the owner may relax it.
- **Guests** (pinned in Task 0b):
  - `.wat` kernels in `benchmarks/sources/{simd,exceptions,tailcall,references,wide}/`:
    - SIMD: `simd-matmul-f32`, `simd-mandelbrot`, `simd-memchr`, `simd-fir`, `simd-transpose-shuffle`, `simd-relaxed-madd`, `simd-relaxed-dot`;
    - exceptions: `eh-deep-throw`, `eh-no-throw`;
    - tail calls: `tailcall-threaded-interpreter`, `tailcall-mutual`;
    - typed references: `callref-dispatch`;
    - wide arithmetic: `wide-bignum-mul`.
  - Sightglass `blake3-simd` and `intgemm-simd`, built against P4's shim.
  - A C++ `-fwasm-exceptions` (exnref) guest.

### D21: The fuzz campaign gates each PR's merge

, for that PR's features.
- **Hours:**
  - ≥ 100 CPU-hours each for reference × compiled x86-64, lane 1 and lane 2. *Amended 2026-12-08 for P5b-c:* each lane's hours are split over forced tiers (D27): lane 1 40 h AVX-512, 30 h AVX2, 15 h SSE4.1, 15 h SSE2; lane 2 50 h AVX-512, 50 h AVX2;
  - ≥ 100 CPU-hours for reference × compiled arm64, lane 1, on native arm64 runners;
  - 10 CPU-hours of `isoline_compile_fuzzer`;
  - no open finding.
- **Generator.** `ModuleGenerator` gains `RelaxedOperands{Any, Unambiguous}` (lane 2 uses `Any` with D14's choice index), vector lanes in `NanPolicy::Canonicalize`, and mutual-tail-call and deep-handler shapes.
- **Lane 2 on V128 values.** A difference is `NanPayload` only if, under the f32x4 or f64x2 view, every differing lane is NaN on both sides.
  *Amended 2026-12-09:* and the reference's lane is a canonical NaN (either sign) ([ruling](rulings/p5b/2026-12-09-lane-2-vector-nan-lanes-need-a-canonical-reference.md)).
- **Findings** go to `tests/differential/regressions/`, plus a unit test.
- **Record:** `fuzz-campaign.py` or `tests/fuzz/campaigns/p5b-{a,b,c}.json`. Local campaigns follow `docs/fuzzing.md` (no campaign on the owner's machines between 22:00 and 08:00).

### D22: New `CompileLimits`

, hashed by P8:

| Limit | Default | Error |
|---|---|---|
| `maxExceptionEdges` per function | 4'000'000 | `TooManyExceptionEdges` |
| `maxStackMapSlots` per function | 16'000'000 | `TooManyStackMapSlots` |
| `maxRootCells` per function | 100'000 | `TooManyRootCells` |
| `maxConstantPoolBytes` per module | 16 MiB | `ArtifactTooLarge` |

- `maxRootCells` counts the root-set spill slots per function.
- The artifact cap gains 16 bytes per stack-map entry and 4 bytes per slot.
- Arena weights are remeasured in Tasks 8, 16 and 27.

### D23: Where AVX-512 pays for 128-bit Wasm SIMD

(added 2026-12-08). Wasm SIMD is 128-bit, so AVX-512 helps through EVEX on XMM (AVX-512VL) and through new instructions, never through width. Compiled code emits only 128-bit EVEX (`L'L = 00`), which runs at Intel's licence-0 frequency; no 256- or 512-bit instruction is ever emitted (a scan test enforces it).
- **Single-operation rows (Task 23b).** "Before" is the Cranelift-form count at the best non-AVX-512 tier (D13), constant loads excluded; "Needs" always includes `Avx512F` + `Avx512Vl`.

  | Wasm operation | Before | AVX-512 lowering | After | Needs also |
  |---|---|---|---|---|
  | `i64x2.mul` | 8 (`pmuludq`×3, `psrlq`×2, `psllq`, `paddq`×2) | `vpmullq` | 1 | `Avx512Dq` |
  | `i64x2.abs` | 3 (`vpxor`, `vpsubq`, `vblendvpd`) | `vpabsq` | 1 | — |
  | `i64x2.shr_s`, constant count | 3–4 (`psrad`, `psrlq`, blend) | `vpsraq imm` | 1 | — |
  | `i64x2.shr_s`, variable count | 5 + count setup | `vpsraq xmm` | 1 + count setup | — |
  | `i8x16.popcnt` | 7 (Mula: `pand`, `psrlw`, `pand`, `pshufb`×2, `paddb`, LUT) | `vpopcntb` | 1 | `Avx512Bitalg` |
  | `f32x4.convert_i32x4_u` | 8 | `vcvtudq2ps` | 1 | — |
  | `f64x2.convert_low_i32x4_u` | 2 + two pool constants | `vcvtudq2pd` | 1 | — |
  | `i32x4.trunc_sat_f32x4_u` | 12 | `vmaxps` against zero (NaN and negatives → +0), `vcvttps2udq` (overflow → 0xFFFFFFFF = saturation) | 2 | — |
  | `i32x4.trunc_sat_f64x2_u_zero` | 6 | `vmaxpd` against zero, `vcvttpd2udq` | 2 | — |
  | `i32x4.trunc_sat_f32x4_s` | 7 | `vfixupimmps` (NaN → +0), `vcmpps k1, ≥2³¹`, `vcvttps2dq`, `vpternlogd{k1}` (NOT turns 0x80000000 into 0x7FFFFFFF) | 4 | — |
  | `i32x4.trunc_sat_f64x2_s_zero` | 4 | `vfixupimmpd`, `vminpd`, `vcvttpd2dq` | 3 | — |
  | `f32x4.min/max`, `f64x2.min/max` | 7 | `vrangeps`/`vrangepd` (signed-zero order and NaN propagation per its immediate) | 1 | `Avx512Dq` |
  | `v128.bitselect` | 3 (`pand`, `pandn`, `por`) | `vpternlogq 0xCA` | 1 (+1 copy if the destroyed input stays live) | — |
  | `v128.not` | 2 (`pcmpeqd` ones, `pxor`) | `vpternlogq 0x55` | 1 | — |
  | `*.ne`, `i64x2.le_s/ge_s` | 3 (compare, ones, `pxor`) | compare, `vpternlogq 0x55` | 2 | — |
  | `i8x16.splat`, `i16x8.splat` from a GPR | 2 (AVX2 `vmovd` + `vpbroadcast`; 3 on SSSE3) | `vpbroadcastb/w xmm, r32` | 1 | `Avx512Bw` |
  | `i32x4.splat`, `i64x2.splat` from a GPR | 2 | `vpbroadcastd/q xmm, r` | 1 | — |
  | `i16x8.bitmask` | 3 (`packsswb`, `pmovmskb`, `shr`) | `vpmovw2m k1`, `kmovd` | 2 | `Avx512Bw` |
  | `*.all_true` | 5 (`pxor`, `pcmpeq`, `ptest`, `setz`, `movzx`) | `vptestnm{b,w,d,q} k1`, `kortest`, `setz`, `movzx` | 4 | `Avx512Bw` (b/w) |
  | `i8x16.shuffle`, two distinct live sources, no cheaper `ShufflePatternTable` row | 3 (`pshufb`×2, `por`; two pool masks) | load index, `vpermi2b` | 2 (one pool mask) | `Avx512Vbmi` |
  | relaxed `i32x4.relaxed_trunc_f32x4_u` | ~8 (the saturating sequence) | `vcvttps2udq` | 1 | — (new choice: 0xFFFFFFFF on NaN/out of range) |
  | relaxed `i32x4.relaxed_trunc_f64x2_u_zero` | ~5 | `vcvttpd2udq` | 1 | — (same choice) |
  | relaxed `i32x4.relaxed_dot_i8x16_i7x16_add_s` | 3 (`pmaddubsw`, `pmaddwd` ones, `paddd`) | `vpdpbusd` | 1 | `Avx512Vnni`, or VEX `AvxVnni` (preferred: shorter) — new choice: no i16 intermediate saturation |

- **Fusion rows (Task 23c)**, multi-node patterns in `Selection.def`'s Pattern column:
  - `i32x4`/`i64x2` `or(shl(x, c), shr_u(x, w−c))` with constant `c` → `vprold`/`vprolq` (3 → 1). blake3's 12- and 7-bit rotations.
  - Bitwise trees of `and`/`or`/`xor`/`andnot`/`not` over at most three distinct leaves, interior nodes single-use → one `vpternlogd`; the immediate is computed by evaluating the tree on 0xF0/0xCC/0xAA, never tabled (2–4 → 1).
  - `i32x4.add(i32x4.dot_i16x8_s(a, b), c)` → `vpdpwssd` (2 → 1; exact, both wrap). `AvxVnni` or `Avx512Vnni`.
- **Do not pay** (no rows):
  - `vpminsq`/`vpmaxsq`: Wasm has no `i64x2.min/max`.
  - `vcvtqq2pd`, `vcvtuqq2pd`, `vcvttpd2uqq`: Wasm has no i64x2 ↔ f64x2 conversion; the u32 conversions above use `vcvtudq2p{s,d}`.
  - `i8x16.swizzle`: 2 either way (`paddusb` 0x70 + `pshufb` vs `vpcmpub k` + `vpshufb{z}`); `vpermb` ignores Wasm's out-of-range-is-zero rule.
  - One-source shuffles: `pshufb` is already 1.
  - Narrow (`packss*`/`packus*`, 1) and extend (`pmovsx`/`pmovzx`, 1; high halves 2): `vpmov*` narrows one source with truncation, which is no shorter.
  - Relaxed `madd`/`nmadd`: FMA3 VEX is already 1; EVEX adds only broadcast.
  - Relaxed `laneselect`: `vpblendvb` is already 1 (ternlog would save a µop on Intel only).
  - `any_true` (3), `i8x16`/`i32x4`/`i64x2` `bitmask` (1), `pmin`/`pmax` (1), `q15mulr_sat_s` (3, no EVEX form), integer `min`/`max`/`avgr`/`abs` (1), rounding (`roundps` 1 = `vrndscaleps` 1).
  - `f32x4`/`f64x2` `abs`/`neg`: 1 with a pool constant; a broadcast would only shrink the pool.
  - Deterministic NaN canonicalization: 2 under AVX (`vcmpunordps`, `vblendvps`), 2 with a k-mask.
  - `i8x16` shifts: AVX-512 has no byte shifts (GFNI would; open question for the owner, not planned).
- Every "pays" row is kept only if its executed corner tests pass (the phase issue's *Review focus* 6 and 11: vector float corners, the AVX-512 tier). A row whose instruction's corner semantics turn out not to match (`vrangeps` is the riskiest) is dropped and its operation keeps the AVX2 sequence; the PR description records it.
- *Rejected:* 256/512-bit lowering of 128-bit operations (no gain, licence-1 risk on Intel); masking every comparison into k-registers (Wasm masks are v128 values, so a k-mask costs a `vpmovm2*` back).
- *Amended 2026-12-09:* the `i32x4.relaxed_dot_i8x16_i7x16_add_s` row may not compute `vpdpbusd`'s unsaturated sum (choice 3), which is no result of the normative text: every pair sum saturates to i16. A VNNI row needs a sequence that saturates each pair sum ([ruling](rulings/p5b/2026-12-09-relaxed-simd-deterministic-profile-is-the-texts.md), [finding](rulings/p5b/2026-12-09-relaxed-simd-choices-against-the-text.md)).

### D24: An EVEX encoder in the existing data-driven style

(added 2026-12-08).
- `Encodings.def` gains an EVEX column beside D10's VEX column, on the same row: `map` (0F/0F38/0F3A), `pp`, `W`, a `vvvv` role, the tuple type, the broadcast element size (none/32/64), and whether the row may take an opmask and zeroing. `L'L` is always 00 (D23).
- The 4-byte prefix (`62`, P0 `R X B R' 0 m m m`, P1 `W vvvv 1 pp`, P2 `z L'L b V' aaa`) is built in one function from the row and the operands; `R'`/`V'` and `X` (as the B extension for register operands) are inverted like VEX's `R`.
- **disp8·N.** One `EvexTupleTable` row per tuple type (Full, Half, FullMem, Tuple1Scalar, Tuple2, HalfMem, QuarterMem, Mem128) gives N for (128-bit, broadcast, element size). A displacement that is a multiple of N with quotient in [−128, 127] takes disp8, everything else disp32.
- **Prefix choice per instance, not per row.** The encoder emits VEX when the row has a VEX form, every register is below 16, and the instance uses no mask, zeroing or broadcast; otherwise EVEX. A row without an EVEX form given xmm16–31 is a `MachineVerifier` error, and the encoder asserts it.
- **Opmask** registers k1–k7 are encoded in `aaa`; k0 never appears as a mask.
- **Oracle.** `llvm-mc` with D10's `-mattr` plus `+avx512f,+avx512vl,+avx512bw,+avx512dq,+avx512vbmi,+avx512bitalg,+avx512vnni,+avxvnni`, through the same `check-encodings.py` and `EncodingSamples.cpp` route VEX uses. Samples cover xmm0, 7, 8, 15, 16, 23, 24 and 31 in every role, k1 and k7, `{z}`, `{1to4}`/`{1to2}`, and the disp8·N edges (`127·N`, `128·N`, `N+1`).
- *Rejected:* a separate `EvexEncodings.def` (two rows for one instruction drift apart); always-EVEX under AVX-512 (one byte longer per instruction, no gain).

### D25: Selection by tier, through `Requires` sets

(added 2026-12-08).
- **Tiers:** SSE2 → SSSE3 → SSE4.1/4.2 → AVX/AVX2(+FMA) → AVX-512 (`F`+`Vl`+`Bw`+`Dq`) → AVX-512 full (+`Vbmi`, `Bitalg`, `Vnni`). `AvxVnni` is a VEX feature beside them.
- **Selection** stays P5's rule, made exact: `Selection.def`'s `Requires` column becomes a `CpuFeatures` set (Task 20), and the selector takes the first row in table order whose Pattern matches and whose `Requires ⊆ CompileConfig`'s features. AVX-512 rows sit before the AVX2 row of the same operation; the baseline row stays last. No `if` on a feature anywhere in lowering; a scan test refuses `contains(CpuFeature::` outside the selector and the probe.
- **`SimdTierTable`** (data, one row per tier: name, `CpuFeatures`) is what the tests, the fuzz campaign and the benchmarks mask the probe to. It is not consulted by selection.
- **CpuFeature rows.** P21b's `Avx512F`, `Avx512Bw`, `Avx512Vl` and `AvxVnni` (784f8706e) are used as they are. P5b appends `Avx512Dq`, `Avx512Vbmi`, `Avx512Bitalg` and `Avx512Vnni`, after its own `Ssse3`/`Fma` (D10), with C mirror rows if P17a has them. The probe reports an AVX-512 feature only when XCR0 bits 1, 2, 5, 6 and 7 are all set (P21b's probe and XCR0 mask `0b1110'0110`; P5b adds the CPUID leaf-7 bits for its appended rows under the same mask). `CpuFeatureCount` must stay ≤ 32 (`CpuFeatures` is a `uint32_t`); master's 10 + P21b's 4 + P5b's 6 = 20.
- **Implications are a table.** `CpuFeatureImplicationTable` (`Avx512Vl ⇒ Avx512F`, `Avx512Bw ⇒ Avx512F`, `Avx2 ⇒ Avx`, …): an injected set that breaks a row is refused by `Compiler` with a named `CompileError::InconsistentCpuFeatures`, so a masked tier can never select a row it cannot run. If P21b already has such a table, its rows are extended.
- **Key and identity.** `EngineIdentity::cpuFeatures` (`std::optional<CpuFeatures>`) is already hashed whole, so the new bits take part with no format change; P8's loader refuses an artifact whose features are not ⊆ the host's (`extendsOnly`). Task 23a tests both for an AVX-512 row.

### D26: xmm16–31 are allocated; k-registers are not

(added 2026-12-08).
- **xmm16–31: yes**, when the features contain `Avx512F` + `Avx512Vl`. The Float class (D4) grows from 16 to 32 registers for that compilation. *Why:* blake3, intgemm and matmul kernels keep 16+ live vectors and spill at 16; Cranelift allocates only xmm0–15, so this is a margin Wasmtime does not have.
  - *Amended 2026-12-13 (Task 23d, #99):* "`Avx512F` + `Avx512Vl`" becomes `Avx512F` + `Avx512Vl` + `Avx512Bw` + `Avx512Dq`, the AVX-512 tier's set (`x86_64::UpperVectorFeatures`): a value in xmm16–31 makes the encoder take the EVEX form of every VEX row that reads it, and those forms of the shared rows need BW (`vpaddb`) or DQ (`vxorps`), so F+VL alone could emit an instruction the CPU lacks. Every CPU with VL has BW and DQ, so no real host loses the registers.
- **Allocator cost.** Rows without an EVEX form (`vpblendvb`/`vblendvp*`, `vptest`, `vpmovmskb`/`vmovmskp*`, `vcmpps`/`vpcmpeq*`/`vpcmpgt*` with an XMM result, `vroundps`, the SSE4.1 `xmm0`-fixed blends) mark their operands with a `RegisterSubset::Low16` constraint, a generalization of the existing fixed-register constraints. Linear scan prefers a low register for an interval with any Low16 use, and otherwise inserts a copy at the constrained use, as it does for fixed registers. Each `Selection.def` row derives the constraint from its `Encodings.def` row (EVEX column empty → Low16), so it is data, not a list.
- **ABI cost: none in prologues.** xmm16–31 are caller-saved under SysV and Microsoft x64 (Windows UNWIND_INFO cannot even describe saving them), and D4's `WasmInternal` preserves no V128. `ConventionRow`s gain rows 16–31 with `preservedWidth::None` in all three conventions. Values live across a call are spilled, as for xmm0–5 on Windows today. The host boundary is unchanged (stubs are word-only).
- **k-registers: no allocation.** Wasm SIMD has no mask type; masks are v128 values, so a k value never outlives the row that makes it. A row that needs one uses k1 (k2 if two) as declared row-internal scratch clobbers; k0–k7 are caller-saved under both ABIs. The `MachineVerifier` refuses a k-register live across a row boundary.
- *Rejected:* a separate vector class aliasing Float (D4's reason); allocating k-registers (no Wasm value lives in one).

### D27: Every tier is executed and fuzzed; CI without AVX-512 skips with a reason; Intel SDE covers it in CI

(added 2026-12-08).
- **Executed tests** iterate `SimdTierTable`. Each row runs every operation's kernel test with the probe masked to that tier; a tier the host lacks is `SKIP`ped with the missing features named, and the skip count is printed. The reference host (Zen 5: F, VL, BW, DQ, VBMI, BITALG, VNNI, AVX-VNNI, GFNI) executes every tier, so no row is ever skipped locally.
- **Scan tests** on the generated code of each masked tier: no EVEX (`62` prefix) below the AVX-512 tier, no EVEX with `L'L ≠ 00` anywhere, no xmm16–31 or k-register in code for a tier without `Avx512F`.
- **Differential fuzzing under a forced tier.** Lane 1 runs at each of SSE2, SSE4.1, AVX2 and AVX-512 full; lane 2 at AVX2 and AVX-512 full, with the reference fixed at the choice index each tier's production row records (D14). Hours per D21.
- **Intel SDE: yes.** On the Zen 5 host a leaked EVEX instruction in AVX2-tier code still runs, so only SDE's chip check (`sde64 -hsw`) can prove that tier clean by execution; `sde64 -icx` executes the AVX-512 tier on CI runners without AVX-512 (GitHub's x64 runners vary between EPYC without AVX-512 and parts with it). One CI job, `x86-simd-tiers-sde`, runs the `[simd]`-tagged executed tests and `spec simd/* relaxed-simd/*` under both, Release build only. SDE is pinned in `scripts/tools.lock` (`sde.*`, by Task 0a; `scripts/fetch-tools.py --tool sde` fetches it) and downloaded, cached, never vendored. If Task 0a finds its licence forbids CI download, the job is dropped and the scan tests carry the AVX2-tier proof alone; the owner is told.

### D28: AVX-512 performance cells

(added 2026-12-08).
- Each SIMD guest gets two x86-64 cells on the reference machine (Zen 5), both blocking under D20's rule:
  - **AVX-512 tier:** Isoline at full features against Wasmtime at its host defaults. Wasmtime's `cranelift-native` already enables `has_avx512{f,vl,dq,bitalg,vbmi,vnni}` on this host, so this is Cranelift's AVX-512 lowering.
  - **AVX2 tier:** Isoline with the probe masked to the AVX2 tier against Wasmtime with its `has_avx512*` and `has_avx_vnni` Cranelift flags off: the row `wasmtime.flags.avx2-tier` of `scripts/tools.lock`, which is the source of truth (Cranelift has no `has_avx512bw`). This keeps the bar for the many x86 machines without AVX-512.
- **What Cranelift does** (wasmtime `9b997f9b8f`, `cranelift/codegen/src/isa/x64/lower.isle`): AVX-512 in seven lowerings only — `vpsraq` (`i64x2.shr_s`), `vpmullq` (`i64x2.mul`), `vpabsq` (`i64x2.abs`), `vpopcntb` (`i8x16.popcnt`), `vcvtudq2ps` (`f32x4.convert_i32x4_u`), `vpermi2b` (two-source shuffles), and EVEX `vpdpbusd` for the widening i8 dot tree when the VEX AVX-VNNI form is absent. It allocates xmm0–15 only, uses no k-registers, no `vpternlog`, no `vrange`/`vfixupimm`, no `vcvttp*2udq`, no EVEX splats and no rotates. The bar is therefore Cranelift's set; D23's other rows and D26's registers are where Isoline may exceed it.
- *Amended 2026-12-13 (owner ruling, [rulings/p5b/2026-12-13-avx512-cells-counted-by-sde.md](rulings/p5b/2026-12-13-avx512-cells-counted-by-sde.md)):* a cell callgrind cannot count, the AVX-512 tier above, is counted by Intel SDE's `sde64 -icount` on both sides, and D20's rule decides it on those counts. Wall clock is published beside it and decides nothing.
- **Kernels.** Three `.wat` kernels join D20's SIMD set, frozen with hashes in Task 0b before Task 23a: `simd-i64-arith` (`i64x2.mul`/`abs`/`shr_s`), `simd-popcount` (`i8x16.popcnt` + `bitmask`), `simd-convert-unsigned` (`convert_i32x4_u`, `trunc_sat_*_u`). Sightglass `blake3-simd` and `intgemm-simd` measure D23's fusion rows and D26's registers.


### D29: Owner rulings on the AVX-512 open questions

(added 2026-12-08, owner: "go with your recommendations").
- **GFNI byte shifts: yes.** `i8x16.shl`/`shr_s`/`shr_u` with a constant or a variable count lower to `vgf2p8affineqb` (matrix per shift count from a constant-pool table), 3–5 → 1 instruction. `CpuFeature::Gfni` joins the feature rows (CPUID.7.0:ECX bit 8) and the `Requires` sets; the row needs `Gfni` plus `Avx` (VEX form) or `Avx512Vl` (EVEX form, for xmm16–31). Its own executed and scan rows in `SimdTierTable`, a mutation (wrong matrix for count 7), and the `simd-i8-shift` kernel join D28's frozen set. Task 23b carries it.
- **Intel SDE: yes, nightly only.** The `x86-simd-tiers-sde` job (D27) runs on a schedule and on `workflow_dispatch`, not on every PR, to keep PR CI fast; a red nightly blocks the next merge that touches `compiler/x86_64/` until it is green again. SDE is downloaded from Intel at a pinned version and checksum, cached, never committed.
- **AVX2-tier cells block the merge: yes** (as D28 already says).
- **AVX10.2: out of scope** until hardware to execute it is available; Out of scope says so.


## P20's asks: answers

P5b's spelling wins; P20 Task 22 adapts.


1. **The record shape.** `StackMapEntry{codeOffset, firstSlot, slotCount, opaqueCount}`, all `uint32_t`, over `std::vector<int32_t>` fp-relative slot offsets, in `CompiledCode::stackMaps`, sorted by return-address offset.
   - The counts are 32-bit because 50'000 locals plus operands exceed `uint16_t`.
   - `opaqueCount` is in every entry, because the sweep charges by visit.
   - With nulls normalized (D3) every compiled root is a one-word RefWord, so P20's `StackMapSlot`/`SlotForm` is not needed. If P20b needs a second form, it adds the column.
2. **Callee-saved registers.** At a safepoint every root sits in its spill slot (its root cell), never only in a callee-saved register. P5b does not share root-set slots between operands. P20b adds the safepoint redefinitions for moving collection.
3. **Exit frame pointer and return address.** `ExecutionState::exitFramePointer` and `exitReturnAddress`, written before every `Settles::Yes` stub, `CallHost` included, and saved and restored per nested invocation.
4. **Spill range.** `FrameDescription` gains `spillOffset` and `spillBytes` in P5b-b (Task 12), and P8's loader checks every slot against it (Task 17).
5. **Spill form.** Compiled frames use `RootEncoding::ReferenceWord`; host scratch cells use `RawValueCell`. `TwoWordReference` is unused.
6. **`Discarded` sites** report zero roots and zero opaque items.
7. **v128 GC fields.** Whichever of P5b-c and P20b lands second owns the compiled `v128` struct and array field accesses.

## File structure

Paths are under `src/isoline/` unless they start with `tests/`, `benchmarks/`, `scripts/` or `docs/`; the numbers are the tasks that touch them.


```
runtime/Value*.cpp, ConstantExpression.cpp, Instantiate.cpp, reference/, interpreter/ (SlotCodec, Lowering), api/Store.cpp, c/   null normalization (1)
compiler/CompileConfig.hpp, CompileLimits.hpp, CompileError.*      features, caps          (2, 11, 12, 18)
compiler/FeatureSupport.*                                           per-feature flips       (3, 4, 7, 15, 26)
compiler/ContextLayout.hpp                                          exit/resume, tags, contextSlot, golden (5, 10)
compiler/CompiledCode.hpp, StackMaps.hpp/.cpp, FrameDescription.hpp wideValues, contextReload, sites, handlers, pads, maps, spill range, pools
compiler/intermediate/Operation.hpp, Operations.def, SimdOperations.def (generated), Verifier.cpp
compiler/translation/ReferenceTranslation, TailCalls, ExceptionTranslation, VectorTranslation, RelaxedTranslation.hpp
compiler/optimization/FoldingTable.hpp
compiler/machine/FrameRule.hpp, CallingConvention.*, MachineFunction.cpp, MachineVerifier.cpp
compiler/registerallocation/SpillSlots.cpp, LinearScan.cpp
compiler/x86_64/Encodings.def, Encoder.cpp, Selection.def, Lowering*.cpp, ShufflePatterns.def, SimdTierTable.hpp (EVEX column, EvexTupleTable, Low16: 23a–23d)
compiler/arm64/Encodings.def, VectorModifiedImmediates.def, Selection.def, Lowering*.cpp, ShufflePatterns.def
execution/RuntimeStubs.*, Unwinder.*, FrameWalker.*, CompiledCodeIndex.*, CompiledRoots.cpp, CompiledExecutor.cpp, CpuFeatureProbeX86_64.cpp
runtime/Unwinding.hpp/.cpp (UnwindItems, hoisted)       numerics/RelaxedResults.hpp/.cpp
tests/differential/Comparison.cpp, tests/fuzz/ModuleGenerator.*, tests/spec/compiled-skips.txt, tests/spec/derived/
benchmarks/sources/{simd,exceptions,tailcall,references,wide}/, benchmarks/guests.lock, scripts/benchmark.py
src/isoline/cache/* (P8 rows)     docs/compiler.md, conformance.md, embedding.md, performance.md, fuzzing.md
```

## Task index

| Sub-phase | Tasks | Gate | Flips |
|---|---|---|---|
| preparation | 0a (toolchain, oracle, Wasmtime and SDE pins), 0b (guests and frozen kernels), 0c (hardware) | — | — |
| P5b-a: values and control | 1–4 (done), 5 (in progress, lands with 2–4), 6–8 | 9 | `TailCall`, `TypedFunctionReferences`, `WideArithmetic` |
| P5b-b: exceptions and stack maps | 10–16 | 17 | `ExceptionHandling` |
| P5b-c: SIMD and relaxed SIMD | 18–27, 23a–23d | 28 | `Simd`, `RelaxedSimd` |

The preparation is split by subject: Task 0a pins the toolchain (wasi-sdk, Wasmtime and its flags, `llvm-mc` and the
D10/D24 `-mattr` sets, Intel SDE); Task 0b builds and freezes the guests, D28's AVX-512 kernels included; Task 0c checks
the hardware (CPUID, CET, GCS, BTI). The transcription of the relaxed-SIMD results and their checks are part of Task 19.
Two prerequisites come with the move to trunk: landing Tasks 2–5 on `master` in one PR (Task 5 is in progress on the same
branch), and staging a feature row per target.

## Spec coverage

| Requirement | Tasks |
|---|---|
| The Wasm 3.0 and phase-4 features compiled; the same refusals on every engine | 3, 4, 7, 15, 26 (D2) |
| One value model on every engine: nulls as bottoms | 1 (D3) |
| P3's exception-roots contract; limits and interrupt latency | 10–16 |
| The spec suites on compiled code in both modes; differential lanes; relaxed choices; masked probes; row coverage; the encoding oracle | 8, 16, 19–27 (23a–23d) |
| Owner 2026-12-08: AVX-512 natively wherever it pays | 0a, 0b, 20, 23a–23d, 27, 28 (D23–D28) |
| CET, BTI/PAC and GCS at a catch and a tail call | 6, 7, 14, 15 |
| The performance bar; the cache key and artifact format | 9, 17, 28 |
| No recursion on input; deterministic code generation | 11, 12, 18, 27 |

## Out of scope


- GC (P20b extends these stack maps), including `v128` GC fields unless P5b-c lands second.
- Inlining, and the virtual frames it would need.
- ~~AVX-512, except where tuning needs a row.~~ (2026-12-08: in scope, D23–D28.) Still out: 256/512-bit vectors, k-register allocation, AVX10.2's saturating conversions and `vminmax` (no hardware to run them). GFNI byte shifts, an open question here at first, are in scope since D29 (Task 23b).
- Guest-visible stack switching.
- Threads (P21).
- Legacy pre-`exnref` exceptions (anti-goal).

## Cross-plan notes


- **All engines:** every null is stored as its hierarchy's bottom (Task 1); recorded in the cross-plan notes, 2026-11-30 (P5b).
- **P20 Task 22:** compiled roots are one-word `ReferenceWord` spill slots (no `SlotForm`), with 32-bit counts and `opaqueCount`; `Discarded` sites carry zero roots; `FrameDescription`'s spill range comes from P5b-b; host sites gain maps if P20a lands first.
- **P7:** a pop-N row in `ShadowStackRow` (CET and GCS), epilogue and link-only range records for tail calls, and the Windows single-stepping test over tail-call sequences.
- **P8:** `ObjectFormatVersion` is master's + 1 at each PR's rebase; loader checks per D19.
- **P6:** "no literal pools" is amended for V128 (one per-module pool, `adrp` + `ldr q`); x16/x17 stay encoder scratch, and the tail branch target moves in last.
- **P21:** `Ssse3`/`Fma` are appended after `CpuFeature::Lse`.
- **P17a:** mirror rows for the appended `CpuFeature` values.
- **P21b (2026-12-08):** P5b-c uses P21b's `Avx512*` rows and XCR0 probe as they land on `p21b/avx512`; P21b has `Avx512F`, `Avx512Bw`, `Avx512Vl`, `AvxVnni` (784f8706e) and no EVEX encoder (its bulk-memory tiers are hand-written `SharedCopyX86_64.S/.asm` kernels, rows of `runtime/SharedCopyX86_64Tiers.cpp`, with the zmm-vs-256 choice in `execution::ZmmFrequencyTable`). P5b appends `Avx512Dq`, `Avx512Vbmi`, `Avx512Bitalg`, `Avx512Vnni` and builds the encoder itself (D24). Those kernels must leave the upper ZMM state clean (`vzeroupper`) before returning to compiled code.

## Rulings log

Rulings made up to 2026-12-09, oldest first, kept here as history. **New rulings no longer go here:** each is a file
of its own, `YYYY-MM-DD-<slug>.md` in [`rulings/p5b/`](rulings/p5b/README.md), added by the PR that applies it, so
that tasks running in parallel never edit the same list. The README there gives the entry format.

- **2026-11-30, Task 1 on master first.** Null normalization touches only the runtime and the interpreters, and
  P20 depends on the same rule, so it merged ahead of the rest (PR #28).
- **2026-11-30, Task 1.** Decoding *checks* the invariant (a null tag must name a bottom) instead of repairing it
  silently; encoding is the only normalizer. The bottom is a column of `validate::HeapTable`, not a second table.
  Host arguments are normalized once, in `invokeChecked`, the single entry for every engine.
- **2026-12-06, Task 2 deviations accepted.** `admitModule(Store const&, ModuleCode const*)` (no module index
  exists before instantiation); no `intermediate::Type::V128` until Task 18, so `calleeSavedFor` also has a
  (class, bytes) form; `wideValues` per module (a sound over-approximation); `CompileConfig` features default to
  `compiledFeatures()`.
- **2026-12-06, Task 2 review, carried to Task 18.** `LinearScan.cpp`'s spill base is only 8-aligned (align to 16
  when any 16-byte slot exists); pass each function's `WideValues` instead of the constant; set
  `SlotLifetime::size`; use `calleeSavedFor`; an end-to-end v128 frame-bound test; `DifferentialRunner.cpp` and
  `SpecRunner.cpp` must grant `WideValues::Yes` before SIMD compiles.
- **2026-12-06, Task 3.** `CompilerSupport::Staged` and `translatedFeatures()` (now `moduleFeatures()`):
  typed-reference modules compile while `compiledFeatures()` leaves the feature out until its flip. `call_ref` emits
  no `type_id` compare (the type is static under function references).
- **2026-12-09, Task 3 review, follow-up.** `reserve()` could record a ceiling (pool + demand + fixed emission) so
  that any test driving a wide construct detects a shortfall; a policy call for production first.
- **2026-12-09, Task 4.** The fuzzer's Compiled-mode `RareEdgesDigest` follows the compiler's feature table and
  was re-pinned. Follow-up: committed regression inputs pin the generator's feature set, so that later flips do
  not drift them. Test names `Lowering.carryChainUnbroken` (x86-64) and `Arm64Lowering.carryChainUnbroken`.
- **2026-12-11, #68 (Task 4's follow-up).** Pinned generated inputs name their feature set
  (`GeneratorLimits::compiledFeatures`): `RareEdgesDigest` is generated within `RareEdgesFeatures`, P5's compiled
  features, and each committed input of `tests/fuzz/regressions/{differential,compile}` within the set
  `tests/fuzz/regressions/pinned-features.txt` names. The gate flips of Tasks 9, 17 and 28 re-pin none of them.
- **2026-12-12, #69 (Task 3's follow-up).** `reserve()` records a ceiling (`ReservationCeiling`: the pools, the
  demand, `FixedEmission`). Each later reservation, and the function's end, checks the pools against it. Ruling:
  the check is debug and test only (`TranslationCeilingCheck`, enforced without `NDEBUG`), so release compile
  paths are unchanged and keep the backstop's `PoolTooLarge` refusal. A construct that appends more than it
  reserved, and more than one instruction's fixed part, now ends the first test that drives it, whatever the
  pools' fill. The reservation sweep gains a `br_table` row whose loop edges each settle a stale memory bound
  (`EdgeSettle`).

- **2026-12-09, Tasks 2–5 land together, every row `Staged`.** Ruling: Tasks 2–4 and Task 5 (tail calls, shared
  parts, in progress on the same branch) land on `master` in one PR, and `WideArithmetic` goes back to `Staged` in
  it; Task 9 flips it with `TailCall` and `TypedFunctionReferences`, so the gate rides the flip — why: no row is
  `Compiled` on `master` without its performance cells and campaign, and Task 5 saves a rebase and a review round
  by riding along — cost if wrong: wide arithmetic stays uncompiled for embedders until Task 9, and the landing PR
  is larger to review.
- **2026-12-09, the landing PR's gate.** Ruling: the landing of Tasks 2–5 is gated by `ci:full`, review, and a new
  test proving that a `Staged` feature cannot reach the AOT cache or the object identity — why: P8's rows for these
  features land only in the gate tasks (D19), which is safe only while a `Staged` feature cannot be compiled
  through the API — cost if wrong: an artifact could carry a staged feature's code before its format rows and
  loader checks exist.
- **2026-12-09, the wide-arithmetic campaign at e5f0e6d59.** Ruling: the CI fuzz campaign at e5f0e6d59 (branch
  `p5b/a-campaign`, ledger `tests/fuzz/campaigns/p5b-a.json`) counts toward Task 9's campaign if wide arithmetic's
  code generation is unchanged between that commit and Task 9's PR — why: those hours exercise exactly the code
  that will flip — cost if wrong: wide arithmetic is flipped on fewer fuzzed hours than D21 asks; Task 9 shows the
  diff to rule it out.
- **2026-12-09, per-target staging.** Ruling: the per-target staging task is accepted; it is blocked by the landing
  of Tasks 2–5 and blocks Tasks 6, 7, 11 and 18 — why: it keeps 6 ∥ 7, 14 ∥ 15 and 20–23 ∥ 24–26 parallel under
  trunk — cost if wrong: one more PR before the feature work starts; if staging per target proves awkward, each
  x86-64/arm64 pair is merged into one PR instead.
- **2026-12-09, flips in the gate tasks.** Ruling: the feature flips live in the gate tasks 9, 17 and 28, not in
  the arm64 tasks (D2 amended) — why: the PR that flips a row must carry its gate — cost if wrong: the arm64 tasks
  end with their rows `Staged`, and each gate PR is larger.
- **2026-12-09, `ci:full` on every P5b PR.** Ruling: every P5b pull request carries the `ci:full` label — why:
  every P5b task changes code generation on two architectures, and the quick lane skips arm64, qemu, the coverage
  ratchet and the encoding oracles — cost if wrong: runner time and slower verdicts on each PR, against breaks that
  would otherwise reach `master` and be fixed forward.
- **2026-12-09, arm64 cells on Linux arm64 CI.** Ruling: every arm64 performance cell is measured on Linux arm64 CI
  (`benchmark-arm64.yml`, and `benchmark-threads-arm64.yml` once P21b lands it), not on Apple Silicon — why: anyone
  can reproduce it, and callgrind runs there — cost if wrong: shared-runner noise (the A/A rule re-measures), and
  wins specific to Apple cores stay invisible.
- **2026-12-09, maintainer steps.** Ruling: the final measurement of a gate's cells and the ≥ 100-CPU-hour fuzz
  dispatches are maintainer steps — why: they need the reference machine and write access to dispatch `fuzz.yml` —
  cost if wrong: gate PRs wait on a maintainer.
- **2026-12-09, where rulings live.** Ruling: disagreements are raised and ruled on the task's issue, and the
  ruling is appended here by the PR that applies it; no separate tracking issue — why: the issue is where the
  contributor already is, and this log is what the next contributor reads — cost if wrong: a ruling made in a
  comment and never appended here is lost to later tasks.
- **2026-12-09, P21b before Task 23a.** Ruling: Task 23a's dependency on P21b's AVX-512 rows stays a note on the
  issue, linked when the P21b PR opens, not a *blocked by* relation — why: no P21b issue or PR exists to point at —
  cost if wrong: someone starts Task 23a before P21b lands; the issue says so in its Dependencies.
- **2026-12-09, labels.** Ruling: `help wanted` on Tasks 0c, 19 and 24, the low-coupling starters; no `good first
  issue` on any P5b task — why: they need little of the rest of P5b, but none is small — cost if wrong: fewer
  newcomers find a starting point.
- **2026-12-09, review follow-ups become issues.** Ruling: Task 4's follow-up (committed regression inputs pin the
  generator's feature set) and Task 3's (a translation reservation ceiling) become backlog issues; the first blocks
  Task 9 — why: Task 9's flips would otherwise regenerate the committed regression inputs differently — cost if
  wrong: Task 9 waits on a fuzz-harness change.
- **2026-12-09, Task 0c: where CET, GCS and BTI are executed.** Finding, on `master` at 1d0aeacc6. Tasks 6, 7, 14
  and 15 put their hardening tests where the table says they run, and skip them elsewhere:

  | Hardening | Executed on | Skips on |
  |---|---|---|
  | CET shadow stack (x86-64) | the reference machine (`clang-cet` preset, `GLIBC_TUNABLES=glibc.cpu.hwcaps=SHSTK`), `windows-cfg-cet` (29 of 31 runs sampled), and `linux-shadow-stack` when its runner has CET_SS | `linux-shadow-stack` and `windows-cfg-cet` on a runner without CET_SS (16 of 30 and 2 of 31 sampled runs), and every build without `ISOLINE_SHADOW_STACK` |
  | GCS (arm64) | qemu-user ≥ 10.1 `-cpu max` under `glibc.cpu.aarch64_gcs=3`, locally (`arm64-cross.sh --cpu max` tree) and in `linux-arm64-clang`'s Fedora-container step: emulation, not proof | real hardware everywhere: no hosted runner has FEAT_GCS, and neither the reference machine nor any CI arm64 runner does |
  | BTI (arm64) | qemu `-cpu max`, locally and in CI's cross job (its BTI tests force `QEMU_CPU=max`) | `ubuntu-24.04-arm` (no `HWCAP2_BTI`), qemu `cortex-a53` |

  - **The reference machine is an AMD Ryzen 9 9950X3D (Zen 5, family 26 model 68).** CPUID has SSSE3, SSE4.1,
    SSE4.2, FMA, AVX, AVX2, AVX512F/DQ/BW/VL, AVX512_VBMI, AVX512_VNNI, AVX512_BITALG, GFNI, AVX-VNNI (7.1:EAX[4])
    and CET_SS. It has no CET_IBT. XCR0 is 0x2e7, so x87, SSE, AVX, opmask, ZMM_Hi256 and Hi16_ZMM are enabled.
    D27's "every tier runs locally" holds.
  - **CET runs locally.** The machine has kernel 7.2.13 (`user_shstk`) and glibc 2.43. On a `clang-cet` build,
    `isoline_shadow_stack_enforcement` answers `enforceable` and `enforced` under the preset's tunable;
    `enforced` fails without it. `ctest --preset clang-cet -R shadowStack` passes. Of `isoline_test
    "[shadow-stack]"`, 5 cases pass and 1 skips, the `[gcs]` one. A standalone probe confirms the enforcement:
    with the tunable, a forged return address faults `SEGV_CPERR`, and without it the return lands.
  - **CET in CI varies with the runner.** In the 34 full-lane Build runs among the last 100 (2026-12-02 to
    12-09), `linux-shadow-stack`'s probe said "enforceable" on 14 of 30 ubuntu-24.04 runners, and "the processor
    implements no shadow stack" on the other 16, where the job skips visibly. `windows-cfg-cet` was enforceable
    on 29 of 31. `linux-arm64-clang` reported no GCS on all 28 runs that reached its probe. A CET test of Tasks 6
    and 14 is therefore *required* only where the probe says enforceable, and gives a visible skip elsewhere, as
    P7's probe-then-require rule already arranges.
  - **qemu `-cpu max` provides GCS and BTI.** With qemu 10.2.2, the guest's `AT_HWCAP` is 0x1effffffb, so
    `HWCAP_GCS` (bit 32) and PACA are set, and its `AT_HWCAP2` is 0xbff47fc77fff, so `HWCAP2_BTI` (bit 17) is
    set. `cortex-a53` gives 0x8fb and 0, neither.
    - The Isoline binaries below are the P5b branch's cross tree at e5f0e6d59 (`clang-aarch64-cross-release`,
      trixie sysroot), whose platform code is master's.
    - Under `glibc.cpu.aarch64_gcs=3`, `isoline_shadow_stack_enforcement` answers `enforced` and
      `isoline_test "[gcs]"` passes. A standalone probe confirms the enforcement: its forged return faults
      `SEGV_CPERR`.
    - Under `=1`, glibc refuses the probe ("not GCS compatible"), because the toolchain's crt objects are not
      GCS-marked.
    - `isoline_branch_target_probe` gives `padless` SIGILL and `padded` lands, and `Arm64Hardening*` passes with
      `ISOLINE_EXPECT_ARM64_HARDENING=pac-bti`.
  - **Remaining.** GCS and BTI on real hardware are not executed anywhere today. Both need an arm64 runner with
    FEAT_GCS and FEAT_BTI, and for GCS also glibc ≥ 2.41 and a GCS-aware `libgcc_s` (GCC 15+). Until then the
    `[gcs]` cases and the BTI pads are proved by qemu emulation only, and `linux-arm64-clang` keeps its visible
    skip.

- **2026-12-09, Task 0a: the pins hold, one is added.** Finding: wasi-sdk 34.0 (clang 23.1.0), Wasmtime 50.0.3 and
  `llvm-mc` 22.1.8 already do everything P5b asks of them, so none is bumped. Intel SDE 10.13.1 is pinned
  (`sde.*` in `scripts/tools.lock`). Details:
  - wasi-sdk emits exnref (`-fwasm-exceptions -mllvm -wasm-use-legacy-eh=false`: `try_table`, `throw_ref`,
    `catch_ref`, no legacy `try`), `return_call` (`-mtail-call`), `i64.add128`/`sub128`/`mul_wide_{s,u}`
    (`-mwide-arithmetic`) and the relaxed SIMD instructions (`-mrelaxed-simd`). An exnref C++ program links with
    `-lunwind` and runs under the pinned Wasmtime.
  - Wasmtime 50.0.3 enables all six P5b features by default. They are pinned explicitly anyway
    (`wasmtime.flags.p5b-features`), on top of the `wasmtime` row of `scripts/benchmark.py`:
    `-W timeout=86400s -O memory-reservation=0 -O memory-guard-size=0`. That row deliberately keeps signals-based
    traps on, because Wasmtime refuses heap Spectre masking without them. D20's
    `-O signals-based-traps=n` is therefore not P5's row: the row in `benchmark.py` wins.
  - D28's AVX2-tier flags are pinned in `wasmtime.flags.avx2-tier`:
    `-C cranelift-has_avx512{f,vl,dq,bitalg,vbmi,vnni}=false -C cranelift-has_avx_vnni=false`.
    The setting is spelled `has_avx_vnni`, and Cranelift has no `has_avx512bw`.
    All seven are needed: `has_avx512f=false` alone still emits `vpmullq`, `vpopcntb` and `vpermi2b`. Checked by
    disassembly on the Zen 5 reference machine: with the host defaults, Cranelift emits `vpmullq`, `vpopcntb`,
    `vpabsq`, `vpsraq`, `vcvtudq2ps` and `vpermi2b`; with the row, it emits none of them and no `62` prefix.
    `i32x4.relaxed_dot_i8x16_i7x16_add_s` lowers to `vpmaddubsw`+`vpmaddwd` in both cells, so D28's `vpdpbusd` was
    not observed in 50.0.3.
  - `llvm-mc` 22.1.8 accepts D10's and D24's `-mattr` sets without a warning. For x86-64 they change nothing:
    every D10/D24 instruction, including xmm16–31, `{k1}{z}`, `{1to4}` and GFNI, assembles and disassembles
    identically without them. There is one trap for Task 20/23a's intended texts: `vpdpbusd xmm, xmm, xmm` assembles
    as EVEX even under `+avxvnni`. The VEX form must be written `{vex} vpdpbusd`, which is also how the
    disassembler prints it. D29's GFNI rows add `+gfni` to the set, for the record.
  - For arm64, `+neon` is the default and is appended to `check-encodings.py`'s `+v8.5a,+pauth,+bti,+cssc,+gcs`,
    not substituted for it: `+neon` alone refuses `sdot` (FEAT_DotProd), which v8.5a includes.
  - Intel SDE's licence allows CI download. The kit ships under the Intel Simplified Software License (February
    2020 text in `Licenses/LICENSE.pdf`; the manual says "free of charge for any type of use"). The licence permits
    use and unmodified redistribution, so a cached copy is allowed too. `downloadmirror.intel.com/924984/` serves
    the asset without the download page's click-through, and its SHA-256 is the one that page lists.
    `x86-simd-tiers-sde` therefore stays.
  - On this AVX-512 host, `sde64 -hsw` aborts an EVEX `vpermi2b` with "Executed instruction not valid for
    specified chip (HASWELL)" (exit 1). It runs a VEX-only sample. `sde64 -icx` runs a
    `vpermi2b`/`vpopcntb`/`vpdpbusd` (EVEX) sample with the native result. All of this ran under SELinux enforcing
    with `yama.ptrace_scope` 0. The CI job must check that scope on its runner, or set it, because the kit's
    README asks for it on Ubuntu.
