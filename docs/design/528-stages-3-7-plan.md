# Lowering as data, stages 3 to 7 (#537–#541) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Every remaining row of both `Selection.def` files says what it emits as data and has a meaning, and every
pseudo-instruction has a contract row. The code stays byte-identical, and at stage 7 both lint lists are empty.

**Architecture:** The form of stages 1 and 2 (`machine/Steps.hpp`, `machine/Meaning.hpp`, per-target `StepRows.def` and
`StepInterpreter`, `OperationMeanings.def`, per-target `Meanings.def`), grown by append-only extensions. One foundation
task at the head of PR A holds every extension more than one stage needs. Stage 7 adds a contract table beside
`PseudoTable` and `PseudoConstraints`, and a post-allocation step dialect (from stage 5) for expanded pseudo bodies.

**Tech Stack:** C++23 (constexpr tables, `.def` X-macros), Catch2 v3, CTest, Python 3 for the lint.

**Spec:** #528, #537–#541, `docs/design/528-lowering-as-data.md`, `docs/design/528-stages-1-2-plan.md`,
`docs/compiler.md` ("Lowering as data").

**Counts** were taken at the stage-2 branch heads (2026-12-25); recount on `master` once stage 2 merges. File:line
pointers are approximate and refer to those heads.

## Global Constraints

- Everything of stages 1–2: byte identity under every golden (`ctest -L goldens`), no golden regenerated, the same
  virtual-register order, compile time within 2 % and the arena peak not growing, `constexpr` for what depends on the
  row alone, the lists only shrink, AGENT.md, the SMT-LIB printer never in `isoline_core`.
- Form changes are append-only: new enumerators at the end (new slots before `None`), no existing row rewritten to fit
  an extension. Each extension lands in the first commit that uses it, with a `static_assert` or test pinning it.
- One operation-meanings file per stage, so parallel agents do not conflict: `OperationMeanings.def` includes
  `OperationMeaningsSimd.def` (3), `…Float.def` (4), `…Atomic.def` (5), `…Memory.def` (6), `…Control.def` (7), each its
  own constexpr part.
- New facts and slots are appended by the controller on the integration branch; an agent that needs one asks for it
  and rebases.
- Every converted family has a `<Target>Steps.<family>EmitsTheOldCode` test whose expected text is recorded from the tree
  before the change.

## Review Focus

1. x86 scalar float upper lanes: from operand 0 in the legacy encoding, operand 1 under VEX; each `addss`/`vaddss`
   meaning says which. `X86_64Meanings.scalarFloatUpperLanesAgreeWithTheCpu`.
2. `CheckedObject` memo hits: a second access in a stretch takes the memo, not a new check.
   `X86_64Steps.secondFieldAccessReusesTheCheck` (two `struct.get`s), and the arm64 twin.
3. Exclusive pairs: no step between `ldaxr` and `stlxr`. `verifyExclusivePairs()` still runs on final code;
   `isWellFormedExclusiveBody()` refuses a spill or memory step between the two at build time.
4. Contracts against constraints: before `PseudoConstraints` rows go, a test shows the constraints derived from each
   contract equal them, for every pseudo and every OS ABI.
5. Relaxed meanings are the target's choice: checked against the `RelaxedResults` choice the target's
   `RelaxedChoices.hpp` names, not against the deterministic profile.

## Form extensions (decisions)

| # | Extension | Decision | First user |
|---|---|---|---|
| E1 | `Facts` 32 → 64 bits | The two stage-2 branches appended facts beside one another; at their merge, reconcile synonyms (`ShiftIsZero`/`DivisorIsOne`, `FloatType`/`ResultIsFloat`, `VectorType`/`ResultIsVector`, `AccessIsByte`/`SpanIsOne`, `OffsetAligned`/`OffsetAlignedToSpan`). `MaxStepFacts` per row unchanged. Reconciled at #536's merge (and `Index64`/`IndexIsWide`, `TrapNamesSubject`/`TrapHasSubject`; the two targets' `ReferenceNonNull`, which differ, became `ReferenceTypedNonNull` and `ReferenceTestedNonNull`): 30 facts, so `Facts` stays 32 bits until the 33rd (`LastFact`'s static_assert). | Foundation |
| E2 | Shared row-form sentinels | x86's `RowFormValue`/`RowAlternateValue`/`RowConditionValue` move to `machine/Steps.hpp`. arm64's ~250 one-instruction `of()`/`swapped()`/`pair()`/`compare()` rows become a handful of shared step rows (`Unary`, `Binary`, `SwappedBinary`, `HighHalfPair`, `ShiftImmediate`, `FloatCompare`), not one step row per selection row. | Foundation |
| E3 | One-step fast path | `StepRow::shape` computed at build time; a single plain instruction skips the step loop. Same output; keeps `SimdSmith` within 2 %. | Foundation |
| E4 | `MeaningOp::Apply` | An uninterpreted function of 1–3 operands; `literal` names a `NumericKernel` (one per `numerics::` float or SIMD-float kernel). SMT: `declare-fun isoline.<kernel>`. Constexpr `evaluate()` refuses it; a runtime `evaluateWithKernels()` for tests calls the kernel. | Stage 4 |
| E5 | Lane builders | `meaning::perLane(width, laneBits, f)` and `meaning::lane(v, i, laneBits)` in `Meaning.hpp`, for both targets' 128-bit meanings. | Stage 3 |
| E6 | `stubCall(StubRowId)` emitter | Data for the lint; a per-target `StubRows.def` names stub, operand words, parameter. Replaces `roundingStub`, `fusedMultiplyAddStub`, `SwizzleStub`, `AllocateObject`, `BulkArray`. | Stage 4 |
| E7 | Memory effects | `OperationMeaning`/`InstructionTerms` gain `effects` (`MemoryEffect { address, bytes, value }`); atomics add a `MemoryOrder { Plain, Acquire, Release, AcquireRelease, SequentiallyConsistent }` label — what the instruction gives, its proof out of scope (#531). | Stage 6 (labels in 5) |
| E8 | Post-allocation step dialect | `machine::ExpansionStep`: slots are fixed physical registers and local labels (`Bind`/`BranchTo`), interpreted by `expandSteps()` on arm64 and `FunctionEmitter` on x86; well-formedness refuses a memory/spill step between a load-exclusive and its store-exclusive. | Stage 5 (reused in 7) |
| E9 | `Slot::ArgumentList` | A spread operand the shared call emitter expands from `ConventionRow` and `CallLayout`. | Stage 7 |
| E10 | Contract table | `machine::PseudoContract { reads, writes, clobbers, stubs, traps, countdown, stack, records }` as a new column of each target's `PseudoRow`. | Stage 7 |
| E11 | Meaning macros | `ISOLINE_RELAXED_OPERATION_MEANING(Name, Choice, …)` (3) and `ISOLINE_CONTRACT_OPERATION_MEANING(Name, Contract)` (7); `check-lowering-data.py`'s `meaningsOf()` learns them, with a selftest. | Stages 3, 7 |

**Ruling to ask on #537 before stage 3:** x86's `VectorSequences.def` (≈397 sequences, 612 rows) is data already and the
lint counts it so. Proposal: keep it as the vector dialect of the step form, its meaning composed by the same
`composeMeaning()` through a constexpr adapter `sequenceStepView()`; rewriting 612 rows risks bytes and compile time
for nothing. arm64's (58 sequences, 68 rows) folds into `StepRows.def`.

**Ruling to ask on #541 before stage 7:** the host adapters (`emitHostAdapter`), the tail-call argument shuffle
(`tailShufflePath`, `moveTailArguments`), the out-of-line slow paths (`pollSlowPath`, `copyMemorySlowPath`,
`fillMemorySlowPath`, `hostCallPath`) and the unwinding stubs stay honest C++ with a contract row each; everything else
becomes contract plus steps.

---

## PR A: stages 3 and 4 (SIMD, floats)

### Task A0: Foundation (one agent, first)

**Files:** `machine/Steps.hpp` (E1–E3), `machine/Meaning.hpp` (E4, E5), `machine/testing/SmtLib.cpp`,
`machine/testing/ExecuteOne.{hpp,cpp}` (XMM/V registers in and out, 128-bit), `intermediate/OperationMeanings.def` (the
per-stage includes), `scripts/check-lowering-data.py` and its selftest (E6's `stubCall`, E11's relaxed macro).

**Interfaces:** `NumericKernel` (beside `numerics/Float.hpp`, `SimdKernels.hpp`);
`BitVector evaluateWithKernels(nodes, root, variables)`; `meaning::perLane`; `StepRowShape { Single, Steps }`.

- [ ] Tests: `Steps.factsHoldSixtyFourBits`, `Steps.singleStepRowTakesTheFastPath` (same Writer calls as the loop),
  `Meaning.applyIsUninterpretedInSmtLib`, `Meaning.applyIsRefusedByConstexprEvaluate`, `Meaning.perLaneOfI16x8Add`,
  `ExecuteOne.vectorRoundTrip`, `test_relaxedMeaningMacroCounts`, `test_stubCallIsData`.
- [ ] Run (FAIL), implement, run (PASS), goldens unchanged; commit
  `feat(compiler): facts of 64 bits, shared row forms, kernel applications and lane builders for stages 3 to 7 (#537, #538)`.

### Stage 3 (#537) inventory

- **x86-64:** ≈457 SIMD-integer rows (`vectorSequence` 220, `vexSequence` 181, `evexSequence` 39, `vectorChoice` 12,
  `special` 5). In `[emitter]` only the specials: `V128Const`, `Shuffle`, three `SwizzleStub` rows. ≈454 rows in
  `[meaning]`, ≈170 operations. Emitters in `x86_64/Selector.cpp` (`emitVectorSequence`, `emitConstantStep`,
  `emitVectorChoice`, `emitShuffle`, `emitVectorStub`) and `x86_64/LoweringVector.cpp` (`shuffleSequenceOf`,
  `shuffleWords`, `swizzleStub`).
- **arm64:** ≈184 rows, ≈138 in `[emitter]` (`of` 104, `swapped` 14, `vectorShiftImmediate` 12, 8 specials: `V128Const`,
  `Shuffle` ×2, `ExtractLane`, `ReplaceLane`, `LoadVector`, `LoadLane`, `StoreLane`); 46 `sequence` rows. Emitters in
  `arm64/Selector.cpp` (`emitVectorLoad`, `emitLaneAccess`, `emitExtractLane`, `emitReplaceLane`, `emitShuffle`,
  `emitVectorConstant`, `emitSequence`).
- **Meanings:** `OperationMeaningsSimd.def`, per-lane (E5), checked against `numerics/SimdKernels.hpp`: arithmetic and
  saturation, comparisons, shifts (count modulo lane width), narrowing/widening, extmul, extadd, q15mulr, dot, bitmask,
  all_true/any_true, lane access, splat, shuffle, swizzle, v128 bitwise. Relaxed rows by E11, one per `RelaxedResults`
  choice. Instruction meanings at 128 bits: x86 legacy (two-address), VEX (three-address), EVEX with an opmask variable
  (merge or zero as the form says) and broadcast; arm64 NEON. Pattern guarantees (as stage 2 Task 10): a lane-index
  shape predicate per `ShufflePatterns.def` row (23 x86, 39 arm64), `BitwiseTree3` (the vpternlog immediate is the
  tree's truth table), the rotate patterns (shifts sum to the lane width), `DotAccumulate`.

### Task A3x: x86-64 stage 3 (one agent)

**Files:** `x86_64/Meanings.def`, `x86_64/VectorSequences.hpp` (`sequenceStepView()`), `x86_64/StepRows.def` (`V128Const`
as constant/pool steps under facts `VectorZero`/`VectorOnes`), `x86_64/StubRows.def` (swizzle), `x86_64/Selector.cpp`
(shuffle by a `ShufflePatternTable`-driven provider, its C++ deleted), `x86_64/LoweringVector.cpp`.

- [ ] Tests: `X86_64Steps.vectorConstantEmitsTheOldCode`, `shuffleEmitsTheOldCode`, `swizzleStubEmitsTheOldCode`;
  `X86_64Meanings.vectorAgreeWithTheCpu` (legacy/VEX where the host runs them; EVEX on the AVX-512 desktop, else SKIP);
  `X86_64Sequences.everyIntegerSequenceHasItsOperationsMeaning` (composed per encoding, 32 vectors, as stage 1's
  `I8x16Ne`); `X86_64Selector.shufflePatternGuaranteesHold`, `fusionGuaranteesHold`.
- [ ] Commits per family: `refactor(x86-64): <family> as steps (#537)`, `feat(x86-64): the meanings of <group> (#537)`.

### Task A3a: arm64 stage 3 (one agent)

**Files:** `arm64/StepRows.def` (E2 shared rows; the folded vector sequences), `arm64/VectorSequences.{hpp,def}` deleted
once every row moved, `arm64/Selector.cpp` (lanes, constants, vector load), `arm64/Meanings.def`.

- [ ] Tests: `Arm64Steps.<family>EmitsTheOldCode` for `of(Binary/Unary)`, `swapped`, `vectorShiftImmediate`, lanes,
  constants, shuffles, folded sequences; `Arm64Meanings.vectorAgreeWithTheCpu` (native);
  `Arm64Selector.shufflePatternGuaranteesHold`.
- [ ] Gate: goldens; `[emitter]` lost these rows.

### Stage 4 (#538) inventory

- **x86-64:** 102 scalar rows in `[emitter]` (74 operations): `of` 44 (`Unary` 12, `FloatBinary` 8, `FloatBinaryMemory` 8,
  `FloatBinaryConstant` 12, `FloatEqual`/`NotEqual` 4), `sequence` 31 (`TruncateChecked` 8, `TruncateSaturating` 8,
  `ConvertU` 4, `FloatMin/Max/Abs/Neg/Copysign` 10, `CanonicalizeNan` 1), `floatCompare` 8, `rounding` 8,
  `roundingStub` 8, `special(FloatConstant)` 2, `special(Load)` 1. 178 vector-float rows: 172 sequences (meanings only),
  6 in `[emitter]` (`canonicalizeNanVector` 2, `fusedMultiplyAddStub` 4). Emitters in `x86_64/Lowering.cpp`
  (`materializeFloat`, `floatMin`, `floatMax`, `floatSign`, `nearestSse41`, `nearestBaseline`, `truncateChecked`,
  `truncateSaturating`, `truncToI32Checked`, `truncSatF64ToU64`, `convertU32`, `convertU64ToF32`, `convertU64ToF64`,
  `canonicalizeNan`), `fusedMultiplyAddStub` (`LoweringVector.cpp`), `Selector.cpp` `emitSequence`.
- **arm64:** 74 scalar rows (`of` 56, `compare` 12, `special` 6: `FloatConstant` ×2, `CopySign` ×2, `CanonicalizeNan`),
  79 vector-float rows (57 in `[emitter]`). Emitters in `arm64/Lowering.cpp` (`floatConstant`, `canonicalizeNan`,
  `copySign`, `truncateChecked`).
- **IEEE semantics** (#538 rules out proofs about floats): exact bit-vector meanings for bit operations (abs, neg,
  copysign, reinterpret, const, `canonicalizeNan`); arithmetic, sqrt, rounding, min/max, conversions, comparisons by E4
  `Apply(kernel)`. Each float row has a `NanRule`: `Exact`; `AnyNan` (a NaN result may be any NaN: the meaning states
  `isNaN(result)` only); `CanonicalWhenDeterministic` (the `CanonicalizeNan` row Deterministic mode inserts). Checked
  truncations' traps are exact integer predicates on the bit pattern from `intermediate/TruncationBounds.hpp`, which a
  solver can check. `ucomiss`/`ucomisd` write ZF, PF, CF (x86's parity flag becomes written); arm64 `fcmp`'s NZCV by
  kernel predicates.

### Tasks A4x and A4a: stage 4, one agent per target

**Files:** `OperationMeaningsFloat.def`, both `Meanings.def`, both `StepRows.def`, both `StubRows.def` (rounding, FMA),
both `Lowering.cpp` (each converted function deleted), both `Selector.cpp`.

- [ ] Tests: `OperationMeanings.everyFloatOperationAgreesWithNumerics` (scalar edge set: ±0, ±inf, quiet and signalling
  NaNs, subnormals, the truncation bounds ±1 ulp, under each `NanRule`); `OperationMeanings.truncationTrapIsTheBounds`;
  `X86_64Steps.<family>EmitsTheOldCode` (min/max, sign, truncations, `convertU*`, constants, rounding with and without
  SSE4.1, the FMA stub); arm64's families; `X86_64Meanings.scalarFloatUpperLanesAgreeWithTheCpu`.
- [ ] Commits per family. Gate: goldens, in particular `x64-sse4.1`, `x64-ssse3`, the baselines, `x64-avx2`; compile time
  of `SimdSmith`.

### Task A9: PR A's gate

Lint: no SIMD or float row in either list; all goldens; interleaved compile time of both pinned modules (else
pre-expanded variants for the hot rows); a whole-branch review; one PR `Closes #537`, `Closes #538`, label `ci:full`.

---

## PR B: stages 5 and 6 (atomics; memory, GC, tables, references), stacked on A

### Stage 5 (#539) inventory

- **x86-64:** 7 rows (`special` 6: `AtomicStore`, `AtomicReadModifyWrite`, `AtomicUnusedReadModifyWrite[Immediate]`,
  `AtomicCompareExchange`, `AtomicLoad` via `special(Load)`; `of(Fence, Mfence)`), plus the folded
  `StoredReadModifyWrite[Immediate]` rows. Emitters in `x86_64/LoweringAtomics.cpp` (`atomicStore`,
  `atomicReadModifyWrite`, `readModifyWriteInMemory[Immediate]`, `atomicCompareExchange`, `atomicLoop`, post-allocation
  `Pseudo::AtomicLoop`); tables `AtomicReadModifyWriteTable`, `AtomicWidthTable`.
- **arm64:** 7 rows (`atomic` 4: LSE and exclusive RMW and CAS; `special` 2: `AtomicLoad`, `AtomicStore`;
  `of(Fence, DmbIsh)`). Emitters in `arm64/LoweringAtomics.cpp` (`atomicLoad`, `atomicStore`, `atomicReadModifyWrite`,
  `atomicCompareExchange`, `expandExclusiveLoop`; `verifyExclusivePairs` stays).
- **What the meaning covers:** the value computed and stored (E7 effect), the value returned, the width and its
  zero-extension, and a `MemoryOrder` label per instruction (`lock`/`xchg` → SequentiallyConsistent; `ldar` → Acquire;
  `stlr` → Release; LSE `…al` → AcquireRelease; `dmb ish`/`mfence` → fence). Nothing about the memory model beyond that.

### Tasks B5x and B5a: one agent per target

**Files:** `OperationMeaningsAtomic.def`, both `Meanings.def`, both `StepRows.def`, `machine/ExpansionSteps.hpp` (E8; the
first agent adds it, the other rebases), both `LoweringAtomics.cpp`. Retry loops become one pseudo each whose body is
`ExpansionStep`s; the allocator still sees one instruction with unchanged constraints.

- [ ] Tests: `X86_64Steps.atomicFamiliesEmitTheOldCode`, `X86_64Expansion.atomicLoopBodyEmitsTheOldBytes`,
  `Arm64Expansion.exclusiveLoopBodyEmitsTheOldBytes`, `ExpansionSteps.memoryBetweenExclusivePairIsRefused`
  (`static_assert`), `OperationMeanings.atomicsAgreeWithNumerics`.
- [ ] Gate: `arm64-linux`, `arm64-lse`, `arm64-lse-cssc`, `arm64-apple-lse*`, `arm64-windows-lse`, the atomics and threads
  tests, the litmus campaign.

### Stage 6 (#540) inventory

- **x86-64:** 33 rows (32 `special`): memory access (`Load`, `Store`, `StoreImmediate`), sizes (`MemoryBase`,
  `MemoryBound`, `SharedMemorySize`), tables (`LoadTableElement`, `StoreTableElement`, `TableSize`), types and
  references (`LoadDispatchType`, `TypeId`, `RefNull`, `RefFunc`, `RefIsNull`, `RefEq`, `RefI31`, `I31Get`,
  `ConvertView`), globals (`LoadGlobal`, `StoreGlobal`), GC (`HeapBase`, `LoadField`, `StoreField`, `ArrayLength`,
  `TestCast`, `AllocateStruct`, `AllocateArray`, `ReserveObject`, `ReserveArray`, `BulkArray`, `CopyArrayInline`).
  Emitters: `Selector.cpp` `emitAggregate`, `emitMemory`, `emitState`, `checkedObject` (memo `CheckedObject`);
  `Lowering.cpp` `dispatchRowOf`, `loadRef`, `storeRef`; `LoweringAggregates.cpp` (`loadHeap`, `checkObject`,
  `checkedArrayLength`, `checkArrayCopy`, `testKinds`, `testDefinedCast`, `reserveObject`, `referencesEqual`, `boxI31`,
  `unboxI31`, `convertView`).
- **arm64:** 34 rows (`access` 6, `special` 27). Emitters: `Selector.cpp` `emitAccess`, `emitGlobal`, `checkedObject`,
  `emitStubbedAggregate`, `emitFieldAccess`, `emitAggregate`; `LoweringMemory.cpp` `indexedAccess`, `loadField`,
  `dispatchRowOf`, `loadRef`, `storeRef`; `LoweringAggregates.cpp` (as x86). `WriteBarrier` (a `nothing()` row) gets
  its meaning here.
- **Mechanics:** the memo becomes a derive provider `CheckedObject(base, object, reach)` through `IStepSelection` (as x86's
  `CheckedArray`); load/store forms from `LoadFormTable`/`StoreFormTable` via `StepInputs::form`; offsets a `FixedOffset`
  enum fed from `ContextLayout.hpp` and the runtime's layout tables (no row holds a number); `AllocateObject` and
  `BulkArray` as `stubCall` rows (E6); meanings by E7, the heap-bound check as `trapsWhen`.

### Tasks B6x and B6a: one agent per target, commits grouped: memory/tables/globals, references, GC

- [ ] Tests: `<Target>Steps.<family>EmitsTheOldCode`; `X86_64Steps.secondFieldAccessReusesTheCheck` and the arm64 twin;
  `OperationMeanings.memoryEffectsAgreeWithTheInterpreter` (a small heap image against `numerics::` and the
  interpreter's loads).
- [ ] Gate: `x64-zen5-guard-*`, `arm64-apple-lse-guard-*`, the GC guests, the GC tests, the GC benchmarks' instruction
  counts unchanged.

### Task B9: PR B's gate

As A9; `Closes #539`, `Closes #540`.

---

## PR C1 and C2: stage 7 (#541), stacked on B

> Superseded by [528-stage-7-plan.md](528-stage-7-plan.md), written after the owner's ruling on #541 (everything
> becomes steps); this section and the ruling request above are kept as history.

**Inventory:** 37 rows per target (x86: 35 `special`, 2 `nothing`; arm64: 32 `special`, `of(Jump)`, `pair(Branch)`,
3 `nothing`): context and countdown (`LoadContext`, `StoreContext`, `TrapCountdown`, `CountdownPastEntry`,
`InterruptFlagAddress`), polls (`Poll`, `PollCountdown`, `PollStored` ×2), frames (`EnterFrame` ×2, `LeaveFrame`), calls
(`Call`, `CallIndirect`, `CallReference`, `CallImport`, `CallStub`), x86's bulk memory (`Copy`, `SharedCopy`, `Fill`,
`SharedFillMemory`), traps (`TrapIf` ×2, `Trap`), control (`Jump`, `Branch`, `Switch`, `Return`), tail calls
(`ReturnCall`, `ReturnCallIndirect`, `ReturnCallReference`), exceptions (`Throw`, `ThrowReference`, `CaughtValue`),
`Removed`. Emitters: x86 `Selector.cpp` `emitControl`, `emitReturn`; x86 `Lowering.cpp` (`chargeFrame`, `releaseFrame`,
`emitCall`, `callDirect`, `callIndirect`, `callImport`, `tailCall*`, `callStub`, `throwStub`, `prologue`, `enterFrame`,
`leaveFrame`, `poll`, `pollSlowPath`, `copyMemory`, `fillMemory`, `trapSite`, `switchTable`, `callDispatched`,
`emitHostAdapter`, `expand`), `Trampoline.cpp`; arm64 `Selector.cpp` (`emitLoadContext`, `emitEntry`, `emitTrapIf`,
`emitPoll`, `emitTailCall`, `emitCall`, `emitCaughtValue`, `emitThrow`, `emitReturn`), `LoweringFrame.cpp` (`prologue`,
`entryPoll`, `entryCharge`, `poll`, `trapSite`, `switchTable`, `callDispatched`, `hostCallPath`, `emitHostAdapter`,
`tailCall`, `expand`), `Hardening.cpp`.

### Task C1: contracts, control flow, traps, polls (one agent per target, after a shared E10 commit)

**Files:** `machine/Contracts.hpp` (E10); the `PseudoRow` column in `x86_64/Instructions.hpp` and
`arm64/Instructions.hpp`; `machine/MachineVerifier.cpp` and `registerallocation/LinearScan.cpp` read the contract;
`OperationMeaningsControl.def` (a branch's 1-bit condition, `TrapIf`'s `trapsWhen`, `Removed` with no effect); both
`StepRows.def` (poll and countdown fast paths; `Jump`, `Branch`, `CompareBranch`, bit- and zero-test branches, `TrapIf`,
`CompareTrapIf`, `Trap`, `Switch` as steps over their pseudos).

- [ ] Tests: `<Target>Contracts.constraintsDerivedFromContractsEqualTheOld` (every pseudo, every `ConventionRow`);
  `Contracts.everyPseudoHasAContract` (`static_assert`); `<Target>Steps.controlFamiliesEmitTheOldCode`; the verifier and
  allocator tests unchanged.
- [ ] PR C1; gate `x64-polls`, `arm64-polls`, every ABI.

### Task C2: calls, frames, exceptions, bulk memory (one agent per target)

**Files:** contract rows for every call pseudo (E9 `ArgumentList`); a per-target `FrameRows.def`, one row per OS ABI beside
its `ConventionRow`, the hardening (CET, BTI, PAC, GCS) as rows adding `ExpansionStep`s; bulk-memory inline checks as
steps, stubs as `stubCall`; `Throw`, `ThrowReference`, `CaughtValue` as steps plus a contract;
`ISOLINE_CONTRACT_OPERATION_MEANING` rows.

- [ ] Tests: `<Target>Steps.callFamiliesEmitTheOldCode`; `<Target>Frames.prologueRowsEmitTheOldBytes` per ABI, with and
  without each hardening; tail-call, exception, hardening and frame-description tests unchanged.
- [ ] Gate: every ABI's goldens; both lint lists empty; `docs/compiler.md` updated (adding a row, contracts). PR C2
  `Closes #541`; close #528 when its Done-when holds.

---

## Grouping, parallelism, verification

- PRs: A (3+4), B (5+6, stacked on A), C1 and C2 (7, last). A0 goes first; B and C branch from it and may start before A
  merges. A PR past roughly 6k lines of diff splits by target.
- Agents: one per target per stage, at most four building at once. x86 agents do mostly meanings over existing sequences;
  arm64 agents mostly mechanical conversions with E2. x86 meaning tests run where the host executes x86-64 (else SKIP);
  EVEX checks need one AVX-512 run on the desktop reference machine per PR.
- Per family: record the old code, write the `EmitsTheOldCode` test, convert, delete the C++, `ctest -L goldens -j8`,
  shrink the lists. Per PR: interleaved compile time and arena peak of both pinned modules against the baseline in
  `docs/compiler.md`, in the PR body.
