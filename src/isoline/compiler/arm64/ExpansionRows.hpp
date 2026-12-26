// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's pseudo-instruction bodies as post-allocation steps (#528's E8, machine/ExpansionSteps.hpp), rows of
// ExpansionRows.def: the LL/SC retry loops of the exclusive read-modify-write and compare-exchange (P21 Task
// 17), which the register allocator sees as one instruction each, and the traps that name their subject
// (TrapIfSubject, TrapIfZeroSubject; #541's E21: their sites out-of-line sections). The loops' forms come of
// the pseudo's width and operation immediates through AtomicWidthTable and AtomicOperationTable
// (ExclusiveForm), so no row names a width; expandSteps() interprets them, and verifyExclusivePairs() still
// checks the code they make.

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

/// An immediate of a trap site's table (machine::ExpansionSlot::TableImmediate), computed of its pseudo's
/// code.
enum class TrapSiteImmediate : uint8_t
{
    PendingWordLow,  ///< PendingAbrupt's first word's low halfword (machine::pendingTrapWord()), its subject
                     ///< present.
    PendingWordHigh, ///< Its high halfword.
};

/// Which of a pseudo's bodies its operands choose (ExpansionRows.def's Variant): an exclusive loop's
/// ExclusiveLoop, or Only for a pseudo of one body.
namespace expansionVariants
{
    inline constexpr auto Operation = std::to_underlying(ExclusiveLoop::Operation); ///< ExclusiveLoop's.
    inline constexpr auto Exchange = std::to_underlying(ExclusiveLoop::Exchange);   ///< ExclusiveLoop's.
    inline constexpr auto Compare = std::to_underlying(ExclusiveLoop::Compare);     ///< ExclusiveLoop's.
    inline constexpr auto NarrowCompare =
        std::to_underlying(ExclusiveLoop::NarrowCompare); ///< ExclusiveLoop's.
    inline constexpr auto Only = uint8_t { 0 };           ///< The one body of a pseudo of one.
} // namespace expansionVariants

/// One pseudo-instruction's body: its pseudo, which of its bodies it is, and its steps.
struct ExpansionRow
{
    Pseudo pseudo;       ///< The pseudo that expands into it.
    uint8_t variant = 0; ///< Which of its bodies (expansionVariants).
    std::array<machine::ExpansionStep, machine::MaxExpansionSteps> steps {}; ///< Its body; the first count.
    uint8_t count = 0;                                                       ///< How many steps.

    /// @return Its steps.
    [[nodiscard]] constexpr std::span<machine::ExpansionStep const> used() const noexcept
    {
        return std::span { steps }.first(count);
    }
};

/// One exclusive loop: its pseudo and its body.
struct ExclusiveLoopRow
{
    Pseudo pseudo;      ///< The pseudo that expands into it.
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
    using machine::DeferredOrder;
    using machine::ExpansionAccess;
    using machine::ExpansionSlot;
    using machine::FunctionLabel;
    using machine::StateField;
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

    // A subject trap's operands: its condition (TrapIfSubject) or the register it tests (TrapIfZeroSubject),
    // its code, subject and, where it stores one, countdown; x16 its pending word.
    inline constexpr auto TrapTested = slot(ExpansionSlot::Operand0); ///< b.cond's condition, cbz's register.
    inline constexpr auto TrapSubject = slot(ExpansionSlot::Operand2);    ///< The subject's register.
    inline constexpr auto TrapCountdown = slot(ExpansionSlot::Operand3);  ///< The step countdown's, if named.
    inline constexpr auto PendingScratch = slot(ExpansionSlot::Scratch0); ///< x16: the pending word.
    /// The pending word's halves.
    inline constexpr auto PendingWordLow =
        tableImmediate(std::to_underlying(TrapSiteImmediate::PendingWordLow));
    inline constexpr auto PendingWordHigh =
        tableImmediate(std::to_underlying(TrapSiteImmediate::PendingWordHigh));
    /// Where the pseudo names the step countdown (its operand 3).
    inline constexpr auto Counted = machine::ExpansionFacts { machine::ExpansionFact::CountdownOperand };

    // A body's local labels.
    inline constexpr auto Site = uint8_t { 0 };  ///< A subject trap's site: its section's entry.
    inline constexpr auto Loop = uint8_t { 0 };  ///< The loop's start: its ldaxr.
    inline constexpr auto Store = uint8_t { 1 }; ///< A compare-exchange's stlxr, where it matched.
    inline constexpr auto Exit = uint8_t { 2 };  ///< Past a compare-exchange's loop, where it did not.

    /// The row @p variant of @p pseudo, of @p steps.
    constexpr ExpansionRow rowOf(Pseudo pseudo,
                                 uint8_t variant,
                                 std::initializer_list<machine::ExpansionStep> steps) noexcept
    {
        auto row = ExpansionRow { .pseudo = pseudo,
                                  .variant = variant,
                                  .count = static_cast<uint8_t>(steps.size()) };
        std::ranges::copy(steps, row.steps.begin());
        return row;
    }

    /// @return Whether @p pseudo expands into an exclusive loop.
    constexpr bool isExclusive(Pseudo pseudo) noexcept
    {
        return pseudo == Pseudo::ExclusiveReadModifyWrite || pseudo == Pseudo::ExclusiveCompareExchange;
    }
} // namespace expansionRows

/// Every pseudo's body that is steps (ExpansionRows.def).
inline constexpr auto ExpansionRowTable = [] {
    using namespace expansionRows;
    return std::to_array<ExpansionRow>({
#define ISOLINE_ARM64_EXPANSION_ROW(PseudoName, VariantName, ...) \
    rowOf(Pseudo::PseudoName, expansionVariants::VariantName, { __VA_ARGS__ }),
#include <isoline/compiler/arm64/ExpansionRows.def>
#undef ISOLINE_ARM64_EXPANSION_ROW
    });
}();

/// Every exclusive loop, at its ExclusiveLoop's index: ExpansionRowTable's rows of the exclusive pseudos.
inline constexpr auto ExclusiveLoopTable = [] {
    constexpr auto Count = static_cast<std::size_t>(std::ranges::count_if(
        ExpansionRowTable, [](ExpansionRow const& row) { return expansionRows::isExclusive(row.pseudo); }));
    auto loops = std::array<ExclusiveLoopRow, Count> {};
    auto next = std::size_t { 0 };
    for (auto const& row: ExpansionRowTable)
        if (expansionRows::isExclusive(row.pseudo))
            loops[next++] = ExclusiveLoopRow { .pseudo = row.pseudo,
                                               .loop = static_cast<ExclusiveLoop>(row.variant),
                                               .steps = row.steps,
                                               .count = row.count };
    return loops;
}();

/// @return Whether @p pseudo, of one body, has its row in ExpansionRowTable.
[[nodiscard]] constexpr bool hasExpansionRow(Pseudo pseudo) noexcept
{
    return !expansionRows::isExclusive(pseudo)
           && std::ranges::contains(ExpansionRowTable, pseudo, &ExpansionRow::pseudo);
}

/// The row of @p pseudo, of one body (Require: hasExpansionRow()).
[[nodiscard]] constexpr ExpansionRow const& expansionRowOf(Pseudo pseudo) noexcept
{
    return *std::ranges::find(ExpansionRowTable, pseudo, &ExpansionRow::pseudo);
}

static_assert(
    std::ranges::all_of(
        ExpansionRowTable,
        [](ExpansionRow const& row) {
            return machine::isWellFormedExpansion(row.used()) == machine::ExpansionWellFormedness::Ok
                   && (expansionRows::isExclusive(row.pseudo)
                       || (row.variant == expansionVariants::Only
                           && std::ranges::count(ExpansionRowTable, row.pseudo, &ExpansionRow::pseudo) == 1));
        }),
    "every arm64 expansion row must be well formed, and a pseudo of one body must have one row, Only");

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
                            auto const isCompare = row.loop == ExclusiveLoop::Compare
                                                   || row.loop == ExclusiveLoop::NarrowCompare;
                            return row.pseudo
                                   == (isCompare ? Pseudo::ExclusiveCompareExchange
                                                 : Pseudo::ExclusiveReadModifyWrite);
                        }),
    "a compare-exchange's loops are ExclusiveCompareExchange's, the others ExclusiveReadModifyWrite's");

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
