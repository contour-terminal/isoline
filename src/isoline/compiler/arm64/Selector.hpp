// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64 instruction selection, driven by one table: Selection.def's rows, each {name, root operation,
// pattern, requires, cost, emitter}, grouped by root operation in Operation order and tried in table order
// (P5 Decision "Instruction selection: table-driven maximal munch", P6 Decision "Instruction selection"). A
// row applies when the target has every CPU feature it requires and its pattern matches the instruction's
// operands; its emitter is data: an EmitterKind and the forms, condition and parameter it is given,
// interpreted by the selector, so that rows of one shape (every three-register operation, every comparison)
// share one emitter. Every operation with rows has a baseline row (no feature, pattern Any) last among them,
// which every other row falls back to.
//
// The table is built task by task (P6 Task 8 ruling): an operation either has its rows here or stands in
// PendingOperationTable with the task that brings them, and selecting a function that uses a pending one
// refuses with UnsupportedTarget rather than guessing. Each later task empties its part of the pending table;
// the last asserts it empty.
//
// Selection walks each block bottom-up to decide what each instruction folds: a single-use comparison into
// its branch or select; a single-use shift by a constant into its user's shifted-register operand; a
// single-use multiply into its user's madd or msub; a constant into an immediate. Every folded instruction is
// Pure, so it moves to its user unchanged in meaning (P5 Decision "Effects are a column"; a load's fold,
// which may pass only Pure and MayTrap instructions, is Task 11's). It then emits each block top-down, in
// reverse postorder so that every value is defined before it is read, splitting critical edges as it goes
// (R6): no block is added after selection. Constants are synthesized (synthesizeConstant(),
// Pseudo::MoveConstant), and a constant shift amount is masked to its width before it folds, as Wasm masks
// it.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>

#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/arm64/DivisionOverflow.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::arm64
{

/// What a row asks of its root instruction's operands beyond their types: the Pattern column.
enum class Pattern : uint8_t
{
    Any,                    ///< Nothing: every operand in a register.
    RhsArithmeticImmediate, ///< The second operand a constant add/sub takes: imm12, imm12 << 12, or negated.
    RhsLogicalImmediate,    ///< The second operand a constant a logical instruction's bit mask encodes.
    RhsShiftImmediate,      ///< The second operand a constant shift amount, masked to the width.
    RhsShiftedRegister, ///< The second operand a single-use shl, shr_s or shr_u by a constant, in the block.
    MultiplyAccumulate, ///< An operand a single-use integer mul, in the block: madd or msub.
    BitTestIntoBranch,  ///< A branch on a single-bit and, or its comparison with zero: tbz or tbnz.
    ZeroTestIntoBranch, ///< A branch on an integer eq or ne with zero, or an eqz: cbz or cbnz.
    CompareIntoBranch,  ///< A branch on an integer comparison of one use, in the block: cmp and b.cond.
    FloatCompareIntoBranch, ///< A branch on a float comparison of one use, in the block: fcmp and b.cond.
    CompareIntoSelect,      ///< A select on a comparison of one use, in the block: cmp or fcmp, and csel.
    /// The function's entry: the FunctionEntry poll first in the entry block, or the frame's charge first or
    /// right after it, which the prologue runs (Pseudo::Entry).
    FunctionEntry,
};

/// The last Pattern enumerator.
inline constexpr auto LastPattern = Pattern::FunctionEntry;

/// What interprets a row: the shape of the code it emits.
enum class EmitterKind : uint8_t
{
    Nothing,             ///< Emits nothing: a removed instruction.
    Constant,            ///< An integer constant: MoveConstant, synthesized at its width.
    FloatConstant,       ///< A float constant of its type: floatConstant(), by FloatFormTable's forms.
    CompareZero,         ///< subs of the operand and #0 (form), then cset of condition: eqz.
    CompareImmediate,    ///< subs of an immediate (form), or adds of its negation (alternate); cset.
    Compare,             ///< subs of two registers (form), then cset of condition.
    FloatCompare,        ///< fcmp (form), then cset of condition.
    Unary,               ///< One instruction of a Def and a Use (form): clz, Cssc's ctz and cnt.
    UnaryPair,           ///< Two of them through a temporary: form, then alternate (rbit, clz).
    PopulationCount,     ///< fmov into a vector (form), cnt v.8b, addv b, fmov back.
    Binary,              ///< Three registers: form.
    ArithmeticImmediate, ///< A register and an immediate: form, or alternate for the negated value.
    LogicalImmediate,    ///< A register and a bit mask: form.
    ShiftedRegister,     ///< A register and the folded shift's operand, shifted: form.
    MultiplyAccumulate,  ///< The folded mul's operands and the other operand: form (madd, msub).
    Multiply,            ///< madd (form) with the zero register as its addend.
    ShiftImmediate,      ///< A bitfield move (form) by the masked amount, in the parameter's direction.
    RotateLeft,          ///< The amount negated, then a rotate right (form).
    Move,                ///< orr (form) from the zero register: a W-register copy that clears the upper word.
    Extend,              ///< A bitfield move (form) of bits 0 … parameter.
    Divide,          ///< A zero divisor trapped (cbz), the parameter's overflow check, the division (form).
    Remainder,       ///< A zero divisor trapped, the division (form), the remainder by msub (alternate).
    TruncateChecked, ///< NaN and the root's bounds trapped, then the truncating conversion (form).
    CopySign,        ///< The magnitude's and the sign's bits through General registers: copySign().
    CanonicalizeNan, ///< A NaN replaced by the canonical NaN of its width: canonicalizeNan().
    Select,          ///< A comparison of the condition with #0, then a conditional select by type.
    CompareSelect,   ///< The folded comparison's flags, then a conditional select by type.
    LoadContext,     ///< A context value: the step countdown, memory 0's base or bound.
    StoreContext,    ///< The step countdown stored.
    Poll,            ///< Pseudo::Poll on the countdown's copy, which it defines.
    PollStored,      ///< Pseudo::PollStored.
    EntryPoll,       ///< The FunctionEntry poll, run by the prologue: Pseudo::Entry's.
    EnterFrame,      ///< The call depth, then the stack values, each trapping CallStackExhausted.
    EntryCharge,     ///< The frame's charge, run by the prologue: Pseudo::Entry's.
    LeaveFrame,      ///< The depth and the stack values given back.
    Call,            ///< A direct call (Pseudo::CallDirect).
    CallImport,      ///< A call of an import through its dispatch row (Pseudo::CallDispatched).
    CallStub,        ///< A runtime stub under the host convention (Pseudo::CallStub), its status tested.
    TrapIf,          ///< A comparison of the condition with #0, then Pseudo::TrapIf on ne.
    TrapIfSubject,   ///< The same, its site storing the subject (Pseudo::TrapIfSubject).
    // The control group, which starts here, branches; every kind before it computes a value.
    Jump,           ///< b (form), its arguments the edge's.
    Branch,         ///< cbnz (form) of the condition to the first target, b to the second.
    BitTestBranch,  ///< tbnz or tbz of the folded bit, b to the second target.
    ZeroTestBranch, ///< cbz or cbnz of the folded comparison's operand, b to the second target.
    CompareBranch,  ///< The folded comparison's flags, b.cond to the first target, b to the second.
    Switch,         ///< Pseudo::Switch: the clamped index through a jump table of count + 1 entries.
    Return,         ///< The results to their registers or the result area, then Pseudo::Return.
    Trap,           ///< Pseudo::Trap of its code.
};

/// The direction a ShiftImmediate row shifts in: its parameter.
enum class ShiftDirection : uint8_t
{
    Left,  ///< lsl: the bitfield move's ubfiz form.
    Right, ///< lsr or asr: the bitfield move's ubfx or sbfx form.
};

/// The Emitter column: what interprets a row, and the data it is given.
struct Emission
{
    EmitterKind kind = EmitterKind::Nothing; ///< The emitter.
    Mnemonic form = Mnemonic::Brk;           ///< Its main instruction form.
    Mnemonic alternate = Mnemonic::Brk;      ///< A second form: the negated immediate's, the second step's.
    ConditionCode condition = ConditionCode::Equal; ///< A comparison's condition: when its result is 1.
    uint8_t parameter = 0; ///< A ShiftDirection, an extension's top bit, or a DivisionOverflow.

    /// Whether both emit alike.
    [[nodiscard]] constexpr bool operator==(Emission const&) const noexcept = default;
};

/// The spelling of Selection.def's Emitter column.
namespace emitters
{
    using enum Mnemonic;

    /// Nothing at all.
    constexpr Emission nothing() noexcept
    {
        return Emission { .kind = EmitterKind::Nothing };
    }

    /// An emitter of @p kind with nothing but its kind.
    constexpr Emission special(EmitterKind kind) noexcept
    {
        return Emission { .kind = kind };
    }

    /// An emitter of @p kind with the form @p form.
    constexpr Emission of(EmitterKind kind, Mnemonic form) noexcept
    {
        return Emission { .kind = kind, .form = form };
    }

    /// An emitter of @p kind with the forms @p form and @p alternate.
    constexpr Emission pair(EmitterKind kind, Mnemonic form, Mnemonic alternate) noexcept
    {
        return Emission { .kind = kind, .form = form, .alternate = alternate };
    }

    /// An emitter of comparison @p kind of @p form (and @p alternate for a negated immediate) whose result is
    /// 1 on @p condition.
    constexpr Emission compare(EmitterKind kind,
                               Mnemonic form,
                               Mnemonic alternate,
                               ConditionCode condition) noexcept
    {
        return Emission { .kind = kind, .form = form, .alternate = alternate, .condition = condition };
    }

    /// A ShiftImmediate of bitfield move @p form, shifting in @p direction.
    constexpr Emission shiftImmediate(Mnemonic form, ShiftDirection direction) noexcept
    {
        return Emission { .kind = EmitterKind::ShiftImmediate,
                          .form = form,
                          .parameter = static_cast<uint8_t>(direction) };
    }

    /// An Extend of bitfield move @p form, of bits 0 … @p topBit.
    constexpr Emission extend(Mnemonic form, uint8_t topBit) noexcept
    {
        return Emission { .kind = EmitterKind::Extend, .form = form, .parameter = topBit };
    }

    /// A Divide by @p form (sdiv or udiv), checking @p overflow.
    constexpr Emission divide(Mnemonic form, DivisionOverflow overflow) noexcept
    {
        return Emission { .kind = EmitterKind::Divide,
                          .form = form,
                          .parameter = static_cast<uint8_t>(overflow) };
    }
} // namespace emitters

/// The Requires column's spelling: the CPU features a row needs, Baseline for none.
namespace requirements
{
    inline constexpr auto Baseline = machine::CpuFeatures {};                             ///< Every arm64.
    inline constexpr auto Cssc = machine::CpuFeatures {}.with(machine::CpuFeature::Cssc); ///< FEAT_CSSC.
} // namespace requirements

/// A row of the selection table: one enumerator per row of Selection.def, in its order. A byte holds Tasks 8
/// to 10's 220 rows, and clang-tidy's performance-enum-size refuses a wider type until the rows need it: the
/// 257th row is a compile error here (an enumerator the byte cannot represent) and widens it to uint16_t,
/// which SelectionTable's static_assert then holds the count to.
enum class SelectionRowId : uint8_t
{
#define ISOLINE_ARM64_SELECTION(name, root, pattern, requirement, cost, emitter) name,
#include <isoline/compiler/arm64/Selection.def>
#undef ISOLINE_ARM64_SELECTION
};

/// One row of the selection table.
struct SelectionRow
{
    SelectionRowId row;               ///< The row; equal to its index.
    std::string_view name;            ///< Its name.
    intermediate::Operation root;     ///< The operation it selects.
    Pattern pattern;                  ///< What it asks of the operands.
    machine::CpuFeatures requirement; ///< The CPU features it needs; none for every arm64.
    uint8_t cost;                     ///< The instructions it emits, about: the statistics'.
    Emission emitter;                 ///< What emits it.
};

/// Every selection row, in Selection.def's order.
inline constexpr auto SelectionTable = std::to_array<SelectionRow>({
#define ISOLINE_ARM64_SELECTION(rowName, rowRoot, rowPattern, rowRequires, rowCost, rowEmitter) \
    SelectionRow { .row = SelectionRowId::rowName,                                              \
                   .name = #rowName,                                                            \
                   .root = intermediate::Operation::rowRoot,                                    \
                   .pattern = Pattern::rowPattern,                                              \
                   .requirement = requirements::rowRequires,                                    \
                   .cost = (rowCost),                                                           \
                   .emitter = [] {                                                              \
                       using namespace emitters;                                                \
                       using enum EmitterKind;                                                  \
                       using enum ConditionCode;                                                \
                       using enum ShiftDirection;                                               \
                       using enum DivisionOverflow;                                             \
                       return rowEmitter;                                                       \
                   }() },
#include <isoline/compiler/arm64/Selection.def>
#undef ISOLINE_ARM64_SELECTION
});

/// How many selection rows there are.
inline constexpr auto SelectionRowCount = SelectionTable.size();

static_assert(SelectionRowCount - 1 <= std::numeric_limits<std::underlying_type_t<SelectionRowId>>::max(),
              "every row has a SelectionRowId");

/// One operation no row selects yet, and the P6 task that brings its rows.
struct PendingOperation
{
    intermediate::Operation operation; ///< The operation.
    uint8_t owner;                     ///< The task of the plan that adds its rows.
};

/// Every operation without rows yet, in Operation order (P6 Task 8 ruling): Task 11's memory, tables,
/// references and globals, which it moves from here into Selection.def.
inline constexpr auto PendingOperationTable = std::to_array<PendingOperation>({
#define ISOLINE_ARM64_PENDING(operationName, ownerTask) \
    PendingOperation { .operation = intermediate::Operation::operationName, .owner = (ownerTask) },
#include <isoline/compiler/arm64/PendingSelection.def>
#undef ISOLINE_ARM64_PENDING
});

/// Where an operation's rows lie in SelectionTable: [begin, end).
struct RowRange
{
    uint16_t begin = 0; ///< Its first row.
    uint16_t end = 0;   ///< One past its last.
};

/// Per Operation, its rows in a table of SelectionTable's shape.
using RowRanges = std::array<RowRange, intermediate::OperationCount>;

/// Per Operation, the rows of @p table whose root it is: [the first, one past the last); an empty range for
/// an operation without rows. The one grouping of a table by operation, which the selector and the tests run.
/// @param table The rows, grouped by root operation.
/// @return The ranges.
[[nodiscard]] constexpr RowRanges rowsByOperation(std::span<SelectionRow const> table) noexcept
{
    auto ranges = RowRanges {};
    for (auto const index: std::views::iota(std::size_t { 0 }, table.size()))
    {
        auto& range = ranges[static_cast<std::size_t>(table[index].root)];
        if (range.begin == range.end)
            range.begin = static_cast<uint16_t>(index);
        range.end = static_cast<uint16_t>(index + 1);
    }
    return ranges;
}

/// Per Operation, its rows in SelectionTable; an empty range for a pending one.
inline constexpr auto RowsByOperation = rowsByOperation(SelectionTable);

/// Whether @p table is in order: one row per enumerator at its index; rows grouped by root operation in
/// Operation order; every operation either pending or with rows, never both, its last row its baseline
/// (needing no feature, matching Any); and @p pending in Operation order without repeats.
/// @param table The rows; SelectionTable by default.
/// @param ranges Per operation, its rows in @p table; RowsByOperation by default.
/// @param pending The operations without rows; PendingOperationTable by default.
[[nodiscard]] constexpr bool isSelectionTableComplete(
    std::span<SelectionRow const> table = SelectionTable,
    std::span<RowRange const> ranges = RowsByOperation,
    std::span<PendingOperation const> pending = PendingOperationTable) noexcept
{
    auto index = std::size_t { 0 };
    auto previous = std::size_t { 0 };
    for (auto const& row: table)
    {
        auto const root = static_cast<std::size_t>(row.root);
        if (static_cast<std::size_t>(row.row) != index++ || root < previous)
            return false;
        previous = root;
    }
    auto isPending = std::array<bool, intermediate::OperationCount> {};
    auto next = std::size_t { 0 };
    for (auto const& entry: pending)
    {
        auto const operation = static_cast<std::size_t>(entry.operation);
        if (operation < next)
            return false;
        next = operation + 1;
        isPending[operation] = true;
    }
    for (auto const operation: std::views::iota(std::size_t { 0 }, ranges.size()))
    {
        auto const& range = ranges[operation];
        if ((range.begin == range.end) != isPending[operation])
            return false;
        if (range.begin == range.end)
            continue;
        auto const& baseline = table[range.end - 1];
        if (baseline.requirement != machine::CpuFeatures {} || baseline.pattern != Pattern::Any)
            return false;
    }
    return true;
}

static_assert(
    isSelectionTableComplete(),
    "SelectionTable must hold its rows in Operation order, every operation either pending or with its "
    "baseline row last");

/// How often each row was selected, by one selector.
struct SelectionStatistics
{
    std::array<uint64_t, SelectionRowCount> hits {}; ///< Per row, its selections.

    /// How often @p row was selected.
    [[nodiscard]] uint64_t hitsOf(SelectionRowId row) const noexcept
    {
        return hits[static_cast<std::size_t>(row)];
    }
};

/// The instruction selector for one target description: selects functions one at a time, counting the rows it
/// selects. Configured at construction; not shared between threads (its statistics are its own).
class Selector
{
  public:
    /// A selector generating code for @p features, passing arguments under @p internal, by @p table's rows.
    /// @param features The CPU features rows may require.
    /// @param internal The internal convention, which the function's arguments arrive under.
    /// @param table The rows: SelectionTable, or a table of its shape a test owns. Referenced, so it must
    ///              outlive the selector.
    Selector(machine::CpuFeatures features,
             machine::ConventionRow const& internal,
             std::span<SelectionRow const> table) noexcept:
        _features { features }, _internal { &internal }, _table { table }, _ranges { rowsByOperation(table) }
    {
    }

    /// Selects @p function.
    /// @param function A verified, optimized function.
    /// @param context The compile's context: its configuration, the module, the cancellation and the arena.
    /// @return The machine function, its critical edges split; Cancelled; or UnsupportedTarget for a function
    ///         that uses an operation of PendingOperationTable.
    [[nodiscard]] std::expected<machine::MachineFunction, CompileError> select(
        intermediate::Function const& function, machine::SelectionContext const& context);

    /// The rows selected so far.
    [[nodiscard]] SelectionStatistics const& statistics() const noexcept { return _statistics; }

  private:
    machine::CpuFeatures _features;
    machine::ConventionRow const* _internal;
    std::span<SelectionRow const> _table;
    RowRanges _ranges; ///< Per operation, its rows in _table.
    SelectionStatistics _statistics {};
};

/// The name of @p row.
[[nodiscard]] constexpr std::string_view nameOf(SelectionRowId row) noexcept
{
    return SelectionTable[static_cast<std::size_t>(row)].name;
}

} // namespace isoline::compiler::arm64
