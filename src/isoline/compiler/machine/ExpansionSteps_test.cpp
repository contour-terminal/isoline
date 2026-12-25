// SPDX-License-Identifier: Apache-2.0
// The post-allocation step dialect (#528's E8): its well-formedness refuses what could clear an exclusive
// monitor.
#include <catch2/catch_test_macros.hpp>

#include <array>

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
