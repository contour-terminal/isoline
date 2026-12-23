// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/detail/AddressList.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/detail/Forms.hpp>

namespace isoline::dwarf::detail
{

namespace
{

    /// The version whose lists have sections of their own.
    constexpr auto IndexedListsVersion = uint16_t { 5 };

    /// How an entry of a version 5 list is written, behind its first byte.
    enum class EntryShape : uint8_t
    {
        End,
        BaseIndex,     ///< The number of the new base.
        IndexPair,     ///< The numbers of both addresses.
        IndexLength,   ///< The number of the first address, and a length.
        OffsetPair,    ///< Two offsets from the base.
        Default,       ///< No address at all.
        Base,          ///< The new base.
        AddressPair,   ///< Both addresses.
        AddressLength, ///< The first address, and a length.
    };

    /// The shapes by the entry's first byte (DW_RLE_*).
    constexpr auto RangeShapes = std::array {
        EntryShape::End,        EntryShape::BaseIndex, EntryShape::IndexPair,   EntryShape::IndexLength,
        EntryShape::OffsetPair, EntryShape::Base,      EntryShape::AddressPair, EntryShape::AddressLength,
    };

    /// The shapes by the entry's first byte (DW_LLE_*).
    constexpr auto LocationShapes = std::array {
        EntryShape::End,         EntryShape::BaseIndex,   EntryShape::IndexPair,
        EntryShape::IndexLength, EntryShape::OffsetPair,  EntryShape::Default,
        EntryShape::Base,        EntryShape::AddressPair, EntryShape::AddressLength,
    };

    /// The section the lists of a unit of @p version are in.
    [[nodiscard]] SectionId sectionOf(ListKind list, uint16_t version) noexcept
    {
        if (version >= IndexedListsVersion)
            return list == ListKind::Ranges ? SectionId::RngLists : SectionId::LocLists;
        return list == ListKind::Ranges ? SectionId::Ranges : SectionId::Loc;
    }

    /// The largest address of a size.
    [[nodiscard]] uint64_t lastAddress(uint8_t addressSize) noexcept
    {
        return addressSize == sizeof(uint32_t) ? std::numeric_limits<uint32_t>::max()
                                               : std::numeric_limits<uint64_t>::max();
    }

    /// The entry of a range: nothing for one that is empty, dead or ends beyond the address space.
    [[nodiscard]] ListEntry entryOf(AddressRange const& range, uint8_t addressSize) noexcept
    {
        // The end may lie one behind the last address.
        if (range.begin >= range.end || isDeadAddress(range.begin, addressSize)
            || range.end - 1 > lastAddress(addressSize))
            return {};
        return { .kind = ListEntryKind::Range, .range = range };
    }

    /// The entry of the range from @p begin over @p length bytes.
    [[nodiscard]] ListEntry entryOf(uint64_t begin, uint64_t length, uint8_t addressSize) noexcept
    {
        if (length > std::numeric_limits<uint64_t>::max() - begin)
            return {};
        return entryOf(AddressRange { .begin = begin, .end = begin + length }, addressSize);
    }

    /// Reads two values and makes one of them.
    template <typename First, typename Second, typename Make>
    [[nodiscard]] Expected<ListEntry> readBoth(First const& first, Second const& second, Make const& make)
    {
        return first().and_then([&](uint64_t one) {
            return second().transform([&](uint64_t other) -> ListEntry { return make(one, other); });
        });
    }

    /// The address @p attribute gives, 0 without one.
    [[nodiscard]] Expected<uint64_t> addressOrZero(Expected<std::optional<Attribute>> const& attribute)
    {
        return attribute.and_then([](std::optional<Attribute> const& found) -> Expected<uint64_t> {
            return found.has_value() ? found->asAddress() : 0;
        });
    }

    /// Whether @p form writes an address, so that DW_AT_high_pc is one and not a length.
    [[nodiscard]] bool isAddress(Form form) noexcept
    {
        auto const* const row = rowOf(form);
        return row != nullptr && (row->kind == ValueKind::Address || row->kind == ValueKind::AddressIndex);
    }

    /// The attributes that say where an entry's code is.
    struct CodeAttributes
    {
        std::optional<Attribute> list {}; ///< DW_AT_ranges.
        std::optional<Attribute> low {};  ///< DW_AT_low_pc.
        std::optional<Attribute> high {}; ///< DW_AT_high_pc.
    };

    /// Finds them, in one pass over the entry.
    [[nodiscard]] Expected<CodeAttributes> readCode(Entry const& entry)
    {
        auto code = CodeAttributes {};
        auto cursor = entry.attributes();
        while (true)
        {
            auto const attribute = cursor.next();
            if (!attribute.has_value())
                return std::unexpected { attribute.error() };
            if (!attribute->has_value())
                return code;
            switch ((*attribute)->name())
            {
                case At::Ranges: code.list = *attribute; break;
                case At::LowPc: code.low = *attribute; break;
                case At::HighPc: code.high = *attribute; break;
                default: break;
            }
        }
    }

    /// Adds what @p entry of a list of @p unit gives to @p ranges, and takes it from @p budget.
    [[nodiscard]] Expected<void> keep(ListEntry const& entry,
                                      std::vector<AddressRange>& ranges,
                                      RangeBudget& budget,
                                      Unit const& unit)
    {
        auto const isKept = entry.kind == ListEntryKind::Range;
        if (budget.read == 0 || (isKept && budget.kept == 0))
            return std::unexpected { Error {
                .code = ErrorCode::LimitReached, .section = SectionId::Info, .offset = unit.offset() } };
        --budget.read;
        if (isKept)
        {
            --budget.kept;
            ranges.push_back(entry.range);
        }
        return {};
    }

    /// The ranges of the list @p attribute gives.
    [[nodiscard]] Expected<std::vector<AddressRange>> readList(Attribute const& attribute,
                                                               RangeBudget& budget)
    {
        auto const& unit = attribute.unit();
        auto cursor = attribute.asOffset().and_then(
            [&unit](uint64_t offset) { return AddressListCursor::of(unit, ListKind::Ranges, offset); });
        if (!cursor.has_value())
            return std::unexpected { cursor.error() };
        auto ranges = std::vector<AddressRange> {};
        while (true)
        {
            auto const entry = cursor->next();
            if (!entry.has_value())
                return std::unexpected { entry.error() };
            if (!entry->has_value())
                return ranges;
            if (auto const kept = keep(**entry, ranges, budget, unit); !kept.has_value())
                return std::unexpected { kept.error() };
        }
    }

} // namespace

Expected<AddressListCursor> AddressListCursor::of(Unit const& unit, ListKind list, uint64_t offset)
{
    auto const section = sectionOf(list, unit.version());
    auto const reader = unit.reader(section, offset);
    if (!reader.has_value())
        return std::unexpected { reader.error() };
    // Offsets count from the unit's own address until the list gives another base.
    return unit.root()
        .and_then([](Entry const& root) { return addressOrZero(root.attribute(At::LowPc)); })
        .transform([&](uint64_t base) { return AddressListCursor { unit, list, *reader, base }; });
}

Expected<std::optional<ListEntry>> AddressListCursor::next()
{
    return _unit->version() >= IndexedListsVersion ? nextOfVersion5() : nextOfVersion4();
}

Expected<uint64_t> AddressListCursor::readAddress()
{
    return _reader.readWord(_unit->addressSize());
}

Expected<uint64_t> AddressListCursor::readIndexedAddress()
{
    return _reader.readUleb().and_then([this](uint64_t index) { return _unit->addressAt(index); });
}

ListEntry AddressListCursor::fromBase(AddressRange const& offsets) const noexcept
{
    constexpr auto Most = std::numeric_limits<uint64_t>::max();
    // A dead start may stand in place of an offset too, where a linker resolved one.
    if (isDeadAddress(_base, _unit->addressSize()) || isDeadAddress(offsets.begin, _unit->addressSize())
        || offsets.begin > Most - _base || offsets.end > Most - _base)
        return {};
    return entryOf(AddressRange { .begin = _base + offsets.begin, .end = _base + offsets.end },
                   _unit->addressSize());
}

Expected<std::optional<ListEntry>> AddressListCursor::complete(ListEntry entry)
{
    if (_list == ListKind::Ranges)
        return entry;
    // Version 4 writes the length of an expression in 2 bytes.
    auto const length = _unit->version() >= IndexedListsVersion
                            ? _reader.readUleb()
                            : _reader.readU16().transform([](uint16_t bytes) { return uint64_t { bytes }; });
    return length.and_then([this](uint64_t bytes) { return _reader.readBytes(bytes); })
        .transform([&entry](std::span<std::byte const> expression) -> std::optional<ListEntry> {
            entry.expression = expression;
            return entry;
        });
}

Expected<std::optional<ListEntry>> AddressListCursor::nextOfVersion4()
{
    auto const begin = readAddress();
    if (!begin.has_value())
        return std::unexpected { begin.error() };
    auto const end = readAddress();
    if (!end.has_value())
        return std::unexpected { end.error() };
    if (*begin == 0 && *end == 0)
        return std::nullopt;
    if (*begin == lastAddress(_unit->addressSize()))
    {
        _base = *end;
        return ListEntry {};
    }
    return complete(fromBase({ .begin = *begin, .end = *end }));
}

Expected<std::optional<ListEntry>> AddressListCursor::nextOfVersion5()
{
    auto const start = _reader.offset();
    auto const code = _reader.readU8();
    if (!code.has_value())
        return std::unexpected { code.error() };
    auto const shapes = _list == ListKind::Ranges ? std::span<EntryShape const> { RangeShapes }
                                                  : std::span<EntryShape const> { LocationShapes };
    if (*code >= shapes.size())
        return std::unexpected { Error {
            .code = ErrorCode::BadForm, .section = _reader.section(), .offset = start } };

    auto const address = [this] {
        return readAddress();
    };
    auto const indexed = [this] {
        return readIndexedAddress();
    };
    auto const number = [this] {
        return _reader.readUleb();
    };
    auto const setBase = [this](uint64_t base) -> std::optional<ListEntry> {
        _base = base;
        return ListEntry {};
    };
    auto const fromPair = [this](uint64_t begin, uint64_t end) {
        return entryOf(AddressRange { .begin = begin, .end = end }, _unit->addressSize());
    };
    auto const fromLength = [this](uint64_t begin, uint64_t length) {
        return entryOf(begin, length, _unit->addressSize());
    };
    auto const fromOffsets = [this](uint64_t begin, uint64_t end) {
        return fromBase({ .begin = begin, .end = end });
    };
    auto entry = Expected<ListEntry> {};
    switch (shapes[*code])
    {
        case EntryShape::End: return std::nullopt;
        case EntryShape::BaseIndex: return readIndexedAddress().transform(setBase);
        case EntryShape::Base: return readAddress().transform(setBase);
        case EntryShape::IndexPair: entry = readBoth(indexed, indexed, fromPair); break;
        case EntryShape::IndexLength: entry = readBoth(indexed, number, fromLength); break;
        case EntryShape::OffsetPair: entry = readBoth(number, number, fromOffsets); break;
        case EntryShape::Default: entry = ListEntry { .kind = ListEntryKind::Default }; break;
        case EntryShape::AddressPair: entry = readBoth(address, address, fromPair); break;
        case EntryShape::AddressLength: entry = readBoth(address, number, fromLength); break;
    }
    return entry.and_then([this](ListEntry const& read) { return complete(read); });
}

Expected<std::vector<AddressRange>> readRanges(Entry const& entry, RangeBudget& budget)
{
    auto const code = readCode(entry);
    if (!code.has_value())
        return std::unexpected { code.error() };
    if (code->list.has_value())
        return readList(*code->list, budget);
    if (!code->low.has_value() || !code->high.has_value())
        return std::vector<AddressRange> {};
    auto const begin = code->low->asAddress();
    if (!begin.has_value())
        return std::unexpected { begin.error() };
    auto const addressSize = entry.unit().addressSize();
    auto const range = isAddress(code->high->form())
                           ? code->high->asAddress().transform([&](uint64_t end) {
                                 return entryOf(AddressRange { .begin = *begin, .end = end }, addressSize);
                             })
                           : code->high->asUnsigned().transform(
                                 [&](uint64_t length) { return entryOf(*begin, length, addressSize); });
    if (!range.has_value())
        return std::unexpected { range.error() };
    auto ranges = std::vector<AddressRange> {};
    if (auto const kept = keep(*range, ranges, budget, entry.unit()); !kept.has_value())
        return std::unexpected { kept.error() };
    return ranges;
}

} // namespace isoline::dwarf::detail
