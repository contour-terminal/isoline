// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/ExpressionNumber.hpp>

#include <algorithm>
#include <array>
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

    /// Calls @p function with the number as C's operators take it: a bool is an `int`. An Address is given as
    /// its bits; whoever may have one looks for it before.
    template <typename Function>
    [[nodiscard]] Computed withPromoted(Number const& number, Function const& function)
    {
        return std::visit(
            [&function]<typename Type>(Type value) -> Computed {
                if constexpr (std::is_same_v<Type, Address>)
                    return function(value.value);
                else if constexpr (std::is_same_v<Type, bool>)
                    return function(static_cast<int32_t>(value));
                else
                    return function(value);
            },
            number);
    }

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

    /// Whether a sum, a difference or a product that wrapped is beyond its type. An unsigned one never is.
    template <std::integral Integer>
    [[nodiscard]] bool isBeyond(Operator op, Integer left, Integer right, Integer wrapped) noexcept
    {
        if constexpr (std::signed_integral<Integer>)
        {
            constexpr auto Least = std::numeric_limits<Integer>::min();
            if (op == Operator::Add)
                return right < 0 ? wrapped > left : wrapped < left;
            if (op == Operator::Subtract)
                return right < 0 ? wrapped < left : wrapped > left;
            // A product: divided by one of its factors it is the other one.
            if (left == 0 || right == 0)
                return false;
            return (right == -1 && left == Least) || wrapped / right != left;
        }
        else
            return false;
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
        // In 64 bits without a sign nothing is undefined, and the low bits are those of any narrower type.
        auto const leftBits = static_cast<uint64_t>(left);
        auto const rightBits = static_cast<uint64_t>(right);
        auto const checked = [&](uint64_t bits) {
            auto const wrapped = static_cast<Integer>(bits);
            return isBeyond(op, left, right, wrapped) ? tooLarge<Integer>() : Computed { Number { wrapped } };
        };
        switch (op)
        {
            case Operator::Add: return checked(leftBits + rightBits);
            case Operator::Subtract: return checked(leftBits - rightBits);
            case Operator::Multiply: return checked(leftBits * rightBits);
            case Operator::BitAnd: return Number { static_cast<Integer>(leftBits & rightBits) };
            case Operator::BitOr: return Number { static_cast<Integer>(leftBits | rightBits) };
            case Operator::BitXor: return Number { static_cast<Integer>(leftBits ^ rightBits) };
            default: break;
        }
        // Operator::Divide or Remainder: compute() has taken the others.
        if (right == 0)
            return refused(ExpressionErrorCode::DivisionByZero);
        // The least integer divided by -1 is beyond the largest, and its remainder is no more defined.
        if constexpr (std::signed_integral<Integer>)
            if (right == -1 && left == std::numeric_limits<Integer>::min())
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
    /// @param comparison Its row, if it is a comparison; else null.
    template <typename Left, typename Right>
    [[nodiscard]] Computed computedAlike(Operator op, ComparisonRow const* comparison, Left left, Right right)
    {
        using Common = std::common_type_t<Left, Right>;
        // A shift alone has the type of its left side.
        if constexpr (std::integral<Common>)
            if (op == Operator::ShiftLeft || op == Operator::ShiftRight)
                return shifted(op, left, right);
        auto const commonLeft = static_cast<Common>(left);
        auto const commonRight = static_cast<Common>(right);
        return comparison != nullptr ? Computed { comparison->holds(commonLeft <=> commonRight) }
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
    auto const row = std::ranges::find(Comparisons, op, &ComparisonRow::op);
    auto const* const comparison = row != Comparisons.end() ? &*row : nullptr;
    if (isAddress(left) || isAddress(right))
        return comparison != nullptr ? comparedAddress(*comparison, left, right) : refusedPointer();
    return withPromoted(left, [&](auto leftValue) {
        return withPromoted(
            right, [&](auto rightValue) { return computedAlike(op, comparison, leftValue, rightValue); });
    });
}

} // namespace isoline::symbols::detail
