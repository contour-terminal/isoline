// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include <isoline/dwarf/Expression.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/Wide.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>

using namespace isoline::symbols;
using detail::Missing;
using detail::Place;
using detail::Wide;
using isoline::symbols::testing::FakeGuest;
namespace dwarf = isoline::dwarf;

namespace
{

constexpr auto LastAddress = std::numeric_limits<uint64_t>::max();

/// A variable in one piece.
[[nodiscard]] Place inOne(dwarf::Piece const& piece)
{
    return Place::of({ .pieces = { piece } });
}

/// What is in a local.
[[nodiscard]] dwarf::InWasm local(uint32_t index)
{
    return { .space = dwarf::WasmSpace::Local, .index = index };
}

/// Why something cannot be done; nothing if it can.
template <typename T>
[[nodiscard]] std::optional<Missing> reasonOf(std::expected<T, Missing> const& result)
{
    return result.has_value() ? std::nullopt : std::optional { result.error() };
}

/// A guest that lets a number of Wasm values be written, and no more.
class TiringGuest final: public IGuest
{
  public:
    TiringGuest(FakeGuest& guest, uint32_t writes): _guest { &guest }, _writes { writes } {}

    [[nodiscard]] std::expected<void, ReadError> readMemory(uint64_t address,
                                                            std::span<std::byte> into) override
    {
        return _guest->readMemory(address, into);
    }

    [[nodiscard]] std::optional<WasmBits> readWasm(WasmSpace space, uint32_t index) override
    {
        return _guest->readWasm(space, index);
    }

    [[nodiscard]] std::expected<void, WriteError> writeMemory(uint64_t address,
                                                              std::span<std::byte const> from) override
    {
        return _guest->writeMemory(address, from);
    }

    [[nodiscard]] std::expected<void, WriteError> writeWasm(WasmSpace space,
                                                            uint32_t index,
                                                            WasmBits const& value) override
    {
        if (_writes == 0)
            return std::unexpected { WriteError::NotWritable };
        --_writes;
        return _guest->writeWasm(space, index, value);
    }

    [[nodiscard]] std::optional<uint64_t> functionAt(uint64_t tableIndex) override
    {
        return _guest->functionAt(tableIndex);
    }

  private:
    FakeGuest* _guest;
    uint32_t _writes;
};

} // namespace

TEST_CASE("Place.nowhere", "[symbols]")
{
    auto guest = FakeGuest {};
    // A part of what is nowhere is nowhere, and so is one far behind a variable that is no memory.
    for (auto const& place: { Place {},
                              Place {}.within(4),
                              inOne({ .where = local(0) }).within(uint64_t { 1 } << 33U),
                              inOne({ .where = local(0) }).within(0, uint64_t { 1 } << 33U) })
    {
        CHECK(reasonOf(place.read(guest, 8)) == Missing::NotAvailable);
        CHECK(reasonOf(place.write(guest, 8, {})) == Missing::NotAvailable);
        CHECK(reasonOf(place.probe(guest, 1)) == Missing::NotAvailable);
        CHECK_FALSE(place.isKept(8));
        CHECK_FALSE(place.wasmBits(guest).has_value());
    }
}

TEST_CASE("Place.beyondTheLastAddress", "[symbols]")
{
    auto guest = FakeGuest {};
    auto const place =
        inOne({ .where = dwarf::InMemory { .address = LastAddress }, .bitSize = 32, .bitOffset = 16 });
    CHECK(reasonOf(place.read(guest, 32)) == Missing::OutsideMemory);
    CHECK(reasonOf(place.write(guest, 32, {})) == Missing::OutsideMemory);
}

TEST_CASE("Place.whatCannotBeWritten", "[symbols]")
{
    auto guest = FakeGuest { 0x100 };
    guest.setLocal(0, 7, 4);
    struct Row
    {
        dwarf::Piece piece;
        Missing why;
    };
    auto const rows = std::vector<Row> {
        { { .where = dwarf::Constant { .bytes = {}, .size = 8 } }, Missing::NotAvailable },
        { { .where = dwarf::Unavailable {} }, Missing::NotAvailable },
        { { .where = local(1) }, Missing::NotAvailable },
        { { .where = dwarf::InMemory { .address = 0xfe }, .bitSize = 64 }, Missing::OutsideMemory },
        // The local has 32 bits only.
        { { .where = local(0), .bitSize = 64 }, Missing::NotAvailable },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.piece.where.index(), row.piece.bitSize);
        CHECK(reasonOf(inOne(row.piece).write(guest, 64, { .low = 1 })) == row.why);
        CHECK(guest.local(0) == 7);
    }
}

TEST_CASE("Place.aWriteThatFailsHalfway", "[symbols]")
{
    auto const place = Place::of({ .pieces = { { .where = local(0), .bitSize = 32 },
                                               { .where = local(1), .bitSize = 32 },
                                               { .where = local(2), .bitSize = 32 } } });
    struct Row
    {
        uint32_t writes; ///< How many the guest lets.
        uint64_t first;  ///< What is in the locals afterwards.
        uint64_t second;
        uint64_t third;
    };
    // What was changed is changed back as far as the guest lets.
    for (auto const& row:
         { Row { 0, 1, 2, 3 }, Row { 1, 11, 2, 3 }, Row { 2, 11, 12, 3 }, Row { 3, 11, 12, 13 } })
    {
        CAPTURE(row.writes);
        auto guest = FakeGuest {};
        for (auto const index: { 0U, 1U, 2U })
            guest.setLocal(index, index + 1, 4);
        auto tiring = TiringGuest { guest, row.writes };
        auto const value = Wide { .low = 11 | (uint64_t { 12 } << 32U), .high = 13 };
        CHECK(place.write(tiring, 96, value).has_value() == (row.writes == 3));
        CHECK(guest.local(0) == row.first);
        CHECK(guest.local(1) == row.second);
        CHECK(guest.local(2) == row.third);
    }
}

TEST_CASE("Place.wasmBits", "[symbols]")
{
    auto guest = FakeGuest {};
    guest.setLocal(0, 7, 4);
    CHECK(inOne({ .where = local(0) }).wasmBits(guest) == 32);
    CHECK(inOne({ .where = local(1) }).wasmBits(guest) == std::nullopt);
    CHECK(inOne({ .where = local(0) }).within(1).wasmBits(guest) == std::nullopt);
    CHECK(inOne({ .where = dwarf::Constant { .bytes = {}, .size = 4 } }).wasmBits(guest) == std::nullopt);
    CHECK(Place::at(0).wasmBits(guest) == std::nullopt);
}
