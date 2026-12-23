// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/LineIndex.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
using detail::FunctionLines;
using detail::LineIndex;
using detail::prologueOf;
using detail::SourceRow;
namespace dwarf = isoline::dwarf;
using dwarf::LineFlags;
using isoline::debug::OffsetRange;

namespace
{

constexpr auto Budget = uint64_t { 1 } << 20U;
constexpr auto Statement = LineFlags::IsStatement;

/// Debug information that was opened (REQUIRE: it can be).
[[nodiscard]] dwarf::DebugInfo openedInfo(MadeUp& made)
{
    auto info = dwarf::DebugInfo::of(made.sections());
    REQUIRE(info.has_value());
    return *std::move(info);
}

} // namespace

TEST_CASE("LineIndex.givesTheRowsOfEachFunction")
{
    auto made = MadeUp { { nops(20), nops(20) } };
    auto program = LineProgram {};
    program.row(made.at(1, 1), 1, 7, Statement | LineFlags::PrologueEnd).end(made.at(1, 22));
    program.row(made.at(0, 0), 2, 3, Statement).row(made.at(0, 5), 1, 4, LineFlags::None).end(made.at(0, 22));
    made.unit({ "a.c", "b.c" }, program);
    auto const info = openedInfo(made);
    auto index = LineIndex::of(info, made.map(), {}, Budget);
    REQUIRE(index.has_value());
    CHECK(index->files().paths() == std::vector<std::string> { "/work/a.c", "/work/b.c" });
    CHECK(index->tableOf(info.units().front()) == 0);
    CHECK(index->unitOf(0) == &info.units().front());
    CHECK_FALSE(index->firstFailure().has_value());

    auto readBudget = Budget;
    // Decoded, then as they were kept: the same.
    for (auto const round: { 0, 1 })
    {
        CAPTURE(round);
        CHECK((index->rowBytes() > 0) == (round > 0));
        auto functions = std::vector<uint32_t> {};
        auto rows = std::vector<SourceRow> {};
        auto prologues = std::vector<std::optional<OffsetRange>> {};
        auto const read = index->visit(0, Budget, readBudget, [&](FunctionLines const& lines) {
            functions.push_back(lines.function);
            CHECK(lines.body == made.map().bodyOf(lines.function));
            rows.insert(rows.end(), lines.rows.begin(), lines.rows.end());
            prologues.push_back(prologueOf(lines));
        });
        CHECK(read.has_value());
        auto const first = made.map().bodyOf(0).value().begin;
        auto const second = made.map().bodyOf(1).value().begin;
        CHECK(functions == std::vector<uint32_t> { 1, 0 });
        CHECK(rows
              == std::vector<SourceRow> {
                  { .offset = second + 1, .file = 1, .line = 7, .flags = Statement | LineFlags::PrologueEnd },
                  { .offset = first, .file = 2, .line = 3, .flags = Statement },
                  { .offset = first + 5, .file = 1, .line = 4 },
              });
        CHECK(
            prologues
            == std::vector<std::optional<OffsetRange>> { OffsetRange { .begin = second, .end = second + 1 },
                                                         OffsetRange { .begin = first, .end = first + 5 } });
    }
    index->trim(0);
    CHECK(index->rowBytes() == 0);

    // Rows that may not be kept are given all the same.
    auto count = 0;
    auto const given = index->visit(0, 1, readBudget, [&count](FunctionLines const&) { ++count; });
    CHECK(given.has_value());
    CHECK(count == 2);
    CHECK(index->rowBytes() == 0);
    // Twice decoded, and not a byte for those kept.
    auto const size = (Budget - readBudget) / 2;
    CHECK(size > 0);
    CHECK(size < 200);

    auto exact = size;
    CHECK(index->visit(0, Budget, exact, [](FunctionLines const&) {}).has_value());
    CHECK(exact == 0);
    index->trim(0);
    auto tooLittle = size - 1;
    auto const stopped = index->visit(0, Budget, tooLittle, [](FunctionLines const&) {});
    REQUIRE_FALSE(stopped.has_value());
    CHECK(stopped.error().code == dwarf::ErrorCode::LimitReached);
    CHECK(tooLittle == 0);
    // What was not read to its end is not kept.
    CHECK(index->rowBytes() == 0);
}

TEST_CASE("LineIndex.hasNoPrologueForOneRow")
{
    auto const rows = std::vector<SourceRow> { { .offset = 5, .line = 1, .flags = Statement } };
    CHECK_FALSE(prologueOf({ .function = 0, .body = { .begin = 4, .end = 9 }, .rows = rows }).has_value());
}

TEST_CASE("LineIndex.sharesATableBetweenUnits")
{
    auto made = MadeUp { { nops(20) } };
    auto const table = made.unit({ "a.c" }, LineProgram {});
    made.unitWithTable(table);
    made.unit({ "b.c" }, LineProgram {});
    made.endUnit();
    // A unit without a table, one whose entries cannot be read, and one with a table outside the section.
    made.builder().unit({ .version = 4 });
    made.builder().entry(3);
    made.builder().unit({ .version = 4 });
    made.builder().entry(99);
    made.unitWithTable(100'000);
    auto const info = openedInfo(made);
    auto const index = LineIndex::of(info, made.map(), {}, Budget);
    REQUIRE(index.has_value());
    auto const units = info.units();
    CHECK(index->tableOf(units[0]) == 0);
    CHECK(index->tableOf(units[1]) == 0);
    CHECK(index->tableOf(units[2]) == 1);
    CHECK_FALSE(index->tableOf(units[3]).has_value());
    CHECK_FALSE(index->tableOf(units[4]).has_value());
    CHECK_FALSE(index->tableOf(units[5]).has_value());
    CHECK(index->unitOf(0) == nullptr);
    CHECK(index->unitOf(1) == &units[2]);
    // The shared table's file counts once.
    CHECK(index->files().find("a.c").value().uses.size() == 1);
    REQUIRE(index->firstFailure().has_value());
    CHECK(index->firstFailure()->code == dwarf::ErrorCode::BadAbbreviation);
}

TEST_CASE("LineIndex.leavesOutFilesWithoutAKnownPath")
{
    auto made = MadeUp { { nops(20) } };
    auto const tooLong = std::string(5000, 'x');
    made.unit({ "a.c", tooLong, "b.c", tooLong }, LineProgram {});
    auto const info = openedInfo(made);
    auto const index = LineIndex::of(info, made.map(), {}, Budget);
    REQUIRE(index.has_value());
    CHECK(index->files().paths() == std::vector<std::string> { "/work/a.c", "/work/b.c" });
    REQUIRE(index->firstFailure().has_value());
    CHECK(index->firstFailure()->code == dwarf::ErrorCode::LimitReached);
}

TEST_CASE("LineIndex.leavesOutAFileInAnUnknownDirectory")
{
    auto made = MadeUp { { nops(20) } };
    made.unitWithTable(lineTable(made.builder(), std::vector<std::string_view> { "a.c" }, LineProgram {}, 9));
    auto const info = openedInfo(made);
    auto const index = LineIndex::of(info, made.map(), {}, Budget);
    REQUIRE(index.has_value());
    // Its name alone may be that of another file.
    CHECK(index->files().paths().empty());
    CHECK(index->firstFailure().value().code == dwarf::ErrorCode::BadOffset);
}

TEST_CASE("LineIndex.refusesAttributesOfAnotherKind")
{
    // The place of the line table as a string: neither a table nor an entry that cannot be read.
    auto made = MadeUp { { nops(20) } };
    made.builder().abbreviation(9,
                                dwarf::Tag::CompileUnit,
                                dwarf::HasChildren::No,
                                { { .name = dwarf::At::StmtList, .form = dwarf::Form::String } });
    made.builder().abbreviation(10,
                                dwarf::Tag::CompileUnit,
                                dwarf::HasChildren::No,
                                { { .name = dwarf::At::Name, .form = dwarf::Form { 0x77 } },
                                  { .name = dwarf::At::StmtList, .form = dwarf::Form::SecOffset } });
    for (auto const code: { 9U, 10U })
    {
        made.builder().unit({ .version = 4 });
        made.builder().entry(code, dwarf::testing::Bytes {}.string("x"));
    }
    auto const info = openedInfo(made);
    auto const index = LineIndex::of(info, made.map(), {}, Budget);
    REQUIRE(index.has_value());
    CHECK(index->files().paths().empty());
    CHECK(index->firstFailure().value().code == dwarf::ErrorCode::BadForm);
    for (auto const& unit: info.units())
        CHECK_FALSE(index->tableOf(unit).has_value());
}

TEST_CASE("LineIndex.staysWithinTheMemoryBudget")
{
    auto made = MadeUp { { nops(20) } };
    for ([[maybe_unused]] auto const unit: std::views::iota(0, 3000))
        made.unit({ "a.c" }, LineProgram {});
    auto const info = openedInfo(made);
    auto const all = LineIndex::of(info, made.map(), {}, 4 * Budget);
    REQUIRE(all.has_value());
    auto const tooLarge = SymbolError { .code = SymbolErrorCode::TooLarge };
    // Too little for the tables alone; for them with the units; and by a byte.
    for (auto const budget: { all->fixedBytes() / 4,
                              info.keptBytes() + (all->fixedBytes() / 4),
                              info.keptBytes() + all->fixedBytes() - 1 })
    {
        auto const index = LineIndex::of(info, made.map(), {}, budget);
        REQUIRE_FALSE(index.has_value());
        CHECK(index.error() == tooLarge);
    }
    CHECK(LineIndex::of(info, made.map(), {}, info.keptBytes() + all->fixedBytes()).has_value());

    // Where the units take too much, it stops on the way and not behind all of them.
    auto const fresh = openedInfo(made);
    auto const before = fresh.counters()[dwarf::SectionId::Info];
    CHECK_FALSE(LineIndex::of(fresh, made.map(), {}, fresh.keptBytes()).has_value());
    auto const stopped = fresh.counters()[dwarf::SectionId::Info] - before;
    CHECK(LineIndex::of(fresh, made.map(), {}, 4 * Budget).has_value());
    CHECK(stopped < (fresh.counters()[dwarf::SectionId::Info] - before - stopped) / 2);
}
