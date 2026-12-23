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
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/FunctionUnits.hpp>
#include <isoline/symbols/detail/LineIndex.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
using detail::FunctionUnits;
namespace dwarf = isoline::dwarf;

namespace
{

/// Enough for all that these tests read and keep.
constexpr auto Budget = uint64_t { 1 } << 20U;

} // namespace

TEST_CASE("FunctionUnits.namesTheUnitsThatMayDescribeAFunction")
{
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
    made.unit({ "b.c" }, LineProgram {}); // 7: it does not say.
    made.endUnit();
    made.builder().unit({ .version = 4 });
    made.builder().entry(3); // 8: nor does this one, which has no line table.
    made.builder().abbreviation(9,
                                dwarf::Tag::CompileUnit,
                                dwarf::HasChildren::No,
                                { { .name = dwarf::At::StmtList, .form = dwarf::Form::SecOffset },
                                  { .name = dwarf::At::Ranges, .form = dwarf::Form::SecOffset } });
    made.builder().unit({ .version = 4 });
    made.builder().entry(9,
                         dwarf::testing::Bytes {}.u32(0).u32(0)); // 9: ranges in a section that is not there.

    auto const candidatesWith = [&made](uint32_t function,
                                        dwarf::Limits const& limits = {},
                                        uint64_t memoryBudget = Budget,
                                        uint64_t readBudget = Budget) {
        auto const info = dwarf::DebugInfo::of(made.sections(), limits);
        REQUIRE(info.has_value());
        auto const units = FunctionUnits { *info, made.map(), memoryBudget, readBudget };
        CHECK(units.keptBytes() > 0);
        auto numbers = std::vector<uint32_t> {};
        for (auto const* const each: units.candidates(function))
            numbers.push_back(static_cast<uint32_t>(each - info->units().data()));
        return numbers;
    };
    // Whatever does not say which code it is of may be of any.
    using Numbers = std::vector<uint32_t>;
    CHECK(candidatesWith(0) == Numbers { 0, 2, 6, 7, 8, 9 });
    CHECK(candidatesWith(1) == Numbers { 0, 1, 3, 4, 6, 7, 8, 9 });
    CHECK(candidatesWith(2) == Numbers { 7, 8, 9 });

    // The same holds for units whose ranges are too many, or cost too much to read or to keep.
    CHECK(candidatesWith(2, { .addressRanges = 6 }) == Numbers { 6, 7, 8, 9 });
    CHECK(candidatesWith(2, {}, 80) == Numbers { 2, 3, 4, 5, 6, 7, 8, 9 });
    CHECK(candidatesWith(2, {}, Budget, 0) == Numbers { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 });
}
