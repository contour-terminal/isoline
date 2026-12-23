// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/detail/Number.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <optional>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Error.hpp>

namespace isoline::dwarf::detail
{

namespace
{

    /// The smaller of the two widths the numbers of a program have, unless a type says otherwise.
    constexpr auto NarrowWidth = uint8_t { 32 };

    using BitsResult = std::expected<uint64_t, ErrorCode>;

    /// How the operands of an operator are read.
    enum class Reading : uint8_t
    {
        Unsigned,
        Signed,
    };

    /// @p bits without those from @p width on.
    [[nodiscard]] uint64_t truncated(uint64_t bits, uint8_t width) noexcept
    {
        return width >= MaxNumberWidth ? bits : bits & ((uint64_t { 1 } << width) - 1);
    }

    /// @p bits of a number of @p width, extended by its highest one.
    [[nodiscard]] uint64_t extended(uint64_t bits, uint8_t width) noexcept
    {
        if (width == 0 || width >= MaxNumberWidth)
            return bits;
        auto const unused = static_cast<unsigned>(MaxNumberWidth - width);
        return static_cast<uint64_t>(static_cast<int64_t>(bits << unused) >> unused);
    }

    /// Whether the result of @p op is only whether something holds.
    [[nodiscard]] bool isComparison(Op op) noexcept
    {
        return op >= Op::Eq && op <= Op::Ne;
    }

    /// The quotient or the remainder of a division.
    [[nodiscard]] BitsResult divide(Op op, uint64_t left, uint64_t right, uint8_t width, Reading reading)
    {
        if (right == 0)
            return std::unexpected { ErrorCode::LimitReached };
        auto const isQuotient = op == Op::Div;
        if (reading == Reading::Unsigned)
            return isQuotient ? left / right : left % right;
        auto const divisor = static_cast<int64_t>(extended(right, width));
        // The one quotient that does not fit, of the lowest number, wraps like any other negation.
        if (divisor == -1)
            return isQuotient ? uint64_t { 0 } - left : 0;
        auto const dividend = static_cast<int64_t>(extended(left, width));
        return static_cast<uint64_t>(isQuotient ? dividend / divisor : dividend % divisor);
    }

    /// Shifts @p left by @p count bits; one that is shifted out of the width leaves nothing but its sign.
    [[nodiscard]] uint64_t shift(Op op, uint64_t left, uint64_t count, uint8_t width) noexcept
    {
        if (op == Op::Shra)
        {
            auto const places = count < width ? static_cast<unsigned>(count) : width - 1U;
            return static_cast<uint64_t>(static_cast<int64_t>(extended(left, width)) >> places);
        }
        if (count >= width)
            return 0;
        return op == Op::Shl ? left << count : left >> count;
    }

    /// Whether @p op holds between two numbers.
    template <typename Integer>
    [[nodiscard]] bool compare(Op op, Integer left, Integer right) noexcept
    {
        switch (op)
        {
            case Op::Eq: return left == right;
            case Op::Ge: return left >= right;
            case Op::Gt: return left > right;
            case Op::Le: return left <= right;
            case Op::Lt: return left < right;
            default: return left != right;
        }
    }

    /// Computes with numbers of one width, read in one way. The result may have bits beyond the width.
    [[nodiscard]] BitsResult computeAs(Op op, uint64_t left, uint64_t right, uint8_t width, Reading reading)
    {
        switch (op)
        {
            case Op::Abs: return (extended(left, width) >> (MaxNumberWidth - 1U)) != 0 ? 0 - left : left;
            case Op::And: return left & right;
            case Op::Div:
            case Op::Mod: return divide(op, left, right, width, reading);
            case Op::Minus: return left - right;
            case Op::Mul: return left * right;
            case Op::Neg: return 0 - left;
            case Op::Not: return ~left;
            case Op::Or: return left | right;
            case Op::Plus: return left + right;
            case Op::Shl:
            case Op::Shr:
            case Op::Shra: return shift(op, left, right, width);
            case Op::Xor: return left ^ right;
            default: break;
        }
        if (reading == Reading::Unsigned)
            return compare(op, left, right) ? 1 : 0;
        return compare(op,
                       static_cast<int64_t>(extended(left, width)),
                       static_cast<int64_t>(extended(right, width)))
                   ? 1
                   : 0;
    }

    /// Whether the low bits of what @p op gives need more than the low bits of its operands.
    [[nodiscard]] bool readsAllBits(Op op) noexcept
    {
        return isComparison(op) || op == Op::Abs || op == Op::Div || op == Op::Mod || op == Op::Shr
               || op == Op::Shra;
    }

    [[nodiscard]] bool isShift(Op op) noexcept
    {
        return op == Op::Shl || op == Op::Shr || op == Op::Shra;
    }

    /// Computes with numbers of one width.
    [[nodiscard]] BitsResult computeIn(Op op, uint64_t left, uint64_t right, uint8_t width)
    {
        left = truncated(left, width);
        right = truncated(right, width);
        auto const as = [&](Reading reading) {
            return computeAs(op, left, right, width, reading).transform([&](uint64_t bits) {
                return truncated(bits, width);
            });
        };
        auto const result = as(Reading::Signed);
        // clang writes DW_OP_div for a division of numbers with a sign alone, as DWARF has it. For DW_OP_mod
        // the two differ on the sign, and one comparison stands for both signs. The type of a number does not
        // tell: it is that of the last cast.
        if (op == Op::Div || result == as(Reading::Unsigned))
            return result;
        return std::unexpected { ErrorCode::BadForm };
    }

    /// Whether a number of @p width can be computed with together with @p number: any but a literal that is
    /// not the extension of one so wide.
    [[nodiscard]] bool fits(Number const& number, uint8_t width) noexcept
    {
        auto const low = truncated(number.bits, width);
        return number.kind != NumberKind::Literal || number.bits == low
               || number.bits == extended(low, width);
    }

    /// The widths of the numbers of a program, from the widest.
    constexpr auto Widths = std::array { MaxNumberWidth, NarrowWidth, uint8_t { 16 }, uint8_t { 8 } };

    /// Whether the program may compute like this with numbers of @p width.
    [[nodiscard]] bool isPossible(Op op, Number const& left, Number const& right, uint8_t width) noexcept
    {
        return fits(left, width) && fits(right, width) && (!isShift(op) || right.bits < width);
    }

    /// What is certain about the width of two numbers together.
    struct Common
    {
        uint8_t width;
        Extent extent;
    };

    /// The width of two numbers in one operation.
    /// @return It; nothing for two that do not go together.
    [[nodiscard]] std::optional<Common> commonOf(Number const& left, Number const& right) noexcept
    {
        if (left.kind == NumberKind::Literal)
            return Common { .width = right.width, .extent = right.extent };
        if (right.kind == NumberKind::Literal)
            return Common { .width = left.width, .extent = left.extent };
        // A number whose width is known tells that of the other.
        if (left.extent == Extent::Either)
            return Common { .width = right.width, .extent = right.extent };
        if (right.extent == Extent::Either)
            return Common { .width = left.width, .extent = left.extent };
        if (left.width != right.width)
            return std::nullopt;
        return Common { .width = left.width, .extent = std::max(left.extent, right.extent) };
    }

    /// The sign of the result of two numbers.
    [[nodiscard]] NumberKind kindOf(NumberKind left, NumberKind right) noexcept
    {
        if (left == NumberKind::Literal)
            return right;
        return right == NumberKind::Literal || left == right ? left : NumberKind::Plain;
    }

    /// Whether @p number is a literal that keeps the lowest 1 to 32 bits: how clang makes a wider number of
    /// one without a sign.
    [[nodiscard]] bool isMask(Number const& number) noexcept
    {
        return number.kind == NumberKind::Literal && number.bits != 0
               && number.bits == truncated(number.bits, NarrowWidth)
               && (number.bits & (number.bits + 1)) == 0;
    }

    /// Whether @p left times @p right is a step of what clang writes to extend a number by its sign, gone
    /// wrong.
    ///
    /// The step is the sign, 0 or 1, times ~0. It is something else where the number has bits above the sign,
    /// of a wider one that clang does not say it was made of. A product with -1 is not written otherwise: to
    /// LLVM it is a negation.
    [[nodiscard]] bool isFailedExtension(Number const& left, Number const& right) noexcept
    {
        return right.kind == NumberKind::Literal && right.bits == ~uint64_t { 0 } && left.bits > 1;
    }

    /// The width of an operation, as far as it is told.
    struct Operation
    {
        Op op;           ///< What is computed.
        uint8_t width;   ///< The bits known of the numbers.
        Extent extent;   ///< What is certain about their width.
        NumberKind kind; ///< Their sign.
    };

    /// Whether the program's numbers are exactly as wide as those known: of a type, or 8 bytes.
    [[nodiscard]] bool isWidthTold(Operation const& operation) noexcept
    {
        return operation.extent == Extent::Exact
               && (operation.width == MaxNumberWidth || operation.kind != NumberKind::Plain);
    }

    /// The narrowest numbers the program may compute with in @p operation.
    [[nodiscard]] uint8_t narrowestOf(Operation const& operation,
                                      Number const& left,
                                      Number const& right) noexcept
    {
        if (operation.extent == Extent::Lost)
            return MaxNumberWidth;
        auto narrowest = operation.width;
        if (!isWidthTold(operation))
            for (auto const width: Widths)
                if (width < narrowest && isPossible(operation.op, left, right, width))
                    narrowest = width;
        return narrowest;
    }

    /// The bits the program's numbers must have for @p result to be right, given their full width; 0 if any
    /// will do.
    [[nodiscard]] uint8_t leastWidthOf(Operation const& operation,
                                       Number const& left,
                                       Number const& right,
                                       uint64_t result)
    {
        if (isWidthTold(operation) || !readsAllBits(operation.op))
            return 0;
        auto least = operation.width;
        for (auto const width: Widths)
        {
            if (width >= operation.width || !isPossible(operation.op, left, right, width))
                continue;
            auto const expected = isComparison(operation.op) ? result : truncated(result, width);
            if (computeIn(operation.op, left.bits, right.bits, width) != expected)
                return least;
            least = width;
        }
        return 0;
    }

    /// Whether @p left or @p right joins the bit 1 with what extends it by its sign, to -1.
    ///
    /// Where clang has made one bit of a variable that is only ever 0 or 1, it extends it by the sign of the
    /// variable's type and not by its own: a short that is 1 becomes -1. In `-(x < y)` it is meant.
    [[nodiscard]] bool isNegatedBit(Number const& left, Number const& right) noexcept
    {
        return left.bits == 1
               && truncated(right.bits, NarrowWidth) == truncated(~uint64_t { 1 }, NarrowWidth);
    }

} // namespace

Number numberOf(uint64_t bits, uint8_t width, NumberKind kind, Extent extent) noexcept
{
    return Number { .bits = truncated(bits, width), .width = width, .kind = kind, .extent = extent };
}

NumberResult compute(Op op, Number const& left, Number const& right)
{
    auto const common = commonOf(left, right);
    if (!common.has_value() || (op == Op::Mul && isFailedExtension(left, right)))
        return std::unexpected { ErrorCode::BadForm };
    auto kind = kindOf(left.kind, right.kind);
    // What is computed is no literal any more, since it may have overflowed; but ~0 is written like this.
    if (kind == NumberKind::Literal && op != Op::Not)
        kind = NumberKind::Plain;
    auto operation = Operation { .op = op, .width = common->width, .extent = common->extent, .kind = kind };
    if (operation.width == NarrowWidth && !isPossible(op, left, right, NarrowWidth))
        operation.extent = Extent::Lost;
    if (readsAllBits(op) && (operation.extent == Extent::Unstated || operation.extent == Extent::Lost))
        return std::unexpected { ErrorCode::BadForm };
    auto const bits = computeIn(op, left.bits, right.bits, operation.width);
    if (!bits.has_value())
        return std::unexpected { bits.error() };

    auto const isMasked = op == Op::And && (isMask(left) || isMask(right));
    auto const isJoined =
        op == Op::Or && left.kind != NumberKind::Literal && right.kind != NumberKind::Literal;
    // What the numbers needed so far is settled if they are as wide now. Of two joined ones, one that has
    // lost its upper bytes is a number of 4 extended by its sign.
    auto const needed = std::max(left.leastWidth, right.leastWidth);
    auto const told =
        isJoined && operation.extent == Extent::Lost ? NarrowWidth : narrowestOf(operation, left, right);
    auto const leastWidth =
        std::max(needed > told ? needed : uint8_t { 0 }, leastWidthOf(operation, left, right, *bits));
    // Behind a comparison or an extension nothing tells any more how wide the numbers were.
    if (leastWidth != 0 && (isComparison(op) || isMasked || isJoined))
        return std::unexpected { ErrorCode::BadForm };
    if (isJoined && isNegatedBit(left, right))
        return std::unexpected { ErrorCode::BadForm };
    if (isComparison(op))
        return numberOf(*bits, MaxNumberWidth, NumberKind::Plain, Extent::Either);

    auto result = numberOf(*bits, operation.width, kind, operation.extent);
    result.carry = std::max(left.carry, right.carry);
    result.leastWidth = leastWidth;
    if (operation.width != NarrowWidth || kind != NumberKind::Plain)
        return result;
    // From here on the number may be one of 8 bytes: this is how clang extends one of 4 or less, without its
    // sign and with it. All 8 are known then, since a mask leaves none of the upper bits, and the sign gives
    // them.
    if (isMasked)
        return numberOf(*bits, MaxNumberWidth, kind, Extent::Either);
    if (isJoined && operation.extent == Extent::Exact)
        return numberOf(extended(*bits, NarrowWidth), MaxNumberWidth, kind, Extent::Either);
    return result;
}

NumberResult addOffset(Number const& number, uint64_t offset)
{
    return compute(Op::Plus, number, Number { .bits = offset }).transform([&](Number sum) {
        // Compared as the width has it: an offset beyond it carries as well.
        if (sum.bits < number.bits || sum.bits - number.bits != offset)
            sum.carry = Carry::Yes;
        return sum;
    });
}

NumberResult convert(Number const& number, uint8_t width, NumberKind kind)
{
    // clang converts from the type the number has. What it takes for one bit is 0 or 1; where there is more,
    // it has made one bit of a larger variable, and the expression is wrong.
    if (number.extent == Extent::Lost || number.leastWidth > width || (width == 1 && number.bits > 1))
        return std::unexpected { ErrorCode::BadForm };
    if (width <= number.width)
        return numberOf(number.bits, width, kind);
    switch (number.kind)
    {
        case NumberKind::Unsigned: return numberOf(number.bits, width, kind);
        case NumberKind::Signed:
            // As isNegatedBit() tells of version 4.
            if (number.width == 1 && number.bits == 1)
                return std::unexpected { ErrorCode::BadForm };
            return numberOf(signExtended(number), width, kind);
        default: return std::unexpected { ErrorCode::BadForm };
    }
}

uint64_t signExtended(Number const& number) noexcept
{
    return extended(number.bits, number.width);
}

} // namespace isoline::dwarf::detail
