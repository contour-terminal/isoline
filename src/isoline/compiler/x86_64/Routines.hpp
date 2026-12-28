// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's generated routines as post-allocation steps (#541's E22, machine/Routines.hpp), rows of
// Routines.def: the entry trampoline and its trap exit, the entry adapter, the typed entry and the typed leaf
// host adapter, one row per RoutineKind (Target.hpp). A row reads the values its routine's C++ computes of
// its signature and its conventions (RoutineValue: frame sizes, slots, the registers a convention assigns, as
// the routine's operands, machine::ExpansionSlot::OperandList), its lists' elements (RoutineElement, by part)
// and its forms of an element's type (RoutineForm); Trampoline.cpp's traits give them, and expandSteps()
// (Lowering.hpp) emits the steps.

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <utility>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/HostAdapterTable.hpp>
#include <isoline/compiler/machine/HostBoundary.hpp>
#include <isoline/compiler/machine/Routines.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/TypedHostFunction.hpp>

namespace isoline::compiler::x86_64
{

/// A value a routine's C++ computes and its row reads as one of its operands (machine::ExpansionSlot::
/// OperandList at the value's index): a frame's size, a slot's address, a register a convention assigns.
enum class RoutineValue : uint8_t
{
    FloatArea,       ///< The trampoline frame's allocation below its pushes (HostSaves::floatAreaBytes()).
    FloatAreaUnwind, ///< Its unwind operation (x86AllocationOf()).
    FrameOffset,     ///< The frame pointer above rsp once the trampoline frame is built: pushes + allocation.
    FrameBase,       ///< [rsp + FrameOffset]: the trampoline frame's saved rbp.
    ShadowSlot,      ///< [rsp]: the saved shadow-stack pointer's slot.
    Status,          ///< The host convention's first integer result register: the entry's status.
    TrapFrameBase,   ///< [r11 + FrameOffset]: the frame's saved rbp from its bottom, in the trap exit.
    FrameBytes,      ///< The entry adapter's frame bytes below rbp.
    FrameBytesUnwind, ///< Its unwind operation.
    ProbePages,       ///< The pages its allocation touches first, past a page.
    ValuesSlot,       ///< [rsp + slot]: where the adapter keeps the cells' address.
    FunctionSlot,     ///< [rsp + slot]: where it keeps the function's code.
    ResultPointer,    ///< The internal convention's hidden result pointer's register.
    ResultArea,       ///< The result area's address: [rsp + area] (adapter), the typed entry's area's.
    Popped,           ///< The bytes the callee popped of its stack arguments.
    Record,           ///< The typed entry's record: the host convention's first argument register.
    RecordState,      ///< [r10 + state]: the record's execution state.
    RecordContext,    ///< [r10 + context]: its instance context.
    RecordFunction,   ///< [r10 + function]: its function's code.
    RecordResults,    ///< [r10 + results]: its result cells' address.
    Area,             ///< The typed entry's area bytes, where it passes its arguments through one.
    AreaUnwind,       ///< Its unwind operation.
    RecordWord,       ///< The area's first word, which keeps the record.
    StackTop,         ///< [rsp]: the word an allocation touches below a page's reach.
    CursorTop,        ///< [rcx]: the page an allocation's probe touches.
    FrameTop,         ///< [rbp]: the frame pointer's word.
    Cost,             ///< A host adapter's call's cost in stack values: its parameters, results and frame.
    RaxTop,           ///< [rax]: the interrupt flag the host adapter's entry poll reads.
    R11Top,           ///< [r11]: the interrupt flag its HostReturn poll reads.
    ResultAreaHigh,   ///< The thunk's result area's second word.
    Callable,         ///< The thunk's callable's argument register.
    FrameArgument,    ///< The thunk's frame's argument register.
    CallableAt,       ///< [r11 + callable]: the record's callable.
    ThunkAt,          ///< [r11 + thunk]: the record's thunk.
    TypedHostCaller,  ///< The typed host frame's caller, in the execution state.
    VectorStatus,     ///< The typed host frame's v128 result's status, in the execution state.
    KeptBytes,        ///< The bytes the HostReturn poll's slow path keeps the outcome in.
    VectorScratch,    ///< xmm15: the vector scratch register, which no convention passes or returns in.
    VectorReturn,     ///< xmm0: where System V returns a v128.
};

/// How many RoutineValues there are.
inline constexpr auto RoutineValueCount = std::size_t { std::to_underlying(RoutineValue::VectorReturn) + 1 };

/// Which operand of a list's element a step names (machine::ExpansionSlot::Element's part): a list's trait
/// gives each part its element has.
enum class RoutineElement : uint8_t
{
    Register,      ///< Its register: a save's, a parameter's internal one, a result's.
    Number,        ///< Its register's hardware number, an immediate (an unwind record's).
    Popped,        ///< The save popped at this position: the saves in reverse.
    Save,          ///< Its save's slot above rsp.
    SaveByFrame,   ///< Its save's slot from the frame pointer.
    Offset,        ///< Its save's offset above rsp, an immediate (an unwind record's).
    Source,        ///< Where it comes from: a host register, or its stack slot.
    SourceAddress, ///< The memory a host register points at: a v128 passed by reference.
    Target,        ///< Its register under the internal convention, or the trampoline's for it.
    Word,          ///< The typed entry area's word for it; a Ref's word's register in the adapter.
    Cell,          ///< Its RawValue cell's first word.
    CellHigh,      ///< Its cell's second word.
    Slot,          ///< Its stack argument's slot.
    Value,         ///< Where its value is read from: its word, or the v128 its word points at.
    Through,       ///< The register it is copied through: rax, or xmm15 for a v128.
    ResultSlot,    ///< Its slot in the result area.
};

/// How many RoutineElements there are.
inline constexpr auto RoutineElementCount =
    std::size_t { std::to_underlying(RoutineElement::ResultSlot) + 1 };

/// A form of an element's type (machine::expansionTableForm()): the trait resolves it per element.
enum class RoutineForm : uint8_t
{
    Load,       ///< Its type's load (valueFormOf()).
    Store,      ///< Its type's store.
    Move,       ///< A register move of its class: movaps or mov.
    StoreHost,  ///< The store of the type the host passes it as.
    LoadWhole,  ///< A whole cell's load: movdqu for a v128, else a word's.
    StoreWhole, ///< A whole cell's store.
};

/// How many RoutineForms there are.
inline constexpr auto RoutineFormCount = std::size_t { std::to_underlying(RoutineForm::StoreWhole) + 1 };

/// One routine's body, as Routines.def gives it: its kind and its steps.
struct RoutineSteps
{
    RoutineKind kind;                                                      ///< Which routine.
    std::array<machine::ExpansionStep, machine::MaxRoutineSteps> steps {}; ///< Its body; the first count.
    uint8_t count = 0;                                                     ///< How many steps.

    /// @return Its steps.
    [[nodiscard]] constexpr std::span<machine::ExpansionStep const> used() const noexcept
    {
        return std::span { steps }.first(count);
    }
};

namespace routineRows
{
    using machine::DeferredOrder;
    using machine::ExpansionAccess;
    using machine::ExpansionFact;
    using machine::ExpansionFacts;
    using machine::ExpansionIteration;
    using machine::ExpansionRecord;
    using machine::ExpansionSlot;
    using machine::FunctionLabel;
    using machine::StateField;
    using namespace machine::expansion;

    /// The form @p mnemonic.
    constexpr uint16_t form(Mnemonic mnemonic) noexcept
    {
        return std::to_underlying(mnemonic);
    }

    /// The element's form @p which.
    constexpr uint16_t table(RoutineForm which) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(which));
    }

    /// The routine's value @p which.
    constexpr machine::ExpansionOperand value(RoutineValue which) noexcept
    {
        return operandList(std::to_underlying(which));
    }

    /// The part @p which of the enclosing ForEach's element.
    constexpr machine::ExpansionOperand part(RoutineElement which) noexcept
    {
        return element(std::to_underlying(which));
    }

    /// The General register @p reg.
    constexpr machine::ExpansionOperand reg(Gpr general) noexcept
    {
        return machine::expansion::physical(std::to_underlying(general));
    }

    /// The condition @p condition of a jcc.
    constexpr machine::ExpansionOperand condition(ConditionCode condition) noexcept
    {
        return imm(std::to_underlying(condition));
    }

    /// An unwind record of @p operation, of the register numbered @p number and @p size.
    constexpr machine::ExpansionStep unwind(UnwindOperation operation,
                                            machine::ExpansionOperand number,
                                            machine::ExpansionOperand size) noexcept
    {
        return record(ExpansionRecord::UnwindStep, { imm(std::to_underlying(operation)), number, size });
    }

    /// The facts @p members.
    template <std::same_as<ExpansionFact>... Facts>
    constexpr ExpansionFacts facts(Facts... members) noexcept
    {
        return ExpansionFacts { members... };
    }

    inline constexpr auto Rax = reg(Gpr::Rax);
    inline constexpr auto Rcx = reg(Gpr::Rcx);
    inline constexpr auto Rsp = reg(Gpr::Rsp);
    inline constexpr auto Rbp = reg(Gpr::Rbp);
    inline constexpr auto Rbx = reg(Gpr::Rbx);
    inline constexpr auto Rdx = reg(Gpr::Rdx);
    inline constexpr auto R9 = reg(Gpr::R9);
    inline constexpr auto R10 = reg(Gpr::R10);
    inline constexpr auto R11 = reg(Gpr::R11);
    inline constexpr auto R14 = reg(Gpr::R14);
    inline constexpr auto R15 = reg(Gpr::R15);

    inline constexpr auto Xmm15 = value(RoutineValue::VectorScratch);
    inline constexpr auto Xmm0 = value(RoutineValue::VectorReturn);

    /// x86-64's shadow-stack row: its entries' bytes, and the reach of one incsspq.
    inline constexpr auto const& ShadowStack = machine::shadowStackRow(machine::Architecture::X64);

    // The routines' local labels.
    inline constexpr auto Resume = uint8_t { 0 };  ///< The call's return site, where a fault resumes too.
    inline constexpr auto Skipped = uint8_t { 1 }; ///< Past a typed entry's rdsspq.
    inline constexpr auto Done = uint8_t { 0 };    ///< The trap exit's shadow stack unwound.
    inline constexpr auto Again = uint8_t { 1 };   ///< Its next incsspq of the most.
    inline constexpr auto Last = uint8_t { 2 };    ///< Its last incsspq.
    inline constexpr auto Probe = uint8_t { 0 };   ///< An allocation's next page touched.
    // A host adapter's labels.
    inline constexpr auto Generic = uint8_t { 0 };       ///< Its way out to the generic path.
    inline constexpr auto Pending = uint8_t { 1 };       ///< Its way out with an end pending.
    inline constexpr auto SlowReturn = uint8_t { 2 };    ///< Its HostReturn poll's slow path.
    inline constexpr auto Polled = uint8_t { 3 };        ///< Past its HostReturn poll.
    inline constexpr auto Failed = uint8_t { 4 };        ///< A leaf's failed thunk.
    inline constexpr auto Entered = uint8_t { 5 };       ///< Past the step taken, a context callable's too.
    inline constexpr auto Nonzero = uint8_t { 6 };       ///< A status other than a leaf's success.
    inline constexpr auto LeafReturn = uint8_t { 7 };    ///< A leaf's HostReturn poll.
    inline constexpr auto Deliver = uint8_t { 8 };       ///< Its result delivered.
    inline constexpr auto Resumed = uint8_t { 9 };       ///< Its way out with an exception caught.
    inline constexpr auto PollFailed = uint8_t { 10 };   ///< Its HostReturn poll's failure.
    inline constexpr auto ContextEntry = uint8_t { 11 }; ///< A context callable's entry, out of line.

    /// The row of @p kind, of @p steps.
    constexpr RoutineSteps rowOf(RoutineKind kind,
                                 std::initializer_list<machine::ExpansionStep> steps) noexcept
    {
        auto row = RoutineSteps { .kind = kind, .count = static_cast<uint8_t>(steps.size()) };
        std::ranges::copy(steps, row.steps.begin());
        // Measured at build time, as the expansion rows are: emitting one skips its sections and empty loops
        // without a scan, and reads each section's resume instead of rescanning it per Defer.
        machine::measure(std::span { row.steps }.first(row.count));
        return row;
    }
} // namespace routineRows

/// Every routine's body (Routines.def).
inline constexpr auto RoutineStepTable = [] {
    using namespace routineRows;
    return std::to_array<RoutineSteps>({
#define ISOLINE_X86_64_ROUTINE(Kind, ...) rowOf(RoutineKind::Kind, { __VA_ARGS__ }),
#include <isoline/compiler/x86_64/Routines.def>
#undef ISOLINE_X86_64_ROUTINE
    });
}();

/// Every routine's row (machine::RoutineRow), over RoutineStepTable's bodies.
inline constexpr auto RoutineTable = [] {
    auto rows = std::array<machine::RoutineRow<RoutineKind>, RoutineStepTable.size()> {};
    std::ranges::transform(RoutineStepTable, rows.begin(), [](RoutineSteps const& row) {
        return machine::RoutineRow<RoutineKind> { .kind = row.kind, .steps = row.used() };
    });
    return rows;
}();

static_assert(machine::isWellFormedRoutineTable<RoutineKind>(RoutineTable),
              "every x86-64 routine must have one row, and its body be well formed");

/// The body of @p kind (Require: Routines.def has its row).
[[nodiscard]] constexpr std::span<machine::ExpansionStep const> routineOf(RoutineKind kind) noexcept
{
    return std::ranges::find(RoutineTable, kind, &machine::RoutineRow<RoutineKind>::kind)->steps;
}

} // namespace isoline::compiler::x86_64
