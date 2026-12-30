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
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/numerics/NumericKernels.hpp>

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
    UnsignedDiv,  ///< lhs / rhs as unsigned integers, rounded down; all ones where rhs is 0 (SMT-LIB's
                  ///< bvudiv).
    UnsignedRem,  ///< lhs modulo rhs as unsigned integers; lhs where rhs is 0 (bvurem).
    SignedDiv,    ///< lhs / rhs in two's complement, rounded toward zero, modulo 2^width (bvsdiv).
    SignedRem,    ///< The remainder of SignedDiv, signed as lhs; lhs where rhs is 0 (bvsrem).
    /// The numeric kernel `literal` names (a numerics::NumericKernel) applied to lhs, rhs and third, as many
    /// as it takes (1 to 3), uninterpreted (#528's E4): IEEE semantics stay out of the bit-vector theory, so
    /// a solver sees an uninterpreted function and evaluate() refuses it; evaluateWithKernels() (tests only)
    /// calls the kernel.
    Apply,
    /// The callee `literal & 0xff` names (a compiler::RuntimeStub) called on as many operands as
    /// `(literal >> 8) & 0xff` (1 to MaxCallOperands): lhs, rhs and third, then the nodes the literal's bits
    /// 16 up hold, CallOperandBits each (callOperandsOf()); uninterpreted (#541's E19): the result of an
    /// operation whose effect is a call or a runtime transition, whose contract
    /// (intermediate::OperationContract) states what else it does. Neither evaluate() nor
    /// evaluateWithKernels() interprets it; a solver sees an uninterpreted function of the callee.
    Call,
};

/// One node of a meaning: an operation, its width and its operands, as indices of other nodes of its table.
struct MeaningNode
{
    MeaningOp op = MeaningOp::Constant; ///< What the node computes.
    uint8_t width = 0;                  ///< Its width in bits: 1 to 128.
    uint16_t lhs = 0;                   ///< The first operand's node.
    uint16_t rhs = 0;                   ///< The second operand's node.
    uint16_t third = 0;                 ///< The third operand's node (IfThenElse's else).
    /// A Constant's value, a Variable's index, an Extract's hi << 8 | lo, a Load's bytes, an Apply's
    /// numerics::NumericKernel.
    uint64_t literal = 0;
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

/// What a numeric kernel computes on its operands, for an evaluator that interprets MeaningOp::Apply
/// (evaluateWithKernels()).
using KernelEvaluator = BitVector (*)(numerics::NumericKernel, std::span<BitVector const>);

/// @return Whether evaluate() interprets @p op: every operation but Apply, whose kernel it refuses, and Call,
///         whose callee it refuses.
[[nodiscard]] constexpr bool evaluateInterprets(MeaningOp op) noexcept
{
    return op != MeaningOp::Apply && op != MeaningOp::Call;
}

/// The callee of a MeaningOp::Call node of literal @p literal.
[[nodiscard]] constexpr uint8_t calleeOf(uint64_t literal) noexcept
{
    return static_cast<uint8_t>(literal & 0xFFU);
}

/// How many operands a MeaningOp::Call node of literal @p literal reads.
[[nodiscard]] constexpr std::size_t callOperandCountOf(uint64_t literal) noexcept
{
    return static_cast<std::size_t>((literal >> 8U) & 0xFFU);
}

/// The width of each operand node a MeaningOp::Call's literal holds past its third: 4 of them fill its bits
/// 16 to 63, so that a call's operand nodes past its third lie below 2^12.
inline constexpr auto CallOperandBits = 12U;

/// The most operands a MeaningOp::Call reads: lhs, rhs, third, and 4 in its literal.
inline constexpr auto MaxCallOperands = std::size_t { 3 + ((64U - 16U) / CallOperandBits) };

/// The operand nodes of the MeaningOp::Call node @p node, in order; those past its operand count are 0.
/// @param node A Call node.
/// @return Its operands' nodes.
[[nodiscard]] constexpr std::array<uint16_t, MaxCallOperands> callOperandsOf(MeaningNode const& node) noexcept
{
    auto operands = std::array<uint16_t, MaxCallOperands> { node.lhs, node.rhs, node.third };
    for (auto const position: std::views::iota(std::size_t { 3 }, MaxCallOperands))
        operands[position] = static_cast<uint16_t>(
            (node.literal >> (16U + ((position - 3U) * CallOperandBits))) & ((1U << CallOperandBits) - 1U));
    return operands;
}

/// How many operand nodes @p node reads: none of a Variable or a Constant, its kernel's of an Apply, its
/// count of a Call, else one, two or three by its operation.
/// @param node The node.
/// @return The count, at most MaxCallOperands.
[[nodiscard]] constexpr std::size_t operandCountOf(MeaningNode const& node) noexcept
{
    switch (node.op)
    {
        case MeaningOp::Variable:
        case MeaningOp::Constant: return 0;
        case MeaningOp::Not:
        case MeaningOp::Extract:
        case MeaningOp::ZeroExtend:
        case MeaningOp::SignExtend:
        case MeaningOp::Load: return 1;
        case MeaningOp::IfThenElse: return 3;
        case MeaningOp::Apply:
            return numerics::numericKernelRow(static_cast<numerics::NumericKernel>(node.literal)).operands;
        case MeaningOp::Call: return callOperandCountOf(node.literal);
        default: return 2;
    }
}

/// The operand nodes @p node reads, in order: the first operandCountOf() of them.
/// @param node The node.
/// @return Its operands' nodes; those past its count are 0 or unused.
[[nodiscard]] constexpr std::array<uint16_t, MaxCallOperands> operandsOf(MeaningNode const& node) noexcept
{
    if (node.op == MeaningOp::Call)
        return callOperandsOf(node);
    return { node.lhs, node.rhs, node.third };
}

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

    /// @return @p lhs / @p rhs as unsigned integers, rounded down; all ones where @p rhs is 0.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> unsignedDiv(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
    {
        return detail::binary(MeaningOp::UnsignedDiv, lhs, rhs);
    }

    /// @return @p lhs modulo @p rhs as unsigned integers; @p lhs where @p rhs is 0.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> unsignedRem(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
    {
        return detail::binary(MeaningOp::UnsignedRem, lhs, rhs);
    }

    /// @return @p lhs / @p rhs in two's complement, rounded toward zero, modulo 2^width.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> signedDiv(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
    {
        return detail::binary(MeaningOp::SignedDiv, lhs, rhs);
    }

    /// @return The remainder of signedDiv(@p lhs, @p rhs), signed as @p lhs; @p lhs where @p rhs is 0.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> signedRem(MeaningTerm<N> lhs, MeaningTerm<N> rhs)
    {
        return detail::binary(MeaningOp::SignedRem, lhs, rhs);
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

    /// The numeric kernel @p kernel applied to @p operands, uninterpreted (MeaningOp::Apply): each of its
    /// operand width, as many as it takes; the result of its result width.
    /// @param kernel The kernel.
    /// @param first Its first operand.
    /// @param rest Its other operands, at most two.
    /// @return Its term.
    template <std::size_t N, std::same_as<MeaningTerm<N>>... Rest>
    [[nodiscard]] constexpr MeaningTerm<N> apply(numerics::NumericKernel kernel,
                                                 MeaningTerm<N> first,
                                                 Rest... rest)
    {
        static_assert(sizeof...(Rest) <= 2, "a numeric kernel takes 1 to 3 operands");
        auto const& row = numerics::numericKernelRow(kernel);
        auto const operands = std::array<MeaningTerm<N>, 1 + sizeof...(Rest)> { first, rest... };
        Require(operands.size() == row.operands);
        for (auto const& operand: operands)
            Require(operand.builder == first.builder && operand.width == row.operandBits);
        auto node = MeaningNode { .op = MeaningOp::Apply,
                                  .width = row.resultBits,
                                  .lhs = first.index,
                                  .literal = std::to_underlying(kernel) };
        if (operands.size() > 1)
            node.rhs = operands[1].index;
        if (operands.size() > 2)
            node.third = operands[2].index;
        return first.builder->append(node);
    }

    /// The callee @p callee called on @p first and @p rest, uninterpreted (MeaningOp::Call): its result,
    /// @p width bits wide.
    /// @param callee The callee: a compiler::RuntimeStub, as its underlying value.
    /// @param width The result's width.
    /// @param first Its first operand.
    /// @param rest Its other operands, at most MaxCallOperands - 1.
    /// @return Its term.
    template <std::size_t N, std::same_as<MeaningTerm<N>>... Rest>
    [[nodiscard]] constexpr MeaningTerm<N> call(uint8_t callee,
                                                uint8_t width,
                                                MeaningTerm<N> first,
                                                Rest... rest)
    {
        static_assert(sizeof...(Rest) < MaxCallOperands, "a call takes 1 to MaxCallOperands operands");
        auto const operands = std::array<MeaningTerm<N>, 1 + sizeof...(Rest)> { first, rest... };
        for (auto const& operand: operands)
            Require(operand.builder == first.builder);
        auto node = MeaningNode { .op = MeaningOp::Call,
                                  .width = width,
                                  .lhs = first.index,
                                  .literal = callee | (uint64_t { operands.size() } << 8U) };
        if (operands.size() > 1)
            node.rhs = operands[1].index;
        if (operands.size() > 2)
            node.third = operands[2].index;
        for (auto const position: std::views::iota(std::size_t { 0 }, operands.size()) | std::views::drop(3))
        {
            Require(operands[position].index < (1U << CallOperandBits));
            node.literal |=
                uint64_t { operands[position].index } << (16U + ((position - 3U) * CallOperandBits));
        }
        return first.builder->append(node);
    }

    /// Lane @p index of @p value, of @p laneBits bits: its bits index × laneBits up.
    /// @param value A vector, its width a multiple of @p laneBits.
    /// @param index The lane, 0 the lowest.
    /// @param laneBits The lane's width.
    /// @return Its term, @p laneBits wide.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> lane(MeaningTerm<N> value, unsigned index, uint8_t laneBits)
    {
        Require(laneBits >= 1 && value.width % laneBits == 0 && index < unsigned { value.width } / laneBits);
        auto const low = static_cast<uint8_t>(index * laneBits);
        return extract(value, static_cast<uint8_t>(low + laneBits - 1U), low);
    }

    /// A vector of @p width bits whose lane i of @p laneBits bits is @p laneOf(i): the lanes concatenated,
    /// the highest built first.
    /// @param width The vector's width, a multiple of @p laneBits.
    /// @param laneBits Each lane's width.
    /// @param laneOf From a lane's index to its term, @p laneBits wide.
    /// @return Its term.
    template <typename LaneOf>
    [[nodiscard]] constexpr auto perLane(uint8_t width, uint8_t laneBits, LaneOf laneOf)
    {
        Require(laneBits >= 1 && width % laneBits == 0);
        auto const lanes = static_cast<unsigned>(width / laneBits);
        auto result = laneOf(lanes - 1);
        Require(result.width == laneBits);
        for (auto const index: std::views::iota(0U, lanes - 1) | std::views::reverse)
        {
            auto const next = laneOf(index);
            Require(next.width == laneBits);
            result = concat(result, next);
        }
        return result;
    }

    // Derived operations, built of the ones above (#536).

    /// clz: the number of zero bits above @p value's highest set bit, its width when it is zero; an
    /// IfThenElse ladder over its bits, the highest set one outermost.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> leadingZeros(MeaningTerm<N> value)
    {
        auto const width = value.width;
        auto count = value.builder->constant(width, width);
        for (auto const bit: std::views::iota(0U, unsigned { width }))
        {
            auto const isSet = extract(value, static_cast<uint8_t>(bit), static_cast<uint8_t>(bit));
            count = ifThenElse(isSet, value.builder->constant(width - 1U - bit, width), count);
        }
        return count;
    }

    /// ctz: the number of zero bits below @p value's lowest set bit, its width when it is zero; an
    /// IfThenElse ladder over its bits, the lowest set one outermost.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> trailingZeros(MeaningTerm<N> value)
    {
        auto const width = value.width;
        auto count = value.builder->constant(width, width);
        for (auto const bit: std::views::iota(0U, unsigned { width }) | std::views::reverse)
        {
            auto const isSet = extract(value, static_cast<uint8_t>(bit), static_cast<uint8_t>(bit));
            count = ifThenElse(isSet, value.builder->constant(bit, width), count);
        }
        return count;
    }

    /// popcnt: the number of @p value's set bits, the sum of each bit zero-extended.
    template <std::size_t N>
    [[nodiscard]] constexpr MeaningTerm<N> setBits(MeaningTerm<N> value)
    {
        auto const width = value.width;
        auto count = zeroExtend(extract(value, 0, 0), width);
        for (auto const bit: std::views::iota(1U, unsigned { width }))
            count =
                add(count,
                    zeroExtend(extract(value, static_cast<uint8_t>(bit), static_cast<uint8_t>(bit)), width));
        return count;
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

    /// @return @p value shifted right by @p count, below 128, zeros in.
    [[nodiscard]] constexpr BitVector shiftedRight(BitVector value, unsigned count) noexcept
    {
        Require(count < MaxMeaningWidth);
        if (count == 0)
            return value;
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

    /// @return The two's complement negation of @p value, at its width.
    [[nodiscard]] constexpr BitVector negated(BitVector value) noexcept
    {
        auto const low = ~value.low + 1;
        return truncated(low, ~value.high + (low == 0 ? 1U : 0U), value.width);
    }

    /// The quotient and remainder of an unsigned division.
    struct QuotientRemainder
    {
        BitVector quotient;  ///< Rounded down.
        BitVector remainder; ///< Below the divisor.
    };

    /// @return @p dividend divided by @p divisor as unsigned integers, by long division, bit by bit;
    /// SMT-LIB's all-ones quotient and dividend remainder where @p divisor is 0.
    [[nodiscard]] constexpr QuotientRemainder dividedUnsigned(BitVector dividend, BitVector divisor) noexcept
    {
        auto const width = dividend.width;
        if (divisor.low == 0 && divisor.high == 0)
            return { .quotient = allOnes(width), .remainder = dividend };
        if (width <= 64)
            return { .quotient = truncated(dividend.low / divisor.low, 0, width),
                     .remainder = truncated(dividend.low % divisor.low, 0, width) };
        // The remainder may need a bit above the width before it is reduced: compute at 128 bits, where no
        // width above 64 reaches, and a remainder below a 128-bit divisor shifted left once overflows only
        // when its top bit is set, which the comparison then counts as larger.
        auto quotient = truncated(0, 0, width);
        auto remainder = truncated(0, 0, MaxMeaningWidth);
        auto const wideDivisor = truncated(divisor.low, divisor.high, MaxMeaningWidth);
        for (auto const bit: std::views::iota(0U, unsigned { width }) | std::views::reverse)
        {
            auto const overflows = isNegative(remainder);
            auto const incoming = shiftedRight(truncated(dividend.low, dividend.high, MaxMeaningWidth), bit);
            remainder = ored(shiftedLeft(remainder, 1), truncated(incoming.low & 1U, 0, MaxMeaningWidth));
            if (overflows || !isUnsignedLess(remainder, wideDivisor))
            {
                auto const low = remainder.low - wideDivisor.low;
                remainder =
                    truncated(low,
                              remainder.high - wideDivisor.high - (remainder.low < wideDivisor.low ? 1U : 0U),
                              MaxMeaningWidth);
                quotient = ored(quotient, shiftedLeft(truncated(1, 0, width), bit));
            }
        }
        return { .quotient = quotient, .remainder = truncated(remainder.low, remainder.high, width) };
    }

    /// @return The magnitude of @p value read as two's complement.
    [[nodiscard]] constexpr BitVector magnitudeOf(BitVector value) noexcept
    {
        return isNegative(value) ? negated(value) : value;
    }

    /// The evaluator's recursion over the nodes of one meaning: each node it reaches computed once, so that
    /// a node shared by many parents (a DAG's) is not computed again for each.
    class Evaluation
    {
      public:
        /// The evaluation sizes its slots itself, in a constructor and not as an aggregate: MSVC 14.44's
        /// constant evaluation leaves a vector member empty where `auto evaluation = Evaluation { ... }`
        /// initializes an aggregate, whatever initializes the member (C2131 at its first use).
        /// @param nodes The meaning's nodes, children before parents.
        /// @param variables The values of its variables, by index.
        /// @param memory The memory its Load nodes read, from address 0.
        /// @param kernels What an Apply node's kernel computes; none for evaluate(), which refuses Apply.
        constexpr Evaluation(std::span<MeaningNode const> nodes,
                             std::span<BitVector const> variables,
                             std::span<uint8_t const> memory,
                             KernelEvaluator kernels):
            _nodes { nodes },
            _variables { variables },
            _memory { memory },
            _kernels { kernels },
            _computed(nodes.size())
        {
        }

        /// @return The value of node @p index, computed the first time it is reached.
        [[nodiscard]] constexpr BitVector at(uint16_t index)
        {
            Require(index < _nodes.size());
            auto& value = _computed[index];
            if (!value.has_value())
                value = computedAt(index);
            return *value;
        }

      private:
        /// @return The value of node @p index, from its children's.
        [[nodiscard]] constexpr BitVector computedAt(uint16_t index)
        {
            auto const& node = _nodes[index];
            auto const width = node.width;
            switch (node.op)
            {
                case MeaningOp::Variable: {
                    Require(node.literal < _variables.size());
                    auto const& value = _variables[node.literal];
                    return truncated(value.low, value.high, width);
                } // uncovered(case-return-brace)
                case MeaningOp::Constant: return truncated(node.literal, 0, width);
                case MeaningOp::Add: {
                    auto const lhs = at(node.lhs);
                    auto const rhs = at(node.rhs);
                    auto const low = lhs.low + rhs.low;
                    return truncated(low, lhs.high + rhs.high + (low < lhs.low ? 1U : 0U), width);
                } // uncovered(case-return-brace)
                case MeaningOp::Sub: {
                    auto const lhs = at(node.lhs);
                    auto const rhs = at(node.rhs);
                    return truncated(
                        lhs.low - rhs.low, lhs.high - rhs.high - (lhs.low < rhs.low ? 1U : 0U), width);
                } // uncovered(case-return-brace)
                case MeaningOp::Mul: {
                    auto const lhs = at(node.lhs);
                    auto const rhs = at(node.rhs);
                    auto const low = productOf(lhs.low, rhs.low);
                    return truncated(low.low, low.high + (lhs.low * rhs.high) + (lhs.high * rhs.low), width);
                } // uncovered(case-return-brace)
                case MeaningOp::And: {
                    auto const lhs = at(node.lhs);
                    auto const rhs = at(node.rhs);
                    return truncated(lhs.low & rhs.low, lhs.high & rhs.high, width);
                } // uncovered(case-return-brace)
                case MeaningOp::Or: return ored(at(node.lhs), at(node.rhs));
                case MeaningOp::Xor: {
                    auto const lhs = at(node.lhs);
                    auto const rhs = at(node.rhs);
                    return truncated(lhs.low ^ rhs.low, lhs.high ^ rhs.high, width);
                } // uncovered(case-return-brace)
                case MeaningOp::Not: {
                    auto const value = at(node.lhs);
                    return truncated(~value.low, ~value.high, width);
                } // uncovered(case-return-brace)
                case MeaningOp::Shl: {
                    auto const count = shiftCountOf(at(node.rhs), width);
                    return count == width ? truncated(0, 0, width) : shiftedLeft(at(node.lhs), count);
                } // uncovered(case-return-brace)
                case MeaningOp::Lshr: {
                    auto const count = shiftCountOf(at(node.rhs), width);
                    return count == width ? truncated(0, 0, width) : shiftedRight(at(node.lhs), count);
                } // uncovered(case-return-brace)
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
                    Require(address.high == 0 && address.low <= _memory.size()
                            && bytes <= _memory.size() - address.low);
                    auto value = BitVector { .width = width };
                    for (auto const byte: _memory.subspan(address.low, bytes) | std::views::reverse)
                        value = ored(shiftedLeft(value, 8), BitVector { .low = byte, .width = width });
                    return value;
                }
                case MeaningOp::UnsignedDiv: return dividedUnsigned(at(node.lhs), at(node.rhs)).quotient;
                case MeaningOp::UnsignedRem: return dividedUnsigned(at(node.lhs), at(node.rhs)).remainder;
                case MeaningOp::SignedDiv: {
                    auto const lhs = at(node.lhs);
                    auto const rhs = at(node.rhs);
                    auto const quotient = dividedUnsigned(magnitudeOf(lhs), magnitudeOf(rhs)).quotient;
                    return isNegative(lhs) != isNegative(rhs) ? negated(quotient) : quotient;
                }
                case MeaningOp::SignedRem: {
                    auto const lhs = at(node.lhs);
                    auto const remainder =
                        dividedUnsigned(magnitudeOf(lhs), magnitudeOf(at(node.rhs))).remainder;
                    return isNegative(lhs) ? negated(remainder) : remainder;
                }
                case MeaningOp::Apply: {
                    // Uninterpreted: evaluate() has no kernels, so that a meaning applying one is no constant
                    // expression (and fails this precondition at run time).
                    Require(_kernels != nullptr);
                    auto const kernel = static_cast<numerics::NumericKernel>(node.literal);
                    auto const count = numerics::numericKernelRow(kernel).operands;
                    auto operands = std::array<BitVector, 3> {};
                    for (auto const& [position, operand]: std::array { std::pair { 0U, node.lhs },
                                                                       std::pair { 1U, node.rhs },
                                                                       std::pair { 2U, node.third } })
                        if (position < count)
                            operands[position] = at(operand);
                    auto const value = _kernels(kernel, std::span<BitVector const>(operands).first(count));
                    return truncated(value.low, value.high, width);
                }
                // uncovered-begin(no-evaluator-calls)
                case MeaningOp::Call:
                    // Uninterpreted: no evaluator calls a callee, so that a meaning calling one is no
                    // constant expression (and fails this precondition at run time).
                    Require(false);
                    return {};
                    // uncovered-end(no-evaluator-calls)
            }
            Require(false);
            return {}; // uncovered(exhaustive-switch)
        }

        std::span<MeaningNode const> _nodes;
        std::span<BitVector const> _variables;
        std::span<uint8_t const> _memory;
        KernelEvaluator _kernels;
        /// Each node's value once computed, one slot per node.
        std::vector<std::optional<BitVector>> _computed;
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
    auto evaluation = detail::Evaluation { nodes, variables, memory, nullptr };
    return evaluation.at(root);
}

/// What a meaning computes on given values of its variables and memory, its Apply nodes by @p kernels: the
/// runtime evaluator the tests' evaluateWithKernels() builds on (machine/testing/KernelEvaluation.hpp).
/// @param nodes The meaning's nodes, children before parents.
/// @param root The node to compute.
/// @param variables The values of its variables, by index.
/// @param memory The memory its Load nodes read, from address 0.
/// @param kernels What each kernel computes.
/// @return The value of @p root, at its width.
[[nodiscard]] inline BitVector evaluateApplying(std::span<MeaningNode const> nodes,
                                                uint16_t root,
                                                std::span<BitVector const> variables,
                                                std::span<uint8_t const> memory,
                                                KernelEvaluator kernels)
{
    Require(kernels != nullptr);
    auto evaluation = detail::Evaluation { nodes, variables, memory, kernels };
    return evaluation.at(root);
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

// Memory effects and orders (#528's E7): what a meaning writes, beside what it computes.

/// One write a meaning makes: `bytes` bytes of the node `value`, little-endian, at the 64-bit node `address`,
/// where the 1-bit node `when` holds (always, where it has none). Its terms read memory as it was before the
/// meaning's first write: a meaning is a function of the memory before it, its writes applied in order, a
/// later one's bytes over an earlier one's.
struct MemoryEffect
{
    uint16_t address = 0;         ///< The node of its address, 64 bits.
    uint8_t bytes = 0;            ///< How many bytes it writes: its value's width in bytes.
    uint16_t value = 0;           ///< The node of the value written.
    std::optional<uint16_t> when; ///< The 1-bit node of where it writes; none: always.

    [[nodiscard]] constexpr bool operator==(MemoryEffect const&) const noexcept = default;
};

/// The most writes one meaning makes: store_global's, its conditional writes by the type it stores, are
/// seven.
inline constexpr auto MaxMemoryEffects = std::size_t { 8 };

/// The order a memory access gives (#528's E7): a label of what the instruction or operation promises other
/// threads, not a model of it; its proof is #531's, out of a meaning's scope. A fence is an access of no
/// bytes that gives its order.
enum class MemoryOrder : uint8_t
{
    Plain,                  ///< No order: a plain load or store.
    Acquire,                ///< Later accesses stay after it (ldar).
    Release,                ///< Earlier accesses stay before it (stlr).
    AcquireRelease,         ///< Both (LSE's …al forms).
    SequentiallyConsistent, ///< One total order with every other such access (lock, xchg, mfence, dmb ish).
};

/// A write under construction: its address, its value and, if it is conditional, where it writes.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct EffectTerm
{
    MeaningTerm<N> address;                ///< 64 bits.
    MeaningTerm<N> value;                  ///< A whole number of bytes, at most 16.
    std::optional<MeaningTerm<N>> when {}; ///< 1 bit; none: always.
};

/// The writes of one meaning under construction, in order.
/// @tparam N The builder's capacity.
template <std::size_t N>
struct EffectTerms
{
    std::array<EffectTerm<N>, MaxMemoryEffects> terms {}; ///< The writes; those past `count` unused.
    uint8_t count = 0;                                    ///< How many there are.

    /// Appends @p effect.
    constexpr void add(EffectTerm<N> effect)
    {
        Require(count < MaxMemoryEffects);
        terms[count] = effect;
        ++count;
    }
};

/// The writes of a built meaning, in order.
struct BuiltEffects
{
    std::array<MemoryEffect, MaxMemoryEffects> effects {}; ///< The writes; those past `count` unused.
    uint8_t count = 0;                                     ///< How many there are.

    /// @return The writes.
    [[nodiscard]] constexpr std::span<MemoryEffect const> view() const noexcept
    {
        return std::span<MemoryEffect const>(effects).first(count);
    }
};

/// @return The built writes of @p terms, by their nodes' indices.
template <std::size_t N>
[[nodiscard]] constexpr BuiltEffects builtEffectsOf(EffectTerms<N> const& terms)
{
    auto built = BuiltEffects { .count = terms.count };
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { terms.count }))
    {
        auto const& term = terms.terms[index];
        built.effects[index] = MemoryEffect {
            .address = term.address.index,
            .bytes = static_cast<uint8_t>(term.value.width / 8U),
            .value = term.value.index,
            .when = term.when.transform([](auto const& when) { return when.index; }),
        };
    }
    return built;
}

namespace meaning
{
    /// A write of @p value at @p address: its bytes little-endian.
    /// @param address The address, 64 bits.
    /// @param value The value, a whole number of bytes, at most 16.
    /// @return Its term.
    template <std::size_t N>
    [[nodiscard]] constexpr EffectTerm<N> store(MeaningTerm<N> address, MeaningTerm<N> value)
    {
        Require(address.builder == value.builder && address.width == 64 && value.width % 8 == 0);
        return { .address = address, .value = value, .when = std::nullopt };
    }

    /// A write of @p value at @p address where the 1-bit @p condition holds; nothing elsewhere.
    /// @return Its term.
    template <std::size_t N>
    [[nodiscard]] constexpr EffectTerm<N> storeWhen(MeaningTerm<N> condition,
                                                    MeaningTerm<N> address,
                                                    MeaningTerm<N> value)
    {
        Require(condition.width == 1 && condition.builder == value.builder);
        auto effect = store(address, value);
        effect.when = condition;
        return effect;
    }
} // namespace meaning

/// Applies the writes @p effects of a meaning to @p memory: every term computed on the memory as it was
/// before the first write, then the writes made in order.
/// @param nodes The meaning's nodes.
/// @param effects Its writes.
/// @param variables The values of its variables.
/// @param memory The memory, from address 0, which every write must lie within.
constexpr void applyEffects(std::span<MeaningNode const> nodes,
                            std::span<MemoryEffect const> effects,
                            std::span<BitVector const> variables,
                            std::span<uint8_t> memory)
{
    struct Write
    {
        uint64_t address = 0;
        uint8_t bytes = 0;
        BitVector value {};
        bool isMade = false;
    };
    auto writes = std::vector<Write>();
    {
        auto evaluation = detail::Evaluation { nodes, variables, memory, nullptr };
        for (auto const& effect: effects)
        {
            auto const address = evaluation.at(effect.address);
            Require(address.high == 0);
            auto const isMade = !effect.when.has_value() || evaluation.at(*effect.when).low != 0;
            writes.push_back({ .address = address.low,
                               .bytes = effect.bytes,
                               .value = evaluation.at(effect.value),
                               .isMade = isMade });
        }
    }
    for (auto const& write: writes)
    {
        if (!write.isMade)
            continue;
        Require(write.address <= memory.size() && write.bytes <= memory.size() - write.address);
        for (auto const byte: std::views::iota(uint8_t { 0 }, write.bytes))
        {
            auto const shifted = detail::shiftedRight(write.value, byte * 8U);
            memory[write.address + byte] = static_cast<uint8_t>(shifted.low & 0xFFU);
        }
    }
}

} // namespace isoline::compiler::machine
