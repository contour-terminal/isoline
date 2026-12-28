// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's generated routines as post-allocation steps (#541's Task L8, machine/Routines.hpp), rows of
// Routines.def: each routine's sequences, joined and measured at build time, and RoutineTable, one row per
// RoutineKind. Trampoline.cpp interprets them, through traits that compute what a routine's lists hold as the
// walk asks for it.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/arm64/ExpansionRows.hpp>
#include <isoline/compiler/arm64/FrameRows.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/HostBoundary.hpp>
#include <isoline/compiler/machine/Routines.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/TypedHostFrame.hpp>

namespace isoline::compiler::arm64
{

/// An operand of a routine's table (machine::expansion::tableOperand()), past TailOperand's.
enum class RoutineOperand : uint8_t
{
    RecordState = 96,     ///< [x9, #state]: a typed entry's record's execution state.
    RecordContext,        ///< [x9, #context]: its instance context.
    RecordFunction,       ///< [x9, #function]: its function's code.
    RecordResults,        ///< [x9, #results]: its result cells' address.
    RecordWord,           ///< The word of a typed entry's area that keeps the record.
    KeptAreaPointer,      ///< [sp, #16]: the result area's pointer beside a host adapter's frame record.
    HostCostValue,        ///< A host adapter's cost's first instruction's second operand, past an immediate.
    HostCostShift,        ///< Its third.
    HostStatus,           ///< The thunk's status: x0, or x2 beside a v128 result.
    HostCaller,           ///< The typed host frame's caller, in the execution state.
    HostVectorStatus,     ///< The status of a thunk that returns a v128, in the typed host frame.
    RecordCallable,       ///< [x13, #callable]: a host adapter's record's callable.
    RecordThunk,          ///< [x13, #thunk]: its thunk.
    PushOutcome,          ///< [sp, #-kept]!: the thunk's outcome kept around a poll.
    PoppedOutcome,        ///< [sp], #kept: its pop.
    KeptVector,           ///< [sp, #16]: a v128 result kept above it.
    VectorZero,           ///< v0: a v128 result's register.
    PollSlowEntry,        ///< [x16, #8 * PollSlow]: that stub's entry.
    TypedHostFailedEntry, ///< [x16, #8 * TypedHostFailed]: that stub's entry.
};

/// An immediate of a routine's table (machine::expansion::tableImmediate()), past FrameImmediate's.
enum class RoutineImmediate : uint8_t
{
    HostCost = 32, ///< A host adapter's call's cost in stack values, within an immediate.
    OutcomeBytes,  ///< The bytes the thunk's outcome is kept in around a poll.
};

/// A form of a routine's table, past CallForm's.
enum class RoutineForm : uint8_t
{
    CostFirst = 32, ///< The first instruction that makes a host adapter's cost in x17.
    MoveBits,       ///< fmov of a scalar float's bits from or to a General register.
};

/// The saved shadow-stack pointer's slot below the saves, at entryStackPointer, where the row's sequences
/// address it
/// ([sp]); 16 bytes, so that sp stays aligned.
inline constexpr auto ShadowStackSlotBytes = int32_t { 16 };
static_assert(machine::SavedShadowStackPointerOffset == 0
                  && machine::SavedShadowStackPointerBytes <= ShadowStackSlotBytes,
              "the trampoline keeps the saved shadow-stack pointer in the word at entryStackPointer");

namespace routineRows
{
    using namespace frameRows;

    /// The routine's table operand @p which.
    constexpr machine::ExpansionOperand operand(RoutineOperand which) noexcept
    {
        return tableOperand(std::to_underlying(which));
    }

    /// The routine's table form @p which.
    constexpr uint16_t routineTable(RoutineForm which) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(which));
    }

    /// The immediate @p status, what an entry returns.
    constexpr machine::ExpansionOperand entryStatus(EntryStatus status) noexcept
    {
        return imm(static_cast<int32_t>(std::to_underlying(status)));
    }

    inline constexpr auto CellBase =
        general(GeneralRegister::X9); ///< The cells' base; a typed entry's record.
    inline constexpr auto AreaPointer =
        general(GeneralRegister::X8); ///< The internal convention's result pointer.
    inline constexpr auto HostRecord = general(HostAdapterRecord); ///< x13: a host adapter's record.
    static_assert(*pseudoRows::Internal.resultAreaPointer == physical(GeneralRegister::X8));

    inline constexpr auto RecordState = operand(RoutineOperand::RecordState);
    inline constexpr auto RecordContext = operand(RoutineOperand::RecordContext);
    inline constexpr auto RecordFunction = operand(RoutineOperand::RecordFunction);
    inline constexpr auto RecordResults = operand(RoutineOperand::RecordResults);
    inline constexpr auto RecordWord = operand(RoutineOperand::RecordWord);
    inline constexpr auto KeptAreaPointer = operand(RoutineOperand::KeptAreaPointer);
    inline constexpr auto HostCostValue = operand(RoutineOperand::HostCostValue);
    inline constexpr auto HostCostShift = operand(RoutineOperand::HostCostShift);
    inline constexpr auto HostStatus = operand(RoutineOperand::HostStatus);
    inline constexpr auto HostCaller = operand(RoutineOperand::HostCaller);
    inline constexpr auto HostVectorStatus = operand(RoutineOperand::HostVectorStatus);
    inline constexpr auto RecordCallable = operand(RoutineOperand::RecordCallable);
    inline constexpr auto RecordThunk = operand(RoutineOperand::RecordThunk);
    inline constexpr auto PushOutcome = operand(RoutineOperand::PushOutcome);
    inline constexpr auto PoppedOutcome = operand(RoutineOperand::PoppedOutcome);
    inline constexpr auto KeptVector = operand(RoutineOperand::KeptVector);
    inline constexpr auto VectorZero = operand(RoutineOperand::VectorZero);
    inline constexpr auto PollSlowEntry = operand(RoutineOperand::PollSlowEntry);
    inline constexpr auto TypedHostFailedEntry = operand(RoutineOperand::TypedHostFailedEntry);
    inline constexpr auto HostCost = tableImmediate(std::to_underlying(RoutineImmediate::HostCost));
    inline constexpr auto OutcomeBytes = tableImmediate(std::to_underlying(RoutineImmediate::OutcomeBytes));

    /// The typed host frame's offset in the execution state, one add's immediate.
    inline constexpr auto TypedHostFrameAt =
        static_cast<int32_t>(layoutOf(ExecutionStateField::TypedHostFrame).offset);
    static_assert(TypedHostFrameAt > 0 && TypedHostFrameAt < 4096);

    inline constexpr auto InPlace = factsOf(ElementInRegister);    ///< The element is in a register.
    inline constexpr auto OfReference = factsOf(ElementReference); ///< It is a Ref.
    inline constexpr auto OfVector = factsOf(ElementVector);       ///< It is a v128.
    inline constexpr auto ToCells = factsOf(ResultsInCells);       ///< A typed entry's results go to cells.
    inline constexpr auto KeepsArea = factsOf(HiddenResult);       ///< A host adapter keeps x8.
    inline constexpr auto ReturnsVector = factsOf(VectorResult);   ///< Its one result is a v128.

    // A host adapter's labels.
    // Its way out to the generic path is a function label (FunctionLabel::HostGeneric), so that a large
    // signature's branches to it are relaxed.
    inline constexpr auto Pending = uint8_t { 0 };    ///< Its way out with an end pending.
    inline constexpr auto SlowReturn = uint8_t { 1 }; ///< Its HostReturn poll's slow path.
    inline constexpr auto Polled = uint8_t { 2 };     ///< Past its HostReturn poll.
    inline constexpr auto Failed = uint8_t { 3 };     ///< A leaf's abrupt end, made pending.
    inline constexpr auto Entered = uint8_t { 4 };    ///< Past the step taken, a context callable's too.
    inline constexpr auto Nonzero = uint8_t { 5 };    ///< A status other than a leaf's success.
    inline constexpr auto LeafReturn = uint8_t { 6 }; ///< A leaf's HostReturn poll.
    inline constexpr auto Deliver = uint8_t { 7 };    ///< Its result delivered.
    inline constexpr auto Resumed = uint8_t { 8 };    ///< Its way out with an exception caught.
    inline constexpr auto PollFailed = uint8_t { 9 }; ///< Its HostReturn poll's failure.

    // Each sequence, then each routine of its sequences, as an array of its own.
#define ISOLINE_ARM64_ROUTINE_SEQUENCE(Name, ...) \
    inline constexpr auto Name##Steps =           \
        machine::measured(std::to_array<machine::ExpansionStep>({ __VA_ARGS__ }));
#define ISOLINE_ARM64_ROUTINE(Kind, ...) inline constexpr auto Kind##Routine = joined(__VA_ARGS__);
#include <isoline/compiler/arm64/Routines.def>
#undef ISOLINE_ARM64_ROUTINE
#undef ISOLINE_ARM64_ROUTINE_SEQUENCE
} // namespace routineRows

/// Every routine's row (Routines.def).
inline constexpr auto RoutineTable = std::to_array<machine::RoutineRow<RoutineKind>>({
#define ISOLINE_ARM64_ROUTINE_SEQUENCE(Name, ...)
#define ISOLINE_ARM64_ROUTINE(Kind, ...) { .kind = RoutineKind::Kind, .steps = routineRows::Kind##Routine },
#include <isoline/compiler/arm64/Routines.def>
#undef ISOLINE_ARM64_ROUTINE
#undef ISOLINE_ARM64_ROUTINE_SEQUENCE
});

static_assert(machine::isWellFormedRoutineTable<RoutineKind>(RoutineTable),
              "every arm64 routine must have one row, and its body be well formed");

/// The body of @p kind (Require: Routines.def has its row).
[[nodiscard]] constexpr std::span<machine::ExpansionStep const> routineOf(RoutineKind kind) noexcept
{
    return std::ranges::find(RoutineTable, kind, &machine::RoutineRow<RoutineKind>::kind)->steps;
}

} // namespace isoline::compiler::arm64
