// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/Immediates.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <vector>

#include <isoline/meta/Check.hpp>

namespace isoline::compiler::arm64
{

namespace
{

    // clang-format off
    constexpr auto LogicalImmediates64 = std::to_array<LogicalImmediateRow>({
#define ISOLINE_LOGICAL_IMMEDIATE_X64(bits, nField, immrField, immsField) \
        { .value = (bits), .encoding = { .n = (nField), .immr = (immrField), .imms = (immsField) } },
#define ISOLINE_LOGICAL_IMMEDIATE_W32(bits, nField, immrField, immsField)
#include <isoline/compiler/arm64/LogicalImmediates.def>
#undef ISOLINE_LOGICAL_IMMEDIATE_X64
#undef ISOLINE_LOGICAL_IMMEDIATE_W32
    });

    constexpr auto LogicalImmediates32 = std::to_array<LogicalImmediateRow>({
#define ISOLINE_LOGICAL_IMMEDIATE_X64(bits, nField, immrField, immsField)
#define ISOLINE_LOGICAL_IMMEDIATE_W32(bits, nField, immrField, immsField) \
        { .value = (bits), .encoding = { .n = (nField), .immr = (immrField), .imms = (immsField) } },
#include <isoline/compiler/arm64/LogicalImmediates.def>
#undef ISOLINE_LOGICAL_IMMEDIATE_X64
#undef ISOLINE_LOGICAL_IMMEDIATE_W32
    });
    // clang-format on

    // clang-format off
    constexpr auto VectorModifiedImmediates = std::to_array<VectorModifiedImmediateRow>({
#define ISOLINE_VECTOR_MODIFIED_IMMEDIATE(bits, opField, cmodeField, imm8Field) \
        { .value = (bits), .encoding = { .op = (opField), .cmode = (cmodeField), .imm8 = (imm8Field) } },
#include <isoline/compiler/arm64/VectorModifiedImmediates.def>
#undef ISOLINE_VECTOR_MODIFIED_IMMEDIATE
    });
    // clang-format on

    static_assert(VectorModifiedImmediates.size() == VectorModifiedImmediateCount,
                  "VectorModifiedImmediates.def must hold every vector modified immediate");

    static_assert(LogicalImmediates64.size() == LogicalImmediateCount64,
                  "LogicalImmediates.def must hold every 64-bit logical immediate");
    static_assert(LogicalImmediates32.size() == LogicalImmediateCount32,
                  "LogicalImmediates.def must hold every 32-bit logical immediate");

    /// The halfword of @p value at @p index (0 the lowest).
    [[nodiscard]] constexpr uint16_t halfwordAt(uint64_t value, uint32_t index) noexcept
    {
        return static_cast<uint16_t>(value >> (16 * index));
    }

    /// The forms of a first instruction, widest first: what formsOf() returns a suffix of.
    constexpr auto FirstInstructionForms = std::to_array({ OperandWidth::X64, OperandWidth::W32 });

    /// The forms a first instruction may take for a register of @p target: its own width, then, for X64,
    /// the W form, whose result the instruction zero-extends (so that `movn w0, …` or `orr w0, wzr, …` writes
    /// a 64-bit constant whose upper word is zero).
    [[nodiscard]] constexpr std::span<OperandWidth const> formsOf(OperandWidth target) noexcept
    {
        auto const forms = std::span { FirstInstructionForms };
        return target == OperandWidth::X64 ? forms : forms.subspan(1);
    }

    /// What a movz or movn of @p form leaves in halfword @p index of the register, before any movk: zero for
    /// movz; 0xFFFF for movn within its form, zero above it.
    [[nodiscard]] constexpr uint16_t fillerOf(SynthesisOperation lead,
                                              OperandWidth form,
                                              uint32_t index) noexcept
    {
        return lead == SynthesisOperation::Movn && index < halfwordsOf(form) ? uint16_t { 0xFFFF }
                                                                             : uint16_t { 0 };
    }

    /// The best movz or movn to start @p value with: its form, the halfword it writes, and the instructions
    /// it and the movks after it take.
    struct Lead
    {
        OperandWidth form; ///< The first instruction's form.
        uint32_t index;    ///< The halfword it writes.
        uint32_t cost;     ///< It and a movk per further halfword it leaves wrong.
    };

    /// The cheapest Lead of @p operation (Movz or Movn) for @p value in a register of @p target, the earlier
    /// form on a tie. The first instruction writes the lowest halfword it gets wrong (the lowest it can
    /// write, where it gets none wrong).
    [[nodiscard]] constexpr Lead bestLead(SynthesisOperation operation,
                                          uint64_t value,
                                          OperandWidth target) noexcept
    {
        auto best = std::optional<Lead> {};
        for (auto const form: formsOf(target))
        {
            auto const wrong = [&](uint32_t index) {
                return halfwordAt(value, index) != fillerOf(operation, form, index);
            };
            auto const writable = std::views::iota(uint32_t { 0 }, halfwordsOf(form));
            auto const firstWrong = std::ranges::find_if(writable, wrong);
            auto const index = firstWrong == writable.end() ? uint32_t { 0 } : *firstWrong;
            auto const wrongCount = static_cast<uint32_t>(
                std::ranges::count_if(std::views::iota(uint32_t { 0 }, halfwordsOf(target)), wrong));
            auto const cost = 1 + wrongCount - (wrong(index) ? 1 : 0);
            if (!best || cost < best->cost)
                best = Lead { .form = form, .index = index, .cost = cost };
        }
        return *best;
    }

    /// The halfwords kept by @p positions (bit i: halfword i) set in a mask.
    [[nodiscard]] constexpr uint64_t halfwordMask(uint32_t positions) noexcept
    {
        auto mask = uint64_t { 0 };
        for (auto const index: std::views::iota(uint32_t { 0 }, 4U))
            if ((positions >> index & 1) != 0)
                mask |= uint64_t { 0xFFFF } << (16 * index);
        return mask;
    }

    /// One way of comparing logical immediates on some halfwords only: a table's rows sorted by those
    /// halfwords, in table (value) order among equals, so that a binary search finds the smallest value that
    /// agrees with a constant there.
    struct PartialAgreement
    {
        uint32_t kept {};                ///< How many halfwords the mask keeps.
        uint64_t mask {};                ///< The kept halfwords' bits.
        std::vector<uint16_t> byKept {}; ///< Indices into the table, by (row & mask, row).
    };

    /// The partial agreements of @p form's table with a register of @p target: one per set of at least two
    /// and fewer than all of the register's halfwords, most kept first.
    [[nodiscard]] std::vector<PartialAgreement> buildPartialAgreements(OperandWidth form, OperandWidth target)
    {
        auto const table = logicalImmediates(form);
        auto const halfwords = halfwordsOf(target);
        auto agreements = std::vector<PartialAgreement> {};
        for (auto const kept: std::views::iota(uint32_t { 2 }, halfwords) | std::views::reverse)
            for (auto const positions: std::views::iota(uint32_t { 0 }, uint32_t { 1 } << halfwords))
                if (std::popcount(positions) == static_cast<int>(kept))
                {
                    auto agreement =
                        PartialAgreement { .kept = kept, .mask = halfwordMask(positions), .byKept = {} };
                    agreement.byKept.resize(table.size());
                    for (auto const index: std::views::iota(std::size_t { 0 }, table.size()))
                        agreement.byKept[index] = static_cast<uint16_t>(index);
                    std::ranges::stable_sort(agreement.byKept, {}, [&](uint16_t index) {
                        return table[index].value & agreement.mask;
                    });
                    agreements.push_back(std::move(agreement));
                }
        return agreements;
    }

    /// What LogicalThenMovk searches, built once: @p form's table against a register of @p target.
    [[nodiscard]] std::span<PartialAgreement const> partialAgreements(OperandWidth form, OperandWidth target)
    {
        // synthesize() asks for no 32-bit register: movz and movk make its two halfwords as cheaply.
        Require(target == OperandWidth::X64);
        static auto const wideInWide = buildPartialAgreements(OperandWidth::X64, OperandWidth::X64);
        static auto const wordInWide = buildPartialAgreements(OperandWidth::W32, OperandWidth::X64);
        return form == OperandWidth::X64 ? wideInWide : wordInWide;
    }

    /// A logical immediate near a constant: the row, its form, and how many halfwords it gets wrong.
    struct NearestLogical
    {
        LogicalImmediateRow const* row; ///< The logical immediate.
        OperandWidth form;              ///< The orr's form (W32 zero-extends).
        uint32_t differing;             ///< The halfwords of the constant it gets wrong.
    };

    /// The logical immediate of any of @p target's forms that gets the fewest of @p value's halfwords wrong:
    /// the smallest value among equals, then the earlier form; nullopt when every one gets more than all but
    /// two wrong.
    [[nodiscard]] std::optional<NearestLogical> nearestLogicalImmediate(uint64_t value, OperandWidth target)
    {
        for (auto const form: formsOf(target))
        {
            auto const table = logicalImmediates(form);
            if (auto const exact = std::ranges::lower_bound(table, value, {}, &LogicalImmediateRow::value);
                exact != table.end() && exact->value == value)
                return NearestLogical { .row = &*exact, .form = form, .differing = 0 };
        }
        auto best = std::optional<NearestLogical> {};
        for (auto const form: formsOf(target))
        {
            auto const table = logicalImmediates(form);
            for (auto const& agreement: partialAgreements(form, target))
            {
                auto const differing = halfwordsOf(target) - agreement.kept;
                if (best && best->differing < differing)
                    break; // the agreements come most kept first
                auto const found = std::ranges::lower_bound(
                    agreement.byKept, value & agreement.mask, {}, [&](uint16_t index) {
                        return table[index].value & agreement.mask;
                    });
                if (found == agreement.byKept.end()
                    || (table[*found].value & agreement.mask) != (value & agreement.mask))
                    continue;
                // Past the break above, what is not fewer is as many: the smaller value wins.
                if (!best || differing < best->differing || table[*found].value < best->row->value)
                    best = NearestLogical { .row = &table[*found], .form = form, .differing = differing };
            }
        }
        return best;
    }

    /// A movz, movn or movk of @p form writing @p value's halfword at @p index (movn's inverted).
    [[nodiscard]] constexpr SynthesisStep halfwordStep(SynthesisOperation operation,
                                                       OperandWidth form,
                                                       uint64_t value,
                                                       uint32_t index) noexcept
    {
        auto const halfword = halfwordAt(value, index);
        return SynthesisStep { .operation = operation,
                               .width = form,
                               .halfword = operation == SynthesisOperation::Movn
                                               ? static_cast<uint16_t>(~halfword)
                                               : halfword,
                               .shift = static_cast<uint8_t>(16 * index),
                               .logical = std::nullopt };
    }

    /// @p lead's movz or movn, then a movk of @p target per further halfword it leaves wrong.
    void appendLead(std::pmr::vector<SynthesisStep>& steps,
                    SynthesisOperation operation,
                    Lead const& lead,
                    uint64_t value,
                    OperandWidth target)
    {
        steps.push_back(halfwordStep(operation, lead.form, value, lead.index));
        for (auto const index: std::views::iota(uint32_t { 0 }, halfwordsOf(target)))
            if (index != lead.index && halfwordAt(value, index) != fillerOf(operation, lead.form, index))
                steps.push_back(halfwordStep(SynthesisOperation::Movk, target, value, index));
    }

} // namespace

std::span<LogicalImmediateRow const> logicalImmediates(OperandWidth width) noexcept
{
    if (width == OperandWidth::X64)
        return LogicalImmediates64;
    return LogicalImmediates32;
}

std::optional<LogicalImmediate> encodeLogicalImmediate(uint64_t value, OperandWidth width) noexcept
{
    auto const table = logicalImmediates(width);
    auto const found = std::ranges::lower_bound(table, value, {}, &LogicalImmediateRow::value);
    if (found == table.end() || found->value != value)
        return std::nullopt;
    return found->encoding;
}

std::span<VectorModifiedImmediateRow const> vectorModifiedImmediates() noexcept
{
    return VectorModifiedImmediates;
}

std::optional<VectorModifiedImmediate> encodeVectorModifiedImmediate(uint64_t value) noexcept
{
    auto const found =
        std::ranges::lower_bound(VectorModifiedImmediates, value, {}, &VectorModifiedImmediateRow::value);
    if (found == VectorModifiedImmediates.end() || found->value != value)
        return std::nullopt;
    return found->encoding;
}

namespace detail
{
    bool singleMovzApplies(uint64_t value, OperandWidth width) noexcept
    {
        return bestLead(SynthesisOperation::Movz, value, width).cost == 1;
    }

    bool singleMovnApplies(uint64_t value, OperandWidth width) noexcept
    {
        return bestLead(SynthesisOperation::Movn, value, width).cost == 1;
    }

    bool logicalImmediateApplies(uint64_t value, OperandWidth width) noexcept
    {
        return std::ranges::any_of(formsOf(width), [value](OperandWidth form) {
            return encodeLogicalImmediate(value, form).has_value();
        });
    }

    bool alwaysApplies(uint64_t /*value*/, OperandWidth /*width*/) noexcept
    {
        return true;
    }

    bool logicalThenMovkApplies(uint64_t value, OperandWidth width) noexcept
    {
        return nearestLogicalImmediate(value, width).has_value();
    }

    uint8_t oneInstruction(uint64_t /*value*/, OperandWidth /*width*/) noexcept
    {
        return 1;
    }

    uint8_t movzThenMovkCost(uint64_t value, OperandWidth width) noexcept
    {
        return static_cast<uint8_t>(bestLead(SynthesisOperation::Movz, value, width).cost);
    }

    uint8_t movnThenMovkCost(uint64_t value, OperandWidth width) noexcept
    {
        return static_cast<uint8_t>(bestLead(SynthesisOperation::Movn, value, width).cost);
    }

    uint8_t logicalThenMovkCost(uint64_t value, OperandWidth width) noexcept
    {
        auto const nearest = nearestLogicalImmediate(value, width);
        ISOLINE_INVARIANT(nearest.has_value());
        return static_cast<uint8_t>(1 + nearest->differing);
    }
} // namespace detail

SynthesisRow const& synthesisRowFor(uint64_t value, OperandWidth width) noexcept
{
    ISOLINE_PRECONDITION((value & ~maskOf(width)) == 0);
    auto const* best = static_cast<SynthesisRow const*>(nullptr);
    auto bestCost = uint8_t { 0 };
    for (auto const& row: ConstantSynthesisTable)
    {
        if ((best != nullptr && row.leastCost >= bestCost) || !row.applies(value, width))
            continue;
        auto const cost = row.cost(value, width);
        if (best == nullptr || cost < bestCost)
        {
            best = &row;
            bestCost = cost;
        }
        if (bestCost == 1)
            break; // no row writes a register in fewer than one instruction
    }
    ISOLINE_INVARIANT(best != nullptr); // MovzThenMovk applies to every value
    return *best;
}

std::pmr::vector<SynthesisStep> synthesizeConstant(uint64_t value,
                                                   OperandWidth width,
                                                   std::pmr::memory_resource& memory)
{
    auto steps = std::pmr::vector<SynthesisStep> { &memory };
    switch (synthesisRowFor(value, width).rule)
    {
        case SynthesisRule::SingleMovz:
        case SynthesisRule::MovzThenMovk:
            appendLead(steps,
                       SynthesisOperation::Movz,
                       bestLead(SynthesisOperation::Movz, value, width),
                       value,
                       width);
            break;
        case SynthesisRule::SingleMovn:
        case SynthesisRule::MovnThenMovk:
            appendLead(steps,
                       SynthesisOperation::Movn,
                       bestLead(SynthesisOperation::Movn, value, width),
                       value,
                       width);
            break;
        case SynthesisRule::LogicalImmediate:
        case SynthesisRule::LogicalThenMovk: {
            auto const nearest = nearestLogicalImmediate(value, width);
            Require(nearest.has_value());
            steps.push_back({ .operation = SynthesisOperation::OrrImmediate,
                              .width = nearest->form,
                              .halfword = 0,
                              .shift = 0,
                              .logical = nearest->row->encoding });
            for (auto const index: std::views::iota(uint32_t { 0 }, halfwordsOf(width)))
                if (halfwordAt(value, index) != halfwordAt(nearest->row->value, index))
                    steps.push_back(halfwordStep(SynthesisOperation::Movk, width, value, index));
            break;
        }
    }
    return steps;
}

std::optional<uint8_t> encodeFloatImmediate(double value) noexcept
{
    auto const bits = std::bit_cast<uint64_t>(value);
    auto const encodings = std::views::iota(0, 256);
    auto const found = std::ranges::find_if(encodings, [bits](int encoded) {
        return std::bit_cast<uint64_t>(decodeFloatImmediate(static_cast<uint8_t>(encoded))) == bits;
    });
    if (found == encodings.end())
        return std::nullopt;
    return static_cast<uint8_t>(*found);
}

std::optional<ArithmeticImmediate> encodeArithmeticImmediate(int64_t value) noexcept
{
    for (auto const& row: ArithmeticImmediateTable)
    {
        // The magnitude in unsigned arithmetic, where negating the most negative value is defined. The wrong
        // sign's is 2^63 or more, which no row encodes.
        auto const magnitude = row.sign == ImmediateSign::AsIs
                                   ? static_cast<uint64_t>(value)
                                   : uint64_t { 0 } - static_cast<uint64_t>(value);
        auto const lowBits = (uint64_t { 1 } << row.shiftBits) - 1;
        if ((magnitude & lowBits) == 0 && (magnitude >> row.shiftBits) < 4096)
            return ArithmeticImmediate { .immediate12 = static_cast<uint16_t>(magnitude >> row.shiftBits),
                                         .shift = row.shift,
                                         .sign = row.sign };
    }
    return std::nullopt;
}

} // namespace isoline::compiler::arm64
