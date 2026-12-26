// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's vector sequences (P5b Tasks 21 and 22, D10 and D13): the Wasm SIMD operations SSE computes in a
// short program of encoding rows over the operation's operands, its result and a few temporaries, which the
// selector interprets (EmitterKind::VectorSequence) as it interprets every other emitter: one row per
// sequence in VectorSequences.def, no code of any one operation.
//
// A step is written three-address, as VEX spells it: its destination first, then its sources, then an
// immediate. It names its legacy SSE form; VexFormTable gives the VEX form. A sequence is emitted in one of
// two encodings (VectorEncoding), its row's: Legacy, where a two-address form (its destination read and
// written, as addps's) takes a copy of its first source into the destination first (movaps) and then the
// other operands; and Vex, where every step is its VEX form of the same operands (D10: under AVX every XMM
// row selects its VEX form). Every temporary and the result are defined once, by the first step that names
// them, before any step reads them; the operands are only read. So a sequence is SSA, and the copies Legacy
// adds are the register allocator's to coalesce. A step of General registers alone (an integer operation's
// count masked, its lane mask's bits counted) has no VEX form: it is emitted as written in every encoding, a
// two-address one after a copy of its first source (mov).
//
// An AVX-512 row's sequence (P5b D23) is emitted in a third encoding, Evex, and may name what only it has: a
// form of a VEX or EVEX row as it is (vrangeps, vpternlogd, vcmpps into k1), a step's write mask (k1, which
// the sequence defines before it reads it, and which no row boundary sees live: D26), and a constant
// broadcast from the function's pool to every lane (`{1to4}`, `{1to2}`), which takes no register. A form
// whose first operand is read and written (vpternlogd, vfixupimmps) is written as a legacy two-address one
// is: its destination, then the source its destination starts as, then the form's other operands.
//
// Beyond XMM arithmetic (P5b Task 23), a sequence may also move a lane or an access: General temporaries
// (G0, G1) and General operands (a splat's or a replace's scalar, an extract's result) for the forms of no
// XMM register (movzx, shr, or), which every encoding emits as they are; the access's memory operand (Mem: a
// vector load's, a lane load's or store's, which it may fault on, guard mode recording the site), a store
// step naming it first and defining nothing, so that a store's sequence has no result; an immediate computed
// from the instruction's lane (lane()); and a constant of the module's pool (pool(), P5b Decision D11). A
// VEX row's form (vpbroadcastb, vfmadd213ps) needs the Vex encoding, as an EVEX row's needs Evex
// (minimumEncodingOf()).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>

namespace isoline::compiler::x86_64
{

/// What one operand of a sequence step names.
enum class SequenceSlot : uint8_t
{
    Result,    ///< The operation's result.
    Operand0,  ///< Its first operand, the lowest on the stack.
    Operand1,  ///< Its second.
    Operand2,  ///< Its third (v128.bitselect's mask).
    Vector0,   ///< A temporary vector (a Float register of a V128's width).
    Vector1,   ///< @copydoc Vector0
    Vector2,   ///< @copydoc Vector0
    Vector3,   ///< @copydoc Vector0
    Vector4,   ///< @copydoc Vector0
    Vector5,   ///< @copydoc Vector0
    Vector6,   ///< @copydoc Vector0
    Vector7,   ///< @copydoc Vector0
    Vector8,   ///< @copydoc Vector0
    Vector9,   ///< @copydoc Vector0
    Vector10,  ///< @copydoc Vector0
    Vector11,  ///< @copydoc Vector0
    Vector12,  ///< @copydoc Vector0
    Vector13,  ///< @copydoc Vector0
    Vector14,  ///< @copydoc Vector0
    Vector15,  ///< @copydoc Vector0
    Vector16,  ///< @copydoc Vector0
    Vector17,  ///< @copydoc Vector0
    Vector18,  ///< @copydoc Vector0
    Vector19,  ///< @copydoc Vector0
    General0,  ///< A temporary General register.
    General1,  ///< @copydoc General0
    General2,  ///< @copydoc General0
    Immediate, ///< The step operand's value, as an immediate.
    Mask1,     ///< The opmask register k1: row scratch, an Immediate operand (D26).
    Constant,  ///< The step operand's value in the function's constant pool, broadcast to every lane.
    Memory,    ///< The access's memory operand: what a vector load reads, or a lane store writes.
    Lane,      ///< An immediate of the instruction's lane, by the step operand's LaneImmediate.
    /// An immediate of the operation's second operand, a constant its row's RhsConst32 pattern folds (a
    /// shift's count), masked by the step operand's value (Wasm's count modulo the lane's width).
    Count,
    /// An immediate the row's fusion pattern computes (P5b Decision D23): a bitwise tree's truth table, a
    /// rotate's count. A fusion row's Op0–Op2 are the pattern's operands too, not its root's.
    Fused,
};

/// The slots of an operation's operands, in their order.
inline constexpr auto SequenceOperandSlots =
    std::to_array({ SequenceSlot::Operand0, SequenceSlot::Operand1, SequenceSlot::Operand2 });

/// How many register slots a sequence has: every SequenceSlot before Immediate.
inline constexpr auto SequenceRegisterSlots = static_cast<std::size_t>(SequenceSlot::Immediate);
static_assert(std::to_underlying(SequenceSlot::Lane) < 32,
              "isWellFormed() keeps a bit per register slot and k1 in a uint32_t");

/// How a Lane operand's immediate is made of the instruction's lane l: ((l >> shift) & mask) × multiply +
/// add. pextrw's word of a byte lane is l >> 1, a byte's shift in that word (l & 1) × 8, a doubleword lane's
/// halves 2l and 2l + 1, insertps's lane l × 16.
struct LaneImmediate
{
    uint8_t shift = 0;    ///< How far the lane is shifted right first.
    uint8_t mask = 0xFF;  ///< What is kept of it then.
    uint8_t multiply = 1; ///< What that is multiplied by.
    uint8_t add = 0;      ///< What is added last.

    /// The immediate of lane @p lane.
    [[nodiscard]] constexpr int64_t of(uint8_t lane) const noexcept
    {
        auto const selected = (uint32_t { lane } >> uint32_t { shift }) & uint32_t { mask };
        auto const immediate = (selected * uint32_t { multiply }) + uint32_t { add };
        return int64_t { immediate };
    }

    /// Its packing in a SequenceOperand's value.
    [[nodiscard]] constexpr int64_t packed() const noexcept
    {
        return static_cast<int64_t>(uint32_t { shift } | (uint32_t { mask } << 8U)
                                    | (uint32_t { multiply } << 16U) | (uint32_t { add } << 24U));
    }

    /// The LaneImmediate @p value packs.
    [[nodiscard]] static constexpr LaneImmediate unpacked(int64_t value) noexcept
    {
        auto const bits = static_cast<uint32_t>(value);
        return LaneImmediate { .shift = static_cast<uint8_t>(bits),
                               .mask = static_cast<uint8_t>(bits >> 8U),
                               .multiply = static_cast<uint8_t>(bits >> 16U),
                               .add = static_cast<uint8_t>(bits >> 24U) };
    }
};

/// One operand of a sequence step.
struct SequenceOperand
{
    SequenceSlot slot = SequenceSlot::Immediate; ///< What it names.
    int64_t value = 0;                           ///< An Immediate's or a Constant's value.

    /// Whether both name alike.
    [[nodiscard]] constexpr bool operator==(SequenceOperand const&) const noexcept = default;
};

/// What a sequence step emits.
enum class SequenceStepKind : uint8_t
{
    Instruction, ///< Its form, of its operands.
    /// Its constant, 128 bits wide (constant the low half, high the high one), of the module's pool (P5b
    /// Decision D11), in its one operand, a temporary: the memory operand of every step that reads it where
    /// its form has a memory form (memoryFormOf()), and loaded into a register only for the others.
    Pool,
    /// The GF(2) matrix that shifts every byte as its constant (a ByteShift) names, by the operation's second
    /// operand, a constant its row's RhsConst32 pattern folds, modulo 8: byteShiftMatrixOf() in both
    /// quadwords, loaded from the module's pool as Pool's (gf2p8affineqb's, P5b Decision D29).
    ShiftMatrix,
    /// The mask its constant (a ShiftMask) names of the operation's constant count, as ShiftMatrix's count:
    /// shiftMaskOf() in both quadwords, loaded from the module's pool as Pool's.
    ShiftMask,
};

/// Which shift of every byte a ShiftMatrix step's matrix computes.
enum class ByteShift : uint8_t
{
    Left,          ///< i8x16.shl: each bit up by the count, zeros in.
    RightUnsigned, ///< i8x16.shr_u: each bit down by the count, zeros in.
    RightSigned,   ///< i8x16.shr_s: each bit down by the count, copies of the sign bit in.
};

/// The matrix gf2p8affineqb shifts every byte by with an immediate of 0, as @p shift names, by @p count
/// (0–7): bit i of a result byte is the parity of the matrix's byte 7 − i and the source byte (Intel SDM,
/// GF2P8AFFINEQB), so that byte selects the source bit the result bit takes. The identity, byte 7 − i bit i,
/// is 0x0102040810204080; a left shift moves its bytes down by the count (result bit i takes source bit
/// i − count), a right shift up (bit i + count), and the signed one sets bit 7 in the bytes whose result bit
/// is past the top (bit i + count > 7), so that it takes the sign bit.
/// @param shift The shift.
/// @param count Its count, taken modulo 8 (Wasm's count modulo a byte's width).
/// @return The matrix, one quadword.
[[nodiscard]] constexpr uint64_t byteShiftMatrixOf(ByteShift shift, uint64_t count) noexcept
{
    constexpr auto Identity = uint64_t { 0x0102'0408'1020'4080 };
    constexpr auto SignBits = uint64_t { 0x8080'8080'8080'8080 };
    auto const bits = 8U * (count & 7U);
    switch (shift)
    {
        case ByteShift::Left: return Identity >> bits;
        case ByteShift::RightUnsigned: return Identity << bits;
        case ByteShift::RightSigned: break;
    }
    return (Identity << bits) | (SignBits & ((uint64_t { 1 } << bits) - 1U));
}

/// Which mask of a constant count a ShiftMask step loads.
enum class ShiftMask : uint8_t
{
    BytesLeft,          ///< i8x16.shl's: in every byte the bits a left shift by the count keeps.
    BytesRightUnsigned, ///< i8x16.shr_u's: in every byte the bits a right shift by the count keeps.
    QuadwordSign,       ///< i64x2.shr_s's: each quadword's sign bit shifted right by the count.
};

/// The quadword of the mask @p mask names, of the count @p count: a byte shift's bits that stay in their byte
/// after a word shift by the count (count modulo 8), or the sign bit of a quadword after a logical shift
/// right by it (count modulo 64), which i64x2.shr_s flips and subtracts.
/// @param mask The mask.
/// @param count The shift's count, taken modulo its lane's width.
/// @return The mask, one quadword.
[[nodiscard]] constexpr uint64_t shiftMaskOf(ShiftMask mask, uint64_t count) noexcept
{
    constexpr auto EveryByte = uint64_t { 0x0101'0101'0101'0101 };
    constexpr auto Byte = uint64_t { 0xFF };
    constexpr auto Sign = uint64_t { 0x8000'0000'0000'0000 };
    switch (mask)
    {
        case ShiftMask::BytesLeft: return EveryByte * ((Byte << (count & 7U)) & Byte);
        case ShiftMask::BytesRightUnsigned: return EveryByte * (Byte >> (count & 7U));
        case ShiftMask::QuadwordSign: break;
    }
    return Sign >> (count & 63U);
}

/// The most operands a sequence step has: a destination, the source a two-address form's destination starts
/// as, two sources and an immediate (vpternlogd's).
inline constexpr auto MaximumSequenceOperands = std::size_t { 5 };

/// One step of a sequence.
struct SequenceStep
{
    SequenceStepKind kind = SequenceStepKind::Instruction;            ///< What it emits.
    Mnemonic form = Mnemonic::Ud2;                                    ///< Its legacy SSE form.
    std::array<SequenceOperand, MaximumSequenceOperands> operands {}; ///< The first count used.
    uint8_t count = 0;                                                ///< How many operands.
    uint64_t constant = 0;    ///< A pool constant's low half; a ShiftMatrix step's ByteShift.
    uint64_t high = 0;        ///< A pool constant's high half; constant is its low one.
    Opmask mask = Opmask::K0; ///< Its instance's write mask (an Evex sequence's); k0 for none.
};

/// The most steps a sequence has.
inline constexpr auto MaximumSequenceSteps = std::size_t { 20 };

/// How a sequence's XMM steps are encoded.
enum class VectorEncoding : uint8_t
{
    Legacy, ///< Legacy SSE: a two-address form after a copy of its first source.
    Vex,    ///< VEX, three-address (D10: every XMM row's form under AVX).
    /// AVX-512 (D23): a legacy form's VEX form, a VEX or EVEX row's form as it is, a two-address one after a
    /// copy; with write masks and broadcast constants. The encoder takes VEX for an instance that asks
    /// nothing of EVEX and names no register past xmm15 (D24).
    Evex,
};

/// A Count operand's value: the mask of its count in the low byte, what is added to the masked count in
/// the byte above.
[[nodiscard]] constexpr int64_t countOperandOf(uint8_t mask, uint8_t add) noexcept
{
    return int64_t { mask } | (int64_t { add } << 8U);
}

/// The immediate a Count operand of value @p value makes of the constant count @p count: the count masked,
/// plus what the operand adds (countOperandOf()).
[[nodiscard]] constexpr uint64_t countImmediateOf(int64_t value, uint64_t count) noexcept
{
    auto const packed = static_cast<uint64_t>(value);
    return (count & (packed & 0xFFU)) + ((packed >> 8U) & 0xFFU);
}

/// The spelling of VectorSequences.def's steps.
namespace sequences
{
    using enum Mnemonic;

    inline constexpr auto Res = SequenceOperand { .slot = SequenceSlot::Result };   ///< The result.
    inline constexpr auto Op0 = SequenceOperand { .slot = SequenceSlot::Operand0 }; ///< The first operand.
    inline constexpr auto Op1 = SequenceOperand { .slot = SequenceSlot::Operand1 }; ///< The second operand.
    inline constexpr auto Op2 = SequenceOperand { .slot = SequenceSlot::Operand2 }; ///< The third operand.
    inline constexpr auto K1 = SequenceOperand { .slot = SequenceSlot::Mask1 };     ///< The opmask k1.
    inline constexpr auto V0 = SequenceOperand { .slot = SequenceSlot::Vector0 };   ///< A temporary vector.
    inline constexpr auto V1 = SequenceOperand { .slot = SequenceSlot::Vector1 };   ///< @copydoc V0
    inline constexpr auto V2 = SequenceOperand { .slot = SequenceSlot::Vector2 };   ///< @copydoc V0
    inline constexpr auto V3 = SequenceOperand { .slot = SequenceSlot::Vector3 };   ///< @copydoc V0
    inline constexpr auto V4 = SequenceOperand { .slot = SequenceSlot::Vector4 };   ///< @copydoc V0
    inline constexpr auto V5 = SequenceOperand { .slot = SequenceSlot::Vector5 };   ///< @copydoc V0
    inline constexpr auto V6 = SequenceOperand { .slot = SequenceSlot::Vector6 };   ///< @copydoc V0
    inline constexpr auto V7 = SequenceOperand { .slot = SequenceSlot::Vector7 };   ///< @copydoc V0
    inline constexpr auto V8 = SequenceOperand { .slot = SequenceSlot::Vector8 };   ///< @copydoc V0
    inline constexpr auto V9 = SequenceOperand { .slot = SequenceSlot::Vector9 };   ///< @copydoc V0
    inline constexpr auto V10 = SequenceOperand { .slot = SequenceSlot::Vector10 }; ///< @copydoc V0
    inline constexpr auto V11 = SequenceOperand { .slot = SequenceSlot::Vector11 }; ///< @copydoc V0
    inline constexpr auto V12 = SequenceOperand { .slot = SequenceSlot::Vector12 }; ///< @copydoc V0
    inline constexpr auto V13 = SequenceOperand { .slot = SequenceSlot::Vector13 }; ///< @copydoc V0
    inline constexpr auto V14 = SequenceOperand { .slot = SequenceSlot::Vector14 }; ///< @copydoc V0
    inline constexpr auto V15 = SequenceOperand { .slot = SequenceSlot::Vector15 }; ///< @copydoc V0
    inline constexpr auto V16 = SequenceOperand { .slot = SequenceSlot::Vector16 }; ///< @copydoc V0
    inline constexpr auto V17 = SequenceOperand { .slot = SequenceSlot::Vector17 }; ///< @copydoc V0
    inline constexpr auto V18 = SequenceOperand { .slot = SequenceSlot::Vector18 }; ///< @copydoc V0
    inline constexpr auto V19 = SequenceOperand { .slot = SequenceSlot::Vector19 }; ///< @copydoc V0
    inline constexpr auto G0 = SequenceOperand { .slot = SequenceSlot::General0 };  ///< A temporary General.
    inline constexpr auto G1 = SequenceOperand { .slot = SequenceSlot::General1 };  ///< @copydoc G0
    inline constexpr auto G2 = SequenceOperand { .slot = SequenceSlot::General2 };  ///< @copydoc G0
    inline constexpr auto Mem = SequenceOperand { .slot = SequenceSlot::Memory };   ///< The access.

    /// The immediate ((lane >> @p shift) & @p mask) × @p multiply + @p add of the instruction's lane
    /// (LaneImmediate); lane() the lane itself.
    constexpr SequenceOperand lane(uint8_t shift = 0,
                                   uint8_t mask = 0xFF,
                                   uint8_t multiply = 1,
                                   uint8_t add = 0) noexcept
    {
        return SequenceOperand {
            .slot = SequenceSlot::Lane,
            .value = LaneImmediate { .shift = shift, .mask = mask, .multiply = multiply, .add = add }.packed()
        };
    }

    /// The immediate @p value.
    constexpr SequenceOperand imm(int64_t value) noexcept
    {
        return SequenceOperand { .slot = SequenceSlot::Immediate, .value = value };
    }

    /// The constant @p value in the function's pool, broadcast to every lane of its row's element (an Evex
    /// sequence's `{1to4}` or `{1to2}` memory operand).
    constexpr SequenceOperand broadcast(uint64_t value) noexcept
    {
        return SequenceOperand { .slot = SequenceSlot::Constant, .value = static_cast<int64_t>(value) };
    }

    /// The immediate of the operation's second operand, a constant, and @p mask (a shift's count modulo its
    /// lane's width), plus @p add (i8x16.shr_s's word shift by 8 more): countOperandOf() packs both.
    constexpr SequenceOperand count(uint8_t mask, uint8_t add = 0) noexcept
    {
        return SequenceOperand { .slot = SequenceSlot::Count, .value = countOperandOf(mask, add) };
    }

    /// The immediate the row's fusion pattern computes (SequenceSlot::Fused).
    inline constexpr auto Fused = SequenceOperand { .slot = SequenceSlot::Fused };

    /// A ShiftMatrix step: the matrix of @p shift by the operation's constant count in the temporary
    /// @p destination.
    constexpr SequenceStep shiftMatrix(SequenceOperand destination, ByteShift shift) noexcept
    {
        return SequenceStep { .kind = SequenceStepKind::ShiftMatrix,
                              .operands = { destination },
                              .count = 1,
                              .constant = std::to_underlying(shift) };
    }

    /// A ShiftMask step: the mask @p mask names of the operation's constant count in the temporary
    /// @p destination.
    constexpr SequenceStep shiftMask(SequenceOperand destination, ShiftMask mask) noexcept
    {
        return SequenceStep { .kind = SequenceStepKind::ShiftMask,
                              .operands = { destination },
                              .count = 1,
                              .constant = std::to_underlying(mask) };
    }

    /// @p instruction with k1 as its write mask, merging: the lanes k1 leaves clear keep its destination's.
    constexpr SequenceStep masked(SequenceStep instruction) noexcept
    {
        instruction.mask = Opmask::K1;
        return instruction;
    }

    /// An instruction step: @p form of @p operands, three-address, its destination first.
    constexpr SequenceStep step(Mnemonic form, std::initializer_list<SequenceOperand> operands) noexcept
    {
        auto result = SequenceStep { .form = form, .count = static_cast<uint8_t>(operands.size()) };
        std::ranges::copy(operands, result.operands.begin());
        return result;
    }

    /// A Pool step: the 128-bit constant of halves @p low and @p high, from the module's pool, in the
    /// temporary @p destination.
    constexpr SequenceStep pool(SequenceOperand destination, uint64_t low, uint64_t high) noexcept
    {
        return SequenceStep { .kind = SequenceStepKind::Pool,
                              .operands = { destination },
                              .count = 1,
                              .constant = low,
                              .high = high };
    }

    /// pool() of @p value in both quadword lanes.
    constexpr SequenceStep splat64(SequenceOperand destination, uint64_t value) noexcept
    {
        return pool(destination, value, value);
    }

    /// pool() of @p value in every doubleword lane.
    constexpr SequenceStep splat32(SequenceOperand destination, uint32_t value) noexcept
    {
        constexpr auto EveryDoubleword = uint64_t { 0x0000'0001'0000'0001 };
        return splat64(destination, EveryDoubleword * value);
    }

    /// pool() of @p value in every byte.
    constexpr SequenceStep poolBytes(SequenceOperand destination, uint8_t value) noexcept
    {
        constexpr auto EveryByte = uint64_t { 0x0101'0101'0101'0101 };
        return pool(destination, EveryByte * value, EveryByte * value);
    }

    /// pool() of @p value in every 16-bit lane.
    constexpr SequenceStep poolWords(SequenceOperand destination, uint16_t value) noexcept
    {
        constexpr auto EveryWord = uint64_t { 0x0001'0001'0001'0001 };
        return pool(destination, EveryWord * value, EveryWord * value);
    }
} // namespace sequences

/// A vector sequence: one enumerator per row of VectorSequences.def, in its order.
enum class VectorSequence : uint16_t
{
#define ISOLINE_X86_64_VECTOR_SEQUENCE(name, ...) name,
#include <isoline/compiler/x86_64/VectorSequences.def>
#undef ISOLINE_X86_64_VECTOR_SEQUENCE
};

/// One row of VectorSequences.def.
struct VectorSequenceRow
{
    VectorSequence sequence;                                 ///< The sequence; equal to the row's index.
    std::array<SequenceStep, MaximumSequenceSteps> steps {}; ///< The first count used.
    uint8_t count = 0;                                       ///< How many steps.
};

/// The row of @p name of @p steps.
constexpr VectorSequenceRow sequenceOf(VectorSequence name,
                                       std::initializer_list<SequenceStep> steps) noexcept
{
    auto row = VectorSequenceRow { .sequence = name, .count = static_cast<uint8_t>(steps.size()) };
    std::ranges::copy(steps, row.steps.begin());
    return row;
}

/// Every vector sequence, in VectorSequence order.
inline constexpr auto VectorSequenceTable = [] {
    using namespace sequences;
    return std::to_array<VectorSequenceRow>({
#define ISOLINE_X86_64_VECTOR_SEQUENCE(name, ...) sequenceOf(VectorSequence::name, { __VA_ARGS__ }),
#include <isoline/compiler/x86_64/VectorSequences.def>
#undef ISOLINE_X86_64_VECTOR_SEQUENCE
    });
}();

/// The last VectorSequence enumerator.
inline constexpr auto LastVectorSequence = static_cast<VectorSequence>(VectorSequenceTable.size() - 1);

/// A legacy SSE form and its VEX form, of the same operation on the same operands, three-address.
struct VexFormRow
{
    Mnemonic legacy; ///< The legacy SSE form.
    Mnemonic vex;    ///< Its VEX form.
};

/// The VEX form of every legacy SSE form a sequence names, of the splats' moves and shuffle, of the vector
/// moves, spills and reloads (D10), and of what the shuffles and the lanes emit (P5b Task 23).
inline constexpr auto VexFormTable = [] {
    using enum Mnemonic;
    return std::to_array<VexFormRow>({
        { MovapsRR, VmovapsRR },
        { MovapsRM, VmovapsRM },
        { MovapsMR, VmovapsMR },
        { MovupsRM, VmovupsRM },
        { MovupsMR, VmovupsMR },
        { MovdquRM, VmovdquRM },
        { MovdquMR, VmovdquMR },
        { MovdqaRR, VmovdqaRR },
        { MovdqaRM, VmovdqaRM },
        { MovdqaMR, VmovdqaMR },
        { MovdXR, VmovdXR },
        { MovqXR, VmovqXR },
        { PshufdRRI, VpshufdRRI },
        { AddpsRR, VaddpsRRR },
        { SubpsRR, VsubpsRRR },
        { MulpsRR, VmulpsRRR },
        { DivpsRR, VdivpsRRR },
        { MinpsRR, VminpsRRR },
        { MaxpsRR, VmaxpsRRR },
        { SqrtpsRR, VsqrtpsRR },
        { CmppsRRI, VcmppsRRRI },
        { RoundpsRRI, VroundpsRRI },
        { AddpdRR, VaddpdRRR },
        { SubpdRR, VsubpdRRR },
        { MulpdRR, VmulpdRRR },
        { DivpdRR, VdivpdRRR },
        { MinpdRR, VminpdRRR },
        { MaxpdRR, VmaxpdRRR },
        { SqrtpdRR, VsqrtpdRR },
        { CmppdRRI, VcmppdRRRI },
        { RoundpdRRI, VroundpdRRI },
        { AndpsRR, VandpsRRR },
        { AndnpsRR, VandnpsRRR },
        { OrpsRR, VorpsRRR },
        { XorpsRR, VxorpsRRR },
        { PcmpeqdRR, VpcmpeqdRRR },
        { PsrldRI, VpsrldRRI },
        { PslldRI, VpslldRRI },
        { PsrlqRI, VpsrlqRRI },
        { PsllqRI, VpsllqRRI },
        { PsradRI, VpsradRRI },
        { PandRR, VpandRRR },
        { PxorRR, VpxorRRR },
        { PandnRR, VpandnRRR },
        { PorRR, VporRRR },
        { PadddRR, VpadddRRR },
        { PsubdRR, VpsubdRRR },
        { PmaxsdRR, VpmaxsdRRR },
        { ShufpsRRI, VshufpsRRRI },
        { UnpcklpsRR, VunpcklpsRRR },
        { Cvtdq2psRR, Vcvtdq2psRR },
        { Cvttps2dqRR, Vcvttps2dqRR },
        { Cvtdq2pdRR, Vcvtdq2pdRR },
        { Cvttpd2dqRR, Vcvttpd2dqRR },
        { Cvtps2pdRR, Vcvtps2pdRR },
        { Cvtpd2psRR, Vcvtpd2psRR },
        // The integer sequences' (P5b Task 21).
        { MovmskpdRR, VmovmskpdRR },
        { MovmskpsRR, VmovmskpsRR },
        { PabsbRR, VpabsbRR },
        { PabsdRR, VpabsdRR },
        { PabswRR, VpabswRR },
        { PackssdwRR, VpackssdwRRR },
        { PacksswbRR, VpacksswbRRR },
        { PackusdwRR, VpackusdwRRR },
        { PackuswbRR, VpackuswbRRR },
        { PaddbRR, VpaddbRRR },
        { PaddqRR, VpaddqRRR },
        { PaddsbRR, VpaddsbRRR },
        { PaddswRR, VpaddswRRR },
        { PaddusbRR, VpaddusbRRR },
        { PadduswRR, VpadduswRRR },
        { PaddwRR, VpaddwRRR },
        { PavgbRR, VpavgbRRR },
        { PavgwRR, VpavgwRRR },
        { PcmpeqbRR, VpcmpeqbRRR },
        { PcmpeqqRR, VpcmpeqqRRR },
        { PcmpeqwRR, VpcmpeqwRRR },
        { PcmpgtbRR, VpcmpgtbRRR },
        { PcmpgtdRR, VpcmpgtdRRR },
        { PcmpgtqRR, VpcmpgtqRRR },
        { PcmpgtwRR, VpcmpgtwRRR },
        { PmaddubswRR, VpmaddubswRRR },
        { PmaddwdRR, VpmaddwdRRR },
        { PmaxsbRR, VpmaxsbRRR },
        { PmaxswRR, VpmaxswRRR },
        { PmaxubRR, VpmaxubRRR },
        { PmaxudRR, VpmaxudRRR },
        { PmaxuwRR, VpmaxuwRRR },
        { PminsbRR, VpminsbRRR },
        { PminsdRR, VpminsdRRR },
        { PminswRR, VpminswRRR },
        { PminubRR, VpminubRRR },
        { PminudRR, VpminudRRR },
        { PminuwRR, VpminuwRRR },
        { PmovmskbRR, VpmovmskbRR },
        { PmovsxbwRR, VpmovsxbwRR },
        { PmovsxdqRR, VpmovsxdqRR },
        { PmovsxwdRR, VpmovsxwdRR },
        { PmovzxbwRR, VpmovzxbwRR },
        { PmovzxdqRR, VpmovzxdqRR },
        { PmovzxwdRR, VpmovzxwdRR },
        { PmuldqRR, VpmuldqRRR },
        { PmulhrswRR, VpmulhrswRRR },
        { PmulhuwRR, VpmulhuwRRR },
        { PmulhwRR, VpmulhwRRR },
        { PmulldRR, VpmulldRRR },
        { PmullwRR, VpmullwRRR },
        { PmuludqRR, VpmuludqRRR },
        { PshufbRR, VpshufbRRR },
        { PshuflwRRI, VpshuflwRRI },
        { PslldRR, VpslldRRR },
        { PsllqRR, VpsllqRRR },
        { PsllwRI, VpsllwRRI },
        { PsllwRR, VpsllwRRR },
        { PsradRR, VpsradRRR },
        { PsrawRI, VpsrawRRI },
        { PsrawRR, VpsrawRRR },
        { PsrldRR, VpsrldRRR },
        { PsrlqRR, VpsrlqRRR },
        { PsrlwRI, VpsrlwRRI },
        { PsrlwRR, VpsrlwRRR },
        { PsubbRR, VpsubbRRR },
        { PsubqRR, VpsubqRRR },
        { PsubsbRR, VpsubsbRRR },
        { PsubswRR, VpsubswRRR },
        { PsubusbRR, VpsubusbRRR },
        { PsubuswRR, VpsubuswRRR },
        { PsubwRR, VpsubwRRR },
        { PunpckhbwRR, VpunpckhbwRRR },
        { PunpckhdqRR, VpunpckhdqRRR },
        { PunpckhwdRR, VpunpckhwdRRR },
        { PunpcklbwRR, VpunpcklbwRRR },
        { PunpckldqRR, VpunpckldqRRR },
        { PunpcklqdqRR, VpunpcklqdqRRR },
        { PunpcklwdRR, VpunpcklwdRRR },
        // P5b Task 23: vector memory, lanes, shuffles and relaxed SIMD.
        { MovdXM, VmovdXM },
        { MovqXM, VmovqXM },
        { MovdMX, VmovdMX },
        { MovqMX, VmovqMX },
        { MovdRX, VmovdRX },
        { MovqRX, VmovqRX },
        { MovddupRM, VmovddupRM },
        { MovlpsRM, VmovlpsRRM },
        { MovhpsRM, VmovhpsRRM },
        { MovlpsMR, VmovlpsMR },
        { MovhpsMR, VmovhpsMR },
        { MovssRR, VmovssRRR },
        { MovsdRR, VmovsdRRR },
        { PmovsxbwRM, VpmovsxbwRM },
        { PmovsxwdRM, VpmovsxwdRM },
        { PmovsxdqRM, VpmovsxdqRM },
        { PmovzxbwRM, VpmovzxbwRM },
        { PmovzxwdRM, VpmovzxwdRM },
        { PmovzxdqRM, VpmovzxdqRM },
        { PunpckhqdqRR, VpunpckhqdqRRR },
        { PshufhwRRI, VpshufhwRRI },
        { PalignrRRI, VpalignrRRRI },
        { PblendwRRI, VpblendwRRRI },
        { PsrldqRI, VpsrldqRRI },
        { PslldqRI, VpslldqRRI },
        { PinsrbRRI, VpinsrbRRRI },
        { PinsrbRMI, VpinsrbRRMI },
        { PinsrwRRI, VpinsrwRRRI },
        { PinsrwRMI, VpinsrwRRMI },
        { PinsrdRRI, VpinsrdRRRI },
        { PinsrdRMI, VpinsrdRRMI },
        { PinsrqRRI, VpinsrqRRRI },
        { PinsrqRMI, VpinsrqRRMI },
        { PextrbRRI, VpextrbRRI },
        { PextrbMRI, VpextrbMRI },
        { PextrwRRI, VpextrwRRI },
        { PextrwMRI, VpextrwMRI },
        { PextrdRRI, VpextrdRRI },
        { PextrdMRI, VpextrdMRI },
        { PextrqRRI, VpextrqRRI },
        { PextrqMRI, VpextrqMRI },
        { InsertpsRRI, VinsertpsRRRI },
        { UnpcklpdRR, VunpcklpdRRR },
        { ShufpdRRI, VshufpdRRRI },
        // Scalar float arithmetic (#386): a register or memory second source, the destination its own.
        { AddssRR, VaddssRRR },
        { AddssRM, VaddssRRM },
        { AddsdRR, VaddsdRRR },
        { AddsdRM, VaddsdRRM },
        { SubssRR, VsubssRRR },
        { SubssRM, VsubssRRM },
        { SubsdRR, VsubsdRRR },
        { SubsdRM, VsubsdRRM },
        { MulssRR, VmulssRRR },
        { MulssRM, VmulssRRM },
        { MulsdRR, VmulsdRRR },
        { MulsdRM, VmulsdRRM },
        { DivssRR, VdivssRRR },
        { DivssRM, VdivssRRM },
        { DivsdRR, VdivsdRRR },
        { DivsdRM, VdivsdRRM },
    });
}();

/// The VEX form of @p legacy; none for a form of no XMM register (mov of a General register).
[[nodiscard]] constexpr std::optional<Mnemonic> vexFormOf(Mnemonic legacy) noexcept
{
    auto const found = std::ranges::find(VexFormTable, legacy, &VexFormRow::legacy);
    if (found == VexFormTable.end())
        return std::nullopt;
    return found->vex;
}

/// The VEX form of @p legacy where it takes the same operands, kind for kind and role for role: a move, a
/// load, a store, a shuffle by an immediate or a unary conversion, which an Assembler of VectorEncoding::Vex
/// emits in its place; none for a two-address form, whose VEX form takes an operand more.
[[nodiscard]] constexpr std::optional<Mnemonic> sameShapeVexFormOf(Mnemonic legacy) noexcept
{
    auto const vex = vexFormOf(legacy);
    if (!vex)
        return std::nullopt;
    auto const& from = encodingRow(legacy).slots;
    auto const& to = encodingRow(*vex).slots;
    auto const sameSlot = [](OperandSlot const& a, OperandSlot const& b) {
        return a.kind == b.kind && a.role == b.role && a.placement == b.placement;
    };
    if (from.size() != to.size() || !std::ranges::equal(from, to, sameSlot))
        return std::nullopt;
    return vex;
}

/// A V128 constant an instruction of a register with itself makes, whatever the register held: no pool entry
/// (P5b Decision D11).
struct VectorIdiomRow
{
    uint64_t low;  ///< The constant's low 64 bits.
    uint64_t high; ///< Its high 64 bits.
    Mnemonic form; ///< The instruction's legacy form, of the register twice (its VEX form thrice).
};

/// Every constant an idiom makes: zero (pxor) and all ones (pcmpeqd).
inline constexpr auto VectorIdiomTable = std::to_array<VectorIdiomRow>({
    { .low = 0, .high = 0, .form = Mnemonic::PxorRR },
    { .low = ~uint64_t { 0 }, .high = ~uint64_t { 0 }, .form = Mnemonic::PcmpeqdRR },
});

/// The idiom of the constant of halves @p low and @p high; none for a constant of the pool.
[[nodiscard]] constexpr std::optional<Mnemonic> vectorIdiomOf(uint64_t low, uint64_t high) noexcept
{
    auto const found = std::ranges::find_if(
        VectorIdiomTable, [&](VectorIdiomRow const& row) { return row.low == low && row.high == high; });
    if (found == VectorIdiomTable.end())
        return std::nullopt;
    return found->form;
}

static_assert(std::ranges::all_of(VectorIdiomTable,
                                  [](VectorIdiomRow const& row) { return vexFormOf(row.form).has_value(); }),
              "VectorIdiomTable's forms must have a VEX form");

/// One way of encoding XMM instructions, and the CPU features it needs.
struct VectorEncodingRow
{
    VectorEncoding encoding;          ///< The encoding; equal to the row's index.
    machine::CpuFeatures requirement; ///< The features it needs, all of them.
};

/// Every VectorEncoding, in its order: the last whose requirement the target has is its encoding (D10: VEX
/// wherever AVX is; D23: Evex wherever AVX-512 F and VL are, whose moves and legacy forms are VEX's).
inline constexpr auto VectorEncodingTable = std::to_array<VectorEncodingRow>({
    { .encoding = VectorEncoding::Legacy, .requirement = machine::CpuFeatures {} },
    { .encoding = VectorEncoding::Vex,
      .requirement = machine::CpuFeatures {}.with(machine::CpuFeature::Avx) },
    { .encoding = VectorEncoding::Evex,
      .requirement =
          machine::CpuFeatures {}.with(machine::CpuFeature::Avx512F).with(machine::CpuFeature::Avx512Vl) },
});

/// The last VectorEncoding enumerator.
inline constexpr auto LastVectorEncoding = VectorEncoding::Evex;

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, VectorEncodingTable.size()))
            if (static_cast<std::size_t>(VectorEncodingTable[index].encoding) != index)
                return false;
        return VectorEncodingTable.size() == static_cast<std::size_t>(LastVectorEncoding) + 1;
    }(),
    "VectorEncodingTable must hold one row per VectorEncoding, at the index of its enumerator");

/// The encoding of the XMM instructions of code for @p features: the last VectorEncodingTable row they have.
[[nodiscard]] constexpr VectorEncoding vectorEncodingFor(machine::CpuFeatures features) noexcept
{
    auto encoding = VectorEncoding::Legacy;
    for (auto const& row: VectorEncodingTable)
        if (features.containsAll(row.requirement))
            encoding = row.encoding;
    return encoding;
}

/// Whether @p form is a VEX or EVEX row's: what a Legacy sequence never names (VEX's forms need the Vex
/// encoding, EVEX's the Evex one).
[[nodiscard]] constexpr bool isVexOrEvexForm(Mnemonic form) noexcept
{
    auto const kind = prefixRow(encodingRow(form).prefix).kind;
    return kind == PrefixKind::Vex || kind == PrefixKind::Evex;
}

/// Whether @p form is a General one: of no XMM register and no VEX or EVEX prefix (movzx, shr, or, a mov to
/// memory), which every encoding emits as it is.
[[nodiscard]] constexpr bool isGeneralForm(Mnemonic form) noexcept
{
    auto const& row = encodingRow(form);
    return !isVexOrEvexForm(form) && std::ranges::none_of(row.slots, [](OperandSlot const& slot) {
        return slot.kind == OperandKind::Vector;
    });
}

/// The form a step of @p form is emitted as in @p encoding: a General form as it is in every encoding;
/// otherwise itself in Legacy, a VEX row's form as it is in Vex and Evex and an EVEX row's in Evex, and a
/// legacy one's VEX form (VexFormTable) in both. None where it has none.
[[nodiscard]] constexpr std::optional<Mnemonic> encodedFormOf(Mnemonic form, VectorEncoding encoding) noexcept
{
    if (isGeneralForm(form))
        return form;
    auto const prefix = prefixRow(encodingRow(form).prefix).kind;
    switch (encoding)
    {
        case VectorEncoding::Legacy: return form;
        case VectorEncoding::Vex:
            if (prefix == PrefixKind::Vex)
                return form;
            return prefix == PrefixKind::Evex ? std::nullopt : vexFormOf(form);
        case VectorEncoding::Evex: break;
    }
    return isVexOrEvexForm(form) ? std::optional { form } : vexFormOf(form);
}

/// The explicit operands of @p row: those encode() takes, in its form's order.
[[nodiscard]] constexpr std::size_t explicitOperandsOf(EncodingRow const& row) noexcept
{
    return static_cast<std::size_t>(
        std::ranges::count(row.slots, Placement::Explicit, &OperandSlot::placement));
}

/// Whether @p row is a two-address form: its first operand read and written.
[[nodiscard]] constexpr bool isTwoAddress(EncodingRow const& row) noexcept
{
    return !row.slots.empty() && row.slots.front().role == machine::OperandRole::UseDef;
}

/// Whether @p kind is an immediate's.
[[nodiscard]] constexpr bool isImmediateKind(OperandKind kind) noexcept
{
    switch (kind)
    {
        case OperandKind::Signed8:
        case OperandKind::Unsigned8:
        case OperandKind::Signed32:
        case OperandKind::Unsigned32:
        case OperandKind::Rounding:
        case OperandKind::Predicate:
        case OperandKind::VexPredicate: return true;
        default: return false;
    }
}

/// Whether @p kind is a General register's, of any width.
[[nodiscard]] constexpr bool isGeneralKind(OperandKind kind) noexcept
{
    return kind == OperandKind::General8 || kind == OperandKind::General16 || kind == OperandKind::General32
           || kind == OperandKind::General64;
}

/// Whether @p operand is one an immediate slot takes: an immediate, one of the instruction's lane, one of
/// its constant count, or one its fusion pattern computes.
[[nodiscard]] constexpr bool isImmediateOperand(SequenceOperand const& operand) noexcept
{
    return operand.slot == SequenceSlot::Immediate || operand.slot == SequenceSlot::Lane
           || operand.slot == SequenceSlot::Count || operand.slot == SequenceSlot::Fused;
}

/// The least encoding @p row may be emitted in: Evex where it names what only Evex emits (an EVEX row's form,
/// a write mask, a broadcast constant: an AVX-512 row's sequence, D23); Vex where it names a VEX row's form
/// as it is (vpbroadcastb, vfmadd213ps); Legacy otherwise.
[[nodiscard]] constexpr VectorEncoding minimumEncodingOf(VectorSequenceRow const& row) noexcept
{
    auto encoding = VectorEncoding::Legacy;
    for (auto const& step: std::span { row.steps.data(), row.count })
    {
        if (step.kind != SequenceStepKind::Instruction)
            continue;
        auto const prefix = prefixRow(encodingRow(step.form).prefix).kind;
        if (prefix == PrefixKind::Evex || step.mask != Opmask::K0
            || std::ranges::contains(std::span { step.operands.data(), step.count },
                                     SequenceSlot::Constant,
                                     &SequenceOperand::slot))
            return VectorEncoding::Evex;
        if (prefix == PrefixKind::Vex)
            encoding = VectorEncoding::Vex;
    }
    return encoding;
}

/// Whether @p row may be emitted in @p encoding: one at least its minimumEncodingOf().
[[nodiscard]] constexpr bool isEmittableIn(VectorSequenceRow const& row, VectorEncoding encoding) noexcept
{
    return std::to_underlying(minimumEncodingOf(row)) <= std::to_underlying(encoding);
}

/// What a sequence's steps have defined so far, as isWellFormed() checks them in order: a bit per register
/// slot and one for k1, the operands defined from the start, and of the defined slots those that hold a
/// General value. An operand's class is the instruction's, which no step tells: either kind takes one.
class SequenceDefinitions
{
  public:
    /// Whether @p slot holds a value yet.
    [[nodiscard]] constexpr bool definedAt(SequenceSlot slot) const noexcept
    {
        return (_defined & bitOf(slot)) != 0;
    }

    /// Defines @p destination, by a written slot of @p kind: a register slot, no operand, not defined
    /// before; a General temporary only by a General kind, an XMM one only by Vector.
    /// @return Whether it may be.
    [[nodiscard]] constexpr bool define(SequenceOperand const& destination, OperandKind kind) noexcept
    {
        if (!isRegister(destination.slot) || isOperand(destination.slot) || definedAt(destination.slot))
            return false;
        auto const general = isGeneralKind(kind);
        if (!general && kind != OperandKind::Vector)
            return false;
        if (isGeneralTemporary(destination.slot) != general && destination.slot != SequenceSlot::Result)
            return false;
        _defined |= bitOf(destination.slot);
        if (general)
            _general |= bitOf(destination.slot);
        return true;
    }

    /// Writes k1 by @p destination: k1, not written before.
    /// @return Whether it may be.
    [[nodiscard]] constexpr bool defineMask(SequenceOperand const& destination) noexcept
    {
        if (destination.slot != SequenceSlot::Mask1 || definedAt(SequenceSlot::Mask1))
            return false;
        _defined |= bitOf(SequenceSlot::Mask1);
        return true;
    }

    /// Whether @p operand is a source @p slot of @p encoded takes: a defined register of the slot's kind (an
    /// operand of either), k1 once written, an immediate or a lane's, a broadcast of a memory operand that
    /// broadcasts, the access where it is memory any address may be.
    [[nodiscard]] constexpr bool takes(OperandSlot const& slot,
                                       SequenceOperand const& operand,
                                       EncodingRow const& encoded) const noexcept
    {
        if (slot.role != machine::OperandRole::Use)
            return false;
        switch (operand.slot)
        {
            case SequenceSlot::Immediate:
            case SequenceSlot::Lane:
            case SequenceSlot::Count:
            case SequenceSlot::Fused: return isImmediateKind(slot.kind);
            case SequenceSlot::Mask1:
                return slot.kind == OperandKind::Opmask && definedAt(SequenceSlot::Mask1);
            case SequenceSlot::Constant:
                return isMemoryKind(slot.kind) && encoded.evex.broadcast != EvexBroadcast::None;
            case SequenceSlot::Memory: return isAccessKind(slot.kind);
            default: break;
        }
        if (!definedAt(operand.slot))
            return false;
        if (isOperand(operand.slot))
            return slot.kind == OperandKind::Vector || isGeneralKind(slot.kind);
        auto const general = (_general & bitOf(operand.slot)) != 0;
        return general ? isGeneralKind(slot.kind) : slot.kind == OperandKind::Vector;
    }

    /// Whether @p slot is a register's: every slot before Immediate.
    [[nodiscard]] static constexpr bool isRegister(SequenceSlot slot) noexcept
    {
        return std::to_underlying(slot) < SequenceRegisterSlots;
    }

    /// Whether @p kind is a memory operand's an access takes: any but an aligned one's and lea's.
    [[nodiscard]] static constexpr bool isAccessKind(OperandKind kind) noexcept
    {
        return isMemoryKind(kind) && kind != OperandKind::Memory128Aligned && kind != OperandKind::Address;
    }

  private:
    [[nodiscard]] static constexpr uint32_t bitOf(SequenceSlot slot) noexcept
    {
        return uint32_t { 1 } << std::to_underlying(slot);
    }

    [[nodiscard]] static constexpr bool isOperand(SequenceSlot slot) noexcept
    {
        return slot == SequenceSlot::Operand0 || slot == SequenceSlot::Operand1
               || slot == SequenceSlot::Operand2;
    }

    [[nodiscard]] static constexpr bool isGeneralTemporary(SequenceSlot slot) noexcept
    {
        return slot == SequenceSlot::General0 || slot == SequenceSlot::General1
               || slot == SequenceSlot::General2;
    }

    uint32_t _defined =
        bitOf(SequenceSlot::Operand0) | bitOf(SequenceSlot::Operand1) | bitOf(SequenceSlot::Operand2);
    uint32_t _general = 0; ///< The defined slots that hold a General value.
};

/// Whether the pool or shift-matrix @p step is well formed after @p definitions, which it extends: its one
/// operand a temporary vector no step defined before, and no write mask.
[[nodiscard]] constexpr bool isWellFormedConstantStep(SequenceStep const& step,
                                                      SequenceDefinitions& definitions) noexcept
{
    return step.count == 1 && step.operands[0].slot != SequenceSlot::Result && step.mask == Opmask::K0
           && definitions.define(step.operands[0], OperandKind::Vector);
}

/// Whether the shape of @p step fits its VEX or EVEX row @p encoded, two-address by @p shift (1) or not (0):
/// every explicit operand, its count, its write mask, the source a two-address destination starts as.
[[nodiscard]] constexpr bool fitsVexOrEvexRow(SequenceStep const& step,
                                              EncodingRow const& encoded,
                                              std::size_t shift,
                                              SequenceDefinitions const& definitions) noexcept
{
    auto const operands = explicitOperandsOf(encoded);
    if (operands == 0 || operands != encoded.slots.size() || step.count != operands + shift)
        return false;
    if (step.mask != Opmask::K0
        && (shift == 0 || encoded.evex.masking == EvexMasking::None
            || !definitions.definedAt(SequenceSlot::Mask1)))
        return false;
    if (shift == 1
        && (!SequenceDefinitions::isRegister(step.operands[1].slot)
            || !definitions.definedAt(step.operands[1].slot)))
        return false;
    return std::ranges::all_of(
        std::views::iota(1 + shift, std::size_t { step.count }), [&](std::size_t position) {
            return definitions.takes(encoded.slots[position - shift], step.operands[position], encoded);
        });
}

/// Whether the step @p step of a VEX or EVEX row's form (a Vex or Evex sequence's) is well formed after
/// @p definitions, which it extends: fitsVexOrEvexRow(), its destination written (a UseDef where it is
/// two-address), k1, a new XMM register, or a new General one (kmovw's of k1).
[[nodiscard]] constexpr bool isWellFormedVexOrEvexStep(SequenceStep const& step,
                                                       SequenceDefinitions& definitions) noexcept
{
    auto const& encoded = encodingRow(step.form);
    auto const shift = isTwoAddress(encoded) ? std::size_t { 1 } : std::size_t { 0 };
    if (!fitsVexOrEvexRow(step, encoded, shift, definitions))
        return false;
    auto const& written = encoded.slots.front();
    if (written.role != (shift == 1 ? machine::OperandRole::UseDef : machine::OperandRole::Def))
        return false;
    if (written.kind == OperandKind::Opmask)
        return definitions.defineMask(step.operands[0]);
    return (written.kind == OperandKind::Vector || isGeneralKind(written.kind))
           && definitions.define(step.operands[0], written.kind);
}

/// Whether the operands of @p step from @p first on are those @p encoded's slots from @p first less
/// @p shift take after @p definitions: an immediate or a lane's where the slot is an immediate, else
/// takes().
[[nodiscard]] constexpr bool takesSources(SequenceStep const& step,
                                          EncodingRow const& encoded,
                                          std::size_t first,
                                          std::size_t shift,
                                          SequenceDefinitions const& definitions) noexcept
{
    return std::ranges::all_of(std::views::iota(first, std::size_t { step.count }),
                               [&](std::size_t position) {
                                   auto const& operand = step.operands[position];
                                   auto const& slot = encoded.slots[position - shift];
                                   if (isImmediateKind(slot.kind) != isImmediateOperand(operand))
                                       return false;
                                   return definitions.takes(slot, operand, encoded);
                               });
}

/// Whether @p step stores: its first operand the access, which its form reads as memory (a lane store, a
/// vector store), so that it defines nothing.
[[nodiscard]] constexpr bool isStoreStep(SequenceStep const& step) noexcept
{
    return step.kind == SequenceStepKind::Instruction && step.count != 0
           && step.operands[0].slot == SequenceSlot::Memory;
}

/// The form @p step is emitted as in @p encoding: a form of General registers alone, or of no VEX form, as it
/// is; any other its encodedFormOf(). None where it has none.
[[nodiscard]] constexpr std::optional<Mnemonic> stepFormOf(SequenceStep const& step,
                                                           VectorEncoding encoding) noexcept
{
    if (!vexFormOf(step.form) && !isVexOrEvexForm(step.form))
        return step.form;
    return encodedFormOf(step.form, encoding);
}

/// The memory form of the instruction step @p step in @p encoding (memoryFormOf() of its stepFormOf()), its
/// position the step operand it reads as memory: a register slot, past the source a two-address form's
/// destination starts as; what a pool constant (P5b D11) in that operand is emitted as, the constant its
/// rip-relative memory operand. None for a step of no memory form, or of none past its destination.
[[nodiscard]] constexpr std::optional<MemoryForm> memoryStepFormOf(SequenceStep const& step,
                                                                   VectorEncoding encoding) noexcept
{
    if (step.kind != SequenceStepKind::Instruction)
        return std::nullopt;
    auto const form = stepFormOf(step, encoding);
    if (!form)
        return std::nullopt;
    auto const memory = memoryFormOf(*form);
    if (!memory || memory->position == 0)
        return std::nullopt;
    // A two-address form's operands follow the source its destination starts as; k1's or a store's do not.
    auto const isWritten = step.operands[0].slot == SequenceSlot::Mask1 || isStoreStep(step);
    auto const index = memory->position + (!isWritten && isTwoAddress(encodingRow(*form)) ? 1U : 0U);
    if (index >= step.count || std::to_underlying(step.operands[index].slot) >= SequenceRegisterSlots)
        return std::nullopt;
    return MemoryForm { .form = memory->form, .position = index };
}

/// Whether every step of @p steps that reads @p slot reads it as its memory operand in @p encoding
/// (memoryStepFormOf()), so that a pool constant there needs no register.
[[nodiscard]] constexpr bool isOnlyMemoryRead(std::span<SequenceStep const> steps,
                                              SequenceSlot slot,
                                              VectorEncoding encoding) noexcept
{
    return std::ranges::all_of(steps, [&](SequenceStep const& step) {
        if (step.kind != SequenceStepKind::Instruction)
            return true; // a constant's, which defines its one operand
        auto const memory = memoryStepFormOf(step, encoding);
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { step.count }))
            if (step.operands[index].slot == slot && (!memory || memory->position != index))
                return false;
        return true;
    });
}

/// Whether the step @p step of a legacy form is well formed after @p definitions, which it extends: a form
/// with a VEX form (VexFormTable) of as many operands as the step, the legacy one fewer where it is
/// two-address, no implicit one, no write mask; each source a register, the access or an immediate (a lane's
/// too) where the VEX form takes one; its destination a new register the VEX form writes (a Def), or the
/// access where both forms store to it.
[[nodiscard]] constexpr bool isWellFormedLegacyStep(SequenceStep const& step,
                                                    SequenceDefinitions& definitions) noexcept
{
    auto const vex = vexFormOf(step.form);
    if (!vex || step.mask != Opmask::K0)
        return false;
    auto const& legacy = encodingRow(step.form);
    auto const& encoded = encodingRow(*vex);
    auto const operands = explicitOperandsOf(encoded);
    if (step.count != operands || operands != encoded.slots.size()
        || explicitOperandsOf(legacy) != legacy.slots.size()
        || legacy.slots.size() + (isTwoAddress(legacy) ? 1U : 0U) != operands)
        return false;
    if (!takesSources(step, encoded, 1, 0, definitions))
        return false;
    auto const& written = encoded.slots.front();
    if (isStoreStep(step))
        return written.role == machine::OperandRole::Use && SequenceDefinitions::isAccessKind(written.kind)
               && legacy.slots.front().kind == written.kind;
    return written.role == machine::OperandRole::Def && definitions.define(step.operands[0], written.kind);
}

/// Whether the step @p step of a General form (isGeneralForm()) is well formed after @p definitions, which
/// it extends: no implicit operand; written three-address, a two-address form after the source its
/// destination starts as (a General register); each source a register, the access or an immediate (a
/// lane's) where the form takes one; its destination a new General register, or the access a store writes.
[[nodiscard]] constexpr bool isWellFormedGeneralStep(SequenceStep const& step,
                                                     SequenceDefinitions& definitions) noexcept
{
    auto const& encoded = encodingRow(step.form);
    if (step.mask != Opmask::K0 || encoded.slots.empty()
        || explicitOperandsOf(encoded) != encoded.slots.size())
        return false;
    auto const shift = isTwoAddress(encoded) ? std::size_t { 1 } : std::size_t { 0 };
    if (step.count != encoded.slots.size() + shift)
        return false;
    auto const& written = encoded.slots.front();
    if (isStoreStep(step))
        return shift == 0 && written.role == machine::OperandRole::Use
               && SequenceDefinitions::isAccessKind(written.kind)
               && takesSources(step, encoded, 1, 0, definitions);
    if (shift == 1)
    {
        // The source the destination starts as, read as the written slot's kind.
        auto const start = OperandSlot { .kind = written.kind, .role = machine::OperandRole::Use };
        if (!definitions.takes(start, step.operands[1], encoded))
            return false;
    }
    else if (written.role != machine::OperandRole::Def)
        return false;
    return takesSources(step, encoded, 1 + shift, shift, definitions)
           && definitions.define(step.operands[0], written.kind);
}

/// Whether @p step is well formed after @p definitions, which it extends: by its kind and form.
[[nodiscard]] constexpr bool isWellFormedStep(SequenceStep const& step,
                                              SequenceDefinitions& definitions) noexcept
{
    if (step.count == 0 || step.count > MaximumSequenceOperands)
        return false;
    if (step.kind != SequenceStepKind::Instruction)
        return isWellFormedConstantStep(step, definitions);
    if (isVexOrEvexForm(step.form))
        return isWellFormedVexOrEvexStep(step, definitions);
    if (isGeneralForm(step.form))
        return isWellFormedGeneralStep(step, definitions);
    return isWellFormedLegacyStep(step, definitions);
}

/// Whether @p row stores: one of its steps writes the access (isStoreStep()).
[[nodiscard]] constexpr bool storesOf(VectorSequenceRow const& row) noexcept
{
    return std::ranges::any_of(std::span { row.steps.data(), row.count }, isStoreStep);
}

/// Whether @p row is well formed: at most MaximumSequenceSteps steps; each instruction step a legacy form
/// whose explicit operands are XMM or General registers, the access and immediates, no implicit one, of as
/// many operands as its VEX form (VexFormTable) and its legacy form one fewer where that is two-address,
/// each a register slot of its kind, the access or an immediate (a lane's) where the VEX form takes one; its
/// destination a temporary or the result no step defined before, the VEX form's operand written (a Def),
/// its sources defined, or the access a store writes; a General form alike, of its own operands; each pool
/// constant's and shift matrix's one operand a temporary vector no step defined before; and the result
/// defined, unless the row stores and defines none. A step of a VEX or EVEX row's form (a Vex or Evex
/// sequence's) takes its own row's operands, a two-address one after the source its destination starts as: an
/// XMM register, k1 where the row names an opmask register (written before it is read), a broadcast constant
/// where its memory operand broadcasts, an immediate; and k1 as its write mask only where it is two-address
/// and its row masks.
/// @param row The row.
/// @return Whether it is.
[[nodiscard]] constexpr bool isWellFormed(VectorSequenceRow const& row) noexcept
{
    if (row.count == 0 || row.count > MaximumSequenceSteps)
        return false;
    auto definitions = SequenceDefinitions {};
    return std::ranges::all_of(std::span { row.steps.data(), row.count },
                               [&](SequenceStep const& step) { return isWellFormedStep(step, definitions); })
           && (definitions.definedAt(SequenceSlot::Result) || storesOf(row));
}

/// How many parts the check of VectorSequenceTable is split into: each one constant evaluation, with its own
/// step budget, which the whole table outgrows.
inline constexpr auto VectorSequenceCheckParts = std::size_t { 8 };

/// Whether part @p part of VectorSequenceTable (of VectorSequenceCheckParts) holds well-formed rows, each at
/// the index of its enumerator.
[[nodiscard]] constexpr bool isWellFormedPart(std::size_t part) noexcept
{
    auto const size = VectorSequenceTable.size();
    auto const first = size * part / VectorSequenceCheckParts;
    auto const last = size * (part + 1) / VectorSequenceCheckParts;
    return std::ranges::all_of(std::views::iota(first, last), [](std::size_t index) {
        return static_cast<std::size_t>(VectorSequenceTable[index].sequence) == index
               && isWellFormed(VectorSequenceTable[index]);
    });
}

/// Whether every part of VectorSequenceTable is well formed, each checked in a constant evaluation of its
/// own.
template <std::size_t... Parts>
[[nodiscard]] constexpr bool areWellFormedParts(std::index_sequence<Parts...> /*parts*/) noexcept
{
    return (std::bool_constant<isWellFormedPart(Parts)>::value && ...);
}

static_assert(
    areWellFormedParts(std::make_index_sequence<VectorSequenceCheckParts> {}),
    "VectorSequenceTable must hold one well-formed row per VectorSequence, at the index of its enumerator");

// --- Meaning composition (#537)
// -----------------------------------------------------------------------------
//
// VectorSequences.def stays the step form's vector dialect (#537's ruling): three-address, each step its
// legacy form. sequenceStepView() presents a step as machine::Step does a row's: the form its encoding emits,
// its explicit operands in that form's order with what the form does with each, and the slot it defines, so
// that composing the forms' meanings (x86_64/testing/Meanings.hpp: variable i is explicit operand i's value)
// reads this data, not the emitter.

/// One explicit operand of a sequence step's form, as the form's meaning reads it.
struct SequenceStepOperand
{
    SequenceOperand operand;                               ///< What the sequence names there.
    machine::OperandRole role = machine::OperandRole::Use; ///< What the form does with it.
};

/// A sequence step as its form's meaning composes: what sequenceStepView() makes of an Instruction step.
struct SequenceStepView
{
    Mnemonic form = Mnemonic::Ud2; ///< The form its encoding emits.
    /// Its explicit operands in the form's order: a two-address form's first the source its destination
    /// starts as (UseDef), a three-address one's its destination (Def), a store's its memory.
    std::array<SequenceStepOperand, MaximumSequenceOperands> operands {};
    uint8_t count = 0;                      ///< How many operands.
    std::optional<SequenceOperand> written; ///< The slot it defines; none for a store's step.
    Opmask mask = Opmask::K0;               ///< Its write mask (k1 for a masked() step), which merges.
};

/// The view of @p step as @p encoding emits it.
/// @param step A step of a sequence.
/// @param encoding The encoding its row emits it in, at least minimumEncodingOf() its row.
/// @return Its view; none for a constant's step (Pool, ShiftMatrix, ShiftMask), which defines its one operand
///         without a form, or a step @p encoding has no form of.
[[nodiscard]] constexpr std::optional<SequenceStepView> sequenceStepView(SequenceStep const& step,
                                                                         VectorEncoding encoding) noexcept
{
    if (step.kind != SequenceStepKind::Instruction)
        return std::nullopt;
    auto const form = stepFormOf(step, encoding);
    if (!form)
        return std::nullopt;
    auto const& row = encodingRow(*form);
    auto const store = isStoreStep(step);
    auto const shift = isTwoAddress(row) && !store ? std::size_t { 1 } : std::size_t { 0 };
    auto const explicitCount = explicitOperandsOf(row);
    if (step.count != explicitCount + shift)
        return std::nullopt;
    auto view = SequenceStepView { .form = *form,
                                   .count = static_cast<uint8_t>(explicitCount),
                                   .written = std::nullopt,
                                   .mask = step.mask };
    for (auto const position: std::views::iota(std::size_t { 0 }, explicitCount))
        view.operands[position] = SequenceStepOperand { .operand = step.operands[position + shift],
                                                        .role = row.slots[position].role };
    if (!store)
        view.written = step.operands[0];
    return view;
}

/// The row of @p sequence.
[[nodiscard]] constexpr VectorSequenceRow const& vectorSequenceRow(VectorSequence sequence) noexcept
{
    return VectorSequenceTable[std::to_underlying(sequence)];
}

} // namespace isoline::compiler::x86_64
