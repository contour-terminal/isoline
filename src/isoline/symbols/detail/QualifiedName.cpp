// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/QualifiedName.hpp>

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace isoline::symbols::detail
{

namespace
{

    /// Whether a character can be part of an identifier.
    [[nodiscard]] constexpr bool isWordCharacter(char letter) noexcept
    {
        return (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z')
               || (letter >= '0' && letter <= '9') || letter == '_' || letter == '$'
               || static_cast<unsigned char>(letter) >= 0x80;
    }

    constexpr auto Operator = std::string_view { "operator" };

    /// How many characters at the start of @p text are an operator's name whose brackets do not nest,
    /// `operator()` or `operator<<`; 0 if it is something else, a conversion (`operator bool`) too.
    [[nodiscard]] std::size_t operatorLength(std::string_view text) noexcept
    {
        if (!text.starts_with(Operator))
            return 0;
        auto const rest = text.substr(Operator.size());
        for (auto const pair: { std::string_view { "()" }, std::string_view { "[]" } })
            if (rest.starts_with(pair))
                return Operator.size() + pair.size();
        // `operator<<int>` is the operator `<` for int: of `<<` that is the reading where a `>` ends it.
        if (rest.starts_with("<<") && rest.ends_with('>') && !rest.starts_with("<<<")
            && !rest.starts_with("<<="))
            return Operator.size() + 1;
        auto const symbols = std::min(rest.find_first_not_of("<>=-+*/%^&|~!,"), rest.size());
        if (symbols == 0)
            return 0;
        // The last `<` of `operator-<int>` begins arguments, and so does the third of `operator<<<int>`.
        auto const hasArguments =
            symbols < rest.size() && symbols > 1 && rest[symbols - 1] == '<' && rest[symbols] != '(';
        return Operator.size() + symbols - (hasArguments ? 1 : 0);
    }

    /// A name without blanks but those that hold two words apart.
    [[nodiscard]] std::string withoutBlanks(std::string_view name)
    {
        auto result = std::string {};
        auto isBlankBefore = false;
        for (auto const letter: name)
        {
            if (letter == ' ' || letter == '\t')
            {
                isBlankBefore = true;
                continue;
            }
            if (isBlankBefore && !result.empty() && isWordCharacter(result.back()) && isWordCharacter(letter))
                result.push_back(' ');
            isBlankBefore = false;
            result.push_back(letter);
        }
        return result;
    }

    /// Where the parameters begin in the last part of a name, `length(int) const`; its size if it has none.
    [[nodiscard]] std::size_t parametersOf(std::string_view part) noexcept
    {
        auto depth = std::size_t { 0 };
        auto const first = operatorLength(part);
        for (auto const at: std::views::iota(first, std::max(part.size(), first)))
        {
            // What stands for a name begins with a bracket: `(anonymous class)`.
            if (part[at] == '(' && depth == 0 && at > 0)
                return at;
            if (part[at] == '<' || part[at] == '(')
                ++depth;
            else if ((part[at] == '>' || part[at] == ')') && depth > 0)
                --depth;
        }
        return part.size();
    }

    /// Whether @p part, of what a person asked for, means @p other, of a function's name.
    [[nodiscard]] bool means(std::string_view part, std::string_view other) noexcept
    {
        return part == other || part == withoutArguments(other);
    }

} // namespace

std::string_view withoutArguments(std::string_view part) noexcept
{
    if (!part.ends_with('>'))
        return part;
    auto const symbols = operatorLength(part);
    if (symbols == part.size())
        return part;
    // A conversion's arguments are those of the type it converts to.
    if (symbols == 0 && part.starts_with(Operator) && part.size() > Operator.size()
        && !isWordCharacter(part[Operator.size()]))
        return part;
    auto const begin = part.find('<', symbols);
    return begin == std::string_view::npos || begin == 0 ? part : part.substr(0, begin);
}

QualifiedName::QualifiedName(std::string_view name)
{
    auto const text = withoutBlanks(name);
    auto rest = std::string_view { text };
    if (rest.starts_with("::"))
    {
        _root = Root::Global;
        rest.remove_prefix(2);
    }
    auto part = std::size_t { 0 };
    auto at = std::size_t { 0 };
    auto depth = std::size_t { 0 };
    while (at < rest.size())
    {
        // An operator is the last part of a name, unless it is within arguments; a conversion names a type,
        // which may have parts of its own.
        if (depth == 0 && at == part)
            at +=
                rest.substr(at).starts_with("operator ") ? rest.size() - at : operatorLength(rest.substr(at));
        if (at >= rest.size())
            break;
        auto const letter = rest[at];
        if (letter == '<' || letter == '(' || letter == '[' || letter == '{')
            ++depth;
        else if ((letter == '>' || letter == ')' || letter == ']' || letter == '}') && depth > 0)
            --depth;
        if (depth > 0 || !rest.substr(at).starts_with("::"))
        {
            ++at;
            continue;
        }
        _parts.emplace_back(rest.substr(part, at - part));
        at += 2;
        part = at;
    }
    auto last = rest.substr(part);
    if (auto const parameters = parametersOf(last); parameters < last.size())
    {
        last = last.substr(0, parameters);
        _parameters = Parameters::Given;
    }
    _parts.emplace_back(last);
    if (std::ranges::contains(_parts, std::string {}))
        _parts.clear();
}

bool QualifiedName::fits(QualifiedName const& function) const
{
    if (_parts.empty() || function._parts.empty() || !means(_parts.back(), function._parts.back()))
        return false;
    auto wanted = _parts.rbegin() + 1;
    auto actual = function._parts.rbegin() + 1;
    while (actual != function._parts.rend())
    {
        if (wanted != _parts.rend() && means(*wanted, *actual))
            ++wanted;
        else if (*actual != AnonymousNamespace)
            break;
        ++actual;
    }
    return wanted == _parts.rend() && (_root == Root::Anywhere || actual == function._parts.rend());
}

} // namespace isoline::symbols::detail
