// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <utility>

#include <isoline/runtime/MemoryLayoutTable.hpp>

using isoline::runtime::layoutOf;
using isoline::runtime::LayoutRow;
using isoline::runtime::MemoryLayout;
using isoline::runtime::MemoryLayoutTable;

namespace
{

constexpr auto KiB = uint64_t { 1 } << 10;
constexpr auto MiB = uint64_t { 1 } << 20;
constexpr auto GiB = uint64_t { 1 } << 30;

/// One expectation of layoutOf(): a row, a memory cap and a page size, and the layout P7 published for them.
struct LayoutCase
{
    LayoutRow row = LayoutRow::WasmtimeParity; ///< The published row.
    uint64_t maxMemoryBytes = 0;               ///< The embedder's memory cap.
    uint64_t pageSize = 0;                     ///< The system's page size.
    MemoryLayout expected {};                  ///< The layout.
};

/// Every row at 4 KiB, 16 KiB and 64 KiB pages: parity ignores the cap and the page; Capped reserves the cap,
/// rounded up to whole pages, and both guard 32 MiB.
constexpr auto LayoutCases = std::to_array<LayoutCase>({
    { LayoutRow::WasmtimeParity, 32 * MiB, 4 * KiB, { .reservationBytes = 4 * GiB, .guardBytes = 32 * MiB } },
    { LayoutRow::WasmtimeParity, MiB + 1, 16 * KiB, { .reservationBytes = 4 * GiB, .guardBytes = 32 * MiB } },
    { LayoutRow::WasmtimeParity, 0, 64 * KiB, { .reservationBytes = 4 * GiB, .guardBytes = 32 * MiB } },
    { LayoutRow::Capped, 32 * MiB, 4 * KiB, { .reservationBytes = 32 * MiB, .guardBytes = 32 * MiB } },
    { LayoutRow::Capped, MiB + 1, 4 * KiB, { .reservationBytes = MiB + (4 * KiB), .guardBytes = 32 * MiB } },
    { LayoutRow::Capped,
      MiB + 1,
      16 * KiB,
      { .reservationBytes = MiB + (16 * KiB), .guardBytes = 32 * MiB } },
    { LayoutRow::Capped,
      MiB + 1,
      64 * KiB,
      { .reservationBytes = MiB + (64 * KiB), .guardBytes = 32 * MiB } },
    { LayoutRow::Capped, 32 * MiB, 64 * KiB, { .reservationBytes = 32 * MiB, .guardBytes = 32 * MiB } },
    { LayoutRow::Capped, 0, 16 * KiB, { .reservationBytes = 0, .guardBytes = 32 * MiB } },
});

} // namespace

TEST_CASE("MemoryLayoutTable.layoutOfMatchesP7")
{
    // The table and layoutOf() moved into isoline_identity unchanged: every row at every page size gives what
    // P7 published (runtime/MemoryLayout_test.cpp's MemoryLayout.publishedRows).
    for (auto const& testCase: LayoutCases)
    {
        CAPTURE(MemoryLayoutTable[std::to_underlying(testCase.row)].name,
                testCase.maxMemoryBytes,
                testCase.pageSize);
        CHECK(layoutOf(testCase.row, testCase.maxMemoryBytes, testCase.pageSize) == testCase.expected);
    }
}
