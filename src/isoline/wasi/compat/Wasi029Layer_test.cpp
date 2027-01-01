// SPDX-License-Identifier: Apache-2.0
// The WASI 0.2.9 layer's functions no pinned guest reaches (D11's substitutes, tests/wasi/Substitutes.hpp),
// called on the layer's own hosts: wasi:io's streams and error, and the standard-stream and terminal getters,
// over core-cpp's native streams on files of a temporary directory; the monotonic clock and the environment
// over the fixture's doubles.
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
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wasi/Grants.hpp>
#include <isoline/wasi/StandardStreams.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/compat/HostIo.hpp>
#include <isoline/wasi/compat/Wasi029.hpp>
#include <isoline/wasi/testing/NativeStandardStreams.hpp>
#include <isoline/wasi/testing/Wasi029Guest.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

using namespace isoline::wasi;
using isoline::wasi::testing::GuestRig;
using isoline::wasi::testing::NativeStandardStreams;
using isoline::wasi::testing::OutputAccess;
using isoline::wasi::testing::StandardFile;
using isoline::wasi::testing::Wasi029Guest;
using isoline::wasi::testing::WasiFixture;
namespace api = isoline::component::api;
namespace typed = isoline::component::api::typed;
namespace io = isoline::wasi::generated::io;

namespace
{

/// A store of the 0.2.9 guest over a fixture, the layer's hosts over the same services, and calls of them
/// driven on the calling thread.
struct Layer
{
    /// Over the fixture's doubles, the store's context of @p grants.
    explicit Layer(Grants grants = {}):
        rig { fixture, Wasi029Guest, std::move(grants) }, context { rig.store() }
    {
    }

    /// Over native standard streams: standard input holds @p input, standard output and error are opened as
    /// @p outputs says.
    Layer(std::string_view input, OutputAccess outputs):
        streams { std::in_place, fixture, input, outputs },
        rig { fixture, Wasi029Guest },
        context { rig.store() }
    {
    }

    /// A call in the store.
    [[nodiscard]] typed::HostCall call() { return typed::HostCall { context }; }

    /// Drives @p task, which may hop onto the event loop, to its end.
    template <typename T>
    [[nodiscard]] typed::HostResult<T> drive(core::async::Task<typed::HostResult<T>> task)
    {
        task.handle().resume();
        for ([[maybe_unused]] auto const round: std::views::iota(0, 10'000))
        {
            if (task.done())
                break;
            if (fixture.loop().drain() == 0)
                break;
        }
        REQUIRE(task.done());
        return task.result();
    }

    /// Drives @p task to its end and REQUIREs its host result.
    template <typename T>
    [[nodiscard]] T value(core::async::Task<typed::HostResult<T>> task)
    {
        auto result = drive(std::move(task));
        REQUIRE(result.has_value());
        return std::move(*result);
    }

    /// The object @p handle names, of resource type @p type.
    template <typename Interface, typename Handle>
    [[nodiscard]] Interface& object(api::HostResourceType const& type, Handle const& handle)
    {
        auto made = call();
        auto* const found = made.object<Interface>(type, handle);
        REQUIRE(found != nullptr);
        return *found;
    }

    /// The world's resource types.
    [[nodiscard]] generated::ResourceTypes const& types() const { return rig.host().resourceTypes(); }

    WasiFixture fixture {};
    std::optional<NativeStandardStreams> streams {};
    GuestRig rig;
    api::HostComponentContext context;
    compat::Wasi029Hosts hosts = compat::makeWasi029Hosts(fixture.services(), WasiLimits {}, types());
};

/// The value of a host result that is one (REQUIREd).
template <typename T>
[[nodiscard]] T valueOf(typed::HostResult<T> result)
{
    REQUIRE(result.has_value());
    return std::move(*result);
}

/// The success of a stream result (REQUIREd).
template <typename T>
[[nodiscard]] T succeeded(compat::StreamResult<T> result)
{
    REQUIRE(result.has_value());
    return std::move(*result);
}

/// Whether @p result failed `closed`.
template <typename T>
[[nodiscard]] bool isClosed(compat::StreamResult<T> const& result)
{
    return !result.has_value() && std::holds_alternative<typed::Case<"closed", typed::Unit>>(result.error());
}

/// The bytes of @p text as a guest's list<u8>.
[[nodiscard]] std::vector<uint8_t> listOf(std::string_view text)
{
    auto list = std::vector<uint8_t> {};
    for (auto const character: text)
        list.push_back(static_cast<uint8_t>(character));
    return list;
}

/// @p list as text.
[[nodiscard]] std::string textOf(std::vector<uint8_t> const& list)
{
    auto text = std::string {};
    for (auto const byte: list)
        text.push_back(static_cast<char>(byte));
    return text;
}

} // namespace

TEST_CASE("Wasi029Layer.stdoutWritesReachTheFile")
{
    auto layer = Layer { "", OutputAccess::Writable };
    auto made = layer.call();
    auto const stdoutHandle = valueOf(layer.hosts.stdio->getStdout(made));
    auto& out = layer.object<io::streams::IOutputStream>(layer.types().ioStreamsOutputStream, stdoutHandle);
    CHECK(succeeded(valueOf(out.checkWrite(made))) == WasiLimits {}.maxOutputBacklog);
    std::ignore = succeeded(valueOf(out.write(made, listOf("ab"))));
    std::ignore = succeeded(valueOf(out.flush(made)));
    std::ignore = succeeded(layer.value(out.blockingWriteAndFlush(layer.call(), listOf("cd"))));
    CHECK(layer.streams->text(StandardFile::Output) == "abcd");
    std::ignore = succeeded(valueOf(out.writeZeroes(made, 2)));
    std::ignore = succeeded(layer.value(out.blockingWriteZeroesAndFlush(layer.call(), 1)));
    std::ignore = succeeded(layer.value(out.blockingFlush(layer.call())));
    CHECK(layer.streams->text(StandardFile::Output) == std::string { "abcd\0\0\0", 7 });
    // Nothing is queued now: the stream has room.
    auto const pollable = valueOf(out.subscribe(made));
    CHECK(valueOf(layer.object<io::poll::IPollable>(layer.types().ioPollPollable, pollable).ready(made)));
    CHECK(layer.streams->text(StandardFile::Error).empty());
    // Standard error is a stream of its own, written the way Rust's std writes a panic's message.
    auto const stderrHandle = valueOf(layer.hosts.stdio->getStderr(made));
    auto& error = layer.object<io::streams::IOutputStream>(layer.types().ioStreamsOutputStream, stderrHandle);
    REQUIRE(succeeded(valueOf(error.checkWrite(made))) >= 5);
    std::ignore = succeeded(valueOf(error.write(made, listOf("panic"))));
    std::ignore = succeeded(layer.value(error.blockingFlush(layer.call())));
    CHECK(layer.streams->text(StandardFile::Error) == "panic");
    CHECK(layer.streams->text(StandardFile::Output) == std::string { "abcd\0\0\0", 7 });
}

TEST_CASE("Wasi029Layer.stdinReadsSkipsAndSplices")
{
    auto layer = Layer { "hello world", OutputAccess::Writable };
    auto made = layer.call();
    auto const stdinHandle = valueOf(layer.hosts.stdio->getStdin(made));
    auto const stdoutHandle = valueOf(layer.hosts.stdio->getStdout(made));
    auto& in = layer.object<io::streams::IInputStream>(layer.types().ioStreamsInputStream, stdinHandle);
    auto& out = layer.object<io::streams::IOutputStream>(layer.types().ioStreamsOutputStream, stdoutHandle);
    // Nothing is read until something waits: a read now is empty, and the input's pollable not ready.
    CHECK(succeeded(valueOf(in.read(made, 4))).empty());
    auto const pollable = valueOf(in.subscribe(made));
    auto& readiness = layer.object<io::poll::IPollable>(layer.types().ioPollPollable, pollable);
    CHECK_FALSE(valueOf(readiness.ready(made)));
    REQUIRE(layer.drive(readiness.block(layer.call())).has_value());
    CHECK(valueOf(readiness.ready(made)));
    CHECK(textOf(succeeded(valueOf(in.read(made, 2)))) == "he");
    CHECK(succeeded(valueOf(in.skip(made, 1))) == 1);
    CHECK(textOf(succeeded(layer.value(in.blockingRead(layer.call(), 3)))) == "lo ");
    CHECK(succeeded(layer.value(in.blockingSkip(layer.call(), 2))) == 2);
    CHECK(succeeded(valueOf(out.splice(made, stdinHandle.borrow(), 2))) == 2);
    CHECK(succeeded(layer.value(out.blockingSplice(layer.call(), stdinHandle.borrow(), 16))) == 1);
    std::ignore = succeeded(layer.value(out.blockingFlush(layer.call())));
    CHECK(layer.streams->text(StandardFile::Output) == "rld");
    // The file ended: every read is closed from now on.
    CHECK(isClosed(layer.value(in.blockingRead(layer.call(), 1))));
    CHECK(isClosed(valueOf(in.read(made, 1))));
}

TEST_CASE("Wasi029Layer.writeFailureDescribed")
{
    // Standard output open for reading only: the OS refuses the write, which the stream reports once as
    // last-operation-failed, with an error whose debug string describes it, and as closed from then on.
    auto layer = Layer { "", OutputAccess::ReadOnly };
    auto made = layer.call();
    auto const stdoutHandle = valueOf(layer.hosts.stdio->getStdout(made));
    auto& out = layer.object<io::streams::IOutputStream>(layer.types().ioStreamsOutputStream, stdoutHandle);
    std::ignore = succeeded(valueOf(out.write(made, listOf("lost"))));
    auto flushed = layer.value(out.blockingFlush(layer.call()));
    REQUIRE_FALSE(flushed.has_value());
    using Failed = typed::Case<"last-operation-failed", typed::Own<io::error::IError>>;
    REQUIRE(std::holds_alternative<Failed>(flushed.error()));
    auto const& error = std::get<Failed>(flushed.error()).value;
    auto const message =
        valueOf(layer.object<io::error::IError>(layer.types().ioErrorError, error).toDebugString(made));
    CHECK_FALSE(message.empty());
    CHECK(isClosed(valueOf(out.checkWrite(made))));
    CHECK(layer.streams->text(StandardFile::Output).empty());
}

TEST_CASE("Wasi029Layer.terminalsOfFilesAreAbsent")
{
    // core-cpp sees no terminal in a file, so the 0.2.9 getters give none (a terminal's handle is
    // TerminalPresence's, as wasi:cli@0.3.2's, and needs a terminal, which a test has none of).
    auto layer = Layer { "", OutputAccess::Writable };
    auto made = layer.call();
    CHECK(layer.streams->terminals().input == Terminal::Absent);
    CHECK(layer.streams->terminals().output == Terminal::Absent);
    CHECK(layer.streams->terminals().error == Terminal::Absent);
    CHECK_FALSE(valueOf(layer.hosts.terminals->getTerminalStdin(made)).has_value());
    CHECK_FALSE(valueOf(layer.hosts.terminals->getTerminalStdout(made)).has_value());
    CHECK_FALSE(valueOf(layer.hosts.terminals->getTerminalStderr(made)).has_value());
}

TEST_CASE("Wasi029Layer.monotonicClockIsTheLoops")
{
    auto layer = Layer {};
    auto made = layer.call();
    auto& clock = *layer.hosts.clock;
    auto const before = valueOf(clock.now(made));
    layer.fixture.clock().advance(std::chrono::microseconds { 5 });
    CHECK(valueOf(clock.now(made)) - before == 5'000);
    CHECK(valueOf(clock.resolution(made)) > 0);
    auto const pollable = valueOf(clock.subscribeInstant(made, valueOf(clock.now(made)) + 1'000));
    auto& deadline = layer.object<io::poll::IPollable>(layer.types().ioPollPollable, pollable);
    CHECK_FALSE(valueOf(deadline.ready(made)));
    layer.fixture.clock().advance(std::chrono::microseconds { 1 });
    CHECK(valueOf(deadline.ready(made)));
}

TEST_CASE("Wasi029Layer.environmentIsTheContexts")
{
    auto layer = Layer { Grants { .arguments = { "guest.wasm", "one", "two" },
                                  .environment = { EnvironmentVariable { .name = "A", .value = "1" } },
                                  .directories = {},
                                  .initialWorkingDirectory = "/w" } };
    auto made = layer.call();
    CHECK(valueOf(layer.hosts.cli->getArguments(made))
          == std::vector<std::string> { "guest.wasm", "one", "two" });
    CHECK(valueOf(layer.hosts.cli->initialCwd(made)) == std::optional<std::string> { "/w" });
    CHECK(valueOf(layer.hosts.cli->getEnvironment(made))
          == std::vector<std::tuple<std::string, std::string>> { { "A", "1" } });
}

namespace
{

/// stream-error's `last-operation-failed`.
using LastOperationFailed = typed::Case<"last-operation-failed", typed::Own<io::error::IError>>;

/// Whether @p result failed `last-operation-failed`.
template <typename T>
[[nodiscard]] bool isLastOperationFailed(compat::StreamResult<T> const& result)
{
    return !result.has_value() && std::holds_alternative<LastOperationFailed>(result.error());
}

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

/// The 0.2.9 streams of a layer, made over outputs and inputs of the test's own: each with a report of its
/// own, so a failure is reported once per stream.
struct OwnStreams
{
    explicit OwnStreams(Layer& over): layer { &over } {}

    /// The shares of a new stream.
    [[nodiscard]] compat::StreamShares shares() const
    {
        return compat::StreamShares { .types = &layer->types(),
                                      .loop = &layer->fixture.loop(),
                                      .limits = {} };
    }

    /// An output-stream over @p output.
    [[nodiscard]] std::unique_ptr<compat::HostOutputStream> output(
        std::shared_ptr<OrderedOutput> output) const
    {
        return std::make_unique<compat::HostOutputStream>(std::move(output), shares());
    }

    /// An input-stream over @p input, adopted by the store.
    [[nodiscard]] typed::Own<io::streams::IInputStream> input(core::net::IInputStream& input) const
    {
        auto reader = std::make_shared<StandardInputReader>(
            layer->fixture.loop(), std::make_shared<StandardInputState>(64), input, 64);
        auto made = layer->call();
        auto own = made.adopt<io::streams::IInputStream>(
            layer->types().ioStreamsInputStream,
            std::make_unique<compat::HostInputStream>(std::move(reader), shares()));
        REQUIRE(own.has_value());
        return std::move(*own);
    }

    /// The fixture's standard output, as an output of @p capacity bytes.
    [[nodiscard]] std::shared_ptr<OrderedOutput> standardOutput(std::size_t capacity = 64) const
    {
        return std::make_shared<OrderedOutput>(
            layer->fixture.loop(), layer->fixture.standardOutput(), capacity);
    }

    Layer* layer;
};

/// Drives @p task, which was started, to its end over the layer's loop, and REQUIREs its host result.
template <typename T>
[[nodiscard]] T finished(Layer& layer, core::async::Task<typed::HostResult<T>>& task)
{
    for ([[maybe_unused]] auto const round: std::views::iota(0, 10'000))
    {
        if (task.done())
            break;
        if (layer.fixture.loop().drain() == 0)
            break;
    }
    REQUIRE(task.done());
    auto result = task.result();
    REQUIRE(result.has_value());
    return std::move(*result);
}

/// A borrow that names no object of the store.
template <typename R>
[[nodiscard]] typed::Borrow<R> noObject()
{
    return typed::detail::HandleAccess::borrow<R>(isoline::component::canonical::ResourceValue {
        .type = {}, .rep = 777, .ownership = isoline::component::canonical::Ownership::Borrow });
}

} // namespace

TEST_CASE("Wasi029Layer.contractsTrap")
{
    // What wasi:io traps on: a blocking write past 4096 bytes, zeroes past the permit, a poll of nothing, and
    // handles that name nothing.
    auto layer = Layer {};
    auto streams = OwnStreams { layer };
    auto made = layer.call();
    auto out = streams.output(streams.standardOutput(8));
    CHECK_FALSE(
        layer.drive(out->blockingWriteAndFlush(layer.call(), std::vector<uint8_t>(4097))).has_value());
    CHECK_FALSE(layer.drive(out->blockingWriteZeroesAndFlush(layer.call(), 1 << 20)).has_value());
    CHECK_FALSE(out->writeZeroes(made, 9).has_value());
    CHECK_FALSE(out->splice(made, noObject<io::streams::IInputStream>(), 1).has_value());
    CHECK_FALSE(
        layer.drive(out->blockingSplice(layer.call(), noObject<io::streams::IInputStream>(), 1)).has_value());
    CHECK_FALSE(layer.drive(layer.hosts.poll->poll(layer.call(), {})).has_value());
    CHECK_FALSE(
        layer.drive(layer.hosts.poll->poll(layer.call(), { noObject<io::poll::IPollable>() })).has_value());
    CHECK(layer.fixture.standardOutput().text().empty());
}

TEST_CASE("Wasi029Layer.outputFailureReportedOncePerStream")
{
    // The output failed before any of these streams asked: each reports it once, as last-operation-failed,
    // through whichever call comes first, and is closed from then on.
    auto layer = Layer {};
    auto streams = OwnStreams { layer };
    auto made = layer.call();
    auto const output = streams.standardOutput();
    layer.fixture.standardOutput().failWith(
        core::net::makeNetError(core::net::NetErrorCode::SystemError, 32));
    std::ignore = output->enqueue({ std::byte { 1 } });
    std::ignore = layer.fixture.loop().drain();
    REQUIRE(output->failure().has_value());
    auto input = FailingInput {};
    auto const source = streams.input(input);

    auto writer = streams.output(output);
    CHECK(isLastOperationFailed(valueOf(writer->write(made, listOf("x")))));
    CHECK(isClosed(valueOf(writer->checkWrite(made))));
    CHECK(isClosed(layer.value(writer->blockingFlush(layer.call()))));
    CHECK(isClosed(valueOf(writer->splice(made, source.borrow(), 1))));
    CHECK(isClosed(layer.value(writer->blockingSplice(layer.call(), source.borrow(), 1))));

    auto checker = streams.output(output);
    CHECK(isLastOperationFailed(valueOf(checker->checkWrite(made))));

    auto splicer = streams.output(output);
    CHECK(isLastOperationFailed(layer.value(splicer->blockingSplice(layer.call(), source.borrow(), 1))));
}

TEST_CASE("Wasi029Layer.inputFailureReportedOnceThenClosed")
{
    // Standard input failed: the input-stream reports it once, closed after; a splice from it passes its
    // stream-error on.
    auto layer = Layer {};
    auto streams = OwnStreams { layer };
    auto made = layer.call();
    auto input = FailingInput {};
    auto const source = streams.input(input);
    auto& in = layer.object<io::streams::IInputStream>(layer.types().ioStreamsInputStream, source);
    CHECK(isLastOperationFailed(layer.value(in.blockingRead(layer.call(), 4))));
    CHECK(isClosed(valueOf(in.read(made, 4))));
    auto out = streams.output(streams.standardOutput());
    CHECK(isClosed(valueOf(out->splice(made, source.borrow(), 4))));
    CHECK(isClosed(layer.value(out->blockingSplice(layer.call(), source.borrow(), 4))));
    CHECK(layer.fixture.standardOutput().text().empty());
}

TEST_CASE("Wasi029Layer.concurrentFlushesShareOneReport")
{
    // Two blocking flushes wait when the output fails: one reports the failure, the other finds it reported.
    auto layer = Layer {};
    auto streams = OwnStreams { layer };
    auto out = streams.output(streams.standardOutput());
    layer.fixture.standardOutput().failWith(
        core::net::makeNetError(core::net::NetErrorCode::SystemError, 32));
    auto first = out->blockingWriteAndFlush(layer.call(), listOf("a"));
    auto second = out->blockingWriteAndFlush(layer.call(), listOf("b"));
    first.handle().resume();
    second.handle().resume();
    auto const firstResult = finished(layer, first);
    auto const secondResult = finished(layer, second);
    CHECK(isLastOperationFailed(firstResult) != isLastOperationFailed(secondResult));
    CHECK(isClosed(firstResult) != isClosed(secondResult));
}

TEST_CASE("Wasi029Layer.pollWaitsForTheFirstReady")
{
    auto layer = Layer {};
    auto made = layer.call();
    auto& clock = *layer.hosts.clock;
    auto const soon = valueOf(clock.subscribeInstant(made, valueOf(clock.now(made)) + 1'000));
    auto const later = valueOf(clock.subscribeInstant(made, valueOf(clock.now(made)) + 2'000));
    auto polled = layer.hosts.poll->poll(layer.call(), { soon.borrow(), later.borrow() });
    polled.handle().resume();
    std::ignore = layer.fixture.loop().drain();
    CHECK_FALSE(polled.done());
    layer.fixture.clock().advance(std::chrono::microseconds { 1 });
    CHECK(finished(layer, polled) == std::vector<uint32_t> { 0 });
}

TEST_CASE("Wasi029Layer.blockOnAFullOutputWaitsForRoom")
{
    auto layer = Layer {};
    auto streams = OwnStreams { layer };
    auto made = layer.call();
    auto out = streams.output(streams.standardOutput(2));
    std::ignore = succeeded(valueOf(out->write(made, listOf("ab"))));
    auto const pollable = valueOf(out->subscribe(made));
    auto& room = layer.object<io::poll::IPollable>(layer.types().ioPollPollable, pollable);
    CHECK_FALSE(valueOf(room.ready(made)));
    REQUIRE(layer.drive(room.block(layer.call())).has_value());
    CHECK(valueOf(room.ready(made)));
    CHECK(layer.fixture.standardOutput().text() == "ab");
}

TEST_CASE("Wasi029Layer.aBlockingWriteQueuesNothingWithoutRoom")
{
    // However many of a guest's threads write at once, each waits until the writer made room before it
    // queues its bytes.
    auto layer = Layer {};
    auto streams = OwnStreams { layer };
    auto made = layer.call();
    auto const output = streams.standardOutput(2);
    auto out = streams.output(output);
    std::ignore = succeeded(valueOf(out->write(made, listOf("ab"))));
    auto written = out->blockingWriteAndFlush(layer.call(), listOf("cdef"));
    written.handle().resume();
    CHECK_FALSE(written.done());
    CHECK(output->pending() == 2);
    std::ignore = succeeded(finished(layer, written));
    CHECK(layer.fixture.standardOutput().text() == "abcdef");
}

TEST_CASE("Wasi029Layer.blockingSpliceWaitsForRoomAndTakesThePermit")
{
    // blocking-splice blocks until the output-stream is ready for writing, then reads no more than it
    // permits: splicing into a full output never grows its backlog past its capacity.
    auto layer = Layer {};
    auto streams = OwnStreams { layer };
    auto made = layer.call();
    auto const output = streams.standardOutput(2);
    auto out = streams.output(output);
    std::ignore = succeeded(valueOf(out->write(made, listOf("ab"))));
    auto input = isoline::wasi::testing::MemoryInputStream { "cdef" };
    auto const source = streams.input(input);
    CHECK(succeeded(layer.value(out->blockingSplice(layer.call(), source.borrow(), 16))) == 2);
    CHECK(output->pending() <= output->capacity());
    std::ignore = succeeded(layer.value(out->blockingFlush(layer.call())));
    CHECK(layer.fixture.standardOutput().text() == "abcd");
}
