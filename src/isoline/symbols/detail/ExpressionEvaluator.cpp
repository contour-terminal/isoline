// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/ExpressionEvaluator.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <compare>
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
#include <isoline/symbols/detail/ExpressionArithmetic.hpp>
#include <isoline/symbols/detail/ExpressionNumber.hpp>
#include <isoline/symbols/detail/ExpressionOperators.hpp>
#include <isoline/symbols/detail/ExpressionRust.hpp>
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

    /// How many pointers are followed to a member in a Rust frame. More are debug information that points to
    /// itself.
    constexpr auto MaxRustPointers = uint32_t { 64 };

    /// A value of the guest. Its number is read once, as the guest's other threads may go on.
    struct Operand
    {
        Value value;
        std::optional<std::optional<Number>> number {}; ///< The number, if it is one, once it was read.
    };

    /// What a value of Rust leads to through references and boxes.
    struct Referent
    {
        std::optional<Value> value {};  ///< The end of the way; nothing for what is no value of the guest.
        std::vector<NumberRole> way {}; ///< What was followed: each a Reference or a Box.
        NumberRole role = NumberRole::Plain; ///< Of the value.
    };

    /// What a node is: a value of the guest, a number, or a string of the expression.
    using Item = std::variant<Operand, Number, std::string>;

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

    /// The same as a string of 2 or 4 bytes a character has them: a control character is `\u001b` there, and
    /// not
    /// `\x1b`.
    [[nodiscard]] std::string escapedWide(std::string_view string)
    {
        auto text = std::string {};
        for (auto const character: string)
        {
            auto const code = static_cast<uint8_t>(character);
            if (code < 0x80)
                appendCharacter(text, code, 2, Quote::String);
            else
                text.push_back(character);
        }
        return text;
    }

    /// Evaluates the nodes in their order, in which every operand stands before what works on it.
    class Evaluator
    {
      public:
        Evaluator(ExpressionTree const& tree,
                  NameLookup const& lookup,
                  NumberRules const& rules,
                  NameWalk walk):
            _tree { tree },
            _lookup { lookup },
            _walk { std::move(walk) },
            _rules { rules },
            _rust { tree, rules.addressBits },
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
                // What a node has found counts for nothing if it gave up on the way.
                if (_walk.isGivenUp())
                    return refused(ExpressionErrorCode::GivenUp, index);
                auto item = std::visit([&](auto const& node) { return evaluate(index, node); },
                                       _tree.nodes[index].content);
                if (!item && _walk.isGivenUp())
                    return refused(ExpressionErrorCode::GivenUp, index);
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

        [[nodiscard]] bool isRust() const noexcept { return _rules.language == SourceLanguage::Rust; }
        [[nodiscard]] bool isC() const noexcept { return _rules.language == SourceLanguage::C; }

        /// The number that a node is, if it is one: in Rust as in Rust, else as in C.
        [[nodiscard]] std::optional<Number> numberIn(NodeIndex node)
        {
            auto& item = *_items[node];
            if (auto const* const number = std::get_if<Number>(&item))
                return *number;
            auto* const operand = std::get_if<Operand>(&item);
            if (operand == nullptr)
                return std::nullopt;
            if (!operand->number.has_value())
            {
                operand->number = operand->value.number();
                if (operand->number->has_value())
                    _rust.set(node, **operand->number);
            }
            return *operand->number;
        }

        /// The number that a node is, or that it is none.
        [[nodiscard]] std::expected<Number, ExpressionError> numberAt(NodeIndex node)
        {
            auto const* const value = valueAt(node);
            if (auto const number = numberIn(node))
            {
                if (isRust() && value != nullptr && std::holds_alternative<Address>(*number))
                    if (auto const checked = checkRawPointer(node, *value); !checked)
                        return std::unexpected { checked.error() };
                return *number;
            }
            return refused(ExpressionErrorCode::NoNumber,
                           node,
                           value != nullptr ? inBackquotes(value->text()) : std::string {});
        }

        /// Refuses a pointer that is no address to Rust.
        [[nodiscard]] std::expected<void, ExpressionError> checkRawPointer(NodeIndex node, Value const& value)
        {
            auto const role = value.numberRole();
            if (role == NumberRole::RawPointer)
                return {};
            if (role == NumberRole::Plain)
                return refused(ExpressionErrorCode::UnknownPointer, node);
            if (role == NumberRole::Held)
                return refused(ExpressionErrorCode::HeldPointer,
                               node,
                               std::format("write {}", inBackquotes(followedText(node, 1))));
            return referentOf(node).and_then(
                [&](Referent const& referent) -> std::expected<void, ExpressionError> {
                    return refusedReference(node, referent.way.size());
                });
        }

        /// The error for a reference where a number is needed.
        /// @param levels How many `*` lead to one.
        [[nodiscard]] std::unexpected<ExpressionError> refusedReference(NodeIndex node,
                                                                        std::size_t levels) const
        {
            return refused(ExpressionErrorCode::Reference,
                           node,
                           std::format("write {}", inBackquotes(followedText(node, levels))));
        }

        /// How a person writes what is so many pointers behind a node.
        [[nodiscard]] std::string followedText(NodeIndex node, std::size_t levels) const
        {
            return std::format("{}{}", std::string(levels, '*'), partOf(_tree.text, _tree.nodes[node].range));
        }

        /// Refuses to compare an object that a formatter shows as a pointer: in Rust an `Rc` compares what it
        /// leads to, and another type may do otherwise.
        [[nodiscard]] std::expected<void, ExpressionError> checkHeld(NodeIndex index,
                                                                     BinaryNode const& node,
                                                                     Referent const& left,
                                                                     Referent const& right) const
        {
            auto const isHeld = [](Referent const& side) {
                return side.role == NumberRole::Held;
            };
            if (!isHeld(left) && !isHeld(right))
                return {};
            auto const valueText = [&](NodeIndex side, Referent const& referent) {
                return followedText(side, referent.way.size() + (isHeld(referent) ? 1 : 0));
            };
            return refused(ExpressionErrorCode::HeldPointer,
                           index,
                           std::format("write {}",
                                       inBackquotes(std::format("{} {} {}",
                                                                valueText(node.left, left),
                                                                rowOf(node.op).text,
                                                                valueText(node.right, right)))));
        }

        /// Follows the references and boxes that a node is, as long as there are any.
        [[nodiscard]] std::expected<Referent, ExpressionError> referentOf(NodeIndex node)
        {
            auto const* const value = valueAt(node);
            if (value == nullptr)
                return Referent {};
            auto referent = Referent { .value = *value, .role = value->numberRole() };
            while (referent.role == NumberRole::Reference || referent.role == NumberRole::Box)
            {
                auto const target = referent.value->child("*", _walk);
                if (!target.value.has_value() || referent.way.size() == MaxRustPointers)
                    return refused(ExpressionErrorCode::NoNumber, node, inBackquotes(referent.value->text()));
                remember(node, target);
                referent.way.push_back(referent.role);
                referent.value = target.value;
                referent.role = target.value->numberRole();
            }
            return referent;
        }

        /// Puts what references lead to in the place of both sides of a comparison, which is what Rust
        /// compares. Those of a number must be as many on both sides; strings are compared through any.
        [[nodiscard]] std::expected<void, ExpressionError> followReferences(NodeIndex index,
                                                                            BinaryNode const& node)
        {
            auto const left = referentOf(node.left);
            if (!left)
                return std::unexpected { left.error() };
            auto const right = referentOf(node.right);
            if (!right)
                return std::unexpected { right.error() };
            auto const areTexts = isText(node.left, *left) && isText(node.right, *right);
            if (!areTexts)
                if (auto const checked = checkHeld(index, node, *left, *right); !checked)
                    return std::unexpected { checked.error() };
            if (left->way.empty() && right->way.empty())
                return {};
            if (!areTexts)
            {
                auto const isRaw = [](Referent const& side) {
                    return side.role == NumberRole::RawPointer;
                };
                // A reference on the right becomes a pointer, and not one on the left.
                if (isRaw(*left) && !isRaw(*right) && left->way.empty()
                    && right->way == std::vector { NumberRole::Reference })
                    if (auto const address = numberIn(node.right))
                    {
                        _items[node.right] = *address;
                        return {};
                    }
                if (left->value.has_value() && right->value.has_value() && isRaw(*left) != isRaw(*right))
                    return refused(ExpressionErrorCode::MixedTypes, index, "one side alone is a raw pointer");
                auto const levels = std::minmax({ left->way.size(), right->way.size() });
                if (levels.first != levels.second)
                    return refusedReference(left->way.size() > right->way.size() ? node.left : node.right,
                                            levels.second - levels.first);
                if (left->way != right->way)
                    return refused(ExpressionErrorCode::MixedTypes, index, "a `Box` and a reference");
            }
            for (auto const& [side, referent]: { std::pair { node.left, &*left }, { node.right, &*right } })
                if (!referent->way.empty())
                    _items[side] = Operand { .value = *referent->value };
            return {};
        }

        /// Whether a side of a comparison in Rust is a string, of the guest or of the expression.
        [[nodiscard]] bool isText(NodeIndex node, Referent const& referent) const
        {
            if (!referent.value.has_value())
                return std::holds_alternative<std::string>(itemOf(node));
            return referent.role != NumberRole::RawPointer && referent.value->quoted(1).has_value();
        }

        /// Whether both sides of a comparison are strings of the guest; followReferences() was called before.
        [[nodiscard]] bool areStrings(BinaryNode const& node) const
        {
            return std::ranges::all_of(std::array { node.left, node.right }, [&](NodeIndex side) {
                auto const* const value = valueAt(side);
                return value != nullptr && isText(side, { .value = *value, .role = value->numberRole() });
            });
        }

        /// The error for a comparison on which C and Rust do not agree.
        [[nodiscard]] std::unexpected<ExpressionError> languagesDiffer(NodeIndex node, bool isTrueInC) const
        {
            // A literal with a fraction is a double in C, and with a suffix in both what it says. The nodes
            // of an operand are all before it, up to the first one that begins before it.
            auto literal = node;
            for (auto const index: std::views::iota(NodeIndex { 0 }, node + 1) | std::views::reverse)
            {
                if (_tree.nodes[index].range.begin < _tree.nodes[node].range.begin)
                    break;
                auto const* const real = std::get_if<RealNode>(&_tree.nodes[index].content);
                if (real != nullptr && real->precision == RealPrecision::Unstated)
                    literal = index;
            }
            if (literal == node)
                return refused(ExpressionErrorCode::LanguagesDiffer,
                               node,
                               std::format("it is {} in C and {} in Rust", isTrueInC, !isTrueInC));
            auto text = partOf(_tree.text, _tree.nodes[literal].range);
            // Without parentheses around it.
            text = text.substr(text.find_first_of("0123456789"));
            text = text.substr(0, text.find_last_of("0123456789") + 1);
            return refused(ExpressionErrorCode::LanguagesDiffer,
                           literal,
                           std::format("write {}", inBackquotes(std::format("{}f", text))));
        }

        /// Whether a node counts as true.
        [[nodiscard]] std::expected<bool, ExpressionError> truthAt(NodeIndex node)
        {
            auto const number = numberAt(node);
            if (!number)
                return std::unexpected { number.error() };
            if (isRust())
                return _rust.truthOf(node);
            // Rust would refuse any but a bool, and on that the two agree: a comparison has seen to it.
            return isTrue(*number);
        }

        /// Refuses an integer of 128 bits, of which only the value is known and not what becomes of it.
        [[nodiscard]] std::expected<void, ExpressionError> checkWidth(NodeIndex node) const
        {
            return isWide(node) ? refused(ExpressionErrorCode::WideNumber, node)
                                : std::expected<void, ExpressionError> {};
        }

        /// Refuses a literal that is computed beside an integer of 128 bits: Rust computes it in as many.
        [[nodiscard]] std::expected<void, ExpressionError> checkLiteral(NodeIndex node) const
        {
            if (valueAt(node) != nullptr)
                return {};
            auto const& content = _tree.nodes[node].content;
            auto const* const sign = std::get_if<UnaryNode>(&content);
            auto const isNegative =
                sign != nullptr && sign->op == Operator::Negate
                && std::holds_alternative<IntegerNode>(_tree.nodes[sign->operand].content);
            if (isNegative || (sign == nullptr && !std::holds_alternative<BinaryNode>(content)))
                return {};
            return refused(ExpressionErrorCode::WideNumber, node);
        }

        [[nodiscard]] bool isWide(NodeIndex node) const
        {
            auto const* const value = valueAt(node);
            return value != nullptr && value->numberRole() == NumberRole::Wide;
        }

        /// Compares an integer of 128 bits with another integer, by their values.
        [[nodiscard]] Evaluated comparedWide(NodeIndex index,
                                             BinaryNode const& node,
                                             Number const& left,
                                             Number const& right)
        {
            // One without a sign makes a negative one beside it a number that nothing here holds.
            auto const isBeyond = [this](NodeIndex wide, Number const& number, Number const& other) {
                return isWide(wide) && std::holds_alternative<uint64_t>(number)
                       && orderByValue(other, Number { false }) == std::strong_ordering::less;
            };
            if (isBeyond(node.left, left, right) || isBeyond(node.right, right, left))
                return refused(ExpressionErrorCode::NumberTooLarge, index, "one side is negative");
            return truth(index, comparisonOf(node.op)->holds(*orderByValue(left, right)));
        }

        /// Refuses the number that a `!x` is where the language is not known (UnaryNode).
        [[nodiscard]] std::expected<void, ExpressionError> checkNumeric(Operator op, NodeIndex node) const
        {
            if (isRust() || isC() || rowOf(op).operands != OperatorOperands::Numbers
                || !negatedBy(_tree.nodes[node]))
                return {};
            return refused(
                ExpressionErrorCode::MisplacedNot, node, insteadOfNot(_tree.text, _tree.nodes, node));
        }

        /// Has Rust compute a node whose operands are there. Where the language is not known Rust need not
        /// have a number for it.
        [[nodiscard]] std::expected<void, ExpressionError> computeInRust(NodeIndex index)
        {
            if (isC())
                return {};
            auto computed = _rust.compute(index);
            return isRust() ? std::move(computed) : std::expected<void, ExpressionError> {};
        }

        /// A result of its own, which is a truth in each language.
        [[nodiscard]] Item truth(NodeIndex index, bool isTrue)
        {
            _rust.set(index, isTrue);
            return Number { isTrue };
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
                _items[index] = truth(index, op == Operator::LogicalOr);
            }
            return index + 1;
        }

        [[nodiscard]] std::expected<ExpressionResult, ExpressionError> result()
        {
            auto const root = static_cast<NodeIndex>(_items.size() - 1);
            auto const* const value = valueAt(root);
            auto number = numberIn(root);
            if (isRust() && value == nullptr)
            {
                // A literal is an `i32` or an `f64` at the end, if it is one.
                auto const closed = _rust.numberOf(root);
                if (!closed)
                    return std::unexpected { closed.error() };
                number = *closed;
            }
            // Who only looks at a number is not told that it is no condition.
            auto truth = std::expected<bool, std::string> { std::unexpect };
            if (number)
                truth = truthAt(root).transform_error(
                    [this](ExpressionError const& error) { return describe(error, _tree.text); });
            return ExpressionResult { value != nullptr ? std::optional { *value } : std::nullopt,
                                      value == nullptr && number ? textOf(*number) : std::string {},
                                      std::move(truth),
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
            // Rust writes the names of the program's own from `crate` on.
            if (isRust() && node.name.starts_with("::"))
            {
                auto const inCrate = std::format("crate{}", node.name);
                return refused(ExpressionErrorCode::UnknownName,
                               index,
                               _lookup(inCrate, _walk).value.has_value()
                                   ? std::format("write {}", inBackquotes(inCrate))
                                   : std::string {});
            }
            auto found = _lookup(node.name, _walk);
            if (!found.value.has_value())
            {
                if (std::ranges::contains(TypeNames, node.name))
                    return refused(ExpressionErrorCode::Cast, index);
                return refused(ExpressionErrorCode::UnknownName, index, std::move(found.detail));
            }
            remember(index, found);
            return Operand { .value = *std::move(found.value) };
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex index, BoolNode const& node)
        {
            return truth(index, node.isTrue);
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex index, IntegerNode const& node)
        {
            return computeInRust(index).transform(
                [&] { return Item { numberOf(node, _rules.addressBits) }; });
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex index, RealNode const& node)
        {
            return computeInRust(index).transform([&] { return Item { numberOf(node) }; });
        }

        [[nodiscard]] static Evaluated evaluate(NodeIndex /*index*/, StringNode const& node)
        {
            return node.value;
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex index, UnaryNode const& node)
        {
            if (auto const checked = checkNumeric(node.op, node.operand); !checked)
                return std::unexpected { checked.error() };
            if (node.op == Operator::Dereference)
                return followed(index, node.operand);
            auto const operand = numberAt(node.operand);
            if (!operand)
                return std::unexpected { operand.error() };
            // Whether it is 0 is known.
            if (node.op != Operator::Not || isRust())
                if (auto const checked = checkWidth(node.operand); !checked)
                    return std::unexpected { checked.error() };
            return computed(index, [&] { return compute(node.op, *operand); });
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex index, BinaryNode const& node)
        {
            for (auto const operand: { node.left, node.right })
                if (auto const checked = checkNumeric(node.op, operand); !checked)
                    return std::unexpected { checked.error() };
            if (node.op == Operator::Index)
                return element(index, node);
            // Its left side was read when it did not decide, so the right one does.
            if (isLogical(node.op))
                return truthAt(node.right).transform([&](bool isTrue) { return truth(index, isTrue); });
            auto const comparison = comparisonOf(node.op);
            if (comparison.has_value())
            {
                for (auto const operand: { node.left, node.right })
                    if (auto const checked = checkNegation(operand); !checked)
                        return std::unexpected { checked.error() };
                if (isRust())
                    if (auto const followed = followReferences(index, node); !followed)
                        return std::unexpected { followed.error() };
                if (std::holds_alternative<std::string>(itemOf(node.left))
                    || std::holds_alternative<std::string>(itemOf(node.right)))
                    return comparedStrings(index, node);
                if (isRust() && areStrings(node))
                    return comparedValues(index, node);
            }
            auto const left = numberAt(node.left);
            if (!left)
                return std::unexpected { left.error() };
            auto const right = numberAt(node.right);
            if (!right)
                return std::unexpected { right.error() };
            if (comparison.has_value())
            {
                auto const isAnyWide = isWide(node.left) || isWide(node.right);
                if (isRust() && isAnyWide)
                    for (auto const operand: { node.left, node.right })
                        if (auto const checked = checkLiteral(operand); !checked)
                            return std::unexpected { checked.error() };
                // Beside a literal, Rust reads it in the type that holds the number.
                auto const isOfValues = valueAt(node.left) != nullptr && valueAt(node.right) != nullptr;
                if (isAnyWide && orderByValue(*left, *right).has_value() && (isOfValues || !isRust()))
                    return comparedWide(index, node, *left, *right);
            }
            else
                for (auto const operand: { node.left, node.right })
                    if (auto const checked = checkWidth(operand); !checked)
                        return std::unexpected { checked.error() };
            auto result = computed(index, [&] { return compute(node.op, *left, *right); });
            if (!result || !comparison.has_value() || _rules.language != SourceLanguage::Unknown)
                return result;
            // Rust may have none, as for two types; then the code is not Rust's.
            auto const inC = isTrue(std::get<Number>(*result));
            if (_rust.truthOf(index).value_or(inC) != inC)
                return languagesDiffer(index, inC);
            // C makes a negative number a large one beside one without a sign. Swift and Zig do not.
            if (auto const order = orderByValue(*left, *right); order && comparison->holds(*order) != inC)
                return refused(ExpressionErrorCode::LanguagesDiffer,
                               index,
                               std::format("it is {} in C and {} by the values", inC, !inC));
            _rust.set(index, inC);
            return result;
        }

        /// A node whose operands are numbers, computed by the rules of the language.
        /// @param inC Computes it in C.
        template <typename Compute>
        [[nodiscard]] Evaluated computed(NodeIndex index, Compute const& inC)
        {
            if (auto const inRust = computeInRust(index); !inRust)
                return std::unexpected { inRust.error() };
            if (isRust())
                // A node of literals alone has no type yet. Whoever asks for its number asks _rust.
                return Item { _rust.numberOf(index).value_or(Number { int32_t { 0 } }) };
            auto const number = inC();
            if (!number)
                return refused(number.error().code, index, number.error().detail);
            return Item { *number };
        }

        [[nodiscard]] Evaluated evaluate(NodeIndex index, MemberNode const& node)
        {
            if (auto const checked = checkNumeric(node.op, node.object); !checked)
                return std::unexpected { checked.error() };
            auto const* const object = valueAt(node.object);
            if (object == nullptr)
                return refused(ExpressionErrorCode::UnknownMember, index, "a number has none");
            auto found = memberOnTheWay(node.object, *object, node.name);
            if (!found)
                return std::unexpected { std::move(found.error()) };
            if (!found->value.has_value())
                return refused(ExpressionErrorCode::UnknownMember,
                               index,
                               std::format("in {}{}{}",
                                           inBackquotes(object->typeName()),
                                           found->detail.empty() ? "" : ", ",
                                           found->detail));
            remember(index, *found);
            return Operand { .value = *std::move(found->value) };
        }

        /// The member of a value or, if it has none, of what it points to. Rust goes on through references
        /// and boxes until there is one (`self.x` of a `&Box<T>`); C and C++ follow one pointer.
        /// @param node The node that @p object is.
        /// @return The member, or none; or that a pointer on the way cannot be followed, as then nobody
        /// knows.
        [[nodiscard]] std::expected<Lookup, ExpressionError> memberOnTheWay(NodeIndex node,
                                                                            Value object,
                                                                            std::string const& name)
        {
            auto found = memberOf(object, name);
            for (auto const level: std::views::iota(0U, isRust() ? MaxRustPointers : 1U))
            {
                if (found.value.has_value())
                    break;
                auto const target = object.child("*", _walk);
                if (!target.value.has_value())
                {
                    if (auto const reason = whyNoTarget(object, target); !reason.empty())
                        return refusedTarget(node, level, reason);
                    break;
                }
                auto const own =
                    orElse(std::move(found), { .certainty = target.certainty, .detail = target.detail });
                object = *target.value;
                found = orElse(own, memberOf(object, name));
            }
            return found;
        }

        /// Why a pointer leads nowhere, `null` or `not available`; empty for what is none.
        /// @param target What its child `*` is.
        [[nodiscard]] static std::string whyNoTarget(Value const& pointer, Lookup const& target)
        {
            // Then the detail is about another child that there may be.
            if (target.certainty == Certainty::Uncertain)
                return {};
            // A source need not say it.
            auto const isNull = target.detail.empty() && pointer.number() == AnyNumber { Address {} };
            return isNull ? std::string { "null" } : target.detail;
        }

        /// The error for a pointer that leads nowhere.
        /// @param levels How many pointers were followed before.
        [[nodiscard]] std::unexpected<ExpressionError> refusedTarget(NodeIndex node,
                                                                     std::size_t levels,
                                                                     std::string_view reason) const
        {
            return refused(ExpressionErrorCode::NoTarget,
                           node,
                           std::format("{} is {}", inBackquotes(followedText(node, levels)), reason));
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
        [[nodiscard]] Lookup memberOf(Value const& object, std::string const& name)
        {
            auto found = object.child(name, _walk);
            auto const isOfTuple = name.front() >= '0' && name.front() <= '9';
            if (found.value.has_value() || !isOfTuple)
                return found;
            return orElse(std::move(found), object.child(std::format("__{}", name), _walk));
        }

        [[nodiscard]] Evaluated followed(NodeIndex index, NodeIndex operand)
        {
            auto const* const pointer = valueAt(operand);
            auto found = pointer != nullptr ? pointer->child("*", _walk) : Lookup {};
            if (!found.value.has_value() && pointer != nullptr)
                if (auto const reason = whyNoTarget(*pointer, found); !reason.empty())
                    return refusedTarget(operand, 0, reason);
            if (!found.value.has_value() && found.certainty == Certainty::Uncertain)
                return refused(ExpressionErrorCode::NoPointer, index, std::move(found.detail));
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
            auto const number = keyNumberOf(node.right);
            if (auto const at = number.and_then(elementNumberOf))
                if (auto const found = object->element(*at))
                    return Operand { .value = *found };
            auto found = Lookup {};
            for (auto const& key: keysOf(node.right, number))
                if (!found.value.has_value())
                    found = orElse(std::move(found), object->child(std::format("[{}]", key), _walk));
            if (!found.value.has_value())
                return refused(ExpressionErrorCode::UnknownElement,
                               index,
                               found.detail.empty() ? std::format("in {}", inBackquotes(object->text()))
                                                    : std::move(found.detail));
            remember(index, found);
            return Operand { .value = *std::move(found.value) };
        }

        /// The number that an index is, if it is one.
        [[nodiscard]] std::optional<Number> keyNumberOf(NodeIndex node)
        {
            auto const number = numberIn(node);
            if (!number.has_value() || !isRust())
                return number;
            auto const closed = _rust.numberOf(node);
            return closed ? std::optional { *closed } : std::nullopt;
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

        /// Refuses a `!x` of a number that is compared where the language is not known (UnaryNode).
        [[nodiscard]] std::expected<void, ExpressionError> checkNegation(NodeIndex node)
        {
            auto negated = negatedBy(_tree.nodes[node]);
            if (!negated || isRust() || isC())
                return {};
            while (auto const inner = negatedBy(_tree.nodes[*negated]))
                negated = inner;
            if (auto const number = numberIn(*negated); number && std::holds_alternative<bool>(*number))
                return {};
            return refused(
                ExpressionErrorCode::MisplacedNot, node, insteadOfNot(_tree.text, _tree.nodes, node));
        }

        /// Compares with a string by `==` or `!=`; the parser refuses any other operator.
        [[nodiscard]] Evaluated comparedStrings(NodeIndex index, BinaryNode const& node)
        {
            auto const* const left = std::get_if<std::string>(&itemOf(node.left));
            auto const* const right = std::get_if<std::string>(&itemOf(node.right));
            auto const isSame = [&]() -> std::expected<bool, ExpressionError> {
                if (left == nullptr)
                    return isString(node.left, std::get<std::string>(itemOf(node.right)));
                if (right == nullptr)
                    return isString(node.right, *left);
                return *left == *right;
            };
            return isSame().transform(
                [&](bool same) { return truth(index, same == (node.op == Operator::Equal)); });
        }

        /// Compares two strings of the guest.
        [[nodiscard]] Evaluated comparedValues(NodeIndex index, BinaryNode const& node)
        {
            // Their texts are escaped, which has another order.
            if (node.op != Operator::Equal && node.op != Operator::NotEqual)
                return refused(ExpressionErrorCode::MisplacedString, index);
            auto const quotedAt = [this](NodeIndex side) {
                auto const* const value = valueAt(side);
                return value != nullptr ? value->quoted(LongestQuoted) : std::nullopt;
            };
            auto const left = quotedAt(node.left);
            auto const right = quotedAt(node.right);
            if (!left || !right)
                return refused(ExpressionErrorCode::NoString, left ? node.right : node.left);
            auto const mayGoOnAs = [](QuotedString const& string, QuotedString const& other) {
                return string.extent == TextExtent::Cut && other.text.starts_with(string.text);
            };
            if (mayGoOnAs(*left, *right) || mayGoOnAs(*right, *left))
                return refused(ExpressionErrorCode::StringTooLong, index);
            return truth(index, (left->text == right->text) == (node.op == Operator::Equal));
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
            auto isTooLong = false;
            for (auto const& text: { escaped(wanted), escapedWide(wanted) })
            {
                if (string->extent == TextExtent::Whole && string->text == text)
                    return true;
                // Of a string whose end is not known this is all that was read, and it is alike.
                isTooLong =
                    isTooLong || (string->extent == TextExtent::Cut && text.starts_with(string->text));
            }
            return isTooLong ? std::expected<bool, ExpressionError> { refused(
                                   ExpressionErrorCode::StringTooLong, node) }
                             : false;
        }

        /// Whether a value that is no string is the enumerator @p wanted.
        [[nodiscard]] std::expected<bool, ExpressionError> isNamed(NodeIndex node,
                                                                   Value const& value,
                                                                   std::string_view wanted)
        {
            auto const text = value.text();
            auto const number = numberIn(node);
            // A null pointer to characters is no string that could be written. Any other one is one.
            auto const* const address = number ? std::get_if<Address>(&*number) : nullptr;
            if (address != nullptr && address->value == 0)
                return false;
            if (!number || address != nullptr)
                return refused(ExpressionErrorCode::NoString, node, inBackquotes(text));
            auto const name = lastPartOf(wanted);
            auto const isNumber = text.empty() || !isLetter(text.front());
            if (!isNumber && lastPartOf(text) == name)
                return true;
            // A name that was mistyped would never hold, without a word.
            auto type = value.typeName();
            for (auto const qualifier: { std::string_view { "const " }, std::string_view { "volatile " } })
                if (type.starts_with(qualifier))
                    type.erase(0, qualifier.size());
            auto const enumerator = _lookup(std::format("{}::{}", type, name), _walk);
            if (enumerator.value.has_value())
                return false;
            return refused(isNumber ? ExpressionErrorCode::NoString : ExpressionErrorCode::UnknownEnumerator,
                           node,
                           isNumber ? inBackquotes(text)
                                    : std::format("in {}{}{}",
                                                  inBackquotes(type),
                                                  enumerator.detail.empty() ? "" : ", ",
                                                  enumerator.detail));
        }

        [[nodiscard]] static bool isLetter(char character) noexcept
        {
            return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z')
                   || character == '_';
        }

        ExpressionTree const& _tree;
        NameLookup const& _lookup;
        NameWalk _walk; ///< What is left for the names that are still to be found.
        NumberRules _rules;
        RustReading _rust;                       ///< What Rust makes of the numbers; not kept up in C.
        std::vector<std::optional<Item>> _items; ///< What each node is, once it was evaluated.
        /// For the left operand of an `&&` or `||` that operator.
        std::vector<std::optional<NodeIndex>> _deciding;
        std::string _doubt {};
    };

} // namespace

std::expected<ExpressionResult, ExpressionError> evaluateExpression(ExpressionTree const& tree,
                                                                    NameLookup const& lookup,
                                                                    NumberRules const& rules,
                                                                    NameWalk walk)
{
    return Evaluator { tree, lookup, rules, std::move(walk) }.run();
}

} // namespace isoline::symbols::detail
