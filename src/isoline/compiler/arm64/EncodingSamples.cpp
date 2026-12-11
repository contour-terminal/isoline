// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/EncodingSamples.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory_resource>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>

namespace isoline::compiler::arm64
{

namespace
{
    using machine::IndexExtension;
    using machine::LabelOperand;
    using machine::MachineOperand;
    using machine::MemoryOperand;
    using machine::RegisterKind;
    using machine::RegisterName;
    using machine::RegisterOperand;

    using SlotValues = std::pmr::vector<SlotSample>;

    /// The immediates each field is sampled with: its edges, where its range admits them (a W row takes no
    /// shift of 32 and no halfword index past 1).
    constexpr auto Immediate12Samples = std::to_array<int64_t>({ 0, 1, 2, 0x555, 0xAAA, 4095 });
    constexpr auto Immediate16Samples = std::to_array<int64_t>({ 0, 1, 0x1234, 0x8000, 0xFFFF });
    constexpr auto WidthBitSamples = std::to_array<int64_t>({ 0, 1, 7, 15, 16, 31, 32, 63 });
    constexpr auto TestBitSamples = std::to_array<int64_t>({ 0, 1, 5, 31, 32, 63 });
    constexpr auto AddressSamples = std::to_array<int64_t>({ 0, 1, -1, 4, -4096, 1'048'575, -1'048'576 });
    constexpr auto FloatImmediateSamples =
        std::to_array<int64_t>({ 0x00, 0x10, 0x55, 0x70, 0x7F, 0x80, 0xAA, 0xF0, 0xFF });
    constexpr auto ExtensionSamples = std::to_array<int64_t>({ 0b000, 0b001, 0b010, 0b100, 0b101, 0b110 });
    /// A lane, an ext byte: each field's first, its last and some between (those its width admits).
    constexpr auto LaneSamples = std::to_array<int64_t>({ 0, 1, 2, 3, 7, 8, 15 });
    /// shl's shifts of byte lanes, 0 … 7: both ends, and 2 and 4 between them.
    constexpr auto LeftShiftByteSamples = std::to_array<int64_t>({ 0, 1, 2, 4, 7 });
    /// sshr's and ushr's shifts, 1 … the lane's bits: both ends of each lane size.
    constexpr auto RightShiftSamples = std::to_array<int64_t>({ 1, 2, 7, 8, 15, 16, 31, 32, 63, 64 });

    /// How many logical immediates of each width the samples take, spread evenly over the table.
    constexpr auto LogicalImmediateSamples = std::size_t { 24 };

    /// How many vector modified immediates the samples take spread evenly over the table, besides each form's
    /// first and last value.
    constexpr auto VectorImmediateSamples = std::size_t { 24 };

    /// Where a label lies from its branch: both directions, and each field's ends; Immediate14's reach is the
    /// first five.
    constexpr auto LabelDistances =
        std::to_array<int32_t>({ 0, 4, -4, 32'764, -32'768, 1'048'572, -1'048'576 });
    constexpr auto ShortLabelDistances = std::span { LabelDistances }.first(5);

    /// Where a label lies from an ldr q of its page offset (FixupKind::PageOffset16): 16-byte aligned, within
    /// the page the buffer starts.
    constexpr auto PageOffsetDistances = std::to_array<int32_t>({ 0, 16, -16, 4080 });

    /// The displacements a memory operand takes, by its field: in access units for a scaled one.
    constexpr auto ScaledOffsetUnits = std::to_array<int64_t>({ 0, 1, 0x555, 4095 });
    constexpr auto UnscaledOffsets = std::to_array<int64_t>({ 0, 1, -1, -8, 16, 255, -256 });
    constexpr auto PairOffsetUnits = std::to_array<int64_t>({ 0, 1, -1, 2, -2, 63, -64 });

    /// The spellings of the shift and extension fields and of the condition codes, as llvm-mc prints them.
    constexpr auto ShiftNames = std::to_array<std::string_view>({ "lsl", "lsr", "asr", "ror" });
    constexpr auto ExtensionNames =
        std::to_array<std::string_view>({ "uxtb", "uxth", "uxtw", "uxtx", "sxtb", "sxth", "sxtw", "sxtx" });
    constexpr auto ConditionNames = std::to_array<std::string_view>(
        { "eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al", "nv" });
    static_assert(ConditionNames.size() == ConditionCodeCount);

    /// The forms the frame code emits, sampled in every run whatever the stride picks: the frame record's
    /// push and pop and a callee-saved pair of each file (P6 Decision "The trampoline and entry adapters").
    /// Each is a row and its operands as numbers: a register's, then a pair address's base and offset.
    struct PinnedSampleRow
    {
        Mnemonic mnemonic;
        uint8_t first;
        uint8_t second;
        uint8_t base;
        int16_t offset;
    };

    constexpr auto PinnedSampleTable = std::to_array<PinnedSampleRow>({
        { .mnemonic = Mnemonic::StpXPreIndex, .first = 29, .second = 30, .base = 31, .offset = -16 },
        { .mnemonic = Mnemonic::LdpXPostIndex, .first = 29, .second = 30, .base = 31, .offset = 16 },
        { .mnemonic = Mnemonic::StpX, .first = 19, .second = 20, .base = 31, .offset = 16 },
        { .mnemonic = Mnemonic::LdpX, .first = 19, .second = 20, .base = 31, .offset = 16 },
        { .mnemonic = Mnemonic::StpD, .first = 8, .second = 9, .base = 31, .offset = 16 },
        { .mnemonic = Mnemonic::LdpD, .first = 8, .second = 9, .base = 31, .offset = 16 },
    });

    RegisterName generalName(uint32_t number)
    {
        return RegisterName::of(machine::PhysicalRegister { .registerClass = machine::RegisterClass::General,
                                                            .number = static_cast<uint8_t>(number) });
    }

    /// The register 31 a slot of @p role names.
    uint32_t register31Of(OperandRole role)
    {
        return std::to_underlying(role == OperandRole::GeneralOrStack ? GeneralRegister::StackPointer
                                                                      : GeneralRegister::Zero);
    }

    /// Every register of a register slot: x0 … x30 and its 31, or v0 … v31.
    SlotValues registerValues(OperandSlot const& slot, std::pmr::memory_resource& memory)
    {
        auto values = SlotValues { &memory };
        for (auto const number: std::views::iota(uint32_t { 0 }, uint32_t { RegistersPerFile }))
        {
            auto name = generalName(number);
            if (slot.role == OperandRole::Float)
                name.registerClass = machine::RegisterClass::Float;
            else if (number == 31)
                name = generalName(register31Of(slot.role));
            values.push_back({ .operand = RegisterOperand { .name = name } });
        }
        return values;
    }

    /// The candidates the samples give an immediate field, by its row: those its range admits are taken.
    struct FieldSampleRow
    {
        Field field;
        std::span<int64_t const> candidates;
    };

    constexpr auto ShiftTypeSamples = std::to_array<int64_t>({ 0, 1, 2, 3 });
    constexpr auto Shift12Samples = std::to_array<int64_t>({ 0, 1 });

    constexpr auto FieldSampleTable = std::to_array<FieldSampleRow>({
        { .field = Field::Immediate12, .candidates = Immediate12Samples },
        { .field = Field::Shift12, .candidates = Shift12Samples },
        { .field = Field::Immediate16, .candidates = Immediate16Samples },
        { .field = Field::HalfwordIndex, .candidates = ShiftTypeSamples },
        { .field = Field::ShiftType, .candidates = ShiftTypeSamples },
        { .field = Field::ArithmeticShiftType, .candidates = std::span { ShiftTypeSamples }.first(3) },
        { .field = Field::ShiftAmount, .candidates = WidthBitSamples },
        { .field = Field::BitfieldRotation, .candidates = WidthBitSamples },
        { .field = Field::BitfieldTopBit, .candidates = WidthBitSamples },
        { .field = Field::ExtendType, .candidates = ExtensionSamples },
        { .field = Field::TestBit, .candidates = TestBitSamples },
        { .field = Field::AddressImmediate, .candidates = AddressSamples },
        { .field = Field::FloatImmediate, .candidates = FloatImmediateSamples },
        { .field = Field::LaneByte, .candidates = LaneSamples },
        { .field = Field::LaneHalfword, .candidates = LaneSamples },
        { .field = Field::LaneWord, .candidates = LaneSamples },
        { .field = Field::LaneDoubleword, .candidates = LaneSamples },
        { .field = Field::SourceLaneByte, .candidates = LaneSamples },
        { .field = Field::SourceLaneHalfword, .candidates = LaneSamples },
        { .field = Field::SourceLaneWord, .candidates = LaneSamples },
        { .field = Field::SourceLaneDoubleword, .candidates = LaneSamples },
        { .field = Field::MemoryLaneByte, .candidates = LaneSamples },
        { .field = Field::MemoryLaneHalfword, .candidates = LaneSamples },
        { .field = Field::MemoryLaneWord, .candidates = LaneSamples },
        { .field = Field::MemoryLaneDoubleword, .candidates = LaneSamples },
        { .field = Field::ExtractIndex, .candidates = LaneSamples },
        { .field = Field::LeftShiftByte, .candidates = LeftShiftByteSamples },
        { .field = Field::LeftShiftHalfword, .candidates = WidthBitSamples },
        { .field = Field::LeftShiftWord, .candidates = WidthBitSamples },
        { .field = Field::LeftShiftDoubleword, .candidates = WidthBitSamples },
        { .field = Field::RightShiftByte, .candidates = RightShiftSamples },
        { .field = Field::RightShiftHalfword, .candidates = RightShiftSamples },
        { .field = Field::RightShiftWord, .candidates = RightShiftSamples },
        { .field = Field::RightShiftDoubleword, .candidates = RightShiftSamples },
    });

    /// How broadly a run of rows is sampled.
    enum class Breadth : uint8_t
    {
        Full,   ///< P5's rows: MaximumSamplesPerRow combinations.
        Vector, ///< P5b's NEON rows, whose two or three slots of 32 vector registers a fourth of that covers.
    };

    /// One breadth: the run of rows it samples, from its first row up to the next breadth's, and its cap.
    struct SamplingBreadthRow
    {
        Breadth breadth;            ///< The breadth; equal to the row's index.
        Mnemonic first;             ///< The first row of its run.
        std::size_t maximumSamples; ///< The most combinations a row of the run takes.
    };

    /// Every breadth, in the order of the runs of rows it samples. P5b's NEON rows take a fourth of P5's cap,
    /// which keeps arm64.golden at 6.5 MB rather than 11.9; P5's rows keep theirs, so that master's golden
    /// lines stay its prefix.
    constexpr auto SamplingBreadthTable = std::to_array<SamplingBreadthRow>({
        { .breadth = Breadth::Full, .first = Mnemonic {}, .maximumSamples = MaximumSamplesPerRow },
        { .breadth = Breadth::Vector, .first = Mnemonic::AddSixteenBytes, .maximumSamples = 128 },
    });

    static_assert(
        [] {
            for (auto const index: std::views::iota(std::size_t { 0 }, SamplingBreadthTable.size()))
            {
                auto const& row = SamplingBreadthTable[index];
                if (std::to_underlying(row.breadth) != index || row.maximumSamples == 0
                    || row.maximumSamples > MaximumSamplesPerRow
                    || (index == 0 ? row.first != Mnemonic {}
                                   : row.first <= SamplingBreadthTable[index - 1].first))
                    return false;
            }
            return SamplingBreadthTable.size() == std::to_underlying(Breadth::Vector) + std::size_t { 1 };
        }(),
        "SamplingBreadthTable must hold one row per Breadth, at the index of its enumerator, its runs in "
        "table order from the first row");

    /// The vector modified immediates the samples take: a spread over the table, its first and last value
    /// among them, and each form's first and last value, in table order.
    SlotValues vectorImmediateValues(std::pmr::memory_resource& memory)
    {
        auto const table = vectorModifiedImmediates();
        auto chosen = std::set<std::size_t> {};
        for (auto const step: std::views::iota(std::size_t { 0 }, VectorImmediateSamples))
            chosen.insert(step * (table.size() - 1) / (VectorImmediateSamples - 1));
        for (auto const& form: VectorImmediateFormTable)
        {
            auto const ofForm = [&](VectorModifiedImmediateRow const& row) {
                return vectorImmediateFormOf(row.encoding)->form == form.form;
            };
            auto const first = std::ranges::find_if(table, ofForm);
            auto const last = std::ranges::find_if(table | std::views::reverse, ofForm);
            Require(first != table.end()); // every form writes some value no earlier form does
            chosen.insert(static_cast<std::size_t>(first - table.begin()));
            chosen.insert(table.size() - 1 - static_cast<std::size_t>(last - table.rbegin()));
        }
        auto values = SlotValues { &memory };
        for (auto const index: chosen)
            values.push_back(
                { .operand = machine::Immediate { .value = static_cast<int64_t>(table[index].value) } });
        return values;
    }

    /// The immediates of @p field in @p row.
    SlotValues immediateValues(EncodingRow const& row, Field field, std::pmr::memory_resource& memory)
    {
        auto values = SlotValues { &memory };
        auto const width = operandWidthOf(row).value_or(OperandWidth::X64);
        if (field == Field::LogicalImmediate)
        {
            // A spread over the table, its first and its last value among them.
            auto const table = logicalImmediates(width);
            for (auto const step: std::views::iota(std::size_t { 0 }, LogicalImmediateSamples))
            {
                auto const index = step * (table.size() - 1) / (LogicalImmediateSamples - 1);
                values.push_back(
                    { .operand = machine::Immediate { .value = static_cast<int64_t>(table[index].value) } });
            }
            return values;
        }
        if (field == Field::VectorImmediate)
            return vectorImmediateValues(memory);
        auto const found = std::ranges::find(FieldSampleTable, field, &FieldSampleRow::field);
        Require(found != FieldSampleTable.end()); // every immediate field a row uses has a row here
        for (auto const value: found->candidates)
            if (immediateFieldValue(row, field, value).has_value()) // the encoder's own range rule
                values.push_back({ .operand = machine::Immediate { .value = value } });
        return values;
    }

    /// Every condition code.
    SlotValues conditionValues(std::pmr::memory_resource& memory)
    {
        auto values = SlotValues { &memory };
        for (auto const code: std::views::iota(int64_t { 0 }, static_cast<int64_t>(ConditionCodeCount)))
            values.push_back({ .operand = machine::Immediate { .value = code } });
        return values;
    }

    /// A label at each distance @p field reaches.
    SlotValues labelValues(Field field, std::pmr::memory_resource& memory)
    {
        auto values = SlotValues { &memory };
        auto const distances = field == Field::Immediate14 ? ShortLabelDistances
                               : field == Field::Immediate12
                                   ? std::span<int32_t const> { PageOffsetDistances }
                                   : std::span<int32_t const> { LabelDistances };
        for (auto const distance: distances)
            values.push_back({ .operand = LabelOperand {}, .labelDistance = distance });
        return values;
    }

    /// The addresses a memory slot takes in @p field: every base (sp among them) at each offset; for a
    /// register offset every index, each extension and both scales over a rotating base.
    SlotValues memoryValues(OperandSlot const& slot, Field field, std::pmr::memory_resource& memory)
    {
        auto values = SlotValues { &memory };
        auto const baseOf = [](uint32_t number) {
            return generalName(number == 31 ? register31Of(OperandRole::GeneralOrStack) : number);
        };
        if (field == Field::FirstSource)
        {
            // [base] alone: every base, sp among them.
            for (auto const base: std::views::iota(uint32_t { 0 }, uint32_t { RegistersPerFile }))
                values.push_back({ .operand = MemoryOperand { .base = baseOf(base), .displacement = 0 } });
            return values;
        }
        if (field == Field::SecondSource)
        {
            auto const scales = slot.accessBytes > 1 ? std::to_array<uint8_t>({ 1, slot.accessBytes })
                                                     : std::to_array<uint8_t>({ 1, 1 });
            auto rotation = uint32_t { 0 };
            for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { RegistersPerFile }))
                for (auto const extension:
                     { IndexExtension::None, IndexExtension::ZeroExtend32, IndexExtension::SignExtend32 })
                    for (auto const scale: std::span { scales }.first(slot.accessBytes > 1 ? 2 : 1))
                        values.push_back(
                            { .operand = MemoryOperand {
                                  .base = baseOf(rotation++ % RegistersPerFile),
                                  .index = generalName(index == 31 ? register31Of(OperandRole::GeneralOrZero)
                                                                   : index),
                                  .scale = scale,
                                  .extension = extension,
                                  .displacement = 0 } });
            return values;
        }
        auto offsets = std::span<int64_t const> { ScaledOffsetUnits };
        if (field == Field::Immediate9)
            offsets = UnscaledOffsets;
        else if (field == Field::Immediate7)
            offsets = PairOffsetUnits;
        auto const unit = field == Field::Immediate9 ? int64_t { 1 } : int64_t { slot.accessBytes };
        for (auto const base: std::views::iota(uint32_t { 0 }, uint32_t { RegistersPerFile }))
            for (auto const offset: offsets)
                values.push_back(
                    { .operand = MemoryOperand { .base = baseOf(base), .displacement = offset * unit } });
        return values;
    }

    /// The values the samples give explicit operand @p index of @p row.
    SlotValues valuesOf(EncodingRow const& row, std::size_t index, std::pmr::memory_resource& memory)
    {
        auto const& slot = row.slots[index];
        auto const field = operandField(row, index);
        switch (slot.role)
        {
            case OperandRole::GeneralOrZero:
            case OperandRole::GeneralOrStack:
            case OperandRole::Float: return registerValues(slot, memory);
            case OperandRole::Immediate: return immediateValues(row, field, memory);
            case OperandRole::Condition: return conditionValues(memory);
            case OperandRole::Label: return labelValues(field, memory);
            case OperandRole::Memory: return memoryValues(slot, field, memory);
        }
        return SlotValues { &memory }; // uncovered(role-without-case)
    }

    /// The register number an operand names (General 31 the stack pointer, 32 the zero register).
    uint32_t numberOf(MachineOperand const& operand)
    {
        return std::get<RegisterOperand>(operand).name.number;
    }

    /// Whether the architecture calls @p sample constrained unpredictable, which llvm-mc warns of: a pair
    /// load of one register twice, write-back into a base that is one of its General transfer registers
    /// (sp excepted), or an stlxr whose status register is its transfer register or its base (sp excepted).
    /// Registers compare by file and number, so d3 is never the base x3.
    bool isUnpredictable(EncodingRow const& row, EncodingSample const& sample)
    {
        auto transfers = std::array<std::optional<RegisterName>, 2> {};
        auto base = std::optional<RegisterName> {};
        auto status = std::optional<uint32_t> {};
        auto writesBack = false;
        for (auto const index: std::views::iota(std::size_t { 0 }, row.slots.size()))
        {
            auto const field = operandField(row, index);
            if (field == Field::Status)
                status = numberOf(sample.operands[index]);
            else if (field == Field::Transfer || field == Field::SecondTransfer)
                transfers[field == Field::Transfer ? 0 : 1] =
                    std::get<RegisterOperand>(sample.operands[index]).name;
            else if (row.slots[index].role == OperandRole::Memory)
            {
                base = std::get<MemoryOperand>(sample.operands[index]).base;
                writesBack = row.slots[index].addressForm == AddressForm::PreIndex
                             || row.slots[index].addressForm == AddressForm::PostIndex;
            }
        }
        auto const isLoad = (row.baseWord & (uint32_t { 1 } << 22)) != 0; // L, of the pair rows
        if (transfers[1] && isLoad && transfers[0] == transfers[1])
            return true;
        auto const stackPointer = generalName(std::to_underlying(GeneralRegister::StackPointer));
        if (status
            && ((transfers[0] && transfers[0]->number == *status)
                || (base && *base != stackPointer && base->number == *status)))
            return true;
        return writesBack && base && *base != stackPointer
               && std::ranges::any_of(transfers, [&](auto const& transfer) { return transfer == base; });
    }

    /// The sample of @p mnemonic taking value @p picks[i] of each slot's @p values[i].
    EncodingSample sampleOf(Mnemonic mnemonic,
                            std::span<SlotValues const> values,
                            std::span<std::size_t const> picks)
    {
        auto sample =
            EncodingSample { .mnemonic = mnemonic, .operandCount = static_cast<uint8_t>(values.size()) };
        for (auto const slot: std::views::iota(std::size_t { 0 }, values.size()))
        {
            auto const& value = values[slot][picks[slot]];
            sample.operands[slot] = value.operand;
            if (std::holds_alternative<LabelOperand>(value.operand))
                sample.labelDistance = value.labelDistance;
        }
        return sample;
    }

    /// The name of General register @p number in @p view (the stack pointer and the zero register by name).
    std::string generalText(uint32_t number, RegisterView view)
    {
        auto const isWord = view == RegisterView::Word;
        if (number == std::to_underlying(GeneralRegister::StackPointer))
            return isWord ? "wsp" : "sp";
        if (number == std::to_underlying(GeneralRegister::Zero))
            return isWord ? "wzr" : "xzr";
        return std::format("{}{}", isWord ? 'w' : 'x', number);
    }

    /// The name of Float register @p number in @p view (RegisterViewTable's spelling): `d3`, `v3.16b`, `v3`,
    /// or a table's two registers, `v31.16b, v0.16b`.
    std::string floatText(uint32_t number, RegisterView view)
    {
        auto const& row = viewRow(view);
        auto text = std::string {};
        for (auto const offset: std::views::iota(uint32_t { 0 }, uint32_t { row.registers }))
        {
            if (offset != 0)
                text += ", ";
            text += std::format("{}{}{}", row.prefix, (number + offset) % RegistersPerFile, row.suffix);
        }
        return text;
    }

    /// The value of the sample's operand in @p field.
    int64_t immediateIn(EncodingRow const& row, EncodingSample const& sample, Field field)
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, row.slots.size()))
            if (operandField(row, index) == field)
                return std::get<machine::Immediate>(sample.operands[index]).value;
        Require(false); // its callers ask of the fields their row has
        return 0;       // uncovered(no-such-field)
    }

    /// `[base, #offset]`, `[base, #offset]!`, `[base], #offset` or `[base, index{, extension{ #amount}}]`.
    std::string addressText(OperandSlot const& slot, Field field, MemoryOperand const& address)
    {
        auto const base = generalText(address.base.number, RegisterView::Doubleword);
        if (field == Field::SecondSource)
        {
            auto const isWordIndex = address.extension != IndexExtension::None;
            auto text = std::format("[{}, {}",
                                    base,
                                    generalText(address.index.number,
                                                isWordIndex ? RegisterView::Word : RegisterView::Doubleword));
            auto const amount =
                address.scale > 1 ? std::format(" #{}", std::countr_zero(address.scale)) : std::string {};
            switch (address.extension)
            {
                case IndexExtension::None:
                    if (!amount.empty())
                        text += ", lsl" + amount;
                    break;
                case IndexExtension::ZeroExtend32: text += ", uxtw" + amount; break;
                case IndexExtension::SignExtend32: text += ", sxtw" + amount; break;
            }
            return text + "]";
        }
        switch (slot.addressForm)
        {
            case AddressForm::PreIndex: return std::format("[{}, #{}]!", base, address.displacement);
            case AddressForm::PostIndex: return std::format("[{}], #{}", base, address.displacement);
            case AddressForm::Base: return std::format("[{}]", base);
            case AddressForm::Offset: break;
        }
        // llvm-mc prints a zero offset too under -M no-aliases.
        return std::format("[{}, #{}]", base, address.displacement);
    }

    /// The fields llvm-mc spells without a `#`: a lane's index, within the brackets after its register
    /// (`v1.s[3]`, `{ v0.b }[15]`).
    constexpr auto BareImmediateFields = std::to_array<Field>({
        Field::LaneByte,
        Field::LaneHalfword,
        Field::LaneWord,
        Field::LaneDoubleword,
        Field::SourceLaneByte,
        Field::SourceLaneHalfword,
        Field::SourceLaneWord,
        Field::SourceLaneDoubleword,
        Field::MemoryLaneByte,
        Field::MemoryLaneHalfword,
        Field::MemoryLaneWord,
        Field::MemoryLaneDoubleword,
    });

    /// The text of an immediate @p value in @p field.
    std::string immediateText(Field field, int64_t value)
    {
        if (std::ranges::contains(BareImmediateFields, field))
            return std::format("{}", value);
        switch (field)
        {
            case Field::Shift12: return std::format("lsl #{}", 12 * value);
            case Field::HalfwordIndex: return std::format("lsl #{}", 16 * value);
            case Field::ShiftType:
            case Field::ArithmeticShiftType:
                return std::string { ShiftNames[static_cast<std::size_t>(value)] };
            case Field::ExtendType: return std::string { ExtensionNames[static_cast<std::size_t>(value)] };
            case Field::LogicalImmediate: return std::format("#0x{:x}", static_cast<uint64_t>(value));
            case Field::FloatImmediate:
                return std::format("#{:.8f}", decodeFloatImmediate(static_cast<uint8_t>(value)));
            default: break;
        }
        return std::format("#{}", value);
    }

    /// The text of explicit operand @p index of @p sample.
    std::string operandText(EncodingRow const& row, EncodingSample const& sample, std::size_t index)
    {
        auto const& slot = row.slots[index];
        auto const field = operandField(row, index);
        auto const& operand = sample.operands[index];
        switch (slot.role)
        {
            case OperandRole::GeneralOrZero:
            case OperandRole::GeneralOrStack: {
                auto view = slot.view;
                if (view == RegisterView::WordByTestBit)
                    view = immediateIn(row, sample, Field::TestBit) < 32 ? RegisterView::Word
                                                                         : RegisterView::Doubleword;
                return generalText(numberOf(operand), view);
            }
            case OperandRole::Float: return floatText(numberOf(operand), slot.view);
            case OperandRole::Immediate:
                return immediateText(field, std::get<machine::Immediate>(operand).value);
            case OperandRole::Condition:
                return std::string {
                    ConditionNames[static_cast<std::size_t>(std::get<machine::Immediate>(operand).value)]
                };
            case OperandRole::Label: {
                // A label behind the instruction lies |distance| bytes before it, from the buffer's start
                // (encodeSample()): adrp names the pages between them, ldr q of a page offset the label's
                // offset in its page (P5b Decision D11).
                auto const site =
                    sample.labelDistance <= 0 ? int64_t { -sample.labelDistance } : int64_t { 0 };
                auto const target = site + sample.labelDistance;
                if (field == Field::AddressImmediate)
                    return std::format("#{}", (target & ~int64_t { 0xFFF }) - (site & ~int64_t { 0xFFF }));
                if (field == Field::Immediate12)
                    return std::format("#{}", target & int64_t { 0xFFF });
                return std::format("#{}", sample.labelDistance);
            }
            case OperandRole::Memory: return addressText(slot, field, std::get<MemoryOperand>(operand));
        }
        return {}; // uncovered(role-without-case)
    }

    /// Whether @p value has at most its halfword at @p shift set (LLVM's isMOVZMovAlias: a zero halfword
    /// shifted is no alias; a W register's shifts are 0 and 16 alone, so its guard of larger ones never
    /// applies).
    bool isWideZeroAlias(uint64_t value, uint32_t shift)
    {
        if (value == 0 && shift != 0)
            return false;
        return (value & ~(uint64_t { 0xFFFF } << shift)) == 0;
    }

    /// Whether some single movz writes @p value.
    bool isAnyWideZero(uint64_t value, uint32_t bits)
    {
        return std::ranges::any_of(std::views::iota(uint32_t { 0 }, bits / 16),
                                   [&](uint32_t halfword) { return isWideZeroAlias(value, 16 * halfword); });
    }

    /// The alias llvm-mc prints a bitfield move as: sxtb/sxth/sxtw (uxtb/uxth of a W row) of immr 0 and
    /// imms 7, 15 or 31; lsl, lsr or asr where the fields are a shift; sbfiz/ubfiz where immr exceeds imms;
    /// sbfx/ubfx otherwise.
    std::string bitfieldText(EncodingRow const& row, EncodingSample const& sample)
    {
        auto const isSigned = row.alias == PrintedAlias::SignedBitfield;
        auto const bits = int64_t { bitsOf(*operandWidthOf(row)) };
        auto const is64 = bits == 64;
        auto const immr = immediateIn(row, sample, Field::BitfieldRotation);
        auto const imms = immediateIn(row, sample, Field::BitfieldTopBit);
        auto const destination = operandText(row, sample, 0);
        auto const source = operandText(row, sample, 1);
        if (immr == 0)
        {
            auto extension = std::string_view {};
            if (imms == 7 && (isSigned || !is64))
                extension = isSigned ? "sxtb" : "uxtb";
            else if (imms == 15 && (isSigned || !is64))
                extension = isSigned ? "sxth" : "uxth";
            else if (imms == 31 && isSigned && is64)
                extension = "sxtw";
            if (!extension.empty())
                return std::format("{} {}, {}",
                                   extension,
                                   destination,
                                   generalText(numberOf(sample.operands[1]), RegisterView::Word));
        }
        if (!isSigned && imms != bits - 1 && imms + 1 == immr)
            return std::format("lsl {}, {}, #{}", destination, source, bits - 1 - imms);
        if (imms == bits - 1)
            return std::format("{} {}, {}, #{}", isSigned ? "asr" : "lsr", destination, source, immr);
        if (immr > imms)
            return std::format("{} {}, {}, #{}, #{}",
                               isSigned ? "sbfiz" : "ubfiz",
                               destination,
                               source,
                               bits - immr,
                               imms + 1);
        return std::format(
            "{} {}, {}, #{}, #{}", isSigned ? "sbfx" : "ubfx", destination, source, immr, imms - immr + 1);
    }

    /// `mov rd, #value`, @p value spelled signed at @p row's width, as llvm-mc prints a mov alias.
    std::string movText(EncodingRow const& row, EncodingSample const& sample, uint64_t value)
    {
        auto const signedValue = bitsOf(*operandWidthOf(row)) == 32
                                     ? int64_t { static_cast<int32_t>(static_cast<uint32_t>(value)) }
                                     : static_cast<int64_t>(value);
        return std::format("mov {}, #{}", operandText(row, sample, 0), signedValue);
    }

    /// The mov a movz or movn prints as: where one movz writes the value (a zero halfword unshifted), and for
    /// movn only where no movz writes its inverted value, which takes precedence.
    std::optional<std::string> wideMoveText(EncodingRow const& row, EncodingSample const& sample)
    {
        auto const width = *operandWidthOf(row);
        auto const halfword = static_cast<uint64_t>(immediateIn(row, sample, Field::Immediate16));
        auto const shift = static_cast<uint32_t>(16 * immediateIn(row, sample, Field::HalfwordIndex));
        auto value = halfword << shift;
        if (!isWideZeroAlias(value, shift))
            return std::nullopt;
        if (row.alias == PrintedAlias::WideInverted)
        {
            value = ~value & maskOf(width);
            if (isAnyWideZero(value, bitsOf(width)))
                return std::nullopt;
        }
        return movText(row, sample, value);
    }

    /// The mov a bit-mask orr from the zero register prints as, where no wide move writes the value.
    std::optional<std::string> bitMaskText(EncodingRow const& row, EncodingSample const& sample)
    {
        auto const width = *operandWidthOf(row);
        if (numberOf(sample.operands[1]) != std::to_underlying(GeneralRegister::Zero))
            return std::nullopt;
        auto const value =
            static_cast<uint64_t>(immediateIn(row, sample, Field::LogicalImmediate)) & maskOf(width);
        if (isAnyWideZero(value, bitsOf(width)) || isAnyWideZero(~value & maskOf(width), bitsOf(width)))
            return std::nullopt;
        return movText(row, sample, value);
    }

    /// How llvm-mc spells a vector modified immediate of one form: its mnemonic and arrangement, and how its
    /// operand follows from the value it writes.
    enum class VectorOperandSpelling : uint8_t
    {
        ShiftedByte, ///< `#imm8, lsl #shift` (`msl` where ones are shifted in): the value's byte at the
                     ///< shift.
        Byte,        ///< `#imm8`: the value's low byte.
        Mask,        ///< `#0x…`: the value itself.
        Single,      ///< `#1.00000000`: the float in its low word.
        Double,      ///< The double it is.
    };

    /// Whether a form writes what its operand spells, or its inverse (mvni).
    enum class Written : uint8_t
    {
        AsSpelled,
        Inverted,
    };

    /// What a shifted byte's shift brings in below it: zeros (`lsl`) or ones (`msl`).
    enum class ShiftedIn : uint8_t
    {
        Zeros,
        Ones,
    };

    /// One form's spelling.
    struct VectorImmediateSpellingRow
    {
        VectorImmediateForm form;      ///< The form; equal to the row's index.
        std::string_view mnemonic;     ///< movi, mvni or fmov.
        std::string_view arrangement;  ///< The destination's lanes.
        uint32_t laneBits;             ///< Their size: the spelled operand is each lane's.
        VectorOperandSpelling operand; ///< How its operand follows from the value.
        ShiftedIn shiftedIn;           ///< What its shift brings in: `lsl` or `msl` (Zeros for no shift).
        Written written;               ///< What it writes of its operand.
    };

    constexpr auto VectorImmediateSpellingTable = std::to_array<VectorImmediateSpellingRow>({
        { .form = VectorImmediateForm::Shifted32,
          .mnemonic = "movi",
          .arrangement = "4s",
          .laneBits = 32,
          .operand = VectorOperandSpelling::ShiftedByte,
          .shiftedIn = ShiftedIn::Zeros,
          .written = Written::AsSpelled },
        { .form = VectorImmediateForm::Shifted16,
          .mnemonic = "movi",
          .arrangement = "8h",
          .laneBits = 16,
          .operand = VectorOperandSpelling::ShiftedByte,
          .shiftedIn = ShiftedIn::Zeros,
          .written = Written::AsSpelled },
        { .form = VectorImmediateForm::Inverted32,
          .mnemonic = "mvni",
          .arrangement = "4s",
          .laneBits = 32,
          .operand = VectorOperandSpelling::ShiftedByte,
          .shiftedIn = ShiftedIn::Zeros,
          .written = Written::Inverted },
        { .form = VectorImmediateForm::Inverted16,
          .mnemonic = "mvni",
          .arrangement = "8h",
          .laneBits = 16,
          .operand = VectorOperandSpelling::ShiftedByte,
          .shiftedIn = ShiftedIn::Zeros,
          .written = Written::Inverted },
        { .form = VectorImmediateForm::Ones32,
          .mnemonic = "movi",
          .arrangement = "4s",
          .laneBits = 32,
          .operand = VectorOperandSpelling::ShiftedByte,
          .shiftedIn = ShiftedIn::Ones,
          .written = Written::AsSpelled },
        { .form = VectorImmediateForm::InvertedOnes32,
          .mnemonic = "mvni",
          .arrangement = "4s",
          .laneBits = 32,
          .operand = VectorOperandSpelling::ShiftedByte,
          .shiftedIn = ShiftedIn::Ones,
          .written = Written::Inverted },
        { .form = VectorImmediateForm::Bytes,
          .mnemonic = "movi",
          .arrangement = "16b",
          .laneBits = 8,
          .operand = VectorOperandSpelling::Byte,
          .shiftedIn = ShiftedIn::Zeros,
          .written = Written::AsSpelled },
        { .form = VectorImmediateForm::ByteMask,
          .mnemonic = "movi",
          .arrangement = "2d",
          .laneBits = 64,
          .operand = VectorOperandSpelling::Mask,
          .shiftedIn = ShiftedIn::Zeros,
          .written = Written::AsSpelled },
        { .form = VectorImmediateForm::Single,
          .mnemonic = "fmov",
          .arrangement = "4s",
          .laneBits = 32,
          .operand = VectorOperandSpelling::Single,
          .shiftedIn = ShiftedIn::Zeros,
          .written = Written::AsSpelled },
        { .form = VectorImmediateForm::Double,
          .mnemonic = "fmov",
          .arrangement = "2d",
          .laneBits = 64,
          .operand = VectorOperandSpelling::Double,
          .shiftedIn = ShiftedIn::Zeros,
          .written = Written::AsSpelled },
    });

    static_assert(
        [] {
            for (auto const index: std::views::iota(std::size_t { 0 }, VectorImmediateSpellingTable.size()))
                if (std::to_underlying(VectorImmediateSpellingTable[index].form) != index)
                    return false;
            return VectorImmediateSpellingTable.size() == VectorImmediateFormTable.size();
        }(),
        "VectorImmediateSpellingTable must hold one row per VectorImmediateForm, at the index of its "
        "enumerator");

    /// @p lane repeated through a 64-bit half in lanes of @p bits.
    uint64_t replicated(uint64_t lane, uint32_t bits)
    {
        auto value = uint64_t { 0 };
        for (auto const index: std::views::iota(0U, 64 / bits))
            value |= lane << (index * bits);
        return value;
    }

    /// The value the movi, mvni or fmov of @p spelling writes into each 64-bit half when its operand spells
    /// @p imm8 shifted by @p shift, or @p written itself (a mask, a float, a double): the lane it spells, the
    /// shift bringing in zeros or ones, repeated in every lane, and inverted for mvni. Independent of
    /// decodeVectorModifiedImmediate(), whose table the encoder searches, so that a value the table holds
    /// wrongly reads as other than its text.
    uint64_t spelledValue(VectorImmediateSpellingRow const& spelling,
                          uint64_t imm8,
                          uint32_t shift,
                          uint64_t written)
    {
        auto lane = written;
        switch (spelling.operand)
        {
            case VectorOperandSpelling::ShiftedByte:
                lane = (imm8 << shift)
                       | (spelling.shiftedIn == ShiftedIn::Ones ? (uint64_t { 1 } << shift) - 1
                                                                : uint64_t { 0 });
                break;
            case VectorOperandSpelling::Byte: lane = imm8; break;
            case VectorOperandSpelling::Mask:
                // Each byte of the mask is all zeros or all ones: the byte's top bit spells it.
                lane = 0;
                for (auto const byte: std::views::iota(0U, 8U))
                    lane |= ((written >> ((8 * byte) + 7)) & 1) * (uint64_t { 0xFF } << (8 * byte));
                break;
            case VectorOperandSpelling::Single: lane = written & 0xFFFF'FFFF; break;
            case VectorOperandSpelling::Double: break;
        }
        auto const value = replicated(lane, spelling.laneBits);
        return spelling.written == Written::Inverted ? ~value : value;
    }

    /// The movi, mvni or fmov writing the sample's value, as llvm-mc spells it: its form is the table's (what
    /// the encoder chose), its operand and shift rendered from the value alone, so that a table row whose
    /// fields do not write its value reads as another instruction; and the operand spelled must write the
    /// value again (spelledValue()), so that a table value no instruction writes is refused, not spelled.
    std::string vectorImmediateText(EncodingRow const& row, EncodingSample const& sample)
    {
        auto const value = static_cast<uint64_t>(immediateIn(row, sample, Field::VectorImmediate));
        auto const encoding = encodeVectorModifiedImmediate(value);
        Require(encoding.has_value()); // the samples are values of the table
        auto const form = *vectorImmediateFormOf(*encoding);
        auto const& spelling = VectorImmediateSpellingTable[std::to_underlying(form.form)];
        auto const written = spelling.written == Written::Inverted ? ~value : value;
        auto const shift = spelling.operand == VectorOperandSpelling::ShiftedByte
                               ? vectorImmediateShiftOf(form, *encoding)
                               : 0U;
        auto const imm8 = (written >> shift) & 0xFF;
        Require(spelledValue(spelling, imm8, shift, written) == value); // its text writes it
        auto operand = std::string {};
        switch (spelling.operand)
        {
            case VectorOperandSpelling::ShiftedByte:
                operand = std::format(
                    "#{}, {} #{}", imm8, spelling.shiftedIn == ShiftedIn::Ones ? "msl" : "lsl", shift);
                break;
            case VectorOperandSpelling::Byte: operand = std::format("#{}", imm8); break;
            case VectorOperandSpelling::Mask: operand = std::format("#0x{:x}", written); break;
            case VectorOperandSpelling::Single:
                operand = std::format("#{:.8f}", std::bit_cast<float>(static_cast<uint32_t>(written)));
                break;
            case VectorOperandSpelling::Double:
                operand = std::format("#{:.8f}", std::bit_cast<double>(written));
                break;
        }
        return std::format(
            "{} v{}.{}, {}", spelling.mnemonic, numberOf(sample.operands[0]), spelling.arrangement, operand);
    }

    /// The text llvm-mc prints @p sample's row as, where it prints an alias (the row's PrintedAlias column);
    /// nullopt where it prints the template.
    std::optional<std::string> aliasText(EncodingRow const& row, EncodingSample const& sample)
    {
        switch (row.alias)
        {
            case PrintedAlias::None: return std::nullopt;
            case PrintedAlias::WideZero:
            case PrintedAlias::WideInverted: return wideMoveText(row, sample);
            case PrintedAlias::BitMask: return bitMaskText(row, sample);
            case PrintedAlias::SignedBitfield:
            case PrintedAlias::UnsignedBitfield: return bitfieldText(row, sample);
            case PrintedAlias::VectorImmediate: return vectorImmediateText(row, sample);
        }
        return std::nullopt; // uncovered(alias-without-case)
    }

    using Picks = std::pmr::vector<std::size_t>;

    /// The picks of @p pinned among the slots' @p values.
    Picks pinnedPicks(PinnedSampleRow const& pinned,
                      std::span<SlotValues const> values,
                      std::pmr::memory_resource& memory)
    {
        auto const pairBase =
            generalName(pinned.base == 31 ? register31Of(OperandRole::GeneralOrStack) : pinned.base);
        auto picks = Picks(values.size(), &memory);
        for (auto const slot: std::views::iota(std::size_t { 0 }, values.size()))
        {
            auto const matches = [&](SlotSample const& value) {
                if (auto const* address = std::get_if<MemoryOperand>(&value.operand))
                    return address->base == pairBase && address->displacement == pinned.offset;
                return std::get<RegisterOperand>(value.operand).name.number
                       == (slot == 0 ? pinned.first : pinned.second);
            };
            auto const found = std::ranges::find_if(values[slot], matches);
            Require(found != values[slot].end()); // a pinned form is made of sampled values
            picks[slot] = static_cast<std::size_t>(found - values[slot].begin());
        }
        return picks;
    }
} // namespace

std::size_t maximumSamplesOf(Mnemonic mnemonic) noexcept
{
    auto const run = std::ranges::find_last_if(
        SamplingBreadthTable, [mnemonic](SamplingBreadthRow const& row) { return row.first <= mnemonic; });
    return run.front().maximumSamples;
}

std::size_t samplingStride(std::size_t total, std::size_t maximum) noexcept
{
    // Odd, and then coprime with total by its odd factors too: n·stride mod total visits every number.
    auto stride = (total / maximum) | 1;
    while (std::gcd(stride, total) != 1)
        stride += 2;
    return stride;
}

std::pmr::vector<SlotSample> slotSamplesOf(Mnemonic mnemonic,
                                           std::size_t operand,
                                           std::pmr::memory_resource& memory)
{
    return valuesOf(encodingRow(mnemonic), operand, memory);
}

std::pmr::vector<EncodingSample> samplesFor(Mnemonic mnemonic, std::pmr::memory_resource& memory)
{
    auto const& row = encodingRow(mnemonic);
    auto values = std::pmr::vector<SlotValues> { &memory };
    for (auto const index: std::views::iota(std::size_t { 0 }, row.slots.size()))
        values.push_back(valuesOf(row, index, memory));

    auto total = std::size_t { 1 };
    auto widest = std::size_t { 1 };
    for (auto const& slotValues: values)
    {
        total *= slotValues.size();
        widest = std::max(widest, slotValues.size());
    }
    // A combination is a number, the last slot's value varying fastest; each is taken at most once.
    auto const numberOf = [&](std::span<std::size_t const> picks) {
        auto number = std::size_t { 0 };
        for (auto const slot: std::views::iota(std::size_t { 0 }, values.size()))
            number = (number * values[slot].size()) + picks[slot];
        return number;
    };
    auto const picksOf = [&](std::size_t number) {
        auto picks = Picks(values.size(), &memory);
        for (auto const slot: std::views::iota(std::size_t { 0 }, values.size()) | std::views::reverse)
        {
            picks[slot] = number % values[slot].size();
            number /= values[slot].size();
        }
        return picks;
    };
    auto const maximum = maximumSamplesOf(mnemonic);
    auto samples = std::pmr::vector<EncodingSample> { &memory };
    auto taken = std::set<std::size_t> {};
    // Takes @p picks, unless it was taken already or the architecture calls it unpredictable.
    auto const take = [&](Picks picks) {
        if (taken.contains(numberOf(picks)) || isUnpredictable(row, sampleOf(mnemonic, values, picks)))
            return;
        taken.insert(numberOf(picks));
        samples.push_back(sampleOf(mnemonic, values, picks));
    };
    if (total <= maximum)
    {
        for (auto const number: std::views::iota(std::size_t { 0 }, total))
            take(picksOf(number));
        return samples;
    }
    // The pinned forms first, each a combination of the slots' values.
    for (auto const& pinned: PinnedSampleTable)
        if (pinned.mnemonic == mnemonic)
            take(pinnedPicks(pinned, values, memory));
    // Every value of every slot once, on a diagonal whose slots are offset from each other (slot i takes
    // value step + i), so that two register slots of one file never meet on one register there; then a
    // stride coprime with the total through the other combinations, which visits each at most once.
    for (auto const step: std::views::iota(std::size_t { 0 }, widest))
    {
        auto picks = Picks(values.size(), &memory);
        for (auto const slot: std::views::iota(std::size_t { 0 }, values.size()))
            picks[slot] = (step + slot) % values[slot].size();
        take(std::move(picks));
    }
    auto const stride = samplingStride(total, maximum);
    auto number = std::size_t { 0 };
    for ([[maybe_unused]] auto const visited: std::views::iota(std::size_t { 0 }, total))
    {
        if (samples.size() >= maximum)
            break;
        number = (number + stride) % total;
        take(picksOf(number));
    }
    return samples;
}

std::string intendedText(EncodingSample const& sample)
{
    auto const& row = encodingRow(sample.mnemonic);
    if (auto alias = aliasText(row, sample))
        return *alias;
    auto const& text = row.llvmTemplate;
    auto rendered = std::string {};
    auto position = std::size_t { 0 };
    while (position < text.size())
    {
        auto const isEscaped = position + 1 < text.size() && text[position + 1] == text[position];
        if ((text[position] == '{' || text[position] == '}') && isEscaped)
        {
            rendered += text[position]; // `{{` and `}}`: a literal brace
            position += 2;
            continue;
        }
        if (text[position] == '{')
        {
            rendered += operandText(row, sample, static_cast<std::size_t>(text[position + 1] - '0'));
            position += 3;
            continue;
        }
        rendered += text[position];
        ++position;
    }
    return rendered;
}

std::expected<std::vector<uint8_t>, EncodeError> encodeSample(EncodingSample const& sample)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = machine::CodeBuffer { memory };
    auto const label = std::to_array({ buffer.createLabel() });
    auto const labels = EncodeLabels { .blocks = label };
    auto const distance = sample.labelDistance;
    // A label behind the branch is bound first, |distance| bytes before it; one ahead after it.
    auto const before = distance <= 0 ? std::size_t { static_cast<uint32_t>(-distance) } : std::size_t { 0 };
    if (distance <= 0)
    {
        buffer.bind(label[0]);
        buffer.emit(std::vector<uint8_t>(before, uint8_t { 0 }));
    }
    if (auto const encoded = encode(sample.mnemonic, sample.explicitOperands(), labels, buffer); !encoded)
        return std::unexpected { encoded.error() };
    if (distance > 0)
    {
        buffer.emit(std::vector<uint8_t>(static_cast<std::size_t>(distance) - 4, uint8_t { 0 }));
        buffer.bind(label[0]);
    }
    // A sample's label lies within LabelDistances' ±1 MiB: within every branch field's reach it is given in.
    auto const resolved = buffer.resolve();
    Require(resolved.has_value());
    auto const bytes = buffer.bytes().subspan(before, 4);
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
    auto const& row = encodingRow(sample.mnemonic);
    auto line = std::format("{}	{}	{}", hexOf(*bytes), intendedText(sample), row.name);
    if (row.spelling == OracleSpelling::Aliased)
        line += "	aliased";
    return line;
}

} // namespace isoline::compiler::arm64
