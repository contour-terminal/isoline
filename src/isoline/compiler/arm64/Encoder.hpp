// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's instruction encoder, driven by one table. Each row of Encodings.def is an instruction form: its
// base word, the fields its explicit operands go into, what each operand names (OperandRole) and how it is
// spelled, its operand width, and its llvm-mc syntax. encode() interprets a row for the operands it is given,
// with no code of any one instruction: it checks each operand against its slot (a register 31 the slot cannot
// name, an immediate outside its field, a misaligned or out-of-range offset), ORs it into its field, and
// records a branch to a label as a CodeBuffer fixup (Branch26, Branch19, Branch14). What it refuses, it
// refuses by EncodeError, never by emitting something else.
//
// The operand width is a row's, never a register's: an X register written by a W row (`movn w0, …`) is the
// zero-extension the row means, which is why encodeSynthesis() takes each step's own width (P6 Task 4
// review).

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/compiler/arm64/EncodingFields.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>

namespace isoline::compiler::arm64
{

/// An instruction form of the encoding table: one enumerator per row of Encodings.def, in its order. The
/// atomics took the table past 256 rows, so its type is 16 bits.
enum class Mnemonic : uint16_t
{
#define ISOLINE_ARM64_ENCODING(                                                                 \
    mnemonic, baseWord, rowFields, rowRoles, width, destination, spelling, alias, fusion, text) \
    mnemonic,
#include <isoline/compiler/arm64/Encodings.def>
#undef ISOLINE_ARM64_ENCODING
};

/// The most explicit operands an instruction form has.
inline constexpr auto MaximumExplicitOperands = std::size_t { 5 };

namespace fields
{
    /// The Fields column as an array: what `(Destination, FirstSource)` expands to.
    template <typename... Uses>
    [[nodiscard]] constexpr std::array<FieldUse, sizeof...(Uses)> uses(Uses... used) noexcept
    {
        return { used... };
    }

// Each row's fields, named after its mnemonic.
#define ISOLINE_ARM64_ENCODING(                                                                    \
    rowMnemonic, baseWord, rowFields, rowRoles, width, destination, spelling, alias, fusion, text) \
    inline constexpr auto rowMnemonic = uses rowFields;
#include <isoline/compiler/arm64/Encodings.def>
#undef ISOLINE_ARM64_ENCODING
} // namespace fields

namespace roles
{
    /// The OperandRoles column as an array: what `(ZeroX, StackX)` expands to.
    template <typename... Slots>
    [[nodiscard]] constexpr std::array<OperandSlot, sizeof...(Slots)> slots(Slots... operands) noexcept
    {
        return { operands... };
    }

// Each row's operand slots, named after its mnemonic.
#define ISOLINE_ARM64_ENCODING(                                                                    \
    rowMnemonic, baseWord, rowFields, rowRoles, width, destination, spelling, alias, fusion, text) \
    inline constexpr auto rowMnemonic = slots rowRoles;
#include <isoline/compiler/arm64/Encodings.def>
#undef ISOLINE_ARM64_ENCODING
} // namespace roles

/// One instruction form: a row of Encodings.def.
struct EncodingRow
{
    Mnemonic mnemonic;                  ///< The form; equal to the row's index.
    std::string_view name;              ///< The mnemonic's name.
    uint32_t baseWord;                  ///< The instruction word with every field zero.
    std::span<FieldUse const> fields;   ///< The fields it uses: its operands', in order, and fixed ones.
    std::span<OperandSlot const> slots; ///< Its explicit operands.
    RowWidth width;                     ///< The operand width its sf bit selects.
    DestinationUse destination;         ///< Whether it reads its destination register too.
    OracleSpelling spelling;            ///< How llvm-mc is asked to disassemble it.
    PrintedAlias alias;                 ///< The alias llvm-mc prints it as, by its meaning; or None.
    Fusion fusion;                      ///< Whether it fuses a multiply and an add (relaxed SIMD alone).
    std::string_view llvmTemplate;      ///< Its llvm-mc syntax, {n} naming the n-th explicit operand.
};

/// Every instruction form, in Mnemonic order.
inline constexpr auto EncodingTable = std::to_array<EncodingRow>({
#define ISOLINE_ARM64_ENCODING(rowMnemonic,                      \
                               rowBaseWord,                      \
                               rowFields,                        \
                               rowRoles,                         \
                               rowWidth,                         \
                               rowDestination,                   \
                               rowSpelling,                      \
                               rowAlias,                         \
                               rowFusion,                        \
                               rowText)                          \
    EncodingRow { .mnemonic = Mnemonic::rowMnemonic,             \
                  .name = #rowMnemonic,                          \
                  .baseWord = (rowBaseWord),                     \
                  .fields = fields::rowMnemonic,                 \
                  .slots = roles::rowMnemonic,                   \
                  .width = RowWidth::rowWidth,                   \
                  .destination = DestinationUse::rowDestination, \
                  .spelling = OracleSpelling::rowSpelling,       \
                  .alias = PrintedAlias::rowAlias,               \
                  .fusion = Fusion::rowFusion,                   \
                  .llvmTemplate = (rowText) },
#include <isoline/compiler/arm64/Encodings.def>
#undef ISOLINE_ARM64_ENCODING
});

/// How many rows the encoding table has: one per Mnemonic.
inline constexpr auto MnemonicCount = EncodingTable.size();

/// The last Mnemonic enumerator, as EncodingTable counts them. C++23 cannot tell it from the enum's last
/// enumerator, as both come from Encodings.def; a reflection check compares the two.
inline constexpr auto LastMnemonic = static_cast<Mnemonic>(MnemonicCount - 1);

/// The row of @p mnemonic.
[[nodiscard]] constexpr EncodingRow const& encodingRow(Mnemonic mnemonic) noexcept
{
    return EncodingTable[std::to_underlying(mnemonic)];
}

/// The field explicit operand @p operand of @p row goes into (Require: below its slot count).
[[nodiscard]] constexpr Field operandField(EncodingRow const& row, std::size_t operand) noexcept
{
    auto index = std::size_t { 0 };
    for (auto const& use: row.fields)
        if (use.binding == FieldBinding::Operand && index++ == operand)
            return use.field;
    return Field::Destination; // past the row's operands: no field of its (isWellFormed() counts them)
}

/// The operand width @p row's sf bit selects; nullopt for a row without one.
[[nodiscard]] constexpr std::optional<OperandWidth> operandWidthOf(EncodingRow const& row) noexcept
{
    switch (row.width)
    {
        case RowWidth::W32: return OperandWidth::W32;
        case RowWidth::X64: return OperandWidth::X64;
        case RowWidth::None: return std::nullopt;
    }
    return std::nullopt; // uncovered(width-without-case)
}

/// Whether a register field may hold a slot of @p role, and an operand field of any other kind one of it.
[[nodiscard]] constexpr bool fits(Field field, OperandSlot const& slot) noexcept
{
    auto const range = fieldRow(field).range;
    auto const shape = viewRow(slot.view).shape;
    switch (slot.role)
    {
        case OperandRole::GeneralOrZero:
        case OperandRole::GeneralOrStack: return range == FieldRange::Register && shape == ViewShape::General;
        case OperandRole::Float:
            return range == FieldRange::Register
                   && (shape == ViewShape::Scalar || shape == ViewShape::Arrangement
                       || shape == ViewShape::Bare);
        case OperandRole::Immediate:
            return range != FieldRange::Register && range != FieldRange::Displacement
                   && range != FieldRange::Condition;
        case OperandRole::Condition: return range == FieldRange::Condition;
        case OperandRole::Label: return labelFieldRow(field).has_value();
        case OperandRole::Memory:
            if (slot.addressForm == AddressForm::Base)
                return field == Field::FirstSource;
            return (field == Field::Immediate12 && slot.addressForm == AddressForm::Offset)
                   || field == Field::Immediate9 || field == Field::Immediate7
                   || (field == Field::SecondSource && slot.addressForm == AddressForm::Offset);
    }
    return false; // uncovered(role-without-case)
}

/// The fields a memory slot in @p field writes besides it: its base (the field itself for a base alone), and
/// a register offset's extension.
[[nodiscard]] constexpr uint32_t memoryFieldsBeside(Field field) noexcept
{
    auto mask = maskOf(fieldRow(Field::FirstSource));
    if (field == Field::SecondSource)
        mask |= maskOf(fieldRow(Field::ExtendType)) | maskOf(fieldRow(Field::IndexScaled));
    return mask;
}

/// Whether @p row's template is well-formed: `{n}` naming each explicit operand exactly once, and `{{` and
/// `}}` a literal brace (a register list's, `ld1r { v0.16b }, [x0]`); nothing else in braces.
[[nodiscard]] constexpr bool isWellFormedTemplate(EncodingRow const& row) noexcept
{
    auto named = std::array<uint8_t, MaximumExplicitOperands> {};
    auto const& text = row.llvmTemplate;
    auto position = std::size_t { 0 };
    while (position < text.size())
    {
        auto const character = text[position];
        if ((character == '{' || character == '}') && position + 1 < text.size()
            && text[position + 1] == character)
        {
            position += 2; // an escaped brace
            continue;
        }
        if (character == '}')
            return false;
        if (character == '{')
        {
            if (position + 2 >= text.size() || text[position + 2] != '}')
                return false;
            auto const index = static_cast<std::size_t>(text[position + 1] - '0');
            if (index >= row.slots.size())
                return false;
            ++named[index];
            position += 3;
            continue;
        }
        ++position;
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, row.slots.size()))
        if (named[index] != 1)
            return false;
    return !text.empty();
}

/// Whether @p row loads into its transfer registers (ldr, ldur, ldp, ld1r, ldar, ldaxr, the LSE ld… forms and
/// swp) rather than storing them or testing one (str, st1, stlr, stlxr, cbz, tbz, casal's new value): by its
/// llvm-mc spelling, which the encoding oracle checks the row's word against.
[[nodiscard]] constexpr bool isLoad(EncodingRow const& row) noexcept
{
    // A load of the pool by a label (ldr q of a page offset, P5b Decision D11) reads no guest memory and
    // takes no memory operand: it is no load here, its register a Destination's.
    return (row.llvmTemplate.starts_with("ld") || row.llvmTemplate.starts_with("swp"))
           && std::ranges::any_of(row.slots,
                                  [](OperandSlot const& slot) { return slot.role == OperandRole::Memory; });
}

/// Whether @p row reads its destination register too and has one: a destination operand, or a load's
/// transfer register (`ld1 { v0.s }[1]` keeps the other lanes).
[[nodiscard]] constexpr bool hasKeptDestination(EncodingRow const& row) noexcept
{
    auto const loads = isLoad(row);
    return std::ranges::any_of(row.fields, [loads](FieldUse const& use) {
        return use.binding == FieldBinding::Operand
               && (use.field == Field::Destination || (loads && use.field == Field::Transfer));
    });
}

/// The mnemonics of the instructions that fuse a float multiply and an add into one rounding: scalar (fmadd,
/// fmsub, fnmadd, fnmsub) and by lanes (fmla, fmls, and the widening fmlal and fmlsl they begin).
inline constexpr auto FusedMultiplyAddMnemonics =
    std::to_array<std::string_view>({ "fmadd", "fmsub", "fnmadd", "fnmsub", "fmla", "fmls" });

/// Whether @p row is spelled as a fused multiply-add (FusedMultiplyAddMnemonics), by its llvm-mc spelling,
/// which the encoding oracle checks the row's word against.
[[nodiscard]] constexpr bool spellsFusedMultiplyAdd(EncodingRow const& row) noexcept
{
    return std::ranges::any_of(FusedMultiplyAddMnemonics,
                               [&](std::string_view fused) { return row.llvmTemplate.starts_with(fused); });
}

/// Whether @p row's columns agree with each other: one slot per operand field, each fitting its field; no
/// two fields (a memory slot's base and extension among them) sharing a bit, and none with a bit of the base
/// word set; bit 31 of the base word set exactly for an X64 row, and a W32 row naming no X register; Q (bit
/// 30) fixed by every row that names lanes, 1 exactly when they are all whole registers; a Kept destination
/// only on a row with a destination operand; Fusion RelaxedOnly exactly on a row spelled as a fused
/// multiply-add; and a well-formed template (isWellFormedTemplate()).
[[nodiscard]] constexpr bool isWellFormed(EncodingRow const& row) noexcept
{
    auto const operands = static_cast<std::size_t>(std::ranges::count_if(
        row.fields, [](FieldUse const& use) { return use.binding == FieldBinding::Operand; }));
    if (operands != row.slots.size() || operands > MaximumExplicitOperands)
        return false;
    auto used = uint32_t { 0 };
    auto operand = std::size_t { 0 };
    for (auto const& use: row.fields)
    {
        auto mask = maskOf(fieldRow(use.field));
        if (use.binding == FieldBinding::Operand)
        {
            auto const& slot = row.slots[operand++];
            if (!fits(use.field, slot))
                return false;
            if (slot.role == OperandRole::Memory)
                mask |= memoryFieldsBeside(use.field);
            if (row.width == RowWidth::W32 && slot.view == RegisterView::Doubleword)
                return false;
        }
        else if (use.value >> valueBitsOf(fieldRow(use.field)) != 0)
            return false; // a fixed value wider than its field
        if ((used & mask) != 0 || (row.baseWord & mask) != 0)
            return false;
        used |= mask;
    }
    auto const sixtyFourBit = (row.baseWord & maskOf(fieldRow(Field::SixtyFourBit))) != 0;
    if (row.width != RowWidth::None && sixtyFourBit != (row.width == RowWidth::X64))
        return false;
    // A row naming lanes fixes Q, never leaving it to its base word by omission: 1 exactly when every
    // arrangement it names is a whole register's (xtn's 8b destination is the low half; xtn2's 16b the
    // whole).
    auto const isArrangement = [](OperandSlot const& slot) {
        return viewRow(slot.view).shape == ViewShape::Arrangement;
    };
    if (std::ranges::any_of(row.slots, isArrangement))
    {
        auto const wholeRegisters = std::ranges::all_of(row.slots, [&](OperandSlot const& slot) {
            return !isArrangement(slot) || viewRow(slot.view).bits == 128;
        });
        auto const quadword = std::ranges::find_if(row.fields, [](FieldUse const& use) {
            return use.field == Field::Quadword && use.binding == FieldBinding::Fixed;
        });
        if (quadword == row.fields.end() || quadword->value != (wholeRegisters ? 1 : 0))
            return false;
    }
    if (row.destination == DestinationUse::Kept && !hasKeptDestination(row))
        return false;
    if ((row.fusion == Fusion::RelaxedOnly) != spellsFusedMultiplyAdd(row))
        return false;
    return isWellFormedTemplate(row);
}

/// How many rows one constant evaluation of a check over the whole table covers. Such a check is split into
/// one evaluation per chunk of rows, each within the compilers' constexpr step limits (Clang's 2^20 steps,
/// MSVC's), which the whole table exceeds: every row's pairs (rowsDecodeUnambiguously()), and every row's
/// well-formedness (rowsAreWellFormed()), kept within MSVC's tighter limit before the table outgrows it.
inline constexpr auto ChunkRows = std::size_t { 32 };

/// How many chunks of ChunkRows rows the table is checked in.
inline constexpr auto TableChunks = (MnemonicCount + ChunkRows - 1) / ChunkRows;

/// Whether @p Check holds for the rows of chunk @p Chunk: one constant evaluation.
template <auto Check, std::size_t Chunk>
inline constexpr bool ChunkHolds = Check(Chunk * ChunkRows, std::min((Chunk + 1) * ChunkRows, MnemonicCount));

/// Whether @p Check holds for every chunk of the table, each chunk its own constant evaluation.
template <auto Check>
[[nodiscard]] consteval bool everyChunkHolds() noexcept
{
    return []<std::size_t... Chunks>(std::index_sequence<Chunks...>) {
        return (ChunkHolds<Check, Chunks> && ...);
    }(std::make_index_sequence<TableChunks> {});
}

/// Whether the rows from @p first up to @p last (exclusive) are well-formed, each at the index of its
/// enumerator.
[[nodiscard]] constexpr bool rowsAreWellFormed(std::size_t first, std::size_t last) noexcept
{
    return std::ranges::all_of(std::views::iota(first, last), [](std::size_t index) {
        return std::to_underlying(EncodingTable[index].mnemonic) == index
               && isWellFormed(EncodingTable[index]);
    });
}

static_assert(everyChunkHolds<rowsAreWellFormed>(),
              "EncodingTable must hold one well-formed row per Mnemonic, at the index of its enumerator");

/// The bits of the instruction word a row fixes, and their values: a word is the row's when it has those
/// values in those bits. What its explicit operands go into (a memory slot's base and extension with its
/// offset) is free; its base word and its fixed fields are not.
struct RowPattern
{
    uint32_t mask = 0;  ///< The fixed bits.
    uint32_t value = 0; ///< Their values.
};

/// The pattern of @p row.
[[nodiscard]] constexpr RowPattern patternOf(EncodingRow const& row) noexcept
{
    auto free = uint32_t { 0 };
    auto value = row.baseWord;
    auto operand = std::size_t { 0 };
    for (auto const& use: row.fields)
    {
        if (use.binding == FieldBinding::Fixed)
        {
            value |= placeInto(fieldRow(use.field), use.value);
            continue;
        }
        free |= maskOf(fieldRow(use.field));
        if (row.slots[operand].role == OperandRole::Memory)
            free |= memoryFieldsBeside(use.field);
        ++operand;
    }
    return RowPattern { .mask = ~free, .value = value };
}

/// Whether a word matching both @p first and @p second has one row to decode to: no word matches both, or
/// one's fixed bits strictly include the other's, so that the more specific row wins (AddX within
/// AddShiftedX: the unshifted form fixes the shift to lsl #0).
[[nodiscard]] constexpr bool isUnambiguous(RowPattern first, RowPattern second) noexcept
{
    auto const common = first.mask & second.mask;
    if (((first.value ^ second.value) & common) != 0)
        return true; // disjoint
    return first.mask != second.mask && (common == first.mask || common == second.mask);
}

/// Every row's pattern, in Mnemonic order: what a disassembler matches a word against.
inline constexpr auto RowPatterns = [] {
    auto patterns = std::array<RowPattern, MnemonicCount> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, MnemonicCount))
        patterns[index] = patternOf(EncodingTable[index]);
    return patterns;
}();

/// The row @p word decodes to: the most specific row whose pattern it matches (RowPatterns).
/// @param word An encoded instruction.
/// @return Its row; none for a word of no row (data, say a jump table's entry).
[[nodiscard]] constexpr std::optional<Mnemonic> mnemonicOfWord(uint32_t word) noexcept
{
    auto found = std::optional<Mnemonic> {};
    auto fixedBits = 0;
    for (auto const index: std::views::iota(std::size_t { 0 }, MnemonicCount))
    {
        auto const& pattern = RowPatterns[index];
        if ((word & pattern.mask) != pattern.value || std::popcount(pattern.mask) <= fixedBits)
            continue;
        found = static_cast<Mnemonic>(index);
        fixedBits = std::popcount(pattern.mask);
    }
    return found;
}

/// Whether every pattern from @p begin to @p end is unambiguous against every one after it (isUnambiguous()).
/// @param patterns The rows' patterns: RowPatterns, or a test's.
/// @param begin The first pattern checked.
/// @param end One past the last pattern checked.
/// @return Whether none of them is ambiguous against a later one.
[[nodiscard]] constexpr bool areRowsUnambiguous(std::span<RowPattern const> patterns,
                                                std::size_t begin,
                                                std::size_t end) noexcept
{
    for (auto const first: std::views::iota(begin, end))
    {
        auto const pattern = patterns[first];
        for (auto const& other: patterns.subspan(first + 1))
            if (!isUnambiguous(pattern, other))
                return false;
    }
    return true;
}

/// Whether each row from @p first up to @p last (exclusive) and every later row match disjoint words, or one
/// of them strictly more specific ones (areRowsUnambiguous() of RowPatterns).
[[nodiscard]] constexpr bool rowsDecodeUnambiguously(std::size_t first, std::size_t last) noexcept
{
    return areRowsUnambiguous(RowPatterns, first, last);
}

static_assert(
    everyChunkHolds<rowsDecodeUnambiguously>(),
    "Any two rows of EncodingTable must match disjoint words, or one strictly more specific ones than "
    "the other");

/// arm64's condition codes, by their encoding: what a Condition operand's Immediate holds.
enum class ConditionCode : uint8_t
{
    Equal,          ///< eq: Z.
    NotEqual,       ///< ne: !Z.
    CarrySet,       ///< hs (cs): C (unsigned >=).
    CarryClear,     ///< lo (cc): !C (unsigned <).
    Minus,          ///< mi: N (float < under fcmp).
    Plus,           ///< pl: !N.
    Overflow,       ///< vs: V (unordered under fcmp).
    NoOverflow,     ///< vc: !V.
    Higher,         ///< hi: C and !Z (unsigned >).
    LowerOrSame,    ///< ls: !C or Z (unsigned <=; float <= under fcmp).
    GreaterOrEqual, ///< ge: N == V (signed >=).
    Less,           ///< lt: N != V (signed <).
    Greater,        ///< gt: !Z and N == V (signed >).
    LessOrEqual,    ///< le: Z or N != V (signed <=).
    Always,         ///< al.
    Never,          ///< nv: which A64 executes as al.
};

/// How many condition codes there are.
inline constexpr auto ConditionCodeCount = std::size_t { 16 };

/// The condition that holds exactly when @p condition does not: eq ↔ ne, hs ↔ lo, …, gt ↔ le (the encoding's
/// low bit flipped).
/// @return It; nullopt for al and nv, which both always hold and so have no inverse.
[[nodiscard]] constexpr std::optional<ConditionCode> inverse(ConditionCode condition) noexcept
{
    if (condition >= ConditionCode::Always)
        return std::nullopt;
    return static_cast<ConditionCode>(std::to_underlying(condition) ^ 1U);
}

/// Why encode() refused an instruction.
enum class EncodeError : uint8_t
{
    RegisterNotEncodable, ///< A register the slot cannot name: sp where the zero register is meant, or the
                          ///< other way round; a virtual register; one past its file.
    ImmediateOutOfRange,  ///< An immediate, offset or label displacement that does not fit its field.
    MisalignedOffset,     ///< A scaled offset that is no multiple of its access size.
    UnknownCondition,     ///< A condition code past 15.
    OperandMismatch,      ///< An operand's count or kind is not its row's (a register of the other file, an
                          ///< index or extension on an offset address).
    UnknownLabel,         ///< A label operand names no block of the given labels.
};

/// The name of @p error, for diagnostics.
[[nodiscard]] std::string_view describe(EncodeError error) noexcept;

/// The field value of immediate (or condition) @p value in @p field of @p row, by the field's FieldRange:
/// the encoder's one range rule, which the samples (EncodingSamples.hpp) select their immediates by too.
/// @return The value to place (a logical immediate's N:immr:imms); or ImmediateOutOfRange, UnknownCondition,
///         or OperandMismatch for a field no immediate goes into.
[[nodiscard]] std::expected<uint64_t, EncodeError> immediateFieldValue(EncodingRow const& row,
                                                                       Field field,
                                                                       int64_t value) noexcept;

/// Where encode() finds the labels a label operand names. No constants: arm64 synthesizes them (no literal
/// pool), and a jump table lies directly after its dispatch, at a displacement adr takes as an Immediate.
struct EncodeLabels
{
    std::span<machine::CodeLabel const> blocks {}; ///< Per BlockId: its label (b, bl, b.cond, cbz, tbz).
};

/// Encodes one instruction of form @p mnemonic into @p buffer: four bytes, little-endian.
///
/// Registers are physical: General 0 … 30 by number, GeneralRegister::StackPointer and
/// GeneralRegister::Zero for the two meanings of 31, Float 0 … 31. A memory operand is a MemoryOperand: its
/// base, and a register offset's index (extension None for an X index with lsl, ZeroExtend32 or SignExtend32
/// for a W index with uxtw or sxtw; scale 1 or the access size), or a displacement (the byte offset, which a
/// scaled field divides by the access size). A Label operand is a LabelOperand, a fixup to its block's label;
/// a condition and every immediate is an Immediate (a logical immediate as its bit pattern, a halfword index
/// as the index, an fmov immediate as its 8-bit encoding). Nothing is emitted when the instruction is
/// refused.
/// @param mnemonic The form.
/// @param operands Its explicit operands, in its row's order.
/// @param labels The labels label operands name.
/// @param buffer Where the word and its fixup go.
/// @return Nothing; or why the instruction cannot be encoded.
[[nodiscard]] std::expected<void, EncodeError> encode(Mnemonic mnemonic,
                                                      std::span<machine::MachineOperand const> operands,
                                                      EncodeLabels const& labels,
                                                      machine::CodeBuffer& buffer);

/// The instruction word of @p code at byte @p offset: little-endian, as arm64 code is wherever it is
/// written (CodeBuffer::emitLittleEndian()), so that a big-endian host reads what it cross-compiled.
/// @param code The code.
/// @param offset The word's offset (Require: 4-aligned, the word within @p code).
/// @return The word.
[[nodiscard]] constexpr uint32_t codeWordAt(std::span<std::byte const> code, std::size_t offset)
{
    Require(offset % 4 == 0 && offset + 4 <= code.size());
    auto word = uint32_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 4 }))
        word |= uint32_t { std::to_integer<uint8_t>(code[offset + index]) } << (8 * index);
    return word;
}

/// The row a synthesis step of @p operation and @p width is: one per operation and width.
struct SynthesisMnemonicRow
{
    SynthesisOperation operation; ///< The step's instruction; equal to the row's index.
    Mnemonic word;                ///< Its W32 row.
    Mnemonic doubleword;          ///< Its X64 row.
};

/// Every SynthesisOperation's rows, in enumerator order.
inline constexpr auto SynthesisMnemonicTable = std::to_array<SynthesisMnemonicRow>({
    { .operation = SynthesisOperation::Movz, .word = Mnemonic::MovzW, .doubleword = Mnemonic::MovzX },
    { .operation = SynthesisOperation::Movn, .word = Mnemonic::MovnW, .doubleword = Mnemonic::MovnX },
    { .operation = SynthesisOperation::Movk, .word = Mnemonic::MovkW, .doubleword = Mnemonic::MovkX },
    { .operation = SynthesisOperation::OrrImmediate,
      .word = Mnemonic::OrrImmediateW,
      .doubleword = Mnemonic::OrrImmediateX },
});

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, SynthesisMnemonicTable.size()))
        {
            auto const& row = SynthesisMnemonicTable[index];
            if (std::to_underlying(row.operation) != index || encodingRow(row.word).width != RowWidth::W32
                || encodingRow(row.doubleword).width != RowWidth::X64)
                return false;
        }
        return SynthesisMnemonicTable.size() == std::to_underlying(SynthesisOperation::OrrImmediate) + 1;
    }(),
    "SynthesisMnemonicTable must hold one row per SynthesisOperation, a W32 and an X64 row each");

/// The row of a synthesis step: its operation's, of the step's own width (never the destination's).
[[nodiscard]] constexpr Mnemonic mnemonicOf(SynthesisStep const& step) noexcept
{
    auto const& row = SynthesisMnemonicTable[std::to_underlying(step.operation)];
    return step.width == OperandWidth::W32 ? row.word : row.doubleword;
}

/// How many explicit operands a synthesis step's row has: the destination, then a halfword and its index,
/// or the zero register and a bit mask.
inline constexpr auto SynthesisOperandCount = std::size_t { 3 };

/// The explicit operands of @p step's row (mnemonicOf()) writing @p destination.
/// @param step The step.
/// @param destination The register (Require: neither the stack pointer nor the zero register).
[[nodiscard]] std::array<machine::MachineOperand, SynthesisOperandCount> synthesisOperands(
    SynthesisStep const& step, GeneralRegister destination) noexcept;

/// Encodes the steps of a synthesized constant (synthesizeConstant()) into @p destination, each by its own
/// row: a W32 step writes the W register, which zero-extends into the X register's upper word.
/// @param steps The steps, in order.
/// @param destination The register (Require: neither the stack pointer nor the zero register).
/// @param buffer Where the words go.
/// @return Nothing; or why a step cannot be encoded.
[[nodiscard]] std::expected<void, EncodeError> encodeSynthesis(std::span<SynthesisStep const> steps,
                                                               GeneralRegister destination,
                                                               machine::CodeBuffer& buffer);

} // namespace isoline::compiler::arm64
