// SPDX-License-Identifier: Apache-2.0
#include <core/net/StandardStreams.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/api/testing/DebuggedComponent.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/PausedProgram.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/wasi/Grants.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/WasiServices.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>

// A program of the wasi-sdk (tests/debug-components/command.c) under a debugger, driven as `isoline run`
// drives it.

namespace isoline::wasi
{

namespace
{
    namespace api = component::api;
    using api::testing::DebuggedComponent;
    using api::testing::StopText;
    using debug::Resume;
    using debug::ResumeKind;
    using Events = std::vector<std::string>;

    /// The bytes of the committed command.
    [[nodiscard]] std::string const& commandBytes()
    {
        static auto const bytes = [] {
            auto const path = std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "debug-components"
                              / "command-o0-v4.wasm";
            auto read = core::platform::NativeFileSystem::instance().readFile(path);
            REQUIRE(read.has_value());
            return *std::move(read);
        }();
        return bytes;
    }

    /// Standard input that ends after an hour in which nobody types.
    class SilentInput final: public core::net::IInputStream
    {
      public:
        explicit SilentInput(core::net::EventLoop& loop) noexcept: _loop { &loop } {}

        [[nodiscard]] core::async::Task<std::expected<core::net::StreamRead, core::net::NetError>> read(
            std::size_t /*maxBytes*/) override
        {
            co_await _loop->delay(std::chrono::hours { 1 });
            co_return core::net::StreamRead { .bytes = {}, .end = core::net::InputEnd::Reached };
        }

      private:
        core::net::EventLoop* _loop;
    };

    /// The services of @p fixture, whose standard input is @p input.
    [[nodiscard]] WasiServices servicesReading(testing::WasiFixture& fixture, core::net::IInputStream& input)
    {
        fixture.useInput(input);
        return fixture.services();
    }

    /// The command, given one argument, in a store of a debugger. Each stop's text has the newest frame
    /// alone.
    struct Command
    {
        explicit Command(interpreter::Dispatch dispatch):
            guest { dispatch, { .traps = debug::StopOnTrap::Yes }, StopText::NewestFrame },
            config { .debugger = &guest.debugger },
            component { guest.load(std::as_bytes(std::span { commandBytes() }), config) }
        {
        }

        /// Starts `run` with the argument @p how.
        [[nodiscard]] std::expected<api::PendingCall, api::ComponentCallError> start(std::string how)
        {
            auto grants = Grants {};
            grants.arguments = { "command", std::move(how) };
            auto made = fixture.run(WasiContext::create(fixture.services(), std::move(grants), {}, nullptr));
            REQUIRE(made.has_value());
            context = made->get();
            auto opened =
                api::ComponentStore::create(guest.engine, guest.allocator, config, std::move(*made));
            REQUIRE(opened.has_value());
            store.emplace(std::move(*opened));
            return startAnother();
        }

        /// Starts `run` of one more instance in the store, with the same argument.
        [[nodiscard]] std::expected<api::PendingCall, api::ComponentCallError> startAnother()
        {
            auto linker = api::Linker { config };
            REQUIRE(host.define(linker).has_value());
            instance.emplace(api::testing::instanceOf(store->instantiate(component, linker)));
            auto const run = api::testing::lookup(*instance, "wasi:cli/run@0.3.2#run");
            REQUIRE(run.has_value());
            auto arguments = instance->argumentsFor(*run);
            REQUIRE(arguments.has_value());
            auto const built = arguments->finish();
            REQUIRE(built.has_value());
            return store->callAsync(*run, *built);
        }

        /// Turns the store's loop and the event loop until neither moves.
        /// @return The failure of a turn, if one failed.
        std::optional<api::ComponentCallError> drive()
        {
            auto idle = 0;
            for ([[maybe_unused]] auto const turn: std::views::iota(0, 10'000))
            {
                auto const ticked = store->tick();
                if (!ticked)
                    return ticked.error();
                auto const moved = fixture.eventLoop().runUntilIdle() != 0 || *ticked == api::TickResult::Ran;
                idle = moved ? 0 : idle + 1;
                if (idle == 3)
                    return std::nullopt;
            }
            FAIL("the store and the loop kept moving");
            return std::nullopt;
        }

        testing::WasiFixture fixture {};
        SilentInput input { fixture.eventLoop() };
        WasiHost host { servicesReading(fixture, input), {} };
        DebuggedComponent guest;
        api::ComponentConfig config;
        api::Component component;
        WasiContext* context = nullptr;
        std::optional<api::ComponentStore> store {};
        std::optional<api::ComponentInstance> instance {};
    };

    /// Whether @p command has one thread, which does @p what.
    [[nodiscard]] bool isOneThread(Command const& command, api::GuestThreadState what)
    {
        auto const threads = command.store->threads();
        return threads.size() == 1 && threads.front().state == what;
    }
} // namespace

TEST_CASE("ComponentDebug.aProgramOfTheSdkStopsAndSteps", "[wasi][debug]")
{
    auto command = Command { GENERATE(from_range(isoline::api::availableDispatches())) };
    command.guest.breakAt(command.component, "twice");
    command.guest.resumes = { {}, { .kind = ResumeKind::StepOut } };
    auto pending = command.start("none");
    REQUIRE(pending.has_value());
    CHECK_FALSE(command.drive().has_value());
    CHECK(pending->state() == api::PendingState::Returned);
    CHECK(command.fixture.standardOutput().text() == "sum 6\n");
    CHECK(command.guest.events == Events { "Breakpoint twice", "Breakpoint twice", "Step main" });
}

TEST_CASE("ComponentDebug.aProgramThatWaitsGoesOnIntoABreakpoint", "[wasi][debug]")
{
    auto command = Command { GENERATE(from_range(isoline::api::availableDispatches())) };
    // Standard input ends once the read waited long enough: both then have a sum of 7.
    auto pending = command.start(GENERATE("sleep", "read"));
    REQUIRE(pending.has_value());
    CHECK_FALSE(command.drive().has_value());
    REQUIRE(pending->state() == api::PendingState::Running);
    CHECK(isOneThread(command, api::GuestThreadState::Waiting));
    command.guest.breakAt(command.component, "waited");
    command.fixture.clock().advance(std::chrono::hours { 1 });
    CHECK_FALSE(command.drive().has_value());
    CHECK(pending->state() == api::PendingState::Returned);
    CHECK(command.fixture.standardOutput().text() == "sum 7\n");
    CHECK(command.guest.events == Events { "Breakpoint waited" });
}

TEST_CASE("ComponentDebug.theVariablesOfAThreadThatWaitsAreRead", "[wasi][debug]")
{
    // Two instances of the program are two threads of one store: one sleeps, its `twice` behind it, as the
    // other comes there.
    auto command = Command { GENERATE(from_range(isoline::api::availableDispatches())) };
    auto const modules = command.component.coreModules();
    auto sources = std::vector<std::unique_ptr<symbols::DwarfSymbols>> {};
    auto known = std::vector<symbols::ModuleSymbols> {};
    for (auto const& module: modules)
        if (auto source = symbols::DwarfSymbols::create(debug::CodeMap::of(module).value()))
        {
            sources.push_back(*std::move(source));
            known.push_back({ .module = module, .source = *sources.back() });
        }
    REQUIRE(known.size() == 1);
    auto first = command.start("sleep");
    REQUIRE(first.has_value());
    CHECK_FALSE(command.drive().has_value());
    REQUIRE(first->state() == api::PendingState::Running);

    /// `NAME = TEXT` of each variable of main() that @p program shows, whose values are at the stop's.
    auto const variablesOfMain = [&](symbols::PausedProgram& program,
                                     std::function<void(symbols::Value&)> const& look) {
        auto shown = Events {};
        for (auto const& frame: program.frames())
        {
            if (frame.function != "main")
                continue;
            auto& source = *program.sourceOf(frame.physicalFrame);
            for (auto const& scope: source.scopes(frame))
                for (auto& value:
                     source.variables(frame, scope, program.guest(frame.physicalFrame), 0, 100).values)
                    if (value.name() == "sum" || value.name() == "how" || value.name() == "argc")
                    {
                        shown.push_back(value.name() + " = " + value.text());
                        look(value);
                    }
        }
        std::ranges::sort(shown);
        return shown;
    };
    command.guest.breakAt(command.component, "twice");
    auto stops = 0;
    command.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
        ++stops;
        auto const stacks = paused.suspended();
        REQUIRE(stacks.size() == 1);
        auto waiting = symbols::PausedProgram { paused, stacks.front(), known };
        CHECK(waiting.innermost().source == nullptr);
        // Its own frames are counted, not those of the thread that stopped.
        CHECK(waiting.depth() == stacks.front().frames().size());
        CHECK(waiting.depth() != paused.frames().size());
        auto const waitingFrames = waiting.frames();
        auto const ofMain =
            std::ranges::find(waitingFrames, std::string_view { "main" }, &symbols::LogicalFrame::function);
        REQUIRE(ofMain != waitingFrames.end());
        auto& guestOfMain = waiting.guest(ofMain->physicalFrame);
        CHECK(guestOfMain.writeMemory(0, {}).error() == symbols::WriteError::ReadOnly);
        CHECK(guestOfMain.writeWasm(symbols::WasmSpace::Global, 0, {}).error()
              == symbols::WriteError::ReadOnly);
        auto refusals = 0;
        auto const ofWaiting = variablesOfMain(waiting, [&](symbols::Value& value) {
            auto const written = value.write("1");
            CHECK_FALSE(written.has_value());
            refusals += written.has_value() ? 0 : 1;
        });
        REQUIRE(ofWaiting.size() == 3);
        CHECK(ofWaiting[0] == "argc = 2");
        CHECK(ofWaiting[1].contains("sleep"));
        CHECK(ofWaiting[2] == "sum = 6");
        CHECK(refusals == 3);
        // Of the other the same function is at its first or second call: its own frames and its own memory.
        auto stopped = symbols::PausedProgram { paused, known };
        auto const frames = stopped.frames();
        CHECK(std::ranges::count(frames, std::string_view { "twice" }, &symbols::LogicalFrame::function)
              == 1);
        auto const ofStopped = variablesOfMain(stopped, [](symbols::Value&) {});
        REQUIRE(ofStopped.size() == 3);
        CHECK(ofStopped[2] != "sum = 6");
        return std::nullopt;
    };
    auto second = command.startAnother();
    REQUIRE(second.has_value());
    CHECK_FALSE(command.drive().has_value());
    CHECK(stops == 2);
    command.fixture.clock().advance(std::chrono::hours { 1 });
    CHECK_FALSE(command.drive().has_value());
    CHECK(first->state() == api::PendingState::Returned);
    CHECK(second->state() == api::PendingState::Returned);
    // Both wake at once, and write in turns.
    CHECK(std::ranges::count(command.fixture.standardOutput().text(), '7') == 2);
}

TEST_CASE("ComponentDebug.aCallThatWouldSleepAtAStopIsRefused", "[wasi][debug]")
{
    auto command = Command { GENERATE(from_range(isoline::api::availableDispatches())) };
    command.guest.breakAt(command.component, "twice");
    auto refusals = std::vector<debug::CallRefusal> {};
    command.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
        auto const& frame = paused.frames().front();
        auto const usleep = paused.function(
            frame.instance, DebuggedComponent::functionNamed(*paused.moduleOf(frame), "usleep"));
        REQUIRE(usleep.has_value());
        auto const arguments = std::vector<isoline::api::Value> { isoline::api::I32 { .bits = 1000 } };
        auto results = std::vector<isoline::api::Value>(1);
        auto const called = paused.call(*usleep, arguments, results, { .steps = 100'000 });
        refusals.push_back(called ? debug::CallRefusal::None : called.error().refusal);
        CHECK(command.store->trapMessage().empty());
        return std::nullopt;
    };
    auto pending = command.start("sleep");
    REQUIRE(pending.has_value());
    CHECK_FALSE(command.drive().has_value());
    // The program is as it was, and sleeps itself.
    CHECK(refusals == std::vector { debug::CallRefusal::WouldWait, debug::CallRefusal::WouldWait });
    CHECK(pending->state() == api::PendingState::Running);
    CHECK(command.guest.events == Events { "Breakpoint twice", "Breakpoint twice" });
    command.fixture.clock().advance(std::chrono::hours { 1 });
    CHECK_FALSE(command.drive().has_value());
    CHECK(pending->state() == api::PendingState::Returned);
    CHECK(command.fixture.standardOutput().text() == "sum 7\n");
}

TEST_CASE("ComponentDebug.aProgramEndsWithoutAFalseStop", "[wasi][debug]")
{
    auto command = Command { GENERATE(from_range(isoline::api::availableDispatches())) };

    SECTION("in a sleep or a read")
    {
        auto pending = command.start(GENERATE("sleep", "read"));
        REQUIRE(pending.has_value());
        CHECK_FALSE(command.drive().has_value());
        REQUIRE(pending->state() == api::PendingState::Running);
        CHECK(isOneThread(command, api::GuestThreadState::Waiting));
        command.store.reset();
        CHECK(command.guest.events.empty());
    }
    SECTION("at a stop, terminated")
    {
        command.guest.breakAt(command.component, "twice");
        command.guest.resumes = { { .kind = ResumeKind::Terminate } };
        auto const pending = command.start("none");
        auto const failure = pending ? command.drive() : std::optional { pending.error() };
        REQUIRE(failure.has_value());
        CHECK(failure->failure == api::ComponentCallFailure::Interrupted);
        CHECK(command.guest.events == Events { "Breakpoint twice" });
    }
    SECTION("by exit()")
    {
        auto const pending = command.start("exit");
        auto const failure = pending ? command.drive() : std::optional { pending.error() };
        REQUIRE(failure.has_value());
        auto const asked = command.context->exitRequest();
        CHECK((asked.has_value() && asked->code == 5));
        CHECK(command.store->isLockedDown());
        CHECK(command.guest.events.empty());
    }
    SECTION("by a trap, which is one stop")
    {
        auto const pending = command.start("trap");
        auto const failure = pending ? command.drive() : std::optional { pending.error() };
        REQUIRE(failure.has_value());
        CHECK(command.guest.events == Events { "Trap trapping" });
    }
}

} // namespace isoline::wasi
