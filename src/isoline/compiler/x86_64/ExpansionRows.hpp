// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's pseudo-instruction bodies as post-allocation steps (#541's E20, machine/ExpansionSteps.hpp), rows
// of ExpansionRows.def: the atomic and, or and xor's lock cmpxchg loop (Pseudo::AtomicLoop) and the trap that
// names its subject (Pseudo::TrapIfSubject, #541's E21: its site an out-of-line section) so far. A row's
// table forms come of its pseudo's operands (AtomicLoopForm: the operation and the width), so that no row
// names a width; expandSteps() (Lowering.hpp) interprets them.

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

    // A body's local labels.
    inline constexpr auto Again = uint8_t { 0 }; ///< The atomic loop's start: its copy of rax.
    inline constexpr auto Site = uint8_t { 0 };  ///< A subject trap's site: its section's entry.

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

/// @return Whether @p pseudo's body is a row of ExpansionRowTable.
[[nodiscard]] constexpr bool hasExpansionRow(Pseudo pseudo) noexcept
{
    return std::ranges::contains(ExpansionRowTable, pseudo, &ExpansionRow::pseudo);
}

/// The row of @p pseudo (Require: hasExpansionRow()).
[[nodiscard]] constexpr ExpansionRow const& expansionRowOf(Pseudo pseudo) noexcept
{
    return *std::ranges::find(ExpansionRowTable, pseudo, &ExpansionRow::pseudo);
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
