// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/ExpressionRust.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <compare>
#include <concepts>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include <isoline/symbols/detail/ExpressionArithmetic.hpp>
#include <isoline/symbols/detail/ExpressionTokens.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// The types of a Number, in its order, as Rust calls them.
    constexpr auto TypeNames = std::to_array<std::string_view>(
        { "bool", "i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "f32", "f64", "a pointer" });
    static_assert(TypeNames.size() == std::variant_size_v<Number>);

    /// The name of a number's type, in backquotes.
    [[nodiscard]] std::string typeNameOf(Number const& number)
    {
        return inBackquotes(TypeNames[number.index()]);
    }

    template <typename Type>
    constexpr auto IsInteger = std::integral<Type> && !std::same_as<Type, bool>;

    [[nodiscard]] bool isShift(Operator op) noexcept
    {
        return op == Operator::ShiftLeft || op == Operator::ShiftRight;
    }

    /// Shifts an integer; nothing where the type has no such bit.
    template <std::integral Integer>
    [[nodiscard]] std::optional<Integer> shifted(Operator op, Integer value, Number const& count)
    {
        constexpr auto Bits = std::numeric_limits<std::make_unsigned_t<Integer>>::digits;
        auto const by = std::visit(
            []<typename Type>(Type number) -> std::optional<int> {
                if constexpr (IsInteger<Type>)
                    if (std::cmp_greater_equal(number, 0) && std::cmp_less(number, Bits))
                        return static_cast<int>(number);
                return std::nullopt;
            },
            count);
        if (!by.has_value())
            return std::nullopt;
        // Bits that leave it are lost without a word, in Rust, too.
        return op == Operator::ShiftLeft ? static_cast<Integer>(static_cast<uint64_t>(+value) << *by)
                                         : static_cast<Integer>(value >> *by);
    }

    using Outcome = std::expected<Number, NumberError>;

    [[nodiscard]] std::unexpected<NumberError> noNumber(ExpressionErrorCode code, std::string detail = {})
    {
        return std::unexpected { NumberError { .code = code, .detail = std::move(detail) } };
    }

    /// The error for an operator that the type of @p operand has not.
    [[nodiscard]] Outcome noOperator(Operator op, Number const& operand)
    {
        return noNumber(ExpressionErrorCode::MixedTypes,
                        std::format("{} has no `{}`", typeNameOf(operand), rowOf(op).text));
    }

    /// Computes an operator of two bools that is no comparison.
    [[nodiscard]] Outcome computeAlike(Operator op, bool left, bool right)
    {
        switch (op)
        {
            case Operator::BitAnd: return Number { left && right };
            case Operator::BitOr: return Number { left || right };
            case Operator::BitXor: return Number { left != right };
            default: return noOperator(op, left);
        }
    }

    /// The same of two real numbers.
    template <std::floating_point Real>
    [[nodiscard]] Outcome computeAlike(Operator op, Real left, Real right)
    {
        switch (op)
        {
            case Operator::Add: return Number { left + right };
            case Operator::Subtract: return Number { left - right };
            case Operator::Multiply: return Number { left * right };
            // By 0 it is an infinity or a NaN.
            case Operator::Divide: return Number { left / right };
            case Operator::Remainder: return Number { std::fmod(left, right) };
            default: return noOperator(op, left);
        }
    }

    /// The same of two integers. Shifts are not among them.
    template <std::integral Integer>
    [[nodiscard]] Outcome computeAlike(Operator op, Integer left, Integer right)
    {
        auto const tooLarge = [left] {
            return noNumber(ExpressionErrorCode::Overflow, std::format("it is {}", typeNameOf(left)));
        };
        switch (op)
        {
            case Operator::Add:
            case Operator::Subtract:
            case Operator::Multiply:
                if (isBeyond(op, left, right))
                    return tooLarge();
                return Number { wrapped(op, left, right) };
            case Operator::BitAnd: return Number { static_cast<Integer>(left & right) };
            case Operator::BitOr: return Number { static_cast<Integer>(left | right) };
            case Operator::BitXor: return Number { static_cast<Integer>(left ^ right) };
            default: break;
        }
        if (right == 0)
            return noNumber(ExpressionErrorCode::DivisionByZero);
        if (isQuotientBeyond(left, right))
            return tooLarge();
        return Number { static_cast<Integer>(op == Operator::Divide ? left / right : left % right) };
    }

    /// Shifts a number by one of any integer type.
    [[nodiscard]] Outcome computeShift(Operator op, Number const& left, Number const& count)
    {
        return std::visit(
            [&]<typename Type>(Type value) -> Outcome {
                if constexpr (IsInteger<Type>)
                {
                    auto const result = shifted(op, value, count);
                    return result.has_value() ? Outcome { Number { *result } }
                                              : noNumber(ExpressionErrorCode::ShiftOutOfRange,
                                                         std::format("it is {}", typeNameOf(left)));
                }
                else
                    return noOperator(op, left);
            },
            left);
    }

    /// Computes an infix operator of two numbers whose types are known.
    [[nodiscard]] Outcome computeKnown(Operator op, Number const& left, Number const& right)
    {
        // Addresses are compared as in C.
        if (std::holds_alternative<Address>(left) || std::holds_alternative<Address>(right))
            return detail::compute(op, left, right);
        if (isShift(op))
            return computeShift(op, left, right);
        if (left.index() != right.index())
            return noNumber(ExpressionErrorCode::MixedTypes,
                            std::format("{} and {}", typeNameOf(left), typeNameOf(right)));
        return std::visit(
            [&]<typename Type>(Type value) -> Outcome {
                if constexpr (std::same_as<Type, Address>)
                    return noOperator(op, left);
                else
                {
                    auto const other = std::get<Type>(right);
                    auto const comparison = comparisonOf(op);
                    return comparison.has_value() ? Outcome { Number { comparison->holds(value <=> other) } }
                                                  : computeAlike(op, value, other);
                }
            },
            left);
    }

} // namespace

RustReading::RustReading(ExpressionTree const& tree, uint32_t addressBits):
    _tree { tree }, _addressBits { addressBits }, _readings(tree.nodes.size())
{
}

void RustReading::set(NodeIndex node, Number const& number)
{
    _readings[node] = { .state = State::Known, .number = number };
}

std::expected<void, ExpressionError> RustReading::compute(NodeIndex node)
{
    auto reading = std::visit(
        [&]<typename Node>(Node const& content) -> std::expected<Reading, ExpressionError> {
            if constexpr (std::same_as<Node, IntegerNode> || std::same_as<Node, RealNode>
                          || std::same_as<Node, UnaryNode> || std::same_as<Node, BinaryNode>)
                return read(node, content);
            else
                return Reading {};
        },
        _tree.nodes[node].content);
    if (!reading)
        return std::unexpected { std::move(reading.error()) };
    _readings[node] = *reading;
    return {};
}

std::expected<Number, ExpressionError> RustReading::numberOf(NodeIndex node) const
{
    if (_readings[node].state == State::None)
        return refused(ExpressionErrorCode::NoNumber, node);
    return numberLike(node,
                      _readings[node].state == State::OpenReal ? Number { 0.0 } : Number { int32_t { 0 } });
}

std::expected<bool, ExpressionError> RustReading::truthOf(NodeIndex node) const
{
    auto const& reading = _readings[node];
    auto const* const truth = reading.state == State::Known ? std::get_if<bool>(&reading.number) : nullptr;
    if (truth == nullptr)
        return refused(
            ExpressionErrorCode::NoTruth,
            node,
            std::format("write {}",
                        inBackquotes(std::format("({} != 0)", partOf(_tree.text, _tree.nodes[node].range)))));
    return *truth;
}

std::expected<RustReading::Reading, ExpressionError> RustReading::read(NodeIndex /*index*/,
                                                                       IntegerNode const& node) const
{
    if (node.suffix == IntegerSuffix::None)
        return Reading { .state = State::OpenInteger };
    return Reading { .state = State::Known, .number = detail::numberOf(node, _addressBits) };
}

std::expected<RustReading::Reading, ExpressionError> RustReading::read(NodeIndex /*index*/,
                                                                       RealNode const& node) const
{
    if (node.precision == RealPrecision::Unstated)
        return Reading { .state = State::OpenReal };
    return Reading { .state = State::Known, .number = detail::numberOf(node) };
}

std::expected<RustReading::Reading, ExpressionError> RustReading::read(NodeIndex index,
                                                                       UnaryNode const& node) const
{
    auto const& operand = _readings[node.operand];
    if (operand.state != State::Known)
        return Reading { .state = operand.state };
    return unary(index, node.op, operand.number).transform([](Number const& number) {
        return Reading { .state = State::Known, .number = number };
    });
}

std::expected<RustReading::Reading, ExpressionError> RustReading::read(NodeIndex index,
                                                                       BinaryNode const& node) const
{
    auto const& left = _readings[node.left];
    auto const& right = _readings[node.right];
    if (left.state == State::None || right.state == State::None)
        return Reading {};
    auto const isLeftOpen = left.state != State::Known;
    auto const isRightOpen = right.state != State::Known;
    // What a shift is by has a type of its own.
    if (isLeftOpen && isShift(node.op))
        return Reading { .state = left.state };
    if (isLeftOpen && isRightOpen && !comparisonOf(node.op))
    {
        if (left.state != right.state)
            return refused(ExpressionErrorCode::MixedTypes, index, "write a fraction, as in `1.0`");
        return Reading { .state = left.state };
    }
    auto const leftNumber =
        isLeftOpen && !isRightOpen ? numberLike(node.left, right.number) : numberOf(node.left);
    if (!leftNumber)
        return std::unexpected { leftNumber.error() };
    auto const rightNumber = isRightOpen && !isShift(node.op) && !isLeftOpen
                                 ? numberLike(node.right, left.number)
                                 : numberOf(node.right);
    if (!rightNumber)
        return std::unexpected { rightNumber.error() };
    return infix(index, node.op, *leftNumber, *rightNumber).transform([](Number const& number) {
        return Reading { .state = State::Known, .number = number };
    });
}

std::expected<Number, ExpressionError> RustReading::numberLike(NodeIndex node, Number const& like) const
{
    auto const& reading = _readings[node];
    if (reading.state == State::Known)
        return reading.number;
    // An address is no type for a literal; it is compared with one as with any integer.
    return openLike(node, std::holds_alternative<Address>(like) ? Number { uint64_t { 0 } } : like);
}

std::expected<Number, ExpressionError> RustReading::literalLike(NodeIndex index,
                                                                IntegerNode const& node,
                                                                Number const& like) const
{
    // The parser has made one number of `-9223372036854775808`; all others are not negative.
    auto const isNegative = node.type == IntegerType::Signed64 && std::bit_cast<int64_t>(node.bits) < 0;
    return std::visit(
        [&]<typename Type>(Type) -> Computed {
            if constexpr (IsInteger<Type>)
            {
                auto const isHeld = isNegative ? std::in_range<Type>(std::bit_cast<int64_t>(node.bits))
                                               : std::in_range<Type>(node.bits);
                if (isHeld)
                    return Number { static_cast<Type>(node.bits) };
                return refused(
                    ExpressionErrorCode::NumberTooLarge, index, std::format("it is no {}", typeNameOf(like)));
            }
            else if constexpr (std::floating_point<Type>)
                return refused(ExpressionErrorCode::MixedTypes, index, "write a fraction, as in `1.0`");
            else
                return refused(ExpressionErrorCode::MixedTypes,
                               index,
                               std::format("the other side is {}", typeNameOf(like)));
        },
        like);
}

std::expected<Number, ExpressionError> RustReading::openLike(NodeIndex index, Number const& like) const
{
    if (_readings[index].state == State::Known)
        return _readings[index].number;
    auto const& content = _tree.nodes[index].content;
    if (auto const* const integer = std::get_if<IntegerNode>(&content))
        return literalLike(index, *integer, like);
    if (auto const* const real = std::get_if<RealNode>(&content))
    {
        if (std::holds_alternative<float>(like))
            return Number { nearestFloat(real->value) };
        if (std::holds_alternative<double>(like))
            return Number { real->value };
        return refused(
            ExpressionErrorCode::MixedTypes, index, std::format("the other side is {}", typeNameOf(like)));
    }
    if (auto const* const operation = std::get_if<UnaryNode>(&content))
    {
        // `-128` is an `i8`, and 128 is none.
        auto const* const literal = std::get_if<IntegerNode>(&_tree.nodes[operation->operand].content);
        auto const least = std::visit(
            []<typename Type>(Type) -> uint64_t {
                if constexpr (IsInteger<Type> && std::signed_integral<Type>)
                    return uint64_t { static_cast<std::make_unsigned_t<Type>>(
                        std::numeric_limits<Type>::min()) };
                else
                    return 0;
            },
            like);
        if (operation->op == Operator::Negate && literal != nullptr && least != 0 && literal->bits == least)
            return std::visit(
                []<typename Type>(Type) -> Number {
                    if constexpr (std::same_as<Type, Address>)
                        return Type {};
                    else
                        return std::numeric_limits<Type>::min();
                },
                like);
        return openLike(operation->operand, like).and_then([&](Number const& operand) {
            return unary(index, operation->op, operand);
        });
    }
    auto const& operation = std::get<BinaryNode>(content);
    auto const left = openLike(operation.left, like);
    if (!left)
        return left;
    auto const right = isShift(operation.op) ? numberOf(operation.right) : openLike(operation.right, like);
    if (!right)
        return right;
    return infix(index, operation.op, *left, *right);
}

std::expected<Number, ExpressionError> RustReading::unary(NodeIndex index,
                                                          Operator op,
                                                          Number const& operand) const
{
    return std::visit(
        [&]<typename Type>(Type value) -> Computed {
            auto const isNegation = op == Operator::Negate;
            if constexpr (std::floating_point<Type>)
            {
                if (isNegation)
                    return Number { -value };
            }
            else if constexpr (std::same_as<Type, bool>)
            {
                if (!isNegation)
                    return Number { !value };
            }
            else if constexpr (IsInteger<Type>)
            {
                if (!isNegation)
                    return Number { static_cast<Type>(~value) };
                if constexpr (std::signed_integral<Type>)
                {
                    if (isBeyond(Operator::Subtract, Type {}, value))
                        return refused(ExpressionErrorCode::Overflow,
                                       index,
                                       std::format("it is {}", typeNameOf(operand)));
                    return Number { static_cast<Type>(-value) };
                }
            }
            return refused(ExpressionErrorCode::MixedTypes,
                           index,
                           std::format("{} has no `{}`", typeNameOf(operand), rowOf(op).text));
        },
        operand);
}

std::expected<Number, ExpressionError> RustReading::infix(NodeIndex index,
                                                          Operator op,
                                                          Number const& left,
                                                          Number const& right) const
{
    return computeKnown(op, left, right).transform_error([&](NumberError const& error) {
        return refused(error.code, index, error.detail).error();
    });
}

std::unexpected<ExpressionError> RustReading::refused(ExpressionErrorCode code,
                                                      NodeIndex node,
                                                      std::string detail) const
{
    return failure(code, _tree.nodes[node].range, std::move(detail));
}

} // namespace isoline::symbols::detail
