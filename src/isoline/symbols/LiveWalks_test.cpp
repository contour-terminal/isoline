// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>
#include <isoline/symbols/testing/SourceText.hpp>

// Whole runs of the debug guests, step by step: over, in and out.

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace debug = isoline::debug;
using debug::ResumeKind;

namespace
{

/// Stands at one stop of a walk.
struct Seen
{
    std::size_t depth = 0; ///< How many frames are shown.
    std::string function {};
    uint32_t line = 0; ///< 0 for none.
    std::string text {};
};

/// Steps from the first line of run() to the end of the program.
/// @param guest The guest.
/// @param next Says how to go on from a stop, of which it gets the number of frames.
/// @return The stops.
template <typename Next>
[[nodiscard]] std::vector<Seen> walkThrough(std::string_view guest, Next next)
{
    auto live = LiveGuest { guest };
    auto driver = StepDriver {};
    live.breakAt(live.symbols().placesOfFunction("run").value());
    auto seen = std::vector<Seen> {};
    live.onStopped = [&](debug::PausedGuest& paused) {
        auto program = live.program(paused);
        auto resume = driver.stopped(program, paused.reason());
        while (!resume.has_value() && !driver.shown().empty())
        {
            auto const& frame = driver.shown().front();
            seen.push_back({ .depth = driver.shown().size(),
                             .function = simpleName(frame.function),
                             .line = frame.position.has_value() ? frame.position->line : 0,
                             .text = lineOf(frame) });
            resume = driver.step(next(seen));
        }
        return resume.value_or(debug::Resume {});
    };
    // It still does what it does.
    CHECK(live.run() > 0);
    CHECK_FALSE(driver.hasGivenUp());
    return seen;
}

/// The functions of some stops, each once, in the order they are come to.
[[nodiscard]] std::string functionsOf(auto&& stops)
{
    auto functions = std::vector<std::string> {};
    for (Seen const& each: stops)
        if (!std::ranges::contains(functions, each.function))
            functions.push_back(each.function);
    auto text = std::string {};
    for (auto const& each: functions)
        text += (text.empty() ? "" : " ") + each;
    return text;
}

/// What functionsOf() gives for steps into everything that run() does, by the source of a guest.
struct Entered
{
    std::string_view source;
    std::string_view functions;
};

constexpr auto EnteredFunctions = std::to_array<Entered>({
    { "blocks",
      "run inABlock first second inARow put inALoop behindCalls nothing behindAPiece "
      "Filled keep unrolled link mark obtain note" },
    { "catching", "run guarded leave" },
    { "computed",
      "run scaled scaledMore widenedHalf shiftedSign shiftedTwice largeQuotient smallQuotient oddRemainder "
      "inBounds beyond signedQuotient signedRemainder signedLess unsignedLess wideSignedQuotient "
      "wideSignedRemainder wideSignedLess wideUnsignedLess wideShift wideProduct" },
    { "frames", "run aligned keep grown checked next" },
    { "homed", "run objects Shape Round Homed OfHomed opaque area inSecond keep around inDerived sum" },
    { "inlined", "run outer middle innermost looped pieces partial templates scaled twoCalls constant" },
    { "kinds", "run sumOfBlocks countOf sumOfTree" },
    // Of the library, what the compiler makes itself is described all the same.
    { "library", "run ~tuple ~__tuple_impl ~__tuple_leaf" },
    { "linked", "run larger otherSource sameName countCall" },
    { "loops", "run reset unrolled split collatz sorted peeled leaving copied put parted doubled listed" },
    { "names",
      "run Derived Base keep ofBases ofUnion inLambda operator() inNested withUsing withDirective withAlias "
      "inBlocks withUnion inLocalType method declares inOne function usingInBlocks inlinedOne ofValue inner "
      "user part before useOwnOfOther" },
    { "scalars",
      "run integers floats pointers shadowed structures tripleFrom sumOf mixed counted summed changeable" },
    { "shapes",
      "run structures Point Duck Animal Swimmer Walker length weighted noise ~Duck ~Walker ~Swimmer ~Animal "
      "fields indirections add wideIntegers calls tripleFrom Built sumOf total twice" },
    { "stack", "run nested callsOut inTheGuest calledBack grows divides throws" },
});

/// Its row for a guest; empty for one that has none.
[[nodiscard]] std::string_view functionsEntered(std::string_view guest)
{
    auto const found =
        std::ranges::find(EnteredFunctions, guest.substr(0, guest.find('-')), &Entered::source);
    return found == EnteredFunctions.end() ? std::string_view {} : found->functions;
}

/// The guests without the one whose steps lead through a hundred thousand lines of the library.
[[nodiscard]] std::vector<std::string> walkedGuests()
{
    auto names = isoline::dwarf::testing::guestNames();
    std::erase(names, "containers-o0-v4");
    return names;
}

} // namespace

TEST_CASE("LiveWalks.overEveryLineOfRun")
{
    for (auto const& guest: isoline::dwarf::testing::guestNames())
        DYNAMIC_SECTION(guest)
        {
            auto const seen = walkThrough(guest, [](auto const&) { return ResumeKind::StepOver; });
            CHECK(seen.size() >= 5);
            auto last = uint32_t { 0 };
            for (auto const& each: seen)
            {
                // run() has no loop: a step over is never in a function it calls, nor goes back.
                CAPTURE(each.function, each.line, last);
                CHECK(each.depth == 1);
                CHECK(each.function == "run");
                CHECK(each.line > last);
                last = each.line;
            }
        }
}

TEST_CASE("LiveWalks.intoEveryCall")
{
    for (auto const& guest: walkedGuests())
        DYNAMIC_SECTION(guest)
        {
            auto const seen = walkThrough(guest, [](auto const&) { return ResumeKind::StepIn; });
            for (auto const& each: seen)
            {
                CAPTURE(each.function, each.text);
                // Whatever is shown has a line, and is a function that the sources name.
                CHECK(each.line != 0);
                CHECK_FALSE(each.function.starts_with("_Z"));
            }
            CHECK(functionsOf(seen) == functionsEntered(guest));
            REQUIRE_FALSE(seen.empty());
            // It ends in run(), where it began.
            CHECK(seen.front().depth == 1);
            CHECK(seen.back().depth == 1);
            CHECK(seen.back().line >= seen.front().line);
        }
}

TEST_CASE("LiveWalks.inAndOutAgain")
{
    for (auto const& guest: walkedGuests())
        DYNAMIC_SECTION(guest)
        {
            // Out of whatever a step in came into.
            auto const seen = walkThrough(guest, [](auto const& stops) {
                return stops.back().depth > 1 ? ResumeKind::StepOut : ResumeKind::StepIn;
            });
            auto depth = std::size_t { 1 };
            for (auto const& each: seen)
            {
                CAPTURE(each.function, each.line, depth);
                CHECK(each.depth <= 2);
                // Out ends in the caller, and not in the next function that it calls.
                if (depth > 1)
                    CHECK(each.depth == depth - 1);
                depth = each.depth;
            }
            // It comes into the same functions that run() calls as going into everything does.
            auto const calledByRun = [](std::vector<Seen> const& stops) {
                return functionsOf(stops
                                   | std::views::filter([](Seen const& each) { return each.depth == 2; }));
            };
            CHECK(calledByRun(seen)
                  == calledByRun(walkThrough(guest, [](auto const&) { return ResumeKind::StepIn; })));
        }
}

TEST_CASE("LiveWalks.throughACallAndAConstructor")
{
    // The lines a person sees who goes into everything that `calls` does.
    auto const all = walkThrough("shapes-o0-v4", [](auto const&) { return ResumeKind::StepIn; });
    auto seen = std::vector<std::string> {};
    for (auto const& each: all)
        if (each.line >= 188 && each.line <= 228)
            seen.push_back(std::format("{} {}:{}", each.depth, each.function, each.line));
    CHECK(seen
          == std::vector<std::string> { "2 calls:221",
                                        "3 tripleFrom:197",
                                        "3 tripleFrom:198",
                                        "2 calls:223",
                                        "3 Built:207",
                                        "3 Built:205",
                                        "3 Built:211",
                                        "3 Built:212",
                                        "3 Built:213",
                                        "2 calls:223",
                                        "2 calls:225",
                                        "3 sumOf:188",
                                        "3 sumOf:189",
                                        "2 calls:225",
                                        "2 calls:226",
                                        "3 total:215",
                                        "2 calls:226",
                                        "2 calls:227",
                                        "2 calls:228" });
}
