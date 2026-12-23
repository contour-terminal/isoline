// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/SourceFiles.hpp>
#include <isoline/symbols/testing/FakeStack.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

// The logical stack at every instruction of every debug guest, and the places of every function's name,
// against what llvm-dwarfdump's record of the guest says of its functions, inlined calls and rows.

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
using isoline::symbols::detail::normalizedPath;
using isoline::symbols::detail::withoutArguments;
namespace debug = isoline::debug;
namespace dwarf = isoline::dwarf;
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

/// A function or an inlined call of a record.
struct Code
{
    std::string name {};             ///< Its own name, without what it is in.
    uint64_t caller = 0;             ///< The entry it is inlined in; 0 for a function.
    std::string call {};             ///< Where it is called, `file:line:column`.
    std::set<uint64_t> addresses {}; ///< Its code, byte by byte.
};

/// The functions and calls of a record with code, by their entries.
[[nodiscard]] std::map<uint64_t, Code> codeIn(json::Value const& record)
{
    auto result = std::map<uint64_t, Code> {};
    for (auto const* const kind: { "functions", "inlined" })
        for (auto const& row: arrayIn(record[kind]))
        {
            auto const name = row["name"].asString();
            auto code = Code { .name = std::string { name.value_or("") } };
            if (std::string_view { kind } == "inlined")
            {
                code.caller = numberIn(row["caller"]);
                // A compiler that merged several calls gives none a line.
                if (numberIn(row["callLine"]) != 0)
                    code.call = std::format("{}:{}:{}",
                                            normalizedPath(*row["callFile"].asString()),
                                            numberIn(row["callLine"]),
                                            numberIn(row["callColumn"]));
            }
            if (row["ranges"].asArray() != nullptr)
                for (auto const& range: arrayIn(row["ranges"]))
                    for (auto const address:
                         std::views::iota(numberIn(arrayIn(range)[0]), numberIn(arrayIn(range)[1])))
                        code.addresses.insert(address);
            if (!code.addresses.empty())
                result.emplace(numberIn(row["offset"]), std::move(code));
        }
    return result;
}

/// Where the code at each row's address begins to be of a position; an empty one for no line.
[[nodiscard]] std::map<uint64_t, std::string> positionsIn(json::Value const& record)
{
    auto result = std::map<uint64_t, std::string> {};
    for (auto const& table: arrayIn(record["lines"]))
    {
        auto paths = std::map<uint64_t, std::string> {};
        for (auto const& file: arrayIn(table["files"]))
            paths.emplace(numberIn(arrayIn(file)[0]), normalizedPath(*arrayIn(file)[1].asString()));
        for (auto const& each: arrayIn(table["rows"]))
        {
            auto const& row = arrayIn(each);
            auto const isEnd = row[4].asString()->contains('e');
            auto const line = numberIn(row[2]);
            result.try_emplace(
                numberIn(row[0]),
                isEnd || line == 0
                    ? std::string {}
                    : std::format("{}:{}:{}", paths.at(numberIn(row[1])), line, numberIn(row[3])));
        }
    }
    return result;
}

/// Whether a frame's function is the one a record calls @p recorded, which has the compiler's inline
/// namespaces and all template arguments.
[[nodiscard]] bool isNamed(std::string_view function, std::string_view recorded)
{
    // One that has the linker's name alone has none in the record.
    if (recorded.empty())
        return !function.empty();
    auto const libraries = std::array { std::string { "std::__2" } };
    auto const wanted =
        isoline::symbols::detail::QualifiedName { isoline::symbols::detail::plainName(recorded, libraries) };
    auto const given = isoline::symbols::detail::QualifiedName { function };
    if (wanted.parts().empty() || given.parts().empty())
        return function == recorded;
    auto const& own = given.parts().back();
    // Arguments that equal the default ones are left out at the end.
    return own == wanted.parts().back()
           || (own.ends_with('>') && withoutArguments(own) == withoutArguments(wanted.parts().back())
               && wanted.parts().back().starts_with(own.substr(0, own.size() - 1)));
}

/// A frame's position as the functions above write it.
[[nodiscard]] std::string shown(std::optional<SourcePosition> const& position)
{
    return position.has_value() ? std::format("{}:{}:{}", position->path, position->line, position->column)
                                : std::string {};
}

/// The entries of the function @p entry and of the calls inlined in each other at an address, the function
/// first.
/// @param codes All functions and calls.
/// @param calls The calls inlined in each.
[[nodiscard]] std::vector<uint64_t> chainAt(std::map<uint64_t, Code> const& codes,
                                            std::map<uint64_t, std::vector<uint64_t>> const& calls,
                                            uint64_t entry,
                                            uint64_t address)
{
    auto chain = std::vector<uint64_t> { entry };
    auto inner = calls.find(entry);
    while (inner != calls.end())
    {
        auto const call = std::ranges::find_if(
            inner->second, [&](uint64_t each) { return codes.at(each).addresses.contains(address); });
        if (call == inner->second.end())
            break;
        chain.push_back(*call);
        inner = calls.find(*call);
    }
    return chain;
}

} // namespace

TEST_CASE("SymbolsOracle.stackAtEveryInstruction", "[oracle]")
{
    auto deepest = std::size_t { 0 };
    for (auto const& name: dwarf::testing::guestNames())
    {
        auto const record = json::read(dwarf::testing::readGuestFile(name + ".dwarfdump.json"));
        REQUIRE(record.has_value());
        auto const map = guestMap(name);
        auto const symbols = DwarfSymbols::create(map);
        REQUIRE(symbols.has_value());
        auto const codes = codeIn(*record);
        auto const positions = positionsIn(*record);
        auto calls = std::map<uint64_t, std::vector<uint64_t>> {};
        for (auto const& [entry, code]: codes)
            calls[code.caller].push_back(entry);
        // The ranges of a call are the same at each of its instructions.
        auto compared = std::set<uint64_t> {};
        for (auto const& [entry, function]: codes)
        {
            if (function.caller != 0)
                continue;
            auto const index =
                map.functionAt(map.codeSectionOffset() + static_cast<uint32_t>(*function.addresses.begin()));
            REQUIRE(index.has_value());
            // One stack with a frame at each instruction, in their order: one question for all.
            auto places = std::vector<std::optional<debug::CodeLocation>> {};
            for (auto const instruction: std::views::iota(0U, map.instructionCount(*index).value()))
                places.emplace_back(map.locationOf(*index, instruction).value());
            auto stack = FakeStack { places };
            auto const all = (*symbols)->stack(stack);
            for (auto const instruction: std::views::iota(0U, stack.count()))
            {
                auto const where = places[instruction].value();
                auto const address = uint64_t { where.offset } - map.codeSectionOffset();
                INFO(std::format("{}, {:#x} in {}", name, address, function.name));

                auto const expected = chainAt(codes, calls, entry, address);
                auto const frames =
                    std::ranges::equal_range(all, instruction, {}, &LogicalFrame::physicalFrame);
                REQUIRE(frames.size() == expected.size());
                deepest = std::max(deepest, frames.size());
                auto const behind = positions.upper_bound(address);
                REQUIRE(behind != positions.begin());
                auto position = std::prev(behind)->second;
                for (auto const [frame, call]: std::views::zip(frames, expected | std::views::reverse))
                {
                    auto const& code = codes.at(call);
                    if (shown(frame.position) != position)
                        FAIL_CHECK(std::format("{} at {}, not {} at {}",
                                               frame.function,
                                               shown(frame.position),
                                               code.name,
                                               position));
                    if (compared.insert(call).second)
                    {
                        INFO(std::format("{} for {}", frame.function, code.name));
                        CHECK(isNamed(frame.function, code.name));
                        auto addresses = std::set<uint64_t> {};
                        for (auto const& range: frame.ranges)
                            for (auto const offset: std::views::iota(range.begin, range.end))
                                addresses.insert(offset - map.codeSectionOffset());
                        // A function's frame has its whole body, padding of its size included.
                        if (call != entry)
                            CHECK(addresses == code.addresses);
                    }
                    position = code.call;
                }
            }
        }
    }
    CHECK(deepest == 3);
}

TEST_CASE("SymbolsOracle.placesOfEveryFunction", "[oracle]")
{
    for (auto const& name: dwarf::testing::guestNames())
    {
        auto const record = json::read(dwarf::testing::readGuestFile(name + ".dwarfdump.json"));
        REQUIRE(record.has_value());
        auto const map = guestMap(name);
        auto const symbols = DwarfSymbols::create(map);
        REQUIRE(symbols.has_value());

        // Each function with code has one place, in it; and each inlined copy.
        auto wanted = std::map<std::string, std::vector<std::set<uint64_t>>> {};
        for (auto const& [entry, code]: codeIn(*record))
            if (!code.name.empty())
                wanted[std::string { withoutArguments(code.name) }].push_back(code.addresses);
        for (auto& [function, codes]: wanted)
        {
            INFO(std::format("{} in {}", function, name));
            // Code that two units describe is there once.
            std::ranges::sort(codes);
            auto const repeated = std::ranges::unique(codes);
            codes.erase(repeated.begin(), repeated.end());
            auto const found = (*symbols)->placesOfFunction(function);
            REQUIRE(found.has_value());
            CHECK(found->places.size() == codes.size());
            for (auto const& addresses: codes)
                CHECK(std::ranges::count_if(found->places,
                                            [&](BreakpointPlace const& place) {
                                                return addresses.contains(place.location.offset
                                                                          - map.codeSectionOffset());
                                            })
                      == 1);
        }
        for (auto const& row: arrayIn((*record)["functions"]))
            if (row["dropped"].isTrue()
                && !wanted.contains(std::string { withoutArguments(*row["name"].asString()) }))
                CHECK_FALSE((*symbols)->placesOfFunction(*row["name"].asString()).has_value());
    }
}
