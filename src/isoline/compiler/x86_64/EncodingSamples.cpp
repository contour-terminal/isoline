// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/x86_64/EncodingSamples.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory_resource>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/x86_64/InstructionText.hpp>

namespace isoline::compiler::x86_64
{

namespace
{
    using machine::ConstantOperand;
    using machine::LabelOperand;
    using machine::MachineOperand;
    using machine::MemoryOperand;
    using machine::RegisterClass;
    using machine::RegisterName;
    using machine::RegisterOperand;

    /// One value an operand slot takes in the samples.
    struct SlotValue
    {
        MachineOperand operand {};
        uint32_t labelDistance = 0;
    };

    /// The immediates every immediate slot is sampled with, where its kind takes them.
    constexpr auto SampleImmediates = std::to_array<int64_t>({ 0, 1, -1, 127, -128, 2'147'483'647 });

    /// What a 64-bit immediate slot (movabs) takes beyond those: a value of all eight bytes.
    constexpr auto SampleWideImmediates =
        std::to_array<int64_t>({ 0, 1, -1, 127, -128, 2'147'483'647, 0x1234'5678'9abc'def0 });

    /// The rounding modes a rounding slot is sampled with: each of the four, with and without suppressing
    /// the precision exception (bit 3); never bit 2.
    constexpr auto SampleRoundings = std::to_array<int64_t>({ 0, 1, 2, 3, 8, 9, 10, 11 });

    /// The displacements a memory operand is sampled with: none, three that fit disp8, four that need disp32.
    constexpr auto SampleDisplacements = std::to_array<int64_t>({ 0,
                                                                  8,
                                                                  -128,
                                                                  127,
                                                                  128,
                                                                  -129,
                                                                  std::numeric_limits<int32_t>::max(),
                                                                  std::numeric_limits<int32_t>::min() });

    /// Where a label lies past the instruction's end in the samples of a branch, and of a rip-relative
    /// operand.
    constexpr auto SampleBranchDistances = std::to_array<uint32_t>({ 0, 1, 127, 128, 65'536 });
    constexpr auto SampleRipDistances = std::to_array<uint32_t>({ 0, 8, 65'536 });

    constexpr auto IndexScales = std::to_array<uint8_t>({ 1, 2, 4, 8 });

    RegisterName generalName(std::size_t number)
    {
        return RegisterName::of(machine::PhysicalRegister { .registerClass = RegisterClass::General,
                                                            .number = static_cast<uint8_t>(number) });
    }

    /// Every register of a register slot's file; a narrowly sampled XMM slot's SampleVectorRegisters.
    std::vector<SlotValue> registerValues(OperandKind kind, SampleBreadth breadth)
    {
        auto const registerClass =
            kind == OperandKind::Vector ? RegisterClass::Float : RegisterClass::General;
        auto values = std::vector<SlotValue> {};
        auto const add = [&](std::size_t number) {
            values.push_back(
                { .operand = RegisterOperand {
                      .name = RegisterName::of(machine::PhysicalRegister {
                          .registerClass = registerClass, .number = static_cast<uint8_t>(number) }) } });
        };
        if (kind == OperandKind::Vector && breadth == SampleBreadth::Vector)
            std::ranges::for_each(SampleVectorRegisters, add);
        else
            std::ranges::for_each(std::views::iota(std::size_t { 0 }, RegistersPerFile), add);
        return values;
    }

    /// Every addressing mode a memory slot is sampled with: each base at each displacement (the rsp and r12
    /// bases among them, and rbp and r13 with none), each index at each scale over a varying base and
    /// displacement, and rip at each distance.
    std::vector<SlotValue> memoryValues()
    {
        auto values = std::vector<SlotValue> {};
        for (auto const base: std::views::iota(std::size_t { 0 }, RegistersPerFile))
            for (auto const displacement: SampleDisplacements)
                values.push_back(
                    { .operand = MemoryOperand { .base = generalName(base), .displacement = displacement } });
        auto rotation = std::size_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, RegistersPerFile))
        {
            if (index == static_cast<std::size_t>(Gpr::Rsp))
                continue;
            for (auto const scale: IndexScales)
            {
                // The base runs through every register before the displacement moves on, so that each base,
                // rbp and r13 among them, meets an index with no displacement.
                values.push_back({ .operand = MemoryOperand {
                                       .base = generalName(rotation % RegistersPerFile),
                                       .index = generalName(index),
                                       .scale = scale,
                                       .displacement = SampleDisplacements[(rotation / RegistersPerFile)
                                                                           % SampleDisplacements.size()] } });
                ++rotation;
            }
        }
        for (auto const distance: SampleRipDistances)
            values.push_back({ .operand = ConstantOperand { .slot = 0 }, .labelDistance = distance });
        return values;
    }

    /// The addressing modes a vector row's memory slot is sampled with: every base without a displacement
    /// (rsp's and r12's SIB, rbp's and r13's disp8 of 0 among them), each other displacement once, on a base
    /// below r8 or above r7 in turn; every index once, scales in turn, on a base that runs from rbp (so that
    /// r13 meets one too); an index with a disp8 and one with a disp32; and rip at each distance. Every REX
    /// or VEX bit an address sets (X, B) is reached, both ways.
    std::vector<SlotValue> compactAddresses()
    {
        auto values = std::vector<SlotValue> {};
        for (auto const base: std::views::iota(std::size_t { 0 }, RegistersPerFile))
            values.push_back({ .operand = MemoryOperand { .base = generalName(base) } });
        constexpr auto DisplacedBases =
            std::to_array<Gpr>({ Gpr::Rcx, Gpr::R13, Gpr::Rsp, Gpr::R12, Gpr::Rbp, Gpr::R9, Gpr::Rax });
        static_assert(DisplacedBases.size() == SampleDisplacements.size() - 1);
        for (auto const index: std::views::iota(std::size_t { 1 }, SampleDisplacements.size()))
            values.push_back({ .operand = MemoryOperand {
                                   .base = generalName(static_cast<std::size_t>(DisplacedBases[index - 1])),
                                   .displacement = SampleDisplacements[index] } });
        constexpr auto FirstIndexedBase = static_cast<std::size_t>(Gpr::Rbp);
        auto rotation = std::size_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, RegistersPerFile))
        {
            if (index == static_cast<std::size_t>(Gpr::Rsp))
                continue;
            values.push_back({ .operand = MemoryOperand {
                                   .base = generalName((index + FirstIndexedBase) % RegistersPerFile),
                                   .index = generalName(index),
                                   .scale = IndexScales[rotation++ % IndexScales.size()] } });
        }
        values.push_back(
            { .operand = MemoryOperand { .base = generalName(static_cast<std::size_t>(Gpr::R9)),
                                         .index = generalName(static_cast<std::size_t>(Gpr::R10)),
                                         .scale = 8,
                                         .displacement = 8 } });
        values.push_back(
            { .operand = MemoryOperand { .base = generalName(static_cast<std::size_t>(Gpr::R12)),
                                         .index = generalName(static_cast<std::size_t>(Gpr::Rax)),
                                         .scale = 2,
                                         .displacement = -129 } });
        for (auto const distance: SampleRipDistances)
            values.push_back({ .operand = ConstantOperand { .slot = 0 }, .labelDistance = distance });
        return values;
    }

    /// The immediates of @p kind's slot: those of @p candidates it takes.
    std::vector<SlotValue> immediateValues(OperandKind kind, std::span<int64_t const> candidates)
    {
        auto const [lowest, highest] = [kind]() -> std::pair<int64_t, int64_t> {
            switch (kind)
            {
                case OperandKind::Signed8: return { -128, 127 };
                case OperandKind::Unsigned8: return { 0, 255 };
                case OperandKind::Unsigned16: return { 0, 0xffff };
                default: return { std::numeric_limits<int64_t>::min(), std::numeric_limits<int64_t>::max() };
            }
        }();
        auto values = std::vector<SlotValue> {};
        for (auto const value: candidates)
            if (value >= lowest && value <= highest)
                values.push_back({ .operand = machine::Immediate { .value = value } });
        return values;
    }

    /// Every value 0 … @p count − 1 as an immediate: each condition code, or each comparison predicate.
    std::vector<SlotValue> enumeratedValues(std::size_t count)
    {
        auto values = std::vector<SlotValue> {};
        for (auto const value: std::views::iota(std::size_t { 0 }, count))
            values.push_back({ .operand = machine::Immediate { .value = static_cast<int64_t>(value) } });
        return values;
    }

    /// The values the samples give a slot of @p kind in a row sampled at @p breadth.
    std::vector<SlotValue> valuesOf(OperandKind kind, SampleBreadth breadth)
    {
        if (isRegisterKind(kind))
            return registerValues(kind, breadth);
        if (isMemoryKind(kind))
            return breadth == SampleBreadth::Vector ? compactAddresses() : memoryValues();
        if (kind == OperandKind::Rounding)
            return immediateValues(kind, SampleRoundings);
        if (kind == OperandKind::Condition)
            return enumeratedValues(ConditionCodeCount);
        if (kind == OperandKind::Predicate)
            return enumeratedValues(PredicateCount);
        if (kind == OperandKind::VexPredicate)
            return enumeratedValues(VexPredicateCount);
        auto values = std::vector<SlotValue> {};
        if (kind == OperandKind::Label)
            for (auto const distance: SampleBranchDistances)
                values.push_back({ .operand = LabelOperand {}, .labelDistance = distance });
        else
            values = immediateValues(kind,
                                     kind == OperandKind::Signed64
                                         ? std::span<int64_t const> { SampleWideImmediates }
                                         : std::span<int64_t const> { SampleImmediates });
        return values;
    }

    /// The sample of @p mnemonic taking value @p picks[i] of each slot's @p values[i].
    EncodingSample sampleOf(Mnemonic mnemonic,
                            std::span<std::vector<SlotValue> const> values,
                            std::span<std::size_t const> picks)
    {
        auto sample =
            EncodingSample { .mnemonic = mnemonic, .operandCount = static_cast<uint8_t>(values.size()) };
        for (auto const slot: std::views::iota(std::size_t { 0 }, values.size()))
        {
            auto const& value = values[slot][picks[slot]];
            sample.operands[slot] = value.operand;
            sample.labelDistance = std::max(sample.labelDistance, value.labelDistance);
        }
        return sample;
    }

} // namespace

SampleBreadth sampleBreadthOf(Mnemonic mnemonic) noexcept
{
    auto const vector =
        std::ranges::any_of(explicitSlots(encodingRow(mnemonic)),
                            [](OperandSlot const& slot) { return slot.kind == OperandKind::Vector; });
    auto const selected = mnemonic >= SelectedVectorRowsFrom && mnemonic <= SelectedVectorRowsThrough;
    return vector && !selected ? SampleBreadth::Vector : SampleBreadth::Every;
}

std::vector<EncodingSample> samplesFor(Mnemonic mnemonic)
{
    auto const& row = encodingRow(mnemonic);
    auto const breadth = sampleBreadthOf(mnemonic);
    auto const maximum = breadth == SampleBreadth::Vector ? MaximumVectorSamplesPerRow : MaximumSamplesPerRow;
    auto values = std::vector<std::vector<SlotValue>> {};
    for (auto const& slot: explicitSlots(row))
        values.push_back(valuesOf(slot.kind, breadth));

    auto total = std::size_t { 1 };
    auto widest = std::size_t { 1 };
    for (auto const& slotValues: values)
    {
        total *= slotValues.size();
        widest = std::max(widest, slotValues.size());
    }
    // A combination is a number, the last slot's value varying fastest; each is sampled at most once.
    auto picks = std::vector<std::size_t>(values.size());
    auto samples = std::vector<EncodingSample> {};
    auto taken = std::set<std::size_t> {};
    auto const take = [&](std::size_t number) {
        taken.insert(number);
        for (auto const slot: std::views::iota(std::size_t { 0 }, values.size()) | std::views::reverse)
        {
            picks[slot] = number % values[slot].size();
            number /= values[slot].size();
        }
        samples.push_back(sampleOf(mnemonic, values, picks));
    };
    if (total <= maximum)
    {
        for (auto const number: std::views::iota(std::size_t { 0 }, total))
            take(number);
        return samples;
    }
    // Every value of every slot once, side by side; then a stride through the other combinations for the
    // rest, each taken one past the last when the stride lands on one already sampled.
    for (auto const step: std::views::iota(std::size_t { 0 }, widest))
    {
        auto number = std::size_t { 0 };
        for (auto const& slotValues: values)
            number = (number * slotValues.size()) + (step % slotValues.size());
        if (!taken.contains(number))
            take(number);
    }
    auto const rest = maximum - samples.size();
    for (auto const step: std::views::iota(std::size_t { 0 }, rest))
    {
        auto number = step * total / rest;
        while (taken.contains(number))
            number = (number + 1) % total;
        take(number);
    }
    return samples;
}

std::string intendedText(EncodingSample const& sample)
{
    return instructionText(sample.mnemonic, sample.explicitOperands(), sample.labelDistance);
}

std::expected<std::vector<uint8_t>, EncodeError> encodeSample(EncodingSample const& sample)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = machine::CodeBuffer { memory };
    auto const label = std::to_array({ buffer.createLabel() });
    auto const labels = EncodeLabels { .blocks = label, .constants = label };
    if (auto const encoded = encode(sample.mnemonic, sample.explicitOperands(), labels, buffer); !encoded)
        return std::unexpected { encoded.error() };
    auto const length = buffer.offset();
    auto const padding = std::vector<uint8_t>(sample.labelDistance, uint8_t { 0 });
    buffer.emit(padding);
    buffer.bind(label[0]);
    // A sample's label lies at most SampleBranchDistances' 65'536 bytes past it: within any rel32's reach.
    auto const resolved = buffer.resolve();
    Require(resolved.has_value());
    auto const bytes = buffer.bytes().first(length);
    return std::vector<uint8_t> { bytes.begin(), bytes.end() };
}

std::string hexOf(std::span<uint8_t const> bytes)
{
    auto text = std::string {};
    for (auto const byte: bytes)
    {
        if (!text.empty())
            text += ' ';
        text += std::format("{:02x}", byte);
    }
    return text;
}

std::expected<std::string, EncodeError> sampleLine(EncodingSample const& sample)
{
    auto const bytes = encodeSample(sample);
    if (!bytes)
        return std::unexpected { bytes.error() };
    return std::format("{}\t{}\t{}", hexOf(*bytes), intendedText(sample), encodingRow(sample.mnemonic).name);
}

} // namespace isoline::compiler::x86_64
