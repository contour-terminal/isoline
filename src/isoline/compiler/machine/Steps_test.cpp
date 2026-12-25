// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <initializer_list>
#include <ranges>

#include <isoline/compiler/machine/Steps.hpp>

using isoline::compiler::machine::appliesUnder;
using isoline::compiler::machine::Fact;
using isoline::compiler::machine::Facts;
using isoline::compiler::machine::isWellFormed;
using isoline::compiler::machine::MaxSteps;
using isoline::compiler::machine::Role;
using isoline::compiler::machine::RowResult;
using isoline::compiler::machine::Slot;
using isoline::compiler::machine::Step;
using isoline::compiler::machine::StepKind;
using isoline::compiler::machine::StepOperand;
using isoline::compiler::machine::WellFormedness;

namespace
{

constexpr StepOperand def(Slot slot)
{
    return { .slot = slot, .role = Role::Def };
}

constexpr StepOperand use(Slot slot)
{
    return { .slot = slot, .role = Role::Use };
}

constexpr StepOperand useDef(Slot slot)
{
    return { .slot = slot, .role = Role::UseDef };
}

constexpr StepOperand early(Slot slot)
{
    return { .slot = slot, .role = Role::Early };
}

constexpr StepOperand immediate(int32_t value)
{
    return { .slot = Slot::Immediate, .role = Role::Value, .value = value };
}

constexpr StepOperand memory(Slot base, Slot index)
{
    return { .slot = Slot::Memory,
             .role = Role::Value,
             .a = static_cast<uint8_t>(base),
             .b = static_cast<uint8_t>(index) };
}

/// A step of @p kind over @p operands, applying when every fact of @p when holds and none of @p unless.
constexpr Step step(StepKind kind,
                    std::initializer_list<StepOperand> operands,
                    Facts when = {},
                    Facts unless = {})
{
    auto built = Step { .kind = kind, .when = when, .unless = unless };
    for (auto const& operand: operands)
    {
        built.operands[built.count] = operand;
        ++built.count;
    }
    return built;
}

constexpr auto WellFormedRow = std::array {
    step(StepKind::Instruction, { def(Slot::General0), memory(Slot::Operand0, Slot::Operand1) }),
    step(StepKind::Instruction, { useDef(Slot::General0), immediate(1) }),
    step(StepKind::Copy, { def(Slot::Result), use(Slot::General0) }, Facts { Fact::SpectreGuard }),
    step(
        StepKind::Copy, { early(Slot::Result), use(Slot::Operand0) }, Facts {}, Facts { Fact::SpectreGuard }),
};

constexpr auto ReadBeforeDefinedRow = std::array {
    step(StepKind::Copy, { def(Slot::Result), use(Slot::General0) }),
    step(StepKind::Constant, { def(Slot::General0), immediate(0) }),
};

constexpr auto MemoryIndexReadBeforeDefinedRow = std::array {
    step(StepKind::Instruction, { def(Slot::Result), memory(Slot::Operand0, Slot::General1) }),
};

constexpr auto DefinedTwiceRow = std::array {
    step(StepKind::Constant, { def(Slot::General0), immediate(0) }, Facts { Fact::SpectreGuard }),
    step(StepKind::Constant, { def(Slot::General0), immediate(1) }),
    step(StepKind::Copy, { def(Slot::Result), use(Slot::General0) }),
};

constexpr auto OperandRedefinedRow = std::array {
    step(StepKind::Constant, { def(Slot::Operand0), immediate(0) }),
    step(StepKind::Copy, { def(Slot::Result), use(Slot::Operand0) }),
};

constexpr auto DefinedUnderAFactRow = std::array {
    step(StepKind::Constant, { def(Slot::General0), immediate(0) }, Facts { Fact::SpectreGuard }),
    step(StepKind::Copy, { def(Slot::Result), use(Slot::General0) }),
};

constexpr auto NeverAppliesRow = std::array {
    step(StepKind::Copy, { def(Slot::Result), use(Slot::Operand0) }),
    step(StepKind::Trap, { use(Slot::Operand0) }, Facts { Fact::OffsetIsZero }, Facts { Fact::OffsetIsZero }),
};

constexpr auto ResultUndefinedRow = std::array {
    step(StepKind::Copy, { def(Slot::Result), use(Slot::Operand0) }, Facts { Fact::HighHalfZero }),
    step(StepKind::Trap, { use(Slot::Operand1) }, Facts { Fact::SpectreGuard }),
};

constexpr auto TooManyFactsRow = std::array {
    step(StepKind::Copy, { def(Slot::Result), use(Slot::Operand0) }),
    step(StepKind::Trap,
         { use(Slot::Operand0) },
         Facts {
             Fact::OffsetIsZero, Fact::OffsetFitsDisplacement, Fact::ImmediateEncodes, Fact::SpectreGuard },
         Facts { Fact::SpeculationBarrier,
                 Fact::IndexClamp,
                 Fact::HighHalfZero,
                 Fact::AddressFolded,
                 Fact::SharedLimit }),
};

constexpr auto TooManyOperandsRow = std::array {
    Step { .kind = StepKind::Copy, .count = 6 },
};

constexpr auto TooManyStepsRow = [] {
    auto steps = std::array<Step, MaxSteps + 1> {};
    for (auto& each: steps)
        each = step(StepKind::Copy, { early(Slot::Result), use(Slot::Operand0) });
    return steps;
}();

} // namespace

TEST_CASE("Steps.wellFormedRowIsOk")
{
    static_assert(isWellFormed(WellFormedRow) == WellFormedness::Ok);
    CHECK(isWellFormed(WellFormedRow) == WellFormedness::Ok);
}

TEST_CASE("Steps.readBeforeDefinedIsRefused")
{
    static_assert(isWellFormed(ReadBeforeDefinedRow) == WellFormedness::ReadBeforeDefined);
    static_assert(isWellFormed(MemoryIndexReadBeforeDefinedRow) == WellFormedness::ReadBeforeDefined);
    CHECK(isWellFormed(ReadBeforeDefinedRow) == WellFormedness::ReadBeforeDefined);
    CHECK(isWellFormed(MemoryIndexReadBeforeDefinedRow) == WellFormedness::ReadBeforeDefined);
}

TEST_CASE("Steps.definedTwiceUnderOneFactIsRefused")
{
    static_assert(isWellFormed(DefinedTwiceRow) == WellFormedness::DefinedTwice);
    static_assert(isWellFormed(OperandRedefinedRow) == WellFormedness::DefinedTwice);
    CHECK(isWellFormed(DefinedTwiceRow) == WellFormedness::DefinedTwice);
    CHECK(isWellFormed(OperandRedefinedRow) == WellFormedness::DefinedTwice);
}

TEST_CASE("Steps.slotDefinedUnderAFactAndReadWithoutItIsRefused")
{
    static_assert(isWellFormed(DefinedUnderAFactRow) == WellFormedness::ReadBeforeDefined);
    CHECK(isWellFormed(DefinedUnderAFactRow) == WellFormedness::ReadBeforeDefined);
}

TEST_CASE("Steps.stepThatNeverAppliesIsRefused")
{
    static_assert(isWellFormed(NeverAppliesRow) == WellFormedness::NeverApplies);
    CHECK(isWellFormed(NeverAppliesRow) == WellFormedness::NeverApplies);
}

TEST_CASE("Steps.resultMustBeDefinedUnderEveryFactCombination")
{
    static_assert(isWellFormed(ResultUndefinedRow) == WellFormedness::ResultUndefined);
    CHECK(isWellFormed(ResultUndefinedRow) == WellFormedness::ResultUndefined);
    static_assert(isWellFormed(std::span<Step const> {}) == WellFormedness::ResultUndefined);
}

TEST_CASE("Steps.rowOfNoResultMustNotDefineIt")
{
    // A check that only traps (RowResult::None): its steps may define temporaries but never the result, and
    // none at all under some combination of their facts (the steps that apply under none) is well formed.
    constexpr auto Check = std::array {
        step(StepKind::Instruction,
             { def(Slot::General0), memory(Slot::Operand0, Slot::None) },
             Facts {},
             Facts { Fact::OffsetIsZero }),
        step(StepKind::Instruction,
             { use(Slot::General0), immediate(3) },
             Facts {},
             Facts { Fact::OffsetIsZero }),
    };
    static_assert(isWellFormed(Check, RowResult::None) == WellFormedness::Ok);
    static_assert(isWellFormed(Check) == WellFormedness::ResultUndefined);
    static_assert(isWellFormed(std::span<Step const> {}, RowResult::None) == WellFormedness::Ok);
    static_assert(isWellFormed(WellFormedRow, RowResult::None) == WellFormedness::ResultDefined);
    CHECK(isWellFormed(Check, RowResult::None) == WellFormedness::Ok);
    CHECK(isWellFormed(WellFormedRow, RowResult::None) == WellFormedness::ResultDefined);
}

TEST_CASE("Steps.boundsOfTheCheckAreRefused")
{
    static_assert(isWellFormed(TooManyFactsRow) == WellFormedness::TooManyFacts);
    static_assert(isWellFormed(TooManyOperandsRow) == WellFormedness::TooManyOperands);
    static_assert(isWellFormed(TooManyStepsRow) == WellFormedness::TooManySteps);
    CHECK(isWellFormed(TooManyFactsRow) == WellFormedness::TooManyFacts);
    CHECK(isWellFormed(TooManyOperandsRow) == WellFormedness::TooManyOperands);
    CHECK(isWellFormed(TooManyStepsRow) == WellFormedness::TooManySteps);
}

TEST_CASE("Steps.factsAreASet")
{
    constexpr auto Guarded = Facts { Fact::SpectreGuard, Fact::HighHalfZero };
    static_assert(Guarded.contains(Fact::SpectreGuard) && Guarded.contains(Fact::HighHalfZero));
    static_assert(!Guarded.contains(Fact::OffsetIsZero));
    static_assert(Guarded.with(Fact::OffsetIsZero).containsAll(Guarded));
    static_assert(!Guarded.containsAll(Guarded.with(Fact::OffsetIsZero)));
    static_assert(Guarded.intersects(Facts { Fact::HighHalfZero, Fact::SharedLimit }));
    static_assert(!Guarded.intersects(Facts { Fact::SharedLimit }));
    static_assert(Facts {}.empty() && !Guarded.empty());
    static_assert(Facts::fromBits(Guarded.bits()) == Guarded);
    static_assert(Facts { Fact::SharedLimit }.unitedWith(Guarded).bits()
                  == Guarded.with(Fact::SharedLimit).bits());
    CHECK(Guarded.bits()
          == ((1U << static_cast<unsigned>(Fact::SpectreGuard))
              | (1U << static_cast<unsigned>(Fact::HighHalfZero))));
}

TEST_CASE("Steps.appliesUnderItsFacts")
{
    constexpr auto Clamp =
        step(StepKind::Instruction, {}, Facts { Fact::SpectreGuard }, Facts { Fact::AddressFolded });
    static_assert(appliesUnder(Clamp, Facts { Fact::SpectreGuard }));
    static_assert(appliesUnder(Clamp, Facts { Fact::SpectreGuard, Fact::HighHalfZero }));
    static_assert(!appliesUnder(Clamp, Facts {}));
    static_assert(!appliesUnder(Clamp, Facts { Fact::SpectreGuard, Fact::AddressFolded }));
    CHECK(appliesUnder(Clamp, Facts { Fact::SpectreGuard }));
    CHECK_FALSE(appliesUnder(Clamp, Facts {}));
}

TEST_CASE("Steps.slotsAreClassifiedByKindNotPosition")
{
    // Each target's additions move the enumerators (x86-64's General8 to Result1 after Pool, arm64's Folded0
    // and Folded1 after them): a slot's class is its SlotKinds row, never its place beside Vector0.
    using isoline::compiler::machine::isRegisterSlot;
    using isoline::compiler::machine::SlotKind;
    using isoline::compiler::machine::slotKindOf;
    CHECK(slotKindOf(Slot::General8) == SlotKind::General);
    CHECK(slotKindOf(Slot::Result1) == SlotKind::General);
    CHECK(slotKindOf(Slot::Float3) == SlotKind::Float);
    CHECK(slotKindOf(Slot::Vector7) == SlotKind::Vector);
    CHECK(slotKindOf(Slot::Folded0) == SlotKind::Entry);
    CHECK(isRegisterSlot(Slot::General11));
    CHECK(isRegisterSlot(Slot::Operand3));
    CHECK_FALSE(isRegisterSlot(Slot::Folded1));
    CHECK_FALSE(isRegisterSlot(Slot::FoldedLoad));
    CHECK_FALSE(isRegisterSlot(Slot::OperandAddress));
    CHECK_FALSE(isRegisterSlot(Slot::None));
}

TEST_CASE("Steps.impossibleFactCombinationsAreNotChecked")
{
    // A fact that implies another (FactImplications) never holds without it: a row is checked under the
    // combinations that can hold. A step live only where the first holds and the second not never applies,
    // and a result left undefined only there is no fault.
    for (auto const& implication: isoline::compiler::machine::FactImplications)
    {
        auto const fact = Facts { implication.fact };
        auto const implied = Facts { implication.implied };
        auto const both = fact.unitedWith(implied);
        auto const covered = std::array {
            step(StepKind::Copy, { def(Slot::Result), use(Slot::Operand0) }, implied),
            step(StepKind::Copy, { def(Slot::Result), use(Slot::Operand0) }, Facts {}, both),
        };
        CHECK(isWellFormed(covered) == WellFormedness::Ok);
        auto const impossible = std::array {
            covered[0],
            covered[1],
            step(StepKind::Copy, { def(Slot::Result), use(Slot::Operand0) }, fact, implied),
        };
        CHECK(isWellFormed(impossible) == WellFormedness::NeverApplies);
    }
    // Of a row that tests both, and of one that tests only the first: what it does not test is no fact.
    using isoline::compiler::machine::isPossible;
    auto const named = Facts { Fact::OffsetIsZero, Fact::OffsetFitsDisplacement };
    CHECK(isPossible(named, named));
    CHECK_FALSE(isPossible(Facts { Fact::OffsetIsZero }, named));
    CHECK(isPossible(Facts { Fact::OffsetFitsDisplacement }, named));
    CHECK(isPossible(Facts { Fact::OffsetIsZero }, Facts { Fact::OffsetIsZero }));
    // A row that tests the first alone is checked where it holds.
    auto const alone = std::array {
        step(StepKind::Copy, { def(Slot::Result), use(Slot::Operand0) }, Facts { Fact::OffsetIsZero }),
        step(StepKind::Copy,
             { def(Slot::Result), use(Slot::Operand0) },
             Facts {},
             Facts { Fact::OffsetIsZero }),
    };
    CHECK(isWellFormed(alone) == WellFormedness::Ok);
}

TEST_CASE("Steps.singleStepRowTakesTheFastPath")
{
    // A row of one plain instruction (register slots and Immediates, under no facts) is Single: its target
    // emits it without the step loop, making the same Writer calls (each target's test holds that). Any other
    // row is Steps.
    using isoline::compiler::machine::shapeOf;
    using isoline::compiler::machine::StepRowShape;
    auto const single =
        std::array { step(StepKind::Instruction, { def(Slot::Result), use(Slot::Operand0), immediate(3) }) };
    CHECK(shapeOf(single) == StepRowShape::Single);
    auto const underAFact = std::array { step(
        StepKind::Instruction, { def(Slot::Result), use(Slot::Operand0) }, Facts { Fact::SpectreGuard }) };
    CHECK(shapeOf(underAFact) == StepRowShape::Steps);
    auto const ofMemory =
        std::array { step(StepKind::Instruction, { def(Slot::Result), memory(Slot::Operand0, Slot::None) }) };
    CHECK(shapeOf(ofMemory) == StepRowShape::Steps);
    auto const pseudo = std::array { step(StepKind::Pseudo, { def(Slot::Result), use(Slot::Operand0) }) };
    CHECK(shapeOf(pseudo) == StepRowShape::Steps);
    CHECK(shapeOf(WellFormedRow) == StepRowShape::Steps);
    CHECK(shapeOf(std::span<Step const> {}) == StepRowShape::Steps);
}
