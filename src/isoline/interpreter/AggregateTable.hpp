// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <utility>

#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/LoweringTable.hpp>

// The GC instructions the interpreter runs (P20 Tasks 15 and 16), one row each: the operation each lowers to,
// and whether it allocates, which makes it a site; and br_on_cast and br_on_cast_fail, conditional branches
// whose operations are chosen as br_on_null's are (CastBranchTable).

namespace isoline::interpreter
{

/// Whether a GC instruction's operation allocates: a safepoint, where a collection may move every object
/// (D5), and so a site whose operand stack the collection reads (LoweredFunction::sites).
enum class Allocation : uint8_t
{
    None,      ///< It allocates nothing: it reads and writes objects through the heap window only.
    Allocates, ///< It allocates an object through the store, which may collect.
};

/// One GC instruction and the operation it lowers to.
struct AggregateOperationRow
{
    binary::Opcode opcode; ///< The instruction.
    OperationId operation; ///< Its operation, of the Aggregates family.
    Allocation allocation; ///< Whether it allocates, and is a site.
};

/// Every GC instruction the interpreter runs, one row each.
inline constexpr auto AggregateOperationTable = std::to_array<AggregateOperationRow>({
    { .opcode = binary::Opcode::StructNew,
      .operation = OperationId::StructNew,
      .allocation = Allocation::Allocates },
    { .opcode = binary::Opcode::StructNewDefault,
      .operation = OperationId::StructNewDefault,
      .allocation = Allocation::Allocates },
    { .opcode = binary::Opcode::StructGet,
      .operation = OperationId::StructGet,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::StructGetS,
      .operation = OperationId::StructGetS,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::StructGetU,
      .operation = OperationId::StructGetU,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::StructSet,
      .operation = OperationId::StructSet,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::ArrayNew,
      .operation = OperationId::ArrayNew,
      .allocation = Allocation::Allocates },
    { .opcode = binary::Opcode::ArrayNewDefault,
      .operation = OperationId::ArrayNewDefault,
      .allocation = Allocation::Allocates },
    { .opcode = binary::Opcode::ArrayNewFixed,
      .operation = OperationId::ArrayNewFixed,
      .allocation = Allocation::Allocates },
    { .opcode = binary::Opcode::ArrayNewData,
      .operation = OperationId::ArrayNewData,
      .allocation = Allocation::Allocates },
    { .opcode = binary::Opcode::ArrayNewElem,
      .operation = OperationId::ArrayNewElem,
      .allocation = Allocation::Allocates },
    { .opcode = binary::Opcode::ArrayGet,
      .operation = OperationId::ArrayGet,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::ArrayGetS,
      .operation = OperationId::ArrayGetS,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::ArrayGetU,
      .operation = OperationId::ArrayGetU,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::ArraySet,
      .operation = OperationId::ArraySet,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::ArrayLen,
      .operation = OperationId::ArrayLen,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::ArrayFill,
      .operation = OperationId::ArrayFill,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::ArrayCopy,
      .operation = OperationId::ArrayCopy,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::ArrayInitData,
      .operation = OperationId::ArrayInitData,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::ArrayInitElem,
      .operation = OperationId::ArrayInitElem,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::RefI31, .operation = OperationId::RefI31, .allocation = Allocation::None },
    { .opcode = binary::Opcode::I31GetS, .operation = OperationId::I31GetS, .allocation = Allocation::None },
    { .opcode = binary::Opcode::I31GetU, .operation = OperationId::I31GetU, .allocation = Allocation::None },
    { .opcode = binary::Opcode::RefEq, .operation = OperationId::RefEq, .allocation = Allocation::None },
    { .opcode = binary::Opcode::RefTest, .operation = OperationId::RefTest, .allocation = Allocation::None },
    { .opcode = binary::Opcode::RefTestNull,
      .operation = OperationId::RefTestNull,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::RefCast, .operation = OperationId::RefCast, .allocation = Allocation::None },
    { .opcode = binary::Opcode::RefCastNull,
      .operation = OperationId::RefCastNull,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::AnyConvertExtern,
      .operation = OperationId::AnyConvertExtern,
      .allocation = Allocation::None },
    { .opcode = binary::Opcode::ExternConvertAny,
      .operation = OperationId::ExternConvertAny,
      .allocation = Allocation::None },
});

/// br_on_cast and br_on_cast_fail, one row each: their operations by the kind of label and of value move, as
/// ConditionalBranchTable's rows name br_on_null's.
inline constexpr auto CastBranchTable = std::to_array<ConditionalBranchRow>({
    { .opcode = binary::Opcode::BrOnCast,
      .branch = OperationId::BrOnCast,
      .branchLoop = OperationId::BrOnCastLoop,
      .move = OperationId::BrOnCastMove,
      .moveLoop = OperationId::BrOnCastMoveLoop },
    { .opcode = binary::Opcode::BrOnCastFail,
      .branch = OperationId::BrOnCastFail,
      .branchLoop = OperationId::BrOnCastFailLoop,
      .move = OperationId::BrOnCastFailMove,
      .moveLoop = OperationId::BrOnCastFailMoveLoop },
});

/// The operations of each row of CastBranchTable: a branch to a block label and to a loop label, each with
/// the values in place and moving them.
inline constexpr auto CastBranchOperations = std::size_t { 4 };

namespace detail
{
    /// Whether every row names an operation of the Aggregates family, and no opcode or operation twice; and
    /// every CastBranchTable operation is of the family too, so that the two tables hold all of it.
    [[nodiscard]] consteval bool aggregateRowsAreWellFormed() noexcept
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, AggregateOperationTable.size()))
        {
            auto const& row = AggregateOperationTable[index];
            if (operationRow(row.operation).family != OperationFamily::Aggregates)
                return false;
            for (auto const& other: AggregateOperationTable | std::views::drop(index + 1))
                if (other.opcode == row.opcode || other.operation == row.operation)
                    return false;
        }
        for (auto const& row: CastBranchTable)
            for (auto const operation: { row.branch, row.branchLoop, row.move, row.moveLoop })
                if (operationRow(operation).family != OperationFamily::Aggregates)
                    return false;
        return std::ranges::count_if(
                   OperationTable,
                   [](OperationRow const& row) { return row.family == OperationFamily::Aggregates; })
               == std::ssize(AggregateOperationTable)
                      + static_cast<std::ptrdiff_t>(CastBranchOperations * CastBranchTable.size());
    }
} // namespace detail

static_assert(
    detail::aggregateRowsAreWellFormed(),
    "AggregateOperationTable and CastBranchTable hold every Aggregates operation, each opcode once");

/// The row of br_on_cast or br_on_cast_fail.
/// @param opcode Any opcode.
/// @return Its CastBranchTable row; null for any other instruction.
[[nodiscard]] constexpr ConditionalBranchRow const* castBranchOf(binary::Opcode opcode) noexcept
{
    auto const row = std::ranges::find(CastBranchTable, opcode, &ConditionalBranchRow::opcode);
    return row == CastBranchTable.end() ? nullptr : &*row;
}

/// The word a cast names its target type by: the heap's kind in bits 0-7, the nullability in bit 8, and a
/// defined type's index in the module in bits 32-63 (0 for an abstract heap).
/// @param type The target, a reference type as the module names it.
/// @return The word.
[[nodiscard]] constexpr Word castWord(binary::ValueType const& type) noexcept
{
    auto const typeIndex = type.heap.kind == binary::AbstractHeapType::Concrete ? type.heap.typeIndex : 0U;
    return Word { std::to_underlying(type.heap.kind) } | (Word { std::to_underlying(type.nullable) } << 8U)
           | (Word { typeIndex } << 32U);
}

/// The heap kind castWord() holds.
[[nodiscard]] constexpr binary::AbstractHeapType castHeapOf(Word word) noexcept
{
    return static_cast<binary::AbstractHeapType>(word & 0xFFU);
}

/// The nullability castWord() holds.
[[nodiscard]] constexpr binary::Nullable castNullabilityOf(Word word) noexcept
{
    return static_cast<binary::Nullable>((word >> 8U) & 0xFFU);
}

/// The defined type's index castWord() holds.
[[nodiscard]] constexpr uint32_t castTypeIndexOf(Word word) noexcept
{
    return static_cast<uint32_t>(word >> 32U);
}

namespace detail
{
    /// The lowest and the highest opcode of AggregateOperationTable's rows: every other instruction is ruled
    /// out by two compares, so that lowering, which asks for each instruction (recordBounds()), pays for the
    /// table only on a GC instruction's.
    inline constexpr auto AggregateOpcodes =
        std::ranges::minmax(AggregateOperationTable | std::views::transform(&AggregateOperationRow::opcode));
} // namespace detail

/// The row of the GC instruction @p opcode.
/// @param opcode Any opcode.
/// @return Its row; null for an instruction that is not a GC instruction the interpreter runs.
[[nodiscard]] constexpr AggregateOperationRow const* aggregateOperationOf(binary::Opcode opcode) noexcept
{
    if (opcode < detail::AggregateOpcodes.min || opcode > detail::AggregateOpcodes.max)
        return nullptr;
    auto const row = std::ranges::find(AggregateOperationTable, opcode, &AggregateOperationRow::opcode);
    return row == AggregateOperationTable.end() ? nullptr : &*row;
}

/// The word struct.get and struct.set name their field by: its offset from the object's start in the low 32
/// bits, its storage kind above them.
/// @param offset The field's offset (garbagecollection::FieldOffsets).
/// @param kind Its storage kind.
/// @return The word.
[[nodiscard]] constexpr Word fieldWord(uint32_t offset, garbagecollection::StorageKind kind) noexcept
{
    return Word { offset } | (Word { std::to_underlying(kind) } << 32U);
}

/// The offset fieldWord() holds.
[[nodiscard]] constexpr uint32_t fieldOffsetOf(Word word) noexcept
{
    return static_cast<uint32_t>(word);
}

/// The storage kind fieldWord() holds, or an array operation's element word.
[[nodiscard]] constexpr garbagecollection::StorageKind storageKindOfWord(Word word) noexcept
{
    return static_cast<garbagecollection::StorageKind>(word >> 32U);
}

/// The word an array operation names its elements' storage kind by: fieldWord() of offset 0, so that
/// storageKindOfWord() reads it alike.
/// @param kind The elements' storage kind.
/// @return The word.
[[nodiscard]] constexpr Word elementWord(garbagecollection::StorageKind kind) noexcept
{
    return fieldWord(0, kind);
}

/// Where array.copy finds its operands, homed from its one slot operand (Operations.def): the slot offset of
/// each from the first.
struct ArrayCopyOperands
{
    static constexpr uint32_t Destination = 0;       ///< The destination array, two slots.
    static constexpr uint32_t DestinationOffset = 2; ///< Its offset, an i32.
    static constexpr uint32_t Source = 3;            ///< The source array, two slots.
    static constexpr uint32_t SourceOffset = 5;      ///< Its offset, an i32.
    static constexpr uint32_t Count = 6;             ///< The count, an i32.
};

} // namespace isoline::interpreter
