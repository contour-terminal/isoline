// SPDX-License-Identifier: Apache-2.0
#pragma once

// What x86-64's instructions compute, as meanings (machine/Meaning.hpp): Meanings.def's rows, keyed by their
// Mnemonic. A row's steps compose its instructions' meanings in order, which the verifier (#531) proves equal
// to its operation's meaning (intermediate/OperationMeanings.hpp); the unit tests evaluate both on chosen
// values. An instruction's variables are its explicit operands' values by position, then the flags it reads.

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/compiler/machine/LaneMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>

namespace isoline::compiler::x86_64
{

/// The flags an instruction's meaning reads and writes.
enum class Flag : uint8_t
{
    Carry,    ///< CF.
    Zero,     ///< ZF.
    Sign,     ///< SF.
    Overflow, ///< OF.
    Parity,   ///< PF: read by a condition, written by no row with a meaning yet.
};

/// The most explicit operands an instruction's meaning names.
inline constexpr auto InstructionOperandVariables = uint16_t { 5 };

/// The variable of an instruction's meaning that holds its explicit operand @p position.
/// @return Its index.
[[nodiscard]] constexpr uint16_t instructionVariableOf(unsigned position) noexcept
{
    return static_cast<uint16_t>(position);
}

/// The variable of an instruction's meaning that holds the flag @p flag, after its operands', 1 bit wide.
/// @return Its index.
[[nodiscard]] constexpr uint16_t flagVariableOf(Flag flag) noexcept
{
    return static_cast<uint16_t>(InstructionOperandVariables + std::to_underlying(flag));
}

/// The flags an arithmetic instruction sets, as terms.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct FlagTerms
{
    machine::MeaningTerm<N> result;   ///< The value computed, at its width.
    machine::MeaningTerm<N> carry;    ///< CF.
    machine::MeaningTerm<N> zero;     ///< ZF.
    machine::MeaningTerm<N> sign;     ///< SF.
    machine::MeaningTerm<N> overflow; ///< OF.

    /// These flags with @p written the result.
    [[nodiscard]] constexpr FlagTerms withResult(machine::MeaningTerm<N> written) const noexcept
    {
        auto terms = *this;
        terms.result = written;
        return terms;
    }
};

/// What a row of Meanings.def builds: what it writes to its first explicit operand, and the flags it sets.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct InstructionTerms
{
    std::optional<machine::MeaningTerm<N>> result; ///< The value written; none for a compare.
    std::optional<FlagTerms<N>> flags;             ///< The flags written; none where it sets none.
    /// The flags it leaves undefined, as bits 1 << Flag: a meaning states nothing of them (imul's SF and ZF,
    /// a shift's OF), though `flags` carries a term for each.
    uint8_t undefinedFlags = 0;
};

/// The terms of an instruction that writes @p result and sets no flag.
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> writing(machine::MeaningTerm<N> result) noexcept
{
    return { .result = result, .flags = std::nullopt };
}

/// The terms of an instruction that writes its flags' result and sets @p flags.
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> writingWithFlags(FlagTerms<N> flags) noexcept
{
    return { .result = flags.result, .flags = flags };
}

/// The terms of an instruction that sets @p flags and writes no operand (a compare).
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> flagsOnly(FlagTerms<N> flags) noexcept
{
    return { .result = std::nullopt, .flags = flags };
}

/// Explicit operand @p position, @p width bits wide.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> operand(machine::MeaningBuilder<N>& build,
                                                        unsigned position,
                                                        uint8_t width = 64)
{
    return build.variable(instructionVariableOf(position), width);
}

/// The flag @p flag.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> flag(machine::MeaningBuilder<N>& build, Flag flag)
{
    return build.variable(flagVariableOf(flag), 1);
}

/// The low 32 bits of the 64-bit @p value, zero-extended: what a 32-bit form leaves in its register.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> low32(machine::MeaningTerm<N> value)
{
    return machine::meaning::zeroExtend(machine::meaning::extract(value, 31, 0), 64);
}

/// The sign bit of @p value.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> signOf(machine::MeaningTerm<N> value)
{
    auto const top = static_cast<uint8_t>(value.width - 1);
    return machine::meaning::extract(value, top, top);
}

/// @p augend + @p addend and the flags add sets: CF the unsigned carry, OF the signed overflow.
template <std::size_t N>
[[nodiscard]] constexpr FlagTerms<N> additionOf(machine::MeaningTerm<N> augend,
                                                machine::MeaningTerm<N> addend)
{
    namespace meaning = machine::meaning;
    auto const total = meaning::add(augend, addend);
    return { .result = total,
             .carry = meaning::unsignedLess(total, augend),
             .zero = meaning::equal(total, augend.builder->constant(0, total.width)),
             .sign = signOf(total),
             .overflow =
                 signOf(meaning::bitAnd(meaning::bitXor(augend, total), meaning::bitXor(addend, total))) };
}

/// @p minuend - @p subtrahend and the flags sub and cmp set: CF the unsigned borrow, OF the signed overflow.
template <std::size_t N>
[[nodiscard]] constexpr FlagTerms<N> subtractionOf(machine::MeaningTerm<N> minuend,
                                                   machine::MeaningTerm<N> subtrahend)
{
    namespace meaning = machine::meaning;
    auto const difference = meaning::sub(minuend, subtrahend);
    return { .result = difference,
             .carry = meaning::unsignedLess(minuend, subtrahend),
             .zero = meaning::equal(minuend, subtrahend),
             .sign = signOf(difference),
             .overflow = signOf(meaning::bitAnd(meaning::bitXor(minuend, subtrahend),
                                                meaning::bitXor(minuend, difference))) };
}

/// Whether the condition code @p code (ConditionCode's encoding) holds of the flags, 1 bit.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> conditionHolds(machine::MeaningBuilder<N>& build,
                                                               machine::MeaningTerm<N> code)
{
    namespace meaning = machine::meaning;
    auto const carry = flag(build, Flag::Carry);
    auto const zero = flag(build, Flag::Zero);
    auto const sign = flag(build, Flag::Sign);
    auto const overflow = flag(build, Flag::Overflow);
    auto const parity = flag(build, Flag::Parity);
    auto const belowOrEqual = meaning::bitOr(carry, zero);
    auto const less = meaning::bitXor(sign, overflow);
    auto const lessOrEqual = meaning::bitOr(zero, less);
    // Each even code's predicate; its odd neighbour is the complement (inverse()).
    auto const predicates =
        std::array { overflow, carry, zero, belowOrEqual, sign, parity, less, lessOrEqual };
    auto holds = build.constant(0, 1);
    for (auto const pair: std::views::iota(0U, static_cast<unsigned>(predicates.size())))
    {
        auto const even = uint64_t { pair } * 2U;
        holds = meaning::ifThenElse(
            meaning::equal(code, build.constant(even, code.width)), predicates[pair], holds);
        holds = meaning::ifThenElse(meaning::equal(code, build.constant(even + 1, code.width)),
                                    meaning::bitNot(predicates[pair]),
                                    holds);
    }
    return holds;
}

/// Per lane of @p laneWidth bits: all ones where @p lhs's and @p rhs's lanes are equal, else zero.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> lanesEqual(machine::MeaningTerm<N> lhs,
                                                           machine::MeaningTerm<N> rhs,
                                                           uint8_t laneWidth)
{
    namespace meaning = machine::meaning;
    return meaning::perLane(lhs.width, laneWidth, [&](unsigned index) {
        return meaning::signExtend(
            meaning::equal(meaning::lane(lhs, index, laneWidth), meaning::lane(rhs, index, laneWidth)),
            laneWidth);
    });
}

/// vpternlog's bitwise function of @p a, @p b and @p c: each result bit the bit of the 8-bit table
/// @p table at a·4 + b·2 + c of the bits of a, b and c in its place.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> ternaryLogic(machine::MeaningBuilder<N>& build,
                                                             machine::MeaningTerm<N> a,
                                                             machine::MeaningTerm<N> b,
                                                             machine::MeaningTerm<N> c,
                                                             machine::MeaningTerm<N> table)
{
    namespace meaning = machine::meaning;
    auto const notA = meaning::bitNot(a);
    auto const notB = meaning::bitNot(b);
    auto const notC = meaning::bitNot(c);
    auto result = build.constant(0, a.width);
    for (auto const row: std::views::iota(0U, 8U))
    {
        auto const selected = meaning::signExtend(
            meaning::extract(table, static_cast<uint8_t>(row), static_cast<uint8_t>(row)), a.width);
        auto const minterm =
            meaning::bitAnd(meaning::bitAnd((row & 4U) != 0 ? a : notA, (row & 2U) != 0 ? b : notB),
                            (row & 1U) != 0 ? c : notC);
        result = meaning::bitOr(result, meaning::bitAnd(selected, minterm));
    }
    return result;
}

/// gf2p8affineqb of one byte: bit i of the result is the parity of @p matrix's byte 7 - i and'd with @p byte,
/// exclusive-or'd with bit i of @p constant (Intel SDM, GF2P8AFFINEQB).
/// @param matrix The byte's quadword of the matrix operand, 64 bits.
/// @param byte The source byte, 8 bits.
/// @param constant The immediate, its low 8 bits read.
/// @return Its term, 8 bits wide.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> affineByte(machine::MeaningTerm<N> matrix,
                                                           machine::MeaningTerm<N> byte,
                                                           machine::MeaningTerm<N> constant)
{
    namespace meaning = machine::meaning;
    auto const bitOf = [&](unsigned bit) {
        auto const low = static_cast<uint8_t>(8U * (7U - bit));
        auto const selected =
            meaning::bitAnd(meaning::extract(matrix, static_cast<uint8_t>(low + 7U), low), byte);
        auto parity = meaning::extract(selected, 0, 0);
        for (auto const position: std::views::iota(uint8_t { 1 }, uint8_t { 8 }))
            parity = meaning::bitXor(parity, meaning::extract(selected, position, position));
        return meaning::bitXor(
            parity, meaning::extract(constant, static_cast<uint8_t>(bit), static_cast<uint8_t>(bit)));
    };
    auto result = bitOf(7);
    for (auto const bit: std::views::iota(0U, 7U) | std::views::reverse)
        result = meaning::concat(result, bitOf(bit));
    return result;
}

// The integer instructions' building blocks (#536): the registers a form reads without naming them, the flags
// a logical result sets, an addition with a carry in, and the flags a form leaves undefined.

/// How many flags a meaning's variables hold, after its operands'.
inline constexpr auto FlagVariables = uint16_t { 5 };

/// The variable of an instruction's meaning that holds the implicit register @p reg (a shift's cl), its 64
/// bits, after the operands' and the flags'.
/// @return Its index.
[[nodiscard]] constexpr uint16_t implicitVariableOf(Gpr reg) noexcept
{
    return static_cast<uint16_t>(InstructionOperandVariables + FlagVariables + std::to_underlying(reg));
}

/// The terms of @p terms with @p flags left undefined.
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> leavingUndefined(InstructionTerms<N> terms,
                                                             std::initializer_list<Flag> flags) noexcept
{
    for (auto const flag: flags)
        terms.undefinedFlags = static_cast<uint8_t>(terms.undefinedFlags | (1U << std::to_underlying(flag)));
    return terms;
}

/// The flags a logical instruction (and, or, xor, test, andn) sets of @p result: CF and OF clear.
template <std::size_t N>
[[nodiscard]] constexpr FlagTerms<N> logicalOf(machine::MeaningTerm<N> result)
{
    namespace meaning = machine::meaning;
    auto const clear = result.builder->constant(0, 1);
    return { .result = result,
             .carry = clear,
             .zero = meaning::equal(result, result.builder->constant(0, result.width)),
             .sign = signOf(result),
             .overflow = clear };
}

/// @p augend + @p addend + the 1-bit @p carry and the flags adc sets.
template <std::size_t N>
[[nodiscard]] constexpr FlagTerms<N> additionWithCarryOf(machine::MeaningTerm<N> augend,
                                                         machine::MeaningTerm<N> addend,
                                                         machine::MeaningTerm<N> carry)
{
    namespace meaning = machine::meaning;
    auto const width = augend.width;
    auto const wide = static_cast<uint8_t>(width + 1U);
    auto const total =
        meaning::add(meaning::add(meaning::zeroExtend(augend, wide), meaning::zeroExtend(addend, wide)),
                     meaning::zeroExtend(carry, wide));
    auto const result = meaning::extract(total, static_cast<uint8_t>(width - 1U), 0);
    return { .result = result,
             .carry = meaning::extract(total, static_cast<uint8_t>(width), static_cast<uint8_t>(width)),
             .zero = meaning::equal(result, augend.builder->constant(0, width)),
             .sign = signOf(result),
             .overflow =
                 signOf(meaning::bitAnd(meaning::bitXor(augend, result), meaning::bitXor(addend, result))) };
}

/// @p minuend - @p subtrahend - the 1-bit @p borrow and the flags sbb sets: CF the borrow out.
template <std::size_t N>
[[nodiscard]] constexpr FlagTerms<N> subtractionWithBorrowOf(machine::MeaningTerm<N> minuend,
                                                             machine::MeaningTerm<N> subtrahend,
                                                             machine::MeaningTerm<N> borrow)
{
    namespace meaning = machine::meaning;
    auto const width = minuend.width;
    auto const wide = static_cast<uint8_t>(width + 1U);
    auto const taken = meaning::add(meaning::zeroExtend(subtrahend, wide), meaning::zeroExtend(borrow, wide));
    auto const result = meaning::sub(minuend, meaning::extract(taken, static_cast<uint8_t>(width - 1U), 0));
    return { .result = result,
             .carry = meaning::unsignedLess(meaning::zeroExtend(minuend, wide), taken),
             .zero = meaning::equal(result, minuend.builder->constant(0, width)),
             .sign = signOf(result),
             .overflow = signOf(
                 meaning::bitAnd(meaning::bitXor(minuend, subtrahend), meaning::bitXor(minuend, result))) };
}

/// The flags of a shift or rotate by @p count, which leaves every flag as it was where @p count is 0: @p
/// flags where it is not, each flag's variable where it is.
template <std::size_t N>
[[nodiscard]] constexpr FlagTerms<N> unlessCountIsZero(machine::MeaningBuilder<N>& build,
                                                       machine::MeaningTerm<N> count,
                                                       FlagTerms<N> flags)
{
    namespace meaning = machine::meaning;
    auto const isZero = meaning::equal(count, build.constant(0, count.width));
    auto const kept = [&](Flag which, machine::MeaningTerm<N> written) {
        return meaning::ifThenElse(isZero, flag(build, which), written);
    };
    return { .result = flags.result,
             .carry = kept(Flag::Carry, flags.carry),
             .zero = kept(Flag::Zero, flags.zero),
             .sign = kept(Flag::Sign, flags.sign),
             .overflow = kept(Flag::Overflow, flags.overflow) };
}

/// A shift or rotate of @p value by @p count (already masked) as @p op does, and its flags: CF the last bit
/// shifted out (a rotate's: the result's low bit for rol, its top bit for ror); SF and ZF of the result for a
/// shift, as they were for a rotate; OF undefined (a meaning states it for no count). All as they were where
/// @p count is 0.
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> shiftedBy(machine::MeaningBuilder<N>& build,
                                                      machine::MeaningTerm<N> value,
                                                      machine::MeaningTerm<N> count,
                                                      machine::MeaningOp op)
{
    namespace meaning = machine::meaning;
    auto const width = value.width;
    auto const result = build.append({ .op = op, .width = width, .lhs = value.index, .rhs = count.index });
    auto const one = build.constant(1, width);
    auto const lowBit = [](machine::MeaningTerm<N> term) {
        return meaning::extract(term, 0, 0);
    };
    auto const isRotate = op == machine::MeaningOp::Rotl || op == machine::MeaningOp::Rotr;
    auto carry = build.constant(0, 1);
    if (op == machine::MeaningOp::Shl)
        carry = signOf(meaning::shl(value, meaning::sub(count, one)));
    else if (op == machine::MeaningOp::Rotl)
        carry = lowBit(result);
    else if (op == machine::MeaningOp::Rotr)
        carry = signOf(result);
    else // shr, sar: the last bit shifted out at the bottom
        carry = lowBit(build.append(
            { .op = op, .width = width, .lhs = value.index, .rhs = meaning::sub(count, one).index }));
    auto const flags = FlagTerms<N> {
        .result = result,
        .carry = carry,
        .zero = isRotate ? flag(build, Flag::Zero) : meaning::equal(result, build.constant(0, width)),
        .sign = isRotate ? flag(build, Flag::Sign) : signOf(result),
        .overflow = flag(build, Flag::Overflow),
    };
    return leavingUndefined(writingWithFlags(unlessCountIsZero(build, count, flags)), { Flag::Overflow });
}

/// The meaning of one instruction form.
struct InstructionMeaning
{
    Mnemonic mnemonic = Mnemonic::Ud2;               ///< The form.
    std::span<machine::MeaningNode const> nodes;     ///< Its meaning's nodes.
    std::optional<uint16_t> result;                  ///< The node of what it writes to its first operand.
    std::array<std::optional<uint16_t>, 4> flags {}; ///< The nodes of the flags it sets, by Flag, CF to OF.
};

/// A row's meaning, built at build time.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct BuiltInstructionMeaning
{
    machine::Meaning<N> meaning;                     ///< Its nodes.
    std::optional<uint16_t> result;                  ///< The node of its result, if it writes one.
    std::array<std::optional<uint16_t>, 4> flags {}; ///< The nodes of its flags, if it sets them.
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
    Require(terms.result.has_value() || terms.flags.has_value());
    auto built = BuiltInstructionMeaning<N> {
        .meaning = builder.finish(terms.result.has_value() ? *terms.result : terms.flags->carry),
        .result = terms.result.transform([](auto const& term) { return term.index; }),
    };
    if (terms.flags.has_value())
        built.flags = { terms.flags->carry.index,
                        terms.flags->zero.index,
                        terms.flags->sign.index,
                        terms.flags->overflow.index };
    for (auto const flag: std::views::iota(std::size_t { 0 }, built.flags.size()))
        if ((terms.undefinedFlags & (1U << flag)) != 0)
            built.flags[flag] = std::nullopt;
    return built;
}

namespace detail
{
#define ISOLINE_X86_64_MEANING(Name, Nodes, Build)        \
    inline constexpr auto Name##InstructionMeaning = [] { \
        namespace meaning = machine::meaning;             \
        return buildInstructionMeaning<Nodes>(Build);     \
    }();
#include <isoline/compiler/x86_64/Meanings.def>
#undef ISOLINE_X86_64_MEANING
} // namespace detail

/// Every instruction form's meaning, one row per row of Meanings.def, keyed by its Mnemonic.
inline constexpr auto InstructionMeaningTable = std::to_array<InstructionMeaning>({
#define ISOLINE_X86_64_MEANING(Name, Nodes, Build)             \
    { .mnemonic = Mnemonic::Name,                              \
      .nodes = detail::Name##InstructionMeaning.meaning.nodes, \
      .result = detail::Name##InstructionMeaning.result,       \
      .flags = detail::Name##InstructionMeaning.flags },
#include <isoline/compiler/x86_64/Meanings.def>
#undef ISOLINE_X86_64_MEANING
});

/// The meaning of @p mnemonic.
/// @return Its row's; none for a form without one yet.
[[nodiscard]] constexpr std::optional<InstructionMeaning> meaningOf(Mnemonic mnemonic) noexcept
{
    auto const row = std::ranges::find(InstructionMeaningTable, mnemonic, &InstructionMeaning::mnemonic);
    if (row == InstructionMeaningTable.end())
        return std::nullopt;
    return *row;
}

} // namespace isoline::compiler::x86_64
