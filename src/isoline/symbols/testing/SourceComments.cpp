// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/testing/SourceComments.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols::testing
{

namespace
{
    [[nodiscard]] std::string_view trimmed(std::string_view text)
    {
        auto const begin = std::min(text.find_first_not_of(' '), text.size());
        return text.substr(begin, text.find_last_not_of(' ') + 1 - begin);
    }

    /// Reads a value, `TEXT { CHILD = VALUE, … }`.
    class ValueReader
    {
      public:
        explicit ValueReader(std::string_view text): _rest { trimmed(text) } {}

        /// The value of what is called @p name, up to what closes the one around it.
        [[nodiscard]] StatedValue value(std::string_view name)
        {
            auto result = StatedValue { .name = std::string { name }, .text = std::string { until("{,}") } };
            if (!_rest.starts_with('{'))
                return result;
            while (!_rest.starts_with('}'))
            {
                _rest.remove_prefix(1);
                auto const child = until("=");
                REQUIRE(_rest.starts_with('='));
                _rest.remove_prefix(1);
                result.children.push_back(value(child));
                REQUIRE_FALSE(_rest.empty());
            }
            _rest = trimmed(_rest.substr(1));
            return result;
        }

        [[nodiscard]] bool isAtEnd() const noexcept { return _rest.empty(); }

      private:
        /// What stands before the first of @p ends that is in no quotes and no parentheses.
        [[nodiscard]] std::string_view until(std::string_view ends)
        {
            auto quote = '\0';
            auto parentheses = 0;
            auto length = std::size_t { 0 };
            auto isEscaped = false;
            for (auto const letter: _rest)
            {
                if (quote == '\0' && parentheses == 0 && ends.contains(letter))
                    break;
                ++length;
                if (std::exchange(isEscaped, false))
                    continue;
                if (quote != '\0')
                {
                    isEscaped = letter == '\\';
                    quote = letter == quote ? '\0' : quote;
                }
                else if (letter == '"' || letter == '\'')
                    quote = letter;
                else if (letter == '(')
                    ++parentheses;
                else if (letter == ')')
                    --parentheses;
            }
            auto const found = trimmed(_rest.substr(0, length));
            _rest.remove_prefix(length);
            return found;
        }

        std::string_view _rest;
    };

    /// A block of a source.
    struct Block
    {
        uint32_t firstLine = 0;
        uint32_t lastLine = std::numeric_limits<uint32_t>::max();
        uint32_t depth = 0; ///< As StatedVariable::depth.
    };

    /// The block each line begins in.
    [[nodiscard]] std::vector<Block> blocksOf(std::vector<std::string_view> const& lines)
    {
        auto blocks = std::vector<Block> { Block { .firstLine = 1 } };
        auto open = std::vector<std::size_t> { 0 };
        auto blockOfLine = std::vector<std::size_t> {};
        auto head = std::string {}; // What stands before the next brace.
        auto isInComment = false;
        for (auto const& line: lines)
        {
            auto const number = static_cast<uint32_t>(blockOfLine.size()) + 1;
            blockOfLine.push_back(open.back());
            if (line.starts_with("/*"))
                isInComment = true;
            if (isInComment)
            {
                isInComment = !line.contains("*/");
                continue;
            }
            for (auto const letter: line.substr(0, line.find("//")))
            {
                if (letter == '{')
                {
                    // What holds functions is no block of one.
                    constexpr auto Outside = std::to_array<std::string_view>({ "namespace", "struct" });
                    auto const isOutside =
                        blocks[open.back()].depth == 0 && !head.contains('(')
                        && std::ranges::any_of(Outside, [&](auto word) { return head.contains(word); });
                    auto const depth = blocks[open.back()].depth + (isOutside ? 0U : 1U);
                    // A comment there holds everywhere.
                    open.push_back(isOutside ? 0 : blocks.size());
                    if (!isOutside)
                        blocks.push_back(Block { .firstLine = number, .depth = depth });
                    head.clear();
                }
                else if (letter == '}')
                {
                    REQUIRE(open.size() > 1);
                    if (open.back() != 0)
                        blocks[open.back()].lastLine = number;
                    open.pop_back();
                    head.clear();
                }
                else if (letter == ';')
                    head.clear();
                else
                    head += letter;
            }
        }
        REQUIRE(open.size() == 1);
        auto result = std::vector<Block> {};
        for (auto const block: blockOfLine)
            result.push_back(blocks[block]);
        return result;
    }

    /// Whether a text is that of an address.
    [[nodiscard]] bool isAddress(std::string_view text)
    {
        return text.starts_with("0x") || text.starts_with('&');
    }

    /// A name without what it is in.
    [[nodiscard]] std::string_view lastPart(std::string_view name)
    {
        auto const separator = name.rfind("::");
        return separator == std::string_view::npos ? name : name.substr(separator + 2);
    }
} // namespace

SourceComments::SourceComments(std::string_view file)
{
    auto const source = dwarf::testing::readGuestFile(file);
    auto lines = std::vector<std::string_view> {};
    for (auto const line: source | std::views::split('\n'))
        lines.emplace_back(line);
    auto const blocks = blocksOf(lines);
    auto const isComment = [](std::string_view line) {
        return trimmed(line).starts_with("// ");
    };
    constexpr auto Sure = std::string_view { "// shows" };
    constexpr auto Unsure = std::string_view { "// may show" };
    // What such a comment begins with; nothing for another line.
    auto const kindOf = [&](std::string_view line) -> std::optional<std::string_view> {
        auto const text = trimmed(line);
        for (auto const kind: { Sure, Unsure })
            if (text.starts_with(kind)
                && (text.substr(kind.size()).starts_with(':')
                    || text.substr(kind.size()).starts_with(" at ")))
                return kind;
        return std::nullopt;
    };
    for (auto const index: std::views::iota(std::size_t { 0 }, lines.size()))
    {
        auto const line = lines[index];
        auto const number = static_cast<uint32_t>(index) + 1;
        constexpr auto Stop = std::string_view { "// stop: " };
        if (auto const at = line.find(Stop); at != std::string_view::npos)
            _stops.push_back(
                { .name = std::string { trimmed(line.substr(at + Stop.size())) }, .line = number });
        auto const kind = kindOf(line);
        if (!kind.has_value())
            continue;
        auto text = std::string { trimmed(line) };
        for (auto const next: lines | std::views::drop(index + 1) | std::views::take_while([&](auto each) {
                                  return isComment(each) && !kindOf(each).has_value();
                              }))
            text += std::format(" {}", trimmed(next).substr(3));
        auto codeLine = number + 1;
        while (codeLine <= lines.size() && isComment(lines[codeLine - 1]))
            ++codeLine;
        auto const colon = text.find(": ");
        auto const head = std::string_view { text }.substr(kind->size(), colon - kind->size());
        auto const statement = std::string_view { text }.substr(colon + 2);
        auto const equals = statement.find(" = ");
        REQUIRE(equals != std::string_view::npos);
        auto const name = statement.substr(0, equals);
        auto reader = ValueReader { statement.substr(equals + 3) };
        auto value = reader.value(name);
        INFO(text);
        REQUIRE(reader.isAtEnd());
        auto const& block = blocks[index];
        _variables.push_back({ .line = number,
                               .codeLine = codeLine,
                               .stop = std::string { head.starts_with(" at ") ? head.substr(4) : "" },
                               .isSure = *kind == Sure,
                               .name = std::string { name },
                               .value = std::move(value),
                               .firstLine = block.firstLine,
                               .lastLine = block.lastLine,
                               .depth = block.depth });
    }
}

std::vector<StatedVariable> SourceComments::statedAt(std::string_view name,
                                                     uint32_t line,
                                                     std::string_view stop) const
{
    auto result = std::vector<StatedVariable> {};
    for (auto const& each: _variables)
        if (each.name == lastPart(name) && (each.stop.empty() || each.stop == stop)
            && (each.depth == 0 || (each.line <= line && each.firstLine <= line && line <= each.lastLine)))
            result.push_back(each);
    std::ranges::stable_sort(result, std::ranges::greater {}, [](StatedVariable const& each) {
        return std::pair { each.depth, each.stop.empty() ? 0 : 1 };
    });
    // One for the stop alone wins over one of the same block for all.
    auto const same = std::ranges::unique(result, {}, &StatedVariable::depth);
    result.erase(same.begin(), same.end());
    return result;
}

std::vector<std::string> SourceComments::namesAt(uint32_t line, std::string_view stop) const
{
    auto names = std::vector<std::string> {};
    for (auto const& each: _variables)
        if (auto const stated = statedAt(each.name, line, stop); each.depth > 0 && !stated.empty()
                                                                 && stated.front().depth > 0
                                                                 && !std::ranges::contains(names, each.name))
            names.push_back(each.name);
    return names;
}

std::string differenceOf(Value const& value,
                         StatedValue const& stated,
                         std::vector<std::pair<std::string, std::string>>& addresses)
{
    auto const text = value.text();
    if (stated.text.starts_with('&'))
    {
        // A function's address has its name, any other its number.
        auto const isNamed = text.starts_with('&') && lastPart(text.substr(1)) == stated.text.substr(1);
        if (!isNamed && !text.starts_with("0x"))
            return std::format("{} is {}, not {}", stated.name, text, stated.text);
        addresses.emplace_back(stated.text, text);
    }
    else if (!stated.text.empty() && text != stated.text)
        return std::format("{} is {}, not {}", stated.name, text, stated.text);
    else if (stated.text.empty() && !text.starts_with('{'))
        return std::format("{} is {}, not a structure", stated.name, text);
    if (stated.children.empty())
        return isAddress(text) || !value.text().starts_with('{')
                   ? std::string {}
                   : std::format("{} has children that are not stated", stated.name);

    auto const page = value.children(0, 100);
    auto next = stated.children.begin();
    for (auto const& child: page.values)
    {
        if (child.name().starts_with("_vptr$"))
            continue;
        if (next == stated.children.end() || child.name() != next->name)
            return std::format("{} has a child {} that is not stated there", stated.name, child.name());
        if (auto difference = differenceOf(child, *next, addresses); !difference.empty())
            return std::format("{}: {}", stated.name, difference);
        ++next;
    }
    return next == stated.children.end() ? std::string {}
                                         : std::format("{} has no child {}", stated.name, next->name);
}

} // namespace isoline::symbols::testing
