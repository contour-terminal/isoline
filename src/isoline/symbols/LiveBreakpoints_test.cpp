// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

// Breakpoints on lines of a running guest.

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace api = isoline::api;
namespace debug = isoline::debug;

namespace
{

/// Counts the stops.
class CountingHandler final: public debug::IDebugHandler
{
  public:
    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest) override
    {
        CHECK(guest.reason() == debug::StopReason::Breakpoint);
        ++_stops;
        return {};
    }

    /// The stops since the last call.
    [[nodiscard]] int take() { return std::exchange(_stops, 0); }

  private:
    int _stops = 0;
};

} // namespace

TEST_CASE("LiveBreakpoints.stopHoweverOftenALoopRuns")
{
    auto const bytes = isoline::dwarf::testing::readGuestFile("loops-o3-v5.wasm");
    auto const engine = api::Engine { api::EngineConfig { .features = isoline::FeatureSet::wasm3(),
                                                          .engine = api::ExecutionEngine::Interpreter,
                                                          .debugCode = api::DebugCode::Emitted } };
    auto const module = engine.load(std::as_bytes(std::span { bytes }));
    REQUIRE(module.has_value());
    auto map = debug::CodeMap::of(*module);
    REQUIRE(map.has_value());
    auto const symbols = DwarfSymbols::create(*std::move(map));
    REQUIRE(symbols.has_value());

    auto handler = CountingHandler {};
    auto debugger = debug::Debugger { handler };
    for (auto const stop: { "// stop: unrolled", "// stop: split" })
    {
        auto const places = placesOf(**symbols, "/guest/loops.c", lineWith("loops.c", stop));
        REQUIRE(places.has_value());
        // The optimiser did write the line several times.
        CHECK(places->places.size() > 1);
        for (auto const& place: places->places)
            REQUIRE(debugger.setBreakpoint(*module, place).has_value());
    }

    auto allocator = api::HeapMemoryAllocator {};
    auto store =
        api::Store { engine, allocator, api::StoreOptions { .limits = std::nullopt, .debugger = &debugger } };
    auto const instance = store.instantiate(*module, api::Imports {});
    REQUIRE(instance.has_value());
    auto const reset = instance->typed<int32_t()>("reset");
    auto const unrolled = instance->typed<int32_t(int32_t, int32_t)>("unrolled");
    auto const split = instance->typed<int32_t(int32_t, int32_t, int32_t)>("split");
    REQUIRE((reset.has_value() && unrolled.has_value() && split.has_value()));

    // The line of each loop runs `count` times: at least one stop, and no more than that.
    for (auto const count: std::views::iota(0, 17))
    {
        CAPTURE(count);
        auto const isAsPromised = [count](int stops) {
            return count == 0 ? stops == 0 : stops >= 1 && stops <= count;
        };
        auto const table = reset->call(store);
        REQUIRE(table.has_value());
        CHECK(handler.take() == 0);
        CHECK(unrolled->call(store, count, *table).has_value());
        CHECK(isAsPromised(handler.take()));
        for (auto const choice: { 0, 1 })
        {
            CAPTURE(choice);
            CHECK(split->call(store, count, choice, *table).has_value());
            CHECK(isAsPromised(handler.take()));
        }
    }
}
