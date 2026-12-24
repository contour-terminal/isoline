// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/ExpressionNumber.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <compare>
#include <concepts>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include <isoline/symbols/detail/ExpressionArithmetic.hpp>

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

    [[nodiscard]] Computed refusedPointer()
    {
        return refused(ExpressionErrorCode::PointerArithmetic, "an element is written `p[1]`");
    }

    /// Calls @p function with the number as C's operators take it: one that is narrower than an
    /// `int` is one. An Address is given as
    /// its bits; whoever may have one looks for it before.
    template <typename Function>
    [[nodiscard]] Computed withPromoted(Number const& number, Function const& function)
    {
        return std::visit(
            [&function]<typename Type>(Type value) -> Computed {
                if constexpr (std::is_same_v<Type, Address>)
                    return function(value.value);
                else
                    // The unary `+` of C++ is C's promotion.
                    return function(+value);
            },
            number);
    }

    /// An address, or an integer that is not negative, for a comparison of the two.
    [[nodiscard]] uint64_t bitsOf(Number const& number)
    {
        return std::visit(
            []<typename Type>(Type value) -> uint64_t {
                if constexpr (std::is_same_v<Type, Address>)
                    return value.value;
                else
                    return static_cast<uint64_t>(value);
            },
            number);
    }

    [[nodiscard]] Computed comparedAddress(ComparisonRow const& row, Number const& left, Number const& right)
    {
        auto const isSuitable = [](Number const& number) {
            return std::visit(
                []<typename Type>(Type value) -> std::expected<void, NumberError> {
                    if constexpr (std::floating_point<Type>)
                        return refused(ExpressionErrorCode::NeedsInteger);
                    else if constexpr (std::signed_integral<Type>)
                        // `p == -1` means the last address, whose width is not known here.
                        return value < 0
                                   ? std::expected<void, NumberError> { refused(
                                         ExpressionErrorCode::NegativeAddress, "write it as `0xffffffff`") }
                                   : std::expected<void, NumberError> {};
                    else
                        return {};
                },
                number);
        };
        for (auto const* const number: { &left, &right })
            if (auto const checked = isSuitable(*number); !checked)
                return std::unexpected { checked.error() };
        return Number { row.holds(bitsOf(left) <=> bitsOf(right)) };
    }

    template <std::floating_point Real>
    [[nodiscard]] Computed computed(Operator op, Real left, Real right)
    {
        switch (op)
        {
            case Operator::Add: return Number { left + right };
            case Operator::Subtract: return Number { left - right };
            case Operator::Multiply: return Number { left * right };
            case Operator::Divide:
                if (right == 0)
                    return refused(ExpressionErrorCode::DivisionByZero);
                return Number { left / right };
            // C has no `%` of them, and no operator for bits.
            default: return refused(ExpressionErrorCode::NeedsInteger);
        }
    }

    /// The error for a signed result that @p Integer does not hold.
    template <std::integral Integer>
    [[nodiscard]] Computed tooLarge()
    {
        constexpr auto Bits = std::numeric_limits<std::make_unsigned_t<Integer>>::digits;
        return refused(ExpressionErrorCode::Overflow,
                       Bits < 64 ? std::format("it has {} bits, write `ll` behind a number for 64", Bits)
                                 : std::format("it has {} bits", Bits));
    }

    template <std::integral Integer>
    [[nodiscard]] Computed computed(Operator op, Integer left, Integer right)
    {
        switch (op)
        {
            case Operator::Add:
            case Operator::Subtract:
            case Operator::Multiply:
                // C defines that an unsigned one wraps.
                if (std::signed_integral<Integer> && isBeyond(op, left, right))
                    return tooLarge<Integer>();
                return Number { wrapped(op, left, right) };
            case Operator::BitAnd: return Number { static_cast<Integer>(left & right) };
            case Operator::BitOr: return Number { static_cast<Integer>(left | right) };
            case Operator::BitXor: return Number { static_cast<Integer>(left ^ right) };
            default: break;
        }
        // Operator::Divide or Remainder: compute() has taken the others.
        if (right == 0)
            return refused(ExpressionErrorCode::DivisionByZero);
        if (isQuotientBeyond(left, right))
            return tooLarge<Integer>();
        return Number { static_cast<Integer>(op == Operator::Divide ? left / right : left % right) };
    }

    /// Shifts an integer. The result has its type, whatever that of @p count is.
    template <std::integral Integer, std::integral Count>
    [[nodiscard]] Computed shifted(Operator op, Integer value, Count count)
    {
        constexpr auto Bits = std::numeric_limits<std::make_unsigned_t<Integer>>::digits;
        if (std::cmp_less(count, 0) || std::cmp_greater_equal(count, Bits))
            return refused(ExpressionErrorCode::ShiftOutOfRange,
                           Bits < 64 ? std::format("it has {}, write `ll` behind a number for 64", Bits)
                                     : std::format("it has {}", Bits));
        auto const by = static_cast<uint32_t>(count);
        // A bit that leaves a signed one to the left is lost, as in C++ and Rust.
        if (op == Operator::ShiftLeft)
            return Number { static_cast<Integer>(static_cast<uint64_t>(value) << by) };
        // A negative one is filled up with its sign.
        return Number { static_cast<Integer>(value >> by) };
    }

    /// Computes an operator of two promoted numbers in their common type.
    /// @param comparison comparisonOf() @p op.
    template <typename Left, typename Right>
    [[nodiscard]] Computed computedAlike(Operator op,
                                         std::optional<ComparisonRow> const& comparison,
                                         Left left,
                                         Right right)
    {
        using Common = std::common_type_t<Left, Right>;
        // A shift alone has the type of its left side.
        if constexpr (std::integral<Common>)
            if (op == Operator::ShiftLeft || op == Operator::ShiftRight)
                return shifted(op, left, right);
        auto const commonLeft = static_cast<Common>(left);
        auto const commonRight = static_cast<Common>(right);
        return comparison.has_value() ? Computed { comparison->holds(commonLeft <=> commonRight) }
                                      : computed(op, commonLeft, commonRight);
    }

} // namespace

float nearestFloat(double value) noexcept
{
    constexpr auto Largest = double { std::numeric_limits<float>::max() };
    // The middle between the largest float and the next one there would be. `FLT_MAX` is written with nine
    // digits, which are above it.
    constexpr auto Bound = 0x1.ffffffp127;
    if (std::abs(value) >= Bound)
        return std::copysign(std::numeric_limits<float>::infinity(), value < 0 ? -1.0F : 1.0F);
    return static_cast<float>(std::clamp(value, -Largest, Largest));
}

Number numberOf(IntegerNode const& node, uint32_t addressBits)
{
    switch (node.suffix)
    {
        case IntegerSuffix::Signed8: return static_cast<int8_t>(node.bits);
        case IntegerSuffix::Unsigned8: return static_cast<uint8_t>(node.bits);
        case IntegerSuffix::Signed16: return static_cast<int16_t>(node.bits);
        case IntegerSuffix::Unsigned16: return static_cast<uint16_t>(node.bits);
        case IntegerSuffix::None:
        case IntegerSuffix::Wide: break;
    }
    switch (addressBits > 32 ? node.wideType : node.type)
    {
        case IntegerType::Signed32: return static_cast<int32_t>(node.bits);
        case IntegerType::Unsigned32: return static_cast<uint32_t>(node.bits);
        case IntegerType::Signed64: return std::bit_cast<int64_t>(node.bits);
        case IntegerType::Unsigned64: break;
    }
    return node.bits;
}

Number numberOf(RealNode const& node)
{
    if (node.precision == RealPrecision::Single)
        return nearestFloat(node.value);
    return node.value;
}

bool isTrue(Number const& number)
{
    return std::visit(
        []<typename Type>(Type value) {
            if constexpr (std::is_same_v<Type, Address>)
                return value.value != 0;
            else
                return value != Type {};
        },
        number);
}

std::optional<std::strong_ordering> orderByValue(Number const& left, Number const& right)
{
    return std::visit(
        []<typename Left, typename Right>(Left leftValue,
                                          Right rightValue) -> std::optional<std::strong_ordering> {
            if constexpr (std::integral<Left> && std::integral<Right>)
            {
                // Promoted, as std::cmp_less takes no `bool`.
                if (std::cmp_less(+leftValue, +rightValue))
                    return std::strong_ordering::less;
                return std::cmp_equal(+leftValue, +rightValue) ? std::strong_ordering::equal
                                                               : std::strong_ordering::greater;
            }
            else
                return std::nullopt;
        },
        left,
        right);
}

std::expected<Number, NumberError> compute(Operator op, Number const& operand)
{
    if (op == Operator::Not)
        return Number { !isTrue(operand) };
    if (isAddress(operand))
        return refusedPointer();
    return withPromoted(operand, [op]<typename Type>(Type value) -> Computed {
        if constexpr (std::floating_point<Type>)
            return op == Operator::Negate ? Computed { Number { -value } }
                                          : Computed { refused(ExpressionErrorCode::NeedsInteger) };
        else
            return op == Operator::Negate ? computed(Operator::Subtract, Type {}, value)
                                          : Computed { Number { static_cast<Type>(~value) } };
    });
}

std::expected<Number, NumberError> compute(Operator op, Number const& left, Number const& right)
{
    if (op == Operator::LogicalOr)
        return Number { isTrue(left) || isTrue(right) };
    if (op == Operator::LogicalAnd)
        return Number { isTrue(left) && isTrue(right) };
    auto const comparison = comparisonOf(op);
    if (isAddress(left) || isAddress(right))
        return comparison.has_value() ? comparedAddress(*comparison, left, right) : refusedPointer();
    return withPromoted(left, [&](auto leftValue) {
        return withPromoted(
            right, [&](auto rightValue) { return computedAlike(op, comparison, leftValue, rightValue); });
    });
}

} // namespace isoline::symbols::detail
