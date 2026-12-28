// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <utility>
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

/// A guest that lets only some locals be written.
class StubbornGuest final: public IGuest
{
  public:
    /// @param mayWrite Says for each write whether it is let, by the number of the local.
    StubbornGuest(FakeGuest& guest, std::function<bool(uint32_t)> mayWrite):
        _guest { &guest }, _mayWrite { std::move(mayWrite) }
    {
    }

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
        if (!_mayWrite(index))
            return std::unexpected { WriteError::NotWritable };
        return _guest->writeWasm(space, index, value);
    }

    [[nodiscard]] std::optional<uint64_t> functionAt(uint64_t tableIndex) override
    {
        return _guest->functionAt(tableIndex);
    }

  private:
    FakeGuest* _guest;
    std::function<bool(uint32_t)> _mayWrite;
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
    auto const value = Wide { .low = 11 | (uint64_t { 12 } << 32U), .high = 13 };
    // What was changed before is changed back, whichever is the one that cannot be.
    for (auto const constant: { 0U, 1U, 2U, 3U })
    {
        CAPTURE(constant);
        auto guest = FakeGuest {};
        for (auto const index: { 0U, 1U, 2U })
            guest.setLocal(index, index + 1, 4);
        auto stubborn = StubbornGuest { guest, [=](uint32_t index) { return index != constant; } };
        auto const isWritten = constant == 3;
        CHECK(place.write(stubborn, 96, value).has_value() == isWritten);
        for (auto const index: { 0U, 1U, 2U })
            CHECK(guest.local(index) == index + (isWritten ? 11 : 1));
    }
}

TEST_CASE("Place.theWayBackMayFail", "[symbols]")
{
    // The same local twice, which the guest writes once: nothing is left but to say that it failed.
    auto guest = FakeGuest {};
    guest.setLocal(0, 1, 4);
    auto writes = 0;
    auto once = StubbornGuest { guest, [&](uint32_t) { return ++writes == 1; } };
    auto const place = Place::of({ .pieces = { { .where = local(0), .bitSize = 16 },
                                               { .where = local(0), .bitSize = 16, .bitOffset = 16 } } });
    CHECK(reasonOf(place.write(once, 32, { .low = 0x20003 })) == Missing::NotAvailable);
    CHECK(guest.local(0) == 3);
}

TEST_CASE("Place.wasmBits", "[symbols]")
{
    auto guest = FakeGuest {};
    guest.setLocal(0, 7, 4);
    CHECK(inOne({ .where = local(0) }).wasmBits(guest) == 32);
    CHECK(inOne({ .where = local(1) }).wasmBits(guest) == std::nullopt);
    CHECK(inOne({ .where = local(0) }).within(1).wasmBits(guest) == std::nullopt);
    // Only a part of the local.
    CHECK(inOne({ .where = local(0), .bitSize = 16 }).wasmBits(guest) == std::nullopt);
    CHECK(inOne({ .where = local(0), .bitOffset = 16 }).wasmBits(guest) == std::nullopt);
    CHECK(inOne({ .where = dwarf::Constant { .bytes = {}, .size = 4 } }).wasmBits(guest) == std::nullopt);
    CHECK(Place::at(0).wasmBits(guest) == std::nullopt);
}

TEST_CASE("Place.identity", "[symbols]")
{
    // One of the machine's values is told apart by its kind, its number and its bit.
    using Space = ValuePlace::Space;
    for (auto const& [space, expected]: { std::pair { dwarf::WasmSpace::Local, Space::Local },
                                          std::pair { dwarf::WasmSpace::Global, Space::Global },
                                          std::pair { dwarf::WasmSpace::Operand, Space::Operand } })
        CHECK(inOne({ .where = dwarf::InWasm { .space = space, .index = 3 } }).identity()
              == ValuePlace { .space = expected, .at = 3 });
    CHECK(inOne({ .where = dwarf::Constant { .bytes = {}, .size = 4 } }).identity() == std::nullopt);
}

TEST_CASE("Place.withinWhatIsAtTheEnd", "[symbols]")
{
    auto guest = FakeGuest {};
    // The bytes, the whole bytes of the bits, and the bit that both begin at each lead beyond the memory.
    auto const nearlyLast = Place::at(LastAddress - 4);
    CHECK(nearlyLast.within(4).address() == LastAddress);
    CHECK(nearlyLast.within(2, 16).address() == LastAddress);
    for (auto const& beyond:
         { nearlyLast.within(5), nearlyLast.within(2, 32), Place::at(LastAddress).within(0, 7).within(0, 1) })
        CHECK(reasonOf(beyond.read(guest, 8)) == Missing::OutsideMemory);
    // No variable in a local reaches this far.
    auto const far = inOne({ .where = local(0) }).within(uint64_t { 1 } << 32U);
    CHECK(reasonOf(far.within(1).read(guest, 8)) == Missing::NotAvailable);
}

TEST_CASE("Place.whatBeginsWithinItsByteHasNoAddress", "[symbols]")
{
    CHECK(inOne({ .where = dwarf::InMemory { .address = 0x40 } }).address() == 0x40);
    CHECK_FALSE(
        inOne({ .where = dwarf::InMemory { .address = 0x40 }, .bitOffset = 4 }).address().has_value());
}
