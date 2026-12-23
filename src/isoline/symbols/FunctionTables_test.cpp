// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/symbols/FunctionTables.hpp>
#include <isoline/symbols/LineIndex.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace dwarf = isoline::dwarf;

TEST_CASE("FunctionTables.namesTheUnitsThatMayDescribeAFunction")
{
    constexpr auto Budget = uint64_t { 1 } << 20U;
    auto made = MadeUp { { nops(10), nops(10), nops(10) } };
    auto const unit = [&made](uint64_t begin, uint64_t end) {
        made.unitOfCode({ "a.c" }, LineProgram {}, begin, end);
    };
    unit(made.at(0, 0), made.at(1, 12));  // 0: two functions.
    unit(made.at(1, 0), made.at(1, 12));  // 1: exactly one,
    unit(made.at(0, 0), made.at(0, 12));  // 2: and the one before it.
    unit(made.at(1, 1), made.at(1, 12));  // 3: one, but for its locals.
    unit(made.at(1, 0), made.at(1, 5));   // 4: a part of one.
    unit(0xffff'ff00, 0xffff'fff0);       // 5: code of no module.
    unit(0, made.at(1, 5));               // 6: up to the middle of one.
    made.unit({ "b.c" }, LineProgram {}); // 7: none.
    made.endUnit();
    made.builder().unit({ .version = 4 });
    made.builder().entry(3); // No line table.
    made.builder().abbreviation(9,
                                dwarf::Tag::CompileUnit,
                                dwarf::HasChildren::No,
                                { { .name = dwarf::At::StmtList, .form = dwarf::Form::SecOffset },
                                  { .name = dwarf::At::Ranges, .form = dwarf::Form::SecOffset } });
    made.builder().unit({ .version = 4 });
    made.builder().entry(9, dwarf::testing::Bytes {}.u32(0).u32(0)); // Ranges in a section that is not there.

    auto const candidatesWith = [&made](uint32_t function, dwarf::Limits const& limits, uint64_t budget) {
        auto const info = dwarf::DebugInfo::of(made.sections(), limits);
        REQUIRE(info.has_value());
        auto const lines = LineIndex::of(*info, made.map(), {}, Budget);
        REQUIRE(lines.has_value());
        return FunctionTables::of(*info, *lines, made.map(), budget)
            .transform([&](FunctionTables const& tables) {
                CHECK(tables.keptBytes() > 0);
                return tables.candidates(function, made.map().bodyOf(function).value());
            });
    };
    CHECK(candidatesWith(0, {}, Budget) == std::vector<uint32_t> { 2, 0, 6 });
    CHECK(candidatesWith(1, {}, Budget) == std::vector<uint32_t> { 1, 3, 0 });
    CHECK(candidatesWith(2, {}, Budget) == std::vector<uint32_t> {});

    auto const tooLarge = std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } };
    CHECK(candidatesWith(0, { .addressRanges = 6 }, Budget) == tooLarge);
    CHECK(candidatesWith(0, { .addressRanges = 7 }, Budget).has_value());
    CHECK(candidatesWith(0, {}, 20) == tooLarge);
}
