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
#include <memory>
#include <optional>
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

/// The line of @p file, a source of the guests, that has @p text, counted from 1 (REQUIRE: one has).
[[nodiscard]] uint32_t lineWith(std::string_view file, std::string_view text)
{
    auto const source = dwarf::testing::readGuestFile(file);
    auto const at = source.find(text);
    REQUIRE(at != std::string::npos);
    return 1 + static_cast<uint32_t>(std::ranges::count(source | std::views::take(at), '\n'));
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
    for (auto const& place: places->places)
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

/// What the reader says of an error.
[[nodiscard]] std::string_view messageOf(dwarf::ErrorCode code)
{
    return dwarf::ErrorTable[std::to_underlying(code)].message;
}

/// How many bytes of a section were decoded.
[[nodiscard]] uint64_t bytesRead(DwarfSymbols const& symbols, SectionId section)
{
    return symbols.counters()[section];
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
        CHECK(places->places[0].function != places->places[1].function);
    }
}

TEST_CASE("DwarfSymbols.givesAPlaceToEachInlinedCopy")
{
    auto const map = guestMap("inlined-o2-v5");
    auto const symbols = guest("inlined-o2-v5");
    auto const at = [&](std::string_view text) {
        return addressesOf(*symbols, map, "/guest/inlined.cpp", lineWith("inlined.cpp", text));
    };
    // The addresses are those of the record. In outer(), the line has three runs in one copy; twoCalls() has
    // two copies, whose runs take turns.
    CHECK(at("// stop: innermost") == std::vector<uint64_t> { 58, 146, 361, 384 });
    CHECK(at("// stop: scaled") == std::vector<uint64_t> { 312, 336 });
    // The two copies in templates().
    CHECK(at("T const result = value") == std::vector<uint64_t> { 298, 348 });
    // The head of the loop: before it, and in it again, but one place.
    CHECK(at("for (int index = 0;") == std::vector<uint64_t> { 116 });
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
                           { 0x01, 0x02, 0x40, 0x0C, 0x00, 0x01, 0x01, 0x0B, 0x01, 0x01 } } };
    auto program = LineProgram {};
    program.row(made.at(0, 0), 1, 1, Statement).row(made.at(0, 1), 1, 2, PrologueEnd);
    program.row(made.at(0, 3), 1, 3, Statement).row(made.at(0, 5), 1, 4, Statement).end(made.at(0, 8));
    program.row(made.at(1, 0), 1, 10, Statement).row(made.at(1, 1), 1, 11, PrologueEnd);
    // The code of line 12 is dead, that of line 13 begins dead and goes on alive.
    program.row(made.at(1, 6), 1, 12, Statement).row(made.at(1, 7), 1, 13, Statement);
    program.row(made.at(1, 8), 1, 0, NoStatement).row(made.at(1, 9), 1, 13, NoStatement);
    program.row(made.at(1, 10), 1, 14, Statement).end(made.at(1, 12));
    // Dead code of a line, with live code of the same line of another file behind it.
    program.row(made.at(2, 0), 1, 20, Statement).row(made.at(2, 1), 1, 21, PrologueEnd);
    program.row(made.at(2, 6), 1, 22, Statement).row(made.at(2, 8), 2, 22, Statement).end(made.at(2, 12));
    made.unit({ "a.c", "b.h" }, program);
    auto const symbols = made.open();
    CHECK(linesOf(*symbols, "a.c") == std::vector<uint32_t> { 1, 2, 10, 11, 13, 14, 20, 21 });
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
        program.row(made.at(0, byte), 1, line, Statement);
    program.end(made.at(0, 62));
    made.unit({ "a.c" }, program);
    made.inlined(made.at(0, 10), made.at(0, 20));
    made.inlined(made.at(0, 20), made.at(0, 30), { { made.at(0, 25), made.at(0, 30) } });

    CHECK(made.places(*made.open(), "a.c", 5) == Places { { 0, 5 }, { 0, 10 }, { 0, 20 }, { 0, 25 } });

    // Where the entries may not be read, each run is a place: too many, but none is missing.
    auto const poor = made.open({ .readBudget = 0 });
    CHECK(made.places(*poor, "a.c", 5) == Places { { 0, 5 }, { 0, 10 }, { 0, 15 }, { 0, 40 } });
    auto const interrupted = made.open({ .readBudget = 10 });
    CHECK(made.places(*interrupted, "a.c", 5) == made.places(*poor, "a.c", 5));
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
        program.row(made.at(function, 1), 1, 1, PrologueEnd).row(made.at(function, 5), 1, 5, Statement);
        program.row(made.at(function, 10), 1, 6, Statement).row(made.at(function, 15), 1, 5, Statement);
        made.unit({ "all.h" }, program.end(made.at(function, 32)));
        for ([[maybe_unused]] auto const call: std::views::iota(0, 10))
            made.inlined(made.at(function, 20), made.at(function, 21));
    }
    // With a rising budget no unit is read, then the first, then both.
    auto counts = std::vector<std::size_t> {};
    for (auto const step: std::views::iota(0U, 200U))
        counts.push_back(
            made.places(*made.open({ .readBudget = uint64_t { step } * 20 }), "all.h", 5).size());
    CHECK(std::ranges::is_sorted(counts, std::ranges::greater {}));
    auto const repeated = std::ranges::unique(counts);
    counts.erase(repeated.begin(), repeated.end());
    CHECK(counts == std::vector<std::size_t> { 4, 3, 2 });
}

TEST_CASE("DwarfSymbols.givesEachRunWhereTheEntriesAreDamaged")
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
    auto const symbols =
        DwarfSymbols::create(codeMapOf(moduleOf(bodies,
                                                { { ".debug_info", copy(SectionId::Info) },
                                                  { ".debug_abbrev", copy(SectionId::Abbrev) },
                                                  { ".debug_info", { std::byte { 1 } } } })));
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

    // A line of one unit takes its rows alone, and no entry.
    CHECK(placesOf(*symbols, "linked.cpp", 28).has_value());
    CHECK(bytesRead(*symbols, SectionId::Info) == rootsRead);
    auto const oneRead = bytesRead(*symbols, SectionId::Line) - headersRead;
    CHECK(oneRead > 0);
    CHECK(placesOf(*symbols, "linked.cpp", 30).has_value());
    CHECK(bytesRead(*symbols, SectionId::Line) == headersRead + oneRead);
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
}

TEST_CASE("DwarfSymbols.answersForFramesAsForCodeWithoutSource")
{
    // A guest without memory and values.
    class Guest final: public IGuest
    {
      public:
        [[nodiscard]] std::expected<void, dwarf::ReadError> readMemory(uint64_t /*address*/,
                                                                       std::span<std::byte> /*into*/) override
        {
            return std::unexpected { dwarf::ReadError::NoMemory };
        }
        [[nodiscard]] std::optional<dwarf::WasmBits> readWasm(dwarf::WasmSpace /*space*/,
                                                              uint32_t /*index*/) override
        {
            return std::nullopt;
        }
        [[nodiscard]] std::expected<void, WriteError> writeMemory(
            uint64_t /*address*/, std::span<std::byte const> /*from*/) override
        {
            return std::unexpected { WriteError::NoMemory };
        }
        [[nodiscard]] std::expected<void, WriteError> writeWasm(dwarf::WasmSpace /*space*/,
                                                                uint32_t /*index*/,
                                                                dwarf::WasmBits const& /*value*/) override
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
