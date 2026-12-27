// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/SourceText.hpp>
#include <isoline/symbols/testing/TestModule.hpp>
#include <isoline/symbols/testing/Walks.hpp>

// Steps through debug guests that run: what a person sees who steps line by line.

using namespace isoline::symbols;
using testing::lineWith;
using testing::Start;
using testing::StartPlaces;
using testing::walks;
namespace debug = isoline::debug;
using debug::ResumeKind;

namespace
{

using Texts = std::vector<std::string>;

/// Steps as it is told, and writes down what is shown.
class Walker
{
  public:
    Walker(testing::LiveGuest& guest, SourcePosition breakpoint, std::vector<ResumeKind> steps):
        _guest { &guest }, _breakpoint { std::move(breakpoint) }, _steps { std::move(steps) }
    {
    }

    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest)
    {
        // The breakpoint may be met again after the last step.
        if (_isDone)
            return {};
        auto program = _guest->program(guest);
        if (auto resume = _driver.stopped(program, guest.reason(), std::span { &_breakpoint, 1 }))
            return *std::move(resume);
        show();
        while (seen.size() <= _steps.size())
        {
            if (auto resume = _driver.step(_steps[seen.size() - 1]))
                return *std::move(resume);
            show();
        }
        _isDone = true;
        return {};
    }

    [[nodiscard]] bool hasGivenUp() const noexcept { return _driver.hasGivenUp(); }

    Texts seen {}; ///< The stops: how many frames are shown, the innermost one's function and line.

  private:
    void show()
    {
        auto const& frame = _driver.shown().front();
        // Nothing here is told apart by a namespace without a name.
        constexpr auto Nameless = std::string_view { "(anonymous namespace)::" };
        auto const function = std::string_view { frame.function }.substr(
            frame.function.starts_with(Nameless) ? Nameless.size() : 0);
        seen.push_back(std::format("{} {}: {}", _driver.shown().size(), function, testing::lineOf(frame)));
    }

    StepDriver _driver;
    testing::LiveGuest* _guest;
    SourcePosition _breakpoint; ///< The line that the only breakpoint was set for.
    std::vector<ResumeKind> _steps;
    bool _isDone = false;
};

/// Runs a guest up to a breakpoint and steps from there.
/// @param name The guest.
/// @param source The file its functions are in.
/// @param start Where the breakpoint is.
/// @param steps The steps.
/// @return What a person sees at each stop.
[[nodiscard]] Texts walked(std::string_view name,
                           std::string_view source,
                           Start const& start,
                           std::vector<ResumeKind> steps)
{
    auto guest = testing::LiveGuest { name };
    auto const places = start.function.empty() ? testing::placesOf(guest.symbols(),
                                                                   std::format("/guest/{}", source),
                                                                   lineWith(source, start.line))
                                               : guest.symbols().placesOfFunction(start.function);
    REQUIRE(places.has_value());
    auto walker = Walker { guest, places->places.front().position, std::move(steps) };
    guest.onStopped = [&walker](debug::PausedGuest& paused) {
        return walker.onStop(paused);
    };
    auto const& first = places->places.front();
    REQUIRE(guest.debugger().setBreakpoint(guest.module(), first.location).has_value());
    if (start.places == StartPlaces::EveryPiece)
    {
        auto const map = testing::guestMap(name);
        auto isBefore = true;
        for (auto const offset: map.codeOf(first.location.function).value().get().instructionOffsets)
        {
            auto const where = debug::CodeLocation { .function = first.location.function, .offset = offset };
            auto const position = guest.symbols().positionOf(where);
            auto const isOfLine = position.has_value() && position->path == first.position.path
                                  && position->line == first.position.line;
            if (isOfLine && !isBefore && offset > first.location.offset)
                REQUIRE(guest.debugger().setBreakpoint(guest.module(), where).has_value());
            isBefore = isOfLine;
        }
    }
    CHECK(guest.run() > 0);
    CHECK_FALSE(walker.hasGivenUp());
    return std::move(walker.seen);
}

} // namespace

TEST_CASE("LiveSteps.showWhatAPersonExpects")
{
    for (auto const& walk: walks())
        DYNAMIC_SECTION(walk.name)
        {
            CHECK(walked(walk.guest, walk.source, walk.start, walk.steps) == walk.seen);
        }
}
