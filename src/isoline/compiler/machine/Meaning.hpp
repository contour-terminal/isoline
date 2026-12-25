// SPDX-License-Identifier: Apache-2.0
#pragma once

// What a lowering computes, as data (#528): an expression over bit vectors, stored as a small DAG of nodes in
// a table, so that an IR operation, a target instruction and a row of steps can each state what it computes
// and a solver (#531) can prove two of them equal. Two readers walk the same nodes: evaluate() below, a
// constexpr evaluator over values of at most 128 bits that the unit tests spot-check rows with, and the
// SMT-LIB printer of machine/testing/SmtLib.hpp, which tools and tests link and the library never does.
//
// The semantics are SMT-LIB's fixed-size bit vectors (QF_ABV): arithmetic wraps at the node's width, a shift
// by the width or more gives 0 (or every bit the sign's, for Ashr) and masks nothing, a comparison gives a
// 1-bit vector, and memory is uninterpreted: a Load reads bytes, little-endian, of a memory the evaluator is
// handed. What an operation masks (WebAssembly's shift counts) its meaning masks with an And of its own.

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>

namespace isoline::compiler::machine
{

/// The operation of one node of a meaning.
enum class MeaningOp : uint8_t
{
    Variable,   ///< A value the meaning is over: `literal` names it, an index into the evaluator's variables.
    Constant,   ///< `literal`, zero-extended to the node's width.
    Add,        ///< lhs + rhs, modulo 2^width.
    Sub,        ///< lhs - rhs, modulo 2^width.
    Mul,        ///< lhs * rhs, modulo 2^width.
    And,        ///< Bitwise and.
    Or,         ///< Bitwise or.
    Xor,        ///< Bitwise exclusive or.
    Not,        ///< Bitwise complement of lhs.
    Shl,        ///< lhs shifted left by rhs; 0 when rhs is the width or more.
    Lshr,       ///< lhs shifted right by rhs, zeros in; 0 when rhs is the width or more.
    Ashr,       ///< lhs shifted right by rhs, copies of the sign in.
    Rotl,       ///< lhs rotated left by rhs modulo the width.
    Rotr,       ///< lhs rotated right by rhs modulo the width.
    Extract,    ///< Bits hi to lo of lhs; `literal` is hi << 8 | lo.
    ZeroExtend, ///< lhs, zero-extended to the node's width.
    SignExtend, ///< lhs, sign-extended to the node's width.
    Concat,     ///< lhs above rhs: the node's width is the sum of theirs.
    Equal,      ///< 1 when lhs equals rhs, else 0: a 1-bit vector.
    UnsignedLess, ///< 1 when lhs < rhs as unsigned integers, else 0.
    SignedLess,   ///< 1 when lhs < rhs in two's complement, else 0.
    IfThenElse,   ///< rhs when the 1-bit lhs is 1, else third.
    Load,         ///< `literal` bytes of memory at the address lhs, little-endian.
};

/// One node of a meaning: an operation, its width and its operands, as indices of other nodes of its table.
struct MeaningNode
{
    MeaningOp op = MeaningOp::Constant; ///< What the node computes.
    uint8_t width = 0;                  ///< Its width in bits: 1 to 128.
    uint16_t lhs = 0;                   ///< The first operand's node.
    uint16_t rhs = 0;                   ///< The second operand's node.
    uint16_t third = 0;                 ///< The third operand's node (IfThenElse's else).
    uint64_t literal =
        0; ///< A Constant's value, a Variable's index, an Extract's hi << 8 | lo, a Load's bytes.
};

/// A value of a meaning: at most 128 bits, the bits above its width zero.
struct BitVector
{
    uint64_t low = 0;  ///< Bits 0 to 63.
    uint64_t high = 0; ///< Bits 64 to 127.
    uint8_t width = 0; ///< Its width in bits.

    [[nodiscard]] constexpr bool operator==(BitVector const&) const noexcept = default;
};

/// The widest value a meaning computes: a v128.
inline constexpr auto MaxMeaningWidth = uint8_t { 128 };

/// A meaning built at build time: its nodes, children before parents, and the node it computes.
/// @tparam N The number of nodes it may hold.
template <std::size_t N>
struct Meaning
{
    std::array<MeaningNode, N> nodes {}; ///< Its nodes; those past the ones built are unused.
    uint16_t root = 0;                   ///< The node it computes.
};

template <std::size_t N>
class MeaningBuilder;

/// A node under construction: the builder it belongs to, its index and its width.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct MeaningTerm
{
    MeaningBuilder<N>* builder = nullptr; ///< The builder that holds it.
    uint16_t index = 0;                   ///< Its node's index.
    uint8_t width = 0;                    ///< Its width in bits.
};

/// Builds a Meaning node by node, at build time: the leaves here, the operations through the functions of
/// namespace meaning. A width that does not fit its operation fails a precondition, which at build time is
/// not a constant expression, so that a malformed meaning does not compile.
/// @tparam N The number of nodes the meaning may hold.
template <std::size_t N>
class MeaningBuilder
{
  public:
    /// A value the meaning is over.
    /// @param index The evaluator's variable it reads.
    /// @param width Its width in bits.
    /// @return Its node.
    [[nodiscard]] constexpr MeaningTerm<N> variable(uint16_t index, uint8_t width)
    {
        return append({ .op = MeaningOp::Variable, .width = width, .literal = index });
    }

    /// A constant.
    /// @param value Its bits, zero-extended to @p width; none above it.
    /// @param width Its width in bits.
    /// @return Its node.
    [[nodiscard]] constexpr MeaningTerm<N> constant(uint64_t value, uint8_t width)
    {
        Require(width >= 64 || value >> width == 0);
        return append({ .op = MeaningOp::Constant, .width = width, .literal = value });
    }

    /// Appends @p node, whose operands are nodes already built.
    /// @param node The node, its width checked by the caller against its operands.
    /// @return Its term.
    [[nodiscard]] constexpr MeaningTerm<N> append(MeaningNode node)
    {
        Require(_count < N);
        Require(node.width >= 1 && node.width <= MaxMeaningWidth);
        auto const index = _count;
        _nodes[index] = node;
        ++_count;
        return MeaningTerm<N> { .builder = this, .index = static_cast<uint16_t>(index), .width = node.width };
    }

    /// The meaning that computes @p root.
    /// @param root A term of this builder.
    /// @return The nodes built so far, and @p root.
    [[nodiscard]] constexpr Meaning<N> finish(MeaningTerm<N> root) const
    {
        Require(root.builder == this);
        return Meaning<N> { .nodes = _nodes, .root = root.index };
    }

  private:
    std::array<MeaningNode, N> _nodes {};
    std::size_t _count = 0;
};

/// The operations of a meaning, over the terms of one MeaningBuilder.
namespace meaning
{
    namespace detail
    {
        template <std::size_t N>
        [[nodiscard]] constexpr MeaningTerm<N> binary(MeaningOp op, MeaningTerm<N> lhs, MeaningTerm<N> rhs)
        {
            Require(lhs.builder == rhs.builder && lhs.width == rhs.width);
            return lhs.builder->append({ .op = op, .width = lhs.width, .lhs = lhs.index, .rhs = rhs.index });
        }

        template <std::size_t N>
        [[nodiscard]] constexpr MeaningTerm<N> comparison(MeaningOp op,
                                                          MeaningTerm<N> lhs,
                                                          MeaningTerm<N> rhs)
        {
            Require(lhs.builder == rhs.builder && lhs.width == rhs.width);
            return lhs.builder->append({ .op = op, .width = 1, .lhs = lhs.index, .rhs = rhs.index });
        }

        template <std::size_t N>
        [[nodiscard]] constexpr MeaningTerm<N> extension(MeaningOp op, MeaningTerm<N> value, uint8_t width)
        {
            Require(width >= value.width);
            return value.builder->append({ .op = op, .width = width, .lhs = value.index });
        }
    } // namespace detail

    /// @return @p lhs + @p rhs, modulo 2^width.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> add(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
    {
        return detail::binary(MeaningOp::Add, lhs, rhs);
    }

    /// @return @p lhs - @p rhs, modulo 2^width.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> sub(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
    {
        return detail::binary(MeaningOp::Sub, lhs, rhs);
    }

    /// @return @p lhs * @p rhs, modulo 2^width.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> mul(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
    {
        return detail::binary(MeaningOp::Mul, lhs, rhs);
    }

    /// @return The bitwise and of @p lhs and @p rhs.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> bitAnd(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
    {
        return detail::binary(MeaningOp::And, lhs, rhs);
    }

    /// @return The bitwise or of @p lhs and @p rhs.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> bitOr(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
    {
        return detail::binary(MeaningOp::Or, lhs, rhs);
    }

    /// @return The bitwise exclusive or of @p lhs and @p rhs.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> bitXor(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
    {
        return detail::binary(MeaningOp::Xor, lhs, rhs);
    }

    /// @return The bitwise complement of @p value.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> bitNot(MeaningTerm<N> value)
    {
        return value.builder->append({ .op = MeaningOp::Not, .width = value.width, .lhs = value.index });
    }

    /// @return @p value shifted left by @p count; 0 when @p count is the width or more.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> shl(MeaningTerm<N> value, MeaningTerm<N> count)
    {
        return detail::binary(MeaningOp::Shl, value, count);
    }

    /// @return @p value shifted right by @p count, zeros in; 0 when @p count is the width or more.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> lshr(MeaningTerm<N> value, MeaningTerm<N> count)
    {
        return detail::binary(MeaningOp::Lshr, value, count);
    }

    /// @return @p value shifted right by @p count, copies of its sign in.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> ashr(MeaningTerm<N> value, MeaningTerm<N> count)
    {
        return detail::binary(MeaningOp::Ashr, value, count);
    }

    /// @return @p value rotated left by @p count modulo the width.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> rotl(MeaningTerm<N> value, MeaningTerm<N> count)
    {
        return detail::binary(MeaningOp::Rotl, value, count);
    }

    /// @return @p value rotated right by @p count modulo the width.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> rotr(MeaningTerm<N> value, MeaningTerm<N> count)
    {
        return detail::binary(MeaningOp::Rotr, value, count);
    }

    /// @return Bits @p hi down to @p lo of @p value.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> extract(MeaningTerm<N> value, uint8_t hi, uint8_t lo)
    {
        Require(lo <= hi && hi < value.width);
        return value.builder->append({ .op = MeaningOp::Extract,
                                       .width = static_cast<uint8_t>(hi - lo + 1),
                                       .lhs = value.index,
                                       .literal = (uint64_t { hi } << 8U) | lo });
    }

    /// @return @p value, zero-extended to @p width.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> zeroExtend(MeaningTerm<N> value, uint8_t width)
    {
        return detail::extension(MeaningOp::ZeroExtend, value, width);
    }

    /// @return @p value, sign-extended to @p width.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> signExtend(MeaningTerm<N> value, uint8_t width)
    {
        return detail::extension(MeaningOp::SignExtend, value, width);
    }

    /// @return @p high above @p low.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> concat(MeaningTerm<N> high, MeaningTerm<N> low)
    {
        Require(high.builder == low.builder && high.width + low.width <= MaxMeaningWidth);
        return high.builder->append({ .op = MeaningOp::Concat,
                                      .width = static_cast<uint8_t>(high.width + low.width),
                                      .lhs = high.index,
                                      .rhs = low.index });
    }

    /// @return 1 when @p lhs equals @p rhs, else 0.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> equal(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
    {
        return detail::comparison(MeaningOp::Equal, lhs, rhs);
    }

    /// @return 1 when @p lhs < @p rhs as unsigned integers, else 0.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> unsignedLess(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
    {
        return detail::comparison(MeaningOp::UnsignedLess, lhs, rhs);
    }

    /// @return 1 when @p lhs < @p rhs in two's complement, else 0.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> signedLess(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
    {
        return detail::comparison(MeaningOp::SignedLess, lhs, rhs);
    }

    /// @return @p then when the 1-bit @p condition is 1, else @p otherwise.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> ifThenElse(MeaningTerm<N> condition,
                                                      MeaningTerm<N> then,
                                                      MeaningTerm<N> otherwise)
    {
        Require(condition.width == 1 && condition.builder == then.builder && then.builder == otherwise.builder
                && then.width == otherwise.width);
        return then.builder->append({ .op = MeaningOp::IfThenElse,
                                      .width = then.width,
                                      .lhs = condition.index,
                                      .rhs = then.index,
                                      .third = otherwise.index });
    }

    /// @return The @p bytes bytes of memory at @p address, little-endian.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> load(MeaningTerm<N> address, uint8_t bytes)
    {
        Require(bytes >= 1 && bytes <= MaxMeaningWidth / 8);
        return address.builder->append({ .op = MeaningOp::Load,
                                         .width = static_cast<uint8_t>(bytes * 8),
                                         .lhs = address.index,
                                         .literal = bytes });
    }
} // namespace meaning

namespace detail
{
    /// @return @p value with every bit at or above @p width cleared.
    [[nodiscard]] constexpr BitVector truncated(uint64_t low, uint64_t high, uint8_t width) noexcept
    {
        if (width < 64)
            return { .low = low & ((uint64_t { 1 } << width) - 1), .high = 0, .width = width };
        if (width == 64)
            return { .low = low, .high = 0, .width = width };
        if (width < 128)
            return { .low = low, .high = high & ((uint64_t { 1 } << (width - 64U)) - 1), .width = width };
        return { .low = low, .high = high, .width = width };
    }

    /// @return Every bit below @p width set.
    [[nodiscard]] constexpr BitVector allOnes(uint8_t width) noexcept
    {
        return truncated(~uint64_t { 0 }, ~uint64_t { 0 }, width);
    }

    /// @return @p value shifted left by @p count, at @p value's width; 0 for a count of 128 or more.
    [[nodiscard]] constexpr BitVector shiftedLeft(BitVector value, unsigned count) noexcept
    {
        if (count == 0)
            return value;
        if (count >= MaxMeaningWidth)
            return truncated(0, 0, value.width);
        if (count >= 64)
            return truncated(0, value.low << (count - 64U), value.width);
        return truncated(
            value.low << count, (value.high << count) | (value.low >> (64U - count)), value.width);
    }

    /// @return @p value shifted right by @p count, zeros in; 0 for a count of 128 or more.
    [[nodiscard]] constexpr BitVector shiftedRight(BitVector value, unsigned count) noexcept
    {
        if (count == 0)
            return value;
        if (count >= MaxMeaningWidth)
            return truncated(0, 0, value.width);
        if (count >= 64)
            return truncated(value.high >> (count - 64U), 0, value.width);
        return truncated(
            (value.low >> count) | (value.high << (64U - count)), value.high >> count, value.width);
    }

    /// @return The bitwise or of @p lhs and @p rhs, at @p lhs's width.
    [[nodiscard]] constexpr BitVector ored(BitVector lhs, BitVector rhs) noexcept
    {
        return truncated(lhs.low | rhs.low, lhs.high | rhs.high, lhs.width);
    }

    /// @return Whether the top bit of @p value, its sign, is set.
    [[nodiscard]] constexpr bool isNegative(BitVector value) noexcept
    {
        return value.width > 64 ? ((value.high >> (value.width - 65U)) & 1U) != 0
                                : ((value.low >> (value.width - 1U)) & 1U) != 0;
    }

    /// @return Whether @p lhs < @p rhs as unsigned integers.
    [[nodiscard]] constexpr bool isUnsignedLess(BitVector lhs, BitVector rhs) noexcept
    {
        return lhs.high < rhs.high || (lhs.high == rhs.high && lhs.low < rhs.low);
    }

    /// @return The 128-bit product of @p lhs and @p rhs.
    [[nodiscard]] constexpr BitVector productOf(uint64_t lhs, uint64_t rhs) noexcept
    {
        constexpr auto LowHalf = uint64_t { 0xFFFF'FFFF };
        auto const lowLow = (lhs & LowHalf) * (rhs & LowHalf);
        auto const lowHigh = (lhs & LowHalf) * (rhs >> 32U);
        auto const highLow = (lhs >> 32U) * (rhs & LowHalf);
        auto const highHigh = (lhs >> 32U) * (rhs >> 32U);
        auto const middle = (lowLow >> 32U) + (lowHigh & LowHalf) + (highLow & LowHalf);
        return { .low = (middle << 32U) | (lowLow & LowHalf),
                 .high = highHigh + (lowHigh >> 32U) + (highLow >> 32U) + (middle >> 32U),
                 .width = MaxMeaningWidth };
    }

    /// @return The shift count @p count names at @p width: none (@p width itself) when it is the width or
    /// more.
    [[nodiscard]] constexpr unsigned shiftCountOf(BitVector count, uint8_t width) noexcept
    {
        return count.high != 0 || count.low >= width ? width : static_cast<unsigned>(count.low);
    }

    /// @return @p value rotated left by @p count, below its width.
    [[nodiscard]] constexpr BitVector rotatedLeft(BitVector value, unsigned count) noexcept
    {
        if (count == 0)
            return value;
        return ored(shiftedLeft(value, count), shiftedRight(value, value.width - count));
    }

    /// @return The rotate count @p count names at @p width: modulo the width.
    [[nodiscard]] constexpr unsigned rotateCountOf(BitVector count, uint8_t width) noexcept
    {
        // 2^64 modulo the width, so that a count of 65 bits or more reduces exactly.
        auto const highWeight = static_cast<unsigned>(((~uint64_t { 0 } % width) + 1) % width);
        auto const lowPart = static_cast<unsigned>(count.low % width);
        auto const highPart = static_cast<unsigned>(count.high % width);
        return (lowPart + (highPart * highWeight)) % width;
    }

    /// The evaluator's recursion over the nodes of one meaning.
    struct Evaluation
    {
        std::span<MeaningNode const> nodes;
        std::span<BitVector const> variables;
        std::span<uint8_t const> memory;

        [[nodiscard]] constexpr BitVector at(uint16_t index) const
        {
            Require(index < nodes.size());
            auto const& node = nodes[index];
            auto const width = node.width;
            switch (node.op)
            {
                case MeaningOp::Variable: {
                    Require(node.literal < variables.size());
                    auto const& value = variables[node.literal];
                    return truncated(value.low, value.high, width);
                }
                case MeaningOp::Constant: return truncated(node.literal, 0, width);
                case MeaningOp::Add: {
                    auto const lhs = at(node.lhs);
                    auto const rhs = at(node.rhs);
                    auto const low = lhs.low + rhs.low;
                    return truncated(low, lhs.high + rhs.high + (low < lhs.low ? 1U : 0U), width);
                }
                case MeaningOp::Sub: {
                    auto const lhs = at(node.lhs);
                    auto const rhs = at(node.rhs);
                    return truncated(
                        lhs.low - rhs.low, lhs.high - rhs.high - (lhs.low < rhs.low ? 1U : 0U), width);
                }
                case MeaningOp::Mul: {
                    auto const lhs = at(node.lhs);
                    auto const rhs = at(node.rhs);
                    auto const low = productOf(lhs.low, rhs.low);
                    return truncated(low.low, low.high + (lhs.low * rhs.high) + (lhs.high * rhs.low), width);
                }
                case MeaningOp::And: {
                    auto const lhs = at(node.lhs);
                    auto const rhs = at(node.rhs);
                    return truncated(lhs.low & rhs.low, lhs.high & rhs.high, width);
                }
                case MeaningOp::Or: return ored(at(node.lhs), at(node.rhs));
                case MeaningOp::Xor: {
                    auto const lhs = at(node.lhs);
                    auto const rhs = at(node.rhs);
                    return truncated(lhs.low ^ rhs.low, lhs.high ^ rhs.high, width);
                }
                case MeaningOp::Not: {
                    auto const value = at(node.lhs);
                    return truncated(~value.low, ~value.high, width);
                }
                case MeaningOp::Shl: {
                    auto const count = shiftCountOf(at(node.rhs), width);
                    return count == width ? truncated(0, 0, width) : shiftedLeft(at(node.lhs), count);
                }
                case MeaningOp::Lshr: {
                    auto const count = shiftCountOf(at(node.rhs), width);
                    return count == width ? truncated(0, 0, width) : shiftedRight(at(node.lhs), count);
                }
                case MeaningOp::Ashr: {
                    auto const value = at(node.lhs);
                    auto const count = shiftCountOf(at(node.rhs), width);
                    if (!isNegative(value))
                        return count == width ? truncated(0, 0, width) : shiftedRight(value, count);
                    if (count == width)
                        return allOnes(width);
                    auto const fill = shiftedLeft(allOnes(width), width - count);
                    return ored(shiftedRight(value, count), fill);
                }
                case MeaningOp::Rotl: return rotatedLeft(at(node.lhs), rotateCountOf(at(node.rhs), width));
                case MeaningOp::Rotr: {
                    auto const count = rotateCountOf(at(node.rhs), width);
                    return rotatedLeft(at(node.lhs), count == 0 ? 0 : width - count);
                }
                case MeaningOp::Extract: {
                    auto const value = at(node.lhs);
                    auto const shifted = shiftedRight(value, static_cast<unsigned>(node.literal & 0xFFU));
                    return truncated(shifted.low, shifted.high, width);
                }
                case MeaningOp::ZeroExtend: {
                    auto const value = at(node.lhs);
                    return truncated(value.low, value.high, width);
                }
                case MeaningOp::SignExtend: {
                    auto const value = at(node.lhs);
                    auto const widened = truncated(value.low, value.high, width);
                    if (!isNegative(value))
                        return widened;
                    auto const fill = shiftedLeft(allOnes(width), value.width);
                    return ored(widened, fill);
                }
                case MeaningOp::Concat: {
                    auto const high = at(node.lhs);
                    auto const low = at(node.rhs);
                    auto const widenedHigh = truncated(high.low, high.high, width);
                    return ored(shiftedLeft(widenedHigh, low.width), truncated(low.low, low.high, width));
                }
                case MeaningOp::Equal: {
                    auto const lhs = at(node.lhs);
                    auto const rhs = at(node.rhs);
                    return truncated(lhs.low == rhs.low && lhs.high == rhs.high ? 1U : 0U, 0, width);
                }
                case MeaningOp::UnsignedLess:
                    return truncated(isUnsignedLess(at(node.lhs), at(node.rhs)) ? 1U : 0U, 0, width);
                case MeaningOp::SignedLess: {
                    auto const lhs = at(node.lhs);
                    auto const rhs = at(node.rhs);
                    auto const lhsNegative = isNegative(lhs);
                    auto const less = lhsNegative != isNegative(rhs) ? lhsNegative : isUnsignedLess(lhs, rhs);
                    return truncated(less ? 1U : 0U, 0, width);
                }
                case MeaningOp::IfThenElse: return at(node.lhs).low != 0 ? at(node.rhs) : at(node.third);
                case MeaningOp::Load: {
                    auto const address = at(node.lhs);
                    auto const bytes = node.literal;
                    Require(address.high == 0 && address.low <= memory.size()
                            && bytes <= memory.size() - address.low);
                    auto value = BitVector { .width = width };
                    for (auto const byte: memory.subspan(address.low, bytes) | std::views::reverse)
                        value = ored(shiftedLeft(value, 8), BitVector { .low = byte, .width = width });
                    return value;
                }
            }
            Require(false);
            return {};
        }
    };
} // namespace detail

/// What a meaning computes on given values of its variables and memory.
/// @param nodes The meaning's nodes, children before parents.
/// @param root The node to compute.
/// @param variables The values of its variables, by index; a value wider than its Variable node is truncated.
/// @param memory The memory its Load nodes read, from address 0.
/// @return The value of @p root, at its width.
[[nodiscard]] constexpr BitVector evaluate(std::span<MeaningNode const> nodes,
                                           uint16_t root,
                                           std::span<BitVector const> variables,
                                           std::span<uint8_t const> memory)
{
    return detail::Evaluation { .nodes = nodes, .variables = variables, .memory = memory }.at(root);
}

/// What a meaning without a Load computes on given values of its variables.
/// @param nodes The meaning's nodes, children before parents.
/// @param root The node to compute.
/// @param variables The values of its variables, by index; a value wider than its Variable node is truncated.
/// @return The value of @p root, at its width.
[[nodiscard]] constexpr BitVector evaluate(std::span<MeaningNode const> nodes,
                                           uint16_t root,
                                           std::span<BitVector const> variables)
{
    return evaluate(nodes, root, variables, {});
}

} // namespace isoline::compiler::machine
