# Lowering as data (#528)

Status: implemented by stages 1 to 7 (#535–#541). Every lowering is data: the five lists of
`scripts/lowering-data-lists.txt` are empty, the rows are compiled at build time with the interpreter as their
reference, and compiling stays at or below master's cost (measured 2026-12-26 at `aa593bef2` against master
`b6e879da1`, instructions retired without process startup: 16 MiB module −2.18 %, SimdSmith module −1.64 %).
First written 2026-12-25 against `7ce85274e` as the design for stage 1.

## Intent

Every row of both `Selection.def` files says what it emits as data, and what that computes, so that a solver can
check a row (#531) and a new target or instruction form is a matter of rows. The generated code does not change:
every pull request of #528 leaves every golden of #534 as it is, and compile time stays within 2 % of the
baseline recorded in `docs/compiler.md`.

## Constraints

- **Same bytes, same virtual registers.** A converted row makes the same `Writer` calls in the same order as the
  C++ it replaces: the same `general()`/`vector()`/`wide()` creations, the same `def`/`use`/`useDef`/`early`
  operands, `emit` against `emitTrap`. The register allocator sees the order, so it is part of the bytes.
- **Compile time.** Steps were interpreted once per selected instruction (stages 1 to 6); since stage 7 each row is
  compiled at build time instead (**Compiled rows**, below), the interpreter kept as the reference. What depends
  only on the row is decided at build time (`constexpr`); what depends on the instruction is a fact computed once,
  then tested by mask.
- **The build's constexpr budget** is already split (x86-64's `isWellFormed()` runs in 8 parts); new checks are
  split the same way.

## Approaches

1. **One step form in `compiler/machine/`, interpreted through a per-target `Writer` trait** (chosen). Shared types
   for steps, facts, slots and meanings; one interpreter skeleton; each target supplies its operand kinds, its
   two-address and encoding rules and its derived-operand providers. A new target adds rows and a trait.
2. **Grow each target's `SequenceStep` on its own**, with a shared meaning layer. The least churn, but two
   interpreters, two well-formedness checks and two lints, against #528's aim that a new target be rows.
3. **Pre-expanded variants**: flatten each row at build time into one step list per combination of the facts it
   names, and index it by the instruction's fact mask. No step tests at compile time, but larger tables and more
   constexpr work. Kept as the fallback should approach 1 miss the 2 % budget. Stage 7 shipped a form of it
   (**Compiled rows**, below): not one list per fact combination, but each row's steps as constants of a template
   instantiation, whose facts the compiler tests by mask and whose kinds, slots and extents fold away.

## The step form

```
struct Step
{
    StepKind kind;          // Instruction, Pseudo, Trap, Constant, Copy, Derive, Bind
    uint16_t form;          // the target's Mnemonic or Pseudo
    std::array<StepOperand, 5> operands; uint8_t count;
    Facts when;  Facts unless;   // the step applies when every `when` fact holds and no `unless` fact does
    TrapCode trap;          // a Trap step's code
};
struct StepOperand { Slot slot; Role role; uint8_t a; uint8_t b; int32_t value; };
```

- **Slots** name values: the instruction's operands and result (`Operand0..3`, `Result`), temporaries of each
  register class (`General0..n`, `Float0..n`, `Vector0..n`), and non-registers: `Immediate(value)`,
  `InstructionImmediate(k, transform)` (an immediate of the IR instruction: an offset, a lane, a count, masked or
  offset), `Condition(code)`, `Memory(base, index, scale, displacement)` built from slots, `ClampZero` (the
  function's zero constant), and `Pool(constant)`.
- **Roles** are the `Writer` operand kinds: `Def`, `Use`, `UseDef`, `Early`.
- **Facts** are one `machine::Facts` set per instruction (128 bits, two words, #541's E12), computed once by the
  target before its row's steps run: `OffsetIsZero`, `OffsetFitsDisplacement`, `ImmediateEncodes`,
  `SpectreGuard`, `SpeculationBarrier`, `IndexClamp` (`memoryClampOf()`), `HighHalfZero`, `AddressFolded`,
  `SharedLimit`, and the facts later stages appended (`machine/Steps.hpp`'s `Fact`). CPU features stay in the row's
  `requirement`, which is already decided when the row is chosen.
- **Derived operands** (`Derive` steps) are small named providers that keep today's memos: `ZeroExtended(slot)`
  (`zeroExtended()`, memoized per block by `Writer::zeroExtensionOf()`), `BoundLess(slot, size)`, arm64's
  `WidenedFor(slot)`. Each has a meaning of its own, so it is as checkable as a step. A provider is C++, so each
  target's `StepProviders.def` is a table of them, each row marked `EmitsNothing` or `EmitsCode` with its meaning,
  and the lint lists those that emit code (`[provider]`), which only shrinks as later stages make them steps.
- **Results** may be composite: a guard's `Bind` step returns a `GuardedAddress { base, index, displacement }` of
  slots instead of one register.

**Well-formedness at build time**, as `isWellFormed()` does today, under every combination of the facts a row
names: each slot is defined once before it is read, each operand's kind is the form's (the encoding row's slot),
each register is of its form's class. A row that names k facts is checked under 2^k masks; rows name few.

## Compiled rows (stage 7)

Stage 7 compiled the rows (#541; `docs/compiler.md`, "Lowering as data", **Compiled rows**): each target's
`CompiledStepRows` holds a function per `StepRows.def` row, generated from the `.def` (`emitStepRow()` calls it), and
an expansion is walked by `expandCompiled<Source>()` / `expandCompiledSection<Source>()` over
`machine::compiledExpansion()` / `machine::compiledSection()`, its source a pseudo's row (`ExpansionRowSteps<P>`), an
array (`machine::ExpansionArraySteps`) or a table's row (`machine::TableRowSteps`), a row chosen at run time among
its candidates by `expandRow<P...>()` or `machine::visitIndexed<Count>()`. The interpreters (`emitSteps()`,
`interpretExpansion()`) are the reference: the equivalence tests (`*Steps.compiledRowsEmitWhatTheInterpreterDoes`,
`X86_64Steps.everyCompiledRowEmitsWhatTheInterpreterDoes`, `*Expansion.compiledBodiesEmitWhatTheInterpreterDoes`)
hold every compiled walk to them, emission for emission. The routines (`Routines.def`) are compiled the same way
(`expandCompiled<>` over their arrays or `RoutineTable`'s rows, in each `Trampoline.cpp`).

## Meaning

A meaning is an expression over bit vectors, a small DAG of nodes stored in tables:

```
struct MeaningNode { MeaningOp op; uint8_t width; uint16_t lhs, rhs, third; uint64_t literal; };
```

Ops: `Variable(slot)`, `Constant`, `Add`, `Sub`, `Mul`, `And`, `Or`, `Xor`, `Not`, `Shl`, `Lshr`, `Ashr`,
`Rotl`, `Rotr`, `Extract(hi, lo)`, `ZeroExtend`, `SignExtend`, `Concat`, `Equal`, `UnsignedLess`, `SignedLess`,
`IfThenElse`, `Load(address, bytes)` (an uninterpreted memory), and the flags of each target as explicit values
(x86-64's CF, ZF, SF, OF; arm64's NZCV), so that a condition code is a predicate over them.

- **Per IR operation**, beside `Operations.def`: `OperationMeanings.def` gives each operation's result and, where it
  traps, its trap condition and `TrapCode`. A guard's meaning states its Spectre clamp too: what it gives where it clamps
  (`clampedResult`: its pointer 0, or the address an index 0 forms) and, for a clamp on a condition of its own,
  that condition (`clampWhen`); the others clamp exactly where they trap. The guard meanings restate
  `intermediate/Guards.hpp` term by term, held equal by edge tests on both targets: a conscious deviation from
  stating a thing once, since Guards.hpp's functions are C++, not expressions a solver reads.
- **Per `Mnemonic`**, beside each target's `Encodings.def`: `Meanings.def` gives what the instruction writes, its
  operands named by their position in the encoding row.
- A row's meaning is its steps' mnemonic meanings composed in order; the verifier (#531) proves that equal to the
  operation's meaning under the row's pattern.

Two readers over one visitor: a `constexpr` evaluator over `uint64_t` (and 128-bit pairs), which the unit tests
use to spot-check rows on chosen values, and an SMT-LIB printer, used by tools only and never linked into the
library.

## The lint

`check-lowering-data` (the `lint` label) computes from the tables five lists: the rows that still name a C++
emitter of their own (`special()`, x86-64's `sequence()`, and the generic C++ shapes not yet steps), the rows
without a meaning, the Derive step providers marked `EmitsCode` in a target's `StepProviders.def`, and (stage 7,
#541's E23) each target's pseudos whose expansion has no rows in its `ExpansionRows.def` (`[expansion]`) and each
`RoutineKind` of its `Target.hpp` without rows in its `Routines.def` (`[routine]`). It compares them with `scripts/lowering-data-lists.txt`, which must name exactly those rows, so a name that
left a list is removed from the file in the same change. It compares the file with its copy at the merge base of
`HEAD` and `origin/master` too (or with the file `--base` names), and refuses a line that copy has not, so no name
joins a list and the lists only shrink, reaching empty at stage 7. Where git, the ref or the file at the merge base
is missing (an offline tarball, the file's first version), there is no base and only the match is checked; a
section the base has no heading for is new, and not held to it.

## Stage 1's three rows

- **Integer:** `I32Add` on both targets (x86-64's `special(AddRegisters)`, arm64's `of(Binary, AddW)`).
- **A guard with a trap and a clamp:** `CheckMemoryIndex` (x86-64's `checkMemoryIndex32()`, arm64's
  `GuardPageAddress` via `emitGuardPageAddress()`, a row since folded into its `CheckMemory` rows and deleted),
  plus x86-64's `CheckMemory` at 32 bits for its copy-or-`lea` choice by offset.
- **A vector sequence:** `I8x16Ne` (four sequences: x86-64 legacy, VEX and AVX-512, arm64), whose steps are data
  already, so it proves the meaning layer.

## Batching (owner, 2026-12-25)

To save CI cycles, the stages are stacked: stage 0 lands alone, since no row converts before its goldens are on
`master`; stages 1 and 2 go up together on top of it; stages 3 to 7, which are independent, go in as few pull
requests as stay reviewable. Every pull request still names the goldens it ran and its compile time against the
baseline.

## Left to the builder

The exact enumerators, the providers' names, how a target's trait plugs in (a template parameter, so that the
interpreter inlines it), and where a meaning table is split to stay within the constexpr budget.
