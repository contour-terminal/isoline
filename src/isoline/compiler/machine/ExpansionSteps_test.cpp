// SPDX-License-Identifier: Apache-2.0
// The post-allocation step dialect (#528's E8): its well-formedness refuses what could clear an exclusive
// monitor.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/machine/ExpansionInterpreter.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/Frames.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Routines.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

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
consteval auto withAccessInPair(ExpansionAccess access)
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

/// As many labels as a body may bind, each branched to right before it is bound. A consteval function, not a
/// lambda: MSVC calls no immediate function of a lambda's own values (C7595).
consteval auto branchChain()
{
    auto steps = std::array<machine::ExpansionStep, 2 * machine::MaxExpansionLabels> {};
    for (auto const which: std::views::iota(std::size_t { 0 }, machine::MaxExpansionLabels))
    {
        auto const target = static_cast<uint8_t>(which);
        steps[2 * which] = branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, target);
        steps[(2 * which) + 1] = bind(target);
    }
    return steps;
}

/// @p Count sections of no steps, one after another, section k entered at label k.
template <std::size_t Count>
consteval auto emptySections()
{
    auto steps = std::array<machine::ExpansionStep, 2 * Count> {};
    for (auto const which: std::views::iota(std::size_t { 0 }, Count))
    {
        steps[2 * which] = defer(machine::DeferredOrder::Body, static_cast<uint8_t>(which));
        steps[(2 * which) + 1] = endDefer();
    }
    return steps;
}

} // namespace

TEST_CASE("ExpansionSteps.memoryBetweenExclusivePairIsRefused")
{
    static_assert(isWellFormedExpansion(RetryLoop) == ExpansionWellFormedness::Ok);
    STATIC_CHECK(isWellFormedExpansion(withAccessInPair(ExpansionAccess::Memory))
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

TEST_CASE("ExpansionSteps.factsHoldOneHundredTwentyEightBits")
{
    // The facts are two words (#541's L5): one on each side of the boundary, and the last, are facts of their
    // own in every operation.
    constexpr auto Low = static_cast<ExpansionFact>(63);
    constexpr auto High = static_cast<ExpansionFact>(64);
    constexpr auto Last = static_cast<ExpansionFact>(127);
    STATIC_CHECK(machine::ExpansionFactCapacity == 128);
    constexpr auto Both = ExpansionFacts { Low, High };
    STATIC_CHECK(Both.contains(Low));
    STATIC_CHECK(Both.contains(High));
    STATIC_CHECK_FALSE(Both.contains(Last));
    STATIC_CHECK_FALSE(Both.contains(static_cast<ExpansionFact>(0)));
    STATIC_CHECK(Both.with(Last).contains(Last));
    STATIC_CHECK(ExpansionFacts { Low }.unitedWith(ExpansionFacts { High }) == Both);
    STATIC_CHECK(Both.containsAll(ExpansionFacts { High }));
    STATIC_CHECK_FALSE(ExpansionFacts { Low }.containsAll(Both));
    STATIC_CHECK(Both.intersects(ExpansionFacts { High, Last }));
    STATIC_CHECK_FALSE(Both.intersects(ExpansionFacts { Last }));
    STATIC_CHECK_FALSE(ExpansionFacts { High }.empty());
    STATIC_CHECK(Both.intersectedWith(ExpansionFacts { High, Last }) == ExpansionFacts { High });
    STATIC_CHECK(Both.without(ExpansionFacts { High, Last }) == ExpansionFacts { Low });
    STATIC_CHECK(ExpansionFacts::fromBits(Both.bits()) == Both);
    // A step under a fact of the second word is emitted where it holds, alone.
    constexpr auto Steps = std::to_array({ when(ExpansionFacts { High }, instruction(First, {})),
                                           unless(ExpansionFacts { High }, instruction(Second, {})) });
    using Visited = std::vector<std::pair<uint16_t, int>>;
    CHECK(visitedOf(Steps, ExpansionFacts { High }, 0) == Visited { { First, -1 } });
    CHECK(visitedOf(Steps, ExpansionFacts { Low }, 0) == Visited { { Second, -1 } });
}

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
    // The facts are a set of their own, 128 at most.
    STATIC_CHECK(ExpansionFacts { ExpansionFact::Leaf }.contains(ExpansionFact::Leaf));
    STATIC_CHECK_FALSE(ExpansionFacts { ExpansionFact::Leaf }.contains(ExpansionFact::HasFrame));
    STATIC_CHECK(machine::ExpansionFactCount <= machine::ExpansionFactCapacity);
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
        instruction(After,
                    { role(machine::ExpansionRole::FramePointer),
                      physical(5),
                      stateField(machine::StateField::Pending) }),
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
    // A body binds up to sixteen labels, 0 to 15, of up to 96 steps (#541's L7) of up to six operands.
    STATIC_CHECK(machine::MaxExpansionLabels == 16);
    STATIC_CHECK(machine::MaxExpansionSteps == 96);
    STATIC_CHECK(machine::MaxExpansionOperands == 6);
    constexpr auto Chain = branchChain();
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

namespace
{

using machine::DeferredOrder;
using machine::ExpansionRecord;
using machine::FunctionLabel;
using machine::MachineOperand;

/// Labels of the recording sink: numbers, in the order made.
using TestLabel = int;

/// A sink that records what the interpreter asks of it, one line per call.
class RecordingSink
{
  public:
    explicit RecordingSink(machine::Architecture architecture): _architecture { architecture } {}

    [[nodiscard]] TestLabel label() { return _labels++; }

    void bind(TestLabel label) { _lines.push_back(std::format("bind {}", label)); }

    void instruction(uint16_t form, std::span<MachineOperand const> operands)
    {
        _lines.push_back(std::format("instruction {} of {}", form, operands.size()));
    }

    void branch(uint16_t form,
                std::span<MachineOperand const> /*operands*/,
                TestLabel label,
                machine::ExpansionReach reach)
    {
        _lines.push_back(std::format(
            "branch {} to {}{}", form, label, reach == machine::ExpansionReach::Function ? " far" : ""));
    }

    void emitCode(std::span<std::byte const> code) { _code.insert(_code.end(), code.begin(), code.end()); }

    [[nodiscard]] machine::Architecture architecture() const noexcept { return _architecture; }

    void recordReturnAddress(uint32_t instruction)
    {
        _lines.push_back(std::format("return address of {}", instruction));
    }

    void recordFrame(isoline::compiler::ReturnAddressSigning signing)
    {
        _lines.push_back(std::format("frame {}", std::to_underlying(signing)));
    }

    void recordUnwind(isoline::compiler::UnwindOperation operation, uint8_t registerNumber, uint32_t size)
    {
        _lines.push_back(std::format("unwind {} {} {}", std::to_underlying(operation), registerNumber, size));
    }

    /// Records @p line, for the trait.
    void note(std::string line) { _lines.push_back(std::move(line)); }

    [[nodiscard]] std::vector<std::string> const& lines() const noexcept { return _lines; }
    [[nodiscard]] std::vector<std::byte> const& code() const noexcept { return _code; }

  private:
    machine::Architecture _architecture;
    TestLabel _labels = 100;
    std::vector<std::string> _lines;
    std::vector<std::byte> _code;
};

/// A trait of the members the tests' bodies read: sections kept, records and stub calls noted on the sink.
class RecordingTrait
{
  public:
    explicit RecordingTrait(RecordingSink& sink): _sink { &sink } {}

    [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _operands; }

    [[nodiscard]] MachineOperand role(machine::ExpansionRole role, uint8_t /*index*/) const noexcept
    {
        auto const number = role == machine::ExpansionRole::ExecutionState ? uint8_t { 15 } : uint8_t { 4 };
        return machine::RegisterOperand { .name = machine::RegisterName::of(machine::PhysicalRegister {
                                              .registerClass = machine::RegisterClass::General,
                                              .number = number }) };
    }

    [[nodiscard]] int64_t frameValue(machine::FrameQuantity quantity) const noexcept
    {
        return 8 * (int64_t { std::to_underlying(quantity) } + 1);
    }

    [[nodiscard]] TestLabel functionLabel(FunctionLabel label, uint8_t index) const noexcept
    {
        return 1000 + (10 * std::to_underlying(label)) + index;
    }

    void defer(machine::DeferredSection<TestLabel> const& section) const { _deferred->push_back(section); }

    [[nodiscard]] uint32_t instruction() const noexcept { return 7; }

    void record(ExpansionRecord record, std::span<MachineOperand const> operands) const
    {
        _sink->note(std::format("trait record {} of {}", std::to_underlying(record), operands.size()));
    }

    void stubCall(uint16_t stub, std::span<MachineOperand const> operands) const
    {
        _sink->note(std::format("stub call {} of {}", stub, operands.size()));
    }

    [[nodiscard]] std::vector<machine::DeferredSection<TestLabel>> const& deferred() const noexcept
    {
        return *_deferred;
    }

  private:
    RecordingSink* _sink;
    std::array<MachineOperand, 1> _operands { machine::Immediate { .value = 42 } };
    std::shared_ptr<std::vector<machine::DeferredSection<TestLabel>>> _deferred =
        std::make_shared<std::vector<machine::DeferredSection<TestLabel>>>();
};

constexpr auto Jump = uint16_t { 20 };

} // namespace

TEST_CASE("ExpansionSteps.sectionsRejoinTheBody")
{
    // A section goes on to labels of its body other than its Resume (#541's L7: memory.copy's checks past its
    // offset span, back into the body before the step it charges, or on to its slow path): its Defer names
    // them, a label the body binds or another section's entry, and FunctionLabel::Rejoin k branches to the
    // k-th.
    using machine::expansion::deferRejoining;
    constexpr auto Steps = std::to_array({
        deferRejoining(DeferredOrder::Body, 0, { 3, 1 }),
        instruction(Second, {}),
        branchToFunction(Jump, { functionLabel(FunctionLabel::Rejoin, 1) }),
        branchToFunction(Jump, { functionLabel(FunctionLabel::Rejoin, 0) }),
        endDefer(),
        defer(DeferredOrder::Body, 1),
        instruction(Third, { slot(ExpansionSlot::Operand0) }),
        branchToFunction(Jump, { functionLabel(FunctionLabel::Resume) }),
        endDefer(),
        branchTo(BranchIfNonZero, { label() }, 0),
        bind(3),
        branchTo(BranchIfNonZero, { label() }, 1),
        instruction(After, {}),
    });
    STATIC_CHECK(isWellFormedExpansion(Steps) == ExpansionWellFormedness::Ok);
    auto sink = RecordingSink { machine::Architecture::X64 };
    auto const trait = RecordingTrait { sink };
    machine::interpretExpansion<TestLabel>(Steps, trait, sink);
    using Lines = std::vector<std::string>;
    // Label 100 the first section's entry, 101 the body's label 3, 102 the second's entry, 103 its Resume.
    CHECK(sink.lines()
          == Lines {
              "branch 5 to 100 far", "bind 101", "branch 5 to 102 far", "instruction 15 of 0", "bind 103" });
    auto const& deferred = trait.deferred();
    REQUIRE(deferred.size() == 2);
    CHECK(deferred[0].rejoins[0] == std::optional { 101 });
    CHECK(deferred[0].rejoins[1] == std::optional { 102 });
    CHECK_FALSE(deferred[0].resume.has_value());
    CHECK_FALSE(deferred[1].rejoins[0].has_value());
    auto placed = RecordingSink { machine::Architecture::X64 };
    auto const placedTrait = RecordingTrait { placed };
    for (auto const& section: deferred)
        machine::interpretExpansion<TestLabel>(
            machine::deferredSectionOf(Steps, section.entry), placedTrait, placed, std::optional { section });
    CHECK(placed.lines()
          == Lines { "bind 100",
                     "instruction 11 of 0",
                     "branch 20 to 102 far",
                     "branch 20 to 101 far",
                     "bind 102",
                     "instruction 12 of 1",
                     "branch 20 to 103 far" });
    // A Rejoin stands in a section, within its Defer's labels, at most MaxSectionRejoins of them; a label it
    // rejoins is bound in the body, under no facts.
    constexpr auto InBody =
        std::to_array({ bind(3), branchToFunction(Jump, { functionLabel(FunctionLabel::Rejoin, 0) }) });
    STATIC_CHECK(isWellFormedExpansion(InBody) == ExpansionWellFormedness::LabelCrossesSection);
    constexpr auto PastItsLabels =
        std::to_array({ deferRejoining(DeferredOrder::Body, 0, { 3 }),
                        branchToFunction(Jump, { functionLabel(FunctionLabel::Rejoin, 1) }),
                        endDefer(),
                        bind(3) });
    STATIC_CHECK(isWellFormedExpansion(PastItsLabels) == ExpansionWellFormedness::LabelCrossesSection);
    constexpr auto NeverBound =
        std::to_array({ deferRejoining(DeferredOrder::Body, 0, { 3 }),
                        branchToFunction(Jump, { functionLabel(FunctionLabel::Rejoin, 0) }),
                        endDefer() });
    STATIC_CHECK(isWellFormedExpansion(NeverBound) == ExpansionWellFormedness::LabelNeverBound);
    constexpr auto BoundUnderFacts =
        std::to_array({ deferRejoining(DeferredOrder::Body, 0, { 3 }),
                        branchToFunction(Jump, { functionLabel(FunctionLabel::Rejoin, 0) }),
                        endDefer(),
                        when(ExpansionFacts { ExpansionFact::Leaf }, bind(3)) });
    STATIC_CHECK(isWellFormedExpansion(BoundUnderFacts) == ExpansionWellFormedness::LabelCrossesSection);
    constexpr auto TooMany =
        std::to_array({ deferRejoining(DeferredOrder::Body, 0, { 1, 2, 3 }), endDefer() });
    STATIC_CHECK(isWellFormedExpansion(TooMany) == ExpansionWellFormedness::MalformedDefer);
}

TEST_CASE("ExpansionSteps.deferredSectionsKeepTheirOrder")
{
    // Three sections, each of another order: in line, each Defer hands its section to the target, which
    // places it where its order says, and its steps are not emitted; the body branches to their entries.
    // Placed, each section starts at its entry, and one returns to the label past the body's in-line steps
    // (Resume).
    constexpr auto Steps = std::to_array({
        instruction(First, {}),
        defer(DeferredOrder::Last, 1),
        instruction(Second, {}),
        branchToFunction(Jump, { functionLabel(FunctionLabel::Resume) }),
        endDefer(),
        defer(DeferredOrder::Body, 2),
        instruction(Third, { slot(ExpansionSlot::Operand0) }),
        branchToFunction(Jump, { functionLabel(FunctionLabel::TrapExit) }),
        endDefer(),
        defer(DeferredOrder::AfterExits, 3),
        bind(4),
        instruction(Fourth, {}),
        branchTo(BranchIfNonZero, { label() }, 4),
        endDefer(),
        branchTo(BranchIfNonZero, { label() }, 2),
        branchTo(BranchIfNonZero, { label() }, 1),
        branchTo(BranchIfNonZero, { label() }, 3),
        instruction(After, {}),
    });
    STATIC_CHECK(isWellFormedExpansion(Steps) == ExpansionWellFormedness::Ok);
    STATIC_CHECK(machine::deferredSectionOf(Steps, 2).size() == 2);
    STATIC_CHECK(machine::deferredSectionOf(Steps, 2).front().form == Third);
    STATIC_CHECK(machine::deferredSectionOf(Steps, 5).empty());
    STATIC_CHECK(std::to_underlying(DeferredOrder::Body) < std::to_underlying(DeferredOrder::AfterExits));
    STATIC_CHECK(std::to_underlying(DeferredOrder::AfterExits) < std::to_underlying(DeferredOrder::Last));
    auto sink = RecordingSink { machine::Architecture::X64 };
    auto const trait = RecordingTrait { sink };
    machine::interpretExpansion<TestLabel>(Steps, trait, sink);
    using Lines = std::vector<std::string>;
    // Labels 100 (section 1's entry), 101 (its Resume), 102 and 103 the other entries.
    CHECK(sink.lines()
          == Lines { "instruction 10 of 0",
                     "branch 5 to 102 far",
                     "branch 5 to 100 far",
                     "branch 5 to 103 far",
                     "instruction 15 of 0",
                     "bind 101" });
    auto const& deferred = trait.deferred();
    REQUIRE(deferred.size() == 3);
    CHECK(deferred[0].order == DeferredOrder::Last);
    CHECK(deferred[0].entry == 1);
    CHECK(deferred[0].label == 100);
    CHECK(deferred[0].resume == std::optional { 101 });
    CHECK(deferred[1].order == DeferredOrder::Body);
    CHECK_FALSE(deferred[1].resume.has_value());
    CHECK(deferred[2].order == DeferredOrder::AfterExits);
    // Placed by order, each in the order its Defer was emitted within its own: Body, AfterExits, Last.
    auto placed = RecordingSink { machine::Architecture::X64 };
    auto const placedTrait = RecordingTrait { placed };
    for (auto const order: { DeferredOrder::Body, DeferredOrder::AfterExits, DeferredOrder::Last })
        for (auto const& section: deferred)
            if (section.order == order)
                machine::interpretExpansion<TestLabel>(machine::deferredSectionOf(Steps, section.entry),
                                                       placedTrait,
                                                       placed,
                                                       std::optional { section });
    CHECK(placed.lines()
          == Lines { "bind 102",
                     "instruction 12 of 1",
                     "branch 20 to 1050 far",
                     "bind 103",
                     "bind 100",
                     "instruction 13 of 0",
                     "branch 5 to 100",
                     "bind 100",
                     "instruction 11 of 0",
                     "branch 20 to 101 far" });
    CHECK(placedTrait.deferred().empty());
}

TEST_CASE("ExpansionSteps.resumeBindsWhereItsStepIs")
{
    // A prologue's entry poll (#541's L3): its slow path goes back past the poll, not past the body's last
    // step, so a BindResume step binds the Resume of every section deferred before it, there. A branch to a
    // section's entry may stand under facts its Defer does not: the Defer, under none, binds the entry
    // wherever the body is emitted.
    constexpr auto Polls = ExpansionFacts { ExpansionFact::Charged };
    constexpr auto Steps = std::to_array({
        defer(DeferredOrder::Last, 1),
        when(Polls, instruction(Second, {})),
        when(Polls, branchToFunction(Jump, { functionLabel(FunctionLabel::Resume) })),
        endDefer(),
        when(Polls, branchTo(BranchIfNonZero, { label() }, 1)),
        machine::expansion::bindResume(),
        instruction(After, {}),
    });
    STATIC_CHECK(isWellFormedExpansion(Steps) == ExpansionWellFormedness::Ok);
    auto sink = RecordingSink { machine::Architecture::X64 };
    auto const trait = RecordingTrait { sink };
    machine::interpretExpansion<TestLabel>(Steps, trait, sink);
    using Lines = std::vector<std::string>;
    // Label 100 the section's entry, 101 its Resume, bound before the last instruction; the trait holds no
    // facts, so the branch is left out.
    CHECK(sink.lines() == Lines { "bind 101", "instruction 15 of 0" });
    REQUIRE(trait.deferred().size() == 1);
    CHECK(trait.deferred()[0].resume == std::optional { 101 });
    // A BindResume stands in the body alone, under no facts, outside a loop.
    constexpr auto Conditional = std::to_array({ when(Polls, machine::expansion::bindResume()) });
    STATIC_CHECK(isWellFormedExpansion(Conditional) == ExpansionWellFormedness::MalformedDefer);
    constexpr auto InSection =
        std::to_array({ defer(DeferredOrder::Body, 0), machine::expansion::bindResume(), endDefer() });
    STATIC_CHECK(isWellFormedExpansion(InSection) == ExpansionWellFormedness::MalformedDefer);
    constexpr auto InLoop = std::to_array(
        { forEach(ExpansionIteration::SavedRegisters), machine::expansion::bindResume(), endForEach() });
    STATIC_CHECK(isWellFormedExpansion(InLoop) == ExpansionWellFormedness::MalformedDefer);
}

TEST_CASE("ExpansionSteps.measuredBodiesAreWalkedAlike")
{
    // A row measured at build time (#541's L3) says how far each loop and section reaches and whether the
    // section goes back, so that no walk searches for it; a walk of it visits what one of the row as spelled
    // does.
    constexpr auto Spelled = std::to_array({
        defer(DeferredOrder::Last, 1),
        instruction(Second, {}),
        branchToFunction(Jump, { functionLabel(FunctionLabel::Resume) }),
        endDefer(),
        defer(DeferredOrder::Body, 2),
        instruction(Third, {}),
        endDefer(),
        forEach(ExpansionIteration::SavedRegisters),
        instruction(First, {}),
        instruction(Fourth, {}),
        endForEach(),
        instruction(After, {}),
        branchTo(BranchIfNonZero, { label() }, 1),
        branchTo(BranchIfNonZero, { label() }, 2),
    });
    constexpr auto Measured = machine::measured(Spelled);
    STATIC_CHECK(Measured[0].extent == 2);
    STATIC_CHECK(Measured[0].sectionReturn == machine::SectionReturn::Resumes);
    STATIC_CHECK(Measured[4].extent == 1);
    STATIC_CHECK(Measured[4].sectionReturn == machine::SectionReturn::Never);
    STATIC_CHECK(Measured[7].extent == 2);
    STATIC_CHECK(isWellFormedExpansion(Measured) == ExpansionWellFormedness::Ok);
    CHECK(visitedOf(Measured, {}, 2) == visitedOf(Spelled, {}, 2));
    for (auto const position: { std::size_t { 0 }, std::size_t { 4 } })
        CHECK(machine::sectionResumes(Measured, position) == machine::sectionResumes(Spelled, position));
    CHECK(machine::deferredSectionOf(Measured, 1).size() == machine::deferredSectionOf(Spelled, 1).size());
}

TEST_CASE("ExpansionSteps.measurementsAreWhatAWalkFinds")
{
    // A table that measures its rows (x86-64's routines) holds each measurement to what a walk of the row as
    // spelled finds (isMeasuredAlike()): an unmeasured row passes, a wrong extent or section return fails.
    constexpr auto Spelled = std::to_array({
        defer(DeferredOrder::Body, 1),
        instruction(Second, {}),
        branchToFunction(Jump, { functionLabel(FunctionLabel::Resume) }),
        endDefer(),
        forEach(ExpansionIteration::SavedRegisters),
        instruction(First, {}),
        endForEach(),
    });
    STATIC_CHECK(machine::isMeasuredAlike(Spelled));
    constexpr auto Measured = machine::measured(Spelled);
    STATIC_CHECK(machine::isMeasuredAlike(Measured));
    constexpr auto LongLoop = [](auto steps) {
        steps[4].extent = 2;
        return steps;
    }(Measured);
    STATIC_CHECK_FALSE(machine::isMeasuredAlike(LongLoop));
    constexpr auto NeverBack = [](auto steps) {
        steps[0].sectionReturn = machine::SectionReturn::Never;
        return steps;
    }(Measured);
    STATIC_CHECK_FALSE(machine::isMeasuredAlike(NeverBack));
    // Measured at run time, the same: the section's two steps and its return, the loop's one.
    auto again = Spelled;
    machine::measure(again);
    CHECK(again[0].extent == 2);
    CHECK(again[0].sectionReturn == machine::SectionReturn::Resumes);
    CHECK(again[4].extent == 1);
    // A section that branches to no resume never goes back.
    auto leaving = std::array { Spelled[0], Spelled[1], Spelled[3] };
    machine::measure(leaving);
    CHECK(leaving[0].extent == 1);
    CHECK(leaving[0].sectionReturn == machine::SectionReturn::Never);
}

TEST_CASE("ExpansionSteps.sectionsAreWellFormed")
{
    // A section is closed, alone, unconditional, outside loops and exclusive pairs, and names of the body's
    // labels only its own entry, after its Defer; the body names none of its labels but that entry.
    constexpr auto Nested = std::to_array(
        { defer(DeferredOrder::Body, 0), defer(DeferredOrder::Body, 1), endDefer(), endDefer() });
    STATIC_CHECK(isWellFormedExpansion(Nested) == ExpansionWellFormedness::MalformedDefer);
    constexpr auto Unclosed = std::to_array({ defer(DeferredOrder::Body, 0) });
    STATIC_CHECK(isWellFormedExpansion(Unclosed) == ExpansionWellFormedness::MalformedDefer);
    constexpr auto Stray = std::to_array({ endDefer() });
    STATIC_CHECK(isWellFormedExpansion(Stray) == ExpansionWellFormedness::MalformedDefer);
    constexpr auto Conditional = std::to_array(
        { when(ExpansionFacts { ExpansionFact::HasFrame }, defer(DeferredOrder::Body, 0)), endDefer() });
    STATIC_CHECK(isWellFormedExpansion(Conditional) == ExpansionWellFormedness::MalformedDefer);
    constexpr auto InLoop = std::to_array({ forEach(ExpansionIteration::SavedRegisters),
                                            defer(DeferredOrder::Body, 0),
                                            endDefer(),
                                            endForEach() });
    STATIC_CHECK(isWellFormedExpansion(InLoop) == ExpansionWellFormedness::MalformedDefer);
    constexpr auto LoopInSection = std::to_array({ defer(DeferredOrder::Body, 0),
                                                   forEach(ExpansionIteration::KeptRegisters),
                                                   instruction(Body, { element() }),
                                                   endForEach(),
                                                   endDefer(),
                                                   branchTo(BranchIfNonZero, { label() }, 0) });
    STATIC_CHECK(isWellFormedExpansion(LoopInSection) == ExpansionWellFormedness::Ok);
    constexpr auto InPair = std::to_array({
        instruction(LoadExclusive, { slot(ExpansionSlot::Operand0) }, ExpansionAccess::LoadExclusive),
        defer(DeferredOrder::Body, 0),
        endDefer(),
        instruction(StoreExclusive, { slot(ExpansionSlot::Scratch1) }, ExpansionAccess::StoreExclusive),
    });
    STATIC_CHECK(isWellFormedExpansion(InPair) == ExpansionWellFormedness::MalformedDefer);
    constexpr auto IntoSection = std::to_array(
        { defer(DeferredOrder::Body, 0), bind(1), endDefer(), branchTo(BranchIfNonZero, { label() }, 1) });
    STATIC_CHECK(isWellFormedExpansion(IntoSection) == ExpansionWellFormedness::LabelCrossesSection);
    constexpr auto OutOfSection = std::to_array(
        { bind(1), defer(DeferredOrder::Body, 0), branchTo(BranchIfNonZero, { label() }, 1), endDefer() });
    STATIC_CHECK(isWellFormedExpansion(OutOfSection) == ExpansionWellFormedness::LabelCrossesSection);
    constexpr auto BeforeItsDefer = std::to_array(
        { branchTo(BranchIfNonZero, { label() }, 0), defer(DeferredOrder::Body, 0), endDefer() });
    STATIC_CHECK(isWellFormedExpansion(BeforeItsDefer) == ExpansionWellFormedness::LabelCrossesSection);
    constexpr auto TooMany = emptySections<machine::MaxExpansionSections + 1>();
    STATIC_CHECK(isWellFormedExpansion(TooMany) == ExpansionWellFormedness::MalformedDefer);
    // As many as a body holds, the first entered by a branch, each other falling out of the one before it.
    constexpr auto AsManyAsItHolds = [] {
        auto steps = std::array<machine::ExpansionStep, (2 * machine::MaxExpansionSections) + 1> {};
        std::ranges::copy(emptySections<machine::MaxExpansionSections>(), steps.begin());
        steps.back() = branchTo(BranchIfNonZero, { label() }, 0);
        return steps;
    }();
    STATIC_CHECK(isWellFormedExpansion(AsManyAsItHolds) == ExpansionWellFormedness::Ok);
}

TEST_CASE("ExpansionSteps.everySectionIsEntered")
{
    // A section no branch enters, and that falls out of no entered section of its order, is dead code.
    constexpr auto Dead =
        std::to_array({ defer(DeferredOrder::Body, 0), instruction(First, {}), endDefer() });
    STATIC_CHECK(isWellFormedExpansion(Dead) == ExpansionWellFormedness::SectionNeverEntered);
    // The second falls out of the first, which a branch enters (x86-64's poll: the borrow undone, then its
    // slow path).
    constexpr auto FallsThrough = std::to_array({ defer(DeferredOrder::Body, 0),
                                                  instruction(First, {}),
                                                  endDefer(),
                                                  defer(DeferredOrder::Body, 1),
                                                  instruction(Second, {}),
                                                  endDefer(),
                                                  branchTo(BranchIfNonZero, { label() }, 0) });
    STATIC_CHECK(isWellFormedExpansion(FallsThrough) == ExpansionWellFormedness::Ok);
    // Apart from it, or of another order, it does not.
    constexpr auto Apart = std::to_array({ defer(DeferredOrder::Body, 0),
                                           endDefer(),
                                           instruction(First, {}),
                                           defer(DeferredOrder::Body, 1),
                                           endDefer(),
                                           branchTo(BranchIfNonZero, { label() }, 0) });
    STATIC_CHECK(isWellFormedExpansion(Apart) == ExpansionWellFormedness::SectionNeverEntered);
    constexpr auto OtherOrder = std::to_array({ defer(DeferredOrder::Body, 0),
                                                endDefer(),
                                                defer(DeferredOrder::Last, 1),
                                                endDefer(),
                                                branchTo(BranchIfNonZero, { label() }, 0) });
    STATIC_CHECK(isWellFormedExpansion(OtherOrder) == ExpansionWellFormedness::SectionNeverEntered);
}

TEST_CASE("ExpansionSteps.noBranchEntersAnExclusivePair")
{
    // A label bound between a load-exclusive and its store-exclusive is reached only from inside that pair:
    // from outside, the branch would reach the store-exclusive without its load-exclusive.
    constexpr auto IntoPair = std::to_array({
        branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, 1),
        instruction(LoadExclusive, { slot(ExpansionSlot::Operand0) }, ExpansionAccess::LoadExclusive),
        bind(1),
        instruction(StoreExclusive, { slot(ExpansionSlot::Scratch1) }, ExpansionAccess::StoreExclusive),
    });
    STATIC_CHECK(isWellFormedExpansion(IntoPair) == ExpansionWellFormedness::BranchIntoExclusivePair);
    constexpr auto BackIntoPair = std::to_array({
        instruction(LoadExclusive, { slot(ExpansionSlot::Operand0) }, ExpansionAccess::LoadExclusive),
        bind(1),
        instruction(StoreExclusive, { slot(ExpansionSlot::Scratch1) }, ExpansionAccess::StoreExclusive),
        branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, 1),
    });
    STATIC_CHECK(isWellFormedExpansion(BackIntoPair) == ExpansionWellFormedness::BranchIntoExclusivePair);
    // Inside the pair, a branch to its own label is no entry; out of the pair, to a label outside, neither.
    constexpr auto WithinPair = std::to_array({
        instruction(LoadExclusive, { slot(ExpansionSlot::Operand0) }, ExpansionAccess::LoadExclusive),
        branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, 1),
        bind(1),
        branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, 2),
        instruction(StoreExclusive, { slot(ExpansionSlot::Scratch1) }, ExpansionAccess::StoreExclusive),
        bind(2),
    });
    STATIC_CHECK(isWellFormedExpansion(WithinPair) == ExpansionWellFormedness::Ok);
    STATIC_CHECK(isWellFormedExpansion(RetryLoop) == ExpansionWellFormedness::Ok);
}

TEST_CASE("ExpansionSteps.recordsAreMadeWhereTheStepIs")
{
    // A record is made between the instructions its step stands between: a return address of the trait's
    // instruction, a frame and an unwind step by the sink, the others by the trait; a stub call likewise.
    constexpr auto Steps = std::to_array({
        instruction(First, {}),
        record(ExpansionRecord::ReturnAddress),
        instruction(Second, {}),
        record(ExpansionRecord::FrameRecord, { imm(1) }),
        record(ExpansionRecord::UnwindStep,
               { imm(2), physical(5), frameValue(machine::FrameQuantity::PushedBytes) }),
        record(ExpansionRecord::FaultSite, { imm(3) }),
        stubCall(9, { slot(ExpansionSlot::Operand0) }),
        instruction(Third, {}),
    });
    STATIC_CHECK(isWellFormedExpansion(Steps) == ExpansionWellFormedness::Ok);
    auto sink = RecordingSink { machine::Architecture::X64 };
    auto const trait = RecordingTrait { sink };
    // The physical register's number is the trait's: this one has none, so the record reads the immediate.
    constexpr auto WithoutPhysical = std::to_array({
        instruction(First, {}),
        record(ExpansionRecord::ReturnAddress),
        instruction(Second, {}),
        record(ExpansionRecord::FrameRecord, { imm(1) }),
        record(ExpansionRecord::UnwindStep,
               { imm(2), imm(5), frameValue(machine::FrameQuantity::PushedBytes) }),
        record(ExpansionRecord::FaultSite, { imm(3) }),
        stubCall(9, { slot(ExpansionSlot::Operand0) }),
        instruction(Third, {}),
    });
    machine::interpretExpansion<TestLabel>(WithoutPhysical, trait, sink);
    using Lines = std::vector<std::string>;
    CHECK(sink.lines()
          == Lines { "instruction 10 of 0",
                     "return address of 7",
                     "instruction 11 of 0",
                     "frame 1",
                     "unwind 2 5 40",
                     "trait record 1 of 1",
                     "stub call 9 of 1",
                     "instruction 12 of 0" });
    // A stub call touches memory: none stands inside an exclusive pair.
    constexpr auto CallInPair = std::to_array({
        instruction(LoadExclusive, { slot(ExpansionSlot::Operand0) }, ExpansionAccess::LoadExclusive),
        stubCall(9),
        instruction(StoreExclusive, { slot(ExpansionSlot::Scratch1) }, ExpansionAccess::StoreExclusive),
    });
    STATIC_CHECK(isWellFormedExpansion(CallInPair) == ExpansionWellFormedness::MemoryBetweenExclusivePair);
}

TEST_CASE("ExpansionSteps.emitCodeIsTheTableRow")
{
    // A code row is its architecture's ShadowStackTable sequence, as it is: arm64's words, nothing where
    // x86-64's encoder renders it.
    for (auto const architecture: { machine::Architecture::X64, machine::Architecture::Arm64 })
    {
        auto const& row = machine::shadowStackRow(architecture);
        CHECK(machine::expansionCodeOf(architecture, machine::ExpansionCode::ShadowStackSave).data()
              == row.saveCode.data());
        CHECK(machine::expansionCodeOf(architecture, machine::ExpansionCode::ShadowStackUnwind).size()
              == row.unwindCode.size());
        CHECK(machine::expansionCodeOf(architecture, machine::ExpansionCode::ShadowStackPop).size()
              == row.popCode.size());
        constexpr auto Steps = std::to_array({
            emitCode(machine::ExpansionCode::ShadowStackSave),
            emitCode(machine::ExpansionCode::ShadowStackPop),
        });
        STATIC_CHECK(isWellFormedExpansion(Steps) == ExpansionWellFormedness::Ok);
        auto sink = RecordingSink { architecture };
        auto const trait = RecordingTrait { sink };
        machine::interpretExpansion<TestLabel>(Steps, trait, sink);
        auto expected = std::vector<std::byte> { row.saveCode.begin(), row.saveCode.end() };
        expected.insert(expected.end(), row.popCode.begin(), row.popCode.end());
        CHECK(sink.code() == expected);
        CHECK(sink.lines().empty());
    }
    CHECK(
        machine::expansionCodeOf(machine::Architecture::Arm64, machine::ExpansionCode::ShadowStackSave).size()
        == machine::ArmGcsSaveCode.size());
    CHECK(machine::expansionCodeOf(machine::Architecture::X64, machine::ExpansionCode::ShadowStackSave)
              .empty());
}

TEST_CASE("ExpansionSteps.addressesComposeStateFieldsAndFrameValues")
{
    // A state address is the execution state's register and the runtime layout's displacement of its field; a
    // frame address a role's register and a frame quantity the target computes.
    auto sink = RecordingSink { machine::Architecture::X64 };
    auto const trait = RecordingTrait { sink };
    auto const state =
        machine::expansionOperandOf(stateAddress(machine::StateField::PendingSubject), trait, std::nullopt);
    auto const* stateMemory = std::get_if<machine::MemoryOperand>(&state);
    REQUIRE(stateMemory != nullptr);
    CHECK(stateMemory->base.number == 15U);
    CHECK(std::cmp_equal(
        stateMemory->displacement,
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::Pending).offset
            + isoline::compiler::layoutOf(isoline::compiler::PendingAbruptField::SubjectBits).offset));
    STATIC_CHECK(machine::stateFieldDisplacement(machine::StateField::StepsLeft)
                 == static_cast<int64_t>(
                     isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::StepsLeft).offset));
    auto const frame = machine::expansionOperandOf(
        frameAddress(machine::ExpansionRole::StackPointer, machine::FrameQuantity::SavesOffset),
        trait,
        std::nullopt);
    auto const* frameMemory = std::get_if<machine::MemoryOperand>(&frame);
    REQUIRE(frameMemory != nullptr);
    CHECK(frameMemory->base.number == 4U);
    CHECK(frameMemory->displacement == 16);
    // The pending word of a subject trap: its kind, code and presence, one byte each.
    constexpr auto Word = machine::pendingTrapWord(isoline::runtime::TrapCode::UndefinedElement,
                                                   isoline::compiler::SubjectPresence::Present);
    STATIC_CHECK(
        ((Word >> (8 * isoline::compiler::layoutOf(isoline::compiler::PendingAbruptField::Code).offset))
         & 0xFFU)
        == std::to_underlying(isoline::runtime::TrapCode::UndefinedElement));
}

namespace
{

/// A frame sequence of a save per callee-saved register.
constexpr auto SampleSaves = std::to_array({
    forEach(ExpansionIteration::SavedRegisters),
    instruction(Body,
                { element(),
                  frameAddress(machine::ExpansionRole::FramePointer, machine::FrameQuantity::SavesOffset) },
                ExpansionAccess::Memory),
    endForEach(),
});

/// A sequence that defers a section: no frame or hardening sequence's shape for hardening, a prologue's for
/// frames.
constexpr auto SampleDeferring = std::to_array({ defer(DeferredOrder::Last, 0),
                                                 instruction(First, {}),
                                                 endDefer(),
                                                 branchTo(BranchIfNonZero, { label() }, 0) });

/// A malformed sequence: a branch to a label never bound.
constexpr auto SampleMalformed = std::to_array({ branchTo(BranchIfNonZero, { label() }, 3) });

/// Sites and kinds of no target.
enum class SampleSite : uint8_t
{
    Entry,
    Return,
};
enum class SampleRoutine : uint8_t
{
    Trampoline,
    Adapter,
};

/// A frame table of @p prologue for every OS ABI, in order.
constexpr auto frameTableOf(std::span<machine::ExpansionStep const> prologue)
{
    using machine::OperatingSystemAbi;
    return std::to_array<machine::FrameRow>({
        { .abi = OperatingSystemAbi::SystemV,
          .prologue = prologue,
          .bodyEntry = {},
          .epilogue = SampleSaves,
          .tailLeave = {} },
        { .abi = OperatingSystemAbi::Windows,
          .prologue = prologue,
          .bodyEntry = {},
          .epilogue = SampleSaves,
          .tailLeave = {} },
        { .abi = OperatingSystemAbi::Apple,
          .prologue = prologue,
          .bodyEntry = {},
          .epilogue = SampleSaves,
          .tailLeave = {} },
    });
}

} // namespace

TEST_CASE("ExpansionSteps.frameAndRoutineRowsAreChecked")
{
    // A target's frame rows: one per OS ABI at its index, each sequence well formed, a prologue's sections
    // allowed (the entry poll's slow path is Last).
    constexpr auto Frames = frameTableOf(SampleDeferring);
    STATIC_CHECK(machine::isWellFormedFrameTable(Frames));
    STATIC_CHECK_FALSE(machine::isWellFormedFrameTable(std::span { Frames }.first(2)));
    constexpr auto Malformed = frameTableOf(SampleMalformed);
    STATIC_CHECK_FALSE(machine::isWellFormedFrameTable(Malformed));
    constexpr auto Swapped = [] {
        auto rows = frameTableOf(SampleSaves);
        std::swap(rows[0].abi, rows[1].abi);
        return rows;
    }();
    STATIC_CHECK_FALSE(machine::isWellFormedFrameTable(Swapped));
    // Hardening rows: in line, under a fact, well formed.
    using Hardening = machine::HardeningRow<SampleSite>;
    constexpr auto Hardened = std::to_array<Hardening>({
        { .site = SampleSite::Entry,
          .when = ExpansionFacts { ExpansionFact::IntelCet },
          .steps = SampleSaves },
        { .site = SampleSite::Return,
          .when = ExpansionFacts { ExpansionFact::ArmPac },
          .steps = SampleSaves },
    });
    STATIC_CHECK(machine::isWellFormedHardeningTable<SampleSite>(Hardened));
    constexpr auto Unconditional = std::to_array<Hardening>(
        { { .site = SampleSite::Entry, .when = ExpansionFacts {}, .steps = SampleSaves } });
    STATIC_CHECK_FALSE(machine::isWellFormedHardeningTable<SampleSite>(Unconditional));
    constexpr auto OutOfLine = std::to_array<Hardening>({ { .site = SampleSite::Entry,
                                                            .when = ExpansionFacts { ExpansionFact::ArmBti },
                                                            .steps = SampleDeferring } });
    STATIC_CHECK_FALSE(machine::isWellFormedHardeningTable<SampleSite>(OutOfLine));
    // Routine rows: each kind once, each body well formed.
    using Routine = machine::RoutineRow<SampleRoutine>;
    constexpr auto Routines = std::to_array<Routine>({
        { .kind = SampleRoutine::Trampoline, .steps = SampleDeferring },
        { .kind = SampleRoutine::Adapter, .steps = SampleSaves },
    });
    STATIC_CHECK(machine::isWellFormedRoutineTable<SampleRoutine>(Routines));
    constexpr auto Twice = std::to_array<Routine>({
        { .kind = SampleRoutine::Adapter, .steps = SampleSaves },
        { .kind = SampleRoutine::Adapter, .steps = SampleSaves },
    });
    STATIC_CHECK_FALSE(machine::isWellFormedRoutineTable<SampleRoutine>(Twice));
    constexpr auto Broken =
        std::to_array<Routine>({ { .kind = SampleRoutine::Adapter, .steps = SampleMalformed } });
    STATIC_CHECK_FALSE(machine::isWellFormedRoutineTable<SampleRoutine>(Broken));
}

TEST_CASE("ExpansionSteps.elementsSelectTheirSteps")
{
    // #541's Task L8: a ForEach's element has facts of its own, united with the walk's for its body's steps
    // (a routine's parameter in a register or on the stack), and parts, each an operand of it (its register,
    // its cell).
    constexpr auto InRegister = ExpansionFacts { ExpansionFact::ElementInRegister };
    constexpr auto Moves = std::to_array({
        forEach(ExpansionIteration::Parameters),
        when(InRegister, instruction(Load, { element(0), element(1) })),
        unless(InRegister, instruction(Operation, { element(2) })),
        when(ExpansionFacts { ExpansionFact::HasFrame }, instruction(BranchIfNonZero, {})),
        endForEach(),
    });
    STATIC_CHECK(isWellFormedExpansion(Moves) == ExpansionWellFormedness::Ok);
    auto visited = std::vector<std::pair<uint16_t, std::string>> {};
    machine::runExpansion(
        Moves,
        ExpansionFacts { ExpansionFact::HasFrame },
        [](ExpansionIteration) { return std::size_t { 3 }; },
        [&](machine::ExpansionStep const& step, std::optional<machine::ExpansionElement> element) {
            REQUIRE(element.has_value());
            auto parts = std::format("{}:", element->index);
            for (auto const& operand: std::span { step.operands }.first(step.count))
                parts += std::format("{}", operand.value);
            visited.emplace_back(step.form, parts);
        },
        [](machine::ExpansionElement const& element) {
            return element.index == 1 ? ExpansionFacts {}
                                      : ExpansionFacts { ExpansionFact::ElementInRegister };
        });
    using Visited = std::vector<std::pair<uint16_t, std::string>>;
    CHECK(visited
          == Visited { { Load, "0:01" },
                       { BranchIfNonZero, "0:" },
                       { Operation, "1:2" },
                       { BranchIfNonZero, "1:" },
                       { Load, "2:01" },
                       { BranchIfNonZero, "2:" } });
}

TEST_CASE("ExpansionSteps.functionLabelsAreBoundAndRoutinesAreLonger")
{
    // A body may bind a function label its target hands it (the trampoline's return, which its trap exit
    // resumes at), unconditionally: it names no local label.
    constexpr auto Binds = std::to_array({
        bind(0),
        bindFunction(machine::FunctionLabel::TrampolineReturn),
        branchTo(BranchIfNonZero, { label() }, 0),
    });
    STATIC_CHECK(isWellFormedExpansion(Binds) == ExpansionWellFormedness::Ok);
    constexpr auto Conditional = std::to_array(
        { when(ExpansionFacts { ExpansionFact::HasFrame }, bindFunction(machine::FunctionLabel::TrapExit)) });
    STATIC_CHECK(isWellFormedExpansion(Conditional) == ExpansionWellFormedness::LabelConditionsDiffer);
    // A routine is a whole function: its body may run past MaxExpansionSteps, up to MaxRoutineSteps.
    constexpr auto Long = [] {
        auto steps = std::array<machine::ExpansionStep, machine::MaxExpansionSteps + 1> {};
        for (auto& step: steps)
            step = instruction(Operation, {});
        return steps;
    }();
    STATIC_CHECK(isWellFormedExpansion(Long) == ExpansionWellFormedness::TooManySteps);
    STATIC_CHECK(isWellFormedExpansion(Long, machine::MaxRoutineSteps) == ExpansionWellFormedness::Ok);
    // Each StateField a routine names is the runtime layout's field.
    STATIC_CHECK(
        machine::stateFieldDisplacement(machine::StateField::FaultResume)
        == static_cast<int64_t>(
            isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::FaultResume).offset));
    STATIC_CHECK(machine::stateFieldDisplacement(machine::StateField::PendingKind)
                 == static_cast<int64_t>(
                     isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::Pending).offset
                     + isoline::compiler::layoutOf(isoline::compiler::PendingAbruptField::Kind).offset));
}

TEST_CASE("ExpansionSteps.malformedStepsAreRefused")
{
    // Refusals no row's table asks for: a step of more operands than it holds, a section entered by or
    // rejoining a label past the last, or entered at a label already bound, a pair stored without its load
    // or under other facts than its load's, and two branches to a label not yet bound that differ in theirs.
    using machine::ExpansionFact;
    using machine::ExpansionFacts;
    constexpr auto Conditional = ExpansionFacts { ExpansionFact::Probes };
    constexpr auto TooMany = [] {
        auto step = instruction(Load, { slot(ExpansionSlot::Operand0) });
        step.count = machine::MaxExpansionOperands + 1;
        return std::array { step };
    }();
    STATIC_CHECK(isWellFormedExpansion(TooMany) == ExpansionWellFormedness::TooManyOperands);
    constexpr auto PastEntry = std::to_array({ defer(DeferredOrder::Body, machine::MaxExpansionLabels) });
    STATIC_CHECK(isWellFormedExpansion(PastEntry) == ExpansionWellFormedness::LabelOutOfRange);
    constexpr auto PastRejoin =
        std::to_array({ deferRejoining(DeferredOrder::Body, 0, { machine::MaxExpansionLabels }) });
    STATIC_CHECK(isWellFormedExpansion(PastRejoin) == ExpansionWellFormedness::LabelOutOfRange);
    constexpr auto BoundEntry = std::to_array({ bind(0), defer(DeferredOrder::Body, 0) });
    STATIC_CHECK(isWellFormedExpansion(BoundEntry) == ExpansionWellFormedness::LabelBoundTwice);
    constexpr auto StoreAlone = std::to_array({
        instruction(LoadExclusive, { slot(ExpansionSlot::Operand0) }, ExpansionAccess::StoreExclusive),
    });
    STATIC_CHECK(isWellFormedExpansion(StoreAlone) == ExpansionWellFormedness::UnpairedExclusive);
    constexpr auto StoreUnderAFact = std::to_array({
        instruction(LoadExclusive, { slot(ExpansionSlot::Operand0) }, ExpansionAccess::LoadExclusive),
        when(Conditional,
             instruction(LoadExclusive, { slot(ExpansionSlot::Operand0) }, ExpansionAccess::StoreExclusive)),
    });
    STATIC_CHECK(isWellFormedExpansion(StoreUnderAFact) == ExpansionWellFormedness::LabelConditionsDiffer);
    constexpr auto BranchesDiffer = std::to_array({
        branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, 0),
        when(Conditional, branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, 0)),
        bind(0),
    });
    STATIC_CHECK(isWellFormedExpansion(BranchesDiffer) == ExpansionWellFormedness::LabelConditionsDiffer);
    // A label of a pair two branches reach, the second from outside the pair.
    constexpr auto IntoAPair = std::to_array({
        instruction(LoadExclusive, { slot(ExpansionSlot::Operand0) }, ExpansionAccess::LoadExclusive),
        branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, 0),
        bind(0),
        instruction(LoadExclusive, { slot(ExpansionSlot::Operand0) }, ExpansionAccess::StoreExclusive),
        branchTo(BranchIfNonZero, { slot(ExpansionSlot::Scratch1), label() }, 0),
    });
    STATIC_CHECK(isWellFormedExpansion(IntoAPair) == ExpansionWellFormedness::BranchIntoExclusivePair);
}

TEST_CASE("ExpansionSteps.stateFieldsAreTheirDisplacements")
{
    // An operand of a state field is its displacement from the execution state's register, as an immediate.
    auto sink = RecordingSink { machine::Architecture::X64 };
    auto const trait = RecordingTrait { sink };
    auto const displacement =
        machine::expansionOperandOf(stateField(machine::StateField::StepsLeft), trait, std::nullopt);
    CHECK(displacement
          == MachineOperand { machine::Immediate {
              .value = machine::stateFieldDisplacement(machine::StateField::StepsLeft) } });
}
