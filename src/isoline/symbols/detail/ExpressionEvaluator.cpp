// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/ExpressionEvaluator.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/symbols/detail/Characters.hpp>
#include <isoline/symbols/detail/ExpressionNumber.hpp>
#include <isoline/symbols/detail/ExpressionOperators.hpp>
#include <isoline/symbols/detail/ExpressionTokens.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// The types that people name in a cast, `int(x)`, where the language has a variable. No variable is
    /// called so.
    constexpr auto TypeNames = std::to_array<std::string_view>({
        "bool",     "char",     "short",    "int",    "long",    "float",   "double",  "signed",
        "unsigned", "void",     "size_t",   "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t",
        "uint16_t", "uint32_t", "uint64_t", "i8",     "i16",     "i32",     "i64",     "isize",
        "u8",       "u16",      "u32",      "u64",    "usize",   "f32",     "f64",
    });

    /// What a node is: a value of the guest, a number, or a string of the expression.
    using Item = std::variant<Value, Number, std::string>;

    /// A number for a person, and as the text of a key.
    [[nodiscard]] std::string textOf(Number const& number)
    {
        return std::visit(
            []<typename Type>(Type value) -> std::string {
                if constexpr (std::is_same_v<Type, Address>)
                    return std::format("0x{:x}", value.value);
                else
                    return std::format("{}", value);
            },
            number);
    }

    /// The number of an element; nothing if no element can have it.
    [[nodiscard]] std::optional<int64_t> elementNumberOf(Number const& number)
    {
        return std::visit(
            []<typename Type>(Type value) -> std::optional<int64_t> {
                if constexpr (std::integral<Type> && !std::is_same_v<Type, bool>)
                    return std::in_range<int64_t>(value) ? std::optional { static_cast<int64_t>(value) }
                                                         : std::nullopt;
                else
                    return std::nullopt;
            },
            number);
    }

    /// The characters of a string as Value::text() writes them, without quotes.
    [[nodiscard]] std::string escaped(std::string_view string)
    {
        return stringText(std::as_bytes(std::span { string }), 1, uint32_t { MaxExpressionBytes }).text;
    }

    /// The string that a value is. A source that has no Value::quoted() shows it in text(), with `...` behind
    /// one that is cut.
    [[nodiscard]] std::optional<QuotedString> stringOf(Value const& value)
    {
        constexpr auto CutEnding = std::string_view { "\"..." };
        if (auto quoted = value.quoted(uint32_t { MaxExpressionBytes }))
            return quoted;
        auto const text = value.text();
        if (text.size() < 2 || !text.starts_with('"'))
            return std::nullopt;
        auto const isCut = text.ends_with(CutEnding);
        if (!isCut && !text.ends_with('"'))
            return std::nullopt;
        return QuotedString { .text = text.substr(1, text.size() - 1 - (isCut ? CutEnding.size() : 1)),
                              .extent = isCut ? TextExtent::Cut : TextExtent::Whole };
    }

    /// Whether a value is a certain string.
    enum class StringMatch : uint8_t
    {
        Different,
        Same,
        TooLong, ///< They are alike as far as the value was read.
        NoString,
    };

    [[nodiscard]] StringMatch matchOf(Value const& value, std::string const& wanted)
    {
        if (auto const string = stringOf(value))
        {
            auto const text = escaped(wanted);
            if (string->extent == TextExtent::Cut && text.starts_with(string->text))
                return StringMatch::TooLong;
            return string->extent == TextExtent::Whole && string->text == text ? StringMatch::Same
                                                                               : StringMatch::Different;
        }
        auto const number = value.number();
        if (!number.has_value())
            return StringMatch::NoString;
        // A null pointer to characters is no string that could be written. Any other one shows its string.
        if (std::holds_alternative<Address>(*number))
            return isTrue(*number) ? StringMatch::NoString : StringMatch::Different;
        // An enumerator, by its name. Any other number, a character too, is no text to compare with.
        auto const text = value.text();
        auto const isName =
            !text.empty()
            && (std::isalpha(static_cast<unsigned char>(text.front())) != 0 || text.front() == '_');
        if (!isName)
            return StringMatch::NoString;
        return text == wanted ? StringMatch::Same : StringMatch::Different;
    }

    /// Evaluates the nodes in their order, in which every operand stands before what works on it.
    class Evaluator
    {
      public:
        Evaluator(ExpressionTree const& tree, std::function<Lookup(std::string_view)> const& lookup):
            _tree { tree }, _lookup { lookup }, _items(tree.nodes.size()), _deciding(tree.nodes.size())
        {
            auto index = NodeIndex { 0 };
            for (auto const& node: tree.nodes)
            {
                if (auto const* const operation = std::get_if<BinaryNode>(&node.content);
                    operation != nullptr && isLogical(operation->op))
                    _deciding[operation->left] = index;
                ++index;
            }
        }

        [[nodiscard]] std::expected<ExpressionResult, ExpressionError> run()
        {
            auto index = NodeIndex { 0 };
            while (index < _items.size())
            {
                auto item = std::visit([&](auto const& node) { return evaluate(index, node); },
                                       _tree.nodes[index].content);
                if (!item)
                    return std::unexpected { std::move(item.error()) };
                _items[index] = *std::move(item);
                auto const next = behindDecided(index);
                if (!next)
                    return std::unexpected { next.error() };
                index = *next;
            }
            return result();
        }

      private:
        using Evaluated = std::expected<Item, ExpressionError>;

        [[nodiscard]] static bool isLogical(Operator op) noexcept
        {
            return op == Operator::LogicalAnd || op == Operator::LogicalOr;
        }

        [[nodiscard]] std::unexpected<ExpressionError> refused(ExpressionErrorCode code,
                                                               NodeIndex node,
                                                               std::string detail = {}) const
        {
            return failure(code, _tree.nodes[node].range, std::move(detail));
        }

        [[nodiscard]] Item const& itemOf(NodeIndex node) const { return *_items[node]; }

        /// Decides each `&&` and `||` whose left operand is enough, from node @p index on.
        /// @return The node to go on with: the next, or the one behind all that is left out.
        [[nodiscard]] std::expected<NodeIndex, ExpressionError> behindDecided(NodeIndex index)
        {
            while (auto const logical = _deciding[index])
            {
                auto const left = numberAt(index);
                if (!left)
                    return std::unexpected { left.error() };
                auto const op = std::get<BinaryNode>(_tree.nodes[*logical].content).op;
                if (isTrue(*left) != (op == Operator::LogicalOr))
                    break;
                // The right operand's nodes are all between the left one and the operator.
                index = *logical;
                _items[index] = Number { op == Operator::LogicalOr };
            }
            return index + 1;
        }

        [[nodiscard]] ExpressionResult result() const
        {
            auto const& item = *_items.back();
            if (auto const* const value = std::get_if<Value>(&item))
                return { *value,
                         value->text(),
                         value->number().transform([](AnyNumber const& number) { return isTrue(number); }),
                         _doubt };
            // The parser takes no string for a whole expression.
            auto const* const number = std::get_if<Number>(&item);
            auto const computed = number != nullptr ? *number : Number { false };
            return { std::nullopt, textOf(computed), isTrue(computed), _doubt };
        }

        /// Keeps why something found for a name may be the wrong one: the first such reason.
        void remember(NodeIndex node, Lookup const& found)
        {
            if (found.certainty == Certainty::Uncertain && _doubt.empty())
                _doubt = std::format("{} may be another one{}{}",
                                     inBackquotes(partOf(_tree.text, _tree.nodes[node].range)),
                                     found.detail.empty() ? "" : ": ",
                                     found.detail);
        }

        [[nodiscard]] std::expected<Number, ExpressionError> numberAt(NodeIndex node) const
        {
            auto const& item = itemOf(node);
            if (auto const* const number = std::get_if<Number>(&item))
                return *number;
            auto const* const value = std::get_if<Value>(&item);
            auto const number = value != nullptr ? value->number() : std::nullopt;
            if (!number.has_value())
                return refused(ExpressionErrorCode::NoNumber,
                               node,
                               value != nullptr ? inBackquotes(value->text()) : std::string {});
            return *number;
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex index, NameNode const& node)
        {
            auto found = _lookup(node.name);
            if (!found.value.has_value())
            {
                if (std::ranges::contains(TypeNames, node.name))
                    return refused(ExpressionErrorCode::Cast, index);
                return refused(ExpressionErrorCode::UnknownName, index, std::move(found.detail));
            }
            remember(index, found);
            return *std::move(found.value);
        }

        [[nodiscard]] static Evaluated evaluate(NodeIndex /*index*/, BoolNode const& node)
        {
            return Number { node.isTrue };
        }

        [[nodiscard]] static Evaluated evaluate(NodeIndex /*index*/, IntegerNode const& node)
        {
            switch (node.type)
            {
                case IntegerType::Signed32: return Number { static_cast<int32_t>(node.bits) };
                case IntegerType::Unsigned32: return Number { static_cast<uint32_t>(node.bits) };
                case IntegerType::Signed64: return Number { std::bit_cast<int64_t>(node.bits) };
                case IntegerType::Unsigned64: break;
            }
            return Number { node.bits };
        }

        [[nodiscard]] static Evaluated evaluate(NodeIndex /*index*/, RealNode const& node)
        {
            return node.precision == RealPrecision::Single ? Number { static_cast<float>(node.value) }
                                                           : Number { node.value };
        }

        [[nodiscard]] static Evaluated evaluate(NodeIndex /*index*/, StringNode const& node)
        {
            return node.value;
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex index, UnaryNode const& node)
        {
            if (node.op == Operator::Dereference)
                return followed(index, node.operand);
            auto const operand = numberAt(node.operand);
            if (!operand)
                return std::unexpected { operand.error() };
            return computed(index, compute(node.op, *operand));
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex index, BinaryNode const& node)
        {
            if (node.op == Operator::Index)
                return element(index, node);
            if (rowOf(node.op).mixing == OperatorMixing::Comparison)
            {
                for (auto const operand: { node.left, node.right })
                    if (auto const checked = checkNegation(operand); !checked)
                        return std::unexpected { checked.error() };
                if (std::holds_alternative<std::string>(itemOf(node.left))
                    || std::holds_alternative<std::string>(itemOf(node.right)))
                    return comparedStrings(node);
            }
            auto const left = numberAt(node.left);
            if (!left)
                return std::unexpected { left.error() };
            auto const right = numberAt(node.right);
            if (!right)
                return std::unexpected { right.error() };
            if (rowOf(node.op).mixing == OperatorMixing::Comparison)
            {
                if (auto const checked = checkRounding(*left, node.right); !checked)
                    return std::unexpected { checked.error() };
                if (auto const checked = checkRounding(*right, node.left); !checked)
                    return std::unexpected { checked.error() };
            }
            return computed(index, compute(node.op, *left, *right));
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex index, MemberNode const& node)
        {
            auto const* const object = std::get_if<Value>(&itemOf(node.object));
            if (object == nullptr)
                return refused(ExpressionErrorCode::UnknownMember, index, "a number has none");
            // The object's own, then those of what it points to.
            auto found = memberOf(*object, node.name);
            if (!found.value.has_value())
                if (auto const target = object->child("*"); target.value.has_value())
                {
                    auto detail = std::exchange(found.detail, {});
                    auto const certainty = found.certainty;
                    found = memberOf(*target.value, node.name);
                    // The pointer itself may have one that was not found.
                    for (auto const& [other, reason]:
                         { std::pair { certainty, detail }, std::pair { target.certainty, target.detail } })
                        if (other == Certainty::Uncertain && found.certainty == Certainty::Certain)
                        {
                            found.certainty = other;
                            found.detail = reason;
                        }
                }
            if (!found.value.has_value())
                return refused(ExpressionErrorCode::UnknownMember,
                               index,
                               std::format("in {}{}{}",
                                           inBackquotes(object->typeName()),
                                           found.detail.empty() ? "" : ", ",
                                           found.detail));
            remember(index, found);
            return *std::move(found.value);
        }

        /// The member of a value. That of a tuple, `0`, is `__0` in Rust's debug information.
        [[nodiscard]] static Lookup memberOf(Value const& object, std::string const& name)
        {
            auto found = object.child(name);
            auto const isOfTuple = name.front() >= '0' && name.front() <= '9';
            if (found.value.has_value() || !isOfTuple)
                return found;
            auto named = object.child(std::format("__{}", name));
            return named.value.has_value() ? named : found;
        }

        [[nodiscard]] Evaluated followed(NodeIndex index, NodeIndex operand)
        {
            auto const* const pointer = std::get_if<Value>(&itemOf(operand));
            auto found = pointer != nullptr ? pointer->child("*") : Lookup {};
            if (!found.value.has_value())
                return refused(ExpressionErrorCode::NoPointer,
                               index,
                               pointer != nullptr ? std::format("this is {}", inBackquotes(pointer->text()))
                                                  : std::string {});
            remember(index, found);
            return *std::move(found.value);
        }

        [[nodiscard]] Evaluated element(NodeIndex index, BinaryNode const& node)
        {
            auto const* const object = std::get_if<Value>(&itemOf(node.left));
            if (object == nullptr)
                return refused(ExpressionErrorCode::UnknownElement, index, "a number has none");
            auto const number = numberIn(itemOf(node.right));
            if (auto const at = number.and_then(elementNumberOf))
                if (auto const found = object->element(*at))
                    return *found;
            auto detail = std::string {};
            for (auto const& key: keysOf(node.right, number))
            {
                auto found = object->child(std::format("[{}]", key));
                if (found.value.has_value())
                {
                    remember(index, found);
                    return *std::move(found.value);
                }
                if (detail.empty())
                    detail = found.detail;
            }
            if (detail.empty())
                detail = std::format("in {}", inBackquotes(object->text()));
            return refused(ExpressionErrorCode::UnknownElement, index, std::move(detail));
        }

        /// The number that an item is, if it is one.
        [[nodiscard]] static std::optional<Number> numberIn(Item const& item)
        {
            if (auto const* const number = std::get_if<Number>(&item))
                return *number;
            auto const* const value = std::get_if<Value>(&item);
            return value != nullptr ? value->number() : std::nullopt;
        }

        /// What a container may call the element of a key, the likeliest first.
        [[nodiscard]] std::vector<std::string> keysOf(NodeIndex node,
                                                      std::optional<Number> const& number) const
        {
            auto keys = std::vector<std::string> {};
            auto const& item = itemOf(node);
            if (auto const* const value = std::get_if<Value>(&item))
                keys.push_back(value->text());
            else if (auto const* const string = std::get_if<std::string>(&item))
                keys.push_back(std::format("\"{}\"", escaped(*string)));
            else if (auto const* const integer = std::get_if<IntegerNode>(&_tree.nodes[node].content);
                     integer != nullptr && integer->form == IntegerForm::Character)
            {
                // A character's text has its number, too, unless a formatter leaves it out.
                auto const character = characterText(static_cast<uint32_t>(integer->bits), 4);
                keys.push_back(std::format("{} {}", integer->bits, character));
                keys.push_back(character);
            }
            if (number.has_value())
                keys.push_back(textOf(*number));
            return keys;
        }

        /// Refuses a `!x` of a number that is compared: C and Rust read it differently (UnaryNode).
        [[nodiscard]] std::expected<void, ExpressionError> checkNegation(NodeIndex node) const
        {
            auto negated = negatedBy(_tree.nodes[node]);
            if (!negated)
                return {};
            while (auto const inner = negatedBy(_tree.nodes[*negated]))
                negated = inner;
            auto const number = numberIn(itemOf(*negated));
            if (number.has_value() && std::holds_alternative<bool>(*number))
                return {};
            return refused(
                ExpressionErrorCode::MisplacedNot, node, insteadOfNot(_tree.text, _tree.nodes, node));
        }

        /// Refuses to compare the float @p number with `0.1` where it is `0.1f`: Rust reads the number as a
        /// float beside one, and calls them equal, and C does not. Of any other float both say the same.
        [[nodiscard]] std::expected<void, ExpressionError> checkRounding(Number const& number,
                                                                         NodeIndex literal) const
        {
            auto const* const single = std::get_if<float>(&number);
            auto const* negation = std::get_if<UnaryNode>(&_tree.nodes[literal].content);
            auto const isNegated = negation != nullptr && negation->op == Operator::Negate;
            auto const* const real =
                std::get_if<RealNode>(&_tree.nodes[isNegated ? negation->operand : literal].content);
            if (single == nullptr || real == nullptr || real->precision != RealPrecision::Double)
                return {};
            auto const wanted = isNegated ? -real->value : real->value;
            auto const isRounded = std::abs(wanted) <= std::numeric_limits<float>::max()
                                   && static_cast<float>(wanted) == *single
                                   && static_cast<double>(*single) != wanted;
            if (!isRounded)
                return {};
            return refused(ExpressionErrorCode::RoundedReal,
                           literal,
                           std::format("write {}", inBackquotes(std::format("{}f", *single))));
        }

        /// Compares with a string by `==` or `!=`; the parser refuses any other operator.
        [[nodiscard]] Evaluated comparedStrings(BinaryNode const& node) const
        {
            auto const* const left = std::get_if<std::string>(&itemOf(node.left));
            auto const* const right = std::get_if<std::string>(&itemOf(node.right));
            auto const isEqual = node.op == Operator::Equal;
            if (left != nullptr && right != nullptr)
                return Number { (*left == *right) == isEqual };
            auto const other = left != nullptr ? node.right : node.left;
            auto const* const string = left != nullptr ? left : right;
            auto const* const value = std::get_if<Value>(&itemOf(other));
            if (string == nullptr || value == nullptr)
                return refused(ExpressionErrorCode::NoString, other);
            auto const match = matchOf(*value, *string);
            if (match == StringMatch::NoString)
                return refused(ExpressionErrorCode::NoString, other, inBackquotes(value->text()));
            if (match == StringMatch::TooLong)
                return refused(ExpressionErrorCode::StringTooLong, other);
            return Number { (match == StringMatch::Same) == isEqual };
        }

        [[nodiscard]] Evaluated computed(NodeIndex index,
                                         std::expected<Number, NumberError> const& number) const
        {
            if (!number)
                return refused(number.error().code, index, number.error().detail);
            return *number;
        }

        ExpressionTree const& _tree;
        std::function<Lookup(std::string_view)> const& _lookup;
        std::vector<std::optional<Item>> _items; ///< What each node is, once it was evaluated.
        /// For the left operand of an `&&` or `||` that operator.
        std::vector<std::optional<NodeIndex>> _deciding;
        std::string _doubt {};
    };

} // namespace

std::expected<ExpressionResult, ExpressionError> evaluateExpression(
    ExpressionTree const& tree, std::function<Lookup(std::string_view name)> const& lookup)
{
    return Evaluator { tree, lookup }.run();
}

} // namespace isoline::symbols::detail
