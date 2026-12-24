// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/binary/Opcode.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/detail/SourceFiles.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

// The places of every line of every debug guest, against what llvm-dwarfdump's record of the guest says of
// its rows, functions and inlined calls.

using namespace isoline::symbols;
using isoline::symbols::detail::normalizedPath;
namespace json = isoline::json;

namespace
{

/// The array in @p value (REQUIRE: it is one).
[[nodiscard]] json::Array const& arrayIn(json::Value const& value)
{
    REQUIRE(value.asArray() != nullptr);
    return *value.asArray();
}

/// The number in @p value (REQUIRE: it is one).
[[nodiscard]] uint64_t numberIn(json::Value const& value)
{
    REQUIRE(value.asUnsigned().has_value());
    return *value.asUnsigned();
}

/// Code from its first address up to its end.
using Range = std::pair<uint64_t, uint64_t>;

/// A function or an inlined call of a record.
struct Code
{
    uint64_t entry = 0;   ///< Its place in .debug_info.
    Range range {};       ///< One of its ranges.
    std::size_t size = 0; ///< The bytes of all its ranges, which are fewer the deeper a call is inlined.
};

/// The code of the rows of @p list, functions or inlined calls; those without code are left out.
[[nodiscard]] std::vector<Code> codeIn(json::Value const& list)
{
    auto result = std::vector<Code> {};
    for (auto const& row: arrayIn(list))
    {
        if (row["ranges"].asArray() == nullptr)
            continue;
        auto ranges = std::vector<Range> {};
        auto size = std::size_t { 0 };
        for (auto const& range: arrayIn(row["ranges"]))
        {
            ranges.emplace_back(numberIn(arrayIn(range)[0]), numberIn(arrayIn(range)[1]));
            size += ranges.back().second - ranges.back().first;
        }
        for (auto const& range: ranges)
            result.push_back({ .entry = numberIn(row["offset"]), .range = range, .size = size });
    }
    return result;
}

/// The places the record gives a line: the lowest address in each function and in each inlined copy, of the
/// rows that begin a statement, or, in an inlined copy without one, of all.
using Expected = std::map<std::pair<std::string, uint64_t>, std::set<uint64_t>>;

/// The first instruction from @p where on that opens no block: a branch back to a loop goes behind the
/// `loop`, and code within a try_table is where an exception is caught.
[[nodiscard]] uint32_t insideOf(isoline::debug::CodeMap const& map, uint32_t where)
{
    auto const function = map.codeOf(map.functionAt(where).value()).value();
    auto const& offsets = function.get().instructionOffsets;
    auto index = static_cast<std::size_t>(std::ranges::find(offsets, where) - offsets.begin());
    using enum isoline::binary::Opcode;
    while (std::ranges::contains(std::array { Block, Loop, TryTable }, function.get().body[index].opcode))
        ++index;
    return offsets[index];
}

/// A row of a table.
struct Row
{
    uint64_t address = 0;
    uint64_t file = 0;
    uint64_t line = 0;
    std::string flags;
};

/// Where the lines of a function begin.
/// @param sequence Its rows, with the one that ends them.
/// @param callAt Gives the entry of the innermost inlined call at an address; 0 for none.
/// @return A row of each line and copy, with the address of the place.
[[nodiscard]] std::vector<std::pair<Row, uint64_t>> beginningsIn(
    std::vector<Row> const& sequence, std::function<uint64_t(uint64_t)> const& callAt)
{
    auto mark =
        std::ranges::find_if(sequence, [](Row const& candidate) { return candidate.flags.contains('p'); });
    if (mark == sequence.end())
        mark = sequence.begin() + (sequence.size() > 2 ? 1 : 0);
    auto rows = std::vector<std::vector<Row>::const_iterator> {};
    for (auto const row: std::views::iota(sequence.begin(), sequence.end()))
        if (!row->flags.contains('e') && row->line != 0)
            rows.push_back(row);
    // First the rows that begin a statement; then those of inlined copies, which count if there was none.
    std::ranges::stable_partition(rows, [](auto const& row) { return row->flags.contains('s'); });
    auto seen = std::set<std::tuple<uint64_t, uint64_t, uint64_t>> {};
    auto result = std::vector<std::pair<Row, uint64_t>> {};
    for (auto begin: rows)
    {
        auto const call = callAt(begin->address);
        if ((call == 0 && !begin->flags.contains('s'))
            || !seen.emplace(begin->file, begin->line, call).second)
            continue;
        // An inlined copy that goes on with the line of another one begins before its first statement.
        while (call != 0 && begin != sequence.begin() && std::prev(begin)->line == begin->line
               && std::prev(begin)->file == begin->file && callAt(std::prev(begin)->address) == call)
            --begin;
        result.emplace_back(*begin, std::max(begin->address, mark->address));
    }
    return result;
}

/// The places of every line of a record.
[[nodiscard]] Expected expectedOf(json::Value const& record)
{
    auto const inlined = codeIn(record["inlined"]);
    // The entry of the innermost call at an address, the last one written of calls alike; 0 for none.
    auto const callAt = [&inlined](uint64_t address) {
        auto innermost = Code { .size = std::numeric_limits<std::size_t>::max() };
        for (auto const& code: inlined)
            if (code.range.first <= address && address < code.range.second && code.size <= innermost.size)
                innermost = code;
        return innermost.entry;
    };

    auto expected = Expected {};
    auto described = std::set<uint64_t> {};
    for (auto const& table: arrayIn(record["lines"]))
    {
        auto paths = std::map<uint64_t, std::string> {};
        for (auto const& file: arrayIn(table["files"]))
            paths.emplace(numberIn(arrayIn(file)[0]), normalizedPath(*arrayIn(file)[1].asString()));

        auto sequence = std::vector<Row> {};
        for (auto const& each: arrayIn(table["rows"]))
        {
            auto const& row = arrayIn(each);
            auto const flags = std::string { *row[4].asString() };
            sequence.push_back({ numberIn(row[0]), numberIn(row[1]), numberIn(row[2]), flags });
            if (!flags.contains('e'))
                continue;
            // A sequence is a function; one of two units counts once.
            if (described.insert(sequence.front().address).second)
                for (auto const& [begun, address]: beginningsIn(sequence, callAt))
                    expected[{ paths.at(begun.file), begun.line }].insert(address);
            sequence.clear();
        }
    }
    return expected;
}

} // namespace

TEST_CASE("SymbolsOracle.placesOfEveryLine", "[oracle]")
{
    auto lineCount = 0;
    auto moreCount = 0;
    for (auto const& name: isoline::dwarf::testing::guestNames())
    {
        INFO(name);
        auto const record = json::read(isoline::dwarf::testing::readGuestFile(name + ".dwarfdump.json"));
        REQUIRE(record.has_value());
        auto const expected = expectedOf(*record);
        REQUIRE_FALSE(expected.empty());

        auto const map = testing::guestMap(name);
        auto const symbols = DwarfSymbols::create(map);
        REQUIRE(symbols.has_value());
        auto linesByFile = std::map<std::string, std::vector<uint32_t>> {};
        for (auto const& [line, addresses]: expected)
            linesByFile[line.first].push_back(static_cast<uint32_t>(line.second));

        for (auto const& path: (*symbols)->files())
        {
            INFO(path);
            auto const& lines = linesByFile[path];
            auto found = std::vector<uint32_t> {};
            auto const positions = (*symbols)->linesWithCode(path, 1, 1'000'000);
            REQUIRE(positions.has_value());
            for (auto const& position: *positions)
                found.push_back(position.line);
            CHECK(found == lines);

            for (auto const line: found)
            {
                INFO(line);
                auto const places = testing::placesOf(**symbols, path, line);
                REQUIRE(places.has_value());
                REQUIRE(places->position.line == line);
                // Where the debugger cannot stop at the address itself, it is the next stop.
                auto wanted = std::vector<uint32_t> {};
                for (auto const address: expected.at({ path, line }))
                {
                    auto const offset = static_cast<uint32_t>(address) + map.codeSectionOffset();
                    auto const where =
                        isoline::debug::CodeLocation { .function = map.functionAt(offset).value(),
                                                       .offset = offset };
                    auto const ordinal = map.ordinalOf(where);
                    if (ordinal.has_value())
                        wanted.push_back(offset);
                    else if (ordinal.error().nextStop.has_value())
                        wanted.push_back(ordinal.error().nextStop->offset);
                }
                auto given = std::vector<uint32_t> {};
                for (auto const& place: places->places)
                {
                    CHECK(map.functionAt(place.location.offset) == place.location.function);
                    given.push_back(place.location.offset);
                }
                // There may be more of them: where one is not passed on every way over the line. That they
                // are enough is what PathCover_test.cpp asks.
                std::ranges::sort(wanted);
                auto const repeated = std::ranges::unique(wanted);
                wanted.erase(repeated.begin(), repeated.end());
                // The place of a head, which is at the prologue's end, may be where a block begins; that of
                // the line's own code there is inside.
                CHECK(std::ranges::all_of(wanted, [&](uint32_t offset) {
                    return std::ranges::binary_search(given, offset)
                           || std::ranges::binary_search(given, insideOf(map, offset));
                }));
                ++lineCount;
                moreCount += name.contains("-o0-") && given.size() > wanted.size() ? 1 : 0;
            }
        }
    }
    // Without optimisation one place a copy is the rule.
    CHECK(lineCount > 1000);
    CHECK(moreCount < lineCount / 50);
}
