// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/numerics/SimdShape.hpp>

namespace isoline::interpreter
{

/// Which constant right operands of a BinaryImmediate row fold into its immediate twin (LoweringRow::fold).
enum class ImmediateFold : uint8_t
{
    Any,           ///< Every constant: the twin computes what the instruction does for any.
    Divisor,       ///< An unsigned division's: any but 0, by which it traps; the twin never checks.
    SignedDivisor, ///< A signed division's: any but 0 and -1 (a trap, an overflow or min rem -1); the twin
                   ///< never checks.
};

/// Whether a constant right operand @p constant of @p kind folds into a BinaryImmediate row's immediate twin
/// under the row's @p fold.
/// @param fold The row's ImmediateFold.
/// @param kind The operand's value kind: I32 or I64 for a division.
/// @param constant Its bits, an i32 zero-extended (as lowering holds a constant).
/// @return Whether it folds.
[[nodiscard]] constexpr bool foldsImmediate(ImmediateFold fold,
                                            binary::ValueKind kind,
                                            uint64_t constant) noexcept
{
    auto const minusOne = kind == binary::ValueKind::I32 ? uint64_t { 0xFFFF'FFFF } : ~uint64_t { 0 };
    // Any folds every constant, a division none it traps by: 0, and for a signed one -1 too. Not a switch:
    // its exit past every case is a branch side no valid fold takes, and a fold added later is refused the
    // most.
    return fold == ImmediateFold::Any
           || (constant != 0 && (fold == ImmediateFold::Divisor || constant != minusOne));
}

/// How lowering translates one instruction.
///
/// A Unary, Binary or BinaryImmediate row is lowered by the table alone: its operands are popped,
/// its result pushed, and `operation` emitted over their slots. A Load or Store row, one per scalar row of
/// binary::MemoryAccessTable, is lowered alike to `operation` for memory 0 of i32 addresses, to `memory64`
/// for memory 0 of i64 addresses, and to LoadIndexed or StoreIndexed naming either for any other memory. A
/// Special row is lowered by code of its own, and names the operation that code emits for it, or Nop where
/// it emits none or several.
struct LoweringRow
{
    binary::Opcode opcode; ///< The instruction; equal to the row's index in LoweringTable.
    OperationForm form;    ///< Unary, Binary, BinaryImmediate (a Binary whose constant right operand
                           ///< folds into `immediate`), Load, Store, or Special.
    OperationId operation; ///< The operation it lowers to; for Load and Store, of memory 0 of i32 addresses.
    OperationId immediate; ///< For BinaryImmediate, the twin taking the right operand as an immediate;
                           ///< otherwise `operation` again. (No std::optional: libstdc++ 14 cannot copy
                           ///< a disengaged one during constant evaluation, which building the table does.)
    OperationId memory64;  ///< For Load and Store, the twin of memory 0 of i64 addresses; otherwise
                           ///< `operation` again.
    OperationId added;     ///< For a scalar Load, the twin of memory 0 of i32 addresses whose address is the
                           ///< sum of two slots, the i32.add right before it fused (LoadAdded); otherwise
                           ///< `operation` again.
    /// For BinaryImmediate, the constants that fold into `immediate`; otherwise Any, unread.
    ImmediateFold fold = ImmediateFold::Any;

    /// Whether both rows lower alike.
    [[nodiscard]] constexpr bool operator==(LoweringRow const&) const = default;
};

namespace detail
{
    /// The row of a one-operand instruction.
    [[nodiscard]] consteval LoweringRow unaryRow(binary::Opcode opcode, OperationId operation) noexcept
    {
        return { .opcode = opcode,
                 .form = OperationForm::Unary,
                 .operation = operation,
                 .immediate = operation,
                 .memory64 = operation,
                 .added = operation };
    }

    /// The row of a two-operand instruction without an immediate twin.
    [[nodiscard]] consteval LoweringRow binaryRow(binary::Opcode opcode, OperationId operation) noexcept
    {
        return { .opcode = opcode,
                 .form = OperationForm::Binary,
                 .operation = operation,
                 .immediate = operation,
                 .memory64 = operation,
                 .added = operation };
    }

    /// The row of a two-operand instruction whose constant right operand folds into @p immediate.
    [[nodiscard]] consteval LoweringRow foldingRow(binary::Opcode opcode,
                                                   OperationId operation,
                                                   OperationId immediate) noexcept
    {
        return { .opcode = opcode,
                 .form = OperationForm::BinaryImmediate,
                 .operation = operation,
                 .immediate = immediate,
                 .memory64 = operation,
                 .added = operation };
    }

    /// The row of a division or remainder, whose constant divisor folds into @p immediate where it cannot
    /// trap
    /// (@p fold): the twin runs without the checks (numerics::divUUnchecked() and its siblings).
    [[nodiscard]] consteval LoweringRow divisionRow(binary::Opcode opcode,
                                                    OperationId operation,
                                                    OperationId immediate,
                                                    ImmediateFold fold) noexcept
    {
        return { .opcode = opcode,
                 .form = OperationForm::BinaryImmediate,
                 .operation = operation,
                 .immediate = immediate,
                 .memory64 = operation,
                 .added = operation,
                 .fold = fold };
    }

    /// The row of an instruction lowered by code of its own, which emits @p operation for it.
    [[nodiscard]] consteval LoweringRow specialRow(binary::Opcode opcode, OperationId operation) noexcept
    {
        return { .opcode = opcode,
                 .form = OperationForm::Special,
                 .operation = operation,
                 .immediate = operation,
                 .memory64 = operation,
                 .added = operation };
    }

    /// The row of a load or store of memory: @p memory32 for memory 0 of i32 addresses, @p memory64 for
    /// memory 0 of i64 addresses, @p added for the first fused with the i32.add of its address (a scalar
    /// load's; @p memory32 for none). Its form is the access's (binary::MemoryAccessTable), or Special where
    /// the opcode accesses no memory, which loweringRowsFitTheirOperations() refuses.
    [[nodiscard]] consteval LoweringRow memoryRow(binary::Opcode opcode,
                                                  OperationId memory32,
                                                  OperationId memory64,
                                                  OperationId added) noexcept
    {
        auto const* access = binary::memoryAccessOf(opcode);
        auto form = OperationForm::Special;
        if (access != nullptr)
            form =
                access->access == binary::MemoryAccessKind::Load ? OperationForm::Load : OperationForm::Store;
        return { .opcode = opcode,
                 .form = form,
                 .operation = memory32,
                 .immediate = memory32,
                 .memory64 = memory64,
                 .added = added };
    }
} // namespace detail

/// The instructions lowering translates, one row each; LoweringTable spreads them over every opcode.
///
/// Adding an instruction is adding its row here, and its operation's to Operations.def. An opcode with no
/// row is Special, lowered by code a later part of lowering adds.
inline constexpr auto LoweringRows = std::to_array<LoweringRow>({
    // Lowered by code: what the abstract operand stack forwards, folds or moves.
    detail::specialRow(binary::Opcode::Unreachable, OperationId::Unreachable),
    detail::specialRow(binary::Opcode::Nop, OperationId::Nop),
    // Control flow: a block or loop emits nothing, an else the jump over its branch, the function's end its
    // return; each branch names its operation to a block label, whose loop twin it emits to a loop label.
    detail::specialRow(binary::Opcode::Block, OperationId::Nop),
    detail::specialRow(binary::Opcode::Loop, OperationId::Nop),
    detail::specialRow(binary::Opcode::If, OperationId::If),
    detail::specialRow(binary::Opcode::Else, OperationId::Jump),
    detail::specialRow(binary::Opcode::Br, OperationId::Jump),
    detail::specialRow(binary::Opcode::BrIf, OperationId::BrIf),
    detail::specialRow(binary::Opcode::BrTable, OperationId::BrTable),
    detail::specialRow(binary::Opcode::BrOnNull, OperationId::BrOnNull),
    detail::specialRow(binary::Opcode::BrOnNonNull, OperationId::BrOnNonNull),
    detail::specialRow(binary::Opcode::End, OperationId::Return),
    detail::specialRow(binary::Opcode::Return, OperationId::Return),
    detail::specialRow(binary::Opcode::Call, OperationId::CallInternal),
    detail::specialRow(binary::Opcode::CallIndirect, OperationId::CallIndirect),
    detail::specialRow(binary::Opcode::CallRef, OperationId::CallRef),
    detail::specialRow(binary::Opcode::ReturnCall, OperationId::ReturnCallInternal),
    detail::specialRow(binary::Opcode::ReturnCallIndirect, OperationId::ReturnCallIndirect),
    detail::specialRow(binary::Opcode::ReturnCallRef, OperationId::ReturnCallRef),
    detail::specialRow(binary::Opcode::Drop, OperationId::Nop),
    detail::specialRow(binary::Opcode::Select, OperationId::Select64),
    detail::specialRow(binary::Opcode::SelectTyped, OperationId::Select64),
    detail::specialRow(binary::Opcode::LocalGet, OperationId::Move64),
    detail::specialRow(binary::Opcode::LocalSet, OperationId::Move64),
    detail::specialRow(binary::Opcode::LocalTee, OperationId::Move64),
    detail::specialRow(binary::Opcode::GlobalGet, OperationId::GlobalGet64),
    detail::specialRow(binary::Opcode::GlobalSet, OperationId::GlobalSet64),
    detail::specialRow(binary::Opcode::I32Const, OperationId::Const64),
    detail::specialRow(binary::Opcode::I64Const, OperationId::Const64),
    detail::specialRow(binary::Opcode::F32Const, OperationId::Const64),
    detail::specialRow(binary::Opcode::F64Const, OperationId::Const64),
    detail::specialRow(binary::Opcode::MemorySize, OperationId::MemorySize),
    detail::specialRow(binary::Opcode::MemoryGrow, OperationId::MemoryGrow),
    detail::specialRow(binary::Opcode::MemoryFill, OperationId::MemoryFill),
    detail::specialRow(binary::Opcode::MemoryCopy, OperationId::MemoryCopy),
    detail::specialRow(binary::Opcode::MemoryInit, OperationId::MemoryInit),
    detail::specialRow(binary::Opcode::DataDrop, OperationId::DataDrop),
    detail::specialRow(binary::Opcode::TableGet, OperationId::TableGet),
    detail::specialRow(binary::Opcode::TableSet, OperationId::TableSet),
    detail::specialRow(binary::Opcode::TableSize, OperationId::TableSize),
    detail::specialRow(binary::Opcode::TableGrow, OperationId::TableGrow),
    detail::specialRow(binary::Opcode::TableFill, OperationId::TableFill),
    detail::specialRow(binary::Opcode::TableCopy, OperationId::TableCopy),
    detail::specialRow(binary::Opcode::TableInit, OperationId::TableInit),
    detail::specialRow(binary::Opcode::ElemDrop, OperationId::ElemDrop),
    detail::specialRow(binary::Opcode::RefNull, OperationId::RefNull),
    detail::specialRow(binary::Opcode::RefIsNull, OperationId::RefIsNull),
    detail::specialRow(binary::Opcode::RefFunc, OperationId::RefFunc),
    detail::specialRow(binary::Opcode::RefAsNonNull, OperationId::RefAsNonNull),

    // clang-format off
    // Lowered by the table: the scalar loads and stores, each to the operations of its name.
    detail::memoryRow(binary::Opcode::I32Load, OperationId::I32Load, OperationId::I32LoadMemory64, OperationId::I32LoadAdded),
    detail::memoryRow(binary::Opcode::I64Load, OperationId::I64Load, OperationId::I64LoadMemory64, OperationId::I64LoadAdded),
    detail::memoryRow(binary::Opcode::F32Load, OperationId::F32Load, OperationId::F32LoadMemory64, OperationId::F32LoadAdded),
    detail::memoryRow(binary::Opcode::F64Load, OperationId::F64Load, OperationId::F64LoadMemory64, OperationId::F64LoadAdded),
    detail::memoryRow(binary::Opcode::I32Load8S, OperationId::I32Load8S, OperationId::I32Load8SMemory64, OperationId::I32Load8SAdded),
    detail::memoryRow(binary::Opcode::I32Load8U, OperationId::I32Load8U, OperationId::I32Load8UMemory64, OperationId::I32Load8UAdded),
    detail::memoryRow(binary::Opcode::I32Load16S, OperationId::I32Load16S, OperationId::I32Load16SMemory64, OperationId::I32Load16SAdded),
    detail::memoryRow(binary::Opcode::I32Load16U, OperationId::I32Load16U, OperationId::I32Load16UMemory64, OperationId::I32Load16UAdded),
    detail::memoryRow(binary::Opcode::I64Load8S, OperationId::I64Load8S, OperationId::I64Load8SMemory64, OperationId::I64Load8SAdded),
    detail::memoryRow(binary::Opcode::I64Load8U, OperationId::I64Load8U, OperationId::I64Load8UMemory64, OperationId::I64Load8UAdded),
    detail::memoryRow(binary::Opcode::I64Load16S, OperationId::I64Load16S, OperationId::I64Load16SMemory64, OperationId::I64Load16SAdded),
    detail::memoryRow(binary::Opcode::I64Load16U, OperationId::I64Load16U, OperationId::I64Load16UMemory64, OperationId::I64Load16UAdded),
    detail::memoryRow(binary::Opcode::I64Load32S, OperationId::I64Load32S, OperationId::I64Load32SMemory64, OperationId::I64Load32SAdded),
    detail::memoryRow(binary::Opcode::I64Load32U, OperationId::I64Load32U, OperationId::I64Load32UMemory64, OperationId::I64Load32UAdded),
    detail::memoryRow(binary::Opcode::I32Store, OperationId::I32Store, OperationId::I32StoreMemory64, OperationId::I32Store),
    detail::memoryRow(binary::Opcode::I64Store, OperationId::I64Store, OperationId::I64StoreMemory64, OperationId::I64Store),
    detail::memoryRow(binary::Opcode::F32Store, OperationId::F32Store, OperationId::F32StoreMemory64, OperationId::F32Store),
    detail::memoryRow(binary::Opcode::F64Store, OperationId::F64Store, OperationId::F64StoreMemory64, OperationId::F64Store),
    detail::memoryRow(binary::Opcode::I32Store8, OperationId::I32Store8, OperationId::I32Store8Memory64, OperationId::I32Store8),
    detail::memoryRow(binary::Opcode::I32Store16, OperationId::I32Store16, OperationId::I32Store16Memory64, OperationId::I32Store16),
    detail::memoryRow(binary::Opcode::I64Store8, OperationId::I64Store8, OperationId::I64Store8Memory64, OperationId::I64Store8),
    detail::memoryRow(binary::Opcode::I64Store16, OperationId::I64Store16, OperationId::I64Store16Memory64, OperationId::I64Store16),
    detail::memoryRow(binary::Opcode::I64Store32, OperationId::I64Store32, OperationId::I64Store32Memory64, OperationId::I64Store32),
    // The vector loads and stores, alike.
    detail::memoryRow(binary::Opcode::V128Load, OperationId::V128Load, OperationId::V128LoadMemory64, OperationId::V128Load),
    detail::memoryRow(binary::Opcode::V128Load8x8S, OperationId::V128Load8x8S, OperationId::V128Load8x8SMemory64, OperationId::V128Load8x8S),
    detail::memoryRow(binary::Opcode::V128Load8x8U, OperationId::V128Load8x8U, OperationId::V128Load8x8UMemory64, OperationId::V128Load8x8U),
    detail::memoryRow(binary::Opcode::V128Load16x4S, OperationId::V128Load16x4S, OperationId::V128Load16x4SMemory64, OperationId::V128Load16x4S),
    detail::memoryRow(binary::Opcode::V128Load16x4U, OperationId::V128Load16x4U, OperationId::V128Load16x4UMemory64, OperationId::V128Load16x4U),
    detail::memoryRow(binary::Opcode::V128Load32x2S, OperationId::V128Load32x2S, OperationId::V128Load32x2SMemory64, OperationId::V128Load32x2S),
    detail::memoryRow(binary::Opcode::V128Load32x2U, OperationId::V128Load32x2U, OperationId::V128Load32x2UMemory64, OperationId::V128Load32x2U),
    detail::memoryRow(binary::Opcode::V128Load8Splat, OperationId::V128Load8Splat, OperationId::V128Load8SplatMemory64, OperationId::V128Load8Splat),
    detail::memoryRow(binary::Opcode::V128Load16Splat, OperationId::V128Load16Splat, OperationId::V128Load16SplatMemory64, OperationId::V128Load16Splat),
    detail::memoryRow(binary::Opcode::V128Load32Splat, OperationId::V128Load32Splat, OperationId::V128Load32SplatMemory64, OperationId::V128Load32Splat),
    detail::memoryRow(binary::Opcode::V128Load64Splat, OperationId::V128Load64Splat, OperationId::V128Load64SplatMemory64, OperationId::V128Load64Splat),
    detail::memoryRow(binary::Opcode::V128Load32Zero, OperationId::V128Load32Zero, OperationId::V128Load32ZeroMemory64, OperationId::V128Load32Zero),
    detail::memoryRow(binary::Opcode::V128Load64Zero, OperationId::V128Load64Zero, OperationId::V128Load64ZeroMemory64, OperationId::V128Load64Zero),
    detail::memoryRow(binary::Opcode::V128Load8Lane, OperationId::V128Load8Lane, OperationId::V128Load8LaneMemory64, OperationId::V128Load8Lane),
    detail::memoryRow(binary::Opcode::V128Load16Lane, OperationId::V128Load16Lane, OperationId::V128Load16LaneMemory64, OperationId::V128Load16Lane),
    detail::memoryRow(binary::Opcode::V128Load32Lane, OperationId::V128Load32Lane, OperationId::V128Load32LaneMemory64, OperationId::V128Load32Lane),
    detail::memoryRow(binary::Opcode::V128Load64Lane, OperationId::V128Load64Lane, OperationId::V128Load64LaneMemory64, OperationId::V128Load64Lane),
    detail::memoryRow(binary::Opcode::V128Store, OperationId::V128Store, OperationId::V128StoreMemory64, OperationId::V128Store),
    detail::memoryRow(binary::Opcode::V128Store8Lane, OperationId::V128Store8Lane, OperationId::V128Store8LaneMemory64, OperationId::V128Store8Lane),
    detail::memoryRow(binary::Opcode::V128Store16Lane, OperationId::V128Store16Lane, OperationId::V128Store16LaneMemory64, OperationId::V128Store16Lane),
    detail::memoryRow(binary::Opcode::V128Store32Lane, OperationId::V128Store32Lane, OperationId::V128Store32LaneMemory64, OperationId::V128Store32Lane),
    detail::memoryRow(binary::Opcode::V128Store64Lane, OperationId::V128Store64Lane, OperationId::V128Store64LaneMemory64, OperationId::V128Store64Lane),
    // clang-format on

    // Lowered by the table: the numeric instructions, each to the operation of its name.
    detail::unaryRow(binary::Opcode::I32Eqz, OperationId::I32Eqz),
    detail::foldingRow(binary::Opcode::I32Eq, OperationId::I32Eq, OperationId::I32EqImmediate),
    detail::foldingRow(binary::Opcode::I32Ne, OperationId::I32Ne, OperationId::I32NeImmediate),
    detail::foldingRow(binary::Opcode::I32LtS, OperationId::I32LtS, OperationId::I32LtSImmediate),
    detail::foldingRow(binary::Opcode::I32LtU, OperationId::I32LtU, OperationId::I32LtUImmediate),
    detail::foldingRow(binary::Opcode::I32GtS, OperationId::I32GtS, OperationId::I32GtSImmediate),
    detail::foldingRow(binary::Opcode::I32GtU, OperationId::I32GtU, OperationId::I32GtUImmediate),
    detail::foldingRow(binary::Opcode::I32LeS, OperationId::I32LeS, OperationId::I32LeSImmediate),
    detail::foldingRow(binary::Opcode::I32LeU, OperationId::I32LeU, OperationId::I32LeUImmediate),
    detail::foldingRow(binary::Opcode::I32GeS, OperationId::I32GeS, OperationId::I32GeSImmediate),
    detail::foldingRow(binary::Opcode::I32GeU, OperationId::I32GeU, OperationId::I32GeUImmediate),
    detail::unaryRow(binary::Opcode::I64Eqz, OperationId::I64Eqz),
    detail::foldingRow(binary::Opcode::I64Eq, OperationId::I64Eq, OperationId::I64EqImmediate),
    detail::foldingRow(binary::Opcode::I64Ne, OperationId::I64Ne, OperationId::I64NeImmediate),
    detail::foldingRow(binary::Opcode::I64LtS, OperationId::I64LtS, OperationId::I64LtSImmediate),
    detail::foldingRow(binary::Opcode::I64LtU, OperationId::I64LtU, OperationId::I64LtUImmediate),
    detail::foldingRow(binary::Opcode::I64GtS, OperationId::I64GtS, OperationId::I64GtSImmediate),
    detail::foldingRow(binary::Opcode::I64GtU, OperationId::I64GtU, OperationId::I64GtUImmediate),
    detail::foldingRow(binary::Opcode::I64LeS, OperationId::I64LeS, OperationId::I64LeSImmediate),
    detail::foldingRow(binary::Opcode::I64LeU, OperationId::I64LeU, OperationId::I64LeUImmediate),
    detail::foldingRow(binary::Opcode::I64GeS, OperationId::I64GeS, OperationId::I64GeSImmediate),
    detail::foldingRow(binary::Opcode::I64GeU, OperationId::I64GeU, OperationId::I64GeUImmediate),
    detail::binaryRow(binary::Opcode::F32Eq, OperationId::F32Eq),
    detail::binaryRow(binary::Opcode::F32Ne, OperationId::F32Ne),
    detail::binaryRow(binary::Opcode::F32Lt, OperationId::F32Lt),
    detail::binaryRow(binary::Opcode::F32Gt, OperationId::F32Gt),
    detail::binaryRow(binary::Opcode::F32Le, OperationId::F32Le),
    detail::binaryRow(binary::Opcode::F32Ge, OperationId::F32Ge),
    detail::binaryRow(binary::Opcode::F64Eq, OperationId::F64Eq),
    detail::binaryRow(binary::Opcode::F64Ne, OperationId::F64Ne),
    detail::binaryRow(binary::Opcode::F64Lt, OperationId::F64Lt),
    detail::binaryRow(binary::Opcode::F64Gt, OperationId::F64Gt),
    detail::binaryRow(binary::Opcode::F64Le, OperationId::F64Le),
    detail::binaryRow(binary::Opcode::F64Ge, OperationId::F64Ge),
    detail::unaryRow(binary::Opcode::I32Clz, OperationId::I32Clz),
    detail::unaryRow(binary::Opcode::I32Ctz, OperationId::I32Ctz),
    detail::unaryRow(binary::Opcode::I32Popcnt, OperationId::I32Popcnt),
    detail::foldingRow(binary::Opcode::I32Add, OperationId::I32Add, OperationId::I32AddImmediate),
    detail::foldingRow(binary::Opcode::I32Sub, OperationId::I32Sub, OperationId::I32SubImmediate),
    detail::foldingRow(binary::Opcode::I32Mul, OperationId::I32Mul, OperationId::I32MulImmediate),
    detail::divisionRow(binary::Opcode::I32DivS,
                        OperationId::I32DivS,
                        OperationId::I32DivSImmediate,
                        ImmediateFold::SignedDivisor),
    detail::divisionRow(
        binary::Opcode::I32DivU, OperationId::I32DivU, OperationId::I32DivUImmediate, ImmediateFold::Divisor),
    detail::divisionRow(binary::Opcode::I32RemS,
                        OperationId::I32RemS,
                        OperationId::I32RemSImmediate,
                        ImmediateFold::SignedDivisor),
    detail::divisionRow(
        binary::Opcode::I32RemU, OperationId::I32RemU, OperationId::I32RemUImmediate, ImmediateFold::Divisor),
    detail::foldingRow(binary::Opcode::I32And, OperationId::I32And, OperationId::I32AndImmediate),
    detail::foldingRow(binary::Opcode::I32Or, OperationId::I32Or, OperationId::I32OrImmediate),
    detail::foldingRow(binary::Opcode::I32Xor, OperationId::I32Xor, OperationId::I32XorImmediate),
    detail::foldingRow(binary::Opcode::I32Shl, OperationId::I32Shl, OperationId::I32ShlImmediate),
    detail::foldingRow(binary::Opcode::I32ShrS, OperationId::I32ShrS, OperationId::I32ShrSImmediate),
    detail::foldingRow(binary::Opcode::I32ShrU, OperationId::I32ShrU, OperationId::I32ShrUImmediate),
    detail::foldingRow(binary::Opcode::I32Rotl, OperationId::I32Rotl, OperationId::I32RotlImmediate),
    detail::foldingRow(binary::Opcode::I32Rotr, OperationId::I32Rotr, OperationId::I32RotrImmediate),
    detail::unaryRow(binary::Opcode::I64Clz, OperationId::I64Clz),
    detail::unaryRow(binary::Opcode::I64Ctz, OperationId::I64Ctz),
    detail::unaryRow(binary::Opcode::I64Popcnt, OperationId::I64Popcnt),
    detail::foldingRow(binary::Opcode::I64Add, OperationId::I64Add, OperationId::I64AddImmediate),
    detail::foldingRow(binary::Opcode::I64Sub, OperationId::I64Sub, OperationId::I64SubImmediate),
    detail::foldingRow(binary::Opcode::I64Mul, OperationId::I64Mul, OperationId::I64MulImmediate),
    detail::divisionRow(binary::Opcode::I64DivS,
                        OperationId::I64DivS,
                        OperationId::I64DivSImmediate,
                        ImmediateFold::SignedDivisor),
    detail::divisionRow(
        binary::Opcode::I64DivU, OperationId::I64DivU, OperationId::I64DivUImmediate, ImmediateFold::Divisor),
    detail::divisionRow(binary::Opcode::I64RemS,
                        OperationId::I64RemS,
                        OperationId::I64RemSImmediate,
                        ImmediateFold::SignedDivisor),
    detail::divisionRow(
        binary::Opcode::I64RemU, OperationId::I64RemU, OperationId::I64RemUImmediate, ImmediateFold::Divisor),
    detail::foldingRow(binary::Opcode::I64And, OperationId::I64And, OperationId::I64AndImmediate),
    detail::foldingRow(binary::Opcode::I64Or, OperationId::I64Or, OperationId::I64OrImmediate),
    detail::foldingRow(binary::Opcode::I64Xor, OperationId::I64Xor, OperationId::I64XorImmediate),
    detail::foldingRow(binary::Opcode::I64Shl, OperationId::I64Shl, OperationId::I64ShlImmediate),
    detail::foldingRow(binary::Opcode::I64ShrS, OperationId::I64ShrS, OperationId::I64ShrSImmediate),
    detail::foldingRow(binary::Opcode::I64ShrU, OperationId::I64ShrU, OperationId::I64ShrUImmediate),
    detail::foldingRow(binary::Opcode::I64Rotl, OperationId::I64Rotl, OperationId::I64RotlImmediate),
    detail::foldingRow(binary::Opcode::I64Rotr, OperationId::I64Rotr, OperationId::I64RotrImmediate),
    detail::unaryRow(binary::Opcode::F32Abs, OperationId::F32Abs),
    detail::unaryRow(binary::Opcode::F32Neg, OperationId::F32Neg),
    detail::unaryRow(binary::Opcode::F32Ceil, OperationId::F32Ceil),
    detail::unaryRow(binary::Opcode::F32Floor, OperationId::F32Floor),
    detail::unaryRow(binary::Opcode::F32Trunc, OperationId::F32Trunc),
    detail::unaryRow(binary::Opcode::F32Nearest, OperationId::F32Nearest),
    detail::unaryRow(binary::Opcode::F32Sqrt, OperationId::F32Sqrt),
    detail::binaryRow(binary::Opcode::F32Add, OperationId::F32Add),
    detail::binaryRow(binary::Opcode::F32Sub, OperationId::F32Sub),
    detail::binaryRow(binary::Opcode::F32Mul, OperationId::F32Mul),
    detail::binaryRow(binary::Opcode::F32Div, OperationId::F32Div),
    detail::binaryRow(binary::Opcode::F32Min, OperationId::F32Min),
    detail::binaryRow(binary::Opcode::F32Max, OperationId::F32Max),
    detail::binaryRow(binary::Opcode::F32Copysign, OperationId::F32Copysign),
    detail::unaryRow(binary::Opcode::F64Abs, OperationId::F64Abs),
    detail::unaryRow(binary::Opcode::F64Neg, OperationId::F64Neg),
    detail::unaryRow(binary::Opcode::F64Ceil, OperationId::F64Ceil),
    detail::unaryRow(binary::Opcode::F64Floor, OperationId::F64Floor),
    detail::unaryRow(binary::Opcode::F64Trunc, OperationId::F64Trunc),
    detail::unaryRow(binary::Opcode::F64Nearest, OperationId::F64Nearest),
    detail::unaryRow(binary::Opcode::F64Sqrt, OperationId::F64Sqrt),
    detail::binaryRow(binary::Opcode::F64Add, OperationId::F64Add),
    detail::binaryRow(binary::Opcode::F64Sub, OperationId::F64Sub),
    detail::binaryRow(binary::Opcode::F64Mul, OperationId::F64Mul),
    detail::binaryRow(binary::Opcode::F64Div, OperationId::F64Div),
    detail::binaryRow(binary::Opcode::F64Min, OperationId::F64Min),
    detail::binaryRow(binary::Opcode::F64Max, OperationId::F64Max),
    detail::binaryRow(binary::Opcode::F64Copysign, OperationId::F64Copysign),
    detail::unaryRow(binary::Opcode::I32WrapI64, OperationId::I32WrapI64),
    detail::unaryRow(binary::Opcode::I32TruncF32S, OperationId::I32TruncF32S),
    detail::unaryRow(binary::Opcode::I32TruncF32U, OperationId::I32TruncF32U),
    detail::unaryRow(binary::Opcode::I32TruncF64S, OperationId::I32TruncF64S),
    detail::unaryRow(binary::Opcode::I32TruncF64U, OperationId::I32TruncF64U),
    detail::unaryRow(binary::Opcode::I64ExtendI32S, OperationId::I64ExtendI32S),
    detail::unaryRow(binary::Opcode::I64ExtendI32U, OperationId::I64ExtendI32U),
    detail::unaryRow(binary::Opcode::I64TruncF32S, OperationId::I64TruncF32S),
    detail::unaryRow(binary::Opcode::I64TruncF32U, OperationId::I64TruncF32U),
    detail::unaryRow(binary::Opcode::I64TruncF64S, OperationId::I64TruncF64S),
    detail::unaryRow(binary::Opcode::I64TruncF64U, OperationId::I64TruncF64U),
    detail::unaryRow(binary::Opcode::F32ConvertI32S, OperationId::F32ConvertI32S),
    detail::unaryRow(binary::Opcode::F32ConvertI32U, OperationId::F32ConvertI32U),
    detail::unaryRow(binary::Opcode::F32ConvertI64S, OperationId::F32ConvertI64S),
    detail::unaryRow(binary::Opcode::F32ConvertI64U, OperationId::F32ConvertI64U),
    detail::unaryRow(binary::Opcode::F32DemoteF64, OperationId::F32DemoteF64),
    detail::unaryRow(binary::Opcode::F64ConvertI32S, OperationId::F64ConvertI32S),
    detail::unaryRow(binary::Opcode::F64ConvertI32U, OperationId::F64ConvertI32U),
    detail::unaryRow(binary::Opcode::F64ConvertI64S, OperationId::F64ConvertI64S),
    detail::unaryRow(binary::Opcode::F64ConvertI64U, OperationId::F64ConvertI64U),
    detail::unaryRow(binary::Opcode::F64PromoteF32, OperationId::F64PromoteF32),
    detail::unaryRow(binary::Opcode::I32ReinterpretF32, OperationId::I32ReinterpretF32),
    detail::unaryRow(binary::Opcode::I64ReinterpretF64, OperationId::I64ReinterpretF64),
    detail::unaryRow(binary::Opcode::F32ReinterpretI32, OperationId::F32ReinterpretI32),
    detail::unaryRow(binary::Opcode::F64ReinterpretI64, OperationId::F64ReinterpretI64),
    detail::unaryRow(binary::Opcode::I32Extend8S, OperationId::I32Extend8S),
    detail::unaryRow(binary::Opcode::I32Extend16S, OperationId::I32Extend16S),
    detail::unaryRow(binary::Opcode::I64Extend8S, OperationId::I64Extend8S),
    detail::unaryRow(binary::Opcode::I64Extend16S, OperationId::I64Extend16S),
    detail::unaryRow(binary::Opcode::I64Extend32S, OperationId::I64Extend32S),
    detail::unaryRow(binary::Opcode::I32TruncSatF32S, OperationId::I32TruncSatF32S),
    detail::unaryRow(binary::Opcode::I32TruncSatF32U, OperationId::I32TruncSatF32U),
    detail::unaryRow(binary::Opcode::I32TruncSatF64S, OperationId::I32TruncSatF64S),
    detail::unaryRow(binary::Opcode::I32TruncSatF64U, OperationId::I32TruncSatF64U),
    detail::unaryRow(binary::Opcode::I64TruncSatF32S, OperationId::I64TruncSatF32S),
    detail::unaryRow(binary::Opcode::I64TruncSatF32U, OperationId::I64TruncSatF32U),
    detail::unaryRow(binary::Opcode::I64TruncSatF64S, OperationId::I64TruncSatF64S),
    detail::unaryRow(binary::Opcode::I64TruncSatF64U, OperationId::I64TruncSatF64U),

    // The vector instructions with dedicated rows: v128.const and i8x16.shuffle, whose immediates are no
    // operator's, and the two operators that run their numerics kernel inline. Every other operator of a
    // kernel shape is lowered to its shape's generic operation (simdKernelOperationOf()), the lane operations
    // by SimdLaneTable, and wide arithmetic by WideArithmeticTable.
    detail::specialRow(binary::Opcode::V128Const, OperationId::Const128),
    detail::specialRow(binary::Opcode::I8x16Shuffle, OperationId::I8x16Shuffle),
    detail::binaryRow(binary::Opcode::I32x4Add, OperationId::I32x4Add),
    detail::binaryRow(binary::Opcode::F32x4Mul, OperationId::F32x4Mul),
});

namespace detail
{
    /// LoweringRows spread over every opcode: a Special row naming Nop for each opcode without one.
    [[nodiscard]] consteval std::array<LoweringRow, binary::OpcodeCount> spreadLoweringRows() noexcept
    {
        auto table = std::array<LoweringRow, binary::OpcodeCount> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, binary::OpcodeCount))
            table[index] = specialRow(static_cast<binary::Opcode>(index), OperationId::Nop);
        for (auto const& row: LoweringRows)
            table[std::to_underlying(row.opcode)] = row;
        return table;
    }

    /// Whether no opcode has two rows in LoweringRows.
    [[nodiscard]] consteval bool loweringRowsAreUnique() noexcept
    {
        auto seen = std::array<bool, binary::OpcodeCount> {};
        return std::ranges::all_of(LoweringRows, [&seen](LoweringRow const& row) {
            return !std::exchange(seen[std::to_underlying(row.opcode)], true);
        });
    }

    /// Whether a Load or Store row's operations are of its form and of the Memory family, and named
    /// after its instruction: `operation` its text, `memory64` its text and ".memory64". constexpr, not
    /// consteval: MSVC calls no immediate function from the lambda of loweringRowsFitTheirOperations()
    /// (C7595). That static_assert evaluates it, and LoweringRows.namingChecksDecide runs it at run time.
    [[nodiscard]] constexpr bool memoryRowFits(LoweringRow const& row) noexcept
    {
        auto const text = binary::OpcodeTable[std::to_underlying(row.opcode)].text;
        // One predicate per property, shared by the operations and the added twin, so that each side of each
        // is one a malformed row of LoweringRows.namingChecksDecide takes.
        auto const isMemory = [](OperationRow const& info, OperationForm form) {
            return info.form == form
                   && (info.family == OperationFamily::Memory || info.family == OperationFamily::Memory64);
        };
        auto const named = [text](std::string_view name, std::string_view suffix) {
            return name.starts_with(text) && name.substr(text.size()) == suffix;
        };
        auto const fits = [&row, &isMemory](OperationId operation) {
            return isMemory(operationRow(operation), row.form);
        };
        auto const& added = operationRow(row.added);
        // A scalar load's added twin, or none.
        auto const addedFits =
            row.added == row.operation
            || (row.form == OperationForm::Load && isMemory(added, OperationForm::LoadAdded)
                && named(added.text, ".added"));
        return fits(row.operation) && fits(row.memory64) && operationRow(row.operation).text == text
               && named(operationRow(row.memory64).text, ".memory64") && addedFits;
    }

    /// Whether every row the table lowers names operations of its own form, over operands the
    /// instruction's signature has: one for Unary, two for Binary and BinaryImmediate; a load or store, the
    /// operations of its access.
    [[nodiscard]] consteval bool loweringRowsFitTheirOperations() noexcept
    {
        return std::ranges::all_of(LoweringRows, [](LoweringRow const& row) {
            auto const operands =
                binary::signatureInfo(binary::OpcodeTable[std::to_underlying(row.opcode)].signature)
                    .paramCount;
            switch (row.form)
            {
                // A load's or store's operands are its address type's (a Special signature), so its
                // access row, which gave the form, stands for them.
                case OperationForm::Load:
                case OperationForm::Store: return memoryRowFits(row);
                case OperationForm::Unary:
                    return operands == 1 && operationRow(row.operation).form == OperationForm::Unary;
                case OperationForm::Binary:
                    return operands == 2 && operationRow(row.operation).form == OperationForm::Binary;
                case OperationForm::BinaryImmediate:
                    return operands == 2 && operationRow(row.operation).form == OperationForm::Binary
                           && operationRow(row.immediate).form == OperationForm::BinaryImmediate;
                default: return row.form == OperationForm::Special;
            }
        });
    }
} // namespace detail

static_assert(detail::loweringRowsAreUnique(), "LoweringRows holds one row per opcode at most");
static_assert(detail::loweringRowsFitTheirOperations(), "a lowering row names an operation of another shape");

namespace detail
{
    /// Whether every row of binary::MemoryAccessTable, scalar and vector, has its Load or Store row, and
    /// every Memory operation is a twin of one.
    [[nodiscard]] consteval bool everyAccessIsLowered() noexcept
    {
        auto const lowered = [](binary::MemoryAccess const& access) {
            return std::ranges::any_of(LoweringRows, [&access](LoweringRow const& row) {
                return row.opcode == access.opcode
                       && (row.form == OperationForm::Load || row.form == OperationForm::Store);
            });
        };
        auto const twinned = [](OperationRow const& operation) {
            return std::ranges::any_of(LoweringRows, [&operation](LoweringRow const& row) {
                return (row.form == OperationForm::Load || row.form == OperationForm::Store)
                       && (row.operation == operation.id || row.memory64 == operation.id
                           || row.added == operation.id);
            });
        };
        return std::ranges::all_of(binary::MemoryAccessTable, lowered)
               && std::ranges::all_of(OperationTable, [&twinned](OperationRow const& operation) {
                      return (operation.family != OperationFamily::Memory
                              && operation.family != OperationFamily::Memory64)
                             || twinned(operation);
                  });
    }
} // namespace detail

static_assert(detail::everyAccessIsLowered(),
              "a load or store without its LoweringRows row, or a memory operation of no row");

/// How lowering translates each instruction, indexed by binary::Opcode.
inline constexpr auto LoweringTable = detail::spreadLoweringRows();

/// How lowering translates @p opcode.
/// @param opcode The instruction.
/// @return Its row of LoweringTable.
[[nodiscard]] constexpr LoweringRow const& loweringRow(binary::Opcode opcode) noexcept
{
    return LoweringTable[std::to_underlying(opcode)];
}

/// The generic operation of a vector operator of @p shape, whose last word is the operator's numerics kernel.
/// @param shape A kernel shape: Unary, Binary, Ternary, Test or Shift.
/// @return Its operation; Nop for any other shape.
[[nodiscard]] constexpr OperationId simdKernelOperationOf(numerics::SimdShape shape) noexcept
{
    switch (shape)
    {
        case numerics::SimdShape::Unary: return OperationId::SimdUnary;
        case numerics::SimdShape::Binary: return OperationId::SimdBinary;
        case numerics::SimdShape::Ternary: return OperationId::SimdTernary;
        case numerics::SimdShape::Test: return OperationId::SimdTest;
        case numerics::SimdShape::Shift: return OperationId::SimdShift;
        default: return OperationId::Nop;
    }
}

/// Whether @p id is a generic vector operation, whose last word is a kernel (simdKernelOperationOf()).
/// @param id Any operation.
/// @return Whether it is simd.unary, simd.binary, simd.ternary, simd.test or simd.shift.
[[nodiscard]] constexpr bool isSimdKernelOperation(OperationId id) noexcept
{
    for (auto const shape: { numerics::SimdShape::Unary,
                             numerics::SimdShape::Binary,
                             numerics::SimdShape::Ternary,
                             numerics::SimdShape::Test,
                             numerics::SimdShape::Shift })
        if (simdKernelOperationOf(shape) == id)
            return true;
    return false;
}

// A kernel's address is a code word, as a tail-call handler's is: the interpreter runs on 64-bit hosts
// only.
static_assert(sizeof(numerics::SimdUnaryKernel) == sizeof(Word)
                  && sizeof(numerics::SimdBinaryKernel) == sizeof(Word)
                  && sizeof(numerics::SimdTernaryKernel) == sizeof(Word)
                  && sizeof(numerics::SimdTestKernel) == sizeof(Word)
                  && sizeof(numerics::SimdShiftKernel) == sizeof(Word),
              "a vector kernel's address is a code word: the interpreter needs 64-bit pointers");

/// The code word of @p opcode's numerics kernel: its address, which the generic operation of its shape
/// (simdKernelOperationOf()) holds as its last word and calls.
/// @param opcode Any instruction.
/// @return The word, or 0 for an instruction of no kernel shape.
[[nodiscard]] inline Word simdKernelWordOf(binary::Opcode opcode) noexcept
{
    switch (numerics::simdShape(opcode))
    {
        case numerics::SimdShape::Unary: return std::bit_cast<Word>(numerics::simdUnaryKernel(opcode));
        case numerics::SimdShape::Binary: return std::bit_cast<Word>(numerics::simdBinaryKernel(opcode));
        case numerics::SimdShape::Ternary: return std::bit_cast<Word>(numerics::simdTernaryKernel(opcode));
        case numerics::SimdShape::Test: return std::bit_cast<Word>(numerics::simdTestKernel(opcode));
        case numerics::SimdShape::Shift: return std::bit_cast<Word>(numerics::simdShiftKernel(opcode));
        default: return 0;
    }
}

/// One lane operation: a splat, an extract_lane or a replace_lane, and its lanes.
///
/// The interpreter runs each by a dedicated operation over the lanes the row names, so that a scalar
/// slot, not a boxed runtime::Value, comes in or goes out (numerics::SimdShape names these shapes but no
/// kernel).
struct SimdLaneRow
{
    binary::Opcode opcode;     ///< The instruction.
    OperationId operation;     ///< Its operation, named after it.
    numerics::SimdShape shape; ///< Splat, ExtractLane or ReplaceLane.
    uint8_t laneBytes;         ///< The width of the vector's lanes: 1, 2, 4 or 8.
    binary::Extension
        extension; ///< How an extracted lane narrower than 32 bits widens to the i32; Zero for any other.
};

namespace detail
{
    /// The row of a lane operation whose lanes are of @p laneBytes bytes.
    [[nodiscard]] consteval SimdLaneRow laneRow(binary::Opcode opcode,
                                                OperationId operation,
                                                numerics::SimdShape shape,
                                                uint8_t laneBytes) noexcept
    {
        return { .opcode = opcode,
                 .operation = operation,
                 .shape = shape,
                 .laneBytes = laneBytes,
                 .extension = binary::Extension::Zero };
    }

    /// The row of an extract_lane that sign-extends its lane of @p laneBytes bytes.
    [[nodiscard]] consteval SimdLaneRow signedLaneRow(binary::Opcode opcode,
                                                      OperationId operation,
                                                      numerics::SimdShape shape,
                                                      uint8_t laneBytes) noexcept
    {
        return { .opcode = opcode,
                 .operation = operation,
                 .shape = shape,
                 .laneBytes = laneBytes,
                 .extension = binary::Extension::Sign };
    }
} // namespace detail

/// Every lane operation, one row each.
inline constexpr auto SimdLaneTable = std::to_array<SimdLaneRow>({
    detail::laneRow(binary::Opcode::I8x16Splat, OperationId::I8x16Splat, numerics::SimdShape::Splat, 1),
    detail::laneRow(binary::Opcode::I16x8Splat, OperationId::I16x8Splat, numerics::SimdShape::Splat, 2),
    detail::laneRow(binary::Opcode::I32x4Splat, OperationId::I32x4Splat, numerics::SimdShape::Splat, 4),
    detail::laneRow(binary::Opcode::I64x2Splat, OperationId::I64x2Splat, numerics::SimdShape::Splat, 8),
    detail::laneRow(binary::Opcode::F32x4Splat, OperationId::F32x4Splat, numerics::SimdShape::Splat, 4),
    detail::laneRow(binary::Opcode::F64x2Splat, OperationId::F64x2Splat, numerics::SimdShape::Splat, 8),
    detail::signedLaneRow(binary::Opcode::I8x16ExtractLaneS,
                          OperationId::I8x16ExtractLaneS,
                          numerics::SimdShape::ExtractLane,
                          1),
    detail::laneRow(binary::Opcode::I8x16ExtractLaneU,
                    OperationId::I8x16ExtractLaneU,
                    numerics::SimdShape::ExtractLane,
                    1),
    detail::signedLaneRow(binary::Opcode::I16x8ExtractLaneS,
                          OperationId::I16x8ExtractLaneS,
                          numerics::SimdShape::ExtractLane,
                          2),
    detail::laneRow(binary::Opcode::I16x8ExtractLaneU,
                    OperationId::I16x8ExtractLaneU,
                    numerics::SimdShape::ExtractLane,
                    2),
    detail::laneRow(
        binary::Opcode::I32x4ExtractLane, OperationId::I32x4ExtractLane, numerics::SimdShape::ExtractLane, 4),
    detail::laneRow(
        binary::Opcode::I64x2ExtractLane, OperationId::I64x2ExtractLane, numerics::SimdShape::ExtractLane, 8),
    detail::laneRow(
        binary::Opcode::F32x4ExtractLane, OperationId::F32x4ExtractLane, numerics::SimdShape::ExtractLane, 4),
    detail::laneRow(
        binary::Opcode::F64x2ExtractLane, OperationId::F64x2ExtractLane, numerics::SimdShape::ExtractLane, 8),
    detail::laneRow(
        binary::Opcode::I8x16ReplaceLane, OperationId::I8x16ReplaceLane, numerics::SimdShape::ReplaceLane, 1),
    detail::laneRow(
        binary::Opcode::I16x8ReplaceLane, OperationId::I16x8ReplaceLane, numerics::SimdShape::ReplaceLane, 2),
    detail::laneRow(
        binary::Opcode::I32x4ReplaceLane, OperationId::I32x4ReplaceLane, numerics::SimdShape::ReplaceLane, 4),
    detail::laneRow(
        binary::Opcode::I64x2ReplaceLane, OperationId::I64x2ReplaceLane, numerics::SimdShape::ReplaceLane, 8),
    detail::laneRow(
        binary::Opcode::F32x4ReplaceLane, OperationId::F32x4ReplaceLane, numerics::SimdShape::ReplaceLane, 4),
    detail::laneRow(
        binary::Opcode::F64x2ReplaceLane, OperationId::F64x2ReplaceLane, numerics::SimdShape::ReplaceLane, 8),
});

/// The SimdLaneTable row of @p opcode.
/// @param opcode Any instruction.
/// @return Its row, or null for an instruction that is no lane operation.
[[nodiscard]] constexpr SimdLaneRow const* simdLaneRowOf(binary::Opcode opcode) noexcept
{
    auto const row = std::ranges::find(SimdLaneTable, opcode, &SimdLaneRow::opcode);
    return row == SimdLaneTable.end() ? nullptr : &*row;
}

/// One wide-arithmetic instruction and its operation, named after it (Operations.def).
struct WideArithmeticRow
{
    binary::Opcode opcode; ///< The instruction.
    OperationId operation; ///< Its operation.
};

/// Every wide-arithmetic instruction, one row each.
inline constexpr auto WideArithmeticTable = std::to_array<WideArithmeticRow>({
    { .opcode = binary::Opcode::I64Add128, .operation = OperationId::I64Add128 },
    { .opcode = binary::Opcode::I64Sub128, .operation = OperationId::I64Sub128 },
    { .opcode = binary::Opcode::I64MulWideS, .operation = OperationId::I64MulWideS },
    { .opcode = binary::Opcode::I64MulWideU, .operation = OperationId::I64MulWideU },
});

/// The WideArithmeticTable row of @p opcode.
/// @param opcode Any instruction.
/// @return Its row, or null for an instruction that is no wide arithmetic.
[[nodiscard]] constexpr WideArithmeticRow const* wideArithmeticRowOf(binary::Opcode opcode) noexcept
{
    auto const row = std::ranges::find(WideArithmeticTable, opcode, &WideArithmeticRow::opcode);
    return row == WideArithmeticTable.end() ? nullptr : &*row;
}

namespace detail
{
    /// Whether every row of @p lanes and @p wide names the operation of its instruction's name, of the Simd
    /// or Numeric family, with as many slots as its signature has operands, the destination's beside them,
    /// for an instruction no LoweringRows row lowers. constexpr, not consteval, and a loop: MSVC calls no
    /// immediate function from a lambda (C7595). The static_assert below evaluates it over the tables, and
    /// Simd.vectorRowChecksDecide runs it at run time.
    [[nodiscard]] constexpr bool vectorRowsNameTheirOperations(
        std::span<SimdLaneRow const> lanes, std::span<WideArithmeticRow const> wide) noexcept
    {
        auto const fits = [](binary::Opcode opcode, OperationId id, OperationFamily family) {
            auto const& info = binary::OpcodeTable[std::to_underlying(opcode)];
            auto const& operation = operationRow(id);
            return operation.text == info.text && operation.family == family
                   && operation.slots == binary::signatureInfo(info.signature).paramCount + 1U
                   && std::ranges::none_of(LoweringRows,
                                           [opcode](LoweringRow const& row) { return row.opcode == opcode; });
        };
        for (auto const& row: lanes)
            if (!fits(row.opcode, row.operation, OperationFamily::Simd))
                return false;
        for (auto const& row: wide)
            if (!fits(row.opcode, row.operation, OperationFamily::Numeric))
                return false;
        return true;
    }
} // namespace detail

static_assert(detail::vectorRowsNameTheirOperations(SimdLaneTable, WideArithmeticTable),
              "a lane or wide-arithmetic row names an operation of another instruction or shape");

/// A bulk operation over memories and its twin for memory 0 of i32 addresses, which reads the memory's bytes
/// and size from the registers (State::memory0) rather than through the store, and names no memory: lowering
/// emits the twin where every memory the instruction names is memory 0 and its addresses are i32. Adding a
/// twin is adding a row, its operation and its body (bulkOperation()).
struct MemoryZeroTwin
{
    OperationId generic; ///< The operation of any memories, which names them by index.
    OperationId memory0; ///< Its twin within memory 0 of i32 addresses.
};

/// The memory-0 twins of the bulk operations: memory.fill and memory.copy, the ones guest code runs most.
inline constexpr auto MemoryZeroTwins = std::to_array<MemoryZeroTwin>({
    { .generic = OperationId::MemoryFill, .memory0 = OperationId::MemoryFillMemory0 },
    { .generic = OperationId::MemoryCopy, .memory0 = OperationId::MemoryCopyMemory0 },
});

namespace detail
{
    /// Whether each memory-0 twin is a bulk operation of its generic's slots, with no immediate.
    [[nodiscard]] consteval bool memoryZeroTwinsFitTheirOperations() noexcept
    {
        return std::ranges::all_of(MemoryZeroTwins, [](MemoryZeroTwin const& twin) {
            auto const& generic = operationRow(twin.generic);
            auto const& memory0 = operationRow(twin.memory0);
            return generic.form == OperationForm::Bulk && memory0.form == OperationForm::Bulk
                   && memory0.slots == generic.slots && memory0.immediates == 0
                   && memory0.family == generic.family;
        });
    }
} // namespace detail

static_assert(detail::memoryZeroTwinsFitTheirOperations(),
              "a memory-0 twin has another shape than its operation");

/// Where an atomic access of the common case finds its memory's bytes.
enum class AtomicReach : uint8_t
{
    UnsharedMemory0, ///< In the registers (State::memory0): an unshared memory 0 of i32 addresses.
    Shared,          ///< Through the store: a shared memory of i32 addresses, which the operation names.
};

/// The operations of one atomic access of one width, run inline with their checks (inlineAtomicAccess()):
/// lowering emits one where the memory's addresses are i32 and it is memory 0 unshared or any memory shared,
/// and AtomicAccess for every other. Natural alignment is guaranteed by validation, so the alignment check is
/// the one of the effective address. Adding a width or an operation is adding a row and its two operations.
struct InlineAtomicRow
{
    binary::AtomicOperation operation; ///< What the access does.
    uint8_t widthBytes;                ///< The bytes it accesses: 1, 2, 4 or 8.
    OperationId unshared; ///< Its operation on an unshared memory 0 (AtomicReach::UnsharedMemory0).
    OperationId shared;   ///< Its operation on a shared memory (AtomicReach::Shared).

    /// Its operation where the memory is reached as @p reach says.
    /// @param reach Where the memory's bytes are.
    /// @return The operation.
    [[nodiscard]] constexpr OperationId operationFor(AtomicReach reach) const noexcept
    {
        return reach == AtomicReach::Shared ? shared : unshared;
    }
};

/// Every atomic access of every width, one row each. A width is the value's whatever its type: an i32 and an
/// i64 access of 4 bytes read, write and wrap their operands alike, their values held zero-extended in a
/// slot. Generated from InlineAtomics.def, as the operations it names are.
inline constexpr auto InlineAtomicTable = std::to_array<InlineAtomicRow>({
#define ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTH(Operation, Stem, Bits) \
    { .operation = binary::AtomicOperation::Operation,                 \
      .widthBytes = (Bits) / 8,                                        \
      .unshared = OperationId::Atomic##Stem##Bits,                     \
      .shared = OperationId::Shared##Stem##Bits },
#define ISOLINE_INTERPRETER_INLINE_ATOMIC(Operation, Stem, Text, Suffix) \
    ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTH(Operation, Stem, 8)          \
    ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTH(Operation, Stem, 16)         \
    ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTH(Operation, Stem, 32)         \
    ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTH(Operation, Stem, 64)
#include <isoline/interpreter/InlineAtomics.def>
#undef ISOLINE_INTERPRETER_INLINE_ATOMIC
#undef ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTH
});

/// The widths of an atomic access, in bytes: InlineAtomicTable holds this many rows per operation.
inline constexpr std::size_t InlineAtomicWidths = 4;

/// The InlineAtomicTable row of @p operation at @p widthBytes. The table is laid out by operation, then by
/// width (detail::inlineAtomicRowsFitTheirOperations() proves it), so the row is found by its index alone.
/// @param operation The access.
/// @param widthBytes Its width: 1, 2, 4 or 8, as every binary::AtomicAccessTable row's is.
/// @return Its row.
[[nodiscard]] constexpr InlineAtomicRow const& inlineAtomicRowOf(binary::AtomicOperation operation,
                                                                 uint8_t widthBytes) noexcept
{
    return InlineAtomicTable[(static_cast<std::size_t>(operation) * InlineAtomicWidths)
                             + static_cast<std::size_t>(std::countr_zero(widthBytes))];
}

namespace detail
{
    /// Whether every InlineAtomicTable row names two operations of the InlineAtomics family laid out as
    /// AtomicAccess, the unshared one with its offset alone and the shared one with the memory too; whether
    /// the table holds the widths of every binary::AtomicOperation in order, so that inlineAtomicRowOf()
    /// finds each by its index; whether every row of binary::AtomicAccessTable has a width that index
    /// names; and whether the family has no operation besides the table's.
    [[nodiscard]] consteval bool inlineAtomicRowsFitTheirOperations() noexcept
    {
        auto const laidOut = [](OperationId id, uint32_t immediates) {
            auto const& row = operationRow(id);
            return row.family == OperationFamily::InlineAtomics && row.form == OperationForm::Special
                   && row.slots == 1 && row.immediates == immediates;
        };
        auto const named = std::ranges::count_if(OperationTable, [](OperationRow const& row) {
            return row.family == OperationFamily::InlineAtomics;
        });
        auto const operations = static_cast<std::size_t>(binary::LastAtomicOperation) + 1;
        auto const indexed = std::ranges::all_of(
            std::views::iota(std::size_t { 0 }, InlineAtomicTable.size()), [](std::size_t index) {
                auto const& row = InlineAtomicTable[index];
                return static_cast<std::size_t>(row.operation) == index / InlineAtomicWidths
                       && std::cmp_equal(row.widthBytes, std::size_t { 1 } << (index % InlineAtomicWidths));
            });
        return indexed && InlineAtomicTable.size() == operations * InlineAtomicWidths
               && std::ranges::all_of(InlineAtomicTable,
                                      [&](InlineAtomicRow const& row) {
                                          return laidOut(row.unshared, 1) && laidOut(row.shared, 2);
                                      })
               && std::ranges::all_of(binary::AtomicAccessTable,
                                      [](binary::AtomicAccessRow const& row) {
                                          return std::has_single_bit(row.widthBytes)
                                                 && std::cmp_less(std::countr_zero(row.widthBytes),
                                                                  InlineAtomicWidths);
                                      })
               && static_cast<std::size_t>(named) == 2 * InlineAtomicTable.size();
    }
} // namespace detail

static_assert(detail::inlineAtomicRowsFitTheirOperations(),
              "an inline atomic row names an operation of another shape or sits off its index, or an atomic "
              "access has no row");

/// A mul fused with the add right after it that takes its product: one operation for both, which reads the
/// factors and the add's other operand, the one below them. Lowering fuses where neither factor is a constant
/// (a constant right factor folds into the mul's immediate twin instead). Adding a fusion is adding a row and
/// its operation; its body runs the two instructions' own kernels (multiplyAddOperation()).
struct MultiplyAddRow
{
    binary::Opcode multiply; ///< The mul.
    binary::Opcode add;      ///< The add of its product.
    OperationId fused;       ///< The operation of both.
};

/// The multiply-add fusions: i32 and i64, as a dot product's every step is (shootout-matrix).
inline constexpr auto MultiplyAddTable = std::to_array<MultiplyAddRow>({
    { .multiply = binary::Opcode::I32Mul, .add = binary::Opcode::I32Add, .fused = OperationId::I32MulAdded },
    { .multiply = binary::Opcode::I64Mul, .add = binary::Opcode::I64Add, .fused = OperationId::I64MulAdded },
});

namespace detail
{
    /// Whether each multiply-add row fuses a mul and an add of one type into a MultiplyAdded operation.
    [[nodiscard]] consteval bool multiplyAddRowsFitTheirOperations() noexcept
    {
        return std::ranges::all_of(MultiplyAddTable, [](MultiplyAddRow const& row) {
            auto const& multiply = binary::OpcodeTable[std::to_underlying(row.multiply)];
            auto const& add = binary::OpcodeTable[std::to_underlying(row.add)];
            return multiply.signature == add.signature
                   && operationRow(row.fused).form == OperationForm::MultiplyAdded
                   && operationRow(row.fused).slots == 4 && operationRow(row.fused).immediates == 0;
        });
    }
} // namespace detail

static_assert(detail::multiplyAddRowsFitTheirOperations(),
              "a multiply-add row fuses instructions of two types");

/// A comparison fused with the br_if or if that consumes its result: one operation for both.
///
/// Lowering fuses an i32 or i64 comparison, or eqz, with the br_if or if right after it, unless the br_if
/// must move its label's values, which only BranchMove operations do. A Binary comparison whose right
/// operand is a constant fuses into `immediate`, as its LoweringRow folds it.
struct FusionRow
{
    binary::Opcode compare;    ///< The comparison.
    binary::Opcode branch;     ///< The branch consuming its result: br_if or if.
    OperationId fused;         ///< The fused operation, to a block label (or, for if, its else or end).
    OperationId fusedLoop;     ///< Its twin to a loop label, which polls; `fused` again for if, whose
                               ///< target is never a loop's.
    OperationId immediate;     ///< The fused operation of a constant right operand; `fused` for eqz.
    OperationId immediateLoop; ///< Its loop twin; `fusedLoop` for eqz, `immediate` for if.

    /// Whether both rows fuse alike.
    [[nodiscard]] constexpr bool operator==(FusionRow const&) const = default;
};

namespace detail
{
    /// The fusion of eqz with @p branch.
    [[nodiscard]] consteval FusionRow unaryFusion(binary::Opcode compare,
                                                  binary::Opcode branch,
                                                  OperationId fused,
                                                  OperationId fusedLoop) noexcept
    {
        return { .compare = compare,
                 .branch = branch,
                 .fused = fused,
                 .fusedLoop = fusedLoop,
                 .immediate = fused,
                 .immediateLoop = fusedLoop };
    }

    /// The fusion of a two-operand comparison with @p branch.
    [[nodiscard]] consteval FusionRow binaryFusion(binary::Opcode compare,
                                                   binary::Opcode branch,
                                                   OperationId fused,
                                                   OperationId fusedLoop,
                                                   OperationId immediate,
                                                   OperationId immediateLoop) noexcept
    {
        return { .compare = compare,
                 .branch = branch,
                 .fused = fused,
                 .fusedLoop = fusedLoop,
                 .immediate = immediate,
                 .immediateLoop = immediateLoop };
    }
} // namespace detail

/// Every fusion of a comparison and a branch, one row each.
// clang-format off
inline constexpr auto FusionTable = std::to_array<FusionRow>({
    detail::unaryFusion(binary::Opcode::I32Eqz, binary::Opcode::BrIf, OperationId::I32EqzBrIf, OperationId::I32EqzBrIfLoop),
    detail::unaryFusion(binary::Opcode::I32Eqz, binary::Opcode::If, OperationId::I32EqzIf, OperationId::I32EqzIf),
    detail::binaryFusion(binary::Opcode::I32Eq, binary::Opcode::BrIf, OperationId::I32EqBrIf, OperationId::I32EqBrIfLoop, OperationId::I32EqImmediateBrIf, OperationId::I32EqImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I32Eq, binary::Opcode::If, OperationId::I32EqIf, OperationId::I32EqIf, OperationId::I32EqImmediateIf, OperationId::I32EqImmediateIf),
    detail::binaryFusion(binary::Opcode::I32Ne, binary::Opcode::BrIf, OperationId::I32NeBrIf, OperationId::I32NeBrIfLoop, OperationId::I32NeImmediateBrIf, OperationId::I32NeImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I32Ne, binary::Opcode::If, OperationId::I32NeIf, OperationId::I32NeIf, OperationId::I32NeImmediateIf, OperationId::I32NeImmediateIf),
    detail::binaryFusion(binary::Opcode::I32LtS, binary::Opcode::BrIf, OperationId::I32LtSBrIf, OperationId::I32LtSBrIfLoop, OperationId::I32LtSImmediateBrIf, OperationId::I32LtSImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I32LtS, binary::Opcode::If, OperationId::I32LtSIf, OperationId::I32LtSIf, OperationId::I32LtSImmediateIf, OperationId::I32LtSImmediateIf),
    detail::binaryFusion(binary::Opcode::I32LtU, binary::Opcode::BrIf, OperationId::I32LtUBrIf, OperationId::I32LtUBrIfLoop, OperationId::I32LtUImmediateBrIf, OperationId::I32LtUImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I32LtU, binary::Opcode::If, OperationId::I32LtUIf, OperationId::I32LtUIf, OperationId::I32LtUImmediateIf, OperationId::I32LtUImmediateIf),
    detail::binaryFusion(binary::Opcode::I32GtS, binary::Opcode::BrIf, OperationId::I32GtSBrIf, OperationId::I32GtSBrIfLoop, OperationId::I32GtSImmediateBrIf, OperationId::I32GtSImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I32GtS, binary::Opcode::If, OperationId::I32GtSIf, OperationId::I32GtSIf, OperationId::I32GtSImmediateIf, OperationId::I32GtSImmediateIf),
    detail::binaryFusion(binary::Opcode::I32GtU, binary::Opcode::BrIf, OperationId::I32GtUBrIf, OperationId::I32GtUBrIfLoop, OperationId::I32GtUImmediateBrIf, OperationId::I32GtUImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I32GtU, binary::Opcode::If, OperationId::I32GtUIf, OperationId::I32GtUIf, OperationId::I32GtUImmediateIf, OperationId::I32GtUImmediateIf),
    detail::binaryFusion(binary::Opcode::I32LeS, binary::Opcode::BrIf, OperationId::I32LeSBrIf, OperationId::I32LeSBrIfLoop, OperationId::I32LeSImmediateBrIf, OperationId::I32LeSImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I32LeS, binary::Opcode::If, OperationId::I32LeSIf, OperationId::I32LeSIf, OperationId::I32LeSImmediateIf, OperationId::I32LeSImmediateIf),
    detail::binaryFusion(binary::Opcode::I32LeU, binary::Opcode::BrIf, OperationId::I32LeUBrIf, OperationId::I32LeUBrIfLoop, OperationId::I32LeUImmediateBrIf, OperationId::I32LeUImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I32LeU, binary::Opcode::If, OperationId::I32LeUIf, OperationId::I32LeUIf, OperationId::I32LeUImmediateIf, OperationId::I32LeUImmediateIf),
    detail::binaryFusion(binary::Opcode::I32GeS, binary::Opcode::BrIf, OperationId::I32GeSBrIf, OperationId::I32GeSBrIfLoop, OperationId::I32GeSImmediateBrIf, OperationId::I32GeSImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I32GeS, binary::Opcode::If, OperationId::I32GeSIf, OperationId::I32GeSIf, OperationId::I32GeSImmediateIf, OperationId::I32GeSImmediateIf),
    detail::binaryFusion(binary::Opcode::I32GeU, binary::Opcode::BrIf, OperationId::I32GeUBrIf, OperationId::I32GeUBrIfLoop, OperationId::I32GeUImmediateBrIf, OperationId::I32GeUImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I32GeU, binary::Opcode::If, OperationId::I32GeUIf, OperationId::I32GeUIf, OperationId::I32GeUImmediateIf, OperationId::I32GeUImmediateIf),
    detail::unaryFusion(binary::Opcode::I64Eqz, binary::Opcode::BrIf, OperationId::I64EqzBrIf, OperationId::I64EqzBrIfLoop),
    detail::unaryFusion(binary::Opcode::I64Eqz, binary::Opcode::If, OperationId::I64EqzIf, OperationId::I64EqzIf),
    detail::binaryFusion(binary::Opcode::I64Eq, binary::Opcode::BrIf, OperationId::I64EqBrIf, OperationId::I64EqBrIfLoop, OperationId::I64EqImmediateBrIf, OperationId::I64EqImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I64Eq, binary::Opcode::If, OperationId::I64EqIf, OperationId::I64EqIf, OperationId::I64EqImmediateIf, OperationId::I64EqImmediateIf),
    detail::binaryFusion(binary::Opcode::I64Ne, binary::Opcode::BrIf, OperationId::I64NeBrIf, OperationId::I64NeBrIfLoop, OperationId::I64NeImmediateBrIf, OperationId::I64NeImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I64Ne, binary::Opcode::If, OperationId::I64NeIf, OperationId::I64NeIf, OperationId::I64NeImmediateIf, OperationId::I64NeImmediateIf),
    detail::binaryFusion(binary::Opcode::I64LtS, binary::Opcode::BrIf, OperationId::I64LtSBrIf, OperationId::I64LtSBrIfLoop, OperationId::I64LtSImmediateBrIf, OperationId::I64LtSImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I64LtS, binary::Opcode::If, OperationId::I64LtSIf, OperationId::I64LtSIf, OperationId::I64LtSImmediateIf, OperationId::I64LtSImmediateIf),
    detail::binaryFusion(binary::Opcode::I64LtU, binary::Opcode::BrIf, OperationId::I64LtUBrIf, OperationId::I64LtUBrIfLoop, OperationId::I64LtUImmediateBrIf, OperationId::I64LtUImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I64LtU, binary::Opcode::If, OperationId::I64LtUIf, OperationId::I64LtUIf, OperationId::I64LtUImmediateIf, OperationId::I64LtUImmediateIf),
    detail::binaryFusion(binary::Opcode::I64GtS, binary::Opcode::BrIf, OperationId::I64GtSBrIf, OperationId::I64GtSBrIfLoop, OperationId::I64GtSImmediateBrIf, OperationId::I64GtSImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I64GtS, binary::Opcode::If, OperationId::I64GtSIf, OperationId::I64GtSIf, OperationId::I64GtSImmediateIf, OperationId::I64GtSImmediateIf),
    detail::binaryFusion(binary::Opcode::I64GtU, binary::Opcode::BrIf, OperationId::I64GtUBrIf, OperationId::I64GtUBrIfLoop, OperationId::I64GtUImmediateBrIf, OperationId::I64GtUImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I64GtU, binary::Opcode::If, OperationId::I64GtUIf, OperationId::I64GtUIf, OperationId::I64GtUImmediateIf, OperationId::I64GtUImmediateIf),
    detail::binaryFusion(binary::Opcode::I64LeS, binary::Opcode::BrIf, OperationId::I64LeSBrIf, OperationId::I64LeSBrIfLoop, OperationId::I64LeSImmediateBrIf, OperationId::I64LeSImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I64LeS, binary::Opcode::If, OperationId::I64LeSIf, OperationId::I64LeSIf, OperationId::I64LeSImmediateIf, OperationId::I64LeSImmediateIf),
    detail::binaryFusion(binary::Opcode::I64LeU, binary::Opcode::BrIf, OperationId::I64LeUBrIf, OperationId::I64LeUBrIfLoop, OperationId::I64LeUImmediateBrIf, OperationId::I64LeUImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I64LeU, binary::Opcode::If, OperationId::I64LeUIf, OperationId::I64LeUIf, OperationId::I64LeUImmediateIf, OperationId::I64LeUImmediateIf),
    detail::binaryFusion(binary::Opcode::I64GeS, binary::Opcode::BrIf, OperationId::I64GeSBrIf, OperationId::I64GeSBrIfLoop, OperationId::I64GeSImmediateBrIf, OperationId::I64GeSImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I64GeS, binary::Opcode::If, OperationId::I64GeSIf, OperationId::I64GeSIf, OperationId::I64GeSImmediateIf, OperationId::I64GeSImmediateIf),
    detail::binaryFusion(binary::Opcode::I64GeU, binary::Opcode::BrIf, OperationId::I64GeUBrIf, OperationId::I64GeUBrIfLoop, OperationId::I64GeUImmediateBrIf, OperationId::I64GeUImmediateBrIfLoop),
    detail::binaryFusion(binary::Opcode::I64GeU, binary::Opcode::If, OperationId::I64GeUIf, OperationId::I64GeUIf, OperationId::I64GeUImmediateIf, OperationId::I64GeUImmediateIf),
});
// clang-format on

/// The index of a FusionTable row in FusionIndex, where there is none.
inline constexpr auto NoFusion = uint16_t { 0xFFFF };

namespace detail
{
    /// The branches a comparison fuses with, by their index in FusionIndex.
    inline constexpr auto FusedBranches =
        std::to_array<binary::Opcode>({ binary::Opcode::BrIf, binary::Opcode::If });

    /// FusionTable spread over every comparison opcode, once per FusedBranches entry: the row's index, or
    /// NoFusion.
    [[nodiscard]] consteval std::array<std::array<uint16_t, binary::OpcodeCount>, FusedBranches.size()>
    spreadFusionRows() noexcept
    {
        auto index = std::array<std::array<uint16_t, binary::OpcodeCount>, FusedBranches.size()> {};
        for (auto& branch: index)
            branch.fill(NoFusion);
        for (auto const row: std::views::iota(std::size_t { 0 }, FusionTable.size()))
        {
            auto const& fusion = FusionTable[row];
            auto const branch = std::ranges::find(FusedBranches, fusion.branch) - FusedBranches.begin();
            index[static_cast<std::size_t>(branch)][std::to_underlying(fusion.compare)] =
                static_cast<uint16_t>(row);
        }
        return index;
    }

    /// Whether every row fuses a comparison the table lowers with a branch it fuses, once, into operations
    /// of the comparison's operands and a target, and an if's twins are its plain operations.
    [[nodiscard]] consteval bool fusionRowsAreWellFormed() noexcept
    {
        auto pairs = std::array<std::array<bool, binary::OpcodeCount>, FusedBranches.size()> {};
        return std::ranges::all_of(FusionTable, [&pairs](FusionRow const& row) {
            auto const branch = std::ranges::find(FusedBranches, row.branch);
            if (branch == FusedBranches.end())
                return false;
            auto& seen = pairs[static_cast<std::size_t>(branch - FusedBranches.begin())];
            if (std::exchange(seen[std::to_underlying(row.compare)], true))
                return false;
            auto const& lowering = LoweringTable[std::to_underlying(row.compare)];
            auto const operands = lowering.form == OperationForm::Unary ? 1U : 2U;
            auto const fits = [](OperationId operation, uint32_t slots, uint32_t immediates) {
                auto const& operationInfo = operationRow(operation);
                return operationInfo.form == OperationForm::Branch && operationInfo.slots == slots
                       && operationInfo.immediates == immediates;
            };
            // An immediate form reads the left operand's slot and carries the right one: eqz has none.
            auto const immediateImmediates = operands == 1 ? 1U : 2U;
            auto const loopTwinsAreRight =
                row.branch != binary::Opcode::If
                || (row.fusedLoop == row.fused && row.immediateLoop == row.immediate);
            auto const eqzTwinsAreRight =
                operands == 2 || (row.immediate == row.fused && row.immediateLoop == row.fusedLoop);
            return (lowering.form == OperationForm::Unary || lowering.form == OperationForm::BinaryImmediate)
                   && fits(row.fused, operands, 1) && fits(row.fusedLoop, operands, 1)
                   && fits(row.immediate, 1, immediateImmediates)
                   && fits(row.immediateLoop, 1, immediateImmediates) && loopTwinsAreRight
                   && eqzTwinsAreRight;
        });
    }

    /// FusionRow indices by branch and comparison.
    inline constexpr auto FusionIndex = spreadFusionRows();

    /// Whether @p text is @p parts, concatenated.
    [[nodiscard]] constexpr bool spells(std::string_view text,
                                        std::initializer_list<std::string_view> parts) noexcept
    {
        for (auto const part: parts)
        {
            if (!text.starts_with(part))
                return false;
            text.remove_prefix(part.size());
        }
        return text.empty();
    }

    /// Whether every row's operations are the ones its texts name, so that no row swaps a block twin
    /// for its loop twin, which would leave a loop's back-edge without its poll: `fused` is the
    /// comparison's text, then the branch's; `immediate` the same with `.imm` after the comparison (eqz,
    /// with no right operand, has none); and a br_if's loop twins the same, then `.loop`.
    [[nodiscard]] consteval bool fusionRowsAreNamedByTheirParts() noexcept
    {
        return std::ranges::all_of(FusionTable, [](FusionRow const& row) {
            auto const compare = binary::OpcodeTable[std::to_underlying(row.compare)].text;
            auto const branch = binary::OpcodeTable[std::to_underlying(row.branch)].text;
            auto const textOf = [](OperationId operation) {
                return operationRow(operation).text;
            };
            auto const unary = LoweringTable[std::to_underlying(row.compare)].form == OperationForm::Unary;
            auto const immediate = unary ? std::string_view {} : std::string_view { ".imm" };
            auto const loop =
                row.branch == binary::Opcode::BrIf ? std::string_view { ".loop" } : std::string_view {};
            return spells(textOf(row.fused), { compare, ".", branch })
                   && spells(textOf(row.fusedLoop), { compare, ".", branch, loop })
                   && spells(textOf(row.immediate), { compare, immediate, ".", branch })
                   && spells(textOf(row.immediateLoop), { compare, immediate, ".", branch, loop });
        });
    }
} // namespace detail

static_assert(detail::fusionRowsAreWellFormed(), "a fusion row names an operation of another shape");
static_assert(detail::fusionRowsAreNamedByTheirParts(),
              "a fusion row names another comparison's, branch's or label kind's operation");

/// The fusion of @p compare with the @p branch right after it.
/// @param compare The comparison.
/// @param branch The instruction after it.
/// @return Its FusionTable row, or null where the two do not fuse.
[[nodiscard]] constexpr FusionRow const* fusionOf(binary::Opcode compare, binary::Opcode branch) noexcept
{
    auto const kind = std::ranges::find(detail::FusedBranches, branch);
    if (kind == detail::FusedBranches.end())
        return nullptr;
    auto const row = detail::FusionIndex[static_cast<std::size_t>(kind - detail::FusedBranches.begin())]
                                        [std::to_underlying(compare)];
    return row == NoFusion ? nullptr : &FusionTable[row];
}

/// The operations of a conditional branch, one per kind of label and of value move.
///
/// Which one lowering emits is data: the loop twins poll (LoopPoll::Yes), and the Move forms move the
/// label's values when the branch is taken, where they do not sit in the label's slots already.
struct ConditionalBranchRow
{
    binary::Opcode opcode;  ///< The branch.
    OperationId branch;     ///< To a block label, its values in place.
    OperationId branchLoop; ///< To a loop label, its values in place.
    OperationId move;       ///< To a block label, moving its values.
    OperationId moveLoop;   ///< To a loop label, moving its values.
};

/// Every conditional branch, one row each.
inline constexpr auto ConditionalBranchTable = std::to_array<ConditionalBranchRow>({
    { .opcode = binary::Opcode::BrIf,
      .branch = OperationId::BrIf,
      .branchLoop = OperationId::BrIfLoop,
      .move = OperationId::BrIfMove,
      .moveLoop = OperationId::BrIfMoveLoop },
    { .opcode = binary::Opcode::BrOnNull,
      .branch = OperationId::BrOnNull,
      .branchLoop = OperationId::BrOnNullLoop,
      .move = OperationId::BrOnNullMove,
      .moveLoop = OperationId::BrOnNullMoveLoop },
    { .opcode = binary::Opcode::BrOnNonNull,
      .branch = OperationId::BrOnNonNull,
      .branchLoop = OperationId::BrOnNonNullLoop,
      .move = OperationId::BrOnNonNullMove,
      .moveLoop = OperationId::BrOnNonNullMoveLoop },
});

/// The conditional branch @p opcode's operations.
/// @param opcode br_if, br_on_null or br_on_non_null (checked by the caller: a row exists).
/// @return Its row of ConditionalBranchTable, or null.
[[nodiscard]] constexpr ConditionalBranchRow const* conditionalBranchOf(binary::Opcode opcode) noexcept
{
    auto const row = std::ranges::find(ConditionalBranchTable, opcode, &ConditionalBranchRow::opcode);
    return row == ConditionalBranchTable.end() ? nullptr : &*row;
}

/// One call operation: the instruction it lowers, what names its callee, and what it does with the caller's
/// frame. call and return_call lower to their Internal operation for a function of the module's own code,
/// and to their Import twin for an imported one.
struct CallRow
{
    OperationId operation; ///< The operation.
    binary::Opcode opcode; ///< The instruction it lowers.
    CalleeKind callee;     ///< What names its callee.
    CallMode mode;         ///< Whether it keeps the caller's frame or replaces it.
};

/// Every call operation, one row each.
inline constexpr auto CallTable = std::to_array<CallRow>({
    { .operation = OperationId::CallInternal,
      .opcode = binary::Opcode::Call,
      .callee = CalleeKind::Internal,
      .mode = CallMode::Call },
    { .operation = OperationId::CallImport,
      .opcode = binary::Opcode::Call,
      .callee = CalleeKind::Import,
      .mode = CallMode::Call },
    { .operation = OperationId::CallIndirect,
      .opcode = binary::Opcode::CallIndirect,
      .callee = CalleeKind::Table,
      .mode = CallMode::Call },
    { .operation = OperationId::CallRef,
      .opcode = binary::Opcode::CallRef,
      .callee = CalleeKind::Reference,
      .mode = CallMode::Call },
    { .operation = OperationId::ReturnCallInternal,
      .opcode = binary::Opcode::ReturnCall,
      .callee = CalleeKind::Internal,
      .mode = CallMode::Tail },
    { .operation = OperationId::ReturnCallImport,
      .opcode = binary::Opcode::ReturnCall,
      .callee = CalleeKind::Import,
      .mode = CallMode::Tail },
    { .operation = OperationId::ReturnCallIndirect,
      .opcode = binary::Opcode::ReturnCallIndirect,
      .callee = CalleeKind::Table,
      .mode = CallMode::Tail },
    { .operation = OperationId::ReturnCallRef,
      .opcode = binary::Opcode::ReturnCallRef,
      .callee = CalleeKind::Reference,
      .mode = CallMode::Tail },
});

/// The slot operands of a call operation whose callee @p callee names: the first argument's, then the table
/// index's or the reference's where the callee is on the operand stack.
[[nodiscard]] constexpr uint32_t callSlots(CalleeKind callee) noexcept
{
    return callee == CalleeKind::Table || callee == CalleeKind::Reference ? 2 : 1;
}

/// The immediates of a call operation whose callee @p callee names: the type and table indices of a
/// call_indirect, the one index of every other.
[[nodiscard]] consteval uint32_t callImmediates(CalleeKind callee) noexcept
{
    return callee == CalleeKind::Table ? 2 : 1;
}

namespace detail
{
    /// Whether every row's operation is a call of the operands its callee needs, a tail call exactly when
    /// its instruction is a return_call, and every pair of instruction and callee has one row.
    [[nodiscard]] consteval bool callRowsAreWellFormed() noexcept
    {
        constexpr auto TailCalls = std::to_array<binary::Opcode>({ binary::Opcode::ReturnCall,
                                                                   binary::Opcode::ReturnCallIndirect,
                                                                   binary::Opcode::ReturnCallRef });
        // A loop, not std::ranges::all_of: MSVC calls no immediate function (callImmediates()) from a lambda
        // (C7595).
        for (auto const& row: CallTable)
        {
            auto const& info = operationRow(row.operation);
            auto const tail = std::ranges::find(TailCalls, row.opcode) != TailCalls.end();
            auto const pairs = std::ranges::count_if(CallTable, [&row](CallRow const& other) {
                return other.opcode == row.opcode && other.callee == row.callee;
            });
            if (info.form != OperationForm::Call || info.slots != callSlots(row.callee)
                || info.immediates != callImmediates(row.callee) || tail != (row.mode == CallMode::Tail)
                || pairs != 1)
                return false;
        }
        return true;
    }
} // namespace detail

static_assert(detail::callRowsAreWellFormed(), "a call row names an operation of another shape or mode");

/// The call operation of @p opcode whose callee @p callee names.
/// @param opcode A call instruction.
/// @param callee What names its callee.
/// @return Its row of CallTable, or null where none lowers the pair.
[[nodiscard]] constexpr CallRow const* callOf(binary::Opcode opcode, CalleeKind callee) noexcept
{
    auto const row = std::ranges::find_if(CallTable, [&](CallRow const& candidate) {
        return candidate.opcode == opcode && candidate.callee == callee;
    });
    return row == CallTable.end() ? nullptr : &*row;
}

/// What follows an instruction in its block.
enum class Continuation : uint8_t
{
    Next, ///< The next instruction may run.
    Dead, ///< Nothing up to the block's else or end runs: lowering skips it.
};

/// The instructions after which the rest of their block is dead code, which lowering skips up to the
/// matching else or end: those that trap, branch away or leave the function unconditionally.
inline constexpr auto Terminators = std::to_array<binary::Opcode>({
    binary::Opcode::Unreachable,
    binary::Opcode::Br,
    binary::Opcode::BrTable,
    binary::Opcode::Return,
    binary::Opcode::ReturnCall,
    binary::Opcode::ReturnCallIndirect,
    binary::Opcode::ReturnCallRef,
    binary::Opcode::Throw,
    binary::Opcode::ThrowRef,
});

namespace detail
{
    /// Terminators spread over every opcode.
    [[nodiscard]] consteval std::array<Continuation, binary::OpcodeCount> spreadTerminators() noexcept
    {
        auto table = std::array<Continuation, binary::OpcodeCount> {};
        table.fill(Continuation::Next);
        for (auto const opcode: Terminators)
            table[std::to_underlying(opcode)] = Continuation::Dead;
        return table;
    }

    /// The continuation of every opcode.
    inline constexpr auto ContinuationTable = spreadTerminators();
} // namespace detail

/// What follows @p opcode in its block.
/// @param opcode The instruction.
/// @return Dead for a Terminators entry, Next otherwise.
[[nodiscard]] constexpr Continuation continuationAfter(binary::Opcode opcode) noexcept
{
    return detail::ContinuationTable[std::to_underlying(opcode)];
}

} // namespace isoline::interpreter
