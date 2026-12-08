// SPDX-License-Identifier: Apache-2.0
#pragma once

// The columns arm64's encoding table (Encodings.def) is written in: the fields of a 32-bit instruction word,
// one row each, and what an operand slot names. An arm64 instruction is a fixed word: a row's base word with
// each of its fields ORed in, one per explicit operand (or a value the row fixes, a hint's number), so the
// encoder (Encoder.hpp) needs no code of any one instruction, only FieldTable and the operands' roles.
//
// The hardware encodes register 31 as the stack pointer in some slots and as the zero register in others,
// and an `add x16, sp, #n` encoded in a slot of the other kind silently computes `xzr + n` (P6 Review Focus
// 1). So every register slot says which it names, GeneralOrStack or GeneralOrZero, and the encoder refuses
// the register (GeneralRegister::StackPointer or GeneralRegister::Zero) that the slot cannot name.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <utility>

#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>

namespace isoline::compiler::arm64
{

/// A field of an instruction word: where an operand, or a value a row fixes, goes.
enum class Field : uint8_t
{
    Destination,         ///< Rd, bits 0–4.
    FirstSource,         ///< Rn, bits 5–9 (a memory operand's base).
    SecondSource,        ///< Rm, bits 16–20 (a register-offset memory operand's index).
    Addend,              ///< Ra, bits 10–14 (madd, msub).
    Transfer,            ///< Rt, bits 0–4 (loads, stores, cbz, tbz).
    SecondTransfer,      ///< Rt2, bits 10–14 (ldp, stp).
    Immediate12,         ///< imm12, bits 10–21 (add/sub; a scaled unsigned offset).
    Shift12,             ///< sh, bit 22: imm12 shifted left by 12.
    Immediate16,         ///< imm16, bits 5–20 (movz, movn, movk, brk).
    HalfwordIndex,       ///< hw, bits 21–22: the halfword movz, movn and movk write.
    Immediate19,         ///< imm19, bits 5–23: b.cond's, cbz's and cbnz's displacement over 4.
    Immediate26,         ///< imm26, bits 0–25: b's and bl's displacement over 4.
    Immediate14,         ///< imm14, bits 5–18: tbz's and tbnz's displacement over 4.
    Immediate7,          ///< imm7, bits 15–21: ldp's and stp's offset over the element size.
    Immediate9,          ///< imm9, bits 12–20: an unscaled, pre- or post-index offset.
    Condition,           ///< cond, bits 12–15 (csel, csinc, csinv, csneg, fcsel).
    LogicalImmediate,    ///< N:immr:imms, bits 10–22: and, orr, eor, ands with a bit mask.
    ShiftType,           ///< shift, bits 22–23: lsl, lsr, asr or ror of a logical instruction's Rm.
    ShiftAmount,         ///< imm6, bits 10–15: the shift of a shifted-register Rm.
    ExtendType,          ///< option, bits 13–15: the extension of an extended-register Rm.
    SixtyFourBit,        ///< sf, bit 31: an X (64-bit) operand width. Fixed by the row's Width column.
    TestBit,             ///< b5:b40, bits 31 and 19–23: the bit tbz and tbnz test.
    AddressImmediate,    ///< immhi:immlo, bits 5–23 and 29–30: adr's displacement.
    HintNumber,          ///< CRm:op2, bits 5–11: the hint a HINT-space instruction is.
    BranchCondition,     ///< cond, bits 0–3: b.cond's condition.
    ArithmeticShiftType, ///< shift, bits 22–23: lsl, lsr or asr (ror is reserved) of an add or sub's Rm.
    BitfieldRotation,    ///< immr, bits 16–21: sbfm's and ubfm's rotation.
    BitfieldTopBit,      ///< imms, bits 10–15: sbfm's and ubfm's top source bit.
    FloatImmediate,      ///< imm8, bits 13–20: fmov's float immediate (VFPExpandImm).
    IndexScaled,         ///< S, bit 12: a register-offset index scaled by the access size.
    Status,              ///< Rs, bits 16–20, written: stlxr's status (0 when the store succeeded).
    Comparand,           ///< Rs, bits 16–20, read and written: casal's expected value, then what memory held.
};

/// The last Field enumerator.
inline constexpr auto LastField = Field::Comparand;

/// What values a field's operand may take: its range check in the encoder.
enum class FieldRange : uint8_t
{
    Register,           ///< A register field: the operand is a register, checked by its slot's role.
    Unsigned,           ///< 0 … 2^width − 1.
    Signed,             ///< −2^(width − 1) … 2^(width − 1) − 1.
    OperandBits,        ///< 0 … the row's operand width in bits − 1 (a shift amount, a bit position).
    Halfwords,          ///< 0 … the row's operand width in halfwords − 1.
    Condition,          ///< A condition code, 0 … 15.
    BitMask,            ///< A value of the row's operand width a logical immediate encodes.
    WordExtension,      ///< An extension of a W register: uxtb, uxth, uxtw, sxtb, sxth or sxtw.
    ShiftWithoutRotate, ///< lsl, lsr or asr (0 … 2): ror is reserved for add and sub.
    Displacement,       ///< A label's displacement or a memory operand's offset, checked by its slot.
};

/// One run of a field's bits: @c width bits of the value from its bit @c sourceShift, at bit @c bitOffset.
struct FieldPart
{
    uint8_t bitOffset = 0;   ///< The word's bit the run starts at.
    uint8_t width = 0;       ///< How many bits it takes.
    uint8_t sourceShift = 0; ///< The value's bit the run starts with.
};

/// The most runs a field is split into (adr's immhi:immlo, tbz's b5:b40).
inline constexpr auto MaximumFieldParts = std::size_t { 2 };

/// One field of the instruction word: where its bits lie and what values it takes.
struct FieldRow
{
    Field field;                                       ///< The field; equal to the row's index.
    std::array<FieldPart, MaximumFieldParts> parts {}; ///< Its runs; the first partCount used.
    uint8_t partCount = 0;                             ///< How many runs it has.
    FieldRange range = FieldRange::Unsigned;           ///< What its operand may be.
};

/// A field of one run of @p width bits at @p bitOffset.
[[nodiscard]] constexpr FieldRow contiguousField(Field field,
                                                 uint8_t bitOffset,
                                                 uint8_t width,
                                                 FieldRange range) noexcept
{
    return FieldRow { .field = field,
                      .parts = { { { .bitOffset = bitOffset, .width = width, .sourceShift = 0 } } },
                      .partCount = 1,
                      .range = range };
}

/// Every Field's row, in enumerator order (ARM ARM, the A64 encoding index).
inline constexpr auto FieldTable = std::to_array<FieldRow>({
    contiguousField(Field::Destination, 0, 5, FieldRange::Register),
    contiguousField(Field::FirstSource, 5, 5, FieldRange::Register),
    contiguousField(Field::SecondSource, 16, 5, FieldRange::Register),
    contiguousField(Field::Addend, 10, 5, FieldRange::Register),
    contiguousField(Field::Transfer, 0, 5, FieldRange::Register),
    contiguousField(Field::SecondTransfer, 10, 5, FieldRange::Register),
    contiguousField(Field::Immediate12, 10, 12, FieldRange::Unsigned),
    contiguousField(Field::Shift12, 22, 1, FieldRange::Unsigned),
    contiguousField(Field::Immediate16, 5, 16, FieldRange::Unsigned),
    contiguousField(Field::HalfwordIndex, 21, 2, FieldRange::Halfwords),
    contiguousField(Field::Immediate19, 5, 19, FieldRange::Displacement),
    contiguousField(Field::Immediate26, 0, 26, FieldRange::Displacement),
    contiguousField(Field::Immediate14, 5, 14, FieldRange::Displacement),
    contiguousField(Field::Immediate7, 15, 7, FieldRange::Displacement),
    contiguousField(Field::Immediate9, 12, 9, FieldRange::Displacement),
    contiguousField(Field::Condition, 12, 4, FieldRange::Condition),
    contiguousField(Field::LogicalImmediate, 10, 13, FieldRange::BitMask),
    contiguousField(Field::ShiftType, 22, 2, FieldRange::Unsigned),
    contiguousField(Field::ShiftAmount, 10, 6, FieldRange::OperandBits),
    contiguousField(Field::ExtendType, 13, 3, FieldRange::WordExtension),
    contiguousField(Field::SixtyFourBit, 31, 1, FieldRange::Unsigned),
    FieldRow { .field = Field::TestBit,
               .parts = { { { .bitOffset = 19, .width = 5, .sourceShift = 0 },
                            { .bitOffset = 31, .width = 1, .sourceShift = 5 } } },
               .partCount = 2,
               .range = FieldRange::Unsigned },
    FieldRow { .field = Field::AddressImmediate,
               .parts = { { { .bitOffset = 29, .width = 2, .sourceShift = 0 },
                            { .bitOffset = 5, .width = 19, .sourceShift = 2 } } },
               .partCount = 2,
               .range = FieldRange::Signed },
    contiguousField(Field::HintNumber, 5, 7, FieldRange::Unsigned),
    contiguousField(Field::BranchCondition, 0, 4, FieldRange::Condition),
    contiguousField(Field::ArithmeticShiftType, 22, 2, FieldRange::ShiftWithoutRotate),
    contiguousField(Field::BitfieldRotation, 16, 6, FieldRange::OperandBits),
    contiguousField(Field::BitfieldTopBit, 10, 6, FieldRange::OperandBits),
    contiguousField(Field::FloatImmediate, 13, 8, FieldRange::Unsigned),
    contiguousField(Field::IndexScaled, 12, 1, FieldRange::Unsigned),
    contiguousField(Field::Status, 16, 5, FieldRange::Register),
    contiguousField(Field::Comparand, 16, 5, FieldRange::Register),
});

/// The row of @p field.
[[nodiscard]] constexpr FieldRow const& fieldRow(Field field) noexcept
{
    return FieldTable[std::to_underlying(field)];
}

/// How many bits @p row's value has: one past its parts' highest source bit.
[[nodiscard]] constexpr uint32_t valueBitsOf(FieldRow const& row) noexcept
{
    auto bits = uint32_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { row.partCount }))
        bits = std::max(bits, uint32_t { row.parts[index].sourceShift } + row.parts[index].width);
    return bits;
}

/// The bits of the instruction word @p row covers.
[[nodiscard]] constexpr uint32_t maskOf(FieldRow const& row) noexcept
{
    auto mask = uint32_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { row.partCount }))
        mask |= ((uint32_t { 1 } << row.parts[index].width) - 1) << row.parts[index].bitOffset;
    return mask;
}

/// @p value's low valueBitsOf() bits placed into @p row's bits of the word (two's complement for a signed
/// value).
[[nodiscard]] constexpr uint32_t placeInto(FieldRow const& row, uint64_t value) noexcept
{
    auto word = uint32_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { row.partCount }))
    {
        auto const& part = row.parts[index];
        auto const run = (value >> part.sourceShift) & ((uint64_t { 1 } << part.width) - 1);
        word |= static_cast<uint32_t>(run) << part.bitOffset;
    }
    return word;
}

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, FieldTable.size()))
        {
            auto const& row = FieldTable[index];
            if (std::to_underlying(row.field) != index || row.partCount == 0
                || row.partCount > MaximumFieldParts)
                return false;
            // The runs lie within the word and cover the value's bits once each, without a gap.
            auto covered = uint64_t { 0 };
            auto words = uint32_t { 0 };
            for (auto const part: std::views::iota(std::size_t { 0 }, std::size_t { row.partCount }))
            {
                auto const& run = row.parts[part];
                if (run.width == 0 || run.bitOffset + run.width > 32)
                    return false;
                auto const source = ((uint64_t { 1 } << run.width) - 1) << run.sourceShift;
                auto const bits = ((uint32_t { 1 } << run.width) - 1) << run.bitOffset;
                if ((covered & source) != 0 || (words & bits) != 0)
                    return false;
                covered |= source;
                words |= bits;
            }
            if (covered != (uint64_t { 1 } << valueBitsOf(row)) - 1)
                return false;
        }
        return FieldTable.size() == std::to_underlying(LastField) + 1;
    }(),
    "FieldTable must hold one row per Field, at the index of its enumerator, its runs within the word");

/// The fixup a label field takes: one row per field a Label slot may stand in.
struct LabelFieldRow
{
    Field field;             ///< The field.
    machine::FixupKind kind; ///< Its fixup (CodeBuffer.hpp), which places the displacement over 4 in it.
};

/// Every label field and its fixup.
inline constexpr auto LabelFieldTable = std::to_array<LabelFieldRow>({
    { .field = Field::Immediate26, .kind = machine::FixupKind::Branch26 },
    { .field = Field::Immediate19, .kind = machine::FixupKind::Branch19 },
    { .field = Field::Immediate14, .kind = machine::FixupKind::Branch14 },
});

/// The label row of @p field; nullopt for a field no label stands in.
[[nodiscard]] constexpr std::optional<LabelFieldRow> labelFieldRow(Field field) noexcept
{
    for (auto const& row: LabelFieldTable)
        if (row.field == field)
            return row;
    return std::nullopt;
}

/// How a memory slot's offset field counts its displacement.
enum class OffsetUnit : uint8_t
{
    Bytes,      ///< One byte per unit: an unscaled, pre- or post-index offset.
    AccessSize, ///< One access (a pair's element) per unit: the displacement must be a multiple of it.
};

/// One offset field of a memory slot: its unit and whether it is signed.
struct OffsetFieldRow
{
    Field field;                    ///< The field.
    OffsetUnit unit;                ///< What one unit of it is.
    machine::Signedness signedness; ///< Whether it is two's complement.
};

/// Every offset field. A register offset (SecondSource) has none: its displacement is 0.
inline constexpr auto OffsetFieldTable = std::to_array<OffsetFieldRow>({
    { .field = Field::Immediate12,
      .unit = OffsetUnit::AccessSize,
      .signedness = machine::Signedness::Unsigned },
    { .field = Field::Immediate9, .unit = OffsetUnit::Bytes, .signedness = machine::Signedness::Signed },
    { .field = Field::Immediate7, .unit = OffsetUnit::AccessSize, .signedness = machine::Signedness::Signed },
});

/// The offset row of @p field; nullopt for a field that is no offset.
[[nodiscard]] constexpr std::optional<OffsetFieldRow> offsetFieldRow(Field field) noexcept
{
    for (auto const& row: OffsetFieldTable)
        if (row.field == field)
            return row;
    return std::nullopt;
}

/// The option field of a register-offset address, by the index's extension (ARM ARM: 011 lsl of an X
/// index, 010 uxtw and 110 sxtw of a W one).
struct IndexExtensionRow
{
    machine::IndexExtension extension; ///< The extension; equal to the row's index.
    uint8_t option;                    ///< Its option field (Field::ExtendType's bits).
};

/// Every index extension's option, in IndexExtension order.
inline constexpr auto IndexExtensionTable = std::to_array<IndexExtensionRow>({
    { .extension = machine::IndexExtension::None, .option = 0b011 },
    { .extension = machine::IndexExtension::ZeroExtend32, .option = 0b010 },
    { .extension = machine::IndexExtension::SignExtend32, .option = 0b110 },
});

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, IndexExtensionTable.size()))
            if (std::to_underlying(IndexExtensionTable[index].extension) != index)
                return false;
        return IndexExtensionTable.size() == std::to_underlying(machine::IndexExtension::SignExtend32) + 1;
    }(),
    "IndexExtensionTable must hold one row per IndexExtension, at the index of its enumerator");

/// The S bit of a register-offset index scaled by @p scale for an access of @p accessBytes: 1 where the
/// scale is the access size (of more than a byte), 0 for a scale of 1; nullopt for any other scale.
[[nodiscard]] constexpr std::optional<uint8_t> indexScaledBit(uint8_t scale, uint8_t accessBytes) noexcept
{
    if (scale == accessBytes && accessBytes > 1)
        return uint8_t { 1 };
    if (scale == 1)
        return uint8_t { 0 };
    return std::nullopt;
}

/// The extensions an extended-register Rm of a W register takes (Field::ExtendType,
/// FieldRange::WordExtension): uxtb, uxth, uxtw, sxtb, sxth, sxtw. uxtx and sxtx take an X register, which no
/// row's slot does.
inline constexpr auto WordExtensions = std::to_array<uint8_t>({ 0b000, 0b001, 0b010, 0b100, 0b101, 0b110 });

/// The alias llvm-mc prints a row as even under -M no-aliases (LLVM 22.1.8's AArch64InstPrinter::printInst),
/// where its meaning decides it: the PrintedAlias column. intendedText() renders it instead of the template.
enum class PrintedAlias : uint8_t
{
    None,             ///< llvm-mc prints the template.
    WideZero,         ///< movz: `mov rd, #value` unless a zero halfword is shifted.
    WideInverted,     ///< movn: `mov rd, #value` where no movz writes the value.
    BitMask,          ///< orr from the zero register: `mov rd, #value` where no wide move writes it.
    SignedBitfield,   ///< sbfm: sxtb, sxth, sxtw, asr, sbfiz or sbfx, by immr and imms.
    UnsignedBitfield, ///< ubfm: uxtb, uxth, lsl, lsr, ubfiz or ubfx, by immr and imms.
};

/// What an operand slot names, and so which operand, and which register 31, it takes.
enum class OperandRole : uint8_t
{
    GeneralOrZero,  ///< A General register; 31 is the zero register (GeneralRegister::Zero).
    GeneralOrStack, ///< A General register; 31 is the stack pointer (GeneralRegister::StackPointer).
    Float,          ///< A SIMD and floating-point register.
    Immediate,      ///< An Immediate, in its field's range.
    Condition,      ///< A condition code, as an Immediate (ConditionCode).
    Label,          ///< A block of the function: a fixup to its label.
    Memory,         ///< A MemoryOperand; its base is GeneralOrStack.
};

/// How a register slot's register is spelled, which is also the part of it the instruction uses.
enum class RegisterView : uint8_t
{
    None,          ///< No register (an immediate, a condition, a label, memory).
    Word,          ///< w0 … w30, wsp, wzr: a General register's low 32 bits.
    Doubleword,    ///< x0 … x30, sp, xzr.
    WordByTestBit, ///< tbz's register: w where the tested bit is below 32, else x.
    Byte,          ///< b0 … b31: a Float register's low 8 bits.
    Single,        ///< s0 … s31.
    Double,        ///< d0 … d31.
    EightBytes,    ///< v0.8b … v31.8b: the low 64 bits as eight byte lanes.
};

/// How a memory operand's address is formed.
enum class AddressForm : uint8_t
{
    Offset,    ///< [base, offset]: no write-back.
    PreIndex,  ///< [base, offset]!: the base is updated before the access.
    PostIndex, ///< [base], offset: the base is updated after it.
    Base,      ///< [base]: no offset at all (ldar, stlr, the exclusive pair, the LSE forms): its field is the
               ///< base's own (Field::FirstSource).
};

/// Whether llvm-mc is asked to disassemble a row with or without its aliases (scripts/check-encodings.py).
enum class OracleSpelling : uint8_t
{
    Canonical, ///< With -M no-aliases: llvm-mc spells the instruction itself.
    /// Without -M no-aliases, for a row whose meaning llvm-mc shows only through an alias: a HINT-space row,
    /// which -M no-aliases spells `hint #n` (echoing the number the encoder wrote, where only `paciasp` names
    /// what the row means), a register offset, whose X index -M no-aliases prints as `lsl #size` whether
    /// the S bit scales it or not, and clrex, which it spells with the CRm the encoder fixed (`clrex #15`).
    Aliased,
};

/// One operand slot of an encoding row: what it names, how it is spelled, and for memory the access.
struct OperandSlot
{
    OperandRole role = OperandRole::Immediate;     ///< What it takes.
    RegisterView view = RegisterView::None;        ///< A register slot's spelling.
    uint8_t accessBytes = 0;                       ///< A memory slot's access (an element of a pair): 1 … 8.
    AddressForm addressForm = AddressForm::Offset; ///< A memory slot's address form.
};

/// Whether a field of a row takes an operand or holds a value the row fixes.
enum class FieldBinding : uint8_t
{
    Operand, ///< The next explicit operand.
    Fixed,   ///< FieldUse::value.
};

/// One field a row uses: what goes into it.
struct FieldUse
{
    Field field = Field::Destination;             ///< The field.
    FieldBinding binding = FieldBinding::Operand; ///< An operand's, or fixed.
    uint16_t value = 0;                           ///< The fixed value.
};

/// The spelling of Encodings.def's Fields column: each Field taking the next operand, and fixed().
namespace fields
{
#define ISOLINE_ARM64_FIELD(name) inline constexpr auto name = FieldUse { .field = Field::name };
    ISOLINE_ARM64_FIELD(Destination)
    ISOLINE_ARM64_FIELD(FirstSource)
    ISOLINE_ARM64_FIELD(SecondSource)
    ISOLINE_ARM64_FIELD(Addend)
    ISOLINE_ARM64_FIELD(Transfer)
    ISOLINE_ARM64_FIELD(SecondTransfer)
    ISOLINE_ARM64_FIELD(Immediate12)
    ISOLINE_ARM64_FIELD(Shift12)
    ISOLINE_ARM64_FIELD(Immediate16)
    ISOLINE_ARM64_FIELD(HalfwordIndex)
    ISOLINE_ARM64_FIELD(Immediate19)
    ISOLINE_ARM64_FIELD(Immediate26)
    ISOLINE_ARM64_FIELD(Immediate14)
    ISOLINE_ARM64_FIELD(Immediate7)
    ISOLINE_ARM64_FIELD(Immediate9)
    ISOLINE_ARM64_FIELD(Condition)
    ISOLINE_ARM64_FIELD(LogicalImmediate)
    ISOLINE_ARM64_FIELD(ShiftType)
    ISOLINE_ARM64_FIELD(ShiftAmount)
    ISOLINE_ARM64_FIELD(ExtendType)
    ISOLINE_ARM64_FIELD(TestBit)
    ISOLINE_ARM64_FIELD(AddressImmediate)
    ISOLINE_ARM64_FIELD(HintNumber)
    ISOLINE_ARM64_FIELD(BranchCondition)
    ISOLINE_ARM64_FIELD(ArithmeticShiftType)
    ISOLINE_ARM64_FIELD(BitfieldRotation)
    ISOLINE_ARM64_FIELD(BitfieldTopBit)
    ISOLINE_ARM64_FIELD(FloatImmediate)
    ISOLINE_ARM64_FIELD(Status)
    ISOLINE_ARM64_FIELD(Comparand)
#undef ISOLINE_ARM64_FIELD

    /// @p use holding @p value, which the row fixes: no operand goes there.
    [[nodiscard]] constexpr FieldUse fixed(FieldUse use, uint16_t value) noexcept
    {
        return FieldUse { .field = use.field, .binding = FieldBinding::Fixed, .value = value };
    }
} // namespace fields

/// The spelling of Encodings.def's OperandRoles column.
namespace roles
{
    /// A General register slot whose 31 is the zero register, spelled as @p view.
    [[nodiscard]] constexpr OperandSlot zero(RegisterView view) noexcept
    {
        return OperandSlot { .role = OperandRole::GeneralOrZero, .view = view };
    }

    /// A General register slot whose 31 is the stack pointer, spelled as @p view.
    [[nodiscard]] constexpr OperandSlot stack(RegisterView view) noexcept
    {
        return OperandSlot { .role = OperandRole::GeneralOrStack, .view = view };
    }

    /// A Float register slot, spelled as @p view.
    [[nodiscard]] constexpr OperandSlot floating(RegisterView view) noexcept
    {
        return OperandSlot { .role = OperandRole::Float, .view = view };
    }

    /// A memory slot of an @p accessBytes access (a pair's element), its address formed as @p form.
    [[nodiscard]] constexpr OperandSlot memory(uint8_t accessBytes, AddressForm form) noexcept
    {
        return OperandSlot { .role = OperandRole::Memory, .accessBytes = accessBytes, .addressForm = form };
    }

    inline constexpr auto ZeroW = zero(RegisterView::Word);                           ///< w0 … w30, wzr.
    inline constexpr auto ZeroX = zero(RegisterView::Doubleword);                     ///< x0 … x30, xzr.
    inline constexpr auto StackW = stack(RegisterView::Word);                         ///< w0 … w30, wsp.
    inline constexpr auto StackX = stack(RegisterView::Doubleword);                   ///< x0 … x30, sp.
    inline constexpr auto Tested = zero(RegisterView::WordByTestBit);                 ///< tbz's register.
    inline constexpr auto FloatB = floating(RegisterView::Byte);                      ///< b0 … b31.
    inline constexpr auto FloatS = floating(RegisterView::Single);                    ///< s0 … s31.
    inline constexpr auto FloatD = floating(RegisterView::Double);                    ///< d0 … d31.
    inline constexpr auto Vector8B = floating(RegisterView::EightBytes);              ///< v0.8b … v31.8b.
    inline constexpr auto Immediate = OperandSlot { .role = OperandRole::Immediate }; ///< An immediate.
    inline constexpr auto Condition = OperandSlot { .role = OperandRole::Condition }; ///< A condition.
    inline constexpr auto Label = OperandSlot { .role = OperandRole::Label };         ///< A block.
    inline constexpr auto Offset1 = memory(1, AddressForm::Offset);       ///< A byte at [base, offset].
    inline constexpr auto Offset2 = memory(2, AddressForm::Offset);       ///< A halfword at [base, offset].
    inline constexpr auto Offset4 = memory(4, AddressForm::Offset);       ///< A word at [base, offset].
    inline constexpr auto Offset8 = memory(8, AddressForm::Offset);       ///< A doubleword at [base, offset].
    inline constexpr auto PreIndex8 = memory(8, AddressForm::PreIndex);   ///< Doublewords at [base, offset]!.
    inline constexpr auto PostIndex8 = memory(8, AddressForm::PostIndex); ///< Doublewords at [base], offset.
    inline constexpr auto Base1 = memory(1, AddressForm::Base);           ///< A byte at [base].
    inline constexpr auto Base2 = memory(2, AddressForm::Base);           ///< A halfword at [base].
    inline constexpr auto Base4 = memory(4, AddressForm::Base);           ///< A word at [base].
    inline constexpr auto Base8 = memory(8, AddressForm::Base);           ///< A doubleword at [base].
} // namespace roles

/// The operand width a row's sf bit (Field::SixtyFourBit) selects: the Width column.
enum class RowWidth : uint8_t
{
    None, ///< The row has no sf bit (memory, branches, floating point, hints).
    W32,  ///< sf = 0: a W operand width.
    X64,  ///< sf = 1: an X operand width.
};

/// What a row does with the register in its destination field: the Destination column.
enum class DestinationUse : uint8_t
{
    Overwritten, ///< Writes it whole, reading nothing of it (every row but movk; also a row without one).
    Kept,        ///< Reads it too: movk replaces one halfword and keeps the rest.
};

} // namespace isoline::compiler::arm64
