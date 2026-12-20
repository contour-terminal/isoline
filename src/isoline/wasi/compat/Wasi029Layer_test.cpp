// SPDX-License-Identifier: Apache-2.0
// The WASI 0.2.9 layer's functions no pinned guest reaches (D11's substitutes, tests/wasi/Substitutes.hpp),
// called on the layer's own hosts: wasi:io's streams and error, and the standard-stream and terminal getters,
// over core-cpp's native streams on files of a temporary directory; the monotonic clock and the environment
// over the fixture's doubles.
#include <core/async/Task.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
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
