// SPDX-License-Identifier: Apache-2.0
#pragma once

// A recording trait and sink for machine::interpretExpansion() and machine::compiledExpansion() (#541's
// stage 7): each walk's emissions as a list of events, so that a test holds a body compiled at build time to
// what the interpreter emits of it, under every combination of the facts its steps name.

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/machine/ExpansionInterpreter.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>

namespace isoline::compiler::machine::testing
{

/// What a walk did, in order.
enum class WalkEventKind : uint8_t
{
    Instruction,
    Branch,
    Bind,
    EmitCode,
    ReturnAddress,
    Frame,
    Unwind,
    Record,
    StubCall,
    Defer,
};

/// One thing a walk did: its kind, its form (or record, stub, code, order), its label, its reach, and its
/// operands.
struct WalkEvent
{
    WalkEventKind kind = WalkEventKind::Instruction;
    uint32_t form = 0;
    int label = 0;
    uint32_t extra = 0; ///< A branch's reach, a section's entry, a record's or an unwind step's values.
    std::vector<MachineOperand> operands {};

    [[nodiscard]] bool operator==(WalkEvent const&) const = default;
};

/// The events of one walk.
using WalkEvents = std::vector<WalkEvent>;

/// @return The register operand numbered @p number, a physical General one.
[[nodiscard]] constexpr MachineOperand recordedRegister(uint32_t number) noexcept
{
    return RegisterOperand { .name = RegisterName { .kind = RegisterKind::Physical,
                                                    .registerClass = RegisterClass::General,
                                                    .number = number } };
}

/// A trait that gives every slot a value of its own, each distinct, and records what the walk hands it.
class RecordingTrait
{
  public:
    /// A trait of @p facts, each ForEach of @p count elements, an odd element's facts @p elementFacts.
    RecordingTrait(ExpansionFacts facts, std::size_t count, ExpansionFacts elementFacts, WalkEvents& events):
        _facts { facts }, _count { count }, _elementFacts { elementFacts }, _events { &events }
    {
        for (auto const position: std::views::iota(std::size_t { 0 }, _operands.size()))
            _operands[position] = Immediate { .value = 100 + static_cast<int64_t>(position) };
    }

    [[nodiscard]] std::span<MachineOperand const> operands() const { return _operands; }
    [[nodiscard]] ExpansionFacts facts() const { return _facts; }
    [[nodiscard]] std::size_t countOf(ExpansionIteration /*iteration*/) const { return _count; }

    [[nodiscard]] MachineOperand element(ExpansionElement element) const
    {
        return Immediate { .value = 1000 + (std::to_underlying(element.iteration) * 100)
                                    + (static_cast<int64_t>(element.index) * 10) + element.part };
    }

    [[nodiscard]] MachineOperand elementAddress(ExpansionElement element) const
    {
        return MemoryOperand { .base = RegisterName { .number = 7 },
                               .displacement = static_cast<int64_t>(element.index) * 8 };
    }

    [[nodiscard]] ExpansionFacts elementFacts(ExpansionElement element) const
    {
        return element.index % 2 == 1 ? _elementFacts : ExpansionFacts {};
    }

    [[nodiscard]] uint16_t elementForm(uint16_t form, ExpansionElement element) const
    {
        return static_cast<uint16_t>(form + 1 + element.index);
    }

    [[nodiscard]] MachineOperand role(ExpansionRole role, uint8_t index) const
    {
        return recordedRegister(20 + (std::to_underlying(role) * 4U) + index);
    }

    [[nodiscard]] MachineOperand zero() const { return recordedRegister(31); }
    [[nodiscard]] int64_t tableImmediate(int32_t which) const { return 5000 + which; }
    [[nodiscard]] MachineOperand tableOperand(int32_t which) const
    {
        return Immediate { .value = 6000 + which };
    }
    [[nodiscard]] int64_t frameValue(FrameQuantity quantity) const
    {
        return 7000 + std::to_underlying(quantity);
    }
    [[nodiscard]] MachineOperand physical(int32_t number) const
    {
        return recordedRegister(static_cast<uint32_t>(number));
    }

    [[nodiscard]] int functionLabel(FunctionLabel label, uint8_t index) const
    {
        return 10000 + (std::to_underlying(label) * 16) + index;
    }

    void defer(DeferredSection<int> const& section) const
    {
        auto event = WalkEvent { .kind = WalkEventKind::Defer,
                                 .form = std::to_underlying(section.order),
                                 .label = section.label,
                                 .extra = section.entry };
        event.operands.emplace_back(Immediate { .value = section.resume.value_or(-1) });
        for (auto const& rejoin: section.rejoins)
            event.operands.emplace_back(Immediate { .value = rejoin.value_or(-1) });
        _events->push_back(std::move(event));
    }

    [[nodiscard]] uint32_t instruction() const { return 42; }

    void record(ExpansionRecord record, std::span<MachineOperand const> operands) const
    {
        _events->push_back(WalkEvent { .kind = WalkEventKind::Record,
                                       .form = std::to_underlying(record),
                                       .operands = { operands.begin(), operands.end() } });
    }

    void stubCall(uint16_t stub, std::span<MachineOperand const> operands) const
    {
        _events->push_back(WalkEvent { .kind = WalkEventKind::StubCall,
                                       .form = stub,
                                       .operands = { operands.begin(), operands.end() } });
    }

  private:
    ExpansionFacts _facts;
    std::size_t _count;
    ExpansionFacts _elementFacts;
    WalkEvents* _events;
    /// Its operands: as many as the longest list a body names (a dispatched call's host path).
    std::array<MachineOperand, 64> _operands {};
};

/// A sink that records each emission, its labels numbered as it makes them.
class RecordingSink
{
  public:
    explicit RecordingSink(WalkEvents& events): _events { &events } {}

    [[nodiscard]] int label() { return _next++; }

    void bind(int label) { _events->push_back(WalkEvent { .kind = WalkEventKind::Bind, .label = label }); }

    void instruction(uint16_t form, std::span<MachineOperand const> operands)
    {
        _events->push_back(WalkEvent { .kind = WalkEventKind::Instruction,
                                       .form = form,
                                       .operands = { operands.begin(), operands.end() } });
    }

    void branch(uint16_t form, std::span<MachineOperand const> operands, int target, ExpansionReach reach)
    {
        _events->push_back(WalkEvent { .kind = WalkEventKind::Branch,
                                       .form = form,
                                       .label = target,
                                       .extra = std::to_underlying(reach),
                                       .operands = { operands.begin(), operands.end() } });
    }

    void emitCode(std::span<std::byte const> code)
    {
        _events->push_back(
            WalkEvent { .kind = WalkEventKind::EmitCode, .extra = static_cast<uint32_t>(code.size()) });
    }

    [[nodiscard]] Architecture architecture() const noexcept { return Architecture::X64; }

    void recordReturnAddress(uint32_t instruction)
    {
        _events->push_back(WalkEvent { .kind = WalkEventKind::ReturnAddress, .extra = instruction });
    }

    void recordFrame(ReturnAddressSigning signing)
    {
        _events->push_back(WalkEvent { .kind = WalkEventKind::Frame, .extra = std::to_underlying(signing) });
    }

    void recordUnwind(UnwindOperation operation, uint8_t registerNumber, uint32_t size)
    {
        _events->push_back(WalkEvent { .kind = WalkEventKind::Unwind,
                                       .form = std::to_underlying(operation),
                                       .label = registerNumber,
                                       .extra = size });
    }

  private:
    WalkEvents* _events;
    int _next = 1;
};

/// @return Every fact a step of @p steps names, in its `when` or its `unless`.
[[nodiscard]] constexpr std::vector<ExpansionFact> namedExpansionFactsOf(std::span<ExpansionStep const> steps)
{
    auto named = ExpansionFacts {};
    for (auto const& step: steps)
        named = named.unitedWith(step.when).unitedWith(step.unless);
    auto facts = std::vector<ExpansionFact> {};
    for (auto const value: std::views::iota(std::size_t { 0 }, ExpansionFactCount))
        if (named.contains(static_cast<ExpansionFact>(value)))
            facts.push_back(static_cast<ExpansionFact>(value));
    return facts;
}

/// The fact sets a comparison walks @p steps under: every combination of the facts they name, up to 2^10 of
/// them; past that, each fact alone, each fact absent, none and all, and a spread of combinations between.
[[nodiscard]] inline std::vector<ExpansionFacts> factCombinationsOf(std::span<ExpansionStep const> steps)
{
    auto const named = namedExpansionFactsOf(steps);
    auto const setOf = [&](uint64_t bits) {
        auto facts = ExpansionFacts {};
        for (auto const position: std::views::iota(std::size_t { 0 }, named.size()))
            if (((bits >> position) & 1U) != 0)
                facts = facts.with(named[position]);
        return facts;
    };
    auto combinations = std::vector<ExpansionFacts> {};
    if (named.size() <= 10)
    {
        for (auto const bits: std::views::iota(uint64_t { 0 }, uint64_t { 1 } << named.size()))
            combinations.push_back(setOf(bits));
        return combinations;
    }
    auto const all = (uint64_t { 1 } << std::min<std::size_t>(named.size(), 63)) - 1;
    combinations.push_back(setOf(0));
    combinations.push_back(setOf(all));
    for (auto const position: std::views::iota(std::size_t { 0 }, named.size()))
    {
        combinations.push_back(setOf(uint64_t { 1 } << position));
        combinations.push_back(setOf(all & ~(uint64_t { 1 } << position)));
    }
    // A fixed spread (a linear congruential sequence): the same combinations on every run.
    auto state = uint64_t { 0x9E3779B97F4A7C15 };
    for ([[maybe_unused]] auto const sample: std::views::iota(0, 1024))
    {
        state = (state * 6364136223846793005U) + 1442695040888963407U;
        combinations.push_back(setOf((state >> 7) & all));
    }
    return combinations;
}

/// @return How many of @p Source's walks, its body's and each of its sections', under each of
///         factCombinationsOf() and two ForEach shapes, the compiled walk emits other than the interpreter
///         does: 0 where they agree throughout.
template <ExpansionStepSource Source>
[[nodiscard]] std::size_t compiledWalkDifferences()
{
    constexpr auto Steps = Source::steps();
    // An odd element's facts: every fact the steps name, which a ForEach's body then holds under.
    auto elementFacts = ExpansionFacts {};
    for (auto const fact: namedExpansionFactsOf(Steps))
        elementFacts = elementFacts.with(fact);
    auto differences = std::size_t { 0 };
    for (auto const& facts: factCombinationsOf(Steps))
        for (auto const count: { std::size_t { 0 }, std::size_t { 3 } })
        {
            auto interpreted = WalkEvents {};
            auto compiled = WalkEvents {};
            {
                auto sink = RecordingSink { interpreted };
                interpretExpansion<int>(
                    Steps, RecordingTrait { facts, count, elementFacts, interpreted }, sink);
            }
            {
                auto sink = RecordingSink { compiled };
                compiledExpansion<Source, int>(RecordingTrait { facts, count, elementFacts, compiled }, sink);
            }
            differences += interpreted == compiled ? 0 : 1;
            for (auto const& step: Steps)
            {
                if (step.kind != ExpansionStepKind::Defer)
                    continue;
                auto const section = DeferredSection<int> {
                    .order = step.order, .entry = step.label, .label = 77, .resume = 78, .rejoins = { 79, 80 }
                };
                auto interpretedSection = WalkEvents {};
                auto compiledSection = WalkEvents {};
                {
                    auto sink = RecordingSink { interpretedSection };
                    interpretExpansion<int>(deferredSectionOf(Steps, step.label),
                                            RecordingTrait { facts, count, elementFacts, interpretedSection },
                                            sink,
                                            std::optional { section });
                }
                {
                    auto sink = RecordingSink { compiledSection };
                    machine::compiledSection<Source, int>(
                        RecordingTrait { facts, count, elementFacts, compiledSection }, sink, section);
                }
                differences += interpretedSection == compiledSection ? 0 : 1;
            }
        }
    return differences;
}

} // namespace isoline::compiler::machine::testing
