// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <utility>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/concurrency/Events.hpp>

using isoline::component::canonical::TrapCode;
using isoline::component::concurrency::Blocked;
using isoline::component::concurrency::CallbackCode;
using isoline::component::concurrency::CopyResult;
using isoline::component::concurrency::EventCode;
using isoline::component::concurrency::pack;
using isoline::component::concurrency::Packing;
using isoline::component::concurrency::PackingTable;
using isoline::component::concurrency::unpack;
using isoline::component::concurrency::unpackCallbackResult;
using isoline::component::concurrency::Unpacked;

TEST_CASE("Events.packingRows")
{
    // definitions.py's codes, by value.
    CHECK(static_cast<int>(EventCode::TaskCancelled) == 6);
    CHECK(static_cast<int>(CopyResult::Cancelled) == 2);
    CHECK(Blocked == 0xffff'ffffU);

    // Every packing keeps four bits of code below its payload.
    for (auto const& row: PackingTable)
    {
        INFO(row.what);
        CHECK(row.shift == 4);
        CHECK(row.mask == 0xfU);
    }

    auto const waiting = unpackCallbackResult(0x22);
    REQUIRE(waiting.has_value());
    CHECK(*waiting == std::pair { CallbackCode::Wait, uint32_t { 2 } });
    auto const exiting = unpackCallbackResult(0x0);
    REQUIRE(exiting.has_value());
    CHECK(*exiting == std::pair { CallbackCode::Exit, uint32_t { 0 } });
    // A code past WAIT traps, whatever the set's index.
    for (auto const packed: { 0x23U, 0x3U, 0xfU, 0xffff'fff4U })
    {
        INFO(packed);
        auto const unsupported = unpackCallbackResult(packed);
        REQUIRE_FALSE(unsupported.has_value());
        CHECK(unsupported.error().code == TrapCode::UnsupportedCallbackCode);
        CHECK(unsupported.error().message().starts_with("unsupported callback code"));
    }

    // A stream copy's progress goes up to Buffer.MAX_LENGTH, 2^28 - 1, and comes back unchanged.
    constexpr auto MaxLength = uint32_t { (1U << 28) - 1 };
    auto const packed = pack(Packing::CopyResult, static_cast<uint32_t>(CopyResult::Cancelled), MaxLength);
    CHECK(packed == 0xffff'fff2U);
    CHECK(unpack(Packing::CopyResult, packed)
          == Unpacked { .code = static_cast<uint32_t>(CopyResult::Cancelled), .payload = MaxLength });
    // A subtask's state and index alike.
    CHECK(pack(Packing::SubtaskState, 1, 3) == 0x31U);
    CHECK(unpack(Packing::SubtaskState, 0x31U) == Unpacked { .code = 1, .payload = 3 });
}
