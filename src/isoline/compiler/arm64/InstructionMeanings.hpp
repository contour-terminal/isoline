// SPDX-License-Identifier: Apache-2.0
#pragma once

// What each arm64 instruction form computes (#528): Meanings.def's rows, a meaning (machine/Meaning.hpp) of
// what it writes into its destination and into NZCV, over its operands by their position in its encoding row.
// A row of steps composes them in order; its meaning is checked against its operation's
// (OperationMeanings.def).

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/Steps.hpp>

namespace isoline::compiler::arm64
{

/// The meaning of one instruction form.
struct InstructionMeaning
{
    Mnemonic mnemonic = Mnemonic::Brk;           ///< The form.
    std::span<machine::MeaningNode const> nodes; ///< Its meaning's nodes.
    std::optional<uint16_t> result;              ///< The node of what it writes into its destination, if any.
    std::optional<uint16_t> flags;               ///< The 4-bit node of the NZCV it writes, N highest, if any.
};

/// The variable of an instruction's meaning that holds its operand at position @p position of its encoding
/// row.
/// @param position The operand's position, below machine::MaxStepOperands.
/// @return The variable's index.
[[nodiscard]] constexpr uint16_t operandVariableOf(std::size_t position) noexcept
{
    return static_cast<uint16_t>(position);
}

/// The variable of an instruction's meaning that holds NZCV before it: 4 bits, N highest.
inline constexpr auto FlagsVariable = static_cast<uint16_t>(machine::MaxStepOperands);

/// How many variables an instruction's meaning reads: its operands, then NZCV.
inline constexpr auto InstructionVariables = std::size_t { FlagsVariable + 1U };

/// What a row of Meanings.def builds: its destination's value and its flags, each if it writes them.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct InstructionTerms
{
    std::optional<machine::MeaningTerm<N>> result; ///< What it writes into its destination.
    std::optional<machine::MeaningTerm<N>> flags;  ///< The NZCV it writes, 4 bits.
    machine::MeaningTerm<N> root;                  ///< A node of the meaning: the result, or any.
};

/// The terms of a form that writes @p result and no flags.
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> writes(machine::MeaningTerm<N> result) noexcept
{
    return { .result = result, .flags = std::nullopt, .root = result };
}

/// The terms of a form that writes @p result and the flags @p nzcv.
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> setsFlags(machine::MeaningTerm<N> result,
                                                      machine::MeaningTerm<N> nzcv) noexcept
{
    return { .result = result, .flags = nzcv, .root = nzcv };
}

/// The terms of a form that writes nothing a meaning holds (a barrier).
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> writesNothing(machine::MeaningBuilder<N>& build)
{
    return { .result = std::nullopt, .flags = std::nullopt, .root = build.constant(0, 1) };
}

namespace detail
{
    namespace meaning = machine::meaning;

    /// The bit @p bit of @p value, as a 1-bit term.
    template <std::size_t N>
    [[nodiscard]] constexpr machine::MeaningTerm<N> bitOf(machine::MeaningTerm<N> value, uint8_t bit)
    {
        return meaning::extract(value, bit, bit);
    }
} // namespace detail

/// The register @p value extended as the 3-bit extend @p option says (uxtb, uxth, uxtw, uxtx, sxtb, sxth,
/// sxtw, sxtx), at 64 bits: an extended-register form's second source.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> extendedOperand(machine::MeaningBuilder<N>& build,
                                                                machine::MeaningTerm<N> value,
                                                                machine::MeaningTerm<N> option)
{
    namespace meaning = machine::meaning;
    auto const byte = meaning::extract(value, 7, 0);
    auto const halfword = meaning::extract(value, 15, 0);
    auto const word = meaning::extract(value, 31, 0);
    auto const choices = std::array {
        meaning::zeroExtend(byte, 64), meaning::zeroExtend(halfword, 64),
        meaning::zeroExtend(word, 64), value,
        meaning::signExtend(byte, 64), meaning::signExtend(halfword, 64),
        meaning::signExtend(word, 64),
    };
    auto extended = value; // sxtx
    for (auto const index: std::views::iota(std::size_t { 0 }, choices.size()) | std::views::reverse)
        extended =
            meaning::ifThenElse(meaning::equal(option, build.constant(index, 3)), choices[index], extended);
    return extended;
}

/// The NZCV of @p lhs − @p rhs, which is @p difference: N its sign, Z whether it is 0, C whether it does not
/// borrow, V whether it overflows as a signed subtraction.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> subtractionFlags(machine::MeaningBuilder<N>& build,
                                                                 machine::MeaningTerm<N> lhs,
                                                                 machine::MeaningTerm<N> rhs,
                                                                 machine::MeaningTerm<N> difference)
{
    namespace meaning = machine::meaning;
    auto const top = static_cast<uint8_t>(difference.width - 1);
    auto const negative = detail::bitOf(difference, top);
    auto const zero = meaning::equal(difference, build.constant(0, difference.width));
    auto const carry = meaning::bitNot(meaning::unsignedLess(lhs, rhs));
    auto const lhsSign = detail::bitOf(lhs, top);
    auto const overflow = meaning::bitAnd(meaning::bitXor(lhsSign, detail::bitOf(rhs, top)),
                                          meaning::bitXor(lhsSign, negative));
    return meaning::concat(meaning::concat(negative, zero), meaning::concat(carry, overflow));
}

/// Whether the 4-bit condition @p condition (ConditionCode's encoding) holds of the 4-bit @p nzcv: bits 3 … 1
/// pick the test (eq, cs, mi, vs, hi, ge, gt, al), bit 0 inverts it but for al and nv.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> conditionHolds(machine::MeaningBuilder<N>& build,
                                                               machine::MeaningTerm<N> condition,
                                                               machine::MeaningTerm<N> nzcv)
{
    namespace meaning = machine::meaning;
    auto const n = detail::bitOf(nzcv, 3);
    auto const z = detail::bitOf(nzcv, 2);
    auto const c = detail::bitOf(nzcv, 1);
    auto const v = detail::bitOf(nzcv, 0);
    auto const signedGreaterOrEqual = meaning::equal(n, v);
    auto const tests = std::array {
        z,
        c,
        n,
        v,
        meaning::bitAnd(c, meaning::bitNot(z)),
        signedGreaterOrEqual,
        meaning::bitAnd(meaning::bitNot(z), signedGreaterOrEqual),
    };
    auto const test = meaning::extract(condition, 3, 1);
    auto holds = build.constant(1, 1); // al and nv
    for (auto const index: std::views::iota(std::size_t { 0 }, tests.size()) | std::views::reverse)
        holds = meaning::ifThenElse(meaning::equal(test, build.constant(index, 3)), tests[index], holds);
    auto const inverts = meaning::bitAnd(detail::bitOf(condition, 0),
                                         meaning::bitNot(meaning::equal(test, build.constant(7, 3))));
    return meaning::ifThenElse(inverts, meaning::bitNot(holds), holds);
}

/// A row's meaning, built at build time.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct BuiltInstructionMeaning
{
    machine::Meaning<N> meaning;    ///< Its nodes.
    std::optional<uint16_t> result; ///< The node of its result, if any.
    std::optional<uint16_t> flags;  ///< The node of its flags, if any.
};

/// Builds a row's meaning with @p build.
/// @tparam N The builder's capacity.
/// @param build From a MeaningBuilder<N>& to the row's InstructionTerms.
/// @return Its meaning.
template <std::size_t N, typename Build>
[[nodiscard]] constexpr BuiltInstructionMeaning<N> buildInstructionMeaning(Build build)
{
    auto builder = machine::MeaningBuilder<N> {};
    auto const terms = build(builder);
    if (terms.flags.has_value())
        Require(terms.flags->width == 4);
    auto const indexOf = [](auto const& term) {
        return term.index;
    };
    return { .meaning = builder.finish(terms.root),
             .result = terms.result.transform(indexOf),
             .flags = terms.flags.transform(indexOf) };
}

namespace detail
{
#define ISOLINE_ARM64_MEANING(Name, Nodes, Build) \
    inline constexpr auto Name##Meaning = buildInstructionMeaning<Nodes>(Build);
#include <isoline/compiler/arm64/Meanings.def>
#undef ISOLINE_ARM64_MEANING
} // namespace detail

/// Every instruction form's meaning, one row per row of Meanings.def.
inline constexpr auto InstructionMeaningTable = std::to_array<InstructionMeaning>({
#define ISOLINE_ARM64_MEANING(Name, Nodes, Build)   \
    { .mnemonic = Mnemonic::Name,                   \
      .nodes = detail::Name##Meaning.meaning.nodes, \
      .result = detail::Name##Meaning.result,       \
      .flags = detail::Name##Meaning.flags },
#include <isoline/compiler/arm64/Meanings.def>
#undef ISOLINE_ARM64_MEANING
});

/// The meaning of @p mnemonic.
/// @param mnemonic The form.
/// @return Its meaning; none for a form without one yet.
[[nodiscard]] constexpr std::optional<InstructionMeaning> meaningOf(Mnemonic mnemonic) noexcept
{
    auto const row = std::ranges::find(InstructionMeaningTable, mnemonic, &InstructionMeaning::mnemonic);
    if (row == InstructionMeaningTable.end())
        return std::nullopt;
    return *row;
}

} // namespace isoline::compiler::arm64
