// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/ExpressionParser.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/ByteReader.hpp>
#include <isoline/symbols/detail/ExpressionOperators.hpp>
#include <isoline/symbols/detail/ExpressionTokens.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// A name that is a value of its own.
    struct WordRow
    {
        std::string_view text;
        std::variant<BoolNode, IntegerNode> value;
    };

    constexpr auto Words = std::to_array<WordRow>({
        { .text = "true", .value = BoolNode { .isTrue = true } },
        { .text = "false", .value = BoolNode { .isTrue = false } },
        { .text = "null", .value = IntegerNode {} },
        { .text = "nullptr", .value = IntegerNode {} },
        // A macro, which no debug information has.
        { .text = "NULL", .value = IntegerNode {} },
    });

    /// The error a row of @p table makes of @p text, if it has one.
    [[nodiscard]] std::optional<ExpressionError> refusalOf(std::span<RefusedRow const> table,
                                                           std::string_view text,
                                                           TextRange range)
    {
        auto const row = std::ranges::find(table, text, &RefusedRow::text);
        if (row == table.end())
            return std::nullopt;
        return failure(row->code, range, std::string { row->hint }).error();
    }

    /// The operator that @p token is at a place for operators of @p form.
    [[nodiscard]] std::optional<OperatorRow> operatorOf(Token const& token, OperatorForm form)
    {
        auto const row = std::ranges::find_if(OperatorTable, [&](OperatorRow const& candidate) {
            return candidate.form == form && token.is(candidate.text);
        });
        return row == OperatorTable.end() ? std::nullopt : std::optional { *row };
    }

    /// The first byte of @p text that is no part of a character of UTF-8.
    [[nodiscard]] std::size_t invalidByteOf(std::string_view text) noexcept
    {
        auto position = std::size_t { 0 };
        while (position < text.size())
        {
            auto const ones = std::countl_one(static_cast<uint8_t>(text[position]));
            auto const character =
                text.substr(position, std::max<std::size_t>(1, static_cast<std::size_t>(ones)));
            if (!binary::isValidUtf8(std::as_bytes(std::span { character })))
                break;
            position += character.size();
        }
        return position;
    }

    [[nodiscard]] std::unexpected<ExpressionError> tooLong()
    {
        return failure(ExpressionErrorCode::TooLong,
                       { .begin = MaxExpressionBytes, .end = MaxExpressionBytes },
                       std::format("at most {} bytes", MaxExpressionBytes));
    }

    [[nodiscard]] std::unexpected<ExpressionError> invalidUtf8(std::size_t position)
    {
        auto const begin = static_cast<uint32_t>(position);
        return failure(ExpressionErrorCode::InvalidUtf8, { .begin = begin, .end = begin + 1 });
    }

    /// Whether a byte of UTF-8 goes on with a character.
    [[nodiscard]] constexpr bool isContinuation(char byte) noexcept
    {
        return (static_cast<uint8_t>(byte) & 0b1100'0000U) == 0b1000'0000U;
    }

    /// Whether more text behind the first @p size bytes could have made an error another one, or none.
    [[nodiscard]] bool isAboutTheEnd(ExpressionError const& error, std::size_t size) noexcept
    {
        // These are found at the end of the text, but tell where the opening one is.
        constexpr auto Unclosed =
            std::array { ExpressionErrorCode::UnclosedQuote, ExpressionErrorCode::UnclosedBracket };
        return error.offset + error.length == size || std::ranges::contains(Unclosed, error.code);
    }

    /// Something that waits for the value behind it.
    enum class PendingKind : uint8_t
    {
        Infix,
        Prefix,
        Parenthesis,
        Index, ///< A `[`.
    };

    struct Pending
    {
        PendingKind kind;
        TextRange range;   ///< Its token.
        Operator op {};    ///< The operator, of all but a Parenthesis.
        NodeIndex left {}; ///< The left operand of an Infix, or what an Index is behind.
    };

    /// Reads an expression in one loop. What waits for a value is on a stack of its own, and none of it is on
    /// the thread's: a text cannot make that one grow.
    class Parser
    {
      public:
        Parser(std::string_view text, ExpressionEnd end) noexcept:
            _text { text }, _tokens { text, end }, _end { end }
        {
        }

        /// Reads the expression, up to its end.
        [[nodiscard]] std::expected<ExpressionTree, ExpressionError> run()
        {
            if (auto const begun = advance(); !begun)
                return std::unexpected { begun.error() };
            if (_current.kind == TokenKind::End)
                return failure(ExpressionErrorCode::Empty, _current.range);
            auto const root = readAll();
            if (!root)
                return std::unexpected { root.error() };
            if (auto const checked = refuseString(*root); !checked)
                return std::unexpected { checked.error() };
            if (_end == ExpressionEnd::Brace && _current.range.end == _text.size())
                return failure(ExpressionErrorCode::MissingBrace, _current.range);
            return ExpressionTree { .text = std::string { _text.substr(0, _current.range.end) },
                                    .nodes = std::move(_nodes) };
        }

      private:
        using Step = std::expected<void, ExpressionError>;
        using Operand = std::expected<NodeIndex, ExpressionError>;

        /// Goes on to the next token.
        [[nodiscard]] Step advance()
        {
            auto next = _tokens.next(_current);
            if (!next)
                return std::unexpected { std::move(next.error()) };
            _previous = std::exchange(_current, *std::move(next));
            return {};
        }

        /// Puts a bracket or a prefix operator on the stack, one level down, and goes on behind it.
        [[nodiscard]] Step open(Pending pending)
        {
            if (_level == MaxExpressionDepth)
                return failure(ExpressionErrorCode::TooDeep, pending.range, tooDeepHint());
            ++_level;
            _pending.push_back(pending);
            return advance();
        }

        [[nodiscard]] static std::string tooDeepHint()
        {
            return std::format("at most {} levels, and parentheses divide a long chain", MaxExpressionDepth);
        }

        /// Adds a node whose operands are there.
        [[nodiscard]] Operand add(ExpressionNode node, std::span<NodeIndex const> operands)
        {
            for (auto const operand: operands)
                node.depth = std::max(node.depth, _nodes[operand].depth + 1);
            if (node.depth > MaxExpressionDepth)
                return failure(ExpressionErrorCode::TooDeep, node.range, tooDeepHint());
            _nodes.push_back(std::move(node));
            return static_cast<NodeIndex>(_nodes.size() - 1);
        }

        [[nodiscard]] TextRange rangeOf(NodeIndex node) const { return _nodes[node].range; }
        [[nodiscard]] std::string_view textOf(TextRange range) const { return partOf(_text, range); }

        /// Refuses a string.
        [[nodiscard]] Step refuseString(NodeIndex node) const
        {
            if (std::holds_alternative<StringNode>(_nodes[node].content))
                return failure(ExpressionErrorCode::MisplacedString, rangeOf(node));
            return {};
        }

        /// The operand of a node that is a `!`.
        [[nodiscard]] std::optional<NodeIndex> negatedBy(NodeIndex node) const
        {
            auto const* const operation = std::get_if<UnaryNode>(&_nodes[node].content);
            return operation != nullptr && operation->op == Operator::Not
                       ? std::optional { operation->operand }
                       : std::nullopt;
        }

        /// Refuses a `!`, and names both ways to write what may be meant.
        [[nodiscard]] Step refuseNot(NodeIndex node) const
        {
            auto const negated = negatedBy(node);
            if (!negated)
                return {};
            // `!!x`, which people write for a truth.
            if (auto const inner = negatedBy(*negated))
                return failure(
                    ExpressionErrorCode::MisplacedNot,
                    rangeOf(node),
                    std::format("write {}", inBackquotes(std::format("({} != 0)", textOf(rangeOf(*inner))))));
            auto const text = textOf(rangeOf(*negated));
            return failure(ExpressionErrorCode::MisplacedNot,
                           rangeOf(node),
                           std::format("write {} for its bits, or {}",
                                       inBackquotes(std::format("~{}", text)),
                                       inBackquotes(std::format("({} == 0)", text))));
        }

        /// Refuses what an operator does not work on.
        [[nodiscard]] Step checkOperand(Operator op, NodeIndex node) const
        {
            auto const operands = rowOf(op).operands;
            auto const checked = operands == OperatorOperands::Equated ? Step {} : refuseString(node);
            return checked && operands == OperatorOperands::Numbers ? refuseNot(node) : checked;
        }

        /// Reads values and what is between them, to the end.
        [[nodiscard]] Operand readAll()
        {
            while (true)
            {
                auto const value = readValue();
                if (!value)
                    return value;
                auto const ended = readBehind(*value);
                if (!ended)
                    return std::unexpected { ended.error() };
                if (ended->has_value())
                    return **ended;
            }
        }

        /// Reads the prefix operators and parentheses before a value, and the value.
        [[nodiscard]] Operand readValue()
        {
            while (true)
            {
                auto const row = operatorOf(_current, OperatorForm::Prefix);
                if (!row && !_current.is("("))
                    return primary();
                auto const pending =
                    row ? Pending { .kind = PendingKind::Prefix, .range = _current.range, .op = row->op }
                        : Pending { .kind = PendingKind::Parenthesis, .range = _current.range };
                if (auto const opened = open(pending); !opened)
                    return std::unexpected { opened.error() };
            }
        }

        /// Reads what stands behind a value, up to where the next value belongs.
        /// @return The whole expression, if it ends here.
        [[nodiscard]] std::expected<std::optional<NodeIndex>, ExpressionError> readBehind(NodeIndex value)
        {
            while (true)
            {
                if (auto const postfix = operatorOf(_current, OperatorForm::Postfix))
                {
                    if (auto const checked = checkOperand(postfix->op, value); !checked)
                        return std::unexpected { checked.error() };
                    if (postfix->op == Operator::Index)
                    {
                        auto const index = Pending { .kind = PendingKind::Index,
                                                     .range = _current.range,
                                                     .op = postfix->op,
                                                     .left = value };
                        return open(index).transform([] { return std::optional<NodeIndex> {}; });
                    }
                    auto const named = member(postfix->op, value);
                    if (!named)
                        return std::unexpected { named.error() };
                    value = *named;
                    continue;
                }

                auto const infix = operatorOf(_current, OperatorForm::Infix);
                auto const left = reduce(value, infix ? infix->precedence : LowestPrecedence);
                if (!left)
                    return std::unexpected { left.error() };
                if (infix)
                {
                    _pending.push_back({ .kind = PendingKind::Infix,
                                         .range = _current.range,
                                         .op = infix->op,
                                         .left = *left });
                    return advance().transform([] { return std::optional<NodeIndex> {}; });
                }
                if (_pending.empty() && _current.kind == TokenKind::End)
                    return *left;
                auto const closed = close(*left, value);
                if (!closed)
                    return std::unexpected { closed.error() };
                value = *closed;
            }
        }

        /// Gives @p value to the operators that wait for it and bind at least as tightly as @p lowest, up to
        /// the innermost open bracket.
        [[nodiscard]] Operand reduce(NodeIndex value, uint8_t lowest)
        {
            auto result = Operand { value };
            while (result && !_pending.empty())
            {
                auto const pending = _pending.back();
                auto const isOperator =
                    pending.kind == PendingKind::Infix || pending.kind == PendingKind::Prefix;
                if (!isOperator || rowOf(pending.op).precedence < lowest)
                    break;
                _pending.pop_back();
                result = pending.kind == PendingKind::Infix ? infixed(pending, *result)
                                                            : prefixed(pending, *result);
            }
            return result;
        }

        [[nodiscard]] Operand infixed(Pending const& pending, NodeIndex right)
        {
            auto const left = pending.left;
            if (auto const checked = checkOperands(rowOf(pending.op), left, right); !checked)
                return std::unexpected { checked.error() };
            return add({ .content = BinaryNode { .op = pending.op, .left = left, .right = right },
                         .range = { .begin = rangeOf(left).begin, .end = rangeOf(right).end } },
                       std::array { left, right });
        }

        /// Whether a node is an infix operator of @p mixing without parentheses.
        [[nodiscard]] bool isBare(NodeIndex index, OperatorMixing mixing) const
        {
            auto const& node = _nodes[index];
            auto const* const operation = std::get_if<BinaryNode>(&node.content);
            return operation != nullptr && node.grouping == Grouping::None
                   && rowOf(operation->op).mixing == mixing;
        }

        [[nodiscard]] Step checkOperands(OperatorRow const& row, NodeIndex left, NodeIndex right) const
        {
            for (auto const operand: { left, right })
                if (auto const checked = checkOperand(row.op, operand); !checked)
                    return checked;
            if (row.mixing != OperatorMixing::Comparison)
                return {};
            for (auto const operand: { left, right })
                if (isBare(operand, OperatorMixing::Bitwise))
                    return failure(
                        ExpressionErrorCode::MixedBitwise, rangeOf(operand), readings(left, right));
            // Comparisons group to the left, so the right operand is none.
            if (isBare(left, OperatorMixing::Comparison))
                return chain(row, left, right);
            return {};
        }

        /// Both ways to read a comparison of @p left and @p right with a bitwise operator beside it.
        [[nodiscard]] std::string readings(NodeIndex left, NodeIndex right) const
        {
            auto const whole = TextRange { .begin = rangeOf(left).begin, .end = rangeOf(right).end };
            // Rust compares the whole operands, C only what is next to the comparison.
            auto const grouped = [this](NodeIndex operand) {
                auto const text = textOf(rangeOf(operand));
                return isBare(operand, OperatorMixing::Bitwise) ? std::format("({})", text)
                                                                : std::string { text };
            };
            auto const between = textOf({ .begin = rangeOf(left).end, .end = rangeOf(right).begin });
            auto const outer = std::format("{}{}{}", grouped(left), between, grouped(right));
            auto first = left;
            while (isBare(first, OperatorMixing::Bitwise))
                first = std::get<BinaryNode>(_nodes[first].content).right;
            auto last = right;
            while (isBare(last, OperatorMixing::Bitwise))
                last = std::get<BinaryNode>(_nodes[last].content).left;
            auto const core = TextRange { .begin = rangeOf(first).begin, .end = rangeOf(last).end };
            auto const inner = std::format("{}({}){}",
                                           textOf({ .begin = whole.begin, .end = core.begin }),
                                           textOf(core),
                                           textOf({ .begin = core.end, .end = whole.end }));
            return std::format("{} or {}", inBackquotes(outer), inBackquotes(inner));
        }

        /// The error for a comparison whose left operand is one.
        [[nodiscard]] Step chain(OperatorRow const& row, NodeIndex left, NodeIndex right) const
        {
            auto const whole = TextRange { .begin = rangeOf(left).begin, .end = rangeOf(right).end };
            auto const& first = std::get<BinaryNode>(_nodes[left].content);
            // `Type<int>(3)`: nobody compares so.
            if (first.op == Operator::Less && rowOf(row.op).text.starts_with('>'))
                return failure(ExpressionErrorCode::TemplateArguments, whole);
            auto const both = std::format("{} && {}",
                                          textOf(rangeOf(left)),
                                          textOf({ .begin = rangeOf(first.right).begin, .end = whole.end }));
            return failure(
                ExpressionErrorCode::ChainedComparison, whole, std::format("write {}", inBackquotes(both)));
        }

        [[nodiscard]] Operand prefixed(Pending const& pending, NodeIndex operand)
        {
            --_level;
            if (auto const checked = checkOperand(pending.op, operand); !checked)
                return std::unexpected { checked.error() };
            auto const range = TextRange { .begin = pending.range.begin, .end = rangeOf(operand).end };
            if (pending.op == Operator::Negate && _beyondSigned == operand)
                return negateLargest(operand, range);
            return add({ .content = UnaryNode { .op = pending.op, .operand = operand }, .range = range },
                       std::array { operand });
        }

        /// Makes `-` and a number that only an unsigned integer holds one number: C would give a large
        /// positive one for `-9223372036854775808`, which nobody means.
        [[nodiscard]] Operand negateLargest(NodeIndex number, TextRange range)
        {
            auto& node = _nodes[number];
            auto& integer = std::get<IntegerNode>(node.content);
            if (integer.bits != uint64_t { 1 } << 63U)
                return failure(ExpressionErrorCode::NumberTooLarge, range, "integers have 64 bits");
            integer.sign = IntegerSign::Signed;
            node.range = range;
            node.grouping = Grouping::None;
            _beyondSigned.reset();
            return number;
        }

        [[nodiscard]] Operand member(Operator op, NodeIndex object)
        {
            if (auto const next = advance(); !next)
                return std::unexpected { next.error() };
            if (_current.kind != TokenKind::Name)
                return failure(ExpressionErrorCode::MissingName, _current.range);
            auto const range = TextRange { .begin = rangeOf(object).begin, .end = _current.range.end };
            auto name = std::string { _current.text };
            if (auto const next = advance(); !next)
                return std::unexpected { next.error() };
            return add({ .content = MemberNode { .op = op, .object = object, .name = std::move(name) },
                         .range = range },
                       std::array { object });
        }

        /// Closes the innermost bracket behind @p inner, all that is in it.
        /// @param inner The value.
        /// @param last The part of it that the current token stands behind.
        /// @return What has the brackets: the value itself, or an element.
        [[nodiscard]] Operand close(NodeIndex inner, NodeIndex last)
        {
            if (_pending.empty())
                return std::unexpected { missingOperator(last) };
            auto const pending = _pending.back();
            auto const isIndex = pending.kind == PendingKind::Index;
            if (_current.kind == TokenKind::End)
                return failure(ExpressionErrorCode::UnclosedBracket, pending.range);
            if (!_current.is(isIndex ? "]" : ")"))
                return std::unexpected { missingOperator(last) };
            _pending.pop_back();
            --_level;
            auto const end = _current.range.end;
            if (auto const next = advance(); !next)
                return std::unexpected { next.error() };
            if (isIndex)
            {
                // A string may be a key.
                if (auto const checked = refuseNot(inner); !checked)
                    return std::unexpected { checked.error() };
                return add({ .content = BinaryNode { .op = pending.op, .left = pending.left, .right = inner },
                             .range = { .begin = rangeOf(pending.left).begin, .end = end } },
                           std::array { pending.left, inner });
            }
            _nodes[inner].range = { .begin = pending.range.begin, .end = end };
            _nodes[inner].grouping = Grouping::Parentheses;
            return inner;
        }

        /// Reads a value that is no operation.
        [[nodiscard]] Operand primary()
        {
            if (_current.kind == TokenKind::End || _current.kind == TokenKind::Symbol)
                return std::unexpected { missingOperand() };
            auto node = ExpressionNode { .content = NameNode {}, .range = _current.range };
            if (_current.kind == TokenKind::Name)
            {
                if (auto refused = refusalOf(RefusedWords, _current.text, _current.range))
                    return std::unexpected { *std::move(refused) };
                auto const word = std::ranges::find(Words, _current.text, &WordRow::text);
                if (word != Words.end())
                    std::visit([&node](auto const& value) { node.content = value; }, word->value);
                else
                    node.content = NameNode { .name = std::string { _current.text } };
            }
            else if (auto const* const integer = std::get_if<IntegerNode>(&_current.value))
                node.content = *integer;
            else if (auto const* const number = std::get_if<RealNode>(&_current.value))
                node.content = *number;
            else if (auto* const string = std::get_if<StringNode>(&_current.value))
                node.content = std::move(*string);
            auto const isBeyondSigned = _current.size == IntegerSize::BeyondSigned;
            if (auto const next = advance(); !next)
                return std::unexpected { next.error() };
            auto const added = add(std::move(node), {});
            if (added && isBeyondSigned)
                _beyondSigned = *added;
            return added;
        }

        /// The error where a value belongs and the current token begins none.
        [[nodiscard]] ExpressionError missingOperand() const
        {
            if (auto refused = refusalOf(RefusedPrefixes, _current.text, _current.range))
                return *std::move(refused);
            // `(char*)p`
            if (_current.is(")") && (_previous.is("*") || _previous.is("&")))
                return failure(ExpressionErrorCode::Cast, _previous.range).error();
            auto detail = _previous.kind == TokenKind::End
                              ? std::string {}
                              : std::format("behind {}", inBackquotes(_previous.text));
            return failure(ExpressionErrorCode::MissingOperand, _current.range, std::move(detail)).error();
        }

        /// The error where an operator belongs, behind the value @p last, and the current token is none.
        [[nodiscard]] ExpressionError missingOperator(NodeIndex last) const
        {
            auto const range = _current.range;
            if (_current.is(")") || _current.is("]"))
                return failure(ExpressionErrorCode::UnopenedBracket, range).error();
            auto const& operand = _nodes[last];
            auto const* const name = std::get_if<NameNode>(&operand.content);
            if (auto refused = refusalOf(WordsBehindValues, _current.text, range))
                return *std::move(refused);
            // `(int)x`: a name in parentheses with a value behind it.
            if (name != nullptr && operand.grouping == Grouping::Parentheses)
                return failure(ExpressionErrorCode::Cast, operand.range).error();
            // `L"text"`, `b'x'`
            auto const isQuoted = _current.text.starts_with('"') || _current.text.starts_with('\'');
            if (name != nullptr && isQuoted && operand.range.end == range.begin)
                return failure(ExpressionErrorCode::MissingOperator,
                               range,
                               std::format("leave {} out", inBackquotes(name->name)))
                    .error();
            if (name != nullptr)
                if (auto refused = refusalOf(WordsBeforeValues, name->name, operand.range))
                    return *std::move(refused);
            auto const isLiteral = std::holds_alternative<BoolNode>(operand.content)
                                   || std::holds_alternative<IntegerNode>(operand.content)
                                   || std::holds_alternative<RealNode>(operand.content);
            if (_current.is("(") && !isLiteral)
                return failure(ExpressionErrorCode::Call, operand.range).error();
            return failure(ExpressionErrorCode::MissingOperator,
                           range,
                           std::format("before {}", inBackquotes(_current.text)))
                .error();
        }

        std::string_view _text;
        ExpressionTokens _tokens;
        ExpressionEnd _end;
        Token _previous {};
        Token _current {};
        std::vector<Pending> _pending {}; ///< What waits for a value, the innermost last.
        uint32_t _level = 0;              ///< How many of them are no infix operators.
        std::vector<ExpressionNode> _nodes {};
        std::optional<NodeIndex> _beyondSigned {}; ///< The last number of IntegerSize::BeyondSigned.
    };

} // namespace

std::expected<ExpressionTree, ExpressionError> parseExpression(std::string_view text)
{
    if (text.size() > MaxExpressionBytes)
        return tooLong();
    if (auto const invalid = invalidByteOf(text); invalid < text.size())
        return invalidUtf8(invalid);
    return Parser { text, ExpressionEnd::Text }.run();
}

std::expected<ExpressionTree, ExpressionError> parseBracedExpression(std::string_view text)
{
    // Only what may belong to the expression counts, so the brace is looked for in the longest one there may
    // be. As it is one byte, one character more is enough.
    constexpr auto LongestCharacter = std::size_t { 4 };
    auto const valid = invalidByteOf(text.substr(0, MaxExpressionBytes + LongestCharacter));
    auto window = text.substr(0, std::min(valid, MaxExpressionBytes + 1));
    // No character is cut in two: the first byte left out begins one.
    while (window.size() < valid && isContinuation(text[window.size()]))
        window.remove_suffix(1);
    auto tree = Parser { window, ExpressionEnd::Brace }.run();
    if (tree.has_value() || window.size() == text.size() || !isAboutTheEnd(tree.error(), window.size()))
        return tree;
    // Something is missing at the end of what was looked at, and the text goes on.
    return valid <= MaxExpressionBytes ? invalidUtf8(valid) : tooLong();
}

} // namespace isoline::symbols::detail
