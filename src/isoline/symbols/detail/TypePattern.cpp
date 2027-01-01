// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/TypePattern.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/symbols/detail/Names.hpp>

namespace isoline::symbols::detail
{

namespace
{

    constexpr auto AnyText = std::string_view { "*" };
    constexpr auto RestText = std::string_view { "**" };
    constexpr auto ArrayKey = std::string_view { "[]" };

    /// The inline namespaces of the C++ libraries that a pattern may be written with. A type's name is
    /// without them already.
    [[nodiscard]] std::vector<std::string> const& libraryVersions()
    {
        static auto const versions =
            std::vector<std::string> { "std::__1", "std::__2", "std::__ndk1", "std::__cxx11" };
        return versions;
    }

    /// Whether a name ends with the part of a pointer or a reference to what follows it: `int (*)` of
    /// `int (*)[3]`. A lambda and a type without a name end with a parenthesis, too.
    [[nodiscard]] bool endsWithPointer(std::string_view name)
    {
        auto const open = name.ends_with(')') ? name.rfind('(') : std::string_view::npos;
        if (open == std::string_view::npos)
            return false;
        auto const inside = name.substr(open + 1);
        return inside.starts_with('*') || inside.starts_with('&') || inside.contains("::*");
    }

    /// One row of SliceTable: how the name of a slice begins, and what patterns for it are looked up by.
    struct SliceRow
    {
        std::string_view opening;
        std::string_view key;
    };

    /// The slices of Rust.
    constexpr auto SliceTable = std::to_array<SliceRow>({
        { .opening = "[", .key = "[_]" },
        { .opening = "&[", .key = "&[_]" },
        { .opening = "&mut [", .key = "&mut [_]" },
    });

    /// The texts of Rust that are written like a reference.
    constexpr auto TextNames = std::to_array<std::string_view>({ "&str", "&mut str" });

    /// Takes a slice of Rust apart that a name begins with.
    /// @param end Receives what is behind it; it is not touched if there is none.
    /// @return It; nothing if the name does not begin with one, and for an array, `[i32; 3]`.
    [[nodiscard]] std::optional<TemplateName> takeSlice(std::string_view name, std::size_t& end)
    {
        auto const row = std::ranges::find_if(
            SliceTable, [&](SliceRow const& each) { return name.starts_with(each.opening); });
        if (row == SliceTable.end())
            return std::nullopt;
        auto const begin = row->opening.size();
        auto depth = 1;
        for (auto const at: std::views::iota(begin, name.size()))
        {
            auto const character = name[at];
            if (character == ';' && depth == 1)
                return std::nullopt;
            depth += character == '[' ? 1 : 0;
            depth -= character == ']' ? 1 : 0;
            if (depth > 0)
                continue;
            if (at == begin)
                return std::nullopt;
            end = at + 1;
            return TemplateName { .base = row->key, .arguments = { name.substr(begin, at - begin) } };
        }
        return std::nullopt;
    }

    /// Takes the name of an array apart. The first of its bounds is that of the array itself, and the others
    /// are those of its elements: `int[2][3]` has two of `int[3]`.
    /// @param element Receives the name of an element, if it does not stand in @p name in one piece.
    [[nodiscard]] std::optional<TemplateName> splitArray(std::string_view name, std::string& element)
    {
        // The brackets of a slice are no bounds: `&[int][3]` has three of `&[int]`.
        auto slice = std::size_t { 0 };
        static_cast<void>(takeSlice(name, slice));
        auto open = name.rfind('[');
        while (open != std::string_view::npos && open > slice && name[open - 1] == ']')
            open = name.rfind('[', open - 1);
        if (open == std::string_view::npos || open == 0)
            return std::nullopt;
        auto const base = name.substr(0, name.find_last_not_of(' ', open - 1) + 1);
        // Rust writes a reference to an array as `&[i32; 3]`: there is no element before the bracket.
        if (endsWithPointer(base) || base == "&" || base == "&mut")
            return std::nullopt;
        auto const close = name.find(']', open);
        auto const further = name.substr(close + 1);
        if (!further.empty())
            element = std::format("{}{}", base, further);
        return TemplateName { .base = ArrayKey,
                              .arguments = { further.empty() ? base : std::string_view { element },
                                             name.substr(open + 1, close - open - 1) } };
    }

    /// Takes a name with arguments apart, an array and a slice included.
    /// @param element What a part of the result may lie in; it must live as long.
    [[nodiscard]] std::optional<TemplateName> split(std::string_view name, std::string& element)
    {
        auto end = std::size_t { 0 };
        if (auto slice = takeSlice(name, end); slice.has_value() && end == name.size())
            return slice;
        return name.ends_with(']') ? splitArray(name, element) : splitTemplate(name);
    }

    /// Whether a `*` stands where an argument begins, so that it was meant for one.
    [[nodiscard]] bool hasStrayAny(std::string_view text)
    {
        auto before = '<';
        for (auto const character: text)
        {
            if (character == '*' && (before == '<' || before == ','))
                return true;
            if (character != ' ')
                before = character;
        }
        return false;
    }

    /// The kind of brackets of which a name has not as many that open as that close, as text; empty if there
    /// is none. An operator's name may have a single one.
    [[nodiscard]] std::string_view unpairedIn(std::string_view text)
    {
        if (text.contains("operator") || text.contains('\''))
            return {};
        if (std::ranges::count(text, '<') != std::ranges::count(text, '>'))
            return "`<` and `>`";
        return std::ranges::count(text, '[') != std::ranges::count(text, ']') ? "`[` and `]`" : "";
    }

} // namespace

std::expected<TypePattern, std::string> TypePattern::parse(std::string_view text)
{
    auto pattern = TypePattern {};
    auto const plain = plainName(text, libraryVersions());
    if (plain.find_first_not_of(' ') == std::string::npos)
        return std::unexpected { std::string { "a type's name is empty" } };
    auto root = pattern.parse(plain, 0);
    if (!root.has_value())
        return std::unexpected { std::move(root.error()) };
    if (root->part == Part::Rest)
        return std::unexpected { std::string {
            "`**` stands for template arguments: expected a type's name, such as `std::vector<*, **>`" } };
    pattern._root = *std::move(root);
    return pattern;
}

std::expected<TypePattern::Node, std::string> TypePattern::parse(std::string_view text, uint32_t depth)
{
    if (depth > MostDepth)
        return std::unexpected { std::string { "template arguments are nested too deeply" } };
    if (text == AnyText)
    {
        ++_exactness.anys;
        return Node { .part = Part::Any };
    }
    if (text == RestText)
    {
        ++_exactness.rests;
        return Node { .part = Part::Rest };
    }
    auto element = std::string {};
    auto const parts = split(text, element);
    if (!parts.has_value())
    {
        if (auto const brackets = unpairedIn(text); !brackets.empty())
            return std::unexpected { std::format("{} are not in pairs in `{}`", brackets, text) };
        if (hasStrayAny(text))
            return std::unexpected { std::format(
                "`*` stands for a whole template argument at the end of a type's name, not as in `{}`",
                text) };
        ++_exactness.named;
        return Node { .part = Part::Exact, .text = std::string { text } };
    }
    if (hasStrayAny(parts->base))
        return std::unexpected { std::format("`*` stands for a whole template argument, not as in `{}`",
                                             text) };
    ++_exactness.named;
    auto node = Node { .part = Part::Split, .text = std::string { parts->base } };
    for (auto const argument: parts->arguments)
    {
        if (!node.arguments.empty() && node.arguments.back().part == Part::Rest)
            return std::unexpected { std::format("`**` must be the last argument in `{}`", text) };
        auto part = parse(argument, depth + 1);
        if (!part.has_value())
            return part;
        node.arguments.push_back(*std::move(part));
    }
    // The bounds are compared from the last to the first, so `$N` would not count them as they are written.
    if (node.text == ArrayKey && node.arguments.front().text == ArrayKey
        && node.arguments.front().arguments.back().part == Part::Any)
        return std::unexpected { std::format("only the first bound of an array may be `*`, not as in `{}`",
                                             text) };
    return node;
}

bool TypePattern::matches(Node const& node, std::string_view name, std::vector<std::string>& found)
{
    switch (node.part)
    {
        case Part::Any: found.emplace_back(name); return true;
        case Part::Exact: return node.text == name;
        case Part::Split:
        // It stands last among arguments, which are compared up to it.
        case Part::Rest: break;
    }
    auto element = std::string {};
    auto const parts = split(name, element);
    if (!parts.has_value() || parts->base != node.text)
        return false;
    auto const hasRest = !node.arguments.empty() && node.arguments.back().part == Part::Rest;
    auto const wanted = node.arguments.size() - (hasRest ? 1 : 0);
    if (parts->arguments.size() < wanted || (!hasRest && parts->arguments.size() != wanted))
        return false;
    return std::ranges::equal(
        node.arguments.begin(),
        node.arguments.begin() + static_cast<std::ptrdiff_t>(wanted),
        parts->arguments.begin(),
        parts->arguments.begin() + static_cast<std::ptrdiff_t>(wanted),
        [&](Node const& part, std::string_view argument) { return matches(part, argument, found); });
}

std::optional<std::vector<std::string>> TypePattern::match(std::string_view name) const
{
    auto found = std::vector<std::string> {};
    return matches(_root, name, found) ? std::optional { std::move(found) } : std::nullopt;
}

TypePattern::Values TypePattern::values() const noexcept
{
    if (std::ranges::contains(TextNames, _root.text))
        return Values::Some;
    if (std::ranges::contains(SliceTable, _root.text, &SliceRow::key))
        return _root.text.starts_with('&') ? Values::Some : Values::NoneOfASlice;
    // What is left of a name with a star in it, or of a pointer.
    return _root.text.find_first_of("*&") == std::string::npos ? Values::Some : Values::NoneOfAPointer;
}

std::string TypePattern::keyOf(std::string_view name)
{
    auto element = std::string {};
    auto const parts = split(name, element);
    return std::string { parts.has_value() ? parts->base : name };
}

} // namespace isoline::symbols::detail
