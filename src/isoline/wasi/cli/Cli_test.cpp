// SPDX-License-Identifier: Apache-2.0
// wasi:cli (P14a Task 13): environment, exit, standard streams and terminals, driven by a guest.

#include <core/Utils.hpp>
#include <core/net/NetError.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/api/Bindings.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/cli/ErrorMapping.hpp>
#include <isoline/wasi/cli/HostCli.hpp>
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
namespace api = isoline::component::api;
namespace typed = isoline::component::api::typed;

namespace
{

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

/// Writes @p text through the guest's open stdout stream, one write.
[[nodiscard]] uint32_t write(GuestRig& rig, std::string_view text)
{
    for (auto const [index, character]: std::views::zip(std::views::iota(uint32_t { 1024 }), text))
        run(rig, "poke", { index, static_cast<uint32_t>(static_cast<unsigned char>(character)) });
    return valueOf(rig.call("stdout-write", { static_cast<uint32_t>(text.size()) }));
}

/// The bytes the guest holds at 0 .. @p count.
[[nodiscard]] std::string bytesAt(GuestRig& rig, uint32_t count)
{
    auto text = std::string {};
    for (auto const at: std::views::iota(uint32_t { 0 }, count))
        text.push_back(static_cast<char>(valueOf(rig.call("byte", { at }))));
    return text;
}

} // namespace

TEST_CASE("Cli.argumentsAndEnvironmentFromGrants")
{
    auto fixture = WasiFixture {};
    auto grants = Grants {};
    grants.arguments = { "c.wasm", "a", "b" };
    grants.environment = { EnvironmentVariable { .name = "X", .value = "1" } };
    auto rig = GuestRig { fixture, CliGuest, grants };
    auto context = api::HostComponentContext { rig.store() };
    auto call = typed::HostCall { context };
    auto host = cli::HostEnvironment {};
    auto const arguments = host.getArguments(call);
    REQUIRE(arguments.has_value());
    CHECK(*arguments == std::vector<std::string> { "c.wasm", "a", "b" });
    auto const environment = host.getEnvironment(call);
    REQUIRE(environment.has_value());
    REQUIRE(environment->size() == 1);
    CHECK(std::get<0>(environment->front()) == "X");
    CHECK(std::get<1>(environment->front()) == "1");

    auto bare = GuestRig { fixture, CliGuest };
    auto bareContext = api::HostComponentContext { bare.store() };
    auto bareCall = typed::HostCall { bareContext };
    auto const none = host.getEnvironment(bareCall);
    REQUIRE(none.has_value());
    CHECK(none->empty());
}

TEST_CASE("Cli.initialCwd")
{
    auto fixture = WasiFixture {};
    auto host = cli::HostEnvironment {};
    auto bare = GuestRig { fixture, CliGuest };
    auto bareContext = api::HostComponentContext { bare.store() };
    auto bareCall = typed::HostCall { bareContext };
    auto const none = host.getInitialCwd(bareCall);
    REQUIRE(none.has_value());
    CHECK_FALSE(none->has_value());

    auto grants = Grants {};
    grants.initialWorkingDirectory = "/work";
    auto rig = GuestRig { fixture, CliGuest, grants };
    auto context = api::HostComponentContext { rig.store() };
    auto call = typed::HostCall { context };
    auto const cwd = host.getInitialCwd(call);
    REQUIRE(cwd.has_value());
    CHECK(*cwd == std::optional<std::string> { "/work" });
}

TEST_CASE("Exit.withCodeRecorded")
{
    auto fixture = WasiFixture {};
    auto rig = GuestRig { fixture, CliGuest };
    CHECK(rig.call("exit-with", { 42 }).end == CallEnd::Failed);
    REQUIRE(rig.context().exitRequest().has_value());
    CHECK(rig.context().exitRequest()->code == 42);
    CHECK(rig.store().isLockedDown());
}

TEST_CASE("Exit.resultMapping")
{
    auto fixture = WasiFixture {};
    auto ok = GuestRig { fixture, CliGuest };
    CHECK(ok.call("exit-ok").end == CallEnd::Failed);
    REQUIRE(ok.context().exitRequest().has_value());
    CHECK(ok.context().exitRequest()->code == 0);
    auto error = GuestRig { fixture, CliGuest };
    CHECK(error.call("exit-err").end == CallEnd::Failed);
    REQUIRE(error.context().exitRequest().has_value());
    CHECK(error.context().exitRequest()->code == 1);
}

TEST_CASE("Stdio.stdoutWritesInOrder")
{
    auto fixture = WasiFixture {};
    auto rig = GuestRig { fixture, CliGuest };
    run(rig, "stdout-open");
    for (auto const* text: { "a", "b", "c" })
    {
        auto const payload = write(rig, text);
        CHECK(statusOf(payload) == CopyStatus::Completed);
        CHECK(countOf(payload) == 1);
    }
    run(rig, "stdout-close");
    CHECK(valueOf(rig.call("stdout-future")) == FutureOk);
    CHECK(fixture.standardOutput().text() == "abc");
}

TEST_CASE("Stdio.writeThroughBeforeClose")
{
    auto fixture = WasiFixture {};
    auto rig = GuestRig { fixture, CliGuest };
    run(rig, "stdout-open");
    CHECK(countOf(write(rig, "READY")) == 5);
    // The stream is still open: what the guest wrote is out already (cli-stdout-flush).
    CHECK(fixture.standardOutput().text() == "READY");
}

TEST_CASE("Stdio.stdinEndResolves")
{
    auto fixture = WasiFixture { "xyz" };
    auto rig = GuestRig { fixture, CliGuest };
    run(rig, "stdin-open");
    auto const first = valueOf(rig.call("stdin-read", { 10 }));
    CHECK(statusOf(first) == CopyStatus::Completed);
    REQUIRE(countOf(first) == 3);
    CHECK(bytesAt(rig, 3) == "xyz");
    CHECK(statusOf(valueOf(rig.call("stdin-read", { 10 }))) == CopyStatus::Dropped);
    CHECK(valueOf(rig.call("stdin-future")) == FutureOk);
}

TEST_CASE("Stdio.stdinRemainderKept")
{
    auto fixture = WasiFixture { "abcdef" };
    auto rig = GuestRig { fixture, CliGuest };
    run(rig, "stdin-open");
    CHECK(countOf(valueOf(rig.call("stdin-read", { 2 }))) == 2);
    CHECK(bytesAt(rig, 2) == "ab");
    run(rig, "stdin-drop");
    run(rig, "stdin-open");
    auto const second = valueOf(rig.call("stdin-read", { 10 }));
    REQUIRE(countOf(second) == 4);
    CHECK(bytesAt(rig, 4) == "cdef");
}

TEST_CASE("Stdio.brokenPipeIsPipe")
{
    // Each code this operating system fails a write to a pipe nobody reads with: EPIPE on POSIX,
    // ERROR_BROKEN_PIPE and ERROR_NO_DATA on Windows (PipeRows<OS>.cpp).
    for (auto const systemCode: cli::pipeSystemCodes())
    {
        INFO("system code " << systemCode);
        auto fixture = WasiFixture {};
        fixture.standardOutput().failWith(core::net::NetError {
            .code = core::net::NetErrorCode::SystemError, .systemCode = systemCode, .context = "write" });
        auto rig = GuestRig { fixture, CliGuest };
        run(rig, "stdout-open");
        CHECK(statusOf(write(rig, "x")) == CopyStatus::Dropped);
        CHECK(valueOf(rig.call("stdout-future")) == futureError(2));
    }
}

TEST_CASE("Stdio.secondStdinStreamEnds")
{
    auto fixture = WasiFixture { "abc" };
    auto rig = GuestRig { fixture, CliGuest };
    run(rig, "stdin-open");
    // The first stream holds standard input; a second one ends at once with `io`.
    run(rig, "stdin-open");
    CHECK(valueOf(rig.call("stdin-read", { 10 })) == static_cast<uint32_t>(CopyStatus::Dropped));
    CHECK(valueOf(rig.call("stdin-future")) == futureError(0));
}

TEST_CASE("Terminals.presenceRows")
{
    auto fixture = WasiFixture {};
    auto rig = GuestRig { fixture, CliGuest };
    auto context = api::HostComponentContext { rig.store() };
    auto call = typed::HostCall { context };
    auto absent = cli::HostTerminals { fixture.services(), rig.host().resourceTypes() };
    auto const input = absent.getTerminalStdin(call);
    REQUIRE(input.has_value());
    CHECK_FALSE(input->has_value());
    auto const output = absent.getTerminalStdout(call);
    REQUIRE(output.has_value());
    CHECK_FALSE(output->has_value());
    auto const error = absent.getTerminalStderr(call);
    REQUIRE(error.has_value());
    CHECK_FALSE(error->has_value());

    // A terminal is a handle the store keeps: it is refused by a store none of whose instances imported its
    // type.
    fixture.useTerminals(TerminalPresence {
        .input = Terminal::Present, .output = Terminal::Absent, .error = Terminal::Present });
    auto present = cli::HostTerminals { fixture.services(), rig.host().resourceTypes() };
    CHECK_FALSE(present.getTerminalStdout(call).value().has_value());
    auto const refused = present.getTerminalStdin(call);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == static_cast<uint32_t>(typed::BindingFailureCode::AdoptRefused));
}

TEST_CASE("CliErrorRows.complete")
{
    for (auto const& [index, row]: ::core::views::enumerate(cli::CliErrorRows))
        CHECK(static_cast<std::size_t>(row.from) == index);
    auto const pipe = core::net::NetError { .code = core::net::NetErrorCode::SystemError,
                                            .systemCode = cli::pipeSystemCodes().front(),
                                            .context = {} };
    CHECK(cli::cliErrorOf(pipe) == cli::ErrorCode::Pipe);
    auto const other =
        core::net::NetError { .code = core::net::NetErrorCode::SystemError, .systemCode = 0, .context = {} };
    CHECK(cli::cliErrorOf(other) == cli::ErrorCode::Io);
    CHECK(cli::cliErrorOf(core::net::NetError {
              .code = core::net::NetErrorCode::BadHandle, .systemCode = 0, .context = {} })
          == cli::ErrorCode::Io);
}

TEST_CASE("Stdio.refusedEndsFailTheCall")
{
    // A store with no room for the stream (no host own at all) or for its future (one): read-via-stream fails
    // the call HostEndRefused, whether it pumps the input or, the input read by another stream, ends at once.
    for (auto const owns: { 0U, 1U })
    {
        INFO(owns);
        auto fixture = WasiFixture { "hello" };
        auto config = api::ComponentConfig {};
        config.limits.maxHostOwns = owns;
        auto rig = GuestRig { fixture, CliGuest, {}, WasiLimits {}, config };
        auto context = api::HostComponentContext { rig.store() };
        auto call = typed::HostCall { context };
        auto host = cli::HostStdin { fixture.services(), WasiLimits {} };
        auto const pumped = host.readViaStream(call);
        REQUIRE_FALSE(pumped.has_value());
        CHECK(pumped.error().code == static_cast<uint32_t>(WasiHostFailure::HostEndRefused));
        REQUIRE(rig.context().standardInput()->claim() == StdinClaim::Claimed);
        auto const ended = host.readViaStream(call);
        REQUIRE_FALSE(ended.has_value());
        CHECK(ended.error().code == static_cast<uint32_t>(WasiHostFailure::HostEndRefused));
    }
}

namespace
{

/// A guest that imports the terminal types, and nothing else: a store that may hold terminals.
constexpr auto TerminalGuest = std::string_view { R"((component
  (import "wasi:cli/terminal-input@0.3.3" (instance (export "terminal-input" (type (sub resource)))))
  (import "wasi:cli/terminal-output@0.3.3" (instance (export "terminal-output" (type (sub resource)))))
))" };

} // namespace

TEST_CASE("Terminals.presentTerminalIsAHandle")
{
    auto fixture = WasiFixture {};
    fixture.useTerminals(TerminalPresence {
        .input = Terminal::Present, .output = Terminal::Present, .error = Terminal::Absent });
    auto rig = GuestRig { fixture, TerminalGuest };
    auto context = api::HostComponentContext { rig.store() };
    auto call = typed::HostCall { context };
    auto terminals = cli::HostTerminals { fixture.services(), rig.host().resourceTypes() };
    auto const input = terminals.getTerminalStdin(call);
    REQUIRE(input.has_value());
    CHECK(input->has_value());
    auto const output = terminals.getTerminalStdout(call);
    REQUIRE(output.has_value());
    CHECK(output->has_value());
    auto const error = terminals.getTerminalStderr(call);
    REQUIRE(error.has_value());
    CHECK_FALSE(error->has_value());
}
