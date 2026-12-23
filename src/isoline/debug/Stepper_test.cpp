// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string_view>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/detail/Stepper.hpp>

using isoline::debug::OffsetRange;
using isoline::debug::detail::FrameEnd;
using isoline::debug::detail::StepDecision;
using isoline::debug::detail::StepKind;
using isoline::debug::detail::Stepper;
using isoline::debug::detail::StepPoint;

namespace
{

/// A stop the guest passes during a step, and what the step does there.
struct Passed
{
    StepPoint point;
    StepDecision expected;
};

/// One step.
struct Row
{
    std::string_view name;
    StepKind kind;
    StepPoint from;
    std::vector<OffsetRange> within;
    std::vector<Passed> passed; ///< The stops after it, in order.
};

/// A stop at @p offset in a frame at @p depth, whose instruction calls no function in its frame's place.
[[nodiscard]] StepPoint at(uint32_t depth, uint32_t offset)
{
    return StepPoint { .depth = depth, .offset = offset };
}

/// A stop at a tail call at @p offset in a frame at @p depth.
[[nodiscard]] StepPoint tailCallAt(uint32_t depth, uint32_t offset)
{
    return StepPoint { .depth = depth, .offset = offset, .frameEnd = FrameEnd::TailCall };
}

} // namespace

TEST_CASE("Stepper.followsTheRules")
{
    using enum StepKind;
    using enum StepDecision;
    auto const line = std::vector { OffsetRange { .begin = 10, .end = 20 } };
    auto const twoRanges =
        std::vector { OffsetRange { .begin = 10, .end = 20 }, OffsetRange { .begin = 30, .end = 40 } };
    auto const rows = std::vector<Row> {
        { "next instruction", Over, at(2, 10), {}, { { at(2, 12), Stop } } },
        { "over a call", Over, at(2, 10), {}, { { at(3, 50), GoOn }, { at(2, 12), Stop } } },
        { "over recursion",
          Over,
          at(2, 10),
          line,
          { { at(3, 4), GoOn }, { at(3, 12), GoOn }, { at(2, 14), GoOn }, { at(2, 20), Stop } } },
        { "over a return", Over, at(2, 10), {}, { { at(1, 7), Stop } } },
        { "over a tail call", Over, tailCallAt(2, 10), {}, { { at(2, 90), GoOn }, { at(1, 7), Stop } } },
        { "tail call inside the range",
          Over,
          at(2, 10),
          line,
          { { tailCallAt(2, 14), GoOn }, { at(2, 12), GoOn }, { at(1, 7), Stop } } },
        { "into a call", In, at(2, 10), line, { { at(3, 4), Stop } } },
        { "into a self tail call",
          In,
          at(2, 10),
          line,
          { { tailCallAt(2, 14), GoOn }, { at(2, 12), Stop } } },
        { "in, leaving the range", In, at(2, 10), line, { { at(2, 14), GoOn }, { at(2, 25), Stop } } },
        { "out", Out, at(2, 10), {}, { { at(2, 12), GoOn }, { at(3, 4), GoOn }, { at(1, 7), Stop } } },
        { "out past an unwind", Out, at(3, 10), {}, { { at(1, 60), Stop } } },
        { "caught in the same frame", Over, at(2, 10), {}, { { at(3, 4), GoOn }, { at(2, 80), Stop } } },
        // Beyond the design's table.
        { "a callee's tail call", Over, at(2, 10), {}, { { tailCallAt(3, 50), GoOn }, { at(2, 12), Stop } } },
        { "a second tail call",
          Over,
          tailCallAt(2, 10),
          {},
          { { at(2, 90), GoOn }, { tailCallAt(2, 95), GoOn }, { at(2, 12), GoOn }, { at(1, 7), Stop } } },
        { "into a tail call at the start", In, tailCallAt(2, 10), line, { { at(2, 12), Stop } } },
        { "out through a tail call",
          Out,
          at(2, 10),
          {},
          { { tailCallAt(2, 14), GoOn }, { at(2, 90), GoOn }, { at(1, 7), Stop } } },
        { "a jump back to the start", Over, at(2, 10), {}, { { at(2, 10), Stop } } },
        { "two ranges",
          Over,
          at(2, 10),
          twoRanges,
          { { at(2, 30), GoOn }, { at(2, 19), GoOn }, { at(2, 25), Stop } } },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        auto stepper = Stepper { row.kind, row.from, row.within };
        for (auto const [index, passed]: core::views::enumerate(row.passed))
        {
            CAPTURE(index);
            CHECK(stepper.at(passed.point) == passed.expected);
        }
    }
}

TEST_CASE("Stepper.passesOverWhatTheFrameCalls")
{
    for (auto const kind: { StepKind::Over, StepKind::Out })
    {
        auto const stepper = Stepper { kind, at(2, 10), {} };
        CHECK(stepper.passesOver(3));
        CHECK_FALSE(stepper.passesOver(2));
        CHECK_FALSE(stepper.passesOver(1));
    }
    CHECK_FALSE(Stepper { StepKind::In, at(2, 10), {} }.passesOver(3));
}

TEST_CASE("Stepper.knowsAnEndedInvocationsFramesAreGone")
{
    using enum StepKind;
    using enum StepDecision;
    auto const line = std::vector { OffsetRange { .begin = 10, .end = 20 } };
    SECTION("the stepping frame's own")
    {
        // Its frames had the depths 2 and 3, and a later invocation's have them again.
        for (auto const kind: { Over, Out })
        {
            auto stepper = Stepper { kind, at(3, 10), line };
            stepper.invocationEnded(2);
            CHECK(stepper.at(at(2, 50)) == GoOn);
            CHECK(stepper.at(at(3, 12)) == GoOn);
            CHECK(stepper.at(at(1, 7)) == Stop);
        }
        auto stepper = Stepper { In, at(3, 10), line };
        stepper.invocationEnded(2);
        CHECK(stepper.at(at(2, 12)) == Stop);
    }
    SECTION("one its frame called")
    {
        auto stepper = Stepper { Over, at(2, 10), line };
        stepper.invocationEnded(3);
        CHECK(stepper.at(at(2, 12)) == GoOn);
        CHECK(stepper.at(at(2, 20)) == Stop);
    }
    SECTION("its caller's after its own")
    {
        auto stepper = Stepper { Out, at(3, 10), {} };
        stepper.invocationEnded(3);
        stepper.invocationEnded(2);
        CHECK(stepper.at(at(2, 50)) == GoOn);
        CHECK(stepper.at(at(1, 7)) == Stop);
    }
}
