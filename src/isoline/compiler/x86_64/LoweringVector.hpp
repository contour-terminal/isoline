// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's vector lowerings that are no fixed sequence (P5b Task 23): i8x16.shuffle by its
// ShufflePatternTable row (D12), each shape's sequence template (ShuffleShapeTable) made concrete by the
// shuffle's match, its immediate and pshufb indices read off the shuffle, SSE2's fallback of it the steps of
// StepRows.def's ShuffleWords, each word made in a General register; and the vector operations SSE2 or a CPU
// without FMA computes through a stub per 64-bit half (D10's SSE2 fallback by a stub; relaxed madd fused
// below FMA, ruled 2026-12-11). Every fixed one is a row of VectorSequences.def, VectorChoices.def or
// ShufflePatterns.def. And the immediate of D23's ternary-logic fusion: a bitwise tree's truth table, as
// vpternlogd reads it.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ranges>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/ShufflePatterns.hpp>
#include <isoline/compiler/x86_64/StepInterpreter.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>

namespace isoline::compiler::x86_64
{

/// What an operand of a shuffle's sequence template names, which the shuffle's match makes concrete
/// (shuffleSequenceOf()).
enum class ShuffleOperand : uint8_t
{
    Result,    ///< The result (Res).
    First,     ///< The match's first operand (Op0 or Op1).
    Second,    ///< Its second operand.
    Operand0,  ///< The shuffle's first operand (Op0), whichever the match chose.
    Operand1,  ///< Its second (Op1).
    Parameter, ///< The match's parameter, as an immediate.
    Vector0,   ///< A temporary vector (V0).
    Vector1,   ///< @copydoc Vector0
    Vector2,   ///< @copydoc Vector0
    Vector3,   ///< @copydoc Vector0
};

/// The 128-bit constant of a shuffle's lanes a template's Pool step loads.
enum class ShuffleIndices : uint8_t
{
    None,            ///< None: the step is an instruction.
    TableOfFirst,    ///< pshufb's indices of the match's first operand's bytes (pshufbIndicesOf()).
    TableOfOperand0, ///< pshufb's indices of the shuffle's first operand's bytes.
    TableOfOperand1, ///< pshufb's indices of its second operand's bytes.
    Permute,         ///< vpermi2b's indices of both operands (permuteIndicesOf()).
};

/// The most operands a shuffle template's step has.
inline constexpr auto MaxShuffleTemplateOperands = std::size_t { 4 };

/// One step of a shuffle's sequence template: a Pool step of the lanes' constant into its first operand, or
/// an instruction of its form (the pattern's own where none) of its operands, three-address.
struct ShuffleTemplateStep
{
    ShuffleIndices indices = ShuffleIndices::None;                      ///< A Pool step's constant.
    std::optional<Mnemonic> form {};                                    ///< Its form; none: the pattern's.
    std::array<ShuffleOperand, MaxShuffleTemplateOperands> operands {}; ///< The first count used.
    uint8_t count = 0;                                                  ///< How many operands.
};

/// The most steps a shuffle template has.
inline constexpr auto MaxShuffleTemplateSteps = std::size_t { 5 };

/// How a ShuffleShape emits a shuffle: its sequence template in the vector dialect (VectorSequences.hpp), or
/// a row of StepRows.def.
struct ShuffleShapeRow
{
    ShuffleShape shape; ///< The shape; equal to the row's index.
    std::array<ShuffleTemplateStep, MaxShuffleTemplateSteps> steps {}; ///< The first count used.
    uint8_t count = 0;                                                 ///< How many steps; 0 for a step row.
    std::optional<StepRowId> stepRow {}; ///< The step row it emits, in place of a template.
};

namespace shuffleTemplates
{
    /// The pattern's own form of @p operands.
    constexpr ShuffleTemplateStep patternForm(std::initializer_list<ShuffleOperand> operands) noexcept
    {
        auto step = ShuffleTemplateStep { .count = static_cast<uint8_t>(operands.size()) };
        std::ranges::copy(operands, step.operands.begin());
        return step;
    }

    /// @p form of @p operands.
    constexpr ShuffleTemplateStep formOf(Mnemonic form,
                                         std::initializer_list<ShuffleOperand> operands) noexcept
    {
        auto step = patternForm(operands);
        step.form = form;
        return step;
    }

    /// The lanes' constant @p indices in @p destination.
    constexpr ShuffleTemplateStep indicesOf(ShuffleOperand destination, ShuffleIndices indices) noexcept
    {
        return ShuffleTemplateStep { .indices = indices, .operands = { destination }, .count = 1 };
    }

    /// The row of @p shape of the template @p steps.
    constexpr ShuffleShapeRow templateOf(ShuffleShape shape,
                                         std::initializer_list<ShuffleTemplateStep> steps) noexcept
    {
        auto row = ShuffleShapeRow { .shape = shape, .count = static_cast<uint8_t>(steps.size()) };
        std::ranges::copy(steps, row.steps.begin());
        return row;
    }
} // namespace shuffleTemplates

/// How each ShuffleShape emits a shuffle (P5b D12), at its enumerator's index: its pattern's form of the
/// operands its match chose with its parameter, pshufb's and vpermi2b's indices pool constants, and SSE2's
/// fallback the steps of StepRows.def's ShuffleWords.
inline constexpr auto ShuffleShapeTable = [] {
    using namespace shuffleTemplates;
    using enum ShuffleOperand;
    using enum ShuffleIndices;
    return std::to_array<ShuffleShapeRow>({
        templateOf(ShuffleShape::Copy, { patternForm({ Result, First }) }),
        templateOf(ShuffleShape::ShuffleDoublewords, { patternForm({ Result, First, Parameter }) }),
        templateOf(ShuffleShape::ShuffleLowWords, { patternForm({ Result, First, Parameter }) }),
        templateOf(ShuffleShape::ShuffleHighWords, { patternForm({ Result, First, Parameter }) }),
        templateOf(ShuffleShape::UnpackLow, { patternForm({ Result, First, Second }) }),
        templateOf(ShuffleShape::UnpackHigh, { patternForm({ Result, First, Second }) }),
        templateOf(ShuffleShape::MoveLow, { patternForm({ Result, First, Second }) }),
        templateOf(ShuffleShape::ShuffleSingles, { patternForm({ Result, First, Second, Parameter }) }),
        // palignr of the high half (the second) by the low one (the first).
        templateOf(ShuffleShape::AlignRight, { patternForm({ Result, Second, First, Parameter }) }),
        templateOf(ShuffleShape::BlendWords, { patternForm({ Result, First, Second, Parameter }) }),
        templateOf(ShuffleShape::TableOne,
                   { indicesOf(Vector0, TableOfFirst), patternForm({ Result, First, Vector0 }) }),
        templateOf(ShuffleShape::TableTwo,
                   { indicesOf(Vector0, TableOfOperand0),
                     indicesOf(Vector1, TableOfOperand1),
                     patternForm({ Vector2, Operand0, Vector0 }),
                     patternForm({ Vector3, Operand1, Vector1 }),
                     formOf(Mnemonic::PorRR, { Result, Vector2, Vector3 }) }),
        // The indices overwritten by the bytes they select: vpermi2b's destination starts as them.
        templateOf(ShuffleShape::PermuteTwo,
                   { indicesOf(Vector0, Permute), patternForm({ Result, Vector0, Operand0, Operand1 }) }),
        ShuffleShapeRow { .shape = ShuffleShape::Words, .stepRow = StepRowId::ShuffleWords },
    });
}();

static_assert(machine::isProviderTable(ShuffleShapeTable, &ShuffleShapeRow::shape)
                  && ShuffleShapeTable.size() == std::to_underlying(ShuffleShape::Words) + 1U,
              "ShuffleShapeTable must hold one row per ShuffleShape, at the index of its enumerator");

/// @return How @p shape emits a shuffle.
[[nodiscard]] constexpr ShuffleShapeRow const& shuffleShapeRow(ShuffleShape shape) noexcept
{
    return ShuffleShapeTable[std::to_underlying(shape)];
}

/// The sequence @p row's template makes of @p lanes's shuffle by @p match: each operand the match's (First
/// and Second its operands, Parameter its parameter), each Pool step the lanes' constant.
/// @param row A ShuffleShapeTable row of a template (no step row).
/// @param lanes The shuffle's indices, each below 32.
/// @param match Its row, operands and parameter (selectShuffle()).
/// @return The sequence.
[[nodiscard]] VectorSequenceRow shuffleSequenceOf(ShuffleShapeRow const& row,
                                                  ShuffleLanes const& lanes,
                                                  ShuffleMatch const& match) noexcept;

/// The two 64-bit halves of @p vector in General registers, the low first: movq, and movq of pshufd's high
/// half (a StubResult::Halves stub row's words).
/// @return The low half's register, then the high half's.
[[nodiscard]] std::array<machine::VirtualRegister, 2> vectorHalvesOf(Writer const& writer,
                                                                     machine::VirtualRegister vector);

/// The v128 of @p halves, the low first: movq of each, and punpcklqdq (its VEX form in @p encoding's), as a
/// StubResult::Halves stub row's result is made.
/// @return The vector.
[[nodiscard]] machine::VirtualRegister joinedHalves(Writer const& writer,
                                                    VectorEncoding encoding,
                                                    std::array<machine::VirtualRegister, 2> halves);

/// The relaxed fused multiply-add @p operation of @p operands (a, b and c) through the VectorFusedMultiplyAdd
/// stub, one call per 64-bit half: each operand's half into a General register (movq; pshufd of the high
/// half first), the stub of the operation and the three halves, and the result's two halves joined (movq,
/// punpcklqdq).
/// @return The result.
[[nodiscard]] machine::VirtualRegister fusedMultiplyAddStub(Writer const& writer,
                                                            CallConventions const& conventions,
                                                            VectorEncoding encoding,
                                                            FusedMultiplyAddOperation operation,
                                                            std::array<machine::VirtualRegister, 3> operands);

/// An operation of a bitwise tree that one vpternlogd computes (P5b Decision D23's ternary-logic fusion):
/// Wasm's bitwise v128 operations.
enum class BitwiseOperation : uint8_t
{
    Not,    ///< ~a.
    And,    ///< a & b.
    AndNot, ///< a & ~b: v128.andnot's.
    Or,     ///< a | b.
    Xor,    ///< a ^ b.
};

/// The last BitwiseOperation enumerator.
inline constexpr auto LastBitwiseOperation = BitwiseOperation::Xor;

/// One BitwiseOperation: the IR operation it is, and how many operands it reads.
struct BitwiseOperationRow
{
    BitwiseOperation bitwise;          ///< The operation; equal to its index.
    intermediate::Operation operation; ///< The IR operation it is.
    uint8_t arity;                     ///< How many operands it reads: 1 or 2.
};

/// Every BitwiseOperation, in its order: the IR operations a bitwise tree is made of.
inline constexpr auto BitwiseOperationTable = std::to_array<BitwiseOperationRow>({
    { .bitwise = BitwiseOperation::Not, .operation = intermediate::Operation::V128Not, .arity = 1 },
    { .bitwise = BitwiseOperation::And, .operation = intermediate::Operation::V128And, .arity = 2 },
    { .bitwise = BitwiseOperation::AndNot, .operation = intermediate::Operation::V128Andnot, .arity = 2 },
    { .bitwise = BitwiseOperation::Or, .operation = intermediate::Operation::V128Or, .arity = 2 },
    { .bitwise = BitwiseOperation::Xor, .operation = intermediate::Operation::V128Xor, .arity = 2 },
});

static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, BitwiseOperationTable.size()),
                                  [](std::size_t index) {
                                      return static_cast<std::size_t>(BitwiseOperationTable[index].bitwise)
                                             == index;
                                  })
                  && BitwiseOperationTable.size() == static_cast<std::size_t>(LastBitwiseOperation) + 1,
              "BitwiseOperationTable must hold one row per BitwiseOperation, at its index");

/// The BitwiseOperation IR operation @p operation is, if it is one.
[[nodiscard]] constexpr std::optional<BitwiseOperation> bitwiseOperationOf(
    intermediate::Operation operation) noexcept
{
    auto const row = std::ranges::find(BitwiseOperationTable, operation, &BitwiseOperationRow::operation);
    if (row == BitwiseOperationTable.end())
        return std::nullopt;
    return row->bitwise;
}

/// @p operation of @p a and @p b, bit by bit (b unread by Not).
[[nodiscard]] constexpr uint64_t applyBitwise(BitwiseOperation operation, uint64_t a, uint64_t b) noexcept
{
    switch (operation)
    {
        case BitwiseOperation::Not: return ~a;
        case BitwiseOperation::And: return a & b;
        case BitwiseOperation::AndNot: return a & ~b;
        case BitwiseOperation::Or: return a | b;
        case BitwiseOperation::Xor: break;
    }
    return a ^ b;
}

/// The most nodes a bitwise tree D23 fuses has: the root and its interior nodes, each single-use.
inline constexpr std::size_t MaxBitwiseNodes = 4;

/// The most distinct leaves a bitwise tree has: vpternlogd's three sources.
inline constexpr std::size_t MaxBitwiseLeaves = 3;

/// What a bitwise tree's node input is.
enum class BitwiseInputKind : uint8_t
{
    Leaf, ///< A leaf: one of the tree's at most three distinct values.
    Node, ///< An earlier node of the tree.
};

/// A node's input: a leaf by its number, or an earlier node by its index.
struct BitwiseInput
{
    BitwiseInputKind kind = BitwiseInputKind::Leaf; ///< A leaf or a node.
    uint8_t index = 0;                              ///< The leaf's number (0–2) or the node's index.

    /// Whether both are the same input.
    [[nodiscard]] constexpr bool operator==(BitwiseInput const&) const noexcept = default;
};

/// One node of a bitwise tree: its operation of its inputs (the second unread by Not).
struct BitwiseNode
{
    BitwiseOperation operation = BitwiseOperation::Not; ///< The operation.
    std::array<BitwiseInput, 2> inputs {};              ///< Its operands, in the IR's order.
};

/// A tree of bitwise operations over at most three leaves (P5b Decision D23): its nodes in an order that
/// puts each after the nodes it reads, the root last.
struct BitwiseTree
{
    std::array<BitwiseNode, MaxBitwiseNodes> nodes {}; ///< The nodes; the first count of them.
    uint8_t count = 0;                                 ///< How many nodes it has: 1 to MaxBitwiseNodes.
};

/// The truth-table bytes of vpternlogd's three sources (Intel SDM, VPTERNLOGD: the immediate's bit index is
/// A·4 + B·2 + C): leaf 0 is A, the destination's first value; leaf 1 is B; leaf 2 is C.
inline constexpr auto TernaryLogicLeafTable = std::to_array<uint8_t>({ 0xF0, 0xCC, 0xAA });

static_assert(TernaryLogicLeafTable.size() == MaxBitwiseLeaves, "one truth-table byte per vpternlogd source");

/// The vpternlog immediate of a bitwise tree over at most three leaves: the tree evaluated on its leaves'
/// truth-table bytes (TernaryLogicLeafTable), never tabled (D23).
/// @param tree The matched tree, leaves numbered 0–2 in first-use order.
/// @return The truth-table byte.
[[nodiscard]] constexpr uint8_t ternaryLogicImmediate(BitwiseTree const& tree) noexcept
{
    auto values = std::array<uint8_t, MaxBitwiseNodes> {};
    auto const valueOf = [&](BitwiseInput input) -> uint8_t {
        if (input.kind == BitwiseInputKind::Leaf)
            return TernaryLogicLeafTable[input.index];
        return values[input.index];
    };
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { tree.count }))
    {
        auto const& node = tree.nodes[index];
        values[index] = static_cast<uint8_t>(
            applyBitwise(node.operation, valueOf(node.inputs[0]), valueOf(node.inputs[1])));
    }
    return tree.count == 0 ? uint8_t { 0 } : values[tree.count - 1U];
}

} // namespace isoline::compiler::x86_64
