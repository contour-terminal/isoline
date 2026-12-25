# Lowering as data, stage 7 (#541): calls, frames, polls, traps, exceptions — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or
> superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Supersedes** the "PR C1 and C2: stage 7" section and the "Ruling to ask on #541" paragraph of
`docs/design/528-stages-3-7-plan.md`, which predate the owner's ruling on #541 (2026-12-25): **everything** becomes
steps — host adapters, the tail-call shuffle, the slow paths, the unwinding stubs, call and return sequences, frame
setup and teardown, polls, trap stubs, exception throw, catch and landing pads. No C++ island stays behind a contract
row; where the form cannot say something, the form is extended.

**Goal:** Every remaining row of both `Selection.def` files is steps with a meaning, every pseudo-instruction has a
contract row and an expansion of steps, and every routine Isoline generates outside a function body (trampolines,
entry and host adapters, unwinding stubs) is steps too. Code stays byte-identical; at the end `[emitter]`,
`[meaning]` and the two new lists `[expansion]` and `[routine]` are empty and `docs/compiler.md` describes the form.

**Architecture:** Two step dialects, both grown append-only. The selection dialect (`machine/Steps.hpp`, per-target
`StepRows.def` and `StepInterpreter`) gains edges, spread operand lists, stub-call steps and entry-operand steps. The
post-allocation dialect (E8, `machine/ExpansionSteps.hpp`, from arm64's stage 5) grows into the one way code is
emitted after allocation: role registers, frame quantities, function labels, out-of-line sections, records, loops
over lists, facts. A contract table (`machine/Contracts.hpp`) states once what each pseudo reads, writes, clobbers,
calls, traps and records; the allocator's and verifier's constraints are derived from it. Frames are rows per OS ABI
(`FrameRows.def`), hardening rows add steps at named sites, and routines are rows of `Routines.def`.

**What may stay C++** (the test for "no island"): interpreters of tables (the two step interpreters, the encoder,
the register allocator), and code that computes *values* a step reads — facts, frame quantities, a call's assignment
by `ConventionRow`, a jump table's targets — without emitting an instruction. A C++ function that emits an
instruction for one operation, pseudo or routine is an island; `[expansion]` and `[routine]` list them.

**Tech Stack:** C++23 (constexpr tables, `.def` X-macros), Catch2 v3, CTest, Python 3 for the lint.

**Spec:** #528, #541 (and the ruling comment), `docs/design/528-lowering-as-data.md`,
`docs/design/528-stages-3-7-plan.md` (E1–E11), `docs/compiler.md` "Lowering as data".

**Counts** were taken 2026-12-25 at `feat/537-simd-floats` `e084bd51e` (stages 1–4), the x86-64 stage 5+6 head
`e4f7635f7` (`isoline-539`) and the arm64 one `13cea115a` (`isoline-539a`). Stage 7 starts on the branch where 5 and
6 are merged (one PR for stages 1–7); recount there first (Task F0). **Recounted** by F0 on the merge (arm64's
stages 5+6 rebased onto x86-64's, F1 and F2): the inventory below is the merge's. Each target's operations that the
other's stage 6 gave a meaning lost their `[meaning]` line (`LoadVector`, `LoadLane`, `StoreLane` on x86-64;
`ReserveObject`, `ReserveArray`, `TestCast` on arm64), and arm64's exclusive loops left `[expansion]` as rows of
`arm64/ExpansionRows.def`: `[emitter]` 36 + 36, `[meaning]` 41 + 41, `[provider]` 6 + 9, `[expansion]` 29 + 25,
`[routine]` 5 + 5 (x86-64 + arm64).

## Global Constraints

- Everything of stages 1–6: byte identity under every golden (`ctest -L goldens`), **no golden regenerated**, the
  same virtual-register order and Writer call order, compile time of `Hostile.compileTimeOf16MiBModule` and
  `Hostile.compileTimeOfSimdSmithModule` within 2 % (interleaved, quiet machine) and their arena peak not growing,
  `constexpr` for what depends on the row alone, constexpr checks split into parts as the budget needs, the
  SMT-LIB printer never in `isoline_core`, AGENT.md (no `NOLINT`, `-Werror`, clang-format 22, `enum class` over
  `bool`, data-driven, DI).
- The lists only shrink. A new section (`[expansion]`, `[routine]`) is new on its first commit and held to its base
  from then on; nothing joins a list.
- Form changes are append-only: new enumerators at the end (slots before `None`), no existing row rewritten to fit.
  Each extension lands with a `static_assert` or test pinning it **and** a first user (each foundation task names
  its pilot).
- Shared files (`machine/*.hpp`, `scripts/check-lowering-data.py`) change only in the foundation tasks F1–F6. A lane
  that needs a new fact, slot, record or iteration source asks the controller, who appends it on the integration
  branch; the lane rebases.
- Every converted family first records its old output: selection families as machine-function text
  (`testing/Old<Family>Emissions.inc`, as `OldAccessEmissions.inc` does), post-allocation families as bytes plus
  disassembly per OS ABI and hardening configuration (`testing/Old<Family>Bytes.inc`). The record is made from the
  tree before the change, committed with the failing test, and never edited after.
- Commits: Conventional Commits subject, body ends with `Signed-off-by:` only (no Claude trailers).

## Review Focus

1. Calls: spread argument moves, stack stores and result copies make today's Writer calls in today's order.
2. Contracts: derived constraints equal `PseudoConstraints` / `PseudoTable` for every pseudo and every `ConventionRow`.
3. Frames: prologue/epilogue bytes and unwind, frame-description, safepoint and exception-site records per ABI × CET/BTI/PAC/GCS.
4. Out-of-line sections come out in today's order and place (after the body; `TailShuffle` after the exits; `EntryPoll` last).
5. Compile time: per-function frame rows and per-call expansion stay within 2 %; else pre-expanded variants (approach 3).

## Inventory (what is left)

**x86-64** (the merge): `[emitter]` 36, `[meaning]` 41, `[provider]` 6, `[expansion]` 29, `[routine]` 5.

- Stage 7 rows: `LoadContext`, `StoreContext`, `TrapCountdown`, `CountdownPastEntry`, `InterruptFlagAddress`, `Poll`,
  `PollCountdown`, `PollStored`, `PollStoredAtEntry`, `EnterFrame`, `EnterFrameAtEntry`, `LeaveFrame`, `Call`,
  `CallIndirect`, `CallReference`, `CallImport`, `CallStub`, `CopyMemory`, `SharedCopyMemory`, `FillMemory`,
  `SharedFillMemory`, `TrapIf`, `TrapIfCompare`, `Jump`, `Branch`, `BranchCompare`, `Switch`, `Return`, `ReturnCall`,
  `ReturnCallIndirect`, `ReturnCallReference`, `Throw`, `ThrowReference`, `Trap`, `CaughtValue`; meaning only:
  `Removed`, `LeaveCheckedFrame`.
- Stage 6 residue: `CopyArrayInline` (emitter + meaning: calls `CopyElements` between its checks);
  `AllocateStruct`, `AllocateArray`, `BulkArray` (meaning: stub-call rows). The vector accesses' meanings came with
  arm64's stage 6 (`OperationMeaningsMemory.def`'s `LoadVector`, `LoadLane`, `StoreLane`). Stage 5
  residue: `Pseudo::AtomicLoop` (`atomicLoop()`, C++ after allocation).
- C++ to delete: `Selector.cpp` `emitState`/control cases, `emitReturn`, `emitCaughtValue`, `emitThrow`,
  `copyMemory`; `Lowering.cpp` `chargeFrame`, `releaseFrame`, `emitCall`, `callThroughRow`, `callDirect`,
  `callIndirect`, `callImport`, `emitTailCall`, `tailCall*`, `callStub`, `throwStub`, `entryPoll`, `entryCharge`,
  `entryCheck`, `enterRowContext`, `enterFrame`, `leaveFrame`, `allocateStack`, `releaseStack`, `afterWasmCall`,
  `restoreSavedRegisters`, `moveStackArguments`, `leaveByJump`, `tailCall`, `tailShufflePath`, `poll`,
  `pollSlowPath`, `pollSlowAtZero`, `callPollSlowKeeping`, `entrySlowPath`, `copyMemory`, `copyMemorySlowPath`,
  `fillMemory`, `fillMemorySlowPath`, `repMovsb`, `trapSite`, `switchTable`, `callDispatched`,
  `recordReturnAddress`, `hostCall`, `hostCallPath`, `tailHostCallPath`, `typedLeafSite`, `moveThunkArguments`,
  `deliverThunkResult`, `emitHostAdapter`, `callStubNow`, `callStubEntry`, `emitShadowStackPop`, and every case
  of `FunctionEmitter::expand` and of its out-of-line loop; `LoweringAtomics.cpp` `atomicLoop`; `Trampoline.cpp`
  (`emitEntryTrampoline`, `emitEntryAdapter`, `emitTypedEntry`, `emitHostAdapter`, `buildTrampolineFrame`,
  `emitShadowStackUnwind`, `moveArgumentsInRegisters`, `passArgumentsThroughArea`, `storeResultCells`).

**arm64** (the merge): `[emitter]` 36, `[meaning]` 41, `[provider]` 9, `[expansion]` 25, `[routine]` 5.

- Stage 7 rows: as x86-64's without bulk memory, plus `BranchBitTest`, `BranchZeroTest`, `BranchFloatCompare`
  (`Jump` is `of(Jump, B)` and `Branch` `pair(Branch, CbnzW, B)`, still listed); meaning only: `Removed`,
  `LeaveCheckedFrame`, `LeaveFrameIntoTailCall`. 34 emitter rows, 37 meaning rows.
- Stage 6 residue: `TestCast` (emitter; its meaning is x86-64's stage 6's), `CopyArrayInline` (emitter +
  meaning), `AllocateStruct`, `AllocateArray`, `BulkArray` (meaning: stub-call rows).
- C++ to delete: `Selector.cpp` (`emitLoadContext`, `emitEntry`, `emitTrapIf`, `emitPoll`, `emitTailCall`,
  `emitCall`, `emitCaughtValue`, `emitThrow`, `emitReturn`); `LoweringFrame.cpp` (`prologue`, `entryPoll`,
  `entryCharge`, `nativeStackCheck`, `buildFrame`, `reloadContext`, `releaseBody`, `leaveFrame`, `poll`,
  `pollSlowPath`, `entrySlowPath`, `trapSite`, `switchTable`, `callDispatched`, `recordReturnAddress`,
  `hostCallPath`, `typedLeafSite`, `moveThunkArguments`, `emitHostAdapter`, `moveTailArguments`,
  `describeBuiltFrame`, `authenticateAwayFromEntry`, `dispatchedTailTarget`, `untailedRowPath`, `tailCall`,
  `loadVectorConstant`, `loadIncoming`, `expand`, `finish`, `releasePendingFrame`, `tailEntry`, `tailEntryOf`,
  `moveTailEnteredCounts`, `callUnwindingStub`, `resumeSequence`, `unwoundExit`, `pendingExit`, `enterBlock`'s
  landing pad, `transferSaves`, `transferKept`, `callStubNow`, `callStubWith`, `refWordToCell`, `refWordFromCell`,
  `placeHardening`, `enterCallTarget`, `pushFrameRecord`, `setFramePointer`); `Expansion.cpp` (`expandMoveConstant`,
  `expandAllocateStack`, `subtractFromStackPointer`, `moveStackPointerTo`); `Hardening.cpp`'s emitting half;
  `Trampoline.cpp`.

**Providers** (`[provider]`): x86-64 `BoundLess`, `CheckedArray`, `DispatchRows`, `FoldedComparison`, `TableView`,
`ZeroExtended`; arm64 `ArrayLength`, `ArrayRelative`, `BoundLess`, `DispatchCapacity`, `DispatchRows`, `HeapBase`,
`HeapBound`, `TableView`, `WidenedIndex`. See Task L9.

## Form extensions (decisions)

| # | Extension | Decision | Pilot |
|---|---|---|---|
| E12 | Fact space | `Facts` becomes two words (`FactCapacity = 128`); `when`/`unless` grow by 16 bytes per step, in rodata only. The union of facts at the three heads is **68 names**, so the 5+6 merge already needs it. `MaxStepFacts` stays 8 per selection row. Fallback if F1's gate misses: row-local masks (each row lists its ≤ 8 facts, steps store 8-bit masks, the target maps the instruction's facts once per row). | F1 |
| E13 | Slot sets | `isWellFormed()`'s `uint64_t` slot sets become `SlotSet` (two words, 128 slots; `static_assert(SlotCount <= 128)`). Constexpr only, no runtime cost; the interpreters' per-slot register arrays must not be cleared per instruction (F1 checks). | F1 |
| E14 | Edges | `Slot::Edge` (`a` = successor k, a `LabelOperand`) and `Slot::EdgeList` (every successor from `a` on, spread); `StepKind::SetEdges` (a trap's block has none). | F3: `Jump` |
| E15 | Spread operands, dynamic loops | `Slot::Spread` operand, `b` a `SpreadRule` (`WasmArguments`, `HostArguments`, `StubArguments`, `Results`, `TrailingTypes`, `Edges`) that the interpreter expands from `CallLayout` and the `ConventionRow` assignment into today's operand list, in order; `ForEach` sources whose count is the instruction's (`OperandsFrom`, `Arguments`, `Results`), bound checked as "every iteration begins as the first" (no `MaxForEachIterations` cap for them), with iteration facts `InRegister`, `OnStack`, `IsFloat`, `IsVector`, `IsReference` and `Slot::IterationOperand`/`IterationLocation`. | F3: `Switch` |
| E16 | Stub-call step | `StepKind::StubCall`: `form` a `RuntimeStub`, operands the word slots and an optional result; the interpreter goes through the target's host convention as `callStub()` does (the `CallStub` pseudo, `StubLayout`), scratch-passed operands as `ScratchOperandStubs` says. `stubCall(Name)` rows stay a one-row spelling of it. | F3: x86-64 `CopyArrayInline` |
| E17 | Entry-operand step | `StepKind::EntryOperand`: writes an immediate (or a fact-selected one) into operand k of the function's `Entry` pseudo (`EntryPoll`, `EntryCharge`). | F3: `PollStoredAtEntry` |
| E18 | Contracts | `machine::PseudoContract { reads, writes, clobbers, stubs, traps, countdown, stack, records }` per pseudo, in a per-target `PseudoContracts.def` (supersedes E10). `clobbers` names a convention's caller-saved set or a list of role registers; `records` ⊆ {`FaultSite`, `Safepoint`, `ExceptionSite`, `ReturnAddress`, `UnwindStep`}. `PseudoConstraints` (x86-64) and `PseudoTable`'s constraints (arm64) become `constraintsOf(contract, row)`. | F4 |
| E19 | Contract meanings | `ISOLINE_CONTRACT_OPERATION_MEANING(Name, Contract, Build)`: an operation whose effect is a call or a runtime transition states its result as `Apply(callee)` (E4) over its arguments, plus effects from the contract (memory clobbered, countdown, trap set); `check-lowering-data.py` learns the macro (selftest). | F4: `AllocateStruct` |
| E20 | Expansion dialect, core | `ExpansionSlot` gains `OperandList` (operand k of a variadic tail), `Role(r)` (a `RegisterRoles` register: context, countdown, stack and frame pointer, link, scratch, stub argument k, result k), `FrameValue(q)` (frame bytes, saves offset, outgoing, popped, pushed, kept bytes, probe pages — computed by C++, read by steps), `StateField(f)` (execution-state and context displacements), `Physical(n)`. `ExpansionStep` gains `when`/`unless` over expansion facts (`ExpansionFact`, own 64-bit space: `HasFrame`, `Leaf`, `Probes`, `LargeFrame`, `IntelCet`, `ArmBti`, `ArmPac`, `ArmGcs`, `RecordsExits`, `Charged`, `CalleeCleanup`, `WindowsAbi`, …), table forms by `FormChoice`, and `ForEach` over `SavedRegisters`, `KeptRegisters`, `StackArgumentWords`, `TailWords`, `Parameters`, `ResultCells`. `MaxExpansionLabels` 4 → 16, `MaxExpansionSteps` 12 → 64, `MaxExpansionOperands` 4 → 6. Exclusive-pair rule unchanged. | F5: x86-64 `AtomicLoop` |
| E21 | Sections and records | `ExpansionStepKind::Defer`/`EndDefer` (an out-of-line section, emitted where its kind's order says, `Resume` label back), function labels (`TrapSite(code)`, `PendingExit`, `UnwoundExit`, `Block(k)`, `JumpTable`), `Record` steps (`ReturnAddress`, `FaultSite`, `Safepoint`, `ExceptionSite`, `UnwindStep(op)`, `FrameRecord`), `StubCall` steps after allocation (`callStubNow`'s exit frame, entry load, call), `EmitCode` of a code table row (`ShadowStack.hpp`'s `ArmGcs*Code`, Intel CET rows). | F6: `TrapIfSubject` |
| E22 | Frame and routine rows | Per target `FrameRows.def`: one row per OS ABI (beside its `ConventionRow`) with its prologue, body-entry, epilogue and tail-leave sequences as expansion rows; hardening rows (`OsHardeningTable`, `PadPlacementTable`, `SigningPlacementTable`, `TailAuthenticationTable`, `ShadowStackTable`) add steps at `HardeningSite`s. `Routines.def`: entry trampoline, entry adapter, typed entry, host adapter, unwinding stubs as expansion rows over a routine's slots (its `FuncType`'s parameters and results as `ForEach` sources). | F6 (schema), L3/L8 (rows) |
| E23 | Lint sections | `[expansion]`: each target's pseudos whose expansion is still a C++ case (`FunctionEmitter::expand`, `FunctionLowering::expand`, `expandPseudo`); `[routine]`: each generated routine still C++. Computed from `ExpansionRows.def`/`Routines.def` against the `Pseudo` enums and a `RoutineKind` enum. | F2 |

---

## Foundation (serial; one agent; shared files)

### Task F0: Recount on the 5+6 merge

**Files:** none changed but `scripts/lowering-data-lists.txt` if the merge left a stale line; this plan's inventory
(amend if it differs).

- [ ] Run `python3 scripts/check-lowering-data.py` on the integration branch; compare with the inventory above; move
  any stage 6 row still listed into the residue of L-tasks below (arm64's go to the arm64 lane's L0).
- [ ] Reconcile the facts the two 5+6 branches both added (`ReferenceValue`, `ObjectChecked`, `ReachGrows`,
  `ElementAccess`) to one enumerator each.
- [ ] Record the baseline: compile time (interleaved, 10 runs) and arena peak of both pinned modules, in the PR body.

### Task F1: Facts of 128 bits, slot sets of 128 (E12, E13)

**Files:** `src/isoline/compiler/machine/Steps.hpp`, `machine/Steps_test.cpp`, both `StepInterpreter.{hpp,cpp}`.

**Interfaces:** `class Facts { std::array<uint64_t, 2> _words; … }` with the same members (`with`, `contains`,
`containsAll`, `intersects`, `unitedWith`, `bits()` → `std::array<uint64_t, 2>`, `fromBits`);
`inline constexpr auto FactCapacity = 128U;` `class SlotSet` (`with`, `contains`, `intersects`, `minus`).

- [ ] Record: both pinned modules' compile time and arena peak before (F0).
- [ ] Tests: `Steps.factsHoldOneHundredTwentyEightBits` (a fact at 64 and one at 127 round-trip),
  `Steps.slotSetsHoldOneHundredTwentyEightSlots`, `Steps.wellFormednessUnchangedAtTheWordBoundary` (a row naming
  facts 63 and 64). Run: FAIL.
- [ ] Implement; check neither interpreter clears its slot array per instruction; run unit tests, `ctest -L goldens`.
- [ ] Gate: compile time within 0.5 % (E12's share of the 2 %), arena peak equal; else the row-local fallback.
  Commit `feat(compiler): facts and slot sets of 128 (#541)`.

### Task F2: The lint's `[expansion]` and `[routine]` lists (E23) — parallel with F1

**Files:** `scripts/check-lowering-data.py`, its selftest, `scripts/lowering-data-lists.txt`, both targets'
`ExpansionRows.def` (new on x86-64; arm64's `ExpansionRows.hpp` becomes the table's first rows), a `RoutineKind`
enum per target (`Target.hpp`).

- [ ] Tests (selftest): `test_expansionListsEveryPseudoWithoutRows`, `test_routineListsEveryRoutineKind`,
  `test_newSectionIsNotHeldToItsBase`. Run: FAIL; implement; PASS.
- [ ] Fill the two sections from the tables (x86-64: every `Pseudo` but `AtomicLoop` after F5; arm64: every one but
  the two exclusive loops). Commit `feat(lint): list the pseudo expansions and routines still in C++ (#541)`.

### Task F3: Selection dialect: edges, spreads, stub calls, entry operands (E14–E17)

**Files:** `machine/Steps.hpp` (+ test), `machine/StubCalls.hpp`, both `StepInterpreter.{hpp,cpp}`, both
`StepRows.def`, `x86_64/Selector.cpp` (`CopyArrayInline`), `x86_64/Selection.def`.

**Interfaces:** `enum class SpreadRule : uint8_t`; `StepKind::{SetEdges, StubCall, EntryOperand}` appended;
`Slot::{Edge, EdgeList, Spread, IterationOperand, IterationLocation}` appended; `forEachOperand(IterationSource,
Slot carry = None, Slot next = None)`; `stubCallStep(RuntimeStub, std::initializer_list<StepOperand> words, Slot
result)`; `entryOperand(uint8_t position, StepOperand value)`.

- [ ] Record old output: `testing/OldControlEmissions.inc` (Jump, Switch, `PollStoredAtEntry` on both targets) and
  `testing/OldArrayCopyEmissions.inc` (x86-64 `CopyArrayInline`, both arrays checked before / not, and arm64's if
  still listed).
- [ ] Tests: `Steps.spreadExpandsInOperandOrder`, `Steps.dynamicForEachIsCheckedOnce`, `Steps.edgeListIsTheSuccessors`,
  `Steps.stubCallDefinesOnlyItsResult` (`static_assert` on a sample row), `X86_64Steps.copyArrayInlineEmitsTheOldCode`,
  `X86_64Steps.jumpEmitsTheOldCode`, `X86_64Steps.switchEmitsTheOldCode`, `Arm64Steps.switchEmitsTheOldCode`,
  `<Target>Steps.entryPollEmitsTheOldCode`. Run: FAIL.
- [ ] Implement the kinds in both interpreters; convert the pilots; delete their C++; shrink `[emitter]`.
- [ ] Gate: goldens; compile time. Commits `feat(compiler): edges, spread operands, stub-call and entry-operand steps
  (#541)`, `refactor(x86-64): array.copy's inline path as steps (#540, #541)`.

### Task F4: Contracts and contract meanings (E18, E19)

**Files:** `machine/Contracts.hpp` (new, + test), `x86_64/PseudoContracts.def`, `arm64/PseudoContracts.def`,
`x86_64/Instructions.hpp` (`PseudoConstraints` derived), `arm64/Instructions.hpp` (`PseudoTable` derived),
`machine/MachineVerifier.cpp`, `registerallocation/LinearScan.cpp`, `intermediate/OperationMeanings.hpp`,
`intermediate/OperationMeaningsControl.def`, `scripts/check-lowering-data.py` (macro).

**Interfaces:** `struct PseudoContract`; `enum class ContractRecord : uint8_t`; `constexpr auto constraintsOf(
PseudoContract const&, ConventionRow const&) -> std::span<OperandConstraint const>` (build-time tables per row);
`ISOLINE_CONTRACT_OPERATION_MEANING(Name, Contract, Nodes, Build)`.

- [ ] Tests first: `X86_64Contracts.constraintsDerivedFromContractsEqualTheOld` and the arm64 twin (every pseudo,
  every `ConventionRow` and OS ABI, against the old tables kept in `testing/` for the test only);
  `Contracts.everyPseudoHasAContract` (`static_assert`); `Contracts.recordsMatchTheEmitter` (each record kind a
  contract names is one the pseudo's expansion makes, from the recorded old bytes' record lists);
  `OperationMeanings.stubCallsStateTheirContracts`; `test_contractMeaningMacroCounts`. Run: FAIL.
- [ ] Implement; switch verifier and allocator to the contract; delete the old constraint tables.
- [ ] Pilot meanings: `AllocateStruct`, `AllocateArray`, `BulkArray` (both targets), `CopyArrayInline` (x86-64).
- [ ] Gate: verifier and allocator tests unchanged, goldens. Commits `feat(compiler): a contract per
  pseudo-instruction (#541)`, `feat(compiler): the meanings of the stub-call rows (#540, #541)`.

### Task F5: The post-allocation dialect, core (E20); x86-64 expands steps

**Files:** `machine/ExpansionSteps.hpp` (+ test), `x86_64/Lowering.{hpp,cpp}` (`expandSteps()` beside
`FunctionEmitter`), `x86_64/ExpansionRows.def`, `x86_64/LoweringAtomics.cpp`, `arm64/Expansion.{hpp,cpp}`.

**Interfaces:** `ExpansionSlot::{OperandList, Role, FrameValue, StateField, Physical}` appended; `enum class
ExpansionFact : uint8_t` and `ExpansionFacts`; `enum class FrameQuantity : uint8_t`; `ExpansionStep::{when, unless}`;
`ExpansionStepKind::{ForEach, EndForEach}` with `enum class ExpansionIteration : uint8_t`;
`template <typename Trait> void expandSteps(Assembler&, std::span<ExpansionStep const>, Trait const&)` per target
(the trait replaces arm64's two `std::function`s, so the interpreter inlines it).

- [ ] Record: `testing/OldAtomicLoopBytes.inc` (x86-64 and/or/xor at 1, 2, 4, 8 bytes).
- [ ] Tests: `ExpansionSteps.factsSelectSteps`, `ExpansionSteps.forEachOverSavedRegistersIsCheckedOnce`,
  `ExpansionSteps.sixteenLabels`, `X86_64Expansion.atomicLoopBodyEmitsTheOldBytes`,
  `Arm64Expansion.exclusiveLoopBodyEmitsTheOldBytes` (unchanged, through the trait). Run: FAIL.
- [ ] Implement; convert `atomicLoop`; shrink `[expansion]`.
- [ ] Gate: atomics tests, litmus campaign, goldens. Commits `feat(compiler): the post-allocation dialect's role
  registers, frame quantities, facts and loops (#541)`, `refactor(x86-64): the atomic loop as post-allocation steps
  (#539, #541)`.

### Task F6: Sections, records, frame and routine schemas (E21, E22)

**Files:** `machine/ExpansionSteps.hpp`, `machine/Frames.hpp` (new: `FrameRow`, `HardeningRow` schema),
`machine/Routines.hpp` (new: `RoutineRow`), both targets' expansion interpreters, both `ExpansionRows.def`.

**Interfaces:** `ExpansionStepKind::{Defer, EndDefer, Record, StubCall, EmitCode}`; `enum class DeferredOrder :
uint8_t { Body, AfterExits, Last }` (today's: subject traps, slow paths, host calls in body order; tail shuffles
after the exits; the entry poll last); `enum class FunctionLabel : uint8_t`; `struct FrameRow { OsAbi abi;
std::span<ExpansionStep const> prologue, bodyEntry, epilogue, tailLeave; }`; `struct HardeningRow { HardeningSite
site; ExpansionFacts when; std::span<ExpansionStep const> steps; }`; `struct RoutineRow { RoutineKind kind;
std::span<ExpansionStep const> steps; }`.

- [ ] Record: `testing/OldTrapSiteBytes.inc` (`TrapIfSubject`, `TrapIfZeroSubject` on both targets, every ABI).
- [ ] Tests: `ExpansionSteps.deferredSectionsKeepTheirOrder`, `ExpansionSteps.recordsAreMadeWhereTheStepIs`,
  `ExpansionSteps.emitCodeIsTheTableRow`, `<Target>Expansion.trapSubjectEmitsTheOldBytes`. Run: FAIL.
- [ ] Implement; convert the pilot. Commit `feat(compiler): out-of-line sections, records, frame and routine rows
  (#541)`.

---

## Lanes (after F6; one agent per target; tasks in order within a lane)

Each L-task is done once per target (`Lnx`, `Lna`), commits `refactor(<target>): <family> as steps (#541)` and
`feat(<target>): the meanings of <family> (#541)`. Each: (1) record the old output, (2) write
`<Target>Steps.<family>EmitsTheOldCode` / `<Target>Expansion.<family>EmitsTheOldBytes` and the meaning test, run FAIL,
(3) convert selection rows, expansions, contracts, meanings, delete the C++, (4) gate: unit tests of the family, the
goldens named, `[emitter]`/`[meaning]`/`[expansion]` shrunk. Compile time is measured at L3, L4 and the end.

### Task L0: Stage 6 residue (F0 found it)

arm64: `TestCast` as steps; `CopyArrayInline` as steps with E16 where a stub is called (both lanes). x86-64:
`CopyArrayInline` (E16's pilot, F3). Tests `<Target>Steps.<family>EmitsTheOldCode`. The meanings of
`AllocateStruct`, `AllocateArray`, `BulkArray` and `CopyArrayInline`, shared by both targets, are E19's (F4).

### Task L1: Control flow and traps

**Rows:** `Jump`, `Branch`, `BranchCompare` (+ arm64 `BranchBitTest`, `BranchZeroTest`, `BranchFloatCompare`),
`Switch` (post-allocation: the jump table, `SwitchGuard` as facts), `Trap`, `TrapIf`, `TrapIfCompare`; meanings of
`Removed`, `LeaveCheckedFrame` (+ arm64 `LeaveFrameIntoTailCall`). **Pseudos:** `Branch`, `CompareBranch`,
`FloatCompareBranch`, `Switch`, `Trap`, `TrapIf`, `TrapIfSubject`, `TrapIfPending` (+ arm64 `TrapIfZero`,
`TrapIfZeroSubject`); `trapSite()` as a `TrapSite` label's section.

- [ ] Tests: `<Target>Steps.controlFamiliesEmitTheOldCode`, `<Target>Expansion.branchesAndTrapsEmitTheOldBytes`
  (with arm64's far-branch form, `BranchLayout.expansionsAreTheirRows` unchanged), `OperationMeanings.branchConditionIsOneBit`,
  `OperationMeanings.trapIfTrapsWhenItsOperandIsNonZero`.
- [ ] Gate: goldens of every ABI; `BranchLayout_test`.

### Task L2: Context, countdown, polls

**Rows:** `LoadContext`, `StoreContext`, `TrapCountdown`, `CountdownPastEntry`, `InterruptFlagAddress`, `Poll`,
`PollCountdown`, `PollStored`, `PollStoredAtEntry`. **Pseudos:** `Poll`, `PollCountdown`, `PollStored`, the entry
poll; slow paths (`pollSlowPath`, `pollSlowAtZero`, `callPollSlowKeeping`, `entrySlowPath`) as `Defer` sections with
`ForEach KeptRegisters` and a post-allocation `StubCall`.

- [ ] Tests: `<Target>Steps.pollFamiliesEmitTheOldCode`, `<Target>Expansion.pollsEmitTheOldBytes` (each poll kind,
  observer polls on/off, with and without a stored countdown), `OperationMeanings.pollDecrementsTheCountdown`.
- [ ] Gate: `x64-polls`, `arm64-polls`, every ABI.

### Task L3: Frames and hardening

**Rows:** `EnterFrame`, `EnterFrameAtEntry`, `LeaveFrame`, `Return`. **Pseudos:** `Entry`, `Return`,
`LoadIncomingGeneral/Float/Vector`, `LoadVectorConstant`, `RestoreInstanceContext` (+ arm64 `MoveConstant`,
`AllocateStack`). **Frame rows** per OS ABI: prologue (`entryCharge`, `entryCheck`, `nativeStackCheck`,
`enterRowContext`, `buildFrame`, `pushFrameRecord`, `setFramePointer`, saves by `ForEach SavedRegisters`,
`allocateStack` with probes as `FrameValue(ProbePages)` and a `ForEach`), `describeBuiltFrame`, epilogue
(`releaseBody`, `leaveFrame`, `restoreSavedRegisters`, `releaseStack`), unwind records as `Record` steps.
**Hardening rows:** CET (`endbr64`, shadow-stack save/pop), BTI pads, PAC sign/authenticate, GCS
(`ShadowStack.hpp`'s code rows via `EmitCode`).

- [ ] Tests: `<Target>Frames.prologueRowsEmitTheOldBytes` and `epilogueRowsEmitTheOldBytes` per ABI × each hardening
  on and off; `FrameDescription_test`, `Hardening_test`, `Frame_test` unchanged; `<Target>Contracts.entryContract`.
- [ ] Gate: every ABI's goldens, `arm64-apple-*`, `arm64-windows-*`, x86-64 CET rows; compile time.

### Task L4: Calls

**Rows:** `Call`, `CallIndirect`, `CallReference`, `CallImport`, `CallStub` (selection: argument spreads, stack
stores by `ForEach Arguments` over `OnStack`, result copies, `afterWasmCall`, the dispatched row lookup with
`DispatchRows`). **Pseudos:** `CallDirect`, `CallDispatched` (row check, `HostCall` deferred section, typed leaf
site), `CallStub` (`callStubNow`). Contract meanings for every call.

- [ ] Tests: `<Target>Steps.callFamiliesEmitTheOldCode` (0, 1, 7, 9 and 20 arguments of each class; multi-value
  results; Windows shadow space), `<Target>Expansion.callsEmitTheOldBytes`, `OperationMeanings.callsStateTheirContracts`.
- [ ] Gate: every ABI; typed host call and host function tests (#385, #416); compile time.

### Task L5: Tail calls

**Rows:** `ReturnCall`, `ReturnCallIndirect`, `ReturnCallReference`. **Pseudos:** `TailCallDirect`,
`TailCallDispatched`; `moveTailArguments`, `moveStackArguments`, `leaveByJump`, `tailShufflePath` (`Defer
AfterExits`, `ForEach TailWords`), `HostTailCall`/`tailHostCallPath`, `UntailedRow`, `tailEntry`, `tailEntryOf`,
`moveTailEnteredCounts`, `releasePendingFrame`, `authenticateAwayFromEntry`, `dispatchedTailTarget`.

- [ ] Tests: `<Target>Expansion.tailCallsEmitTheOldBytes` (equal, growing and shrinking stack arguments; host rows;
  untailed rows; PAC on/off); `TailCall_test` unchanged.
- [ ] Gate: every ABI; the tail-call spec suites.

### Task L6: Exceptions and unwinding

**Rows:** `Throw`, `ThrowReference` (E16 stub calls with scratch-passed payload), `CaughtValue`. **Pseudos:**
`ThrowExit`; landing pads at block entry (`enterBlock`), `unwoundExit`, `pendingExit`, `callUnwindingStub`,
`resumeSequence`, shadow-stack unwind and pop (`emitShadowStackUnwind`, `emitShadowStackPop`) as frame/hardening rows.

- [ ] Tests: `<Target>Steps.exceptionFamiliesEmitTheOldCode`, `<Target>Expansion.landingPadsEmitTheOldBytes`,
  `Exceptions_test` unchanged, exception-site records equal.
- [ ] Gate: every ABI; the exception-handling spec suite.

### Task L7: Bulk memory (x86-64 lane only)

**Rows:** `CopyMemory`, `SharedCopyMemory`, `FillMemory`, `SharedFillMemory`. **Pseudos:** the four; `copyMemory`,
`clampCopyCount`, `checkCopyRanges`, `copyEnds`, `repMovsb`, `callCopy`, `fillMemory`, `checkFillRange`, the two
slow paths as `Defer` sections and post-allocation `StubCall`s; `CopyMemoryRow`/`FillMemoryRow` stay the tables the
facts come from.

- [ ] Tests: `X86_64Expansion.bulkMemoryEmitsTheOldBytes` (each transfer, shared and not, past-span and within one),
  `OperationMeanings.memoryCopyAndFillAgreeWithTheInterpreter`.
- [ ] Gate: `x64-zen5-guard-*`, the bulk-memory spec suites.

### Task L8: Routines (its own lane; both targets; after F6)

**Rows of `Routines.def`:** entry trampoline (`emitEntryTrampoline`: `buildTrampolineFrame`, `recordEntry`,
`saveShadowStackPointer`, `leaveOnPending`), entry adapter, typed entry (`moveArgumentsInRegisters`,
`passArgumentsThroughArea`, `storeResultCells` by `ForEach Parameters/ResultCells`), host adapter (`emitHostAdapter`,
`moveThunkArguments`, `deliverThunkResult`, keeping vectors as a fact), unwinding stubs.

- [ ] Tests: `<Target>Routines.everyRoutineEmitsTheOldBytes` over a signature corpus (every `HostCellForm`, 0–20
  parameters, multi-value, v128, refs) × every ABI × CET/BTI/PAC/GCS; `HostBoundary_test` unchanged.
- [ ] Gate: `[routine]` empty; every ABI; the host-call and embedding tests.

### Task L9: Code-emitting providers (in scope: the owner's #541 ruling, no C++ islands)

Each `EmitsCode` provider becomes steps behind an `EmitsNothing` memo provider (the memo lookup stays C++, the
emission becomes the row's steps under a `MemoHit` fact), as stage 6 did for `CheckedObject`. Tests
`<Target>Steps.<provider>EmitsTheOldCode`. Gate: `[provider]` empty.

### Task G: Final gate

**Files:** `docs/compiler.md` "Lowering as data" (the two dialects, contracts, frame and routine rows, the four lists,
how to add a row, a pseudo and a routine), `docs/design/528-lowering-as-data.md` status line.

- [ ] Lint: `[emitter]`, `[meaning]`, `[expansion]`, `[routine]` empty (and `[provider]` if L9 ran).
- [ ] All goldens of both targets and every OS ABI; full unit and spec suites; interleaved compile time and arena
  peak of both pinned modules against F0's baseline, in the PR body; an x86-64 run (Rosetta on the Mac) for every
  arch-dependent change; a whole-branch review. The PR `Closes #541`; close #528 when its Done-when holds.

---

## Parallelism

- F0 → F1 → F3 → F4 → F5 → F6 serially (they own the shared files); F2 alongside F1.
- After F6, at most four agents build at once:
  - **x86-64 lane:** L0 → L1 → L2 → L3 → L4 → L5 → L6 → L7 (one agent: `Selector.cpp`, `Lowering.cpp`, `StepRows.def`).
  - **arm64 lane:** L0 → L1 → L2 → L3 → L4 → L5 → L6 (one agent: `Selector.cpp`, `LoweringFrame.cpp`, `StepRows.def`).
  - **Routines lane:** L8, x86-64 then arm64 (`Trampoline.cpp`, host adapters, `Routines.def`); it needs L3's frame
    rows only for the trampoline frame, so its trampoline rows follow L3 of the same target.
  - **Providers lane:** L9, once ruled, any time after F3.
- Inside a lane, L1, L2 and L7 depend on nothing but F-tasks; L4 needs L3 (frame quantities, `afterWasmCall`); L5
  needs L3 and L4; L6 needs L4.

## Scope, settled by the owner's #541 ruling

The owner ruled that stage 7 converts everything to steps, with no C++ islands. That answers both scope questions:

1. `[provider]`: the 15 code-emitting providers are C++ islands, so L9 is in scope and all three of
   `lowering-data-lists.txt`'s lists end empty.
2. `[expansion]` and `[routine]` count toward #528's Done-when: post-allocation expansions and generated routines
   (host adapters, tail-call shuffle, slow paths, unwinding stubs) are named in the ruling.
