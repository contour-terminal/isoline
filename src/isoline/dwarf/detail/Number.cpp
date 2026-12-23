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

    /// Whether @p op gives @p wide in 8 bytes and the low half of it in 4.
    [[nodiscard]] bool isSameNarrow(Op op, uint64_t left, uint64_t right, uint64_t wide)
    {
        return !readsAllBits(op) || computeIn(op, left, right, NarrowWidth) == truncated(wide, NarrowWidth);
    }

    /// Whether a number of @p width can be computed with together with @p number: any but a literal that is
    /// not the extension of one so wide.
    [[nodiscard]] bool fits(Number const& number, uint8_t width) noexcept
    {
        auto const low = truncated(number.bits, width);
        return number.kind != NumberKind::Literal || number.bits == low
               || number.bits == extended(low, width);
    }

    /// Whether a comparison gives @p result at every width the program may compare in, down to one byte.
    [[nodiscard]] bool holdsNarrowed(Op op, Number const& left, Number const& right, uint64_t result)
    {
        return std::ranges::all_of(std::array { uint8_t { 8 }, uint8_t { 16 }, NarrowWidth },
                                   [&](uint8_t width) {
                                       return !fits(left, width) || !fits(right, width)
                                              || computeIn(op, left.bits, right.bits, width) == result;
                                   });
    }

    /// Whether only numbers of 8 bytes are computed with like this.
    [[nodiscard]] bool isMeantWide(Op op, Number const& left, Number const& right) noexcept
    {
        return !fits(left, NarrowWidth) || !fits(right, NarrowWidth)
               || (isShift(op) && right.bits >= NarrowWidth);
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

} // namespace

Number numberOf(uint64_t bits, uint8_t width, NumberKind kind, Extent extent) noexcept
{
    return Number { .bits = truncated(bits, width), .width = width, .kind = kind, .extent = extent };
}

NumberResult compute(Op op, Number const& left, Number const& right, Narrowing narrowing)
{
    auto const common = commonOf(left, right);
    if (!common.has_value() || (op == Op::Mul && isFailedExtension(left, right)))
        return std::unexpected { ErrorCode::BadForm };
    auto [width, extent] = *common;
    auto const isWide = isMeantWide(op, left, right);
    if (width == NarrowWidth && isWide)
        extent = Extent::Lost;
    if (readsAllBits(op) && (extent == Extent::Unstated || extent == Extent::Lost))
        return std::unexpected { ErrorCode::BadForm };

    auto const isMasked = op == Op::And && (isMask(left) || isMask(right));
    auto const isJoined =
        op == Op::Or && left.kind != NumberKind::Literal && right.kind != NumberKind::Literal;
    auto const bits = computeIn(op, left.bits, right.bits, width);
    if (!bits.has_value())
        return std::unexpected { bits.error() };
    if (extent == Extent::Either && !isWide && !isSameNarrow(op, left.bits, right.bits, *bits))
        extent = Extent::OnlyWide;
    // Where such a number is compared or, by a mask or its sign, extended, it may have been one of 4 bytes,
    // and nothing behind that tells.
    if (extent == Extent::OnlyWide && (isComparison(op) || isMasked || isJoined))
        return std::unexpected { ErrorCode::BadForm };
    if (isComparison(op))
    {
        if (narrowing == Narrowing::Unstated && !holdsNarrowed(op, left, right, *bits))
            return std::unexpected { ErrorCode::BadForm };
        return numberOf(*bits, MaxNumberWidth, NumberKind::Plain, Extent::Either);
    }

    auto kind = kindOf(left.kind, right.kind);
    // What is computed is no literal any more, since it may have overflowed; but ~0 is written like this.
    if (kind == NumberKind::Literal && op != Op::Not)
        kind = NumberKind::Plain;
    auto result = numberOf(*bits, width, kind, extent);
    result.carry = std::max(left.carry, right.carry);
    if (width != NarrowWidth || kind != NumberKind::Plain)
        return result;
    // From here on the number may be one of 8 bytes: this is how clang extends one of 4 or less, without its
    // sign and with it. All 8 are known then, since a mask leaves none of the upper bits, and the sign gives
    // them.
    if (isMasked)
        result = numberOf(*bits, MaxNumberWidth, kind, Extent::Either);
    else if (isJoined && extent == Extent::Exact)
        result = numberOf(extended(*bits, width), MaxNumberWidth, kind, Extent::Either);
    return result;
}

NumberResult addOffset(Number const& number, uint64_t offset)
{
    return compute(Op::Plus, number, Number { .bits = offset }, Narrowing::Stated).transform([&](Number sum) {
        // Compared as the width has it: an offset beyond it carries as well.
        if (sum.bits < number.bits || sum.bits - number.bits != offset)
            sum.carry = Carry::Yes;
        return sum;
    });
}

NumberResult convert(Number const& number, uint8_t width, NumberKind kind)
{
    if (number.extent == Extent::Lost || number.extent == Extent::OnlyWide)
        return std::unexpected { ErrorCode::BadForm };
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
