// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's instruction encoder, driven by one table. Each row of Encodings.def is an instruction form: its
// prefix, REX.W, opcode, ModRM use and immediate width, the kinds and roles of its operands, and its Intel
// syntax. encode() interprets a row for the operands it is given, with no code of any one instruction: REX
// W/R/X/B (and a REX of its own for spl, bpl, sil and dil), or a VEX prefix in its two-byte form wherever its
// fields allow and its three-byte form otherwise, with vvvv's register (P5b D10); ModRM and SIB with their
// special cases (rsp and r12 bases take a SIB, rbp and r13 bases a displacement), disp8 or disp32,
// rip-relative operands and rel32 targets as CodeBuffer fixups, and the immediate, or a fourth register in
// its high nibble. What it refuses, it refuses by EncodeError, never by emitting something else.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>

namespace isoline::compiler::x86_64
{

/// An instruction form of the encoding table: one enumerator per row of Encodings.def, in its order.
enum class Mnemonic : uint16_t
{
#define ISOLINE_ENCODING(mnemonic, form, prefix, rexW, opcode, modRm, immediate, roles, text, ...) mnemonic,
#include <isoline/compiler/x86_64/Encodings.def>
#undef ISOLINE_ENCODING
};

/// Where an explicit operand goes in the encoding.
enum class Field : uint8_t
{
    ModRmReg,          ///< ModRM.reg (REX.R): a register.
    ModRmRm,           ///< ModRM.rm (REX.B, with SIB and REX.X for memory): a register or a memory operand.
    OpcodeRegister,    ///< The opcode's low three bits (REX.B): a register.
    Immediate,         ///< The immediate field.
    Relative,          ///< A rel32 to a label.
    Condition,         ///< A condition code, added to the opcode's last byte.
    VexRegister,       ///< VEX.vvvv, inverted: a general register (BMI1's andn's inverted operand) or an XMM
                       ///< register (a three-operand vector instruction's first source).
    ImmediateRegister, ///< The immediate's high four bits (Intel's /is4): an XMM register (VEX's blends).
};

/// Where a form places its explicit operands: the Form column of Encodings.def.
enum class Form : uint8_t
{
    ZeroOperands,              ///< No explicit operand.
    RegisterModRm,             ///< ModRM.reg, ModRM.rm (Intel's RM).
    ModRmRegister,             ///< ModRM.rm, ModRM.reg (Intel's MR).
    ModRmOnly,                 ///< ModRM.rm, an opcode extension in ModRM.reg (Intel's M).
    ModRmImmediate,            ///< ModRM.rm, the immediate (Intel's MI).
    RegisterModRmImmediate,    ///< ModRM.reg, ModRM.rm, the immediate (Intel's RMI).
    OpcodeRegister,            ///< The opcode's low bits (Intel's O).
    OpcodeRegisterImmediate,   ///< The opcode's low bits, the immediate (Intel's OI).
    Relative,                  ///< A rel32 (Intel's D).
    ConditionRelative,         ///< A condition code, a rel32 (jcc).
    ConditionRegisterModRm,    ///< A condition code, ModRM.reg, ModRM.rm (cmovcc).
    ConditionModRm,            ///< A condition code, ModRM.rm (setcc).
    RegisterVexModRm,          ///< ModRM.reg, VEX.vvvv, ModRM.rm (Intel's RVM: andn, vaddps).
    ModRmRegisterImmediate,    ///< ModRM.rm, ModRM.reg, the immediate (Intel's MRI: pextrb).
    VexModRmImmediate,         ///< VEX.vvvv, ModRM.rm, the immediate (Intel's VMI: a VEX shift by a count).
    RegisterVexModRmImmediate, ///< ModRM.reg, VEX.vvvv, ModRM.rm, the immediate (Intel's RVMI: vshufps).
    RegisterVexModRmRegister,  ///< ModRM.reg, VEX.vvvv, ModRM.rm, a register in the immediate (Intel's RVMR:
                               ///< vblendvps).
    ImmediateOnly,             ///< The immediate alone (Intel's I: ret imm16).
};

/// The last Form enumerator.
inline constexpr auto LastForm = Form::ImmediateOnly;

/// The most explicit operands an instruction form has.
inline constexpr auto MaximumExplicitOperands = std::size_t { 4 };

/// One Form's fields, by explicit operand.
struct FormRow
{
    Form form;                                            ///< The form; equal to the row's index.
    std::array<Field, MaximumExplicitOperands> fields {}; ///< Its operands' fields; the first count used.
    uint8_t count = 0;                                    ///< How many explicit operands it has.
};

/// Every Form's fields, in enumerator order.
inline constexpr auto FormTable = std::to_array<FormRow>({
    { .form = Form::ZeroOperands, .fields = {}, .count = 0 },
    { .form = Form::RegisterModRm, .fields = { Field::ModRmReg, Field::ModRmRm }, .count = 2 },
    { .form = Form::ModRmRegister, .fields = { Field::ModRmRm, Field::ModRmReg }, .count = 2 },
    { .form = Form::ModRmOnly, .fields = { Field::ModRmRm }, .count = 1 },
    { .form = Form::ModRmImmediate, .fields = { Field::ModRmRm, Field::Immediate }, .count = 2 },
    { .form = Form::RegisterModRmImmediate,
      .fields = { Field::ModRmReg, Field::ModRmRm, Field::Immediate },
      .count = 3 },
    { .form = Form::OpcodeRegister, .fields = { Field::OpcodeRegister }, .count = 1 },
    { .form = Form::OpcodeRegisterImmediate,
      .fields = { Field::OpcodeRegister, Field::Immediate },
      .count = 2 },
    { .form = Form::Relative, .fields = { Field::Relative }, .count = 1 },
    { .form = Form::ConditionRelative, .fields = { Field::Condition, Field::Relative }, .count = 2 },
    { .form = Form::ConditionRegisterModRm,
      .fields = { Field::Condition, Field::ModRmReg, Field::ModRmRm },
      .count = 3 },
    { .form = Form::ConditionModRm, .fields = { Field::Condition, Field::ModRmRm }, .count = 2 },
    { .form = Form::RegisterVexModRm,
      .fields = { Field::ModRmReg, Field::VexRegister, Field::ModRmRm },
      .count = 3 },
    { .form = Form::ModRmRegisterImmediate,
      .fields = { Field::ModRmRm, Field::ModRmReg, Field::Immediate },
      .count = 3 },
    { .form = Form::VexModRmImmediate,
      .fields = { Field::VexRegister, Field::ModRmRm, Field::Immediate },
      .count = 3 },
    { .form = Form::RegisterVexModRmImmediate,
      .fields = { Field::ModRmReg, Field::VexRegister, Field::ModRmRm, Field::Immediate },
      .count = 4 },
    { .form = Form::RegisterVexModRmRegister,
      .fields = { Field::ModRmReg, Field::VexRegister, Field::ModRmRm, Field::ImmediateRegister },
      .count = 4 },
    { .form = Form::ImmediateOnly, .fields = { Field::Immediate }, .count = 1 },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: FormTable)
        {
            if (static_cast<std::size_t>(row.form) != index || row.count > MaximumExplicitOperands)
                return false;
            ++index;
        }
        return index == static_cast<std::size_t>(LastForm) + 1;
    }(),
    "FormTable must hold one row per Form, at the index of its enumerator");

/// The row of @p form.
[[nodiscard]] constexpr FormRow const& formRow(Form form) noexcept
{
    return FormTable[static_cast<std::size_t>(form)];
}

/// The prefix a row emits before its opcode: the Prefix column. A legacy one goes before REX; a VEX one
/// stands in for REX and the opcode's escape bytes, and is named after its implied prefix and its opcode map.
/// A VEX row's other VEX fields are columns too: W its RexW, vvvv its VexRegister field (P5b D10).
enum class Prefix : uint8_t
{
    None,      ///< None.
    Hex66,     ///< 0x66: the operand-size override, or SSE's mandatory 66.
    HexF2,     ///< 0xF2: SSE's scalar-double prefix.
    HexF3,     ///< 0xF3: SSE's scalar-single prefix, and lzcnt's, tzcnt's and popcnt's.
    Hex3E,     ///< 0x3E: the DS override, which CET reads as notrack before an indirect jmp or call.
    HexF0,     ///< 0xF0: lock, an atomic read-modify-write of its memory operand.
    Hex66F0,   ///< 0x66 0xF0: the operand-size override and lock, a 16-bit atomic read-modify-write.
    VexF20F3A, ///< VEX of the implied F2 and the 0F 3A opcode map (BMI2's rorx).
    Vex0F38,   ///< VEX of no implied prefix and the 0F 38 opcode map (BMI1's andn).
    VexF20F38, ///< VEX of the implied F2 and the 0F 38 opcode map (BMI2's mulx).
    Vex0F,     ///< VEX of no implied prefix and the 0F map (vaddps, vmovups).
    Vex660F,   ///< VEX of the implied 66 and the 0F map (vpaddd, vaddpd).
    VexF30F,   ///< VEX of the implied F3 and the 0F map (vaddss, vmovdqu).
    VexF20F,   ///< VEX of the implied F2 and the 0F map (vaddsd, vpshuflw).
    Vex660F38, ///< VEX of the implied 66 and the 0F 38 map (vpshufb, vpminsd, FMA).
    Vex660F3A, ///< VEX of the implied 66 and the 0F 3A map (vpalignr, vpinsrd, vblendvps).
    /// EVEX of no implied prefix and the 0F map: a row with no VEX form (vcvttps2udq; P5b D24). A VEX row's
    /// EVEX form takes its VEX prefix's pp and map, and its EVEX column the rest.
    Evex0F,
    Evex660F,   ///< EVEX of the implied 66 and the 0F map (vpsraq, vprold).
    EvexF30F,   ///< EVEX of the implied F3 and the 0F map (vcvtudq2pd, vmovdqu64).
    EvexF20F,   ///< EVEX of the implied F2 and the 0F map (vcvtudq2ps).
    Evex660F38, ///< EVEX of the implied 66 and the 0F 38 map (vpermi2b, vpopcntb, vpdpbusd).
    EvexF30F38, ///< EVEX of the implied F3 and the 0F 38 map (vpmovw2m, vptestnmb).
    Evex660F3A, ///< EVEX of the implied 66 and the 0F 3A map (vpternlogd, vrangeps, vfixupimmps).
};

/// The last Prefix enumerator.
inline constexpr auto LastPrefix = Prefix::Evex660F3A;

/// What a Prefix is made of.
enum class PrefixKind : uint8_t
{
    None,   ///< Nothing.
    Legacy, ///< One or two legacy bytes before REX.
    Vex,    ///< A VEX in place of REX and the escape bytes: two bytes (C5) where its map is 0F, W is 0 and no
            ///< X or B is set, three (C4) otherwise; vvvv a VexRegister field's register or unused (1111).
    Evex,   ///< An EVEX in place of REX and the escape bytes: 62 and three payload bytes (P5b D24).
};

/// The most bytes a Legacy prefix has: 66 F0, a 16-bit lock's.
inline constexpr auto MaximumLegacyBytes = std::size_t { 2 };

/// One Prefix: its bytes, or its VEX fields.
struct PrefixRow
{
    Prefix prefix;                                     ///< The prefix; equal to the row's index.
    PrefixKind kind;                                   ///< What it is made of.
    std::array<uint8_t, MaximumLegacyBytes> legacy {}; ///< A Legacy one's bytes, the first legacyBytes.
    uint8_t legacyBytes = 0;                           ///< How many bytes a Legacy one has.
    uint8_t vexPp = 0;     ///< A Vex or Evex one's implied legacy prefix (pp: 0 none, 1 66, 2 F3, 3 F2).
    uint8_t vexMap = 0;    ///< A Vex or Evex one's opcode map (m-mmmm: 1 0F, 2 0F 38, 3 0F 3A).
    uint8_t vexLength = 0; ///< A Vex one's L: 0, 128 bits (and a scalar's, which ignores it); 256-bit forms
                           ///< are no row's (D23). An Evex one's L'L is always 00 (D23), so no column.
};

/// Every Prefix, in enumerator order.
inline constexpr auto PrefixTable = std::to_array<PrefixRow>({
    { .prefix = Prefix::None, .kind = PrefixKind::None },
    { .prefix = Prefix::Hex66, .kind = PrefixKind::Legacy, .legacy = { 0x66 }, .legacyBytes = 1 },
    { .prefix = Prefix::HexF2, .kind = PrefixKind::Legacy, .legacy = { 0xf2 }, .legacyBytes = 1 },
    { .prefix = Prefix::HexF3, .kind = PrefixKind::Legacy, .legacy = { 0xf3 }, .legacyBytes = 1 },
    { .prefix = Prefix::Hex3E, .kind = PrefixKind::Legacy, .legacy = { 0x3e }, .legacyBytes = 1 },
    { .prefix = Prefix::HexF0, .kind = PrefixKind::Legacy, .legacy = { 0xf0 }, .legacyBytes = 1 },
    { .prefix = Prefix::Hex66F0, .kind = PrefixKind::Legacy, .legacy = { 0x66, 0xf0 }, .legacyBytes = 2 },
    { .prefix = Prefix::VexF20F3A, .kind = PrefixKind::Vex, .vexPp = 3, .vexMap = 3, .vexLength = 0 },
    { .prefix = Prefix::Vex0F38, .kind = PrefixKind::Vex, .vexPp = 0, .vexMap = 2, .vexLength = 0 },
    { .prefix = Prefix::VexF20F38, .kind = PrefixKind::Vex, .vexPp = 3, .vexMap = 2, .vexLength = 0 },
    { .prefix = Prefix::Vex0F, .kind = PrefixKind::Vex, .vexPp = 0, .vexMap = 1, .vexLength = 0 },
    { .prefix = Prefix::Vex660F, .kind = PrefixKind::Vex, .vexPp = 1, .vexMap = 1, .vexLength = 0 },
    { .prefix = Prefix::VexF30F, .kind = PrefixKind::Vex, .vexPp = 2, .vexMap = 1, .vexLength = 0 },
    { .prefix = Prefix::VexF20F, .kind = PrefixKind::Vex, .vexPp = 3, .vexMap = 1, .vexLength = 0 },
    { .prefix = Prefix::Vex660F38, .kind = PrefixKind::Vex, .vexPp = 1, .vexMap = 2, .vexLength = 0 },
    { .prefix = Prefix::Vex660F3A, .kind = PrefixKind::Vex, .vexPp = 1, .vexMap = 3, .vexLength = 0 },
    { .prefix = Prefix::Evex0F, .kind = PrefixKind::Evex, .vexPp = 0, .vexMap = 1 },
    { .prefix = Prefix::Evex660F, .kind = PrefixKind::Evex, .vexPp = 1, .vexMap = 1 },
    { .prefix = Prefix::EvexF30F, .kind = PrefixKind::Evex, .vexPp = 2, .vexMap = 1 },
    { .prefix = Prefix::EvexF20F, .kind = PrefixKind::Evex, .vexPp = 3, .vexMap = 1 },
    { .prefix = Prefix::Evex660F38, .kind = PrefixKind::Evex, .vexPp = 1, .vexMap = 2 },
    { .prefix = Prefix::EvexF30F38, .kind = PrefixKind::Evex, .vexPp = 2, .vexMap = 2 },
    { .prefix = Prefix::Evex660F3A, .kind = PrefixKind::Evex, .vexPp = 1, .vexMap = 3 },
});

/// The opcode map a VEX may take in its two-byte form, which implies it: 0F.
inline constexpr auto VexTwoByteMap = uint8_t { 1 };

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: PrefixTable)
        {
            if (static_cast<std::size_t>(row.prefix) != index++)
                return false;
            // Each VEX or EVEX row names a pp, map and L of its own, which decoding reads back to it.
            for (auto const& other: PrefixTable | std::views::take(index - 1))
                if ((row.kind == PrefixKind::Vex || row.kind == PrefixKind::Evex) && other.kind == row.kind
                    && other.vexPp == row.vexPp && other.vexMap == row.vexMap
                    && other.vexLength == row.vexLength)
                    return false;
        }
        return index == static_cast<std::size_t>(LastPrefix) + 1;
    }(),
    "PrefixTable must hold one row per Prefix, at the index of its enumerator, each VEX and EVEX one's "
    "fields its own");

/// The row of @p prefix.
[[nodiscard]] constexpr PrefixRow const& prefixRow(Prefix prefix) noexcept
{
    return PrefixTable[static_cast<std::size_t>(prefix)];
}

/// The first byte of a three-byte VEX: what is LES outside 64-bit mode.
inline constexpr auto VexThreeBytes = uint8_t { 0xc4 };

/// The first byte of a two-byte VEX: what is LDS outside 64-bit mode.
inline constexpr auto VexTwoBytes = uint8_t { 0xc5 };

/// The first byte of an EVEX: what is BOUND outside 64-bit mode.
inline constexpr auto EvexEscape = uint8_t { 0x62 };

/// The REX.W bit a row sets: the RexW column.
enum class RexW : uint8_t
{
    W0, ///< The default operand size (32 bits; 64 for push, pop, jmp and call).
    W1, ///< A 64-bit operand size.
};

/// What a row's ModRM.reg holds: the ModRm column.
enum class ModRm : uint8_t
{
    None,     ///< The form has no ModRM byte.
    Register, ///< An explicit operand (/r).
    Digit0,   ///< The opcode extension /0.
    Digit1,   ///< The opcode extension /1.
    Digit2,   ///< The opcode extension /2.
    Digit3,   ///< The opcode extension /3.
    Digit4,   ///< The opcode extension /4.
    Digit5,   ///< The opcode extension /5.
    Digit6,   ///< The opcode extension /6.
    Digit7,   ///< The opcode extension /7.
};

/// The width of a row's immediate field: the Immediate column.
enum class Immediate : uint8_t
{
    None,       ///< No immediate.
    Bits8,      ///< One byte.
    Bits32,     ///< Four bytes.
    Bits64,     ///< Eight bytes (movabs).
    Relative32, ///< A rel32 to a label.
    Bits16,     ///< Two bytes (ret imm16's count).
};

/// A row's opcode: one to three bytes, escapes included.
struct OpcodeBytes
{
    std::array<uint8_t, 3> bytes {}; ///< The bytes; the first count used.
    uint8_t count = 0;               ///< How many.
};

/// An opcode of @p bytes: what the Opcode column's `(0x0f, 0xaf)` expands to.
template <typename... Bytes>
[[nodiscard]] constexpr OpcodeBytes opcodeBytes(Bytes... bytes) noexcept
{
    static_assert(sizeof...(Bytes) >= 1 && sizeof...(Bytes) <= 3, "an opcode has one to three bytes");
    return OpcodeBytes { .bytes = { static_cast<uint8_t>(bytes)... }, .count = sizeof...(Bytes) };
}

/// What one operand of an instruction form is.
enum class OperandKind : uint8_t
{
    General8,         ///< An 8-bit General register (al … r15b; spl, bpl, sil and dil take a REX).
    General16,        ///< A 16-bit General register.
    General32,        ///< A 32-bit General register.
    General64,        ///< A 64-bit General register.
    Vector,           ///< An XMM register.
    Memory8,          ///< A byte in memory.
    Memory16,         ///< A word in memory.
    Memory32,         ///< A doubleword in memory.
    Memory64,         ///< A quadword in memory.
    Memory128,        ///< Sixteen bytes in memory, at any address: a VEX row's, and the unaligned moves'.
    Memory128Aligned, ///< Sixteen bytes in memory at a 16-byte-aligned address, or #GP: a legacy SSE packed
                      ///< operand, and VEX's aligned moves (Intel SDM vol. 1, 14.9). AllowsMemory::Aligned16.
    Address,          ///< An address, not accessed (lea).
    Signed8,          ///< An 8-bit immediate, sign-extended.
    Unsigned8,        ///< An 8-bit immediate, unsigned (a shift count).
    Signed32,         ///< A 32-bit immediate, sign-extended to 64 bits.
    Unsigned32,       ///< A 32-bit immediate of a 32-bit operation.
    Unsigned16,       ///< A 16-bit immediate, unsigned (ret imm16's count of bytes popped).
    Signed64,         ///< A 64-bit immediate.
    Rounding,         ///< roundss's 8-bit rounding mode; bit 2 (use MXCSR) is never set.
    Predicate,        ///< cmpps's 8-bit comparison predicate, 0 to 7, which llvm-mc spells in the mnemonic
                      ///< (cmpltps).
    VexPredicate,     ///< vcmpps's 8-bit comparison predicate, 0 to 31 (vcmpgtps, vcmpeq_uqps).
    Condition,        ///< A condition code (ConditionCode).
    Label,            ///< A branch or call target.
    Opmask,           ///< An AVX-512 opmask register, k0 to k7: an Immediate holding its number, as no
                      ///< allocation assigns one (Registers.hpp's Opmask; P5b D26).
};

/// Whether an operand is one of the explicit operands encode() takes, or a fixed register the encoding
/// names without one.
enum class Placement : uint8_t
{
    Explicit, ///< In the operands encode() takes, in the form's order.
    Implicit, ///< Not an operand: the fixed register the instruction reads or writes.
};

/// How many comparison predicates cmpps takes: a Predicate operand's values.
inline constexpr auto PredicateCount = std::size_t { 8 };

/// How many comparison predicates vcmpps takes: a VexPredicate operand's values.
inline constexpr auto VexPredicateCount = std::size_t { 32 };

/// One operand of an instruction form: its kind, what the instruction does with it, and for an implicit one
/// the register.
struct OperandSlot
{
    OperandKind kind = OperandKind::General64;             ///< What it is.
    machine::OperandRole role = machine::OperandRole::Use; ///< Read, written, or both.
    Placement placement = Placement::Explicit;             ///< Explicit or implicit.
    std::optional<machine::PhysicalRegister> fixed {};     ///< An implicit operand's register: a General one,
                                                           ///< or xmm0 (SSE4.1's blends).
};

/// The spelling of Encodings.def's Roles column.
namespace roles
{
    inline constexpr auto G8 = OperandKind::General8;               ///< An 8-bit General register.
    inline constexpr auto G16 = OperandKind::General16;             ///< A 16-bit General register.
    inline constexpr auto G32 = OperandKind::General32;             ///< A 32-bit General register.
    inline constexpr auto G64 = OperandKind::General64;             ///< A 64-bit General register.
    inline constexpr auto X = OperandKind::Vector;                  ///< An XMM register.
    inline constexpr auto M8 = OperandKind::Memory8;                ///< A byte in memory.
    inline constexpr auto M16 = OperandKind::Memory16;              ///< A word in memory.
    inline constexpr auto M32 = OperandKind::Memory32;              ///< A doubleword in memory.
    inline constexpr auto M64 = OperandKind::Memory64;              ///< A quadword in memory.
    inline constexpr auto M128 = OperandKind::Memory128;            ///< Sixteen bytes in memory.
    inline constexpr auto M128A = OperandKind::Memory128Aligned;    ///< Sixteen 16-byte-aligned bytes.
    inline constexpr auto Address = OperandKind::Address;           ///< An address (lea).
    inline constexpr auto S8 = OperandKind::Signed8;                ///< A sign-extended 8-bit immediate.
    inline constexpr auto U8 = OperandKind::Unsigned8;              ///< An unsigned 8-bit immediate.
    inline constexpr auto S32 = OperandKind::Signed32;              ///< A sign-extended 32-bit immediate.
    inline constexpr auto U32 = OperandKind::Unsigned32;            ///< A 32-bit operation's immediate.
    inline constexpr auto U16 = OperandKind::Unsigned16;            ///< An unsigned 16-bit immediate.
    inline constexpr auto S64 = OperandKind::Signed64;              ///< A 64-bit immediate.
    inline constexpr auto Rounding = OperandKind::Rounding;         ///< A rounding mode.
    inline constexpr auto Predicate = OperandKind::Predicate;       ///< cmpps's predicate.
    inline constexpr auto VexPredicate = OperandKind::VexPredicate; ///< vcmpps's predicate.
    inline constexpr auto Condition = OperandKind::Condition;       ///< A condition code.
    inline constexpr auto Label = OperandKind::Label;               ///< A branch or call target.
    inline constexpr auto K = OperandKind::Opmask;                  ///< An opmask register.

    /// An explicit operand of @p kind the instruction reads.
    constexpr OperandSlot use(OperandKind kind) noexcept
    {
        return OperandSlot { .kind = kind, .role = machine::OperandRole::Use };
    }

    /// An explicit operand of @p kind the instruction writes.
    constexpr OperandSlot def(OperandKind kind) noexcept
    {
        return OperandSlot { .kind = kind, .role = machine::OperandRole::Def };
    }

    /// An explicit operand of @p kind the instruction reads and writes (two-address).
    constexpr OperandSlot useDef(OperandKind kind) noexcept
    {
        return OperandSlot { .kind = kind, .role = machine::OperandRole::UseDef };
    }

    /// The register @p reg, which the instruction reads without naming it.
    constexpr OperandSlot implicitUse(Gpr reg) noexcept
    {
        return OperandSlot { .kind = OperandKind::General64,
                             .role = machine::OperandRole::Use,
                             .placement = Placement::Implicit,
                             .fixed = physical(reg) };
    }

    /// The XMM register @p reg, which the instruction reads without naming it (SSE4.1's blends' xmm0).
    constexpr OperandSlot implicitUse(Xmm reg) noexcept
    {
        return OperandSlot { .kind = OperandKind::Vector,
                             .role = machine::OperandRole::Use,
                             .placement = Placement::Implicit,
                             .fixed = physical(reg) };
    }

    /// The register @p reg, which the instruction writes without naming it.
    constexpr OperandSlot implicitDef(Gpr reg) noexcept
    {
        return OperandSlot { .kind = OperandKind::General64,
                             .role = machine::OperandRole::Def,
                             .placement = Placement::Implicit,
                             .fixed = physical(reg) };
    }

    /// The register @p reg, which the instruction reads and writes without naming it.
    constexpr OperandSlot implicitUseDef(Gpr reg) noexcept
    {
        return OperandSlot { .kind = OperandKind::General64,
                             .role = machine::OperandRole::UseDef,
                             .placement = Placement::Implicit,
                             .fixed = physical(reg) };
    }

    /// The Roles column's operands as an array: what `(use(G64), …)` expands to.
    template <typename... Slots>
    constexpr std::array<OperandSlot, sizeof...(Slots)> slots(Slots... operands) noexcept
    {
        return { operands... };
    }

// Each row's operands, named after its mnemonic.
#define ISOLINE_ENCODING(                                                                                \
    rowMnemonic, rowForm, rowPrefix, rowRexW, rowOpcode, rowModRm, rowImmediate, rowRoles, rowText, ...) \
    inline constexpr auto rowMnemonic = slots rowRoles;
#include <isoline/compiler/x86_64/Encodings.def>
#undef ISOLINE_ENCODING
} // namespace roles

/// How an EVEX instruction's memory operand scales a disp8 (Intel SDM vol. 2, 2.7.5): the tuple type of the
/// EVEX column (P5b D24). Every EVEX row is 128-bit (D23), so each tuple has one N per broadcast.
enum class EvexTuple : uint8_t
{
    None,          ///< No memory operand: no disp8 to scale.
    Full,          ///< A full vector, or one element broadcast (vaddps, vpaddd).
    Half,          ///< Half a vector, or one 32-bit element broadcast (vcvtps2pd, vcvtudq2pd).
    FullMemory,    ///< A full vector, never broadcast (vpaddb, vmovups, vpshufb).
    Tuple1Scalar,  ///< One element, of the memory operand's size (vaddss, vpinsrb, vmovd).
    Tuple2,        ///< Two 32-bit elements (vmovhps).
    HalfMemory,    ///< Half a vector, never broadcast (vpmovzxbw, vmovddup).
    QuarterMemory, ///< A quarter of a vector, never broadcast (vpmovzxbd).
    Memory128,     ///< Sixteen bytes whatever the vector's length: a shift's count (vpsraq xmm, xmm, m128).
};

/// The last EvexTuple enumerator.
inline constexpr auto LastEvexTuple = EvexTuple::Memory128;

/// A disp8 scale of EvexTupleTable that is the memory operand's own size: Tuple1Scalar's, whose element is
/// whatever the row's memory slot holds (a byte for vpinsrb, a doubleword for vaddss).
inline constexpr auto ScaleIsOperandSize = uint8_t { 0 };

/// One tuple type's disp8 scale N at 128 bits: without broadcast, and broadcasting a 32-bit or a 64-bit
/// element; 0 under a broadcast the tuple does not take (or, without one, ScaleIsOperandSize).
struct EvexTupleRow
{
    EvexTuple tuple;          ///< The tuple; equal to the row's index.
    uint8_t scaleNoBroadcast; ///< N without broadcast.
    uint8_t scaleBroadcast32; ///< N broadcasting a 32-bit element; 0 where the tuple takes none.
    uint8_t scaleBroadcast64; ///< N broadcasting a 64-bit element; 0 where the tuple takes none.
};

/// Every EvexTuple's scales, in enumerator order (Intel SDM vol. 2, tables 2-34 and 2-35, at 128 bits).
inline constexpr auto EvexTupleTable = std::to_array<EvexTupleRow>({
    { .tuple = EvexTuple::None, .scaleNoBroadcast = 1, .scaleBroadcast32 = 0, .scaleBroadcast64 = 0 },
    { .tuple = EvexTuple::Full, .scaleNoBroadcast = 16, .scaleBroadcast32 = 4, .scaleBroadcast64 = 8 },
    { .tuple = EvexTuple::Half, .scaleNoBroadcast = 8, .scaleBroadcast32 = 4, .scaleBroadcast64 = 0 },
    { .tuple = EvexTuple::FullMemory, .scaleNoBroadcast = 16, .scaleBroadcast32 = 0, .scaleBroadcast64 = 0 },
    { .tuple = EvexTuple::Tuple1Scalar,
      .scaleNoBroadcast = ScaleIsOperandSize,
      .scaleBroadcast32 = 0,
      .scaleBroadcast64 = 0 },
    { .tuple = EvexTuple::Tuple2, .scaleNoBroadcast = 8, .scaleBroadcast32 = 0, .scaleBroadcast64 = 0 },
    { .tuple = EvexTuple::HalfMemory, .scaleNoBroadcast = 8, .scaleBroadcast32 = 0, .scaleBroadcast64 = 0 },
    { .tuple = EvexTuple::QuarterMemory,
      .scaleNoBroadcast = 4,
      .scaleBroadcast32 = 0,
      .scaleBroadcast64 = 0 },
    { .tuple = EvexTuple::Memory128, .scaleNoBroadcast = 16, .scaleBroadcast32 = 0, .scaleBroadcast64 = 0 },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: EvexTupleTable)
            if (static_cast<std::size_t>(row.tuple) != index++)
                return false;
        return index == static_cast<std::size_t>(LastEvexTuple) + 1;
    }(),
    "EvexTupleTable must hold one row per EvexTuple, at the index of its enumerator");

/// The element an EVEX row's memory operand may broadcast ({1to4}, {1to2}): its EVEX column's.
enum class EvexBroadcast : uint8_t
{
    None,   ///< The row takes no broadcast.
    Bits32, ///< A 32-bit element, to four lanes.
    Bits64, ///< A 64-bit element, to two lanes.
};

/// What write masking an EVEX row takes: its EVEX column's.
enum class EvexMasking : uint8_t
{
    None,        ///< No mask (vmovd, vinsertps, vucomiss).
    Merge,       ///< A mask that keeps the unselected elements: a store's, or a compare into a k register.
    MergeOrZero, ///< A mask that keeps or, with {z}, zeroes the unselected elements.
};

/// The elements an EVEX form's write mask selects, one mask bit each: its destination's lanes (a compare into
/// a k register: its sources'). Most forms' follow their EVEX.W, W0 doublewords and W1 quadwords; a form
/// whose element is another (AVX512BW's bytes and words, a conversion that widens or narrows) states it.
enum class EvexElement : uint8_t
{
    ByW,         ///< Its EVEX.W's: doublewords under W0, quadwords under W1.
    Bytes,       ///< Bytes (vpaddb, vpshufb, vgf2p8affineqb, whose EVEX.W is 1).
    Words,       ///< Words (vpaddw, vpackssdw, vpmovsxbw).
    Doublewords, ///< Doublewords under W1 (vcvtpd2ps, vcvttpd2dq).
    Quadwords,   ///< Quadwords under W0 (vcvtdq2pd, vpmovsxdq, vcvtss2sd).
};

/// Whether a row has an EVEX form: its EVEX column's.
enum class EvexForm : uint8_t
{
    Unstated,  ///< The row says nothing: a General row, or a legacy SSE one, whose VEX twin says it.
    None,      ///< The instruction has no EVEX encoding under its own mnemonic (vpblendvb, vptest, vpand):
               ///< its XMM operands are xmm0 to xmm15 alone (D26's Low16).
    Available, ///< The row's EVEX form: its other fields say how to encode it.
};

/// A row's EVEX column (P5b D24): whether it has an EVEX form, and how it is encoded. The pp and the map are
/// its prefix's, a VEX one's or an EVEX one's; vvvv is its form's VexRegister field; L'L is always 00 (D23).
struct EvexColumn
{
    EvexForm form = EvexForm::Unstated;            ///< Whether it has one.
    RexW w = RexW::W0;                             ///< EVEX.W, which may differ from the VEX form's W.
    EvexTuple tuple = EvexTuple::None;             ///< How its memory operand scales a disp8.
    EvexBroadcast broadcast = EvexBroadcast::None; ///< The element its memory operand may broadcast.
    EvexMasking masking = EvexMasking::None;       ///< What write masking it takes.
    EvexElement element = EvexElement::ByW;        ///< The elements its write mask selects.

    /// Whether both say the same.
    [[nodiscard]] constexpr bool operator==(EvexColumn const&) const noexcept = default;
};

/// The width of the elements the write mask of the EVEX column @p evex selects, one mask bit each: the
/// element it states, else its EVEX.W's.
/// @return 8, 16, 32 or 64.
[[nodiscard]] constexpr uint8_t evexElementBitsOf(EvexColumn const& evex) noexcept
{
    switch (evex.element)
    {
        case EvexElement::Bytes: return 8;
        case EvexElement::Words: return 16;
        case EvexElement::Doublewords: return 32;
        case EvexElement::Quadwords: return 64;
        case EvexElement::ByW: break;
    }
    return evex.w == RexW::W1 ? uint8_t { 64 } : uint8_t { 32 };
}

/// The spelling of Encodings.def's EVEX column: `Evex(W1, Full, Bits64, MergeOrZero)` or `NoEvex`.
namespace evexSpelling
{
    inline constexpr auto W0 = RexW::W0;                                  ///< EVEX.W0.
    inline constexpr auto W1 = RexW::W1;                                  ///< EVEX.W1.
    inline constexpr auto NoMemory = EvexTuple::None;                     ///< No memory operand.
    inline constexpr auto Full = EvexTuple::Full;                         ///< A full vector or broadcast.
    inline constexpr auto Half = EvexTuple::Half;                         ///< Half a vector or broadcast.
    inline constexpr auto FullMemory = EvexTuple::FullMemory;             ///< A full vector.
    inline constexpr auto Tuple1Scalar = EvexTuple::Tuple1Scalar;         ///< One element.
    inline constexpr auto Tuple2 = EvexTuple::Tuple2;                     ///< Two elements.
    inline constexpr auto HalfMemory = EvexTuple::HalfMemory;             ///< Half a vector.
    inline constexpr auto QuarterMemory = EvexTuple::QuarterMemory;       ///< A quarter of a vector.
    inline constexpr auto Memory128 = EvexTuple::Memory128;               ///< A shift count's 16 bytes.
    inline constexpr auto NoBroadcast = EvexBroadcast::None;              ///< No broadcast.
    inline constexpr auto Bits32 = EvexBroadcast::Bits32;                 ///< A 32-bit broadcast.
    inline constexpr auto Bits64 = EvexBroadcast::Bits64;                 ///< A 64-bit broadcast.
    inline constexpr auto Unmasked = EvexMasking::None;                   ///< No mask.
    inline constexpr auto Merge = EvexMasking::Merge;                     ///< A merging mask.
    inline constexpr auto MergeOrZero = EvexMasking::MergeOrZero;         ///< A merging or zeroing mask.
    inline constexpr auto NoEvex = EvexColumn { .form = EvexForm::None }; ///< No EVEX form.
    inline constexpr auto Bytes = EvexElement::Bytes;                     ///< A byte element's mask.
    inline constexpr auto Words = EvexElement::Words;                     ///< A word element's mask.
    inline constexpr auto Doublewords = EvexElement::Doublewords;         ///< A W1 doubleword's mask.
    inline constexpr auto Quadwords = EvexElement::Quadwords;             ///< A W0 quadword's mask.

    /// An EVEX form, as the column spells it: `Evex(W1, Full, Bits64, MergeOrZero)`, or with the element its
    /// mask selects where that is not its EVEX.W's: `Evex(W0, NoMemory, NoBroadcast, MergeOrZero, Bytes)`.
    struct Evex
    {
        RexW w;                                 ///< EVEX.W.
        EvexTuple tuple;                        ///< How its memory operand scales a disp8.
        EvexBroadcast broadcast;                ///< The element its memory operand may broadcast.
        EvexMasking masking;                    ///< What write masking it takes.
        EvexElement element = EvexElement::ByW; ///< The elements its write mask selects.
    };

    /// The EVEX column of a row that states none.
    constexpr EvexColumn evexColumnOf() noexcept
    {
        return EvexColumn {};
    }

    /// The EVEX column of a row that states @p column.
    constexpr EvexColumn evexColumnOf(EvexColumn column) noexcept
    {
        return column;
    }

    /// The EVEX column of a row that states the EVEX form @p form.
    constexpr EvexColumn evexColumnOf(Evex form) noexcept
    {
        return EvexColumn { .form = EvexForm::Available,
                            .w = form.w,
                            .tuple = form.tuple,
                            .broadcast = form.broadcast,
                            .masking = form.masking,
                            .element = form.element };
    }
} // namespace evexSpelling

/// Each row's EVEX column, named after its mnemonic.
namespace evexColumns
{
    using namespace evexSpelling;
#define ISOLINE_ENCODING(                                                                                \
    rowMnemonic, rowForm, rowPrefix, rowRexW, rowOpcode, rowModRm, rowImmediate, rowRoles, rowText, ...) \
    inline constexpr auto rowMnemonic = evexColumnOf(__VA_ARGS__);
#include <isoline/compiler/x86_64/Encodings.def>
#undef ISOLINE_ENCODING
} // namespace evexColumns

/// One instruction form: a row of Encodings.def.
struct EncodingRow
{
    Mnemonic mnemonic;                  ///< The form; equal to the row's index.
    std::string_view name;              ///< The mnemonic's name.
    Form form;                          ///< Where its explicit operands go.
    Prefix prefix;                      ///< Its prefix before REX.
    RexW rexW;                          ///< Its REX.W.
    OpcodeBytes opcode;                 ///< Its opcode.
    ModRm modRm;                        ///< What its ModRM.reg holds.
    Immediate immediate;                ///< Its immediate field.
    std::span<OperandSlot const> slots; ///< Its operands: the explicit ones in the form's order, then the
                                        ///< implicit ones.
    std::string_view intelTemplate;     ///< Its Intel syntax, {n} naming the n-th explicit operand; any other
                                        ///< brace is its text (llvm-mc's `{vex}` pseudo-prefix).
    EvexColumn evex;                    ///< Its EVEX form (P5b D24).
};

/// Every instruction form, in Mnemonic order.
inline constexpr auto EncodingTable = std::to_array<EncodingRow>({
#define ISOLINE_ENCODING(                                                                                \
    rowMnemonic, rowForm, rowPrefix, rowRexW, rowOpcode, rowModRm, rowImmediate, rowRoles, rowText, ...) \
    EncodingRow { .mnemonic = Mnemonic::rowMnemonic,                                                     \
                  .name = #rowMnemonic,                                                                  \
                  .form = Form::rowForm,                                                                 \
                  .prefix = Prefix::rowPrefix,                                                           \
                  .rexW = RexW::rowRexW,                                                                 \
                  .opcode = opcodeBytes rowOpcode,                                                       \
                  .modRm = ModRm::rowModRm,                                                              \
                  .immediate = Immediate::rowImmediate,                                                  \
                  .slots = roles::rowMnemonic,                                                           \
                  .intelTemplate = (rowText),                                                            \
                  .evex = evexColumns::rowMnemonic },
#include <isoline/compiler/x86_64/Encodings.def>
#undef ISOLINE_ENCODING
});

static_assert(
    std::ranges::none_of(EncodingTable,
                         [](EncodingRow const& row) {
                             return (prefixRow(row.prefix).kind == PrefixKind::Vex
                                     || prefixRow(row.prefix).kind == PrefixKind::Evex)
                                    && std::ranges::any_of(row.slots, [](OperandSlot const& slot) {
                                           return slot.kind == OperandKind::General8;
                                       });
                         }),
    "a VEX or EVEX row names no 8-bit register: neither has a form of spl, bpl, sil and dil's bare REX");

/// How many rows the encoding table has: one per Mnemonic.
inline constexpr auto MnemonicCount = EncodingTable.size();

/// The last Mnemonic enumerator, as EncodingTable counts them. C++23 cannot tell it from the enum's last
/// enumerator, as both come from Encodings.def; a reflection check compares the two.
inline constexpr auto LastMnemonic = static_cast<Mnemonic>(MnemonicCount - 1);

/// The row of @p mnemonic.
[[nodiscard]] constexpr EncodingRow const& encodingRow(Mnemonic mnemonic) noexcept
{
    return EncodingTable[static_cast<std::size_t>(mnemonic)];
}

/// The explicit operands of @p row: the first formRow(row.form).count of its slots.
[[nodiscard]] constexpr std::span<OperandSlot const> explicitSlots(EncodingRow const& row) noexcept
{
    return row.slots.first(formRow(row.form).count);
}

/// Whether @p kind is a register.
[[nodiscard]] constexpr bool isRegisterKind(OperandKind kind) noexcept
{
    return kind == OperandKind::General8 || kind == OperandKind::General16 || kind == OperandKind::General32
           || kind == OperandKind::General64 || kind == OperandKind::Vector;
}

/// Whether @p kind names a register in a register field: a General or XMM register, or an opmask register,
/// which is an Immediate operand but is encoded where a register is.
[[nodiscard]] constexpr bool namesRegister(OperandKind kind) noexcept
{
    return isRegisterKind(kind) || kind == OperandKind::Opmask;
}

/// Whether @p kind is a memory operand or an address.
[[nodiscard]] constexpr bool isMemoryKind(OperandKind kind) noexcept
{
    return kind == OperandKind::Memory8 || kind == OperandKind::Memory16 || kind == OperandKind::Memory32
           || kind == OperandKind::Memory64 || kind == OperandKind::Memory128
           || kind == OperandKind::Memory128Aligned || kind == OperandKind::Address;
}

/// The width of the immediate field @p kind takes; None for a kind that is no immediate.
[[nodiscard]] constexpr Immediate immediateWidthOf(OperandKind kind) noexcept
{
    switch (kind)
    {
        case OperandKind::Signed8:
        case OperandKind::Unsigned8:
        case OperandKind::Rounding:
        case OperandKind::Predicate:
        case OperandKind::VexPredicate: return Immediate::Bits8;
        case OperandKind::Signed32:
        case OperandKind::Unsigned32: return Immediate::Bits32;
        case OperandKind::Signed64: return Immediate::Bits64;
        case OperandKind::Unsigned16: return Immediate::Bits16;
        case OperandKind::Label: return Immediate::Relative32;
        default: return Immediate::None;
    }
}

/// Whether @p kind may stand in @p field.
[[nodiscard]] constexpr bool fits(Field field, OperandKind kind) noexcept
{
    switch (field)
    {
        case Field::ModRmReg: return namesRegister(kind);
        case Field::ModRmRm: return namesRegister(kind) || isMemoryKind(kind);
        case Field::OpcodeRegister: return isRegisterKind(kind) && kind != OperandKind::Vector;
        case Field::Immediate:
            return immediateWidthOf(kind) != Immediate::None
                   && immediateWidthOf(kind) != Immediate::Relative32;
        case Field::Relative: return kind == OperandKind::Label;
        case Field::Condition: return kind == OperandKind::Condition;
        case Field::VexRegister:
            return kind == OperandKind::General32 || kind == OperandKind::General64
                   || kind == OperandKind::Vector || kind == OperandKind::Opmask;
        case Field::ImmediateRegister: return kind == OperandKind::Vector;
    }
    return false; // uncovered(field-without-case)
}

/// The bytes a memory operand of @p kind accesses; 0 for a kind that is none (or an address, which accesses
/// nothing).
[[nodiscard]] constexpr uint8_t memoryBytesOf(OperandKind kind) noexcept
{
    switch (kind)
    {
        case OperandKind::Memory8: return 1;
        case OperandKind::Memory16: return 2;
        case OperandKind::Memory32: return 4;
        case OperandKind::Memory64: return 8;
        case OperandKind::Memory128:
        case OperandKind::Memory128Aligned: return 16;
        default: return 0;
    }
}

/// The kind of @p row's memory operand: its explicit memory slot's; none without one.
[[nodiscard]] constexpr std::optional<OperandKind> memoryKindOf(EncodingRow const& row) noexcept
{
    for (auto const& slot: row.slots.first(formRow(row.form).count))
        if (isMemoryKind(slot.kind))
            return slot.kind;
    return std::nullopt;
}

/// An XMM form's memory form: the form of the same instruction whose ModRM.rm operand is 16 bytes in memory
/// where its own is a register, and that operand's position.
struct MemoryForm
{
    Mnemonic form = Mnemonic::Ud2; ///< The memory form.
    std::size_t position = 0;      ///< The explicit operand that is memory in it and a register in the other.
};

/// Whether @p memory is @p reg's memory form: the same encoding but for one explicit operand, an XMM register
/// in @p reg and 16 bytes in memory in @p memory, its EVEX form alike but for its memory operand's.
[[nodiscard]] constexpr std::optional<std::size_t> memoryOperandBetween(EncodingRow const& reg,
                                                                        EncodingRow const& memory) noexcept
{
    if (reg.form != memory.form || reg.prefix != memory.prefix || reg.rexW != memory.rexW
        || reg.opcode.count != memory.opcode.count || reg.opcode.bytes != memory.opcode.bytes
        || reg.modRm != memory.modRm || reg.immediate != memory.immediate
        || reg.slots.size() != memory.slots.size() || reg.evex.form != memory.evex.form
        || reg.evex.w != memory.evex.w || reg.evex.masking != memory.evex.masking)
        return std::nullopt;
    auto differing = std::optional<std::size_t> {};
    for (auto const position: std::views::iota(std::size_t { 0 }, reg.slots.size()))
    {
        auto const& own = reg.slots[position];
        auto const& other = memory.slots[position];
        if (own.kind == other.kind && own.role == other.role && own.placement == other.placement
            && own.fixed == other.fixed)
            continue;
        auto const isMemory128 =
            other.kind == OperandKind::Memory128 || other.kind == OperandKind::Memory128Aligned;
        if (differing || own.kind != OperandKind::Vector || !isMemory128 || own.role != other.role
            || own.placement != Placement::Explicit || other.placement != Placement::Explicit)
            return std::nullopt;
        differing = position;
    }
    return differing;
}

/// The memory form of @p mnemonic, an XMM form of a register operand in ModRM.rm (memoryOperandBetween()):
/// Encodings.def's next row, which keeps each register form beside its memory form; none where that row is
/// not one.
[[nodiscard]] constexpr std::optional<MemoryForm> memoryFormOf(Mnemonic mnemonic) noexcept
{
    auto const index = static_cast<std::size_t>(mnemonic);
    if (index + 1 >= EncodingTable.size())
        return std::nullopt;
    auto const position = memoryOperandBetween(EncodingTable[index], EncodingTable[index + 1]);
    if (!position)
        return std::nullopt;
    return MemoryForm { .form = EncodingTable[index + 1].mnemonic, .position = *position };
}

/// Whether @p row may be encoded with an EVEX prefix: an EVEX row, or a VEX one with an EVEX form.
[[nodiscard]] constexpr bool hasEvexForm(EncodingRow const& row) noexcept
{
    return row.evex.form == EvexForm::Available;
}

/// Whether @p row's EVEX column agrees with the rest of it: an EVEX row has an EVEX form whose W is its RexW;
/// a VEX row states its column, but for a General one's; any other row states none. A form has a tuple
/// exactly where the row has a memory operand; a broadcast only of a tuple that scales one, and only of a
/// 16-byte operand; no EVEX form puts a register in the immediate (EVEX has no /is4); and only a VEX or
/// EVEX row names an opmask register.
[[nodiscard]] constexpr bool evexColumnAgrees(EncodingRow const& row) noexcept
{
    auto const kind = prefixRow(row.prefix).kind;
    auto const& column = row.evex;
    auto const opmask = std::ranges::any_of(
        row.slots, [](OperandSlot const& slot) { return slot.kind == OperandKind::Opmask; });
    if (opmask && kind != PrefixKind::Vex && kind != PrefixKind::Evex)
        return false;
    if (kind == PrefixKind::Evex && (column.form != EvexForm::Available || column.w != row.rexW))
        return false;
    if (kind != PrefixKind::Vex && kind != PrefixKind::Evex && column.form != EvexForm::Unstated)
        return false;
    if (column.form != EvexForm::Available)
        return column == EvexColumn { .form = column.form };
    auto const memory = memoryKindOf(row);
    if (memory.has_value() == (column.tuple == EvexTuple::None))
        return false;
    auto const& tuple = EvexTupleTable[static_cast<std::size_t>(column.tuple)];
    auto const broadcastScale = [&] {
        switch (column.broadcast)
        {
            case EvexBroadcast::Bits32: return tuple.scaleBroadcast32;
            case EvexBroadcast::Bits64: return tuple.scaleBroadcast64;
            case EvexBroadcast::None: break;
        }
        return uint8_t { 1 };
    }();
    // A broadcast element fills at least two lanes of the operand it stands for.
    if (broadcastScale == 0
        || (column.broadcast != EvexBroadcast::None
            && memoryBytesOf(memory.value_or(OperandKind::Label)) <= broadcastScale))
        return false;
    return !std::ranges::contains(std::span { formRow(row.form).fields }.first(formRow(row.form).count),
                                  Field::ImmediateRegister);
}

/// Whether @p text opens an operand placeholder at @p position: a `{` before a digit, as `{0}` is. Any other
/// `{` is the template's text: AVX-VNNI's VEX rows are spelled `{vex} vpdpwssd`, as llvm-mc spells them.
/// @param text An Intel template (EncodingRow::intelTemplate).
/// @param position A position within it.
/// @return Whether a placeholder starts there.
[[nodiscard]] constexpr bool opensPlaceholder(std::string_view text, std::size_t position) noexcept
{
    return text[position] == '{' && position + 1 < text.size() && text[position + 1] >= '0'
           && text[position + 1] <= '9';
}

/// Whether @p row's columns agree with each other: its slots fit its form's fields and come before its
/// implicit ones, which each name a register of their kind; a VEX field only under a VEX prefix; its ModRm
/// column matches whether the form has ModRM.reg; its Immediate column is its immediate slot's width (a
/// byte for a register in it); its opcode has one to three bytes; and its template names each explicit
/// operand exactly once.
[[nodiscard]] constexpr bool isWellFormed(EncodingRow const& row) noexcept
{
    auto const& form = formRow(row.form);
    if (row.slots.size() < form.count || row.opcode.count == 0 || row.opcode.count > 3)
        return false;
    auto hasRegisterField = false;
    auto hasRmField = false;
    auto immediate = Immediate::None;
    for (auto const index: std::views::iota(std::size_t { 0 }, row.slots.size()))
    {
        auto const& slot = row.slots[index];
        if (index < form.count)
        {
            auto const field = form.fields[index];
            if (slot.placement != Placement::Explicit || slot.fixed.has_value() || !fits(field, slot.kind))
                return false;
            if ((field == Field::VexRegister && prefixRow(row.prefix).kind != PrefixKind::Vex
                 && prefixRow(row.prefix).kind != PrefixKind::Evex)
                || (field == Field::ImmediateRegister && prefixRow(row.prefix).kind != PrefixKind::Vex))
                return false;
            hasRegisterField = hasRegisterField || field == Field::ModRmReg;
            hasRmField = hasRmField || field == Field::ModRmRm;
            if (field == Field::Immediate || field == Field::Relative)
                immediate = immediateWidthOf(slot.kind);
            if (field == Field::ImmediateRegister)
                immediate = Immediate::Bits8;
        }
        else if (slot.placement != Placement::Implicit || !slot.fixed.has_value()
                 || (slot.fixed->registerClass == machine::RegisterClass::Float)
                        != (slot.kind == OperandKind::Vector))
            return false;
    }
    // ModRM.reg holds an operand, or an opcode extension when only ModRM.rm does; no ModRM otherwise.
    auto modRmAgrees = row.modRm == ModRm::None;
    if (hasRegisterField)
        modRmAgrees = row.modRm == ModRm::Register;
    else if (hasRmField)
        modRmAgrees = row.modRm != ModRm::None && row.modRm != ModRm::Register;
    if (!modRmAgrees || immediate != row.immediate)
        return false;
    // Every {n} names an explicit operand, and each is named once.
    auto named = std::array<uint8_t, MaximumExplicitOperands> {};
    auto const& text = row.intelTemplate;
    for (auto const position: std::views::iota(std::size_t { 0 }, text.size()))
    {
        if (!opensPlaceholder(text, position))
            continue;
        if (position + 2 >= text.size() || text[position + 2] != '}')
            return false;
        auto const operand = static_cast<std::size_t>(text[position + 1] - '0');
        if (operand >= form.count)
            return false;
        ++named[operand];
    }
    for (auto const operand: std::views::iota(std::size_t { 0 }, std::size_t { form.count }))
        if (named[operand] != 1)
            return false;
    return !text.empty() && evexColumnAgrees(row);
}

/// How many rows one constant evaluation of a check over the whole table covers. The table's well-formedness
/// (rowsAreWellFormed()) is checked in one evaluation per chunk of rows, each within the compilers' constexpr
/// step limits (Clang's 2^20 steps, which the whole table exceeds under libstdc++'s assertions, and MSVC's).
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

/// x86-64's condition codes, by their encoding: what a Condition operand's Immediate holds.
enum class ConditionCode : uint8_t
{
    Overflow,       ///< o: OF.
    NoOverflow,     ///< no: !OF.
    Below,          ///< b: CF (unsigned <).
    AboveOrEqual,   ///< ae: !CF (unsigned >=).
    Equal,          ///< e: ZF.
    NotEqual,       ///< ne: !ZF.
    BelowOrEqual,   ///< be: CF or ZF (unsigned <=).
    Above,          ///< a: !CF and !ZF (unsigned >).
    Sign,           ///< s: SF.
    NoSign,         ///< ns: !SF.
    Parity,         ///< p: PF (unordered, after ucomis).
    NoParity,       ///< np: !PF.
    Less,           ///< l: SF != OF (signed <).
    GreaterOrEqual, ///< ge: SF == OF (signed >=).
    LessOrEqual,    ///< le: ZF or SF != OF (signed <=).
    Greater,        ///< g: !ZF and SF == OF (signed >).
};

/// How many condition codes there are.
inline constexpr auto ConditionCodeCount = std::size_t { 16 };

/// Why encode() refused an instruction.
enum class EncodeError : uint8_t
{
    OperandMismatch,        ///< An operand's count, kind or register class is not its row's.
    UnallocatedRegister,    ///< A register operand names a virtual register.
    DisplacementOutOfRange, ///< A memory operand's displacement does not fit a signed 32-bit field.
    ImmediateOutOfRange,    ///< An immediate does not fit its field.
    InvalidScale,           ///< An index's scale is not 1, 2, 4 or 8.
    IndexIsStackPointer,    ///< A memory operand indexes by rsp, which SIB cannot encode.
    AbsoluteAddress,        ///< A memory operand has neither base nor index: no code is position-dependent.
    IndexExtensionUnsupported, ///< A memory operand widens its index, which x86-64 addressing cannot.
    RoundingUsesMxcsr,         ///< A rounding immediate sets bit 2: it would defer to MXCSR.
    UnknownLabel,              ///< A label or constant operand names no label of the given ones.
    NoEvexForm, ///< An instance needs EVEX (xmm16 to xmm31, a mask, {z} or a broadcast), and the row has no
                ///< EVEX form (P5b D24): the machine verifier refuses it first (RegisterSubset::Low16).
    EvexOptionRefused, ///< An EVEX option the row does not take: a mask without masking, {z} without a
                       ///< mask or zeroing, a broadcast without a broadcast element or of no memory operand.
};

/// Whether an EVEX instance's unselected elements are kept or zeroed: {z}.
enum class Zeroing : uint8_t
{
    Merge, ///< Kept (no {z}).
    Zero,  ///< Zeroed ({z}).
};

/// Whether an EVEX instance's memory operand is one element broadcast: {1to4}, {1to2}.
enum class EmbeddedBroadcast : uint8_t
{
    None,    ///< A full operand.
    Element, ///< The row's broadcast element, to every lane (EVEX.b).
};

/// What an instance asks of EVEX beyond its operands (P5b D24): its write mask, {z} and a broadcast. The
/// default asks nothing, which leaves a row with a VEX form to its VEX encoding where its registers allow.
struct EvexOptions
{
    Opmask mask = Opmask::K0;                              ///< The write mask; k0 for none.
    Zeroing zeroing = Zeroing::Merge;                      ///< {z}.
    EmbeddedBroadcast broadcast = EmbeddedBroadcast::None; ///< {1toN}.

    /// Whether both ask the same.
    [[nodiscard]] constexpr bool operator==(EvexOptions const&) const noexcept = default;
};

/// @p options as a machine instruction's options byte (machine::MachineInstruction::options): the write
/// mask's number in bits 0 to 2, {z} in bit 3, a broadcast in bit 4; 0 asks nothing.
[[nodiscard]] constexpr uint8_t packedOf(EvexOptions const& options) noexcept
{
    return static_cast<uint8_t>(unsigned { std::to_underlying(options.mask) }
                                | (options.zeroing == Zeroing::Zero ? 0b0'1000U : 0U)
                                | (options.broadcast == EmbeddedBroadcast::Element ? 0b1'0000U : 0U));
}

/// The EVEX options a machine instruction's options byte @p packed asks: packedOf()'s inverse.
[[nodiscard]] constexpr EvexOptions evexOptionsOf(uint8_t packed) noexcept
{
    auto const bits = unsigned { packed };
    return EvexOptions {
        .mask = static_cast<Opmask>(bits & 0b0'0111U),
        .zeroing = (bits & 0b0'1000U) != 0 ? Zeroing::Zero : Zeroing::Merge,
        .broadcast = (bits & 0b1'0000U) != 0 ? EmbeddedBroadcast::Element : EmbeddedBroadcast::None,
    };
}

static_assert(packedOf(EvexOptions {}) == 0
                  && evexOptionsOf(packedOf(EvexOptions {
                         .mask = Opmask::K7,
                         .zeroing = Zeroing::Zero,
                         .broadcast = EmbeddedBroadcast::Element,
                     }))
                         == EvexOptions {
                             .mask = Opmask::K7,
                             .zeroing = Zeroing::Zero,
                             .broadcast = EmbeddedBroadcast::Element,
                         },
              "an options byte must carry every EVEX option, and none as 0");

/// What an instance's ModRM.rm holds.
enum class RmOperand : uint8_t
{
    Register, ///< A register (or no ModRM at all).
    Memory,   ///< A memory operand.
};

/// Whether an EVEX instance of @p row may ask @p options, its ModRM.rm holding @p rm: a
/// mask only where the row takes masking, {z} only beside a mask where it takes zeroing, a broadcast only of
/// a memory operand where it has a broadcast element.
/// @param row A row with an EVEX form.
/// @param options What the instance asks.
/// @param rm What its ModRM.rm holds.
/// @return Whether the row takes them.
[[nodiscard]] constexpr bool admitsEvexOptions(EncodingRow const& row,
                                               EvexOptions const& options,
                                               RmOperand rm) noexcept
{
    auto const masked = options.mask != Opmask::K0;
    if (masked && row.evex.masking == EvexMasking::None)
        return false;
    if (options.zeroing == Zeroing::Zero && (!masked || row.evex.masking != EvexMasking::MergeOrZero))
        return false;
    return options.broadcast == EmbeddedBroadcast::None
           || (rm == RmOperand::Memory && row.evex.broadcast != EvexBroadcast::None);
}

/// The disp8 scale N of an EVEX instance of @p row (P5b D24's EvexTupleTable): the row's tuple's, under
/// @p broadcast; the memory operand's size for Tuple1Scalar. A displacement that is a multiple of N with a
/// quotient in [-128, 127] is a disp8 of the quotient.
/// @param row A row with an EVEX form.
/// @param broadcast Whether the instance broadcasts.
/// @return N; 1 for a row without a memory operand.
[[nodiscard]] constexpr uint8_t evexDisplacementScale(EncodingRow const& row,
                                                      EmbeddedBroadcast broadcast) noexcept
{
    auto const& tuple = EvexTupleTable[static_cast<std::size_t>(row.evex.tuple)];
    if (broadcast == EmbeddedBroadcast::Element)
        return row.evex.broadcast == EvexBroadcast::Bits64 ? tuple.scaleBroadcast64 : tuple.scaleBroadcast32;
    if (tuple.scaleNoBroadcast == ScaleIsOperandSize)
        return memoryBytesOf(memoryKindOf(row).value_or(OperandKind::Memory8));
    return tuple.scaleNoBroadcast;
}

/// The name of @p error, for diagnostics.
[[nodiscard]] std::string_view describe(EncodeError error) noexcept;

/// Where encode() finds the labels a label or constant operand names.
struct EncodeLabels
{
    std::span<machine::CodeLabel const> blocks {};    ///< Per BlockId: its label (rel32 targets).
    std::span<machine::CodeLabel const> constants {}; ///< Per constant-pool slot: its label (rip-relative
                                                      ///< operands, a jump table among them).
    /// Per slot of the function's V128 constants (ConstantPool::Module): its entry's label in the module's
    /// VectorConstantPool.
    std::span<machine::CodeLabel const> vectorConstants {};
};

/// Encodes one instruction of form @p mnemonic into @p buffer.
///
/// A memory operand is a MemoryOperand (base + index × scale + displacement), or a ConstantOperand, which
/// encodes as [rip + its label]; a Label operand is a LabelOperand, a rel32 to its block's label. Both are
/// fixups the buffer resolves later. Registers are physical, numbered as Registers.hpp numbers them; a
/// condition code and every immediate is an Immediate. Nothing is emitted when the instruction is refused.
/// @param mnemonic The form.
/// @param operands Its explicit operands, in its form's order.
/// @param labels The labels label and constant operands name.
/// @param buffer Where the bytes and fixups go.
/// @return Nothing; or why the instruction cannot be encoded.
[[nodiscard]] std::expected<void, EncodeError> encode(Mnemonic mnemonic,
                                                      std::span<machine::MachineOperand const> operands,
                                                      EncodeLabels const& labels,
                                                      machine::CodeBuffer& buffer);

/// Encodes one instruction of form @p mnemonic with @p options into @p buffer: encode() with a write mask,
/// {z} or a broadcast. The prefix is chosen per instance (P5b D24): VEX where the row has a VEX form, every
/// XMM register is below xmm16 and @p options ask nothing; EVEX where the row has an EVEX form otherwise; and
/// NoEvexForm where it has none.
/// @param mnemonic The form.
/// @param operands Its explicit operands, in its form's order.
/// @param options What the instance asks of EVEX.
/// @param labels The labels label and constant operands name.
/// @param buffer Where the bytes and fixups go.
/// @return Nothing; or why the instruction cannot be encoded.
[[nodiscard]] std::expected<void, EncodeError> encode(Mnemonic mnemonic,
                                                      std::span<machine::MachineOperand const> operands,
                                                      EvexOptions const& options,
                                                      EncodeLabels const& labels,
                                                      machine::CodeBuffer& buffer);

} // namespace isoline::compiler::x86_64
