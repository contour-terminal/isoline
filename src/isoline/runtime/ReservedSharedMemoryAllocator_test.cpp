// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>

#include <isoline/binary/Types.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/RecordingVirtualMemory.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/ReservedSharedMemoryAllocator.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>

using isoline::binary::AddressType;
using isoline::binary::MemoryType;
using isoline::binary::Sharing;
using isoline::platform::IVirtualMemory;
using isoline::platform::Protection;
using isoline::platform::Region;
using isoline::platform::SystemVirtualMemory;
using isoline::platform::VirtualMemoryError;
using isoline::platform::VirtualMemoryFailure;
using isoline::platform::testing::CallOutcome;
using isoline::platform::testing::CallRefusal;
using isoline::platform::testing::RecordingVirtualMemory;
using isoline::platform::testing::VirtualMemoryCall;
using isoline::runtime::Refusal;
using isoline::runtime::ReservedSharedMemoryAllocator;
using isoline::runtime::SharedBoundsStrategy;
using isoline::runtime::SharedLinearMemory;
using isoline::runtime::SharedMemoryOptions;

namespace
{

/// @p recording, unowned: what the allocator holds, for a recording the test case outlives.
[[nodiscard]] std::shared_ptr<IVirtualMemory> unowned(RecordingVirtualMemory& recording)
{
    return std::shared_ptr<IVirtualMemory> { std::shared_ptr<void> {}, &recording };
}

/// The refusal of the @p call'th call, as a system's out-of-memory code.
[[nodiscard]] CallRefusal refusalOf(std::size_t call, VirtualMemoryError error)
{
    return CallRefusal { .call = call, .failure = VirtualMemoryFailure { .error = error, .systemCode = 12 } };
}

} // namespace

TEST_CASE("ReservedSharedMemory.reservesCommitsAndReleasesThroughItsVirtualMemory", "[threads]")
{
    // Every page the allocator maps goes through its virtual memory: a reservation of whole granules, commits
    // of the pages past those committed, read-write, and one release of the whole reservation.
    auto system = SystemVirtualMemory {};
    auto recording = RecordingVirtualMemory { system, std::nullopt };
    auto const page = recording.pageSize();
    auto const granule = recording.allocationGranularity();
    auto allocator = ReservedSharedMemoryAllocator { unowned(recording) };

    Region reserved {};
    {
        // Rounded up to whole granules: one past three pages is four pages where a granule is a page.
        auto reservation = allocator.reserve((3 * page) + 1);
        REQUIRE(reservation.has_value());
        auto& memory = **reservation;
        CHECK(memory.reservedBytes() == (((3 * page) / granule) + 1) * granule);
        reserved = Region { .base = memory.base(), .bytes = memory.reservedBytes() };

        REQUIRE(memory.commit(1).has_value());
        REQUIRE(memory.commit(3 * page).has_value());
        REQUIRE(memory.commit(2 * page).has_value()); // Within what is committed: no call.
        REQUIRE(memory.commit(0).has_value());

        // Committed pages read zero and keep what is written to them.
        auto const committed = std::span { memory.base(), 3 * page };
        CHECK(std::ranges::all_of(committed, [](std::byte value) { return value == std::byte {}; }));
        committed.back() = std::byte { 0x5A };
        REQUIRE(memory.commit(3 * page).has_value());
        CHECK(committed.back() == std::byte { 0x5A });
    }

    auto const calls = recording.calls();
    REQUIRE(calls.size() == 4);
    CHECK(calls[0].call == VirtualMemoryCall::Reserve);
    CHECK(calls[0].region == reserved);
    CHECK(calls[1].call == VirtualMemoryCall::Protect);
    CHECK(calls[1].region == Region { .base = reserved.base, .bytes = page });
    CHECK(calls[1].protection == Protection::ReadWrite);
    CHECK(calls[2].call == VirtualMemoryCall::Protect);
    CHECK(calls[2].region == Region { .base = reserved.base + page, .bytes = 2 * page });
    CHECK(calls[2].protection == Protection::ReadWrite);
    CHECK(calls[3].call == VirtualMemoryCall::Release);
    CHECK(calls[3].region == reserved);
}

TEST_CASE("ReservedSharedMemory.anEmptyRequestReservesOneGranule", "[threads]")
{
    auto system = SystemVirtualMemory {};
    auto recording = RecordingVirtualMemory { system, std::nullopt };
    auto allocator = ReservedSharedMemoryAllocator { unowned(recording) };

    auto const reservation = allocator.reserve(0);
    REQUIRE(reservation.has_value());
    CHECK((*reservation)->reservedBytes() == recording.allocationGranularity());
}

TEST_CASE("ReservedSharedMemory.refusalsAreHostMemory", "[threads]")
{
    auto system = SystemVirtualMemory {};

    SECTION("a refused reservation reserves nothing")
    {
        auto recording = RecordingVirtualMemory { system, refusalOf(1, VirtualMemoryError::ReserveRefused) };
        auto allocator = ReservedSharedMemoryAllocator { unowned(recording) };
        auto const reservation = allocator.reserve(1);
        REQUIRE_FALSE(reservation.has_value());
        CHECK(reservation.error() == Refusal::HostMemory);
        CHECK(recording.calls().size() == 1);
    }

    SECTION("a size past a u64's whole granules reaches no system")
    {
        auto recording = RecordingVirtualMemory { system, std::nullopt };
        auto allocator = ReservedSharedMemoryAllocator { unowned(recording) };
        auto const reservation = allocator.reserve(std::numeric_limits<uint64_t>::max());
        REQUIRE_FALSE(reservation.has_value());
        CHECK(reservation.error() == Refusal::HostMemory);
        CHECK(recording.calls().empty());
    }

    SECTION("a refused commit is undone and commits nothing")
    {
        auto recording = RecordingVirtualMemory { system, refusalOf(2, VirtualMemoryError::ProtectRefused) };
        auto allocator = ReservedSharedMemoryAllocator { unowned(recording) };
        auto reservation = allocator.reserve(1);
        REQUIRE(reservation.has_value());
        auto& memory = **reservation;
        auto const page = recording.pageSize();

        auto const refused = memory.commit(page);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error() == Refusal::HostMemory);

        // The refused range is made inaccessible again, so an agent's access past the length still faults.
        auto const calls = recording.calls();
        REQUIRE(calls.size() == 3);
        CHECK(calls[1].outcome == CallOutcome::Refused);
        CHECK(calls[2].call == VirtualMemoryCall::Protect);
        CHECK(calls[2].region == calls[1].region);
        CHECK(calls[2].protection == Protection::None);

        // Nothing counted as committed: the next commit asks for the same pages again.
        REQUIRE(memory.commit(page).has_value());
        auto const retried = recording.calls();
        REQUIRE(retried.size() == 4);
        CHECK(retried[3].region == calls[1].region);
        CHECK(retried[3].protection == Protection::ReadWrite);
    }
}

TEST_CASE("ReservedSharedMemory.aRefusedUndoPoisonsTheReservation", "[threads]")
{
    // The system refuses a grow's commit, then refuses to make the range inaccessible again: part of it may
    // stay committed past the length. The grow is refused (memory.grow returns -1) rather than ending the
    // process, and the reservation refuses every later commit without asking the system, so the memory never
    // publishes a length over pages whose state is unknown.
    auto system = SystemVirtualMemory {};
    // Call 1 reserves and call 2 commits the first page; calls 3 and 4, the grow's commit and its undo, fail.
    auto recording = RecordingVirtualMemory {
        system,
        CallRefusal {
            .call = 3,
            .failure = VirtualMemoryFailure { .error = VirtualMemoryError::ProtectRefused, .systemCode = 12 },
            .calls = 2 }
    };
    auto allocator = ReservedSharedMemoryAllocator { unowned(recording) };
    auto const created = SharedLinearMemory::create(
        MemoryType { .limits = { .min = 1, .max = 4, .addressType = AddressType::I32 },
                     .pageSizeLog2 = isoline::binary::DefaultPageSizeLog2,
                     .sharing = Sharing::Shared },
        std::numeric_limits<uint64_t>::max(),
        SharedBoundsStrategy {},
        SharedMemoryOptions {},
        allocator);
    REQUIRE(created.has_value());
    auto& memory = **created;
    auto const length = memory.sizeBytes();

    auto const refused = memory.grow(1);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == Refusal::HostMemory);
    CHECK(memory.sizeBytes() == length);
    auto const calls = recording.calls();
    REQUIRE(calls.size() == 4);
    CHECK(calls[2].protection == Protection::ReadWrite);
    CHECK(calls[2].outcome == CallOutcome::Refused);
    CHECK(calls[3].protection == Protection::None);
    CHECK(calls[3].region == calls[2].region);
    CHECK(calls[3].outcome == CallOutcome::Refused);

    // Poisoned: the system would commit now, but no later grow asks it.
    for (auto const pages: { uint64_t { 1 }, uint64_t { 2 } })
    {
        auto const later = memory.grow(pages);
        REQUIRE_FALSE(later.has_value());
        CHECK(later.error() == Refusal::HostMemory);
    }
    CHECK(memory.sizeBytes() == length);
    CHECK(recording.calls().size() == 4);
    CHECK(memory.grow(0) == length / (uint64_t { 1 } << isoline::binary::DefaultPageSizeLog2));
}

TEST_CASE("ReservedSharedMemory.reservableBytesAreItsVirtualMemorys", "[threads]")
{
    // D4's clamp reads the host's cap through the virtual memory, never from a system call of its own.
    auto system = SystemVirtualMemory {};
    auto recording = RecordingVirtualMemory { system, std::nullopt };
    auto const allocator = ReservedSharedMemoryAllocator { unowned(recording) };
    CHECK(allocator.reservableBytes() == system.reservableBytes());
    CHECK(system.reservableBytes() > 0);
}

TEST_CASE("ReservedSharedMemory.aReservationKeepsItsVirtualMemoryAlive", "[threads]")
{
    // A shared memory may outlive the engine and the allocator that reserved it: its reservation holds the
    // virtual memory it must release into.
    auto system = std::make_shared<SystemVirtualMemory>();
    auto reservation = ReservedSharedMemoryAllocator { system }.reserve(1);
    REQUIRE(reservation.has_value());
    auto const weak = std::weak_ptr<SystemVirtualMemory> { system };
    system.reset();
    CHECK_FALSE(weak.expired());
    reservation->reset();
    CHECK(weak.expired());
}
