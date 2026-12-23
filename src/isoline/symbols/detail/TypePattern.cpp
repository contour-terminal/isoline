// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/TypePattern.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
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

    /// Takes a name with arguments apart, an array of one dimension included.
    [[nodiscard]] std::optional<TemplateName> split(std::string_view name)
    {
        if (!name.ends_with(']'))
            return splitTemplate(name);
        auto const open = name.rfind('[');
        if (open == std::string_view::npos || open == 0 || name[open - 1] == ']')
            return std::nullopt;
        auto const element = name.substr(0, name.find_last_not_of(' ', open - 1) + 1);
        return TemplateName { .base = ArrayKey,
                              .arguments = { element, name.substr(open + 1, name.size() - open - 2) } };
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

    /// Whether a name's angle brackets are not in pairs. An operator's name may have a single one.
    [[nodiscard]] bool isUnbalanced(std::string_view text)
    {
        return !text.contains("operator") && !text.contains('\'')
               && std::ranges::count(text, '<') != std::ranges::count(text, '>');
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
    auto const parts = split(text);
    if (!parts.has_value())
    {
        if (isUnbalanced(text))
            return std::unexpected { std::format("`<` and `>` are not in pairs in `{}`", text) };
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
    return node;
}

bool TypePattern::matches(Node const& node, std::string_view name, std::vector<std::string>& found)
{
    switch (node.part)
    {
        case Part::Any: found.emplace_back(name); return true;
        case Part::Exact: return node.text == name;
        // It takes no part in the comparison of the others.
        case Part::Rest: return true;
        case Part::Split: break;
    }
    auto const parts = split(name);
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

std::string TypePattern::keyOf(std::string_view name)
{
    auto const parts = split(name);
    return std::string { parts.has_value() ? parts->base : name };
}

} // namespace isoline::symbols::detail
