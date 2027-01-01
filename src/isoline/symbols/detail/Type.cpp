// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Type.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/Scalar.hpp>
#include <isoline/symbols/detail/VariantPart.hpp>
#include <isoline/symbols/detail/Wide.hpp>

namespace isoline::symbols::detail
{

namespace
{

    using dwarf::At;
    using dwarf::Encoding;
    using dwarf::Tag;

    /// How many types may be made of each other: typedefs of typedefs, arrays of arrays.
    constexpr auto MostNested = uint32_t { 64 };

    /// The most dimensions of one array.
    constexpr auto MostDimensions = uint32_t { 64 };

    /// Tags of what a type is only wrapped in.
    constexpr auto Wrappers = std::to_array<Tag>({ Tag::Typedef,
                                                   Tag::TemplateAlias,
                                                   Tag::ConstType,
                                                   Tag::VolatileType,
                                                   Tag::RestrictType,
                                                   Tag::AtomicType });

    /// Tags of types that other types, or many entries of their own, tell more about.
    constexpr auto MadeOfOthers =
        std::to_array<Tag>({ Tag::EnumerationType, Tag::ArrayType, Tag::PtrToMemberType });

    /// What the values of a base type are, by how they are encoded.
    struct EncodingRow
    {
        Encoding encoding;
        TypeKind kind;
        Signedness signedness;
        TextCharacter textCharacter;
    };

    constexpr auto Encodings = std::to_array<EncodingRow>({
        { Encoding::Boolean, TypeKind::Boolean, Signedness::Unsigned, TextCharacter::No },
        { Encoding::Float, TypeKind::Float, Signedness::Signed, TextCharacter::No },
        { Encoding::Signed, TypeKind::Integer, Signedness::Signed, TextCharacter::No },
        { Encoding::SignedChar, TypeKind::Character, Signedness::Signed, TextCharacter::No },
        { Encoding::Unsigned, TypeKind::Integer, Signedness::Unsigned, TextCharacter::No },
        { Encoding::UnsignedChar, TypeKind::Character, Signedness::Unsigned, TextCharacter::No },
        { Encoding::UTF, TypeKind::Character, Signedness::Unsigned, TextCharacter::Yes },
        { Encoding::UCS, TypeKind::Character, Signedness::Unsigned, TextCharacter::Yes },
        { Encoding::ASCII, TypeKind::Character, Signedness::Unsigned, TextCharacter::Yes },
    });

    /// The name of Rust's type of one value, which no type of another language can have.
    constexpr auto UnitName = std::string_view { "()" };

    /// The name of Rust's type without values.
    constexpr auto NeverName = std::string_view { "!" };

    /// The names of the character types whose encoding is that of numbers.
    constexpr auto TextNames = std::to_array<std::string_view>({ "char", "wchar_t" });

    /// Tags of what has members.
    constexpr auto Structures = std::to_array<Tag>({ Tag::StructureType, Tag::ClassType, Tag::UnionType });

    /// The dimensions of an array, found in one pass.
    /// @return Their entries up to one that cannot be read; more than MostDimensions if the array has too
    /// many.
    [[nodiscard]] std::vector<dwarf::Entry> dimensionsOf(dwarf::Entry const& array)
    {
        auto result = std::vector<dwarf::Entry> {};
        auto child = array.firstChild();
        // An array has nothing else below it, so a few steps beyond the dimensions are plenty.
        for ([[maybe_unused]] auto const step: std::views::iota(0U, 2 * MostDimensions))
        {
            if (!child.has_value() || !child->has_value() || result.size() > MostDimensions)
                break;
            if ((*child)->tag() == Tag::SubrangeType)
                result.push_back(**child);
            child = (*child)->nextSibling();
        }
        return result;
    }

    /// Whether an entry has an attribute, or cannot be read.
    [[nodiscard]] bool mayHave(dwarf::Entry const& entry, At name)
    {
        auto const attribute = entry.attribute(name);
        return !attribute.has_value() || attribute->has_value();
    }

    /// The value of an enumerator, whose sign is that of the number written.
    [[nodiscard]] std::optional<Wide> valueOf(dwarf::Entry const& enumerator)
    {
        auto const attribute = enumerator.attribute(At::ConstValue);
        if (!attribute.has_value() || !attribute->has_value())
            return std::nullopt;
        if (auto const number = (*attribute)->asUnsigned())
            return Wide { .low = *number };
        if (auto const number = (*attribute)->asSigned())
            return Wide { .low = static_cast<uint64_t>(*number) }.extended(64, Signedness::Signed);
        return std::nullopt;
    }

    /// Counts the entries of one type: the first ones are free, the others are taken from what the page has.
    class Walk
    {
      public:
        /// @param left What the page has left, which the walk takes from.
        explicit Walk(uint32_t& left) noexcept: _left { &left } {}

        /// Whether one more entry may be looked at.
        [[nodiscard]] bool step() noexcept
        {
            if (_free > 0)
                --_free;
            else if (*_left > 0)
                --*_left;
            else
                _isSpent = true;
            return !_isSpent;
        }

        /// Whether a step was refused.
        [[nodiscard]] bool isSpent() const noexcept { return _isSpent; }

        /// Takes note of a type that the walk has met. Where the page may read no more to complete it, the
        /// next page may find out more.
        /// @return The type.
        [[nodiscard]] Type noted(Type type)
        {
            _isProvisional =
                _isProvisional
                || (type.kind == TypeKind::Incomplete && type.whyIncomplete == WhyIncomplete::TooMuch);
            return type;
        }

        /// Whether a type was not completed for what the page has read.
        [[nodiscard]] bool isProvisional() const noexcept { return _isProvisional; }

      private:
        uint32_t* _left;
        uint32_t _free = Types::FreeEntries;
        bool _isSpent = false;
        bool _isProvisional = false;
    };

    /// Whether a type may have members or enumerators and has a name to ask for.
    [[nodiscard]] bool isNamedType(dwarf::Entry const& type)
    {
        constexpr auto Tags = std::to_array<Tag>(
            { Tag::StructureType, Tag::ClassType, Tag::UnionType, Tag::InterfaceType, Tag::EnumerationType });
        return std::ranges::contains(Tags, type.tag()) && !detail::nameOf(type).empty();
    }

    /// Whether an entry of a structure is one of its children, and not a type or a function in it.
    [[nodiscard]] bool isMember(dwarf::Entry const& entry)
    {
        auto const tag = entry.tag();
        // A static one that the compiler made for itself, such as clang's `__clang_vtable`, is no member that
        // the source has. A pointer to the virtual functions is a part of the object, and stays.
        auto const isStatic = tag == Tag::Variable || (tag == Tag::Member && hasFlag(entry, At::Declaration));
        if (isStatic)
            return !hasFlag(entry, At::Artificial);
        return tag == Tag::Member || tag == Tag::Inheritance || tag == Tag::VariantPart;
    }

    [[nodiscard]] MemberList readMembers(dwarf::Entry const& structure, Walk& walk)
    {
        auto result = MemberList {};
        // next() goes through what is below each member once, and ends where the structure does. The entry
        // may have been met in a walk, whose next() goes on behind it.
        auto const first = structure.unit().entryAt(structure.offset());
        auto entry = first.and_then([](dwarf::Entry const& root) { return root.next(); });
        while (entry.has_value() && walk.step())
        {
            if (!entry->has_value())
                return result;
            // The structure itself has depth 1.
            if ((*entry)->depth() == 2 && isMember(**entry))
            {
                if (result.places.size() == Types::MostMembers)
                    break;
                result.places.push_back(static_cast<uint32_t>((*entry)->offset()));
            }
            entry = (*entry)->next();
        }
        result.extent = MemberList::Extent::Cut;
        return result;
    }

    /// The entries that a variant part is made of.
    struct VariantEntries
    {
        /// A variant, and its member if it has exactly one.
        struct Variant
        {
            dwarf::Entry entry;
            std::optional<uint32_t> member {};
            uint32_t members = 0;

            /// The entry of the member; nothing unless it has exactly one.
            [[nodiscard]] std::optional<dwarf::Entry> memberIn(dwarf::Unit const& unit) const
            {
                auto const found = member.transform([&](uint32_t place) { return unit.entryAt(place); });
                return found.has_value() && found->has_value() ? std::optional { **found } : std::nullopt;
            }
        };

        std::vector<uint32_t> members {}; ///< The places of those that may be the discriminant.
        std::vector<Variant> variants {};
    };

    [[nodiscard]] std::expected<VariantEntries, WhyNoVariant> readVariantEntries(dwarf::Entry const& part,
                                                                                 Walk& walk)
    {
        auto result = VariantEntries {};
        auto isInVariant = false;
        auto const first = part.unit().entryAt(part.offset());
        auto entry = first.and_then([](dwarf::Entry const& root) { return root.next(); });
        while (entry.has_value() && entry->has_value())
        {
            if (!walk.step() || result.variants.size() == Types::MostMembers)
                return std::unexpected { WhyNoVariant::TooMany };
            auto const& each = **entry;
            auto const place = static_cast<uint32_t>(each.offset());
            // The part itself has depth 1, its variants 2, and their members 3.
            if (each.depth() == 2)
            {
                isInVariant = each.tag() == Tag::Variant;
                if (isInVariant)
                    result.variants.push_back({ .entry = each });
                else if (each.tag() == Tag::Member)
                    result.members.push_back(place);
            }
            else if (each.depth() == 3 && isInVariant && isMember(each))
            {
                auto& variant = result.variants.back();
                ++variant.members;
                variant.member = variant.members == 1 && each.tag() == Tag::Member ? std::optional { place }
                                                                                   : std::nullopt;
            }
            entry = each.next();
        }
        if (!entry.has_value())
            return std::unexpected { WhyNoVariant::NotRead };
        return result;
    }

    /// The values that pick a variant; none for the default one. Its attributes can be read, as whoever found
    /// the entry behind it has gone through them.
    /// @param form What the discriminant is; nothing if there is none.
    [[nodiscard]] std::expected<std::vector<DiscriminantRange>, WhyNoVariant> valuesOf(
        dwarf::Entry const& variant, std::optional<DiscriminantForm> const& form, std::size_t most)
    {
        auto const value = attributeOf(variant, At::DiscrValue);
        auto const list = attributeOf(variant, At::DiscrList);
        if (value.has_value() && list.has_value())
            return std::unexpected { WhyNoVariant::NotRead };
        if (!value.has_value() && !list.has_value())
            return std::vector<DiscriminantRange> {};
        if (!form.has_value())
            return std::unexpected { WhyNoVariant::NoDiscriminant };
        if (list.has_value())
            return discriminantRanges(*list, *form, most);
        auto const single = discriminantValue(*value, *form);
        if (!single.has_value())
            return std::unexpected { WhyNoVariant::NotRead };
        return std::vector { DiscriminantRange { .first = *single, .last = *single } };
    }

    /// Whether an entry of a structure stands for something outside of its objects.
    [[nodiscard]] bool isStaticMember(dwarf::Entry const& entry)
    {
        return entry.tag() == Tag::Variable || hasFlag(entry, At::Declaration)
               || hasFlag(entry, At::External);
    }

    /// Finds out whether types have values, as rustc sees it: a pointer always has one, and so has a union,
    /// whatever they lead to or hold. The entry of each type is looked at once, and counts, as each dimension
    /// of an array does: many members may have one type that takes long.
    class ValueFinder
    {
      public:
        /// @param types What looks through types, and must outlive this object.
        /// @param walk What counts the entries, and must outlive it, too.
        ValueFinder(Types const& types, Walk& walk) noexcept: _types { &types }, _walk { &walk } {}

        /// @param member The entry of a member; nothing for one that is not known.
        /// @param origin How the question came to what has the member.
        /// @return Whether its type has values.
        [[nodiscard]] HasValues ofMember(std::optional<dwarf::Entry> const& member, Origin origin)
        {
            if (!member.has_value())
                return HasValues::Unknown;
            auto const type = detail::typeOf(*member);
            return type.has_value() ? of(*type, origin) : HasValues::Unknown;
        }

      private:
        /// How many types may be made of each other: a type of Rust has a few.
        static constexpr auto MostHeld = uint32_t { 32 };

        /// What is known of a type.
        struct Known
        {
            HasValues hasValues = HasValues::Unknown;
            /// How many types held it when that was found; MostHeld for what another number does not change.
            uint32_t held = MostHeld;
        };

        /// @param type The entry of a type, as something names it; nothing for `void`.
        /// @param origin How the question came to it.
        [[nodiscard]] HasValues of(std::optional<dwarf::Entry> const& type, Origin origin)
        {
            return type.has_value() ? once(*type, origin, [&] { return look(*type, origin); })
                                    : HasValues::Unknown;
        }

        /// Looks at a type unless it is known.
        /// @param look Looks at it.
        [[nodiscard]] HasValues once(dwarf::Entry const& type, Origin origin, std::invocable auto const& look)
        {
            auto const key = reachedKey(type.offset(), origin);
            auto const known = _known.find(key);
            // One in which types were too deep may tell more where fewer hold it. That makes MostHeld looks
            // at most.
            if (known != _known.end() && (known->second.held == MostHeld || known->second.held <= _held))
            {
                _isTooDeep = _isTooDeep || known->second.held != MostHeld;
                return known->second.hasValues;
            }
            if (_held == MostHeld)
            {
                _isTooDeep = true;
                return HasValues::Unknown;
            }
            if (!_walk->step())
                return HasValues::Unknown;
            // One that is met again while it is looked through holds itself, which no type does.
            _known.insert_or_assign(key, Known {});
            auto const wasTooDeep = std::exchange(_isTooDeep, false);
            ++_held;
            auto const result = look();
            --_held;
            auto const isOpen = result == HasValues::Unknown && _isTooDeep;
            _known.insert_or_assign(key, Known { .hasValues = result, .held = isOpen ? _held : MostHeld });
            _isTooDeep = wasTooDeep || isOpen;
            return result;
        }

        /// What a type is made of, or leads to by its DW_AT_type.
        [[nodiscard]] HasValues ofTarget(dwarf::Entry const& type, Origin origin)
        {
            auto const target = detail::typeOf(type);
            return target.has_value() ? of(*target, origin) : HasValues::Unknown;
        }

        /// Looks at one entry; Types looks through all that a type is made of, each time.
        [[nodiscard]] HasValues look(dwarf::Entry const& entry, Origin origin)
        {
            if (std::ranges::contains(Wrappers, entry.tag()))
                return ofTarget(entry, origin);
            auto const type = _walk->noted(_types->outlineOf(entry, origin));
            // What describes a type that this entry only declares may be met by other ways, too.
            return type.declaration.has_value()
                       ? once(*type.actual, type.origin, [&] { return ofOutline(type); })
                       : ofOutline(type);
        }

        /// @param type What Types::outlineOf() says of a type that is not wrapped.
        [[nodiscard]] HasValues ofOutline(Type const& type)
        {
            auto const& entry = *type.actual;
            if (type.kind == TypeKind::Unknown && entry.tag() == Tag::ArrayType)
                return ofArray(entry, type.origin);
            // A pointer, whatever it leads to.
            if (type.kind == TypeKind::Unknown && entry.tag() == Tag::PtrToMemberType)
            {
                auto const target = entry.attribute(At::Type);
                return target.has_value() && target->has_value() ? HasValues::Yes : HasValues::Unknown;
            }
            if (type.kind == TypeKind::Unknown && entry.tag() == Tag::EnumerationType)
            {
                // `std::byte` has none that is written down, and values all the same.
                auto const first = entry.firstChild();
                return first.has_value() && first->has_value() ? HasValues::Yes : HasValues::Unknown;
            }
            // It has an entry, so it is not `void`.
            switch (type.kind)
            {
                case TypeKind::Unknown: return ofUnread(type);
                case TypeKind::Incomplete:
                case TypeKind::Function: return HasValues::Unknown;
                case TypeKind::Structure: return ofStructure(entry, type.origin);
                default: return HasValues::Yes;
            }
        }

        /// An array has values if its elements have, or if it has none of them.
        [[nodiscard]] HasValues ofArray(dwarf::Entry const& array, Origin origin)
        {
            auto const dimensions = dimensionsOf(array);
            if (dimensions.empty() || dimensions.size() > MostDimensions)
                return HasValues::Unknown;
            auto isEmpty = false;
            for (auto const& dimension: dimensions)
            {
                auto const count = _walk->step() ? elementCountOf(dimension) : std::nullopt;
                if (!count.has_value())
                    return HasValues::Unknown;
                isEmpty = isEmpty || *count == 0;
            }
            return isEmpty ? HasValues::Yes : ofTarget(array, origin);
        }

        /// A type whose values nobody here can read.
        [[nodiscard]] static HasValues ofUnread(Type const& type)
        {
            if (!type.actual.has_value() || type.actual->tag() != Tag::BaseType || !type.bytes.has_value())
                return HasValues::Unknown;
            if (*type.bytes != 0)
                return HasValues::Yes;
            return detail::nameOf(*type.actual) == NeverName ? HasValues::No : HasValues::Unknown;
        }

        /// A structure has values if each of its members has.
        [[nodiscard]] HasValues ofStructure(dwarf::Entry const& structure, Origin origin)
        {
            if (structure.tag() == Tag::UnionType)
                return HasValues::Yes;
            auto const list = readMembers(structure, *_walk);
            auto result = list.extent == MemberList::Extent::Whole ? HasValues::Yes : HasValues::Unknown;
            for (auto const place: list.places)
            {
                auto const entry = structure.unit().entryAt(place);
                if (entry.has_value() && isStaticMember(*entry))
                    continue;
                auto const isPart = entry.has_value() && entry->tag() == Tag::VariantPart;
                auto const member =
                    isPart ? ofPart(*entry, origin)
                           : ofMember(entry.has_value() ? std::optional { *entry } : std::nullopt, origin);
                if (member == HasValues::No)
                    return member;
                if (member == HasValues::Unknown)
                    result = member;
            }
            return result;
        }

        /// Variants have values if one of them has. rustc writes a part without any for `enum Never {}`.
        [[nodiscard]] HasValues ofPart(dwarf::Entry const& part, Origin origin)
        {
            auto const entries = readVariantEntries(part, *_walk);
            if (!entries.has_value() || (entries->variants.empty() && mayHave(part, At::Discr)))
                return HasValues::Unknown;
            auto result = HasValues::No;
            for (auto const& each: entries->variants)
            {
                auto const variant = ofMember(each.memberIn(part.unit()), origin);
                if (variant == HasValues::Yes)
                    return variant;
                if (variant == HasValues::Unknown)
                    result = variant;
            }
            return result;
        }

        Types const* _types;
        Walk* _walk;
        uint32_t _held = 0;                            ///< How many types hold the one looked at.
        bool _isTooDeep = false;                       ///< Whether MostHeld left the answer open.
        std::unordered_map<uint64_t, Known> _known {}; ///< By the reachedKey() of the type.
    };

    /// Where the discriminant of a variant part is, and what it is.
    /// @param member Its entry.
    [[nodiscard]] std::optional<VariantPart::Discriminant> discriminantOf(Types const& types,
                                                                          dwarf::Entry const& member,
                                                                          Origin origin,
                                                                          Walk& walk)
    {
        auto const type = walk.noted(types.typeOf(member, origin));
        auto const bits = numberOf(member, At::BitSize).value_or(type.bits);
        if (!isScalar(type.kind) || type.kind == TypeKind::Float || bits == 0 || bits > type.bits)
            return std::nullopt;
        return VariantPart::Discriminant { .member = static_cast<uint32_t>(member.offset()),
                                           .form = { .bits = static_cast<uint32_t>(bits),
                                                     .signedness = type.signedness } };
    }

    /// Reads a variant part.
    /// @param origin How the question came to the structure that has it.
    /// @return It, or why it is refused.
    [[nodiscard]] std::expected<VariantPart, WhyNoVariant> readVariants(Types const& types,
                                                                        dwarf::Entry const& part,
                                                                        Origin origin,
                                                                        Walk& walk)
    {
        auto const entries = readVariantEntries(part, walk);
        if (!entries.has_value())
            return std::unexpected { entries.error() };

        auto discriminant = std::optional<VariantPart::Discriminant> {};
        if (mayHave(part, At::Discr))
        {
            auto const member = part.attribute(At::Discr).and_then(
                [](std::optional<dwarf::Attribute> const& named) { return named->asReference(); });
            if (member.has_value() && std::ranges::contains(entries->members, member->offset()))
                discriminant = discriminantOf(types, *member, origin, walk);
            if (!discriminant.has_value())
                return std::unexpected { WhyNoVariant::NotRead };
        }

        auto const form = discriminant.transform([](VariantPart::Discriminant const& it) { return it.form; });
        auto variants = std::vector<VariantPart::Variant> {};
        variants.reserve(entries->variants.size());
        auto left = std::size_t { Types::MostMembers };
        for (auto const& each: entries->variants)
        {
            auto values = valuesOf(each.entry, form, left);
            if (!values.has_value())
                return std::unexpected { values.error() };
            left -= values->size();
            variants.push_back({ .values = *std::move(values), .member = each.member });
        }
        // Most enums can be told without a look at the fields.
        auto result = VariantPart::of(discriminant, variants);
        if (result.has_value() && !result->hasDoubts())
            return result;
        auto finder = ValueFinder { types, walk };
        for (auto const index: std::views::iota(std::size_t { 0 }, variants.size()))
            // The default one has no number that could be another's.
            if (!result.has_value() || !variants[index].values.empty())
                variants[index].hasValues =
                    finder.ofMember(entries->variants[index].memberIn(part.unit()), origin);
        return VariantPart::of(discriminant, variants);
    }

    /// The enumerators of an enumeration of @p bits bits; nothing if these are too many, or cannot be read.
    [[nodiscard]] std::optional<std::vector<Enumerator>> readEnumerators(dwarf::Entry const& enumeration,
                                                                         uint32_t bits,
                                                                         Walk& walk)
    {
        auto result = std::vector<Enumerator> {};
        auto child = enumeration.firstChild();
        while (child.has_value() && child->has_value())
        {
            if (!walk.step())
                return std::nullopt;
            if ((*child)->tag() == Tag::Enumerator)
            {
                auto const value = valueOf(**child);
                if (!value.has_value() || result.size() == Types::MostMembers)
                    return std::nullopt;
                result.push_back({ .name = detail::nameOf(**child),
                                   .value = value->lowest(bits),
                                   .isNegative = value->testBit(Wide::Bits - 1) });
            }
            child = (*child)->nextSibling();
        }
        return child.has_value() ? std::optional { std::move(result) } : std::nullopt;
    }

} // namespace

Type Types::of(std::optional<dwarf::Entry> const& entry, Origin origin) const
{
    return look(entry, origin, 0);
}

Type Types::typeOf(dwarf::Entry const& holder, Origin origin) const
{
    auto const entry = detail::typeOf(holder);
    return entry.has_value() ? of(*entry, origin) : Type {};
}

CompleteTypes::Answer Types::completed(dwarf::Entry const& type) const
{
    if (_reading.meter != nullptr)
        return _complete->of(type, *_reading.meter, *_reading.indexed);
    // What else the page reads does not count.
    auto meter = ReadMeter { _complete->counters(), _walks->toComplete };
    auto const result = _complete->of(type, meter, _walks->indexed);
    _walks->toComplete = meter.left();
    return result;
}

Type Types::outlineOf(dwarf::Entry const& entry, Origin origin) const
{
    return look(entry, origin, 0, Detail::Outline);
}

bool Types::mayHaveMembers(dwarf::Entry const& holder)
{
    auto type = detail::typeOf(holder);
    for ([[maybe_unused]] auto const step: std::views::iota(0U, MostNested + 1))
    {
        if (!type.has_value() || !type->has_value())
            return false;
        if (!std::ranges::contains(Wrappers, (*type)->tag()))
            return std::ranges::contains(Structures, (*type)->tag());
        type = detail::typeOf(**type);
    }
    return false;
}

Type Types::look(std::optional<dwarf::Entry> const& entry, Origin origin, uint32_t depth, Detail detail) const
{
    auto type = Type { .written = entry, .actual = entry, .origin = origin };
    while (type.actual.has_value() && std::ranges::contains(Wrappers, type.actual->tag()))
    {
        auto const next = detail::typeOf(*type.actual);
        if (!next.has_value() || ++depth > MostNested)
            return type;
        type.actual = *next;
    }
    if (!type.actual.has_value())
    {
        type.kind = TypeKind::Void;
        return type;
    }
    if (depth > MostNested)
        return type;

    auto const isDeclared = hasFlag(*type.actual, At::Declaration);
    auto isIncomplete = isDeclared;
    if (_complete != nullptr && (isDeclared || (origin == Origin::Completed && isNamedType(*type.actual))))
    {
        auto const complete = completed(*type.actual);
        type.whyIncomplete = complete.why;
        isIncomplete = !complete.entry.has_value();
        if (isDeclared && !isIncomplete)
        {
            type.declaration = std::exchange(type.actual, complete.entry);
            type.origin = Origin::Completed;
        }
    }
    auto const& actual = *type.actual;
    type.bytes = numberOf(actual, At::ByteSize);
    // What is only declared, or described in a type unit, which is not read.
    if (isIncomplete || mayHave(actual, At::Signature))
    {
        type.kind = TypeKind::Incomplete;
        type.bytes = std::nullopt;
        return type;
    }
    if (detail == Detail::Outline && std::ranges::contains(MadeOfOthers, actual.tag()))
        return type;
    switch (actual.tag())
    {
        case Tag::BaseType: lookAtBase(type); break;
        case Tag::EnumerationType: lookAtEnumeration(type, depth); break;
        case Tag::ArrayType: lookAtArray(type, depth); break;
        case Tag::PtrToMemberType: lookAtMemberPointer(type, depth); break;
        case Tag::StructureType:
        case Tag::ClassType:
        case Tag::UnionType: type.kind = TypeKind::Structure; break;
        case Tag::SubroutineType: type.kind = TypeKind::Function; break;
        case Tag::UnspecifiedType:
            type.kind =
                detail::nameOf(actual).contains("nullptr") ? TypeKind::NullPointer : TypeKind::Unknown;
            break;
        case Tag::PointerType:
        case Tag::ReferenceType:
        case Tag::RvalueReferenceType:
            // A pointer into another address space, such as a reference of WebAssembly, is no address. Class
            // 0 is the ordinary one: rustc writes it on each pointer.
            if ((mayHave(actual, At::AddressClass) && numberOf(actual, At::AddressClass) != uint64_t { 0 })
                || mayHave(actual, At::LLVMAddressSpace))
                break;
            type.bytes = type.bytes.value_or(actual.unit().addressSize());
            if (*type.bytes != actual.unit().addressSize())
                break;
            type.bits = static_cast<uint32_t>(8 * *type.bytes);
            type.kind = actual.tag() == Tag::PointerType ? TypeKind::Pointer : TypeKind::Reference;
            break;
        default: break;
    }
    return type;
}

void Types::lookAtBase(Type& type)
{
    auto const& actual = *type.actual;
    auto const encoding = numberOf(actual, At::Encoding);
    auto const row = std::ranges::find_if(Encodings, [&](EncodingRow const& each) {
        return encoding == uint64_t { std::to_underlying(each.encoding) };
    });
    // `!` takes no bytes, either, but has no value.
    if (type.bytes == uint64_t { 0 } && detail::nameOf(actual) == UnitName)
    {
        type.kind = TypeKind::Unit;
        return;
    }
    constexpr auto MostBytes = uint64_t { Wide::Bits / 8 };
    // Bytes in another order, and a number that does not begin at the first bit, are none that C++ has.
    if (row == Encodings.end() || !type.bytes.has_value() || *type.bytes == 0 || *type.bytes > MostBytes
        || numberOf(actual, At::Endianity).value_or(0) != 0
        || numberOf(actual, At::DataBitOffset).value_or(0) != 0)
        return;
    auto const bits = numberOf(actual, At::BitSize).value_or(8 * *type.bytes);
    if (bits == 0 || bits > 8 * *type.bytes)
        return;
    type.kind = row->kind;
    type.signedness = row->signedness;
    type.textCharacter = row->textCharacter;
    type.bits = static_cast<uint32_t>(bits);
    auto const isNumber = type.kind == TypeKind::Character || type.kind == TypeKind::Integer;
    if (isNumber && std::ranges::contains(TextNames, detail::nameOf(actual)))
    {
        type.kind = TypeKind::Character;
        type.textCharacter = TextCharacter::Yes;
    }
    if (type.kind == TypeKind::Character && bits != 8 && bits != 16 && bits != 32)
        type.kind = TypeKind::Integer;
}

void Types::lookAtEnumeration(Type& type, uint32_t depth) const
{
    auto const written = detail::typeOf(*type.actual);
    auto const underlying =
        written.has_value() && written->has_value() ? look(*written, type.origin, depth + 1) : Type {};
    type.bytes = type.bytes.has_value() ? type.bytes : underlying.bytes;
    if (!type.bytes.has_value() || *type.bytes == 0 || *type.bytes > Wide::Bits / 8)
        return;
    type.kind = TypeKind::Enumeration;
    type.bits = static_cast<uint32_t>(8 * *type.bytes);
    type.signedness = underlying.signedness;
    // Without an underlying type the enumerators tell: a negative one is written as such. No compiler leaves
    // it out of a large enumeration, so few are looked at.
    if (underlying.kind != TypeKind::Unknown && underlying.kind != TypeKind::Void)
        return;
    auto none = uint32_t { 0 };
    auto walk = Walk { none };
    auto const enumerators = readEnumerators(*type.actual, type.bits, walk);
    if (!enumerators.has_value())
        type.kind = TypeKind::Unknown;
    else if (std::ranges::any_of(*enumerators, &Enumerator::isNegative))
        type.signedness = Signedness::Signed;
}

void Types::lookAtArray(Type& type, uint32_t depth) const
{
    auto const& actual = *type.actual;
    if (mayHave(actual, At::BitStride) || mayHave(actual, At::ByteStride))
        return;
    auto const written = detail::typeOf(actual);
    if (!written.has_value() || depth >= MostNested)
        return;
    type.bytes = std::nullopt;
    type.count = std::nullopt;
    auto const dimensions = dimensionsOf(actual);
    if (dimensions.size() > MostDimensions)
        return;
    auto const element = look(*written, type.origin, depth + 1);
    auto size = element.bytes;
    auto isUnbounded = false;
    if (type.dimension < dimensions.size())
        type.count = elementCountOf(dimensions[type.dimension]);
    // From the first dimension that was not left behind; the elements of each are what follows it.
    for (auto const& dimension: dimensions | std::views::drop(type.dimension))
    {
        auto const count = elementCountOf(dimension);
        // One whose bound the program computes has a bound.
        isUnbounded = isUnbounded || (!mayHave(dimension, At::Count) && !mayHave(dimension, At::UpperBound));
        auto const isTooLarge = count.has_value() && size.has_value() && *count != 0
                                && *size > std::numeric_limits<uint64_t>::max() / *count;
        size = count.has_value() && size.has_value() && !isTooLarge ? std::optional { *size * *count }
                                                                    : std::nullopt;
    }
    if (type.count.has_value() && size.has_value())
        type.kind = TypeKind::Array;
    else if (isUnbounded || element.kind == TypeKind::Incomplete)
    {
        type.kind = TypeKind::Incomplete;
        type.whyIncomplete = element.whyIncomplete;
    }
    type.bytes = size;
}

void Types::lookAtMemberPointer(Type& type, uint32_t depth) const
{
    auto const written = detail::typeOf(*type.actual);
    if (!written.has_value() || !written->has_value())
        return;
    auto const word = uint64_t { type.actual->unit().addressSize() };
    auto const isMethod = look(*written, type.origin, depth + 1).kind == TypeKind::Function;
    type.kind = isMethod ? TypeKind::MethodPointer : TypeKind::MemberPointer;
    type.bytes = isMethod ? 2 * word : word;
    type.bits = static_cast<uint32_t>(8 * *type.bytes);
    type.signedness = Signedness::Signed;
}

Type Types::targetOf(Type const& type) const
{
    if (!type.actual.has_value())
        return {};
    if (type.kind != TypeKind::Array && type.kind != TypeKind::Incomplete)
        return typeOf(*type.actual, type.origin);
    if (type.actual->tag() != Tag::ArrayType)
        return {};
    if (dimensionsOf(*type.actual).size() <= type.dimension + 1)
        return typeOf(*type.actual, type.origin);
    auto rest = Type {
        .written = type.actual, .actual = type.actual, .origin = type.origin, .dimension = type.dimension + 1
    };
    lookAtArray(rest, 0);
    return rest;
}

Type Types::ownTargetOf(Type const& type) const
{
    auto own = *this;
    own._complete = nullptr;
    return own.targetOf(type);
}

std::string Types::nameOf(Type const& type) const
{
    return type.dimension == 0 ? _names->typeName(type.written)
                               : _names->arrayName(*type.actual, type.dimension);
}

std::shared_ptr<MemberList const> Types::membersOf(Type const& type, uint32_t& share) const
{
    if (!type.actual.has_value())
        return std::make_shared<MemberList const>();
    auto const key = static_cast<uint32_t>(type.actual->offset());
    if (auto known = _walks->members.find(key))
        return known;
    auto const isWholeShare = share == MostEntries;
    auto walk = Walk { share };
    auto result = std::make_shared<MemberList>(readMembers(*type.actual, walk));
    // What this share had no room for, another may have, unless it was a whole one.
    if (!walk.isSpent() || isWholeShare)
        _walks->members.keep(
            key, result, sizeof(MemberList) + (result->places.capacity() * sizeof(uint32_t)), KeptLists);
    return result;
}

std::expected<std::shared_ptr<VariantPart const>, WhyNoVariant> Types::variantsOf(dwarf::Entry const& part,
                                                                                  Origin origin,
                                                                                  uint32_t& share) const
{
    using Read = std::expected<VariantPart, WhyNoVariant>;
    auto const key = reachedKey(part.offset(), origin);
    auto known = _walks->variants.find(key);
    if (known == nullptr)
    {
        auto const isWholeShare = share == MostEntries;
        auto walk = Walk { share };
        auto read = readVariants(*this, part, origin, walk);
        // Without all entries nothing is certain.
        if (walk.isSpent())
            read = std::unexpected { WhyNoVariant::TooMany };
        known = std::make_shared<Read const>(std::move(read));
        // As for the members: another share may have the room that this one did not.
        if (!walk.isProvisional() && (!walk.isSpent() || isWholeShare))
            _walks->variants.keep(
                key, known, sizeof(Read) + (known->has_value() ? (*known)->keptBytes() : 0), KeptLists);
    }
    if (!known->has_value())
        return std::unexpected { known->error() };
    return std::shared_ptr<VariantPart const> { known, &**known };
}

std::shared_ptr<std::vector<Enumerator> const> Types::enumeratorsOf(Type const& type) const
{
    if (type.kind != TypeKind::Enumeration)
        return std::make_shared<std::vector<Enumerator> const>();
    auto const key = static_cast<uint32_t>(type.actual->offset());
    if (auto known = _walks->enumerators.find(key))
        return known;
    auto walk = Walk { _walks->left };
    auto result = std::make_shared<std::vector<Enumerator>>(
        readEnumerators(*type.actual, type.bits, walk).value_or(std::vector<Enumerator> {}));
    if (!walk.isSpent())
        _walks->enumerators.keep(key, result, result->capacity() * sizeof(Enumerator), KeptLists);
    return result;
}

} // namespace isoline::symbols::detail
