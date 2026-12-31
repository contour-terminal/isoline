// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Type.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/Names.hpp>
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

    /// The names of the character types whose encoding is that of numbers.
    constexpr auto TextNames = std::to_array<std::string_view>({ "char", "wchar_t" });

    /// The dimension of an array that is number @p index.
    /// @return Its entry; nothing if the array has fewer, or if they cannot be read.
    [[nodiscard]] std::optional<dwarf::Entry> dimensionOf(dwarf::Entry const& array, uint32_t index)
    {
        auto child = array.firstChild();
        // An array has nothing else below it, so a few steps beyond the dimensions are plenty.
        for ([[maybe_unused]] auto const step: std::views::iota(0U, 2 * MostDimensions))
        {
            if (!child.has_value() || !child->has_value())
                return std::nullopt;
            if ((*child)->tag() == Tag::SubrangeType && index-- == 0)
                return *child;
            child = (*child)->nextSibling();
        }
        return std::nullopt;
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

      private:
        uint32_t* _left;
        uint32_t _free = Types::FreeEntries;
        bool _isSpent = false;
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

Type Types::look(std::optional<dwarf::Entry> const& entry, Origin origin, uint32_t depth) const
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
    auto const element = look(*written, type.origin, depth + 1);
    auto size = element.bytes;
    auto isUnbounded = false;
    type.bytes = std::nullopt;
    type.count = std::nullopt;
    // From the first dimension that was not left behind; the elements of each are what follows it.
    for (auto const index: std::views::iota(type.dimension, MostDimensions + 1))
    {
        auto const dimension = dimensionOf(actual, index);
        if (!dimension.has_value())
        {
            if (type.count.has_value() && size.has_value())
                type.kind = TypeKind::Array;
            else if (isUnbounded || element.kind == TypeKind::Incomplete)
            {
                type.kind = TypeKind::Incomplete;
                type.whyIncomplete = element.whyIncomplete;
            }
            type.bytes = size;
            return;
        }
        auto const count = elementCountOf(*dimension);
        // One whose bound the program computes has a bound.
        isUnbounded =
            isUnbounded || (!mayHave(*dimension, At::Count) && !mayHave(*dimension, At::UpperBound));
        if (index == type.dimension)
            type.count = count;
        auto const isTooLarge = count.has_value() && size.has_value() && *count != 0
                                && *size > std::numeric_limits<uint64_t>::max() / *count;
        size = count.has_value() && size.has_value() && !isTooLarge ? std::optional { *size * *count }
                                                                    : std::nullopt;
    }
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
    if (!dimensionOf(*type.actual, type.dimension + 1).has_value())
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
