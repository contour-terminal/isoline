// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <concepts>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/machine/StubCalls.hpp>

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
    Step { .kind = StepKind::Copy, .count = 7 },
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
    CHECK(Guarded.bits()[0]
          == ((1U << static_cast<unsigned>(Fact::SpectreGuard))
              | (1U << static_cast<unsigned>(Fact::HighHalfZero))));
    CHECK(Guarded.bits()[1] == 0);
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
        // An iteration's facts are tested in a ForEach's body only: Steps.forEachBodyIsCheckedUnderEvery-
        // IterationFact checks theirs.
        if (isoline::compiler::machine::IterationFacts.contains(implication.fact))
            continue;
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

TEST_CASE("Steps.factsHoldOneHundredTwentyEightBits")
{
    // Stages 5 to 7 append facts past the 64th (#541's E12): a Facts holds two words, 128 bits, and a fact at
    // 64 or at 127 round-trips through bits() and fromBits(), is tested, united and evaluated like the first.
    using isoline::compiler::machine::FactBits;
    using isoline::compiler::machine::FactCapacity;
    using isoline::compiler::machine::LastFact;
    using isoline::compiler::machine::MaxStepFacts;
    STATIC_REQUIRE(std::same_as<decltype(Facts {}.bits()), FactBits>);
    STATIC_REQUIRE(FactCapacity == 128);
    STATIC_REQUIRE(static_cast<unsigned>(LastFact) < FactCapacity);
    STATIC_REQUIRE(MaxStepFacts == 8);
    constexpr auto At64 = Facts { static_cast<Fact>(64) };
    constexpr auto At127 = Facts { static_cast<Fact>(127) };
    static_assert(At64.bits() == FactBits { 0, 1 });
    static_assert(At127.bits() == FactBits { 0, uint64_t { 1 } << 63U });
    static_assert(Facts::fromBits(At127.bits()) == At127);
    static_assert(At64.contains(static_cast<Fact>(64)) && !At64.contains(static_cast<Fact>(0)));
    static_assert(!Facts { Fact::OffsetIsZero }.contains(static_cast<Fact>(64)));
    constexpr auto Both = At64.with(static_cast<Fact>(127)).unitedWith(Facts { Fact::OffsetIsZero });
    static_assert(Both.bits() == FactBits { 1, 1 | (uint64_t { 1 } << 63U) });
    static_assert(Both.containsAll(At64) && Both.containsAll(At127) && !At64.containsAll(Both));
    static_assert(Both.intersects(At127) && !At64.intersects(At127) && !At64.empty());
    static_assert(!At64.intersects(Facts { Fact::IndexWidened }));
    // A step under the 65th and the 128th bit applies under some combination of the row's facts.
    constexpr auto Row = std::to_array<Step>({
        step(StepKind::Instruction, { def(Slot::Result), use(Slot::Operand0) }, At64, At127),
        step(StepKind::Instruction, { def(Slot::Result), use(Slot::Operand0) }, At127),
        step(StepKind::Instruction, { def(Slot::Result), use(Slot::Operand0) }, {}, At64.unitedWith(At127)),
    });
    STATIC_REQUIRE(isWellFormed(Row) == WellFormedness::Ok);
    CHECK(appliesUnder(Row[0], At64));
    CHECK_FALSE(appliesUnder(Row[0], Both));
    CHECK(appliesUnder(Row[1], Both));
    CHECK_FALSE(appliesUnder(Row[2], At127));
    CHECK(appliesUnder(Row[2], Facts { Fact::OffsetIsZero }));
}

TEST_CASE("Steps.wellFormednessUnchangedAtTheWordBoundary")
{
    // A row naming facts 63 and 64, one in each word, is checked under all four combinations; an implication
    // across the boundary (64 implies 63) rules out the one that has 64 without 63, as it does within a word.
    using isoline::compiler::machine::FactImplication;
    using isoline::compiler::machine::isPossible;
    constexpr auto Low = static_cast<Fact>(63);
    constexpr auto High = static_cast<Fact>(64);
    constexpr auto Implications = std::to_array<FactImplication>({ { .fact = High, .implied = Low } });
    constexpr auto Named = Facts { Low, High };
    static_assert(isPossible(Named, Named, Implications));
    static_assert(!isPossible(Facts { High }, Named, Implications));
    static_assert(isPossible(Facts { Low }, Named, Implications));
    static_assert(isPossible(Facts { High }, Facts { High }, Implications));
    static_assert(isPossible(Facts { High }, Named));
    // Every combination defines the result: Ok under the table and without it.
    constexpr auto Covered = std::to_array<Step>({
        step(StepKind::Copy, { def(Slot::Result), use(Slot::Operand0) }, Facts { Low }),
        step(StepKind::Copy, { def(Slot::Result), use(Slot::Operand0) }, Facts {}, Facts { Low }),
        step(StepKind::Instruction, { useDef(Slot::Result) }, Facts { High }),
    });
    STATIC_REQUIRE(isWellFormed(Covered, RowResult::Defined, std::nullopt, Implications)
                   == WellFormedness::Ok);
    STATIC_REQUIRE(isWellFormed(Covered) == WellFormedness::Ok);
    // A step only where 64 holds without 63 never applies under the table; without it, it does.
    constexpr auto Impossible = std::to_array<Step>({
        Covered[0],
        Covered[1],
        step(StepKind::Instruction, { useDef(Slot::Result) }, Facts { High }, Facts { Low }),
    });
    STATIC_REQUIRE(isWellFormed(Impossible, RowResult::Defined, std::nullopt, Implications)
                   == WellFormedness::NeverApplies);
    STATIC_REQUIRE(isWellFormed(Impossible) == WellFormedness::Ok);
    // A result left undefined only where 64 holds without 63 is no fault under the table.
    constexpr auto UndefinedWhereImpossible = std::to_array<Step>({
        step(StepKind::Copy, { def(Slot::Result), use(Slot::Operand0) }, Facts { Low }),
        step(StepKind::Copy, { def(Slot::Result), use(Slot::Operand0) }, Facts {}, Facts { Low, High }),
    });
    STATIC_REQUIRE(isWellFormed(UndefinedWhereImpossible, RowResult::Defined, std::nullopt, Implications)
                   == WellFormedness::Ok);
    STATIC_REQUIRE(isWellFormed(UndefinedWhereImpossible) == WellFormedness::ResultUndefined);
    CHECK(isWellFormed(Impossible, RowResult::Defined, std::nullopt, Implications)
          == WellFormedness::NeverApplies);
}

TEST_CASE("Steps.slotSetsHoldOneHundredTwentyEightSlots")
{
    // isWellFormed()'s sets of slots (#541's E13) hold two words: a slot past 63 is held, tested and removed
    // as one in the first word is, and a row's register slots are tracked through them.
    using isoline::compiler::machine::SlotCount;
    using isoline::compiler::machine::SlotSet;
    using isoline::compiler::machine::SlotSetCapacity;
    STATIC_REQUIRE(SlotSetCapacity == 128);
    STATIC_REQUIRE(SlotCount <= SlotSetCapacity);
    constexpr auto At64 = static_cast<Slot>(64);
    constexpr auto At127 = static_cast<Slot>(127);
    constexpr auto High = SlotSet { At64, At127 };
    static_assert(High.contains(At64) && High.contains(At127) && !High.contains(Slot::Result));
    static_assert(!SlotSet { Slot::Result }.contains(At64));
    static_assert(SlotSet {}.empty() && !High.empty());
    static_assert(High.with(Slot::Result).contains(Slot::Result));
    static_assert(High.intersects(SlotSet { At127 }) && !High.intersects(SlotSet { Slot::General0 }));
    static_assert(High.minus(SlotSet { At64 }) == SlotSet { At127 });
    static_assert(High.minus(High).empty());
    static_assert(High.unitedWith(SlotSet { Slot::General0 }).minus(SlotSet { Slot::General0 }) == High);
    static_assert(SlotSet { Slot::None }.contains(Slot::None)
                  && !SlotSet { Slot::None }.contains(Slot::General26));
    // The last slot, at its word's end or past it, is constrained as the first: read before defined.
    constexpr auto Last = std::to_array<Step>({
        step(StepKind::Copy, { def(Slot::Result), use(Slot::General26) }),
    });
    STATIC_REQUIRE(isWellFormed(Last) == WellFormedness::ReadBeforeDefined);
    constexpr auto Defined = std::to_array<Step>({
        step(StepKind::Constant, { def(Slot::General26), immediate(1) }),
        step(StepKind::Copy, { def(Slot::Result), use(Slot::General26) }),
    });
    STATIC_REQUIRE(isWellFormed(Defined) == WellFormedness::Ok);
    CHECK(High.contains(At127));
}

TEST_CASE("Steps.rowFormsAreShared")
{
    // The row forms of #528's E2: a step's form or condition that names its selection row's.
    using isoline::compiler::machine::isRowForm;
    using isoline::compiler::machine::resolveRowCondition;
    using isoline::compiler::machine::resolveRowForm;
    using isoline::compiler::machine::rowAlternate;
    using isoline::compiler::machine::rowCondition;
    using isoline::compiler::machine::rowForm;
    using isoline::compiler::machine::RowFormValue;
    enum class Form : uint8_t
    {
        Add,
        AddImmediate,
        Sub,
    };
    enum class Condition : uint8_t
    {
        Equal,
        Below,
    };
    constexpr auto Main =
        rowForm({ def(Slot::Result), use(Slot::Operand0) }, Facts { Fact::ImmediateEncodes });
    constexpr auto Alternate = rowAlternate({ def(Slot::Result), use(Slot::Operand0) });
    static_assert(Main.kind == StepKind::Instruction && Main.form == RowFormValue && Main.count == 2);
    static_assert(Main.when == Facts { Fact::ImmediateEncodes });
    static_assert(isRowForm(Main.form) && isRowForm(Alternate.form) && !isRowForm(0));
    CHECK(resolveRowForm(Main.form, Form::Add, Form::AddImmediate) == Form::Add);
    CHECK(resolveRowForm(Alternate.form, Form::Add, Form::AddImmediate) == Form::AddImmediate);
    CHECK(resolveRowForm(static_cast<uint16_t>(Form::Sub), Form::Add, Form::AddImmediate) == Form::Sub);
    constexpr auto Code = rowCondition();
    static_assert(Code.slot == Slot::Condition && Code.role == Role::Value);
    CHECK(resolveRowCondition(Code.value, Condition::Below) == Condition::Below);
    CHECK(resolveRowCondition(0, Condition::Below) == Condition::Equal);
}

TEST_CASE("Steps.stubCallWordsFollowTheRow")
{
    // #528's E6: a stub row's words in order, an operand's its register and every other word materialized at
    // its turn; a row naming an operand or immediate past an instruction's, or too many words, is refused.
    using isoline::compiler::RuntimeStub;
    using isoline::compiler::machine::MaxStubWords;
    using isoline::compiler::machine::stubCallRowOf;
    using isoline::compiler::machine::StubResult;
    using isoline::compiler::machine::stubWordRegisters;
    namespace stubWords = isoline::compiler::machine::stubWords;
    constexpr auto Row = stubCallRowOf(
        "Example",
        RuntimeStub::FloatRound,
        7,
        StubResult::Value,
        { stubWords::parameter(), stubWords::operand(1), stubWords::immediate(0), stubWords::constant(42) });
    STATIC_REQUIRE(isWellFormed(Row, 2, 1));
    STATIC_REQUIRE_FALSE(isWellFormed(Row, 1, 1));
    STATIC_REQUIRE_FALSE(isWellFormed(Row, 2, 0));
    constexpr auto TooMany = stubCallRowOf("TooMany",
                                           RuntimeStub::FloatRound,
                                           0,
                                           StubResult::None,
                                           { stubWords::parameter(),
                                             stubWords::parameter(),
                                             stubWords::parameter(),
                                             stubWords::parameter(),
                                             stubWords::parameter() });
    STATIC_REQUIRE(TooMany.count == MaxStubWords + 1);
    STATIC_REQUIRE_FALSE(isWellFormed(TooMany, 4, 4));
    // Each call in the words' order: a register number per word, 100 + operand for an operand, else the next
    // materialized constant's.
    auto calls = std::vector<uint64_t> {};
    auto const immediates = std::array<uint64_t, 1> { 9 };
    auto const registers = stubWordRegisters<uint64_t>(
        Row,
        immediates,
        [&](uint8_t operand) {
            calls.push_back(100U + operand);
            return uint64_t { 100U + operand };
        },
        [&](uint64_t value) {
            calls.push_back(value);
            return value;
        });
    CHECK(calls == std::vector<uint64_t> { 7, 101, 9, 42 });
    CHECK(registers == std::array<uint64_t, MaxStubWords> { 7, 101, 9, 42 });
}

TEST_CASE("Steps.stubCallHalfWordsNameTheCallsHalf")
{
    // A StubResult::Halves row (#537's swizzle): operandLow and operandHigh name the same half in both calls,
    // operandHalf the call's own; a half word in a row of any other result is refused.
    using isoline::compiler::RuntimeStub;
    using isoline::compiler::machine::isHalfWord;
    using isoline::compiler::machine::MaxStubWords;
    using isoline::compiler::machine::stubCallRowOf;
    using isoline::compiler::machine::StubResult;
    using isoline::compiler::machine::StubWordKind;
    using isoline::compiler::machine::stubWordRegistersOf;
    namespace stubWords = isoline::compiler::machine::stubWords;
    constexpr auto Row = stubCallRowOf("Halves",
                                       RuntimeStub::VectorSwizzle,
                                       0,
                                       StubResult::Halves,
                                       { stubWords::operandLow(0),
                                         stubWords::operandHigh(0),
                                         stubWords::operandHalf(1),
                                         stubWords::constant(5) });
    STATIC_REQUIRE(isWellFormed(Row, 2, 0));
    STATIC_REQUIRE_FALSE(isWellFormed(Row, 1, 0));
    STATIC_REQUIRE_FALSE(isWellFormed(
        stubCallRowOf(
            "Whole", RuntimeStub::VectorSwizzle, 0, StubResult::Value, { stubWords::operandHalf(0) }),
        2,
        0));
    STATIC_REQUIRE(isHalfWord(StubWordKind::OperandHalf));
    STATIC_REQUIRE_FALSE(isHalfWord(StubWordKind::Operand));
    // A half's register is 10 × operand + half; a materialized constant's its value.
    auto const halfRegister = [](uint8_t operand, uint8_t half) {
        return uint64_t { (10U * operand) + half };
    };
    auto const operandRegister = [](uint8_t operand) {
        return uint64_t { 100U + operand };
    };
    auto const materialize = [](uint64_t value) {
        return value;
    };
    CHECK(stubWordRegistersOf<uint64_t>(Row, 0, {}, operandRegister, halfRegister, materialize)
          == std::array<uint64_t, MaxStubWords> { 0, 1, 10, 5 });
    CHECK(stubWordRegistersOf<uint64_t>(Row, 1, {}, operandRegister, halfRegister, materialize)
          == std::array<uint64_t, MaxStubWords> { 0, 1, 11, 5 });
}

namespace
{

using isoline::compiler::machine::endForEach;
using isoline::compiler::machine::forEach;
using isoline::compiler::machine::iterationIndex;

/// The instruction's immediate @p which + @p stride × the iteration's index, in a ForEach's body.
constexpr StepOperand stridedImmediate(uint8_t which, int32_t stride)
{
    return { .slot = Slot::IterationImmediate, .role = Role::Value, .a = which, .value = stride };
}

/// A loop as the shuffle's SSE2 fallback has one: the result starts as operand 0, and each iteration not in
/// place makes a word (one instruction of a whole word, three of two bytes) and inserts it into a new
/// register, which the result then is.
constexpr auto WordLoop = std::array {
    step(StepKind::Bind, { def(Slot::Result), use(Slot::Operand0) }),
    forEach(0, 8, Slot::Result, Slot::Vector0),
    step(StepKind::Instruction,
         { def(Slot::General0), use(Slot::Operand1), stridedImmediate(0, 2) },
         Facts { Fact::WordWhole },
         Facts { Fact::WordInPlace }),
    step(StepKind::Instruction,
         { def(Slot::General1), use(Slot::Operand0), stridedImmediate(0, 2) },
         {},
         Facts { Fact::WordWhole }),
    step(StepKind::Instruction,
         { useDef(Slot::General1), immediate(8) },
         Facts { Fact::WordLowOdd },
         Facts { Fact::WordWhole }),
    step(StepKind::Instruction, { def(Slot::General0), use(Slot::General1) }, {}, Facts { Fact::WordWhole }),
    step(StepKind::Instruction,
         { def(Slot::Vector0), use(Slot::Result), use(Slot::General0), iterationIndex() },
         {},
         Facts { Fact::WordInPlace }),
    endForEach(),
};

} // namespace

TEST_CASE("Steps.forEachBodyIsCheckedUnderEveryIterationFact")
{
    STATIC_REQUIRE(isWellFormed(WordLoop) == WellFormedness::Ok);

    // A register the body defines under one iteration fact and reads without it.
    auto partial = WordLoop;
    partial[5].unless = Facts { Fact::WordWhole, Fact::WordLowOdd };
    CHECK(isWellFormed(partial) == WellFormedness::ReadBeforeDefined);

    // A body step no combination of the iteration's facts applies.
    auto never = WordLoop;
    never[4].when = Facts { Fact::WordLowOdd, Fact::WordWhole };
    CHECK(isWellFormed(never) == WellFormedness::NeverApplies);

    // A word in place is whole (FactImplications): a step of a word in place and not whole is never checked,
    // and never applies.
    auto impossible = std::vector<Step>(WordLoop.begin(), WordLoop.end());
    impossible.insert(impossible.begin() + 2,
                      step(StepKind::Instruction,
                           { def(Slot::General3), use(Slot::Operand0) },
                           Facts { Fact::WordInPlace },
                           Facts { Fact::WordWhole }));
    CHECK(isWellFormed(impossible) == WellFormedness::NeverApplies);

    // An iteration's fact, index or strided immediate outside the body.
    auto outside = std::array {
        step(StepKind::Instruction, { def(Slot::Result), use(Slot::Operand0) }, Facts { Fact::WordWhole }),
        step(
            StepKind::Instruction, { def(Slot::Result), use(Slot::Operand1) }, {}, Facts { Fact::WordWhole }),
    };
    CHECK(isWellFormed(outside) == WellFormedness::IterationOutsideForEach);
    auto const index = std::array { step(StepKind::Instruction, { def(Slot::Result), iterationIndex() }) };
    CHECK(isWellFormed(index) == WellFormedness::IterationOutsideForEach);
    auto const strided =
        std::array { step(StepKind::Instruction, { def(Slot::Result), stridedImmediate(1, 2) }) };
    CHECK(isWellFormed(strided) == WellFormedness::IterationOutsideForEach);
    // The instruction's own facts hold in the body too.
    auto instruction = WordLoop;
    instruction[6].when = Facts { Fact::VexEncoding };
    instruction[6].unless = Facts { Fact::WordInPlace };
    CHECK(isWellFormed(instruction) == WellFormedness::Ok);

    // The loop's own shape: closed, not nested, under no fact, of a bound of 1 to MaxForEachIterations.
    auto unclosed = std::vector<Step>(WordLoop.begin(), WordLoop.end() - 1);
    CHECK(isWellFormed(unclosed) == WellFormedness::MalformedForEach);
    auto const unopened =
        std::array { step(StepKind::Instruction, { def(Slot::Result), use(Slot::Operand0) }), endForEach() };
    CHECK(isWellFormed(unopened) == WellFormedness::MalformedForEach);
    auto nested = std::vector<Step>(WordLoop.begin(), WordLoop.end());
    nested.insert(nested.begin() + 2, forEach(0, 2));
    CHECK(isWellFormed(nested) == WellFormedness::MalformedForEach);
    auto conditional = WordLoop;
    conditional[1].unless = Facts { Fact::VexEncoding };
    CHECK(isWellFormed(conditional) == WellFormedness::MalformedForEach);
    for (auto const bound: { 0, isoline::compiler::machine::MaxForEachIterations + 1 })
    {
        auto unbounded = WordLoop;
        unbounded[1] = forEach(0, bound, Slot::Result, Slot::Vector0);
        CHECK(isWellFormed(unbounded) == WellFormedness::MalformedForEach);
    }
}

TEST_CASE("Steps.forEachRefusesASlotDefinedTwiceAcrossIterations")
{
    // The body defines a register defined before the loop: the second iteration would define it again.
    auto again = WordLoop;
    again[5] = step(
        StepKind::Instruction, { def(Slot::Result), use(Slot::General1) }, {}, Facts { Fact::WordWhole });
    CHECK(isWellFormed(again) == WellFormedness::DefinedTwice);

    // The carry is the next register's at the end of an iteration, never the body's own definition.
    auto carried = WordLoop;
    carried[6].operands[0] = def(Slot::Result);
    CHECK(isWellFormed(carried) == WellFormedness::DefinedTwice);

    // The next register is the body's own: defined before the loop, it would be defined twice.
    auto early = std::vector<Step>(WordLoop.begin(), WordLoop.end());
    early.insert(early.begin(), step(StepKind::Instruction, { def(Slot::Vector0), use(Slot::Operand1) }));
    CHECK(isWellFormed(early) == WellFormedness::DefinedTwice);

    // A register of an iteration is its own: after the loop it is undefined, though each iteration defines
    // it.
    auto escaping = std::vector<Step>(WordLoop.begin(), WordLoop.end());
    escaping.push_back(step(StepKind::Instruction, { useDef(Slot::Result), use(Slot::General1) }));
    CHECK(isWellFormed(escaping) == WellFormedness::ReadBeforeDefined);

    // The carry must be defined before the loop, and be a register a step defines: no operand, no value.
    auto unset = WordLoop;
    unset[0].operands[0] = def(Slot::General3);
    CHECK(isWellFormed(unset) == WellFormedness::ReadBeforeDefined);
    auto operand = WordLoop;
    operand[1] = forEach(0, 8, Slot::Operand0, Slot::Vector0);
    CHECK(isWellFormed(operand) == WellFormedness::MalformedForEach);
    auto same = WordLoop;
    same[1] = forEach(0, 8, Slot::Result, Slot::Result);
    CHECK(isWellFormed(same) == WellFormedness::MalformedForEach);

    // An accumulator defined before the loop and rewritten in place by every iteration needs no carry, and a
    // temporary each iteration defines anew is the iteration's own.
    static constexpr auto Accumulating = std::array {
        step(StepKind::Instruction, { def(Slot::Result), use(Slot::Operand0) }),
        forEach(0, 4),
        step(StepKind::Instruction, { def(Slot::General0), use(Slot::Operand1), iterationIndex() }),
        step(StepKind::Instruction, { useDef(Slot::Result), use(Slot::General0) }, Facts { Fact::WordWhole }),
        endForEach(),
    };
    STATIC_REQUIRE(isWellFormed(Accumulating) == WellFormedness::Ok);
}

TEST_CASE("Steps.stubCallOperandBitsAreTheOperandsRegister")
{
    // #538's rounding stub: an operandBits word is the register the target's operandRegister gives (the
    // operand's bits, which the target moved to a General register before the words), in its word's turn; one
    // past an instruction's operands is refused, in a row of any result.
    using isoline::compiler::RuntimeStub;
    using isoline::compiler::machine::MaxStubWords;
    using isoline::compiler::machine::stubCallRowOf;
    using isoline::compiler::machine::StubResult;
    using isoline::compiler::machine::stubWordRegisters;
    namespace stubWords = isoline::compiler::machine::stubWords;
    constexpr auto Row = stubCallRowOf("Round",
                                       RuntimeStub::FloatRound,
                                       3,
                                       StubResult::Bits,
                                       { stubWords::parameter(), stubWords::operandBits(0) });
    STATIC_REQUIRE(isWellFormed(Row, 1, 0));
    STATIC_REQUIRE_FALSE(isWellFormed(Row, 0, 0));
    auto calls = std::vector<uint64_t> {};
    auto const registers = stubWordRegisters<uint64_t>(
        Row,
        std::span<uint64_t const> {},
        [&](uint8_t operand) {
            calls.push_back(200U + operand);
            return uint64_t { 200U + operand };
        },
        [&](uint64_t value) {
            calls.push_back(value);
            return value;
        });
    CHECK(calls == std::vector<uint64_t> { 3, 200 });
    CHECK(registers[1] == 200);
}

namespace
{

using isoline::compiler::machine::edge;
using isoline::compiler::machine::edgeList;
using isoline::compiler::machine::forEachExpandedOperand;
using isoline::compiler::machine::forEachOperand;
using isoline::compiler::machine::iterationLocation;
using isoline::compiler::machine::iterationOperand;
using isoline::compiler::machine::spread;
using isoline::compiler::machine::spreadCount;
using isoline::compiler::machine::SpreadRule;

/// What forEachExpandedOperand() visits: each operand's slot and, for a spread's element, its index.
struct Visited
{
    Slot slot;                          ///< The operand's.
    std::optional<std::size_t> element; ///< Its element, of a spread.

    constexpr bool operator==(Visited const&) const = default;
};

/// @p operands expanded, a list of @p rule having @p size elements and every other list none.
std::vector<Visited> expandedOf(std::span<StepOperand const> operands, SpreadRule rule, std::size_t size)
{
    auto visited = std::vector<Visited> {};
    forEachExpandedOperand(
        operands,
        [rule, size](SpreadRule asked) { return asked == rule ? size : std::size_t { 0 }; },
        [&visited](StepOperand const& operand, std::optional<std::size_t> element) {
            visited.push_back(Visited { .slot = operand.slot, .element = element });
        });
    return visited;
}

/// A call's arguments copied into a register each, then a pseudo of them all: a ForEach over the
/// spread, its element read, a register of its own defined per iteration under the iteration's facts.
constexpr auto ArgumentLoop = std::array {
    forEachOperand(SpreadRule::WasmArguments),
    step(StepKind::Instruction, { def(Slot::General0), iterationOperand() }, Facts { Fact::InRegister }),
    step(StepKind::Instruction, { def(Slot::General0), iterationLocation() }, {}, Facts { Fact::InRegister }),
    step(StepKind::Instruction, { use(Slot::General0) }, Facts { Fact::IsFloat }),
    endForEach(),
    step(StepKind::Pseudo, { spread(SpreadRule::WasmArguments) }),
};

} // namespace

TEST_CASE("Steps.spreadExpandsInOperandOrder")
{
    // A switch's operands: its index, its count of targets (a spread's count, one immediate), then each
    // successor's label from the first on: three, in order, after the operands before them.
    constexpr auto Operands = std::array {
        use(Slot::Operand0), spreadCount(SpreadRule::Edges, 1), immediate(2), edgeList(0), immediate(9)
    };
    auto const visited = expandedOf(Operands, SpreadRule::Edges, 3);
    CHECK(visited
          == std::vector<Visited> {
              { .slot = Slot::Operand0, .element = std::nullopt },
              { .slot = Slot::SpreadCount, .element = std::nullopt },
              { .slot = Slot::Immediate, .element = std::nullopt },
              { .slot = Slot::EdgeList, .element = 0 },
              { .slot = Slot::EdgeList, .element = 1 },
              { .slot = Slot::EdgeList, .element = 2 },
              { .slot = Slot::Immediate, .element = std::nullopt },
          });
    // A spread from its second element on, of a list of none, and of another rule's list.
    constexpr auto Arguments = std::array { spread(SpreadRule::WasmArguments, 1), use(Slot::Operand1) };
    CHECK(expandedOf(Arguments, SpreadRule::WasmArguments, 3)
          == std::vector<Visited> { { .slot = Slot::Spread, .element = 1 },
                                    { .slot = Slot::Spread, .element = 2 },
                                    { .slot = Slot::Operand1, .element = std::nullopt } });
    CHECK(expandedOf(Arguments, SpreadRule::WasmArguments, 0)
          == std::vector<Visited> { { .slot = Slot::Operand1, .element = std::nullopt } });
    CHECK(expandedOf(Arguments, SpreadRule::Results, 5)
          == std::vector<Visited> { { .slot = Slot::Operand1, .element = std::nullopt } });
    // A spread is a value: in any other role it is refused.
    auto defined = std::array { step(StepKind::Pseudo, { spread(SpreadRule::Results) }) };
    defined[0].operands[0].role = Role::Def;
    CHECK(isWellFormed(defined, RowResult::None) == WellFormedness::MalformedOperand);
}

TEST_CASE("Steps.dynamicForEachIsCheckedOnce")
{
    // A ForEach over a spread has no bound but the instruction's list: its body is checked once per
    // combination of its facts, as every iteration begins as the first.
    STATIC_REQUIRE(isWellFormed(ArgumentLoop, RowResult::None) == WellFormedness::Ok);
    STATIC_REQUIRE(isoline::compiler::machine::iteratesOverSpread(ArgumentLoop[0]));

    // Its register is the iteration's own: read after the loop, it is undefined.
    auto after = std::array<Step, ArgumentLoop.size() + 1> {};
    std::ranges::copy(ArgumentLoop, after.begin());
    after.back() = step(StepKind::Instruction, { use(Slot::General0) });
    CHECK(isWellFormed(after, RowResult::None) == WellFormedness::ReadBeforeDefined);

    // An iteration's element outside the loop's body.
    constexpr auto Outside =
        std::array { step(StepKind::Instruction, { def(Slot::Result), iterationOperand() }) };
    STATIC_REQUIRE(isWellFormed(Outside) == WellFormedness::IterationOutsideForEach);

    // A spread of no rule as its bound: refused as the operand it is.
    auto unknown = ArgumentLoop;
    unknown[0].operands[0].b = 0xFF;
    CHECK(isWellFormed(unknown, RowResult::None) == WellFormedness::MalformedOperand);
}

TEST_CASE("Steps.edgeListIsTheSuccessors")
{
    // A jump's label, a switch's every label, and a trap's block of no successor (SetEdges of none).
    constexpr auto Jump = std::array { step(StepKind::Instruction, { edge(0) }) };
    STATIC_REQUIRE(isWellFormed(Jump, RowResult::None) == WellFormedness::Ok);
    STATIC_REQUIRE(Jump[0].operands[0].slot == Slot::Edge);
    STATIC_REQUIRE(Jump[0].operands[0].a == 0);
    constexpr auto Switch = std::array { step(
        StepKind::Pseudo, { use(Slot::Operand0), spreadCount(SpreadRule::Edges, 1), edgeList() }) };
    STATIC_REQUIRE(isWellFormed(Switch, RowResult::None) == WellFormedness::Ok);
    STATIC_REQUIRE(isoline::compiler::machine::spreadRuleOf(edgeList()) == SpreadRule::Edges);
    constexpr auto Trap =
        std::array { isoline::compiler::machine::setEdges(), step(StepKind::Trap, { immediate(0) }) };
    STATIC_REQUIRE(isWellFormed(Trap, RowResult::None) == WellFormedness::Ok);
    constexpr auto Edges = std::array { isoline::compiler::machine::setEdges({ edge(1), edgeList(2) }) };
    STATIC_REQUIRE(isWellFormed(Edges, RowResult::None) == WellFormedness::Ok);

    // SetEdges of anything but edges, and an edge defined.
    constexpr auto NotEdges = std::array { isoline::compiler::machine::setEdges({ use(Slot::Operand0) }) };
    STATIC_REQUIRE(isWellFormed(NotEdges, RowResult::None) == WellFormedness::MalformedOperand);
    auto defined = Jump;
    defined[0].operands[0].role = Role::Use;
    CHECK(isWellFormed(defined, RowResult::None) == WellFormedness::MalformedOperand);

    // An entry operand: one immediate, into the Entry pseudo-instruction's operand `form`.
    constexpr auto Entry = std::array { isoline::compiler::machine::entryOperand(0, immediate(1)) };
    STATIC_REQUIRE(isWellFormed(Entry, RowResult::None) == WellFormedness::Ok);
    STATIC_REQUIRE(Entry[0].kind == StepKind::EntryOperand);
    STATIC_REQUIRE(Entry[0].form == 0);
    STATIC_REQUIRE(Entry[0].count == 1);
    auto registerEntry = Entry;
    registerEntry[0].operands[0] = use(Slot::Operand0);
    CHECK(isWellFormed(registerEntry, RowResult::None) == WellFormedness::MalformedOperand);
}

TEST_CASE("Steps.stubCallDefinesOnlyItsResult")
{
    using isoline::compiler::RuntimeStub;
    using isoline::compiler::machine::stubCallStep;
    // array.copy's call: three words, no value; and a call whose value is a register of the row's.
    constexpr auto Copy = std::array {
        step(StepKind::Instruction, { def(Slot::General0) }),
        stubCallStep(RuntimeStub::CopyElements,
                     { use(Slot::General0), use(Slot::Operand0), use(Slot::Operand1) }),
        step(StepKind::Instruction, { def(Slot::Result) }),
    };
    static_assert(isWellFormed(Copy) == WellFormedness::Ok, "a stub call of words alone defines nothing");
    static_assert(Copy[1].form == std::to_underlying(RuntimeStub::CopyElements) && Copy[1].count == 3);
    constexpr auto Valued = std::array {
        stubCallStep(RuntimeStub::CopyElements, { use(Slot::Operand0), use(Slot::Operand1) }, Slot::Result),
    };
    static_assert(isWellFormed(Valued) == WellFormedness::Ok, "a stub call defines its result");
    static_assert(Valued[0].count == 3 && Valued[0].operands[2].role == Role::Def);

    // A word defined, a word rewritten, and two results.
    auto wordDefined = Valued;
    wordDefined[0].operands[0] = def(Slot::General1);
    CHECK(isWellFormed(wordDefined) == WellFormedness::MalformedStubCall);
    auto rewritten = Valued;
    rewritten[0].operands[2].role = Role::UseDef;
    CHECK(isWellFormed(rewritten, RowResult::None) == WellFormedness::MalformedStubCall);
    constexpr auto Two = std::array {
        stubCallStep(RuntimeStub::CopyElements, { use(Slot::Operand0), def(Slot::General1) }, Slot::Result),
    };
    CHECK(isWellFormed(Two) == WellFormedness::MalformedStubCall);
    // The value defined twice: by the call, then again.
    constexpr auto Again = std::array {
        stubCallStep(RuntimeStub::CopyElements, { use(Slot::Operand0) }, Slot::General0),
        step(StepKind::Instruction, { def(Slot::General0) }),
        step(StepKind::Instruction, { def(Slot::Result) }),
    };
    CHECK(isWellFormed(Again) == WellFormedness::DefinedTwice);
}

TEST_CASE("Steps.slotRegistersBindAndUnbindBySlot")
{
    enum class Register : uint32_t
    {
    };
    auto registers = isoline::compiler::machine::SlotRegisters<Register> {};
    // None is bound at first, the highest slot's index included.
    CHECK_FALSE(registers[std::to_underlying(Slot::Result)].has_value());
    CHECK_FALSE(registers[std::to_underlying(Slot::None)].has_value());
    registers.bind(Slot::General38, Register { 7 });
    registers.bind(Slot::Result, Register { 3 });
    CHECK(registers[std::to_underlying(Slot::General38)] == Register { 7 });
    CHECK(registers[std::to_underlying(Slot::Result)] == Register { 3 });
    CHECK(registers.contains(Slot::General38));
    CHECK_FALSE(registers.contains(Slot::General37));
    // Rebinding replaces; binding none, or unbinding, leaves it unbound.
    registers.bind(Slot::Result, Register { 4 });
    CHECK(registers[std::to_underlying(Slot::Result)] == Register { 4 });
    registers.bind(Slot::Result, std::optional<Register> {});
    CHECK_FALSE(registers[std::to_underlying(Slot::Result)].has_value());
    registers.unbind(Slot::General38);
    CHECK_FALSE(registers.contains(Slot::General38));
}

TEST_CASE("Steps.reserveNamesARegisterSlot")
{
    // A Reserve step (a Derive of the target's reserving provider) names the register slot a later step
    // defines by its immediate: one past the slots (which would shift by 64 or more) or of no register is
    // refused as the operand it is, rather than reported as a reserve nothing consumed.
    constexpr auto Reserving = uint16_t { 7 };
    auto const reserveOf = [](int32_t value) {
        auto reserve = step(StepKind::Derive, { immediate(value) });
        reserve.derive = Reserving;
        return std::array { reserve,
                            step(StepKind::Instruction, { def(Slot::Result), use(Slot::Operand0) }) };
    };
    CHECK(isWellFormed(reserveOf(std::to_underlying(Slot::Result)), RowResult::Defined, Reserving)
          == WellFormedness::Ok);
    CHECK(isWellFormed(reserveOf(200), RowResult::Defined, Reserving) == WellFormedness::MalformedOperand);
    CHECK(isWellFormed(reserveOf(-1), RowResult::Defined, Reserving) == WellFormedness::MalformedOperand);
    CHECK(isWellFormed(reserveOf(std::to_underlying(Slot::Immediate)), RowResult::Defined, Reserving)
          == WellFormedness::MalformedOperand);
}

TEST_CASE("Steps.factsRoundTripThroughTheirBits")
{
    using isoline::compiler::machine::Fact;
    using isoline::compiler::machine::Facts;
    auto const facts = Facts { Fact::IndexClamp, Fact::ResultAreaPastAddress };
    CHECK(Facts::fromBits(facts.bits()) == facts);
    CHECK(Facts::fromBits({}).empty());
}

TEST_CASE("Steps.providerTablesHoldEachProviderAtItsIndex")
{
    enum class Provider : uint8_t
    {
        First,
        Second,
    };
    struct Row
    {
        Provider provider;
    };
    using isoline::compiler::machine::isProviderTable;
    auto rows = std::array { Row { Provider::First }, Row { Provider::Second } };
    CHECK(isProviderTable(rows, &Row::provider));
    std::swap(rows[0], rows[1]);
    CHECK_FALSE(isProviderTable(rows, &Row::provider));
}
