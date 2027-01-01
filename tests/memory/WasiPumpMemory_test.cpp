// SPDX-License-Identifier: Apache-2.0
// What one pump holds while it waits (#587), measured by the replaced operator new (AllocationCounter.cpp):
// its state, its guest's ends, its reserve, the frame of every coroutine that waits for another, and what the
// standard library adds to the wait itself (libstdc++'s std::deque allocates 576 bytes while it is empty). A
// pump counts for PumpHeldBytes, and one of an HTTP body for BodyHeldBytes, whatever the library; two chunks
// of ReservedChunkBytes of that are not its own.

#include <core/async/Task.hpp>
#include <core/http/Body.hpp>
#include <core/net/NetError.hpp>
#include <core/net/StandardStreams.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "AllocationCounter.hpp"
#include <isoline/wasi/HostBytes.hpp>
#include <isoline/wasi/Pump.hpp>
#include <isoline/wasi/SlotQueue.hpp>
#include <isoline/wasi/StandardStreams.hpp>
#include <isoline/wasi/cli/HostCli.hpp>
#include <isoline/wasi/http/Bodies.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>

using isoline::testing::AllocationScope;
using isoline::wasi::HeldBytes;
using isoline::wasi::PumpHeldBytes;
using isoline::wasi::PumpReserve;
using isoline::wasi::SlotQueue;
using isoline::wasi::http::BodyHeldBytes;
using isoline::wasi::http::GuestBodyChannel;
using isoline::wasi::testing::WasiFixture;

namespace
{

namespace pump = isoline::wasi::detail;
using CliError = isoline::wasi::cli::ErrorCode;
using HttpError = isoline::wasi::http::ErrorCode;

/// The two chunks a pump counts for beside what it holds itself.
constexpr auto ChunkBytes = 2 * isoline::wasi::ReservedChunkBytes;

/// How many times over a pump may hold what it counts for: once. Without optimization a coroutine's frame
/// keeps every temporary of its body, and a debug library's containers allocate for their checks; such a
/// build is held to twice as much, so that it still finds a block of 4,096 bytes.
#ifdef NDEBUG
constexpr auto BuildFactor = std::size_t { 1 };
#else
constexpr auto BuildFactor = std::size_t { 2 };
#endif

/// What keeps a pump waiting: dropped, it ends.
using Ends = std::vector<std::shared_ptr<void>>;

/// A source of nothing, for a pump that is never asked for anything.
class NoSource final: public isoline::wasi::IByteSource<CliError>
{
  public:
    [[nodiscard]] core::async::Task<std::expected<isoline::wasi::ByteChunk, CliError>> read(
        std::size_t /*maxBytes*/) override
    {
        co_return isoline::wasi::ByteChunk {};
    }
    void unread(std::vector<std::byte> /*bytes*/) noexcept override {}
    void abandon() noexcept override {}
};

/// An output that takes nothing until it is released.
class StalledOutput final: public core::net::IOutputStream
{
  public:
    explicit StalledOutput(core::net::EventLoop& loop): _released { loop } {}

    [[nodiscard]] core::async::Task<std::expected<std::size_t, core::net::NetError>> write(
        std::vector<std::byte> bytes) override
    {
        std::ignore = co_await _released.pop();
        co_return bytes.size();
    }

    /// Takes everything from now on.
    void release() { _released.close(); }

  private:
    SlotQueue<uint8_t> _released;
};

/// A body whose peer sends nothing.
class SilentReader final: public core::http::IBodyReader
{
  public:
    explicit SilentReader(core::net::EventLoop& loop): _loop { &loop } {}

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::BodyChunk>> read(
        std::size_t /*maxBytes*/) override
    {
        // A timer no clock of these tests reaches: a wait that adds no queue's bytes to the pump's.
        co_await _loop->delay(std::chrono::hours { 24 });
        co_return core::http::BodyChunk {};
    }
    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::Fields>> trailers() override
    {
        co_return core::http::Fields {};
    }

  private:
    core::net::EventLoop* _loop;
};

/// The sink of a guest's HTTP body, as Bodies.cpp has it.
class ChannelSink final: public isoline::wasi::IByteSink<HttpError>
{
  public:
    explicit ChannelSink(std::shared_ptr<GuestBodyChannel> channel) noexcept: _channel { std::move(channel) }
    {
    }

    [[nodiscard]] core::async::Task<std::expected<std::size_t, HttpError>> write(HeldBytes chunk) override
    {
        co_return co_await _channel->write(std::move(chunk));
    }
    [[nodiscard]] core::async::Task<std::expected<void, HttpError>> finish() override
    {
        _channel->finish();
        co_return std::expected<void, HttpError> {};
    }

  private:
    std::shared_ptr<GuestBodyChannel> _channel;
};

/// A connection that sends a guest's body: it asks for the next chunk until the body ends.
[[nodiscard]] core::async::Task<void> sendBody(std::shared_ptr<core::http::IBodySource> body)
{
    while (true)
    {
        auto const chunk = co_await body->next();
        if (!chunk || chunk->end == core::http::BodyEnd::Reached)
            co_return;
    }
}

/// A chunk of one byte.
[[nodiscard]] HeldBytes oneByte()
{
    return HeldBytes { .bytes = std::vector<std::byte>(1) };
}

/// Whether the guest asked for bytes.
enum class Asked : uint8_t
{
    No,
    Yes,
};

/// A pump to a guest from @p source, with both of the guest's ends.
/// @param asked Whether the guest asked for bytes.
template <typename Error>
[[nodiscard]] Ends pumpTo(core::net::EventLoop& loop,
                          std::shared_ptr<isoline::wasi::IByteSource<Error>> source,
                          PumpReserve reserve,
                          Asked asked)
{
    using State = pump::ToGuestState<Error>;
    auto state = std::make_shared<State>(loop);
    state->source = source;
    auto ends = Ends { std::make_shared<pump::ToGuestProducer<Error>>(state),
                       std::make_shared<pump::PumpFutureProducer<Error, State>>(state) };
    if (asked == Asked::Yes)
    {
        state->read = pump::SourceRead::Wanted;
        state->demand.push(uint8_t { 1 });
    }
    pump::spawnOn(loop, pump::runToGuest<Error>(state, std::move(source), std::move(reserve), 65'536));
    return ends;
}

/// A pump from a guest to @p sink, with both of the guest's ends; @p chunks of one byte written to it.
template <typename Error>
[[nodiscard]] Ends pumpFrom(core::net::EventLoop& loop,
                            std::shared_ptr<isoline::wasi::IByteSink<Error>> sink,
                            PumpReserve reserve,
                            int chunks)
{
    using State = pump::FromGuestState<Error>;
    auto state = std::make_shared<State>(loop);
    auto ends = Ends { std::make_shared<pump::FromGuestConsumer<Error>>(state, reserve, 65'536),
                       std::make_shared<pump::PumpFutureProducer<Error, State>>(state) };
    for ([[maybe_unused]] auto const chunk: std::views::iota(0, chunks))
        state->chunks.push(oneByte());
    pump::spawnOn(loop, pump::runFromGuest<Error>(state, std::move(sink), std::move(reserve)));
    return ends;
}

/// Makes pumps with @p make until they wait, and checks that one holds no more than it counts for without its
/// two chunks; drops them, and ends with the loop idle.
/// @param wait What it waits for.
/// @param held What one counts for.
/// @param make Makes one on a reserve.
/// @param release Ends what dropping the guest's ends does not.
void checkWait(
    WasiFixture& fixture,
    std::string_view wait,
    std::size_t held,
    std::function<Ends(PumpReserve)> const& make,
    std::function<void()> const& release = [] {})
{
    constexpr auto Pumps = std::size_t { 64 };
    auto const budget = std::make_shared<isoline::wasi::HostByteBudget>(2 * Pumps * held);
    auto pumps = std::vector<Ends> {};
    pumps.reserve(2 * Pumps);
    auto const start = [&] {
        for ([[maybe_unused]] auto const pump: std::views::iota(std::size_t { 0 }, Pumps))
            pumps.push_back(make(isoline::wasi::reservePump(budget, held)));
        std::ignore = fixture.loop().drain();
    };
    // The first ones make what the loop keeps for any number of them.
    start();
    auto const scope = AllocationScope {};
    start();
    auto const each = scope.retainedBytes() / Pumps;
    auto const most = BuildFactor * (held - ChunkBytes);
    INFO(std::format("{}: {} bytes each, {} may be", wait, each, most));
    CHECK(budget->held() == 2 * Pumps * held); // None ended.
    CHECK(each > 0);
    CHECK(each <= most);
    pumps.clear();
    release();
    std::ignore = fixture.loop().drain();
    CHECK(budget->held() == 0);
}

} // namespace

TEST_CASE("WasiMemory.waitingPumpsHoldWhatTheyCount")
{
    auto fixture = WasiFixture {};
    auto& loop = fixture.loop();
    checkWait(fixture, "the guest to ask", PumpHeldBytes, [&](PumpReserve reserve) {
        return pumpTo<CliError>(loop, std::make_shared<NoSource>(), std::move(reserve), Asked::No);
    });
    {
        auto output = StalledOutput { loop };
        auto const ordered = std::make_shared<isoline::wasi::OrderedOutput>(loop, output, 65'536);
        auto const sink = [&] {
            return std::make_shared<isoline::wasi::cli::OutputStreamSink>(ordered);
        };
        checkWait(fixture, "a chunk of the guest's", PumpHeldBytes, [&](PumpReserve reserve) {
            return pumpFrom<CliError>(loop, sink(), std::move(reserve), 0);
        });
        checkWait(
            fixture,
            "a standard output that stands still",
            PumpHeldBytes,
            [&](PumpReserve reserve) { return pumpFrom<CliError>(loop, sink(), std::move(reserve), 1); },
            [&] { output.release(); });
    }
    // A guest's HTTP body waits twice: its pump for the guest, and the connection for the pump.
    checkWait(fixture, "a chunk of an HTTP body", BodyHeldBytes, [&](PumpReserve reserve) {
        auto const channel = std::make_shared<GuestBodyChannel>(loop);
        auto ends = pumpFrom<HttpError>(loop, std::make_shared<ChannelSink>(channel), std::move(reserve), 0);
        pump::spawnOn(loop,
                      sendBody(std::make_shared<isoline::wasi::http::GuestBodySource>(
                          channel, std::nullopt, isoline::wasi::http::BodyOf::Request)));
        return ends;
    });
    checkWait(fixture, "the peer of an HTTP body", BodyHeldBytes, [&](PumpReserve reserve) {
        return pumpTo<HttpError>(loop,
                                 std::make_shared<isoline::wasi::http::BodyReaderSource>(
                                     loop,
                                     std::make_shared<SilentReader>(loop),
                                     std::make_shared<isoline::wasi::http::IncomingTrailersState>()),
                                 std::move(reserve),
                                 Asked::Yes);
    });
}
