// SPDX-License-Identifier: Apache-2.0
#pragma once

// What translation needs to know of the vector instructions (P5b Task 18), as data: how each vector load
// treats the bytes it reads, the width and extension of each lane's extract and replace, and which vector
// operations Deterministic mode follows with canonicalizeNanVector, of which lane type. Translator.cpp
// interprets these rows; each instruction's operation is intermediate::vectorOperationOf()'s, a relaxed one's
// by RelaxedTranslationTable (RelaxedTranslation.hpp).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/SimdOperations.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

namespace isoline::compiler::translation
{

/// One form of vector load: binary::MemoryAccessTable's shape, width and extension, and the VectorLoad it
/// is.
struct VectorLoadFormRow
{
    binary::VectorShape shape;     ///< How the lanes take the bytes.
    uint8_t width;                 ///< The bytes read.
    binary::Extension extension;   ///< How each narrow lane widens.
    intermediate::VectorLoad load; ///< The loadVector's `vector_load` immediate.
};

/// Every form of vector load, in VectorLoad order.
inline constexpr auto VectorLoadFormTable = [] {
    using binary::Extension;
    using binary::VectorShape;
    using intermediate::VectorLoad;
    return std::to_array<VectorLoadFormRow>({
        { VectorShape::Whole, 16, Extension::Zero, VectorLoad::Plain },
        { VectorShape::Splat, 1, Extension::Zero, VectorLoad::Splat8 },
        { VectorShape::Splat, 2, Extension::Zero, VectorLoad::Splat16 },
        { VectorShape::Splat, 4, Extension::Zero, VectorLoad::Splat32 },
        { VectorShape::Splat, 8, Extension::Zero, VectorLoad::Splat64 },
        { VectorShape::Zero, 4, Extension::Zero, VectorLoad::Zero32 },
        { VectorShape::Zero, 8, Extension::Zero, VectorLoad::Zero64 },
        { VectorShape::Extend8x8, 8, Extension::Sign, VectorLoad::Extend8x8S },
        { VectorShape::Extend8x8, 8, Extension::Zero, VectorLoad::Extend8x8U },
        { VectorShape::Extend16x4, 8, Extension::Sign, VectorLoad::Extend16x4S },
        { VectorShape::Extend16x4, 8, Extension::Zero, VectorLoad::Extend16x4U },
        { VectorShape::Extend32x2, 8, Extension::Sign, VectorLoad::Extend32x2S },
        { VectorShape::Extend32x2, 8, Extension::Zero, VectorLoad::Extend32x2U },
    });
}();

/// Whether @p access is a vector load that is not a lane's: what VectorLoadFormTable has a row for.
/// @param access A row of binary::MemoryAccessTable.
/// @return Whether it is.
[[nodiscard]] constexpr bool isWholeVectorLoad(binary::MemoryAccess const& access) noexcept
{
    // One test per statement: GCC 14 folds a chain of compares of adjacent byte members into a bit-field
    // read its constant evaluator then fails on (an internal compiler error).
    if (access.access != binary::MemoryAccessKind::Load)
        return false;
    if (access.value != binary::ValueKind::V128)
        return false;
    return access.shape != binary::VectorShape::Lane;
}

/// The VectorLoad of vector load @p access.
/// @param access A load of a V128 that is not a lane's (binary::MemoryAccessTable).
/// @return Its form; none for any other access.
[[nodiscard]] constexpr std::optional<intermediate::VectorLoad> vectorLoadOf(
    binary::MemoryAccess const& access) noexcept
{
    if (!isWholeVectorLoad(access))
        return std::nullopt;
    for (auto const& row: VectorLoadFormTable)
    {
        if (row.shape != access.shape)
            continue;
        if (row.width != access.width)
            continue;
        if (row.extension == access.extension)
            return row.load;
    }
    return std::nullopt;
}

static_assert(
    [] {
        // In VectorLoad order, each reading its VectorLoadTable bytes; and every vector load but a lane's has
        // exactly one row.
        auto index = std::size_t { 0 };
        for (auto const& row: VectorLoadFormTable)
            if (std::to_underlying(row.load) != index++
                || row.width != intermediate::vectorLoadRow(row.load).bytes)
                return false;
        for (auto const& access: binary::MemoryAccessTable)
            if (isWholeVectorLoad(access) != vectorLoadOf(access).has_value())
                return false;
        return index == std::to_underlying(intermediate::LastVectorLoad) + 1;
    }(),
    "VectorLoadFormTable must hold one row per VectorLoad, in its order, one for every vector load but a "
    "lane's");

/// One lane's extract or replace: the width of its lanes, and how an extract widens a narrow one.
struct LaneInstructionRow
{
    binary::Opcode opcode;             ///< The instruction.
    uint8_t size;                      ///< Its lanes' width in bytes.
    intermediate::Extension extension; ///< An extract's widening of an i8 or i16 lane; Zero otherwise.
};

/// Every lane's extract and replace, in Opcode order.
inline constexpr auto LaneInstructionTable = [] {
    using enum binary::Opcode;
    using intermediate::Extension;
    return std::to_array<LaneInstructionRow>({
        { I8x16ExtractLaneS, 1, Extension::Sign },
        { I8x16ExtractLaneU, 1, Extension::Zero },
        { I8x16ReplaceLane, 1, Extension::Zero },
        { I16x8ExtractLaneS, 2, Extension::Sign },
        { I16x8ExtractLaneU, 2, Extension::Zero },
        { I16x8ReplaceLane, 2, Extension::Zero },
        { I32x4ExtractLane, 4, Extension::Zero },
        { I32x4ReplaceLane, 4, Extension::Zero },
        { I64x2ExtractLane, 8, Extension::Zero },
        { I64x2ReplaceLane, 8, Extension::Zero },
        { F32x4ExtractLane, 4, Extension::Zero },
        { F32x4ReplaceLane, 4, Extension::Zero },
        { F64x2ExtractLane, 8, Extension::Zero },
        { F64x2ReplaceLane, 8, Extension::Zero },
    });
}();

static_assert(
    [] {
        // In Opcode order, exactly the instructions that take a lane index, a replace never extending.
        auto rows = std::size_t { 0 };
        for (auto const& info: binary::OpcodeTable)
        {
            if (info.immediate != binary::ImmediateKind::LaneIndex)
                continue;
            if (rows == LaneInstructionTable.size() || LaneInstructionTable[rows].opcode != info.opcode)
                return false;
            auto const& row = LaneInstructionTable[rows++];
            if (intermediate::vectorOperationOf(info.opcode) == intermediate::Operation::ReplaceLane
                && row.extension != intermediate::Extension::Zero)
                return false;
        }
        return rows == LaneInstructionTable.size();
    }(),
    "LaneInstructionTable must hold one row per instruction of a lane index, in Opcode order");

/// The row of lane instruction @p opcode.
/// @return It; none for an instruction that takes no lane index.
[[nodiscard]] constexpr std::optional<LaneInstructionRow> laneInstructionOf(binary::Opcode opcode) noexcept
{
    auto const found = std::ranges::find(LaneInstructionTable, opcode, &LaneInstructionRow::opcode);
    if (found == LaneInstructionTable.end())
        return std::nullopt;
    return *found;
}

/// One vector operation that may make a NaN, and the float type of its result's lanes, which Deterministic
/// mode canonicalizes (P5b Decision D13).
struct VectorNanRow
{
    intermediate::Operation operation; ///< The operation.
    intermediate::Type lanes;          ///< Its result's lane type: F32 or F64.
};

/// The vector operations Deterministic mode follows with canonicalizeNanVector, in Operation order: f32x4's
/// and f64x2's arithmetic, square root, rounding, min and max, the conversion from one width to the other,
/// and the relaxed madd, nmadd, min and max, as their deterministic rows compute them. Every other vector
/// operation keeps its lanes' bits or makes no NaN: abs and neg (a sign bit), pmin and pmax
/// (an operand as it is), the integer conversions; the production operations are Production mode's only.
inline constexpr auto VectorNanTable = [] {
    using enum intermediate::Operation;
    using intermediate::Type;
    return std::to_array<VectorNanRow>({
        { F32x4DemoteF64x2Zero, Type::F32 },
        { F64x2PromoteLowF32x4, Type::F64 },
        { F32x4Ceil, Type::F32 },
        { F32x4Floor, Type::F32 },
        { F32x4Trunc, Type::F32 },
        { F32x4Nearest, Type::F32 },
        { F64x2Ceil, Type::F64 },
        { F64x2Floor, Type::F64 },
        { F64x2Trunc, Type::F64 },
        { F64x2Nearest, Type::F64 },
        { F32x4Sqrt, Type::F32 },
        { F32x4Add, Type::F32 },
        { F32x4Sub, Type::F32 },
        { F32x4Mul, Type::F32 },
        { F32x4Div, Type::F32 },
        { F32x4Min, Type::F32 },
        { F32x4Max, Type::F32 },
        { F64x2Sqrt, Type::F64 },
        { F64x2Add, Type::F64 },
        { F64x2Sub, Type::F64 },
        { F64x2Mul, Type::F64 },
        { F64x2Div, Type::F64 },
        { F64x2Min, Type::F64 },
        { F64x2Max, Type::F64 },
        { F32x4RelaxedMadd, Type::F32 },
        { F32x4RelaxedNmadd, Type::F32 },
        { F64x2RelaxedMadd, Type::F64 },
        { F64x2RelaxedNmadd, Type::F64 },
        { F32x4RelaxedMin, Type::F32 },
        { F32x4RelaxedMax, Type::F32 },
        { F64x2RelaxedMin, Type::F64 },
        { F64x2RelaxedMax, Type::F64 },
    });
}();

static_assert(intermediate::isInOperationOrder(VectorNanTable, &VectorNanRow::operation),
              "VectorNanTable must name each operation once, in Operation order");

/// The lane type Deterministic mode canonicalizes @p operation's result as.
/// @return Its VectorNanTable row's lane type; none for an operation that makes no NaN of its own.
[[nodiscard]] constexpr std::optional<intermediate::Type> vectorNanLanesOf(
    intermediate::Operation operation) noexcept
{
    auto const found = std::ranges::find(VectorNanTable, operation, &VectorNanRow::operation);
    if (found == VectorNanTable.end())
        return std::nullopt;
    return found->lanes;
}

/// How translation emits a vector instruction: what it pops and pushes, and where its immediates come from.
enum class VectorForm : uint8_t
{
    Operation,   ///< Its operation of its operands, one per operand of its signature.
    Constant,    ///< v128.const: the vector's two words.
    Shuffle,     ///< i8x16.shuffle: its two operands and sixteen lane indices.
    ExtractLane, ///< A lane's extract: the vector, its lane, width, extension and scalar type.
    ReplaceLane, ///< A lane's replace: the vector and the scalar, its lane and width.
    Load,        ///< A vector load: checkMemory of the index, then loadVector of its VectorLoad.
    LoadLane,    ///< A lane's load: checkMemory of the index, then loadLane into the vector.
    Store,       ///< v128.store: checkMemory of the index, then a store of the V128 of 16 bytes.
    StoreLane,   ///< A lane's store: checkMemory of the index, then storeLane of the vector.
};

/// How one vector instruction translates.
struct VectorInstruction
{
    VectorForm form;                   ///< What it pops and pushes, and where its immediates come from.
    intermediate::Operation operation; ///< Its operation in the mode translated for.
    uint8_t size = 0;                  ///< The bytes a memory access moves, or a lane's width; 0 for neither.
    intermediate::Extension extension = intermediate::Extension::Zero; ///< An extract's widening.
    intermediate::VectorLoad load = intermediate::VectorLoad::Plain;   ///< A vector load's form.
    /// The lane type its result's NaNs are canonicalized as in Deterministic mode; none in Production mode,
    /// and for an operation that makes no NaN of its own (VectorNanTable).
    std::optional<intermediate::Type> canonicalized;
};

/// How vector instruction @p opcode translates in @p mode: its operation (a relaxed one's of
/// RelaxedTranslationTable), the form intermediate::vectorOperationOf() gives it, its width, extension or
/// load form (LaneInstructionTable, VectorLoadFormTable), and whether Deterministic mode canonicalizes it.
/// @param opcode Any instruction.
/// @param mode The execution mode compiled for.
/// @return How it translates; none for an instruction of neither SIMD nor relaxed SIMD.
[[nodiscard]] std::optional<VectorInstruction> vectorInstructionOf(binary::Opcode opcode,
                                                                   runtime::ExecutionMode mode) noexcept;

} // namespace isoline::compiler::translation
