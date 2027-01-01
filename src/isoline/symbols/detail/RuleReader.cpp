// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/RuleReader.hpp>

#include <algorithm>
#include <array>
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

#include <isoline/json/Limits.hpp>
#include <isoline/json/Position.hpp>
#include <isoline/json/ReadError.hpp>
#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/detail/Rules.hpp>
#include <isoline/symbols/detail/TypePattern.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// The version of the format that this reads.
    constexpr auto FormatVersion = uint64_t { 1 };

    /// What a file of rules may cost.
    constexpr auto FileLimits =
        json::Limits { .maxDepth = 32, .maxBytes = std::size_t { 1 } << 20U, .maxValues = 100'000 };

    /// The most names of a path.
    constexpr auto LongestPath = std::size_t { 64 };

    /// The most texts and values that a summary is made of.
    constexpr auto LongestSummary = std::size_t { 64 };

    constexpr auto PathHelp =
        std::string_view { "names of members joined by `.`, such as `__layout_.__size_`" };

    using Outcome = std::expected<void, RuleError>;

    /// What a part of a text is, or what is wrong with it.
    template <typename T>
    using Parsed = std::expected<T, std::string>;

    /// What reading a part of a rule needs to know of the rest.
    struct Context
    {
        uint32_t arguments = 0; ///< How many `$N` there are for each pattern of the rule.
    };

    [[nodiscard]] std::unexpected<RuleError> failure(json::Position const& where, std::string message)
    {
        return std::unexpected { RuleError {
            .line = where.line, .column = where.column, .message = std::move(message) } };
    }

    /// The name of a JSON value's kind.
    [[nodiscard]] std::string_view nameOf(json::Kind kind) noexcept
    {
        switch (kind)
        {
            case json::Kind::Null: return "null";
            case json::Kind::Boolean: return "a boolean";
            case json::Kind::String: return "a text";
            case json::Kind::Array: return "an array";
            case json::Kind::Object: return "an object";
            default: return "a number";
        }
    }

    [[nodiscard]] std::unexpected<RuleError> wrongKind(json::Value const& value, std::string_view expected)
    {
        return failure(value.position(), std::format("expected {}, not {}", expected, nameOf(value.kind())));
    }

    [[nodiscard]] std::string_view trimmed(std::string_view text) noexcept
    {
        constexpr auto Blanks = std::string_view { " \t\r\n" };
        auto const first = text.find_first_not_of(Blanks);
        return first == std::string_view::npos
                   ? std::string_view {}
                   : text.substr(first, text.find_last_not_of(Blanks) + 1 - first);
    }

    /// Names in a list for a person: "`a`, `b`".
    [[nodiscard]] std::string listed(std::ranges::input_range auto&& names)
    {
        auto result = std::string {};
        for (std::string_view const name: names)
            result += std::format("{}`{}`", result.empty() ? "" : ", ", name);
        return result;
    }

    // Parts of texts.

    [[nodiscard]] bool isInName(char character) noexcept
    {
        // Every byte of a character beyond ASCII counts, as C++ has names with such.
        return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z')
               || (character >= '0' && character <= '9') || character == '_'
               || static_cast<unsigned char>(character) >= 0x80;
    }

    [[nodiscard]] Parsed<Path> parsePath(std::string_view text)
    {
        auto path = Path {};
        auto rest = trimmed(text);
        if (rest.starts_with('*'))
        {
            path.follow = Follow::Yes;
            rest = trimmed(rest.substr(1));
        }
        if (rest == ".")
            return path;
        for (auto const part: std::views::split(rest, '.'))
        {
            auto const name = std::string_view { part };
            if (name.empty() || !std::ranges::all_of(name, isInName) || (name[0] >= '0' && name[0] <= '9'))
                return std::unexpected { std::format("bad path `{}`: expected {}", text, PathHelp) };
            path.names.emplace_back(name);
        }
        if (path.names.empty())
            return std::unexpected { std::format("empty path: expected {}", PathHelp) };
        if (path.names.size() > LongestPath)
            return std::unexpected { std::format("a path of more than {} names", LongestPath) };
        return path;
    }

    [[nodiscard]] Parsed<ArgumentRef> parseArgument(std::string_view text, Context const& context)
    {
        auto const number = parseNumber(text.substr(1));
        if (!number.has_value() || number->isNegative || number->bits == 0)
            return std::unexpected { std::format("bad argument `{}`: expected `$1` or a later one", text) };
        if (number->bits > context.arguments)
            return std::unexpected { std::format(
                "there is no `{}`: the type's pattern has {} `*`", text, context.arguments) };
        return ArgumentRef { .index = static_cast<uint32_t>(number->bits - 1) };
    }

    /// Checks each `$N` in a type's name.
    [[nodiscard]] Parsed<ArgumentRef> checkArguments(std::string_view text, Context const& context)
    {
        auto at = text.find('$');
        while (at != std::string_view::npos)
        {
            auto const end = std::min(text.find_first_not_of("0123456789", at + 1), text.size());
            if (auto found = parseArgument(text.substr(at, end - at), context); !found.has_value())
                return found;
            at = text.find('$', end);
        }
        return ArgumentRef {};
    }

    /// Reads a pattern, and refuses what is never in the name that it is compared with.
    [[nodiscard]] Parsed<TypePattern> parseTypePattern(std::string_view text)
    {
        constexpr auto Keywords =
            std::to_array<std::string_view>({ "struct ", "class ", "union ", "enum ", "typename " });
        constexpr auto Qualifiers = std::to_array<std::string_view>({ "const", "volatile" });
        for (auto const keyword: Keywords)
            if (text.starts_with(keyword))
                return std::unexpected { std::format("a type's name is without `{}`: expected `{}`",
                                                     trimmed(keyword),
                                                     trimmed(text.substr(keyword.size()))) };
        if (text.starts_with("::"))
            return std::unexpected { std::format("a type's name is without the first `::`: expected `{}`",
                                                 text.substr(2)) };
        for (auto const qualifier: Qualifiers)
        {
            if (text.ends_with(std::format(" {}", qualifier)))
            {
                auto const rest = trimmed(text.substr(0, text.size() - qualifier.size()));
                // What is proposed must be right.
                if (auto pattern = TypePattern::parse(rest); !pattern.has_value())
                    return pattern;
                return std::unexpected { std::format(
                    "a pattern is compared with the type without `{}`: expected `{}`", qualifier, rest) };
            }
            if (!text.starts_with(std::format("{} ", qualifier)))
                continue;
            auto const rest = trimmed(text.substr(qualifier.size()));
            if (auto pattern = TypePattern::parse(rest); !pattern.has_value())
                return pattern;
            // Without a `[` there is no bound: nothing is found then, which is beyond the end.
            auto const bound = rest.ends_with(']') ? std::min(rest.rfind('['), rest.size()) : rest.size();
            return std::unexpected { std::format("`{}` stands behind what it belongs to, and is left out of "
                                                 "a whole type: expected `{}{}{}`",
                                                 qualifier,
                                                 trimmed(rest.substr(0, bound)),
                                                 bound == rest.size() ? "" : std::format(" {}", qualifier),
                                                 rest.substr(bound)) };
        }
        return TypePattern::parse(text);
    }

    [[nodiscard]] Parsed<Operand> parseOperand(std::string_view whole, Context const& context)
    {
        auto const text = trimmed(whole);
        // They are no names of members, and a flag is best compared with them.
        if (text == "true" || text == "false")
            return RuleNumber { .bits = text == "true" ? 1U : 0U };
        if (text.contains("&&") || text.contains("||"))
            return std::unexpected { std::format("`{}` is more than one comparison: expected one in each "
                                                 "text, and an array of texts where all "
                                                 "must hold",
                                                 text) };
        auto const toOperand = [](auto part) {
            return Operand { std::move(part) };
        };
        if (text.starts_with('$'))
            return parseArgument(text, context).transform(toOperand);
        if (!text.empty() && (text[0] == '-' || (text[0] >= '0' && text[0] <= '9')))
        {
            auto const number = parseNumber(text);
            return number.has_value() ? Parsed<Operand> { *number }
                                      : std::unexpected { std::format("bad number `{}`", text) };
        }
        return parsePath(text).transform(toOperand);
    }

    [[nodiscard]] Parsed<Condition> parseCondition(std::string_view text, Context const& context)
    {
        constexpr auto IsText = std::string_view { " is " };
        constexpr auto ExistsText = std::string_view { "exists " };
        auto condition = Condition { .text = std::string { trimmed(text) } };
        if (condition.text.starts_with(ExistsText))
        {
            condition.comparison = Comparison::Exists;
            condition.typeName = trimmed(std::string_view { condition.text }.substr(ExistsText.size()));
            if (auto const checked = checkArguments(condition.typeName, context); !checked.has_value())
                return std::unexpected { checked.error() };
            auto const pattern = parseTypePattern(condition.typeName);
            if (!pattern.has_value())
                return std::unexpected { pattern.error() };
            if (!condition.typeName.ends_with('>'))
                return std::unexpected { std::format(
                    "`exists` looks for types with template arguments, such as `A<*>`, not for `{}`",
                    condition.typeName) };
            return condition;
        }
        if (auto const at = text.find(IsText); at != std::string_view::npos)
        {
            auto path = parsePath(text.substr(0, at));
            if (!path.has_value())
                return std::unexpected { std::move(path.error()) };
            auto pattern = parseTypePattern(trimmed(text.substr(at + IsText.size())));
            if (!pattern.has_value())
                return std::unexpected { std::move(pattern.error()) };
            condition.left = *std::move(path);
            condition.comparison = Comparison::Is;
            condition.type = *std::move(pattern);
            return condition;
        }
        // The first of them in the text, and of those at one place the one the table has first.
        auto found = std::string_view::npos;
        auto const* row = &ComparisonTable.front();
        for (auto const& each: ComparisonTable)
            if (auto const at = text.find(each.text);
                each.comparison != Comparison::Is && each.comparison != Comparison::Exists && at < found)
            {
                found = at;
                row = &each;
            }
        if (found == std::string_view::npos)
            return std::unexpected { std::format(
                "bad condition `{}`: expected a path, one of {} and a number, such as `__size_ != 0`",
                text,
                listed(ComparisonTable | std::views::transform(&ComparisonRow::text))) };
        auto left = parseOperand(text.substr(0, found), context);
        if (!left.has_value())
            return std::unexpected { std::move(left.error()) };
        auto right = parseOperand(text.substr(found + row->text.size()), context);
        if (!right.has_value())
            return std::unexpected { std::move(right.error()) };
        condition.left = *std::move(left);
        condition.comparison = row->comparison;
        condition.right = *std::move(right);
        return condition;
    }

    [[nodiscard]] Parsed<Summary> parseSummary(std::string_view text, Context const& context)
    {
        auto summary = Summary {};
        auto literal = std::string {};
        auto at = std::size_t { 0 };
        while (at < text.size())
        {
            auto const character = text[at];
            auto const isBrace = character == '{' || character == '}';
            if (!isBrace || (at + 1 < text.size() && text[at + 1] == character))
            {
                literal.push_back(character);
                at += isBrace ? 2 : 1;
                continue;
            }
            auto const end = text.find('}', at);
            if (character == '}' || end == std::string_view::npos)
                return std::unexpected { std::format(
                    "a single `{}` in `{}`: expected `{{PATH}}`, or `{}{}` for the brace itself",
                    character,
                    text,
                    character,
                    character) };
            if (!literal.empty())
                summary.pieces.emplace_back(std::exchange(literal, {}));
            auto const inner = trimmed(text.substr(at + 1, end - at - 1));
            at = end + 1;
            if (inner == "size")
                summary.pieces.emplace_back(SizeRef {});
            else if (inner.starts_with('$'))
            {
                auto const argument = parseArgument(inner, context);
                if (!argument.has_value())
                    return std::unexpected { argument.error() };
                summary.pieces.emplace_back(*argument);
            }
            else
            {
                auto path = parsePath(inner);
                if (!path.has_value())
                    return std::unexpected { std::move(path.error()) };
                summary.pieces.emplace_back(*std::move(path));
            }
        }
        if (!literal.empty())
            summary.pieces.emplace_back(std::move(literal));
        if (summary.pieces.size() > LongestSummary)
            return std::unexpected { std::format("a summary of more than {} parts", LongestSummary) };
        return summary;
    }

    // Values of keys, by what they are read into.

    /// Reads a text and takes it apart.
    template <typename T, typename Parse>
    [[nodiscard]] Outcome readText(T& into, json::Value const& value, std::string_view expected, Parse parse)
    {
        auto const text = value.asString();
        if (!text.has_value())
            return wrongKind(value, expected);
        auto parsed = parse(*text);
        if (!parsed.has_value())
            return failure(value.position(), std::move(parsed.error()));
        into = *std::move(parsed);
        return {};
    }

    [[nodiscard]] Outcome readValue(Path& into, json::Value const& value, Context const& /*context*/)
    {
        return readText(into, value, "a path", parsePath);
    }

    [[nodiscard]] Outcome readValue(Operand& into, json::Value const& value, Context const& context)
    {
        if (auto const number = value.asUnsigned())
        {
            into = RuleNumber { .bits = *number };
            return {};
        }
        return readText(into, value, "a path, `$N` or a whole number from 0", [&](std::string_view text) {
            return parseOperand(text, context);
        });
    }

    [[nodiscard]] Outcome readValue(Summary& into, json::Value const& value, Context const& context)
    {
        return readText(
            into, value, "a text", [&](std::string_view text) { return parseSummary(text, context); });
    }

    [[nodiscard]] Outcome readValue(TextEncoding& into, json::Value const& value, Context const& /*context*/)
    {
        auto const names = listed(EncodingTable | std::views::transform(&EncodingRow::text));
        return readText(into, value, names, [&](std::string_view text) -> Parsed<TextEncoding> {
            auto const row = std::ranges::find(EncodingTable, text, &EncodingRow::text);
            if (row == EncodingTable.end())
                return std::unexpected { std::format(
                    "unknown encoding `{}`: expected one of {}", text, names) };
            return row->encoding;
        });
    }

    [[nodiscard]] Outcome readValue(SourceLanguage& into,
                                    json::Value const& value,
                                    Context const& /*context*/)
    {
        auto const names = listed(LanguageTable | std::views::transform(&LanguageRow::text));
        return readText(into, value, names, [&](std::string_view text) -> Parsed<SourceLanguage> {
            auto const row = std::ranges::find(LanguageTable, text, &LanguageRow::text);
            if (row == LanguageTable.end())
                return std::unexpected { std::format(
                    "unknown language `{}`: expected one of {}", text, names) };
            return row->language;
        });
    }

    [[nodiscard]] Outcome readValue(TextEnd& into, json::Value const& value, Context const& /*context*/)
    {
        return readText(into, value, "`zero` or `size`", [](std::string_view text) -> Parsed<TextEnd> {
            if (text == "zero")
                return TextEnd::Zero;
            if (text == "size")
                return TextEnd::Size;
            return std::unexpected { std::format("unknown end `{}`: expected `zero` or `size`", text) };
        });
    }

    [[nodiscard]] Outcome readValue(uint64_t& into, json::Value const& value, Context const& /*context*/)
    {
        auto const number = value.asUnsigned();
        if (!number.has_value() || *number == 0)
            return failure(value.position(), "expected a whole number from 1");
        into = *number;
        return {};
    }

    /// Reads a text, or an array of texts.
    template <typename T, typename Parse>
    [[nodiscard]] Outcome readTexts(std::vector<T>& into,
                                    json::Value const& value,
                                    std::string_view expected,
                                    Parse parse)
    {
        auto const readOne = [&](json::Value const& each) -> Outcome {
            auto const text = each.asString();
            if (!text.has_value())
                return wrongKind(each, expected);
            auto part = parse(*text);
            if (!part.has_value())
                return failure(each.position(), std::move(part.error()));
            into.push_back(*std::move(part));
            return {};
        };
        auto const* const array = value.asArray();
        if (array == nullptr)
            return readOne(value);
        for (auto const& each: *array)
            if (auto const outcome = readOne(each); !outcome.has_value())
                return outcome;
        return {};
    }

    [[nodiscard]] Outcome readValue(std::vector<Condition>& into,
                                    json::Value const& value,
                                    Context const& context)
    {
        return readTexts(into, value, "a condition or an array of them", [&](std::string_view text) {
            return parseCondition(text, context);
        });
    }

    template <typename T>
    [[nodiscard]] Outcome readValue(std::optional<T>& into, json::Value const& value, Context const& context)
    {
        return readValue(into.emplace(), value, context);
    }

    /// Reads a type's name that may hold `$N`.
    [[nodiscard]] Outcome readTypeName(std::string& into, json::Value const& value, Context const& context)
    {
        return readText(into, value, "a type's name", [&](std::string_view text) -> Parsed<std::string> {
            if (trimmed(text).empty())
                return std::unexpected { std::string { "a type's name is empty" } };
            if (auto const checked = checkArguments(text, context); !checked.has_value())
                return std::unexpected { checked.error() };
            return std::string { text };
        });
    }

    /// Reads a text that is taken as it is.
    [[nodiscard]] Outcome readWord(std::string& into, json::Value const& value)
    {
        return readText(into, value, "a text", [](std::string_view text) -> Parsed<std::string> {
            return std::string { text };
        });
    }

    // Objects, by tables of their keys.

    /// Whether an object must have a key.
    enum class Presence : uint8_t
    {
        Optional,
        Needed,
        OneOf, ///< It must have one of the keys marked so, and no more.
    };

    /// A key an object may have, and how its value is read.
    template <typename T>
    struct KeyRow
    {
        std::string_view name {};
        Presence presence = Presence::Optional;
        Outcome (*read)(T& into, json::Value const& value, Context const& context) = nullptr;
        /// What must be there with it: of each text, one of the keys in it, which blanks stand between.
        std::array<std::string_view, 2> needs {};
        std::string_view excludes {}; ///< A key that must not be there with it.
    };

    /// Reads a comment, which must be a text.
    template <typename T>
    [[nodiscard]] Outcome ignoreComment(T& /*into*/, json::Value const& value, Context const& /*context*/)
    {
        auto ignored = std::string {};
        return readWord(ignored, value);
    }

    /// Checks which keys are there together.
    template <typename T>
    [[nodiscard]] Outcome checkKeys(json::Value const& value,
                                    std::string_view what,
                                    std::span<KeyRow<T> const> rows)
    {
        auto const& object = *value.asObject();
        auto const has = [&](std::string_view key) {
            return object.find(key) != nullptr;
        };
        auto choice = std::string_view {};
        for (auto const& row: rows)
        {
            if (!has(row.name))
            {
                if (row.presence == Presence::Needed)
                    return failure(value.position(), std::format("{} needs the key `{}`", what, row.name));
                continue;
            }
            auto const position = object.find(row.name)->position();
            if (row.presence == Presence::OneOf && !choice.empty())
                return failure(
                    position,
                    std::format("{} has both `{}` and `{}`: expected one of them", what, choice, row.name));
            if (row.presence == Presence::OneOf)
                choice = row.name;
            if (!row.excludes.empty() && has(row.excludes))
                return failure(
                    position,
                    std::format(
                        "{} has both `{}` and `{}`: expected one of them", what, row.excludes, row.name));
            for (auto const needed: row.needs)
            {
                auto keys = needed | std::views::split(' ')
                            | std::views::transform([](auto&& key) { return std::string_view { key }; });
                if (!needed.empty() && std::ranges::none_of(keys, has))
                    return failure(
                        position, std::format("`{}` in {} needs {} beside it", row.name, what, listed(keys)));
            }
        }
        auto choices =
            rows | std::views::filter([](KeyRow<T> const& row) { return row.presence == Presence::OneOf; })
            | std::views::transform(&KeyRow<T>::name);
        if (choice.empty() && !std::ranges::empty(choices))
            return failure(value.position(), std::format("{} needs one of {}", what, listed(choices)));
        return {};
    }

    /// Reads an object.
    /// @param what What it is, for a person.
    template <typename T, std::size_t Count>
    [[nodiscard]] Outcome readObject(T& into,
                                     json::Value const& value,
                                     std::string_view what,
                                     std::array<KeyRow<T>, Count> const& rows,
                                     Context const& context)
    {
        auto const* const object = value.asObject();
        if (object == nullptr)
            return wrongKind(value, std::format("an object for {}", what));
        for (auto const& member: *object)
        {
            auto const row = std::ranges::find(rows, member.name, &KeyRow<T>::name);
            if (row == rows.end())
                return failure(member.namePosition,
                               std::format("unknown key `{}` in {}: expected one of {}",
                                           member.name,
                                           what,
                                           listed(rows | std::views::transform(&KeyRow<T>::name))));
            if (auto outcome = row->read(into, member.value, context); !outcome.has_value())
                return outcome;
        }
        return checkKeys<T>(value, what, rows);
    }

    using Json = json::Value;

    constexpr auto ItemsKeys = std::to_array<KeyRow<ItemsKind>>({
        { .name = "data",
          .presence = Presence::OneOf,
          .read = [](ItemsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.data, value, context); },
          .needs = { "size end" } },
        { .name = "array",
          .presence = Presence::OneOf,
          .read = [](ItemsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.array, value, context); } },
        { .name = "size",
          .presence = Presence::Optional,
          .read = [](ItemsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.size, value, context); } },
        { .name = "end",
          .presence = Presence::Optional,
          .read = [](ItemsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.end, value, context); },
          .needs = { "data" },
          .excludes = "size" },
        { .name = "text",
          .presence = Presence::Optional,
          .read = [](ItemsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.text, value, context); } },
        { .name = "textEnd",
          .presence = Presence::Optional,
          .read = [](ItemsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.textEnd, value, context); },
          .needs = { "text" } },
        { .name = "element",
          .presence = Presence::Optional,
          .read = [](ItemsKind& kind,
                     Json const& value,
                     Context const& context) { return readTypeName(kind.element, value, context); },
          .needs = { "data" },
          .excludes = "text" },
        { .name = "capacity",
          .presence = Presence::Optional,
          .read = [](ItemsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.capacity, value, context); },
          .needs = { "data" } },
    });

    /// The keys that a list and a tree have in common.
    template <typename T>
    constexpr auto NodeKeys = std::to_array<KeyRow<T>>({
        { .name = "node",
          .presence = Presence::Needed,
          .read = [](T& kind,
                     Json const& value,
                     Context const& context) { return readTypeName(kind.node.type, value, context); } },
        { .name = "value",
          .presence = Presence::Needed,
          .read = [](T& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.node.value, value, context); } },
        { .name = "size",
          .presence = Presence::Optional,
          .read = [](T& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.node.size, value, context); } },
        { .name = "key",
          .presence = Presence::Optional,
          .read = [](T& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.node.key, value, context); },
          .needs = { "mapped" } },
        { .name = "mapped",
          .presence = Presence::Optional,
          .read = [](T& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.node.mapped, value, context); },
          .needs = { "key" } },
    });

    /// One table behind the other.
    template <typename T, std::size_t First, std::size_t Second>
    [[nodiscard]] consteval std::array<KeyRow<T>, First + Second> joined(
        std::array<KeyRow<T>, First> const& first, std::array<KeyRow<T>, Second> const& second)
    {
        auto result = std::array<KeyRow<T>, First + Second> {};
        std::ranges::copy(second, std::ranges::copy(first, result.begin()).out);
        return result;
    }

    constexpr auto ListKeys =
        joined(std::to_array<KeyRow<ListKind>>({
                   { .name = "first",
                     .presence = Presence::Needed,
                     .read = [](ListKind& kind,
                                Json const& value,
                                Context const& context) { return readValue(kind.first, value, context); } },
                   { .name = "next",
                     .presence = Presence::Needed,
                     .read = [](ListKind& kind,
                                Json const& value,
                                Context const& context) { return readValue(kind.next, value, context); } },
                   { .name = "previous",
                     .presence = Presence::Optional,
                     .read =
                         [](ListKind& kind, Json const& value, Context const& context) {
                             return readValue(kind.previous, value, context);
                         } },
                   { .name = "end",
                     .presence = Presence::Optional,
                     .read = [](ListKind& kind,
                                Json const& value,
                                Context const& context) { return readValue(kind.end, value, context); } },
               }),
               NodeKeys<ListKind>);

    constexpr auto TreeKeys =
        joined(std::to_array<KeyRow<TreeKind>>({
                   { .name = "root",
                     .presence = Presence::Needed,
                     .read = [](TreeKind& kind,
                                Json const& value,
                                Context const& context) { return readValue(kind.root, value, context); } },
                   { .name = "left",
                     .presence = Presence::Needed,
                     .read = [](TreeKind& kind,
                                Json const& value,
                                Context const& context) { return readValue(kind.left, value, context); } },
                   { .name = "right",
                     .presence = Presence::Needed,
                     .read = [](TreeKind& kind,
                                Json const& value,
                                Context const& context) { return readValue(kind.right, value, context); } },
                   { .name = "parent",
                     .presence = Presence::Optional,
                     .read = [](TreeKind& kind,
                                Json const& value,
                                Context const& context) { return readValue(kind.parent, value, context); } },
                   { .name = "header",
                     .presence = Presence::Optional,
                     .read = [](TreeKind& kind,
                                Json const& value,
                                Context const& context) { return readValue(kind.header, value, context); },
                     .needs = { "parent" } },
               }),
               NodeKeys<TreeKind>);

    constexpr auto SegmentsKeys = std::to_array<KeyRow<SegmentsKind>>({
        { .name = "blocks",
          .presence = Presence::Needed,
          .read = [](SegmentsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.blocks, value, context); } },
        { .name = "end",
          .presence = Presence::Optional,
          .read = [](SegmentsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.end, value, context); } },
        { .name = "start",
          .presence = Presence::Needed,
          .read = [](SegmentsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.start, value, context); } },
        { .name = "size",
          .presence = Presence::Needed,
          .read = [](SegmentsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.size, value, context); } },
        { .name = "blockBytes",
          .presence = Presence::Needed,
          .read = [](SegmentsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.blockBytes, value, context); } },
        { .name = "blockLeast",
          .presence = Presence::Optional,
          .read = [](SegmentsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.blockLeast, value, context); } },
    });

    constexpr auto MemberKeys = std::to_array<KeyRow<NamedPath>>({
        { .name = "name",
          .presence = Presence::Needed,
          .read = [](NamedPath& member,
                     Json const& value,
                     Context const& /*context*/) { return readWord(member.name, value); } },
        { .name = "path",
          .presence = Presence::Needed,
          .read = [](NamedPath& member,
                     Json const& value,
                     Context const& context) { return readValue(member.path, value, context); } },
    });

    [[nodiscard]] Outcome readMembers(FieldsKind& kind, Json const& value, Context const& context)
    {
        auto const* const array = value.asArray();
        if (array == nullptr)
            return wrongKind(value, "an array of members, `{ \"name\": …, \"path\": … }`");
        for (auto const& each: *array)
            if (auto outcome = readObject(
                    kind.members.emplace_back(), each, "a member of `fields`", MemberKeys, context);
                !outcome.has_value())
                return outcome;
        return {};
    }

    constexpr auto FieldsKeys = std::to_array<KeyRow<FieldsKind>>({
        { .name = "members", .presence = Presence::OneOf, .read = readMembers },
        { .name = "basesOf",
          .presence = Presence::OneOf,
          .read = [](FieldsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.basesOf, value, context); },
          .needs = { "value" } },
        { .name = "value",
          .presence = Presence::Optional,
          .read = [](FieldsKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.value, value, context); },
          .needs = { "basesOf" } },
    });

    constexpr auto ChoiceKeys = std::to_array<KeyRow<ChoiceKind>>({
        { .name = "value",
          .presence = Presence::OneOf,
          .read = [](ChoiceKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.value, value, context); } },
        { .name = "pointer",
          .presence = Presence::OneOf,
          .read = [](ChoiceKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.pointer, value, context); } },
        { .name = "text",
          .presence = Presence::OneOf,
          .read = [](ChoiceKind& kind,
                     Json const& value,
                     Context const& /*context*/) { return readWord(kind.text, value); } },
        { .name = "index",
          .presence = Presence::Optional,
          .read = [](ChoiceKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.index, value, context); },
          .needs = { "first", "value" } },
        { .name = "first",
          .presence = Presence::Optional,
          .read = [](ChoiceKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.first, value, context); },
          .needs = { "next" } },
        { .name = "next",
          .presence = Presence::Optional,
          .read = [](ChoiceKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.next, value, context); },
          .needs = { "index" } },
    });

    constexpr auto AdapterKeys = std::to_array<KeyRow<AdapterKind>>({
        { .name = "member",
          .presence = Presence::Needed,
          .read = [](AdapterKind& kind,
                     Json const& value,
                     Context const& context) { return readValue(kind.member, value, context); } },
    });

    /// Reads what a variant shows.
    template <typename T, std::size_t Count>
    [[nodiscard]] Outcome readKind(VariantRule& variant,
                                   Json const& value,
                                   std::string_view what,
                                   std::array<KeyRow<T>, Count> const& rows,
                                   Context const& context)
    {
        return readObject(variant.kind.emplace<T>(), value, what, rows, context);
    }

    constexpr auto VariantKeys = std::to_array<KeyRow<VariantRule>>({
        { .name = "comment", .presence = Presence::Optional, .read = ignoreComment<VariantRule> },
        { .name = "when",
          .presence = Presence::Optional,
          .read = [](VariantRule& variant,
                     Json const& value,
                     Context const& context) { return readValue(variant.when, value, context); } },
        { .name = "valid",
          .presence = Presence::Optional,
          .read = [](VariantRule& variant,
                     Json const& value,
                     Context const& context) { return readValue(variant.valid, value, context); } },
        { .name = "summary",
          .presence = Presence::Optional,
          .read = [](VariantRule& variant,
                     Json const& value,
                     Context const& context) { return readValue(variant.summary, value, context); } },
        { .name = "readOnly",
          .presence = Presence::Optional,
          .read = [](VariantRule& variant, Json const& value, Context const& /*context*/) -> Outcome {
              if (value.asBoolean() == json::Truth::NoBoolean)
                  return wrongKind(value, "`true` or `false`");
              variant.children = value.isTrue() ? ChildAccess::ReadOnly : ChildAccess::ReadWrite;
              return {};
          } },
        { .name = "items",
          .presence = Presence::OneOf,
          .read =
              [](VariantRule& variant, Json const& value, Context const& context) {
                  return readKind(variant, value, "`items`", ItemsKeys, context);
              } },
        { .name = "list",
          .presence = Presence::OneOf,
          .read =
              [](VariantRule& variant, Json const& value, Context const& context) {
                  return readKind(variant, value, "`list`", ListKeys, context);
              } },
        { .name = "tree",
          .presence = Presence::OneOf,
          .read =
              [](VariantRule& variant, Json const& value, Context const& context) {
                  return readKind(variant, value, "`tree`", TreeKeys, context);
              } },
        { .name = "segments",
          .presence = Presence::OneOf,
          .read = [](VariantRule& variant,
                     Json const& value,
                     Context const&
                         context) { return readKind(variant, value, "`segments`", SegmentsKeys, context); } },
        { .name = "fields",
          .presence = Presence::OneOf,
          .read =
              [](VariantRule& variant, Json const& value, Context const& context) {
                  return readKind(variant, value, "`fields`", FieldsKeys, context);
              } },
        { .name = "choice",
          .presence = Presence::OneOf,
          .read =
              [](VariantRule& variant, Json const& value, Context const& context) {
                  return readKind(variant, value, "`choice`", ChoiceKeys, context);
              } },
        { .name = "adapter",
          .presence = Presence::OneOf,
          .read =
              [](VariantRule& variant, Json const& value, Context const& context) {
                  return readKind(variant, value, "`adapter`", AdapterKeys, context);
              } },
    });

    /// Reads the name of the types that a rule is for.
    [[nodiscard]] Parsed<TypePattern> readPattern(std::string_view text)
    {
        auto pattern = parseTypePattern(trimmed(text));
        if (!pattern.has_value())
            return pattern;
        if (pattern->key().empty())
            return std::unexpected { std::string { "`*` alone describes every type: expected a name" } };
        switch (pattern->values())
        {
            case TypePattern::Values::NoneOfAPointer:
                return std::unexpected { std::format("no rule applies to `{}`: pointers and references are "
                                                     "shown as such, and `*` stands for a "
                                                     "whole template argument alone, as in `A<*>`",
                                                     text) };
            case TypePattern::Values::NoneOfASlice:
                return std::unexpected { std::format(
                    "no rule applies to `{}`: a slice is always behind a reference or in a box, as in `&[*]`",
                    text) };
            case TypePattern::Values::Some: break;
        }
        return pattern;
    }

    [[nodiscard]] Outcome readTypes(Rule& rule, Json const& value, Context const& /*context*/)
    {
        auto const outcome = readTexts(rule.types, value, "a type's name or an array of them", readPattern);
        if (outcome.has_value() && rule.types.empty())
            return failure(value.position(), "expected at least one type's name");
        return outcome;
    }

    [[nodiscard]] Outcome readVariants(Rule& rule, Json const& value, Context const& context)
    {
        auto const* const array = value.asArray();
        if (array == nullptr)
            return wrongKind(value, "an array of variants");
        for (auto const& each: *array)
        {
            auto& variant = rule.variants.emplace_back();
            variant.line = each.position().line;
            if (auto outcome = readObject(variant, each, "a variant", VariantKeys, context);
                !outcome.has_value())
                return outcome;
        }
        return {};
    }

    constexpr auto RuleKeys = std::to_array<KeyRow<Rule>>({
        { .name = "comment", .presence = Presence::Optional, .read = ignoreComment<Rule> },
        // readRule() has read it.
        { .name = "type",
          .presence = Presence::Needed,
          .read =
              [](Rule& /*rule*/, Json const& /*value*/, Context const& /*context*/) { return Outcome {}; } },
        { .name = "language",
          .presence = Presence::Optional,
          .read = [](Rule& rule,
                     Json const& value,
                     Context const& context) { return readValue(rule.language, value, context); } },
        { .name = "summary",
          .presence = Presence::Optional,
          .read = [](Rule& rule,
                     Json const& value,
                     Context const& context) { return readValue(rule.summary, value, context); } },
        { .name = "variants", .presence = Presence::Needed, .read = readVariants },
    });

    [[nodiscard]] Outcome readRule(Rule& rule, Json const& value)
    {
        auto context = Context {};
        rule.line = value.position().line;
        // The type comes first wherever it stands: the rest may name what its `*` stand for.
        if (auto const* const object = value.asObject(); object != nullptr)
            if (auto const* const type = object->find("type"); type != nullptr)
            {
                if (auto outcome = readTypes(rule, *type, context); !outcome.has_value())
                    return outcome;
                context.arguments =
                    std::ranges::min(rule.types | std::views::transform([](TypePattern const& pattern) {
                                         return pattern.exactness().anys;
                                     }));
            }
        return readObject(rule, value, "a rule", RuleKeys, context);
    }

    using Rules = std::vector<Rule>;

    constexpr auto FileKeys = std::to_array<KeyRow<Rules>>({
        { .name = "comment", .presence = Presence::Optional, .read = ignoreComment<Rules> },
        { .name = "version",
          .presence = Presence::Needed,
          .read = [](Rules& /*rules*/, Json const& value, Context const& /*context*/) -> Outcome {
              if (value.asUnsigned() != FormatVersion)
                  return failure(value.position(),
                                 std::format("unknown version: expected {}", FormatVersion));
              return {};
          } },
        { .name = "rules",
          .presence = Presence::Needed,
          .read = [](Rules& rules, Json const& value, Context const& /*context*/) -> Outcome {
              auto const* const array = value.asArray();
              if (array == nullptr)
                  return wrongKind(value, "an array of rules");
              for (auto const& each: *array)
                  if (auto outcome = readRule(rules.emplace_back(), each); !outcome.has_value())
                      return outcome;
              return {};
          } },
    });

} // namespace

std::expected<std::vector<Rule>, RuleError> readRules(std::string_view json)
{
    auto const file = json::read(json, FileLimits);
    if (!file.has_value())
    {
        auto const& error = file.error();
        return failure({ .line = error.line, .column = error.column },
                       std::string { json::messageOf(error.code) });
    }
    // The version comes first wherever it stands: another one may have other keys.
    if (auto const& version = (*file)["version"]; !version.isNull() && version.asUnsigned() != FormatVersion)
        return failure(version.position(), std::format("unknown version: expected {}", FormatVersion));
    auto rules = Rules {};
    if (auto outcome = readObject(rules, *file, "the file", FileKeys, {}); !outcome.has_value())
        return std::unexpected { std::move(outcome.error()) };
    return rules;
}

} // namespace isoline::symbols::detail
