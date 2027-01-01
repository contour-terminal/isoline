// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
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
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/symbols/PausedGuestStack.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/SourceComments.hpp>
#include <isoline/symbols/testing/SourceText.hpp>

// Every stop of every debug guest while it runs: the line, the call stack and the variables of each frame,
// against what the comments in the sources state (guests.txt).

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace api = isoline::api;
namespace debug = isoline::debug;

namespace
{

/// A row of guests.txt.
struct GuestRow
{
    std::string name;
    std::vector<std::string> sources;
};

[[nodiscard]] std::vector<GuestRow> guestRows()
{
    auto rows = std::vector<GuestRow> {};
    for (auto const each: isoline::dwarf::testing::readGuestFile("guests.txt") | std::views::split('\n'))
    {
        auto const line = std::string_view { each };
        if (line.empty() || line.starts_with('#'))
            continue;
        auto fields = std::vector<std::vector<std::string>> {};
        for (auto const field: line | std::views::split('|'))
        {
            auto& words = fields.emplace_back();
            for (auto const word: field | std::views::split(' '))
                if (!std::ranges::empty(word))
                    words.emplace_back(std::string_view { word });
        }
        rows.push_back({ .name = fields.at(0).at(0), .sources = fields.at(1) });
        if (std::ranges::contains(rows.back().sources, std::string_view { "linked.cpp" }))
            rows.back().sources.emplace_back("linked.hpp");
    }
    return rows;
}

/// The comments of a guest's sources, by the path that the debug information has.
using Comments = std::map<std::string, SourceComments>;

/// Where a call does not write the name of the function that it comes to: a pointer, a virtual function, or a
/// lambda.
constexpr auto CalledAs = std::to_array<std::pair<std::string_view, std::string_view>>({
    { "add", "operation(2, 3)" },
    { "inTheGuest", "operation(value)" },
    { "operator()", "add(argument)" },
    { "operator()", "outer(argument)" },
    { "operator()", "inner(more)" },
});

/// Variables that the optimiser keeps on the operand stack, which PausedGuestStack does not read, with the
/// stop.
constexpr auto OnOperandStack = std::to_array<std::pair<std::string_view, std::string_view>>({
    { "middle", "inner" },
    { "scaled", "result" },
    { "pieces", "pair" },
    { "pieces-changed", "pair" },
    { "partial", "half" },
});

/// Checks the call stack at a stop: the innermost frame stands on the line of the stop, every other on a line
/// that calls the one before, and the outermost is run().
void checkStack(std::span<LogicalFrame const> shown)
{
    auto called = std::string {};
    for (auto const& frame: shown)
    {
        // Between a virtual call and what it comes to is code that the compiler made.
        if (!frame.position.has_value())
        {
            CHECK(called == "noise");
            continue;
        }
        auto const line = lineOf(frame);
        auto const isOfGuest = frame.position->path.starts_with("/guest/");
        CAPTURE(frame.function, frame.position->line, line, called);
        auto const isCalledHere =
            !isOfGuest || line.contains(called) || std::ranges::any_of(CalledAs, [&](auto const& row) {
                return row.first == called && line.contains(row.second);
            });
        CHECK(isCalledHere);
        called = simpleName(frame.function);
        CHECK_FALSE(called.empty());
    }
    CHECK(called == "run");
}

/// The arguments and locals of a source that no comment tells anything about where a stop shows them, or that
/// have their comment below.
struct Unstated
{
    std::string_view source;
    std::string_view variables; ///< `function.variable`, sorted.
};

constexpr auto UnstatedVariables = std::to_array<Unstated>({
    // No rule shows a std::vector<bool>. What changing() has is held step by step by LiveContainers_test.cpp.
    { "containers",
      "Tracked.other Tracked.this cached.value changing.both changing.chain changing.either changing.hashed "
      "changing.maybe changing.names changing.row changing.text growing.last growing.names growing.numbers "
      "growing.tracked locals.emptyLocalBits locals.localBits ofInstances.failure run.failure" },
    { "catching", "run.returned run.thrown" },
    { "frames", "aligned.value checked.first checked.value grown.count grown.room" },
    { "homed", "around.this inDerived.this inSecond.this objects.hidden run.failed" },
    { "inlined", "looped.index middle.shifted middle.value templates.narrow twoCalls.both" },
    { "linked", "run.counted run.there run.total" },
    { "loops",
      "collatz.number collatz.turns copied.count put.value split.choice split.count split.index split.sum "
      "split.values unrolled.count unrolled.index unrolled.sum unrolled.values" },
    // LiveNames_test.cpp holds what its names mean.
    { "names",
      "before.argument declares.argument declares.level function.argument inBlocks.argument "
      "inBlocks.only inLambda.add inLambda.argument inLambda.limit inLambda.lost inLambda.own "
      "inLambda.this inLocalType.argument inLocalType.local inLocalType.picked inNested.argument "
      "inNested.outer inNested.own inNested.this inOne.argument inlinedOne.count inlinedOne.value "
      "inner.argument inner.this method.argument method.more method.this ofBases.argument "
      "ofUnion.argument ofUnion.this ofValue.argument operator().inner operator().more operator().most "
      "operator().this run.buffer run.derived run.sum user.argument usingInBlocks.argument "
      "withAlias.argument withDirective.argument withUnion.argument withUsing.argument" },
    { "scalars", "run.added run.failure run.total shadowed.late summed.step" },
    { "shapes",
      "Built.this calls.built indirections.member indirections.method length.this noise.this run.failure "
      "run.result total.this weighted.point" },
    { "stack",
      "calledBack.value callsOut.result callsOut.value divides.dividend divides.divisor grows.fresh "
      "grows.pages nested.below nested.depth nested.own" },
});

/// Its row for a guest; empty for one that has none.
[[nodiscard]] std::string_view unstatedOf(std::string_view guest)
{
    auto const found =
        std::ranges::find(UnstatedVariables, guest.substr(0, guest.find('-')), &Unstated::source);
    return found == UnstatedVariables.end() ? std::string_view {} : found->variables;
}

/// What was looked at in a run of a guest.
struct Seen
{
    std::set<std::pair<std::string, uint32_t>> compared {}; ///< The comments, by their files and lines.
    /// The arguments and locals that no comment tells anything about, `function.variable`.
    std::set<std::string> unstated {};
};

/// Whether the statics that a frame shows are looked at.
enum class Statics : uint8_t
{
    PassedOver,
    Compared,
};

/// Checks the variables of a frame against what is stated where it stands.
/// @param run Receives what was compared, and what was not.
/// @param addresses Receives the texts of the addresses, each with the name of what is there.
void checkVariables(LiveGuest& live,
                    PausedGuestStack& physical,
                    LogicalFrame const& frame,
                    Comments const& comments,
                    std::string_view stop,
                    Statics statics,
                    Seen& run,
                    std::vector<std::pair<std::string, std::string>>& addresses)
{
    // The library's functions between those of the guest state nothing.
    if (!frame.position.has_value() || !comments.contains(frame.position->path))
        return;
    auto const& stated = comments.at(frame.position->path);
    auto const line = frame.position->line;
    CAPTURE(frame.function, line);
    auto seen = std::multiset<std::string> {};
    auto scopes = live.symbols().scopes(frame);
    // A local hides an argument of its name.
    std::ranges::stable_partition(scopes, [](Scope const& scope) { return scope.kind == ScopeKind::Locals; });
    for (auto const& scope: scopes)
    {
        if (scope.kind == ScopeKind::Statics && statics == Statics::PassedOver)
            continue;
        auto const page =
            live.symbols().variables(frame, scope, physical.guest(frame.physicalFrame), 0, 1000);
        CHECK(page.end == WalkEnd::Complete);
        for (auto const& variable: page.values)
        {
            auto const name = simpleName(variable.name());
            auto const all = stated.statedAt(name, line, stop);
            // The innermost of several of a name comes first. A static of another file or function has no
            // statement here.
            auto const index = scope.kind == ScopeKind::Statics ? 0 : seen.count(name);
            seen.insert(name);
            CAPTURE(scope.name, variable.name(), index);
            CHECK_FALSE(variable.text().empty());
            CHECK_FALSE(variable.typeName().empty());
            if (index >= all.size())
            {
                if (scope.kind != ScopeKind::Statics)
                    run.unstated.insert(std::format("{}.{}", simpleName(frame.function), name));
                continue;
            }
            // What a line declares has its value behind it.
            if (scope.kind == ScopeKind::Locals && all[index].codeLine == line
                && all[index].value.text != "not available")
                continue;
            run.compared.emplace(frame.position->path, all[index].line);
            auto const difference = differenceOf(variable, all[index].value, addresses);
            CAPTURE(difference);
            if (std::ranges::contains(OnOperandStack, std::pair { stop, std::string_view { name } }))
                CHECK(difference.contains("is not available"));
            else if (all[index].isSure || !difference.contains("is not available"))
                CHECK(difference.empty());
        }
    }
    for (auto const& name: stated.namesAt(line, stop))
    {
        CAPTURE(name);
        CHECK(seen.contains(name));
    }
}

/// What a value's explanation says of the local that it was in, as the case below states it.
[[nodiscard]] std::string_view lossOf(Value const& value)
{
    auto const why = value.explanation();
    if (why.starts_with("it was overwritten"))
        return ", overwritten";
    return why.starts_with("it may have been overwritten") ? ", maybe overwritten" : "";
}

} // namespace

TEST_CASE("LiveValues.everyStopShowsWhatItsSourceStates")
{
    auto const guest = GENERATE(from_range(guestRows()));
    // What a guest shows is no matter of the dispatch, as is what stops it: one is enough for the largest.
    auto const isLargest = guest.name == "containers-o0-v4";
    auto const dispatches = isLargest ? api::availableDispatches().last(1) : api::availableDispatches();
    for (auto const dispatch: dispatches)
    {
        INFO(guest.name << " dispatch " << static_cast<int>(dispatch));
        auto live = LiveGuest { guest.name, dispatch };
        auto driver = StepDriver {};
        auto comments = Comments {};
        auto stops =
            std::map<SourcePosition, std::string, decltype([](auto const& left, auto const& right) {
                         return std::pair { left.path, left.line } < std::pair { right.path, right.line };
                     })> {};
        for (auto const& source: guest.sources)
        {
            auto const path = std::format("/guest/{}", source);
            auto const& own = comments.try_emplace(path, source).first->second;
            for (auto const& stop: own.stops())
            {
                CAPTURE(stop.name);
                auto const places = placesOf(live.symbols(), path, stop.line);
                REQUIRE(places.has_value());
                CHECK(places->position == SourcePosition { .path = path, .line = stop.line });
                live.breakAt(*places);
                stops.emplace(places->position, stop.name);
            }
        }
        auto met = std::set<std::string> {};
        auto run = Seen {};
        live.onStopped = [&](debug::PausedGuest& paused) {
            auto const lines = live.linesAt(paused.frames().front().location);
            auto program = live.program(paused);
            CHECK_FALSE(driver.stopped(program, paused.reason(), lines).has_value());
            auto const& front = driver.shown().front();
            auto const where = front.position.value_or(SourcePosition {});
            auto const stop = stops.find(where);
            CAPTURE(front.function, where.path, where.line);
            // Nothing may be thrown here. The line is one that the breakpoint here was set for.
            CHECK(stop != stops.end());
            CHECK(std::ranges::contains(lines, where.line, &SourcePosition::line));
            if (stop == stops.end() || !met.insert(stop->second).second)
                return debug::Resume {};
            CAPTURE(stop->second);
            checkStack(driver.shown());
            auto physical = PausedGuestStack { paused, live.module() };
            auto addresses = std::vector<std::pair<std::string, std::string>> {};
            // The statics are the same in every frame of a source.
            auto withStatics = std::set<std::string> {};
            for (auto const& frame: driver.shown())
            {
                auto const kinds = withStatics.insert(frame.position.value_or(SourcePosition {}).path).second
                                       ? Statics::Compared
                                       : Statics::PassedOver;
                checkVariables(live, physical, frame, comments, stop->second, kinds, run, addresses);
            }
            // One name has one address, and no two have the same.
            auto byName = std::map<std::string, std::string> {};
            auto byAddress = std::map<std::string, std::string> {};
            for (auto const& [name, address]: addresses)
            {
                CAPTURE(name, address);
                CHECK(byName.try_emplace(name, address).first->second == address);
                CHECK(byAddress.try_emplace(address, name).first->second == name);
            }
            return debug::Resume {};
        };
        CHECK(live.run() > 0);
        CHECK(met.size() == stops.size());
        // Nor was a variable, but for those known to have no comment.
        auto unstated = std::string {};
        for (auto const& each: run.unstated)
            unstated += (unstated.empty() ? "" : " ") + each;
        CHECK(unstated == unstatedOf(guest.name));
        // No comment was passed over.
        for (auto const& [path, own]: comments)
            for (auto const& stated: own.variables())
            {
                CAPTURE(path, stated.line, stated.name);
                CHECK(run.compared.contains({ path, stated.line }));
            }
    }
}

TEST_CASE("LiveValues.aVariableWhoseLocalHasAnotherValueByNow")
{
    // clang computes results in the locals of the arguments, and goes on to name these.
    struct Row
    {
        std::string_view line;
        std::vector<std::string> values; ///< All arguments and locals there.
    };
    auto const rows = std::vector<Row> {
        { "// stop: partial",
          { "left = 3", "unused = 21", "half = {\u2026}", "first = not available", "second = 21" } },
        { "return half.first;",
          { "left = not available, maybe overwritten",
            "unused = not available, maybe overwritten",
            "half = {\u2026}",
            "first = 8",
            // Its entry in the list begins behind the write, but says of it what the one before said.
            "second = not available, overwritten" } },
        { "// stop: two-calls", { "value = 2" } },
        { "return both;", { "value = not available, maybe overwritten" } },
    };
    for (auto const* const name: { "inlined-o1-v5", "inlined-o2-v5" })
        for (auto const& row: rows)
        {
            CAPTURE(name, row.line);
            auto live = LiveGuest { name };
            live.breakAtLineWith("inlined.cpp", row.line);
            auto seen = std::vector<std::string> {};
            live.onStopped = [&](debug::PausedGuest& paused) {
                auto program = live.program(paused);
                auto const frames = program.frames();
                auto const& frame = shownFrames(frames, paused.reason()).front();
                auto const add = [&](Value const& value) {
                    seen.push_back(std::format("{} = {}{}", value.name(), value.text(), lossOf(value)));
                };
                for (auto const& scope: live.symbols().scopes(frame))
                    if (scope.kind != ScopeKind::Statics)
                        for (auto const& value:
                             live.symbols()
                                 .variables(frame, scope, program.guest(frame.physicalFrame), 0, 10)
                                 .values)
                        {
                            add(value);
                            for (auto const& member: value.children(0, 10).values)
                                add(member);
                        }
                return debug::Resume {};
            };
            CHECK(live.run() > 0);
            CHECK(seen.size() >= row.values.size());
            seen.resize(std::min(seen.size(), row.values.size()));
            CHECK(seen == row.values);
        }
}
