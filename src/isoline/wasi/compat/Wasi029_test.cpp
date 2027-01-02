// SPDX-License-Identifier: Apache-2.0
// D13's exception (P14a, the WASI 0.2.9 layer): exactly the interfaces wasip3 toolchains link, served from
// the 0.3 host, its blocking calls suspending the guest's thread; and the context's standard streams they
// share.
#include <core/async/AsyncQueue.hpp>
#include <core/async/Task.hpp>
#include <core/net/NetError.hpp>
#include <core/net/StandardStreams.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/wasi/StandardStreams.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/cli/HostCli.hpp>
#include <isoline/wasi/compat/Wasi029.hpp>
#include <isoline/wasi/testing/Wasi029Guest.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

using namespace isoline::wasi;
using isoline::wasi::testing::CallEnd;
using isoline::wasi::testing::GuestRig;
using isoline::wasi::testing::StreamFailed;
using isoline::wasi::testing::Wasi029Guest;
using isoline::wasi::testing::WasiFixture;

namespace
{

/// The value of a call that returned one (REQUIREd).
[[nodiscard]] uint32_t valueOf(isoline::wasi::testing::DrivenCall const& call)
{
    REQUIRE(call.end == CallEnd::Returned);
    REQUIRE(call.value.has_value());
    return *call.value;
}

/// Puts @p text at the guest's address 1024, where write-out reads.
void poke(GuestRig& rig, std::string_view text)
{
    for (auto const [index, character]: std::views::zip(std::views::iota(uint32_t { 1024 }), text))
        REQUIRE(valueOf(rig.call("poke", { index, static_cast<uint8_t>(character) })) == 0);
}

/// Bytes of @p text.
[[nodiscard]] std::vector<std::byte> bytesOf(std::string_view text)
{
    auto bytes = std::vector<std::byte> {};
    for (auto const character: text)
        bytes.push_back(static_cast<std::byte>(character));
    return bytes;
}

/// stream-error's case `last-operation-failed`, as the guest packs it.
constexpr auto LastOperationFailed = StreamFailed | 0U;

/// stream-error's case `closed`, as the guest packs it.
constexpr auto Closed = StreamFailed | 1U;

} // namespace

TEST_CASE("Wasi029Rows.exactlyTheLinkedInterfaces")
{
    // tests/wasi/README.md: the 14 WASI 0.2.9 interfaces every pinned wasip3 guest imports, and no other.
    auto const expected = std::set<std::string_view> {
        "wasi:io/error@0.2.9",
        "wasi:io/poll@0.2.9",
        "wasi:io/streams@0.2.9",
        "wasi:clocks/monotonic-clock@0.2.9",
        "wasi:cli/environment@0.2.9",
        "wasi:cli/exit@0.2.9",
        "wasi:cli/stdin@0.2.9",
        "wasi:cli/stdout@0.2.9",
        "wasi:cli/stderr@0.2.9",
        "wasi:cli/terminal-input@0.2.9",
        "wasi:cli/terminal-output@0.2.9",
        "wasi:cli/terminal-stdin@0.2.9",
        "wasi:cli/terminal-stdout@0.2.9",
        "wasi:cli/terminal-stderr@0.2.9",
    };
    auto rows = std::set<std::string_view> {};
    for (auto const& row: compat::wasi029Rows())
        CHECK(rows.insert(row.interface).second);
    CHECK(rows == expected);
}

TEST_CASE("OrderedOutput.writersShareOneOrder")
{
    auto fixture = WasiFixture {};
    auto const output = std::make_shared<OrderedOutput>(fixture.loop(), fixture.standardOutput(), 64);
    // A 0.2.9 output-stream queues and moves on; a 0.3 pump's sink waits for its chunk: one queue, one write
    // in flight, in the order they were queued.
    std::ignore = output->enqueue(bytesOf("a"));
    auto sink = cli::OutputStreamSink { output };
    auto written = std::optional<std::size_t> {};
    fixture.loop().spawn(
        [](cli::OutputStreamSink* into, std::optional<std::size_t>* count) -> core::async::Task<void> {
            if (auto result = co_await into->write(HeldBytes { .bytes = bytesOf("bc") }))
                *count = *result;
        }(&sink, &written));
    std::ignore = fixture.loop().drain();
    CHECK(fixture.standardOutput().text() == "abc");
    CHECK(written == 2U);
    auto const mark = output->enqueue(bytesOf("d"));
    CHECK(output->pending() == 1);
    CHECK(output->queuedMark() == mark);
    std::ignore = fixture.loop().drain();
    CHECK(fixture.standardOutput().text() == "abcd");
    CHECK(output->pending() == 0);
    CHECK(output->hasRoom());
}

TEST_CASE("OrderedOutput.failureStands")
{
    auto fixture = WasiFixture {};
    auto const output = std::make_shared<OrderedOutput>(fixture.loop(), fixture.standardOutput(), 64);
    fixture.standardOutput().failWith(core::net::makeNetError(core::net::NetErrorCode::SystemError, 32));
    std::ignore = output->enqueue(bytesOf("lost"));
    std::ignore = fixture.loop().drain();
    REQUIRE(output->failure().has_value());
    CHECK(output->failure()->systemCode == 32);
    // Queued after the failure: dropped, written at once as far as a wait is concerned.
    auto const mark = output->enqueue(bytesOf("dropped"));
    CHECK(output->pending() == 0);
    auto waited = std::optional<bool> {};
    fixture.loop().spawn([](std::shared_ptr<OrderedOutput> out,
                            uint64_t until,
                            std::optional<bool>* failed) -> core::async::Task<void> {
        auto const result = co_await out->written(until);
        *failed = !result.has_value();
    }(output, mark, &waited));
    std::ignore = fixture.loop().drain();
    CHECK(waited == true);
    CHECK(fixture.standardOutput().text().empty());
}

TEST_CASE("Wasi029.stdoutWritesThroughTheContextsOutput")
{
    auto fixture = WasiFixture {};
    auto rig = GuestRig { fixture, Wasi029Guest };
    poke(rig, "hello");
    CHECK(valueOf(rig.call("check-out")) == WasiLimits {}.maxOutputBacklog);
    CHECK(valueOf(rig.call("write-out", { 5 })) == 0);
    CHECK(valueOf(rig.call("flush-out")) == 0);
    CHECK(fixture.standardOutput().text() == "hello");
    CHECK(rig.context().standardOutput()->pending() == 0);
}

TEST_CASE("Wasi029.writePastThePermitTraps")
{
    auto fixture = WasiFixture {};
    auto rig = GuestRig { fixture, Wasi029Guest, {}, WasiLimits { .maxOutputBacklog = 4 } };
    poke(rig, "hello");
    CHECK(valueOf(rig.call("check-out")) == 4);
    CHECK(rig.call("write-out", { 5 }).end == CallEnd::Failed);
    CHECK(fixture.standardOutput().text().empty());
}

TEST_CASE("Wasi029.writerDrainsBetweenCalls")
{
    auto fixture = WasiFixture {};
    auto rig = GuestRig { fixture, Wasi029Guest, {}, WasiLimits { .maxOutputBacklog = 4 } };
    poke(rig, "abcd");
    // The guest's turn queues the bytes; the writer runs only on the loop's next turn.
    CHECK(valueOf(rig.call("write-out", { 4 })) == 0);
    CHECK(fixture.standardOutput().text() == "abcd");
    CHECK(valueOf(rig.call("out-ready")) == 1);
    CHECK(valueOf(rig.call("check-out")) == 4);
}

TEST_CASE("Wasi029.failureReportedOnceThenClosed")
{
    auto fixture = WasiFixture {};
    auto rig = GuestRig { fixture, Wasi029Guest };
    fixture.standardOutput().failWith(core::net::makeNetError(core::net::NetErrorCode::SystemError, 32));
    poke(rig, "x");
    CHECK(valueOf(rig.call("write-out", { 1 })) == 0);
    CHECK(valueOf(rig.call("flush-out")) == LastOperationFailed);
    CHECK(valueOf(rig.call("check-out")) == Closed);
    CHECK(valueOf(rig.call("write-out", { 1 })) == Closed);
}

TEST_CASE("Wasi029.sleepSuspendsTheGuestNotTheStore")
{
    auto fixture = WasiFixture {};
    auto rig = GuestRig { fixture, Wasi029Guest };
    auto const slept = rig.call("sleep", { 1'000'000 });
    REQUIRE(slept.end == CallEnd::Blocked);
    // The guest's thread waits on the loop's clock; the store's turns return meanwhile.
    fixture.clock().advance(std::chrono::microseconds { 999 });
    CHECK(rig.resume().end == CallEnd::Blocked);
    fixture.clock().advance(std::chrono::microseconds { 1 });
    CHECK(valueOf(rig.resume()) == 0);
}

TEST_CASE("Wasi029.pollReturnsTheReadyOnes")
{
    auto fixture = WasiFixture {};
    auto rig = GuestRig { fixture, Wasi029Guest };
    // [due in 1 ms, due now]: only the second is ready.
    CHECK(valueOf(rig.call("poll-two", { 1'000'000 })) == ((1U << 8U) | 1U));
}

TEST_CASE("Wasi029.blockingReadSharesStdinsRemainder")
{
    auto fixture = WasiFixture { "hello" };
    auto rig = GuestRig { fixture, Wasi029Guest };
    CHECK(valueOf(rig.call("read-in", { 3 })) == 3);
    CHECK(valueOf(rig.call("byte-read", { 0 })) == 'h');
    CHECK(valueOf(rig.call("byte-read", { 2 })) == 'l');
    // The rest stays in the context's remainder, which wasi:cli/stdin@0.3.2's next stream would get first.
    CHECK(rig.context().standardInput()->hasRemainder());
    CHECK(valueOf(rig.call("read-in", { 16 })) == 2);
    CHECK(valueOf(rig.call("byte-read", { 1 })) == 'o');
    CHECK(valueOf(rig.call("read-in", { 16 })) == Closed);
}

TEST_CASE("Wasi029.exitIsTheContexts")
{
    auto fixture = WasiFixture {};
    auto rig = GuestRig { fixture, Wasi029Guest };
    CHECK(rig.call("exit-err").end == CallEnd::Failed);
    REQUIRE(rig.context().exitRequest().has_value());
    CHECK(rig.context().exitRequest()->code == 1);
}

namespace
{

/// Standard input whose every read fails.
class FailingInput final: public core::net::IInputStream
{
  public:
    [[nodiscard]] core::async::Task<std::expected<core::net::StreamRead, core::net::NetError>> read(
        std::size_t /*maxBytes*/) override
    {
        co_return std::unexpected { core::net::makeNetError(core::net::NetErrorCode::SystemError, 5) };
    }
};

/// Standard input whose reads wait until the test opens its gate, then give "x".
class GatedInput final: public core::net::IInputStream
{
  public:
    /// @param loop The loop the reads wait on.
    explicit GatedInput(core::net::EventLoop& loop):
        _gate { loop, core::async::AsyncQueueOptions { .capacity = 1 } }
    {
    }

    [[nodiscard]] core::async::Task<std::expected<core::net::StreamRead, core::net::NetError>> read(
        std::size_t /*maxBytes*/) override
    {
        std::ignore = co_await _gate.pop();
        co_return core::net::StreamRead { .bytes = { std::byte { 'x' } }, .end = core::net::InputEnd::More };
    }

    /// Lets one read through.
    void open() { std::ignore = _gate.push(uint8_t { 1 }); }

  private:
    core::async::AsyncQueue<uint8_t> _gate;
};

/// Runs @p fill on @p loop, setting @p done when it completes.
[[nodiscard]] core::async::Task<void> filled(std::shared_ptr<StandardInputReader> reader, bool* done)
{
    co_await reader->fill();
    *done = true;
}

} // namespace

TEST_CASE("StandardInputReader.claimedInputFails")
{
    // A wasi:cli/stdin stream holds the input: the 0.2.9 reader fails rather than read under it.
    auto fixture = WasiFixture { "hello" };
    auto const state = std::make_shared<StandardInputState>(64);
    REQUIRE(state->claim() == StdinClaim::Claimed);
    auto const reader =
        std::make_shared<StandardInputReader>(fixture.loop(), state, fixture.services().standardInput, 16);
    auto done = false;
    fixture.loop().spawn(filled(reader, &done));
    std::ignore = fixture.loop().drain();
    CHECK(done);
    CHECK(reader->phase() == InputPhase::Failed);
    REQUIRE(reader->failure().has_value());
    CHECK(reader->failure()->code == core::net::NetErrorCode::BadHandle);
}

TEST_CASE("StandardInputReader.readFailureStands")
{
    auto fixture = WasiFixture {};
    auto input = FailingInput {};
    auto const reader = std::make_shared<StandardInputReader>(
        fixture.loop(), std::make_shared<StandardInputState>(64), input, 16);
    auto done = false;
    fixture.loop().spawn(filled(reader, &done));
    std::ignore = fixture.loop().drain();
    CHECK(done);
    CHECK(reader->isSettled());
    CHECK(reader->phase() == InputPhase::Failed);
    REQUIRE(reader->failure().has_value());
    CHECK(reader->failure()->systemCode == 5);
}

TEST_CASE("StandardInputReader.secondFillWaitsForTheFirst")
{
    auto fixture = WasiFixture {};
    auto input = GatedInput { fixture.loop() };
    auto const reader = std::make_shared<StandardInputReader>(
        fixture.loop(), std::make_shared<StandardInputState>(64), input, 16);
    auto first = false;
    auto second = false;
    fixture.loop().spawn(filled(reader, &first));
    fixture.loop().spawn(filled(reader, &second));
    std::ignore = fixture.loop().drain();
    // One read is in flight; the second fill waits for it rather than read again.
    CHECK_FALSE(first);
    CHECK_FALSE(second);
    input.open();
    std::ignore = fixture.loop().drain();
    CHECK(first);
    CHECK(second);
    CHECK(reader->take(16).size() == 1);
}

TEST_CASE("OrderedOutput.smallWritesShareAChunk")
{
    auto fixture = WasiFixture {};
    auto const queued = std::make_shared<HostByteBudget>(std::size_t { 1 } << 20U);
    auto const output =
        std::make_shared<OrderedOutput>(fixture.loop(), fixture.standardOutput(), 1 << 20, queued);
    auto expected = std::string {};
    // Single bytes around one chunk too large to be appended to.
    for (auto const index: std::views::iota(0, 10'000))
    {
        auto const text =
            index == 5'000 ? std::string(5'000, 'x') : std::string(1, static_cast<char>('a' + (index % 26)));
        std::ignore = output->enqueue(bytesOf(text));
        expected += text;
    }
    CHECK(output->pending() == expected.size());
    CHECK(queued->held() == expected.size());
    std::ignore = fixture.loop().drain();
    CHECK(fixture.standardOutput().text() == expected);
    CHECK(queued->held() == 0);
}

TEST_CASE("OrderedOutput.roomWaitsForTheWriter")
{
    auto fixture = WasiFixture {};
    auto const output = std::make_shared<OrderedOutput>(fixture.loop(), fixture.standardOutput(), 2);
    std::ignore = output->enqueue(bytesOf("abc"));
    CHECK_FALSE(output->hasRoom());
    auto roomy = false;
    fixture.loop().spawn([](std::shared_ptr<OrderedOutput> out, bool* done) -> core::async::Task<void> {
        co_await out->room();
        *done = true;
    }(output, &roomy));
    std::ignore = fixture.loop().drain();
    CHECK(roomy);
    CHECK(fixture.standardOutput().text() == "abc");
}
