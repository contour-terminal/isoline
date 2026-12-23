// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/FakeStack.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/Program.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace debug = isoline::debug;
namespace dwarf = isoline::dwarf;
using debug::ResumeKind;
using dwarf::LineFlags;

namespace
{

constexpr auto Statement = LineFlags::IsStatement;
constexpr auto PrologueEnd = LineFlags::IsStatement | LineFlags::PrologueEnd;
constexpr auto NoStatement = LineFlags::None;

/// Ranges of bytes of a body.
using Bytes = std::vector<std::pair<uint32_t, uint32_t>>;

/// The places of a function's name; none where there is no such function.
[[nodiscard]] Places placesOf(DwarfSymbols& symbols, debug::CodeMap const& map, std::string_view name)
{
    auto const found = symbols.placesOfFunction(name);
    auto places = Places {};
    if (!found.has_value())
    {
        CHECK(found.error().code == SymbolErrorCode::NoSuchFunction);
        return places;
    }
    for (auto const& place: found->places)
    {
        CHECK(map.ordinalOf(place).has_value());
        places.emplace_back(place.function, place.offset - map.bodyOf(place.function).value().begin);
    }
    return places;
}

/// A frame as `0 name file:line:column`, with the number of the physical frame; `?` for no position.
[[nodiscard]] std::string shown(LogicalFrame const& frame)
{
    auto const& at = frame.position;
    return std::format("{} {} {}",
                       frame.physicalFrame,
                       frame.function,
                       at.has_value() ? std::format("{}:{}:{}", at->path, at->line, at->column) : "?");
}

/// The frames of a stack of such places.
[[nodiscard]] std::vector<LogicalFrame> framesOf(DwarfSymbols& symbols,
                                                 std::vector<std::optional<debug::CodeLocation>> places)
{
    auto stack = FakeStack { std::move(places) };
    return symbols.stack(stack);
}

/// The same as text.
[[nodiscard]] std::vector<std::string> stackOf(DwarfSymbols& symbols,
                                               std::vector<std::optional<debug::CodeLocation>> places)
{
    auto texts = std::vector<std::string> {};
    for (auto const& frame: framesOf(symbols, std::move(places)))
        texts.push_back(shown(frame));
    return texts;
}

using Texts = std::vector<std::string>;

/// A step from a place in function 0, seen from the frame @p depth calls out of the innermost one.
[[nodiscard]] std::pair<ResumeKind, Bytes> stepFrom(
    DwarfSymbols& symbols, Program const& program, uint32_t byte, ResumeKind kind, std::size_t depth = 0)
{
    auto const where = program.place(0, byte);
    auto const plan = symbols.stepPlan(framesOf(symbols, { where }).at(depth), where, kind);
    return { plan.kind, program.bytes(0, plan.within) };
}

/// A module of three functions of 30 bytes and more, whose line table tells of the first:
///
///     bytes   line  frame
///     0-5     10    outer, the prologue
///     5-8     11    outer
///     8-10    20    middle in outer, called in line 12
///     10-14   30    inner in middle, called in line 21
///     14-16   0     inner
///     16-18   21    middle, no statement
///     18-20   12    outer, no statement
///     20-24   11    outer
///     24-32   13    outer
struct Nested
{
    Nested()
    {
        program.source({ "a.cpp", "b.hpp" },
                       LineProgram {}
                           .row(program.at(0, 0), 1, 10, Statement)
                           .row(program.at(0, 5), 1, 11, PrologueEnd)
                           .row(program.at(0, 8), 2, 20, Statement)
                           .row(program.at(0, 10), 2, 30, Statement)
                           .row(program.at(0, 14), 2, 0, Statement)
                           .row(program.at(0, 16), 2, 21, NoStatement)
                           .row(program.at(0, 18), 1, 12, NoStatement)
                           .row(program.at(0, 20), 1, 11, Statement)
                           .row(program.at(0, 24), 1, 13, Statement)
                           .end(program.at(0, 32)));
        auto const middle = program.declared("middle");
        auto const inner = program.declared("inner");
        outerEntry = program.code("outer", program.whole(0));
        program.scope(Program::Block);
        middleEntry = program.inlined(middle, { 0, 8, 18 }, { .file = 1, .line = 12 });
        innerEntry = program.inlined(inner, { 0, 10, 16 }, { .file = 2, .line = 21 });
        program.end();
        program.end();
        program.end();
        program.end();
        static_cast<void>(program.code("plain", program.whole(1)));
        program.end();
        symbols = program.open();
    }

    Program program { { nops(30), nops(4), nops(4) } };
    std::unique_ptr<DwarfSymbols> symbols;
    uint32_t outerEntry = 0;
    uint32_t middleEntry = 0;
    uint32_t innerEntry = 0;
};

} // namespace

TEST_CASE("FunctionNames.findsAFunctionByAnyPartOfItsName")
{
    auto program = Program { std::vector<std::vector<uint8_t>>(9, nops(4)) };
    program.sourceWithTable(0);
    program.scope(Program::Namespace, "geometry");
    program.scope(Program::InlineNamespace, "v1");
    program.scope(Program::Class, "Point");
    auto const length = program.declared("length");
    auto const scaled = program.declared("length");
    auto const constructor = program.declared("Point");
    program.end();
    program.end();
    program.end();
    for (auto const& [origin, function]: { std::pair { length, 0U }, { scaled, 1U }, { constructor, 2U } })
    {
        program.code(origin, program.whole(function));
        program.end();
    }
    program.code("twice<int>", program.whole(3));
    program.end();
    program.code("twice<char>", program.whole(4));
    program.end();
    program.scope(Program::NamelessNamespace);
    program.code("local", program.whole(5));
    // A lambda in it.
    program.scope(Program::NamelessClass);
    program.code("operator()", program.whole(6));
    program.end();
    program.end();
    program.end();
    program.end();
    // Another source has a function of that name, too.
    program.sourceWithTable(0);
    program.scope(Program::NamelessNamespace);
    program.code("local", program.whole(7));
    program.end();
    program.end();
    program.linked("_start", program.whole(8));
    program.end();
    auto const symbols = program.open();

    auto const at = [&](std::string_view name) {
        return placesOf(*symbols, program.map(), name);
    };
    CHECK(at("length") == Places { { 0, 1 }, { 1, 1 } });
    CHECK(at("Point::length") == Places { { 0, 1 }, { 1, 1 } });
    CHECK(at("geometry::Point::length") == Places { { 0, 1 }, { 1, 1 } });
    CHECK(at("Point::Point") == Places { { 2, 1 } });
    CHECK(at("Point") == Places { { 2, 1 } });
    CHECK(at("twice") == Places { { 3, 1 }, { 4, 1 } });
    CHECK(at("twice< char >") == Places { { 4, 1 } });
    CHECK(at("local") == Places { { 5, 1 }, { 7, 1 } });
    CHECK(at("(anonymous namespace)::local") == Places { { 5, 1 }, { 7, 1 } });
    CHECK(at("operator()") == Places { { 6, 1 } });
    CHECK(at("_start") == Places { { 8, 1 } });
    for (auto const* const none: { "",
                                   "::",
                                   "Circle::length",
                                   "::Point::length",
                                   "twice<long>",
                                   "geometry",
                                   "gth",
                                   "local::operator()" })
    {
        INFO(none);
        CHECK(at(none).empty());
    }

    CHECK(stackOf(*symbols, { program.place(0, 2), program.place(6, 2), program.place(3, 2) })
          == Texts { "0 geometry::Point::length ?", "1 (anonymous class)::operator() ?", "2 twice<int> ?" });
}

TEST_CASE("FunctionNames.stopsBehindThePrologueAndInEachInlinedCopy")
{
    auto nested = Nested {};
    auto const& map = nested.program.map();
    auto const outer = nested.symbols->placesOfFunction("outer");
    REQUIRE(outer.has_value());
    CHECK(outer->position == SourcePosition { .path = "/work/a.cpp", .line = 11 });
    CHECK(outer->detail.empty());
    CHECK(outer->places == std::vector { nested.program.place(0, 5) });
    CHECK(placesOf(*nested.symbols, map, "middle") == Places { { 0, 8 } });
    CHECK(placesOf(*nested.symbols, map, "inner") == Places { { 0, 10 } });
    // It has no lines: its first instruction.
    CHECK(placesOf(*nested.symbols, map, "plain") == Places { { 1, 1 } });
}

TEST_CASE("FunctionNames.leavesOutDroppedFunctionsAndThoseOfAnotherCompilation")
{
    auto program = Program { { nops(10), nops(10) } };
    program.sourceWithTable(0);
    // One without an address, marked by 0 and long enough to reach over live code, as some producers do.
    program.builder().entry(21, dwarf::testing::Bytes {}.string("dead").u32(0).u32(20));
    program.end();
    program.builder().entry(21, dwarf::testing::Bytes {}.string("gone").u32(0xffff'ffff).u32(20));
    program.end();
    // The linker kept another unit's compilation, which is longer.
    program.code("inlineFunction", { 0, 0, 6 });
    program.end();
    program.sourceWithTable(0);
    program.code("inlineFunction", program.whole(0));
    auto const copied = program.declared("copied");
    program.inlined(copied, { 0, 4, 6 }, { .file = 1, .line = 3 });
    program.end();
    program.end();
    auto const symbols = program.open();
    CHECK(placesOf(*symbols, program.map(), "dead").empty());
    CHECK(placesOf(*symbols, program.map(), "gone").empty());
    CHECK(placesOf(*symbols, program.map(), "inlineFunction") == Places { { 0, 1 } });
    CHECK(stackOf(*symbols, { program.place(0, 4), program.place(1, 4) })
          == Texts { "0 copied ?", "0 inlineFunction ?", "1  ?" });
}

TEST_CASE("FunctionNames.nameAFunctionThatWasChangedAfterItsCompilationButNothingInIt")
{
    auto program = Program { { nops(10) } };
    program.sourceWithTable(0);
    auto const copied = program.declared("copied");
    program.code("shortened", { 0, 0, 6 });
    program.inlined(copied, { 0, 4, 6 }, { .file = 1, .line = 3 });
    program.end();
    program.end();
    auto const symbols = program.open();
    auto const frames = framesOf(*symbols, { program.place(0, 4) });
    REQUIRE(frames.size() == 1);
    CHECK(shown(frames.front()) == "0 shortened ?");
    CHECK(symbols->scopes(frames.front()).empty());
}

TEST_CASE("FunctionNames.areReadOnceAndWithinTheirBudgets")
{
    auto const make = [] {
        auto program = Program { { nops(4), nops(4) } };
        program.sourceWithTable(0);
        for ([[maybe_unused]] auto const index: std::views::iota(0, 2000))
            static_cast<void>(program.declared("filler"));
        program.code("wanted", program.whole(0));
        program.end();
        return program;
    };
    {
        auto program = make();
        auto const symbols = program.open();
        auto const read = [&] {
            return symbols->counters()[dwarf::SectionId::Info];
        };
        // No question but one for a name reads the names.
        CHECK(symbols->files().empty());
        CHECK(read() < 1000);
        CHECK(placesOf(*symbols, program.map(), "wanted") == Places { { 0, 1 } });
        auto const before = read();
        CHECK(before > 2000);
        CHECK(placesOf(*symbols, program.map(), "wanted") == Places { { 0, 1 } });
        CHECK(placesOf(*symbols, program.map(), "other").empty());
        CHECK(read() - before < 1000);
    }
    for (auto const& options:
         { SymbolOptions { .nameBudget = 3000 }, SymbolOptions { .memoryBudget = 20'000 } })
    {
        auto program = make();
        auto const symbols = program.open(options);
        auto const found = symbols->placesOfFunction("wanted");
        REQUIRE_FALSE(found.has_value());
        CHECK(found.error().code == SymbolErrorCode::NoSuchFunction);
        CHECK(found.error().detail.contains(
            dwarf::ErrorTable[std::to_underlying(dwarf::ErrorCode::LimitReached)].message));
        CHECK(symbols->keptBytes() <= options.memoryBudget);
    }
}

TEST_CASE("LogicalStack.hasAFrameForEachInlinedCall")
{
    auto nested = Nested {};
    auto& symbols = *nested.symbols;
    auto const& program = nested.program;
    // The guest stands in inner, called by plain, with a host function between; function 2 is unknown.
    auto const frames =
        framesOf(symbols, { program.place(0, 12), std::nullopt, program.place(1, 2), program.place(2, 2) });
    auto texts = Texts {};
    for (auto const& frame: frames)
        texts.push_back(shown(frame));
    REQUIRE(texts
            == Texts { "0 inner /work/b.hpp:30:0",
                       "0 middle /work/b.hpp:21:7",
                       "0 outer /work/a.cpp:12:7",
                       "1  ?",
                       "2 plain ?",
                       "3  ?" });
    CHECK(frames[0].inlineDepth == 2);
    CHECK(frames[1].inlineDepth == 1);
    CHECK(frames[2].inlineDepth == 0);
    CHECK(program.bytes(0, frames[0].ranges) == Bytes { { 10, 16 } });
    CHECK(program.bytes(0, frames[1].ranges) == Bytes { { 8, 18 } });
    CHECK(program.bytes(0, frames[2].ranges) == Bytes { { 0, 32 } });
    CHECK(frames[3].ranges.empty());

    auto const names = [&](std::size_t index) {
        auto result = Texts {};
        for (auto const& scope: symbols.scopes(frames.at(index)))
            result.push_back(scope.name);
        return result;
    };
    CHECK(names(0) == Texts { "Arguments", "Locals", "Statics" });
    CHECK(names(4) == names(0));
    CHECK(names(3).empty());
    CHECK(names(5).empty());

    // A token finds the entries again.
    CHECK(frames[0].token
          == FrameToken { .first = (uint64_t { nested.outerEntry } << 32U) | nested.innerEntry,
                          .second = program.at(0, 12) });
    CHECK(frames[2].token
          == FrameToken { .first = (uint64_t { nested.outerEntry } << 32U) | nested.outerEntry,
                          .second = program.at(0, 12) });
}

TEST_CASE("LogicalStack.hasNoPositionForCodeOfNoLine")
{
    auto nested = Nested {};
    CHECK(stackOf(*nested.symbols, { nested.program.place(0, 15) })
          == Texts { "0 inner ?", "0 middle /work/b.hpp:21:7", "0 outer /work/a.cpp:12:7" });
    // Around the copies the function stands alone.
    CHECK(stackOf(*nested.symbols, { nested.program.place(0, 18) }) == Texts { "0 outer /work/a.cpp:12:0" });
}

TEST_CASE("LogicalStack.hasTheLineOfTheUnitThatBreakpointsUse")
{
    // Two units have the same function, whose lines they disagree about.
    auto program = Program { { nops(10), nops(10) } };
    auto const lines = [&](uint32_t line) {
        return LineProgram {}.row(program.at(0, 0), 1, line, PrologueEnd).end(program.at(0, 12));
    };
    for (auto const& [file, line, name]:
         { std::tuple { "a.cpp", 5U, "first" }, std::tuple { "b.cpp", 6U, "second" } })
    {
        program.source({ file }, lines(line));
        program.code(name, program.whole(0));
        program.end();
    }
    auto const symbols = program.open();
    CHECK(stackOf(*symbols, { program.place(0, 3) }) == Texts { "0 first /work/a.cpp:5:0" });
    CHECK(symbols->positionOf(program.place(0, 3)) == SourcePosition { .path = "/work/a.cpp", .line = 5 });
}

TEST_CASE("LogicalStack.ofADeepRecursionTakesNoMoreThanItMay")
{
    auto nested = Nested {};
    auto const symbols = nested.program.open({ .memoryBudget = 200'000 });
    auto const places = std::vector<std::optional<debug::CodeLocation>>(20'000, nested.program.place(0, 12));
    auto const frames = framesOf(*symbols, places);
    CHECK(frames.front().function == "inner");
    // Every physical frame is there, those beyond the bound without source.
    CHECK(frames.back().physicalFrame == 19'999);
    CHECK(frames.back().function.empty());
    CHECK(frames.size() < 21'000);
}

TEST_CASE("Prologue.isTheCodeBeforeItsEnd")
{
    auto nested = Nested {};
    auto const& program = nested.program;
    auto const at = [&](uint32_t function, uint32_t byte) {
        return nested.symbols->prologueAt(program.place(function, byte));
    };
    REQUIRE(at(0, 1).has_value());
    CHECK(program.bytes(0, { *at(0, 1) }) == Bytes { { 0, 5 } });
    CHECK(at(0, 4) == at(0, 1));
    CHECK_FALSE(at(0, 5).has_value());
    CHECK_FALSE(at(0, 12).has_value());
    CHECK_FALSE(at(1, 1).has_value());
    CHECK_FALSE(nested.symbols->prologueAt({ .function = 9, .offset = 50 }).has_value());

    // Without a mark it ends at the second row.
    auto unmarked = Program { { nops(10) } };
    unmarked.source({ "a.cpp" },
                    LineProgram {}
                        .row(unmarked.at(0, 0), 1, 3, Statement)
                        .row(unmarked.at(0, 4), 1, 4, Statement)
                        .row(unmarked.at(0, 6), 1, 5, Statement)
                        .end(unmarked.at(0, 12)));
    auto const symbols = unmarked.open();
    auto const range = symbols->prologueAt(unmarked.place(0, 1));
    REQUIRE(range.has_value());
    CHECK(unmarked.bytes(0, { *range }) == Bytes { { 0, 4 } });
    CHECK_FALSE(symbols->prologueAt(unmarked.place(0, 4)).has_value());
}

TEST_CASE("Steps.goOnInAllRunsOfTheLine")
{
    auto nested = Nested {};
    auto& symbols = *nested.symbols;
    // Bytes 14 to 20 are of no line or begin no statement: no step ends there.
    auto const line = Bytes { { 5, 8 }, { 14, 24 } };
    CHECK(stepFrom(symbols, nested.program, 6, ResumeKind::StepIn) == std::pair { ResumeKind::StepIn, line });
    CHECK(stepFrom(symbols, nested.program, 21, ResumeKind::StepIn).second == line);
    // Over goes on in the calls inlined in the frame, too.
    CHECK(stepFrom(symbols, nested.program, 6, ResumeKind::StepOver)
          == std::pair { ResumeKind::StepOver, Bytes { { 5, 24 } } });
    CHECK(stepFrom(symbols, nested.program, 25, ResumeKind::StepOver).second
          == Bytes { { 8, 20 }, { 24, 32 } });
}

TEST_CASE("Steps.areSeenFromTheInlinedCallTheGuestStandsIn")
{
    auto nested = Nested {};
    auto& symbols = *nested.symbols;
    CHECK(stepFrom(symbols, nested.program, 8, ResumeKind::StepIn).second == Bytes { { 8, 10 }, { 14, 20 } });
    CHECK(stepFrom(symbols, nested.program, 8, ResumeKind::StepOver).second == Bytes { { 8, 20 } });
    CHECK(stepFrom(symbols, nested.program, 11, ResumeKind::StepOver).second == Bytes { { 10, 20 } });
    // Out of a call: its code, up to the caller's next statement. Out of the function: the debugger's.
    CHECK(stepFrom(symbols, nested.program, 11, ResumeKind::StepOut)
          == std::pair { ResumeKind::StepOver, Bytes { { 10, 20 } } });
    CHECK(stepFrom(symbols, nested.program, 9, ResumeKind::StepOut)
          == std::pair { ResumeKind::StepOver, Bytes { { 8, 20 } } });
    CHECK(stepFrom(symbols, nested.program, 6, ResumeKind::StepOut)
          == std::pair { ResumeKind::StepOut, Bytes {} });
}

TEST_CASE("Steps.mayBeSeenFromAFrameFurtherOut")
{
    auto nested = Nested {};
    auto& symbols = *nested.symbols;
    // Over, for middle: its line 21, where it calls inner. For outer: line 12, with all of middle.
    CHECK(stepFrom(symbols, nested.program, 11, ResumeKind::StepOver, 1).second == Bytes { { 10, 20 } });
    CHECK(stepFrom(symbols, nested.program, 11, ResumeKind::StepOver, 2).second == Bytes { { 8, 20 } });
    CHECK(stepFrom(symbols, nested.program, 11, ResumeKind::StepOut, 1)
          == std::pair { ResumeKind::StepOver, Bytes { { 8, 20 } } });
    CHECK(stepFrom(symbols, nested.program, 11, ResumeKind::StepOut, 2)
          == std::pair { ResumeKind::StepOut, Bytes {} });
    // A frame that does not stand there counts as the innermost.
    auto const where = nested.program.place(0, 11);
    CHECK(nested.program.bytes(0, symbols.stepPlan(LogicalFrame {}, where, ResumeKind::StepOver).within)
          == Bytes { { 10, 20 } });
}

TEST_CASE("Steps.fromCodeOfNoLineEndAtTheNextStatement")
{
    auto nested = Nested {};
    CHECK(stepFrom(*nested.symbols, nested.program, 15, ResumeKind::StepIn).second == Bytes { { 14, 20 } });
}

TEST_CASE("Steps.withoutSourceAreOfOneInstruction")
{
    auto nested = Nested {};
    auto const where = nested.program.place(1, 2);
    for (auto const kind: { ResumeKind::StepIn, ResumeKind::StepOver, ResumeKind::StepOut })
    {
        auto const plan = nested.symbols->stepPlan(LogicalFrame {}, where, kind);
        CHECK(plan.kind == kind);
        CHECK(plan.within.empty());
    }
    CHECK(nested.symbols->stepPlan({}, nested.program.place(0, 6), ResumeKind::Continue).within.empty());
    CHECK(nested.symbols->stepPlan({}, { .function = 9, .offset = 1 }, ResumeKind::StepOver).within.empty());
}

TEST_CASE("Steps.takeAFileWithTwoNumbersForOne")
{
    auto program = Program { { nops(10) } };
    program.source({ "a.cpp", "a.cpp", "b.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 3, PrologueEnd)
                       .row(program.at(0, 4), 2, 3, Statement)
                       .row(program.at(0, 6), 3, 3, Statement)
                       .end(program.at(0, 12)));
    program.code("f", program.whole(0));
    program.end();
    auto const symbols = program.open();
    CHECK(stepFrom(*symbols, program, 1, ResumeKind::StepOver).second == Bytes { { 0, 6 } });
}

TEST_CASE("Steps.doNotEndInTheMiddleOfARowTheyCameTo")
{
    // A call is inlined in the middle of a row, and has no row of its own.
    auto program = Program { { nops(18) } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 3, PrologueEnd)
                       .row(program.at(0, 12), 1, 4, Statement)
                       .end(program.at(0, 20)));
    auto const inner = program.declared("inner");
    program.code("f", program.whole(0));
    program.inlined(inner, { 0, 4, 8 }, { .file = 1, .line = 3 });
    program.end();
    program.end();
    auto const symbols = program.open();
    CHECK(stepFrom(*symbols, program, 2, ResumeKind::StepIn).second == Bytes { { 0, 12 } });
    CHECK(stepFrom(*symbols, program, 5, ResumeKind::StepOut).second == Bytes { { 4, 12 } });
    // Nor where a branch led there: line 4 has a loop back into line 3.
    CHECK(stepFrom(*symbols, program, 13, ResumeKind::StepIn).second == Bytes { { 4, 20 } });
}

TEST_CASE("FunctionNames.sayWhereTheirPlacesStop")
{
    auto program = Program { { nops(4), nops(4), nops(4) } };
    program.source({ "a.cpp", "b.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 3, PrologueEnd)
                       .end(program.at(0, 6))
                       .row(program.at(1, 0), 1, 8, PrologueEnd)
                       .end(program.at(1, 6))
                       .row(program.at(2, 0), 2, 8, PrologueEnd)
                       .end(program.at(2, 6)));
    for (auto const& [name, function]:
         { std::pair { "one", 0U }, { "same", 0U }, { "same", 1U }, { "other", 1U }, { "other", 2U } })
    {
        program.code(name, program.whole(function));
        program.end();
    }
    auto const symbols = program.open();
    auto const at = [&](std::string_view name) {
        return symbols->placesOfFunction(name).value().position;
    };
    CHECK(at("one") == SourcePosition { .path = "/work/a.cpp", .line = 3 });
    CHECK(at("same") == SourcePosition { .path = "/work/a.cpp" });
    CHECK(at("other") == SourcePosition {});
}

TEST_CASE("FunctionNames.sayWhatWasLostBesideWhatWasFound")
{
    auto program = Program { { nops(4), nops(4) } };
    program.sourceWithTable(0);
    program.code("wanted", program.whole(0));
    program.end();
    // An abbreviation there is none of.
    program.builder().entry(99);
    program.sourceWithTable(0);
    program.code("wanted", program.whole(1));
    program.end();
    auto const symbols = program.open();
    auto const found = symbols->placesOfFunction("wanted");
    REQUIRE(found.has_value());
    CHECK(found->places == std::vector { program.place(0, 1), program.place(1, 1) });
    CHECK(found->detail.contains(
        dwarf::ErrorTable[std::to_underlying(dwarf::ErrorCode::BadAbbreviation)].message));
    CHECK(symbols->placesOfFunction("none").error().detail == found->detail);
}

TEST_CASE("FunctionNames.mayStandInAnotherUnit")
{
    auto program = Program { { nops(4) } };
    program.sourceWithTable(0);
    program.scope(Program::Class, "Shared");
    auto const method = program.declared("method");
    program.end();
    program.sourceWithTable(0);
    program.code(method, program.whole(0));
    program.end();
    auto const symbols = program.open();
    CHECK(placesOf(*symbols, program.map(), "Shared::method") == Places { { 0, 1 } });
    CHECK(placesOf(*symbols, program.map(), "Other::method").empty());
}

TEST_CASE("FunctionNames.ofACopyWithoutAStatementLeadToItsFirstInstruction")
{
    auto program = Program { { nops(10) } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 3, PrologueEnd)
                       .row(program.at(0, 4), 1, 4, NoStatement)
                       .end(program.at(0, 12)));
    auto const copied = program.declared("copied");
    program.code("f", program.whole(0));
    program.inlined(copied, { 0, 4, 8 }, { .file = 1, .line = 3 });
    program.end();
    program.end();
    auto const symbols = program.open();
    CHECK(placesOf(*symbols, program.map(), "copied") == Places { { 0, 4 } });
}

TEST_CASE("Functions.areFoundBesideUnitsThatCannotBeRead")
{
    auto program = Program { { nops(10), nops(10) } };
    // A version that is not supported, a unit whose root is none, and one without a line table.
    program.builder().unit({ .version = 3 });
    program.builder().unit({ .version = 4 });
    program.builder().entry(99);
    program.builder().unit({ .version = 4 });
    program.builder().entry(3);
    // The same functions as in the next one, whose lines count.
    program.sourceWithTable(0xffff);
    program.code("without", program.whole(0));
    program.end();
    program.source({ "a.cpp" },
                   LineProgram {}.row(program.at(0, 0), 1, 3, PrologueEnd).end(program.at(0, 12)));
    program.code("with", program.whole(0));
    program.end();
    auto const symbols = program.open();
    CHECK(stackOf(*symbols, { program.place(0, 2), program.place(1, 2) })
          == Texts { "0 with /work/a.cpp:3:0", "1  ?" });
}

TEST_CASE("Functions.beyondTheReadBudgetHaveLessSource")
{
    auto nested = Nested {};
    auto const places = std::vector<std::optional<debug::CodeLocation>> { nested.program.place(0, 12) };
    // Whatever is left out, nothing is said that is wrong, and the next question may read as much again.
    auto const whole = stackOf(*nested.symbols, places);
    auto sizes = std::vector<std::size_t> {};
    for (auto const budget: std::views::iota(uint64_t { 0 }, uint64_t { 60 }))
    {
        auto const symbols = nested.program.open({ .readBudget = budget * 50 });
        auto const frames = framesOf(*symbols, places);
        sizes.push_back(frames.size());
        CHECK((frames.size() == 1 || frames.size() == whole.size()));
        CHECK((frames.back().function.empty() || frames.back().function == "outer"));
        if (auto const found = symbols->placesOfFunction("inner"); found.has_value() && found->detail.empty())
            CHECK(found->places == std::vector { nested.program.place(0, 10) });
    }
    CHECK(sizes.front() == 1);
    CHECK(sizes.back() == whole.size());
}

TEST_CASE("Functions.withCallsThatCannotBeReadStandAlone")
{
    for (auto const damage: { 0, 1, 2 })
    {
        INFO(damage);
        auto program = Program { { nops(10) } };
        program.sourceWithTable(0);
        // Ranges of version 4, whose section is missing; and a call without a line.
        program.builder().abbreviation(30,
                                       dwarf::Tag::InlinedSubroutine,
                                       dwarf::HasChildren::No,
                                       { { .name = dwarf::At::Ranges, .form = dwarf::Form::SecOffset } });
        auto const copied = program.declared("copied");
        program.code("f", program.whole(0));
        program.inlined(copied, { 0, 4, 8 }, { .file = 1, .line = 3 });
        program.end();
        if (damage == 0)
            program.builder().entry(30, dwarf::testing::Bytes {}.u32(0));
        if (damage == 1)
            program.builder().entry(99);
        auto options = SymbolOptions {};
        if (damage == 2)
            options.limits.addressRanges = 1;
        if (damage == 2)
        {
            program.inlined(copied, { 0, 8, 9 }, { .file = 1, .line = 3 });
            program.end();
        }
        program.end();
        auto const symbols = program.open(options);
        CHECK(stackOf(*symbols, { program.place(0, 5) }) == Texts { "0 f ?" });
    }
}

TEST_CASE("LogicalStack.hasNoPositionForACallThatNamesNone")
{
    auto program = Program { { nops(10) } };
    program.source({ "a.cpp" },
                   LineProgram {}.row(program.at(0, 0), 1, 3, PrologueEnd).end(program.at(0, 12)));
    auto const copied = program.declared("copied");
    program.builder().abbreviation(30,
                                   dwarf::Tag::InlinedSubroutine,
                                   dwarf::HasChildren::No,
                                   { { .name = dwarf::At::AbstractOrigin, .form = dwarf::Form::RefAddr },
                                     { .name = dwarf::At::LowPc, .form = dwarf::Form::Addr },
                                     { .name = dwarf::At::HighPc, .form = dwarf::Form::Data4 },
                                     { .name = dwarf::At::CallLine, .form = dwarf::Form::Data8 } });
    program.code("f", program.whole(0));
    program.builder().entry(
        30, dwarf::testing::Bytes {}.u32(copied).u32(program.at(0, 4)).u32(4).u64(uint64_t { 1 } << 32U));
    program.end();
    auto const symbols = program.open();
    CHECK(stackOf(*symbols, { program.place(0, 5) }) == Texts { "0 copied /work/a.cpp:3:0", "0 f ?" });
}

TEST_CASE("Steps.tellAFileWhosePathIsNotKnownByItsNumber")
{
    auto program = Program { { nops(10) } };
    auto const lines = LineProgram {}
                           .row(program.at(0, 0), 1, 3, PrologueEnd)
                           .row(program.at(0, 4), 2, 3, Statement)
                           .row(program.at(0, 6), 1, 3, Statement)
                           .end(program.at(0, 12));
    // The files are in a directory that there is none of.
    program.sourceWithTable(
        lineTable(program.builder(), std::array<std::string_view, 2> { "a.cpp", "b.cpp" }, lines, 9));
    program.code("f", program.whole(0));
    program.end();
    auto const symbols = program.open();
    CHECK(stackOf(*symbols, { program.place(0, 1) }) == Texts { "0 f ?" });
    CHECK(stepFrom(*symbols, program, 1, ResumeKind::StepOver).second == Bytes { { 0, 4 }, { 6, 12 } });
}

TEST_CASE("Functions.ofAUnitThatNamesNoCodeHaveNamesButNoLines")
{
    auto program = Program { { nops(10) } };
    program.unit({ "a.cpp" }, LineProgram {}.row(program.at(0, 0), 1, 3, PrologueEnd).end(program.at(0, 12)));
    program.code("f", program.whole(0));
    program.end();
    auto const symbols = program.open();
    CHECK(stackOf(*symbols, { program.place(0, 2) }) == Texts { "0 f ?" });
}
