// SPDX-License-Identifier: Apache-2.0
#pragma once

// What x86-64's instructions compute, as meanings (machine/Meaning.hpp): Meanings.def's rows, keyed by their
// Mnemonic. A row's steps compose its instructions' meanings in order, which the verifier (#531) proves equal
// to its operation's meaning (intermediate/testing/OperationMeanings.hpp); the unit tests evaluate both on
// chosen values. An instruction's variables are its explicit operands' values by position, then the flags it
// reads.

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
#include <isoline/compiler/intermediate/TruncationBounds.hpp>
#include <isoline/compiler/machine/LaneMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/testing/FloatMeaning.hpp>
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
    Parity,   ///< PF: read by a condition; written by ucomiss and ucomisd (an unordered pair), #538.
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
    /// PF, where the instruction's meaning states it (ucomiss, ucomisd); none where it leaves it unstated.
    std::optional<machine::MeaningTerm<N>> parity = std::nullopt;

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
    /// How its NaN results bind the CPU (#538): Exact but for a float form whose NaN may be any NaN
    /// (anyNan()).
    machine::NanRule nanRule = machine::NanRule::Exact;
    uint8_t nanLaneBits = 0; ///< Under NanRule::AnyNan, its result's float lanes: 32 or 64.
    uint8_t nanLanes = 0; ///< Under NanRule::AnyNan, how many of those lanes, from the lowest, it computes.
    machine::EffectTerms<N> effects {}; ///< What it writes to memory, in order (#528's E7).
    machine::MemoryOrder order = machine::MemoryOrder::Plain; ///< The order its access gives.
};

/// The terms of an instruction that writes @p result to its register and sets @p flags of another value
/// (xadd's sum, cmpxchg's comparison).
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> writingAndSetting(machine::MeaningTerm<N> result,
                                                              FlagTerms<N> flags) noexcept
{
    return { .result = result, .flags = flags };
}

/// The terms of an instruction that writes @p effect to memory and nothing else (a store).
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> storing(machine::EffectTerm<N> effect)
{
    auto terms = InstructionTerms<N> { .result = std::nullopt, .flags = std::nullopt };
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

/// The terms @p terms, their access giving @p order: a lock prefix's or xchg's SequentiallyConsistent.
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> ordered(InstructionTerms<N> terms,
                                                    machine::MemoryOrder order) noexcept
{
    terms.order = order;
    return terms;
}

/// The terms of a fence (mfence): no result, no flags, no write, its order alone.
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> fencing(machine::MeaningBuilder<N>& /*build*/,
                                                    machine::MemoryOrder order) noexcept
{
    auto terms = InstructionTerms<N> { .result = std::nullopt, .flags = std::nullopt };
    terms.order = order;
    return terms;
}

/// @p value, @p bytes bytes wide, written into the 64-bit register @p reg as an x86-64 form of that width
/// writes it: a 32-bit form zero-extends, an 8- or 16-bit one keeps the register's bits above.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> writtenInto(machine::MeaningTerm<N> reg,
                                                            machine::MeaningTerm<N> value)
{
    namespace meaning = machine::meaning;
    if (value.width == 64)
        return value;
    if (value.width == 32)
        return meaning::zeroExtend(value, 64);
    return meaning::concat(meaning::extract(reg, 63, value.width), value);
}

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

// The float instructions' building blocks (#538): a scalar form's low float and the upper lanes it keeps
// (operand 0's in the legacy encoding, operand 1's under VEX), ucomis's flags, cmpps's predicates, the
// truncations' integer indefinite, a lane picked by an immediate, and the NaN rule.

/// The terms @p terms of a float form whose NaN results may be any NaN, its result's float lanes @p laneBits
/// wide (NanRule::AnyNan): the CPU's NaN (its first NaN operand quieted, or the default NaN, negative) need
/// not be the canonical one the kernel computes.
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
/// @p laneBits alone (NanRule::AnyNan): the lanes above it the form copies (a scalar form's upper lanes,
/// operand 0's or operand 1's), and they are held bit for bit, a NaN there included.
template <std::size_t N>
[[nodiscard]] constexpr InstructionTerms<N> anyNanInLowLane(InstructionTerms<N> terms,
                                                            uint8_t laneBits) noexcept
{
    terms = anyNan(terms, laneBits);
    terms.nanLanes = 1;
    return terms;
}

/// The float in the low @p width bits of the XMM register @p value.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> lowFloatOf(machine::MeaningTerm<N> value, uint8_t width)
{
    return machine::meaning::extract(value, static_cast<uint8_t>(width - 1U), 0);
}

/// What a scalar float form writes into its XMM destination: @p low in the low bits, the upper bits those of
/// @p upperFrom: operand 0's (the destination's own) in the legacy encoding, operand 1's (its first source)
/// under VEX. A scalar row reads only the low bits; the upper ones are stated so that they are checked too.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> withUpperOf(machine::MeaningTerm<N> upperFrom,
                                                            machine::MeaningTerm<N> low)
{
    return machine::meaning::concat(machine::meaning::extract(upperFrom, 127, low.width), low);
}

/// The flags ucomiss and ucomisd set of @p lhs and @p rhs: unordered ZF, PF and CF; less CF; equal ZF;
/// greater none; OF and SF clear. By the kernels @p less and @p equal, an unordered pair (a NaN) on bits.
template <std::size_t N>
[[nodiscard]] constexpr FlagTerms<N> unorderedCompareOf(numerics::NumericKernel less,
                                                        numerics::NumericKernel equal,
                                                        machine::MeaningTerm<N> lhs,
                                                        machine::MeaningTerm<N> rhs)
{
    namespace meaning = machine::meaning;
    auto const unordered = meaning::bitOr(meaning::isNan(lhs), meaning::isNan(rhs));
    auto const clear = lhs.builder->constant(0, 1);
    auto const carry = meaning::bitOr(meaning::apply(less, lhs, rhs), unordered);
    return { .result = carry,
             .carry = carry,
             .zero = meaning::bitOr(meaning::apply(equal, lhs, rhs), unordered),
             .sign = clear,
             .overflow = clear,
             .parity = unordered };
}

/// The scalar kernels of one float width a packed form applies lane by lane.
struct LaneKernels
{
    numerics::NumericKernel equal;          ///< eq.
    numerics::NumericKernel less;           ///< lt.
    numerics::NumericKernel lessOrEqual;    ///< le.
    numerics::NumericKernel greater;        ///< gt.
    numerics::NumericKernel greaterOrEqual; ///< ge.
};

/// The kernels of f32 lanes.
inline constexpr auto SingleLaneKernels = LaneKernels { .equal = numerics::NumericKernel::F32Eq,
                                                        .less = numerics::NumericKernel::F32Lt,
                                                        .lessOrEqual = numerics::NumericKernel::F32Le,
                                                        .greater = numerics::NumericKernel::F32Gt,
                                                        .greaterOrEqual = numerics::NumericKernel::F32Ge };

/// The kernels of f64 lanes.
inline constexpr auto DoubleLaneKernels = LaneKernels { .equal = numerics::NumericKernel::F64Eq,
                                                        .less = numerics::NumericKernel::F64Lt,
                                                        .lessOrEqual = numerics::NumericKernel::F64Le,
                                                        .greater = numerics::NumericKernel::F64Gt,
                                                        .greaterOrEqual = numerics::NumericKernel::F64Ge };

/// The kernels of lanes of @p laneBits.
[[nodiscard]] constexpr LaneKernels const& laneKernelsOf(uint8_t laneBits)
{
    Require(laneBits == 32 || laneBits == 64);
    return laneBits == 32 ? SingleLaneKernels : DoubleLaneKernels;
}

/// minss, minps and their kin: per lane of @p laneBits, @p lhs where it is below (@p greater: above) @p rhs,
/// else @p rhs, the second operand's bits: where either is a NaN or both are zeros. Exact.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> pickedExtremumOf(numerics::NumericKernel comparison,
                                                                 uint8_t laneBits,
                                                                 machine::MeaningTerm<N> lhs,
                                                                 machine::MeaningTerm<N> rhs)
{
    namespace meaning = machine::meaning;
    return meaning::perLane(lhs.width, laneBits, [&](unsigned index) {
        auto const first = meaning::lane(lhs, index, laneBits);
        auto const second = meaning::lane(rhs, index, laneBits);
        return meaning::ifThenElse(meaning::apply(comparison, first, second), first, second);
    });
}

/// cmpps's and cmppd's predicate @p predicate of @p lhs and @p rhs (its immediate's low four bits, Intel's
/// order: eq, lt, le, unord, neq, nlt, nle, ord, eq_uq, nge, ngt, false, neq_oq, ge, gt, true; bit 4, VEX's,
/// changes only which compare signals on a quiet NaN, which a meaning does not state), per lane of
/// @p laneBits: all ones where it holds. Exact.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> comparedLanesOf(machine::MeaningTerm<N> predicate,
                                                                uint8_t laneBits,
                                                                machine::MeaningTerm<N> lhs,
                                                                machine::MeaningTerm<N> rhs)
{
    namespace meaning = machine::meaning;
    auto const& kernels = laneKernelsOf(laneBits);
    auto const code = meaning::extract(predicate, 3, 0);
    return meaning::perLane(lhs.width, laneBits, [&](unsigned index) {
        auto const first = meaning::lane(lhs, index, laneBits);
        auto const second = meaning::lane(rhs, index, laneBits);
        auto const unordered = meaning::bitOr(meaning::isNan(first), meaning::isNan(second));
        auto const less = meaning::apply(kernels.less, first, second);
        auto const lessOrEqual = meaning::apply(kernels.lessOrEqual, first, second);
        auto const equal = meaning::apply(kernels.equal, first, second);
        auto const greater = meaning::apply(kernels.greater, first, second);
        auto const greaterOrEqual = meaning::apply(kernels.greaterOrEqual, first, second);
        auto const never = lhs.builder->constant(0, 1);
        auto const predicates = std::array {
            equal,
            less,
            lessOrEqual,
            unordered,
            meaning::bitNot(equal),
            meaning::bitNot(less),
            meaning::bitNot(lessOrEqual),
            meaning::bitNot(unordered),
            meaning::bitOr(equal, unordered),
            meaning::bitNot(greaterOrEqual),
            meaning::bitNot(greater),
            never,
            meaning::bitAnd(meaning::bitNot(equal), meaning::bitNot(unordered)),
            greaterOrEqual,
            greater,
            meaning::bitNot(never),
        };
        auto holds = predicates[15];
        for (auto const value: std::views::iota(0U, 15U) | std::views::reverse)
            holds = meaning::ifThenElse(
                meaning::equal(code, lhs.builder->constant(value, 4)), predicates[value], holds);
        return meaning::signExtend(holds, laneBits);
    });
}

/// roundss's, roundps's and their kin's result of @p value by the mode in the low two bits of @p mode
/// (RoundingMode: 0 nearest, 1 floor, 2 ceil, 3 trunc), or where its bit 2 is set by MXCSR.RC's mode, which
/// Isoline pins to round-to-nearest-even (runtime/FloatControlX86_64.cpp); bit 3 suppresses the precision
/// exception, which a meaning does not state: the kernel of each mode.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> roundedBy(
    machine::MeaningTerm<N> mode,
    std::array<numerics::NumericKernel, 4> const& kernels,
    machine::MeaningTerm<N> value)
{
    namespace meaning = machine::meaning;
    auto const selector = meaning::extract(mode, 1, 0);
    auto const nearest = meaning::apply(kernels[0], value);
    auto rounded = meaning::apply(kernels[3], value);
    for (auto const index: std::views::iota(1U, 3U) | std::views::reverse)
        rounded = meaning::ifThenElse(meaning::equal(selector, value.builder->constant(index, 2)),
                                      meaning::apply(kernels[index], value),
                                      rounded);
    rounded = meaning::ifThenElse(meaning::equal(selector, value.builder->constant(0, 2)), nearest, rounded);
    return meaning::ifThenElse(meaning::extract(mode, 2, 2), nearest, rounded);
}

/// cvttss2si's, cvttps2dq's and their kin's result of the float @p value: its saturating truncation
/// @p kernel where it lies inside the open interval @p bounds (TruncationBoundTable's, of the truncation of
/// that sign and width), else the integer indefinite @p indefinite (the least signed value, or all ones for
/// an unsigned AVX-512 form), a NaN included. Exact.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> truncatedOrIndefinite(
    numerics::NumericKernel kernel,
    intermediate::TruncationBoundRow const& bounds,
    uint64_t indefinite,
    machine::MeaningTerm<N> value)
{
    namespace meaning = machine::meaning;
    auto const truncated = meaning::apply(kernel, value);
    return meaning::ifThenElse(meaning::isInsideOpenInterval(value, bounds.lower, bounds.upper),
                               truncated,
                               value.builder->constant(indefinite, truncated.width));
}

/// The bounds of the trapping truncation @p operation (TruncationBoundTable).
[[nodiscard]] constexpr intermediate::TruncationBoundRow boundsOf(intermediate::Operation operation)
{
    auto const bounds = intermediate::truncationBoundsOf(operation);
    Require(bounds.has_value());
    return *bounds;
}

/// How many flags an instruction's meaning may state: CF, ZF, SF, OF and PF, by Flag.
inline constexpr auto StatedFlags = std::size_t { 5 };

/// The meaning of one instruction form.
struct InstructionMeaning
{
    Mnemonic mnemonic = Mnemonic::Ud2;           ///< The form.
    std::span<machine::MeaningNode const> nodes; ///< Its meaning's nodes.
    std::optional<uint16_t> result;              ///< The node of what it writes to its first operand.
    /// The nodes of the flags it sets, by Flag, CF to OF, then PF (ucomiss's and ucomisd's alone).
    std::array<std::optional<uint16_t>, StatedFlags> flags {};
    /// How its NaN results bind the CPU (#538): AnyNan where a float form's NaN may be any NaN.
    machine::NanRule nanRule = machine::NanRule::Exact;
    uint8_t nanLaneBits = 0; ///< Under NanRule::AnyNan, its result's float lanes: 32 or 64.
    /// Under NanRule::AnyNan, how many of those lanes, from the lowest, it computes: a scalar form's one. The
    /// lanes above them it copies, and they are held bit for bit.
    uint8_t nanLanes = 0;
    std::span<machine::MemoryEffect const> effects {}; ///< What it writes to memory, in order (#528's E7).
    machine::MemoryOrder order = machine::MemoryOrder::Plain; ///< The order its access gives.
};

/// A row's meaning, built at build time.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct BuiltInstructionMeaning
{
    machine::Meaning<N> meaning;                               ///< Its nodes.
    std::optional<uint16_t> result;                            ///< The node of its result, if it writes one.
    std::array<std::optional<uint16_t>, StatedFlags> flags {}; ///< The nodes of its flags, if it sets them.
    machine::NanRule nanRule = machine::NanRule::Exact;        ///< How its NaN results bind the CPU.
    uint8_t nanLaneBits = 0;                                   ///< Under AnyNan, its float lanes.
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
    Require(terms.result.has_value() || terms.flags.has_value() || terms.effects.count > 0
            || terms.order != machine::MemoryOrder::Plain);
    // The root: its result, else its CF, else its first write's value, else (a fence) a 1-bit 0.
    auto const root = [&] {
        if (terms.result.has_value())
            return *terms.result;
        if (terms.flags.has_value())
            return terms.flags->carry;
        if (terms.effects.count > 0)
            return terms.effects.terms[0].value;
        return builder.constant(0, 1);
    }();
    auto built = BuiltInstructionMeaning<N> {
        .meaning = builder.finish(root),
        .result = terms.result.transform([](auto const& term) { return term.index; }),
        .nanRule = terms.nanRule,
        .nanLaneBits = terms.nanLaneBits,
        .nanLanes = terms.nanLanes,
        .effects = machine::builtEffectsOf(terms.effects),
        .order = terms.order,
    };
    // Each flag engaged or empty once, never reset: resetting an engaged std::optional ends its value's
    // lifetime, and Clang 19.1 (the modules lane's floor) refuses to copy one so left in a constant
    // expression (libstdc++'s _M_value "not initialized"), as each row's constant does.
    if (terms.flags.has_value())
    {
        auto const stated = [&](std::size_t flag, std::optional<uint16_t> node) {
            return (terms.undefinedFlags & (1U << flag)) != 0 ? std::optional<uint16_t> {} : node;
        };
        built.flags = { stated(0, terms.flags->carry.index),
                        stated(1, terms.flags->zero.index),
                        stated(2, terms.flags->sign.index),
                        stated(3, terms.flags->overflow.index),
                        stated(4,
                               terms.flags->parity.transform([](auto const& term) { return term.index; })) };
    }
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
#define ISOLINE_X86_64_MEANING(Name, Nodes, Build)                 \
    { .mnemonic = Mnemonic::Name,                                  \
      .nodes = detail::Name##InstructionMeaning.meaning.nodes,     \
      .result = detail::Name##InstructionMeaning.result,           \
      .flags = detail::Name##InstructionMeaning.flags,             \
      .nanRule = detail::Name##InstructionMeaning.nanRule,         \
      .nanLaneBits = detail::Name##InstructionMeaning.nanLaneBits, \
      .nanLanes = detail::Name##InstructionMeaning.nanLanes,       \
      .effects = detail::Name##InstructionMeaning.effects.view(),  \
      .order = detail::Name##InstructionMeaning.order },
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

// An EVEX instance's write mask and broadcast (#537): what a form computes is its row's meaning; a masked
// instance (k1, merging) keeps its destination's lanes where the mask's bit is clear, and a broadcast memory
// operand reads one element into every lane. Neither is a row of Meanings.def: both are the instance's, so a
// composition applies them after (mask) or before (broadcast) the form's meaning, by these meanings.

/// The variables of a write mask's meaning (evexMergeMeaningOf()), in order: what the form computed (128
/// bits), what its destination held before (128 bits), and the mask (a k register's value, 64 bits).
enum class MaskVariable : uint8_t
{
    Computed,
    Held,
    Mask,
};

/// @p computed where @p mask's bit of a lane is set, @p held's lane where it is clear, lane by lane of
/// @p elementBits: EVEX's merging write mask.
/// @param computed What the form computed.
/// @param held What its destination held before.
/// @param mask The mask, a k register's value: bit i selects lane i.
/// @param elementBits The width of the lanes the form's mask selects (evexElementBitsOf()).
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> maskedLanes(machine::MeaningTerm<N> computed,
                                                            machine::MeaningTerm<N> held,
                                                            machine::MeaningTerm<N> mask,
                                                            uint8_t elementBits)
{
    Require(computed.width == held.width && mask.width >= computed.width / elementBits);
    return machine::meaning::perLane(computed.width, elementBits, [&](unsigned index) {
        auto const bit = static_cast<uint8_t>(index);
        return machine::meaning::ifThenElse(machine::meaning::extract(mask, bit, bit),
                                            machine::meaning::lane(computed, index, elementBits),
                                            machine::meaning::lane(held, index, elementBits));
    });
}

/// @p element in every lane of a @p width-bit vector: an EVEX broadcast memory operand's value.
template <std::size_t N>
[[nodiscard]] constexpr machine::MeaningTerm<N> broadcastOf(machine::MeaningTerm<N> element, uint8_t width)
{
    return machine::meaning::perLane(width, element.width, [&](unsigned) { return element; });
}

/// A meaning of the instance of a form, not of a row: its nodes and the node it computes.
struct InstanceMeaning
{
    std::span<machine::MeaningNode const> nodes; ///< Its nodes.
    uint16_t root = 0;                           ///< The node it computes.
};

namespace detail
{
    /// The merging write mask's meaning of lanes of @p ElementBits, over MaskVariable.
    template <uint8_t ElementBits>
    inline constexpr auto MergeMaskMeaning = [] {
        auto build = machine::MeaningBuilder<96> {};
        auto const computed = build.variable(std::to_underlying(MaskVariable::Computed), 128);
        auto const held = build.variable(std::to_underlying(MaskVariable::Held), 128);
        auto const mask = build.variable(std::to_underlying(MaskVariable::Mask), 64);
        return build.finish(maskedLanes(computed, held, mask, ElementBits));
    }();

    /// The broadcast of an element of @p ElementBits, variable 0, to 128 bits.
    template <uint8_t ElementBits>
    inline constexpr auto BroadcastMeaning = [] {
        auto build = machine::MeaningBuilder<8> {};
        return build.finish(broadcastOf(build.variable(0, ElementBits), 128));
    }();

    /// @return @p meaning's nodes and root.
    template <std::size_t N>
    [[nodiscard]] constexpr InstanceMeaning instanceMeaningOf(machine::Meaning<N> const& meaning) noexcept
    {
        return { .nodes = meaning.nodes, .root = meaning.root };
    }
} // namespace detail

/// The meaning of a merging write mask over lanes of @p elementBits, its variables MaskVariable's: what a
/// masked instance of a form writes (a sequence's masked() step), the form's own meaning its Computed.
/// @param elementBits The form's evexElementBitsOf(): 8, 16, 32 or 64.
[[nodiscard]] constexpr InstanceMeaning evexMergeMeaningOf(uint8_t elementBits)
{
    switch (elementBits)
    {
        case 8: return detail::instanceMeaningOf(detail::MergeMaskMeaning<8>);
        case 16: return detail::instanceMeaningOf(detail::MergeMaskMeaning<16>);
        case 32: return detail::instanceMeaningOf(detail::MergeMaskMeaning<32>);
        default: Require(elementBits == 64); return detail::instanceMeaningOf(detail::MergeMaskMeaning<64>);
    }
}

/// The meaning of an EVEX broadcast of @p broadcast's element, variable 0, to the 128 bits the form's memory
/// operand reads.
/// @param broadcast A row's EVEX broadcast: Bits32 or Bits64.
[[nodiscard]] constexpr InstanceMeaning evexBroadcastMeaningOf(EvexBroadcast broadcast)
{
    Require(broadcast != EvexBroadcast::None);
    return broadcast == EvexBroadcast::Bits64 ? detail::instanceMeaningOf(detail::BroadcastMeaning<64>)
                                              : detail::instanceMeaningOf(detail::BroadcastMeaning<32>);
}

} // namespace isoline::compiler::x86_64
