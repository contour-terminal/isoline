// SPDX-License-Identifier: Apache-2.0
// The two steps of a run, prepare and drive, as a debug session takes them: from a plain call within a verb,
// by a loop nested in the verb's (NestedLoop_test.cpp), with a hook between the guest's turns. `run` itself
// is RunVerb_test.cpp's and tests/cli/component_run.py's.
#include <core/async/Task.hpp>
#include <core/fs/testing/InMemoryDescriptorFileSystem.hpp>
#include <core/net/EventLoop.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/cli/ComponentRun.hpp>
#include <isoline/cli/GuestDrive.hpp>
#include <isoline/cli/ModuleRun.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/ToolRuntime.hpp>
#include <isoline/cli/UserDirectories.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/VerbSupport.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/MemoryFiles.hpp>
#include <isoline/cli/testing/ToolEnvironmentFixture.hpp>
#include <isoline/text/TextLimits.hpp>

using isoline::cli::ExitCode;
using isoline::cli::GuestEndKind;
using isoline::cli::GuestOutcome;
using isoline::cli::ITurnHook;
using isoline::cli::loadComponent;
using isoline::cli::PreparedComponent;
using isoline::cli::PreparedModule;
using isoline::cli::prepareModule;
using isoline::cli::Refusal;
using isoline::cli::Turn;
using isoline::cli::VerbArguments;
using isoline::cli::VerbContext;
using isoline::cli::VerbOption;

namespace
{

/// Counts how often it is asked, and ends the guest from a given time on.
class CountingHook final: public ITurnHook
{
  public:
    /// @param end How often it lets the guest go on; none: always.
    explicit CountingHook(std::optional<int> end = std::nullopt) noexcept: _end { end } {}

    [[nodiscard]] Turn betweenTurns() override
    {
        ++_asked;
        return _end && _asked > *_end ? Turn::End : Turn::GoOn;
    }

    /// @return How often it was asked.
    [[nodiscard]] int asked() const noexcept { return _asked; }

  private:
    std::optional<int> _end;
    int _asked = 0;
};

/// The tool's world on a real loop: a user with a home in an in-memory file system, and what was printed.
struct World
{
    isoline::cli::ToolRuntime runtime {};
    isoline::cli::testing::ToolEnvironmentFixture tool {};
    core::fs::testing::InMemoryDescriptorFileSystem fileSystem { runtime.home(),
                                                                 runtime.blocking(),
                                                                 tool.files.clock() };
    isoline::cli::testing::MemoryFiles files {};
    std::ostringstream output {};
    std::ostringstream diagnostics {};
    isoline::cli::ToolEnvironment environment { .fileSystem = fileSystem,
                                                .random = tool.random,
                                                .clock = tool.files.clock(),
                                                .cpuProbe = tool.cpuProbe,
                                                .pageSizeProbe = tool.pageSizeProbe,
                                                .faultHandlers = tool.faultHandlers,
                                                .alternateStack = tool.alternateStack,
                                                .directories = directories(),
                                                .workingDirectory = std::nullopt,
                                                .loop = &runtime.loop() };

    World() { fileSystem.addDirectory(root() + "home/user"); }

    /// @return The model's root in a path, which it spells without its leading slash.
    [[nodiscard]] static std::string root()
    {
        return std::filesystem::path { "/" }.is_absolute() ? std::string {} : std::string { "C:/" };
    }

    [[nodiscard]] static isoline::cli::UserDirectories directories()
    {
        auto const home = root().empty() ? std::string { "/home/user" } : root() + "home/user";
        return isoline::cli::UserDirectories { .keyBase = std::filesystem::path { home + "/.config" },
                                               .keyPath = { "isoline" },
                                               .cacheBase = std::filesystem::path { home + "/.cache" },
                                               .cachePath = { "isoline" } };
    }

    [[nodiscard]] VerbContext context()
    {
        return VerbContext { .files = files,
                             .output = output,
                             .diagnostics = diagnostics,
                             .environment = environment,
                             .features = isoline::cli::FeatureChoice::All,
                             .limits = {},
                             .objects = {} };
    }

    /// The binary of @p text.
    [[nodiscard]] std::vector<std::byte> binary(std::string_view text)
    {
        auto const bytes = std::as_bytes(std::span { text });
        auto compiled = isoline::cli::binaryOf({ bytes.begin(), bytes.end() }, context(), "guest.wat");
        REQUIRE(compiled.has_value());
        return std::move(*compiled);
    }

    /// Calls @p body within a verb, whose loop runs.
    template <typename Body>
    auto withinAVerb(Body body)
    {
        auto const verb = [](core::net::EventLoop* loop, Body call) -> core::async::Task<decltype(call())> {
            co_await loop->delay(std::chrono::milliseconds { 0 });
            co_return call();
        };
        return runtime.run(verb(&runtime.loop(), std::move(body)));
    }

    /// Prepares the module @p text on the interpreter and drives it, both from one call within a verb.
    [[nodiscard]] GuestOutcome runModule(std::string_view text, std::string invoke, ITurnHook* turns)
    {
        auto arguments = VerbArguments { .input = "guest.wat", .options = {}, .trailing = {} };
        arguments.options[static_cast<std::size_t>(VerbOption::Invoke)] = std::move(invoke);
        arguments.options[static_cast<std::size_t>(VerbOption::Engine)] = "interpreter";
        return withinAVerb([&] {
            auto const prepared =
                runtime.loop().blockOn(prepareModule(context(), arguments, std::nullopt, binary(text)));
            return prepared.and_then([&](PreparedModule const& module) { return module.drive(turns); });
        });
    }

    /// As runModule(), a component.
    [[nodiscard]] GuestOutcome runComponent(std::string_view text, ITurnHook* turns)
    {
        return withinAVerb([&]() -> GuestOutcome {
            auto loaded = loadComponent(context(),
                                        VerbArguments { .input = "guest.wat", .options = {}, .trailing = {} },
                                        binary(text));
            if (!loaded)
                return std::unexpected { loaded.error() };
            auto prepared = runtime.loop().blockOn(PreparedComponent::prepare(std::move(*loaded)));
            if (!prepared)
                return std::unexpected { prepared.error() };
            return runtime.loop().blockOn(prepared->drive(turns));
        });
    }
};

/// A command that sleeps for @p nanoseconds on its one fiber, as the SDK's sleep() does, and returns ok.
[[nodiscard]] std::string sleeper(std::string_view nanoseconds)
{
    return std::format(R"((component
  (import "wasi:clocks/monotonic-clock@0.3.2" (instance $clock
    (export "wait-for" (func async (param "how-long" u64)))))
  (alias export $clock "wait-for" (func $wait-for))
  (core func $wait-for-l (canon lower (func $wait-for)))
  (core func $return (canon task.return (result (result))))
  (core module $m
    (import "" "wait-for" (func $wait-for (param i64)))
    (import "" "return" (func $return (param i32)))
    (func (export "run")
      (call $wait-for (i64.const {}))
      (call $return (i32.const 0))))
  (core instance $i (instantiate $m (with "" (instance
    (export "wait-for" (func $wait-for-l))
    (export "return" (func $return))))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance))))",
                       nanoseconds);
}

/// A command whose core module does @p start when it is instantiated and @p run when it is called.
[[nodiscard]] std::string command(std::string_view start, std::string_view run)
{
    return std::format(R"((component
  (core func $return (canon task.return (result (result))))
  (core module $m
    (import "" "return" (func $return (param i32)))
    (func $start {})
    (start $start)
    (func (export "run") {}))
  (core instance $i (instantiate $m (with "" (instance (export "return" (func $return))))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance))))",
                       start,
                       run);
}

/// A module whose start function traps, so that its instantiation tells whether guest code ran.
constexpr auto TrapsAtItsStart =
    std::string_view { R"((module (func $start unreachable) (start $start) (func (export "f"))))" };

} // namespace

TEST_CASE("GuestDrive.aModuleIsOneTurn")
{
    auto world = World {};
    constexpr auto Text = std::string_view { R"((module (func (export "f") (result i32) i32.const 42)))" };
    SECTION("with nobody asked")
    {
        auto const end = world.runModule(Text, "f", nullptr);
        REQUIRE(end.has_value());
        CHECK(end->kind == GuestEndKind::Finished);
        CHECK(end->status == ExitCode::Success);
        CHECK(world.output.str() == "42\n");
    }
    SECTION("the hook is asked before the instantiation and before the call")
    {
        auto hook = CountingHook {};
        auto const end = world.runModule(Text, "f", &hook);
        REQUIRE(end.has_value());
        CHECK(end->kind == GuestEndKind::Finished);
        CHECK(hook.asked() == 2);
        CHECK(world.output.str() == "42\n");
    }
    SECTION("ended before the call")
    {
        auto hook = CountingHook { 1 };
        auto const end = world.runModule(Text, "f", &hook);
        REQUIRE(end.has_value());
        CHECK(end->kind == GuestEndKind::Stopped);
        CHECK(world.output.str().empty());
    }
}

TEST_CASE("GuestDrive.aModuleEndedBeforeItsFirstInstruction")
{
    auto world = World {};
    auto lets = CountingHook {};
    auto const trapped = world.runModule(TrapsAtItsStart, "f", &lets);
    REQUIRE_FALSE(trapped.has_value());
    CHECK(trapped.error().refusal == Refusal::Trapped);
    auto ends = CountingHook { 0 };
    auto const end = world.runModule(TrapsAtItsStart, "f", &ends);
    REQUIRE(end.has_value());
    CHECK(end->kind == GuestEndKind::Stopped);
}

TEST_CASE("GuestDrive.aModuleThatCannotBeCalledIsNotPrepared")
{
    auto world = World {};
    auto hook = CountingHook {};
    auto const end = world.runModule("(module)", "f", &hook);
    REQUIRE_FALSE(end.has_value());
    CHECK(end.error().refusal == Refusal::NotInvocable);
    CHECK(hook.asked() == 0);
}

TEST_CASE("GuestDrive.aComponentThatWaitsIsAskedBetweenItsTurns")
{
    auto world = World {};
    SECTION("with nobody asked")
    {
        auto const end = world.runComponent(sleeper("1000000"), nullptr);
        INFO((end ? std::string {} : end.error().message));
        REQUIRE(end.has_value());
        CHECK(end->kind == GuestEndKind::Finished);
        CHECK(end->status == ExitCode::Success);
    }
    SECTION("a hook that lets it go on")
    {
        auto hook = CountingHook {};
        auto const end = world.runComponent(sleeper("50000000"), &hook);
        INFO((end ? std::string {} : end.error().message));
        REQUIRE(end.has_value());
        CHECK(end->kind == GuestEndKind::Finished);
        CHECK(end->status == ExitCode::Success);
        // Before the instantiation, before the call, and while it slept.
        CHECK(hook.asked() > 3);
    }
}

TEST_CASE("GuestDrive.aComponentThatIsAlwaysReadyIsAskedBetweenItsTurns")
{
    // It never waits for the host, and yields more often than the drive goes on without a turn of the loop.
    constexpr auto Guest = std::string_view { R"((component
  (core func $yield (canon thread.yield))
  (core func $return (canon task.return (result (result))))
  (core module $m
    (import "" "yield" (func $yield (result i32)))
    (import "" "return" (func $return (param i32)))
    (func (export "run") (local $left i32)
      (local.set $left (i32.const 200))
      (loop $more
        (drop (call $yield))
        (br_if $more (local.tee $left (i32.sub (local.get $left) (i32.const 1)))))
      (call $return (i32.const 0))))
  (core instance $i (instantiate $m (with "" (instance
    (export "yield" (func $yield))
    (export "return" (func $return))))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance))))" };
    auto world = World {};
    auto hook = CountingHook {};
    auto const end = world.runComponent(Guest, &hook);
    INFO((end ? std::string {} : end.error().message));
    REQUIRE(end.has_value());
    CHECK(end->kind == GuestEndKind::Finished);
    CHECK(hook.asked() > 200);
    auto ends = CountingHook { 100 };
    auto const stopped = world.runComponent(Guest, &ends);
    REQUIRE(stopped.has_value());
    CHECK(stopped->kind == GuestEndKind::Stopped);
}

TEST_CASE("GuestDrive.aComponentIsEndedWhileItWaits")
{
    // It sleeps for an hour: the case ends because the hook ends it, and the waiting thread is released.
    auto world = World {};
    for (auto const turns: { 0, 1, 2, 8 })
    {
        CAPTURE(turns);
        auto hook = CountingHook { turns };
        auto const end = world.runComponent(sleeper("3600000000000"), &hook);
        INFO((end ? std::string {} : end.error().message));
        REQUIRE(end.has_value());
        CHECK(end->kind == GuestEndKind::Stopped);
        CHECK(hook.asked() == turns + 1);
    }
    // The loop and the tool are as good as before.
    auto const again = world.runComponent(sleeper("1000000"), nullptr);
    REQUIRE(again.has_value());
    CHECK(again->kind == GuestEndKind::Finished);
}

TEST_CASE("GuestDrive.aComponentEndedBeforeItsFirstInstruction")
{
    // Each question before the call guards the guest code that would follow it: that code traps at once.
    struct Row
    {
        std::string guest; ///< The component.
        int goesOn;        ///< How often the hook lets it go on before the code that traps.
    };
    auto world = World {};
    for (auto const& [guest, goesOn]: { Row { command("unreachable", "(call $return (i32.const 0))"), 1 },
                                        Row { command("", "unreachable"), 2 } })
    {
        CAPTURE(goesOn);
        auto lets = CountingHook {};
        auto const trapped = world.runComponent(guest, &lets);
        REQUIRE_FALSE(trapped.has_value());
        CHECK(trapped.error().refusal == Refusal::Trapped);
        CHECK(lets.asked() == goesOn);
        auto ends = CountingHook { goesOn - 1 };
        auto const end = world.runComponent(guest, &ends);
        INFO((end ? std::string {} : end.error().message));
        REQUIRE(end.has_value());
        CHECK(end->kind == GuestEndKind::Stopped);
    }
}

TEST_CASE("GuestDrive.aComponentThatIsPreparedAndNeverDriven")
{
    // A client that hangs up before it configured anything.
    auto world = World {};
    auto const isPrepared = world.withinAVerb([&] {
        auto loaded = loadComponent(world.context(),
                                    VerbArguments { .input = "guest.wat", .options = {}, .trailing = {} },
                                    world.binary(sleeper("1")));
        REQUIRE(loaded.has_value());
        return world.runtime.loop().blockOn(PreparedComponent::prepare(std::move(*loaded))).has_value();
    });
    CHECK(isPrepared);
}
