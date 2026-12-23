// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/detail/Number.hpp>

#include <cstdint>
#include <expected>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Error.hpp>

namespace isoline::dwarf::detail
{

namespace
{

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

    /// Computes with numbers of one width and kind.
    [[nodiscard]] BitsResult computeIn(Op op, uint64_t left, uint64_t right, uint8_t width, NumberKind kind)
    {
        left = truncated(left, width);
        right = truncated(right, width);
        auto const as = [&](Reading reading) {
            return computeAs(op, left, right, width, reading).transform([&](uint64_t bits) {
                return truncated(bits, width);
            });
        };
        if (kind == NumberKind::Unsigned)
            return as(Reading::Unsigned);
        auto const result = as(Reading::Signed);
        // DWARF has DW_OP_div divide numbers with a sign, and clang writes it for those alone. But for
        // DW_OP_mod DWARF and clang differ on the sign, and clang writes one comparison for both signs.
        if (kind == NumberKind::Signed || op == Op::Div || result == as(Reading::Unsigned))
            return result;
        return std::unexpected { ErrorCode::BadForm };
    }

    /// The kind of the result of two numbers that are not both literal.
    [[nodiscard]] NumberKind kindOf(NumberKind left, NumberKind right) noexcept
    {
        if (left == NumberKind::Literal)
            return right;
        return right == NumberKind::Literal || left == right ? left : NumberKind::Plain;
    }

    /// Computes with two numbers that are both literal.
    [[nodiscard]] NumberResult computeLiterals(Op op, uint64_t left, uint64_t right, uint8_t addressWidth)
    {
        auto const wide = computeIn(op, left, right, MaxNumberWidth, NumberKind::Literal);
        auto const narrow = computeIn(op, left, right, addressWidth, NumberKind::Literal);
        if (!narrow.has_value())
            return std::unexpected { narrow.error() };
        // DWARF computes in the width of an address. Where that is what the wide result begins with, all of
        // it is known.
        if (wide.has_value() && truncated(*wide, addressWidth) == *narrow)
            return numberOf(*wide, MaxNumberWidth, NumberKind::Literal);
        if (isComparison(op))
            return std::unexpected { ErrorCode::BadForm };
        return numberOf(*narrow, addressWidth, NumberKind::Plain);
    }

} // namespace

Number numberOf(uint64_t bits, uint8_t width, NumberKind kind) noexcept
{
    return Number { .bits = truncated(bits, width), .width = width, .kind = kind };
}

NumberResult compute(Op op, Number const& left, Number const& right, uint8_t addressWidth)
{
    auto const isLeftLiteral = left.kind == NumberKind::Literal;
    auto const isRightLiteral = right.kind == NumberKind::Literal;
    if (isLeftLiteral && isRightLiteral)
        return computeLiterals(op, left.bits, right.bits, addressWidth);
    if (!isLeftLiteral && !isRightLiteral && left.width != right.width)
        return std::unexpected { ErrorCode::BadForm };
    auto const width = isLeftLiteral ? right.width : left.width;
    auto const kind = kindOf(left.kind, right.kind);
    return computeIn(op, left.bits, right.bits, width, kind).transform([&](uint64_t bits) {
        return isComparison(op) ? numberOf(bits, MaxNumberWidth, NumberKind::Literal)
                                : numberOf(bits, width, kind);
    });
}

NumberResult convert(Number const& number, uint8_t width, NumberKind kind)
{
    if (width <= number.width)
        return numberOf(number.bits, width, kind);
    switch (number.kind)
    {
        case NumberKind::Unsigned: return numberOf(number.bits, width, kind);
        case NumberKind::Signed: return numberOf(signExtended(number), width, kind);
        default: return std::unexpected { ErrorCode::BadForm };
    }
}

uint64_t signExtended(Number const& number) noexcept
{
    return extended(number.bits, number.width);
}

} // namespace isoline::dwarf::detail
