// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/CompleteTypes.hpp>

#include <algorithm>
#include <array>
#include <ranges>
#include <utility>
#include <vector>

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

    /// What compilers write into the name of a type that is made of one without a name.
    constexpr auto NamesOfNameless = std::to_array<std::string_view>(
        { "(anonymous", "{anonymous", "(unnamed", "<unnamed", "'unnamed", "(lambda", "<lambda", "'lambda" });

    /// Whether the name of a type tells all of it: clang can leave out the template arguments.
    [[nodiscard]] bool isWholeName(std::string_view name, dwarf::Entry const& type)
    {
        if (name.empty() || std::ranges::any_of(NamesOfNameless, [name](std::string_view part) {
                return name.contains(part);
            }))
            return false;
        if (type.tag() == Tag::Namespace || name.contains('<'))
            return true;
        auto const parameters = templateParametersOf(type);
        return parameters.entries.empty() && parameters.extent == SearchExtent::Whole;
    }

    /// The scopes of a type, itself the first.
    /// @return Them; nothing if the type is one of its unit alone, such as one in a function, or if that is
    ///         not known.
    [[nodiscard]] std::optional<std::vector<dwarf::Entry>> sharedScopesOf(Names& names,
                                                                          dwarf::Entry const& type)
    {
        auto const index = names.indexOf(type.unit());
        if (index == nullptr)
            return std::nullopt;
        auto result = std::vector<dwarf::Entry> {};
        auto current = std::optional { type };
        for ([[maybe_unused]] auto const step: std::views::iota(0, MostScopes))
        {
            if (!current.has_value())
                return result;
            auto const declared = declarationOf(*current);
            if (declared.tag() == Tag::Subprogram || !isWholeName(nameOf(declared), *current))
                return std::nullopt;
            result.push_back(*current);
            current = index->scopeOf(declared);
        }
        return std::nullopt;
    }

    [[nodiscard]] std::optional<TypePath> sharedPathOf(Names& names, dwarf::Entry const& type)
    {
        return sharedScopesOf(names, type).transform([](std::vector<dwarf::Entry> const& scopes) {
            auto path = TypePath {};
            for (auto const& scope: scopes | std::views::reverse)
                path.push_back(nameOf(declarationOf(scope)));
            return path;
        });
    }

    /// What a comparison of two types found.
    enum class Likeness : uint8_t
    {
        NotTold, ///< One of them cannot be read, or is too large.
        Differ,
        Alike,
    };

    /// Compares what two units say of a type: what its values are made of, and where in them that is.
    class TypeComparison
    {
      public:
        /// @param share How many entries may be looked at, which become fewer.
        explicit TypeComparison(uint32_t& share) noexcept: _share { &share } {}

        [[nodiscard]] Likeness of(dwarf::Entry const& one, dwarf::Entry const& other)
        {
            _open.push_back({ .one = one, .other = other });
            while (!_open.empty())
            {
                auto const pair = _open.back();
                _open.pop_back();
                if (auto const found = compare(pair); found != Likeness::Alike)
                    return found;
            }
            return Likeness::Alike;
        }

      private:
        /// How much of two types must be alike.
        enum class Depth : uint8_t
        {
            Name, ///< Behind a pointer: only what it is called.
            Whole,
        };

        struct Pair
        {
            dwarf::Entry one;
            dwarf::Entry other;
            Depth depth = Depth::Whole;
        };

        /// `struct` and `class` are the same to a program.
        [[nodiscard]] static Tag kindOf(dwarf::Entry const& entry)
        {
            return entry.tag() == Tag::ClassType ? Tag::StructureType : entry.tag();
        }

        /// Whether both have an attribute of one value, or neither has it.
        [[nodiscard]] static bool isSame(dwarf::Entry const& one, dwarf::Entry const& other, At name)
        {
            auto const left = attributeOf(one, name);
            auto const right = attributeOf(other, name);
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

        /// What of an entry's children is a part of its values, or says how to read them.
        [[nodiscard]] std::optional<std::vector<dwarf::Entry>> partsOf(dwarf::Entry const& type)
        {
            constexpr auto Parts = std::to_array<Tag>({ Tag::Member,
                                                        Tag::Inheritance,
                                                        Tag::SubrangeType,
                                                        Tag::Enumerator,
                                                        Tag::VariantPart,
                                                        Tag::Variant });
            auto result = std::vector<dwarf::Entry> {};
            auto child = type.firstChild();
            while (child.has_value() && child->has_value())
            {
                if (*_share == 0 || result.size() == Types::MostMembers)
                    return std::nullopt;
                --*_share;
                auto const& entry = **child;
                auto const isStatic = entry.tag() == Tag::Member
                                      && (hasFlag(entry, At::Declaration) || hasFlag(entry, At::External));
                if (std::ranges::contains(Parts, entry.tag()) && !isStatic)
                    result.push_back(entry);
                child = entry.nextSibling();
            }
            return child.has_value() ? std::optional { std::move(result) } : std::nullopt;
        }

        [[nodiscard]] Likeness compare(Pair const& pair)
        {
            constexpr auto Numbers = std::to_array<At>({ At::ByteSize,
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
                                                         At::Virtuality });
            constexpr auto Pointers = std::to_array<Tag>(
                { Tag::PointerType, Tag::ReferenceType, Tag::RvalueReferenceType, Tag::PtrToMemberType });
            auto const& [one, other, depth] = pair;
            if (*_share == 0)
                return Likeness::NotTold;
            --*_share;
            if (one.offset() == other.offset())
                return Likeness::Alike;
            if (kindOf(one) != kindOf(other) || nameOf(one) != nameOf(other))
                return Likeness::Differ;
            // One that only one unit describes has its name alone to compare.
            auto const isNamed = !nameOf(one).empty();
            if ((depth == Depth::Name && isNamed) || hasFlag(one, At::Declaration)
                || hasFlag(other, At::Declaration) || one.tag() == Tag::SubroutineType)
                return Likeness::Alike;
            if (!std::ranges::all_of(Numbers, [&](At name) { return isSame(one, other, name); }))
                return Likeness::Differ;
            auto const from = typeOf(one);
            auto const to = typeOf(other);
            if (!from.has_value() || !to.has_value())
                return Likeness::NotTold;
            if (from->has_value() != to->has_value())
                return Likeness::Differ;
            if (from->has_value())
                _open.push_back(
                    { .one = **from,
                      .other = **to,
                      .depth = std::ranges::contains(Pointers, one.tag()) ? Depth::Name : depth });
            auto const parts = partsOf(one);
            auto const others = partsOf(other);
            if (!parts.has_value() || !others.has_value())
                return Likeness::NotTold;
            if (parts->size() != others->size())
                return Likeness::Differ;
            for (auto const& [left, right]: std::views::zip(*parts, *others))
                _open.push_back({ .one = left, .other = right, .depth = depth });
            return Likeness::Alike;
        }

        uint32_t* _share; ///< Never null.
        std::vector<Pair> _open {};
    };

} // namespace

CompleteTypes::CompleteTypes(dwarf::DebugInfo const& info, Names& names, AskForTypes allTypes):
    _info { &info }, _names { &names }, _allTypes { std::move(allTypes) }
{
}

CompleteTypes::Answer CompleteTypes::of(dwarf::Entry const& declaration)
{
    auto const key = static_cast<uint32_t>(declaration.offset());
    auto known = _known.find(key);
    auto const found = known != _known.end() ? known->second : find(declaration);
    if (known == _known.end())
    {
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

CompleteTypes::Known CompleteTypes::find(dwarf::Entry const& declaration)
{
    auto const path = _allTypes != nullptr ? sharedPathOf(*_names, declaration) : std::nullopt;
    if (!path.has_value())
        return {};
    auto const places = _allTypes(*path);
    if (places.extent == SearchExtent::Partly)
        return { .why = WhyIncomplete::NotAllRead };
    auto chosen = std::optional<dwarf::Entry> {};
    auto share = Types::MostEntries;
    for (auto const place: places.places)
    {
        auto const entry = _info->entryAt(place);
        if (!entry.has_value())
            return { .why = WhyIncomplete::NotAllRead };
        if (nameOf(*entry) != path->back())
            continue;
        if (!chosen.has_value())
        {
            // Two names may have one number in the index. Of the others the comparison tells.
            if (sharedPathOf(*_names, *entry) == path)
                chosen = *entry;
            continue;
        }
        switch (TypeComparison { share }.of(*chosen, *entry))
        {
            case Likeness::Alike: break;
            case Likeness::Differ: return { .why = WhyIncomplete::NotAlike };
            case Likeness::NotTold: return { .why = WhyIncomplete::NotAllRead };
        }
    }
    if (!chosen.has_value() || !hasSharedArguments(*chosen, declaration.unit()))
        return {};
    return { .place = static_cast<uint32_t>(chosen->offset()) };
}

bool CompleteTypes::hasSharedArguments(dwarf::Entry const& type, dwarf::Unit const& user)
{
    // A type in a function is an argument by its bare name, as one outside of functions is.
    auto const isShared = [this](dwarf::Unit const& unit, uint64_t place) {
        auto const entry = unit.entryAt(place);
        return entry.has_value() && sharedScopesOf(*_names, *entry).has_value();
    };
    for (auto const& scope: sharedScopesOf(*_names, type).value_or(std::vector<dwarf::Entry> {}))
    {
        if (!nameOf(scope).contains('<'))
            continue;
        auto const arguments = _names->typesInArguments(scope);
        if (!arguments.has_value())
            return false;
        for (auto const place: *arguments)
        {
            if (!isShared(scope.unit(), place))
                return false;
            auto const entry = scope.unit().entryAt(place);
            auto const named = _names->typesNamed(user, nameOf(*entry));
            if (named.extent == SearchExtent::Partly
                || !std::ranges::all_of(named.places, [&](uint32_t each) { return isShared(user, each); }))
                return false;
        }
    }
    return true;
}

} // namespace isoline::symbols::detail
