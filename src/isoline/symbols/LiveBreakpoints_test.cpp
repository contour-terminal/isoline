// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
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
    /// How often a line is entered.
    struct Entries
    {
        int marked = 0; ///< In copies where the record has a statement of the line.
        int bare = 0;   ///< In inlined copies that have code of the line and no statement of it.
    };

    /// Reads the record of @p guest.
    RecordedLines(std::string_view guest, debug::CodeMap const& map)
    {
        auto const record =
            json::read(isoline::dwarf::testing::readGuestFile(std::string { guest } + ".dwarfdump.json"));
        REQUIRE(record.has_value());
        for (auto const& each: *(*record)["inlined"].asArray())
        {
            // The caller comes first.
            auto const caller = _callers.find(*each["caller"].asUnsigned());
            auto const depth = caller == _callers.end() ? std::size_t { 1 } : caller->second.depth + 1;
            auto const entry = *each["offset"].asUnsigned();
            _callers[entry] = Copy { .caller = *each["caller"].asUnsigned(), .depth = depth };
            for (auto const& range: *each["ranges"].asArray())
                _inlined.push_back({ .begin = static_cast<uint32_t>(*(*range.asArray())[0].asUnsigned())
                                              + map.codeSectionOffset(),
                                     .end = static_cast<uint32_t>(*(*range.asArray())[1].asUnsigned())
                                            + map.codeSectionOffset(),
                                     .entry = entry });
        }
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
        for (auto const& [offset, row]: _rows)
            if (row.isStatement)
                _marked.insert({ row.line, entryAt(offset) });
    }

    /// How often @p steps come into a line from another one, or into another inlined copy of it; by the line.
    /// Code of no line belongs to the line before, and a call is no way out of its line, neither one that was
    /// inlined. Only entries where the line begins a statement count, and in copies without one all.
    [[nodiscard]] std::map<SourceLine, Entries> entries(std::span<Step const> steps) const
    {
        auto counts = std::map<SourceLine, Entries> {};
        auto frames =
            std::vector<std::vector<Place>> {}; // Of each frame its inlined calls, the innermost last.
        for (auto const& step: steps)
        {
            frames.resize(step.depth);
            auto const next = _rows.upper_bound(step.where.offset);
            // Before the first row is code without source.
            if (next == _rows.begin())
                continue;
            auto const& row = std::prev(next)->second;
            if (row.line.second == 0)
                continue;
            auto& places = frames.back();
            auto const entry = entryAt(step.where.offset);
            auto const chain = chainOf(entry);
            // What the calls that go on have in common with those before.
            auto const same = std::ranges::mismatch(places, chain, {}, &Place::entry).in1 - places.begin();
            places.resize(static_cast<std::size_t>(same));
            for (auto const each: chain | std::views::drop(same))
                places.push_back({ .entry = each, .line = {} });
            if (std::exchange(places.back().line, row.line) == row.line)
                continue;
            if (_marked.contains({ row.line, entry }))
                counts[row.line].marked += row.isStatement ? 1 : 0;
            else if (entry != 0)
                ++counts[row.line].bare;
        }
        return counts;
    }

  private:
    struct Row
    {
        SourceLine line {};
        bool isStatement = false; ///< Whether the line begins there: a flag of the format.
    };

    /// An inlined call.
    struct Copy
    {
        uint64_t caller = 0; ///< What it was inlined into.
        std::size_t depth = 0;
    };

    /// Code of an inlined call.
    struct Inlined
    {
        uint32_t begin = 0;
        uint32_t end = 0;
        uint64_t entry = 0;
    };

    /// Where a function or an inlined call stands.
    struct Place
    {
        uint64_t entry = 0; ///< 0 for the function.
        SourceLine line {};
    };

    /// The innermost inlined call at a module offset; 0 for none.
    [[nodiscard]] uint64_t entryAt(uint32_t offset) const
    {
        auto innermost = uint64_t { 0 };
        auto depth = std::size_t { 0 };
        for (auto const& each: _inlined)
            if (each.begin <= offset && offset < each.end && _callers.at(each.entry).depth > depth)
            {
                innermost = each.entry;
                depth = _callers.at(each.entry).depth;
            }
        return innermost;
    }

    /// The function, as 0, and the inlined calls down to @p entry.
    [[nodiscard]] std::vector<uint64_t> chainOf(uint64_t entry) const
    {
        auto chain = std::vector<uint64_t> {};
        auto next = _callers.find(entry);
        while (next != _callers.end())
        {
            chain.push_back(next->first);
            next = _callers.find(next->second.caller);
        }
        chain.push_back(0);
        std::ranges::reverse(chain);
        return chain;
    }

    std::map<uint32_t, Row> _rows;     ///< By module offset.
    std::vector<Inlined> _inlined;     ///< In the order of the record.
    std::map<uint64_t, Copy> _callers; ///< The inlined calls.
    std::set<std::pair<SourceLine, uint64_t>>
        _marked; ///< Lines, and copies in which a statement of theirs begins.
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

/// How often the breakpoint of a line stops, where that is not how often RecordedLines counts that the line
/// is entered. All such lines are here; every other line stops exactly as often as it is entered.
struct KnownStops
{
    std::string_view levels;              ///< The guests, by the middle of their names: `o2 os`.
    std::string_view source;              ///< The file.
    std::string_view call;                ///< What was called: an export of loops.c, or `run`.
    std::string_view marker;              ///< What stands in the line.
    int (*stopsFor)(int count) = nullptr; ///< By the first argument of the call, 0 for run().
};

/// How often `values[other] > 12` of `leaving` is asked, by the source: reset() makes the values 1, 2, 3 and
/// so on. In each of the three turns of the outer loop it is asked for every value that 3 does not divide, up
/// to 13, which is the first to end the inner loop.
[[nodiscard]] constexpr int askedInLeaving(int count)
{
    auto const last = std::min(count, 13);
    return 3 * (last - (last / 3));
}

constexpr auto KnownLines = std::to_array<KnownStops>({
    // The places are as many as the line's runs, by the source: the copies of `put` have no statement of it.
    { "o0 o2 o3 os", "loops.c", "copied", "// stop: put", [](int count) { return 3 + (2 * count) + 2; } },
    { "o2 o3 os", "loops.c", "run", "// stop: put", [](int) { return 9; } },
    // So they are here. The line is entered more than once in a run: a part of its statement has a line of
    // its
    // own, or code of another line lies in its middle.
    { "o0", "loops.c", "parted", "// runs: ternary", [](int) { return 1; } },
    { "o0", "loops.c", "parted", "// runs: chain", [](int) { return 1; } },
    { "o0", "loops.c", "parted", "// runs: turning", [](int count) { return std::max(count, 1); } },
    { "o0", "loops.c", "listed", "// runs: macro", [](int) { return 1; } },
    { "o0", "loops.c", "listed", "// runs: middle", [](int count) { return count > 2 ? 1 : 0; } },
    { "o0 o2 o3 os", "loops.c", "listed", "// runs: list", [](int) { return 1; } },
    { "o2 o3 os", "loops.c", "listed", "int const before = source;", [](int) { return 1; } },
    { "o0", "loops.c", "run", "// runs: macro", [](int) { return 1; } },
    { "o0 o2 o3 os", "loops.c", "run", "// runs: list", [](int) { return 1; } },
    { "o2 o3 os", "loops.c", "run", "int const before = source;", [](int) { return 1; } },
    { "o0", "loops.c", "run", "// runs: ternary", [](int) { return 1; } },
    { "o0", "loops.c", "run", "// runs: turning", [](int) { return 2; } },
    { "o2", "blocks.cpp", "run", "// runs: first", [](int) { return 1; } },
    // The piece of the constructor behind the call.
    { "o2", "blocks.cpp", "run", "int part = 1;", [](int) { return 1; } },
    // As often as the loop turns, though the compiler goes back and forth between the two lines.
    { "o2", "blocks.cpp", "run", "source = value;", [](int) { return 3; } },
    { "o2", "blocks.cpp", "run", "// runs: link", [](int) { return 3; } },
    { "o2", "computed.c", "run", "// stop: large-quotient", [](int) { return 1; } },
    { "o2", "computed.c", "run", "// stop: small-quotient", [](int) { return 1; } },
    { "o1 o2", "inlined.cpp", "run", "// stop: innermost", [](int) { return 6; } },
    { "o1 o2", "inlined.cpp", "run", "T const result = value *", [](int) { return 2; } },
    { "o1 o2", "inlined.cpp", "run", "Pair pair {", [](int) { return 1; } },
    // The line of a class is that of the constructors the compiler made: behind the members they come back to
    // it only to return.
    { "o0", "shapes.cpp", "run", "struct Animal", [](int) { return 1; } },
    { "o0", "names.cpp", "run", "struct Base", [](int) { return 1; } },
    { "o0", "names.cpp", "run", "Derived(): v", [](int) { return 1; } },
    { "o0", "homed.hpp", "run", "struct Shape", [](int) { return 2; } },
    { "o0", "homed.hpp", "run", "struct Round", [](int) { return 1; } },
    { "o0", "homed.hpp", "run", "OfHomed(): Homed", [](int) { return 1; } },
    // The optimiser stores several members at once, which belongs to the line of one.
    { "o2", "names.cpp", "run", "int part = 1;", [](int) { return 1; } },
    { "o2", "names.cpp", "run", "sink = step * argument;", [](int) { return 1; } },
    { "o2", "names.cpp", "run", "sum = sum + ", [](int) { return 1; } },
    { "o0", "blocks.cpp", "run", "Filled() {}", [](int) { return 1; } },
    { "o0", "shapes.cpp", "run", "struct Duck:", [](int) { return 3; } },
    { "o0", "shapes.cpp", "run", "struct Swimmer:", [](int) { return 2; } },
    { "o0", "shapes.cpp", "run", "struct Walker:", [](int) { return 2; } },
    // One stop too few in each turn of the outer loop: the last look at the condition is at `hole > 0` alone,
    // which the optimiser put at the end of the loop, in another column than the place.
    { "o2 o3 os", "loops.c", "sorted", "while (hole > 0", [](int count) { return count * (count - 1) / 2; } },
    { "o2 o3 os", "loops.c", "run", "while (hole > 0", [](int) { return 36; } },
    // Too many: the comparison stops as often as it is asked, but the compiler gives its line to code behind
    // the
    // inner loop too, which is no part of it: the loop's `end`, and what is made ready for the next turn.
    // At -O2 and -O3 that is behind the first of the three turns, which are written one by one, and is passed
    // if
    // the loop runs out of values, not if 13 ends it. Without values the function returns before.
    { "o2 o3",
      "loops.c",
      "leaving",
      "if (values[other] > 12)",
      [](int count) { return askedInLeaving(count) + (count > 0 && count < 13 ? 1 : 0); } },
    // At -Os it is passed in each turn: at the operands of `++index` always, for which there is a place as
    // some ways
    // lead there past the loop; and before that at the loop's `end`, if the loop runs out of values.
    { "os",
      "loops.c",
      "leaving",
      "if (values[other] > 12)",
      [](int count) { return askedInLeaving(count) + 3 + (count > 0 && count < 13 ? 3 : 0); } },
    // The head of a loop whose first turn the optimiser wrote before it, and which it then unrolled by two:
    // the look that goes on behind the first turn is left out.
    { "o2 o3",
      "loops.c",
      "peeled",
      "// runs: peeled",
      [](int count) { return std::max((count + 1) / 2, 1); } },
    { "o2 o3", "loops.c", "run", "// runs: peeled", [](int) { return 2; } },
    // The head of a loop whose parts have one column: it stops where the loop begins, and at every turn, of
    // which the unrolled loop makes one of four.
    { "o2 o3",
      "loops.c",
      "copied",
      "// runs: copies",
      [](int count) { return 1 + (count / 4) + (count % 4); } },
    { "os", "loops.c", "copied", "// runs: copies", [](int count) { return 1 + count; } },
    { "o2 o3 os", "loops.c", "run", "// runs: copies", [](int) { return 3; } },
});

/// The row of KnownLines for a line.
/// @param guest The guest.
/// @param source The file.
/// @param call What was called.
/// @param text The text of the line.
/// @return The row's number; nothing for a line that is not there.
[[nodiscard]] std::optional<std::size_t> knownLine(std::string_view guest,
                                                   std::string_view source,
                                                   std::string_view call,
                                                   std::string_view text)
{
    auto const level = guest.substr(guest.find('-') + 1, 2);
    auto const found = std::ranges::find_if(KnownLines, [&](KnownStops const& each) {
        return each.levels.contains(level) && each.source == source && each.call == call
               && text.contains(each.marker);
    });
    return found == KnownLines.end() ? std::nullopt
                                     : std::optional { static_cast<std::size_t>(found - KnownLines.begin()) };
}

/// What calls a row of KnownLines is for.
enum class Asked : uint8_t
{
    Run,     ///< `run`.
    Exports, ///< Any other.
};

/// The markers of the rows for @p guest that no line needed: they are to go.
[[nodiscard]] std::vector<std::string_view> unusedLines(std::string_view guest,
                                                        Asked asked,
                                                        std::set<std::size_t> const& used)
{
    auto unused = std::vector<std::string_view> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, KnownLines.size()))
    {
        auto const& each = KnownLines.at(index);
        auto const isAsked = (each.call == "run") == (asked == Asked::Run)
                             && guest.starts_with(each.source.substr(0, each.source.find('.')))
                             && knownLine(guest, each.source, each.call, each.marker) == index;
        if (isAsked && !used.contains(index))
            unused.push_back(each.marker);
    }
    return unused;
}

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
        calls.push_back({ .name = "copied", .arguments = { count }, .takesTable = false });
        calls.push_back({ .name = "parted", .arguments = { count }, .takesTable = false });
        calls.push_back({ .name = "listed", .arguments = { count }, .takesTable = false });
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

/// Checks a line that KnownLines does not have: it stops as often as it is entered.
void checkStops(std::string_view guest, std::string_view text, int entries, int stops)
{
    // Without optimisation the head of a `for` is told apart from its parts, and stops where the loop begins.
    if (guest.contains("-o0-") && text.contains("for ("))
    {
        CHECK(stops >= 1);
        CHECK(stops <= entries);
    }
    else
        CHECK(stops == entries);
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
    running.onStopped = [&recorder](debug::PausedGuest& paused) {
        return recorder.onStop(paused);
    };
    auto const recorded = RecordedLines { guest, debug::CodeMap::of(running.module()).value() };
    auto const source = sourceLines("loops.c");
    auto const byLine = placesByLine(running.symbols(), std::string { LoopsPath });
    auto used = std::set<std::size_t> {};

    for (auto const& call: loopCalls())
    {
        auto arguments = call.arguments;
        if (call.takesTable)
            arguments.push_back(running.call("reset").value());
        static_cast<void>(recorder.take());
        CHECK(running.call(call.name, arguments).has_value());
        auto const steps = recorder.take();
        CAPTURE(call.name, call.arguments, steps.size());
        for (auto const& [line, counted]: recorded.entries(steps))
        {
            auto const stops = stopsAt(byLine, line, steps);
            auto const& text = source[line.second - 1];
            auto const entries = counted.marked + counted.bare;
            CAPTURE(line.second, text, counted.marked, counted.bare, stops);
            if (auto const known = knownLine(guest, "loops.c", call.name, text))
            {
                used.insert(*known);
                CHECK(stops == KnownLines.at(*known).stopsFor(call.arguments.front()));
            }
            else
                checkStops(guest, text, entries, stops);
        }
    }
    CHECK(unusedLines(guest, Asked::Exports, used).empty());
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
            running.onStopped = [&recorder](debug::PausedGuest& paused) {
                return recorder.onStop(paused);
            };
            auto const recorded = RecordedLines { guest, debug::CodeMap::of(running.module()).value() };
            CHECK(running.run() > 0);
            auto const steps = recorder.take();

            auto byLine = std::map<SourceLine, std::set<uint32_t>> {};
            for (auto const& path: running.symbols().files())
                if (path.starts_with("/guest/"))
                    byLine.merge(placesByLine(running.symbols(), path));
            auto used = std::set<std::size_t> {};
            for (auto const& [line, counted]: recorded.entries(steps))
            {
                if (!line.first.starts_with("/guest/"))
                    continue;
                auto const text = sourceLines(line.first.substr(7)).at(line.second - 1);
                auto const stops = stopsAt(byLine, line, steps);
                auto const entries = counted.marked + counted.bare;
                CAPTURE(line, text, counted.marked, counted.bare, stops);
                if (auto const known = knownLine(guest, line.first.substr(7), "run", text))
                {
                    used.insert(*known);
                    CHECK(stops == KnownLines.at(*known).stopsFor(0));
                }
                else
                    checkStops(guest, text, entries, stops);
            }
            CHECK(unusedLines(guest, Asked::Run, used).empty());
        }
}

TEST_CASE("LiveBreakpoints.areWhatTheDebuggerStopsAt")
{
    auto counter = Counter {};
    auto running = LiveGuest { "loops-o0-v4" };
    running.onStopped = [&counter](debug::PausedGuest& paused) {
        return counter.onStop(paused);
    };
    running.breakAtLineWith("loops.c", "// stop: while");
    // 6, 3, 10, 5, 16, 8, 4, 2, 1: eight turns, and the look that ends them.
    CHECK(running.call("collatz", { 6 }) == 8);
    CHECK(counter.take() == 9);
    CHECK(running.call("collatz", { 1 }) == 0);
    CHECK(counter.take() == 1);
}
