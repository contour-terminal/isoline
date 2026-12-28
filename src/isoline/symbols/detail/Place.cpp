// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Place.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/Unavailable.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/DwarfTarget.hpp>
#include <isoline/symbols/detail/Wide.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// A reason and its words.
    struct MissingRow
    {
        Missing reason;
        std::string_view text;
        std::string_view explanation {}; ///< explanationOf().
    };

    constexpr auto MissingTable = std::to_array<MissingRow>({
        { .reason = Missing::NotAvailable, .text = "not available" },
        { .reason = Missing::MaybeOverwritten,
          .text = "not available",
          .explanation =
              "it may have been overwritten: the optimiser has written to the place where this one was, "
              "and the debug information does not say what; code compiled with -O0 keeps it" },
        { .reason = Missing::Overwritten,
          .text = "not available",
          .explanation = "it was overwritten: the optimiser has put another value where this one was; code "
                         "compiled with -O0 keeps it" },
        { .reason = Missing::Unjudged,
          .text = "not available",
          .explanation =
              "it may have been overwritten: the optimiser uses a place for several values, and the "
              "function is too large to find out within SymbolOptions::memoryBudget" },
        { .reason = Missing::Untraced,
          .text = "not available",
          .explanation =
              "it may have been overwritten: the optimiser uses a place for several values, and the "
              "variables of this stop have too many places to find out within "
              "SymbolOptions::locationBudget" },
        { .reason = Missing::FrameLost,
          .text = "not available",
          .explanation =
              "it cannot be found: it is in the function's stack frame, and the place that had the "
              "address of that may have been overwritten; code compiled with -O0 keeps it" },
        { .reason = Missing::OutsideMemory, .text = "outside of the memory" },
        { .reason = Missing::NoMemory, .text = "no memory" },
    });
    static_assert(std::ranges::is_sorted(MissingTable, {}, &MissingRow::reason)
                      && MissingTable.size() == std::to_underlying(Missing::NoMemory) + std::size_t { 1 },
                  "MissingTable must hold one row per Missing, at the index of its enumerator");

    /// The bytes that hold one value with 7 bits before it.
    using Buffer = std::array<std::byte, WasmValueSize + 1>;

    /// Copies bits, each from the lowest one of its byte on.
    void copyBits(std::span<std::byte const> from,
                  std::size_t fromBit,
                  std::span<std::byte> into,
                  std::size_t intoBit,
                  std::size_t count) noexcept
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, count))
        {
            auto const source = fromBit + index;
            auto const target = intoBit + index;
            auto const mask = std::byte { 1 } << (target % 8);
            auto const isSet = ((from[source / 8] >> (source % 8)) & std::byte { 1 }) != std::byte { 0 };
            auto& byte = into[target / 8];
            byte = isSet ? byte | mask : byte & ~mask;
        }
    }

    [[nodiscard]] Missing missingOf(ReadError error) noexcept
    {
        return error == ReadError::NoMemory ? Missing::NoMemory : Missing::OutsideMemory;
    }

    /// How many bytes hold bits @p from to @p from + @p count, the first byte being that of @p from.
    [[nodiscard]] constexpr std::size_t bytesFor(uint64_t from, uint32_t count) noexcept
    {
        return static_cast<std::size_t>(((from % 8) + count + 7) / 8);
    }

} // namespace

std::string_view textOf(Missing reason) noexcept
{
    return MissingTable[std::to_underlying(reason)].text;
}

std::string_view explanationOf(Missing reason) noexcept
{
    return MissingTable[std::to_underlying(reason)].explanation;
}

Place Place::at(uint64_t address) noexcept
{
    auto place = Place {};
    place._address = address;
    return place;
}

Place Place::of(dwarf::Location location, std::vector<UnreadPiece> unread)
{
    auto place = Place {};
    if (location.pieces.size() == 1 && location.pieces.front().bitSize == 0
        && location.pieces.front().bitOffset == 0)
        if (auto const* const memory = std::get_if<dwarf::InMemory>(&location.pieces.front().where))
            return at(memory->address);
    if (!unread.empty())
        place._unread = std::make_shared<std::vector<UnreadPiece> const>(std::move(unread));
    place._location = std::make_shared<dwarf::Location const>(std::move(location));
    return place;
}

Place Place::within(uint64_t bytes, uint64_t bits) const
{
    auto place = *this;
    place._extent = Extent::Part;
    if (_address.has_value())
    {
        auto const first = _bitOffset + (bits % 8);
        auto const further = bits / 8;
        auto const room = std::numeric_limits<uint64_t>::max() - *_address;
        if (bytes > room || further > room - bytes || first / 8 > room - bytes - further)
        {
            // Not the same as nowhere: a container whose last element is there has a size that is wrong.
            auto outside = Place {};
            outside._reason = Missing::OutsideMemory;
            return outside;
        }
        place._address = *_address + bytes + further + (first / 8);
        place._bitOffset = first % 8;
        return place;
    }
    if (_location == nullptr)
        return place;
    // A variable in parts is small: no part of one lies so far behind.
    constexpr auto Farthest = uint64_t { 1 } << 32U;
    if (bytes > Farthest || bits > Farthest || _bitOffset > Farthest)
        return {};
    place._bitOffset += (8 * bytes) + bits;
    return place;
}

std::optional<uint64_t> Place::address() const noexcept
{
    return _bitOffset == 0 ? _address : std::nullopt;
}

namespace
{
    ValuePlace::Space placeSpaceOf(dwarf::WasmSpace space) noexcept
    {
        switch (space)
        {
            case dwarf::WasmSpace::Local: return ValuePlace::Space::Local;
            case dwarf::WasmSpace::Global: return ValuePlace::Space::Global;
            case dwarf::WasmSpace::Operand: break;
        }
        return ValuePlace::Space::Operand;
    }
} // namespace

std::optional<ValuePlace> Place::identity() const
{
    auto const parts = segments(1);
    if (!parts.has_value())
        return std::nullopt;
    auto const& first = parts->front();
    // Whole bytes belong to the address, by whatever way it was reached.
    if (auto const* const memory = std::get_if<dwarf::InMemory>(&first.piece.where); memory != nullptr)
        return ValuePlace { .at = memory->address + (first.from / 8), .bit = first.from % 8 };
    if (auto const* const wasm = std::get_if<dwarf::InWasm>(&first.piece.where); wasm != nullptr)
        return ValuePlace { .space = placeSpaceOf(wasm->space), .at = wasm->index, .bit = first.from };
    return std::nullopt;
}

std::expected<std::vector<Place::Segment>, Missing> Place::segments(uint32_t count) const
{
    auto result = std::vector<Segment> {};
    if (_address.has_value())
    {
        result.push_back({ .piece = { .where = dwarf::InMemory { .address = *_address } },
                           .bit = 0,
                           .from = _bitOffset,
                           .to = 0,
                           .count = count });
        return result;
    }
    if (_location == nullptr)
        return std::unexpected { _reason };
    auto begin = uint64_t { 0 }; // Where the piece begins in the variable.
    auto done = uint32_t { 0 };
    for (auto const& piece: _location->pieces)
    {
        if (done == count)
            break;
        auto const wanted = _bitOffset + done;
        auto const end =
            piece.bitSize == 0 ? std::numeric_limits<uint64_t>::max() : begin + uint64_t { piece.bitSize };
        if (wanted < end)
        {
            auto const taken = static_cast<uint32_t>(std::min(uint64_t { count - done }, end - wanted));
            result.push_back({ .piece = piece,
                               .bit = begin,
                               .from = piece.bitOffset + (wanted - begin),
                               .to = done,
                               .count = taken });
            done += taken;
        }
        begin = end;
    }
    if (done != count)
        return std::unexpected { Missing::NotAvailable };
    return result;
}

Missing Place::reasonOf(dwarf::Unavailable const& unavailable, uint64_t bit) const noexcept
{
    if (unavailable.error.has_value())
        return *unavailable.error == dwarf::ReadError::NoMemory ? Missing::NoMemory : Missing::OutsideMemory;
    if (unavailable.why == dwarf::Reason::FrameBaseLost)
        return Missing::FrameLost;
    if (unavailable.why != dwarf::Reason::NotReadable || _unread == nullptr)
        return Missing::NotAvailable;
    auto const found = std::ranges::lower_bound(*_unread, bit, {}, &UnreadPiece::bit);
    return found != _unread->end() && found->bit == bit ? found->why : Missing::NotAvailable;
}

std::expected<Wide, Missing> Place::read(IGuest& guest, uint32_t count) const
{
    auto const parts = segments(count);
    if (!parts.has_value())
        return std::unexpected { parts.error() };
    auto result = std::array<std::byte, WasmValueSize> {};
    for (auto const& part: *parts)
    {
        auto const fromBytes = [&](std::span<std::byte const> bytes) -> std::expected<void, Missing> {
            if (part.from + part.count > 8 * bytes.size())
                return std::unexpected { Missing::NotAvailable };
            copyBits(bytes, static_cast<std::size_t>(part.from), result, part.to, part.count);
            return {};
        };
        auto done = std::expected<void, Missing> { std::unexpect, Missing::NotAvailable };
        // What the value was computed from could not be read.
        if (auto const* const unavailable = std::get_if<dwarf::Unavailable>(&part.piece.where);
            unavailable != nullptr)
            return std::unexpected { reasonOf(*unavailable, part.bit) };
        if (auto const* const memory = std::get_if<dwarf::InMemory>(&part.piece.where))
        {
            auto buffer = Buffer {};
            auto const bytes = std::span { buffer }.first(bytesFor(part.from, part.count));
            auto const further = part.from / 8;
            if (further > std::numeric_limits<uint64_t>::max() - memory->address)
                return std::unexpected { Missing::OutsideMemory };
            done = guest.readMemory(memory->address + further, bytes).transform_error(missingOf);
            if (done.has_value())
                copyBits(bytes, static_cast<std::size_t>(part.from % 8), result, part.to, part.count);
        }
        else if (auto const* const wasm = std::get_if<dwarf::InWasm>(&part.piece.where))
        {
            if (auto const value = guest.readWasm(spaceOf(wasm->space), wasm->index))
                done = fromBytes(std::span { value->bytes }.first(
                    std::min<std::size_t>(value->size, value->bytes.size())));
        }
        else if (auto const* const constant = std::get_if<dwarf::Constant>(&part.piece.where))
            done = fromBytes(std::span { constant->bytes }.first(
                std::min<std::size_t>(constant->size, constant->bytes.size())));
        if (!done.has_value())
            return std::unexpected { done.error() };
    }
    return Wide::of(result);
}

std::expected<void, Missing> Place::probe(IGuest& guest, uint64_t bytes) const
{
    if (_address.has_value())
    {
        auto byte = std::array<std::byte, 1> {};
        if (bytes == 0)
            return {};
        if (bytes - 1 > std::numeric_limits<uint64_t>::max() - *_address)
            return std::unexpected { Missing::OutsideMemory };
        return guest.readMemory(*_address, byte)
            .and_then([&] { return guest.readMemory(*_address + (bytes - 1), byte); })
            .transform_error(missingOf);
    }
    if (_location == nullptr)
        return std::unexpected { _reason };
    // Of the pieces that hold a part of the value alone.
    auto begin = uint64_t { 0 };
    auto reason = Missing::NotAvailable;
    for (auto const& piece: _location->pieces)
    {
        auto const end =
            piece.bitSize == 0 ? std::numeric_limits<uint64_t>::max() : begin + uint64_t { piece.bitSize };
        if (end > _bitOffset && (begin <= _bitOffset || (begin - _bitOffset) / 8 < bytes))
        {
            auto const* const unavailable = std::get_if<dwarf::Unavailable>(&piece.where);
            if (unavailable == nullptr)
                return {};
            // Which memory is not there is for read() to tell.
            if (reason == Missing::NotAvailable && !unavailable->error.has_value())
                reason = reasonOf(*unavailable, begin);
        }
        begin = end;
    }
    return std::unexpected { reason };
}

bool Place::isKept(uint32_t count) const
{
    auto const parts = segments(count);
    return parts.has_value() && std::ranges::all_of(*parts, [](Segment const& part) {
               return std::holds_alternative<dwarf::InMemory>(part.piece.where)
                      || std::holds_alternative<dwarf::InWasm>(part.piece.where);
           });
}

std::expected<void, Missing> Place::write(IGuest& guest, uint32_t count, Wide const& value) const
{
    auto const parts = segments(count);
    if (!parts.has_value())
        return std::unexpected { parts.error() };

    /// A change of a Wasm value or of some bytes, and how to take it back.
    struct Change
    {
        dwarf::Piece piece {};
        uint64_t address = 0; ///< Of bytes in memory.
        std::size_t size = 0; ///< How many bytes, in memory or of the Wasm value.
        Buffer before {};
    };
    auto const bits = value.bytes();
    auto const readInto = [&guest](Change& change) -> std::expected<void, Missing> {
        if (std::holds_alternative<dwarf::InMemory>(change.piece.where))
            return guest.readMemory(change.address, std::span { change.before }.first(change.size))
                .transform_error(missingOf);
        auto const* const wasm = std::get_if<dwarf::InWasm>(&change.piece.where);
        auto const old = wasm != nullptr ? guest.readWasm(spaceOf(wasm->space), wasm->index) : std::nullopt;
        if (!old.has_value() || old->size > old->bytes.size())
            return std::unexpected { Missing::NotAvailable };
        std::ranges::copy(old->bytes, change.before.begin());
        change.size = old->size;
        return {};
    };
    auto const store = [&guest](Change const& change, Buffer const& bytes) -> std::expected<void, Missing> {
        auto const failed = [](WriteError) {
            return Missing::NotAvailable;
        };
        if (std::holds_alternative<dwarf::InMemory>(change.piece.where))
            return guest.writeMemory(change.address, std::span { bytes }.first(change.size))
                .transform_error(failed);
        auto const& wasm = std::get<dwarf::InWasm>(change.piece.where);
        auto whole = WasmBits { .size = static_cast<uint8_t>(change.size) };
        std::ranges::copy(std::span { bytes }.first(whole.bytes.size()), whole.bytes.begin());
        return guest.writeWasm(spaceOf(wasm.space), wasm.index, whole).transform_error(failed);
    };

    // First whether all of it is there, so that nothing is changed if not.
    auto changes = std::vector<Change> {};
    for (auto const& part: *parts)
    {
        auto change = Change { .piece = part.piece };
        if (auto const* const memory = std::get_if<dwarf::InMemory>(&part.piece.where))
        {
            if (part.from / 8 > std::numeric_limits<uint64_t>::max() - memory->address)
                return std::unexpected { Missing::OutsideMemory };
            change.address = memory->address + (part.from / 8);
            change.size = bytesFor(part.from, part.count);
        }
        if (auto const read = readInto(change); !read.has_value())
            return read;
        auto const firstBit =
            std::holds_alternative<dwarf::InMemory>(part.piece.where) ? part.from % 8 : part.from;
        if (firstBit + part.count > 8 * change.size)
            return std::unexpected { Missing::NotAvailable };
        changes.push_back(change);
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, changes.size()))
    {
        auto& change = changes[index];
        auto const& part = (*parts)[index];
        // Read again: two parts may lie in one Wasm value.
        auto stored = readInto(change);
        if (stored.has_value())
        {
            auto after = change.before;
            auto const firstBit =
                std::holds_alternative<dwarf::InMemory>(part.piece.where) ? part.from % 8 : part.from;
            copyBits(bits, part.to, after, static_cast<std::size_t>(firstBit), part.count);
            stored = store(change, after);
        }
        if (stored.has_value())
            continue;
        // What was changed before can be changed back: it was written a moment ago.
        for (auto const& done: changes | std::views::take(index) | std::views::reverse)
            if (!store(done, done.before).has_value())
                break;
        return stored;
    }
    return {};
}

std::optional<uint32_t> Place::wasmBits(IGuest& guest) const
{
    if (_extent == Extent::Part || _location == nullptr || _location->pieces.size() != 1
        || _location->pieces.front().bitSize != 0 || _location->pieces.front().bitOffset != 0)
        return std::nullopt;
    auto const* const wasm = std::get_if<dwarf::InWasm>(&_location->pieces.front().where);
    if (wasm == nullptr)
        return std::nullopt;
    return guest.readWasm(spaceOf(wasm->space), wasm->index).transform([](WasmBits const& value) {
        return uint32_t { value.size } * 8;
    });
}

} // namespace isoline::symbols::detail
