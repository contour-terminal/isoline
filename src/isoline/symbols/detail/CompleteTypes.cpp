// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/CompleteTypes.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/detail/Variables.hpp>

namespace isoline::symbols::detail
{

namespace
{

    using dwarf::At;
    using dwarf::Tag;

    /// The names of what a type is in, the outermost first, and its own.
    using TypePath = std::vector<std::string_view>;

    /// More than any program has around a type.
    constexpr auto MostScopes = 64;

    /// Whether the name of a type tells all of it: clang can leave out the template arguments.
    /// @param meter What may be read to tell; once it is spent, the name tells not all.
    [[nodiscard]] bool isWholeName(std::string_view name, dwarf::Entry const& type, ReadMeter const& meter)
    {
        if (name.empty() || isOfNameless(name))
            return false;
        if (type.tag() == Tag::Namespace || name.contains('<'))
            return true;
        auto const parameters = templateParametersOf(type, &meter);
        return parameters.entries.empty() && parameters.nameless == 0
               && parameters.extent == SearchExtent::Whole;
    }

    /// The kind of a type; `struct` and `class` are the same to a program.
    [[nodiscard]] Tag kindOf(dwarf::Entry const& entry)
    {
        return entry.tag() == Tag::ClassType ? Tag::StructureType : entry.tag();
    }

    /// Whether the template arguments in the name of a type are made of base types and numbers alone, which
    /// are the same in all units: `Box<Vec<int>>`.
    [[nodiscard]] bool isOfBaseTypes(std::string_view name)
    {
        constexpr auto Words = std::to_array<std::string_view>(
            { "bool",  "char",     "char8_t",  "char16_t", "char32_t",       "const",  "decltype", "double",
              "false", "float",    "int",      "long",     "nullptr",        "short",  "signed",   "true",
              "void",  "unsigned", "volatile", "__int128", "std::nullptr_t", "wchar_t" });
        constexpr auto Letters =
            std::string_view { "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789:$" };
        // Strings and characters may have anything in them.
        if (name.find_first_of("\"'") != std::string_view::npos)
            return false;
        auto from = name.find_first_of(Letters);
        while (from != std::string_view::npos)
        {
            auto const end = std::min(name.find_first_not_of(Letters, from), name.size());
            auto const word = name.substr(from, end - from);
            auto const isNumber = word.front() >= '0' && word.front() <= '9';
            // The name of a template, which is in no function, or of what is in an instance.
            auto const isOfTemplate =
                name.substr(end).starts_with('<') || (from > 0 && name[from - 1] == '>');
            if (!isNumber && !isOfTemplate && !std::ranges::contains(Words, word))
                return false;
            from = name.find_first_of(Letters, end);
        }
        return true;
    }

    /// The template arguments that a type has, with those of its packs.
    /// @return Nothing if they cannot be read to their end.
    [[nodiscard]] std::optional<std::vector<dwarf::Entry>> argumentsOf(dwarf::Entry const& type,
                                                                       ReadMeter const& meter)
    {
        auto result = std::vector<dwarf::Entry> {};
        auto open = std::vector { type };
        auto isWhole = true;
        while (!open.empty())
        {
            auto child = open.back().firstChild();
            open.pop_back();
            while (child.has_value() && child->has_value())
            {
                if (meter.left() == 0 || result.size() == Types::MostMembers)
                    return std::nullopt;
                auto const& entry = **child;
                if (isTemplateParameter(entry.tag()))
                    result.push_back(entry);
                if (entry.tag() == Tag::GNUTemplateParameterPack)
                    open.push_back(entry);
                child = entry.nextSibling();
            }
            isWhole = isWhole && child.has_value();
        }
        return isWhole ? std::optional { std::move(result) } : std::nullopt;
    }

    /// Whether a template argument is the address of something, which may be of one file, or may be one.
    [[nodiscard]] bool isAddress(dwarf::Entry const& argument)
    {
        constexpr auto Addresses = std::to_array<Tag>(
            { Tag::PointerType, Tag::ReferenceType, Tag::RvalueReferenceType, Tag::PtrToMemberType });
        constexpr auto Wrappers = std::to_array<Tag>({ Tag::Typedef, Tag::ConstType, Tag::VolatileType });
        if (argument.tag() != Tag::TemplateValueParameter)
            return false;
        auto type = typeOf(argument);
        auto const isOneOf = [&type](std::span<Tag const> tags) {
            return type.has_value() && type->has_value() && std::ranges::contains(tags, (*type)->tag());
        };
        for ([[maybe_unused]] auto const step: std::views::iota(0, MostScopes))
            if (isOneOf(Wrappers))
                type = typeOf(**type);
        // One that cannot be told may be one.
        return isOneOf(Addresses) || isOneOf(Wrappers) || !type.has_value() || !type->has_value();
    }

    /// What a comparison of two types found.
    enum class Likeness : uint8_t
    {
        NotTold, ///< One of them cannot be read, or is too large.
        Differ,
        Alike,
    };

    /// What two types of one name are to each other by all that they are in.
    enum class Naming : uint8_t
    {
        NotTold, ///< It cannot be read, or is too much.
        Differ,  ///< One is in something else than the other.
        OfUnits, ///< They are called the same, but each may be one of its unit alone.
        Shared,  ///< Every unit that says their whole name means one type.
    };

    /// Compares what other units say of a type with what one says: what its values are made of, and where in
    /// them that is. What they lead to is compared by its whole name, for whoever goes there asks for what
    /// describes it; only what has no name that other units can mean is compared by what it is made of.
    class TypeComparison
    {
      public:
        /// Compares what two entries of one name, the first argument, are in.
        using CompareScopes =
            std::function<Naming(std::string_view, dwarf::Entry const&, dwarf::Entry const&)>;

        /// @param one The type that others are compared with.
        /// @param meter What may be read.
        /// @param scopes Compares what the types are in that have a name.
        TypeComparison(dwarf::Entry const& one, ReadMeter const& meter, CompareScopes scopes):
            _one { one }, _meter { &meter }, _scopes { std::move(scopes) }
        {
        }

        [[nodiscard]] Likeness with(dwarf::Entry const& other)
        {
            _open.clear();
            _met.clear();
            auto found = meet(_one, other, Reach::Part);
            while (found == Likeness::Alike && !_open.empty())
            {
                auto const pair = _open.back();
                _open.pop_back();
                found = compare(pair);
            }
            return found;
        }

      private:
        /// How the type that is compared comes to another one.
        enum class Reach : uint8_t
        {
            Behind, ///< Its values lead there, or only its name tells of it.
            Part,   ///< Its values are made of it.
        };

        struct Pair
        {
            dwarf::Entry one;
            dwarf::Entry other;
            Reach reach = Reach::Part;
        };

        [[nodiscard]] bool isSpent() const { return _share == 0 || _meter->left() == 0; }

        /// Has two types compared, unless they were met before: then they are alike if all else is, also
        /// where they lead to themselves.
        [[nodiscard]] Likeness meet(dwarf::Entry const& one, dwarf::Entry const& other, Reach reach)
        {
            if (one.offset() == other.offset() || !_met.emplace(one.offset(), other.offset(), reach).second)
                return Likeness::Alike;
            if (_met.size() > CompleteTypes::MostCompared)
                return Likeness::NotTold;
            _open.push_back({ .one = one, .other = other, .reach = reach });
            return Likeness::Alike;
        }

        /// Has the types compared that two entries name by one attribute.
        [[nodiscard]] Likeness meet(std::optional<dwarf::Entry> const& one,
                                    std::optional<dwarf::Entry> const& other,
                                    Reach reach)
        {
            if (!one.has_value() || !other.has_value())
                return one.has_value() == other.has_value() ? Likeness::Alike : Likeness::Differ;
            return meet(*one, *other, reach);
        }

        /// The attributes that must be the same.
        static constexpr auto Numbers = std::to_array<At>({ At::ByteSize,
                                                            At::BitSize,
                                                            At::BitOffset,
                                                            At::DataBitOffset,
                                                            At::DataMemberLocation,
                                                            At::Encoding,
                                                            At::Endianity,
                                                            At::Count,
                                                            At::LowerBound,
                                                            At::UpperBound,
                                                            At::ConstValue,
                                                            At::DiscrValue,
                                                            At::DiscrList,
                                                            At::Virtuality,
                                                            At::BitStride,
                                                            At::ByteStride,
                                                            At::AddressClass,
                                                            At::LLVMAddressSpace });

        /// What an entry says of a type. It is read in one pass: a program may have thousands of
        /// descriptions.
        struct Said
        {
            std::string_view name {};
            std::optional<dwarf::Entry> type {};
            std::optional<dwarf::Entry> container {}; ///< Whose members a pointer to members leads to.
            std::optional<dwarf::Entry>
                discriminant {};        ///< Of variants: the member that tells which one it is.
            bool isDeclaration = false; ///< Whether it says that the type is described elsewhere.
            bool hasParts = false;      ///< Whether what follows from its children was read.
            std::array<std::optional<dwarf::Attribute>, Numbers.size()> numbers {};
            std::vector<dwarf::Entry> parts {}; ///< What of its children is a part of its values, or says how
                                                ///< to read them.
            /// The constants that a structure has beside its values: static members and the enumerators of
            /// enumerations in it. A unit may leave out those that it does not use.
            std::map<std::string_view, dwarf::Attribute> constants {};
        };

        /// @return It without the parts; nothing if it cannot be read, or if another entry says some of it.
        [[nodiscard]] static std::optional<Said> readAttributes(dwarf::Entry const& entry)
        {
            auto result = Said {};
            auto cursor = entry.attributes();
            auto attribute = cursor.next();
            while (attribute.has_value() && attribute->has_value())
            {
                auto const& each = **attribute;
                switch (each.name())
                {
                    case At::Name:
                        result.name = each.asString(LongestName).value_or(std::string_view {});
                        break;
                    case At::Type:
                    case At::ContainingType: {
                        auto const type = each.asReference();
                        if (!type.has_value())
                            return std::nullopt;
                        (each.name() == At::Type ? result.type : result.container) = *type;
                        break;
                    }
                    case At::Discr: {
                        auto const member = each.asReference();
                        if (!member.has_value())
                            return std::nullopt;
                        result.discriminant = *member;
                        break;
                    }
                    case At::Declaration:
                        result.isDeclaration = each.asFlag() == dwarf::FlagState::Set;
                        break;
                    case At::Specification:
                    case At::AbstractOrigin: return std::nullopt;
                    default:
                        if (auto const at = std::ranges::find(Numbers, each.name()); at != Numbers.end())
                            result.numbers.at(static_cast<std::size_t>(at - Numbers.begin())) = each;
                        break;
                }
                attribute = cursor.next();
            }
            return attribute.has_value() ? std::optional { std::move(result) } : std::nullopt;
        }

        /// Reads an entry of the first type without its parts, and keeps it for the next comparison.
        [[nodiscard]] std::shared_ptr<Said> readFirst(dwarf::Entry const& entry)
        {
            if (auto const known = _first.find(entry.offset()); known != _first.end())
                return known->second;
            auto said = readAttributes(entry);
            if (!said.has_value())
                return nullptr;
            // Some megabytes at most, beside the parts of one type.
            constexpr auto MostKept = std::size_t { 4096 };
            if (_kept > MostKept)
            {
                _first.clear();
                _kept = 0;
            }
            ++_kept;
            return _first.emplace(entry.offset(), std::make_shared<Said>(*std::move(said))).first->second;
        }

        /// Reads the parts of what readFirst() gave, unless they are there.
        [[nodiscard]] bool readPartsOfFirst(dwarf::Entry const& entry, Said& said)
        {
            if (said.hasParts)
                return true;
            said.hasParts = readParts(entry, said);
            _kept += said.parts.size() + said.constants.size();
            return said.hasParts;
        }

        /// Whether both are of one value, or neither is there.
        [[nodiscard]] static bool isSame(std::optional<dwarf::Attribute> const& left,
                                         std::optional<dwarf::Attribute> const& right)
        {
            if (!left.has_value() || !right.has_value())
                return left.has_value() == right.has_value();
            if (auto const number = left->asUnsigned(); number.has_value())
                return right->asUnsigned().value_or(~*number) == *number;
            if (auto const number = left->asSigned(); number.has_value())
                return right->asSigned().value_or(~*number) == *number;
            // Where a virtual base is, or a constant of many bytes.
            auto const bytesOf = [](dwarf::Attribute const& attribute) {
                return attribute.asExpression().or_else(
                    [&](dwarf::Error const& /*error*/) { return attribute.asBytes(); });
            };
            auto const from = bytesOf(*left);
            auto const to = bytesOf(*right);
            return from.has_value() && to.has_value() && std::ranges::equal(*from, *to);
        }

        /// Reads what an entry's children say of it.
        /// @return Whether they were read to their end.
        [[nodiscard]] bool readParts(dwarf::Entry const& type, Said& to)
        {
            constexpr auto Parts = std::to_array<Tag>({ Tag::Member,
                                                        Tag::Inheritance,
                                                        Tag::SubrangeType,
                                                        Tag::Enumerator,
                                                        Tag::VariantPart,
                                                        Tag::Variant,
                                                        Tag::FormalParameter,
                                                        Tag::UnspecifiedParameters });
            auto child = type.firstChild();
            while (child.has_value() && child->has_value())
            {
                if (isSpent() || to.parts.size() == Types::MostMembers)
                    return false;
                --_share;
                auto const& entry = **child;
                auto const tag = entry.tag();
                auto const isStatic =
                    tag == Tag::Variable
                    || (tag == Tag::Member
                        && (hasFlag(entry, At::Declaration) || hasFlag(entry, At::External)));
                if (isStatic)
                    addConstant(entry, to);
                // The arguments of an instance count where its name lacks them.
                else if (std::ranges::contains(Parts, tag)
                         || (isTemplateParameter(tag) && !to.name.contains('<')))
                    to.parts.push_back(entry);
                else if (tag == Tag::EnumerationType && !hasFlag(entry, At::EnumClass)
                         && !readEnumerators(entry, to))
                    return false;
                child = entry.nextSibling();
            }
            return child.has_value();
        }

        /// Reads the enumerators of an enumeration in a structure.
        /// @return Whether they were read to their end.
        [[nodiscard]] bool readEnumerators(dwarf::Entry const& enumeration, Said& to)
        {
            auto child = enumeration.firstChild();
            while (child.has_value() && child->has_value())
            {
                if (isSpent() || to.constants.size() == Types::MostMembers)
                    return false;
                --_share;
                addConstant(**child, to);
                child = (*child)->nextSibling();
            }
            return child.has_value();
        }

        /// Adds a static member or an enumerator, if it says its value.
        static void addConstant(dwarf::Entry const& entry, Said& to)
        {
            auto const value = entry.attribute(At::ConstValue);
            if (value.has_value() && value->has_value())
                to.constants.emplace(nameOf(entry), **value);
        }

        /// Whether no constant that both have is another one.
        [[nodiscard]] static bool areAlike(Said const& one, Said const& other)
        {
            return std::ranges::all_of(one.constants, [&other](auto const& row) {
                auto const its = other.constants.find(row.first);
                return its == other.constants.end() || isSame(row.second, its->second);
            });
        }

        /// How the type that an entry of a tag names is reached, itself being reached as @p own says.
        [[nodiscard]] static Reach reachThrough(Tag tag, Reach own) noexcept
        {
            constexpr auto Leading = std::to_array<Tag>({ Tag::PointerType,
                                                          Tag::ReferenceType,
                                                          Tag::RvalueReferenceType,
                                                          Tag::PtrToMemberType,
                                                          Tag::SubroutineType,
                                                          Tag::FormalParameter });
            return std::ranges::contains(Leading, tag) || isTemplateParameter(tag) ? Reach::Behind : own;
        }

        [[nodiscard]] Likeness compare(Pair const& pair)
        {
            constexpr auto WithMembers = std::to_array<Tag>({ Tag::StructureType,
                                                              Tag::ClassType,
                                                              Tag::UnionType,
                                                              Tag::InterfaceType,
                                                              Tag::EnumerationType });
            auto const& [one, other, reach] = pair;
            if (isSpent())
                return Likeness::NotTold;
            --_share;
            if (kindOf(one) != kindOf(other))
                return Likeness::Differ;
            auto const from = readFirst(one);
            auto to = from != nullptr ? readAttributes(other) : std::nullopt;
            if (!to.has_value())
                return Likeness::NotTold;
            if (from->name != to->name)
                return Likeness::Differ;
            auto const tag = one.tag();
            auto const hasMembers = std::ranges::contains(WithMembers, tag);
            auto naming = Naming::OfUnits;
            if (!from->name.empty() && (hasMembers || tag == Tag::Typedef || tag == Tag::TemplateAlias))
                naming = _scopes(from->name, one, other);
            if (naming == Naming::NotTold)
                return Likeness::NotTold;
            if (naming == Naming::Differ)
                return Likeness::Differ;
            // Types::look() asks for what describes it when somebody goes there.
            if (hasMembers && naming == Naming::Shared && reach == Reach::Behind)
                return Likeness::Alike;
            // The same question is asked for a part that is only declared. Without a name to ask for, the one
            // that is described may be another type.
            if (from->isDeclaration || to->isDeclaration)
                return from->isDeclaration == to->isDeclaration || naming == Naming::Shared
                           ? Likeness::Alike
                           : Likeness::NotTold;
            if (!readPartsOfFirst(one, *from) || !readParts(other, *to))
                return Likeness::NotTold;
            if (!std::ranges::equal(from->numbers, to->numbers, isSame)
                || from->parts.size() != to->parts.size() || !areAlike(*from, *to))
                return Likeness::Differ;
            for (auto const& [left, right]: std::views::zip(from->parts, to->parts))
                _open.push_back({ .one = left, .other = right, .reach = reach });
            for (auto const found: { meet(from->discriminant, to->discriminant, reach),
                                     meet(from->container, to->container, Reach::Behind) })
                if (found != Likeness::Alike)
                    return found;
            return meet(from->type, to->type, reachThrough(tag, reach));
        }

        dwarf::Entry _one;
        ReadMeter const* _meter; ///< Never null.
        CompareScopes _scopes;
        uint32_t _share = Types::MostEntries; ///< How many entries may still be looked at.
        std::vector<Pair> _open {};
        /// The types that were met, by their places, and how they were reached.
        std::set<std::tuple<uint64_t, uint64_t, Reach>> _met {};
        std::map<uint64_t, std::shared_ptr<Said>> _first {}; ///< By the place of the entry.
        std::size_t _kept = 0; ///< How many entries _first has, with the parts and constants.
    };

} // namespace

/// One search for what describes a type.
class CompleteTypes::Search
{
  public:
    Search(CompleteTypes& types, ReadMeter& meter, IndexedUnits& indexed) noexcept:
        _types { &types }, _meter { &meter }, _indexed { &indexed }
    {
    }

    /// @param type A type that is only declared, or one that another unit than the asking one describes.
    [[nodiscard]] Known find(dwarf::Entry const& type);

    /// As CompleteTypes::doubtOfOneType().
    [[nodiscard]] std::optional<WhyIncomplete> doubtOfOneType(dwarf::Entry const& described,
                                                              dwarf::Entry const& other,
                                                              dwarf::Unit const& user);

  private:
    template <typename T>
    using OrWhyNot = std::expected<T, WhyIncomplete>;

    /// The scopes of a type, itself the first.
    /// @return Them; NotDescribed if the type is one of its unit alone, such as one in a function, or if its
    ///         name does not tell all; NotAllRead if that is not known.
    [[nodiscard]] OrWhyNot<std::vector<dwarf::Entry>> sharedScopesOf(dwarf::Entry const& type);

    /// The names of those scopes.
    [[nodiscard]] OrWhyNot<TypePath> sharedPathOf(dwarf::Entry const& type);

    /// The names of what a type is in, whoever can mean it, itself the first.
    /// @return Them; nothing if they are not known.
    [[nodiscard]] std::optional<TypePath> writtenPathOf(dwarf::Entry const& type);

    /// Compares what two types of one name are in.
    [[nodiscard]] Naming compareScopes(std::string_view name,
                                       dwarf::Entry const& one,
                                       dwarf::Entry const& other);

    /// The path of a type that a template argument has, or why another unit may mean another type by it.
    [[nodiscard]] OrWhyNot<TypePath> pathOfArgument(dwarf::Entry const& argument);

    /// Whether a unit knows a type by its path, and none of one function that has its name.
    [[nodiscard]] OrWhyNot<bool> isKnownIn(dwarf::Unit const& unit, TypePath const& path);

    /// Why the template arguments of a type, and of what it is in, may be other types in another unit; so of
    /// the types that are arguments.
    /// @return Nothing if they are the same.
    [[nodiscard]] std::optional<WhyIncomplete> doubtOfArguments(dwarf::Entry const& type,
                                                                dwarf::Unit const& user);

    CompleteTypes* _types;  ///< Never null.
    ReadMeter* _meter;      ///< Never null.
    IndexedUnits* _indexed; ///< Never null.
};

CompleteTypes::Search::OrWhyNot<std::vector<dwarf::Entry>> CompleteTypes::Search::sharedScopesOf(
    dwarf::Entry const& type)
{
    auto const index = _indexed->indexOf(*_types->_names, type.unit(), *_meter);
    if (index == nullptr)
        return std::unexpected { WhyIncomplete::NotAllRead };
    auto result = std::vector<dwarf::Entry> {};
    auto current = std::optional { type };
    for ([[maybe_unused]] auto const step: std::views::iota(0, MostScopes))
    {
        if (!current.has_value())
            return result;
        auto const declared = declarationOf(*current);
        if (_meter->left() == 0 || declared.tag() == Tag::Subprogram
            || !isWholeName(nameOf(declared), *current, *_meter))
            return std::unexpected { WhyIncomplete::NotDescribed };
        result.push_back(*current);
        current = index->scopeOf(declared);
    }
    return std::unexpected { WhyIncomplete::NotAllRead };
}

CompleteTypes::Search::OrWhyNot<TypePath> CompleteTypes::Search::sharedPathOf(dwarf::Entry const& type)
{
    return sharedScopesOf(type).transform([](std::vector<dwarf::Entry> const& scopes) {
        auto path = TypePath {};
        for (auto const& scope: scopes | std::views::reverse)
            path.push_back(nameOf(declarationOf(scope)));
        return path;
    });
}

std::optional<TypePath> CompleteTypes::Search::writtenPathOf(dwarf::Entry const& type)
{
    auto const index = _indexed->indexOf(*_types->_names, type.unit(), *_meter);
    auto path = TypePath {};
    auto current = std::optional { type };
    while (index != nullptr && current.has_value() && path.size() < MostScopes && _meter->left() > 0)
    {
        auto const declared = declarationOf(*current);
        path.push_back(nameOf(declared));
        current = index->scopeOf(declared);
    }
    return index == nullptr || current.has_value() ? std::nullopt : std::optional { std::move(path) };
}

Naming CompleteTypes::Search::compareScopes(std::string_view name,
                                            dwarf::Entry const& one,
                                            dwarf::Entry const& other)
{
    // The index over all units tells most, and costs nothing: that of a unit may be the seventeenth. It has
    // only types that other units can mean.
    auto const& ask = _types->_scopeOfType;
    auto const from = ask != nullptr ? ask(name, one.offset()) : std::nullopt;
    auto const to = from.has_value() ? ask(name, other.offset()) : std::nullopt;
    if (to.has_value())
        return from == to ? Naming::Shared : Naming::Differ;
    auto const left = sharedPathOf(one);
    auto const right = sharedPathOf(other);
    if (left.has_value() && right.has_value())
        return *left == *right ? Naming::Shared : Naming::Differ;
    if (left.error_or(WhyIncomplete::NotDescribed) != WhyIncomplete::NotDescribed
        || right.error_or(WhyIncomplete::NotDescribed) != WhyIncomplete::NotDescribed)
        return Naming::NotTold;
    if (left.has_value() != right.has_value())
        return Naming::Differ;
    auto const first = writtenPathOf(one);
    auto const second = first.has_value() ? writtenPathOf(other) : std::nullopt;
    if (!second.has_value())
        return Naming::NotTold;
    return first == second ? Naming::OfUnits : Naming::Differ;
}

CompleteTypes::CompleteTypes(dwarf::DebugInfo const& info,
                             Names& names,
                             AskForTypes allTypes,
                             AskForScope scopeOfType):
    _info { &info },
    _names { &names },
    _allTypes { std::move(allTypes) },
    _scopeOfType { std::move(scopeOfType) }
{
}

CompleteTypes::Answer CompleteTypes::of(dwarf::Entry const& type, ReadMeter& meter, IndexedUnits& indexed)
{
    auto const key = static_cast<uint32_t>(type.offset());
    auto const known = _known.find(key);
    auto found = Known {};
    if (known != _known.end())
        found = known->second;
    else
    {
        auto const hasWholeShare = meter.left() >= BytesOfOne;
        auto const counted = indexed.counted();
        auto own = ReadMeter { meter, BytesOfOne };
        if (own.left() > 0)
            found = Search { *this, own, indexed }.find(type);
        if (own.left() == 0)
        {
            // Whatever it found, more may be against it. The next question may read on, unless this one could
            // not have read more: then the type would take its share from the others each time. An index that
            // was made is no part of the type.
            if (!hasWholeShare || indexed.counted() != counted)
                return { .why = WhyIncomplete::TooMuch };
            found = { .why = WhyIncomplete::TooLarge };
        }
        if (_known.size() == MostKnown)
            _known.clear();
        if ((_known.size() + 1) * BytesOfARow <= _room)
            _known.emplace(key, found);
    }
    auto result = Answer { .why = found.why };
    if (found.place.has_value())
        if (auto const entry = _info->entryAt(*found.place); entry.has_value())
            result.entry = *entry;
    return result;
}

std::optional<WhyIncomplete> CompleteTypes::doubtOfOneType(dwarf::Entry const& described,
                                                           dwarf::Entry const& other,
                                                           dwarf::Unit const& user,
                                                           ReadMeter& meter,
                                                           IndexedUnits& indexed)
{
    return Search { *this, meter, indexed }.doubtOfOneType(described, other, user);
}

CompleteTypes::Known CompleteTypes::Search::find(dwarf::Entry const& type)
{
    if (_types->_allTypes == nullptr)
        return {};
    auto const isDescribed = !hasFlag(type, At::Declaration);
    auto const path = sharedPathOf(type);
    if (!path.has_value())
    {
        // No other unit can mean it. Whatever led here from another unit was compared with all that is behind
        // such a type.
        if (isDescribed && path.error() == WhyIncomplete::NotDescribed)
            return { .place = static_cast<uint32_t>(type.offset()) };
        return { .why = path.error() };
    }
    auto const places = _meter->uncounted([&] { return _types->_allTypes(*path); });
    if (places.extent == SearchExtent::Partly)
        return { .why = WhyIncomplete::NotAllRead };
    // An enumeration may be declared with one.
    auto const size = numberOf(type, At::ByteSize);
    auto chosen = std::optional<dwarf::Entry> {};
    auto comparison = std::optional<TypeComparison> {};
    for (auto const place: places.places)
    {
        if (_meter->left() == 0)
            return { .why = WhyIncomplete::TooMuch };
        auto const entry = _types->_info->entryAt(place);
        if (!entry.has_value())
            return { .why = WhyIncomplete::NotAllRead };
        if (nameOf(*entry) != path->back())
            continue;
        // In C the tags of a file are its own, so another one may have an enumeration of the name.
        if (kindOf(*entry) != kindOf(type) || (size.has_value() && numberOf(*entry, At::ByteSize) != size))
            return { .why = WhyIncomplete::NotAlike };
        if (!comparison.has_value())
        {
            // Two names may have one number in the index. Of the others the comparison tells.
            auto const its = sharedPathOf(*entry);
            if (!its.has_value())
                return { .why = its.error() };
            if (its != path)
                continue;
            chosen = *entry;
            auto const scopes = TypeComparison::CompareScopes {
                [this](std::string_view name, dwarf::Entry const& one, dwarf::Entry const& other) {
                    return compareScopes(name, one, other);
                }
            };
            comparison.emplace(*entry, *_meter, scopes);
            continue;
        }
        switch (comparison->with(*entry))
        {
            case Likeness::Alike: break;
            case Likeness::Differ: return { .why = WhyIncomplete::NotAlike };
            case Likeness::NotTold: return { .why = WhyIncomplete::NotAllRead };
        }
    }
    if (!chosen.has_value())
        return {};
    // One that is described has its arguments in its own unit, and needs no look at their names.
    if (auto const doubt = doubtOfArguments(isDescribed ? type : *chosen, type.unit()))
        return { .why = *doubt };
    return { .place = static_cast<uint32_t>((isDescribed ? type : *chosen).offset()) };
}

std::optional<WhyIncomplete> CompleteTypes::Search::doubtOfOneType(dwarf::Entry const& described,
                                                                   dwarf::Entry const& other,
                                                                   dwarf::Unit const& user)
{
    auto const scopes = sharedScopesOf(other);
    auto const doubt = scopes.has_value() ? doubtOfArguments(described, user) : scopes.error();
    // The names around both are the same, so what they lack is what tells the instances of a template apart.
    return doubt == WhyIncomplete::NotDescribed ? WhyIncomplete::OfOneFile : doubt;
}

CompleteTypes::Search::OrWhyNot<TypePath> CompleteTypes::Search::pathOfArgument(dwarf::Entry const& argument)
{
    // A type in a function is an argument by its bare name, as one outside of functions is.
    return sharedPathOf(argument).transform_error([](WhyIncomplete why) {
        return why == WhyIncomplete::NotDescribed ? WhyIncomplete::OfOneFile : why;
    });
}

CompleteTypes::Search::OrWhyNot<bool> CompleteTypes::Search::isKnownIn(dwarf::Unit const& unit,
                                                                       TypePath const& path)
{
    auto const named = _types->_names->typesNamed(unit, path.back(), _meter);
    if (named.extent == SearchExtent::Partly)
        return std::unexpected { WhyIncomplete::NotAllRead };
    auto isKnown = false;
    for (auto const place: named.places)
    {
        auto const entry = _types->_info->entryAt(place);
        auto const its = entry.has_value() ? pathOfArgument(*entry)
                                           : OrWhyNot<TypePath> { std::unexpect, WhyIncomplete::NotAllRead };
        if (!its.has_value())
            return std::unexpected { its.error() };
        isKnown = isKnown || *its == path;
    }
    return isKnown;
}

std::optional<WhyIncomplete> CompleteTypes::Search::doubtOfArguments(dwarf::Entry const& type,
                                                                     dwarf::Unit const& user)
{
    auto scopes = sharedScopesOf(type);
    if (!scopes.has_value())
        return scopes.error();
    auto open = *std::move(scopes);
    auto seen = std::set<uint64_t> {};
    while (!open.empty())
    {
        auto const scope = open.back();
        open.pop_back();
        auto const name = nameOf(declarationOf(scope));
        if (!seen.insert(scope.offset()).second || scope.tag() == Tag::Namespace || !name.contains('<'))
            continue;
        auto const arguments = argumentsOf(scope, *_meter);
        auto const places = _types->_names->typesInArguments(scope, *_meter);
        if (!arguments.has_value() || !places.has_value())
            return WhyIncomplete::NotAllRead;
        // Clang gives an instance that is only declared no arguments: its name is all that there is.
        if (std::ranges::any_of(*arguments, isAddress) || (arguments->empty() && !isOfBaseTypes(name)))
            return WhyIncomplete::OfOneFile;
        for (auto const place: *places)
        {
            // It may be of another unit, as in programs that were optimised as a whole.
            auto const argument = _types->_info->entryAt(place);
            auto const path = argument.has_value()
                                  ? pathOfArgument(*argument)
                                  : OrWhyNot<TypePath> { std::unexpect, WhyIncomplete::NotAllRead };
            if (!path.has_value())
                return path.error();
            // The unit need not describe the arguments either: if it does not have the type, it may mean one
            // of a function of its own.
            // Where the entry of the argument is does not tell which type the unit means by its name, only
            // that the unit itself says what the instance is made of.
            auto const isOfUser = &scope.unit() == &user;
            auto const isKnown = isOfUser ? OrWhyNot<bool> { true } : isKnownIn(user, *path);
            if (!isKnown.has_value())
                return isKnown.error();
            if (!*isKnown)
                return WhyIncomplete::OfOneFile;
            // What the argument is in may be an instance, too.
            if (auto const around = sharedScopesOf(*argument); around.has_value())
                open.insert(open.end(), around->begin(), around->end());
        }
    }
    return std::nullopt;
}

} // namespace isoline::symbols::detail
