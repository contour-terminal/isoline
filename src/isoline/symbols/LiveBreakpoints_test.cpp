// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

// Breakpoints on lines of a running guest: how often a line is entered, counted by steps of one instruction
// and by LLVM's record of the rows, against how often its breakpoint stops.

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace api = isoline::api;
namespace debug = isoline::debug;
namespace json = isoline::json;

namespace
{

/// An instruction that ran, and how many frames were on the stack.
struct Step
{
    debug::CodeLocation where;
    std::size_t depth = 0;
};

/// Notes each instruction, or each breakpoint.
class Recorder final: public debug::IDebugHandler
{
  public:
    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest) override
    {
        auto const frames = guest.frames();
        _steps.push_back({ .where = frames.front().location, .depth = frames.size() });
        return { .kind = debug::ResumeKind::StepIn };
    }

    /// The steps since the last call.
    [[nodiscard]] std::vector<Step> take() { return std::exchange(_steps, {}); }

  private:
    std::vector<Step> _steps;
};

/// Counts the stops.
class Counter final: public debug::IDebugHandler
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

/// A guest that is loaded, with a store under a debugger.
class Running
{
  public:
    Running(std::string_view guest, debug::Debugger& debugger):
        _engine { api::EngineConfig { .features = isoline::FeatureSet::wasm3(),
                                      .engine = api::ExecutionEngine::Interpreter,
                                      .debugCode = api::DebugCode::Emitted } },
        _module { load(guest) },
        _store { _engine, _allocator, api::StoreOptions { .limits = std::nullopt, .debugger = &debugger } },
        _instance { _store.instantiate(_module, api::Imports {}).value() }
    {
    }

    [[nodiscard]] api::Module const& module() const noexcept { return _module; }

    /// Calls an exported function.
    int32_t call(std::string_view name, std::vector<int32_t> const& arguments)
    {
        switch (arguments.size())
        {
            case 0: return _instance.typed<int32_t()>(name).value().call(_store).value();
            case 1: return _instance.typed<int32_t(int32_t)>(name).value().call(_store, arguments[0]).value();
            case 2:
                return _instance.typed<int32_t(int32_t, int32_t)>(name)
                    .value()
                    .call(_store, arguments[0], arguments[1])
                    .value();
            default:
                return _instance.typed<int32_t(int32_t, int32_t, int32_t)>(name)
                    .value()
                    .call(_store, arguments[0], arguments[1], arguments[2])
                    .value();
        }
    }

  private:
    [[nodiscard]] api::Module load(std::string_view guest) const
    {
        auto const bytes = isoline::dwarf::testing::readGuestFile(std::string { guest } + ".wasm");
        return _engine.load(std::as_bytes(std::span { bytes })).value();
    }

    api::Engine _engine;
    api::Module _module;
    api::HeapMemoryAllocator _allocator;
    api::Store _store;
    api::Instance _instance;
};

/// The lines of one source as LLVM's record of a guest has them.
class RecordedLines
{
  public:
    /// Reads the record of @p guest, whose one unit has this source as file 0 or 1.
    RecordedLines(std::string_view guest, debug::CodeMap const& map)
    {
        auto const record =
            json::read(isoline::dwarf::testing::readGuestFile(std::string { guest } + ".dwarfdump.json"));
        REQUIRE(record.has_value());
        for (auto const& each: *(*record)["lines"].asArray()->front()["rows"].asArray())
        {
            auto const& row = *each.asArray();
            auto const flags = row[4].asString();
            _rows[static_cast<uint32_t>(*row[0].asUnsigned()) + map.codeSectionOffset()] =
                Row { .line = flags->contains('e') ? 0 : static_cast<uint32_t>(*row[2].asUnsigned()),
                      .isStatement = flags->contains('s') };
        }
    }

    /// How often @p steps come from another line into a line, by the line. Code of no line belongs to the
    /// line before, and a call is no way out of its line. Only entries where the line begins a statement
    /// count.
    [[nodiscard]] std::map<uint32_t, int> entries(std::span<Step const> steps) const
    {
        auto counts = std::map<uint32_t, int> {};
        auto lines = std::vector<uint32_t> {}; // The line each frame stands on.
        for (auto const& step: steps)
        {
            auto const isNew = step.depth > lines.size();
            lines.resize(step.depth);
            auto const row = std::prev(_rows.upper_bound(step.where.offset));
            if (isNew)
                lines.back() = 0;
            if (row->second.line == 0 || row->second.line == lines.back())
                continue;
            lines.back() = row->second.line;
            counts[row->second.line] += row->second.isStatement ? 1 : 0;
        }
        return counts;
    }

  private:
    struct Row
    {
        uint32_t line = 0;
        bool isStatement = false; ///< Whether the line begins there: a flag of the format.
    };

    std::map<uint32_t, Row> _rows; ///< By module offset.
};

/// A call of a loop of loops.c.
struct LoopCall
{
    std::string_view name;
    std::vector<int32_t> arguments; ///< Without the table, which comes last where TakesTable says so.
    bool takesTable = true;         ///< Whether the function has that argument.
};

/// Calls that come through every loop, its remainders too.
[[nodiscard]] std::vector<LoopCall> loopCalls()
{
    auto calls = std::vector<LoopCall> {};
    for (auto const count: { 0, 1, 2, 3, 4, 5, 8, 9, 15 })
    {
        calls.push_back({ .name = "unrolled", .arguments = { count } });
        calls.push_back({ .name = "split", .arguments = { count, 0 } });
        calls.push_back({ .name = "split", .arguments = { count, 1 } });
        calls.push_back({ .name = "sorted", .arguments = { count } });
        calls.push_back({ .name = "peeled", .arguments = { count } });
        calls.push_back({ .name = "leaving", .arguments = { count } });
        calls.push_back({ .name = "collatz", .arguments = { count + 1 }, .takesTable = false });
    }
    return calls;
}

/// The text of the lines of loops.c, the first one first.
[[nodiscard]] std::vector<std::string> sourceLines()
{
    auto lines = std::vector<std::string> {};
    auto const source = isoline::dwarf::testing::readGuestFile("loops.c");
    for (auto const line: std::views::split(std::string_view { source }, '\n'))
        lines.emplace_back(line.begin(), line.end());
    return lines;
}

constexpr auto LoopsPath = std::string_view { "/guest/loops.c" };

} // namespace

TEST_CASE("LiveBreakpoints.stopAsOftenAsALineRuns")
{
    auto const guest =
        GENERATE(as<std::string> {}, "loops-o0-v4", "loops-o2-v5", "loops-o3-v5", "loops-os-v5");
    INFO(guest);
    auto recorder = Recorder {};
    auto debugger = debug::Debugger { recorder, { .entry = debug::StopAtEntry::Yes } };
    auto running = Running { guest, debugger };
    auto map = debug::CodeMap::of(running.module()).value();
    auto const recorded = RecordedLines { guest, map };
    auto const symbols = DwarfSymbols::create(std::move(map)).value();
    auto const source = sourceLines();

    auto placesByLine = std::map<uint32_t, std::set<uint32_t>> {};
    auto const positions = symbols->linesWithCode(LoopsPath, 1, 1000);
    REQUIRE(positions.has_value());
    for (auto const& position: *positions)
    {
        auto const places = placesOf(*symbols, LoopsPath, position.line);
        REQUIRE(places.has_value());
        for (auto const& place: places->places)
            placesByLine[position.line].insert(place.location.offset);
    }

    for (auto const& call: loopCalls())
    {
        auto arguments = call.arguments;
        if (call.takesTable)
            arguments.push_back(running.call("reset", {}));
        static_cast<void>(recorder.take());
        static_cast<void>(running.call(call.name, arguments));
        auto const steps = recorder.take();
        CAPTURE(call.name, call.arguments, steps.size());
        for (auto const& [line, entries]: recorded.entries(steps))
        {
            auto const& places = placesByLine[line];
            auto const stops = static_cast<int>(std::ranges::count_if(
                steps, [&places](Step const& step) { return places.contains(step.where.offset); }));
            CAPTURE(line, source[line - 1], entries, stops);
            // The head of a `for` has one place where its parts are told apart.
            auto const isHead = source[line - 1].contains("for (");
            if (entries > 0)
                CHECK(stops >= 1);
            if (guest == "loops-o0-v4" && !isHead)
                CHECK(stops == entries);
        }
    }
}

TEST_CASE("LiveBreakpoints.areWhatTheDebuggerStopsAt")
{
    auto counter = Counter {};
    auto debugger = debug::Debugger { counter };
    auto running = Running { "loops-o0-v4", debugger };
    auto const symbols = DwarfSymbols::create(debug::CodeMap::of(running.module()).value()).value();
    auto const places = placesOf(*symbols, LoopsPath, lineWith("loops.c", "// stop: while"));
    REQUIRE(places.has_value());
    for (auto const& place: places->places)
        REQUIRE(debugger.setBreakpoint(running.module(), place.location).has_value());
    // 6, 3, 10, 5, 16, 8, 4, 2, 1: eight turns, and the look that ends them.
    CHECK(running.call("collatz", { 6 }) == 8);
    CHECK(counter.take() == 9);
    CHECK(running.call("collatz", { 1 }) == 0);
    CHECK(counter.take() == 1);
}
