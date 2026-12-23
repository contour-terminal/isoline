// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>

using namespace isoline::dwarf;
using namespace isoline::dwarf::testing;
namespace json = isoline::json;

namespace
{

/// The letters a record has for the flags of a row, in its order.
[[nodiscard]] std::string lettersOf(LineFlags flags)
{
    constexpr auto Letters = std::to_array<std::pair<LineFlags, char>>({
        { LineFlags::IsStatement, 's' },
        { LineFlags::BasicBlock, 'b' },
        { LineFlags::PrologueEnd, 'p' },
        { LineFlags::EpilogueBegin, 'x' },
        { LineFlags::EndSequence, 'e' },
    });
    auto text = std::string {};
    for (auto const& [flag, letter]: Letters)
        if (holds(flags, flag))
            text += letter;
    return text;
}

/// @p path without its steps `.`, which the records leave out.
[[nodiscard]] std::string withoutDots(std::string path)
{
    constexpr auto Step = std::string_view { "/./" };
    while (path.contains(Step))
        path.replace(path.find(Step), Step.size(), "/");
    return path;
}

/// The array in @p value (REQUIRE: it is one).
[[nodiscard]] json::Array const& arrayIn(json::Value const& value)
{
    REQUIRE(value.asArray() != nullptr);
    return *value.asArray();
}

} // namespace

TEST_CASE("DwarfOracle.lines", "[dwarf]")
{
    auto rowCount = std::size_t { 0 };
    for (auto const& name: guestNames())
    {
        INFO(name);
        auto const module = readGuestFile(name + ".wasm");
        auto const record = json::read(readGuestFile(name + ".dwarfdump.json"));
        REQUIRE(record.has_value());
        auto const info = DebugInfo::of(sectionsOf(module));
        REQUIRE(info.has_value());
        auto const& tables = arrayIn((*record)["lines"]);
        REQUIRE(tables.size() == info->units().size());
        for (auto const& [unit, expected]: std::views::zip(info->units(), tables))
        {
            auto const table = LineTable::of(unit);
            REQUIRE(table.has_value());

            auto const& files = arrayIn(expected["files"]);
            CHECK(files.size() == table->files().size());
            for (auto const& [file, inRecord]: std::views::zip(table->files(), files))
            {
                auto const& fields = arrayIn(inRecord);
                REQUIRE(fields.size() == 2);
                CHECK(fields[0].asInteger() == file.number);
                auto const path = table->pathOf(file);
                REQUIRE(path.has_value());
                CHECK(fields[1].asString() == withoutDots(*path));
            }

            // Compared one by one, so that a difference names its row.
            auto cursor = table->rows();
            for (auto const& row: arrayIn(expected["rows"]))
            {
                INFO("line " << row.position().line << " of the record");
                auto const found = cursor.next();
                REQUIRE((found.has_value() && found->has_value()));
                auto const& [address, file, line, column, flags] = **found;
                REQUIRE(json::Value { json::Array { address, file, line, column, lettersOf(flags) } } == row);
                ++rowCount;
            }
            auto const end = cursor.next();
            CHECK((end.has_value() && !end->has_value()));
        }
    }
    CHECK(rowCount > 1000);
}
