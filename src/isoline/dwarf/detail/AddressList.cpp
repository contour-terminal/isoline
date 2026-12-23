// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/detail/AddressList.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <utility>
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

    /// Reads the list @p attribute gives.
    [[nodiscard]] Expected<void> readList(Attribute const& attribute, RangeCollector& collector)
    {
        auto const& unit = attribute.unit();
        auto cursor = attribute.asOffset().and_then(
            [&unit](uint64_t offset) { return AddressListCursor::of(unit, ListKind::Ranges, offset); });
        if (!cursor.has_value())
            return std::unexpected { cursor.error() };
        while (true)
        {
            auto const entry = cursor->next();
            if (!entry.has_value())
                return std::unexpected { entry.error() };
            // The end counts as read: a list may hold nothing else, and be named by every function.
            if (auto const added = collector.add(entry->value_or(ListEntry {}), unit); !added.has_value())
                return added;
            if (!entry->has_value())
                return {};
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
    return unit.baseAddress().transform(
        [&](uint64_t base) { return AddressListCursor { unit, list, *reader, base }; });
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

void join(std::vector<AddressRange>& ranges)
{
    // In WebAssembly the size of a function stands before it, in 1 to 3 bytes. A function between two others
    // takes 4 at least: its size, the count of its locals, its end, and the size of the next one.
    constexpr auto Gap = uint64_t { 3 };
    std::ranges::sort(ranges, {}, &AddressRange::begin);
    auto last = ranges.begin();
    for (auto const& range: ranges)
    {
        if (range.begin <= last->end || range.begin - last->end <= Gap)
            last->end = std::max(last->end, range.end);
        else
            *++last = range;
    }
    if (!ranges.empty())
        ranges.erase(last + 1, ranges.end());
}

std::unexpected<Error> RangeCollector::refuse(Unit const& unit) noexcept
{
    _isFull = true;
    return std::unexpected { Error {
        .code = ErrorCode::LimitReached, .section = SectionId::Info, .offset = unit.offset() } };
}

void RangeCollector::joinAll()
{
    _joinedRanges += _ranges.size();
    join(_ranges);
}

Expected<void> RangeCollector::add(ListEntry const& entry, Unit const& unit)
{
    if (_isFull || _read == 0)
        return refuse(unit);
    --_read;
    if (entry.kind != ListEntryKind::Range)
        return {};
    _ranges.push_back(entry.range);
    if (_joining == Joining::Yes)
    {
        // Joined at twice the limit alone, and refused where that leaves more than the limit: so as many
        // ranges as may be kept are read between two joins, whatever they are, and the work grows with what
        // is read.
        if (_ranges.size() <= 2 * std::size_t { _kept })
            return {};
        joinAll();
    }
    if (_ranges.size() > _kept)
        return refuse(unit);
    return {};
}

Expected<std::vector<AddressRange>> RangeCollector::take(Unit const& unit)
{
    if (_joining == Joining::Yes)
        joinAll();
    if (_isFull || _ranges.size() > _kept)
        return refuse(unit);
    _kept -= static_cast<uint32_t>(_ranges.size());
    return std::exchange(_ranges, {});
}

Expected<void> readRanges(Entry const& entry, RangeCollector& collector)
{
    auto const code = readCode(entry);
    if (!code.has_value())
        return std::unexpected { code.error() };
    if (code->list.has_value())
        return readList(*code->list, collector);
    if (!code->low.has_value() || !code->high.has_value())
        return {};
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
    return range.and_then([&](ListEntry const& read) { return collector.add(read, entry.unit()); });
}

} // namespace isoline::dwarf::detail
