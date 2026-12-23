// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/api/testing/DebuggedComponent.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>

// isoline::debug on a component store: isoline::debug's own tests cover a core module's;
// wasi/ComponentDebug_test.cpp has a program of the wasi-sdk.

namespace isoline::component::api
{

namespace
{
    using debug::Resume;
    using debug::ResumeKind;
    using testing::DebuggedComponent;
    using Events = std::vector<std::string>;

    /// A guest of one core module, its exports `async` in type and lifted without `async`, so each runs on a
    /// fiber of its own thread and may wait. `callee` adds one.
    /// - `steps` calls it twice.
    /// - `traps` runs into an unreachable, and `drops` drops a handle it does not have.
    /// - `yields` calls it, yields and calls it again; `sleeps` calls it and suspends for good.
    /// - `threads` starts a thread that runs `worker`, calls callee, yields, and calls it again. `worker`
    /// calls
    ///   callee, yields three times, and calls it again: the first time in the turn after `threads` yielded.
    /// - `crowd` starts two such threads and yields.
    /// - `traps-beside` starts one, yields, and runs into an unreachable.
    constexpr auto Guest = std::string_view { R"((component
      (core type $start (func (param i32)))
      (core module $libc (table (export "t") 1 funcref))
      (core instance $libc (instantiate $libc))
      (alias core export $libc "t" (core table $t))
      (core func $new (canon thread.new-indirect $start (core table $libc "t")))
      (core func $resume-later (canon thread.resume-later))
      (core func $suspend (canon thread.suspend))
      (core func $yield (canon thread.yield))
      (type $r (resource (rep i32)))
      (core func $drop (canon resource.drop $r))
      (core module $m
        (import "" "t" (table 1 funcref))
        (import "" "new" (func $new (param i32 i32) (result i32)))
        (import "" "resume-later" (func $resume-later (param i32)))
        (import "" "suspend" (func $suspend (result i32)))
        (import "" "yield" (func $yield (result i32)))
        (import "" "drop" (func $drop (param i32)))
        (elem (i32.const 0) func $worker)
        (func $callee (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
        (func $worker (param i32)
          (drop (call $callee (i32.const 100)))
          (drop (call $yield))
          (drop (call $yield))
          (drop (call $yield))
          (drop (call $callee (i32.const 200))))
        (func $start-worker (call $resume-later (call $new (i32.const 0) (i32.const 0))))
        (func $steps (export "steps") (result i32)
          (i32.add (call $callee (i32.const 1)) (call $callee (i32.const 2))))
        (func $traps (export "traps") (result i32) (unreachable))
        (func $drops (export "drops") (result i32) (call $drop (i32.const 77)) (i32.const 0))
        (func $yields (export "yields") (result i32)
          (drop (call $callee (i32.const 1)))
          (drop (call $yield))
          (call $callee (i32.const 2)))
        (func $sleeps (export "sleeps") (result i32)
          (drop (call $callee (i32.const 1)))
          (call $suspend))
        (func $threads (export "threads") (result i32)
          (call $start-worker)
          (drop (call $callee (i32.const 1)))
          (drop (call $yield))
          (call $callee (i32.const 2)))
        (func $crowd (export "crowd") (result i32)
          (call $start-worker)
          (call $start-worker)
          (call $yield))
        (func $traps-beside (export "traps-beside") (result i32)
          (call $start-worker)
          (drop (call $yield))
          (unreachable)))
      (core instance $i (instantiate $m (with "" (instance
        (export "t" (table $t))
        (export "new" (func $new))
        (export "resume-later" (func $resume-later))
        (export "suspend" (func $suspend))
        (export "yield" (func $yield))
        (export "drop" (func $drop))))))
      (func (export "steps") async (result u32) (canon lift (core func $i "steps")))
      (func (export "traps") async (result u32) (canon lift (core func $i "traps")))
      (func (export "drops") async (result u32) (canon lift (core func $i "drops")))
      (func (export "yields") async (result u32) (canon lift (core func $i "yields")))
      (func (export "sleeps") async (result u32) (canon lift (core func $i "sleeps")))
      (func (export "threads") async (result u32) (canon lift (core func $i "threads")))
      (func (export "crowd") async (result u32) (canon lift (core func $i "crowd")))
      (func (export "traps-beside") async (result u32) (canon lift (core func $i "traps-beside")))
    ))" };

    /// The guest under a debugger, in a store.
    struct Program
    {
        explicit Program(interpreter::Dispatch dispatch, debug::DebuggerOptions const& options = {}):
            guest { dispatch, options },
            config { .features = runtime::testing::asyncOptions(isoline::api::ExecutionEngine::Interpreter)
                                     .features.with(ComponentFeature::Threading)
                                     .with(ComponentFeature::MoreAsyncBuiltins),
                     .debugger = &guest.debugger },
            component { guest.load(runtime::testing::componentOfText(Guest), config) }
        {
        }

        /// Makes the store and instantiates the component, whose breakpoints are set by then.
        void start()
        {
            auto made = ComponentStore::create(guest.engine, guest.allocator, config);
            REQUIRE(made.has_value());
            store.emplace(std::move(*made));
            instance.emplace(testing::instanceOf(store->instantiate(component, Linker { config })));
        }

        /// Starts the export @p name, after start() where that was not called yet.
        [[nodiscard]] std::expected<PendingCall, ComponentCallError> call(std::string_view name)
        {
            if (!store)
                start();
            auto const function = testing::lookup(*instance, name);
            REQUIRE(function.has_value());
            auto arguments = instance->argumentsFor(*function);
            REQUIRE(arguments.has_value());
            auto const built = arguments->finish();
            REQUIRE(built.has_value());
            return store->callAsync(*function, *built);
        }

        /// Turns the store's loop until nothing moves.
        /// @return The failure of a turn, if one failed.
        std::optional<ComponentCallError> drive()
        {
            for ([[maybe_unused]] auto const turn: std::views::iota(0, 100))
            {
                auto const ticked = store->tick();
                if (!ticked)
                    return ticked.error();
                if (*ticked != TickResult::Ran)
                    return std::nullopt;
            }
            FAIL("the store kept moving");
            return std::nullopt;
        }

        /// What the store says its threads do.
        [[nodiscard]] std::vector<GuestThreadState> threads() const
        {
            auto states = std::vector<GuestThreadState> {};
            for (auto const& thread: store->threads())
                states.push_back(thread.state);
            return states;
        }

        DebuggedComponent guest;
        ComponentConfig config;
        Component component;
        std::optional<ComponentStore> store {};
        std::optional<ComponentInstance> instance {};
    };

    /// @p count answers of @p kind.
    [[nodiscard]] std::deque<Resume> answers(std::size_t count, ResumeKind kind)
    {
        return std::deque<Resume>(count, Resume { .kind = kind });
    }

    using States = std::vector<GuestThreadState>;
} // namespace

TEST_CASE("ComponentDebug.aDebuggerTheStoreCannotHaveIsRefused", "[debug]")
{
    struct Observer final: isoline::api::IPollObserver
    {
        void onPoll(isoline::api::PollSite /*site*/) noexcept override {}
    };
    auto program = Program { isoline::api::availableDispatches().front() };
    auto& guest = program.guest;
    auto refusal = [&](isoline::api::Engine const& engine, isoline::api::IPollObserver* observer = nullptr) {
        auto const made = ComponentStore::create(engine, guest.allocator, program.config, nullptr, observer);
        return made ? std::nullopt : std::optional { made.error() };
    };

    auto const production = isoline::api::Engine { isoline::api::EngineConfig {
        .engine = isoline::api::ExecutionEngine::Interpreter } };
    CHECK(refusal(production) == isoline::api::StoreError::DebugCodeMissing);
    auto observer = Observer {};
    CHECK(refusal(guest.engine, &observer) == isoline::api::StoreError::DebuggerWithObserver);
    program.start();
    CHECK(refusal(guest.engine) == isoline::api::StoreError::DebuggerInUse);
    // A refusal takes nothing: once the store is gone the debugger is free again.
    program.instance.reset();
    program.store.reset();
    CHECK_FALSE(refusal(guest.engine).has_value());
    // Without a debugger nothing is refused.
    CHECK(ComponentStore::create(production, guest.allocator, ComponentConfig {}, nullptr, &observer)
              .has_value());
}

TEST_CASE("ComponentDebug.breakpointsAndStepsInACoreModule", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch };
    program.guest.breakAt(program.component, "steps");
    program.guest.answer = [&](debug::PausedGuest&) -> std::optional<Resume> {
        CHECK(program.threads() == States { GuestThreadState::Running });
        CHECK(program.store->trapMessage().empty());
        return std::nullopt;
    };
    // To the call, into it, out of it, over the next constant and the next call, and on.
    program.guest.resumes = { { .kind = ResumeKind::StepIn },
                              { .kind = ResumeKind::StepIn },
                              { .kind = ResumeKind::StepOut },
                              { .kind = ResumeKind::StepOver },
                              { .kind = ResumeKind::StepOver } };
    auto pending = program.call("steps");
    REQUIRE(pending.has_value());
    CHECK_FALSE(program.drive().has_value());
    CHECK(pending->state() == PendingState::Returned);
    CHECK(program.guest.events
          == Events { "Breakpoint steps",
                      "Step steps",
                      "Step callee steps",
                      "Step steps",
                      "Step steps",
                      "Step steps" });
    CHECK(program.threads().empty());
}

TEST_CASE("ComponentDebug.aTrapStopsOnceAndSaysWhy", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    struct Row
    {
        std::string_view name;
        isoline::api::TrapCode code;
        std::string message;
    };
    auto const row =
        GENERATE(Row { .name = "traps", .code = isoline::api::TrapCode::Unreachable, .message = "" },
                 Row { .name = "drops",
                       .code = isoline::api::TrapCode::HostTrap,
                       .message = "unknown handle index 77" });
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
        auto const trap = paused.trap();
        CHECK((trap.has_value() && trap->code == row.code));
        CHECK(program.store->trapMessage() == row.message);
        return std::nullopt;
    };
    std::ignore = program.call(row.name);
    std::ignore = program.drive();
    CHECK(program.store->isLockedDown());
    CHECK(program.guest.events == Events { std::string { "Trap " } + std::string { row.name } });
    CHECK(program.store->trapMessage().empty());
}

TEST_CASE("ComponentDebug.betweenTwoTurnsTheStoreIsIdle", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch };
    auto pending = program.call("yields");
    REQUIRE(pending.has_value());
    REQUIRE(pending->state() == PendingState::Running);
    CHECK(program.threads() == States { GuestThreadState::Ready });
    // Set while a call is in progress, whose code goes on into the breakpoint.
    program.guest.breakAt(program.component, "callee");
    CHECK_FALSE(program.drive().has_value());
    CHECK(pending->state() == PendingState::Returned);
    CHECK(program.guest.events == Events { "Breakpoint callee yields" });
}

TEST_CASE("ComponentDebug.aStepGoesOnThroughAWait", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch };
    program.guest.breakAt(program.component, "yields");
    // const, call callee, drop, call yield, drop: each a step over, the fourth ending in a later turn.
    program.guest.resumes = answers(5, ResumeKind::StepOver);
    auto pending = program.call("yields");
    REQUIRE(pending.has_value());
    CHECK(program.guest.events.size() == 4);
    CHECK_FALSE(program.drive().has_value());
    CHECK(pending->state() == PendingState::Returned);
    CHECK(
        program.guest.events
        == Events {
            "Breakpoint yields", "Step yields", "Step yields", "Step yields", "Step yields", "Step yields" });
}

TEST_CASE("ComponentDebug.endingAWaitingComponentIsNoStop", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    // As a session does that ends: a request too, for a guest that runs.
    auto const pauses = GENERATE(false, true);
    auto pending = program.call("sleeps");
    REQUIRE(pending.has_value());
    CHECK_FALSE(program.drive().has_value());
    REQUIRE(pending->state() == PendingState::Running);
    CHECK(program.threads() == States { GuestThreadState::Waiting });
    program.guest.breakAt(program.component, "callee");
    if (pauses)
        program.guest.debugger.requestPause();
    program.store.reset();
    CHECK(program.guest.events.empty());
}

TEST_CASE("ComponentDebug.terminateAtAStop", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    program.guest.breakAt(program.component, "callee");
    program.guest.resumes = answers(1, ResumeKind::Terminate);
    auto const pending = program.call("steps");
    auto const failure = pending ? program.drive() : std::optional { pending.error() };
    REQUIRE(failure.has_value());
    CHECK(failure->failure == ComponentCallFailure::Interrupted);
    CHECK(program.store->isLockedDown());
    CHECK(program.guest.events == Events { "Breakpoint callee steps" });
}

TEST_CASE("ComponentDebug.aSecondThreadIsNamedOnceAndNotStopped", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    auto& guest = program.guest;

    SECTION("the first thread's stops and stacks are its own, and the second is debugged after it")
    {
        guest.breakAt(program.component, "callee");
        auto pending = program.call("threads");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        CHECK(pending->state() == PendingState::Returned);
        CHECK(guest.events
              == Events { "Breakpoint callee threads",
                          "second thread",
                          "Breakpoint callee threads",
                          "Breakpoint callee worker" });
    }
    SECTION("a step over the wait ends in the first thread, with the second's frames standing")
    {
        guest.breakAt(program.component, "threads");
        // Nine instructions: every one is stepped to, though the second thread runs within the fifth.
        guest.resumes = answers(100, ResumeKind::StepOver);
        auto pending = program.call("threads");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        CHECK(pending->state() == PendingState::Returned);
        CHECK(guest.events
              == Events { "Breakpoint threads",
                          "Step threads",
                          "Step threads",
                          "Step threads",
                          "Step threads",
                          "second thread",
                          "Step threads",
                          "Step threads",
                          "Step threads",
                          "Step threads" });
    }
    SECTION("a step ends with the first thread's call, and does not go on in the second")
    {
        guest.breakAt(program.component, "threads");
        guest.answer = [&](debug::PausedGuest&) -> std::optional<Resume> {
            return Resume { .kind = ResumeKind::StepIn };
        };
        auto pending = program.call("threads");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        CHECK(pending->state() == PendingState::Returned);
        // The second goes on after it, and ends.
        CHECK(program.threads().empty());
        CHECK(std::ranges::count(guest.events, "second thread") == 1);
        CHECK(std::ranges::none_of(guest.events,
                                   [](std::string const& event) { return event.ends_with(" worker"); }));
    }
    SECTION("two threads beside the first are told once, and are debugged one after the other")
    {
        guest.breakAt(program.component, "callee");
        auto pending = program.call("crowd");
        REQUIRE(pending.has_value());
        CHECK_FALSE(program.drive().has_value());
        CHECK(pending->state() == PendingState::Returned);
        CHECK(program.threads().empty());
        CHECK(guest.events
              == Events { "second thread", "Breakpoint callee worker", "Breakpoint callee worker" });
    }
    SECTION("terminating the first ends the component, and the second's unwinding is no stop")
    {
        guest.breakAt(program.component, "callee");
        guest.resumes = { {}, { .kind = ResumeKind::Terminate } };
        auto pending = program.call("threads");
        REQUIRE(pending.has_value());
        auto const failure = program.drive();
        REQUIRE(failure.has_value());
        CHECK(failure->failure == ComponentCallFailure::Interrupted);
        CHECK(guest.events
              == Events { "Breakpoint callee threads", "second thread", "Breakpoint callee threads" });
    }
    SECTION("a trap beside a waiting thread is one stop")
    {
        auto pending = program.call("traps-beside");
        REQUIRE(pending.has_value());
        CHECK(program.drive().has_value());
        CHECK(guest.events == Events { "second thread", "Trap traps-beside" });
    }
}

TEST_CASE("ComponentDebug.aStoreThatEndsWithinAHandlersCallRunsNoMore", "[debug]")
{
    auto const dispatch = GENERATE(from_range(isoline::api::availableDispatches()));
    auto program = Program { dispatch, { .traps = debug::StopOnTrap::Yes } };
    program.guest.breakAt(program.component, "callee");
    // The handler calls `suspend`, which waits for good on the stopped thread's fiber.
    auto hasFailed = std::optional<bool> {};
    program.guest.answer = [&](debug::PausedGuest& paused) -> std::optional<Resume> {
        if (hasFailed)
            return std::nullopt;
        hasFailed = false;
        auto const suspend = paused.function(paused.frames().front().instance, 2);
        auto results = std::vector<isoline::api::Value>(1);
        hasFailed = !suspend || !paused.call(*suspend, {}, results, { .steps = 1000 }).has_value();
        return Resume { .kind = ResumeKind::StepIn };
    };
    auto pending = program.call("steps");
    REQUIRE(pending.has_value());
    CHECK_FALSE(program.drive().has_value());
    CHECK(hasFailed == false);
    program.store.reset();
    CHECK(hasFailed == true);
    CHECK(program.guest.events == Events { "Breakpoint callee steps" });
}

} // namespace isoline::component::api
