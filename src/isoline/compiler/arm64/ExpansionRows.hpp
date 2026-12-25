// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's pseudo-instruction bodies as post-allocation steps (#528's E8, machine/ExpansionSteps.hpp): the
// LL/SC retry loops of the exclusive read-modify-write and compare-exchange (P21 Task 17), which the register
// allocator sees as one instruction each. Their forms come of the pseudo's width and operation immediates
// through AtomicWidthTable and AtomicOperationTable (ExclusiveForm), so no row names a width; expandSteps()
// interprets them, and verifyExclusivePairs() still checks the code they make.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>

namespace isoline::compiler::arm64
{

/// A form of an exclusive loop's table (machine::expansionTableForm()): chosen by its pseudo's width
/// (immediate 4) and, for a read-modify-write, its operation (immediate 3).
enum class ExclusiveForm : uint8_t
{
    Load,      ///< The width's ldaxr (AtomicWidthForms::exclusiveLoad).
    Store,     ///< Its stlxr (AtomicWidthForms::exclusiveStore).
    Operation, ///< The operation at the width's registers (AtomicOperationForms::exclusiveW, exclusiveX).
    Compare,   ///< subs at the width's registers: a compare-exchange's compare of what it read.
};

/// An immediate of an exclusive loop's table (machine::ExpansionSlot::TableImmediate).
enum class ExclusiveImmediate : uint8_t
{
    CompareTopBit, ///< The top bit a narrow compare keeps (AtomicWidthForms::zeroExtendTopBit: uxtb's 7).
};

/// Which loop an exclusive pseudo expands into, by its operands.
enum class ExclusiveLoop : uint8_t
{
    Operation,     ///< A read-modify-write of an operation: the operation's result stored.
    Exchange,      ///< An exchange: the operand stored as it is.
    Compare,       ///< A compare-exchange of a word or a doubleword: the expected value compared as it is.
    NarrowCompare, ///< A compare-exchange of a byte or a halfword: the expected value wrapped to it first.
};

/// One exclusive loop: its body.
struct ExclusiveLoopRow
{
    ExclusiveLoop loop; ///< The loop; equal to its index.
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
    using machine::ExpansionAccess;
    using machine::ExpansionSlot;
    using namespace machine::expansion;

    /// The table form @p form.
    constexpr uint16_t table(ExclusiveForm form) noexcept
    {
        return machine::expansionTableForm(std::to_underlying(form));
    }

    /// The form @p mnemonic.
    constexpr uint16_t form(Mnemonic mnemonic) noexcept
    {
        return std::to_underlying(mnemonic);
    }

    // The pseudo's operands: an exclusive read-modify-write's result, address, value, operation, width and
    // memory operand; a compare-exchange's result, address, expected value, replacement, width and memory.
    inline constexpr auto Result = slot(ExpansionSlot::Operand0); ///< What memory held.
    inline constexpr auto Value = slot(ExpansionSlot::Operand2);  ///< The operand, or the expected value.
    inline constexpr auto Replacement = slot(ExpansionSlot::Operand3); ///< A compare-exchange's replacement.
    inline constexpr auto Memory = slot(ExpansionSlot::Operand5);      ///< [Xn], the access.
    inline constexpr auto LoopValue = slot(ExpansionSlot::Scratch0);   ///< x16: what is stored, or compared.
    inline constexpr auto LoopStatus = slot(ExpansionSlot::Scratch1);  ///< w17: stlxr's status, 0 on success.
    inline constexpr auto Zero = slot(ExpansionSlot::Zero);            ///< The zero register.

    // A loop's local labels.
    inline constexpr auto Loop = uint8_t { 0 };  ///< The loop's start: its ldaxr.
    inline constexpr auto Store = uint8_t { 1 }; ///< A compare-exchange's stlxr, where it matched.
    inline constexpr auto Exit = uint8_t { 2 };  ///< Past a compare-exchange's loop, where it did not.

    /// The row @p loop of @p steps.
    constexpr ExclusiveLoopRow rowOf(ExclusiveLoop loop,
                                     std::initializer_list<machine::ExpansionStep> steps) noexcept
    {
        auto row = ExclusiveLoopRow { .loop = loop, .count = static_cast<uint8_t>(steps.size()) };
        std::ranges::copy(steps, row.steps.begin());
        return row;
    }

    /// A compare-exchange's loop, comparing @p compared: ldaxr into the result and its compare; on a match
    /// stlxr of the replacement with its status in w17, and back while it failed; on a mismatch clrex, for
    /// the monitor the ldaxr left open, and out. The match branches over the mismatch exit, so that a success
    /// runs no clrex and no branch past it.
    constexpr ExclusiveLoopRow compareLoopOf(ExclusiveLoop loop, machine::ExpansionOperand compared) noexcept
    {
        auto const body = std::to_array({
            bind(Loop),
            instruction(table(ExclusiveForm::Load), { Result, Memory }, ExpansionAccess::LoadExclusive),
            instruction(table(ExclusiveForm::Compare), { Zero, Result, compared }),
            // b.eq: Equal is condition 0, as eq's encoding is.
            branchTo(
                form(Mnemonic::BCond), { imm(std::to_underlying(ConditionCode::Equal)), label() }, Store),
            instruction(form(Mnemonic::Clrex), {}),
            branchTo(form(Mnemonic::B), { label() }, Exit),
            bind(Store),
            instruction(table(ExclusiveForm::Store),
                        { LoopStatus, Replacement, Memory },
                        ExpansionAccess::StoreExclusive),
            branchTo(form(Mnemonic::CbnzW), { LoopStatus, label() }, Loop),
            bind(Exit),
        });
        auto row = ExclusiveLoopRow { .loop = loop };
        if (loop == ExclusiveLoop::NarrowCompare)
            row.steps[row.count++] =
                instruction(form(Mnemonic::UbfmW),
                            { LoopValue,
                              Value,
                              imm(0),
                              tableImmediate(std::to_underlying(ExclusiveImmediate::CompareTopBit)) });
        for (auto const& step: body)
            row.steps[row.count++] = step;
        return row;
    }
} // namespace expansionRows

/// Every exclusive loop, at its ExclusiveLoop's index.
inline constexpr auto ExclusiveLoopTable = [] {
    using namespace expansionRows;
    return std::to_array<ExclusiveLoopRow>({
        // ldaxr into the result, the operation into x16, stlxr of x16 with its status in w17, back while it
        // failed.
        rowOf(ExclusiveLoop::Operation,
              {
                  bind(Loop),
                  instruction(table(ExclusiveForm::Load), { Result, Memory }, ExpansionAccess::LoadExclusive),
                  instruction(table(ExclusiveForm::Operation), { LoopValue, Result, Value }),
                  instruction(table(ExclusiveForm::Store),
                              { LoopStatus, LoopValue, Memory },
                              ExpansionAccess::StoreExclusive),
                  branchTo(form(Mnemonic::CbnzW), { LoopStatus, label() }, Loop),
              }),
        // The same storing the operand itself.
        rowOf(ExclusiveLoop::Exchange,
              {
                  bind(Loop),
                  instruction(table(ExclusiveForm::Load), { Result, Memory }, ExpansionAccess::LoadExclusive),
                  instruction(table(ExclusiveForm::Store),
                              { LoopStatus, Value, Memory },
                              ExpansionAccess::StoreExclusive),
                  branchTo(form(Mnemonic::CbnzW), { LoopStatus, label() }, Loop),
              }),
        compareLoopOf(ExclusiveLoop::Compare, Value),
        // The expected value wrapped to the width into x16 (uxtb, uxth) first, and x16 compared.
        compareLoopOf(ExclusiveLoop::NarrowCompare, LoopValue),
    });
}();

/// The loop @p loop.
[[nodiscard]] constexpr ExclusiveLoopRow const& exclusiveLoop(ExclusiveLoop loop) noexcept
{
    return ExclusiveLoopTable[std::to_underlying(loop)];
}

static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, ExclusiveLoopTable.size()),
                                  [](std::size_t index) {
                                      return std::to_underlying(ExclusiveLoopTable[index].loop) == index;
                                  }),
              "ExclusiveLoopTable must hold one row per ExclusiveLoop, at its index");

static_assert(
    std::ranges::all_of(ExclusiveLoopTable,
                        [](ExclusiveLoopRow const& row) {
                            return machine::isWellFormedExpansion(row.used())
                                   == machine::ExpansionWellFormedness::Ok;
                        }),
    "every exclusive loop must be well formed: nothing that touches memory inside its exclusive pair");

static_assert(
    std::ranges::all_of(ExclusiveLoopTable,
                        [](ExclusiveLoopRow const& row) {
                            return std::ranges::all_of(row.used(), [](machine::ExpansionStep const& step) {
                                auto const isLoad = step.form == expansionRows::table(ExclusiveForm::Load);
                                auto const isStore = step.form == expansionRows::table(ExclusiveForm::Store);
                                return isLoad == (step.access == machine::ExpansionAccess::LoadExclusive)
                                       && isStore == (step.access == machine::ExpansionAccess::StoreExclusive)
                                       && step.access != machine::ExpansionAccess::Memory
                                       && step.access != machine::ExpansionAccess::Spill;
                            });
                        }),
    "an exclusive loop's ldaxr opens its pair and its stlxr closes it, and nothing else touches memory");

} // namespace isoline::compiler::arm64
