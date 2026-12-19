// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/Encoder.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::compiler::arm64
{

namespace
{
    using machine::CodeBuffer;
    using machine::FixupRequest;
    using machine::IndexExtension;
    using machine::LabelOperand;
    using machine::MachineOperand;
    using machine::MemoryOperand;
    using machine::RegisterClass;
    using machine::RegisterKind;
    using machine::RegisterName;
    using machine::RegisterOperand;

    /// The hardware number of register 31, which both the stack pointer and the zero register encode as.
    constexpr auto Register31 = uint32_t { 31 };

    /// What one instruction is while it is being assembled: its word and the fixup it needs, if any.
    struct Assembly
    {
        uint32_t word = 0;
        std::optional<FixupRequest> fixup {};
    };

    /// The field number of @p name in a General slot of @p role.
    std::expected<uint32_t, EncodeError> generalNumber(RegisterName const& name, OperandRole role)
    {
        if (name.kind != RegisterKind::Physical)
            return std::unexpected { EncodeError::RegisterNotEncodable };
        if (name.registerClass != RegisterClass::General)
            return std::unexpected { EncodeError::OperandMismatch };
        if (name.number < Register31)
            return name.number;
        auto const stackPointer = std::to_underlying(GeneralRegister::StackPointer);
        auto const zero = std::to_underlying(GeneralRegister::Zero);
        if ((name.number == stackPointer && role == OperandRole::GeneralOrStack)
            || (name.number == zero && role == OperandRole::GeneralOrZero))
            return Register31;
        return std::unexpected { EncodeError::RegisterNotEncodable };
    }

    /// The field number of register operand @p operand in a slot of @p role.
    std::expected<uint32_t, EncodeError> registerNumber(MachineOperand const& operand, OperandRole role)
    {
        auto const* reg = std::get_if<RegisterOperand>(&operand);
        if (reg == nullptr)
            return std::unexpected { EncodeError::OperandMismatch };
        if (role != OperandRole::Float)
            return generalNumber(reg->name, role);
        if (reg->name.kind != RegisterKind::Physical)
            return std::unexpected { EncodeError::RegisterNotEncodable };
        if (reg->name.registerClass != RegisterClass::Float)
            return std::unexpected { EncodeError::OperandMismatch };
        if (reg->name.number >= RegistersPerFile)
            return std::unexpected { EncodeError::RegisterNotEncodable };
        return reg->name.number;
    }

    /// The VectorImmediate field's value of @p encoding: imm8, cmode above it, op above that (its FieldTable
    /// runs place them).
    uint64_t packedFieldOf(VectorModifiedImmediate encoding)
    {
        return uint64_t { encoding.imm8 } | (uint64_t { encoding.cmode } << 8)
               | (uint64_t { encoding.op } << 12);
    }

    /// The bits of the row's operand width; 64 for a row without one.
    uint32_t operandBitsOf(EncodingRow const& row)
    {
        auto const width = operandWidthOf(row);
        return width ? bitsOf(*width) : 64;
    }

    /// The offset field value of @p displacement in offset field @p field of an @p accessBytes access, by its
    /// OffsetFieldRow: in its unit, within its signed or unsigned range.
    std::expected<uint64_t, EncodeError> offsetField(Field field, int64_t displacement, uint8_t accessBytes)
    {
        auto const row = offsetFieldRow(field);
        Require(row.has_value()); // fits() admits a memory slot in an offset field or SecondSource alone
        auto const scale = row->unit == OffsetUnit::AccessSize ? int64_t { accessBytes } : int64_t { 1 };
        auto const bits = valueBitsOf(fieldRow(field));
        auto const isSigned = row->signedness == machine::Signedness::Signed;
        auto const lowest = isSigned ? -(int64_t { 1 } << (bits - 1)) * scale : 0;
        auto const highest =
            (isSigned ? (int64_t { 1 } << (bits - 1)) - 1 : (int64_t { 1 } << bits) - 1) * scale;
        if (displacement < lowest || displacement > highest)
            return std::unexpected { EncodeError::ImmediateOutOfRange };
        if (displacement % scale != 0)
            return std::unexpected { EncodeError::MisalignedOffset };
        return static_cast<uint64_t>(displacement / scale);
    }

    /// Memory operand @p operand of @p slot, its offset in @p field, into @p assembly's word.
    std::expected<void, EncodeError> placeMemory(OperandSlot const& slot,
                                                 Field field,
                                                 MachineOperand const& operand,
                                                 Assembly& assembly)
    {
        auto const* address = std::get_if<MemoryOperand>(&operand);
        if (address == nullptr)
            return std::unexpected { EncodeError::OperandMismatch };
        auto const base = generalNumber(address->base, OperandRole::GeneralOrStack);
        if (!base)
            return std::unexpected { base.error() };
        assembly.word |= placeInto(fieldRow(Field::FirstSource), *base);
        auto const hasIndex = address->index.kind != RegisterKind::None;
        if (field == Field::FirstSource)
        {
            // [base] alone: the form has neither an offset nor an index.
            if (hasIndex || address->extension != IndexExtension::None || address->displacement != 0)
                return std::unexpected { EncodeError::OperandMismatch };
            return {};
        }
        if (field != Field::SecondSource)
        {
            if (hasIndex || address->extension != IndexExtension::None)
                return std::unexpected { EncodeError::OperandMismatch };
            auto const offset = offsetField(field, address->displacement, slot.accessBytes);
            if (!offset)
                return std::unexpected { offset.error() };
            assembly.word |= placeInto(fieldRow(field), *offset);
            return {};
        }
        if (!hasIndex || address->displacement != 0)
            return std::unexpected { EncodeError::OperandMismatch };
        auto const index = generalNumber(address->index, OperandRole::GeneralOrZero);
        if (!index)
            return std::unexpected { index.error() };
        auto const scaled = indexScaledBit(address->scale, slot.accessBytes);
        if (!scaled)
            return std::unexpected { EncodeError::ImmediateOutOfRange };
        assembly.word |= placeInto(fieldRow(Field::SecondSource), *index)
                         | placeInto(fieldRow(Field::ExtendType),
                                     IndexExtensionTable[std::to_underlying(address->extension)].option)
                         | placeInto(fieldRow(Field::IndexScaled), *scaled);
        return {};
    }

    /// Label operand @p operand in @p field: the fixup to its block's label.
    std::expected<FixupRequest, EncodeError> labelFixup(Field field,
                                                        MachineOperand const& operand,
                                                        EncodeLabels const& labels)
    {
        auto const* target = std::get_if<LabelOperand>(&operand);
        if (target == nullptr)
            return std::unexpected { EncodeError::OperandMismatch };
        auto const block = static_cast<std::size_t>(target->block);
        if (block >= labels.blocks.size())
            return std::unexpected { EncodeError::UnknownLabel };
        auto const row = labelFieldRow(field);
        Require(row.has_value()); // fits() admits a Label in these fields alone
        return FixupRequest {
            .kind = row->kind, .target = labels.blocks[block], .anchor = std::nullopt, .addend = 0
        };
    }

    /// Explicit operand @p operand of @p slot into @p field of @p assembly.
    std::expected<void, EncodeError> placeOperand(EncodingRow const& row,
                                                  OperandSlot const& slot,
                                                  Field field,
                                                  MachineOperand const& operand,
                                                  EncodeLabels const& labels,
                                                  Assembly& assembly)
    {
        switch (slot.role)
        {
            case OperandRole::GeneralOrZero:
            case OperandRole::GeneralOrStack:
            case OperandRole::Float: {
                auto const number = registerNumber(operand, slot.role);
                if (!number)
                    return std::unexpected { number.error() };
                assembly.word |= placeInto(fieldRow(field), *number);
                return {};
            }
            case OperandRole::Immediate:
            case OperandRole::Condition: {
                auto const* immediate = std::get_if<machine::Immediate>(&operand);
                if (immediate == nullptr)
                    return std::unexpected { EncodeError::OperandMismatch };
                auto const value = immediateFieldValue(row, field, immediate->value);
                if (!value)
                    return std::unexpected { value.error() };
                assembly.word |= placeInto(fieldRow(field), *value);
                return {};
            }
            case OperandRole::Label: {
                auto const fixup = labelFixup(field, operand, labels);
                if (!fixup)
                    return std::unexpected { fixup.error() };
                assembly.fixup = *fixup;
                return {};
            }
            case OperandRole::Memory: return placeMemory(slot, field, operand, assembly);
        }
        return std::unexpected { EncodeError::OperandMismatch }; // uncovered(role-without-case)
    }
} // namespace

std::string_view describe(EncodeError error) noexcept
{
    static constexpr auto Names = std::to_array<std::string_view>({ "register not encodable",
                                                                    "immediate out of range",
                                                                    "misaligned offset",
                                                                    "unknown condition",
                                                                    "operand mismatch",
                                                                    "unknown label" });
    static_assert(Names.size() == std::to_underlying(EncodeError::UnknownLabel) + 1);
    return Names[std::to_underlying(error)];
}

std::expected<uint64_t, EncodeError> immediateFieldValue(EncodingRow const& row,
                                                         Field field,
                                                         int64_t value) noexcept
{
    auto const& rowOfField = fieldRow(field);
    auto const bits = valueBitsOf(rowOfField);
    auto const inRange = [&](int64_t lowest, int64_t highest) -> std::expected<uint64_t, EncodeError> {
        if (value < lowest || value > highest)
            return std::unexpected { EncodeError::ImmediateOutOfRange };
        return static_cast<uint64_t>(value);
    };
    switch (rowOfField.range)
    {
        case FieldRange::Unsigned: return inRange(0, (int64_t { 1 } << bits) - 1);
        case FieldRange::Signed:
            return inRange(-(int64_t { 1 } << (bits - 1)), (int64_t { 1 } << (bits - 1)) - 1);
        case FieldRange::OperandBits: return inRange(0, int64_t { operandBitsOf(row) } - 1);
        case FieldRange::ShiftWithoutRotate: return inRange(0, 2);
        case FieldRange::Halfwords: return inRange(0, int64_t { operandBitsOf(row) / 16 } - 1);
        case FieldRange::WordExtension:
            if (std::ranges::none_of(WordExtensions,
                                     [value](uint8_t extension) { return std::cmp_equal(extension, value); }))
                return std::unexpected { EncodeError::ImmediateOutOfRange };
            return static_cast<uint64_t>(value);
        case FieldRange::BitMask: {
            auto const width = operandWidthOf(row).value_or(OperandWidth::X64);
            auto const encoded = encodeLogicalImmediate(static_cast<uint64_t>(value), width);
            if (!encoded)
                return std::unexpected { EncodeError::ImmediateOutOfRange };
            return (uint64_t { encoded->n } << 12) | (uint64_t { encoded->immr } << 6) | encoded->imms;
        }
        case FieldRange::Condition:
            if (value < 0 || std::cmp_greater_equal(value, ConditionCodeCount))
                return std::unexpected { EncodeError::UnknownCondition };
            return static_cast<uint64_t>(value);
        case FieldRange::RightShift: {
            auto const lanes = int64_t { 1 } << bits; // the lane's bits: a shift of 1 … lanes
            if (value < 1 || value > lanes)
                return std::unexpected { EncodeError::ImmediateOutOfRange };
            return static_cast<uint64_t>(lanes - value);
        }
        case FieldRange::VectorImmediate: {
            auto const encoded = encodeVectorModifiedImmediate(static_cast<uint64_t>(value));
            if (!encoded)
                return std::unexpected { EncodeError::ImmediateOutOfRange };
            return packedFieldOf(*encoded);
        }
        case FieldRange::Register:
        case FieldRange::Displacement: break;
    }
    return std::unexpected { EncodeError::OperandMismatch }; // a register, label or memory field
}

std::expected<void, EncodeError> encode(Mnemonic mnemonic,
                                        std::span<MachineOperand const> operands,
                                        EncodeLabels const& labels,
                                        CodeBuffer& buffer)
{
    auto const& row = encodingRow(mnemonic);
    if (operands.size() != row.slots.size())
        return std::unexpected { EncodeError::OperandMismatch };
    auto assembly = Assembly { .word = row.baseWord, .fixup = std::nullopt };
    auto operand = std::size_t { 0 };
    for (auto const& use: row.fields)
    {
        if (use.binding == FieldBinding::Fixed)
        {
            assembly.word |= placeInto(fieldRow(use.field), use.value);
            continue;
        }
        if (auto const placed =
                placeOperand(row, row.slots[operand], use.field, operands[operand], labels, assembly);
            !placed)
            return std::unexpected { placed.error() };
        ++operand;
    }
    // A memory operand that may fault in a guard page records a fault site at the instruction, the step
    // countdown in the register the access names, else in the execution state (machine::memoryAccessFault()):
    // after the word encodes, so that a refused instruction records nothing.
    for (auto const& candidate: operands)
        if (auto const* address = std::get_if<MemoryOperand>(&candidate);
            address != nullptr && address->faultMode == FaultMode::MayFault)
        {
            // An allocated function names physical registers only.
            Require(address->countdown.kind != RegisterKind::Virtual);
            auto const fault = machine::memoryAccessFault(
                address->countdown.kind == RegisterKind::Physical
                    ? std::optional { static_cast<uint8_t>(address->countdown.number) }
                    : std::nullopt);
            buffer.recordFaultSite(address->memory, fault.trap, fault.stepCountdown);
        }
    if (assembly.fixup)
        buffer.emitFixup(*assembly.fixup);
    buffer.emitLittleEndian(assembly.word, 4);
    return {};
}

std::array<MachineOperand, SynthesisOperandCount> synthesisOperands(SynthesisStep const& step,
                                                                    GeneralRegister destination) noexcept
{
    ISOLINE_PRECONDITION(destination != GeneralRegister::StackPointer
                         && destination != GeneralRegister::Zero);
    auto operands = std::array<MachineOperand, SynthesisOperandCount> {};
    operands[0] = RegisterOperand { .name = RegisterName::of(physical(destination)),
                                    .role = machine::OperandRole::Def };
    if (step.operation == SynthesisOperation::OrrImmediate)
    {
        ISOLINE_INVARIANT(step.logical.has_value());
        auto const value = decodeLogicalImmediate(*step.logical, step.width);
        ISOLINE_INVARIANT(value.has_value());
        operands[1] = RegisterOperand { .name = RegisterName::of(physical(GeneralRegister::Zero)) };
        operands[2] = machine::Immediate { .value = static_cast<int64_t>(*value) };
    }
    else
    {
        operands[1] = machine::Immediate { .value = step.halfword };
        operands[2] = machine::Immediate { .value = step.shift / 16 };
    }
    return operands;
}

std::expected<void, EncodeError> encodeSynthesis(std::span<SynthesisStep const> steps,
                                                 GeneralRegister destination,
                                                 CodeBuffer& buffer)
{
    for (auto const& step: steps)
        if (auto const encoded =
                encode(mnemonicOf(step), synthesisOperands(step, destination), EncodeLabels {}, buffer);
            !encoded)
            return std::unexpected { encoded.error() };
    return {};
}

} // namespace isoline::compiler::arm64
