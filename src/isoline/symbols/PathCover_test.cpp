// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/symbols/detail/PathCover.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
using detail::CodeToCover;
using detail::placesOnEveryWay;
using detail::StatementPart;

namespace
{

constexpr auto Plenty = uint64_t { 1 } << 40U;

using Bytes = std::vector<uint8_t>;

/// Code of a function by bytes of its body, with its key.
struct Piece
{
    uint32_t begin = 0;
    uint32_t end = 0;
    uint32_t key = 0;
    uint32_t column = 0; ///< Each piece is a run of its own, and begins a statement. By default all differ.
};

/// The places of a function whose body is @p body, as bytes of the body: 1 is its first instruction.
[[nodiscard]] std::vector<std::pair<uint32_t, uint32_t>> placesIn(Bytes const& body,
                                                                  std::vector<Piece> const& pieces,
                                                                  uint32_t setUpEnd = 0)
{
    auto const map = codeMapOf(moduleOf(std::vector<Bytes> { body }));
    auto const begin = map.bodyOf(0).value().begin;
    auto code = std::vector<CodeToCover> {};
    for (auto const& piece: pieces)
    {
        auto const run = static_cast<uint32_t>(code.size());
        code.push_back({ .range = { .begin = begin + piece.begin, .end = begin + piece.end },
                         .key = piece.key,
                         .run = run,
                         .column = piece.column == 0 ? 1000 + run : piece.column });
    }
    auto budget = Plenty;
    auto const places =
        placesOnEveryWay(map.codeOf(0).value().get(), code, setUpEnd == 0 ? 0 : begin + setUpEnd, budget);
    REQUIRE(places.has_value());
    auto result = std::vector<std::pair<uint32_t, uint32_t>> {};
    for (auto const& place: *places)
    {
        CHECK(map.ordinalOf({ .function = 0, .offset = place.offset }).has_value());
        result.emplace_back(place.key, place.offset - begin);
    }
    std::ranges::sort(result, {}, [](auto const& place) { return std::pair { place.second, place.first }; });
    return result;
}

using Found = std::vector<std::pair<uint32_t, uint32_t>>;

constexpr auto Nop = uint8_t { 0x01 };
constexpr auto Call = uint8_t { 0x10 };
constexpr auto Block = uint8_t { 0x02 };
constexpr auto Loop = uint8_t { 0x03 };
constexpr auto If = uint8_t { 0x04 };
constexpr auto Else = uint8_t { 0x05 };
constexpr auto End = uint8_t { 0x0B };
constexpr auto Br = uint8_t { 0x0C };
constexpr auto BrIf = uint8_t { 0x0D };
constexpr auto BrTable = uint8_t { 0x0E };
constexpr auto Return = uint8_t { 0x0F };
constexpr auto Unreachable = uint8_t { 0x00 };
constexpr auto TryTable = uint8_t { 0x1F };
constexpr auto Void = uint8_t { 0x40 };
constexpr auto Const = uint8_t { 0x41 };

} // namespace

TEST_CASE("PathCover.takesOnePlaceForCodeThatOneWayLeadsTo")
{
    // A loop's head before the loop and at its end: `for` without optimisation.
    CHECK(placesIn({ Nop, Loop, Void, Nop, Nop, Const, 0, BrIf, 0, End, Nop },
                   { { .begin = 1, .end = 2 }, { .begin = 5, .end = 6 } })
          == Found { { 0, 1 } });
    // Inside the loop alone: once a turn.
    CHECK(placesIn({ Nop, Loop, Void, Nop, Nop, Const, 0, BrIf, 0, End, Nop },
                   { { .begin = 4, .end = 5 }, { .begin = 6, .end = 8 } })
          == Found { { 0, 4 } });
    CHECK(placesIn({ Nop }, {}).empty());
}

TEST_CASE("PathCover.entersALoopAtItsHeadAlone")
{
    // A `continue` before the copy comes back to it: no way leaves the loop past it.
    CHECK(placesIn({ Loop, Void, Const, 0, BrIf, 0, Nop, End, Nop },
                   { { .begin = 7, .end = 8 }, { .begin = 9, .end = 10 } })
          == Found { { 0, 7 } });
}

TEST_CASE("PathCover.takesAPlaceForEachRunThatRepeatsWork")
{
    // Two runs that call at one column, and one with a column of its own.
    CHECK(placesIn({ Call, 0, Nop, Nop, Call, 0, Nop, Nop, Call, 0 },
                   { { .begin = 1, .end = 3, .column = 7 },
                     { .begin = 5, .end = 7, .column = 7 },
                     { .begin = 9, .end = 11, .column = 9 } })
          == Found { { 0, 1 }, { 0, 5 } });
    // One of another key is no copy.
    CHECK(placesIn({ Call, 0, Nop, Call, 0, Call, 0 },
                   { { .begin = 1, .end = 3, .key = 0, .column = 7 },
                     { .begin = 4, .end = 6, .key = 1, .column = 9 },
                     { .begin = 6, .end = 8, .key = 1, .column = 7 } })
          == Found { { 0, 1 }, { 1, 4 } });
    // Other work at the column, table.size, and what is no work at all.
    CHECK(placesIn({ Call, 0, Nop, 0xFC, 16, 0, 0x1A },
                   { { .begin = 1, .end = 3, .column = 7 }, { .begin = 4, .end = 8, .column = 7 } })
          == Found { { 0, 1 } });
    CHECK(placesIn({ Const, 0, 0x1A, Nop, Const, 0, 0x1A },
                   { { .begin = 1, .end = 4, .column = 7 }, { .begin = 5, .end = 8, .column = 7 } })
          == Found { { 0, 1 } });
    // block; const; br_if 0; one; the run's beginning; end; its middle; the next: whoever branches enters the
    // run in its middle, past no place. That is one there, and only a copy has one at its beginning too.
    auto const entered = Bytes { Block, Void, Const, 0, BrIf, 0, Call, 0, Call, 0, End, Call, 0, Call, 0 };
    auto const placesWith = [&entered](uint32_t next) {
        return placesIn(entered,
                        { { .begin = 7, .end = 9, .column = 9 },
                          { .begin = 9, .end = 14, .column = 7 },
                          { .begin = 14, .end = 16, .column = next } });
    };
    CHECK(placesWith(5) == Found { { 0, 7 }, { 0, 12 } });
    CHECK(placesWith(7) == Found { { 0, 7 }, { 0, 9 }, { 0, 12 }, { 0, 14 } });
}

TEST_CASE("PathCover.takesMoreThanHalfOfTheWorkForACopy")
{
    constexpr auto CountLeading = uint8_t { 0x67 };  // i32.clz
    constexpr auto CountTrailing = uint8_t { 0x68 }; // i32.ctz
    constexpr auto CountOnes = uint8_t { 0x69 };     // i32.popcnt
    constexpr auto Drop = uint8_t { 0x1A };
    // Two runs, each a constant, what is computed of it, and a drop.
    auto const hasTwoPlaces = [&](Bytes const& first, Bytes const& second) {
        auto body = Bytes { Const, 0 };
        body.insert(body.end(), first.begin(), first.end());
        body.insert(body.end(), { Drop, Nop });
        auto const between = static_cast<uint32_t>(body.size());
        body.insert(body.end(), { Const, 0 });
        body.insert(body.end(), second.begin(), second.end());
        body.push_back(Drop);
        auto const end = static_cast<uint32_t>(body.size()) + 1;
        auto const places = placesIn(body,
                                     { { .begin = 1, .end = between, .column = 7 },
                                       { .begin = between + 1, .end = end, .column = 7 } });
        REQUIRE(places.front() == std::pair { 0U, 1U });
        return places.size() == 2;
    };
    CHECK(hasTwoPlaces({ CountLeading }, { CountLeading }));
    CHECK(hasTwoPlaces({ CountLeading, CountTrailing, CountOnes }, { CountTrailing, CountOnes }));
    // Half is not enough, and how much the later one does beside it does not matter.
    CHECK_FALSE(hasTwoPlaces({ CountLeading, CountTrailing }, { CountTrailing }));
    CHECK_FALSE(hasTwoPlaces({ CountLeading, CountTrailing, CountOnes }, { CountOnes }));
    CHECK(hasTwoPlaces({ CountLeading }, { CountOnes, CountTrailing, CountLeading }));
    // Doing a thing twice counts once.
    CHECK_FALSE(hasTwoPlaces({ CountLeading, CountTrailing }, { CountOnes, CountTrailing, CountTrailing }));
    // Without work there is no copy.
    CHECK_FALSE(hasTwoPlaces({}, {}));

    // But half of a copy's work is: here a third of what the first run does.
    auto const worksOf = [&](std::vector<Bytes> const& works) {
        auto body = Bytes {};
        auto pieces = std::vector<Piece> {};
        for (auto const& work: works)
        {
            auto const begin = static_cast<uint32_t>(body.size()) + 1;
            body.insert(body.end(), { Const, 0 });
            body.insert(body.end(), work.begin(), work.end());
            body.push_back(Drop);
            pieces.push_back({ .begin = begin, .end = static_cast<uint32_t>(body.size()) + 1, .column = 7 });
            body.push_back(Nop);
        }
        return placesIn(body, pieces).size();
    };
    CHECK(worksOf({ { CountLeading, CountTrailing, CountOnes },
                    { CountLeading, CountTrailing },
                    { CountTrailing } })
          == 3);
    CHECK(worksOf({ { CountLeading, CountTrailing, CountOnes }, { CountTrailing } }) == 1);
    CHECK(worksOf({ { CountLeading, CountTrailing }, { CountTrailing }, { CountTrailing } }) == 1);
}

TEST_CASE("PathCover.takesAPlaceInALoopThatHasNone")
{
    // one; loop; nop; another; const; br_if 0; end; a third
    auto const peeled = Bytes { Nop, Loop, Void, Nop, Nop, Const, 0, BrIf, 0, End, Nop, Nop };
    auto const placesFor = [&peeled](uint32_t inside, uint32_t behind) {
        return placesIn(peeled,
                        { { .begin = 1, .end = 2, .column = 7 },
                          { .begin = 5, .end = 6, .column = inside },
                          { .begin = 12, .end = 13, .column = behind } });
    };
    // Its statement begins at the same column, and no turn would stop; behind the loop that is no reason.
    CHECK(placesFor(7, 7) == Found { { 0, 1 }, { 0, 5 } });
    // The head of a loop: its parts have columns of their own.
    CHECK(placesFor(9, 7) == Found { { 0, 1 } });

    // loop; one; nop; another; const; br_if 0; end: the loop has a place.
    CHECK(placesIn({ Loop, Void, Nop, Nop, Nop, Const, 0, BrIf, 0, End },
                   { { .begin = 3, .end = 4, .column = 7 }, { .begin = 5, .end = 6, .column = 7 } })
          == Found { { 0, 3 } });
    // One of the two in it is enough.
    CHECK(placesIn(peeled,
                   { { .begin = 1, .end = 2, .column = 7 },
                     { .begin = 4, .end = 5, .column = 7 },
                     { .begin = 5, .end = 6, .column = 7 } })
          == Found { { 0, 1 }, { 0, 4 } });
    // The innermost loop counts: loop; one; loop; nop; another; const; br_if 0; end; a third; end
    CHECK(placesIn({ Loop, Void, Nop, Loop, Void, Nop, Nop, Const, 0, BrIf, 0, End, Nop, End },
                   { { .begin = 3, .end = 4, .column = 7 },
                     { .begin = 7, .end = 8, .column = 7 },
                     { .begin = 13, .end = 14, .column = 7 } })
          == Found { { 0, 3 }, { 0, 7 } });
    // The `end` of a loop is run once, on the way out.
    CHECK(placesIn({ Nop, Loop, Void, Nop, End },
                   { { .begin = 1, .end = 2, .column = 7 }, { .begin = 5, .end = 6, .column = 7 } })
          == Found { { 0, 1 } });
}

TEST_CASE("PathCover.takesNoColumnForTheSame")
{
    // one; loop; nop; another; const; br_if 0; end
    auto const map =
        codeMapOf(moduleOf(std::vector<Bytes> { { Nop, Loop, Void, Nop, Nop, Const, 0, BrIf, 0, End } }));
    auto const begin = map.bodyOf(0).value().begin;
    auto const countFor = [&](uint32_t first, uint32_t second, StatementPart part) {
        auto const code = std::vector<CodeToCover> {
            { .range = { .begin = begin + 1, .end = begin + 2 }, .run = 0, .column = first },
            { .range = { .begin = begin + 5, .end = begin + 6 }, .run = 1, .column = second, .part = part }
        };
        auto budget = Plenty;
        return placesOnEveryWay(map.codeOf(0).value(), code, 0, budget).value().size();
    };
    CHECK(countFor(7, 8, StatementPart::Begins) == 1);
    CHECK(countFor(0, 8, StatementPart::Begins) == 2);
    CHECK(countFor(7, 0, StatementPart::Begins) == 2);
    CHECK(countFor(7, 7, StatementPart::Begins) == 2);
    // What only goes on with a statement tells no column.
    CHECK(countFor(7, 7, StatementPart::Continues) == 1);
}

TEST_CASE("PathCover.countsAllItsSteps")
{
    // Three runs that do the same.
    auto const map = codeMapOf(moduleOf(std::vector<Bytes> { { Call, 0, Nop, Call, 0, Nop, Call, 0 } }));
    auto const begin = map.bodyOf(0).value().begin;
    auto code = std::vector<CodeToCover> {};
    for (auto const run: { 0U, 1U, 2U })
        code.push_back({ .range = { .begin = begin + 1 + (3 * run), .end = begin + 3 + (3 * run) },
                         .run = run,
                         .column = 7 });
    auto const stepsFor = [&map](std::span<CodeToCover const> wanted) {
        auto budget = Plenty;
        CHECK(placesOnEveryWay(map.codeOf(0).value(), wanted, 0, budget).has_value());
        return Plenty - budget;
    };
    // Whichever step the budget ends at, there is no answer, and nothing is left.
    auto const all = stepsFor(code);
    for (auto const given: std::views::iota(uint64_t { 0 }, all))
    {
        CAPTURE(given);
        auto budget = given;
        CHECK_FALSE(placesOnEveryWay(map.codeOf(0).value(), code, 0, budget).has_value());
        CHECK(budget == 0);
    }
    // Each run with a place looks at the three of its column and at the three of its work.
    auto const bodySize = map.codeOf(0).value().get().body.size();
    CHECK(all >= bodySize + 18);
    // A run alone needs one pass, up to its end.
    CHECK(stepsFor(std::span { code }.first(1)) < bodySize);
}

TEST_CASE("PathCover.takesNoPlaceWhereABlockBegins")
{
    // loop; nop; const; br_if 0; end: a branch back goes behind the loop instruction.
    auto const turning = Bytes { Loop, Void, Nop, Const, 0, BrIf, 0, End };
    CHECK(placesIn(turning, { { .begin = 1, .end = 4 } }) == Found { { 0, 3 } });
    // Several that begin one in the other, and one that is all of the code.
    CHECK(placesIn({ Block, Void, Loop, Void, TryTable, Void, 0, Nop, End, End, End },
                   { { .begin = 1, .end = 9 } })
          == Found { { 0, 8 } });
    CHECK(placesIn(turning, { { .begin = 1, .end = 3 } }) == Found { { 0, 1 } });
    // A line whose code is the opening instruction alone runs once for each time the loop is entered, and so
    // it does if it goes on in the loop at a column of its own; at the same one, that is a copy.
    auto const opened = Bytes { Loop, Void, Nop, Nop, Const, 0, BrIf, 0, End };
    CHECK(placesIn(opened, { { .begin = 1, .end = 3, .column = 7 } }) == Found { { 0, 1 } });
    for (auto const& [column, places]:
         std::vector<std::pair<uint32_t, Found>> { { 9, { { 0, 1 } } }, { 7, { { 0, 1 }, { 0, 4 } } } })
        CHECK(placesIn(opened,
                       { { .begin = 1, .end = 3, .column = 7 }, { .begin = 4, .end = 5, .column = column } })
              == places);
    // What is inside is of another run.
    CHECK(placesIn(turning, { { .begin = 1, .end = 3 }, { .begin = 3, .end = 4 } }) == Found { { 0, 1 } });
    // What waits for the end of the prologue is no code there, and does not turn with the loop; its own does.
    CHECK(placesIn({ Nop, Loop, Void, Nop, End }, { { .begin = 1, .end = 2 } }, 2) == Found { { 0, 2 } });
    CHECK(placesIn({ Nop, Loop, Void, Nop, End }, { { .begin = 1, .end = 5 } }, 2) == Found { { 0, 4 } });
}

TEST_CASE("PathCover.knowsEveryInstructionThatBranchesOrLeaves")
{
    // block; ref.null func; br_on_null 0; drop, the copy; end; the copy: whoever branches misses the first.
    CHECK(placesIn({ Block, Void, 0xD0, 0x70, 0xD5, 0, 0x1A, End, Nop },
                   { { .begin = 7, .end = 8 }, { .begin = 9, .end = 10 } })
          == Found { { 0, 7 }, { 0, 9 } });
    // block (result (ref func)); ref.null func; br_on_non_null 0; unreachable, the copy; end; drop, the copy
    CHECK(placesIn({ Block, 0x64, 0x70, 0xD0, 0x70, 0xD6, 0, Unreachable, End, 0x1A },
                   { { .begin = 8, .end = 9 }, { .begin = 10, .end = 11 } })
          == Found { { 0, 8 }, { 0, 10 } });
    // block (result anyref); ref.null any; br_on_cast 0 anyref anyref, or br_on_cast_fail; end, the copy;
    // drop, the copy
    for (auto const opcode: { uint8_t { 24 }, uint8_t { 25 } })
    {
        CAPTURE(opcode);
        CHECK(placesIn({ Block, 0x6E, 0xD0, 0x6E, 0xFB, opcode, 3, 0, 0x6E, 0x6E, End, 0x1A },
                       { { .begin = 11, .end = 12 }, { .begin = 12, .end = 13 } })
              == Found { { 0, 11 }, { 0, 12 } });
    }
    // block; const; if; what leaves the function; end; the copy; end; the copy: only the first can be missed
    // by nobody that goes on.
    for (auto const& leaving: std::vector<Bytes> { { 0x12, 0 },              // return_call
                                                   { Const, 0, 0x13, 0, 0 }, // return_call_indirect
                                                   { 0xD0, 0, 0x15, 0 },     // ref.null 0; return_call_ref
                                                   { 0x08, 0 },              // throw
                                                   { 0xD0, 0x69, 0x0A },     // ref.null exn; throw_ref
                                                   { Return },
                                                   { Unreachable } })
    {
        CAPTURE(leaving);
        // const; if; the leaving; else; the copy; end; the copy: not missed, as the first arm does not go on.
        auto body = Bytes { Const, 0, If, Void };
        body.insert(body.end(), leaving.begin(), leaving.end());
        body.push_back(Else);
        auto const copy = static_cast<uint32_t>(body.size()) + 1;
        for (auto const byte: { Nop, End, Nop })
            body.push_back(byte);
        CHECK(placesIn(body, { { .begin = copy, .end = copy + 1 }, { .begin = copy + 2, .end = copy + 3 } })
              == Found { { 0, copy } });
    }
}

TEST_CASE("PathCover.takesAPlaceForEachCopyThatCanBeReachedByItself")
{
    // block; const; br_if 0; [copy]; end; [copy]
    CHECK(placesIn({ Block, Void, Const, 0, BrIf, 0, Nop, End, Nop },
                   { { .begin = 7, .end = 8 }, { .begin = 9, .end = 10 } })
          == Found { { 0, 7 }, { 0, 9 } });
    // The same without the branch, and with one behind the copy.
    CHECK(placesIn({ Block, Void, Nop, End, Nop }, { { .begin = 3, .end = 4 }, { .begin = 5, .end = 6 } })
          == Found { { 0, 3 } });
    CHECK(placesIn({ Block, Void, Nop, Const, 0, BrIf, 0, End, Nop },
                   { { .begin = 3, .end = 4 }, { .begin = 9, .end = 10 } })
          == Found { { 0, 3 } });
    // Both arms of an if, and behind them.
    CHECK(placesIn({ Const, 0, If, Void, Nop, Else, Nop, End, Nop },
                   { { .begin = 5, .end = 6 }, { .begin = 7, .end = 8 }, { .begin = 9, .end = 10 } })
          == Found { { 0, 5 }, { 0, 7 } });
    // An if without an else can be passed by.
    CHECK(placesIn({ Const, 0, If, Void, Nop, End, Nop },
                   { { .begin = 5, .end = 6 }, { .begin = 7, .end = 8 } })
          == Found { { 0, 5 }, { 0, 7 } });
    // Two keys do not serve each other.
    CHECK(placesIn({ Nop, Nop }, { { .begin = 1, .end = 2, .key = 0 }, { .begin = 2, .end = 3, .key = 1 } })
          == Found { { 0, 1 }, { 1, 2 } });
}

TEST_CASE("PathCover.takesAPlaceWhereAWayEntersTheMiddle")
{
    // One piece of code around a block's end: whoever branches there skips its beginning.
    CHECK(placesIn({ Block, Void, Const, 0, BrIf, 0, Nop, End, Nop, Nop }, { { .begin = 7, .end = 11 } })
          == Found { { 0, 7 }, { 0, 9 } });
    // The way past the end instruction itself is not the way over it.
    CHECK(placesIn({ Block, Void, Const, 0, BrIf, 0, Nop, End, Nop }, { { .begin = 8, .end = 10 } })
          == Found { { 0, 8 }, { 0, 9 } });
}

TEST_CASE("PathCover.leavesOutCodeThatIsNeverReached")
{
    CHECK(placesIn({ Return, Nop, Nop }, { { .begin = 2, .end = 4 } }).empty());
    CHECK(placesIn({ Block, Void, Br, 0, Nop, End, Nop },
                   { { .begin = 5, .end = 6 }, { .begin = 7, .end = 8 } })
          == Found { { 0, 7 } });
    // Nothing leaves the block, but the debugger counts what is behind it as reachable, and so does this.
    CHECK(placesIn({ Block, Void, Unreachable, End, Nop }, { { .begin = 5, .end = 6 } })
          == Found { { 0, 5 } });
    // But where the key has a place, it needs none there: the end of a loop without optimisation.
    CHECK(placesIn({ Block, Void, Loop, Void, Nop, Const, 0, BrIf, 1, Br, 0, End, End, Nop },
                   { { .begin = 5, .end = 6 }, { .begin = 10, .end = 14 } })
          == Found { { 0, 5 } });
    // Not so in a block that is not reached itself.
    CHECK(placesIn({ Return, Block, Void, Unreachable, End, Nop }, { { .begin = 6, .end = 7 } }).empty());
}

TEST_CASE("PathCover.followsBranchesOutOfNestedBlocks")
{
    // block block block; const; br_table 0 1 default 2; end A end B end C.
    auto const table = Bytes { Block, Void, Block, Void, Block, Void, Const, 0,   BrTable, 2,
                               0,     1,    2,     End,  Nop,   End,  Nop,   End, Nop,     Nop };
    CHECK(placesIn(table,
                   { { .begin = 15, .end = 16 }, { .begin = 17, .end = 18 }, { .begin = 19, .end = 20 } })
          == Found { { 0, 15 }, { 0, 17 }, { 0, 19 } });
    // Without the default out of all of them, and without the middle one.
    auto once = table;
    once[11] = 0;
    once[12] = 0;
    CHECK(
        placesIn(once, { { .begin = 15, .end = 16 }, { .begin = 17, .end = 18 }, { .begin = 19, .end = 20 } })
        == Found { { 0, 15 } });
    // A branch to the function's own end leaves it.
    CHECK(placesIn({ Block, Void, Const, 0, BrIf, 1, Nop, End, Nop },
                   { { .begin = 7, .end = 8 }, { .begin = 9, .end = 10 } })
          == Found { { 0, 7 } });
}

TEST_CASE("PathCover.countsWithExceptionsAnywhere")
{
    // block; try_table (catch_all 0); [copy]; end; return; end; [copy]
    CHECK(placesIn({ Block, Void, TryTable, Void, 1, 2, 0, Nop, End, Return, End, Nop },
                   { { .begin = 8, .end = 9 }, { .begin = 12, .end = 13 } })
          == Found { { 0, 8 }, { 0, 12 } });
}

TEST_CASE("PathCover.movesPlacesOutOfThePrologue")
{
    // Code in the prologue, and code of the same key at its end.
    CHECK(placesIn({ Nop, Nop, Nop, Nop }, { { .begin = 0, .end = 2 }, { .begin = 4, .end = 5 } }, 3)
          == Found { { 0, 3 } });
    // Code without an instruction: the locals.
    CHECK(placesIn({ Nop, Nop, Nop }, { { .begin = 0, .end = 1 } }, 3) == Found { { 0, 3 } });
    CHECK(placesIn({ Nop, Nop, Nop }, { { .begin = 0, .end = 1 } }).empty());
    // Where the ways part before the end, it is there.
    CHECK(placesIn({ Nop, Const, 0, BrIf, 0, Nop, Nop }, { { .begin = 1, .end = 2 } }, 7)
          == Found { { 0, 4 } });
    // The end is dead code, but not what is behind it.
    CHECK(placesIn({ Block, Void, Nop, Br, 0, Nop, End, Nop }, { { .begin = 3, .end = 4 } }, 6)
          == Found { { 0, 4 } });
}

TEST_CASE("PathCover.looksAtNoMoreThanItMay")
{
    auto const map = codeMapOf(moduleOf(std::vector<Bytes> { nops(100) }));
    auto const begin = map.bodyOf(0).value().begin;
    auto code = std::vector<CodeToCover> {};
    for (auto const key: std::views::iota(0U, 64U))
        code.push_back(
            { .range = { .begin = begin + 1 + key, .end = begin + 2 + key }, .key = key, .run = key });
    auto const function = map.codeOf(0).value();
    // Two walks, the second for the last key alone; each ends behind its code.
    auto budget = uint64_t { 1000 };
    auto const places = placesOnEveryWay(function, code, 0, budget);
    REQUIRE(places.has_value());
    CHECK(places->size() == 64);
    CHECK(budget >= 1000 - (2 * 65));
    auto exact = 1000 - budget;
    CHECK(placesOnEveryWay(function, code, 0, exact).has_value());
    CHECK(exact == 0);
    auto tooFew = 1000 - budget - 1;
    CHECK_FALSE(placesOnEveryWay(function, code, 0, tooFew).has_value());
}

// The promise itself: whatever way runs over a key's code passes one of the key's places.

namespace
{

/// A function of random control flow, which knows how it runs: it is written and run from the same tree, and
/// nothing here looks at the walk.
class RandomFunction
{
  public:
    explicit RandomFunction(uint32_t seed): _random { seed }
    {
        // The count of locals comes first.
        _root = sequence(0, 0);
        write(_root);
    }

    [[nodiscard]] Bytes const& body() const noexcept { return _bytes; }

    /// The bytes of the body at which instructions begin, by rising byte.
    [[nodiscard]] std::vector<uint32_t> const& instructions() const noexcept { return _instructions; }

    /// Runs it once, any way.
    /// @return The bytes of the instructions run, in their order; it stops after some thousand.
    [[nodiscard]] std::vector<uint32_t> run()
    {
        _run.clear();
        static_cast<void>(run(_root));
        return _run;
    }

    /// A random number below @p bound.
    [[nodiscard]] uint32_t below(uint32_t bound) { return static_cast<uint32_t>(_random() % bound); }

  private:
    enum class Kind : uint8_t
    {
        Plain,
        Block,
        Loop,
        If,
        IfElse,
        Try,
        Br,
        BrIf,
        BrTable,
        Return,
        Unreachable,
        Throw, ///< A call of a function that may throw.
        Sequence,
    };

    struct Node
    {
        Kind kind = Kind::Plain;
        std::vector<Node> children {};
        std::vector<uint32_t> labels {}; ///< Of branches, and what a Try catches with.
        uint32_t at = 0;                 ///< The byte of its instruction; for an if, that of the `if`.
        uint32_t condition = 0;          ///< That of the constant before it.
        uint32_t otherwise = 0;          ///< That of its else.
        uint32_t end = 0;                ///< That of its end.
    };

    /// How control leaves a node: a label's depth from there, or one of these.
    static constexpr auto Falls = int64_t { -1 };
    static constexpr auto Leaves = int64_t { -2 };
    static constexpr auto Throws = int64_t { -3 };

    [[nodiscard]] Node sequence(uint32_t depth, uint32_t labels)
    {
        auto node = Node { .kind = Kind::Sequence };
        for ([[maybe_unused]] auto const index: std::views::iota(0U, 1 + below(5)))
            node.children.push_back(statement(depth, labels));
        return node;
    }

    [[nodiscard]] Node statement(uint32_t depth, uint32_t labels)
    {
        auto const choice = below(depth < 5 ? 24 : 9);
        auto node = Node {};
        auto const branch = [&](Kind kind) {
            node.kind = labels == 0 ? Kind::Plain : kind;
            for ([[maybe_unused]] auto const index:
                 std::views::iota(0U, kind == Kind::BrTable ? 1 + below(3) : 1))
                node.labels.push_back(labels == 0 ? 0 : below(labels));
        };
        auto const nest = [&](Kind kind) {
            node.kind = kind;
            if (kind == Kind::Try)
                node.labels.push_back(labels == 0 ? 0 : below(labels));
            node.children.push_back(sequence(depth + 1, labels + 1));
            if (kind == Kind::IfElse)
                node.children.push_back(sequence(depth + 1, labels + 1));
        };
        switch (choice)
        {
            case 4: branch(Kind::BrIf); break;
            case 5: branch(Kind::BrTable); break;
            case 6: branch(below(3) == 0 ? Kind::Br : Kind::BrIf); break;
            case 7: node.kind = Kind::Throw; break;
            case 8:
                if (below(4) == 0)
                    node.kind = below(2) == 0 ? Kind::Return : Kind::Unreachable;
                break;
            case 9:
            case 10:
            case 11: nest(Kind::Block); break;
            case 12:
            case 13:
            case 14: nest(Kind::Loop); break;
            case 15:
            case 16: nest(Kind::If); break;
            case 17:
            case 18: nest(Kind::IfElse); break;
            case 19:
            case 20: nest(labels == 0 ? Kind::Block : Kind::Try); break;
            default: break;
        }
        return node;
    }

    /// Writes an instruction.
    /// @return Its byte in the body, before which is the count of locals.
    uint32_t emit(std::initializer_list<uint8_t> bytes)
    {
        auto const at = static_cast<uint32_t>(_bytes.size()) + 1;
        _instructions.push_back(at);
        _bytes.insert(_bytes.end(), bytes);
        return at;
    }

    void write(Node& node)
    {
        auto const label = node.labels.empty() ? uint8_t { 0 } : static_cast<uint8_t>(node.labels.front());
        auto const writeChild = [&] {
            write(node.children.front());
            node.end = emit({ End });
        };
        switch (node.kind)
        {
            case Kind::Plain: node.at = below(3) == 0 ? emit({ Call, 1 }) : emit({ Nop }); break;
            case Kind::Sequence:
                std::ranges::for_each(node.children, [this](Node& child) { write(child); });
                break;
            case Kind::Block:
                node.at = emit({ Block, Void });
                writeChild();
                break;
            case Kind::Loop:
                node.at = emit({ Loop, Void });
                writeChild();
                break;
            case Kind::If:
                node.condition = emit({ Const, 0 });
                node.at = emit({ If, Void });
                writeChild();
                break;
            case Kind::IfElse:
                node.condition = emit({ Const, 0 });
                node.at = emit({ If, Void });
                write(node.children.front());
                node.otherwise = emit({ Else });
                write(node.children.back());
                node.end = emit({ End });
                break;
            case Kind::Try:
                node.at = emit({ TryTable, Void, 1, 2, label });
                writeChild();
                break;
            case Kind::Br: node.at = emit({ Br, label }); break;
            case Kind::BrIf:
                node.condition = emit({ Const, 0 });
                node.at = emit({ BrIf, label });
                break;
            case Kind::BrTable: {
                node.condition = emit({ Const, 0 });
                node.at = emit({ BrTable, static_cast<uint8_t>(node.labels.size() - 1) });
                for (auto const each: node.labels)
                    _bytes.push_back(static_cast<uint8_t>(each));
                break;
            }
            case Kind::Return: node.at = emit({ Return }); break;
            case Kind::Unreachable: node.at = emit({ Unreachable }); break;
            case Kind::Throw: node.at = emit({ 0x10, 1 }); break;
        }
    }

    /// Runs a node.
    /// @return How control leaves it.
    [[nodiscard]] int64_t run(Node const& node)
    {
        constexpr auto Longest = std::size_t { 3000 };
        if (_run.size() > Longest)
            return Leaves;
        if (node.condition != 0)
            _run.push_back(node.condition);
        if (node.kind != Kind::Sequence)
            _run.push_back(node.at);
        switch (node.kind)
        {
            case Kind::Plain: return Falls;
            case Kind::Sequence:
                for (auto const& child: node.children)
                    if (auto const exit = run(child); exit != Falls)
                        return exit;
                return Falls;
            case Kind::Block: return leave(run(node.children.front()), node);
            case Kind::Loop:
                while (true)
                {
                    auto const exit = run(node.children.front());
                    if (exit != 0)
                        return leave(exit, node);
                }
            case Kind::If: return below(2) == 0 ? Falls : leave(run(node.children.front()), node);
            case Kind::IfElse: {
                if (below(2) == 0)
                    return leave(run(node.children.back()), node);
                auto const exit = run(node.children.front());
                if (exit != Falls)
                    return leave(exit, node);
                _run.push_back(node.otherwise);
                return Falls;
            }
            case Kind::Try: {
                auto const exit = run(node.children.front());
                return exit == Throws ? int64_t { node.labels.front() } : leave(exit, node);
            }
            case Kind::Br: return node.labels.front();
            case Kind::BrIf: return below(2) == 0 ? Falls : int64_t { node.labels.front() };
            case Kind::BrTable: return node.labels[below(static_cast<uint32_t>(node.labels.size()))];
            case Kind::Return:
            case Kind::Unreachable: return Leaves;
            case Kind::Throw: return below(3) == 0 ? Throws : Falls;
        }
        return Leaves;
    }

    /// How control leaves a block whose content it leaves by @p exit.
    [[nodiscard]] int64_t leave(int64_t exit, Node const& node)
    {
        if (exit == Falls)
            _run.push_back(node.end);
        if (exit < 0)
            return exit;
        return exit - 1; // 0, the block's own label, becomes Falls.
    }

    std::mt19937 _random;
    Node _root;
    Bytes _bytes;
    std::vector<uint32_t> _instructions;
    std::vector<uint32_t> _run;
};

/// Neighbouring instructions of one key.
struct RandomRun
{
    uint32_t key = 0;
    uint32_t begin = 0;
    uint32_t end = 0;
    std::set<uint32_t> columns {}; ///< Of its statements.
    std::set<uint32_t> calls {};   ///< The columns of its calls, the only work there is.
};

/// The key of an instruction that is no code to cover: one more than the last of the others.
constexpr auto NoKey = uint32_t { 4 };

/// A random function, code of it to cover, and the places that were found.
struct RandomCase
{
    RandomFunction function;
    uint32_t setUpEnd = 0;                    ///< The end of the prologue; 0 without one.
    std::vector<uint32_t> keys {};            ///< Of each instruction, or NoKey.
    std::vector<RandomRun> runs {};           ///< The code.
    std::vector<std::set<uint32_t>> stops {}; ///< By key, as bytes of the body.

    explicit RandomCase(uint32_t seed): function { seed }
    {
        // Some instructions get a key, neighbours often the same.
        auto key = NoKey;
        for ([[maybe_unused]] auto const at: function.instructions())
        {
            if (function.below(3) == 0)
                key = function.below(NoKey + 3);
            keys.push_back(std::min(key, NoKey));
        }
        if (function.below(4) == 0)
            setUpEnd = function.instructions()[function.below(
                static_cast<uint32_t>(std::min(function.instructions().size(), std::size_t { 5 })))];
        // A call in the prologue would be one that may throw.
        if (std::ranges::any_of(function.instructions(), [this](uint32_t at) {
                return at < setUpEnd && function.body()[at - 1] == 0x10;
            }))
            setUpEnd = 0;
        findPlaces();
    }

    /// The key of the instruction at a byte.
    [[nodiscard]] uint32_t keyAt(uint32_t at) const
    {
        auto const found = std::ranges::lower_bound(function.instructions(), at);
        return keys[static_cast<std::size_t>(found - function.instructions().begin())];
    }

    /// The first instruction of a way from @p at on that opens no block, whose place is the one behind.
    [[nodiscard]] auto insideOf(std::vector<uint32_t> const& way,
                                std::vector<uint32_t>::const_iterator at) const
    {
        return std::ranges::find_if_not(at, way.end(), [this](uint32_t each) {
            auto const opcode = function.body()[each - 1];
            return opcode == Block || opcode == Loop || opcode == TryTable;
        });
    }

  private:
    void findPlaces()
    {
        // Function 1 is what function 0 calls.
        auto const map = codeMapOf(moduleOf(std::vector<Bytes> { function.body(), Bytes {} }));
        auto const begin = map.bodyOf(0).value().begin;
        // Neighbours of one key are a run, and most columns are known.
        auto code = std::vector<CodeToCover> {};
        for (auto const& [index, at]: core::views::enumerate(function.instructions()))
        {
            if (keys[index] == NoKey)
                continue;
            auto const isNew = index == 0 || keys[index - 1] != keys[index];
            if (isNew)
                runs.push_back({ .key = keys[index], .begin = at });
            auto const column = function.below(20) == 0 ? 0 : 1 + function.below(9);
            auto const part =
                isNew || function.below(3) == 0 ? StatementPart::Begins : StatementPart::Continues;
            if (part == StatementPart::Begins)
                runs.back().columns.insert(column);
            if (column != 0 && function.body()[at - 1] == Call)
                runs.back().calls.insert(column);
            runs.back().end = at + 1;
            code.push_back({ .range = { .begin = begin + at, .end = begin + at + 1 },
                             .key = keys[index],
                             .run = static_cast<uint32_t>(runs.size() - 1),
                             .column = column,
                             .part = part });
        }
        auto budget = Plenty;
        auto const places =
            placesOnEveryWay(map.codeOf(0).value().get(), code, setUpEnd == 0 ? 0 : begin + setUpEnd, budget);
        REQUIRE(places.has_value());
        stops.resize(NoKey);
        for (auto const& place: *places)
        {
            REQUIRE(map.ordinalOf({ .function = 0, .offset = place.offset }).has_value());
            stops[place.key].insert(place.offset - begin);
        }
    }
};

/// The inside of the innermost loop around each instruction, as bytes of the body; empty in none.
[[nodiscard]] std::map<uint32_t, std::pair<uint32_t, uint32_t>> loopsOf(RandomFunction const& function)
{
    auto result = std::map<uint32_t, std::pair<uint32_t, uint32_t>> {};
    auto open = std::vector<std::pair<uint8_t, uint32_t>> {}; // The opcode of each open block, and its byte.
    for (auto const at: function.instructions())
    {
        auto const opcode = function.body()[at - 1];
        if (opcode == End)
        {
            // What has no smaller loop yet has this one.
            if (!open.empty() && open.back().first == Loop)
                for (auto& [byte, loop]: result)
                    if (open.back().second < byte && loop.second == 0)
                        loop = { open.back().second + 1, at };
            if (!open.empty())
                open.pop_back();
        }
        result[at] = {};
        if (opcode == Block || opcode == Loop || opcode == If || opcode == TryTable)
            open.emplace_back(opcode, at);
    }
    return result;
}

/// The beginnings of the runs that are copies of one with a stop; with their keys.
[[nodiscard]] std::map<uint32_t, uint32_t> copiesWithPlaces(RandomCase const& random)
{
    auto const loops = loopsOf(random.function);
    auto const hasStop = [&random](uint32_t key, uint32_t begin, uint32_t end) {
        auto const stop = random.stops[key].lower_bound(begin);
        return stop != random.stops[key].end() && *stop < end;
    };
    auto const isShared = [](std::set<uint32_t> const& left, std::set<uint32_t> const& right) {
        return std::ranges::any_of(left, [&right](uint32_t each) { return right.contains(each); });
    };
    auto result = std::map<uint32_t, uint32_t> {};
    for (auto const& run: random.runs)
    {
        auto const [loopBegin, loopEnd] = loops.at(run.begin);
        auto const isIdleLoop = loopEnd != 0 && !hasStop(run.key, loopBegin, loopEnd);
        auto const isUnknown = std::ranges::any_of(random.runs, [&run](RandomRun const& other) {
            return other.key == run.key && other.columns.contains(0);
        });
        if (std::ranges::any_of(random.runs, [&](RandomRun const& other) {
                return other.key == run.key && other.begin != run.begin
                       && hasStop(run.key, other.begin, other.end)
                       && (2
                                   * std::ranges::count_if(
                                       other.calls,
                                       [&run](uint32_t each) { return run.calls.contains(each); })
                               > std::ssize(other.calls)
                           || (isIdleLoop && (isUnknown || isShared(run.columns, other.columns))));
            }))
            result.emplace(run.begin, run.key);
    }
    return result;
}

/// Each time a way enters a copy at its beginning, there is a stop.
/// @return How often it did.
[[nodiscard]] std::size_t checkCopies(RandomCase const& random,
                                      std::vector<uint32_t> const& way,
                                      std::map<uint32_t, uint32_t> const& copies)
{
    auto entered = std::size_t { 0 };
    for (auto const at: std::views::iota(way.begin(), way.end()))
    {
        auto const copy = copies.find(*at);
        if (copy == copies.end() || *at < random.setUpEnd)
            continue;
        auto const inside = random.insideOf(way, at);
        // The way was cut short.
        if (inside == way.end())
            break;
        auto const& stops = random.stops[copy->second];
        if (std::none_of(at, std::next(inside), [&stops](uint32_t each) { return stops.contains(each); }))
            FAIL(std::format("key {}: no stop at the copy at byte {}", copy->second, *at));
        ++entered;
    }
    return entered;
}

/// A way that comes to code of a key passes one of its places, before it or there.
/// @return Whether it comes to such code.
[[nodiscard]] bool checkKey(RandomCase const& random, std::vector<uint32_t> const& way, uint32_t key)
{
    auto const first = std::ranges::find_if(way, [&](uint32_t at) { return random.keyAt(at) == key; });
    if (first == way.end())
        return false;
    // For code in the prologue it is on the rest of the way.
    auto const inside = random.insideOf(way, first);
    if (inside == way.end())
        return false;
    auto const last = *first < random.setUpEnd ? way.end() : std::next(inside);
    if (std::none_of(way.begin(), last, [&](uint32_t at) { return random.stops[key].contains(at); }))
        FAIL(std::format("key {} at byte {} without a place before it", key, *first));
    return true;
}

} // namespace

TEST_CASE("PathCover.everyWayOverTheCodePassesAPlace")
{
    auto covered = std::ptrdiff_t { 0 };
    auto severalPlaces = std::ptrdiff_t { 0 };
    auto entered = std::size_t { 0 };
    for (auto const seed: std::views::iota(0U, 1000U))
    {
        CAPTURE(seed);
        auto random = RandomCase { seed };
        severalPlaces +=
            std::ranges::count_if(random.stops, [](auto const& each) { return each.size() > 1; });
        auto const copies = copiesWithPlaces(random);
        for ([[maybe_unused]] auto const round: std::views::iota(0, 30))
        {
            auto const way = random.function.run();
            entered += checkCopies(random, way, copies);
            covered += std::ranges::count_if(std::views::iota(0U, NoKey),
                                             [&](uint32_t key) { return checkKey(random, way, key); });
        }
    }
    CHECK(covered > 30'000);
    CHECK(severalPlaces > 500);
    CHECK(entered > 30'000);
}
