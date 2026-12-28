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

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/machine/LaneMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/machine/testing/FloatMeaning.hpp>

namespace isoline::compiler::arm64
{

/// The meaning of one instruction form.
struct InstructionMeaning
{
    Mnemonic mnemonic = Mnemonic::Brk;           ///< The form.
    std::span<machine::MeaningNode const> nodes; ///< Its meaning's nodes.
    std::optional<uint16_t> result;              ///< The node of what it writes into its destination, if any.
    std::optional<uint16_t> flags;               ///< The 4-bit node of the NZCV it writes, N highest, if any.
    /// How its NaN results bind the CPU (#538): AnyNan where a float form's NaN may be any NaN.
    machine::NanRule nanRule = machine::NanRule::Exact;
    uint8_t nanLaneBits = 0; ///< Under NanRule::AnyNan, its result's float lanes: 32 or 64.
    /// Under NanRule::AnyNan, how many of those lanes, from the lowest, it computes: an S or D form's one.
    /// The lanes above them it zeroes, and they are held bit for bit.
    uint8_t nanLanes = 0;
    std::span<machine::MemoryEffect const> effects {}; ///< What it writes to memory, in order (#528's E7).
    machine::MemoryOrder order = machine::MemoryOrder::Plain; ///< The order its access gives.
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

/// The variable of a store-exclusive's meaning (stlxr) that holds the exclusive monitor's verdict, 1 bit: 1
/// where the monitor still holds the reservation its load-exclusive made, so that the store is made and its
/// status is 0. What the monitor decides is no function of the instruction's operands; the variable states
/// it, after NZCV.
inline constexpr auto ExclusiveMonitorVariable = static_cast<uint16_t>(InstructionVariables);

/// What a row of Meanings.def builds: its destination's value and its flags, each if it writes them.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct InstructionTerms
{
    std::optional<machine::MeaningTerm<N>> result; ///< What it writes into its destination.
    std::optional<machine::MeaningTerm<N>> flags;  ///< The NZCV it writes, 4 bits.
    machine::MeaningTerm<N> root;                  ///< A node of the meaning: the result, or any.
    /// How its NaN results bind the CPU: Exact but for a float form whose NaN may be any NaN (anyNan()).
    machine::NanRule nanRule = machine::NanRule::Exact;
    uint8_t nanLaneBits = 0; ///< Under NanRule::AnyNan, its result's float lanes: 32 or 64.
    uint8_t nanLanes = 0; ///< Under NanRule::AnyNan, how many of those lanes, from the lowest, it computes.
    machine::EffectTerms<N> effects {}; ///< What it writes to memory, in order (#528's E7).
    machine::MemoryOrder order = machine::MemoryOrder::Plain; ///< The order its access gives.
};

/// The terms of a form that writes @p effect to memory and no register (a store).
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> stores(machine::EffectTerm<N> effect)
{
    auto terms = InstructionTerms<N> { .result = std::nullopt, .flags = std::nullopt, .root = effect.value };
    terms.effects.add(effect);
    return terms;
}

/// The terms @p terms with the write @p effect appended.
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> withStore(InstructionTerms<N> terms,
                                                      machine::EffectTerm<N> effect)
{
    terms.effects.add(effect);
    return terms;
}

/// The terms @p terms, their access giving @p order (ldar's Acquire, stlr's Release, an LSE …al form's
/// AcquireRelease, dmb ish's SequentiallyConsistent).
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> ordered(InstructionTerms<N> terms,
                                                    machine::MemoryOrder order) noexcept
{
    terms.order = order;
    return terms;
}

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

/// The terms of a form that writes only the flags @p nzcv (fcmp).
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> setsOnlyFlags(machine::MeaningTerm<N> nzcv) noexcept
{
    return { .result = std::nullopt, .flags = nzcv, .root = nzcv };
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

// The integer instructions' building blocks (#536): a form's sources at its width, its result written
// into an X register, and Arm's AddWithCarry with the NZCV it gives.

/// Operand @p position, a register's low @p width bits or an immediate's.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> sourceOf(machine::MeaningBuilder<N>& build,
                                                         std::size_t position,
                                                         uint8_t width)
{
    return build.variable(operandVariableOf(position), width);
}

/// The terms of a form that writes @p result, of its width, into its destination: a W form's zero-extended.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> widenedResult(machine::MeaningTerm<N> result)
{
    return result.width == 64 ? result : machine::meaning::zeroExtend(result, 64);
}

/// The result and the NZCV of an addition.
template <std::size_t N>
struct ArithmeticTerms
{
    machine::MeaningTerm<N> result; ///< The sum, at its operands' width.
    machine::MeaningTerm<N> nzcv;   ///< Its flags, 4 bits, N highest.
};

/// Arm's AddWithCarry(@p lhs, @p rhs, @p carry): the sum and its NZCV, C the unsigned carry out, V the signed
/// overflow. A subtraction is lhs + ~rhs + 1, and sbc's carry in is C.
template <std::size_t N>
[[nodiscard]] constexpr ArithmeticTerms<N> addWithCarry(machine::MeaningTerm<N> lhs,
                                                        machine::MeaningTerm<N> rhs,
                                                        machine::MeaningTerm<N> carry)
{
    namespace meaning = machine::meaning;
    auto const width = lhs.width;
    auto const wide = static_cast<uint8_t>(width + 1U);
    auto const total =
        meaning::add(meaning::add(meaning::zeroExtend(lhs, wide), meaning::zeroExtend(rhs, wide)),
                     meaning::zeroExtend(carry, wide));
    auto const result = meaning::extract(total, static_cast<uint8_t>(width - 1U), 0);
    auto const top = static_cast<uint8_t>(width - 1U);
    auto const negative = detail::bitOf(result, top);
    auto const zero = meaning::equal(result, lhs.builder->constant(0, width));
    auto const carryOut = detail::bitOf(total, static_cast<uint8_t>(width));
    auto const lhsSign = detail::bitOf(lhs, top);
    auto const overflow =
        meaning::bitAnd(meaning::equal(lhsSign, detail::bitOf(rhs, top)), meaning::bitXor(lhsSign, negative));
    return { .result = result,
             .nzcv = meaning::concat(meaning::concat(negative, zero), meaning::concat(carryOut, overflow)) };
}

/// The NZCV of a logical result (ands, tst): N its sign, Z whether it is 0, C and V clear.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> logicalFlags(machine::MeaningTerm<N> result)
{
    namespace meaning = machine::meaning;
    auto const top = static_cast<uint8_t>(result.width - 1U);
    return meaning::concat(meaning::concat(detail::bitOf(result, top),
                                           meaning::equal(result, result.builder->constant(0, result.width))),
                           result.builder->constant(0, 2));
}

/// The C flag of the 4-bit @p nzcv.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> carryOf(machine::MeaningTerm<N> nzcv)
{
    return detail::bitOf(nzcv, 1);
}

/// @p value shifted as a shifted-register form says: by @p amount, @p type lsl, lsr, asr or ror.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> shiftedOperand(machine::MeaningTerm<N> value,
                                                               machine::MeaningTerm<N> type,
                                                               machine::MeaningTerm<N> amount)
{
    namespace meaning = machine::meaning;
    auto const constant = [&](uint64_t bits) {
        return value.builder->constant(bits, value.width);
    };
    return meaning::ifThenElse(meaning::equal(type, constant(0)),
                               meaning::shl(value, amount),
                               meaning::ifThenElse(meaning::equal(type, constant(1)),
                                                   meaning::lshr(value, amount),
                                                   meaning::ifThenElse(meaning::equal(type, constant(2)),
                                                                       meaning::ashr(value, amount),
                                                                       meaning::rotr(value, amount))));
}

/// A bitfield move (ubfm, sbfm) of @p source by @p rotation (immr) and @p topBit (imms): where imms >= immr,
/// bits imms to immr moved to the bottom; else bits imms to 0 moved up to width - immr; the bits above the
/// field the field's sign for sbfm (@p shiftRight an Ashr), zero for ubfm (an Lshr).
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> bitfieldMove(machine::MeaningTerm<N> source,
                                                             machine::MeaningTerm<N> rotation,
                                                             machine::MeaningTerm<N> topBit,
                                                             machine::MeaningOp shiftRight)
{
    namespace meaning = machine::meaning;
    auto const width = source.width;
    auto const last = source.builder->constant(width - 1U, width);
    // The field's top bit moved to the top, then back down: its bits at the bottom, sign- or zero-extended.
    auto const up = meaning::sub(last, topBit);
    auto const raised = meaning::shl(source, up);
    auto const shiftDown = [&](machine::MeaningTerm<N> count) {
        return source.builder->append(
            { .op = shiftRight, .width = width, .lhs = raised.index, .rhs = count.index });
    };
    auto const extracted = shiftDown(meaning::add(up, rotation));
    auto const inserted =
        meaning::shl(shiftDown(up), meaning::sub(source.builder->constant(width, width), rotation));
    return meaning::ifThenElse(meaning::unsignedLess(topBit, rotation), inserted, extracted);
}

// The float instructions' building blocks (#538): a scalar form's source, the low bits of its V register; its
// result, which zeroes the rest; fcmp's NZCV of the kernels' predicates; fmov's immediate; the NaN rule.

/// The float in the low @p width bits of the V register at operand @p position: an S or D form's source.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> floatSourceOf(machine::MeaningBuilder<N>& build,
                                                              std::size_t position,
                                                              uint8_t width)
{
    return machine::meaning::extract(
        build.variable(operandVariableOf(position), 128), static_cast<uint8_t>(width - 1U), 0);
}

/// What an S or D form writes into its V register: @p value, every bit above it zero.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> scalarFloatResult(machine::MeaningTerm<N> value)
{
    return machine::meaning::zeroExtend(value, 128);
}

/// The terms @p terms of a float form whose NaN results may be any NaN, its result's float lanes @p laneBits
/// wide (NanRule::AnyNan): the CPU's NaN (quieted, its payload kept, or the default NaN) need not be the
/// canonical one the kernel computes.
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> anyNan(InstructionTerms<N> terms, uint8_t laneBits) noexcept
{
    Require(terms.result.has_value() && terms.result->width % laneBits == 0);
    terms.nanRule = machine::NanRule::AnyNan;
    terms.nanLaneBits = laneBits;
    terms.nanLanes = static_cast<uint8_t>(terms.result->width / laneBits);
    return terms;
}

/// The terms @p terms of a scalar float form whose NaN result may be any NaN, in its lowest float lane of
/// @p laneBits alone (NanRule::AnyNan): the lanes above it the form zeroes (an S or D form's upper bits), and
/// they are held bit for bit, a NaN there included.
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> anyNanInLowLane(InstructionTerms<N> terms,
                                                            uint8_t laneBits) noexcept
{
    terms = anyNan(terms, laneBits);
    terms.nanLanes = 1;
    return terms;
}

/// The NZCV fcmp sets of @p lhs and @p rhs: unordered 0011, equal 0110, less 1000, greater 0010; by the
/// kernels
/// @p less and @p equal, and an unordered pair (a NaN) on bits.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> floatCompareFlags(numerics::NumericKernel less,
                                                                  numerics::NumericKernel equal,
                                                                  machine::MeaningTerm<N> lhs,
                                                                  machine::MeaningTerm<N> rhs)
{
    namespace meaning = machine::meaning;
    auto const isLess = meaning::apply(less, lhs, rhs);
    auto const unordered = meaning::bitOr(meaning::isNan(lhs), meaning::isNan(rhs));
    return meaning::concat(meaning::concat(isLess, meaning::apply(equal, lhs, rhs)),
                           meaning::concat(meaning::bitNot(isLess), unordered));
}

/// The float of @p width bits fmov's 8-bit immediate @p imm8 names (the ARM ARM's VFPExpandImm): its sign
/// bit 7, its exponent NOT(b6), b6 repeated, b5:b4, its fraction b3:b0 then zeros.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> expandedFloatImmediate(machine::MeaningTerm<N> imm8,
                                                                       uint8_t width)
{
    namespace meaning = machine::meaning;
    auto const exponentBits = width == 32 ? uint8_t { 8 } : uint8_t { 11 };
    auto const fractionBits = static_cast<uint8_t>(width - exponentBits - 1U);
    auto const b6 = meaning::extract(imm8, 6, 6);
    auto const exponent =
        meaning::concat(meaning::concat(meaning::bitNot(b6),
                                        meaning::signExtend(b6, static_cast<uint8_t>(exponentBits - 3U))),
                        meaning::extract(imm8, 5, 4));
    auto const fraction = meaning::concat(meaning::extract(imm8, 3, 0),
                                          imm8.builder->constant(0, static_cast<uint8_t>(fractionBits - 4U)));
    return meaning::concat(meaning::concat(meaning::extract(imm8, 7, 7), exponent), fraction);
}

// The vector instructions' building blocks (#537).

/// sshl and ushl of one lane: @p value shifted by the signed low byte of @p count, left where it is positive,
/// right (copies of the sign in for @p extension Sign, zeros for Zero) by its magnitude where it is negative;
/// a shift of the lane's width or more gives 0 (a signed right one copies of the sign).
/// @return Its term, as wide as @p value.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> shiftedByLane(machine::MeaningTerm<N> value,
                                                              machine::MeaningTerm<N> count,
                                                              binary::Extension extension)
{
    namespace meaning = machine::meaning;
    auto const width = value.width;
    auto const amount = meaning::extract(count, 7, 0);
    auto const right = meaning::zeroExtend(meaning::negate(amount), width);
    auto const shiftedRight =
        extension == binary::Extension::Sign ? meaning::ashr(value, right) : meaning::lshr(value, right);
    return meaning::ifThenElse(meaning::extract(amount, 7, 7),
                               shiftedRight,
                               meaning::shl(value, meaning::zeroExtend(amount, width)));
}

/// A row's meaning, built at build time.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct BuiltInstructionMeaning
{
    machine::Meaning<N> meaning;                              ///< Its nodes.
    std::optional<uint16_t> result;                           ///< The node of its result, if any.
    std::optional<uint16_t> flags;                            ///< The node of its flags, if any.
    machine::NanRule nanRule = machine::NanRule::Exact;       ///< How its NaN results bind the CPU.
    uint8_t nanLaneBits = 0;                                  ///< Under AnyNan, its float lanes.
    uint8_t nanLanes = 0;                                     ///< Under AnyNan, how many of them it computes.
    machine::BuiltEffects effects {};                         ///< What it writes to memory, in order.
    machine::MemoryOrder order = machine::MemoryOrder::Plain; ///< The order its access gives.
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
             .flags = terms.flags.transform(indexOf),
             .nanRule = terms.nanRule,
             .nanLaneBits = terms.nanLaneBits,
             .nanLanes = terms.nanLanes,
             .effects = machine::builtEffectsOf(terms.effects),
             .order = terms.order };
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
#define ISOLINE_ARM64_MEANING(Name, Nodes, Build)       \
    { .mnemonic = Mnemonic::Name,                       \
      .nodes = detail::Name##Meaning.meaning.nodes,     \
      .result = detail::Name##Meaning.result,           \
      .flags = detail::Name##Meaning.flags,             \
      .nanRule = detail::Name##Meaning.nanRule,         \
      .nanLaneBits = detail::Name##Meaning.nanLaneBits, \
      .nanLanes = detail::Name##Meaning.nanLanes,       \
      .effects = detail::Name##Meaning.effects.view(),  \
      .order = detail::Name##Meaning.order },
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
