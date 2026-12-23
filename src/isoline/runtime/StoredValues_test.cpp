// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>

#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/runtime/StoredValues.hpp>

using isoline::garbagecollection::MaxHeapBytes;
using isoline::garbagecollection::StorageKind;
using isoline::garbagecollection::StorageTypeTable;
using isoline::runtime::arrayLengthOf;
using isoline::runtime::convertLittleEndian;
using isoline::runtime::copiesAsBytes;

namespace
{

/// The bytes 0 to 7: one element of 8 bytes, two of 4, four of 2 or eight of 1.
constexpr auto Ascending = std::array { std::byte { 0 }, std::byte { 1 }, std::byte { 2 }, std::byte { 3 },
                                        std::byte { 4 }, std::byte { 5 }, std::byte { 6 }, std::byte { 7 } };

} // namespace

TEST_CASE("StoredValues.copiesAsBytesEveryNumber")
{
    for (auto const& row: StorageTypeTable)
    {
        CAPTURE(row.kind);
        CHECK(copiesAsBytes(row.kind) == (row.kind != StorageKind::V128 && row.kind != StorageKind::Ref));
    }
}

TEST_CASE("StoredValues.convertLittleEndianReversesEachElementOnABigEndianHost")
{
    for (auto const elementBytes: { 1U, 2U, 4U, 8U })
    {
        CAPTURE(elementBytes);
        auto bytes = Ascending;
        convertLittleEndian<std::endian::little>(bytes, elementBytes);
        CHECK(bytes == Ascending);

        convertLittleEndian<std::endian::big>(bytes, elementBytes);
        for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
        {
            // Byte i of an element trades places with its byte (size - 1 - i).
            auto const place = index % elementBytes;
            CHECK(bytes.at(index) == Ascending.at(index - place + (elementBytes - 1 - place)));
        }

        convertLittleEndian<std::endian::big>(bytes, elementBytes);
        CHECK(bytes == Ascending);
    }
}

TEST_CASE("StoredValues.arrayLengthOfNeverTruncates")
{
    // 2^32 bytes and more are refused at the widest limit, where a length cut to 32 bits would be a small
    // one.
    constexpr auto Header = uint64_t { isoline::garbagecollection::ArrayHeaderBytes };
    CHECK(arrayLengthOf(uint64_t { 1 } << 32U, 1, MaxHeapBytes) == std::nullopt);
    CHECK(arrayLengthOf((uint64_t { 1 } << 32U) + 1, 1, MaxHeapBytes) == std::nullopt);
    CHECK(arrayLengthOf((uint64_t { 1 } << 35U) + 8, 8, MaxHeapBytes) == std::nullopt);
    CHECK(arrayLengthOf(UINT64_MAX, 1, MaxHeapBytes) == std::nullopt);
    // The largest array the limit admits, and the first it does not.
    CHECK(arrayLengthOf(MaxHeapBytes - Header, 1, MaxHeapBytes) == MaxHeapBytes - Header);
    CHECK(arrayLengthOf(MaxHeapBytes - Header + 1, 1, MaxHeapBytes) == std::nullopt);
    CHECK(arrayLengthOf(48, 4, 64) == 12U);
    CHECK(arrayLengthOf(49, 1, 64) == std::nullopt);
    CHECK(arrayLengthOf(0, 1, Header) == 0U);
    CHECK(arrayLengthOf(0, 1, Header - 1) == std::nullopt);
}

TEST_CASE("StoredValues.convertLittleEndianTakesNoElements")
{
    convertLittleEndian<std::endian::big>(std::span<std::byte> {}, 4);
    SUCCEED("no element is read");
}
