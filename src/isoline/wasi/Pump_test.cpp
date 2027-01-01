// SPDX-License-Identifier: Apache-2.0
// The byte pumps (P14a Task 13, deferred from Task 11), through wasi:cli's standard streams: the input stream
// a spy, the guest a component.

#include <core/async/Task.hpp>
#include <core/net/NetError.hpp>
#include <core/net/StandardStreams.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <ranges>
#include <vector>

#include <isoline/wasi/Pump.hpp>
#include <isoline/wasi/testing/CliGuest.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

using namespace isoline::wasi;
using isoline::wasi::testing::CallEnd;
using isoline::wasi::testing::CliGuest;
using isoline::wasi::testing::CopyStatus;
using isoline::wasi::testing::countOf;
using isoline::wasi::testing::futureError;
using isoline::wasi::testing::FutureOk;
using isoline::wasi::testing::GuestRig;
using isoline::wasi::testing::statusOf;
using isoline::wasi::testing::WasiFixture;

namespace
{

/// An input of @p total bytes (byte i is i mod 251) that records what each read asked for, and fails every
/// read after @p failAfter reads.
class SpyInput final: public core::net::IInputStream
{
  public:
    SpyInput(std::size_t total, std::size_t failAfter): _total { total }, _failAfter { failAfter } {}

    [[nodiscard]] core::async::Task<std::expected<core::net::StreamRead, core::net::NetError>> read(
        std::size_t maxBytes) override
    {
        asked.push_back(maxBytes);
        if (asked.size() > _failAfter)
            co_return std::unexpected { core::net::NetError {
                .code = core::net::NetErrorCode::SystemError, .systemCode = 0, .context = "read" } };
        auto read = core::net::StreamRead {};
        auto const count = std::min(maxBytes, _total - _offset);
        if (count == 0)
            read.end = core::net::InputEnd::Reached;
        for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
            read.bytes.push_back(static_cast<std::byte>(_offset++ % 251));
        co_return read;
    }

    std::vector<std::size_t> asked; ///< What each read asked for.

  private:
    std::size_t _total;
    std::size_t _failAfter;
    std::size_t _offset = 0;
};

/// The sum of the bytes 0 .. @p total of a SpyInput, modulo 2^32.
[[nodiscard]] uint32_t spySum(std::size_t total)
{
    auto sum = uint32_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, total))
        sum += static_cast<uint32_t>(index % 251);
    return sum;
}

/// The value of a call that returned one (REQUIREd).
[[nodiscard]] uint32_t valueOf(isoline::wasi::testing::DrivenCall const& call)
{
    REQUIRE(call.end == CallEnd::Returned);
    REQUIRE(call.value.has_value());
    return *call.value;
}

/// Calls @p name, which returns nothing (REQUIREd).
void run(GuestRig& rig, std::string_view name, std::vector<uint32_t> const& args = {})
{
    REQUIRE(rig.call(name, args).end == CallEnd::Returned);
}

} // namespace

TEST_CASE("Pump.copiesUntilEnd")
{
    constexpr auto Total = std::size_t { 1 } << 20U;
    auto fixture = WasiFixture {};
    auto input = SpyInput { Total, Total };
    fixture.useInput(input);
    auto rig = GuestRig { fixture, CliGuest };
    run(rig, "stdin-open");
    CHECK(valueOf(rig.call("stdin-drain", { 32 * 1024 })) == Total);
    CHECK(valueOf(rig.call("stdin-sum")) == spySum(Total));
    CHECK(valueOf(rig.call("stdin-future")) == FutureOk);
    CHECK(std::ranges::all_of(input.asked,
                              [](std::size_t asked) { return asked == std::size_t { 64 } * 1024; }));
}

TEST_CASE("Pump.sourceErrorResolvesFuture")
{
    auto fixture = WasiFixture {};
    auto input = SpyInput { 1 << 20, 2 };
    fixture.useInput(input);
    auto limits = WasiLimits {};
    limits.maxReadChunk = 1024;
    auto rig = GuestRig { fixture, CliGuest, Grants {}, limits };
    run(rig, "stdin-open");
    CHECK(valueOf(rig.call("stdin-drain", { 4096 })) == 2048);
    CHECK(valueOf(rig.call("stdin-future")) == futureError(0));
}

TEST_CASE("Pump.guestDropsStream")
{
    auto fixture = WasiFixture {};
    auto input = SpyInput { 1 << 20, 1 << 20 };
    fixture.useInput(input);
    auto limits = WasiLimits {};
    limits.maxReadChunk = 1024;
    auto rig = GuestRig { fixture, CliGuest, Grants {}, limits };
    run(rig, "stdin-open");
    CHECK(countOf(valueOf(rig.call("stdin-read", { 100 }))) == 100);
    // The source holds a share of standard input's state, and the claim on it; the context's WASI 0.2.9
    // reader holds one for good.
    CHECK(rig.context().standardInput().use_count() == 3);
    run(rig, "stdin-drop");
    CHECK(rig.context().standardInput().use_count() == 2);
    CHECK(valueOf(rig.call("stdin-future")) == FutureOk);
    // The claim went with it: a new stream reads on, the 924 bytes the guest left first.
    run(rig, "stdin-open");
    CHECK(countOf(valueOf(rig.call("stdin-read", { 2000 }))) == 924);
    CHECK(input.asked.size() == 1);
}

TEST_CASE("Pump.chunkNeverExceedsLimit")
{
    auto fixture = WasiFixture {};
    auto input = SpyInput { 1 << 20, 1 << 20 };
    fixture.useInput(input);
    auto limits = WasiLimits {};
    limits.maxReadChunk = 512;
    auto rig = GuestRig { fixture, CliGuest, Grants {}, limits };
    run(rig, "stdin-open");
    // The guest posts as much as its memory holds; the source is asked for the limit only.
    CHECK(countOf(valueOf(rig.call("stdin-read", { 60'000 }))) == 512);
    REQUIRE_FALSE(input.asked.empty());
    CHECK(std::ranges::all_of(input.asked, [](std::size_t asked) { return asked <= 512; }));
}

TEST_CASE("Pump.fromGuestReportsSinkError")
{
    auto fixture = WasiFixture {};
    fixture.standardOutput().failWith(core::net::NetError {
        .code = core::net::NetErrorCode::BadHandle, .systemCode = 0, .context = "write" });
    auto rig = GuestRig { fixture, CliGuest };
    run(rig, "stdout-open");
    run(rig, "poke", { 1024, 'x' });
    CHECK(statusOf(valueOf(rig.call("stdout-write", { 1 }))) == CopyStatus::Dropped);
    // The stream stopped reading (a further write of the guest's would trap, as the canonical ABI has it).
    CHECK(valueOf(rig.call("stdout-future")) == futureError(0));
    CHECK(fixture.standardOutput().text().empty());
}

TEST_CASE("Pump.fromGuestWritesThrough")
{
    auto fixture = WasiFixture {};
    auto rig = GuestRig { fixture, CliGuest };
    run(rig, "stdout-open");
    run(rig, "poke", { 1024, 'a' });
    CHECK(countOf(valueOf(rig.call("stdout-write", { 1 }))) == 1);
    CHECK(fixture.standardOutput().text() == "a");
    run(rig, "poke", { 1024, 'b' });
    CHECK(countOf(valueOf(rig.call("stdout-write", { 1 }))) == 1);
    CHECK(fixture.standardOutput().text() == "ab");
    // The future stays pending while the stream is open.
    CHECK(rig.call("stdout-future").end == CallEnd::Blocked);
}

TEST_CASE("Pump.zeroLengthReadTakesNothing")
{
    // Bytes are ready, but the guest asks for none: its read completes empty, and the bytes stay for the
    // next.
    auto fixture = WasiFixture {};
    auto input = SpyInput { 1 << 20, 1 << 20 };
    fixture.useInput(input);
    auto limits = WasiLimits {};
    limits.maxReadChunk = 1024;
    auto rig = GuestRig { fixture, CliGuest, Grants {}, limits };
    run(rig, "stdin-open");
    CHECK(countOf(valueOf(rig.call("stdin-read", { 100 }))) == 100);
    auto const empty = valueOf(rig.call("stdin-read", { 0 }));
    CHECK(statusOf(empty) == CopyStatus::Completed);
    CHECK(countOf(empty) == 0);
    CHECK(countOf(valueOf(rig.call("stdin-read", { 2000 }))) == 924);
    CHECK(input.asked.size() == 1);
}

// A budget with room for one pump and nothing else: its chunks are the small ones it reserved, and every byte
// arrives, with no wake but the pump's own.
TEST_CASE("Pump.movesOnAFullBudget")
{
    constexpr auto Total = std::size_t { 10'000 };
    auto fixture = WasiFixture {};
    auto input = SpyInput { Total, Total };
    fixture.useInput(input);
    auto const limits = WasiLimits { .maxStreamHostBytes = PumpHeldBytes };
    auto rig = GuestRig { fixture, CliGuest, Grants {}, limits };
    run(rig, "stdin-open");
    CHECK(rig.context().streamBytes()->held() == PumpHeldBytes);
    CHECK(valueOf(rig.call("stdin-drain", { 32 * 1024 })) == Total);
    CHECK(valueOf(rig.call("stdin-sum")) == spySum(Total));
    CHECK(std::ranges::all_of(input.asked, [](std::size_t asked) { return asked == ReservedChunkBytes; }));
    // The pump ended with its input: what it held is free for the next.
    CHECK(rig.context().streamBytes()->held() == 0);
    run(rig, "stdout-open");
    for ([[maybe_unused]] auto const round: std::views::iota(0, 4))
        CHECK(countOf(valueOf(rig.call("stdout-write", { 5'000 }))) == ReservedChunkBytes);
    run(rig, "stdout-close");
    CHECK(valueOf(rig.call("stdout-future")) == FutureOk);
    CHECK(fixture.standardOutput().text().size() == 4 * ReservedChunkBytes);
    CHECK(rig.context().streamBytes()->held() == 0);
}

// With room for no pump, the guest gets a stream that ended and a future that failed, as for any other error.
TEST_CASE("Pump.refusedWithoutRoom")
{
    auto fixture = WasiFixture { "input" };
    auto rig =
        GuestRig { fixture, CliGuest, Grants {}, WasiLimits { .maxStreamHostBytes = PumpHeldBytes - 1 } };
    run(rig, "stdin-open");
    CHECK(statusOf(valueOf(rig.call("stdin-read", { 10 }))) == CopyStatus::Dropped);
    CHECK(valueOf(rig.call("stdin-future")) == futureError(0));
    run(rig, "stdout-open");
    CHECK(statusOf(valueOf(rig.call("stdout-write", { 10 }))) == CopyStatus::Dropped);
    CHECK(valueOf(rig.call("stdout-future")) == futureError(0));
    CHECK(fixture.standardOutput().text().empty());
    CHECK(rig.context().streamBytes()->held() == 0);
}
