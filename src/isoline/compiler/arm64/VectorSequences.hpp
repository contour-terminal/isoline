// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's vector sequences (P5b Task 25): the Wasm SIMD operations NEON has no one instruction for, each a
// short program of encoding rows over the operation's operands, its result and a few temporaries, which the
// selector interprets (EmitterKind::VectorSequence) as it interprets every other emitter: one row per
// sequence in VectorSequences.def, no code of any one operation. A step's register operands take the role
// their encoding row gives them (registerRoleOf()): its destination is written, or read and written where the
// row keeps it (bsl, sqxtn2, ins, umlal), and its sources are read. A temporary is defined by the first step
// that names it as its destination; a kept destination must have been defined by an earlier step.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <ranges>
#include <utility>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>

namespace isoline::compiler::arm64
{

/// What one operand of a sequence step names.
enum class SequenceSlot : uint8_t
{
    Result,    ///< The operation's result.
    Operand0,  ///< Its first operand, the lowest on the stack.
    Operand1,  ///< Its second.
    Operand2,  ///< Its third.
    Vector0,   ///< A temporary vector (a Float register of a V128's width).
    Vector1,   ///< A second temporary vector.
    Vector2,   ///< A third temporary vector.
    Vector3,   ///< A fourth temporary vector.
    Vector4,   ///< A fifth temporary vector.
    Vector5,   ///< A sixth temporary vector.
    General0,  ///< A temporary General register.
    General1,  ///< A second temporary General register.
    Zero,      ///< The zero register, wzr or xzr.
    Immediate, ///< The step operand's value, as an immediate.
    Condition, ///< The step operand's value, a ConditionCode.
};

/// One operand of a sequence step.
struct SequenceOperand
{
    SequenceSlot slot = SequenceSlot::Zero; ///< What it names.
    int64_t value = 0;                      ///< An Immediate's value or a Condition's code.

    /// Whether both name alike.
    [[nodiscard]] constexpr bool operator==(SequenceOperand const&) const noexcept = default;
};

/// What a sequence step emits.
enum class SequenceStepKind : uint8_t
{
    Instruction, ///< Its form, of its operands.
    /// A 64-bit constant into its first operand, a General register (Pseudo::MoveConstant): a lane mask a
    /// sequence needs that no vector immediate encodes.
    Constant,
};

/// The most operands a sequence step has.
inline constexpr auto MaximumSequenceOperands = std::size_t { 5 };

/// One step of a sequence.
struct SequenceStep
{
    SequenceStepKind kind = SequenceStepKind::Instruction;            ///< What it emits.
    Mnemonic form = Mnemonic::Brk;                                    ///< The instruction's form.
    std::array<SequenceOperand, MaximumSequenceOperands> operands {}; ///< The first count used.
    uint8_t count = 0;                                                ///< How many operands.
    uint64_t constant = 0;                                            ///< A Constant step's value.
};

/// The most steps a sequence has.
inline constexpr auto MaximumSequenceSteps = std::size_t { 8 };

/// The spelling of VectorSequences.def's steps.
namespace sequences
{
    using enum Mnemonic;

    inline constexpr auto Res = SequenceOperand { .slot = SequenceSlot::Result };   ///< The result.
    inline constexpr auto Op0 = SequenceOperand { .slot = SequenceSlot::Operand0 }; ///< The first operand.
    inline constexpr auto Op1 = SequenceOperand { .slot = SequenceSlot::Operand1 }; ///< The second operand.
    inline constexpr auto Op2 = SequenceOperand { .slot = SequenceSlot::Operand2 }; ///< The third operand.
    inline constexpr auto V0 = SequenceOperand { .slot = SequenceSlot::Vector0 };   ///< A temporary vector.
    inline constexpr auto V1 = SequenceOperand { .slot = SequenceSlot::Vector1 };   ///< @copydoc V0
    inline constexpr auto V2 = SequenceOperand { .slot = SequenceSlot::Vector2 };   ///< @copydoc V0
    inline constexpr auto V3 = SequenceOperand { .slot = SequenceSlot::Vector3 };   ///< @copydoc V0
    inline constexpr auto V4 = SequenceOperand { .slot = SequenceSlot::Vector4 };   ///< @copydoc V0
    inline constexpr auto V5 = SequenceOperand { .slot = SequenceSlot::Vector5 };   ///< @copydoc V0
    inline constexpr auto G0 = SequenceOperand { .slot = SequenceSlot::General0 };  ///< A temporary General.
    inline constexpr auto G1 = SequenceOperand { .slot = SequenceSlot::General1 };  ///< @copydoc G0
    inline constexpr auto Z = SequenceOperand { .slot = SequenceSlot::Zero };       ///< The zero register.

    /// The immediate @p value.
    constexpr SequenceOperand imm(int64_t value) noexcept
    {
        return SequenceOperand { .slot = SequenceSlot::Immediate, .value = value };
    }

    /// The condition @p condition.
    constexpr SequenceOperand cond(ConditionCode condition) noexcept
    {
        return SequenceOperand { .slot = SequenceSlot::Condition,
                                 .value = static_cast<int64_t>(std::to_underlying(condition)) };
    }

    /// An instruction step: @p form of @p operands, its destination first.
    constexpr SequenceStep step(Mnemonic form, std::initializer_list<SequenceOperand> operands) noexcept
    {
        auto result = SequenceStep { .form = form, .count = static_cast<uint8_t>(operands.size()) };
        std::ranges::copy(operands, result.operands.begin());
        return result;
    }

    /// A Constant step: @p value into the General temporary @p destination.
    constexpr SequenceStep constant(SequenceOperand destination, uint64_t value) noexcept
    {
        return SequenceStep {
            .kind = SequenceStepKind::Constant, .operands = { destination }, .count = 1, .constant = value
        };
    }
} // namespace sequences

/// A vector sequence: one enumerator per row of VectorSequences.def, in its order.
enum class VectorSequence : uint8_t
{
#define ISOLINE_ARM64_VECTOR_SEQUENCE(name, ...) name,
#include <isoline/compiler/arm64/VectorSequences.def>
#undef ISOLINE_ARM64_VECTOR_SEQUENCE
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
#define ISOLINE_ARM64_VECTOR_SEQUENCE(name, ...) sequenceOf(VectorSequence::name, { __VA_ARGS__ }),
#include <isoline/compiler/arm64/VectorSequences.def>
#undef ISOLINE_ARM64_VECTOR_SEQUENCE
    });
}();

/// The last VectorSequence enumerator.
inline constexpr auto LastVectorSequence = static_cast<VectorSequence>(VectorSequenceTable.size() - 1);

/// Whether @p row is well formed: at most MaximumSequenceSteps steps of at most MaximumSequenceOperands
/// operands each, each operand where its encoding row takes one (a register slot where it takes a register,
/// an Immediate or a Condition where it takes one), and every temporary and the result defined by a step
/// before any step reads it; the result defined by some step.
/// @param row The row.
/// @return Whether it is.
[[nodiscard]] constexpr bool isWellFormed(VectorSequenceRow const& row) noexcept
{
    if (row.count == 0 || row.count > MaximumSequenceSteps)
        return false;
    // Which register slots hold a value yet, a bit per slot: the operands from the start.
    auto defined = uint32_t { 0 };
    auto const bitOf = [](SequenceSlot slot) {
        return uint32_t { 1 } << std::to_underlying(slot);
    };
    auto const definedAt = [&](SequenceSlot slot) {
        return (defined & bitOf(slot)) != 0;
    };
    defined = bitOf(SequenceSlot::Operand0) | bitOf(SequenceSlot::Operand1) | bitOf(SequenceSlot::Operand2);
    auto const isRegister = [](SequenceSlot slot) {
        return slot < SequenceSlot::Zero;
    };
    // A temporary's file is its slot's; the result's and the operands' are their types' (a V128's Float, an
    // i32's General), which the row does not know.
    auto const fileMatches = [](SequenceSlot slot, SlotKind kind) {
        switch (slot)
        {
            case SequenceSlot::Vector0:
            case SequenceSlot::Vector1:
            case SequenceSlot::Vector2:
            case SequenceSlot::Vector3:
            case SequenceSlot::Vector4:
            case SequenceSlot::Vector5: return kind == SlotKind::Float;
            case SequenceSlot::General0:
            case SequenceSlot::General1: return kind == SlotKind::General;
            default: return true;
        }
    };
    auto const isOperand = [](SequenceSlot slot) {
        return slot == SequenceSlot::Operand0 || slot == SequenceSlot::Operand1
               || slot == SequenceSlot::Operand2;
    };
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { row.count }))
    {
        auto const& step = row.steps[index];
        if (step.count == 0 || step.count > MaximumSequenceOperands)
            return false;
        auto const destination = step.operands[0].slot;
        if (step.kind == SequenceStepKind::Constant)
        {
            if (step.count != 1
                || (destination != SequenceSlot::General0 && destination != SequenceSlot::General1))
                return false;
            defined |= bitOf(destination);
            continue;
        }
        auto const& encoding = encodingRow(step.form);
        if (step.count != encoding.slots.size())
            return false;
        for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { step.count }))
        {
            auto const slot = step.operands[position].slot;
            auto const kind = SlotKindTable[std::to_underlying(encoding.slots[position].role)].kind;
            if (kind == SlotKind::Memory || kind == SlotKind::Unread)
            {
                if (kind == SlotKind::Memory
                    || (slot != SequenceSlot::Immediate && slot != SequenceSlot::Condition))
                    return false;
                continue;
            }
            if (!isRegister(slot) && slot != SequenceSlot::Zero)
                return false;
            if (slot == SequenceSlot::Zero)
                continue;
            if (!fileMatches(slot, kind))
                return false;
            auto const role = registerRoleOf(encoding, position);
            // Each temporary and the result written once by a Def, before anything reads it; no operand
            // written.
            if (role != machine::OperandRole::Use && isOperand(slot))
                return false;
            if ((role == machine::OperandRole::Def) == definedAt(slot))
                return false;
        }
        if (isRegister(destination))
            defined |= bitOf(destination);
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

} // namespace isoline::compiler::arm64
