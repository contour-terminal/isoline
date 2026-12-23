// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>

#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Sections.hpp>

using namespace isoline::dwarf;

TEST_CASE("DwarfSections.everyNameLeadsToItsSection", "[dwarf]")
{
    for (auto const& row: SectionTable)
        CHECK(sectionOf(row.name) == row.section);
    CHECK(sectionOf(".debug_inf") == std::nullopt);
    CHECK(sectionOf("debug_info") == std::nullopt);
    CHECK(sectionOf("") == std::nullopt);
}

TEST_CASE("DwarfError.isDescribedWithItsPlace", "[dwarf]")
{
    CHECK(describe(Error { .code = ErrorCode::Truncated, .section = SectionId::Info, .offset = 31 })
          == "the data ends too early (.debug_info+0x1f)");
    CHECK(describe(Error { .code = ErrorCode::NoSection, .section = SectionId::StrOffsets, .offset = 0 })
          == "the section is missing (.debug_str_offsets+0x0)");
}

TEST_CASE("DwarfError.hasWordsForEachCode", "[dwarf]")
{
    for (auto const& row: ErrorTable)
        CHECK(messageOf(row.code) == row.message);
    CHECK(messageOf(ErrorCode::TooDeep) == "entries nested too deeply");
}
