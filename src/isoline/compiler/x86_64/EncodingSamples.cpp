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
        EmbeddedBroadcast broadcast = EmbeddedBroadcast::None; ///< A memory value's broadcast.
        Opmask mask = Opmask::K0;                              ///< The mask slot's write mask.
        Zeroing zeroing = Zeroing::Merge;                      ///< The mask slot's {z}.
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
        if (kind == OperandKind::Opmask)
            return enumeratedValues(OpmaskCount);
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

    /// The sample of @p mnemonic taking value @p picks[i] of each slot's @p values[i]: its explicit operands
    /// first, then, where @p values has one more, the mask slot of an EVEX sample.
    EncodingSample sampleOf(Mnemonic mnemonic,
                            std::span<std::vector<SlotValue> const> values,
                            std::span<std::size_t const> picks)
    {
        auto const operands = explicitSlots(encodingRow(mnemonic)).size();
        auto sample = EncodingSample { .mnemonic = mnemonic, .operandCount = static_cast<uint8_t>(operands) };
        for (auto const slot: std::views::iota(std::size_t { 0 }, values.size()))
        {
            auto const& value = values[slot][picks[slot]];
            if (slot == operands)
            {
                sample.evex.mask = value.mask;
                sample.evex.zeroing = value.zeroing;
                continue;
            }
            sample.operands[slot] = value.operand;
            sample.labelDistance = std::max(sample.labelDistance, value.labelDistance);
            if (value.broadcast == EmbeddedBroadcast::Element)
                sample.evex.broadcast = EmbeddedBroadcast::Element;
        }
        return sample;
    }

    /// Every value of each slot of @p values at least once, side by side, then a stride through all their
    /// combinations for the rest, at most @p maximum samples of @p mnemonic; all of them where there are no
    /// more. A combination is a number, the last slot's value varying fastest; each is sampled at most once.
    std::vector<EncodingSample> combine(Mnemonic mnemonic,
                                        std::span<std::vector<SlotValue> const> values,
                                        std::size_t maximum)
    {
        auto total = std::size_t { 1 };
        auto widest = std::size_t { 1 };
        for (auto const& slotValues: values)
        {
            total *= slotValues.size();
            widest = std::max(widest, slotValues.size());
        }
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

    /// The addresses an EVEX row's memory slot is sampled with (P5b D24): no displacement on rax, r13 (a
    /// disp8 of 0), rsp (a SIB) and r12 indexed by r10 (EVEX's X and B); rip; and on rcx the disp8·N edges of
    /// the row's tuple, 127·N and −128·N (the widest disp8s), 128·N and N + 1 (a disp32 each), and N; then
    /// the same edges broadcast, by the broadcast's N, where the row takes one.
    std::vector<SlotValue> evexAddresses(EncodingRow const& row)
    {
        auto values = std::vector<SlotValue> {};
        for (auto const base: { Gpr::Rax, Gpr::R13, Gpr::Rsp })
            values.push_back(
                { .operand = MemoryOperand { .base = generalName(static_cast<std::size_t>(base)) } });
        values.push_back(
            { .operand = MemoryOperand { .base = generalName(static_cast<std::size_t>(Gpr::R12)),
                                         .index = generalName(static_cast<std::size_t>(Gpr::R10)),
                                         .scale = 8 } });
        values.push_back({ .operand = ConstantOperand { .slot = 0 }, .labelDistance = 8 });
        auto const edges = [&](EmbeddedBroadcast broadcast) {
            auto const scale = int64_t { evexDisplacementScale(row, broadcast) };
            for (auto const displacement: { 127 * scale, -128 * scale, 128 * scale, scale + 1, scale })
                values.push_back(
                    { .operand = MemoryOperand { .base = generalName(static_cast<std::size_t>(Gpr::Rcx)),
                                                 .displacement = displacement },
                      .broadcast = broadcast });
        };
        edges(EmbeddedBroadcast::None);
        if (row.evex.broadcast != EvexBroadcast::None)
            edges(EmbeddedBroadcast::Element);
        return values;
    }

    /// The write masks an EVEX sample of @p row takes (its mask slot): none; k1 and k7 where it masks; each
    /// with {z} too where it zeroes.
    std::vector<SlotValue> maskValues(EncodingRow const& row)
    {
        auto values = std::vector<SlotValue> { SlotValue {} };
        if (row.evex.masking == EvexMasking::None)
            return values;
        for (auto const mask: { Opmask::K1, Opmask::K7 })
            values.push_back({ .mask = mask });
        if (row.evex.masking == EvexMasking::MergeOrZero)
            for (auto const mask: { Opmask::K1, Opmask::K7 })
                values.push_back({ .mask = mask, .zeroing = Zeroing::Zero });
        return values;
    }

    /// Whether a VEX form takes @p sample as it is: no option, and every XMM register below xmm16.
    bool vexTakes(EncodingSample const& sample)
    {
        return sample.evex == EvexOptions {}
               && std::ranges::none_of(sample.explicitOperands(), [](MachineOperand const& operand) {
                      auto const* reg = std::get_if<RegisterOperand>(&operand);
                      return reg != nullptr && reg->name.registerClass == RegisterClass::Float
                             && reg->name.number >= RegistersPerFile;
                  });
    }

    /// What tells two samples apart: the instruction they are meant to be, and the label distance it is
    /// encoded at.
    std::string sampleKeyOf(EncodingSample const& sample)
    {
        return std::format("{}@{}", intendedText(sample), sample.labelDistance);
    }

    /// The EVEX samples of @p row (P5b D24), each one EVEX needs: SampleEvexVectorRegisters in its vector
    /// slots, evexAddresses() in its memory slot and maskValues() besides; one a VEX form would take has k1
    /// for a mask where the row masks, else its first XMM register sixteen up.
    std::vector<EncodingSample> evexSamplesOf(EncodingRow const& row)
    {
        auto values = std::vector<std::vector<SlotValue>> {};
        for (auto const& slot: explicitSlots(row))
        {
            if (slot.kind == OperandKind::Vector)
            {
                auto& registers = values.emplace_back();
                for (auto const number: SampleEvexVectorRegisters)
                    registers.push_back(
                        { .operand = RegisterOperand {
                              .name = RegisterName::of(machine::PhysicalRegister {
                                  .registerClass = RegisterClass::Float, .number = number }) } });
            }
            else if (isMemoryKind(slot.kind))
                values.push_back(evexAddresses(row));
            else
                values.push_back(valuesOf(slot.kind, SampleBreadth::Vector));
        }
        values.push_back(maskValues(row));
        auto samples = combine(row.mnemonic, values, MaximumEvexSamplesPerRow);
        if (prefixRow(row.prefix).kind == PrefixKind::Evex)
            return samples;
        for (auto& sample: samples)
        {
            if (!vexTakes(sample))
                continue;
            if (row.evex.masking != EvexMasking::None)
            {
                sample.evex.mask = Opmask::K1;
                continue;
            }
            for (auto& operand: std::span { sample.operands }.first(sample.operandCount))
                if (auto* reg = std::get_if<RegisterOperand>(&operand);
                    reg != nullptr && reg->name.registerClass == RegisterClass::Float)
                {
                    reg->name = RegisterName::of(machine::PhysicalRegister {
                        .registerClass = RegisterClass::Float,
                        .number = static_cast<uint8_t>(reg->name.number + RegistersPerFile) });
                    break;
                }
        }
        return samples;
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
    if (prefixRow(row.prefix).kind == PrefixKind::Evex)
        return evexSamplesOf(row);
    auto const breadth = sampleBreadthOf(mnemonic);
    auto const maximum = breadth == SampleBreadth::Vector ? MaximumVectorSamplesPerRow : MaximumSamplesPerRow;
    auto values = std::vector<std::vector<SlotValue>> {};
    for (auto const& slot: explicitSlots(row))
        values.push_back(valuesOf(slot.kind, breadth));
    auto samples = combine(mnemonic, values, maximum);
    if (!hasEvexForm(row))
        return samples;
    // An EVEX sample moved up to need EVEX may be one the row has already: each is kept once, in order.
    auto seen = std::set<std::string> {};
    for (auto const& sample: samples)
        seen.insert(sampleKeyOf(sample));
    for (auto const& sample: evexSamplesOf(row))
        if (seen.insert(sampleKeyOf(sample)).second)
            samples.push_back(sample);
    return samples;
}

std::string intendedText(EncodingSample const& sample)
{
    return instructionText(sample.mnemonic, sample.explicitOperands(), sample.labelDistance, sample.evex);
}

std::expected<std::vector<uint8_t>, EncodeError> encodeSample(EncodingSample const& sample)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = machine::CodeBuffer { memory };
    auto const label = std::to_array({ buffer.createLabel() });
    auto const labels = EncodeLabels { .blocks = label, .constants = label };
    if (auto const encoded = encode(sample.mnemonic, sample.explicitOperands(), sample.evex, labels, buffer);
        !encoded)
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
