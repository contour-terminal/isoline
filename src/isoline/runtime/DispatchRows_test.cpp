// SPDX-License-Identifier: Apache-2.0
//
// The dispatch rows of a compiled store (runtime::DispatchRowTable, P5b-a flat dispatch T2): one reservation
// that never moves, committed a page at a time as rows are asked for, over an injected IVirtualMemory that
// records every call and refuses those a case asks it to.
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/RecordingVirtualMemory.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/Limits.hpp>

namespace
{

using isoline::platform::Protection;
using isoline::platform::Region;
using isoline::platform::SystemVirtualMemory;
using isoline::platform::VirtualMemoryError;
using isoline::platform::testing::CallRefusal;
using isoline::platform::testing::RecordedCall;
using isoline::platform::testing::RecordingVirtualMemory;
using isoline::platform::testing::VirtualMemoryCall;
using isoline::runtime::DispatchRowTable;
using isoline::runtime::FunctionDispatch;
using isoline::runtime::Refusal;

constexpr auto RowBytes = uint64_t { sizeof(FunctionDispatch) };

/// The system's virtual memory behind a recording one, refusing the calls @p refusal names.
struct Recorded
{
    explicit Recorded(std::optional<CallRefusal> refusal = std::nullopt):
        memory { std::make_shared<RecordingVirtualMemory>(system, refusal) }
    {
    }

    SystemVirtualMemory system {};
    std::shared_ptr<RecordingVirtualMemory> memory;

    /// The calls of @p kind made so far.
    [[nodiscard]] std::vector<RecordedCall> callsOf(VirtualMemoryCall kind) const
    {
        auto calls = std::vector<RecordedCall> {};
        for (auto const& call: memory->calls())
            if (call.call == kind)
                calls.push_back(call);
        return calls;
    }
};

} // namespace

TEST_CASE("Store.dispatchRowTableReservesItsCapacityWhole")
{
    // capacity × 24 bytes, rounded up to the allocation granularity, reserved at once and nothing committed;
    // the table holds what it asked for.
    auto recorded = Recorded {};
    constexpr auto Capacity = uint32_t { 1'000 };
    auto table = DispatchRowTable::reserve(recorded.memory, Capacity);
    REQUIRE(table.has_value());
    auto const granularity = recorded.memory->allocationGranularity();
    auto const reserves = recorded.callsOf(VirtualMemoryCall::Reserve);
    REQUIRE(reserves.size() == 1);
    CHECK(reserves.front().region.bytes
          == ((Capacity * RowBytes) + granularity - 1) / granularity * granularity);
    CHECK(recorded.callsOf(VirtualMemoryCall::Protect).empty());
    CHECK(table->capacity() == Capacity);
    CHECK(table->committed() == 0);
    CHECK(static_cast<void*>(table->rows()) == static_cast<void*>(reserves.front().region.base));
}

TEST_CASE("Store.dispatchRowTableCommitsAPageWhenARowCrossesIntoIt")
{
    // Rows are committed in whole pages, each when the first row that reaches into it is asked for: the rows
    // of a page already committed cost nothing, and read zero. The rows never move.
    auto recorded = Recorded {};
    auto table = DispatchRowTable::reserve(recorded.memory, 10'000);
    REQUIRE(table.has_value());
    auto* const rows = table->rows();
    auto const page = recorded.memory->pageSize();
    auto const perPage = static_cast<uint32_t>(page / RowBytes);
    REQUIRE(table->commit(1).has_value());
    auto protects = recorded.callsOf(VirtualMemoryCall::Protect);
    REQUIRE(protects.size() == 1);
    CHECK(protects[0].region == Region { .base = reinterpret_cast<std::byte*>(rows), .bytes = page });
    CHECK(protects[0].protection == Protection::ReadWrite);
    CHECK(table->committed() == perPage);
    // Every row of the first page is there already, and zero.
    REQUIRE(table->commit(perPage).has_value());
    CHECK(recorded.callsOf(VirtualMemoryCall::Protect).size() == 1);
    for (auto const& row: std::span { rows, perPage })
        CHECK((row.code == nullptr && row.context == nullptr && row.typeId == 0 && row.address == 0));
    // The next row reaches into the second page: that page, and no more.
    REQUIRE(table->commit(perPage + 1).has_value());
    protects = recorded.callsOf(VirtualMemoryCall::Protect);
    REQUIRE(protects.size() == 2);
    CHECK(protects[1].region == Region { .base = reinterpret_cast<std::byte*>(rows) + page, .bytes = page });
    CHECK(table->rows() == rows);
    rows[perPage] = FunctionDispatch { .typeId = 7, .address = perPage };
    CHECK(table->rows()[perPage].address == perPage);
}

TEST_CASE("Store.dispatchRowTableRefusesPastItsCapacity")
{
    // A row past the capacity is never committed: HostMemory, with no call made.
    auto recorded = Recorded {};
    auto table = DispatchRowTable::reserve(recorded.memory, 4);
    REQUIRE(table.has_value());
    CHECK(table->commit(5) == std::unexpected { Refusal::HostMemory });
    CHECK(recorded.callsOf(VirtualMemoryCall::Protect).empty());
    CHECK(table->commit(4).has_value());
}

TEST_CASE("Store.dispatchRowTableTurnsRefusalsIntoHostMemory")
{
    SECTION("a refused reservation")
    {
        auto recorded = Recorded { CallRefusal {
            .call = 1, .failure = { .error = VirtualMemoryError::ReserveRefused } } };
        CHECK(DispatchRowTable::reserve(recorded.memory, 16).error() == Refusal::HostMemory);
    }
    SECTION("a refused commit, undone whole")
    {
        auto recorded = Recorded { CallRefusal {
            .call = 2, .failure = { .error = VirtualMemoryError::ProtectRefused } } };
        auto table = DispatchRowTable::reserve(recorded.memory, 16);
        REQUIRE(table.has_value());
        CHECK(table->commit(1) == std::unexpected { Refusal::HostMemory });
        auto const protects = recorded.callsOf(VirtualMemoryCall::Protect);
        REQUIRE(protects.size() == 2);
        CHECK(protects[1].protection == Protection::None);
        CHECK(protects[1].region == protects[0].region);
        CHECK(table->committed() == 0);
        // The host willing again, the commit goes on.
        CHECK(table->commit(1).has_value());
    }
    SECTION("a refused undo poisons the table")
    {
        auto recorded = Recorded { CallRefusal {
            .call = 2, .failure = { .error = VirtualMemoryError::ProtectRefused }, .calls = 2 } };
        auto table = DispatchRowTable::reserve(recorded.memory, 16);
        REQUIRE(table.has_value());
        CHECK(table->commit(1) == std::unexpected { Refusal::HostMemory });
        auto const calls = recorded.memory->calls().size();
        CHECK(table->commit(1) == std::unexpected { Refusal::HostMemory });
        CHECK(recorded.memory->calls().size() == calls);
    }
}

TEST_CASE("Store.dispatchRowTableReleasesItsReservationOnce")
{
    // Moved, the reservation goes with the table; destroyed, it is released whole, once.
    auto recorded = Recorded {};
    {
        auto table = DispatchRowTable::reserve(recorded.memory, 16);
        REQUIRE(table.has_value());
        auto moved = std::move(*table);
        auto assigned = DispatchRowTable::reserve(recorded.memory, 16);
        REQUIRE(assigned.has_value());
        *assigned = std::move(moved);
        // The assigned-to table's own reservation went at the assignment.
        CHECK(recorded.callsOf(VirtualMemoryCall::Release).size() == 1);
    }
    auto const reserves = recorded.callsOf(VirtualMemoryCall::Reserve);
    auto const releases = recorded.callsOf(VirtualMemoryCall::Release);
    REQUIRE(reserves.size() == 2);
    REQUIRE(releases.size() == 2);
    CHECK(releases[0].region == reserves[1].region);
    CHECK(releases[1].region == reserves[0].region);
}

TEST_CASE("Store.dispatchRowTableAssignedToItselfKeepsItsReservation")
{
    // Moved onto itself, a table keeps its rows and its reservation, which it then releases once.
    auto recorded = Recorded {};
    {
        auto table = DispatchRowTable::reserve(recorded.memory, 16);
        REQUIRE(table.has_value());
        auto* const rows = table->rows();
        auto& same = *table;
        *table = std::move(same);
        CHECK(table->rows() == rows);
        CHECK(table->capacity() == 16);
        CHECK(recorded.callsOf(VirtualMemoryCall::Release).empty());
    }
    CHECK(recorded.callsOf(VirtualMemoryCall::Release).size() == 1);
}

TEST_CASE("Store.dispatchRowTableMovedFromTakesAnotherReservation")
{
    // A table moved from holds no reservation: assigned another, it releases nothing, and the one it takes
    // is released once, with it.
    auto recorded = Recorded {};
    {
        auto table = DispatchRowTable::reserve(recorded.memory, 16);
        REQUIRE(table.has_value());
        auto const kept = std::move(*table);
        auto other = DispatchRowTable::reserve(recorded.memory, 16);
        REQUIRE(other.has_value());
        auto* const rows = other->rows();
        *table = std::move(*other);
        CHECK(table->rows() == rows);
        CHECK(recorded.callsOf(VirtualMemoryCall::Release).empty());
    }
    CHECK(recorded.callsOf(VirtualMemoryCall::Release).size() == 2);
}
