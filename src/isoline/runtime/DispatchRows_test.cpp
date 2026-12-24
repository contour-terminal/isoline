// SPDX-License-Identifier: Apache-2.0
//
// The dispatch rows of a compiled store (runtime::DispatchRowTable, P5b-a flat dispatch T2): one reservation
// that never moves, committed a page at a time as rows are asked for, over an injected IVirtualMemory that
// records every call and refuses those a case asks it to.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/RecordingVirtualMemory.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/testing/JoiningThread.hpp>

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
using isoline::runtime::DispatchRowPool;
using isoline::runtime::DispatchRowPoolLimits;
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

/// Whether every committed row of @p table reads as a fresh table's: zeros.
[[nodiscard]] bool committedRowsAreZero(DispatchRowTable const& table)
{
    return std::ranges::all_of(std::span { table.rows(), table.committed() },
                               [](FunctionDispatch const& row) {
                                   return row.code == nullptr && row.context == nullptr && row.typeId == 0
                                          && row.address == 0 && row.tailCode == nullptr;
                               });
}

/// Fills every committed row of @p table with what a store's own rows hold: code, context and type.
void dirty(DispatchRowTable& table, uint32_t mark)
{
    static auto const code = 1;
    for (auto& row: std::span { table.rows(), table.committed() })
        row = FunctionDispatch {
            .code = &code, .context = &code, .typeId = mark, .address = mark, .tailCode = &code
        };
}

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

TEST_CASE("Store.dispatchRowPoolHandsBackAScrubbedTable")
{
    // A store's ended table goes back to the pool unreleased, its committed rows zeroed in place; the next
    // store of its capacity takes the same reservation, with no call made, and reads every row as a fresh
    // table's.
    auto recorded = Recorded {};
    auto const pool = std::make_shared<DispatchRowPool>(recorded.memory, DispatchRowPoolLimits {});
    auto const perPage = static_cast<uint32_t>(recorded.memory->pageSize() / RowBytes);
    auto* rows = static_cast<FunctionDispatch*>(nullptr);
    {
        auto table = pool->take(10'000);
        REQUIRE(table.has_value());
        REQUIRE(table->commit(perPage + 1).has_value());
        dirty(*table, 7);
        rows = table->rows();
    }
    CHECK(pool->idle() == 1);
    CHECK(recorded.callsOf(VirtualMemoryCall::Release).empty());
    auto const calls = recorded.memory->calls().size();
    auto again = pool->take(10'000);
    REQUIRE(again.has_value());
    CHECK(pool->idle() == 0);
    CHECK(again->rows() == rows);
    CHECK(again->capacity() == 10'000);
    CHECK(again->committed() == 2 * perPage);
    CHECK(committedRowsAreZero(*again));
    // Its committed pages cost the next store nothing.
    REQUIRE(again->commit(2 * perPage).has_value());
    CHECK(recorded.memory->calls().size() == calls);
}

TEST_CASE("Store.dispatchRowPoolDecommitsPastItsZeroedBytes")
{
    // A table that committed more than the pool zeroes in place is decommitted instead: it comes back with
    // nothing committed, and its rows, committed again, read zero.
    auto recorded = Recorded {};
    auto const page = recorded.memory->pageSize();
    auto const pool = std::make_shared<DispatchRowPool>(
        recorded.memory, DispatchRowPoolLimits { .maxIdleTables = 1, .maxZeroedBytes = page });
    auto const perPage = static_cast<uint32_t>(page / RowBytes);
    {
        auto table = pool->take(1'000);
        REQUIRE(table.has_value());
        REQUIRE(table->commit(perPage + 1).has_value());
        dirty(*table, 7);
    }
    auto const protects = recorded.callsOf(VirtualMemoryCall::Protect);
    REQUIRE(!protects.empty());
    CHECK(protects.back().protection == Protection::None);
    CHECK(protects.back().region.bytes == 2 * page);
    auto again = pool->take(1'000);
    REQUIRE(again.has_value());
    CHECK(again->committed() == 0);
    REQUIRE(again->commit(perPage + 1).has_value());
    CHECK(committedRowsAreZero(*again));
}

TEST_CASE("Store.dispatchRowPoolKeepsAtMostItsCap")
{
    // Past maxIdleTables, an ended table is released; a pool that keeps none releases every one.
    SECTION("a cap of two")
    {
        auto recorded = Recorded {};
        auto const pool =
            std::make_shared<DispatchRowPool>(recorded.memory, DispatchRowPoolLimits { .maxIdleTables = 2 });
        {
            auto tables = std::vector<DispatchRowTable> {};
            for ([[maybe_unused]] auto const index: std::views::iota(0, 3))
            {
                auto table = pool->take(16);
                REQUIRE(table.has_value());
                tables.push_back(std::move(*table));
            }
        }
        CHECK(pool->idle() == 2);
        CHECK(recorded.callsOf(VirtualMemoryCall::Release).size() == 1);
    }
    SECTION("a cap of none")
    {
        auto recorded = Recorded {};
        auto const pool =
            std::make_shared<DispatchRowPool>(recorded.memory, DispatchRowPoolLimits { .maxIdleTables = 0 });
        {
            auto const table = pool->take(16);
            REQUIRE(table.has_value());
        }
        CHECK(pool->idle() == 0);
        CHECK(recorded.callsOf(VirtualMemoryCall::Release).size() == 1);
    }
    SECTION("the pool's own end releases what it keeps")
    {
        auto recorded = Recorded {};
        {
            auto const pool = std::make_shared<DispatchRowPool>(recorded.memory, DispatchRowPoolLimits {});
            std::ignore = pool->take(16);
            CHECK(pool->idle() == 1);
        }
        CHECK(recorded.callsOf(VirtualMemoryCall::Release).size() == 1);
    }
}

TEST_CASE("Store.dispatchRowPoolKeepsAtMostItsIdleBytes")
{
    // The tables a pool keeps reserve at most maxIdleBytes between them, counted whole as RLIMIT_AS counts
    // them: past it, the least recently returned make room.
    auto recorded = Recorded {};
    auto const granularity = recorded.memory->allocationGranularity();
    // A capacity whose reservation is exactly one granule.
    auto const capacity = static_cast<uint32_t>(granularity / RowBytes);
    auto const pool = std::make_shared<DispatchRowPool>(
        recorded.memory, DispatchRowPoolLimits { .maxIdleTables = 16, .maxIdleBytes = 2 * granularity });
    {
        auto tables = std::vector<DispatchRowTable> {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, 3))
        {
            auto table = pool->take(capacity);
            REQUIRE(table.has_value());
            CHECK(table->reservedBytes() == granularity);
            tables.push_back(std::move(*table));
        }
    }
    CHECK(pool->idle() == 2);
    CHECK(pool->idleBytes() == 2 * granularity);
    CHECK(recorded.callsOf(VirtualMemoryCall::Release).size() == 1);
}

TEST_CASE("Store.dispatchRowPoolReleasesUnscrubbedWhatItCannotKeep")
{
    // A table larger than the pool keeps at all is released as it is: never scrubbed (its pages decommitted
    // here, past maxZeroedBytes) for a pool that then drops it.
    auto recorded = Recorded {};
    auto const page = recorded.memory->pageSize();
    auto const granularity = recorded.memory->allocationGranularity();
    auto const pool = std::make_shared<DispatchRowPool>(
        recorded.memory,
        DispatchRowPoolLimits { .maxIdleTables = 16, .maxIdleBytes = granularity, .maxZeroedBytes = 0 });
    {
        auto table = pool->take(static_cast<uint32_t>(2 * granularity / RowBytes));
        REQUIRE(table.has_value());
        REQUIRE(table->commit(static_cast<uint32_t>(page / RowBytes)).has_value());
    }
    CHECK(pool->idle() == 0);
    CHECK(std::ranges::none_of(recorded.callsOf(VirtualMemoryCall::Protect),
                               [](RecordedCall const& call) { return call.protection == Protection::None; }));
    CHECK(recorded.callsOf(VirtualMemoryCall::Release).size() == 1);
}

TEST_CASE("Store.dispatchRowPoolReusesTheMostRecentlyReturned")
{
    // A store of one capacity, then one of another, then the other again: the pool keeps the table returned
    // last, so the third store takes the second's rows instead of reserving its own.
    auto recorded = Recorded {};
    auto const pool =
        std::make_shared<DispatchRowPool>(recorded.memory, DispatchRowPoolLimits { .maxIdleTables = 1 });
    std::ignore = pool->take(16);
    auto* rows = static_cast<FunctionDispatch*>(nullptr);
    {
        auto second = pool->take(32);
        REQUIRE(second.has_value());
        rows = second->rows();
    }
    auto third = pool->take(32);
    REQUIRE(third.has_value());
    CHECK(third->rows() == rows);
    CHECK(recorded.callsOf(VirtualMemoryCall::Reserve).size() == 2);
}

TEST_CASE("Store.dispatchRowPoolEvictsACapacityNoLongerAskedFor")
{
    // Once stores stop asking for a capacity, its table is the least recently returned: the tables of the
    // capacity asked for now evict it, and every later store of that capacity finds one.
    auto recorded = Recorded {};
    auto const pool =
        std::make_shared<DispatchRowPool>(recorded.memory, DispatchRowPoolLimits { .maxIdleTables = 2 });
    auto stale = Region {};
    {
        auto table = pool->take(16);
        REQUIRE(table.has_value());
        stale =
            Region { .base = reinterpret_cast<std::byte*>(table->rows()), .bytes = table->reservedBytes() };
    }
    for ([[maybe_unused]] auto const round: std::views::iota(0, 3))
    {
        auto first = pool->take(32);
        auto second = pool->take(32);
        REQUIRE((first.has_value() && second.has_value()));
    }
    CHECK(pool->idle() == 2);
    auto const releases = recorded.callsOf(VirtualMemoryCall::Release);
    REQUIRE(releases.size() == 1);
    CHECK(releases.front().region == stale);
    // The two stores of 32 reserved once, then took the pool's tables every round after.
    CHECK(recorded.callsOf(VirtualMemoryCall::Reserve).size() == 3);
}

TEST_CASE("Store.dispatchRowTableFromThePoolAssignedAnother")
{
    // A table the pool handed out, assigned another's reservation, returns its own to the pool and takes the
    // other's, which goes where the other's would have gone: released, for one reserved on its own.
    auto recorded = Recorded {};
    auto const pool = std::make_shared<DispatchRowPool>(recorded.memory, DispatchRowPoolLimits {});
    {
        auto pooled = pool->take(16);
        REQUIRE(pooled.has_value());
        auto* const pooledRows = pooled->rows();
        auto own = DispatchRowTable::reserve(recorded.memory, 16);
        REQUIRE(own.has_value());
        auto* const ownRows = own->rows();
        *pooled = std::move(*own);
        CHECK(pooled->rows() == ownRows);
        CHECK(pool->idle() == 1);
        CHECK(recorded.callsOf(VirtualMemoryCall::Release).empty());
        auto again = pool->take(16);
        REQUIRE(again.has_value());
        CHECK(again->rows() == pooledRows);
    }
    // The one reserved on its own was released; the pool's came back to it.
    CHECK(recorded.callsOf(VirtualMemoryCall::Release).size() == 1);
    CHECK(pool->idle() == 1);
}

TEST_CASE("Contract.DispatchRowPool.idleTablesBounded", "[.contract]")
{
    // A pool reserves its idle list whole as it is made, in the engine's noexcept constructor: a bound past
    // MaxIdleDispatchRowTables is refused there, rather than ending the process in std::bad_alloc.
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = std::make_shared<DispatchRowPool>(
        std::make_shared<SystemVirtualMemory>(),
        DispatchRowPoolLimits { .maxIdleTables = std::numeric_limits<uint32_t>::max() });
    FAIL("SURVIVED: a pool of every 32-bit count of idle tables");
}

TEST_CASE("Store.dispatchRowPoolMatchesTheCapacity")
{
    // A store of another capacity reserves its own: a table's capacity is the clamp its code relies on.
    auto recorded = Recorded {};
    auto const pool = std::make_shared<DispatchRowPool>(recorded.memory, DispatchRowPoolLimits {});
    std::ignore = pool->take(16);
    REQUIRE(pool->idle() == 1);
    auto other = pool->take(32);
    REQUIRE(other.has_value());
    CHECK(other->capacity() == 32);
    CHECK(pool->idle() == 1);
    CHECK(recorded.callsOf(VirtualMemoryCall::Reserve).size() == 2);
}

TEST_CASE("Store.dispatchRowPoolReleasesAPoisonedTable")
{
    // A table whose refused commit could not be undone may have rows past its committed ones accessible:
    // never handed to another store.
    auto recorded = Recorded { CallRefusal {
        .call = 2, .failure = { .error = VirtualMemoryError::ProtectRefused }, .calls = 2 } };
    auto const pool = std::make_shared<DispatchRowPool>(recorded.memory, DispatchRowPoolLimits {});
    {
        auto table = pool->take(16);
        REQUIRE(table.has_value());
        CHECK(table->commit(1) == std::unexpected { Refusal::HostMemory });
    }
    CHECK(pool->idle() == 0);
    CHECK(recorded.callsOf(VirtualMemoryCall::Release).size() == 1);
}

TEST_CASE("Store.dispatchRowPoolGivesConcurrentStoresTheirOwnTables")
{
    // Stores made and ended on several threads at once each hold a table no other store holds: each thread
    // marks every row of its table, and finds its marks alone there until it ends it; and each table it
    // takes reads zero.
    static constexpr auto Threads = 8;
    static constexpr auto Rounds = 200;
    auto const pool = std::make_shared<DispatchRowPool>(std::make_shared<SystemVirtualMemory>(),
                                                        DispatchRowPoolLimits { .maxIdleTables = 4 });
    auto failures = std::atomic<int> { 0 };
    {
        auto threads = std::vector<isoline::testing::JoiningThread> {};
        for (auto const thread: std::views::iota(1, Threads + 1))
            threads.emplace_back([&pool, &failures, mark = static_cast<uint32_t>(thread)] {
                for ([[maybe_unused]] auto const round: std::views::iota(0, Rounds))
                {
                    auto table = pool->take(1'000);
                    if (!table || !table->commit(1).has_value() || !committedRowsAreZero(*table))
                    {
                        failures.fetch_add(1);
                        continue;
                    }
                    dirty(*table, mark);
                    std::this_thread::yield();
                    auto const rows = std::span { table->rows(), table->committed() };
                    if (!std::ranges::all_of(
                            rows, [mark](FunctionDispatch const& row) { return row.typeId == mark; }))
                        failures.fetch_add(1);
                }
            });
    }
    CHECK(failures.load() == 0);
    CHECK(pool->idle() <= 4);
}
