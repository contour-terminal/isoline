// SPDX-License-Identifier: Apache-2.0
// The post-allocation step dialect (#528's E8): its well-formedness refuses what could clear an exclusive
// monitor.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/machine/ExpansionSteps.hpp>

namespace
{

namespace machine = isoline::compiler::machine;
using machine::ExpansionAccess;
using machine::ExpansionSlot;
using machine::ExpansionWellFormedness;
using machine::isWellFormedExpansion;
using namespace machine::expansion;

/// Forms of no target: the check reads only a step's access, kind and label.
constexpr auto LoadExclusive = uint16_t { 1 };
constexpr auto StoreExclusive = uint16_t { 2 };
constexpr auto Operation = uint16_t { 3 };
constexpr auto Load = uint16_t { 4 };
constexpr auto BranchIfNonZero = uint16_t { 5 };

/// A retry loop: load-exclusive, an operation, store-exclusive, back while it failed.
constexpr auto RetryLoop = std::to_array({
    bind(0),
    instruction(LoadExclusive, { slot(ExpansionSlot::Operand0) }, ExpansionAccess::LoadExclusive),
    instruction(Operation, { slot(ExpansionSlot::Scratch0), slot(ExpansionSlot::Operand0) }),
    instruction(StoreExclusive, { slot(ExpansionSlot::Scratch1) }, ExpansionAccess::StoreExclusive),
    branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, 0),
});

/// The loop with @p access between its load-exclusive and its store-exclusive.
constexpr auto withAccessInPair(ExpansionAccess access)
{
    auto steps = std::array<machine::ExpansionStep, RetryLoop.size() + 1> {};
    steps[0] = RetryLoop[0];
    steps[1] = RetryLoop[1];
    steps[2] = instruction(Load, { slot(ExpansionSlot::Scratch0) }, access);
    steps[3] = RetryLoop[2];
    steps[4] = RetryLoop[3];
    steps[5] = RetryLoop[4];
    return steps;
}

} // namespace

TEST_CASE("ExpansionSteps.memoryBetweenExclusivePairIsRefused")
{
    static_assert(isWellFormedExpansion(RetryLoop) == ExpansionWellFormedness::Ok);
    static_assert(isWellFormedExpansion(withAccessInPair(ExpansionAccess::Memory))
                  == ExpansionWellFormedness::MemoryBetweenExclusivePair);
    static_assert(isWellFormedExpansion(withAccessInPair(ExpansionAccess::Spill))
                  == ExpansionWellFormedness::MemoryBetweenExclusivePair);
    static_assert(isWellFormedExpansion(withAccessInPair(ExpansionAccess::None))
                  == ExpansionWellFormedness::Ok);
    STATIC_CHECK(isWellFormedExpansion(withAccessInPair(ExpansionAccess::LoadExclusive))
                 == ExpansionWellFormedness::UnpairedExclusive);
}

TEST_CASE("ExpansionSteps.labelsAreBoundOnce")
{
    constexpr auto Unbound = std::to_array({
        branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, 1),
    });
    STATIC_CHECK(isWellFormedExpansion(Unbound) == ExpansionWellFormedness::LabelNeverBound);
    constexpr auto Twice = std::to_array({ bind(0), bind(0) });
    STATIC_CHECK(isWellFormedExpansion(Twice) == ExpansionWellFormedness::LabelBoundTwice);
    constexpr auto Open = std::to_array({
        instruction(LoadExclusive, { slot(ExpansionSlot::Operand0) }, ExpansionAccess::LoadExclusive),
    });
    STATIC_CHECK(isWellFormedExpansion(Open) == ExpansionWellFormedness::UnpairedExclusive);
}

namespace
{

using machine::ExpansionFact;
using machine::ExpansionFacts;
using machine::ExpansionIteration;

/// Forms that name which step ran, for the walk's record.
constexpr auto First = uint16_t { 10 };
constexpr auto Second = uint16_t { 11 };
constexpr auto Third = uint16_t { 12 };
constexpr auto Fourth = uint16_t { 13 };
constexpr auto Body = uint16_t { 14 };
constexpr auto After = uint16_t { 15 };

/// The forms of the steps runExpansion() visits in @p steps under @p facts, a ForEach's body once per element
/// of @p count, each with its element's index, or -1 outside a body.
[[nodiscard]] std::vector<std::pair<uint16_t, int>> visitedOf(std::span<machine::ExpansionStep const> steps,
                                                              ExpansionFacts facts,
                                                              std::size_t count)
{
    auto visited = std::vector<std::pair<uint16_t, int>> {};
    machine::runExpansion(
        steps,
        facts,
        [&](ExpansionIteration iteration) {
            CHECK(iteration == ExpansionIteration::SavedRegisters);
            return count;
        },
        [&](machine::ExpansionStep const& step, std::optional<machine::ExpansionElement> element) {
            visited.emplace_back(step.form, element ? static_cast<int>(element->index) : -1);
        });
    return visited;
}

} // namespace

TEST_CASE("ExpansionSteps.factsSelectSteps")
{
    // A step runs where its facts hold: every fact of `when`, none of `unless`.
    constexpr auto Steps = std::to_array({
        instruction(First, {}),
        when(ExpansionFacts { ExpansionFact::HasFrame }, instruction(Second, {})),
        unless(ExpansionFacts { ExpansionFact::HasFrame }, instruction(Third, {})),
        when(ExpansionFacts { ExpansionFact::HasFrame, ExpansionFact::Probes },
             unless(ExpansionFacts { ExpansionFact::WindowsAbi }, instruction(Fourth, {}))),
    });
    STATIC_CHECK(isWellFormedExpansion(Steps) == ExpansionWellFormedness::Ok);
    using Visited = std::vector<std::pair<uint16_t, int>>;
    CHECK(visitedOf(Steps, {}, 0) == Visited { { First, -1 }, { Third, -1 } });
    CHECK(visitedOf(Steps, ExpansionFacts { ExpansionFact::HasFrame }, 0)
          == Visited { { First, -1 }, { Second, -1 } });
    CHECK(visitedOf(Steps, ExpansionFacts { ExpansionFact::HasFrame, ExpansionFact::Probes }, 0)
          == Visited { { First, -1 }, { Second, -1 }, { Fourth, -1 } });
    CHECK(visitedOf(
              Steps,
              ExpansionFacts { ExpansionFact::HasFrame, ExpansionFact::Probes, ExpansionFact::WindowsAbi },
              0)
          == Visited { { First, -1 }, { Second, -1 } });
    // The facts are a set of their own, 64 at most.
    STATIC_CHECK(ExpansionFacts { ExpansionFact::Leaf }.contains(ExpansionFact::Leaf));
    STATIC_CHECK_FALSE(ExpansionFacts { ExpansionFact::Leaf }.contains(ExpansionFact::HasFrame));
    STATIC_CHECK(machine::ExpansionFactCount <= 64);
    // A label's bind and the branches to it are present under the same facts, so that no branch can name a
    // label that its facts left unbound.
    constexpr auto Mismatched = std::to_array({
        when(ExpansionFacts { ExpansionFact::Probes }, bind(0)),
        branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, 0),
    });
    STATIC_CHECK(isWellFormedExpansion(Mismatched) == ExpansionWellFormedness::LabelConditionsDiffer);
    constexpr auto Matched = std::to_array({
        when(ExpansionFacts { ExpansionFact::Probes }, bind(0)),
        when(ExpansionFacts { ExpansionFact::Probes },
             branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, 0)),
    });
    STATIC_CHECK(isWellFormedExpansion(Matched) == ExpansionWellFormedness::Ok);
}

TEST_CASE("ExpansionSteps.forEachOverSavedRegistersIsCheckedOnce")
{
    // A ForEach's body is checked once, since every iteration begins as the first: its steps count once
    // against MaxExpansionSteps, however many registers it saves.
    constexpr auto Saves = std::to_array({
        instruction(First, {}),
        forEach(ExpansionIteration::SavedRegisters),
        instruction(Body, { element(), frameValue(machine::FrameQuantity::SavesOffset) }),
        endForEach(),
        instruction(After, { role(machine::ExpansionRole::FramePointer), physical(5), stateField(2) }),
    });
    STATIC_CHECK(isWellFormedExpansion(Saves) == ExpansionWellFormedness::Ok);
    using Visited = std::vector<std::pair<uint16_t, int>>;
    CHECK(visitedOf(Saves, {}, 3)
          == Visited { { First, -1 }, { Body, 0 }, { Body, 1 }, { Body, 2 }, { After, -1 } });
    CHECK(visitedOf(Saves, {}, 0) == Visited { { First, -1 }, { After, -1 } });
    // What the body may not do: open a pair it does not close, bind a label (once per iteration), hold
    // another loop; and every loop is closed, by itself.
    constexpr auto OpenPair = std::to_array({
        forEach(ExpansionIteration::SavedRegisters),
        instruction(LoadExclusive, { element() }, ExpansionAccess::LoadExclusive),
        endForEach(),
    });
    STATIC_CHECK(isWellFormedExpansion(OpenPair) == ExpansionWellFormedness::UnpairedExclusive);
    constexpr auto Bound =
        std::to_array({ forEach(ExpansionIteration::SavedRegisters), bind(0), endForEach() });
    STATIC_CHECK(isWellFormedExpansion(Bound) == ExpansionWellFormedness::LabelBoundInForEach);
    constexpr auto Nested = std::to_array({
        forEach(ExpansionIteration::SavedRegisters),
        forEach(ExpansionIteration::KeptRegisters),
        endForEach(),
        endForEach(),
    });
    STATIC_CHECK(isWellFormedExpansion(Nested) == ExpansionWellFormedness::MalformedForEach);
    constexpr auto Unclosed =
        std::to_array({ forEach(ExpansionIteration::SavedRegisters), instruction(Body, {}) });
    STATIC_CHECK(isWellFormedExpansion(Unclosed) == ExpansionWellFormedness::MalformedForEach);
    constexpr auto Stray = std::to_array({ endForEach() });
    STATIC_CHECK(isWellFormedExpansion(Stray) == ExpansionWellFormedness::MalformedForEach);
    constexpr auto Conditional = std::to_array({
        when(ExpansionFacts { ExpansionFact::HasFrame }, forEach(ExpansionIteration::SavedRegisters)),
        endForEach(),
    });
    STATIC_CHECK(isWellFormedExpansion(Conditional) == ExpansionWellFormedness::MalformedForEach);
    // An element outside a loop names nothing.
    constexpr auto Outside = std::to_array({ instruction(Body, { element() }) });
    STATIC_CHECK(isWellFormedExpansion(Outside) == ExpansionWellFormedness::ElementOutsideForEach);
}

TEST_CASE("ExpansionSteps.sixteenLabels")
{
    // A body binds up to sixteen labels, 0 to 15, of up to 64 steps of up to six operands.
    STATIC_CHECK(machine::MaxExpansionLabels == 16);
    STATIC_CHECK(machine::MaxExpansionSteps == 64);
    STATIC_CHECK(machine::MaxExpansionOperands == 6);
    constexpr auto Chain = [] {
        auto steps = std::array<machine::ExpansionStep, 2 * machine::MaxExpansionLabels> {};
        for (auto const which: std::views::iota(std::size_t { 0 }, machine::MaxExpansionLabels))
        {
            auto const target = static_cast<uint8_t>(which);
            steps[2 * which] = branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, target);
            steps[(2 * which) + 1] = bind(target);
        }
        return steps;
    }();
    STATIC_CHECK(isWellFormedExpansion(Chain) == ExpansionWellFormedness::Ok);
    constexpr auto Past = std::to_array({ bind(static_cast<uint8_t>(machine::MaxExpansionLabels)) });
    STATIC_CHECK(isWellFormedExpansion(Past) == ExpansionWellFormedness::LabelOutOfRange);
    constexpr auto UnboundLast = std::to_array({
        branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, 15),
    });
    STATIC_CHECK(isWellFormedExpansion(UnboundLast) == ExpansionWellFormedness::LabelNeverBound);
    constexpr auto Six = instruction(First,
                                     { slot(ExpansionSlot::Operand0),
                                       slot(ExpansionSlot::Operand1),
                                       slot(ExpansionSlot::Operand2),
                                       slot(ExpansionSlot::Operand3),
                                       slot(ExpansionSlot::Operand4),
                                       operandList(6) });
    STATIC_CHECK(Six.count == 6);
    STATIC_CHECK(Six.operands[5].slot == ExpansionSlot::OperandList);
}
