// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's pseudo-instruction bodies as post-allocation steps (#541's E20, machine/ExpansionSteps.hpp), rows
// of ExpansionRows.def: the atomic and, or and xor's lock cmpxchg loop (Pseudo::AtomicLoop), the trap that
// names its subject (Pseudo::TrapIfSubject, #541's E21: its site an out-of-line section), and the branches,
// the switch and the traps (#541's L1) with the shared trap site they branch to (TrapSiteBody), and the polls
// with their slow paths (#541's L2) so far. A
// row's table forms come of its pseudo's operands (AtomicLoopForm: the operation and the width), so that no
// row names a width; expandSteps() (Lowering.hpp) interprets them.

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <utility>

#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>

namespace isoline::compiler::x86_64
{

/// A form of the atomic loop's table (machine::expansionTableForm()): chosen by its pseudo's operation
/// (immediate 0) and width (immediate 1).
enum class AtomicLoopForm : uint8_t
{
    Operation,       ///< The operation's loop32 or loop64 (AtomicReadModifyWriteRow), by the width.
    CompareExchange, ///< The width's lock cmpxchg (AtomicWidthRow::compareExchange).
};

/// An immediate of a trap site's table (machine::ExpansionSlot::TableImmediate), computed of its pseudo's
/// code.
enum class TrapSiteImmediate : uint8_t
{
    PendingWord, ///< PendingAbrupt's first word (machine::pendingTrapWord()) of its code, its subject
                 ///< present.
    /// PendingAbrupt's first word of a shared trap site's code, no subject present (TrapSiteBody, #541's L1).
    PendingWordAbsent,
};

/// A form of a compare branch's table (machine::expansionTableForm()), chosen by its pseudo's operands
/// (#541's L1).
enum class BranchForm : uint8_t
{
    Comparison, ///< Its folded comparison's form: cmp, test, ucomiss or ucomisd (its immediate 0).
};

/// An immediate of a compare branch's table, computed of its pseudo's operands.
enum class BranchImmediate : uint8_t
{
    InverseCondition, ///< The inverse of its condition (its immediate 1): the jcc to its false edge.
};

/// An operand of a switch's table (machine::ExpansionSlot::TableOperand), made of its pseudo's registers.
enum class SwitchOperand : uint8_t
{
    TableAddress, ///< The jump table's address, rip-relative (the switch's own constant label).
    Entry,        ///< The entry [table + index × 4]: the target's 32-bit displacement from the table.
};

/// An immediate of a poll's table (machine::ExpansionSlot::TableImmediate), computed of its pseudo's site
/// (#541's L2).
enum class PollImmediate : uint8_t
{
    Site, ///< Its runtime::PollSite: PollSlow's word.
    /// Where its fast path enters its slow path past the flag: Below (a borrow) where its site charges a
    /// step, else Equal (a countdown of 0).
    ExhaustedCondition,
};

/// An operand of a poll's table (machine::ExpansionSlot::TableOperand), made of its registers.
enum class PollOperand : uint8_t
{
    FlagAddress, ///< The interrupt flag, [flag]: at its flag operand's register, or at rax a stored poll
                 ///< loaded.
};

/// One pseudo-instruction's body.
struct ExpansionRow
{
    Pseudo pseudo;                                                           ///< The pseudo it expands.
    std::array<machine::ExpansionStep, machine::MaxExpansionSteps> steps {}; ///< Its body; the first count.
    uint8_t count = 0;                                                       ///< How many steps.

    /// @return Its steps.
    [[nodiscard]] constexpr std::span<machine::ExpansionStep const> used() const noexcept
    {
        return std::span { steps }.first(count);
    }
};

namespace expansionRows
{
    using machine::DeferredOrder;
    using machine::ExpansionAccess;
    using machine::ExpansionSlot;
    using machine::FunctionLabel;
    using machine::StateField;
    using namespace machine::expansion;

    /// The atomic loop's table form @p form.
    constexpr uint16_t table(AtomicLoopForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// The form @p mnemonic.
    constexpr uint16_t form(Mnemonic mnemonic) noexcept
    {
        return std::to_underlying(mnemonic);
    }

    // The atomic loop's operands: its operation, width, memory operand, operand, what the bytes held (rax)
    // and its scratch register.
    inline constexpr auto LoopAccess = slot(ExpansionSlot::Operand2);  ///< The memory operand.
    inline constexpr auto LoopValue = slot(ExpansionSlot::Operand3);   ///< The operand.
    inline constexpr auto LoopOld = slot(ExpansionSlot::Operand4);     ///< rax: what the bytes held.
    inline constexpr auto LoopScratch = slot(ExpansionSlot::Operand5); ///< What the loop stores.

    // A subject trap's operands: its condition, code, subject and, where it stores one, countdown.
    inline constexpr auto TrapCondition =
        slot(ExpansionSlot::Operand0);                                 ///< Its jcc's condition, an immediate.
    inline constexpr auto TrapSubject = slot(ExpansionSlot::Operand2); ///< The subject's register.
    inline constexpr auto TrapCountdown = slot(ExpansionSlot::Operand3); ///< The step countdown's, if named.
    /// PendingAbrupt's first word of its code.
    inline constexpr auto PendingWord = tableImmediate(std::to_underlying(TrapSiteImmediate::PendingWord));
    /// Where the pseudo names the step countdown (its operand 3).
    inline constexpr auto Counted = machine::ExpansionFacts { machine::ExpansionFact::CountdownOperand };

    /// A compare branch's table form @p form.
    constexpr uint16_t table(BranchForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    // A branch's facts (#541's L1): which edge falls through, and whether the flags hold its zero test.
    inline constexpr auto TrueNext = machine::ExpansionFacts { machine::ExpansionFact::TrueEdgeNext };
    inline constexpr auto EitherNext = machine::ExpansionFacts { machine::ExpansionFact::TrueEdgeNext,
                                                                 machine::ExpansionFact::FalseEdgeNext };
    inline constexpr auto FlagsSet = machine::ExpansionFacts { machine::ExpansionFact::ConditionFlagsSet };
    // A switch's facts: its guard, Branch or Clamp, else Bounded (SwitchGuard).
    inline constexpr auto SwitchBranched = machine::ExpansionFacts { machine::ExpansionFact::SwitchBranches };
    inline constexpr auto SwitchClamped = machine::ExpansionFacts { machine::ExpansionFact::SwitchClamps };

    // A pseudo's operands by position, as the register allocator left them.
    inline constexpr auto Operand0 = slot(ExpansionSlot::Operand0); ///< Its first operand.
    inline constexpr auto Operand1 = slot(ExpansionSlot::Operand1); ///< Its second.
    inline constexpr auto Operand2 = slot(ExpansionSlot::Operand2); ///< Its third.
    inline constexpr auto Operand3 = slot(ExpansionSlot::Operand3); ///< Its fourth.
    inline constexpr auto Operand4 = slot(ExpansionSlot::Operand4); ///< Its fifth.
    inline constexpr auto Operand5 = slot(ExpansionSlot::Operand5); ///< Its sixth.
    /// A compare branch's inverse condition.
    inline constexpr auto InverseCondition =
        tableImmediate(std::to_underlying(BranchImmediate::InverseCondition));
    /// A switch's jump table's address.
    inline constexpr auto JumpTableAddress = tableOperand(std::to_underlying(SwitchOperand::TableAddress));
    /// A switch's jump table's entry of its index.
    inline constexpr auto JumpTableEntry = tableOperand(std::to_underlying(SwitchOperand::Entry));

    // A poll's (#541's L2): its site, its slow path's entry past the flag, the flag, and whether it charges.
    inline constexpr auto PollSiteWord = tableImmediate(std::to_underlying(PollImmediate::Site));
    inline constexpr auto ExhaustedCondition =
        tableImmediate(std::to_underlying(PollImmediate::ExhaustedCondition));
    inline constexpr auto FlagAddress = tableOperand(std::to_underlying(PollOperand::FlagAddress));
    inline constexpr auto Charges = machine::ExpansionFacts { machine::ExpansionFact::ChargesStep };
    inline constexpr auto StateRegister = role(machine::ExpansionRole::ExecutionState);
    inline constexpr auto ContextRegister = role(machine::ExpansionRole::InstanceContext);
    inline constexpr auto StackRegister = role(machine::ExpansionRole::StackPointer);
    inline constexpr auto PollScratchRegister =
        role(machine::ExpansionRole::Scratch); ///< rax, what a poll clobbers.
    inline constexpr auto KeptBytes = frameValue(machine::FrameQuantity::KeptBytes);
    inline constexpr auto StoredCountdown = stateAddress(StateField::StepsLeft);

    /// The condition code @p condition, as a jcc's immediate.
    constexpr machine::ExpansionOperand conditionOf(ConditionCode condition) noexcept
    {
        return imm(std::to_underlying(condition));
    }

    // A body's local labels.
    inline constexpr auto Again = uint8_t { 0 }; ///< The atomic loop's start: its copy of rax.
    inline constexpr auto Site = uint8_t { 0 };  ///< A subject trap's site: its section's entry.
    inline constexpr auto Exhausted =
        uint8_t { 0 };                          ///< A poll's borrow undone, which falls into its slow path.
    inline constexpr auto Slow = uint8_t { 1 }; ///< A poll's slow path.

    /// The row of @p pseudo, of @p steps.
    constexpr ExpansionRow rowOf(Pseudo pseudo, std::initializer_list<machine::ExpansionStep> steps) noexcept
    {
        auto row = ExpansionRow { .pseudo = pseudo, .count = static_cast<uint8_t>(steps.size()) };
        std::ranges::copy(steps, row.steps.begin());
        return row;
    }
} // namespace expansionRows

/// Every pseudo's body that is steps (ExpansionRows.def).
inline constexpr auto ExpansionRowTable = [] {
    using namespace expansionRows;
    return std::to_array<ExpansionRow>({
#define ISOLINE_X86_64_EXPANSION_ROW(PseudoName, ...) rowOf(Pseudo::PseudoName, { __VA_ARGS__ }),
#include <isoline/compiler/x86_64/ExpansionRows.def>
#undef ISOLINE_X86_64_EXPANSION_ROW
    });
}();

/// The shared trap site of a code (#541's L1), which a Trap or TrapIf branches to (FunctionLabel::TrapSite)
/// and FunctionEmitter::emitExits() emits once per code, phase and countdown, after the body's paths: the
/// step countdown stored first where the site names it (its operand 0, CountdownOperand), PendingAbrupt's
/// kind, code and no subject in one store, and on to the module's trap exit.
inline constexpr auto TrapSiteBody = [] {
    using namespace expansionRows;
    return std::to_array<machine::ExpansionStep>({
        when(Counted,
             instruction(form(Mnemonic::Mov64MR),
                         { stateAddress(StateField::StepsLeft), Operand0 },
                         ExpansionAccess::Memory)),
        instruction(form(Mnemonic::Mov32MI),
                    { stateAddress(StateField::Pending),
                      tableImmediate(std::to_underlying(TrapSiteImmediate::PendingWordAbsent)) },
                    ExpansionAccess::Memory),
        branchToFunction(form(Mnemonic::Jmp), { functionLabel(FunctionLabel::TrapExit) }),
    });
}();

static_assert(machine::isWellFormedExpansion(TrapSiteBody) == machine::ExpansionWellFormedness::Ok,
              "the shared trap site's body must be well formed");

/// The index in ExpansionRowTable of each Pseudo's row, at its enumerator's index; NoExpansionRow for a
/// pseudo whose body is still C++. A lookup per expanded instruction, not a search of the table's rows.
inline constexpr auto NoExpansionRow = uint8_t { 0xFF };
inline constexpr auto ExpansionRowIndex = [] {
    static_assert(ExpansionRowTable.size() < NoExpansionRow, "an expansion row's index must fit its byte");
    auto index = std::array<uint8_t, PseudoCount> {};
    std::ranges::fill(index, NoExpansionRow);
    for (auto const [position, row]: core::views::enumerate(ExpansionRowTable))
        index[std::to_underlying(row.pseudo)] = static_cast<uint8_t>(position);
    return index;
}();

/// @return Whether @p pseudo's body is a row of ExpansionRowTable.
[[nodiscard]] constexpr bool hasExpansionRow(Pseudo pseudo) noexcept
{
    return ExpansionRowIndex[std::to_underlying(pseudo)] != NoExpansionRow;
}

/// The row of @p pseudo (Require: hasExpansionRow()).
[[nodiscard]] constexpr ExpansionRow const& expansionRowOf(Pseudo pseudo) noexcept
{
    return ExpansionRowTable[ExpansionRowIndex[std::to_underlying(pseudo)]];
}

static_assert(std::ranges::all_of(ExpansionRowTable,
                                  [](ExpansionRow const& row) {
                                      return std::ranges::count(
                                                 ExpansionRowTable, row.pseudo, &ExpansionRow::pseudo)
                                                 == 1
                                             && machine::isWellFormedExpansion(row.used())
                                                    == machine::ExpansionWellFormedness::Ok;
                                  }),
              "every x86-64 expansion row must be the only one of its pseudo, and well formed");

static_assert(std::ranges::none_of(ExpansionRowTable,
                                   [](ExpansionRow const& row) {
                                       return std::ranges::any_of(
                                           row.used(), [](machine::ExpansionStep const& step) {
                                               return step.access == machine::ExpansionAccess::LoadExclusive
                                                      || step.access
                                                             == machine::ExpansionAccess::StoreExclusive;
                                           });
                                   }),
              "x86-64 has no exclusive pair: a lock-prefixed instruction is one atomic access");

} // namespace isoline::compiler::x86_64
