// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>

// Breakpoints on lines of a running guest: how often a line is entered, counted by steps of one instruction
// and by LLVM's record of the rows, against how often its breakpoint stops.

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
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
class Recorder
{
  public:
    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest)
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
class Counter
{
  public:
    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest)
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

/// A line of a source.
using SourceLine = std::pair<std::string, uint32_t>;

/// The lines of a guest as LLVM's record has them.
class RecordedLines
{
  public:
    /// Reads the record of @p guest.
    RecordedLines(std::string_view guest, debug::CodeMap const& map)
    {
        auto const record =
            json::read(isoline::dwarf::testing::readGuestFile(std::string { guest } + ".dwarfdump.json"));
        REQUIRE(record.has_value());
        for (auto const& table: *(*record)["lines"].asArray())
        {
            auto files = std::map<uint64_t, std::string> {};
            for (auto const& file: *table["files"].asArray())
                files[*(*file.asArray())[0].asUnsigned()] = *(*file.asArray())[1].asString();
            for (auto const& each: *table["rows"].asArray())
            {
                auto const& row = *each.asArray();
                auto const flags = row[4].asString();
                auto const line = flags->contains('e') ? 0U : static_cast<uint32_t>(*row[2].asUnsigned());
                auto const offset = static_cast<uint32_t>(*row[0].asUnsigned()) + map.codeSectionOffset();
                // Where one function ends, another begins.
                if (flags->contains('e') && _rows.contains(offset))
                    continue;
                _rows[offset] = Row { .line = { files.at(*row[1].asUnsigned()), line },
                                      .isStatement = flags->contains('s') };
            }
        }
    }

    /// How often @p steps come from another line into a line, by the line. Code of no line belongs to the
    /// line before, and a call is no way out of its line. Only entries where the line begins a statement
    /// count.
    [[nodiscard]] std::map<SourceLine, int> entries(std::span<Step const> steps) const
    {
        auto counts = std::map<SourceLine, int> {};
        auto lines = std::vector<SourceLine> {}; // The line each frame stands on.
        for (auto const& step: steps)
        {
            auto const isNew = step.depth > lines.size();
            lines.resize(step.depth);
            auto const next = _rows.upper_bound(step.where.offset);
            if (isNew)
                lines.back() = {};
            // Before the first row is code without source.
            if (next == _rows.begin())
                continue;
            auto const row = std::prev(next);
            if (row->second.line.second == 0 || row->second.line == lines.back())
                continue;
            lines.back() = row->second.line;
            counts[row->second.line] += row->second.isStatement ? 1 : 0;
        }
        return counts;
    }

  private:
    struct Row
    {
        SourceLine line {};
        bool isStatement = false; ///< Whether the line begins there: a flag of the format.
    };

    std::map<uint32_t, Row> _rows; ///< By module offset.
};

/// Where breakpoints go for each line of a file, by the line really used.
[[nodiscard]] std::map<SourceLine, std::set<uint32_t>> placesByLine(ISymbolSource& symbols,
                                                                    std::string const& path)
{
    auto result = std::map<SourceLine, std::set<uint32_t>> {};
    auto const positions = symbols.linesWithCode(path, 1, 1000);
    REQUIRE(positions.has_value());
    for (auto const& position: *positions)
    {
        auto const places = placesOf(symbols, path, position.line);
        REQUIRE(places.has_value());
        for (auto const& place: places->places)
            result[{ path, position.line }].insert(place.location.offset);
    }
    return result;
}

/// How many of @p steps are at one of the places of a line.
[[nodiscard]] int stopsAt(std::map<SourceLine, std::set<uint32_t>> const& byLine,
                          SourceLine const& line,
                          std::span<Step const> steps)
{
    auto const found = byLine.find(line);
    return found == byLine.end() ? 0
                                 : static_cast<int>(std::ranges::count_if(steps, [&found](Step const& step) {
                                       return found->second.contains(step.where.offset);
                                   }));
}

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

/// The text of the lines of a source, the first one first.
[[nodiscard]] std::vector<std::string> sourceLines(std::string_view file)
{
    auto lines = std::vector<std::string> {};
    auto const source = isoline::dwarf::testing::readGuestFile(file);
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
    auto running = LiveGuest { guest, isoline::api::bestDispatch(), { .entry = debug::StopAtEntry::Yes } };
    running.onStopped = std::bind_front(&Recorder::onStop, &recorder);
    auto const recorded = RecordedLines { guest, debug::CodeMap::of(running.module()).value() };
    auto const source = sourceLines("loops.c");
    auto const byLine = placesByLine(running.symbols(), std::string { LoopsPath });

    for (auto const& call: loopCalls())
    {
        auto arguments = call.arguments;
        if (call.takesTable)
            arguments.push_back(running.call("reset").value());
        static_cast<void>(recorder.take());
        CHECK(running.call(call.name, arguments).has_value());
        auto const steps = recorder.take();
        CAPTURE(call.name, call.arguments, steps.size());
        for (auto const& [line, entries]: recorded.entries(steps))
        {
            auto const stops = stopsAt(byLine, line, steps);
            auto const& text = source[line.second - 1];
            CAPTURE(line.second, text, entries, stops);
            // The head of a `for` has one place where its parts are told apart.
            auto const isHead = text.contains("for (");
            if (entries > 0)
                CHECK(stops >= 1);
            if (guest == "loops-o0-v4" && !isHead)
                CHECK(stops == entries);
        }
    }
}

TEST_CASE("LiveBreakpoints.onEveryLineOfEveryGuest")
{
    for (auto const& guest: isoline::dwarf::testing::guestNames())
        DYNAMIC_SECTION(guest)
        {
            // The library's code is most of what containers.cpp runs.
            if (guest == "containers-o0-v4")
                continue;
            auto recorder = Recorder {};
            auto running =
                LiveGuest { guest, isoline::api::bestDispatch(), { .entry = debug::StopAtEntry::Yes } };
            running.onStopped = std::bind_front(&Recorder::onStop, &recorder);
            auto const recorded = RecordedLines { guest, debug::CodeMap::of(running.module()).value() };
            CHECK(running.run() > 0);
            auto const steps = recorder.take();

            auto byLine = std::map<SourceLine, std::set<uint32_t>> {};
            for (auto const& path: running.symbols().files())
                if (path.starts_with("/guest/"))
                    byLine.merge(placesByLine(running.symbols(), path));
            auto const isOptimised = !guest.contains("-o0-");
            for (auto const& [line, entries]: recorded.entries(steps))
            {
                if (!line.first.starts_with("/guest/"))
                    continue;
                auto const text = sourceLines(line.first.substr(7)).at(line.second - 1);
                auto const stops = stopsAt(byLine, line, steps);
                CAPTURE(line, text, entries, stops);
                if (entries > 0)
                    CHECK(stops >= 1);
                // blocks.cpp has functions that are always inlined: a line that calls one is come back to
                // from its lines, and a breakpoint stops once all the same.
                if (guest.starts_with("blocks"))
                    CHECK(stops <= entries);
                else if (!isOptimised && !text.contains("for ("))
                    CHECK(stops == entries);
            }
        }
}

TEST_CASE("LiveBreakpoints.areWhatTheDebuggerStopsAt")
{
    auto counter = Counter {};
    auto running = LiveGuest { "loops-o0-v4" };
    running.onStopped = std::bind_front(&Counter::onStop, &counter);
    running.breakAtLineWith("loops.c", "// stop: while");
    // 6, 3, 10, 5, 16, 8, 4, 2, 1: eight turns, and the look that ends them.
    CHECK(running.call("collatz", { 6 }) == 8);
    CHECK(counter.take() == 9);
    CHECK(running.call("collatz", { 1 }) == 0);
    CHECK(counter.take() == 1);
}
