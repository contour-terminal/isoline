// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/ExpressionNumber.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <compare>
#include <concepts>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace isoline::symbols::detail
{

namespace
{

    using Computed = std::expected<Number, NumberError>;

    [[nodiscard]] std::unexpected<NumberError> refused(ExpressionErrorCode code, std::string detail = {})
    {
        return std::unexpected { NumberError { .code = code, .detail = std::move(detail) } };
    }

    [[nodiscard]] bool isAddress(Number const& number) noexcept
    {
        return std::holds_alternative<Address>(number);
    }

    [[nodiscard]] bool isReal(Number const& number) noexcept
    {
        return std::holds_alternative<float>(number) || std::holds_alternative<double>(number);
    }

    /// Whether a number is an integer, or a bool, that is less than 0.
    [[nodiscard]] bool isNegativeInteger(Number const& number) noexcept
    {
        auto const* const integer = std::get_if<int64_t>(&number);
        return integer != nullptr && *integer < 0;
    }

    /// The bits of an integer or an address, as C converts it to a uint64_t. A real number has none here.
    [[nodiscard]] uint64_t bitsOf(Number const& number)
    {
        return std::visit(
            []<typename Type>(Type value) -> uint64_t {
                if constexpr (std::is_same_v<Type, Address>)
                    return value.value;
                else if constexpr (std::integral<Type>)
                    return static_cast<uint64_t>(value);
                else
                    return 0;
            },
            number);
    }

    /// A number as a real one.
    template <std::floating_point Real>
    [[nodiscard]] Real realOf(Number const& number)
    {
        return std::visit(
            []<typename Type>(Type value) -> Real {
                if constexpr (std::is_same_v<Type, Address>)
                    return static_cast<Real>(value.value);
                else
                    return static_cast<Real>(value);
            },
            number);
    }

    /// An integer of the type that @p left and @p right give together.
    [[nodiscard]] Number integerLike(Number const& left, Number const& right, uint64_t bits)
    {
        auto const isUnsigned =
            std::holds_alternative<uint64_t>(left) || std::holds_alternative<uint64_t>(right);
        return isUnsigned ? Number { bits } : Number { std::bit_cast<int64_t>(bits) };
    }

    /// An operator that is the same for signed and unsigned integers, as it wraps.
    struct WrappingRow
    {
        Operator op;
        uint64_t (*compute)(uint64_t, uint64_t) noexcept;
    };

    constexpr auto WrappingOperators = std::to_array<WrappingRow>({
        { .op = Operator::Add,
          .compute = [](uint64_t left, uint64_t right) noexcept { return left + right; } },
        { .op = Operator::Subtract,
          .compute = [](uint64_t left, uint64_t right) noexcept { return left - right; } },
        { .op = Operator::Multiply,
          .compute = [](uint64_t left, uint64_t right) noexcept { return left * right; } },
        { .op = Operator::BitAnd,
          .compute = [](uint64_t left, uint64_t right) noexcept { return left & right; } },
        { .op = Operator::BitOr,
          .compute = [](uint64_t left, uint64_t right) noexcept { return left | right; } },
        { .op = Operator::BitXor,
          .compute = [](uint64_t left, uint64_t right) noexcept { return left ^ right; } },
    });

    /// What a comparison says of how its operands are ordered. Those of a NaN are not.
    struct ComparisonRow
    {
        Operator op;
        bool (*holds)(std::partial_ordering) noexcept;
    };

    constexpr auto Comparisons = std::to_array<ComparisonRow>({
        { .op = Operator::Equal,
          .holds = [](std::partial_ordering order) noexcept { return std::is_eq(order); } },
        { .op = Operator::NotEqual,
          .holds = [](std::partial_ordering order) noexcept { return std::is_neq(order); } },
        { .op = Operator::Less,
          .holds = [](std::partial_ordering order) noexcept { return std::is_lt(order); } },
        { .op = Operator::LessEqual,
          .holds = [](std::partial_ordering order) noexcept { return std::is_lteq(order); } },
        { .op = Operator::Greater,
          .holds = [](std::partial_ordering order) noexcept { return std::is_gt(order); } },
        { .op = Operator::GreaterEqual,
          .holds = [](std::partial_ordering order) noexcept { return std::is_gteq(order); } },
    });

    /// Compares two integers by what they are.
    [[nodiscard]] std::partial_ordering orderOfIntegers(Number const& left, Number const& right)
    {
        auto const isLeftNegative = isNegativeInteger(left);
        auto const isRightNegative = isNegativeInteger(right);
        if (isLeftNegative != isRightNegative)
            return isLeftNegative ? std::partial_ordering::less : std::partial_ordering::greater;
        // Of two negative ones, too, the larger has the larger bits.
        return bitsOf(left) <=> bitsOf(right);
    }

    /// Compares an integer with a real number by what they are, without rounding the integer.
    [[nodiscard]] std::partial_ordering orderOfIntegerAndReal(Number const& integer, double real)
    {
        constexpr auto Beyond = 0x1p64;
        if (std::isnan(real))
            return std::partial_ordering::unordered;
        if (real >= Beyond)
            return std::partial_ordering::less;
        if (real < -Beyond / 2)
            return std::partial_ordering::greater;
        auto const whole = std::trunc(real);
        auto const order = orderOfIntegers(integer,
                                           whole < 0 ? Number { static_cast<int64_t>(whole) }
                                                     : Number { static_cast<uint64_t>(whole) });
        return std::is_eq(order) ? whole <=> real : order;
    }

    /// The order with the operands exchanged.
    [[nodiscard]] std::partial_ordering reversed(std::partial_ordering order) noexcept
    {
        if (std::is_lt(order))
            return std::partial_ordering::greater;
        return std::is_gt(order) ? std::partial_ordering::less : order;
    }

    [[nodiscard]] std::partial_ordering orderOf(Number const& left, Number const& right)
    {
        if (isReal(left) && isReal(right))
            return realOf<double>(left) <=> realOf<double>(right);
        if (isReal(right))
            return orderOfIntegerAndReal(left, realOf<double>(right));
        if (isReal(left))
            return reversed(orderOfIntegerAndReal(right, realOf<double>(left)));
        return orderOfIntegers(left, right);
    }

    [[nodiscard]] Computed compared(ComparisonRow const& row, Number const& left, Number const& right)
    {
        if (isAddress(left) || isAddress(right))
        {
            if (isReal(left) || isReal(right))
                return refused(ExpressionErrorCode::NeedsInteger);
            // `p == -1` means the last address, whose width is not known here.
            if (isNegativeInteger(left) || isNegativeInteger(right))
                return refused(ExpressionErrorCode::NegativeAddress, "write it as `0xffffffff`");
        }
        return row.holds(orderOf(left, right));
    }

    template <std::floating_point Real>
    [[nodiscard]] Computed computedReal(Operator op, Number const& leftNumber, Number const& rightNumber)
    {
        auto const left = realOf<Real>(leftNumber);
        auto const right = realOf<Real>(rightNumber);
        switch (op)
        {
            case Operator::Add: return left + right;
            case Operator::Subtract: return left - right;
            case Operator::Multiply: return left * right;
            case Operator::Divide:
                if (right == 0)
                    return refused(ExpressionErrorCode::DivisionByZero);
                return left / right;
            // C has no `%` of them, and no operator for bits.
            default: return refused(ExpressionErrorCode::NeedsInteger);
        }
    }

    [[nodiscard]] Computed shifted(Operator op, Number const& left, Number const& right)
    {
        constexpr auto Bits = uint64_t { std::numeric_limits<uint64_t>::digits };
        auto const count = bitsOf(right);
        // A negative count has large bits.
        if (count >= Bits)
            return refused(ExpressionErrorCode::ShiftOutOfRange);
        if (op == Operator::ShiftLeft)
            return integerLike(left, left, bitsOf(left) << count);
        // One with a sign is filled up with it.
        if (auto const* const integer = std::get_if<int64_t>(&left))
            return Number { *integer >> count };
        return integerLike(left, left, bitsOf(left) >> count);
    }

    [[nodiscard]] Computed divided(Operator op, Number const& left, Number const& right)
    {
        auto const divisor = bitsOf(right);
        if (divisor == 0)
            return refused(ExpressionErrorCode::DivisionByZero);
        auto const isDivision = op == Operator::Divide;
        if (!isNegativeInteger(left) && !isNegativeInteger(right))
            return integerLike(left, right, isDivision ? bitsOf(left) / divisor : bitsOf(left) % divisor);
        // C makes the negative one a large number, which depends on how many bits it has.
        if (std::holds_alternative<uint64_t>(left) || std::holds_alternative<uint64_t>(right))
            return refused(ExpressionErrorCode::MixedSigns);
        auto const numerator = std::bit_cast<int64_t>(bitsOf(left));
        auto const denominator = std::bit_cast<int64_t>(divisor);
        // The least integer divided by -1 is beyond the largest, and wraps.
        if (denominator == -1)
            return isDivision ? integerLike(left, right, 0 - bitsOf(left)) : Number { int64_t { 0 } };
        return Number { isDivision ? numerator / denominator : numerator % denominator };
    }

    [[nodiscard]] Computed refusedPointer()
    {
        return refused(ExpressionErrorCode::PointerArithmetic, "an element is written `p[1]`");
    }

} // namespace

bool isTrue(Number const& number)
{
    return isReal(number) ? realOf<double>(number) != 0 : bitsOf(number) != 0;
}

std::expected<Number, NumberError> compute(Operator op, Number const& operand)
{
    if (op == Operator::Not)
        return !isTrue(operand);
    if (isAddress(operand))
        return refusedPointer();
    if (op == Operator::Complement)
        return isReal(operand) ? Computed { refused(ExpressionErrorCode::NeedsInteger) }
                               : integerLike(operand, operand, ~bitsOf(operand));
    if (auto const* const single = std::get_if<float>(&operand))
        return -*single;
    if (auto const* const real = std::get_if<double>(&operand))
        return -*real;
    return integerLike(operand, operand, 0 - bitsOf(operand));
}

std::expected<Number, NumberError> compute(Operator op, Number const& left, Number const& right)
{
    if (op == Operator::LogicalOr)
        return isTrue(left) || isTrue(right);
    if (op == Operator::LogicalAnd)
        return isTrue(left) && isTrue(right);
    auto const comparison = std::ranges::find(Comparisons, op, &ComparisonRow::op);
    if (comparison != Comparisons.end())
        return compared(*comparison, left, right);
    if (isAddress(left) || isAddress(right))
        return refusedPointer();
    if (isReal(left) || isReal(right))
    {
        auto const isDouble = std::holds_alternative<double>(left) || std::holds_alternative<double>(right);
        return isDouble ? computedReal<double>(op, left, right) : computedReal<float>(op, left, right);
    }
    auto const wrapping = std::ranges::find(WrappingOperators, op, &WrappingRow::op);
    if (wrapping != WrappingOperators.end())
        return integerLike(left, right, wrapping->compute(bitsOf(left), bitsOf(right)));
    if (op == Operator::ShiftLeft || op == Operator::ShiftRight)
        return shifted(op, left, right);
    return divided(op, left, right);
}

} // namespace isoline::symbols::detail
