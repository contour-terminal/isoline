# Lowering as data, stages 1 and 2 (#535, #536) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** One step form with a meaning for every lowering, proven on three rows (stage 1), then every integer and sandbox-guard row of both targets converted to it (stage 2), with byte-identical code.

**Architecture:** Shared types in `src/isoline/compiler/machine/` (`Meaning.hpp`, `Steps.hpp`) and one interpreter skeleton parameterised by a per-target trait that maps step operands onto that target's `Writer`. Operation meanings sit beside `Operations.def`, instruction meanings beside each `Encodings.def`. A lint holds two shrinking lists. The goldens of #534 are the proof of byte identity.

**Tech Stack:** C++23 (constexpr tables, `.def` X-macros), Catch2 v3, CTest, Python 3 for the lint.

**Spec:** `docs/design/528-lowering-as-data.md`, and issues #528, #535, #536. Survey notes: `../isoline-534-logs/535-survey.md` (file:line pointers into today's emitters).

## Global Constraints

- The generated code stays byte-identical in every commit: every `x64-*.sha256` and `arm64-*.sha256` golden passes unchanged (`ctest -L goldens`), and no commit regenerates one.
- Same virtual-register order: a converted row makes the same `Writer` creations and operand calls, in the same order, as the C++ it replaces.
- Compile time: `Hostile.compileTimeOf16MiBModule` and `Hostile.compileTimeOfSimdSmithModule` stay within 2 % of the baseline in `docs/compiler.md` (interleaved runs, release build), and their arena peak does not grow.
- Decide at build time (`constexpr`) whatever depends only on the row; per-instruction conditions are facts, computed once per instruction.
- Each pull request deletes the C++ it replaces and shrinks the lint's lists; a list may never grow.
- AGENT.md rules: no C-style loops, `enum class` over `bool` in APIs, `[[nodiscard]]`, Doxygen on new public names, `-Werror` and clang-tidy clean, clang-format 22, Conventional Commits with `Signed-off-by:`.
- The SMT-LIB printer is linked into tests and tools only, never into `isoline_core`.
- A meaning of a guard reuses `intermediate/Guards.hpp`'s constexpr functions (`guardMemoryAccess`, `guardMemoryIndex`, `guardTableIndex`, `guardFunctionAddress`); it is not stated twice.

## Review Focus

1. A fact that changes between selecting a row and emitting it (`highHalfOf()` after an earlier step of the same row wrote the register): the interpreter reads facts once, before the first step, as today's code reads them; a test pins `CheckMemoryIndex` on a register the row's own copy writes.
2. A step whose condition is false under every fact combination, or a slot defined only under a condition and read without it: `isWellFormed()` refuses both at build time; a `static_assert` on a deliberately broken row pins each.
3. An immediate at the edge of its encoding (offset `0x7FFF'FFFF` against `0x8000'0000`, arm64's 12-bit and shifted immediates): the `OffsetFitsDisplacement` and `ImmediateEncodes` facts flip exactly there; tests compile both sides and compare against the goldens' rows and the old emitter.
4. A trap site emitted with `emit` instead of `emitTrap`: trap sites are metadata the goldens hash, but a test also checks the trap table of a converted guard row's function equals the old one.
5. A guard's clamp whose condition is not the trap's condition (the Spectre clamp `cmova` after `TrapIf Above`): the meaning check in Task 9 and Task 12 evaluates the clamp and the trap on the same inputs and requires them equal, bit for bit.

---

## Stage 1 (#535)

### Task 1: Meanings as bit-vector expressions

**Files:**
- Create: `src/isoline/compiler/machine/Meaning.hpp`
- Create: `src/isoline/compiler/machine/testing/SmtLib.hpp`, `src/isoline/compiler/machine/testing/SmtLib.cpp`
- Test: `src/isoline/compiler/machine/Meaning_test.cpp` (area `Meaning` in `isolineTestAreas`)

**Interfaces:**
- Produces:
  - `enum class MeaningOp : uint8_t { Variable, Constant, Add, Sub, Mul, And, Or, Xor, Not, Shl, Lshr, Ashr, Rotl, Rotr, Extract, ZeroExtend, SignExtend, Concat, Equal, UnsignedLess, SignedLess, IfThenElse, Load }`
  - `struct MeaningNode { MeaningOp op; uint8_t width; uint16_t lhs; uint16_t rhs; uint16_t third; uint64_t literal; };` (`literal`: a Constant's value, a Variable's slot, an Extract's `hi << 8 | lo`)
  - `struct BitVector { uint64_t low; uint64_t high; uint8_t width; };` (128 bits at most)
  - `template <std::size_t N> struct Meaning { std::array<MeaningNode, N> nodes; uint16_t root; };` and the builders `meaning::variable(slot, width)`, `meaning::constant(value, width)`, `meaning::add(a, b)`, … over a `constexpr` `MeaningBuilder<N>`
  - `[[nodiscard]] constexpr BitVector evaluate(std::span<MeaningNode const> nodes, uint16_t root, std::span<BitVector const> variables)`
  - `[[nodiscard]] std::string smtLibOf(std::span<MeaningNode const> nodes, uint16_t root)` in `machine::testing`

- [ ] **Step 1: Write the failing tests** — `Meaning.addWrapsAt32Bits` (`evaluate(add(var0:32, var1:32))` on `0xFFFF'FFFF, 1` is `0`), `Meaning.shiftsMaskTheirCount` is not the meaning's job (Shl of 33 at width 32 gives 0, as SMT-LIB's `bvshl`), `Meaning.extractAndConcatRoundTrip`, `Meaning.signedLessIsTwosComplement` (`0x8000'0000 <s 0` is 1), `Meaning.ifThenElseSelects`, `Meaning.evaluatesAtBuildTime` (a `static_assert` on `evaluate`), `Meaning.printsSmtLib` (`(bvadd v0 v1)` for the add, `(ite (= v0 #x00000000) v1 v2)` for an ite), `Meaning.widthMismatchIsRefusedAtBuildTime` (a builder of `add(32-bit, 64-bit)` is not a constant expression: tested through a `requires` probe).
- [ ] **Step 2: Run** `out/rel/src/isoline/isoline_test "Meaning.*"` — Expected: FAIL to compile (no `Meaning.hpp`).
- [ ] **Step 3: Implement** `Meaning.hpp` (header-only, `constexpr`) and `SmtLib.cpp` (a recursive printer naming variables `v<slot>`, constants as `#x` of their width, `Load` as `(select mem addr)` per byte).
- [ ] **Step 4: Run** the same command — Expected: PASS.
- [ ] **Step 5: Commit** `feat(compiler): meanings as bit-vector expressions, with a constexpr evaluator and an SMT-LIB printer (#535)`

### Task 2: The step form and its well-formedness

**Files:**
- Create: `src/isoline/compiler/machine/Steps.hpp`
- Test: `src/isoline/compiler/machine/Steps_test.cpp` (area `Steps`)

**Interfaces:**
- Consumes: nothing from Task 1.
- Produces:
  - `enum class Fact : uint8_t { OffsetIsZero, OffsetFitsDisplacement, ImmediateEncodes, SpectreGuard, SpeculationBarrier, IndexClamp, HighHalfZero, AddressFolded, SharedLimit }` and `class Facts` (a `uint32_t` set with `with()`, `contains()`, `containsAll()`, `intersects()`)
  - `enum class StepKind : uint8_t { Instruction, Pseudo, Trap, Constant, Copy, Derive, Bind }`
  - `enum class Slot : uint8_t { Result, Operand0, Operand1, Operand2, Operand3, General0 … General7, Float0 … Float3, Vector0 … Vector7, Immediate, InstructionImmediate, Condition, Memory, ClampZero, Pool, None }`
  - `enum class Role : uint8_t { Def, Use, UseDef, Early, Value }`
  - `struct StepOperand { Slot slot; Role role; uint8_t a; uint8_t b; int32_t value; };` (`Memory`: `a` base slot, `b` index slot, `value` scale and displacement source; `InstructionImmediate`: `a` which immediate, `b` its transform)
  - `struct Step { StepKind kind; uint16_t form; std::array<StepOperand, 5> operands; uint8_t count; Facts when; Facts unless; TrapCode trap; uint16_t derive; };`
  - `[[nodiscard]] constexpr bool appliesUnder(Step const& step, Facts facts) noexcept`
  - `[[nodiscard]] constexpr WellFormedness isWellFormed(std::span<Step const> steps) noexcept` returning `enum class WellFormedness : uint8_t { Ok, ReadBeforeDefined, DefinedTwice, NeverApplies, ResultUndefined }`, checked under every combination of the facts the steps name.

- [ ] **Step 1: Write the failing tests** — `Steps.wellFormedRowIsOk`, `Steps.readBeforeDefinedIsRefused`, `Steps.definedTwiceUnderOneFactIsRefused` (two defining steps of `General0`, one `when SpectreGuard`, one `unless` nothing), `Steps.slotDefinedUnderAFactAndReadWithoutItIsRefused`, `Steps.stepThatNeverAppliesIsRefused` (`when OffsetIsZero unless OffsetIsZero`), `Steps.resultMustBeDefinedUnderEveryFactCombination`; each also as a `static_assert` so the checks run at build time.
- [ ] **Step 2: Run** `isoline_test "Steps.*"` — Expected: FAIL to compile.
- [ ] **Step 3: Implement** `Steps.hpp`: `isWellFormed()` enumerates the 2^k masks of the k facts named (k ≤ 4 in every row of stage 2; refuse k > 6 as `TooManyFacts` to bound constexpr work) and walks the steps with a defined-slot bitset per mask.
- [ ] **Step 4: Run** — Expected: PASS.
- [ ] **Step 5: Commit** `feat(compiler): one step form for every lowering, checked at build time under every combination of its facts (#535)`

### Task 3: Meanings of the three proof rows' operations

**Files:**
- Create: `src/isoline/compiler/intermediate/OperationMeanings.hpp`, `src/isoline/compiler/intermediate/OperationMeanings.def`
- Test: `src/isoline/compiler/intermediate/OperationMeanings_test.cpp` (area `OperationMeanings`)

**Interfaces:**
- Consumes: Task 1's `Meaning`, `MeaningBuilder`, `evaluate`.
- Produces:
  - `struct OperationMeaning { Operation operation; std::span<MeaningNode const> nodes; uint16_t result; std::optional<uint16_t> trapsWhen; TrapCode trap; };`
  - `[[nodiscard]] constexpr std::optional<OperationMeaning> meaningOf(Operation operation) noexcept`
  - Rows for `I32Add`, `I8x16Ne` (a 128-bit meaning: per-byte `Equal`, negated, widened to 0xFF), `CheckMemoryIndex` (result and `trapsWhen` computed from `guardMemoryIndex()`'s definition, by building the same expression its body computes; the test proves them equal).

- [ ] **Step 1: Write the failing tests** — `OperationMeanings.i32AddAgreesWithNumerics` (for every pair of a 64-value edge set: 0, 1, -1, INT32_MIN, INT32_MAX, powers of two ± 1: `evaluate` equals `numerics::` i32 add), `OperationMeanings.i8x16NeAgreesWithLanes` (32 vectors from `numerics/SimdLanes.hpp`), `OperationMeanings.checkMemoryIndexAgreesWithGuards` (index, bound pairs at the edges: the meaning's trap condition is `!guardMemoryIndex(...).has_value()` and its result `*guardMemoryIndex(...)` otherwise).
- [ ] **Step 2: Run** `isoline_test "OperationMeanings.*"` — Expected: FAIL to compile.
- [ ] **Step 3: Implement** the three rows in the `.def` with the builders.
- [ ] **Step 4: Run** — Expected: PASS.
- [ ] **Step 5: Commit** `feat(compiler): the meanings of i32.add, i8x16.ne and the memory-index guard (#535)`

### Task 4: x86-64's interpreter and the three rows

**Files:**
- Create: `src/isoline/compiler/x86_64/StepRows.def` (each converted row's steps, keyed by `SelectionRowId`), `src/isoline/compiler/x86_64/Meanings.def` (per-`Mnemonic` meanings: `Lea32RM`, `Add32RR`, `Mov32RR`, `Mov64RR`, `Cmp64RR`, `Cmp32RR`, `Cmovcc64RR`, `Cmovcc64RM`, the `pcmpeqb`/`pxor` forms `I8x16Ne` uses, with flags for the compares)
- Create: `src/isoline/compiler/x86_64/StepInterpreter.hpp`, `src/isoline/compiler/x86_64/StepInterpreter.cpp`
- Modify: `src/isoline/compiler/x86_64/Selector.hpp` (`EmitterKind::Steps`, `steps(StepRowId)` builder), `Selector.cpp` (dispatch; delete the `AddRegisters` and `checkMemoryIndex32` paths it replaces), `Lowering.cpp` (delete `checkMemoryIndex32()`), `Selection.def` (the rows `I32Add`, `CheckMemoryIndex`, `CheckMemory`'s I32 row now name `steps(...)`)
- Test: `src/isoline/compiler/x86_64/StepInterpreter_test.cpp` (area `X86_64Steps`)

**Interfaces:**
- Consumes: Task 2's `Step`, `Facts`, `isWellFormed`; Task 1's `Meaning`.
- Produces:
  - `[[nodiscard]] Facts factsOf(FunctionSelection const&, uint32_t instruction)` (private to the selector)
  - `struct StepBindings { std::array<std::optional<machine::VirtualRegister>, SlotCount> registers; std::optional<GuardedAddress> address; };`
  - `void emitSteps(Writer const& writer, std::span<machine::Step const> steps, Facts facts, std::span<machine::VirtualRegister const> operands, StepBindings& bindings)`
  - Derive providers: `ZeroExtended` (calls the existing `zeroExtended()`), `BoundLess`

- [ ] **Step 1: Write the failing tests** — `X86_64Steps.rowsAreWellFormed` (`static_assert` over `StepRows.def`), `X86_64Steps.i32AddEmitsTheOldLea` (the converted row's `MachineFunction` for `(i32.add a b)` equals the instructions the deleted emitter produced: `lea r32,[a+b]`, by printing both with `CodeDump` and comparing text), `X86_64Steps.checkMemoryIndexUnderEveryFact` (Spectre on/off × high half zero/unknown: the four machine functions equal the old emitter's), `X86_64Steps.checkMemoryCopyOrLeaByOffset` (offset 0 gives `mov r64`, offset 16 gives `lea`, offset `0x8000'0000` takes the mov/add path), `X86_64Steps.factsAreReadBeforeTheFirstStep` (Review Focus 1), `X86_64Steps.trapTableIsUnchanged` (Review Focus 4).
- [ ] **Step 2: Run** `isoline_test "X86_64Steps.*"` — Expected: FAIL to compile. Record the old emitters' dumps into the test as expected text first, from the tree before the change (`git stash`, run a small dumper case, paste).
- [ ] **Step 3: Implement** the interpreter (a range-for over the steps that apply under `facts`, mapping each `StepOperand` to `writer.def/use/useDef/early/at/indexed/clampZero`, `Trap` steps through `writer.emitTrap`), the three rows, the dispatch; delete the replaced C++.
- [ ] **Step 4: Run** `isoline_test "X86_64Steps.*"` and `ctest --test-dir out/rel -L goldens -j8` — Expected: PASS, every golden unchanged.
- [ ] **Step 5: Commit** `refactor(x86-64): i32.add, the memory-index guard and the 32-bit memory check as steps (#535)`

### Task 5: arm64's interpreter and the three rows

**Files:**
- Create: `src/isoline/compiler/arm64/StepRows.def`, `src/isoline/compiler/arm64/Meanings.def` (`AddW`, `SubsWExtended`, `CselW`, `Csdb`, `CmeqV16B`, `MvnV16B` and the forms `I8x16Ne` emits, with NZCV)
- Create: `src/isoline/compiler/arm64/StepInterpreter.hpp`, `src/isoline/compiler/arm64/StepInterpreter.cpp`
- Modify: `arm64/Selector.hpp`, `arm64/Selector.cpp` (dispatch; `emitGuardPageAddress()`'s index-only path for `CheckMemoryIndex` replaced), `arm64/LoweringMemory.cpp` (delete `checkMemoryIndex32()`), `arm64/Selection.def` (`I32Add`, `CheckMemoryIndex`)
- Test: `src/isoline/compiler/arm64/StepInterpreter_test.cpp` (area `Arm64Steps`)

**Interfaces:**
- Consumes: Tasks 1–2; the same `emitSteps` signature as Task 4 over arm64's `Writer` (`arm64/Lowering.hpp`), so the two interpreters differ only in their operand mapping.
- Produces: `Derive` provider `WidenedFor`; facts `SpeculationBarrier` and `AddressFolded` read from arm64's selection.

- [ ] **Step 1: Write the failing tests** — `Arm64Steps.rowsAreWellFormed`, `Arm64Steps.i32AddEmitsTheOldAdd`, `Arm64Steps.checkMemoryIndexUnderEveryFact` (Spectre on/off × barrier after clamp or not), `Arm64Steps.i8x16NeSequenceHasItsMeaning` (the composed instruction meanings of `NotEqualBytes` equal `meaningOf(I8x16Ne)` on the 32 vectors of Task 3; the same for x86-64's legacy, VEX and AVX-512 sequences, here or in Task 4).
- [ ] **Step 2: Run** `isoline_test "Arm64Steps.*"` — Expected: FAIL to compile.
- [ ] **Step 3: Implement** as Task 4; arm64 keeps its slots in a `std::array` (not today's `pmr::map`), creating each register at its defining step.
- [ ] **Step 4: Run** `isoline_test "Arm64Steps.*"` and `ctest -L goldens -j8` — Expected: PASS, every golden unchanged.
- [ ] **Step 5: Commit** `refactor(arm64): i32.add and the memory-index guard as steps; i8x16.ne's sequences have a meaning (#535)`

### Task 6: The lint, and the form in the docs

**Files:**
- Create: `scripts/check-lowering-data.py`, `scripts/check-lowering-data_test.py`, `scripts/lowering-data-lists.txt`
- Modify: `tests/CMakeLists.txt` (a `lint`-labelled entry `lowering-data-current` running the script over both `Selection.def` and `StepRows.def` files, and `lowering-data-selftest`), `docs/compiler.md` (a section "Lowering as data": the step form, facts, derived operands, meanings, how to add a row), `docs/design/528-lowering-as-data.md` (status line)

**Interfaces:**
- Produces: `lowering-data-lists.txt` with two sections, `[emitter]` and `[meaning]`, one `<target>:<RowName>` per line, sorted.

- [ ] **Step 1: Write the failing tests** — `test_aRowThatJoinsAListIsRefused`, `test_aRowThatLeftAListMustBeRemovedFromIt`, `test_listsMatchTheTables` (over small fixture `.def` texts).
- [ ] **Step 2: Run** `python3 -I scripts/check-lowering-data_test.py` — Expected: FAIL (no script).
- [ ] **Step 3: Implement** the script (parses `ISOLINE_SELECTION(` and `ISOLINE_ARM64_SELECTION(` rows; a row is in `[emitter]` while its emitter is `special(`, `sequence(` or a C++ shape not yet `steps(`; in `[meaning]` while its root operation has no row in `OperationMeanings.def`); generate the initial file from today's tables.
- [ ] **Step 4: Run** the selftest and `ctest --test-dir out/rel -R lowering-data` — Expected: PASS.
- [ ] **Step 5: Commit** `test(lint): rows that still name a C++ emitter, and rows without a meaning, may only shrink (#535)`

### Task 7: Stage 1's gate

- [ ] **Step 1:** Build release; run `ctest -L goldens -j8` — Expected: all pass, `git status tests/determinism` clean.
- [ ] **Step 2:** Interleave five runs each of the old and new `isoline_test "[.perf]" -c Hostile.compileTimeOf16MiBModule` and `…SimdSmithModule` (old = the stage 0 branch's build) — Expected: medians within 2 %, arena peak not above the baseline. Record both in `docs/compiler.md`.
- [ ] **Step 3:** Run the x86-64 build under Rosetta (memory `x86-checks-from-arm64-mac`) for `X86_64Steps.*` and the x64 goldens, or ask the desktop on-demand session for one run — Expected: PASS.
- [ ] **Step 4: Commit** the measurements; tick #535's tasks in a signed comment.

---

## Stage 2 (#536)

### Task 8: Every integer operation's meaning

**Files:** Modify `intermediate/OperationMeanings.def`; Test `intermediate/OperationMeanings_test.cpp`.

**Interfaces:** Produces rows for every i32 and i64 operation of `Operations.def`: arithmetic, comparisons, shifts and rotates (count masked by the operation, as Wasm does), extensions, `clz`/`ctz`/`popcnt` (as an `IfThenElse` ladder over `Extract`s), `div`/`rem` with `trapsWhen` (zero divisor; signed overflow for `div_s`), and the wide arithmetic (`i64.add128`, `sub128`, `mul_wide_s/u`).

- [ ] **Step 1: Test** `OperationMeanings.everyIntegerOperationAgreesWithNumerics`: a table of (operation, `numerics::` function) rows, evaluated on the 64-value edge set squared (and its trap set); plus `everyIntegerOperationHasAMeaning` iterating `Operations.def`'s integer rows.
- [ ] **Step 2: Run** — Expected: FAIL (missing rows).
- [ ] **Step 3: Implement** the rows.
- [ ] **Step 4: Run** — Expected: PASS.
- [ ] **Step 5: Commit** `feat(compiler): the meaning of every integer operation, checked against numerics (#536)`

### Task 9: The integer instructions' meanings, checked against executed code

**Files:** Modify `x86_64/Meanings.def`, `arm64/Meanings.def`; Create `src/isoline/compiler/machine/testing/ExecuteOne.hpp/.cpp` (assembles one instruction with the target's encoder into code memory, runs it on inputs, returns results and flags; only where the host runs the target, else `SKIP`); Test `x86_64/Meanings_test.cpp`, `arm64/Meanings_test.cpp`.

**Interfaces:** Produces meanings, results and flags, for every mnemonic an integer or guard row emits (the lint's later `[meaning]` check lists the mnemonics a converted row uses and requires each to have one).

- [ ] **Step 1: Test** `X86_64Meanings.agreeWithTheCpu` and `Arm64Meanings.agreeWithTheCpu`: per mnemonic, 256 inputs from the edge set, executed and evaluated, results and flags equal.
- [ ] **Step 2: Run** — Expected: FAIL. Run x86-64's under Rosetta or on the desktop session.
- [ ] **Step 3: Implement** the meanings.
- [ ] **Step 4: Run** — Expected: PASS on both architectures.
- [ ] **Step 5: Commit** `test(compiler): the integer instructions' meanings agree with the CPU, results and flags (#536)`

### Task 10: What each pattern guarantees

**Files:** Modify both `Selector.hpp` (a `constexpr` `guaranteeOf(Pattern)` returning a meaning predicate over the operands); Test `machine/Steps_test.cpp` or each target's `Selector_test.cpp`.

- [ ] **Step 1: Test** `X86_64Selector.patternGuaranteesHold` and the arm64 twin: for every pattern with a guarantee (`RhsNonZeroConst` → `rhs != 0`, `RhsConst32` → `rhs` fits a signed 32-bit, `HighRhsConst8`, the arm64 immediate patterns → encodable), random IR instructions that match satisfy it, and one that does not match violates it.
- [ ] **Steps 2–5:** run (FAIL), implement, run (PASS), commit `feat(compiler): what each selection pattern guarantees of its operands (#536)`.

### Task 11: x86-64's integer rows as steps

**Files:** Modify `x86_64/StepRows.def`, `Selection.def`, `Selector.cpp`, `Lowering.cpp` (delete each emitter converted); Test `x86_64/StepInterpreter_test.cpp`.

Rows: the `lea` forms (`AddImmediate`, `AddOfAddImmediate`, `AddRegisters` (done), `ScaledAdd`), `Constant`, `Select`, `CompareSelect`, the `compare*`/`testZero`/`carryChain*`/`of(…)` integer shapes, `Div`/`Rem` signed and unsigned with their traps, the two `…Const` division forms (`machine/ConstantDivision.hpp` stays the computation; its result enters as an `InstructionImmediate` transform), and `Clz`/`Ctz`/`Popcnt` without LZCNT, BMI1 or POPCNT.

- [ ] **Step 1: Test** per converted family, `X86_64Steps.<family>EmitsTheOldCode`, recorded from the tree before the change as in Task 4.
- [ ] **Step 2: Run** — Expected: FAIL.
- [ ] **Step 3: Implement**, family by family, each ending with `ctest -L goldens -j8` green before the next.
- [ ] **Step 4: Run** the lint — Expected: the `[emitter]` list lost every converted x86-64 integer row.
- [ ] **Step 5: Commit** one commit per family: `refactor(x86-64): <family> as steps (#536)`.

### Task 12: x86-64's guards as steps

**Files:** As Task 11. Rows: `CheckMemory` (both widths, `checkMemory64`'s saturation), `GuardAddress` (with the index-clamped shortcut as a fact), `ClampAddress`, `InBoundsAddress`, `UnguardedAddress`, `CheckTable`, `LoadTableRow` (`TrapIfSubject`), `CheckFunctionReference`, `CheckArrayIndex` (the 16-byte element's `shl 4` under a fact), `CheckAlignment`; meanings from `Guards.hpp` (Task 3's pattern).

- [ ] **Step 1: Test** `X86_64Steps.<guard>EmitsTheOldCode` under every fact combination, and `X86_64Steps.<guard>ClampIsTheTrapCondition` (Review Focus 5: evaluate the clamp's `cmov` condition and the trap's on the edge set; equal).
- [ ] **Steps 2–5:** as Task 11; commits `refactor(x86-64): <guard> as steps (#536)`.

### Task 13: arm64's integer rows as steps

As Task 11 for arm64: `Constant`, `SameRegister`, `CompareSelect`, the `of(…)` integer shapes, `divide` (4 rows, with traps), the bit counts without CSSC.

### Task 14: arm64's guards as steps

As Task 12 for arm64: `CheckMemory` (three forms by `IndexClamp`, `endIsAWordAdd` and constant span), `GuardPageAddress`'s rows, `GuardAddress`, `InBoundsAddress`, `CheckAlignment`, `CheckTable`, `LoadTableRow` (`TrapIfZeroSubject`), `CheckFunctionReference`, `CheckArrayIndex`, and the contained store check; `csdb` under `SpeculationBarrier`; the folded address (`AddressFolded`) binds a `GuardedAddress` and emits nothing.

### Task 15: The gate and the pull request

- [ ] **Step 1:** The lint: no integer or guard row in either list.
- [ ] **Step 2:** `ctest -L goldens -j8` on arm64 (here) and x86-64 (Rosetta or the desktop session): all pass, no golden changed.
- [ ] **Step 3:** Compile time and arena peak, interleaved as Task 7: within 2 %; else switch the hot rows to approach 3 of the design (pre-expanded variants) and measure again.
- [ ] **Step 4:** Final whole-branch review by a fresh reviewer; fix pass.
- [ ] **Step 5:** One pull request, `Closes #535`, `Closes #536`, on top of stage 0's merge, labelled `ci:full`, naming the goldens it ran and its compile time against the baseline.
