// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/ExpressionEvaluator.hpp>

#include <algorithm>
#include <array>
#include <bit>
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

    /// A number, and what Rust makes of it where that may be something else.
    ///
    /// A literal without a suffix is a double in C. In Rust it is a float beside a float, and as long as only
    /// such literals were computed with each other both are possible.
    struct Reading
    {
        Number inC;
        std::optional<Number> withFloats {}; ///< What it is if those literals are floats; else inC is it.
        bool isOpen = false;                 ///< Whether nothing has decided yet if they are.
    };

    /// A value of the guest. Its number is read once, as the guest's other threads may go on.
    struct Operand
    {
        Value value;
        std::optional<std::optional<Number>> number {}; ///< The number, if it is one, once it was read.
    };

    /// What a node is: a value of the guest, a number, or a string of the expression.
    using Item = std::variant<Operand, Reading, std::string>;

    [[nodiscard]] bool isReal(Number const& number) noexcept
    {
        return std::holds_alternative<float>(number) || std::holds_alternative<double>(number);
    }

    /// Computes an infix operator in C's way, and in Rust's where that may differ.
    [[nodiscard]] std::expected<Reading, NumberError> compute(Operator op,
                                                              Reading const& left,
                                                              Reading const& right)
    {
        auto const inC = detail::compute(op, left.inC, right.inC);
        if (!inC || (!left.withFloats && !right.withFloats))
            return inC.transform([](Number const& number) { return Reading { .inC = number }; });

        auto const decides = [](Reading const& reading) {
            return !reading.isOpen && isReal(reading.withFloats.value_or(reading.inC));
        };
        // An open one beside a double is one, too.
        auto const inRust = [&](Reading const& reading, Reading const& other) {
            auto const isDouble = reading.isOpen && decides(other)
                                  && std::holds_alternative<double>(other.withFloats.value_or(other.inC));
            return isDouble ? reading.inC : reading.withFloats.value_or(reading.inC);
        };
        auto const withFloats = detail::compute(op, inRust(left, right), inRust(right, left));
        if (!withFloats)
            return std::unexpected { withFloats.error() };
        return Reading { .inC = *inC,
                         .withFloats = *withFloats,
                         .isOpen = (left.isOpen || right.isOpen) && !decides(left) && !decides(right) };
    }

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

    /// Whether C and Rust have different truths for a number. Rust makes literals doubles that never met a
    /// float.
    [[nodiscard]] bool isAmbiguous(Reading const& reading)
    {
        return reading.withFloats && !reading.isOpen && isTrue(*reading.withFloats) != isTrue(reading.inC);
    }

    /// The number of an element; nothing if no element can have it.
    [[nodiscard]] std::optional<int64_t> elementNumberOf(Number const& number)
    {
        return std::visit(
            []<typename Type>(Type value) -> std::optional<int64_t> {
                if constexpr (std::is_same_v<Type, bool>)
                    return value ? 1 : 0;
                else if constexpr (std::integral<Type>)
                    return std::in_range<int64_t>(value) ? std::optional { static_cast<int64_t>(value) }
                                                         : std::nullopt;
                else
                    return std::nullopt;
            },
            number);
    }

    /// What is behind the last `::` of a name.
    [[nodiscard]] std::string_view lastPartOf(std::string_view name) noexcept
    {
        auto const scope = name.rfind("::");
        return scope == std::string_view::npos ? name : name.substr(scope + 2);
    }

    /// The characters of a string as Value::text() writes them, without quotes.
    [[nodiscard]] std::string escaped(std::string_view string)
    {
        return stringText(std::as_bytes(std::span { string }), 1, uint32_t { MaxExpressionBytes }).text;
    }

    /// Evaluates the nodes in their order, in which every operand stands before what works on it.
    class Evaluator
    {
      public:
        Evaluator(ExpressionTree const& tree,
                  std::function<Lookup(std::string_view)> const& lookup,
                  uint32_t addressBits):
            _tree { tree },
            _lookup { lookup },
            _hasWideAddresses { addressBits > 32 },
            _items(tree.nodes.size()),
            _deciding(tree.nodes.size())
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

        [[nodiscard]] Value const* valueAt(NodeIndex node) const
        {
            auto const* const operand = std::get_if<Operand>(&itemOf(node));
            return operand != nullptr ? &operand->value : nullptr;
        }

        /// The number that a node is, if it is one.
        [[nodiscard]] std::optional<Reading> readingAt(NodeIndex node)
        {
            auto& item = *_items[node];
            if (auto const* const reading = std::get_if<Reading>(&item))
                return *reading;
            auto* const operand = std::get_if<Operand>(&item);
            if (operand == nullptr)
                return std::nullopt;
            if (!operand->number.has_value())
                operand->number = operand->value.number();
            return operand->number->transform([](Number const& number) { return Reading { .inC = number }; });
        }

        /// The number that a node is, or that it is none.
        [[nodiscard]] std::expected<Reading, ExpressionError> numberAt(NodeIndex node)
        {
            if (auto const reading = readingAt(node))
                return *reading;
            auto const* const value = valueAt(node);
            return refused(ExpressionErrorCode::NoNumber,
                           node,
                           value != nullptr ? inBackquotes(value->text()) : std::string {});
        }

        /// The error for a number that C and Rust count differently, at the literal that makes them.
        [[nodiscard]] std::unexpected<ExpressionError> mixedPrecision(NodeIndex node) const
        {
            // The nodes of an operand are all before it, up to the first one that begins before it.
            auto literal = node;
            for (auto const index: std::views::iota(NodeIndex { 0 }, node + 1) | std::views::reverse)
            {
                if (_tree.nodes[index].range.begin < _tree.nodes[node].range.begin)
                    break;
                auto const* const real = std::get_if<RealNode>(&_tree.nodes[index].content);
                if (real != nullptr && real->precision == RealPrecision::Unstated)
                    literal = index;
            }
            auto text = partOf(_tree.text, _tree.nodes[literal].range);
            // Without parentheses around it.
            text = text.substr(text.find_first_of("0123456789"));
            text = text.substr(0, text.find_last_of("0123456789") + 1);
            return refused(ExpressionErrorCode::MixedPrecision,
                           literal,
                           std::format("write {}", inBackquotes(std::format("{}f", text))));
        }

        /// Whether a node counts as true.
        [[nodiscard]] std::expected<bool, ExpressionError> truthAt(NodeIndex node)
        {
            auto const reading = numberAt(node);
            if (!reading)
                return std::unexpected { reading.error() };
            if (isAmbiguous(*reading))
                return mixedPrecision(node);
            return isTrue(reading->inC);
        }

        /// Decides each `&&` and `||` whose left operand is enough, from node @p index on.
        /// @return The node to go on with: the next, or the one behind all that is left out.
        [[nodiscard]] std::expected<NodeIndex, ExpressionError> behindDecided(NodeIndex index)
        {
            while (auto const logical = _deciding[index])
            {
                auto const left = truthAt(index);
                if (!left)
                    return std::unexpected { left.error() };
                auto const op = std::get<BinaryNode>(_tree.nodes[*logical].content).op;
                if (*left != (op == Operator::LogicalOr))
                    break;
                // The right operand's nodes are all between the left one and the operator.
                index = *logical;
                _items[index] = Reading { .inC = op == Operator::LogicalOr };
            }
            return index + 1;
        }

        [[nodiscard]] std::expected<ExpressionResult, ExpressionError> result()
        {
            auto const root = static_cast<NodeIndex>(_items.size() - 1);
            auto const reading = readingAt(root);
            auto truth = std::optional<bool> {};
            if (reading)
            {
                auto const known = truthAt(root);
                if (!known)
                    return std::unexpected { known.error() };
                truth = *known;
            }
            auto const* const value = valueAt(root);
            return ExpressionResult { value != nullptr ? std::optional { *value } : std::nullopt,
                                      value == nullptr && reading ? textOf(reading->inC) : std::string {},
                                      truth,
                                      _doubt };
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
            return Operand { .value = *std::move(found.value) };
        }

        [[nodiscard]] static Evaluated evaluate(NodeIndex /*index*/, BoolNode const& node)
        {
            return Reading { .inC = node.isTrue };
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex /*index*/, IntegerNode const& node) const
        {
            switch (_hasWideAddresses ? node.wideType : node.type)
            {
                case IntegerType::Signed32: return Reading { .inC = static_cast<int32_t>(node.bits) };
                case IntegerType::Unsigned32: return Reading { .inC = static_cast<uint32_t>(node.bits) };
                case IntegerType::Signed64: return Reading { .inC = std::bit_cast<int64_t>(node.bits) };
                case IntegerType::Unsigned64: break;
            }
            return Reading { .inC = node.bits };
        }

        [[nodiscard]] static Evaluated evaluate(NodeIndex /*index*/, RealNode const& node)
        {
            auto const nearest = nearestFloat(node.value);
            if (node.precision == RealPrecision::Single)
                return Reading { .inC = nearest };
            if (node.precision == RealPrecision::Double)
                return Reading { .inC = node.value };
            return Reading { .inC = node.value, .withFloats = nearest, .isOpen = true };
        }

        [[nodiscard]] static Evaluated evaluate(NodeIndex /*index*/, StringNode const& node)
        {
            return node.value;
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex index, UnaryNode const& node)
        {
            if (node.op == Operator::Dereference)
                return followed(index, node.operand);
            if (node.op == Operator::Not)
                return truthAt(node.operand).transform([](bool isTrue) {
                    return Item { Reading { .inC = !isTrue } };
                });
            auto const operand = numberAt(node.operand);
            if (!operand)
                return std::unexpected { operand.error() };
            auto const inC = detail::compute(node.op, operand->inC);
            if (!inC)
                return refused(inC.error().code, index, inC.error().detail);
            auto result = Reading { .inC = *inC, .isOpen = operand->isOpen };
            // What C can negate Rust can.
            if (operand->withFloats)
                result.withFloats = detail::compute(node.op, *operand->withFloats).value_or(*inC);
            return result;
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex index, BinaryNode const& node)
        {
            if (node.op == Operator::Index)
                return element(index, node);
            // Its left side was read when it did not decide, so the right one does.
            if (isLogical(node.op))
                return truthAt(node.right).transform([](bool isTrue) {
                    return Item { Reading { .inC = isTrue } };
                });
            auto const isComparison = rowOf(node.op).mixing == OperatorMixing::Comparison;
            if (isComparison)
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
            auto const reading = compute(node.op, *left, *right);
            if (!reading)
                return refused(reading.error().code, index, reading.error().detail);
            if (!isComparison)
                return *reading;
            if (isAmbiguous(*reading))
                return mixedPrecision(index);
            return Reading { .inC = reading->inC };
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex index, MemberNode const& node)
        {
            auto const* const object = valueAt(node.object);
            if (object == nullptr)
                return refused(ExpressionErrorCode::UnknownMember, index, "a number has none");
            // The object's own, then those of what it points to.
            auto found = memberOf(*object, node.name);
            if (!found.value.has_value())
                if (auto const target = object->child("*"); target.value.has_value())
                {
                    auto const own =
                        orElse(std::move(found), { .certainty = target.certainty, .detail = target.detail });
                    found = orElse(own, memberOf(*target.value, node.name));
                }
            if (!found.value.has_value())
                return refused(ExpressionErrorCode::UnknownMember,
                               index,
                               std::format("in {}{}{}",
                                           inBackquotes(object->typeName()),
                                           found.detail.empty() ? "" : ", ",
                                           found.detail));
            remember(index, found);
            return Operand { .value = *std::move(found.value) };
        }

        /// @p later, which was looked for because @p earlier is none. If there may be an earlier one after
        /// all, the later one is as uncertain.
        [[nodiscard]] static Lookup orElse(Lookup earlier, Lookup later)
        {
            if (earlier.certainty == Certainty::Uncertain && later.certainty == Certainty::Certain)
            {
                later.certainty = Certainty::Uncertain;
                later.detail = std::move(earlier.detail);
            }
            return later;
        }

        /// The member of a value. That of a tuple, `0`, is `__0` in Rust's debug information.
        [[nodiscard]] static Lookup memberOf(Value const& object, std::string const& name)
        {
            auto found = object.child(name);
            auto const isOfTuple = name.front() >= '0' && name.front() <= '9';
            if (found.value.has_value() || !isOfTuple)
                return found;
            return orElse(std::move(found), object.child(std::format("__{}", name)));
        }

        [[nodiscard]] Evaluated followed(NodeIndex index, NodeIndex operand)
        {
            auto const* const pointer = valueAt(operand);
            auto found = pointer != nullptr ? pointer->child("*") : Lookup {};
            if (!found.value.has_value())
                return refused(ExpressionErrorCode::NoPointer,
                               index,
                               pointer != nullptr ? std::format("this is {}", inBackquotes(pointer->text()))
                                                  : std::string {});
            remember(index, found);
            return Operand { .value = *std::move(found.value) };
        }

        [[nodiscard]] Evaluated element(NodeIndex index, BinaryNode const& node)
        {
            auto const* const object = valueAt(node.left);
            if (object == nullptr)
                return refused(ExpressionErrorCode::UnknownElement, index, "a number has none");
            auto const number =
                readingAt(node.right).transform([](Reading const& reading) { return reading.inC; });
            if (auto const at = number.and_then(elementNumberOf))
                if (auto const found = object->element(*at))
                    return Operand { .value = *found };
            auto found = Lookup {};
            for (auto const& key: keysOf(node.right, number))
                if (!found.value.has_value())
                    found = orElse(std::move(found), object->child(std::format("[{}]", key)));
            if (!found.value.has_value())
                return refused(ExpressionErrorCode::UnknownElement,
                               index,
                               found.detail.empty() ? std::format("in {}", inBackquotes(object->text()))
                                                    : std::move(found.detail));
            remember(index, found);
            return Operand { .value = *std::move(found.value) };
        }

        /// What a container may call the element of a key, the likeliest first.
        [[nodiscard]] std::vector<std::string> keysOf(NodeIndex node,
                                                      std::optional<Number> const& number) const
        {
            auto keys = std::vector<std::string> {};
            auto const& item = itemOf(node);
            if (auto const* const value = valueAt(node))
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
        [[nodiscard]] std::expected<void, ExpressionError> checkNegation(NodeIndex node)
        {
            auto negated = negatedBy(_tree.nodes[node]);
            if (!negated)
                return {};
            while (auto const inner = negatedBy(_tree.nodes[*negated]))
                negated = inner;
            auto const reading = readingAt(*negated);
            if (reading && std::holds_alternative<bool>(reading->inC))
                return {};
            return refused(
                ExpressionErrorCode::MisplacedNot, node, insteadOfNot(_tree.text, _tree.nodes, node));
        }

        /// Compares with a string by `==` or `!=`; the parser refuses any other operator.
        [[nodiscard]] Evaluated comparedStrings(BinaryNode const& node)
        {
            auto const* const left = std::get_if<std::string>(&itemOf(node.left));
            auto const* const right = std::get_if<std::string>(&itemOf(node.right));
            auto const* const string = left != nullptr ? left : right;
            auto const other = left != nullptr ? node.right : node.left;
            auto const isSame =
                left != nullptr && right != nullptr ? *left == *right : isString(other, *string);
            return isSame.transform([&node](bool same) {
                return Item { Reading { .inC = same == (node.op == Operator::Equal) } };
            });
        }

        /// Whether a node is a certain string: one of the guest, or an enumerator by its name.
        [[nodiscard]] std::expected<bool, ExpressionError> isString(NodeIndex node, std::string const& wanted)
        {
            auto const* const value = valueAt(node);
            if (value == nullptr)
                return refused(ExpressionErrorCode::NoString, node);
            // One character more than is wanted tells that it is longer.
            auto const string = value->quoted(static_cast<uint32_t>(wanted.size() + 1));
            if (!string)
                return isNamed(node, *value, wanted);
            auto const text = escaped(wanted);
            if (string->extent == TextExtent::Whole)
                return string->text == text;
            if (!text.starts_with(string->text) && !string->text.starts_with(text))
                return false;
            // More than all of the wanted ones were read, or it is not known where the string ends.
            if (string->text.size() > text.size())
                return false;
            return refused(ExpressionErrorCode::StringTooLong, node);
        }

        /// Whether a value that is no string is the enumerator @p wanted.
        [[nodiscard]] std::expected<bool, ExpressionError> isNamed(NodeIndex node,
                                                                   Value const& value,
                                                                   std::string_view wanted)
        {
            auto const text = value.text();
            auto const reading = readingAt(node);
            // A null pointer to characters is no string that could be written. Any other one is one.
            auto const* const address = reading ? std::get_if<Address>(&reading->inC) : nullptr;
            if (address != nullptr && address->value == 0)
                return false;
            if (!reading || address != nullptr)
                return refused(ExpressionErrorCode::NoString, node, inBackquotes(text));
            auto const name = lastPartOf(wanted);
            auto const isNumber = text.empty() || !isLetter(text.front());
            if (!isNumber && lastPartOf(text) == name)
                return true;
            // A name that was mistyped would never hold, without a word.
            auto const type = value.typeName();
            if (_lookup(std::format("{}::{}", type, name)).value.has_value())
                return false;
            return refused(isNumber ? ExpressionErrorCode::NoString : ExpressionErrorCode::UnknownEnumerator,
                           node,
                           isNumber ? inBackquotes(text) : std::format("in {}", inBackquotes(type)));
        }

        [[nodiscard]] static bool isLetter(char character) noexcept
        {
            return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z')
                   || character == '_';
        }

        ExpressionTree const& _tree;
        std::function<Lookup(std::string_view)> const& _lookup;
        bool _hasWideAddresses;                  ///< Whether C's `long` has 64 bits.
        std::vector<std::optional<Item>> _items; ///< What each node is, once it was evaluated.
        /// For the left operand of an `&&` or `||` that operator.
        std::vector<std::optional<NodeIndex>> _deciding;
        std::string _doubt {};
    };

} // namespace

std::expected<ExpressionResult, ExpressionError> evaluateExpression(
    ExpressionTree const& tree,
    std::function<Lookup(std::string_view name)> const& lookup,
    uint32_t addressBits)
{
    return Evaluator { tree, lookup, addressBits }.run();
}

} // namespace isoline::symbols::detail
