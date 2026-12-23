// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/testing/DebuggedGuest.hpp>
#include <isoline/interpreter/Dispatch.hpp>

// Steps of real guests, under every dispatch. Each step begins at a breakpoint and is told by where it ends.

using isoline::debug::PausedGuest;
using isoline::debug::Resume;
using isoline::debug::ResumeKind;
using isoline::debug::testing::DebuggedGuest;
using isoline::interpreter::Dispatch;
using enum isoline::debug::ResumeKind;

namespace
{

/// The dispatches this build compiled, one per run of the calling test case.
[[nodiscard]] Dispatch eachDispatch()
{
    return GENERATE(from_range(isoline::api::availableDispatches()));
}

/// Offsets of a function, by instructions.
struct Within
{
    uint32_t codeIndex = 0;
    uint32_t first = 0;
    uint32_t end = 0; ///< The first instruction past them.
};

/// One step, from the first time the guest comes to an instruction.
struct Step
{
    std::string_view name;         ///< What it shows.
    uint32_t codeIndex;            ///< The function it starts in.
    uint32_t instruction;          ///< The instruction it starts at.
    ResumeKind kind;               ///< The step.
    std::string_view ends;         ///< The one stop after it; empty where the call ends first.
    std::vector<Within> within {}; ///< The offsets it goes on within.
};

/// What a call of a guest under a row of steps needs beside the steps.
struct Guest
{
    std::string_view wat;            ///< The module, "a".
    std::string_view called;         ///< The export called.
    uint32_t argument;               ///< Its argument.
    std::vector<uint32_t> reentered; ///< What the host function calls (DebuggedGuest::defineHost()).
    DebuggedGuest::Failures failures = DebuggedGuest::Failures::PassedOn;
};

/// Runs @p guest once per step, and checks where the step ends and that the guest runs on after it.
void checkSteps(Guest const& guest, std::vector<Step> const& steps)
{
    auto const dispatch = eachDispatch();
    for (auto const& step: steps)
    {
        CAPTURE(step.name);
        auto debugged = DebuggedGuest { dispatch };
        debugged.defineHost(guest.reentered, guest.failures);
        auto const module = debugged.load("a", guest.wat);
        auto const instance = debugged.instantiate(module);
        auto const expected = debugged.call(instance, guest.called, guest.argument);
        REQUIRE(debugged.stops.empty());

        auto const breakpoint = debugged.breakAt(module, step.codeIndex, step.instruction);
        auto within = std::vector<isoline::debug::OffsetRange> {};
        for (auto const& range: step.within)
            within.push_back(module.range(range.codeIndex, range.first, range.end));
        debugged.resumes.push_back(Resume { .kind = step.kind, .within = std::move(within) });
        debugged.intercept = [&](PausedGuest& paused) -> std::optional<Resume> {
            // The guest may come to the instruction again: only the first time counts.
            if (paused.breakpoint() == breakpoint)
                CHECK(debugged.debugger().clearBreakpoint(breakpoint).has_value());
            return std::nullopt;
        };
        CHECK(debugged.call(instance, guest.called, guest.argument) == expected);
        REQUIRE_FALSE(debugged.stops.empty());
        debugged.stops.erase(debugged.stops.begin());
        auto const ends = step.ends.empty() ? std::vector<std::string> {}
                                            : std::vector { std::string { "Step " }.append(step.ends) };
        CHECK(debugged.stops == ends);
        // A step that found no end ended with the call.
        CHECK(debugged.call(instance, guest.called, guest.argument) == expected);
        CHECK(debugged.stops == ends);
    }
}

} // namespace

TEST_CASE("DebugStepping.callsOverIntoAndOut")
{
    // 0: local.get, i32.const, i32.add, end. 1: local.get, call, call, end.
    checkSteps({ .wat = R"((module (type $unary (func (param i32) (result i32)))
                    (func $leaf (type $unary) (i32.add (local.get 0) (i32.const 1)))
                    (func (export "main") (type $unary) (call $leaf (call $leaf (local.get 0))))))",
                 .called = "main",
                 .argument = 1,
                 .reentered = {} },
               {
                   { "over an instruction", 0, 0, StepOver, "a0:1 a1:1" },
                   { "into an instruction that calls nothing", 0, 0, StepIn, "a0:1 a1:1" },
                   { "over a call", 1, 1, StepOver, "a1:2" },
                   { "into a call", 1, 1, StepIn, "a0:0 a1:1" },
                   { "over two calls of one line", 1, 0, StepOver, "a1:3", { { 1, 0, 3 } } },
                   { "into the first call of a line", 1, 0, StepIn, "a0:0 a1:1", { { 1, 0, 3 } } },
                   { "out", 0, 1, StepOut, "a1:2" },
                   { "over a return", 0, 3, StepOver, "a1:2" },
                   { "into a return", 0, 3, StepIn, "a1:2" },
                   { "over a line that returns", 0, 0, StepOver, "a1:2", { { 0, 0, 4 } } },
                   { "out of the outermost frame", 1, 0, StepOut, "" },
                   { "over the outermost frame's return", 1, 3, StepOver, "" },
                   { "into the outermost frame's return", 1, 3, StepIn, "" },
               });
}

TEST_CASE("DebugStepping.recursionIsNotTheSameFrame")
{
    // 0: local.get, i32.eqz, if, i32.const, else, local.get, i32.const, i32.sub, call, end, end.
    checkSteps({ .wat = R"((module (func $down (export "main") (param i32) (result i32)
                    (if (result i32) (i32.eqz (local.get 0))
                        (then (i32.const 0))
                        (else (call $down (i32.sub (local.get 0) (i32.const 1))))))))",
                 .called = "main",
                 .argument = 2,
                 .reentered = {} },
               {
                   { "over the recursive call", 0, 8, StepOver, "a0:9" },
                   { "over it, by a line it is on", 0, 5, StepOver, "a0:9", { { 0, 5, 9 } } },
                   { "into it", 0, 8, StepIn, "a0:0 a0:8" },
                   { "out of the innermost", 0, 3, StepOut, "a0:9 a0:8" },
               });
}

TEST_CASE("DebugStepping.aTailCallReplacesItsFrame")
{
    // 0: local.get, i32.const, i32.add, end. 1: local.get, [i32.const or ref.func,] the tail call.
    // 2: local.get, call, end.
    constexpr auto Template = std::string_view { R"((module (type $unary (func (param i32) (result i32)))
        (import "host" "call" (func $host (type $unary)))
        (table funcref (elem $leaf $host))
        (func $leaf (type $unary) (i32.add (local.get 0) (i32.const 1)))
        (func $tail (type $unary) {})
        (func (export "main") (type $unary) (call $tail (local.get 0)))))" };
    struct TailCall
    {
        std::string_view wat;
        uint32_t instruction; ///< The tail call's.
    };
    SECTION("by a guest's function")
    {
        auto const [wat, instruction] =
            GENERATE(TailCall { "(return_call $leaf (local.get 0))", 1 },
                     TailCall { "(return_call_indirect (type $unary) (local.get 0) (i32.const 0))", 2 },
                     TailCall { "(return_call_ref $unary (local.get 0) (ref.func $leaf))", 2 });
        CAPTURE(wat);
        auto const module = std::vformat(Template, std::make_format_args(wat));
        checkSteps({ .wat = module, .called = "main", .argument = 1, .reentered = {} },
                   {
                       { "over it", 1, instruction, StepOver, "a2:2" },
                       { "out of its frame", 1, 0, StepOut, "a2:2" },
                       { "into it", 1, instruction, StepIn, "a0:0 a2:1" },
                       { "over the call of it", 2, 1, StepOver, "a2:2" },
                       { "over a line with it", 1, 0, StepOver, "a2:2", { { 1, 0, instruction + 1 } } },
                   });
    }
    SECTION("by a host function, which calls the guest twice")
    {
        auto const [wat, instruction] =
            GENERATE(TailCall { "(return_call $host (local.get 0))", 1 },
                     TailCall { "(return_call_indirect (type $unary) (local.get 0) (i32.const 1))", 2 },
                     TailCall { "(return_call_ref $unary (local.get 0) (ref.func $host))", 2 });
        CAPTURE(wat);
        auto const module = std::vformat(Template, std::make_format_args(wat));
        checkSteps({ .wat = module, .called = "main", .argument = 1, .reentered = { 1, 1 } },
                   {
                       { "over it", 1, instruction, StepOver, "a2:2" },
                       { "out of its frame", 1, 0, StepOut, "a2:2" },
                       { "into it", 1, instruction, StepIn, "a0:0 host a2:1" },
                       { "out of what the host calls", 0, 0, StepOut, "a2:2" },
                       { "over the return of it", 0, 3, StepOver, "a2:2" },
                       { "into the second call", 0, 3, StepIn, "a0:0 host a2:1" },
                   });
    }
}

TEST_CASE("DebugStepping.anExceptionEndsTheStepWhereItIsCaught")
{
    // 0: throw. 1: block, try_table, local.get, call, drop, end, end, i32.const, end. 2 is 1 with the host's
    // call. The catch goes on past the block's end.
    constexpr auto Catching = std::string_view { R"((module (type $unary (func (param i32) (result i32)))
        (import "host" "call" (func $host (type $unary)))
        (tag $oops)
        (func $thrower (type $unary) (throw $oops))
        (func (export "direct") (type $unary)
            (block $caught (try_table (catch $oops $caught) (drop (call $thrower (local.get 0)))))
            (i32.const 7))
        (func (export "nested") (type $unary)
            (block $caught (try_table (catch $oops $caught) (drop (call $host (local.get 0)))))
            (i32.const 7))))" };
    SECTION("thrown by a callee")
    {
        checkSteps({ .wat = Catching, .called = "direct", .argument = 0, .reentered = {} },
                   {
                       { "over the call", 1, 3, StepOver, "a1:7" },
                       { "over the throw", 0, 0, StepOver, "a1:7" },
                       { "into the throw", 0, 0, StepIn, "a1:7" },
                       { "out of the thrower", 0, 0, StepOut, "a1:7" },
                   });
    }
    SECTION("through a host function")
    {
        checkSteps({ .wat = Catching, .called = "nested", .argument = 0, .reentered = { 1 } },
                   {
                       { "over the call", 2, 3, StepOver, "a2:7" },
                       { "over the throw", 0, 0, StepOver, "a2:7" },
                       { "out of the thrower", 0, 0, StepOut, "a2:7" },
                   });
    }
}

TEST_CASE("DebugStepping.callsOfAHostFunctionAreNotTheSameFrame")
{
    // The host function calls 0 twice, or 1, which traps two frames deep, and then 0: what it calls next has
    // the depth of the frame that ended, and is neither it nor its caller.
    constexpr auto Nested = std::string_view { R"((module (type $unary (func (param i32) (result i32)))
        (import "host" "call" (func $host (type $unary)))
        (func $leaf (type $unary) (i32.add (local.get 0) (i32.const 1)))
        (func $trapping (type $unary) (call $deeper (local.get 0)))
        (func $deeper (type $unary) unreachable)
        (func (export "main") (type $unary) (call $host (local.get 0)))))" };
    SECTION("each returns")
    {
        checkSteps({ .wat = Nested, .called = "main", .argument = 1, .reentered = { 1, 1 } },
                   {
                       { "over the host's call", 3, 1, StepOver, "a3:2" },
                       { "over it by a line", 3, 0, StepOver, "a3:2", { { 3, 0, 2 } } },
                       { "into the host's call", 3, 1, StepIn, "a0:0 host a3:1" },
                       { "over the first's return", 0, 3, StepOver, "a3:2" },
                       { "over a line of the first", 0, 0, StepOver, "a3:2", { { 0, 0, 4 } } },
                       { "out of the first", 0, 1, StepOut, "a3:2" },
                       { "into the first's return", 0, 3, StepIn, "a0:0 host a3:1" },
                   });
    }
    SECTION("the first traps, and the host function goes on")
    {
        checkSteps({ .wat = Nested,
                     .called = "main",
                     .argument = 1,
                     .reentered = { 2, 1 },
                     .failures = DebuggedGuest::Failures::Swallowed },
                   {
                       { "over the trap", 2, 0, StepOver, "a3:2" },
                       { "out of the trapping frame", 2, 0, StepOut, "a3:2" },
                       { "into the trap", 2, 0, StepIn, "a0:0 host a3:1" },
                   });
    }
}

TEST_CASE("DebugStepping.aRangeCoversEveryTurnOfALoop")
{
    // 0: loop, local.get, local.get, i32.add, local.set, local.get, i32.const, i32.sub, local.tee, br_if,
    // end, local.get, end.
    checkSteps(
        { .wat = R"((module (func (export "main") (param $n i32) (result i32) (local $sum i32)
                    (loop $next
                        (local.set $sum (i32.add (local.get $sum) (local.get $n)))
                        (br_if $next (local.tee $n (i32.sub (local.get $n) (i32.const 1)))))
                    (local.get $sum))))",
          .called = "main",
          .argument = 5,
          .reentered = {} },
        {
            { "the whole loop", 0, 0, StepOver, "a0:11", { { 0, 0, 11 } } },
            { "the whole loop, stepping in", 0, 3, StepIn, "a0:11", { { 0, 0, 11 } } },
            { "its body's first line", 0, 1, StepOver, "a0:5", { { 0, 1, 5 } } },
            { "two ranges, and what lies between", 0, 1, StepOver, "a0:5", { { 0, 1, 5 }, { 0, 9, 10 } } },
            { "a range that starts elsewhere", 0, 0, StepOver, "a0:1", { { 0, 11, 12 } } },
        });
}

TEST_CASE("DebugStepping.aHandlerSkipsCodeThatIsNotTheUsers")
{
    // The handler answers every stop in the library with a step in within the whole function. So the user
    // steps from their call into the callback the library makes, and out of it to their code.
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const library = debugged.load("lib", R"((module (type $unary (func (param i32) (result i32)))
        (func $helper (type $unary) (i32.add (local.get 0) (i32.const 1)))
        (func (export "apply") (param $callback (ref $unary)) (param i32) (result i32)
            (call $helper (call_ref $unary (call $helper (local.get 1)) (local.get $callback))))))");
    auto const libraryInstance = debugged.instantiate(library);
    debugged.imports.define("lib", "apply", libraryInstance, "apply");
    // 0: local.get, local.get, i32.mul, end. 1: ref.func, local.get, call, end.
    auto const user = debugged.load("user", R"((module (type $unary (func (param i32) (result i32)))
        (import "lib" "apply" (func $apply (param (ref $unary)) (param i32) (result i32)))
        (elem declare func $square)
        (func $square (type $unary) (i32.mul (local.get 0) (local.get 0)))
        (func (export "main") (type $unary) (call $apply (ref.func $square) (local.get 0)))))");
    auto const instance = debugged.instantiate(user);
    auto skipped = 0;
    debugged.intercept = [&](PausedGuest& paused) -> std::optional<Resume> {
        auto const& newest = paused.frames().front();
        auto const& module = debugged.named(*paused.moduleOf(newest));
        if (module.name != "lib")
            return std::nullopt;
        ++skipped;
        return Resume { .kind = StepIn, .within = { module.wholeFunction(newest.location) } };
    };
    std::ignore = debugged.breakAt(user, 1, 2);
    SECTION("stepping in throughout")
    {
        debugged.resumes = {
            Resume { StepIn }, Resume { StepIn }, Resume { StepIn }, Resume { StepIn }, Resume { StepIn }
        };
        CHECK(debugged.call(instance, "main", 2) == 10U);
        CHECK(debugged.stops
              == std::vector<std::string> { "Breakpoint user1:2",
                                            "Step user0:0 lib1:3 user1:2",
                                            "Step user0:1 lib1:3 user1:2",
                                            "Step user0:2 lib1:3 user1:2",
                                            "Step user0:3 lib1:3 user1:2",
                                            "Step user1:3" });
    }
    SECTION("out of the callback")
    {
        debugged.resumes = { Resume { StepIn }, Resume { StepOut } };
        CHECK(debugged.call(instance, "main", 2) == 10U);
        CHECK(debugged.stops
              == std::vector<std::string> {
                  "Breakpoint user1:2", "Step user0:0 lib1:3 user1:2", "Step user1:3" });
    }
    // Entered, entered a helper, back from it, and after the callback the same again.
    CHECK(skipped >= 5);
}

TEST_CASE("DebugStepping.aStepGoesOnPastBreakpointsAnsweredByProceed")
{
    // 0: local.get, i32.const, i32.add, end. 1: local.get, return_call, end. 2: local.get, call, end. The
    // tail call within the step's offsets has a breakpoint: what it calls is not the stepping frame.
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const module = debugged.load("a", R"((module (type $unary (func (param i32) (result i32)))
        (func $leaf (type $unary) (i32.add (local.get 0) (i32.const 1)))
        (func $tail (type $unary) (return_call $leaf (local.get 0)))
        (func (export "main") (type $unary) (call $tail (local.get 0)))))");
    auto const instance = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 1, 0);
    std::ignore = debugged.breakAt(module, 1, 1);
    debugged.resumes = { Resume { .kind = StepOver, .within = { module.range(1, 0, 2) } },
                         Resume { Proceed } };
    CHECK(debugged.call(instance, "main", 1) == 2U);
    CHECK(debugged.stops
          == std::vector<std::string> { "Breakpoint a1:0 a2:1", "Breakpoint a1:1 a2:1", "Step a2:2" });
}
