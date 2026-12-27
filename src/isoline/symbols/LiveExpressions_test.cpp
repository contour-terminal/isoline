// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <numeric>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/PausedGuestStack.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>

// Expressions in running guests, as a person writes them for a breakpoint or a watch.

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace debug = isoline::debug;

namespace
{

struct WatchRow
{
    std::string_view text;
    std::string_view result;   ///< The result's text, or the error.
    std::string_view doubt {}; ///< A part of the reason why it is not certain; empty where it is.
};

/// Evaluates expressions at the first stop at a line.
/// @param line What the line has in it.
void checkAt(std::string_view guest,
             std::string_view source,
             std::string_view line,
             std::vector<WatchRow> const& rows)
{
    auto live = LiveGuest { guest };
    live.breakAtLineWith(source, line);
    auto stops = 0;
    live.onStopped = [&](debug::PausedGuest& paused) {
        if (stops++ > 0)
            return debug::Resume {};
        auto physical = PausedGuestStack { paused, live.module() };
        auto const frame = live.symbols().stack(physical).front();
        CHECK(live.symbols().languageOf(frame) == SourceLanguage::C);
        CHECK(live.symbols().languageOf({}) == SourceLanguage::Unknown);
        for (auto const& row: rows)
        {
            INFO("expression: " << row.text);
            auto const expression = Expression::parse(row.text);
            REQUIRE(expression.has_value());
            auto const result =
                expression->evaluate(live.symbols(), frame, physical.guest(frame.physicalFrame));
            CHECK((result ? result->text() : describe(result.error(), row.text)) == row.result);
            if (!result)
                continue;
            INFO("doubt: " << result->doubt());
            CHECK(result->doubt().empty() == row.doubt.empty());
            CHECK(result->doubt().contains(row.doubt));
            // A condition stops and says so.
            if (!row.doubt.empty())
                CHECK(result->holds() == std::unexpected { result->doubt() });
        }
        return debug::Resume {};
    };
    static_cast<void>(live.run());
    CHECK(stops > 0);
}

} // namespace

TEST_CASE("LiveExpressions.scalars")
{
    checkAt("scalars-o0-v4",
            "scalars.c",
            "// stop: integers",
            {
                { "signedChar == -5 && unsignedChar == 200", "true" },
                { "letter == 'A' && newline == '\\n'", "true" },
                { "lowestWide == -9223372036854775808", "true" },
                { "highestWide == 18446744073709551615", "true" },
                { "highest + 1 == 0", "true" },
                { "~highest == 0", "true" },
                { "size - 4001 == 4294967295", "true" },
                { "highestWide + 1 == 0", "true" },
                // Narrower than an `int`, they are one.
                { "unsignedChar - 201 < 0", "true" },
                { "unsignedShort + 1 == 65536", "true" },
                { "lowest - 1 < 0",
                  "column 1: the result is too large for its type: it has 32 bits, write `ll` behind a "
                  "number for 64" },
                { "highest == -1", "true" },
                { "highest == -1u && highest == ~0u", "true" },
                { "lowest == 1 << 31 && lowest == 0x80000000", "true" },
                { "level == \"Level::LevelHigh\"", "true" },
                { "level == \"LevelHih\"", "column 1: no such enumerator of its type was found: in `Level`" },
                { "level == LevelHigh", "true" },
                { "level == \"LevelHigh\"", "true" },
                { "negative < 0", "true" },
                { "yes == !no", "true" },
                { "size / 1000", "4" },
                { "!level == 0", "true" },
                { "size & !size", "0" },
                { "nothing == 1", "column 1: no such name was found" },
            });
    checkAt("scalars-o0-v4",
            "scalars.c",
            "// stop: floats",
            {
                { "single * 2 == 3", "true" },
                { "inexact == 0.1f", "true" },
                // In C, 0.1 is a double.
                { "inexact == 0.1", "false" },
                { "inexact > 0.1", "true" },
                { "infinite > large", "true" },
            });
}

TEST_CASE("LiveExpressions.pointers")
{
    checkAt("scalars-o0-v4",
            "scalars.c",
            "// stop: pointers",
            {
                { "*pointer == 7", "true" },
                { "pointer[0] + 1", "8" },
                { "**indirect", "7" },
                { "none == NULL", "true" },
                { "none && *none", "false" },
                { "pointer == untyped", "true" },
                { "numbers[2]", "30" },
                { "globalGrid[1][2]", "6" },
                { "globalHead.next->value", "2" },
                { "globalText == \"wasm\"", "true" },
                { "globalText == \"was\"", "false" },
                { R"(text == "a \"b\"\n")", "true" },
                { "text[0] == 'a'", "true" },
                { "pointer + 1",
                  "column 1: arithmetic on pointers is not supported: an element is written `p[1]`" },
            });
}

TEST_CASE("LiveExpressions.bitFields")
{
    checkAt("shapes-o0-v4",
            "shapes.cpp",
            "// stop: fields",
            {
                { "flags.low == 5", "true" },
                // `unsigned low : 3` is an `int` to C++, and `unsigned across : 30` as well.
                { "flags.low - 6 < 0", "true" },
                { "flags.across - 715827883 < 0", "true" },
                { "~flags.low < 0", "true" },
                { "flags.middle < 0", "true" },
            });
}

TEST_CASE("LiveExpressions.containers")
{
    checkAt("containers-o0-v4",
            "containers.cpp",
            "// stop: locals",
            {
                { "localVector[1] == 50", "true" },
                { "localMap[9] == \"i\"", "true" },
                { "localUnorderedMap[\"two\"]", "2" },
                { "localStrings[0] == \"d\"", "true" },
                { "globalShortString == \"hello\"", "true" },
                { "localPair.first", "2" },
                { "*localOptional == 6", "true" },
                { "*localUniquePointer", "22" },
                { "emptyLocalUniquePointer == nullptr", "true" },
            });
}

TEST_CASE("LiveExpressions.names")
{
    // Nearly every name is that of a global, too, whose value is 100 and more.
    checkAt("names-o0-v4",
            "names.cpp",
            "// stop: lambda\n",
            {
                // Members of the captured object, a capture and the parameter.
                { "count == 3 && this->count == 3 && ::count == 100", "true" },
                { "part + own + more", "4" },
                { "plain == 3 && shared == 300", "true" },
                // A constant that is not captured, and nobody says where it is.
                { "limit == 8", "column 1: this is no number: `not available`" },
            });
    checkAt("names-o0-v4",
            "names.cpp",
            "// stop: static-method\n",
            {
                { "shared == 300 && Base::shared == shared && Derived::shared == shared", "true" },
                { "Large == 50 && Small == 1", "true" },
                { "::shared == 106 && ::Large == 2", "true" },
            });
    checkAt("names-o0-v4",
            "names.cpp",
            "// stop: other-source\n",
            {
                { "split::elsewhere == 6 && elsewhere == 6 && ::elsewhere == 109", "true" },
                { "Counted::total - total", "-49" },
                { "nothing == 1", "column 1: no such name was found" },
            });
    checkAt("names-o0-v4",
            "names.cpp",
            "// stop: block\n",
            {
                { "only == 3", "true", "`only` may be another one: " },
                // 1 to C++, and the one found may be the 71 of a block that has ended: any answer needs the
                // doubt.
                { "argument == 1 && Small", "true", "`Small` may be another one: " },
                { "::Small == 1 && ::only == 108", "true" },
                // It is not asked for.
                { "argument == 2 && only == 3", "false" },
            });
    checkAt("names-o0-v4",
            "names.cpp",
            "// stop: declared-behind\n",
            { { "only == 108", "false", "`only` may be another one: " }, { "::only == 108", "true" } });
}

TEST_CASE("LiveExpressions.aNameOfAnotherUnitIsFoundAtTheFirstHit")
{
    constexpr auto Budget = uint64_t { 6'000 };
    auto live = LiveGuest { "names-o0-v4" };
    live.breakAtLineWith("names.cpp", "// stop: other-source\n");
    auto stops = 0;
    live.onStopped = [&](debug::PausedGuest& paused) {
        if (stops++ > 0)
            return debug::Resume {};
        auto const symbols =
            DwarfSymbols::create(debug::CodeMap::of(live.module()).value(), { .lookupBudget = Budget })
                .value();
        auto physical = PausedGuestStack { paused, live.module() };
        auto const frame = symbols->stack(physical).front();
        auto const bytesRead = [&] {
            auto const& bytes = symbols->counters().bytes;
            return std::accumulate(bytes.begin(), bytes.end(), uint64_t { 0 });
        };
        auto const condition = Expression::parse("onlyElsewhere == 1");
        REQUIRE(condition.has_value());
        // The first time makes the indexes, which alone take more than a search may read.
        for (auto const isFirst: { true, false })
        {
            CAPTURE(isFirst);
            auto const before = bytesRead();
            auto const result = condition->evaluate(*symbols, frame, physical.guest(frame.physicalFrame));
            REQUIRE(result.has_value());
            CHECK(result->doubt().empty());
            CHECK(result->holds() == false);
            CHECK((bytesRead() - before > 2 * Budget) == isFirst);
        }
        return debug::Resume {};
    };
    static_cast<void>(live.run());
    CHECK(stops > 0);
}
