// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/VariableSource.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace debug = isoline::debug;
namespace dwarf = isoline::dwarf;
using dwarf::HasChildren;
using dwarf::LineFlags;
using dwarf::SectionId;
using dwarf::Tag;
using dwarf::testing::Bytes;
using dwarf::testing::SectionBuilder;

namespace
{

/// The source of the debug guest @p name (REQUIRE: it opens).
[[nodiscard]] std::unique_ptr<DwarfSymbols> guest(std::string_view name, SymbolOptions options = {})
{
    auto symbols = DwarfSymbols::create(guestMap(name), std::move(options));
    REQUIRE(symbols.has_value());
    return *std::move(symbols);
}

/// The addresses of the places of a line, as DWARF counts them (REQUIRE: the line has code itself).
[[nodiscard]] std::vector<uint64_t> addressesOf(DwarfSymbols& symbols,
                                                debug::CodeMap const& map,
                                                std::string_view path,
                                                uint32_t line)
{
    auto const places = placesOf(symbols, path, line);
    REQUIRE(places.has_value());
    REQUIRE(places->position.line == line);
    auto addresses = std::vector<uint64_t> {};
    for (auto const& place: locationsOf(*places))
    {
        CHECK(map.functionAt(place.offset) == place.function);
        CHECK(map.ordinalOf(place).has_value());
        addresses.push_back(place.offset - map.codeSectionOffset());
    }
    return addresses;
}

constexpr auto Statement = LineFlags::IsStatement;
constexpr auto PrologueEnd = LineFlags::IsStatement | LineFlags::PrologueEnd;

/// The flags of a row that begins no statement.
constexpr auto NoStatement = LineFlags::None;

/// The numbers of the lines from @p first to @p last that have code.
[[nodiscard]] std::vector<uint32_t> linesOf(DwarfSymbols& symbols,
                                            std::string_view path,
                                            uint32_t first = 1,
                                            uint32_t last = 1'000'000)
{
    auto const positions = symbols.linesWithCode(path, first, last);
    REQUIRE(positions.has_value());
    auto lines = std::vector<uint32_t> {};
    for (auto const& position: *positions)
        lines.push_back(position.line);
    return lines;
}

/// How many bytes of a section were decoded.
[[nodiscard]] uint64_t bytesRead(DwarfSymbols const& symbols, SectionId section)
{
    return symbols.counters()[section];
}

/// A body of calls of function 0, of two bytes each: the first is at byte 1.
[[nodiscard]] std::vector<uint8_t> calls(std::size_t count)
{
    auto body = std::vector<uint8_t>(2 * count);
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
        body[2 * index] = 0x10;
    return body;
}

} // namespace

// The debug guests.

TEST_CASE("DwarfSymbols.listsTheFiles")
{
    auto const prefixes = std::vector<PathPrefix> { { .debugInformation = "/guest", .client = R"(C:\src)" } };
    CHECK(
        guest("linked-o0-v5")->files()
        == std::vector<std::string> { "/guest/linked-other.cpp", "/guest/linked.cpp", "/guest/linked.hpp" });
    CHECK(guest("linked-o0-v5", { .prefixes = prefixes })->files()
          == std::vector<std::string> {
              R"(C:\src\linked-other.cpp)", R"(C:\src\linked.cpp)", R"(C:\src\linked.hpp)" });
}

TEST_CASE("DwarfSymbols.givesAPlaceToEachInstanceOfATemplate")
{
    auto const map = guestMap("shapes-o0-v4");
    for (auto const name: { "shapes-o0-v4", "shapes-o0-v5" })
    {
        INFO(name);
        auto const symbols = guest(name);
        auto const line = lineWith("shapes.cpp", "// stop: template");
        CAPTURE(line);
        auto const places = placesOf(*symbols, "/guest/shapes.cpp", line);
        REQUIRE(places.has_value());
        CHECK(places->position.line == line);
        REQUIRE(places->places.size() == 2);
        CHECK(places->places[0].location.function != places->places[1].location.function);
    }
}

TEST_CASE("DwarfSymbols.givesAPlaceToEachInlinedCopy")
{
    auto const map = guestMap("inlined-o2-v5");
    auto const symbols = guest("inlined-o2-v5");
    auto const at = [&](std::string_view text) {
        return addressesOf(*symbols, map, "/guest/inlined.cpp", lineWith("inlined.cpp", text));
    };
    // The addresses are those of the record. In outer(), the line has three runs in one copy, which do
    // different work; twoCalls() has two copies, whose runs take turns.
    CHECK(at("// stop: innermost") == std::vector<uint64_t> { 58, 146, 361, 384 });
    CHECK(at("// stop: scaled") == std::vector<uint64_t> { 312, 336 });
    // The two copies in templates().
    CHECK(at("T const result = value") == std::vector<uint64_t> { 298, 348 });
    // The optimiser wrote the loop's condition twice, before the loop and at its end, where every turn ends.
    CHECK(at("for (int index = 0;") == std::vector<uint64_t> { 120, 178 });
    // A function that was dropped has no place.
    CHECK(placesOf(*symbols, "/guest/inlined.cpp", lineWith("inlined.cpp", "int const never"))
              .value()
              .position.line
          > lineWith("inlined.cpp", "return never * source;"));
}

TEST_CASE("DwarfSymbols.givesCodeOfTwoUnitsOnce")
{
    auto const map = guestMap("linked-o0-v5");
    auto const symbols = guest("linked-o0-v5");
    CHECK(addressesOf(*symbols, map, "/guest/linked.hpp", lineWith("linked.hpp", "// stop: shared-template"))
          == std::vector<uint64_t> { 246 });
    CHECK(addressesOf(*symbols, map, "linked.hpp", lineWith("linked.hpp", "// stop: shared-inline"))
          == std::vector<uint64_t> { 303 });
    // The same name in two sources is two functions.
    CHECK(addressesOf(*symbols, map, "linked.cpp", lineWith("linked.cpp", "// stop: same-name"))
          == std::vector<uint64_t> { 349 });
    CHECK(addressesOf(
              *symbols, map, "linked-other.cpp", lineWith("linked-other.cpp", "// stop: same-name-other"))
          == std::vector<uint64_t> { 483 });
}

TEST_CASE("DwarfSymbols.givesTheNextLineWithCode")
{
    auto const symbols = guest("linked-o0-v5");
    // A comment above code.
    auto const comment = lineWith("linked.cpp", "// shows: here = 9");
    auto const places = placesOf(*symbols, "linked.cpp", comment);
    REQUIRE(places.has_value());
    CHECK(places->position.line == comment + 1);
    CHECK(*places == placesOf(*symbols, "linked.cpp", comment + 1));
    // The first lines of the file, and the line before the first.
    CHECK(placesOf(*symbols, "linked.cpp", 1).value().position.line
          == 1 + lineWith("linked.cpp", "int sameName(int value)"));
    CHECK(placesOf(*symbols, "linked.cpp", 0) == placesOf(*symbols, "linked.cpp", 1));
    // A function that the linker dropped, and what is behind it.
    CHECK(placesOf(*symbols, "linked-other.cpp", lineWith("linked-other.cpp", "int dropped"))
              .value()
              .position.line
          == 1 + lineWith("linked-other.cpp", "int otherSource"));
    // Behind the last line with code, and behind the end.
    auto const last = lineWith("linked.cpp", "// stop: run");
    CHECK(placesOf(*symbols, "linked.cpp", last).has_value());
    for (auto const line: { last + 1, 100'000U, 0xffff'ffffU })
        CHECK(placesOf(*symbols, "linked.cpp", line)
              == std::unexpected { SymbolError { .code = SymbolErrorCode::NoCode } });
    CHECK(placesOf(*symbols, "missing.cpp", 1)
          == std::unexpected { SymbolError { .code = SymbolErrorCode::NoSuchFile } });
}

TEST_CASE("DwarfSymbols.goesBehindThePrologue")
{
    auto const map = guestMap("linked-o0-v5");
    auto const symbols = guest("linked-o0-v5");
    // Clang takes the line of the brace for the head. Both it and the first statement are at the row flagged
    // prologue_end.
    CHECK(addressesOf(*symbols, map, "linked.cpp", 1 + lineWith("linked.cpp", "int run()"))
          == std::vector<uint64_t> { 77 });
    CHECK(addressesOf(*symbols, map, "linked.cpp", lineWith("linked.cpp", "int const here"))
          == std::vector<uint64_t> { 77 });
}

// Made-up modules.

TEST_CASE("DwarfSymbols.keepsAStatementOfTheSameLineAtOneAddress")
{
    auto made = MadeUp { { nops(20) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 1, PrologueEnd);
    program.row(made.at(0, 5), 1, 5, Statement).row(made.at(0, 5), 1, 5, NoStatement);
    program.row(made.at(0, 7), 1, 6, Statement).row(made.at(0, 7), 1, 7, NoStatement);
    program.row(made.at(0, 9), 1, 8, Statement).row(made.at(0, 9), 2, 8, NoStatement).end(made.at(0, 22));
    made.unit({ "a.c", "b.h" }, program);
    auto const symbols = made.open();
    CHECK(linesOf(*symbols, "a.c") == std::vector<uint32_t> { 1, 5 });
    CHECK(linesOf(*symbols, "b.h").empty());
}

TEST_CASE("DwarfSymbols.findsThePrologueWithoutItsMark")
{
    auto made = MadeUp { { nops(20), nops(20), nops(20), nops(20) } };
    auto program = LineProgram {};
    // Up to the second row.
    program.row(made.at(0, 0), 1, 10, Statement).row(made.at(0, 5), 1, 11, Statement).end(made.at(0, 22));
    // A function of one line, with the mark and without it.
    program.row(made.at(1, 0), 1, 20, Statement).row(made.at(1, 7), 1, 20, PrologueEnd).end(made.at(1, 22));
    program.row(made.at(2, 0), 1, 30, Statement).row(made.at(2, 6), 1, 30, NoStatement).end(made.at(2, 22));
    // One row: there is no telling, but the count of locals is no instruction.
    program.row(made.at(3, 0), 1, 40, Statement).end(made.at(3, 22));
    made.unit({ "a.c" }, program);
    auto const symbols = made.open();
    CHECK(made.places(*symbols, "a.c", 10) == Places { { 0, 5 } });
    CHECK(made.places(*symbols, "a.c", 11) == Places { { 0, 5 } });
    CHECK(made.places(*symbols, "a.c", 20) == Places { { 1, 7 } });
    CHECK(made.places(*symbols, "a.c", 30) == Places { { 2, 6 } });
    CHECK(made.places(*symbols, "a.c", 40) == Places { { 3, 1 } });
    CHECK(linesOf(*symbols, "a.c") == std::vector<uint32_t> { 10, 11, 20, 30, 40 });
}

TEST_CASE("DwarfSymbols.dropsRowsThatDescribeNoFunction")
{
    auto made = MadeUp { { nops(30), nops(30) } };
    auto program = LineProgram {};
    // Dropped code marked by 0, whose rows would reach into the functions.
    program.row(0, 1, 1, Statement).row(made.at(0, 4), 1, 1, Statement).end(made.at(0, 32));
    // Beyond the body, before its end, and through two of them: another compilation of the function.
    program.row(made.at(0, 0), 1, 2, Statement).row(made.at(0, 4), 1, 2, Statement).end(made.at(0, 33));
    program.row(made.at(0, 0), 1, 3, Statement).row(made.at(0, 4), 1, 3, Statement).end(made.at(0, 31));
    program.row(made.at(0, 0), 1, 4, Statement).row(made.at(1, 4), 1, 4, Statement).end(made.at(1, 32));
    // Out of the body and back to its end.
    program.row(made.at(0, 1), 1, 4, PrologueEnd).row(made.at(0, 32), 1, 4, Statement).end(made.at(0, 32));
    // Backwards, though it ends well.
    program.row(made.at(0, 9), 1, 5, Statement).row(made.at(0, 4), 1, 5, Statement).end(made.at(0, 32));
    // Behind all code.
    program.row(5000, 1, 6, Statement).end(5010);
    program.row(0xffff'fff0, 1, 6, Statement).end(0xffff'fff8);
    // Dead.
    program.row(0xffff'ffff, 1, 7, Statement).end(0xffff'ffff);
    // A good one, whose first row is not at the body's start.
    program.row(made.at(1, 1), 1, 8, Statement).row(made.at(1, 4), 1, 9, Statement).end(made.at(1, 32));
    made.unit({ "a.c" }, program);
    auto const symbols = made.open();
    CHECK(linesOf(*symbols, "a.c") == std::vector<uint32_t> { 8, 9 });
    CHECK(placesOf(*symbols, "a.c", 1).value().position.line == 8);
}

TEST_CASE("DwarfSymbols.leavesOutRowsWithoutCode")
{
    auto made = MadeUp { { nops(20) } };
    auto program = LineProgram {};
    program.row(made.at(0, 0), 1, 1, Statement).row(made.at(0, 3), 1, 1, NoStatement);
    // The mark of a row without code of its own holds for the one that has it.
    program.row(made.at(0, 5), 1, 2, PrologueEnd).row(made.at(0, 5), 1, 3, Statement);
    // Line 0 is no line, and a row that begins no statement is no place.
    program.row(made.at(0, 8), 1, 0, Statement).row(made.at(0, 9), 1, 4, NoStatement);
    program.row(made.at(0, 11), 1, 5, Statement).end(made.at(0, 22));
    made.unit({ "a.c" }, program);
    auto const symbols = made.open();
    CHECK(linesOf(*symbols, "a.c") == std::vector<uint32_t> { 1, 3, 5 });
    CHECK(made.places(*symbols, "a.c", 1) == Places { { 0, 5 } });
    CHECK(placesOf(*symbols, "a.c", 4).value().position.line == 5);
    CHECK(placesOf(*symbols, "a.c", 0).value().position.line == 1);
    CHECK(linesOf(*symbols, "a.c", 0) == std::vector<uint32_t> { 1, 3, 5 });
}

TEST_CASE("DwarfSymbols.leavesOutDeadCode")
{
    // nop, return, and dead code from byte 3 on; block, br 0, dead nops, end, and live code from byte 8 on.
    auto made = MadeUp { { { 0x01, 0x0F, 0x01, 0x01, 0x01, 0x01 },
                           { 0x01, 0x02, 0x40, 0x0C, 0x00, 0x01, 0x01, 0x0B, 0x01, 0x01 },
                           { 0x01, 0x02, 0x40, 0x0C, 0x00, 0x01, 0x01, 0x0B, 0x01, 0x01 },
                           { 0x01, 0x02, 0x40, 0x0C, 0x00, 0x01, 0x01, 0x0B, 0x01, 0x01 } } };
    auto program = LineProgram {};
    program.row(made.at(0, 0), 1, 1, Statement).row(made.at(0, 1), 1, 2, PrologueEnd);
    program.row(made.at(0, 3), 1, 3, Statement).row(made.at(0, 5), 1, 4, Statement).end(made.at(0, 8));
    program.row(made.at(1, 0), 1, 10, Statement).row(made.at(1, 1), 1, 11, PrologueEnd);
    // The code of line 12 is dead, that of line 13 begins dead and goes on alive.
    program.row(made.at(1, 6), 1, 12, Statement).row(made.at(1, 7), 1, 13, Statement);
    program.row(made.at(1, 8), 1, 0, NoStatement).row(made.at(1, 9), 1, 13, NoStatement);
    program.row(made.at(1, 10), 1, 14, Statement).end(made.at(1, 12));
    // Dead code of a line right before live code of another.
    program.row(made.at(3, 0), 1, 30, Statement).row(made.at(3, 1), 1, 31, PrologueEnd);
    program.row(made.at(3, 6), 1, 32, Statement).row(made.at(3, 9), 1, 33, Statement).end(made.at(3, 12));
    // Dead code of a line, with live code of the same line of another file behind it.
    program.row(made.at(2, 0), 1, 20, Statement).row(made.at(2, 1), 1, 21, PrologueEnd);
    program.row(made.at(2, 6), 1, 22, Statement).row(made.at(2, 8), 2, 22, Statement).end(made.at(2, 12));
    made.unit({ "a.c", "b.h" }, program);
    auto const symbols = made.open();
    CHECK(linesOf(*symbols, "a.c") == std::vector<uint32_t> { 1, 2, 10, 11, 13, 14, 20, 21, 30, 31, 33 });
    CHECK(made.places(*symbols, "b.h", 22) == Places { { 2, 9 } });
    CHECK(placesOf(*symbols, "a.c", 3).value().position.line == 10);
    CHECK(placesOf(*symbols, "a.c", 12).value().position.line == 13);
    CHECK(made.places(*symbols, "a.c", 13) == Places { { 1, 9 } });
}

TEST_CASE("DwarfSymbols.tellsInlinedCopiesApart")
{
    auto made = MadeUp { { nops(60) } };
    auto program = LineProgram {};
    program.row(made.at(0, 0), 1, 1, Statement).row(made.at(0, 2), 1, 2, PrologueEnd);
    // Line 5: the function's own code twice, a copy twice, and right behind it another copy with one inlined
    // in it.
    for (auto const& [byte, line]: std::initializer_list<std::pair<uint32_t, uint32_t>> { { 5, 5 },
                                                                                          { 7, 6 },
                                                                                          { 10, 5 },
                                                                                          { 12, 7 },
                                                                                          { 15, 5 },
                                                                                          { 20, 5 },
                                                                                          { 25, 5 },
                                                                                          { 30, 8 },
                                                                                          { 40, 5 } })
        program.row(made.at(0, byte), 1, line, Statement, 1 + byte); // No copies by the columns.
    program.end(made.at(0, 62));
    made.unit({ "a.c" }, program);
    made.inlined(made.at(0, 10), made.at(0, 20));
    made.inlined(made.at(0, 20), made.at(0, 30), { { made.at(0, 25), made.at(0, 30) } });

    CHECK(made.places(*made.open(), "a.c", 5) == Places { { 0, 5 }, { 0, 10 }, { 0, 20 }, { 0, 25 } });

    // Where the copies are not known, each statement is a place: too many, but none is missing.
    auto const table = made.unit({ "b.c" }, program);
    made.unitWithTable(table);
    auto const poor = made.open();
    CHECK(made.places(*poor, "b.c", 5)
          == Places { { 0, 5 }, { 0, 10 }, { 0, 15 }, { 0, 20 }, { 0, 25 }, { 0, 40 } });
    CHECK(placesOf(*poor, "b.c", 5).value().detail.contains("not told apart"));
    CHECK(placesOf(*poor, "b.c", 7).value().detail.empty());
}

TEST_CASE("DwarfSymbols.givesAPlaceToEachRunThatRepeatsWork")
{
    auto made = MadeUp { { calls(30) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 1, PrologueEnd);
    // Two runs that call at one column; another whose column is its own.
    program.row(made.at(0, 5), 1, 5, Statement, 9);
    program.row(made.at(0, 9), 1, 6, Statement, 9).row(made.at(0, 11), 1, 5, Statement, 9);
    // Code of no line interrupts no run.
    program.row(made.at(0, 13), 1, 0, NoStatement).row(made.at(0, 15), 1, 5, Statement, 9);
    program.row(made.at(0, 17), 1, 6, Statement, 9).row(made.at(0, 19), 1, 5, Statement, 11);
    program.row(made.at(0, 21), 1, 6, Statement, 9).end(made.at(0, 62));
    made.unit({ "a.c" }, program);
    CHECK(made.places(*made.open(), "a.c", 5) == Places { { 0, 5 }, { 0, 11 } });
}

TEST_CASE("DwarfSymbols.takesNeighbouringCopiesForRunsOfTheirOwn")
{
    // Line 5 of the function, and again; right before that, of an inlined call.
    auto made = MadeUp { { calls(30) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 1, PrologueEnd).row(made.at(0, 5), 1, 5, Statement, 7);
    program.row(made.at(0, 7), 1, 6, Statement, 7).row(made.at(0, 11), 1, 5, Statement, 7);
    program.row(made.at(0, 15), 1, 5, Statement, 7).end(made.at(0, 62));
    made.unit({ "a.c" }, program);
    made.inlined(made.at(0, 11), made.at(0, 15));
    CHECK(made.places(*made.open(), "a.c", 5) == Places { { 0, 5 }, { 0, 11 }, { 0, 15 } });
}

TEST_CASE("DwarfSymbols.givesAPlaceToACopyWithoutAStatement")
{
    // As clang writes put(1); put(2); put(3); for a put() of one line: only the first copy begins a
    // statement.
    auto body = nops(60);
    // Of the third copy both runs do some work.
    for (auto const byte: { 15U, 20U })
        body[byte - 1] = 0x10; // A call of function 0, by the zero behind it.
    body[15] = 0;
    body[20] = 0;
    auto made = MadeUp { { body, nops(20) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 1, PrologueEnd).row(made.at(0, 5), 1, 5, Statement, 7);
    program.row(made.at(0, 8), 1, 5, NoStatement, 9).row(made.at(0, 10), 1, 5, NoStatement, 7);
    program.row(made.at(0, 13), 1, 5, NoStatement, 9).row(made.at(0, 15), 1, 5, NoStatement, 7);
    // The third goes on behind another line, and so begins a statement; then the function's own code.
    program.row(made.at(0, 18), 1, 6, Statement).row(made.at(0, 20), 1, 5, Statement, 7);
    program.row(made.at(0, 25), 1, 5, NoStatement, 7).row(made.at(0, 28), 1, 6, Statement);
    program.row(made.at(0, 30), 1, 5, NoStatement, 7).end(made.at(0, 62));
    // A function where the line is in one copy alone, without a statement; so is line 7, but in no copy.
    program.row(made.at(1, 1), 1, 1, PrologueEnd).row(made.at(1, 5), 1, 5, NoStatement, 7);
    program.row(made.at(1, 8), 1, 7, NoStatement).end(made.at(1, 22));
    made.unit({ "a.c" }, program);
    made.inlined(made.at(0, 5), made.at(0, 10));
    made.inlined(made.at(0, 10), made.at(0, 15));
    made.inlined(made.at(0, 15), made.at(0, 25));
    made.inlined(made.at(1, 5), made.at(1, 8));
    auto const symbols = made.open();
    CHECK(made.places(*symbols, "a.c", 5) == Places { { 0, 5 }, { 0, 10 }, { 0, 15 }, { 0, 20 }, { 1, 5 } });
    CHECK(linesOf(*symbols, "a.c") == std::vector<uint32_t> { 1, 5, 6 });
}

TEST_CASE("DwarfSymbols.findsALineThatOnlyCopiesWithoutAStatementHave")
{
    auto made = MadeUp { { nops(20) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 1, PrologueEnd).row(made.at(0, 5), 1, 5, NoStatement);
    program.row(made.at(0, 8), 1, 9, Statement).end(made.at(0, 22));
    made.unit({ "a.c" }, program);
    made.inlined(made.at(0, 5), made.at(0, 8));
    auto const symbols = made.open();
    CHECK(made.places(*symbols, "a.c", 5) == Places { { 0, 5 } });
    CHECK(linesOf(*symbols, "a.c") == std::vector<uint32_t> { 1, 5, 9 });
}

TEST_CASE("DwarfSymbols.readsTheEntriesOfTheFunctionAlone")
{
    // Twenty functions, in each a copy of line 5 without a statement's row; and thousands of other entries.
    constexpr auto Functions = uint32_t { 20 };
    auto made = MadeUp { std::vector<std::vector<uint8_t>>(Functions, nops(20)) };
    auto program = LineProgram {};
    for (auto const function: std::views::iota(0U, Functions))
    {
        program.row(made.at(function, 1), 1, 1, PrologueEnd);
        // Line 5 is in all of them, and line 100 on in one each.
        program.row(made.at(function, 5), 1, 5, Statement, 7).row(made.at(function, 8), 1, 5, NoStatement, 7);
        program.row(made.at(function, 11), 1, 100 + function, Statement, 7);
        program.row(made.at(function, 14), 1, 100 + function, NoStatement, 7);
        program.row(made.at(function, 17), 1, 6, Statement).end(made.at(function, 22));
    }
    made.unit({ "a.c" }, program);
    for (auto const function: std::views::iota(0U, Functions))
    {
        for ([[maybe_unused]] auto const other: std::views::iota(0, 500))
            made.inlined(made.at(function, 18), made.at(function, 19));
        made.functionWith(function,
                          { { made.at(function, 5), made.at(function, 8) },
                            { made.at(function, 8), made.at(function, 11) },
                            { made.at(function, 14), made.at(function, 17) } });
    }
    auto const symbols = made.open();
    CHECK(symbols->files().size() == 1);
    auto const readFor = [&](uint32_t line, Places const& expected) {
        auto const before = bytesRead(*symbols, SectionId::Info);
        CHECK(made.places(*symbols, "a.c", line) == expected);
        return bytesRead(*symbols, SectionId::Info) - before;
    };
    // 10,000 entries of ten bytes each are not looked at.
    CHECK(readFor(107, { { 7, 11 }, { 7, 14 } }) < 500);
    CHECK(readFor(107, { { 7, 11 }, { 7, 14 } }) < 500);
    // For so many functions the unit is read whole, once.
    auto everywhere = Places {};
    for (auto const function: std::views::iota(0U, Functions))
        for (auto const byte: { 5U, 8U })
            everywhere.emplace_back(function, byte);
    auto const whole = readFor(5, everywhere);
    CHECK(whole > 100'000);
    CHECK(whole < 400'000);
    CHECK(readFor(5, everywhere) == 0);

    // What the budget does not reach is told.
    CHECK(placesOf(*made.open({ .readBudget = 7000 }), "a.c", 107).value().detail.empty());
    auto const poor = made.open({ .readBudget = 5000 });
    auto const answer = placesOf(*poor, "a.c", 107);
    REQUIRE(answer.has_value());
    CHECK(answer->places.size() == 1);
    CHECK(answer->detail.contains("not told apart"));
}

TEST_CASE("DwarfSymbols.countsTheDeadCodeItLooksThrough")
{
    // `return` and much dead code, a line of which looks for the next stop, for each unit that has the rows.
    auto body = nops(20'000);
    body[1] = 0x0F;
    auto made = MadeUp { { body, body } };
    auto program = LineProgram {};
    for (auto const function: { 0U, 1U })
    {
        program.row(made.at(function, 1), 1, 1, PrologueEnd);
        program.row(made.at(function, 5), 1, 5, Statement).end(made.at(function, 20'002));
    }
    for ([[maybe_unused]] auto const unit: std::views::iota(0, 100))
        made.unit({ "a.c" }, program);
    // It ends between the two functions of a table.
    auto const poor = made.open({ .readBudget = 1'010'000 });
    CHECK(placesOf(*poor, "a.c", 5).error().code == SymbolErrorCode::TooLarge);
    CHECK(poor->linesWithCode("a.c", 5, 5).error().code == SymbolErrorCode::TooLarge);
    auto const rich = made.open({ .readBudget = 10'000'000 });
    CHECK(placesOf(*rich, "a.c", 5).error().code == SymbolErrorCode::NoCode);
}

TEST_CASE("DwarfSymbols.tellsCopiesApartByWhereTheirRowsAre")
{
    // The function's head has the line too, and its place, behind the prologue, is in an inlined call.
    auto made = MadeUp { { nops(30) } };
    auto program = LineProgram {};
    program.row(made.at(0, 0), 1, 5, Statement).row(made.at(0, 5), 1, 9, PrologueEnd);
    program.row(made.at(0, 10), 1, 5, Statement).row(made.at(0, 12), 1, 6, Statement).end(made.at(0, 32));
    made.unit({ "a.c" }, program);
    made.inlined(made.at(0, 5), made.at(0, 15));
    CHECK(made.places(*made.open(), "a.c", 5) == Places { { 0, 5 }, { 0, 10 } });
}

TEST_CASE("DwarfSymbols.readsNoMoreEntriesThanOneQuestionMay")
{
    // Two units, in each a function that has the line twice, so one place where the entries are read.
    auto made = MadeUp { { nops(30), nops(30) } };
    for (auto const function: { 0U, 1U })
    {
        auto program = LineProgram {};
        program.row(made.at(function, 1), 1, 1, PrologueEnd).row(made.at(function, 5), 1, 5, Statement, 7);
        program.row(made.at(function, 10), 1, 6, Statement).row(made.at(function, 15), 1, 5, Statement, 9);
        made.unit({ "all.h" }, program.end(made.at(function, 32)));
        for ([[maybe_unused]] auto const call: std::views::iota(0, 200))
            made.inlined(made.at(function, 20), made.at(function, 21));
    }
    // With a rising budget no unit is read, then the first, then both. The least is enough for the lines.
    auto counts = std::vector<std::size_t> {};
    for (auto const step: std::views::iota(5U, 200U))
        counts.push_back(
            made.places(*made.open({ .readBudget = uint64_t { step } * 100 }), "all.h", 5).size());
    CHECK(std::ranges::is_sorted(counts, std::ranges::greater {}));
    auto const repeated = std::ranges::unique(counts);
    counts.erase(repeated.begin(), repeated.end());
    CHECK(counts == std::vector<std::size_t> { 4, 3, 2 });
}

TEST_CASE("DwarfSymbols.givesEachStatementWhereTheEntriesAreDamaged")
{
    auto made = MadeUp { { nops(30) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 1, PrologueEnd).row(made.at(0, 5), 1, 5, Statement);
    program.row(made.at(0, 10), 1, 6, Statement).row(made.at(0, 15), 1, 5, Statement).end(made.at(0, 32));

    SECTION("An entry of an unknown abbreviation")
    {
        made.unit({ "a.c" }, program);
        made.builder().entry(77);
    }
    SECTION("Two units with one table")
    {
        made.unitWithTable(made.unit({ "a.c" }, program));
    }
    auto const symbols = made.open();
    CHECK(made.places(*symbols, "a.c", 5) == Places { { 0, 5 }, { 0, 15 } });
    CHECK(symbols->files() == std::vector<std::string> { "/work/a.c" });
}

TEST_CASE("DwarfSymbols.givesAPlaceToEachCopyOfUnrolledCode")
{
    // block; const; br_if 0; line 5 and 6; end; line 5 and 7: what an optimiser makes of a loop and its rest.
    auto made = MadeUp { { { 0x01, 0x02, 0x40, 0x41, 0x00, 0x0D, 0x00, 0x01, 0x01, 0x0B, 0x01, 0x01 } } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 1, PrologueEnd).row(made.at(0, 8), 1, 5, Statement);
    program.row(made.at(0, 9), 1, 6, Statement).row(made.at(0, 11), 1, 5, Statement);
    program.row(made.at(0, 12), 1, 7, Statement).end(made.at(0, 14));
    made.unit({ "a.c" }, program);
    auto const symbols = made.open();
    CHECK(made.places(*symbols, "a.c", 5) == Places { { 0, 8 }, { 0, 11 } });
    CHECK(made.places(*symbols, "a.c", 1) == Places { { 0, 1 } });
}

TEST_CASE("DwarfSymbols.givesMorePlacesWithoutTheCopiesButNoFewer")
{
    auto more = 0;
    for (auto const seed: std::views::iota(0U, 200U))
    {
        CAPTURE(seed);
        auto random = std::mt19937 { seed };
        auto const below = [&random](uint32_t bound) {
            return static_cast<uint32_t>(random() % bound);
        };
        // Six times block; const; br_if 0; two nops; end; two nops.
        auto body = std::vector<uint8_t> {};
        for ([[maybe_unused]] auto const part: std::views::iota(0, 6))
            for (auto const byte: { 0x02, 0x40, 0x41, 0x00, 0x0D, 0x00, 0x01, 0x01, 0x0B, 0x01, 0x01 })
                body.push_back(static_cast<uint8_t>(byte));
        auto const size = static_cast<uint32_t>(body.size()) + 2;
        auto made = MadeUp { { body } };
        auto program = LineProgram {};
        auto isMarked = std::map<uint32_t, bool> {}; // Whether the row at a byte begins a statement.
        program.row(made.at(0, 1), 1, 1, PrologueEnd);
        isMarked[1] = true;
        auto byte = 2 + below(4);
        while (byte < size - 1)
        {
            auto const line = below(4);
            auto const isStatement = below(4) != 0;
            program.row(made.at(0, byte), 1, line, isStatement ? Statement : NoStatement);
            isMarked[byte] = isStatement;
            byte += 1 + below(5);
        }
        program.end(made.at(0, size));
        made.unit({ "good.c" }, program);
        for ([[maybe_unused]] auto const call: std::views::iota(0, 3))
        {
            auto const begin = 1 + below(size - 20);
            auto const middle = begin + 5 + below(5);
            made.inlined(
                made.at(0, begin), made.at(0, middle + 5), { { made.at(0, begin + 1), made.at(0, middle) } });
        }
        made.unitWithTable(made.unit({ "poor.c" }, program));
        auto const symbols = made.open();
        // A line may be known by such rows alone.
        CHECK(std::ranges::includes(linesOf(*symbols, "good.c"), linesOf(*symbols, "poor.c")));
        for (auto const line: linesOf(*symbols, "poor.c"))
        {
            CAPTURE(line);
            auto const good = made.places(*symbols, "good.c", line);
            auto const poor = made.places(*symbols, "poor.c", line);
            // But a copy without a row that begins a statement is not known there. And a `block` that is all
            // of a copy has the place, while it is inside of it if both belong to one statement.
            CHECK(std::ranges::all_of(good, [&](auto const& place) {
                auto const isUnmarked = !std::prev(isMarked.upper_bound(place.second))->second;
                auto const isBlock = body[place.second - 1] == 0x02;
                return std::ranges::binary_search(poor, place) || isUnmarked
                       || (isBlock
                           && std::ranges::binary_search(poor, std::pair { place.first, place.second + 2 }));
            }));
            more += poor.size() > good.size() ? 1 : 0;
        }
    }
    CHECK(more > 50);
}

TEST_CASE("DwarfSymbols.answersForSeveralLinesTogether")
{
    auto made = MadeUp { { nops(30), nops(30) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 10, PrologueEnd).row(made.at(0, 5), 1, 12, Statement).end(made.at(0, 32));
    program.row(made.at(1, 1), 1, 20, PrologueEnd).row(made.at(1, 5), 1, 12, Statement).end(made.at(1, 32));
    made.unit({ "a.c" }, program);
    auto const symbols = made.open();
    auto const lines = std::to_array<uint32_t>({ 13, 0, 21, 12, 11, 13, 0xffff'ffff });
    auto const answers = symbols->placesOf("a.c", lines);
    REQUIRE(answers.size() == lines.size());
    for (auto const& [line, answer]: std::views::zip(lines, answers))
    {
        CAPTURE(line);
        CHECK(answer == placesOf(*made.open(), "a.c", line));
    }
    CHECK(answers[0].value().position == SourcePosition { .path = "/work/a.c", .line = 20 });
    CHECK(answers[1].value().position.line == 10);
    CHECK(answers[2].error().code == SymbolErrorCode::NoCode);
    CHECK(answers[3].value().places.size() == 2);
    CHECK(answers[4] == answers[3]);

    CHECK(symbols->placesOf("a.c", {}).empty());
    auto const missing = symbols->placesOf("b.c", lines);
    REQUIRE(missing.size() == lines.size());
    CHECK(missing.back().error().code == SymbolErrorCode::NoSuchFile);
}

TEST_CASE("DwarfSymbols.decodesTheTablesOfAFileOnceForAllLines")
{
    // More tables than are kept.
    auto made = MadeUp { std::vector<std::vector<uint8_t>>(40, nops(30)) };
    for (auto const function: std::views::iota(0U, 40U))
    {
        auto program = LineProgram {};
        for (auto const byte: std::views::iota(1U, 30U))
            program.row(made.at(function, byte), 1, byte, Statement);
        made.unit({ "all.h" }, program.end(made.at(function, 32)));
    }
    auto const decodedFor = [&made](std::vector<uint32_t> const& lines) {
        auto const symbols = made.open();
        CHECK(symbols->files().size() == 1);
        auto const before = bytesRead(*symbols, SectionId::Line);
        for (auto const& answer: symbols->placesOf("all.h", lines))
            CHECK(answer.value().places.size() == 40);
        return bytesRead(*symbols, SectionId::Line) - before;
    };
    CHECK(decodedFor({ 5 }) == decodedFor({ 5, 6, 7, 8, 9, 20 }));
}

TEST_CASE("DwarfSymbols.saysWhichFileItTook")
{
    auto made = MadeUp { { nops(20) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 7, Statement).end(made.at(0, 22));
    made.unit({ "/guest/app/main.c" }, program);
    // Another file of the same name: the client can see it.
    CHECK(placesOf(*made.open(), "/other/project/main.c", 7).value().position
          == SourcePosition { .path = "/guest/app/main.c", .line = 7 });
}

TEST_CASE("DwarfSymbols.takesALineFromTheUnitThatHasIt")
{
    // Two units describe the function, and only the second knows line 5 of it.
    auto made = MadeUp { { nops(20) } };
    auto first = LineProgram {};
    first.row(made.at(0, 1), 1, 1, PrologueEnd).row(made.at(0, 9), 1, 9, Statement).end(made.at(0, 22));
    auto second = LineProgram {};
    second.row(made.at(0, 1), 1, 1, PrologueEnd).row(made.at(0, 5), 1, 5, Statement);
    second.row(made.at(0, 7), 1, 9, Statement).end(made.at(0, 22));
    made.unit({ "a.h" }, first);
    made.unit({ "a.h" }, second);
    auto const symbols = made.open();
    CHECK(made.places(*symbols, "a.h", 5) == Places { { 0, 5 } });
    CHECK(made.places(*symbols, "a.h", 9) == Places { { 0, 9 } });
}

TEST_CASE("DwarfSymbols.givesThePositionOfALocation")
{
    auto made = MadeUp { { nops(20), nops(20), nops(20) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 1, PrologueEnd).row(made.at(0, 5), 2, 7, NoStatement);
    program.row(made.at(0, 9), 1, 0, Statement).row(made.at(0, 12), 9, 3, Statement).end(made.at(0, 22));
    auto other = LineProgram {};
    other.row(made.at(2, 1), 1, 12, Statement).end(made.at(2, 22)); // Its unit does not name this one.
    other.row(made.at(1, 1), 1, 11, Statement).end(made.at(1, 22));
    // The first unit names more code than it has rows for, and less than the whole function.
    made.unitOfCode({ "wrong.c" }, LineProgram {}, 0, made.at(1, 22));
    made.unitOfCode({ "wrong.c" }, LineProgram {}, made.at(0, 0), made.at(0, 22));
    made.unitOfCode({ "wrong.c" }, LineProgram {}, made.at(0, 0), made.at(0, 9));
    made.unitOfCode({ "a.c", "b.h" }, program, made.at(0, 0), made.at(0, 22));
    made.unitOfCode({ "c.c" }, other, made.at(0, 0), made.at(1, 22));
    auto const symbols = made.open({ .prefixes = { { .debugInformation = "/work", .client = R"(C:\w)" } } });
    auto const at = [&](uint32_t function, uint32_t byte) {
        return symbols->positionOf(
            { .function = function, .offset = made.map().bodyOf(function).value().begin + byte });
    };
    CHECK(at(0, 1) == SourcePosition { .path = R"(C:\w\a.c)", .line = 1 });
    CHECK(at(0, 4) == at(0, 1));
    CHECK(at(0, 5) == SourcePosition { .path = R"(C:\w\b.h)", .line = 7 });
    CHECK(at(1, 21) == SourcePosition { .path = R"(C:\w\c.c)", .line = 11 });
    // Before the first row, code of no line, a file that is not there, behind the body, a function without
    // rows, and none.
    for (auto const& [function, byte]: Places { { 0, 0 }, { 0, 9 }, { 0, 12 }, { 0, 22 }, { 2, 3 } })
    {
        CAPTURE(function, byte);
        CHECK_FALSE(at(function, byte).has_value());
    }
    CHECK_FALSE(symbols->positionOf({ .function = 3, .offset = 0 }).has_value());
    CHECK(symbols->keptBytes() < 100'000);

    // All at once, from the last to the first, it is the same.
    auto all = std::vector<isoline::debug::CodeLocation> { { .function = 3, .offset = 0 } };
    for (auto const function: { 2U, 1U, 0U })
        for (auto const byte: std::views::iota(0U, 23U))
            all.push_back(
                { .function = function, .offset = made.map().bodyOf(function).value().begin + 22 - byte });
    CHECK(symbols->positionsOf(all) == symbols->ISymbolSource::positionsOf(all));
    CHECK(symbols->positionsOf({}).empty());

    // Without the memory or the reading for it there is no answer. The files alone fit here.
    auto const filesAlone = [&made] {
        auto const source = made.open();
        CHECK(source->files().size() == 4);
        return source->keptBytes();
    }();
    auto const narrow = made.open({ .memoryBudget = filesAlone });
    CHECK_FALSE(
        narrow->positionOf({ .function = 0, .offset = made.map().bodyOf(0).value().begin + 1 }).has_value());
    CHECK(narrow->files().size() == 4);
    CHECK_FALSE(made.open({ .memoryBudget = 1500 })
                    ->positionOf({ .function = 0, .offset = made.map().bodyOf(0).value().begin + 1 })
                    .has_value());
    CHECK_FALSE(made.open({ .readBudget = 1 })
                    ->positionOf({ .function = 0, .offset = made.map().bodyOf(0).value().begin + 1 })
                    .has_value());
}

TEST_CASE("DwarfSymbols.takesTheRowsOfAFunctionFromItsOwnUnitAlsoAmongOthers")
{
    auto made = MadeUp { { nops(20), nops(20) } };
    // The first unit has rows of both functions and names the second alone, which is asked for too.
    auto both = LineProgram {};
    both.row(made.at(0, 1), 1, 100, Statement).end(made.at(0, 22));
    both.row(made.at(1, 1), 1, 200, Statement).end(made.at(1, 22));
    auto own = LineProgram {};
    own.row(made.at(0, 1), 1, 1, Statement).end(made.at(0, 22));
    made.unitOfCode({ "other.c" }, both, made.at(1, 0), made.at(1, 22));
    made.unitOfCode({ "own.c" }, own, made.at(0, 0), made.at(0, 22));
    auto const symbols = made.open();
    auto const where = std::vector<isoline::debug::CodeLocation> {
        { .function = 0, .offset = made.map().bodyOf(0).value().begin + 2 },
        { .function = 1, .offset = made.map().bodyOf(1).value().begin + 2 },
    };
    auto const positions = symbols->positionsOf(where);
    CHECK(positions[0] == SourcePosition { .path = "/work/own.c", .line = 1 });
    CHECK(positions[1] == SourcePosition { .path = "/work/other.c", .line = 200 });
    CHECK(positions == symbols->ISymbolSource::positionsOf(where));
}

TEST_CASE("DwarfSymbols.givesThePositionsThatAWalkOfTheLineTablesFinds")
{
    // positionOf() asks positionsOf(), so that comparing the two shows only that many questions are like one.
    // Here the rows are read by themselves.
    for (auto const name: { "linked-o0-v5", "inlined-o2-v5", "shapes-o0-v4", "loops-o3-v5" })
    {
        CAPTURE(name);
        auto const map = guestMap(name);
        auto const file = dwarf::testing::readGuestFile(std::format("{}.wasm", name));
        auto const info = dwarf::DebugInfo::of(dwarf::testing::sectionsOf(file)).value();
        auto expected = std::map<uint64_t, std::optional<SourcePosition>> {};
        for (auto const& unit: info.units())
        {
            auto const table = dwarf::LineTable::of(unit);
            REQUIRE(table.has_value());
            auto cursor = table->rows();
            auto last = std::optional<dwarf::LineRow> {};
            for (auto row = cursor.next().value(); row.has_value(); row = cursor.next().value())
            {
                // The code of a row goes up to the next one's address.
                auto const begin = last.has_value() ? last->address : row->address;
                for (auto const address: std::views::iota(begin, std::max(begin, row->address)))
                    if (last->line != 0)
                        expected[address] = SourcePosition {
                            .path = normalizedPath(table->pathOf(*table->file(last->file)).value()),
                            .line = last->line,
                            .column = last->column
                        };
                last = holds(row->flags, LineFlags::EndSequence) ? std::nullopt : row;
            }
        }
        auto places = std::vector<debug::CodeLocation> {};
        auto wanted = std::vector<std::optional<SourcePosition>> {};
        auto const imported =
            static_cast<uint32_t>(map.module().importedCount(isoline::binary::ExternKind::Func));
        for (auto const index: std::views::iota(std::size_t { 0 }, map.module().code.size()))
            for (auto const offset: map.module().code[index].instructionOffsets)
            {
                places.push_back({ .function = imported + static_cast<uint32_t>(index), .offset = offset });
                auto const found = expected.find(offset - map.codeSectionOffset());
                wanted.push_back(found != expected.end() ? found->second : std::nullopt);
            }
        auto const positions = guest(name)->positionsOf(places);
        REQUIRE(positions.size() == wanted.size());
        auto known = std::size_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, places.size()))
        {
            CAPTURE(places[index].function, places[index].offset);
            CAPTURE(positions[index].value_or(SourcePosition {}).path,
                    wanted[index].value_or(SourcePosition {}).path);
            CAPTURE(positions[index].value_or(SourcePosition {}).line,
                    wanted[index].value_or(SourcePosition {}).line);
            CHECK(positions[index] == wanted[index]);
            known += wanted[index].has_value() ? 1U : 0U;
        }
        CHECK(known > 100);
    }
}

TEST_CASE("DwarfSymbols.cannotTellItsFilesWhereATableCannotBeRead")
{
    auto made = MadeUp { { nops(20) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 7, Statement).end(made.at(0, 22));
    made.unit({ "/guest/a.c" }, program);
    CHECK(made.open()->fitOf("/guest/b.c").value() == FileFit { .sharedParts = 0 });
    // Another unit, whose table is behind the end of the section.
    made.unitWithTable(1'000'000);
    auto const symbols = made.open();
    CHECK(symbols->fitOf("/guest/b.c").value() == FileFit {});
    CHECK(symbols->fitOf("/guest/a.c").value().sharedParts == FileFit::SamePath);
    auto const unknown = placesOf(*symbols, "/guest/b.c", 7);
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().code == SymbolErrorCode::NoSuchFile);
    CHECK_FALSE(unknown.error().detail.empty());
}

TEST_CASE("DwarfSymbols.boundsTheWorkOfAQuestionOverHostileTables")
{
    // Each table goes on to the end of the section: behind its header is an opcode nobody knows, whose
    // operands are the next table's header.
    constexpr auto Tables = 1000U;
    auto made = MadeUp { { nops(20) } };
    auto& section = made.builder().section(SectionId::Line);
    auto offsets = std::vector<uint32_t> {};
    auto header = uint32_t { 0 };
    for ([[maybe_unused]] auto const table: std::views::iota(0U, Tables))
    {
        offsets.push_back(lineTable(made.builder(), std::vector<std::string_view> { "a.c" }, LineProgram {}));
        header = section.size() - offsets.back();
        section.u8(0).uleb(header + 1).u8(0x80);
    }
    for ([[maybe_unused]] auto const byte: std::views::iota(0U, header))
        section.u8(0);
    for (auto const offset: offsets)
        section.patch(offset, section.size() - offset - 4, 4);
    for (auto const offset: offsets)
        made.unitWithTable(offset);
    constexpr auto Budget = uint64_t { 1 } << 20U;
    auto const symbols = made.open({ .readBudget = Budget });
    auto const before = bytesRead(*symbols, SectionId::Line);
    CHECK(placesOf(*symbols, "a.c", 1).error().code == SymbolErrorCode::TooLarge);
    CHECK(symbols->linesWithCode("a.c", 1, 9).error().code == SymbolErrorCode::TooLarge);
    CHECK(bytesRead(*symbols, SectionId::Line) - before < 3 * Budget);
}

TEST_CASE("DwarfSymbols.looksAtNoMoreInstructionsThanOneQuestionMay")
{
    auto made = MadeUp { { nops(2000), nops(2000) } };
    auto program = LineProgram {};
    for (auto const function: { 0U, 1U })
    {
        program.row(made.at(function, 1), 1, 1, PrologueEnd).row(made.at(function, 5), 1, 2, Statement);
        program.row(made.at(function, 1900), 1, 5, Statement);
        program.end(made.at(function, 2002));
    }
    made.unit({ "a.c" }, program);
    CHECK(placesOf(*made.open({ .readBudget = 1000 }), "a.c", 1).value().places.size() == 2);
    CHECK(placesOf(*made.open({ .readBudget = 1000 }), "a.c", 5).error().code == SymbolErrorCode::TooLarge);
    CHECK(placesOf(*made.open({ .readBudget = 5000 }), "a.c", 5).value().places.size() == 2);
}

TEST_CASE("DwarfSymbols.joinsRelativeNamesToTheCompilationDirectory")
{
    auto made = MadeUp { { nops(20), nops(20) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 1, Statement).end(made.at(0, 22));
    program.row(made.at(1, 1), 2, 1, Statement).end(made.at(1, 22));
    // The same file under two numbers of one table, as version 5 has it, is one file.
    made.unit({ "src/../a.c", "/work/./a.c", R"(D:\other\b.c)" }, program);
    auto const symbols = made.open();
    CHECK(symbols->files() == std::vector<std::string> { "/work/a.c", "D:/other/b.c" });
    CHECK(made.places(*symbols, "/work/a.c", 1) == Places { { 0, 1 }, { 1, 1 } });
}

TEST_CASE("DwarfSymbols.givesPositionsInTheClientsForm")
{
    auto made = MadeUp { { nops(20) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 7, Statement).row(made.at(0, 4), 1, 3, Statement).end(made.at(0, 22));
    made.unit({ "a.c" }, program);
    auto const symbols = made.open({ .prefixes = { { .debugInformation = "/work", .client = R"(c:\me)" } } });
    CHECK(symbols->linesWithCode(R"(C:\me\a.c)", 1, 100)
          == std::vector<SourcePosition> { { .path = R"(C:\me\a.c)", .line = 3 },
                                           { .path = R"(C:\me\a.c)", .line = 7 } });
    CHECK(linesOf(*symbols, "/work/a.c", 4, 7) == std::vector<uint32_t> { 7 });
    CHECK(linesOf(*symbols, "a.c", 4, 6).empty());
    CHECK(linesOf(*symbols, "a.c", 7, 3).empty());
    CHECK(symbols->linesWithCode("b.c", 1, 9).error().code == SymbolErrorCode::NoSuchFile);
}

// Opening.

TEST_CASE("DwarfSymbols.saysThatThereIsNoDebugInformation")
{
    auto const none = SymbolError { .code = SymbolErrorCode::NoDebugInformation };
    auto const bodies = std::vector<std::vector<uint8_t>> { nops(1) };
    auto const plain = DwarfSymbols::create(codeMapOf(moduleOf(bodies)));
    REQUIRE_FALSE(plain.has_value());
    CHECK(plain.error() == none);
    auto const given = DwarfSymbols::createFrom(codeMapOf(moduleOf(bodies)), {});
    REQUIRE_FALSE(given.has_value());
    CHECK(given.error() == none);
}

TEST_CASE("DwarfSymbols.namesTheFileWithTheDebugInformation")
{
    auto const bodies = std::vector<std::vector<uint8_t>> { nops(1) };
    auto const errorOf = [&bodies](Bytes const& section) {
        auto const view = section.view();
        auto const symbols = DwarfSymbols::create(
            codeMapOf(moduleOf(bodies, { { "external_debug_info", { view.begin(), view.end() } } })));
        REQUIRE_FALSE(symbols.has_value());
        return symbols.error();
    };
    CHECK(errorOf(Bytes {}.uleb(8).raw({ 'a', '.', 'd', '.', 'w', 'a', 's', 'm' }))
          == SymbolError { .code = SymbolErrorCode::ExternalDebugInformation, .files = { "a.d.wasm" } });
    // What is no text is shown as an escape.
    CHECK(errorOf(Bytes {}.uleb(3).raw({ 'a', 0xFF, '\n' })).files
          == std::vector<std::string> { "a\\xff\\x0a" });
    // Longer than any name.
    auto const nameOf = [](uint32_t size) {
        auto bytes = Bytes {};
        bytes.uleb(size);
        for ([[maybe_unused]] auto const each: std::views::iota(0U, size))
            bytes.raw({ 'a' });
        return bytes;
    };
    CHECK(errorOf(nameOf(0x4000)).files == std::vector { std::string(0x4000, 'a') });
    // Of two sections the first counts.
    auto const twice = DwarfSymbols::create(
        codeMapOf(moduleOf(bodies,
                           { { "external_debug_info", { std::byte { 1 }, std::byte { 'a' } } },
                             { "external_debug_info", { std::byte { 1 }, std::byte { 'b' } } } })));
    REQUIRE_FALSE(twice.has_value());
    CHECK(twice.error().files == std::vector<std::string> { "a" });
    CHECK(errorOf(nameOf(0x4001)) == SymbolError { .code = SymbolErrorCode::NoDebugInformation });
    // Malformed: a name that is longer than its section, none, and nothing at all.
    for (auto const& bytes: { Bytes {}.uleb(9).raw({ 'a' }), Bytes {}.uleb(0), Bytes {} })
        CHECK(errorOf(bytes) == SymbolError { .code = SymbolErrorCode::NoDebugInformation });
}

TEST_CASE("DwarfSymbols.readsTheModulesOwnSections")
{
    // A unit without a line table; the second section of a name does not count.
    auto builder = SectionBuilder {};
    builder.abbreviation(3, Tag::CompileUnit, HasChildren::No);
    builder.unit({ .version = 4 });
    builder.entry(3);
    auto const sections = builder.sections();
    auto const copy = [&sections](SectionId id) {
        return std::vector<std::byte> { sections[id].begin(), sections[id].end() };
    };
    auto const bodies = std::vector<std::vector<uint8_t>> { nops(1) };
    auto const symbols = DwarfSymbols::create(
        codeMapOf(moduleOf(bodies,
                           { { ".debug_info", copy(SectionId::Info) },
                             { ".debug_abbrev", copy(SectionId::Abbrev) },
                             { ".debug_info", { std::byte { 1 } } },
                             { "external_debug_info", { std::byte { 1 }, std::byte { 0x78 } } } })));
    REQUIRE(symbols.has_value());
    auto const noLines = SymbolError {
        .code = SymbolErrorCode::NoCode,
        .detail = dwarf::describe(
            dwarf::Error { .code = dwarf::ErrorCode::NoSection, .section = SectionId::Line, .offset = 0 }),
    };
    CHECK((*symbols)->files().empty());
    CHECK(placesOf(**symbols, "a.c", 1) == std::unexpected { noLines });
    CHECK((*symbols)->linesWithCode("a.c", 1, 9) == std::unexpected { noLines });
}

TEST_CASE("DwarfSymbols.refusesDamagedDebugInformation")
{
    auto const bodies = std::vector<std::vector<uint8_t>> { nops(1) };
    auto builder = SectionBuilder {};
    builder.section(SectionId::Info).u32(100).u16(4);
    auto const damaged = DwarfSymbols::createFrom(codeMapOf(moduleOf(bodies)), builder.sections());
    REQUIRE_FALSE(damaged.has_value());
    CHECK(damaged.error().code == SymbolErrorCode::Damaged);
    CHECK(damaged.error().detail == "the data ends too early (.debug_info+0x0)");

    auto units = SectionBuilder {};
    units.abbreviation(3, Tag::CompileUnit, HasChildren::No);
    for ([[maybe_unused]] auto const index: std::views::iota(0, 3))
    {
        units.unit({ .version = 4 });
        units.entry(3);
    }
    auto const limited =
        DwarfSymbols::createFrom(codeMapOf(moduleOf(bodies)), units.sections(), { .limits = { .units = 2 } });
    REQUIRE_FALSE(limited.has_value());
    CHECK(limited.error().code == SymbolErrorCode::TooLarge);
    auto const poor =
        DwarfSymbols::createFrom(codeMapOf(moduleOf(bodies)), units.sections(), { .memoryBudget = 10 });
    REQUIRE_FALSE(poor.has_value());
    CHECK(poor.error().code == SymbolErrorCode::TooLarge);
}

TEST_CASE("DwarfSymbols.oneDamagedUnitCostsNoOther")
{
    auto made = MadeUp { { nops(20), nops(20) } };
    auto good = LineProgram {};
    good.row(made.at(0, 1), 1, 1, Statement).end(made.at(0, 22));
    made.unitWithTable(100'000);
    made.unit({ "a.c" }, good);
    // A table whose program breaks off behind a good sequence.
    auto broken = LineProgram {};
    broken.row(made.at(1, 1), 1, 5, Statement).end(made.at(1, 22)).row(made.at(0, 1), 1, 6, Statement);
    made.unit({ "b.c" }, broken);
    auto const symbols = made.open();

    CHECK(made.places(*symbols, "a.c", 1) == Places { { 0, 1 } });
    CHECK(made.places(*symbols, "b.c", 5) == Places { { 1, 1 } });
    // A result says it too.
    CHECK(placesOf(*symbols, "b.c", 5).value().detail.contains(messageOf(dwarf::ErrorCode::BadOffset)));
    // What is not found may be missing because of the damage, which the error says.
    for (auto const& [path, code]:
         { std::pair { "a.c", SymbolErrorCode::NoCode }, std::pair { "c.c", SymbolErrorCode::NoSuchFile } })
    {
        auto const error = placesOf(*symbols, path, 7).error();
        CHECK(error.code == code);
        CHECK(error.detail.contains(messageOf(dwarf::ErrorCode::BadOffset)));
    }
    CHECK_FALSE(symbols->linesWithCode("c.c", 1, 7).error().detail.empty());
}

TEST_CASE("DwarfSymbols.asksATableOfTwoUnitsOnceForAFunctionThatItHasNot")
{
    // Neither unit says what code it has, so both are asked, which share the table.
    // What each question reads of the tables, with so many units. No table is kept, so each look reads it.
    auto const readWith = [](int units) {
        auto made = MadeUp { { nops(200), nops(20) } };
        auto program = LineProgram {};
        for (auto const byte: std::views::iota(1U, 200U))
            program.row(made.at(0, byte), 1, byte, Statement);
        program.end(made.at(0, 202));
        auto const table = made.unit({ "/guest/a.c" }, program);
        for ([[maybe_unused]] auto const index: std::views::iota(1, units))
            made.unitWithTable(table);
        auto const symbols = made.open({ .memoryBudget = 20'000 });
        auto const where = made.map().locationOf(1, 0).value();
        CHECK(symbols->positionOf(made.map().locationOf(0, 0).value()).has_value());
        auto const opened = bytesRead(*symbols, SectionId::Line);
        CHECK_FALSE(symbols->positionOf(where).has_value());
        auto const forPosition = bytesRead(*symbols, SectionId::Line) - opened;
        CHECK_FALSE(symbols->prologueAt(where).has_value());
        auto const forPrologue = bytesRead(*symbols, SectionId::Line) - opened - forPosition;
        return std::pair { forPosition, forPrologue };
    };
    auto const [forPosition, forPrologue] = readWith(1);
    CHECK(forPosition > 200);
    CHECK(forPrologue > 200);
    CHECK(readWith(2) == std::pair { forPosition, forPrologue });
}

TEST_CASE("DwarfSymbols.readsAFrameWhoseUnitsRootCannotBeRead")
{
    auto made = MadeUp { { nops(20) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 1, Statement).end(made.at(0, 22));
    made.builder().abbreviation(
        6, Tag::Variable, HasChildren::No, { { .name = dwarf::At::Name, .form = dwarf::Form::String } });
    made.unit({ "/guest/a.c" }, program);
    made.endUnit();
    // A unit of a version that there is not, and one whose root has no abbreviation, with a function.
    made.builder().unit({ .version = 9 });
    made.builder().unit({ .version = 4 });
    made.builder().entry(99);
    auto const orphan = made.builder().entry(5, Bytes {}.u32(static_cast<uint32_t>(made.at(0, 0))).u32(22));
    made.builder().entry(6, Bytes {}.string("x"));
    made.builder().endChildren();
    auto const symbols = made.open();
    CHECK(symbols->addressBits() == 32);
    auto guest = FakeGuest {};
    auto const frameOf = [orphan](uint32_t function) {
        return LogicalFrame { .position = SourcePosition { .path = "/guest/a.c", .line = 1 },
                              .token = detail::tokenOf({ .scope = orphan, .function = function }) };
    };
    auto const localsOf = [&](LogicalFrame const& frame) {
        return symbols->variables(frame, { .kind = ScopeKind::Locals }, guest, 0, 10).values.size();
    };
    // The function itself can be read, though nobody knows its language.
    auto const known = frameOf(orphan);
    CHECK(symbols->languageOf(known) == SourceLanguage::Unknown);
    CHECK(localsOf(known) == 1);
    auto const found = symbols->lookup(known, "x", guest);
    CHECK(found.value.has_value());
    CHECK(found.detail.empty());
    // One that is not there has nothing.
    auto const missing = frameOf(0xffff'fff0U);
    CHECK(localsOf(missing) == 0);
    CHECK(symbols->lookup(missing, "x", guest).detail == "nothing is known of the variables here");
}

TEST_CASE("DwarfSymbols.saysWhereARowOfTheFileCannotBeRead")
{
    auto made = MadeUp { { nops(20) } };
    auto broken = LineProgram {};
    broken.row(made.at(0, 1), 1, 5, Statement);
    made.unit({ "a.c" }, broken);
    auto const symbols = made.open();
    // The second time the rows are not decoded again, and the failure is remembered.
    for ([[maybe_unused]] auto const round: std::views::iota(0, 2))
    {
        auto const error = placesOf(*symbols, "a.c", 1).error();
        CHECK(error.code == SymbolErrorCode::NoCode);
        CHECK(error.detail.contains(messageOf(dwarf::ErrorCode::Truncated)));
    }
}

// Laziness and memory.

TEST_CASE("DwarfSymbols.readsOnlyTheUnitsConcerned")
{
    auto const symbols = guest("linked-o0-v5");
    auto const opened = bytesRead(*symbols, SectionId::Info);
    CHECK(opened == 24); // Two headers of units.
    CHECK(bytesRead(*symbols, SectionId::Line) == 0);
    CHECK(bytesRead(*symbols, SectionId::Abbrev) == 0);

    // The names of the files take the roots and the headers.
    CHECK(symbols->files().size() == 3);
    auto const rootsRead = bytesRead(*symbols, SectionId::Info);
    auto const headersRead = bytesRead(*symbols, SectionId::Line);
    CHECK(rootsRead < opened + 200);

    // A line of one unit takes its rows alone, and the entries of its function, as the line has several rows.
    CHECK(placesOf(*symbols, "linked.cpp", 28).has_value());
    auto const entriesRead = bytesRead(*symbols, SectionId::Info);
    CHECK(entriesRead > rootsRead);
    CHECK(entriesRead < rootsRead + 200);
    auto const oneRead = bytesRead(*symbols, SectionId::Line) - headersRead;
    CHECK(oneRead > 0);
    CHECK(placesOf(*symbols, "linked.cpp", 30).has_value());
    CHECK(bytesRead(*symbols, SectionId::Line) == headersRead + oneRead);
    CHECK(bytesRead(*symbols, SectionId::Info) < entriesRead + 200);
    CHECK(placesOf(*symbols, "linked.hpp", 19).has_value());
    CHECK(bytesRead(*symbols, SectionId::Line) > headersRead + oneRead);
}

TEST_CASE("DwarfSymbols.scalesToManyUnits")
{
    constexpr auto Units = uint64_t { 10'000 };
    auto made = MadeUp { { nops(20) } };
    auto program = LineProgram {};
    program.row(made.at(0, 1), 1, 1, Statement).end(made.at(0, 22));
    auto dropped = LineProgram {};
    dropped.row(0xffff'ffff, 1, 1, Statement).end(0xffff'ffff);
    for (auto const index: std::views::iota(uint64_t { 0 }, Units))
    {
        auto const name = std::format("f{}.c", index);
        made.unit({ name, "all.h" }, index == Units / 2 ? program : dropped);
        // Entries that no question here needs.
        for ([[maybe_unused]] auto const call: std::views::iota(0, 10))
            made.inlined(0xffff'ffff, 0xffff'ffff);
    }
    auto const symbols = made.open();
    CHECK(bytesRead(*symbols, SectionId::Info) == Units * 11);

    CHECK(made.places(*symbols, "f5000.c", 1) == Places { { 0, 1 } });
    // A root is 11 bytes, asked for a few times, and a header of a table with two files less than 60.
    CHECK(bytesRead(*symbols, SectionId::Info) <= Units * (11 + (4 * 11)));
    auto const read = bytesRead(*symbols, SectionId::Line);
    CHECK(read <= Units * 80);
    CHECK(placesOf(*symbols, "f1.c", 1).error().code == SymbolErrorCode::NoCode);
    CHECK(bytesRead(*symbols, SectionId::Line) <= read + 100);
    CHECK(symbols->keptBytes() < 8'000'000);
}

TEST_CASE("DwarfSymbols.keepsWithinItsBudget")
{
    constexpr auto Functions = 40U;
    constexpr auto Size = 2000U;
    auto made = MadeUp { std::vector<std::vector<uint8_t>>(Functions, nops(Size)) };
    for (auto const function: std::views::iota(0U, Functions))
    {
        auto program = LineProgram {};
        for (auto const byte: std::views::iota(1U, Size))
            program.row(made.at(function, byte), 1, byte, Statement);
        program.end(made.at(function, Size + 2));
        made.unit({ std::format("f{}.c", function), "all.h" }, program);
    }
    // Rows of one table take 40 KB, so of 40 tables 1.6 MB.
    auto const answer = [&made](DwarfSymbols& symbols) {
        return made.places(symbols, "f39.c", 100) == Places { { 39, 100 } }
               && made.places(symbols, "f0.c", 1999) == Places { { 0, 1999 } }
               && linesOf(symbols, "f7.c", 10, 12) == std::vector<uint32_t> { 10, 11, 12 };
    };
    auto const kept = [&](uint64_t budget) {
        auto const symbols = made.open({ .memoryBudget = budget });
        for (auto const function: std::views::iota(0U, Functions))
        {
            CHECK(made.places(*symbols, std::format("f{}.c", function), 50) == Places { { function, 50 } });
            CHECK(symbols->keptBytes() <= budget);
        }
        CHECK(answer(*symbols));
        CHECK(symbols->keptBytes() <= budget);
        return symbols->keptBytes();
    };
    // 16 tables at most, fewer where the budget says so, and none where a single one is too much.
    auto const most = kept(uint64_t { 64 } << 20U);
    CHECK(most > 640'000);
    CHECK(most < 720'000);
    CHECK(kept(500'000) < 300'000);
    CHECK(kept(60'000) < 30'000);

    // A list of lines is held to the budget too.
    auto const narrow = made.open({ .memoryBudget = 60'000 });
    CHECK(narrow->linesWithCode("f0.c", 1, Size)
          == std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } });
    CHECK(linesOf(*narrow, "f0.c", 1, 100).size() == 100);

    auto const symbols = made.open({ .memoryBudget = 10'000 });
    for ([[maybe_unused]] auto const round: std::views::iota(0, 2))
        CHECK(placesOf(*symbols, "f0.c", 1)
              == std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } });
    CHECK(symbols->files().empty());
    CHECK(symbols->fitOf("f0.c") == std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } });
}

TEST_CASE("DwarfSymbols.answersForFramesAsForCodeWithoutSource")
{
    // A guest without memory and values.
    class Guest final: public IGuest
    {
      public:
        [[nodiscard]] std::expected<void, ReadError> readMemory(uint64_t /*address*/,
                                                                std::span<std::byte> /*into*/) override
        {
            return std::unexpected { ReadError::NoMemory };
        }
        [[nodiscard]] std::optional<WasmBits> readWasm(WasmSpace /*space*/, uint32_t /*index*/) override
        {
            return std::nullopt;
        }
        [[nodiscard]] std::expected<void, WriteError> writeMemory(
            uint64_t /*address*/, std::span<std::byte const> /*from*/) override
        {
            return std::unexpected { WriteError::NoMemory };
        }
        [[nodiscard]] std::expected<void, WriteError> writeWasm(WasmSpace /*space*/,
                                                                uint32_t /*index*/,
                                                                WasmBits const& /*value*/) override
        {
            return std::unexpected { WriteError::NoSuchValue };
        }
        [[nodiscard]] std::optional<uint64_t> functionAt(uint64_t /*tableIndex*/) override
        {
            return std::nullopt;
        }
    };
    // Two physical frames of host functions.
    class Stack final: public IStack
    {
      public:
        [[nodiscard]] uint32_t count() const override { return 2; }
        [[nodiscard]] std::optional<debug::CodeLocation> locationOf(uint32_t /*frame*/) const override
        {
            return std::nullopt;
        }
        [[nodiscard]] IGuest& guest(uint32_t /*frame*/) override { return _guest; }

      private:
        Guest _guest;
    };
    auto const symbols = guest("linked-o0-v5");
    auto physical = Stack {};
    auto const frames = symbols->stack(physical);
    REQUIRE(frames.size() == 2);
    CHECK(frames[1] == LogicalFrame { .function = "", .physicalFrame = 1 });
    CHECK(symbols->scopes(frames[1]).empty());
    CHECK(symbols->variables(frames[1], Scope {}, physical.guest(1), 0, 100).values.empty());
    CHECK_FALSE(symbols->prologueAt({}).has_value());
    CHECK(symbols->stepPlan(frames[1], {}, debug::ResumeKind::StepOut).kind == debug::ResumeKind::StepOut);
    CHECK(symbols->placesOfFunction("no function").error().code == SymbolErrorCode::NoSuchFunction);
}
