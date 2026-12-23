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

    /// The error for a signed result of @p Integer that it does not hold.
    template <std::integral Integer>
    [[nodiscard]] Computed tooLarge()
    {
        constexpr auto Bits = std::numeric_limits<std::make_unsigned_t<Integer>>::digits;
        return refused(ExpressionErrorCode::Overflow,
                       Bits < 64 ? std::format("it has {} bits, write `ll` behind a number for 64", Bits)
                                 : std::format("it has {} bits", Bits));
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

    template <std::integral Left, std::integral Right>
    [[nodiscard]] std::partial_ordering orderOf(Left left, Right right) noexcept
    {
        if (std::cmp_less(left, right))
            return std::partial_ordering::less;
        return std::cmp_equal(left, right) ? std::partial_ordering::equivalent
                                           : std::partial_ordering::greater;
    }

    template <std::floating_point Left, std::floating_point Right>
    [[nodiscard]] std::partial_ordering orderOf(Left left, Right right) noexcept
    {
        return static_cast<double>(left) <=> static_cast<double>(right);
    }

    /// The order of what the two are, without rounding the integer.
    template <std::integral Integer, std::floating_point Real>
    [[nodiscard]] std::partial_ordering orderOf(Integer integer, Real number) noexcept
    {
        constexpr auto Beyond = 0x1p64;
        auto const real = static_cast<double>(number);
        if (std::isnan(real))
            return std::partial_ordering::unordered;
        if (real >= Beyond)
            return std::partial_ordering::less;
        if (real < -Beyond / 2)
            return std::partial_ordering::greater;
        auto const whole = std::trunc(real);
        auto const order = whole < 0 ? orderOf(integer, static_cast<int64_t>(whole))
                                     : orderOf(integer, static_cast<uint64_t>(whole));
        return std::is_eq(order) ? whole <=> real : order;
    }

    template <std::floating_point Real, std::integral Integer>
    [[nodiscard]] std::partial_ordering orderOf(Real number, Integer integer) noexcept
    {
        auto const order = orderOf(integer, number);
        if (std::is_lt(order))
            return std::partial_ordering::greater;
        return std::is_gt(order) ? std::partial_ordering::less : order;
    }

    /// Whether a number is less than 0.
    template <typename Type>
    [[nodiscard]] bool isNegative(Type value) noexcept
    {
        if constexpr (std::is_signed_v<Type>)
            return value < Type {};
        else
            return false;
    }

    /// The error for a negative number that C makes a @p Common, an unsigned type.
    template <std::unsigned_integral Common, std::integral Left, std::integral Right>
    [[nodiscard]] Computed mixedSigns(Left left, Right right)
    {
        auto const converted = isNegative(left) ? static_cast<Common>(left) : static_cast<Common>(right);
        return refused(ExpressionErrorCode::MixedSigns, std::format("it is {} there", converted));
    }

    /// Compares two numbers. C converts them to their common type before; where that changes the answer,
    /// there is none.
    template <typename Left, typename Right>
    [[nodiscard]] Computed compared(ComparisonRow const& row, Left left, Right right)
    {
        using Common = std::common_type_t<Left, Right>;
        auto const holds = row.holds(orderOf(left, right));
        auto const holdsInC = row.holds(orderOf(static_cast<Common>(left), static_cast<Common>(right)));
        if (holds == holdsInC)
            return Number { holds };
        if constexpr (std::unsigned_integral<Common>)
            return mixedSigns<Common>(left, right);
        else
            return refused(ExpressionErrorCode::RoundedInteger);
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
        return withPromoted(left, [&](auto leftValue) {
            return withPromoted(right, [&](auto rightValue) {
                return Computed { row.holds(orderOf(leftValue, rightValue)) };
            });
        });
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

    /// Divides two integers, of which the right one is not 0.
    template <std::integral Integer>
    [[nodiscard]] Computed divided(Operator op, Integer left, Integer right)
    {
        if constexpr (std::signed_integral<Integer>)
            if (left == std::numeric_limits<Integer>::min() && right == -1)
                return tooLarge<Integer>();
        return Number { op == Operator::Divide ? static_cast<Integer>(left / right)
                                               : static_cast<Integer>(left % right) };
    }

    /// Whether a sum, a difference or a product that wrapped is beyond a signed type.
    template <std::signed_integral Integer>
    [[nodiscard]] bool isBeyond(Operator op, Integer left, Integer right, Integer wrapped) noexcept
    {
        constexpr auto Least = std::numeric_limits<Integer>::min();
        if (op == Operator::Add)
            return right < 0 ? wrapped > left : wrapped < left;
        if (op == Operator::Subtract)
            return right < 0 ? wrapped < left : wrapped > left;
        if (left == 0 || right == 0)
            return false;
        if ((left == -1 && right == Least) || (right == -1 && left == Least))
            return true;
        return wrapped / right != left;
    }

    template <std::integral Integer>
    [[nodiscard]] Computed computed(Operator op, Integer left, Integer right)
    {
        // In 64 bits nothing is undefined, and the low bits are those of any narrower type.
        auto const leftBits = static_cast<uint64_t>(left);
        auto const rightBits = static_cast<uint64_t>(right);
        auto const wrappedUnlessBeyond = [&](uint64_t bits) -> Computed {
            auto const wrapped = static_cast<Integer>(bits);
            if constexpr (std::signed_integral<Integer>)
                if (isBeyond(op, left, right, wrapped))
                    return tooLarge<Integer>();
            return Number { wrapped };
        };
        switch (op)
        {
            case Operator::Add: return wrappedUnlessBeyond(leftBits + rightBits);
            case Operator::Subtract: return wrappedUnlessBeyond(leftBits - rightBits);
            case Operator::Multiply: return wrappedUnlessBeyond(leftBits * rightBits);
            case Operator::BitAnd: return Number { static_cast<Integer>(leftBits & rightBits) };
            case Operator::BitOr: return Number { static_cast<Integer>(leftBits | rightBits) };
            case Operator::BitXor: return Number { static_cast<Integer>(leftBits ^ rightBits) };
            default: break;
        }
        // Operator::Divide or Remainder: compute() has taken the others.
        if (right == 0)
            return refused(ExpressionErrorCode::DivisionByZero);
        return divided(op, left, right);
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

    /// Computes an operator that is no comparison of two promoted numbers.
    template <typename Left, typename Right>
    [[nodiscard]] Computed calculated(Operator op, Left left, Right right)
    {
        using Common = std::common_type_t<Left, Right>;
        if constexpr (std::integral<Common>)
        {
            if (op == Operator::ShiftLeft || op == Operator::ShiftRight)
                return shifted(op, left, right);
            // What wraps is the same for a negative number and the large one that C makes of it; a quotient
            // is not.
            if constexpr (std::unsigned_integral<Common>)
                if ((op == Operator::Divide || op == Operator::Remainder) && right != Right {}
                    && (isNegative(left) || isNegative(right)))
                    return mixedSigns<Common>(left, right);
        }
        return computed(op, static_cast<Common>(left), static_cast<Common>(right));
    }

} // namespace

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
    auto const comparison = std::ranges::find(Comparisons, op, &ComparisonRow::op);
    auto const isComparison = comparison != Comparisons.end();
    if (isAddress(left) || isAddress(right))
        return isComparison ? comparedAddress(*comparison, left, right) : refusedPointer();
    return withPromoted(left, [&](auto leftValue) {
        return withPromoted(right, [&](auto rightValue) {
            return isComparison ? compared(*comparison, leftValue, rightValue)
                                : calculated(op, leftValue, rightValue);
        });
    });
}

} // namespace isoline::symbols::detail
