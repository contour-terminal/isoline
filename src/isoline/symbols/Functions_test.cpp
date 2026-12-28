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

#include <isoline/binary/NameSection.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/CodeFunctions.hpp>
#include <isoline/symbols/detail/Names.hpp>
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
    for (auto const& place: locationsOf(*found))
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
    CHECK(locationsOf(*outer) == std::vector { nested.program.place(0, 5) });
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

TEST_CASE("Steps.goOnInAllRunsOfTheLineUpToTheStartOfACall")
{
    auto nested = Nested {};
    auto& symbols = *nested.symbols;
    // Bytes 14 to 20 are of no line or begin no statement: no step ends there. The call of middle in line 12
    // begins at byte 8 and ends a step; that inner begins at byte 10 is of no concern to outer.
    auto const line = Bytes { { 5, 8 }, { 9, 24 } };
    CHECK(stepFrom(symbols, nested.program, 6, ResumeKind::StepOver)
          == std::pair { ResumeKind::StepOver, line });
    CHECK(stepFrom(symbols, nested.program, 25, ResumeKind::StepOver).second
          == Bytes { { 9, 20 }, { 24, 32 } });
}

TEST_CASE("Steps.intoEndAtEveryStatementOfCallsTheyAreNotIn")
{
    // A compiler may describe several calls by one copy: here line 30 at byte 10, a statement of inner, in
    // middle, is met without coming by a start that outer calls.
    auto nested = Nested {};
    auto const line = Bytes { { 5, 8 }, { 9, 10 }, { 14, 24 } };
    CHECK(stepFrom(*nested.symbols, nested.program, 6, ResumeKind::StepIn)
          == std::pair { ResumeKind::StepIn, line });
    CHECK(stepFrom(*nested.symbols, nested.program, 21, ResumeKind::StepIn).second == line);
}

TEST_CASE("Steps.areSeenFromTheInlinedCallTheGuestStandsIn")
{
    auto nested = Nested {};
    auto& symbols = *nested.symbols;
    CHECK(stepFrom(symbols, nested.program, 8, ResumeKind::StepIn).second == Bytes { { 8, 10 }, { 11, 20 } });
    CHECK(stepFrom(symbols, nested.program, 8, ResumeKind::StepOver).second
          == Bytes { { 8, 10 }, { 11, 20 } });
    CHECK(stepFrom(symbols, nested.program, 11, ResumeKind::StepOver).second == Bytes { { 10, 20 } });
    // Out of a call: its code but for its start, up to the caller's next statement. Out of the function: the
    // debugger's.
    CHECK(stepFrom(symbols, nested.program, 11, ResumeKind::StepOut)
          == std::pair { ResumeKind::StepOver, Bytes { { 11, 20 } } });
    CHECK(stepFrom(symbols, nested.program, 9, ResumeKind::StepOut)
          == std::pair { ResumeKind::StepOver, Bytes { { 9, 20 } } });
    CHECK(stepFrom(symbols, nested.program, 6, ResumeKind::StepOut)
          == std::pair { ResumeKind::StepOut, Bytes {} });
}

TEST_CASE("Steps.mayBeSeenFromAFrameFurtherOut")
{
    auto nested = Nested {};
    auto& symbols = *nested.symbols;
    // Over, for middle: its line 21, where it calls inner. For outer: line 12, with all of middle.
    CHECK(stepFrom(symbols, nested.program, 11, ResumeKind::StepOver, 1).second == Bytes { { 9, 20 } });
    CHECK(stepFrom(symbols, nested.program, 11, ResumeKind::StepOver, 2).second == Bytes { { 8, 20 } });
    CHECK(stepFrom(symbols, nested.program, 11, ResumeKind::StepOut, 1)
          == std::pair { ResumeKind::StepOver, Bytes { { 9, 20 } } });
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
    CHECK(stepFrom(*nested.symbols, nested.program, 15, ResumeKind::StepIn).second == Bytes { { 11, 20 } });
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
    // The start of the call ends a step in, though no statement begins there; a step over passes it, as the
    // call is on its line.
    CHECK(stepFrom(*symbols, program, 2, ResumeKind::StepIn).second == Bytes { { 0, 4 }, { 5, 12 } });
    CHECK(stepFrom(*symbols, program, 2, ResumeKind::StepOver).second == Bytes { { 0, 12 } });
    CHECK(stepFrom(*symbols, program, 5, ResumeKind::StepOut).second == Bytes { { 5, 12 } });
    // Nor where a branch led there: line 4 has a loop back into line 3.
    CHECK(stepFrom(*symbols, program, 13, ResumeKind::StepIn).second == Bytes { { 5, 20 } });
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
    CHECK(locationsOf(*found) == std::vector { program.place(0, 1), program.place(1, 1) });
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
            CHECK(locationsOf(*found) == std::vector { nested.program.place(0, 10) });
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

TEST_CASE("Functions.ofAUnitThatNamesNoCodeHaveTheLinesThatBreakpointsHave")
{
    auto program = Program { { nops(10) } };
    program.unit({ "a.cpp" }, LineProgram {}.row(program.at(0, 0), 1, 3, PrologueEnd).end(program.at(0, 12)));
    program.code("f", program.whole(0));
    program.end();
    auto const symbols = program.open();
    CHECK(program.places(*symbols, "a.cpp", 3) == Places { { 0, 1 } });
    CHECK(stackOf(*symbols, { program.place(0, 2) }) == Texts { "0 f /work/a.cpp:3:0" });
    CHECK(symbols->positionOf(program.place(0, 2)) == SourcePosition { .path = "/work/a.cpp", .line = 3 });
}

TEST_CASE("Functions.takeACallInABlockForTheFunctionsOwn")
{
    // The block stands beside the first copy, one level above the second.
    auto program = Program { { nops(18) } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 3, PrologueEnd)
                       .row(program.at(0, 4), 1, 20, Statement)
                       .row(program.at(0, 8), 1, 4, Statement)
                       .row(program.at(0, 10), 1, 30, Statement)
                       .row(program.at(0, 14), 1, 5, Statement)
                       .end(program.at(0, 20)));
    auto const first = program.declared("first");
    auto const second = program.declared("second");
    program.code("f", program.whole(0));
    program.inlined(first, { 0, 4, 8 }, { .file = 1, .line = 3 });
    program.end();
    program.scope(Program::Block);
    program.inlined(second, { 0, 10, 14 }, { .file = 1, .line = 4 });
    program.end();
    program.end();
    program.end();
    auto const symbols = program.open();
    CHECK(stackOf(*symbols, { program.place(0, 12) })
          == Texts { "0 second /work/a.cpp:30:0", "0 f /work/a.cpp:4:7" });
    CHECK(stepFrom(*symbols, program, 9, ResumeKind::StepOver).second == Bytes { { 5, 14 } });
}

TEST_CASE("FunctionNames.areNotInWhatEndedBeforeThem")
{
    // A type beside the function, in a block: the function is in the namespace alone.
    auto program = Program { { nops(4) } };
    program.sourceWithTable(0);
    program.scope(Program::Namespace, "n");
    program.scope(Program::Class, "Before");
    program.end();
    program.scope(Program::Block);
    program.code("f", program.whole(0));
    program.end();
    program.end();
    program.end();
    auto const symbols = program.open();
    CHECK(stackOf(*symbols, { program.place(0, 2) }) == Texts { "0 n::f ?" });
    CHECK(placesOf(*symbols, program.map(), "n::f") == Places { { 0, 1 } });
    CHECK(placesOf(*symbols, program.map(), "Before::f").empty());
}

TEST_CASE("FunctionNames.mayHaveTheirInlineNamespaces")
{
    auto program = Program { { nops(4) } };
    program.sourceWithTable(0);
    program.scope(Program::Namespace, "geo");
    program.scope(Program::InlineNamespace, "v2");
    program.code("area", program.whole(0));
    program.end();
    program.end();
    program.end();
    auto const symbols = program.open();
    for (auto const* const name: { "area", "geo::area", "geo::v2::area", "v2::area", "::geo::area" })
    {
        INFO(name);
        CHECK(placesOf(*symbols, program.map(), name) == Places { { 0, 1 } });
    }
    CHECK(placesOf(*symbols, program.map(), "geo::v3::area").empty());
}

TEST_CASE("FunctionNames.mayHaveParametersWhichAreNotLookedAt")
{
    auto program = Program { { nops(4), nops(4) } };
    program.sourceWithTable(0);
    program.scope(Program::Class, "P");
    for (auto const function: { 0U, 1U })
    {
        program.code("len", program.whole(function));
        program.end();
    }
    program.end();
    auto const symbols = program.open();
    for (auto const* const name: { "len()", "P::len(int) const", "P::len(std::vector<int> const&)" })
    {
        INFO(name);
        auto const found = symbols->placesOfFunction(name);
        REQUIRE(found.has_value());
        CHECK(found->places.size() == 2);
        CHECK(found->detail.contains("parameters"));
    }
    CHECK(symbols->placesOfFunction("len").value().detail.empty());
}

TEST_CASE("FunctionNames.comeFromTheModuleWhereTheDebugInformationHasNone")
{
    auto names = isoline::binary::NameSection {};
    names.module = "module";
    names.direct[std::to_underlying(isoline::binary::NameKind::Function)] = { { .index = 0, .name = "zero" },
                                                                              { .index = 2, .name = "two" } };
    auto const bodies = std::vector { nops(4), nops(4), nops(4) };
    auto program = Program { bodies };
    program.sourceWithTable(0);
    program.code("told", program.whole(0));
    program.end();
    auto const map = codeMapOf(moduleOf(bodies, { { "name", isoline::binary::encodeNameSection(names) } }));
    auto const symbols = DwarfSymbols::createFrom(map, program.sections());
    REQUIRE(symbols.has_value());
    CHECK(stackOf(**symbols, { program.place(0, 2), program.place(1, 2), program.place(2, 2) })
          == Texts { "0 told ?", "1  ?", "2 two ?" });

    auto const damaged = codeMapOf(moduleOf(bodies, { { "name", { std::byte { 1 }, std::byte { 9 } } } }));
    // One name, of function 0, that is longer than what follows.
    auto const cut = codeMapOf(moduleOf(bodies,
                                        { { "name",
                                            { std::byte { 1 },
                                              std::byte { 4 },
                                              std::byte { 1 },
                                              std::byte { 0 },
                                              std::byte { 9 },
                                              std::byte { 'f' } } } }));
    auto const without = DwarfSymbols::createFrom(damaged, program.sections());
    REQUIRE(without.has_value());
    CHECK(stackOf(**without, { program.place(2, 2) }) == Texts { "0  ?" });
    auto const withCut = DwarfSymbols::createFrom(cut, program.sections());
    REQUIRE(withCut.has_value());
    CHECK(stackOf(**withCut, { program.place(2, 2) }) == Texts { "0  ?" });
}

TEST_CASE("FunctionNames.ofTheModuleAreShownAsText")
{
    // Anybody can write a name section: bytes that are no text become escapes, and a name without end is
    // none.
    auto functions = dwarf::testing::Bytes {};
    functions.uleb(3).uleb(0).uleb(4).raw({ 'a', 0xFF, 'b', '\n' });
    for (auto const& [function, size]: { std::pair { 1U, 0x4001U }, std::pair { 2U, 0x4000U } })
    {
        functions.uleb(function).uleb(size);
        for ([[maybe_unused]] auto const each: std::views::iota(0U, size))
            functions.raw({ 'x' });
    }
    auto section = dwarf::testing::Bytes {};
    section.u8(1).uleb(functions.view().size()).append(functions);
    auto const names = std::vector<std::byte> { section.view().begin(), section.view().end() };
    auto const bodies = std::vector { nops(4), nops(4), nops(4) };
    auto program = Program { bodies };
    program.sourceWithTable(0);
    program.end();
    auto const map = codeMapOf(moduleOf(bodies, { { "name", names } }));
    auto const symbols = DwarfSymbols::createFrom(map, program.sections());
    REQUIRE(symbols.has_value());
    CHECK(stackOf(**symbols, { program.place(0, 2), program.place(1, 2), program.place(2, 2) })
          == Texts { "0 a\\xffb\\x0a ?", "1  ?", std::format("2 {} ?", std::string(0x4000, 'x')) });
}

TEST_CASE("FunctionNames.ofACopyLeadToItsFirstStatement")
{
    auto program = Program { { nops(14) } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 3, PrologueEnd)
                       .row(program.at(0, 4), 1, 20, NoStatement)
                       .row(program.at(0, 6), 1, 21, Statement)
                       .end(program.at(0, 16)));
    auto const copied = program.declared("copied");
    program.code("f", program.whole(0));
    program.inlined(copied, { 0, 4, 10 }, { .file = 1, .line = 3 });
    program.end();
    program.end();
    auto const symbols = program.open();
    auto const found = symbols->placesOfFunction("copied");
    REQUIRE(found.has_value());
    CHECK(locationsOf(*found) == std::vector { program.place(0, 6) });
    CHECK(found->position.line == 21);
}

TEST_CASE("FunctionNames.whosePlaceIsInACallHaveTheLineOfTheCall")
{
    // The function begins with a call inlined in it.
    auto program = Program { { nops(10) } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 20, PrologueEnd)
                       .row(program.at(0, 6), 1, 4, Statement)
                       .end(program.at(0, 12)));
    auto const copied = program.declared("copied");
    program.code("f", program.whole(0));
    program.inlined(copied, { 0, 0, 6 }, { .file = 1, .line = 3 });
    program.end();
    program.end();
    auto const symbols = program.open();
    CHECK(symbols->placesOfFunction("f").value().position.line == 3);
    CHECK(symbols->placesOfFunction("copied").value().position.line == 20);
}

TEST_CASE("FunctionNames.sayThatTheReadBudgetCutTheirPlaces")
{
    auto program = Program { std::vector<std::vector<uint8_t>>(40, nops(4)) };
    for (auto const function: std::views::iota(0U, 40U))
    {
        program.sourceWithTable(0);
        program.scope(Program::Namespace, "n");
        for ([[maybe_unused]] auto const index: std::views::iota(0, 20))
            static_cast<void>(program.declared("filler"));
        program.code("wanted", program.whole(function));
        program.end();
        program.end();
    }
    auto const whole = program.open()->placesOfFunction("n::wanted");
    REQUIRE(whole.has_value());
    CHECK(whole->places.size() == 40);
    CHECK(whole->detail.empty());

    auto const symbols = program.open({ .readBudget = 10'000 });
    auto const cut = symbols->placesOfFunction("n::wanted");
    REQUIRE(cut.has_value());
    CHECK(cut->places.size() < 40);
    CHECK(
        cut->detail.contains(dwarf::ErrorTable[std::to_underlying(dwarf::ErrorCode::LimitReached)].message));
}

TEST_CASE("Functions.areNotThoseWhoseEntriesHaveOtherCode")
{
    auto program = Program { { nops(10), nops(10) } };
    program.sourceWithTable(0);
    // One that reaches into the next function, and one that begins behind the first instruction.
    program.code("longer", { 0, 0, 14 });
    program.end();
    program.code("later", { 1, 2, 12 });
    program.end();
    auto const symbols = program.open();
    CHECK(stackOf(*symbols, { program.place(0, 5), program.place(1, 5) }) == Texts { "0  ?", "1  ?" });
}

TEST_CASE("LogicalStack.namesWithinTheReadBudget")
{
    // The names of the copies are in units that take a walk each, more of them than are kept.
    constexpr auto Units = 40U;
    auto program = Program { { nops(Units + 8) } };
    auto origins = std::vector<uint32_t> {};
    for ([[maybe_unused]] auto const unit: std::views::iota(0U, Units))
    {
        program.sourceWithTable(0xffff);
        program.scope(Program::Namespace, "n");
        origins.push_back(program.declared("copied"));
        for ([[maybe_unused]] auto const index: std::views::iota(0, 200))
            static_cast<void>(program.declared("filler"));
        program.end();
    }
    program.source({ "a.cpp" },
                   LineProgram {}.row(program.at(0, 0), 1, 3, PrologueEnd).end(program.at(0, Units + 10)));
    program.code("f", program.whole(0));
    for (auto const unit: std::views::iota(0U, Units))
    {
        program.inlined(origins[unit], { 0, 2 + unit, 3 + unit }, { .file = 1, .line = 3 });
        program.end();
    }
    program.end();
    auto places = std::vector<std::optional<debug::CodeLocation>> {};
    for (auto const unit: std::views::iota(0U, Units))
        places.emplace_back(program.place(0, 2 + unit));

    constexpr auto Budget = uint64_t { 20'000 };
    auto const symbols = program.open({ .readBudget = Budget });
    auto const before = symbols->counters()[dwarf::SectionId::Info];
    auto const frames = framesOf(*symbols, places);
    // One name may still take a walk over its unit.
    CHECK(symbols->counters()[dwarf::SectionId::Info] - before < 2 * Budget);
    REQUIRE(frames.size() == 2 * places.size());
    CHECK(frames.front().function == "n::copied");
    CHECK(frames[frames.size() - 2].function == "copied");
}

TEST_CASE("LogicalStack.tellsWhereACallIsAboutToBegin")
{
    auto nested = Nested {};
    auto const entriesAt = [&](std::vector<std::optional<debug::CodeLocation>> places) {
        auto result = std::vector<FrameEntry> {};
        for (auto const& frame: framesOf(*nested.symbols, std::move(places)))
            result.push_back(frame.entry);
        return result;
    };
    constexpr auto Inside = FrameEntry::Inside;
    constexpr auto AtEntry = FrameEntry::AtEntry;
    auto const& program = nested.program;
    CHECK(entriesAt({ program.place(0, 8) }) == std::vector { AtEntry, Inside });
    CHECK(entriesAt({ program.place(0, 9) }) == std::vector { Inside, Inside });
    CHECK(entriesAt({ program.place(0, 10) }) == std::vector { AtEntry, Inside, Inside });
    CHECK(entriesAt({ program.place(0, 6) }) == std::vector { Inside });
    // A frame that made a call has begun, whatever the call is.
    CHECK(entriesAt({ program.place(0, 6), program.place(0, 8) }) == std::vector { Inside, Inside, Inside });
}

TEST_CASE("LogicalStack.takesTheFirstStopOfACopyForItsStart")
{
    constexpr auto AtEntry = FrameEntry::AtEntry;
    auto program = Program { { nops(14), nops(14) } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 20, PrologueEnd)
                       .end(program.at(0, 16))
                       .row(program.at(1, 0), 1, 9, Statement)
                       .row(program.at(1, 4), 1, 20, PrologueEnd)
                       .end(program.at(1, 16)));
    auto const copied = program.declared("copied");
    // With a function's locals, which are no instruction, and with its prologue.
    for (auto const function: { 0U, 1U })
    {
        program.code("f", program.whole(function));
        program.inlined(copied, { function, 0, 8 }, { .file = 1, .line = 3 });
        program.end();
        program.end();
    }
    auto const symbols = program.open();
    auto const entryAt = [&](uint32_t function, uint32_t byte) {
        return framesOf(*symbols, { program.place(function, byte) }).front().entry;
    };
    CHECK(entryAt(0, 1) == AtEntry);
    CHECK(entryAt(0, 2) == FrameEntry::Inside);
    CHECK(entryAt(1, 4) == AtEntry);
    CHECK(entryAt(1, 1) == FrameEntry::Inside);
}

TEST_CASE("LogicalStack.believesWhereACopySaysItBegins")
{
    for (auto const form: { dwarf::Form::Addr, dwarf::Form::Data1 })
        for (auto const start: { 6U, 13U })
        {
            INFO(std::format("form {}, byte {}", std::to_underlying(form), start));
            auto program = Program { { nops(14) } };
            program.builder().abbreviation(
                40,
                dwarf::Tag::InlinedSubroutine,
                dwarf::HasChildren::No,
                { { .name = dwarf::At::AbstractOrigin, .form = dwarf::Form::RefAddr },
                  { .name = dwarf::At::LowPc, .form = dwarf::Form::Addr },
                  { .name = dwarf::At::HighPc, .form = dwarf::Form::Data4 },
                  { .name = dwarf::At::CallLine, .form = dwarf::Form::Data1 },
                  { .name = dwarf::At::EntryPc, .form = form } });
            program.source({ "a.cpp" },
                           LineProgram {}.row(program.at(0, 0), 1, 3, PrologueEnd).end(program.at(0, 16)));
            auto const copied = program.declared("copied");
            program.code("f", program.whole(0));
            auto values = dwarf::testing::Bytes {}.u32(copied).u32(program.at(0, 4)).u32(6).u8(3);
            if (form == dwarf::Form::Addr)
                values.u32(program.at(0, start));
            else
                values.u8(start - 4);
            program.builder().entry(40, values);
            program.end();
            auto const symbols = program.open();
            auto const entryAt = [&](uint32_t byte) {
                return framesOf(*symbols, { program.place(0, byte) }).front().entry;
            };
            // One outside of the copy is not believed.
            CHECK(entryAt(6) == (start == 6 ? FrameEntry::AtEntry : FrameEntry::Inside));
            CHECK(entryAt(4) == (start == 6 ? FrameEntry::Inside : FrameEntry::AtEntry));
        }
}

TEST_CASE("Steps.fromAnOuterFrameGoOnInTheLineOfTheCall")
{
    // The call in line 3 stands between two parts of that line; line 20 is the copy's.
    auto program = Program { { nops(18) } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 3, PrologueEnd)
                       .row(program.at(0, 4), 1, 20, Statement)
                       .row(program.at(0, 8), 1, 3, Statement)
                       .row(program.at(0, 12), 1, 4, Statement)
                       .end(program.at(0, 20)));
    auto const copied = program.declared("copied");
    program.code("f", program.whole(0));
    program.inlined(copied, { 0, 4, 8 }, { .file = 1, .line = 3 });
    program.end();
    program.end();
    auto const symbols = program.open();
    CHECK(stepFrom(*symbols, program, 4, ResumeKind::StepOver, 1).second == Bytes { { 0, 12 } });
    CHECK(stepFrom(*symbols, program, 4, ResumeKind::StepOver, 0).second == Bytes { { 4, 8 } });
}

TEST_CASE("Steps.areDoneWhereALineBegins")
{
    /// call 0; nop; nop; call 1; nop; nop; nop; nop.
    auto const body = std::vector<uint8_t> { 0x10, 0, 1, 1, 0x10, 1, 1, 1, 1, 1 };
    auto program = Program { { nops(2), nops(2), body } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 30, PrologueEnd)
                       .end(program.at(0, 4))
                       .row(program.at(2, 0), 1, 2, Statement)
                       .row(program.at(2, 1), 1, 3, PrologueEnd)
                       .row(program.at(2, 7), 1, 9, NoStatement)
                       .row(program.at(2, 8), 1, 4, Statement)
                       .end(program.at(2, 12)));
    program.code("callee", program.whole(0));
    program.end();
    program.code("f", program.whole(2));
    program.end();
    auto const symbols = program.open();
    auto const finish = [&](uint32_t function, uint32_t byte, ResumeKind kind) {
        return symbols->finishStep(program.place(function, byte), kind, SteppedFrame::Stands);
    };
    for (auto const kind: { ResumeKind::StepIn, ResumeKind::StepOver, ResumeKind::StepOut })
    {
        INFO(std::to_underlying(kind));
        // Behind the first call, of a function with source: in the middle of its line.
        CHECK_FALSE(finish(2, 3, kind).has_value());
        // No call stands before these.
        CHECK_FALSE(finish(2, 4, kind).has_value());
        CHECK_FALSE(finish(2, 8, kind).has_value());
        // Behind the second one, code of another line that begins no statement.
        auto const behind = finish(2, 7, kind);
        REQUIRE(behind.has_value());
        CHECK(behind->kind == (kind == ResumeKind::StepIn ? kind : ResumeKind::StepOver));
        CHECK(program.bytes(2, behind->within) == Bytes { { 7, 8 } });
    }
    // In a prologue it goes to the end of that; in a function without source a step in goes on.
    CHECK_FALSE(finish(0, 1, ResumeKind::StepIn).has_value());
    auto const without = finish(1, 1, ResumeKind::StepIn);
    REQUIRE(without.has_value());
    CHECK(without->kind == ResumeKind::StepIn);
    CHECK(program.bytes(1, without->within) == Bytes { { 0, 4 } });
    CHECK_FALSE(finish(1, 1, ResumeKind::StepOver).has_value());
    // What is no step has no end.
    CHECK_FALSE(finish(2, 7, ResumeKind::Continue).has_value());
    CHECK_FALSE(symbols->finishStep({ .function = 9, .offset = 1 }, ResumeKind::StepIn, SteppedFrame::Stands)
                    .has_value());
}

TEST_CASE("Steps.intoAFunctionWithoutSourceGoOnInTheLine")
{
    // call 0; nop; nop, all of line 3: function 0 has no source.
    auto program = Program { { nops(2), { 0x10, 0, 1, 1, 1, 1 } } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(1, 0), 1, 3, PrologueEnd)
                       .row(program.at(1, 5), 1, 4, Statement)
                       .end(program.at(1, 8)));
    program.code("f", program.whole(1));
    program.end();
    auto const symbols = program.open();
    auto const plan = symbols->finishStep(program.place(1, 3), ResumeKind::StepIn, SteppedFrame::Stands);
    REQUIRE(plan.has_value());
    CHECK(plan->kind == ResumeKind::StepIn);
    CHECK(program.bytes(1, plan->within) == Bytes { { 0, 5 } });
    CHECK_FALSE(
        symbols->finishStep(program.place(1, 3), ResumeKind::StepOver, SteppedFrame::Stands).has_value());
}

TEST_CASE("Steps.intoGoOnBehindAReturnToTheNextStatementOfACall")
{
    // call 0, line 3; code that begins no statement; then a copy with two lines, 20 and 21.
    auto program = Program { { nops(2), { 0x10, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 } } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 30, PrologueEnd)
                       .end(program.at(0, 4))
                       .row(program.at(1, 0), 1, 3, PrologueEnd)
                       .row(program.at(1, 3), 1, 9, NoStatement)
                       .row(program.at(1, 5), 1, 20, Statement)
                       .row(program.at(1, 9), 1, 21, Statement)
                       .row(program.at(1, 13), 1, 4, Statement)
                       .end(program.at(1, 16)));
    auto const copied = program.declared("copied");
    program.code("callee", program.whole(0));
    program.end();
    program.code("f", program.whole(1));
    program.inlined(copied, { 1, 5, 13 }, { .file = 1, .line = 9 });
    program.end();
    program.end();
    auto const symbols = program.open();
    auto const finish = [&](ResumeKind kind) {
        auto const plan = symbols->finishStep(program.place(1, 3), kind, SteppedFrame::Stands).value();
        return std::pair { plan.kind, program.bytes(1, plan.within) };
    };
    // A step in ends at line 21, too; one over passes the copy, all but its start.
    CHECK(finish(ResumeKind::StepIn) == std::pair { ResumeKind::StepIn, Bytes { { 3, 5 }, { 6, 9 } } });
    CHECK(finish(ResumeKind::StepOver) == std::pair { ResumeKind::StepOver, Bytes { { 3, 5 }, { 6, 13 } } });
    CHECK(finish(ResumeKind::StepOut) == finish(ResumeKind::StepOver));
}

TEST_CASE("Steps.areDoneAtTheStartOfACallThoughNoStatementBeginsThere")
{
    // call 0, line 3; then a copy of line 20, called in line 4, that is no statement.
    auto program = Program { { nops(2), { 0x10, 0, 1, 1, 1, 1 } } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(1, 0), 1, 3, PrologueEnd)
                       .row(program.at(1, 3), 1, 20, NoStatement)
                       .row(program.at(1, 5), 1, 5, Statement)
                       .end(program.at(1, 8)));
    auto const copied = program.declared("copied");
    program.code("f", program.whole(1));
    program.inlined(copied, { 1, 3, 5 }, { .file = 1, .line = 4 });
    program.end();
    program.end();
    auto const symbols = program.open();
    CHECK_FALSE(
        symbols->finishStep(program.place(1, 3), ResumeKind::StepOver, SteppedFrame::Stands).has_value());
}

TEST_CASE("Steps.behindACallInAnotherInlinedCopy")
{
    // As an unrolled loop has it: a turn of `mine`, line 20; one of `other`, line 30, which ends in a call;
    // the next turn of `mine`, line 21, in the same copy; then line 4 of the function.
    auto program = Program { { nops(2), { 1, 1, 1, 0x10, 0, 1, 1, 1, 1, 1 } } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(1, 0), 1, 20, PrologueEnd)
                       .row(program.at(1, 3), 1, 30, Statement)
                       .row(program.at(1, 6), 1, 21, Statement)
                       .row(program.at(1, 9), 1, 4, Statement)
                       .end(program.at(1, 12)));
    auto const mine = program.declared("mine");
    auto const other = program.declared("other");
    program.code("f", program.whole(1));
    program.inlined(mine, { { 1, 0, 3 }, { 1, 6, 9 } }, { .file = 1, .line = 3 });
    program.end();
    program.inlined(other, { 1, 3, 6 }, { .file = 1, .line = 3 });
    program.end();
    program.end();
    auto const symbols = program.open();
    auto const behind = program.place(1, 6);
    for (auto const kind: { ResumeKind::StepOver, ResumeKind::StepOut })
    {
        // A step in `mine` went over the call: line 21 is its own next one.
        CHECK_FALSE(symbols->finishStep(behind, kind, SteppedFrame::Stands).has_value());
        // One that came back from the callee is to end in the code that called it.
        auto const plan = symbols->finishStep(behind, kind, SteppedFrame::Ended);
        REQUIRE(plan.has_value());
        CHECK(plan->kind == ResumeKind::StepOver);
        // Over all of `mine` that lies here, and not over line 4.
        auto const within = program.bytes(1, plan->within);
        auto const holds = [&](uint32_t byte) {
            return std::ranges::any_of(
                within, [byte](auto const& range) { return range.first <= byte && byte < range.second; });
        };
        CHECK(holds(6));
        CHECK(holds(8));
        CHECK_FALSE(holds(9));
    }
    for (auto const frame: { SteppedFrame::Stands, SteppedFrame::Ended })
        CHECK_FALSE(symbols->finishStep(behind, ResumeKind::StepIn, frame).has_value());
}

TEST_CASE("Steps.passAPrologue")
{
    auto nested = Nested {};
    for (auto const kind: { ResumeKind::StepIn, ResumeKind::StepOver, ResumeKind::StepOut })
    {
        auto const plan = nested.symbols->finishStep(nested.program.place(0, 1), kind, SteppedFrame::Stands);
        REQUIRE(plan.has_value());
        CHECK(plan->kind == ResumeKind::StepOver);
        CHECK(nested.program.bytes(0, plan->within) == Bytes { { 0, 5 } });
    }
}

TEST_CASE("Steps.behindACallThroughATableAreDoneInItsLine")
{
    // i32.const 0; call_indirect 0 0; nop; nop: nobody can tell which function was called.
    auto const body = std::vector<uint8_t> { 0x41, 0, 0x11, 0, 0, 1, 1 };
    auto const map = codeMapOf(isoline::binary::testing::ModuleBuilder {}
                                   .type(isoline::binary::FuncType {})
                                   .table(isoline::binary::TableType {})
                                   .function(0, {}, body)
                                   .build());
    auto program = Program { { nops(7) } };
    program.source({ "a.cpp" },
                   LineProgram {}.row(program.at(0, 0), 1, 3, PrologueEnd).end(program.at(0, 9)));
    program.code("f", program.whole(0));
    program.end();
    auto const symbols = DwarfSymbols::createFrom(map, program.sections());
    REQUIRE(symbols.has_value());
    auto const behind = debug::CodeLocation { .function = 0, .offset = map.bodyOf(0).value().begin + 6 };
    CHECK_FALSE((*symbols)->finishStep(behind, ResumeKind::StepIn, SteppedFrame::Stands).has_value());
}

TEST_CASE("Steps.leaveOutCopiesWhoseCodeIsNotThere")
{
    auto program = Program { { nops(10), nops(10) } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 3, PrologueEnd)
                       .row(program.at(0, 6), 1, 4, Statement)
                       .end(program.at(0, 12)));
    auto const copied = program.declared("copied");
    program.code("f", program.whole(0));
    // One was dropped, one has the code of another function, and one that of both sides of the call in it.
    program.builder().entry(24,
                            dwarf::testing::Bytes {}.u32(copied).u32(0xffff'ffff).u32(4).u8(1).u32(3).u8(7));
    program.end();
    program.inlined(copied, { 1, 2, 6 }, { .file = 1, .line = 3 });
    program.end();
    program.end();
    auto const symbols = program.open();
    CHECK(stackOf(*symbols, { program.place(0, 3) }) == Texts { "0 f /work/a.cpp:3:0" });
    CHECK(stepFrom(*symbols, program, 1, ResumeKind::StepIn).second == Bytes { { 0, 6 } });
}

TEST_CASE("Steps.readTheHeaderOfALineTableOnce")
{
    // Every byte is of line 3 of a file of its own.
    constexpr auto Files = uint32_t { 300 };
    auto program = Program { { nops(Files) } };
    auto names = std::vector<std::string> {};
    auto lines = LineProgram {};
    for (auto const file: std::views::iota(1U, Files + 1))
    {
        names.push_back(std::format("file{}.cpp", file));
        lines.row(program.at(0, file), file, 3, file == 1 ? PrologueEnd : Statement);
    }
    lines.end(program.at(0, Files + 2));
    auto const views = std::vector<std::string_view> { names.begin(), names.end() };
    program.sourceWithTable(lineTable(program.builder(), views, lines));
    program.code("f", program.whole(0));
    program.end();

    auto const symbols = program.open();
    // The first question reads the tables and the rows.
    CHECK(stackOf(*symbols, { program.place(0, 1) }) == Texts { "0 f /work/file1.cpp:3:0" });
    auto const read = [&] {
        return symbols->counters()[dwarf::SectionId::Line];
    };
    auto const before = read();
    CHECK(stepFrom(*symbols, program, 1, ResumeKind::StepOver).second == Bytes { { 0, 2 } });
    // Once for the stack, and once for the step; the program of the table is not read.
    CHECK(read() - before <= 2 * uint64_t { program.builder().section(dwarf::SectionId::Line).size() });
}

TEST_CASE("Steps.showACallWithoutALineAsBegun")
{
    // A compiler that makes one copy of two calls gives it no line. So the caller stands on none at its
    // start.
    auto program = Program { { nops(18) } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 3, PrologueEnd)
                       .row(program.at(0, 4), 1, 0, Statement)
                       .row(program.at(0, 6), 1, 20, Statement)
                       .row(program.at(0, 10), 1, 4, Statement)
                       .end(program.at(0, 20)));
    auto const copied = program.declared("copied");
    program.code("f", program.whole(0));
    program.inlined(copied, { 0, 4, 10 }, { .file = 1, .line = 0 });
    program.end();
    program.end();
    auto const symbols = program.open();
    auto const frames = framesOf(*symbols, { program.place(0, 4) });
    REQUIRE(frames.size() == 2);
    CHECK(frames.front().entry == FrameEntry::Inside);
    // Nothing begins at its start: a step over passes it, and one in goes on to its first line.
    CHECK(stepFrom(*symbols, program, 1, ResumeKind::StepOver).second == Bytes { { 0, 10 } });
    CHECK(stepFrom(*symbols, program, 1, ResumeKind::StepIn).second == Bytes { { 0, 6 } });
}

TEST_CASE("Steps.intoACallThatBeginsWithoutALineGoOnToOne")
{
    // The copy begins with code of no line: a client has nothing to show there, and steps on from its frame.
    auto program = Program { { nops(18) } };
    program.source({ "a.cpp" },
                   LineProgram {}
                       .row(program.at(0, 0), 1, 3, PrologueEnd)
                       .row(program.at(0, 4), 1, 0, Statement)
                       .row(program.at(0, 6), 1, 20, Statement)
                       .row(program.at(0, 10), 1, 4, Statement)
                       .end(program.at(0, 20)));
    auto const copied = program.declared("copied");
    program.code("f", program.whole(0));
    program.inlined(copied, { 0, 4, 10 }, { .file = 1, .line = 3 });
    program.end();
    program.end();
    auto const symbols = program.open();
    auto const frames = framesOf(*symbols, { program.place(0, 4) });
    REQUIRE(frames.size() == 2);
    CHECK(frames.front().entry == FrameEntry::AtEntry);
    CHECK_FALSE(frames.front().position.has_value());
    auto const [kind, within] = stepFrom(*symbols, program, 4, ResumeKind::StepIn);
    CHECK(kind == ResumeKind::StepIn);
    CHECK(within == Bytes { { 5, 6 } });
}

TEST_CASE("FunctionNames.ofAModuleWhoseNameSectionHasNoFunctions")
{
    auto names = isoline::binary::NameSection {};
    names.module = "module";
    auto const bodies = std::vector<std::vector<uint8_t>> { nops(4) };
    auto program = Program { bodies };
    program.sourceWithTable(0);
    program.end();
    auto const map = codeMapOf(moduleOf(bodies, { { "name", isoline::binary::encodeNameSection(names) } }));
    auto const symbols = DwarfSymbols::createFrom(map, program.sections());
    REQUIRE(symbols.has_value());
    CHECK(stackOf(**symbols, { program.place(0, 2) }) == Texts { "0  ?" });
}

TEST_CASE("FunctionNames.ofACopyThatHoldsNoInstruction")
{
    // The copy's code is the byte that counts a function's locals: nobody can stop there.
    auto program = Program { { nops(10) } };
    program.source({ "a.cpp" },
                   LineProgram {}.row(program.at(0, 0), 1, 3, PrologueEnd).end(program.at(0, 12)));
    auto const copied = program.declared("copied");
    program.code("f", program.whole(0));
    program.inlined(copied, { 0, 0, 1 }, { .file = 1, .line = 3 });
    program.end();
    program.end();
    auto const symbols = program.open();
    CHECK(placesOf(*symbols, program.map(), "copied").empty());
    CHECK(placesOf(*symbols, program.map(), "f") == Places { { 0, 1 } });
}

TEST_CASE("Steps.behindACallAreDoneWhereCopiesBeginAndGoOnInTheirMiddle")
{
    // i32.const 0; call_indirect 0 0; then nops. The guest stands behind the call, in `inner` in `middle`.
    auto const body = std::vector<uint8_t> { 0x41, 0, 0x11, 0, 0, 1, 1, 1, 1 };
    auto const map = codeMapOf(isoline::binary::testing::ModuleBuilder {}
                                   .type(isoline::binary::FuncType {})
                                   .table(isoline::binary::TableType {})
                                   .function(0, {}, body)
                                   .build());
    auto const planOf = [&](uint32_t begin) {
        auto program = Program { { nops(9) } };
        program.source({ "a.cpp" },
                       LineProgram {}
                           .row(program.at(0, 0), 1, 3, PrologueEnd)
                           .row(program.at(0, 6), 1, 20, NoStatement)
                           .end(program.at(0, 11)));
        auto const middle = program.declared("middle");
        auto const inner = program.declared("inner");
        program.code("f", program.whole(0));
        program.inlined(middle, { 0, begin, 10 }, { .file = 1, .line = 3 });
        program.inlined(inner, { 0, begin, 9 }, { .file = 1, .line = 20 });
        program.end();
        program.end();
        program.end();
        auto const symbols = DwarfSymbols::createFrom(map, program.sections());
        REQUIRE(symbols.has_value());
        auto const behind = debug::CodeLocation { .function = 0, .offset = map.bodyOf(0).value().begin + 6 };
        return (*symbols)->finishStep(behind, ResumeKind::StepOver, SteppedFrame::Stands);
    };
    CHECK_FALSE(planOf(6).has_value());
    // Where both began before the call, on a line that begins no statement there, the step goes on.
    CHECK(planOf(1).has_value());
}

TEST_CASE("CodeFunctions.haveNoNameWithoutABody")
{
    auto program = Program { { nops(4) } };
    program.source({ "a.cpp" }, LineProgram {}.end(program.at(0, 6)));
    program.end();
    auto const info = dwarf::DebugInfo::of(program.sections()).value();
    auto names = detail::Names {};
    auto functions = detail::CodeFunctions { info, program.map(), names };
    auto const meter = detail::ReadMeter { info.counters(), 1'000'000 };
    CHECK(functions.nameOf(1, detail::Room {}, meter).empty());
    CHECK(functions.find(1, detail::Room {}, meter) == nullptr);
}

TEST_CASE("CodeRanges.thatTouchOrOverlapAreOne")
{
    using Ranges = std::vector<debug::OffsetRange>;
    // In any order; one within another, one that begins where another ends, and one apart.
    CHECK(detail::merged({ { 30, 40 }, { 10, 20 }, { 12, 14 }, { 20, 25 }, { 24, 28 } })
          == Ranges { { 10, 28 }, { 30, 40 } });
    CHECK(detail::merged({}).empty());
}
