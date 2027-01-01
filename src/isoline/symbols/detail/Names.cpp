// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Names.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/Characters.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/Scalar.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/detail/UnitIndex.hpp>

namespace isoline::symbols::detail
{

namespace
{

    using dwarf::At;
    using dwarf::Tag;

    /// What stands for a part of a name that is too long or nested too deeply.
    constexpr auto Omitted = std::string_view { "..." };

    /// The types that have template arguments, or are named by those of others.
    constexpr auto TypesWithArguments = std::to_array<Tag>(
        { Tag::StructureType, Tag::ClassType, Tag::UnionType, Tag::EnumerationType, Tag::InterfaceType });

    /// The entries whose type is a template's argument, or a function type's parameter.
    constexpr auto ArgumentTags =
        std::to_array<Tag>({ Tag::TemplateTypeParameter, Tag::TemplateValueParameter, Tag::FormalParameter });

    /// The entries that stand for the arguments of a template, one each.
    constexpr auto TemplateParameterTags = std::to_array<Tag>(
        { Tag::TemplateTypeParameter, Tag::TemplateValueParameter, Tag::GNUTemplateTemplateParam });

    /// How many entries are read for the template arguments of a type: no type that a person wrote is made of
    /// so many.
    constexpr auto MostEntriesOfArguments = uint32_t { 65'536 };

    /// The last part of a name without template arguments: `vector` of `std::vector`.
    [[nodiscard]] std::string_view lastPartOf(std::string_view name) noexcept
    {
        auto const colons = name.rfind("::");
        return colons == std::string_view::npos ? name : name.substr(colons + 2);
    }

    /// How far a reading of entries came.
    enum class Reading : uint8_t
    {
        CutShort, ///< The debug information is damaged, or as many entries were read as may be.
        Complete, ///< All were read.
    };

    /// Goes through the children of an entry.
    /// @param left How many entries may still be read, of which it takes some.
    /// @return How far it came.
    [[nodiscard]] Reading forEachChild(dwarf::Entry const& entry,
                                       uint32_t& left,
                                       std::function<void(dwarf::Entry const&)> const& visitor)
    {
        auto child = entry.firstChild();
        while (child.has_value() && child->has_value())
        {
            if (left == 0)
                return Reading::CutShort;
            --left;
            visitor(**child);
            child = (*child)->nextSibling();
        }
        return child.has_value() ? Reading::Complete : Reading::CutShort;
    }

    /// What a typedef stands for, or the type itself.
    [[nodiscard]] dwarf::Entry withoutTypedefs(dwarf::Entry type)
    {
        constexpr auto Transparent = std::to_array<Tag>({ Tag::Typedef, Tag::ConstType, Tag::VolatileType });
        for ([[maybe_unused]] auto const step: std::views::iota(0, 32))
        {
            if (!std::ranges::contains(Transparent, type.tag()))
                break;
            auto const target = typeOf(type);
            if (!target.has_value() || !target->has_value())
                break;
            type = **target;
        }
        return type;
    }

    [[nodiscard]] constexpr bool isDigit(char character) noexcept
    {
        return character >= '0' && character <= '9';
    }

    [[nodiscard]] constexpr bool isWord(char character) noexcept
    {
        // Letters beyond ASCII are bytes with the highest bit set.
        return isDigit(character) || (character >= 'a' && character <= 'z')
               || (character >= 'A' && character <= 'Z') || character == '_' || character == '$'
               || (static_cast<unsigned char>(character) & 0x80U) != 0;
    }

    /// The end of a character or a string in quotes that begins at @p begin.
    [[nodiscard]] std::size_t endOfQuote(std::string_view text, std::size_t begin)
    {
        auto at = begin + 1;
        while (at < text.size() && text[at] != text[begin])
            at += text[at] == '\\' ? 2 : 1;
        return std::min(at + 1, text.size());
    }

    /// The end of a place such as `(lambda at /a/b.cpp:1:2)`, whose path may hold anything but unequal
    /// parentheses; @p begin if none begins there.
    [[nodiscard]] std::size_t endOfPlace(std::string_view text, std::size_t begin)
    {
        constexpr auto Places = std::to_array<std::string_view>({ "(lambda", "(unnamed", "(anonymous" });
        auto const rest = text.substr(begin);
        if (std::ranges::none_of(Places, [&](std::string_view place) { return rest.starts_with(place); }))
            return begin;
        auto depth = 0;
        for (auto const index: std::views::iota(std::size_t { 0 }, rest.size()))
        {
            depth += (rest[index] == '(' ? 1 : 0) - (rest[index] == ')' ? 1 : 0);
            if (depth == 0)
                return begin + index + 1;
        }
        return text.size();
    }

    /// The end of the operator whose name begins at @p begin, behind the word `operator`: only one with angle
    /// brackets matters.
    [[nodiscard]] std::size_t endOfOperator(std::string_view text, std::size_t begin)
    {
        constexpr auto Operators = std::to_array<std::string_view>(
            { "<=>", "<<=", ">>=", "->*", "<=", ">=", "->", "<<", ">>", "<", ">" });
        auto const rest = text.substr(begin);
        auto const row = std::ranges::find_if(
            Operators, [&](std::string_view symbol) { return rest.starts_with(symbol); });
        if (row == Operators.end())
            return begin;
        // `operator<<int>` is `operator<` with an argument, `operator<<<int>` is `operator<<` with one.
        auto const behind = rest.substr(row->size());
        auto const isShorter =
            *row == "<<" && !behind.empty() && (isWord(behind.front()) || behind.front() == ':');
        return begin + (isShorter ? 1 : row->size());
    }

    /// What a name is made of, as far as brackets go.
    struct Token
    {
        std::size_t begin = 0;
        std::size_t end = 0;
        char kind = 0; ///< The character itself; 'w' for a word, 'q' for what is copied as it is.
    };

    /// The part of a name that begins at @p at, which lies in it.
    [[nodiscard]] Token tokenAt(std::string_view text, std::size_t at)
    {
        auto const character = text[at];
        if (isWord(character))
        {
            auto end = at;
            while (end < text.size() && isWord(text[end]))
                ++end;
            if (text.substr(at, end - at) == "operator")
                return { .begin = at, .end = endOfOperator(text, end), .kind = 'q' };
            return { .begin = at, .end = end, .kind = 'w' };
        }
        if (character == '\'' || character == '"')
            return { .begin = at, .end = endOfQuote(text, at), .kind = 'q' };
        if (character == '(')
            if (auto const end = endOfPlace(text, at); end != at)
                return { .begin = at, .end = end, .kind = 'q' };
        if (text.substr(at).starts_with("->"))
            return { .begin = at, .end = at + 2, .kind = 'q' };
        return { .begin = at, .end = at + 1, .kind = character };
    }

    /// Without blanks around it.
    [[nodiscard]] std::string_view trimmed(std::string_view text)
    {
        auto const first = text.find_first_not_of(' ');
        if (first == std::string_view::npos)
            return {};
        return text.substr(first, text.find_last_not_of(' ') - first + 1);
    }

    /// A number without the suffix that says its type.
    [[nodiscard]] std::string_view withoutSuffix(std::string_view word)
    {
        auto const last = word.find_last_not_of("uUlL");
        auto const number = word.substr(0, last == std::string_view::npos ? 0 : last + 1);
        return !number.empty() && std::ranges::all_of(number, isDigit) ? number : word;
    }

    /// The declarator behind the name of a type: `const`, `*`, `(*)[3]`.
    [[nodiscard]] std::string joined(std::string_view front, std::string_view declarator)
    {
        if (front.empty() || declarator.empty())
            return std::format("{}{}", front, declarator);
        auto const isBehindSign = front.back() == '*' || front.back() == '&';
        auto const needsBlank = isWord(declarator.front()) || (declarator.front() == '(' && !isBehindSign);
        return std::format("{}{}{}", front, needsBlank ? " " : "", declarator);
    }

    /// What a type puts into the declarator of what it leads to.
    struct ModifierRow
    {
        Tag tag;
        std::string_view text;
    };

    constexpr auto Modifiers = std::to_array<ModifierRow>({
        { .tag = Tag::ConstType, .text = "const" },
        { .tag = Tag::VolatileType, .text = "volatile" },
        { .tag = Tag::RestrictType, .text = "__restrict" },
        { .tag = Tag::AtomicType, .text = "_Atomic" },
        { .tag = Tag::PointerType, .text = "*" },
        { .tag = Tag::ReferenceType, .text = "&" },
        { .tag = Tag::RvalueReferenceType, .text = "&&" },
    });

    /// What a type without a name is called.
    struct NamelessRow
    {
        Tag tag;
        std::string_view text;
    };

    constexpr auto Nameless = std::to_array<NamelessRow>({
        { .tag = Tag::StructureType, .text = "(anonymous struct)" },
        { .tag = Tag::ClassType, .text = "(anonymous class)" },
        { .tag = Tag::UnionType, .text = "(anonymous union)" },
        { .tag = Tag::EnumerationType, .text = "(anonymous enum)" },
        { .tag = Tag::Namespace, .text = "(anonymous namespace)" },
    });

    [[nodiscard]] bool isClass(Tag tag) noexcept
    {
        return tag == Tag::StructureType || tag == Tag::ClassType || tag == Tag::UnionType;
    }

    /// Whether a unit was written in Rust.
    [[nodiscard]] bool isRust(dwarf::Unit const& unit)
    {
        return Names::languageIn(unit) == SourceLanguage::Rust;
    }

    /// Takes the words of a qualifier off the front of a declarator: `const` of `const[3]`.
    [[nodiscard]] std::string_view takeQualifiers(std::string_view& declarator)
    {
        auto end = std::size_t { 0 };
        while (end < declarator.size() && (isWord(declarator[end]) || declarator[end] == ' '))
            ++end;
        // `Point::*` begins with a word, too.
        if (declarator.substr(end).starts_with(':'))
            return {};
        auto const qualifiers = declarator.substr(0, end);
        declarator.remove_prefix(end);
        return qualifiers;
    }

} // namespace

std::optional<TemplateName> splitTemplate(std::string_view name)
{
    auto result = TemplateName {};
    auto open = std::vector<char> {};
    auto argument = std::size_t { 0 };
    auto end = std::size_t { 0 }; // Behind the last bracket that closed the outermost arguments.
    auto at = std::size_t { 0 };
    while (at < name.size())
    {
        auto const token = tokenAt(name, at);
        at = token.end;
        if (token.kind == '<')
        {
            if (open.empty())
            {
                // Those of the last part count: `std::vector<int>::rebind<char>`.
                result = TemplateName { .base = name.substr(0, token.begin) };
                argument = token.end;
            }
            open.push_back('<');
        }
        else if (token.kind == '(' || token.kind == '[' || token.kind == '{')
            open.push_back(token.kind);
        else if (token.kind == ')' || token.kind == ']' || token.kind == '}')
        {
            if (open.empty() || open.back() == '<')
                return std::nullopt;
            open.pop_back();
        }
        else if (token.kind == '>' && !open.empty() && open.back() == '<')
        {
            open.pop_back();
            if (open.empty())
            {
                auto const last = trimmed(name.substr(argument, token.begin - argument));
                if (!last.empty() || !result.arguments.empty())
                    result.arguments.push_back(last);
                end = token.end;
            }
        }
        else if (token.kind == ',' && open.size() == 1 && open.back() == '<')
        {
            result.arguments.push_back(trimmed(name.substr(argument, token.begin - argument)));
            argument = token.end;
        }
    }
    if (!open.empty() || end == 0 || end != name.size())
        return std::nullopt;
    return result;
}

std::string plainName(std::string_view name, std::span<std::string const> inlineNamespaces)
{
    auto result = std::string {};
    result.reserve(name.size());
    auto at = std::size_t { 0 };
    while (at < name.size())
    {
        auto const token = tokenAt(name, at);
        auto text = name.substr(token.begin, token.end - token.begin);
        at = token.end;
        if (token.kind == ' ')
        {
            // A blank says something between two words alone, and behind a comma.
            auto const next = name.find_first_not_of(' ', at);
            auto const isNeeded =
                next != std::string_view::npos && !result.empty() && result.back() != ' '
                && (result.back() == ','
                    || (name[next] != '*' && name[next] != '&' && name[next] != '>' && name[next] != ','
                        && name[next] != ')' && result.back() != '<' && result.back() != '('));
            if (isNeeded)
                result.push_back(' ');
            continue;
        }
        if (token.kind == ',' && at < name.size() && name[at] != ' ')
        {
            result.append(", ");
            continue;
        }
        if (token.kind == 'w')
        {
            text = withoutSuffix(text);
            // The names within arguments are written in full, so an inline namespace is met with all it is
            // in.
            auto const isStart = !result.ends_with("::");
            auto const row = std::ranges::find_if(inlineNamespaces, [&](std::string const& whole) {
                auto const rest = name.substr(token.begin);
                return isStart && rest.starts_with(whole) && rest.substr(whole.size()).starts_with("::");
            });
            if (row != inlineNamespaces.end())
            {
                // What it is in may be in an inline namespace itself.
                auto const outer = row->rfind("::");
                if (outer != std::string::npos)
                    result.append(plainName(std::format("{}::", row->substr(0, outer)), inlineNamespaces));
                at = token.begin + row->size() + 2;
                continue;
            }
        }
        result.append(text);
    }
    return result;
}

/// Writes one name, within bounds on its length and on the types it is made of.
class Names::Writer
{
  public:
    explicit Writer(Names& names,
                    DefaultArguments defaults,
                    InlineNamespaces inlineOnes = InlineNamespaces::LeftOut) noexcept:
        _names { &names }, _defaults { defaults }, _inlineOnes { inlineOnes }
    {
    }

    /// A type with a declarator behind it.
    [[nodiscard]] std::string type(std::optional<dwarf::Entry> const& entry, std::string const& declarator)
    {
        if (!entry.has_value())
            return joined("void", declarator);
        // Counts types that lead to themselves, and function types that name each other many times.
        if (_steps == 0 || declarator.size() > LongestName)
            return std::string { Omitted };
        --_steps;

        auto const tag = entry->tag();
        // rustc names nearly every pointer: `&i32`, `*const *const u8`. A name in C++, such as clang's
        // `__vtbl_ptr_type`, is one that the source does not have.
        if (tag == Tag::PointerType && !nameOf(*entry).empty() && isRust(entry->unit()))
            return joined(shownName(nameOf(*entry)), declarator);
        if (auto const row = std::ranges::find(Modifiers, tag, &ModifierRow::tag); row != Modifiers.end())
            return target(*entry, joined(row->text, declarator));
        switch (tag)
        {
            case Tag::ArrayType: return array(*entry, declarator, 0);
            case Tag::SubroutineType: return function(*entry, declarator, {});
            case Tag::PtrToMemberType: return memberPointer(*entry, declarator);
            default: return joined(qualified(*entry), declarator);
        }
    }

    /// An array type without its first dimensions.
    [[nodiscard]] std::string array(dwarf::Entry const& entry,
                                    std::string_view declarator,
                                    uint32_t dimension)
    {
        // The qualifiers of an array are those of its elements.
        auto const qualifiers = trimmed(takeQualifiers(declarator));
        auto text = declarator.empty() || declarator.front() == '[' ? std::string { declarator }
                                                                    : std::format("({})", declarator);
        auto child = entry.firstChild();
        auto index = uint32_t { 0 };
        while (child.has_value() && child->has_value() && text.size() < LongestName)
        {
            if ((*child)->tag() == Tag::SubrangeType && index++ >= dimension)
            {
                auto const count = elementCountOf(**child);
                text.append(count.has_value() ? std::format("[{}]", *count) : "[]");
            }
            child = (*child)->nextSibling();
        }
        return target(entry, joined(qualifiers, text));
    }

    /// A named thing with what it is in.
    [[nodiscard]] std::string qualified(dwarf::Entry const& entry)
    {
        auto const index = _names->indexOf(entry.unit());
        auto name = simple(entry, index.get());
        // What has no name is told by what it is, not by where.
        auto const isNamed = entry.attribute(At::Name).value_or(std::nullopt).has_value();
        auto scope = index != nullptr && isNamed ? index->scopeOf(entry) : std::nullopt;
        while (scope.has_value() && scope->tag() != Tag::Subprogram)
        {
            if (name.size() > LongestName)
                return std::format("{}::{}", Omitted, name);
            auto const isLeftOut = _inlineOnes == InlineNamespaces::LeftOut && scope->tag() == Tag::Namespace
                                   && !nameOf(*scope).empty() && hasFlag(*scope, At::ExportSymbols);
            if (!isLeftOut)
                name = std::format("{}::{}", simple(*scope, index.get()), name);
            scope = index->scopeOf(*scope);
        }
        return name;
    }

  private:
    /// What a type leads to.
    [[nodiscard]] std::string target(dwarf::Entry const& entry, std::string const& declarator)
    {
        auto const next = typeOf(entry);
        return next.has_value() ? type(*next, declarator) : joined("(unknown type)", declarator);
    }

    /// A function type.
    /// @param qualifiers What stands behind the parameters.
    [[nodiscard]] std::string function(dwarf::Entry const& entry,
                                       std::string_view declarator,
                                       std::string_view qualifiers)
    {
        auto parameters = std::string {};
        auto child = entry.firstChild();
        while (child.has_value() && child->has_value() && parameters.size() < LongestName && _steps > 0)
        {
            auto const tag = (*child)->tag();
            // `this` is no parameter that the source has.
            auto const isWritten = tag == Tag::FormalParameter && !hasFlag(**child, At::Artificial);
            if (isWritten || tag == Tag::UnspecifiedParameters)
                parameters += std::format(
                    "{}{}", parameters.empty() ? "" : ", ", isWritten ? target(**child, {}) : "...");
            child = (*child)->nextSibling();
        }
        auto const isPlain = declarator.empty();
        return target(
            entry,
            std::format(
                "{}{}{}({}){}", isPlain ? "" : "(", declarator, isPlain ? "" : ")", parameters, qualifiers));
    }

    /// A pointer to a member: `int Point::*`, `int (Point::*)() const`.
    [[nodiscard]] std::string memberPointer(dwarf::Entry const& entry, std::string const& declarator)
    {
        auto const attribute = entry.attribute(At::ContainingType);
        auto const container = attribute.has_value() && attribute->has_value()
                                   ? (*attribute)->asReference().transform([this](dwarf::Entry const& type) {
                                         return this->type(type, {});
                                     })
                                   : dwarf::Expected<std::string> { "(unknown type)" };
        auto const pointer = joined(std::format("{}::*", container.value_or("(unknown type)")), declarator);
        auto const next = typeOf(entry);
        if (!next.has_value() || !next->has_value() || (*next)->tag() != Tag::SubroutineType)
            return target(entry, pointer);
        return function(**next, pointer, methodQualifiers(**next));
    }

    /// What stands behind a member function: the first parameter, `this`, says whether it is const.
    [[nodiscard]] static std::string methodQualifiers(dwarf::Entry const& entry)
    {
        auto result = std::string {};
        auto const self = entry.firstChild();
        if (self.has_value() && self->has_value() && hasFlag(**self, At::Artificial))
            if (auto const pointer = typeOf(**self); pointer.has_value() && pointer->has_value())
            {
                auto object = typeOf(**pointer);
                auto isConst = false;
                auto isVolatile = false;
                // One of each at most, in any order.
                for ([[maybe_unused]] auto const step: std::views::iota(0, 2))
                {
                    if (!object.has_value() || !object->has_value())
                        break;
                    auto const tag = (*object)->tag();
                    if (tag != Tag::ConstType && tag != Tag::VolatileType)
                        break;
                    isConst = isConst || tag == Tag::ConstType;
                    isVolatile = isVolatile || tag == Tag::VolatileType;
                    object = typeOf(**object);
                }
                result += isConst ? " const" : "";
                result += isVolatile ? " volatile" : "";
            }
        result += hasFlag(entry, At::Reference) ? " &" : "";
        result += hasFlag(entry, At::RvalueReference) ? " &&" : "";
        return result;
    }

    /// The name of a thing alone, with its template arguments.
    [[nodiscard]] std::string simple(dwarf::Entry const& entry, UnitIndex const* index)
    {
        auto const name = nameOf(entry);
        if (name.empty())
        {
            // One that cannot be read, or is too long, is not none.
            auto const attribute = entry.attribute(At::Name);
            if (!attribute.has_value() || attribute->has_value())
                return std::string { Omitted };
            auto const row = std::ranges::find(Nameless, entry.tag(), &NamelessRow::tag);
            return std::string { row != Nameless.end() ? row->text : "(unknown type)" };
        }
        // What clang writes for the type of nullptr.
        if (entry.tag() == Tag::UnspecifiedType && name == "decltype(nullptr)")
            return "std::nullptr_t";
        auto const namespaces =
            index != nullptr ? index->inlineNamespaces() : std::span<std::string const> {};
        auto const canHaveArguments = isClass(entry.tag()) || entry.tag() == Tag::Subprogram;
        if (_defaults == DefaultArguments::Hidden && canHaveArguments && name.ends_with('>'))
            if (auto shorter = withoutDefaults(entry, name))
                return shownName(plainName(*shorter, namespaces));
        return shownName(plainName(name, namespaces));
    }

    /// A name without the template arguments that equal the default ones; nothing if it has none.
    [[nodiscard]] static std::optional<std::string> withoutDefaults(dwarf::Entry const& entry,
                                                                    std::string_view name);

    /// How many types one name may be made of.
    static constexpr auto Steps = uint32_t { 256 };

    Names* _names;
    DefaultArguments _defaults;
    InlineNamespaces _inlineOnes;
    uint32_t _steps = Steps;
};

std::optional<std::string> Names::Writer::withoutDefaults(dwarf::Entry const& entry, std::string_view name)
{
    // A class has few entries; one with more keeps its whole name.
    constexpr auto MostEntries = 16'384;
    auto defaults = std::size_t { 0 };
    auto child = entry.firstChild();
    for ([[maybe_unused]] auto const step: std::views::iota(0, MostEntries))
    {
        if (!child.has_value())
            return std::nullopt;
        if (!child->has_value())
            break;
        auto const tag = (*child)->tag();
        if (tag == Tag::TemplateTypeParameter || tag == Tag::TemplateValueParameter
            || tag == Tag::GNUTemplateTemplateParam)
            // Those at the end alone can be left out.
            defaults = hasFlag(**child, At::DefaultValue) ? defaults + 1 : 0;
        else if (tag == Tag::GNUTemplateParameterPack)
            defaults = 0;
        child = (*child)->nextSibling();
    }
    auto const isWhole = child.has_value() && !child->has_value();
    if (defaults == 0 || !isWhole)
        return std::nullopt;
    auto const split = splitTemplate(name);
    if (!split.has_value() || split->arguments.size() < defaults)
        return std::nullopt;
    auto result = std::format("{}<", split->base);
    for (auto const& argument: split->arguments | std::views::take(split->arguments.size() - defaults))
        result += std::format("{}{}", result.back() == '<' ? "" : ", ", argument);
    result.push_back('>');
    return result;
}

std::shared_ptr<UnitIndex const> Names::indexOf(dwarf::Unit const& unit)
{
    auto const key = static_cast<uint32_t>(unit.offset());
    if (auto const known = _indexes.find(key))
        return known->index;
    auto slot = std::make_shared<Slot>();
    if (auto index = UnitIndex::of(unit, _limits.unitBytes))
        if (index->keptBytes() <= _room)
            slot->index = std::make_shared<UnitIndex const>(*std::move(index));
    auto const result = slot->index;
    // That there is none is kept, too: finding it out again would read as much.
    _indexes.keep(key, std::move(slot), result != nullptr ? result->keptBytes() : sizeof(Slot), _room);
    makeRoom();
    return result;
}

std::string Names::typeName(std::optional<dwarf::Entry> const& type, DefaultArguments defaults)
{
    auto const isKept = type.has_value() && defaults == DefaultArguments::Hidden;
    auto const key = isKept ? static_cast<uint32_t>(type->offset()) : 0;
    if (isKept)
        if (auto const known = _names.find(key))
            return *known;
    auto name = Writer { *this, defaults }.type(type, {});
    if (isKept)
        _names.keep(key,
                    std::make_shared<std::string const>(name),
                    name.size(),
                    _room - _indexes.keptBytes() - _foundBytes);
    return name;
}

std::string Names::arrayName(dwarf::Entry const& array, uint32_t dimension)
{
    return Writer { *this, DefaultArguments::Hidden }.array(array, {}, dimension);
}

std::string Names::shortName(dwarf::Entry const& function)
{
    auto const own = nameOf(declarationOf(function));
    if (!own.empty())
        return shownName(own);
    auto const linkage = attributeOf(function, At::LinkageName);
    return linkage.has_value() ? shownName(linkage->asString(LongestName).value_or("")) : std::string {};
}

std::string Names::functionName(dwarf::Entry const& function,
                                DefaultArguments defaults,
                                InlineNamespaces inlineOnes)
{
    auto const declaration = declarationOf(function);
    return nameOf(declaration).empty() ? shortName(function)
                                       : Writer { *this, defaults, inlineOnes }.qualified(declaration);
}

std::string Names::variableName(dwarf::Entry const& variable)
{
    constexpr auto Anonymous = std::string_view { "(anonymous namespace)::" };
    auto const declaration = declarationOf(variable);
    if (nameOf(declaration).empty())
        return {};
    auto name = Writer { *this, DefaultArguments::Hidden }.qualified(declaration);
    return name.starts_with(Anonymous) ? name.substr(Anonymous.size()) : name;
}

namespace
{

    /// What a row of a map takes that keeps a look-up, with its links, but without its key and what it leads
    /// to.
    constexpr auto RowBytes = uint64_t { 128 };

    /// Whether a search that may have a meter must end.
    [[nodiscard]] bool isSpent(ReadMeter const* meter) noexcept
    {
        return meter != nullptr && meter->left() == 0;
    }

    /// Leaves out what is beyond the first @p most places. A resize() could also add some, which GCC 14 takes
    /// for a write behind the end.
    void cutTo(std::vector<uint32_t>& places, std::size_t most)
    {
        if (places.size() > most)
            places.erase(places.begin() + static_cast<std::ptrdiff_t>(most), places.end());
    }

} // namespace

std::vector<uint32_t> Names::foundBy(dwarf::Unit const& unit,
                                     std::string const& key,
                                     std::function<std::vector<uint32_t>(UnitIndex const&)> const& search,
                                     ReadMeter const* meter)
{
    auto const place = static_cast<uint32_t>(unit.offset());
    if (auto const known = _found.find(place); known != _found.end())
        if (auto const row = known->second.find(key); row != known->second.end())
            return row->second;
    auto const index = indexOf(unit);
    if (index == nullptr)
        return {};
    auto places = search(*index);
    if (isSpent(meter))
        return places;
    if (makeRoomFor(RowBytes + key.size() + (places.size() * sizeof(uint32_t))))
        _found[place].emplace(key, places);
    return places;
}

bool Names::makeRoomFor(uint64_t bytes)
{
    if (keptBytes() + bytes > _room)
        forgetFound();
    if (keptBytes() + bytes > _room)
        return false;
    _foundBytes += bytes;
    return true;
}

SourceLanguage Names::languageIn(dwarf::Unit const& unit)
{
    auto const root = unit.root();
    auto const language = root.has_value() ? numberOf(*root, At::Language) : std::nullopt;
    return languageOf(language.value_or(0));
}

std::expected<dwarf::Entry, Names::NoArgument> Names::argumentNamed(dwarf::Entry const& user,
                                                                    std::string_view name)
{
    auto const own = typeName(user, DefaultArguments::Shown);
    auto const parts = splitTemplate(own);
    auto const wanted = plainName(trimmed(name), {});
    if (!parts.has_value() || !std::ranges::contains(parts->arguments, wanted))
        return std::unexpected { NoArgument::OfThatName };
    auto parameters = std::vector<dwarf::Entry> {};
    auto left = MostEntriesOfArguments;
    auto isWhole = true;
    auto const add = [&](dwarf::Entry const& part) {
        if (std::ranges::contains(TemplateParameterTags, part.tag()))
            parameters.push_back(part);
    };
    auto const reading = forEachChild(user, left, [&](dwarf::Entry const& part) {
        // The arguments of a pack are children of its own.
        if (part.tag() == Tag::GNUTemplateParameterPack)
            isWhole = forEachChild(part, left, add) == Reading::Complete && isWhole;
        else
            add(part);
    });
    // Else nobody can tell which is which.
    if (reading == Reading::CutShort || !isWhole || parameters.size() != parts->arguments.size())
        return std::unexpected { NoArgument::ThatIsTold };
    auto result = std::expected<dwarf::Entry, NoArgument> { std::unexpect, NoArgument::ThatIsTold };
    for (auto const& [index, argument]: core::views::enumerate(parts->arguments))
    {
        auto const& parameter = parameters[static_cast<std::size_t>(index)];
        if (argument != wanted || parameter.tag() != Tag::TemplateTypeParameter)
            continue;
        auto const type = typeOf(parameter);
        if (!type.has_value() || !type->has_value()
            || (result.has_value() && result->offset() != (*type)->offset()))
            return std::unexpected { NoArgument::ThatIsTold };
        result = **type;
    }
    return result;
}

std::set<uint64_t> Names::functionsAround(dwarf::Entry const& type)
{
    auto result = std::set<uint64_t> {};
    auto const index = indexOf(type.unit());
    auto scope = index != nullptr ? index->scopeOf(type) : std::nullopt;
    while (scope.has_value())
    {
        // Compilers write a function more than once, and its types in one of them.
        if (scope->tag() == Tag::Subprogram)
            result.insert(declarationOf(*scope).offset());
        scope = index->scopeOf(*scope);
    }
    return result;
}

std::optional<dwarf::Entry> Names::typeNamed(dwarf::Unit const& unit,
                                             std::string_view name,
                                             std::optional<dwarf::Entry> const& user)
{
    if (!user.has_value())
        return lookForType(unit, name, user);
    if (auto const known = _usedTypes.find(user->offset()); known != _usedTypes.end())
        if (auto const row = known->second.find(name); row != known->second.end())
            return row->second;
    auto const type = lookForType(unit, name, user);
    // Without an index not all was looked at, and there may be room for one later.
    if (indexOf(unit) == nullptr)
        return type;
    // The user has a row, too.
    if (makeRoomFor((2 * RowBytes) + name.size() + sizeof(type)))
        _usedTypes[user->offset()].emplace(name, type);
    return type;
}

std::optional<dwarf::Entry> Names::lookForType(dwarf::Unit const& unit,
                                               std::string_view name,
                                               std::optional<dwarf::Entry> const& user)
{
    if (user.has_value())
        if (auto const argument = argumentNamed(*user, name);
            argument.has_value() || argument.error() == NoArgument::ThatIsTold)
            return argument.has_value() ? std::optional { *argument } : std::nullopt;
    auto const places = foundBy(
        unit, std::string { name }, [&](UnitIndex const& index) { return search(unit, index, name); });
    if (places.empty())
        return std::nullopt;
    auto const wanted = user.has_value() ? argumentTypesOf(*user, Beginning::Arguments) : ArgumentTypes {};
    if (!wanted.has_value())
        return std::nullopt;
    // One that is made of a type of the user's by name must be made of the very type.
    auto const fits = [&](ArgumentTypes const& types) {
        return std::ranges::all_of(types, [&](auto const& row) {
            auto const same = wanted->find(row.first);
            return same == wanted->end() || (same->second.size() == 1 && same->second == row.second);
        });
    };
    // Within a function a name may be that of anything: only what is of the same function means it.
    auto usersFunctions = std::optional<std::set<uint64_t>> {};
    auto const isInReach = [&](dwarf::Entry const& type) {
        auto const functions = functionsAround(type);
        if (functions.empty())
            return true;
        if (!usersFunctions.has_value())
        {
            usersFunctions = functionsAround(*user);
            for (auto const& [argument, same]: *wanted)
                for (auto const place: same)
                    if (auto const entry = unit.entryAt(place); entry.has_value())
                        usersFunctions->merge(functionsAround(*entry));
        }
        return std::ranges::includes(*usersFunctions, functions);
    };
    auto result = std::optional<dwarf::Entry> {};
    for (auto const place: places)
    {
        auto const type = unit.entryAt(place);
        if (!type.has_value())
            return std::nullopt; // uncovered(read-before)
        if (user.has_value())
        {
            auto const types = argumentTypesOf(*type, Beginning::ArgumentsAndMembers);
            if (!types.has_value())
                return std::nullopt;
            // One that the user is made with by its own name must be that very type, too, and the only one.
            auto const its =
                wanted->find(Writer { *this, DefaultArguments::Shown }.qualified(withoutTypedefs(*type)));
            if (!fits(*types)
                || (its != wanted->end()
                    && its->second != std::set<uint64_t> { withoutTypedefs(*type).offset() })
                || !isInReach(*type))
                continue;
        }
        if (result.has_value())
            return std::nullopt;
        result = *type;
    }
    return result;
}

NamedPlaces Names::valuesNamed(dwarf::Unit const& unit, std::string_view name, ReadMeter const* meter)
{
    // One pair more than is given tells that there are more.
    constexpr auto Enough = 2 * (MostOfAName + 1);
    if (indexOf(unit) == nullptr)
        return {};
    // No name of a type begins like this key.
    auto found = foundBy(
        unit,
        std::format("={}", name),
        [&](UnitIndex const& index) {
            auto result = std::vector<uint32_t> {};
            auto const isNamed = [name](dwarf::Entry const& entry) {
                return nameOf(declarationOf(entry)) == name;
            };
            for (auto const place: index.statics() | std::views::take_while([&](uint32_t /*place*/) {
                                       return result.size() < Enough && !isSpent(meter);
                                   }))
                if (unit.entryAt(place).transform(isNamed).value_or(false))
                    result.insert(result.end(), { place, 0 });
            for (auto const place: index.enumerations())
            {
                auto child = unit.entryAt(place).and_then(
                    [](dwarf::Entry const& enumeration) { return enumeration.firstChild(); });
                auto left = Types::MostMembers;
                while (child.has_value() && child->has_value() && left > 0 && result.size() < Enough
                       && !isSpent(meter))
                {
                    auto const& entry = **child;
                    if (entry.tag() == Tag::Enumerator && nameOf(entry) == name)
                        result.insert(result.end(), { static_cast<uint32_t>(entry.offset()), place });
                    child = entry.nextSibling();
                    --left;
                }
                // Of an enumeration that cannot be read, or not to its end, nobody knows whether it has the
                // name.
                if (!child.has_value() || left == 0)
                    result.resize(Enough);
                if (result.size() >= Enough || isSpent(meter))
                    break;
            }
            return result;
        },
        meter);
    auto const extent = found.size() < Enough && !isSpent(meter) ? SearchExtent::Whole : SearchExtent::Partly;
    cutTo(found, Enough - 2);
    return { .places = std::move(found), .extent = extent };
}

NamedPlaces Names::typesNamed(dwarf::Unit const& unit, std::string_view name, ReadMeter const* meter)
{
    if (indexOf(unit) == nullptr)
        return {};
    // No name of a value begins like this key.
    auto found = foundBy(
        unit,
        std::format("=:{}", name),
        [&](UnitIndex const& index) {
            auto result = std::vector<uint32_t> {};
            for (auto const types: { index.types(), index.declaredTypes() })
                for (auto const place: types)
                {
                    if (result.size() > MostOfAName || isSpent(meter))
                        break;
                    auto const type = unit.entryAt(place);
                    auto const own = type.has_value() ? nameOf(*type) : std::string_view {};
                    if (own.starts_with(name) && (own == name || withoutArguments(own) == name))
                        result.push_back(place);
                }
            return result;
        },
        meter);
    auto const extent =
        found.size() <= MostOfAName && !isSpent(meter) ? SearchExtent::Whole : SearchExtent::Partly;
    cutTo(found, MostOfAName);
    return { .places = std::move(found), .extent = extent };
}

std::vector<std::string> Names::instancesOf(dwarf::Unit const& unit, std::string_view templateName)
{
    // No name of a type ends like this key.
    auto const places = foundBy(unit, std::format("{}<", templateName), [&](UnitIndex const& index) {
        auto const last = lastPartOf(templateName);
        auto found = std::vector<uint32_t> {};
        for (auto const types: { index.types(), index.declaredTypes() })
            for (auto const place: types)
                if (auto const type = unit.entryAt(place); type.has_value())
                    if (auto const own = nameOf(*type);
                        own.starts_with(last) && own.substr(last.size()).starts_with('<'))
                        found.push_back(place);
        return found;
    });
    auto result = std::vector<std::string> {};
    for (auto const place: places)
        if (auto const type = unit.entryAt(place); type.has_value())
            result.push_back(typeName(*type, DefaultArguments::Shown));
    return result;
}

std::optional<Names::ArgumentTypes> Names::argumentTypesOf(dwarf::Entry const& type,
                                                           Beginning beginning,
                                                           ReadMeter const* meter)
{
    auto left = MostEntriesOfArguments;
    auto result = ArgumentTypes {};
    auto seen = std::set<uint64_t> {};
    auto open = std::vector { type };
    auto isWhole = true;
    auto const add = [&](dwarf::Entry const& holder) {
        auto const target = typeOf(holder);
        isWhole = isWhole && target.has_value();
        if (target.has_value() && target->has_value())
            open.push_back(**target);
    };
    while (!open.empty())
    {
        if (isSpent(meter))
            return std::nullopt;
        auto const entry = open.back();
        open.pop_back();
        if (!seen.insert(entry.offset()).second)
            continue;
        auto const tag = entry.tag();
        // Base types of one name are the same, however often they are written.
        if (tag == Tag::BaseType)
            continue;
        if (!std::ranges::contains(TypesWithArguments, tag))
        {
            // A pointer, a typedef, an array and the like: what it is made of counts.
            add(entry);
            if (auto const holder = entry.attribute(At::ContainingType);
                holder.has_value() && holder->has_value())
                if (auto const target = (*holder)->asReference())
                    open.push_back(*target);
            if (tag != Tag::SubroutineType)
                continue;
        }
        else if (entry.offset() != type.offset())
            result[Writer { *this, DefaultArguments::Shown }.qualified(entry)].insert(entry.offset());
        // A member without a name, such as the union around a node's value, is a part of the type itself.
        auto const hasMembers = beginning == Beginning::ArgumentsAndMembers
                                && (entry.offset() == type.offset() || nameOf(entry).empty());
        auto packs = std::vector<dwarf::Entry> {};
        auto const arguments = forEachChild(entry, left, [&](dwarf::Entry const& part) {
            if (std::ranges::contains(ArgumentTags, part.tag()) || (hasMembers && part.tag() == Tag::Member))
                add(part);
            // The arguments of a pack are children of its own.
            if (part.tag() == Tag::GNUTemplateParameterPack)
                packs.push_back(part);
        });
        auto const arePacksRead = std::ranges::all_of(packs, [&](dwarf::Entry const& pack) {
            return forEachChild(pack, left, add) == Reading::Complete;
        });
        if (arguments == Reading::CutShort || !arePacksRead || !isWhole)
            return std::nullopt;
    }
    return result;
}

std::optional<std::vector<uint64_t>> Names::typesInArguments(dwarf::Entry const& type, ReadMeter const& meter)
{
    return argumentTypesOf(type, Beginning::Arguments, &meter).transform([](ArgumentTypes const& types) {
        auto places = std::vector<uint64_t> {};
        for (auto const& [name, same]: types)
            places.insert(places.end(), same.begin(), same.end());
        return places;
    });
}

std::vector<uint32_t> Names::search(dwarf::Unit const& unit, UnitIndex const& index, std::string_view name)
{
    auto const wanted = plainName(trimmed(name), index.inlineNamespaces());
    // The last part of the name is written in the entry itself, and rules most types out cheaply.
    auto const split = splitTemplate(wanted);
    auto const last = lastPartOf(split.has_value() ? split->base : std::string_view { wanted });
    auto found = std::vector<uint32_t> {};
    auto meant = std::set<uint64_t> {};
    for (auto const place: index.types())
    {
        auto const type = unit.entryAt(place);
        if (!type.has_value())
            continue; // uncovered(read-before)
        auto const own = nameOf(*type);
        if (!own.starts_with(last) || (own.size() > last.size() && own[last.size()] != '<'))
            continue;
        auto const isWanted = [&](DefaultArguments defaults) {
            return Writer { *this, defaults }.qualified(*type) == wanted;
        };
        if (!isWanted(DefaultArguments::Hidden) && !isWanted(DefaultArguments::Shown))
            continue;
        // C gives a structure and a typedef of it one name; and any base type is as good as another.
        auto const actual = withoutTypedefs(*type);
        if (actual.tag() == Tag::BaseType)
        {
            found.push_back(place);
            break;
        }
        if (meant.insert(actual.offset()).second)
            found.push_back(place);
    }
    return found;
}

} // namespace isoline::symbols::detail
