// SPDX-License-Identifier: Apache-2.0
//
// A first debugger (docs/embedding.md, "Debugging a guest"): it stops a guest at a breakpoint, steps over a
// call, changes a local, calls a guest function while the guest is paused, and lets it go on to another
// result.

#include <array>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <print>
#include <span>
#include <string_view>
#include <variant>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>

namespace api = isoline::api;
namespace debug = isoline::debug;

namespace
{

// --8<-- [start:guest]
constexpr auto Guest = std::string_view { R"(
    (module
      (func $square (param $x i32) (result i32)
        (i32.mul (local.get $x) (local.get $x)))
      (func (export "sum_of_squares") (param $a i32) (param $b i32) (result i32)
        local.get $a
        call $square     ;; instruction 1: the breakpoint
        local.get $b     ;; instruction 2: where a step over the call ends
        call $square
        i32.add))
)" };
constexpr auto Square = uint32_t { 0 };       // Both functions by index,
constexpr auto SumOfSquares = uint32_t { 1 }; // which a compiler knows of the code it made.
constexpr auto LocalB = uint32_t { 1 };
// --8<-- [end:guest]

// --8<-- [start:handler]
/// The debugger's client: it is asked at every stop how the guest goes on.
class Client final: public debug::IDebugHandler
{
  public:
    /// No exception may leave it. The output of this one throws where it cannot be written; a debugger that
    /// must outlive that catches it here.
    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest) override
    {
        auto const resume = answer(guest);
        if (resume)
            return *resume;
        std::println(stderr, "the debugger failed: {}", resume.error());
        return debug::Resume { .kind = debug::ResumeKind::Terminate }; // Ends the call, not the store.
    }

  private:
    using Answer = std::expected<debug::Resume, std::string_view>;

    /// Goes by why the guest stopped.
    [[nodiscard]] static Answer answer(debug::PausedGuest& guest)
    {
        switch (guest.reason())
        {
            case debug::StopReason::Breakpoint: return atBreakpoint(guest);
            case debug::StopReason::Step: return afterStep(guest);
            default: return debug::Resume { .kind = debug::ResumeKind::Continue };
        }
    }

    /// The function the guest stands in. At a trap there may be none left, or a host function's.
    /// @return Its frame; null where it is not one of the guest's.
    [[nodiscard]] static debug::FrameInfo const* newestFrame(debug::PausedGuest const& guest)
    {
        auto const frames = guest.frames();
        return frames.empty() || frames.front().kind == debug::FrameKind::Host ? nullptr : &frames.front();
    }

    /// Shows the newest frame's locals, and steps over the call the guest is before.
    [[nodiscard]] static Answer atBreakpoint(debug::PausedGuest& guest)
    {
        auto const* const frame = newestFrame(guest);
        auto const locals = guest.locals(0);
        if (frame == nullptr || !locals)
            return std::unexpected { "no locals" };
        std::println("breakpoint in function {}", frame->location.function);
        for (auto const& local: *locals)
            if (auto const* const value = std::get_if<api::Value>(&local))
                if (auto const* const number = std::get_if<api::I32>(value))
                    std::println("  a local is {}", number->bits);
        return debug::Resume { .kind = debug::ResumeKind::StepOver };
    }

    /// Makes $b 5, and asks the guest itself what the square of that is.
    [[nodiscard]] static Answer afterStep(debug::PausedGuest& guest)
    {
        auto const* const frame = newestFrame(guest);
        if (frame == nullptr)
            return std::unexpected { "no frame" };
        auto const five = api::Value { api::I32 { 5 } };
        if (!guest.setLocal(0, LocalB, five))
            return std::unexpected { "$b was not set" };

        auto const square = guest.function(frame->instance, Square); // It is not exported.
        if (!square)
            return std::unexpected { "no function $square" };
        auto result = std::array<api::Value, 1> {};
        // At most 1000 steps, so that a call that never ends does not hang the debugger.
        if (!guest.call(*square, std::span { &five, 1 }, result, debug::StepBudget { .steps = 1000 }))
            return std::unexpected { "$square failed" };
        std::println("stepped; $b is 5 now, and its square {}", std::get<api::I32>(result[0]).bits);
        return debug::Resume { .kind = debug::ResumeKind::Continue };
    }
};
// --8<-- [end:handler]

} // namespace

int main()
{
    // --8<-- [start:attach]
    // Only an engine that makes debug code has guests that can stop.
    auto const engine = api::Engine { api::EngineConfig { .debugCode = api::DebugCode::Emitted } };
    auto memory = api::HeapMemoryAllocator {};
    auto client = Client {};
    auto debugger = debug::Debugger { client }; // Outlives the store, as its client outlives it.
    auto options = api::StoreOptions {};
    options.debugger = &debugger;
    options.stackFit = api::StackFit::FitToThisThread; // A Windows program's first thread has 1 MiB.
    auto const created = api::Store::create(engine, memory, options);
    if (!created)
        website::fail("cannot make a store");
    auto& store = **created;
    // --8<-- [end:attach]

    // --8<-- [start:breakpoint]
    auto const module = website::load(engine, Guest);
    auto const map = debug::CodeMap::of(module);
    if (!map)
        website::fail("the module has no debug code");
    // Set before the module is instantiated, a breakpoint stops its start function too.
    auto const breakpoint = map->locationOf(SumOfSquares, 1).and_then([&](debug::CodeLocation const& where) {
        return debugger.setBreakpoint(module, where);
    });
    if (!breakpoint)
        website::fail("the breakpoint was refused");
    // --8<-- [end:breakpoint]

    // --8<-- [start:run]
    auto const instance = website::start(store, module);
    auto const sumOfSquares = instance.typed<int32_t(int32_t, int32_t)>("sum_of_squares");
    if (!sumOfSquares)
        website::fail("the guest has no function sum_of_squares()");
    auto const sum = sumOfSquares->call(store, 3, 4); // The client is called within this call.
    if (!sum)
        website::fail("sum_of_squares() failed");
    std::println("sum_of_squares(3, 4) = {}", *sum); // 3 * 3 + 5 * 5, not 3 * 3 + 4 * 4.
    // --8<-- [end:run]
    return *sum == 34 ? EXIT_SUCCESS : EXIT_FAILURE;
}
