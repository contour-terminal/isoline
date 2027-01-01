// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/DwarfValue.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/Characters.hpp>
#include <isoline/symbols/detail/DwarfTarget.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/Scalar.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/detail/TypedValue.hpp>
#include <isoline/symbols/detail/UnitIndex.hpp>
#include <isoline/symbols/detail/ValueWriter.hpp>
#include <isoline/symbols/detail/Wide.hpp>

namespace isoline::symbols::detail
{

namespace
{

    using dwarf::At;
    using dwarf::Tag;

    constexpr auto NullText = std::string_view { "null" };

    /// The text of the only value of Rust's type `()`.
    constexpr auto UnitText = std::string_view { "()" };

    /// What stands for members that the text of a value leaves out.
    constexpr auto MembersText = std::string_view { "{\u2026}" };

    /// What stands for the fields that the text of a variant leaves out.
    constexpr auto MoreFieldsText = std::string_view { "\u2026" };

    /// Why a name that was not found may be one all the same.
    constexpr auto MoreMembersText = std::string_view { "the structure has more members than are read" };

    /// What rustc calls the first field of a variant or a structure whose fields have no names: `6` of
    /// `Some(6)`.
    constexpr auto FirstUnnamedField = std::string_view { "__0" };

    /// How many references may refer to each other: C++ has none that do.
    constexpr auto MostReferences = 32;

    /// A form of numbers that has a size.
    struct FixedFormRow
    {
        dwarf::Form form;
        uint32_t bytes;
    };

    constexpr auto FixedForms = std::to_array<FixedFormRow>({
        { .form = dwarf::Form::Data1, .bytes = 1 },
        { .form = dwarf::Form::Data2, .bytes = 2 },
        { .form = dwarf::Form::Data4, .bytes = 4 },
        { .form = dwarf::Form::Data8, .bytes = 8 },
    });

    /// The number a constant is, as the bits of a value of the type; nothing if it does not tell.
    [[nodiscard]] std::optional<Wide> constantNumber(dwarf::Attribute const& constant, Type const& type)
    {
        auto const fits = [&](Wide const& number, Signedness signedness) {
            return number.lowest(type.bits).extended(type.bits, signedness) == number;
        };
        auto const row = std::ranges::find(FixedForms, constant.form(), &FixedFormRow::form);
        auto const size = row != FixedForms.end() ? row->bytes : 0U;
        // The bytes of a floating-point number that are not there are not 0. A form without a size leaves out
        // those that are, in 8 bytes at most.
        if (type.kind == TypeKind::Float && ((size != 0 && 8 * size < type.bits) || type.bits > 64))
            return std::nullopt;
        if (auto const number = constant.asUnsigned())
        {
            auto const bits = Wide { .low = *number };
            auto const isNumber = type.kind != TypeKind::Float && type.kind != TypeKind::Boolean;
            auto const isWritten = bits.lowest(type.bits) == bits;
            if (type.signedness == Signedness::Unsigned || type.kind == TypeKind::Float)
            {
                if (isWritten)
                    return bits;
                // clang repeats the highest bit of a constant of an optimised variable up to 64 bits. That of
                // a `bool` or a floating-point number would be no value of the type.
                auto const isRepeated = isNumber && type.bits < 64 && size == 0
                                        && bits.extended(type.bits, Signedness::Signed).low == bits.low;
                return isRepeated ? std::optional { bits.lowest(type.bits) } : std::nullopt;
            }
            // Of a signed type these are the bits of the number, though clang writes them as one without a
            // sign: in as many bits as the type has, or in 64. Where the type has more than were written, the
            // highest one written may be a sign or not.
            auto const written = size != 0 ? 8 * size : 64;
            if (type.bits > written)
                return bits.testBit(written - 1) ? std::nullopt : std::optional { bits };
            auto const inAllBits = bits.extended(written, Signedness::Signed);
            return isWritten || fits(inAllBits, Signedness::Signed) ? std::optional { inAllBits }
                                                                    : std::nullopt;
        }
        if (auto const number = constant.asSigned(); number.has_value())
        {
            auto const bits = Wide { .low = static_cast<uint64_t>(*number) }.extended(64, Signedness::Signed);
            // clang writes `static const unsigned none = -1` as it stands: it is the number these bits are.
            return fits(bits, Signedness::Signed) ? std::optional { bits } : std::nullopt;
        }
        return std::nullopt;
    }

    /// Counts an entry of variants among the structures that one look-up of a member goes through: which
    /// variant it is takes as long as one of them, and a structure has one such entry at most in what rustc
    /// writes.
    /// @param seen What the look-up has met.
    /// @param place The entry.
    /// @return Whether the look-up may go through it.
    [[nodiscard]] bool mayGoThrough(std::unordered_set<uint64_t>& seen, uint32_t place)
    {
        seen.insert(place);
        return seen.size() <= Types::MostStructures;
    }

    /// The entry of variants (DW_TAG_variant_part) that is at a place; nothing for any other entry.
    [[nodiscard]] std::optional<dwarf::Entry> variantPartAt(dwarf::Unit const& unit, uint32_t place)
    {
        auto const entry = unit.entryAt(place);
        return entry.has_value() && entry->tag() == Tag::VariantPart ? std::optional { *entry }
                                                                     : std::nullopt;
    }

    /// The first bytes at an address: as many as there are, and no more than asked for.
    [[nodiscard]] std::size_t readUpTo(IGuest& guest, uint64_t address, std::span<std::byte> into)
    {
        if (into.size() > std::numeric_limits<uint64_t>::max() - address)
            into = into.first(static_cast<std::size_t>(std::numeric_limits<uint64_t>::max() - address));
        if (guest.readMemory(address, into).has_value())
            return into.size();
        // The memory ends in between: every byte before its end can be read, and none behind it.
        auto const sizes = std::views::iota(std::size_t { 0 }, into.size());
        auto const end = std::ranges::partition_point(sizes, [&](std::size_t index) {
            auto byte = std::array<std::byte, 1> {};
            return guest.readMemory(address + index, byte).has_value();
        });
        auto const size = static_cast<std::size_t>(end - sizes.begin());
        return guest.readMemory(address, into.first(size)).has_value() ? size : 0;
    }

    /// Whether a pointer to a type of this kind leads to a value.
    [[nodiscard]] bool isObject(TypeKind kind) noexcept
    {
        return kind != TypeKind::Void && kind != TypeKind::Function && kind != TypeKind::Unknown;
    }

    /// The text of a value whose members are not known, with the reason.
    [[nodiscard]] std::string incompleteText(WhyIncomplete incomplete)
    {
        auto const why = reasonOf(incomplete);
        return std::format("{}{}{}", IncompleteText, why.empty() ? "" : ": ", why);
    }

} // namespace

Place constantPlace(dwarf::Attribute const& constant, Type const& type)
{
    auto const bytes = constant.asBytes();
    if (bytes.has_value())
    {
        // More than a Wasm value holds is no value to keep, and fewer bytes than the type has do not tell
        // all.
        if (bytes->size() > WasmValueSize || type.bytes != uint64_t { bytes->size() })
            return {};
        auto whole = dwarf::Constant { .size = static_cast<uint8_t>(bytes->size()) };
        std::ranges::copy(*bytes, whole.bytes.begin());
        return Place::of({ .pieces = { { .where = whole } } });
    }
    if (type.bits == 0 || !type.bytes.has_value())
        return {};
    auto const number = constantNumber(constant, type);
    if (!number.has_value())
        return {};
    return Place::of({ .pieces = { { .where = dwarf::Constant {
                                         .bytes = number->lowest(type.bits).bytes(),
                                         .size = static_cast<uint8_t>(*type.bytes),
                                     } } } });
}

DwarfValue::DwarfValue(std::shared_ptr<ValueContext const> context,
                       std::string name,
                       Type const& type,
                       Place place,
                       std::optional<uint32_t> bits):
    _context { std::move(context) },
    _name { std::move(name) },
    _type { type },
    _place { std::move(place) },
    _bits { bits }
{
}

std::shared_ptr<DwarfValue> DwarfValue::make(std::string name,
                                             Type const& type,
                                             Place place,
                                             std::optional<uint32_t> bits) const
{
    return std::make_shared<DwarfValue>(_context, std::move(name), type, std::move(place), bits);
}

std::string DwarfValue::typeName() const
{
    return _context->types.nameOf(_type);
}

Type DwarfValue::subjectType() const
{
    auto type = _type;
    for ([[maybe_unused]] auto const step: std::views::iota(0, MostReferences))
    {
        if (type.kind != TypeKind::Reference)
            break;
        type = _context->types.targetOf(type);
    }
    return type;
}

std::string_view DwarfValue::Nowhere::text() const noexcept
{
    return why.has_value() ? textOf(*why) : NullText;
}

std::string_view DwarfValue::Nowhere::explanation() const noexcept
{
    auto const explained = why.has_value() ? explanationOf(*why) : std::string_view {};
    return explained.empty() ? text() : explained;
}

std::expected<DwarfValue::Subject, DwarfValue::Nowhere> DwarfValue::subject() const
{
    auto result = Subject { .type = _type, .place = _place, .bits = _bits.value_or(_type.bits) };
    for ([[maybe_unused]] auto const step: std::views::iota(0, MostReferences))
    {
        if (result.type.kind != TypeKind::Reference)
            return result;
        auto const target = _context->types.targetOf(result.type);
        if (target.kind == TypeKind::Function)
        {
            // It is what a pointer to the function is.
            result.type.kind = TypeKind::Pointer;
            return result;
        }
        auto const address = result.place.read(_context->guest, result.bits);
        if (!address.has_value())
            return std::unexpected { Nowhere { .why = address.error() } };
        // C++ has no such reference, but a program with a fault does.
        if (address->isZero())
            return std::unexpected { Nowhere {} };
        result = { .type = target, .place = Place::at(address->low), .bits = target.bits };
    }
    return std::unexpected { Nowhere { .why = Missing::NotAvailable } };
}

std::optional<QuotedString> DwarfValue::stringAt(uint64_t address,
                                                 uint32_t characterSize,
                                                 uint32_t longest) const
{
    // A character takes at most 4 bytes in each encoding. One more unit tells whether there are more.
    auto const wanted = (longest * uint32_t { 4 }) + characterSize;
    auto bytes = std::vector<std::byte> {};
    auto isAtEnd = false;
    constexpr auto Chunk = std::size_t { 64 };
    while (bytes.size() < wanted && !isAtEnd)
    {
        auto const before = bytes.size();
        bytes.resize(before + Chunk);
        // No overflow: all chunks before this one were read whole, and none is read behind the last address.
        auto const read = readUpTo(_context->guest, address + before, std::span { bytes }.subspan(before));
        bytes.resize(before + (read / characterSize * characterSize));
        for (auto const unit: std::views::iota(before / characterSize, bytes.size() / characterSize))
        {
            auto const character = std::span { bytes }.subspan(unit * characterSize, characterSize);
            if (std::ranges::all_of(character, [](std::byte byte) { return byte == std::byte { 0 }; }))
            {
                bytes.resize(unit * characterSize);
                isAtEnd = true;
                break;
            }
        }
        // Without an end it may be no text at all, and then its address says more.
        if (!isAtEnd && read < Chunk && stringText(bytes, characterSize, longest).characters < longest)
            return std::nullopt;
        if (read < Chunk)
            break;
    }
    auto shown = stringText(bytes, characterSize, longest);
    auto const isWhole = isAtEnd && stringText(bytes, characterSize, longest + 1).characters <= longest;
    return QuotedString { .text = std::move(shown.text),
                          .extent = isWhole ? TextExtent::Whole : TextExtent::Cut };
}

std::string DwarfValue::pointerText(Type const& type, uint64_t address) const
{
    auto const target = _context->types.ownTargetOf(type);
    if (target.kind == TypeKind::Function)
    {
        auto const code = _context->guest.get().functionAt(address);
        auto const name = code.has_value() && _context->functionName != nullptr
                              ? _context->functionName(*code).value_or("")
                              : std::string {};
        if (!name.empty())
            return std::format("&{}", name);
    }
    if (target.kind == TypeKind::Character && target.textCharacter == TextCharacter::Yes)
        if (auto const string = stringAt(address, target.bits / 8, LongestText))
            return inQuotes(*string);
    return std::format("0x{:x}", address);
}

std::string DwarfValue::memberPointerText(Subject const& subject) const
{
    auto const value = subject.place.read(_context->guest, subject.bits);
    if (!value.has_value())
        return std::string { textOf(value.error()) };
    if (subject.type.kind == TypeKind::MemberPointer)
    {
        // A null one is -1, as 0 is the offset of the first member.
        auto const offset = value->extended(subject.bits, Signedness::Signed);
        return offset == Wide { .low = 1 }.negated()
                   ? std::string { NullText }
                   : std::format("offset {}", offset.decimal(Signedness::Signed));
    }
    // Two words, as WebAssembly's C++ ABI has them: the pointer to the function, or for a virtual one its
    // offset in the table of virtual functions; and twice what to add to `this`, plus 1 for a virtual one.
    auto const wordBits = subject.bits / 2;
    auto const function = value->lowest(wordBits).low;
    auto const adjustment = wordBits == 64 ? value->high : value->low >> wordBits;
    if ((adjustment & 1U) != 0)
        return std::format("virtual function at offset {}", function);
    if (function == 0)
        return std::string { NullText };
    auto const code = _context->guest.get().functionAt(function);
    auto const name = code.has_value() && _context->functionName != nullptr
                          ? _context->functionName(*code).value_or("")
                          : std::string {};
    return name.empty() ? std::format("0x{:x}", function) : std::format("&{}", name);
}

std::string DwarfValue::text()
{
    auto parts = PartTexts { .left = MostFieldsInText };
    parts.textOf = [&parts](ITypedValue& part) {
        return part.textWith(parts);
    };
    return textWith(parts);
}

std::string DwarfValue::variantText(Holder const& holder, PartTexts& parts) const
{
    auto const& [places, extent] = *holder.list;
    auto const isWhole = extent == MemberList::Extent::Whole;
    if (places.empty() && isWhole)
        return holder.variant;
    auto const first = places.empty() ? nullptr : childAt(holder.structure, places.front());
    if (first == nullptr || first->_name != FirstUnnamedField)
        return std::format("{} {}", holder.variant, MembersText);
    auto result = std::string {};
    for (auto const place: places)
    {
        auto const separator = result.empty() ? "" : ", ";
        if (parts.left == 0 || result.size() > LongestText)
        {
            result += std::format("{}{}", separator, MoreFieldsText);
            return std::format("{}({})", holder.variant, result);
        }
        --parts.left;
        result += std::format("{}{}", separator, parts.textOf(*childAt(holder.structure, place)));
    }
    return std::format(
        "{}({}{})", holder.variant, result, isWhole ? "" : std::format(", {}", MoreFieldsText));
}

std::string DwarfValue::textWith(PartTexts& parts)
{
    auto const found = subject();
    if (!found.has_value())
        return std::string { found.error().text() };
    auto notAvailable = std::string { textOf(Missing::NotAvailable) };
    auto const& type = found->type;
    switch (type.kind)
    {
        case TypeKind::Incomplete: return incompleteText(type.whyIncomplete);
        case TypeKind::NullPointer: return std::string { NullText };
        case TypeKind::Unit: return std::string { UnitText };
        case TypeKind::MemberPointer:
        case TypeKind::MethodPointer: return memberPointerText(*found);
        case TypeKind::Array:
        case TypeKind::Structure: {
            // Never the texts of its members, but for the fields of a variant, of which there are a few.
            if (auto const kept = found->place.probe(_context->guest, type.bytes.value_or(1));
                !kept.has_value())
                return std::string { textOf(kept.error()) };
            if (type.kind == TypeKind::Structure)
            {
                auto const holder = holderOf(*found);
                if (!holder.has_value())
                    return holder.error();
                if (!holder->variant.empty())
                    return variantText(*holder, parts);
            }
            return std::string { childCount() == uint64_t { 0 } ? "{}" : MembersText };
        }
        default: break;
    }
    if (!isScalar(type.kind))
        return notAvailable;
    auto const value = found->place.read(_context->guest, found->bits);
    if (!value.has_value())
        return std::string { textOf(value.error()) };
    if (type.kind == TypeKind::Pointer && !value->isZero())
        return pointerText(type, value->low);
    return scalarText(_context->types, type, found->bits, *value).value_or(notAvailable);
}

std::shared_ptr<MemberList const> const& DwarfValue::members(Type const& type)
{
    if (_members == nullptr)
        _members = _context->types.membersOf(type);
    return _members;
}

std::expected<std::shared_ptr<DwarfValue>, std::string> DwarfValue::variantIn(
    Subject const& structure,
    std::expected<std::shared_ptr<VariantPart const>, WhyNoVariant> const& variants) const
{
    auto const unknown = [](WhyNoVariant why) {
        return std::unexpected { std::format("{}: {}", textOf(Missing::NotAvailable), reasonOf(why)) };
    };
    if (!variants.has_value())
        return unknown(variants.error());
    auto value = Wide {};
    if (auto const& discriminant = (*variants)->discriminant(); discriminant.has_value())
    {
        auto const read =
            childAt(structure, discriminant->member)->_place.read(_context->guest, discriminant->form.bits);
        if (!read.has_value())
            return std::unexpected { std::string { textOf(read.error()) } };
        value = *read;
    }
    auto const member = (*variants)->memberFor(value);
    if (!member.has_value())
        return unknown(member.error());
    auto variant = childAt(structure, *member);
    if (variant->_type.kind != TypeKind::Structure)
        return unknown(WhyNoVariant::NotOneMember);
    // rustc numbers the states of an `async fn`, and names their structures alone: `Suspend0`.
    if (std::ranges::all_of(variant->_name, [](char each) { return each >= '0' && each <= '9'; }))
        if (auto const name = nameOf(*variant->_type.actual); !name.empty())
            variant->_name = shownName(name);
    return variant;
}

std::expected<DwarfValue::Holder, std::string> DwarfValue::holderOf(Subject const& structure)
{
    auto const& list = members(structure.type);
    auto plain = Holder { .structure = structure, .list = list };
    if (list->places.size() != 1 || list->extent == MemberList::Extent::Cut)
        return plain;
    auto const only = variantPartAt(structure.type.actual->unit(), list->places.front());
    if (!only.has_value())
        return plain;
    return variantIn(structure, _context->types.variantsOf(*only, structure.type.origin))
        .transform([this](std::shared_ptr<DwarfValue> const& variant) {
            return Holder { .structure = { .type = variant->_type, .place = variant->_place },
                            .list = _context->types.membersOf(variant->_type),
                            .variant = variant->_name };
        });
}

std::string DwarfValue::whyUnknownMembers()
{
    auto const type = subjectType();
    if (type.kind != TypeKind::Structure)
        return {};
    if (members(type)->extent == MemberList::Extent::Cut)
        return std::string { MoreMembersText };
    auto const found = subject();
    if (!found.has_value())
        return {};
    auto share = Types::MostEntries;
    auto seen = std::unordered_set<uint64_t> {};
    return whyUnknownVariant(*found, seen, share);
}

std::string DwarfValue::whyUnknownVariant(Subject const& structure,
                                          std::unordered_set<uint64_t>& seen,
                                          uint32_t& share) const
{
    if (structure.type.kind != TypeKind::Structure || !seen.insert(structure.type.actual->offset()).second)
        return {};
    // memberOf() has not looked at more, either.
    if (seen.size() > Types::MostStructures)
        return std::string { MoreMembersText };
    auto const list = _context->types.membersOf(structure.type, share);
    if (list->extent == MemberList::Extent::Cut)
        return std::string { MoreMembersText };
    for (auto const place: list->places)
    {
        auto const entry = structure.type.actual->unit().entryAt(place);
        auto const isVariant = entry.has_value() && entry->tag() == Tag::VariantPart;
        if (!entry.has_value()
            || (!isVariant
                && ((entry->tag() != Tag::Inheritance && !nameOf(*entry).empty())
                    || !Types::mayHaveMembers(*entry))))
            continue;
        if (isVariant && !mayGoThrough(seen, place))
            return std::string { MoreMembersText };
        auto const inner =
            isVariant ? variantIn(structure, _context->types.variantsOf(*entry, structure.type.origin, share))
                      : childAt(structure, place);
        if (!inner.has_value())
            return inner.error();
        if (auto why = whyUnknownVariant({ .type = (*inner)->_type, .place = (*inner)->_place }, seen, share);
            !why.empty())
            return why;
    }
    return {};
}

ChildCount DwarfValue::childCount()
{
    auto const found = subject();
    if (!found.has_value())
        return 0;
    auto const& type = found->type;
    if (type.kind == TypeKind::Pointer)
    {
        // Nobody has asked for the child yet, so nothing looks for what describes its type.
        auto const address = found->place.read(_context->guest, found->bits);
        return address.has_value() && !address->isZero() && isObject(_context->types.ownTargetOf(type).kind)
                   ? 1
                   : 0;
    }
    if (type.kind != TypeKind::Array && type.kind != TypeKind::Structure)
        return 0;
    if (!found->place.probe(_context->guest, type.bytes.value_or(1)).has_value())
        return 0;
    if (type.kind == TypeKind::Array)
        return type.count;
    return holderOf(*found)
        .transform([](Holder const& holder) {
            return holder.list->places.size() + (holder.list->extent == MemberList::Extent::Cut ? 1 : 0);
        })
        .value_or(0);
}

Children DwarfValue::children(uint64_t first, uint32_t count)
{
    auto page = typedChildren(first, count);
    auto result = Children { .end = page.end };
    result.values.reserve(page.values.size());
    for (auto& child: page.values)
        result.values.emplace_back(std::move(child));
    return result;
}

TypedChildren DwarfValue::typedChildren(uint64_t first, uint32_t count)
{
    auto result = TypedChildren {};
    beginPage();
    auto const found = subject();
    auto const total = childCount().value_or(0);
    if (!found.has_value() || first >= total)
        return result;
    auto const end = first + std::min<uint64_t>({ count, PageSize, total - first });
    result.end = end < total ? WalkEnd::PageFull : WalkEnd::Complete;
    result.values.reserve(static_cast<std::size_t>(end - first));
    auto const& type = found->type;
    auto const targetType = _context->types.targetOf(type);
    // The guest may have changed since the children were counted, and with it the variant.
    auto const holder = type.kind == TypeKind::Structure ? holderOf(*found).value_or(Holder {}) : Holder {};
    for (auto const index: std::views::iota(first, end))
    {
        if (type.kind == TypeKind::Array)
            result.values.push_back(make(std::format("[{}]", index),
                                         targetType,
                                         found->place.within(index * targetType.bytes.value_or(0))));
        else if (type.kind == TypeKind::Pointer)
        {
            // The guest may have changed since the children were counted.
            if (auto pointee = target())
                result.values.push_back(std::move(pointee));
        }
        else if (index < holder.list->places.size())
            result.values.push_back(
                childAt(holder.structure, holder.list->places[static_cast<std::size_t>(index)]));
        else
            result.values.push_back(make(std::string { RestName }, Type {}, Place {}));
    }
    return result;
}

std::shared_ptr<DwarfValue> DwarfValue::childAt(Subject const& structure, uint32_t place) const
{
    auto const found = structure.type.actual->unit().entryAt(place);
    if (!found.has_value() || found->tag() == Tag::VariantPart)
    {
        auto rest = make(std::string { RestName }, Type {}, Place {});
        return found.has_value()
                   ? variantIn(structure, _context->types.variantsOf(*found, structure.type.origin))
                         .value_or(std::move(rest))
                   : rest;
    }
    auto const& entry = *found;
    auto const isStatic =
        entry.tag() == Tag::Variable || hasFlag(entry, At::Declaration) || hasFlag(entry, At::External);
    if (isStatic)
        return staticMember(entry, structure.type.origin);
    auto const type = _context->types.typeOf(entry, structure.type.origin);
    auto name = shownName(nameOf(entry));
    if (name.empty() || entry.tag() == Tag::Inheritance)
    {
        constexpr auto Anonymous = std::string_view { "(anonymous namespace)::" };
        name = _context->types.nameOf(type);
        if (name.starts_with(Anonymous))
            name.erase(0, Anonymous.size());
    }
    auto const bits = numberOf(entry, At::BitSize);
    if (!bits.has_value())
        return make(std::move(name), type, memberPlace(structure, entry, type, std::nullopt));
    // A bit field of more bits than its type has pads: nothing says which of them count.
    if (*bits == 0 || *bits > type.bits)
        return make(std::move(name), type, Place {});
    auto const width = static_cast<uint32_t>(*bits);
    return make(std::move(name), type, memberPlace(structure, entry, type, width), width);
}

std::shared_ptr<DwarfValue> DwarfValue::staticMember(dwarf::Entry const& declaration, Origin origin) const
{
    auto name = shownName(nameOf(declaration));
    auto type = _context->types.typeOf(declaration, origin);
    auto const index = _context->types.names().indexOf(declaration.unit());
    auto const definition = index != nullptr ? index->definitionOf(declaration) : std::nullopt;
    if (definition.has_value())
    {
        // An array may get its bound there, and the unit that defines it surely has the right type.
        type = _context->types.typeOf(*definition);
        auto const location = definition->attribute(At::Location);
        if (location.has_value() && location->has_value())
            if (auto const expression = (*location)->asExpression())
            {
                auto target = DwarfTarget { _context->guest };
                return make(std::move(name),
                            type,
                            Place::of(dwarf::evaluate(*expression,
                                                      definition->unit(),
                                                      std::nullopt,
                                                      target,
                                                      std::nullopt,
                                                      { .bytes = type.bytes.value_or(0) })));
            }
    }
    auto const constant = attributeOf(definition.value_or(declaration), At::ConstValue);
    return make(std::move(name), type, constant.has_value() ? constantPlace(*constant, type) : Place {});
}

Place DwarfValue::memberPlace(Subject const& structure,
                              dwarf::Entry const& member,
                              Type const& type,
                              std::optional<uint32_t> bits) const
{
    auto const location = member.attribute(At::DataMemberLocation);
    if (!location.has_value())
        return {};
    auto offset = uint64_t { 0 };
    if (location->has_value())
    {
        if (auto const number = (*location)->asUnsigned())
            offset = *number;
        else
        {
            // Of a virtual base: the object itself knows, so the expression reads it.
            auto const expression = (*location)->asExpression();
            auto const object = structure.place.address();
            if (!expression.has_value() || !object.has_value())
                return {};
            auto target = DwarfTarget { _context->guest };
            auto const place =
                Place::of(dwarf::evaluate(*expression, member.unit(), std::nullopt, target, object));
            return place.address().has_value() ? place.within(0) : Place {};
        }
    }
    if (!bits.has_value())
        return structure.place.within(offset);
    auto const isTold = [&](At name) {
        auto const attribute = member.attribute(name);
        return !attribute.has_value() || attribute->has_value();
    };
    if (isTold(At::DataBitOffset))
    {
        auto const first = numberOf(member, At::DataBitOffset);
        return first.has_value() ? structure.place.within(offset, *first) : Place {};
    }
    if (!isTold(At::BitOffset))
        return structure.place.within(offset);
    // The older form counts from the highest bit of a unit of the type's size, or of the size it gives.
    auto const unit = numberOf(member, At::ByteSize).value_or(type.bytes.value_or(0));
    auto const fromTop = numberOf(member, At::BitOffset);
    if (!fromTop.has_value() || unit > WasmValueSize || *fromTop > 8 * unit || *bits > (8 * unit) - *fromTop)
        return {};
    return structure.place.within(offset, (8 * unit) - *fromTop - *bits);
}

std::expected<void, SymbolError> DwarfValue::write(std::string_view text)
{
    auto const found = subject();
    if (!found.has_value())
        return std::unexpected { SymbolError { .code = SymbolErrorCode::NotWritable,
                                               .detail = std::string { found.error().explanation() } } };
    // A reference to a function counts as a pointer to it, but refers to the same one for good.
    if (found->type.kind == TypeKind::Pointer && found->type.actual->tag() != Tag::PointerType)
        return std::unexpected { SymbolError { .code = SymbolErrorCode::NotWritable,
                                               .detail = "a reference stays with its function" } };
    return writeScalar(_context->types, _context->guest, found->place, found->type, found->bits, text);
}

SourceLanguage DwarfValue::language()
{
    auto const type = subjectType();
    return type.actual.has_value() ? Names::languageIn(type.actual->unit()) : SourceLanguage::Unknown;
}

std::string DwarfValue::plainTypeName()
{
    auto const type = subjectType();
    if (type.dimension != 0)
        return _context->types.nameOf(type);
    return _context->types.names().typeName(type.actual, DefaultArguments::Shown);
}

std::shared_ptr<DwarfValue> DwarfValue::memberOf(Subject const& structure,
                                                 std::string_view name,
                                                 std::unordered_set<uint64_t>& seen,
                                                 uint32_t& share) const
{
    // One met again was searched before; a structure cannot hold itself, whatever its description says.
    if (structure.type.kind != TypeKind::Structure || !seen.insert(structure.type.actual->offset()).second)
        return nullptr;
    // So many are none that a compiler wrote.
    if (seen.size() > Types::MostStructures)
        return nullptr;
    auto const& unit = structure.type.actual->unit();
    auto const list = _context->types.membersOf(structure.type, share);
    auto const& places = list->places;
    for (auto const place: places)
        if (auto const entry = unit.entryAt(place); entry.has_value() && entry->tag() != Tag::Inheritance
                                                    && entry->tag() != Tag::VariantPart
                                                    && nameOf(*entry) == name)
            return childAt(structure, place);
    // The members of one without a name are those of this structure, so they hide those of the bases. So are
    // the fields of the variant that it has, and only of that one; the variant itself has a name, too.
    for (auto const isBase: { false, true })
        for (auto const place: places)
        {
            auto const entry = unit.entryAt(place);
            if (!entry.has_value() || (entry->tag() == Tag::Inheritance) != isBase
                || (!isBase && !nameOf(*entry).empty()))
                continue;
            auto const isVariant = entry->tag() == Tag::VariantPart;
            if (isVariant ? !mayGoThrough(seen, place) : !Types::mayHaveMembers(*entry))
                continue;
            auto child =
                isVariant
                    ? variantIn(structure, _context->types.variantsOf(*entry, structure.type.origin, share))
                          .value_or(nullptr)
                    : childAt(structure, place);
            if (child == nullptr)
                continue;
            if (auto found = memberOf({ .type = child->_type, .place = child->_place }, name, seen, share))
                return found;
            if (isVariant && child->_name == name)
                return child;
        }
    return nullptr;
}

TypedValuePtr DwarfValue::member(std::string_view name)
{
    auto const found = subject();
    if (!found.has_value() || name.empty())
        return nullptr;
    // Its own share: formatters ask outside of any page, and a member that is there is not to be missed for
    // what other values have read.
    auto share = Types::MostEntries;
    auto seen = std::unordered_set<uint64_t> {};
    return memberOf(*found, name, seen, share);
}

std::vector<TypedValuePtr> DwarfValue::bases()
{
    auto result = std::vector<TypedValuePtr> {};
    auto const found = subject();
    if (!found.has_value() || found->type.kind != TypeKind::Structure)
        return result;
    auto share = Types::MostEntries;
    auto const list = _context->types.membersOf(found->type, share);
    for (auto const place: list->places)
        if (auto const entry = found->type.actual->unit().entryAt(place);
            entry.has_value() && entry->tag() == Tag::Inheritance)
            result.push_back(childAt(*found, place));
    return result;
}

std::string DwarfValue::whyNoTarget() const
{
    auto const found = subject();
    if (!found.has_value())
        return std::string { found.error().text() };
    auto const address = found->place.read(_context->guest, found->bits);
    if (!address.has_value())
        return std::string { textOf(address.error()) };
    return address->isZero() ? std::string { NullText } : std::string {};
}

TypedValuePtr DwarfValue::target()
{
    auto const found = subject();
    if (!found.has_value() || found->type.kind != TypeKind::Pointer)
        return nullptr;
    auto const address = found->place.read(_context->guest, found->bits);
    if (!address.has_value() || address->isZero())
        return nullptr;
    auto const type = _context->types.targetOf(found->type);
    if (!isObject(type.kind))
        return nullptr;
    return make("*", type, Place::at(address->low));
}

TypedValuePtr DwarfValue::element(uint64_t index)
{
    auto const found = subject();
    if (!found.has_value())
        return nullptr;
    auto const type = _context->types.targetOf(found->type);
    if (!type.bytes.has_value() || type.kind == TypeKind::Void)
        return nullptr;
    // An array without a bound goes on as long as the program knows, as what a pointer leads to does.
    auto const isArray = found->type.kind == TypeKind::Array || found->type.kind == TypeKind::Incomplete;
    if (!isArray && found->type.kind != TypeKind::Pointer)
        return nullptr;
    if (found->type.kind == TypeKind::Array && index >= found->type.count.value_or(0))
        return nullptr;
    if (*type.bytes != 0 && index > std::numeric_limits<uint64_t>::max() / *type.bytes)
        return nullptr;
    auto place = found->place;
    if (!isArray)
    {
        auto const address = place.read(_context->guest, found->bits);
        if (!address.has_value() || address->isZero())
            return nullptr;
        place = Place::at(address->low);
    }
    return make(std::format("[{}]", index), type, place.within(index * *type.bytes));
}

TypedValuePtr DwarfValue::objectAt(std::string_view typeName, uint64_t address)
{
    auto const type = subjectType();
    auto const holder = type.actual.has_value() ? type.actual : _type.written;
    if (!holder.has_value())
        return nullptr;
    auto const entry = _context->types.names().typeNamed(holder->unit(), typeName, holder);
    return entry.has_value() ? make("*", _context->types.of(entry, type.origin), Place::at(address))
                             : nullptr;
}

std::vector<std::string> DwarfValue::instancesOf(std::string_view templateName)
{
    auto const type = subjectType();
    return type.actual.has_value() ? _context->types.names().instancesOf(type.actual->unit(), templateName)
                                   : std::vector<std::string> {};
}

std::optional<uint64_t> DwarfValue::typeKey()
{
    auto const type = subjectType();
    // What is found by names from a type depends on how it was reached.
    return type.actual.transform(
        [&](dwarf::Entry const& entry) { return reachedKey(entry.offset(), type.origin); });
}

std::optional<uint64_t> DwarfValue::address()
{
    auto const found = subject();
    return found.has_value() && !_bits.has_value() ? found->place.address() : std::nullopt;
}

std::optional<ValuePlace> DwarfValue::place()
{
    auto const found = subject();
    auto place = found.has_value() ? found->place.identity() : std::nullopt;
    if (place.has_value())
        // One object is the same however it was reached.
        place->type = static_cast<uint32_t>(typeKey().value_or(0));
    return place;
}

std::optional<uint64_t> DwarfValue::byteSize()
{
    return subjectType().bytes;
}

std::optional<Wide> DwarfValue::wholeNumber() const
{
    auto const found = subject();
    if (!found.has_value() || !isScalar(found->type.kind) || found->type.kind == TypeKind::Float)
        return std::nullopt;
    auto const value = found->place.read(_context->guest, found->bits);
    if (!value.has_value())
        return std::nullopt;
    // An unsigned number beyond 127 bits would look negative.
    auto const number = value->extended(found->bits, found->type.signedness);
    auto const looksNegative =
        found->type.signedness == Signedness::Unsigned && number.testBit(Wide::Bits - 1);
    return looksNegative ? std::nullopt : std::optional { number };
}

std::optional<uint64_t> DwarfValue::asUnsigned()
{
    auto const value = wholeNumber();
    return value.has_value() && value->high == 0 ? std::optional { value->low } : std::nullopt;
}

std::optional<int64_t> DwarfValue::asSigned()
{
    auto const value = wholeNumber();
    if (!value.has_value() || value->extended(64, Signedness::Signed) != *value)
        return std::nullopt;
    return static_cast<int64_t>(value->low);
}

namespace
{
    /// A number of a type of up to 32 bits. A bit field that no type is as wide as is an `int` in C.
    [[nodiscard]] AnyNumber narrow(int64_t number, uint64_t bits) noexcept
    {
        switch (bits)
        {
            case 8: return static_cast<int8_t>(number);
            case 16: return static_cast<int16_t>(number);
            default: return static_cast<int32_t>(number);
        }
    }

    [[nodiscard]] AnyNumber narrow(uint64_t number, uint64_t bits) noexcept
    {
        switch (bits)
        {
            case 8: return static_cast<uint8_t>(number);
            case 16: return static_cast<uint16_t>(number);
            case 32: return static_cast<uint32_t>(number);
            default: return static_cast<int32_t>(number);
        }
    }
} // namespace

std::optional<AnyNumber> DwarfValue::number()
{
    auto const found = subject();
    if (!found.has_value())
        return std::nullopt;
    auto const& type = found->type;
    if (type.kind == TypeKind::NullPointer)
        return Address {};
    if (type.kind == TypeKind::Pointer)
        return asUnsigned().transform([](uint64_t address) { return AnyNumber { Address { address } }; });
    if (type.kind == TypeKind::Boolean)
        return wholeNumber().transform([](Wide const& number) { return AnyNumber { !number.isZero() }; });
    if (type.kind == TypeKind::Float)
        return found->place.read(_context->guest, found->bits)
            .transform([&](Wide const& value) { return realNumber(found->bits, value); })
            .value_or(std::nullopt);
    auto const isSigned = type.signedness == Signedness::Signed;
    if (found->bits <= 32)
        return isSigned
                   ? asSigned().transform([&](int64_t number) { return narrow(number, found->bits); })
                   : asUnsigned().transform([&](uint64_t number) { return narrow(number, found->bits); });
    // Of more than 64 bits, what int64_t does not hold may fit without a sign.
    if (isSigned)
        if (auto const number = asSigned())
            return *number;
    return asUnsigned().transform([](uint64_t number) { return AnyNumber { number }; });
}

NumberRole DwarfValue::numberRole()
{
    auto const type = subjectType();
    if (type.kind == TypeKind::Pointer && type.actual.has_value())
        return pointerRoleOf(detail::nameOf(*type.actual));
    return type.kind == TypeKind::Integer && type.bits > 64 ? NumberRole::Wide : NumberRole::Plain;
}

std::optional<QuotedString> DwarfValue::quoted(uint32_t longest)
{
    auto const found = subject();
    if (!found.has_value() || found->type.kind != TypeKind::Pointer)
        return std::nullopt;
    auto const target = _context->types.ownTargetOf(found->type);
    auto const address = asUnsigned();
    if (target.kind != TypeKind::Character || target.textCharacter != TextCharacter::Yes
        || address.value_or(0) == 0)
        return std::nullopt;
    return stringAt(*address, target.bits / 8, longest);
}

Lookup DwarfValue::child(std::string_view name, NameWalk& walk)
{
    if (auto found = childNamed(name))
        return { .value = Value { std::move(found) } };
    auto const type = subjectType();
    // Its elements are called by their numbers alone.
    if (type.kind == TypeKind::Array)
        return {};
    // The names of bases, and what cannot be looked up.
    auto result = IValue::child(name, walk);
    if (!result.value.has_value())
        if (auto why = whyUnknownMembers(); !why.empty())
            return { .certainty = Certainty::Uncertain, .detail = std::move(why) };
    if (!result.value.has_value() && name == "*" && type.kind == TypeKind::Pointer)
        result.detail = whyNoTarget();
    return result;
}

std::optional<Value> DwarfValue::elementAt(int64_t index)
{
    auto found = signedElement(index);
    return found != nullptr ? std::optional { Value { std::move(found) } } : std::nullopt;
}

TypedValuePtr DwarfValue::signedElement(int64_t index)
{
    if (index >= 0)
        return element(static_cast<uint64_t>(index));
    auto const first = isPointer() ? element(0) : nullptr;
    if (first == nullptr)
        return nullptr;
    auto const address = first->address();
    auto const size = first->byteSize();
    if (!address.has_value() || !size.has_value())
        return nullptr;
    // Without overflow for the smallest number, too.
    auto const before = uint64_t { 0 } - static_cast<uint64_t>(index);
    if (*size != 0 && before > *address / *size)
        return nullptr;
    return first->at(*address - (before * *size))->named(std::format("[{}]", index));
}

std::expected<void, Missing> DwarfValue::probe()
{
    auto const found = subject();
    if (!found.has_value())
        return std::unexpected { found.error().why.value_or(Missing::NotAvailable) };
    return found->place.probe(_context->guest, found->type.bytes.value_or(1));
}

TypedValuePtr DwarfValue::at(uint64_t address)
{
    return make(_name, _type, Place::at(address), _bits);
}

TypedValuePtr DwarfValue::named(std::string name)
{
    return make(std::move(name), _type, _place, _bits);
}

} // namespace isoline::symbols::detail
