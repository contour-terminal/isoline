// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's vector sequences (P5b Tasks 22, D10 and D13): the Wasm SIMD operations SSE computes in a short
// program of encoding rows over the operation's operands, its result and a few temporaries, which the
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
// adds are the register allocator's to coalesce.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ranges>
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
    Immediate, ///< The step operand's value, as an immediate.
};

/// How many register slots a sequence has: every SequenceSlot before Immediate.
inline constexpr auto SequenceRegisterSlots = static_cast<std::size_t>(SequenceSlot::Immediate);
static_assert(SequenceRegisterSlots <= 32, "isWellFormed() keeps a bit per register slot in a uint32_t");

/// One operand of a sequence step.
struct SequenceOperand
{
    SequenceSlot slot = SequenceSlot::Immediate; ///< What it names.
    int64_t value = 0;                           ///< An Immediate's value.

    /// Whether both name alike.
    [[nodiscard]] constexpr bool operator==(SequenceOperand const&) const noexcept = default;
};

/// What a sequence step emits.
enum class SequenceStepKind : uint8_t
{
    Instruction, ///< Its form, of its operands.
    /// Its constant, 32 bits wide, in every doubleword lane of its one operand, a temporary: mov of a General
    /// register, movd, pshufd (P5b Decision D11 leaves V128 constants to the module's pool, which is Task
    /// 23's: until then, a lane mask is synthesized).
    Splat32,
    /// Its constant, 64 bits wide, in both quadword lanes: movabs, movq, pshufd.
    Splat64,
};

/// The most operands a sequence step has: a destination, two sources and an immediate.
inline constexpr auto MaximumSequenceOperands = std::size_t { 4 };

/// One step of a sequence.
struct SequenceStep
{
    SequenceStepKind kind = SequenceStepKind::Instruction;            ///< What it emits.
    Mnemonic form = Mnemonic::Ud2;                                    ///< Its legacy SSE form.
    std::array<SequenceOperand, MaximumSequenceOperands> operands {}; ///< The first count used.
    uint8_t count = 0;                                                ///< How many operands.
    uint64_t constant = 0;                                            ///< A splat's value.
};

/// The most steps a sequence has.
inline constexpr auto MaximumSequenceSteps = std::size_t { 20 };

/// How a sequence's XMM steps are encoded.
enum class VectorEncoding : uint8_t
{
    Legacy, ///< Legacy SSE: a two-address form after a copy of its first source.
    Vex,    ///< VEX, three-address (D10: every XMM row's form under AVX).
};

/// The spelling of VectorSequences.def's steps.
namespace sequences
{
    using enum Mnemonic;

    inline constexpr auto Res = SequenceOperand { .slot = SequenceSlot::Result };   ///< The result.
    inline constexpr auto Op0 = SequenceOperand { .slot = SequenceSlot::Operand0 }; ///< The first operand.
    inline constexpr auto Op1 = SequenceOperand { .slot = SequenceSlot::Operand1 }; ///< The second operand.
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

    /// The immediate @p value.
    constexpr SequenceOperand imm(int64_t value) noexcept
    {
        return SequenceOperand { .slot = SequenceSlot::Immediate, .value = value };
    }

    /// An instruction step: @p form of @p operands, three-address, its destination first.
    constexpr SequenceStep step(Mnemonic form, std::initializer_list<SequenceOperand> operands) noexcept
    {
        auto result = SequenceStep { .form = form, .count = static_cast<uint8_t>(operands.size()) };
        std::ranges::copy(operands, result.operands.begin());
        return result;
    }

    /// A Splat32 step: @p value in every doubleword lane of the temporary @p destination.
    constexpr SequenceStep splat32(SequenceOperand destination, uint32_t value) noexcept
    {
        return SequenceStep {
            .kind = SequenceStepKind::Splat32, .operands = { destination }, .count = 1, .constant = value
        };
    }

    /// A Splat64 step: @p value in both quadword lanes of the temporary @p destination.
    constexpr SequenceStep splat64(SequenceOperand destination, uint64_t value) noexcept
    {
        return SequenceStep {
            .kind = SequenceStepKind::Splat64, .operands = { destination }, .count = 1, .constant = value
        };
    }
} // namespace sequences

/// A vector sequence: one enumerator per row of VectorSequences.def, in its order.
enum class VectorSequence : uint8_t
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

/// The VEX form of every legacy SSE form a sequence names, of the splats' moves and shuffle, and of the
/// vector moves, spills and reloads (D10).
inline constexpr auto VexFormTable = [] {
    using enum Mnemonic;
    return std::to_array<VexFormRow>({
        { MovapsRR, VmovapsRR },       { MovapsRM, VmovapsRM },      { MovapsMR, VmovapsMR },
        { MovupsRM, VmovupsRM },       { MovupsMR, VmovupsMR },      { MovdquRM, VmovdquRM },
        { MovdquMR, VmovdquMR },       { MovdqaRR, VmovdqaRR },      { MovdqaRM, VmovdqaRM },
        { MovdqaMR, VmovdqaMR },       { MovdXR, VmovdXR },          { MovqXR, VmovqXR },
        { PshufdRRI, VpshufdRRI },     { AddpsRR, VaddpsRRR },       { SubpsRR, VsubpsRRR },
        { MulpsRR, VmulpsRRR },        { DivpsRR, VdivpsRRR },       { MinpsRR, VminpsRRR },
        { MaxpsRR, VmaxpsRRR },        { SqrtpsRR, VsqrtpsRR },      { CmppsRRI, VcmppsRRRI },
        { RoundpsRRI, VroundpsRRI },   { AddpdRR, VaddpdRRR },       { SubpdRR, VsubpdRRR },
        { MulpdRR, VmulpdRRR },        { DivpdRR, VdivpdRRR },       { MinpdRR, VminpdRRR },
        { MaxpdRR, VmaxpdRRR },        { SqrtpdRR, VsqrtpdRR },      { CmppdRRI, VcmppdRRRI },
        { RoundpdRRI, VroundpdRRI },   { AndpsRR, VandpsRRR },       { AndnpsRR, VandnpsRRR },
        { OrpsRR, VorpsRRR },          { XorpsRR, VxorpsRRR },       { PcmpeqdRR, VpcmpeqdRRR },
        { PsrldRI, VpsrldRRI },        { PslldRI, VpslldRRI },       { PsrlqRI, VpsrlqRRI },
        { PsllqRI, VpsllqRRI },        { PsradRI, VpsradRRI },       { PandRR, VpandRRR },
        { PxorRR, VpxorRRR },          { PandnRR, VpandnRRR },       { PorRR, VporRRR },
        { PadddRR, VpadddRRR },        { PsubdRR, VpsubdRRR },       { PmaxsdRR, VpmaxsdRRR },
        { ShufpsRRI, VshufpsRRRI },    { UnpcklpsRR, VunpcklpsRRR }, { Cvtdq2psRR, Vcvtdq2psRR },
        { Cvttps2dqRR, Vcvttps2dqRR }, { Cvtdq2pdRR, Vcvtdq2pdRR },  { Cvttpd2dqRR, Vcvttpd2dqRR },
        { Cvtps2pdRR, Vcvtps2pdRR },   { Cvtpd2psRR, Vcvtpd2psRR },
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

/// One way of encoding XMM instructions, and the CPU features it needs.
struct VectorEncodingRow
{
    VectorEncoding encoding;          ///< The encoding; equal to the row's index.
    machine::CpuFeatures requirement; ///< The features it needs, all of them.
};

/// Every VectorEncoding, in its order: the last whose requirement the target has is its encoding (D10: VEX
/// wherever AVX is).
inline constexpr auto VectorEncodingTable = std::to_array<VectorEncodingRow>({
    { .encoding = VectorEncoding::Legacy, .requirement = machine::CpuFeatures {} },
    { .encoding = VectorEncoding::Vex,
      .requirement = machine::CpuFeatures {}.with(machine::CpuFeature::Avx) },
});

/// The last VectorEncoding enumerator.
inline constexpr auto LastVectorEncoding = VectorEncoding::Vex;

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
        case OperandKind::Unsigned8:
        case OperandKind::Rounding:
        case OperandKind::Predicate:
        case OperandKind::VexPredicate: return true;
        default: return false;
    }
}

/// Whether @p row is well formed: at most MaximumSequenceSteps steps; each instruction step a form whose
/// explicit operands are XMM registers and immediates, no implicit one, of as many operands as its VEX form
/// (VexFormTable) and its legacy form one fewer where that is two-address, each a register slot or an
/// immediate where the VEX form takes one; its destination a temporary or the result no step defined before,
/// the VEX form's operand written (a Def), its sources defined; each splat's one operand a temporary no step
/// defined before; and the result defined.
/// @param row The row.
/// @return Whether it is.
[[nodiscard]] constexpr bool isWellFormed(VectorSequenceRow const& row) noexcept
{
    if (row.count == 0 || row.count > MaximumSequenceSteps)
        return false;
    // Which register slots hold a value yet, a bit per slot: the operands from the start.
    auto const bitOf = [](SequenceSlot slot) {
        return uint32_t { 1 } << std::to_underlying(slot);
    };
    auto defined = bitOf(SequenceSlot::Operand0) | bitOf(SequenceSlot::Operand1);
    auto const definedAt = [&](SequenceSlot slot) {
        return (defined & bitOf(slot)) != 0;
    };
    auto const isOperand = [](SequenceSlot slot) {
        return slot == SequenceSlot::Operand0 || slot == SequenceSlot::Operand1;
    };
    auto const define = [&](SequenceOperand const& destination) {
        if (destination.slot == SequenceSlot::Immediate || isOperand(destination.slot)
            || definedAt(destination.slot))
            return false;
        defined |= bitOf(destination.slot);
        return true;
    };
    for (auto const& step: std::span { row.steps.data(), row.count })
    {
        if (step.count == 0 || step.count > MaximumSequenceOperands)
            return false;
        if (step.kind != SequenceStepKind::Instruction)
        {
            if (step.count != 1 || step.operands[0].slot == SequenceSlot::Result || !define(step.operands[0]))
                return false;
            continue;
        }
        auto const vex = vexFormOf(step.form);
        if (!vex)
            return false;
        auto const& legacy = encodingRow(step.form);
        auto const& encoded = encodingRow(*vex);
        auto const operands = explicitOperandsOf(encoded);
        if (step.count != operands || operands != encoded.slots.size()
            || explicitOperandsOf(legacy) != legacy.slots.size()
            || legacy.slots.size() + (isTwoAddress(legacy) ? 1U : 0U) != operands
            || encoded.slots.front().role != machine::OperandRole::Def)
            return false;
        for (auto const position: std::views::iota(std::size_t { 1 }, operands))
        {
            auto const& operand = step.operands[position];
            auto const& slot = encoded.slots[position];
            if (isImmediateKind(slot.kind) != (operand.slot == SequenceSlot::Immediate))
                return false;
            if (operand.slot == SequenceSlot::Immediate)
                continue;
            if (slot.kind != OperandKind::Vector || slot.role != machine::OperandRole::Use
                || !definedAt(operand.slot))
                return false;
        }
        if (!define(step.operands[0]))
            return false;
    }
    return definedAt(SequenceSlot::Result);
}

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, VectorSequenceTable.size()))
            if (static_cast<std::size_t>(VectorSequenceTable[index].sequence) != index
                || !isWellFormed(VectorSequenceTable[index]))
                return false;
        return true;
    }(),
    "VectorSequenceTable must hold one well-formed row per VectorSequence, at the index of its enumerator");

/// The row of @p sequence.
[[nodiscard]] constexpr VectorSequenceRow const& vectorSequenceRow(VectorSequence sequence) noexcept
{
    return VectorSequenceTable[std::to_underlying(sequence)];
}

} // namespace isoline::compiler::x86_64
