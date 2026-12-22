// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/interpreter/Bounds.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Context.hpp>
#include <isoline/interpreter/DispatchAvailability.hpp>
#include <isoline/interpreter/LittleEndian.hpp>
#include <isoline/interpreter/LoweringTable.hpp>
#include <isoline/interpreter/SlotCodec.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/numerics/Integer.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/numerics/SimdLanes.hpp>
#include <isoline/numerics/SimdShape.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/AtomicExecution.hpp>
#include <isoline/runtime/AtomicKernels.hpp>
#include <isoline/runtime/AtomicTrapOrder.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Segment.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/Waiting.hpp>

// The body of every operation, written once: operation<Id>(State&), which every dispatch instantiates,
// the switch and threaded ones in their loops (placedOperation()) and the tail-call backend in its handlers.
// A body reads its operands after the header word at State::pc, and leaves pc at the operation that runs
// next.
//
// Nothing here names an operation's semantics twice. A numeric operation runs its instruction's kernel
// (ScalarKernel, by the opcode LoweringRows lowers to it); a fused comparison and branch runs its
// comparison's kernel and branches as FusionTable says; a conditional branch tests its condition as
// ConditionalBranchTable says; the rest are bodies of their own (specialOperation()).

namespace isoline::interpreter
{

/// The typed kernel of a numeric instruction (numerics/), the same the reference interpreter runs: a
/// function of one or two boxed operands (runtime::I32 and the rest) to a boxed result, a truth value,
/// or a std::expected of either and the trap. nullptr for an instruction that is not numeric.
template <binary::Opcode>
inline constexpr auto ScalarKernel = nullptr;

// clang-format off
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Eqz> = &numerics::eqz<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Eq> = &numerics::eq<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Ne> = &numerics::ne<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32LtS> = &numerics::ltS<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32LtU> = &numerics::ltU<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32GtS> = &numerics::gtS<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32GtU> = &numerics::gtU<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32LeS> = &numerics::leS<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32LeU> = &numerics::leU<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32GeS> = &numerics::geS<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32GeU> = &numerics::geU<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Clz> = &numerics::clz<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Ctz> = &numerics::ctz<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Popcnt> = &numerics::popcnt<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Add> = &numerics::add<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Sub> = &numerics::sub<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Mul> = &numerics::mul<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32DivS> = &numerics::divS<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32DivU> = &numerics::divU<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32RemS> = &numerics::remS<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32RemU> = &numerics::remU<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32And> = &numerics::bitAnd<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Or> = &numerics::bitOr<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Xor> = &numerics::bitXor<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Shl> = &numerics::shl<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32ShrS> = &numerics::shrS<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32ShrU> = &numerics::shrU<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Rotl> = &numerics::rotl<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Rotr> = &numerics::rotr<runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Extend8S> = &numerics::extendSigned<runtime::I32, int8_t>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32Extend16S> = &numerics::extendSigned<runtime::I32, int16_t>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Eqz> = &numerics::eqz<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Eq> = &numerics::eq<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Ne> = &numerics::ne<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64LtS> = &numerics::ltS<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64LtU> = &numerics::ltU<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64GtS> = &numerics::gtS<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64GtU> = &numerics::gtU<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64LeS> = &numerics::leS<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64LeU> = &numerics::leU<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64GeS> = &numerics::geS<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64GeU> = &numerics::geU<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Clz> = &numerics::clz<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Ctz> = &numerics::ctz<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Popcnt> = &numerics::popcnt<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Add> = &numerics::add<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Sub> = &numerics::sub<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Mul> = &numerics::mul<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64DivS> = &numerics::divS<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64DivU> = &numerics::divU<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64RemS> = &numerics::remS<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64RemU> = &numerics::remU<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64And> = &numerics::bitAnd<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Or> = &numerics::bitOr<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Xor> = &numerics::bitXor<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Shl> = &numerics::shl<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64ShrS> = &numerics::shrS<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64ShrU> = &numerics::shrU<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Rotl> = &numerics::rotl<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Rotr> = &numerics::rotr<runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Extend8S> = &numerics::extendSigned<runtime::I64, int8_t>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Extend16S> = &numerics::extendSigned<runtime::I64, int16_t>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64Extend32S> = &numerics::extendSigned<runtime::I64, int32_t>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Eq> = &numerics::feq<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Ne> = &numerics::fne<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Lt> = &numerics::flt<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Gt> = &numerics::fgt<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Le> = &numerics::fle<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Ge> = &numerics::fge<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Abs> = &numerics::fabs<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Neg> = &numerics::fneg<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Ceil> = &numerics::ceil<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Floor> = &numerics::floor<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Trunc> = &numerics::trunc<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Nearest> = &numerics::nearest<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Sqrt> = &numerics::sqrt<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Add> = &numerics::fadd<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Sub> = &numerics::fsub<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Mul> = &numerics::fmul<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Div> = &numerics::fdiv<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Min> = &numerics::fmin<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Max> = &numerics::fmax<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32Copysign> = &numerics::copysign<runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Eq> = &numerics::feq<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Ne> = &numerics::fne<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Lt> = &numerics::flt<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Gt> = &numerics::fgt<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Le> = &numerics::fle<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Ge> = &numerics::fge<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Abs> = &numerics::fabs<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Neg> = &numerics::fneg<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Ceil> = &numerics::ceil<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Floor> = &numerics::floor<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Trunc> = &numerics::trunc<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Nearest> = &numerics::nearest<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Sqrt> = &numerics::sqrt<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Add> = &numerics::fadd<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Sub> = &numerics::fsub<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Mul> = &numerics::fmul<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Div> = &numerics::fdiv<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Min> = &numerics::fmin<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Max> = &numerics::fmax<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64Copysign> = &numerics::copysign<runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32WrapI64> = &numerics::wrap;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32TruncF32S> = &numerics::truncTrapping<runtime::I32, int32_t, runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32TruncF32U> = &numerics::truncTrapping<runtime::I32, uint32_t, runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32TruncF64S> = &numerics::truncTrapping<runtime::I32, int32_t, runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32TruncF64U> = &numerics::truncTrapping<runtime::I32, uint32_t, runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64ExtendI32S> = &numerics::extendS;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64ExtendI32U> = &numerics::extendU;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64TruncF32S> = &numerics::truncTrapping<runtime::I64, int64_t, runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64TruncF32U> = &numerics::truncTrapping<runtime::I64, uint64_t, runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64TruncF64S> = &numerics::truncTrapping<runtime::I64, int64_t, runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64TruncF64U> = &numerics::truncTrapping<runtime::I64, uint64_t, runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32ConvertI32S> = &numerics::convert<runtime::F32, int32_t, runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32ConvertI32U> = &numerics::convert<runtime::F32, uint32_t, runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32ConvertI64S> = &numerics::convert<runtime::F32, int64_t, runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32ConvertI64U> = &numerics::convert<runtime::F32, uint64_t, runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32DemoteF64> = &numerics::demote;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64ConvertI32S> = &numerics::convert<runtime::F64, int32_t, runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64ConvertI32U> = &numerics::convert<runtime::F64, uint32_t, runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64ConvertI64S> = &numerics::convert<runtime::F64, int64_t, runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64ConvertI64U> = &numerics::convert<runtime::F64, uint64_t, runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64PromoteF32> = &numerics::promote;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32ReinterpretF32> = &numerics::reinterpret<runtime::I32, runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64ReinterpretF64> = &numerics::reinterpret<runtime::I64, runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F32ReinterpretI32> = &numerics::reinterpret<runtime::F32, runtime::I32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::F64ReinterpretI64> = &numerics::reinterpret<runtime::F64, runtime::I64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32TruncSatF32S> = &numerics::truncSaturating<runtime::I32, int32_t, runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32TruncSatF32U> = &numerics::truncSaturating<runtime::I32, uint32_t, runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32TruncSatF64S> = &numerics::truncSaturating<runtime::I32, int32_t, runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I32TruncSatF64U> = &numerics::truncSaturating<runtime::I32, uint32_t, runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64TruncSatF32S> = &numerics::truncSaturating<runtime::I64, int64_t, runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64TruncSatF32U> = &numerics::truncSaturating<runtime::I64, uint64_t, runtime::F32>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64TruncSatF64S> = &numerics::truncSaturating<runtime::I64, int64_t, runtime::F64>;
template <>
inline constexpr auto ScalarKernel<binary::Opcode::I64TruncSatF64U> = &numerics::truncSaturating<runtime::I64, uint64_t, runtime::F64>;
// clang-format on

/// The kernel of a BinaryImmediate twin, the instruction's own (ScalarKernel) but for a division's and a
/// remainder's: their divisor folds only where it cannot trap (LoweringRow::fold), so the twin runs
/// unchecked.
template <binary::Opcode Opcode>
inline constexpr auto FoldedKernel = ScalarKernel<Opcode>;

// clang-format off
template <>
inline constexpr auto FoldedKernel<binary::Opcode::I32DivS> = &numerics::divSUnchecked<runtime::I32>;
template <>
inline constexpr auto FoldedKernel<binary::Opcode::I32DivU> = &numerics::divUUnchecked<runtime::I32>;
template <>
inline constexpr auto FoldedKernel<binary::Opcode::I32RemS> = &numerics::remSUnchecked<runtime::I32>;
template <>
inline constexpr auto FoldedKernel<binary::Opcode::I32RemU> = &numerics::remUUnchecked<runtime::I32>;
template <>
inline constexpr auto FoldedKernel<binary::Opcode::I64DivS> = &numerics::divSUnchecked<runtime::I64>;
template <>
inline constexpr auto FoldedKernel<binary::Opcode::I64DivU> = &numerics::divUUnchecked<runtime::I64>;
template <>
inline constexpr auto FoldedKernel<binary::Opcode::I64RemS> = &numerics::remSUnchecked<runtime::I64>;
template <>
inline constexpr auto FoldedKernel<binary::Opcode::I64RemU> = &numerics::remUUnchecked<runtime::I64>;
// clang-format on

namespace detail
{
    /// The kernel an operation of @p Form runs for instruction @p Opcode: FoldedKernel for an immediate twin,
    /// ScalarKernel otherwise.
    template <OperationForm Form, binary::Opcode Opcode>
    [[nodiscard]] consteval auto kernelOf() noexcept
    {
        if constexpr (Form == OperationForm::BinaryImmediate)
            return FoldedKernel<Opcode>;
        else
            return ScalarKernel<Opcode>;
    }

    /// The operand and result types of a kernel.
    template <typename>
    struct KernelSignature;

    template <typename Result, typename Operand>
    struct KernelSignature<Result (*)(Operand) noexcept>
    {
        using Left = Operand;
        using Right = Operand;
        static constexpr auto Arity = 1;
    };

    template <typename Result, typename LeftOperand, typename RightOperand>
    struct KernelSignature<Result (*)(LeftOperand, RightOperand) noexcept>
    {
        using Left = LeftOperand;
        using Right = RightOperand;
        static constexpr auto Arity = 2;
    };

    /// The signature of @p Kernel.
    template <auto Kernel>
    using SignatureOf = KernelSignature<std::remove_cv_t<decltype(Kernel)>>;

    /// Whether @p T is a std::expected: a kernel that may trap.
    template <typename T>
    inline constexpr auto IsExpected = false;

    template <typename T, typename E>
    inline constexpr auto IsExpected<std::expected<T, E>> = true;

    /// The boxed value of type @p Box a slot holds: a 32-bit value from the low half of its slot, where it
    /// is stored zero-extended, an immediate included.
    template <typename Box>
    [[nodiscard]] constexpr Box decode(Word word) noexcept
    {
        return Box { static_cast<decltype(Box {}.bits)>(word) };
    }

    /// The slot holding @p value: a 32-bit value zero-extended, a truth value as the i32 0 or 1.
    template <typename Box>
    [[nodiscard]] constexpr Slot encode(Box value) noexcept
    {
        if constexpr (std::is_same_v<Box, bool>)
            return Slot { value ? 1U : 0U };
        else
            return Slot { value.bits };
    }

    /// For operations fused or folded from an instruction, LoweringRows and the tables after it: an index
    /// past the end when no row holds the operation.
    inline constexpr auto NoRow = std::size_t { 0xFFFF'FFFF };

    /// The instruction whose Unary or Binary row lowers to @p id, or whose BinaryImmediate row folds into
    /// it: the instruction whose kernel it runs.
    [[nodiscard]] consteval std::size_t numericRowOf(OperationId id) noexcept
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, LoweringRows.size()))
        {
            auto const& row = LoweringRows[index];
            auto const numeric = row.form == OperationForm::Unary || row.form == OperationForm::Binary
                                 || row.form == OperationForm::BinaryImmediate;
            if (numeric && (row.operation == id || row.immediate == id))
                return index;
        }
        return NoRow;
    }

    /// The Load or Store row of LoweringRows whose memory 0 operations @p id is one of, or NoRow.
    [[nodiscard]] consteval std::size_t memoryRowOf(OperationId id) noexcept
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, LoweringRows.size()))
        {
            auto const& row = LoweringRows[index];
            auto const memory = row.form == OperationForm::Load || row.form == OperationForm::Store;
            if (memory && (row.operation == id || row.memory64 == id || row.added == id))
                return index;
        }
        return NoRow;
    }

    /// The FusionTable row whose comparison and branch fuse into @p id, or NoRow.
    [[nodiscard]] consteval std::size_t fusionRowOf(OperationId id) noexcept
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, FusionTable.size()))
        {
            auto const& row = FusionTable[index];
            if (row.fused == id || row.fusedLoop == id || row.immediate == id || row.immediateLoop == id)
                return index;
        }
        return NoRow;
    }

    /// The ConditionalBranchTable row with @p id among its operations, or NoRow.
    [[nodiscard]] consteval std::size_t conditionalBranchRowOf(OperationId id) noexcept
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, ConditionalBranchTable.size()))
        {
            auto const& row = ConditionalBranchTable[index];
            if (row.branch == id || row.branchLoop == id || row.move == id || row.moveLoop == id)
                return index;
        }
        return NoRow;
    }

    /// The CallTable row of @p id, or NoRow.
    [[nodiscard]] consteval std::size_t callRowOf(OperationId id) noexcept
    {
        auto const row = std::ranges::find(CallTable, id, &CallRow::operation);
        return row == CallTable.end() ? NoRow : static_cast<std::size_t>(row - CallTable.begin());
    }

    /// Whether every operation of the Call form has its row of CallTable, which its body runs by. A loop, not
    /// std::ranges::all_of: MSVC calls no immediate function (callRowOf()) from a lambda (C7595).
    [[nodiscard]] consteval bool everyCallHasARow() noexcept
    {
        for (auto const& row: OperationTable)
            if (row.form == OperationForm::Call && callRowOf(row.id) == NoRow)
                return false;
        return true;
    }

    static_assert(everyCallHasARow(), "a call operation without its CallTable row has no body");

    /// False, for an operation: what a static_assert in a branch no operation reaches tests.
    template <OperationId>
    inline constexpr auto NoOperation = false;
} // namespace detail

/// The 32-bit slot operand @p Index of the operation at @p pc: they follow the header two to a word, the
/// first in the low half.
template <uint32_t Index>
[[nodiscard]] inline uint32_t slotOperand(Word const* pc) noexcept
{
    auto const word = pc[1 + (Index / 2)];
    if constexpr (Index % 2 == 0)
        return static_cast<uint32_t>(word);
    else
        return static_cast<uint32_t>(word >> 32U);
}

/// The immediate @p Index of operation @p Id at @p pc: they follow its slot operands, one word each.
template <OperationId Id, uint32_t Index>
[[nodiscard]] inline Word immediateOperand(Word const* pc) noexcept
{
    constexpr auto Row = operationRow(Id);
    static_assert(Index < Row.immediates);
    return pc[1 + ((Row.slots + 1) / 2) + Index];
}

/// Goes on with the operation after @p Id's.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow next(State& state) noexcept
{
    // A constant of its own: MSVC otherwise reads the row at run time where next() is all a body does (Nop).
    constexpr auto Words = operationRow(Id).words;
    state.pc += Words;
    return Flow::Continue;
}

/// Polls at a loop back-edge, as every transfer to a loop label does: the poll's common case inline
/// (runtime::PollGate::poll()), in every dispatch.
/// @return Flow::Continue to go on, or what leaving with the poll's trap gives.
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow pollBackEdge(State& state) noexcept
{
    if (auto const polled = state.context->gate.poll(runtime::PollSite::LoopBackEdge, state.stepsLeft);
        !polled) [[unlikely]]
        return leaveTrapped(*state.context, state.stepsLeft, polled.error());
    return Flow::Continue;
}

/// Jumps to @p target, a branch's target word (BranchTargetMask), polling first where @p Poll says so.
template <LoopPoll Poll>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow branchTo(State& state, Word target) noexcept
{
    if constexpr (Poll == LoopPoll::Yes)
    {
        if (auto const polled = pollBackEdge(state); polled != Flow::Continue) [[unlikely]]
            return polled;
    }
    state.pc = state.context->code + (target & BranchTargetMask);
    return Flow::Continue;
}

/// Moves @p count slots from @p source to @p destination, which may overlap: a label's values, which
/// branches move down to the label's slots.
inline void moveSlots(Slot* fp, uint32_t destination, uint32_t source, uint64_t count) noexcept
{
    std::memmove(fp + destination, fp + source, count * sizeof(Slot));
}

/// Writes what @p Kernel gives for @p operands to slot @p destination, and goes on; or leaves with its trap.
template <OperationId Id, auto Kernel, typename... Operands>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow applyKernel(State& state,
                                                        uint32_t destination,
                                                        Operands... operands) noexcept
{
    auto const result = Kernel(operands...);
    if constexpr (detail::IsExpected<std::remove_cv_t<decltype(result)>>)
    {
        // A numeric kernel's trap is a code alone (runtime::trap(), numerics/): left as its Flow, which the
        // dispatch records, so that the handler keeps no Trap in its frame and makes no call (trapFlow()).
        if (!result) [[unlikely]]
            return trapFlow(result.error().code);
        state.fp[destination] = detail::encode(*result);
        return next<Id>(state);
    }
    else
    {
        state.fp[destination] = detail::encode(result);
        return next<Id>(state);
    }
}

/// A numeric operation: its instruction's kernel over its operand slots, or over its left operand's slot and
/// its immediate, into its destination slot.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow numericOperation(State& state) noexcept
{
    constexpr auto RowIndex = detail::numericRowOf(Id);
    static_assert(RowIndex != detail::NoRow, "a numeric operation is some instruction's lowering");
    constexpr auto Form = operationRow(Id).form;
    constexpr auto Opcode = LoweringRows[RowIndex].opcode;
    constexpr auto Kernel = detail::kernelOf<Form, Opcode>();
    using Signature = detail::SignatureOf<Kernel>;
    auto const* fp = state.fp;
    auto const destination = slotOperand<0>(state.pc);
    auto const left = detail::decode<typename Signature::Left>(fp[slotOperand<1>(state.pc)]);
    if constexpr (Form == OperationForm::Unary)
        return applyKernel<Id, Kernel>(state, destination, left);
    else if constexpr (Form == OperationForm::Binary)
        return applyKernel<Id, Kernel>(
            state,
            destination,
            left,
            detail::decode<typename Signature::Right>(fp[slotOperand<2>(state.pc)]));
    else
        return applyKernel<Id, Kernel>(
            state,
            destination,
            left,
            detail::decode<typename Signature::Right>(immediateOperand<Id, 0>(state.pc)));
}

/// A mul and the add of its product (MultiplyAddTable): the add's kernel over the addend slot and the mul's
/// kernel over the factor slots, into the destination slot.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow multiplyAddOperation(State& state) noexcept
{
    constexpr auto Row = *std::ranges::find(MultiplyAddTable, Id, &MultiplyAddRow::fused);
    constexpr auto Multiply = ScalarKernel<Row.multiply>;
    constexpr auto Add = ScalarKernel<Row.add>;
    using Box = detail::SignatureOf<Multiply>::Left;
    auto* const fp = state.fp;
    auto const product = Multiply(detail::decode<Box>(fp[slotOperand<1>(state.pc)]),
                                  detail::decode<Box>(fp[slotOperand<2>(state.pc)]));
    fp[slotOperand<0>(state.pc)] =
        detail::encode(Add(detail::decode<Box>(fp[slotOperand<3>(state.pc)]), product));
    return next<Id>(state);
}

/// The unsigned integer of @p Width bytes: what a memory access of that width moves.
template <uint32_t Width>
using MemoryWord = std::conditional_t<
    Width == 1,
    uint8_t,
    std::conditional_t<Width == 2, uint16_t, std::conditional_t<Width == 4, uint32_t, uint64_t>>>;

/// Whether an access of @p Width bytes at @p address + @p offset fits a memory of @p size bytes, as the
/// reference interpreter decides it; never overflowing.
///
/// A memory of i32 addresses has an address and an offset below 2^32 (validation), so their sum and the
/// width fit 64 bits and one comparison decides. A memory of i64 addresses (memory64) adds the two with a
/// check for the carry, and compares the width against what is left. What is left, not the effective
/// offset against size - Width: that bound is the same in every memory64 row of a width, and Clang's -O3
/// computes one per width after every call and return of the switch dispatch, spills them and reloads them
/// in the rows, which made each call and return 11 instructions dearer; what is left depends on the access.
///
/// A predicate and no std::optional of the offset: GCC keeps an optional's value and flag in memory across
/// the unlikely branch, and reads them back as one 16-byte load, which no store forwards (issue #21).
template <binary::AddressType Addressing, uint32_t Width>
[[nodiscard]] constexpr bool accessFits(uint64_t address, uint64_t offset, uint64_t size) noexcept
{
    auto const effective = address + offset;
    if constexpr (Addressing == binary::AddressType::I32)
        return effective + Width <= size;
    else
        return effective >= address && effective <= size && size - effective >= Width;
}

/// The offset an access of @p Width bytes that fits (accessFits()) reads or writes at, @p effective into a
/// memory of @p size bytes.
///
/// Spectre (docs/interpreter.md): the offset is masked by accessMask(), a data-dependent select computed from
/// the same bound as the check but not from its outcome, which the compiler knows on the path the branch
/// takes and would fold away. For i32 addresses the effective offset is below 2^33 (an address and an offset
/// below 2^32 each) and a memory's size below 2^63, so the sign of the bytes left after the access decides
/// alone: accessMask()'s other terms, for offsets and counts of 2^63 or more, are never set. One subtraction
/// and its sign spread, fewer instructions and registers on every load and store.
template <binary::AddressType Addressing, uint32_t Width>
[[nodiscard]] constexpr uint64_t maskedOffset(uint64_t effective, uint64_t size) noexcept
{
    if constexpr (Addressing == binary::AddressType::I32)
        return effective & runtime::maskOfSign(bytesLeftAfter<Width>(effective, size));
    else
        return effective & accessMask(effective, size, Width);
}

/// The v128 in the two slots from slot @p slot of the frame @p fp: lane 0's bits first.
[[nodiscard]] inline runtime::V128 vectorAt(Slot const* fp, uint32_t slot) noexcept
{
    return runtime::V128 { .lanes = { fp[slot], fp[slot + 1] } };
}

/// Writes @p vector to the two slots from slot @p slot of the frame @p fp.
inline void storeVector(Slot* fp, uint32_t slot, runtime::V128 vector) noexcept
{
    fp[slot] = vector.lanes[0];
    fp[slot + 1] = vector.lanes[1];
}

/// How an access reaches the bytes of an unshared memory, which only its own agent reaches: plainly,
/// little-endian on every host.
struct PlainBytes
{
    /// The little-endian @p T at @p bytes.
    template <typename T>
    [[nodiscard]] static T load(std::byte const* bytes) noexcept
    {
        return loadLittleEndian<T>(bytes);
    }

    /// Writes @p value little-endian to @p bytes.
    template <typename T>
    static void store(std::byte* bytes, T value) noexcept
    {
        storeLittleEndian<T>(bytes, value);
    }
};

/// How a plain access reaches the bytes of a shared memory, which other agents may access at once: through
/// the relaxed primitives, one access where aligned to its width and one per byte otherwise (D5), so that a
/// racy guest is never a data race of the interpreter's.
struct SharedBytes
{
    /// The little-endian @p T at @p bytes, read relaxed.
    template <typename T>
    [[nodiscard]] static T load(std::byte const* bytes) noexcept
    {
        return runtime::sharedPlainLoad<T>(bytes);
    }

    /// Writes @p value little-endian to @p bytes, relaxed.
    template <typename T>
    static void store(std::byte* bytes, T value) noexcept
    {
        runtime::sharedPlainStore<T>(bytes, value);
    }
};

/// The v128 a vector load of @p Access reads from @p bytes, its width's worth, little-endian on every host:
/// the 16 bytes whole; 8 bytes of narrow lanes, each widened as Access says; one lane's worth copied to every
/// lane, or to lane 0 of a zeroed vector; or, for a lane load, @p vector with lane @p lane replaced.
template <binary::MemoryAccess Access, typename Bytes>
[[nodiscard]] inline runtime::V128 loadVector(std::byte const* bytes,
                                              [[maybe_unused]] runtime::V128 vector,
                                              [[maybe_unused]] uint8_t lane) noexcept
{
    using Lane = MemoryWord<Access.memoryLaneWidth()>;
    if constexpr (Access.shape == binary::VectorShape::Whole)
        return runtime::V128 { .lanes = { Bytes::template load<uint64_t>(bytes),
                                          Bytes::template load<uint64_t>(bytes + 8) } };
    else if constexpr (Access.shape == binary::VectorShape::Extend8x8
                       || Access.shape == binary::VectorShape::Extend16x4
                       || Access.shape == binary::VectorShape::Extend32x2)
    {
        // The 8 bytes in one access, so that a shared memory's are one relaxed load where aligned (D5).
        using Wide = MemoryWord<2 * Access.memoryLaneWidth()>;
        auto const word = Bytes::template load<uint64_t>(bytes);
        auto result = runtime::V128 {};
        for (auto const index: std::views::iota(0U, numerics::LaneCount<Wide>))
            numerics::setLane<Wide>(result,
                                    index,
                                    numerics::widened<Wide, Access.extension>(
                                        static_cast<Lane>(word >> (8U * sizeof(Lane) * index))));
        return result;
    }
    else if constexpr (Access.shape == binary::VectorShape::Splat)
    {
        auto const value = Bytes::template load<Lane>(bytes);
        auto result = runtime::V128 {};
        for (auto const index: std::views::iota(0U, numerics::LaneCount<Lane>))
            numerics::setLane<Lane>(result, index, value);
        return result;
    }
    else if constexpr (Access.shape == binary::VectorShape::Zero)
        return runtime::V128 { .lanes = { uint64_t { Bytes::template load<Lane>(bytes) }, 0 } };
    else
    {
        static_assert(Access.shape == binary::VectorShape::Lane);
        numerics::setLane<Lane>(vector, lane, Bytes::template load<Lane>(bytes));
        return vector;
    }
}

/// Writes what a vector store of @p Access stores of @p vector to @p bytes, little-endian on every host: the
/// 16 bytes whole, or lane @p lane.
template <binary::MemoryAccess Access, typename Bytes>
inline void storeVectorBytes(std::byte* bytes, runtime::V128 vector, [[maybe_unused]] uint8_t lane) noexcept
{
    if constexpr (Access.shape == binary::VectorShape::Whole)
    {
        Bytes::template store<uint64_t>(bytes, vector.lanes[0]);
        Bytes::template store<uint64_t>(bytes + 8, vector.lanes[1]);
    }
    else
    {
        static_assert(Access.shape == binary::VectorShape::Lane);
        using Lane = MemoryWord<Access.width>;
        Bytes::template store<Lane>(bytes, numerics::laneOf<Lane>(vector, lane));
    }
}

/// The access of memory 0 operation @p Id (a Load or Store row's) to the memory @p base of @p size bytes:
/// a load writes the value it reads, widened as binary::MemoryAccessTable says, to slot operand 0; a store
/// writes the low bytes of slot operand 1. A vector load writes the two slots from slot operand 0, a lane
/// load reading the vector it changes from the two after them, and a vector store reads the two from slot
/// operand 1. @p Bytes reaches the bytes (PlainBytes, SharedBytes). Scalar and vector alike, the offset is
/// bounds-checked, and masked against speculation, by accessFits() at the access's own width. The pc stays at
/// the operation.
/// @param offset The access's static offset.
/// @param lane The lane a lane access reads or writes; ignored by any other.
/// @return Flow::Continue, or what leaving with OutOfBoundsMemoryAccess gives.
template <OperationId Id, typename Bytes = PlainBytes>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow accessMemory(
    State& state, std::byte* base, uint64_t size, uint64_t offset, [[maybe_unused]] uint8_t lane) noexcept
{
    constexpr auto Row = LoweringRows[detail::memoryRowOf(Id)];
    constexpr auto Access = *binary::memoryAccessOf(Row.opcode);
    constexpr auto Addressing = Id == Row.memory64 ? binary::AddressType::I64 : binary::AddressType::I32;
    constexpr auto Width = uint32_t { Access.width };
    constexpr auto Vector = Access.value == binary::ValueKind::V128;
    // The added twin's address is the sum of its two addend slots, wrapped to 32 bits as i32.add leaves it.
    constexpr auto Added = Id == Row.added && Id != Row.operation;
    auto* const fp = state.fp;
    // An i32 address is held zero-extended in its slot (detail::encode()), and read as 32 bits all the same:
    // the bounds check's single comparison is exact only below 2^32, so no slot a producer left with high
    // bits set may reach it.
    auto const slot = fp[slotOperand<Access.access == binary::MemoryAccessKind::Load ? 1 : 0>(state.pc)];
    auto address = slot;
    if constexpr (Added)
        address = static_cast<uint32_t>(slot + fp[slotOperand<2>(state.pc)]);
    else if constexpr (Addressing == binary::AddressType::I32)
        address = static_cast<uint32_t>(slot);
    auto* bytes = base;
    if constexpr (Addressing == binary::AddressType::I32 && runtime::HasOptimizationBarrier)
    {
        // One subtraction for the check and the mask (bytesLeftAfter()): the barrier keeps the mask computed
        // from the data on the path the check lets through.
        auto const effective = address + offset;
        auto const left = bytesLeftAfter<Width>(effective, size);
        if (left < 0) [[unlikely]]
            return trapFlow(runtime::TrapCode::OutOfBoundsMemoryAccess);
        bytes += effective & runtime::maskOfSign(left);
    }
    else
    {
        if (!accessFits<Addressing, Width>(address, offset, size)) [[unlikely]]
            return trapFlow(runtime::TrapCode::OutOfBoundsMemoryAccess);
        bytes += maskedOffset<Addressing, Width>(address + offset, size);
    }
    if constexpr (Vector && Access.access == binary::MemoryAccessKind::Store)
        storeVectorBytes<Access, Bytes>(bytes, vectorAt(fp, slotOperand<1>(state.pc)), lane);
    else if constexpr (Vector)
    {
        // A lane load's vector sits in the two slots above its address, which the result replaces.
        auto const destination = slotOperand<0>(state.pc);
        auto vector = runtime::V128 {};
        if constexpr (Access.shape == binary::VectorShape::Lane)
            vector = vectorAt(fp, destination + 1);
        storeVector(fp, destination, loadVector<Access, Bytes>(bytes, vector, lane));
    }
    else
    {
        using Moved = MemoryWord<Width>;
        if constexpr (Access.access == binary::MemoryAccessKind::Store)
            Bytes::template store<Moved>(bytes, static_cast<Moved>(fp[slotOperand<1>(state.pc)]));
        else
        {
            auto const loaded = Bytes::template load<Moved>(bytes);
            auto value = uint64_t { loaded };
            if constexpr (Access.extension == binary::Extension::Sign)
                value = static_cast<uint64_t>(
                    static_cast<int64_t>(static_cast<std::make_signed_t<Moved>>(loaded)));
            // A 32-bit value is held zero-extended.
            if constexpr (Access.value == binary::ValueKind::I32 || Access.value == binary::ValueKind::F32)
                value = static_cast<uint32_t>(value);
            fp[slotOperand<0>(state.pc)] = value;
        }
    }
    return Flow::Continue;
}

/// A load or store of memory 0 (a Load or Store row's operation): its access to the registers' memory 0, at
/// the lane its second immediate names where it is a lane access.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow memoryOperation(State& state) noexcept
{
    auto lane = uint8_t { 0 };
    if constexpr (operationRow(Id).immediates == 2)
        lane = static_cast<uint8_t>(immediateOperand<Id, 1>(state.pc));
    if (auto const flow = accessMemory<Id>(
            state, state.memory0, state.memory0Size, immediateOperand<Id, 0>(state.pc), lane);
        flow != Flow::Continue) [[unlikely]]
        return flow;
    return next<Id>(state);
}

namespace detail
{
    /// An access of a memory other than memory 0, by the memory 0 operation whose body it runs.
    using IndexedAccessFunction = Flow (*)(State&, std::byte*, uint64_t, uint64_t, uint8_t) noexcept;

    /// accessMemory() of every memory 0 operation reaching the bytes as @p Bytes does, by OperationId; null
    /// for every other operation.
    template <typename Bytes>
    [[nodiscard]] consteval std::array<IndexedAccessFunction, OperationCount>
    indexedAccessFunctions() noexcept
    {
        return []<std::size_t... Index>(std::index_sequence<Index...>) {
            return std::array<IndexedAccessFunction, OperationCount> { [] {
                // No named constant for the id: MSVC takes one the else branch does not read for unused
                // (C4189).
                if constexpr (memoryRowOf(static_cast<OperationId>(Index)) != NoRow)
                    return IndexedAccessFunction { &accessMemory<static_cast<OperationId>(Index), Bytes> };
                else
                    return IndexedAccessFunction { nullptr };
            }()... };
        }(std::make_index_sequence<OperationCount> {});
    }

    /// indexedAccessFunctions() of an unshared memory's bytes, built once.
    inline constexpr auto IndexedAccessFunctions = indexedAccessFunctions<PlainBytes>();

    /// indexedAccessFunctions() of a shared memory's bytes, built once.
    inline constexpr auto SharedAccessFunctions = indexedAccessFunctions<SharedBytes>();
} // namespace detail

/// A load or store of a memory other than memory 0 (LoadIndexed, StoreIndexed): its memory 0 twin's access,
/// to the memory's bytes as the store holds them now.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow indexedMemoryOperation(State& state) noexcept
{
    auto const named = indexedAccessOf(immediateOperand<Id, 1>(state.pc));
    // Lowering sends only an unshared memory's accesses here (a shared one's are LoadShared, StoreShared).
    auto const bytes =
        state.context->store.memory(state.context->instance->memories[named.memory]).unsharedBytes();
    auto const access = detail::IndexedAccessFunctions[std::to_underlying(named.access)];
    if (auto const flow =
            access(state, bytes.data(), bytes.size(), immediateOperand<Id, 0>(state.pc), named.lane);
        flow != Flow::Continue) [[unlikely]]
        return flow;
    return next<Id>(state);
}

/// The bytes of the shared memory @p shared as they are now: its base and its length, a relaxed load fresh at
/// every call (D4), so that a grow by another agent is seen at once. A shared memory's bytes are reached
/// through the relaxed primitives only (D5).
[[nodiscard]] inline std::span<std::byte> sharedBytesNowOf(runtime::SharedLinearMemory& shared) noexcept
{
    return { shared.base(), static_cast<std::size_t>(shared.relaxedSizeBytes()) };
}

/// A plain load or store of a shared memory (LoadShared, StoreShared): its memory 0 twin's access, through
/// the relaxed primitives, to the memory's bytes up to its length now (runtime::bytesNowOf()).
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow sharedMemoryOperation(State& state) noexcept
{
    auto const named = indexedAccessOf(immediateOperand<Id, 1>(state.pc));
    auto const bytes =
        runtime::bytesNowOf(state.context->store.memory(state.context->instance->memories[named.memory]));
    auto const access = detail::SharedAccessFunctions[std::to_underlying(named.access)];
    if (auto const flow =
            access(state, bytes.data(), bytes.size(), immediateOperand<Id, 0>(state.pc), named.lane);
        flow != Flow::Continue) [[unlikely]]
        return flow;
    return next<Id>(state);
}

/// The two slots of the reference whose first is slot @p slot of the frame @p fp.
[[nodiscard]] inline std::span<Slot, 2> referenceSlots(Slot* fp, uint32_t slot) noexcept
{
    return std::span<Slot, 2> { fp + slot, 2 };
}

/// A bulk operation of the memories, tables and segments its indices name (bulkOperation()).
template <OperationId Id, typename Poll>
[[nodiscard]] ISOLINE_INTERPRETER_BODY std::expected<void, runtime::Trap> genericBulkOperation(
    Context& context,
    Word const* pc,
    [[maybe_unused]] Slot* fp,
    Slot destination,
    [[maybe_unused]] Slot source,
    Slot count,
    Poll& poll) noexcept
{
    auto const& instance = *context.instance;
    auto const indices = immediateOperand<Id, 0>(pc);
    auto done = std::expected<void, runtime::Trap> {};
    if constexpr (Id == OperationId::MemoryFill)
    {
        auto& memory = context.store.memory(instance.memories[firstIndexOf(indices)]);
        auto const type = memory.type.limits.addressType;
        if (auto const& shared = memory.shared())
        {
            auto const bytes = sharedBytesNowOf(*shared);
            done = runtime::fillSharedBytes(bytes.data(),
                                            bytes.size(),
                                            narrowToAddressType(destination, type),
                                            narrowToAddressType(count, type),
                                            static_cast<uint8_t>(source),
                                            runtime::TrapCode::OutOfBoundsMemoryAccess,
                                            poll);
        }
        else
            done = runtime::fillItems(memory.unsharedBytes(),
                                      narrowToAddressType(destination, type),
                                      narrowToAddressType(count, type),
                                      static_cast<std::byte>(source),
                                      runtime::TrapCode::OutOfBoundsMemoryAccess,
                                      poll);
    }
    else if constexpr (Id == OperationId::MemoryInit)
    {
        auto& memory = context.store.memory(instance.memories[secondIndexOf(indices)]);
        auto const segment = instance.data[firstIndexOf(indices)].value_or(std::span<std::byte const> {});
        auto const at = narrowToAddressType(destination, memory.type.limits.addressType);
        if (auto const& shared = memory.shared())
        {
            auto const bytes = sharedBytesNowOf(*shared);
            done = runtime::copySegmentToShared(segment,
                                                static_cast<uint32_t>(source),
                                                static_cast<uint32_t>(count),
                                                bytes.data(),
                                                bytes.size(),
                                                at,
                                                runtime::TrapCode::OutOfBoundsMemoryAccess,
                                                poll);
        }
        else
            done = runtime::copySegment(segment,
                                        static_cast<uint32_t>(source),
                                        static_cast<uint32_t>(count),
                                        memory.unsharedBytes(),
                                        at,
                                        runtime::TrapCode::OutOfBoundsMemoryAccess,
                                        poll);
    }
    else if constexpr (Id == OperationId::MemoryCopy)
    {
        auto& to = context.store.memory(instance.memories[firstIndexOf(indices)]);
        auto& from = context.store.memory(instance.memories[secondIndexOf(indices)]);
        auto const toType = to.type.limits.addressType;
        auto const fromType = from.type.limits.addressType;
        auto const fromAt = narrowToAddressType(source, fromType);
        auto const toAt = narrowToAddressType(destination, toType);
        auto const items = narrowToAddressType(count, binary::copyCountType(toType, fromType));
        if (from.shared() || to.shared())
        {
            // Either side shared: both through the relaxed copy (D5).
            auto const fromBytes = runtime::bytesNowOf(from);
            auto const toBytes = runtime::bytesNowOf(to);
            done = runtime::copySharedBytes(fromBytes.data(),
                                            fromBytes.size(),
                                            fromAt,
                                            toBytes.data(),
                                            toBytes.size(),
                                            toAt,
                                            items,
                                            runtime::TrapCode::OutOfBoundsMemoryAccess,
                                            poll);
        }
        else
            done = runtime::copyItems(std::as_const(from).unsharedBytes(),
                                      fromAt,
                                      to.unsharedBytes(),
                                      toAt,
                                      items,
                                      runtime::TrapCode::OutOfBoundsMemoryAccess,
                                      poll);
    }
    else if constexpr (Id == OperationId::TableFill)
    {
        auto& table = context.store.table(instance.tables[firstIndexOf(indices)]);
        auto const type = table.type.limits.addressType;
        done = runtime::fillItems(table.slots(),
                                  narrowToAddressType(destination, type),
                                  narrowToAddressType(count, type),
                                  context.store.slotOf(loadReference(referenceSlots(fp, slotOperand<1>(pc)))),
                                  runtime::TrapCode::OutOfBoundsTableAccess,
                                  poll);
    }
    else if constexpr (Id == OperationId::TableCopy)
    {
        auto& to = context.store.table(instance.tables[firstIndexOf(indices)]);
        auto const& from = context.store.table(instance.tables[secondIndexOf(indices)]);
        auto const toType = to.type.limits.addressType;
        auto const fromType = from.type.limits.addressType;
        done = runtime::copyItems(from.slots(),
                                  narrowToAddressType(source, fromType),
                                  to.slots(),
                                  narrowToAddressType(destination, toType),
                                  narrowToAddressType(count, binary::copyCountType(toType, fromType)),
                                  runtime::TrapCode::OutOfBoundsTableAccess,
                                  poll);
    }
    else
    {
        static_assert(Id == OperationId::TableInit, "every bulk operation has a body");
        auto& table = context.store.table(instance.tables[secondIndexOf(indices)]);
        auto const& segment = instance.elements[firstIndexOf(indices)];
        done = runtime::copySegment(
            segment ? std::span<runtime::Ref const> { *segment } : std::span<runtime::Ref const> {},
            static_cast<uint32_t>(source),
            static_cast<uint32_t>(count),
            table.slots(),
            narrowToAddressType(destination, table.type.limits.addressType),
            runtime::TrapCode::OutOfBoundsTableAccess,
            poll,
            [&context](runtime::Ref const& reference) { return context.store.slotOf(reference); });
    }
    return done;
}

/// A bulk operation (memory.fill, memory.copy, memory.init and the table operations alike): its ranges
/// checked before anything is written, then its granules, each polled at runtime::PollSite::BulkGranule
/// through the executor's gate, in the order and with the partial writes of every engine
/// (runtime::fillItems(), runtime::copyItems(), runtime::copySegment()).
///
/// Spectre (docs/interpreter.md): the shared bodies mask their ranges by runtime::rangeMask() once,
/// after the explicit checks, so that code ahead of a mispredicted check sees empty ranges at the start: a
/// speculative copy that moved host bytes into the guest's memory would hand them to its next load.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow bulkOperation(State& state) noexcept
{
    auto& context = *state.context;
    auto const* fp = state.fp;
    auto const destination = fp[slotOperand<0>(state.pc)];
    // table.fill reads a reference there instead, of two slots.
    [[maybe_unused]] auto const source = fp[slotOperand<1>(state.pc)];
    auto const count = fp[slotOperand<2>(state.pc)];
    // The countdown the polls take, a local of its own: the registers never have their address taken.
    auto stepsLeft = state.stepsLeft;
    auto poll = [&context, &stepsLeft]() noexcept {
        return context.gate.poll(runtime::PollSite::BulkGranule, stepsLeft);
    };
    auto done = std::expected<void, runtime::Trap> {};
    // The memory-0 twins (MemoryZeroTwins): memory 0 of i32 addresses, from the registers; no indices.
    [[maybe_unused]] auto const memory0 =
        std::span { state.memory0, static_cast<std::size_t>(state.memory0Size) };
    if constexpr (Id == OperationId::MemoryFillMemory0)
        done = runtime::fillItems<runtime::RangeWidth::Narrow>(memory0,
                                                               static_cast<uint32_t>(destination),
                                                               static_cast<uint32_t>(count),
                                                               static_cast<std::byte>(source),
                                                               runtime::TrapCode::OutOfBoundsMemoryAccess,
                                                               poll);
    else if constexpr (Id == OperationId::MemoryCopyMemory0)
        done = runtime::copyItems<runtime::RangeWidth::Narrow>(std::span<std::byte const> { memory0 },
                                                               static_cast<uint32_t>(source),
                                                               memory0,
                                                               static_cast<uint32_t>(destination),
                                                               static_cast<uint32_t>(count),
                                                               runtime::TrapCode::OutOfBoundsMemoryAccess,
                                                               poll);
    else
        done = genericBulkOperation<Id>(context, state.pc, state.fp, destination, source, count, poll);
    state.stepsLeft = stepsLeft;
    if (!done) [[unlikely]]
        return leaveTrapped(context, state.stepsLeft, done.error());
    return next<Id>(state);
}

/// table.get, table.set, table.size and table.grow: an index, a size and a delta of a table of i32 addresses
/// read and written as 32 bits (narrowToAddressType()); an element read or written at the index
/// elementChecked() masks, or OutOfBoundsTableAccess.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow tableOperation(State& state) noexcept
{
    auto& context = *state.context;
    auto* fp = state.fp;
    auto const* pc = state.pc;
    auto const address = context.instance->tables[static_cast<std::size_t>(immediateOperand<Id, 0>(pc))];
    auto& table = context.store.table(address);
    auto const type = table.type.limits.addressType;
    if constexpr (Id == OperationId::TableSize)
    {
        fp[slotOperand<0>(pc)] = narrowToAddressType(table.size(), type);
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::TableGrow)
    {
        // The initial reference and the delta are read before the result is written over the reference.
        // A refused grow gives -1: all ones, narrowed to the address type.
        auto const grown = context.store
                               .growTable(address,
                                          narrowToAddressType(fp[slotOperand<2>(pc)], type),
                                          loadReference(referenceSlots(fp, slotOperand<1>(pc))))
                               .value_or(std::numeric_limits<uint64_t>::max());
        fp[slotOperand<0>(pc)] = narrowToAddressType(grown, type);
        return next<Id>(state);
    }
    else
    {
        constexpr auto IndexOperand = Id == OperationId::TableGet ? 1U : 0U;
        auto const index =
            elementChecked(narrowToAddressType(fp[slotOperand<IndexOperand>(pc)], type), table.size());
        if (!index) [[unlikely]]
            return trapFlow(runtime::TrapCode::OutOfBoundsTableAccess);
        if constexpr (Id == OperationId::TableGet)
            storeReference(table.slots()[*index].ref(), referenceSlots(fp, slotOperand<0>(pc)));
        else
            table.slots()[*index] =
                context.store.slotOf(loadReference(referenceSlots(fp, slotOperand<1>(pc))));
        return next<Id>(state);
    }
}

/// A comparison fused with the br_if or if that consumes its result (FusionTable): br_if branches when the
/// comparison holds, if continues at its target when it does not; to a loop label it polls first.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow fusedBranch(State& state) noexcept
{
    constexpr auto Fusion = FusionTable[detail::fusionRowOf(Id)];
    constexpr auto Kernel = ScalarKernel<Fusion.compare>;
    using Signature = detail::SignatureOf<Kernel>;
    constexpr auto Row = operationRow(Id);
    constexpr auto Loop =
        Fusion.branch == binary::Opcode::BrIf && (Id == Fusion.fusedLoop || Id == Fusion.immediateLoop)
            ? LoopPoll::Yes
            : LoopPoll::No;
    auto const left = detail::decode<typename Signature::Left>(state.fp[slotOperand<0>(state.pc)]);
    auto holds = false;
    if constexpr (Signature::Arity == 1)
        holds = Kernel(left);
    else if constexpr (Row.slots == 2)
        holds = Kernel(left, detail::decode<typename Signature::Right>(state.fp[slotOperand<1>(state.pc)]));
    else
        holds = Kernel(left, detail::decode<typename Signature::Right>(immediateOperand<Id, 0>(state.pc)));
    constexpr auto BranchesWhen = Fusion.branch == binary::Opcode::BrIf;
    if (holds == BranchesWhen)
        return branchTo<Loop>(state, immediateOperand<Id, Row.immediates - 1>(state.pc));
    return next<Id>(state);
}

/// br_if, br_on_null and br_on_non_null (ConditionalBranchTable): when its condition holds it moves the
/// label's values where it has to, polls to a loop label, and branches.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow conditionalBranch(State& state) noexcept
{
    constexpr auto Branch = ConditionalBranchTable[detail::conditionalBranchRowOf(Id)];
    constexpr auto Loop = Id == Branch.branchLoop || Id == Branch.moveLoop ? LoopPoll::Yes : LoopPoll::No;
    constexpr auto Moves = Id == Branch.move || Id == Branch.moveLoop;
    auto const condition = state.fp[slotOperand<0>(state.pc)];
    auto holds = false;
    if constexpr (Branch.opcode == binary::Opcode::BrIf)
        holds = static_cast<uint32_t>(condition) != 0;
    else if constexpr (Branch.opcode == binary::Opcode::BrOnNull)
        holds = isNullReference(condition);
    else
        holds = !isNullReference(condition);
    if (!holds)
        return next<Id>(state);
    auto const target = immediateOperand<Id, 0>(state.pc);
    if constexpr (Moves)
        moveSlots(state.fp, slotOperand<1>(state.pc), slotOperand<2>(state.pc), target >> 32U);
    return branchTo<Loop>(state, target);
}

/// br_table: the index chooses a label's record, the default's for an index past the others; the record
/// names the target, where the values go, and whether the label is a loop's.
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow branchTable(State& state) noexcept
{
    constexpr auto Id = OperationId::BrTable;
    constexpr auto Words = operationRow(Id).words;
    auto const index = static_cast<uint32_t>(state.fp[slotOperand<0>(state.pc)]);
    auto const source = slotOperand<1>(state.pc);
    auto const count = immediateOperand<Id, 0>(state.pc);
    auto const labels = immediateOperand<Id, 1>(state.pc);
    auto const* record = state.pc + Words + (std::min<uint64_t>(index, labels) * BranchTableEntryWords);
    auto const destination = static_cast<uint32_t>(record[0] >> 32U);
    if (count > 0 && destination != source)
        moveSlots(state.fp, destination, source, count);
    if (static_cast<LoopPoll>(record[1]) == LoopPoll::Yes)
        return branchTo<LoopPoll::Yes>(state, record[0]);
    return branchTo<LoopPoll::No>(state, record[0]);
}

/// A call (CallTable): names the callee as its row says, and calls it out of line (callFunction()), which
/// leaves the registers at the callee's first operation, or after the call once a host function returned.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow callOperation(State& state) noexcept
{
    constexpr auto Row = CallTable[detail::callRowOf(Id)];
    auto site = CallSite { .callee = Row.callee,
                           .mode = Row.mode,
                           .words = operationRow(Id).words,
                           .argumentSlot = slotOperand<0>(state.pc),
                           .operandSlot = 0,
                           .index = immediateOperand<Id, 0>(state.pc),
                           .table = 0 };
    if constexpr (callSlots(Row.callee) == 2)
        site.operandSlot = slotOperand<1>(state.pc);
    if constexpr (callImmediates(Row.callee) == 2)
        site.table = immediateOperand<Id, 1>(state.pc);
    return runStep(state, callFunction, site);
}

/// The numerics kernel a dedicated vector operator runs inline: the same function numerics' table holds for
/// its instruction (Simd.dedicatedRowsRunTheTablesKernels), called directly rather than through a word.
/// nullptr for an instruction without a dedicated operator.
template <binary::Opcode>
inline constexpr auto SimdInlineKernel = nullptr;

template <>
inline constexpr numerics::SimdBinaryKernel SimdInlineKernel<binary::Opcode::I32x4Add> =
    &numerics::mapHalves<&numerics::packedAdd<uint32_t>>;
template <>
inline constexpr numerics::SimdBinaryKernel SimdInlineKernel<binary::Opcode::F32x4Mul> =
    &numerics::mapLanes<runtime::F32, &numerics::fmul<runtime::F32>>;

namespace detail
{
    /// The SimdLaneTable row of @p id, or NoRow.
    [[nodiscard]] consteval std::size_t simdLaneRowOf(OperationId id) noexcept
    {
        auto const row = std::ranges::find(SimdLaneTable, id, &SimdLaneRow::operation);
        return row == SimdLaneTable.end() ? NoRow : static_cast<std::size_t>(row - SimdLaneTable.begin());
    }

    /// The WideArithmeticTable row of @p id, or NoRow.
    [[nodiscard]] consteval std::size_t wideArithmeticRowOf(OperationId id) noexcept
    {
        auto const row = std::ranges::find(WideArithmeticTable, id, &WideArithmeticRow::operation);
        return row == WideArithmeticTable.end() ? NoRow
                                                : static_cast<std::size_t>(row - WideArithmeticTable.begin());
    }

    /// The instruction whose dedicated Binary row lowers to the vector operator @p id, or NoRow.
    [[nodiscard]] consteval std::size_t dedicatedSimdRowOf(OperationId id) noexcept
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, LoweringRows.size()))
            if (LoweringRows[index].form == OperationForm::Binary && LoweringRows[index].operation == id)
                return index;
        return NoRow;
    }
} // namespace detail

/// A lane operation (SimdLaneTable): a splat of the scalar slot's low lane bits to every lane, an
/// extract_lane of the lane its immediate names into a scalar slot, widened as the row says and a 32-bit
/// scalar zero-extended, or a replace_lane of that lane by the scalar slot's low bits.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow laneOperation(State& state) noexcept
{
    constexpr auto Row = SimdLaneTable[detail::simdLaneRowOf(Id)];
    using Lane = MemoryWord<Row.laneBytes>;
    auto* const fp = state.fp;
    auto const* pc = state.pc;
    auto const destination = slotOperand<0>(pc);
    if constexpr (Row.shape == numerics::SimdShape::Splat)
    {
        auto const value = static_cast<Lane>(fp[slotOperand<1>(pc)]);
        auto vector = runtime::V128 {};
        for (auto const index: std::views::iota(0U, numerics::LaneCount<Lane>))
            numerics::setLane<Lane>(vector, index, value);
        storeVector(fp, destination, vector);
    }
    else if constexpr (Row.shape == numerics::SimdShape::ExtractLane)
    {
        auto const lane = numerics::laneOf<Lane>(vectorAt(fp, slotOperand<1>(pc)),
                                                 static_cast<unsigned>(immediateOperand<Id, 0>(pc)));
        if constexpr (sizeof(Lane) < sizeof(uint32_t))
            fp[destination] = numerics::widened<uint32_t, Row.extension>(lane);
        else
            fp[destination] = lane;
    }
    else
    {
        static_assert(Row.shape == numerics::SimdShape::ReplaceLane);
        auto vector = vectorAt(fp, slotOperand<1>(pc));
        numerics::setLane<Lane>(vector,
                                static_cast<unsigned>(immediateOperand<Id, 0>(pc)),
                                static_cast<Lane>(fp[slotOperand<2>(pc)]));
        storeVector(fp, destination, vector);
    }
    return next<Id>(state);
}

/// A vector operation other than a lane operation: an operator of a kernel shape through the kernel its last
/// word holds, a dedicated operator through its inline kernel, or i8x16.shuffle. Every operand is read before
/// the result is written, as the result's slots are the first operand's.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow simdOperation(State& state) noexcept
{
    auto* const fp = state.fp;
    auto const* pc = state.pc;
    auto const destination = slotOperand<0>(pc);
    if constexpr (detail::dedicatedSimdRowOf(Id) != detail::NoRow)
    {
        constexpr auto Kernel = SimdInlineKernel<LoweringRows[detail::dedicatedSimdRowOf(Id)].opcode>;
        static_assert(Kernel != nullptr, "a dedicated vector operator runs a kernel of numerics");
        storeVector(
            fp, destination, Kernel(vectorAt(fp, slotOperand<1>(pc)), vectorAt(fp, slotOperand<2>(pc))));
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::I8x16Shuffle)
    {
        // The 16 lane indices, eight to the word, lane 0 lowest.
        auto const words = std::array { immediateOperand<Id, 0>(pc), immediateOperand<Id, 1>(pc) };
        auto lanes = std::array<std::byte, 16> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, lanes.size()))
            lanes[index] = static_cast<std::byte>(words[index / 8] >> (8U * (index % 8)));
        storeVector(fp,
                    destination,
                    numerics::shuffle(vectorAt(fp, destination), vectorAt(fp, slotOperand<1>(pc)), lanes));
        return next<Id>(state);
    }
    else
    {
        // The kernel lowering resolved, the operation's last word.
        auto const kernel = immediateOperand<Id, operationRow(Id).immediates - 1>(pc);
        auto const first = vectorAt(fp, slotOperand<1>(pc));
        if constexpr (Id == OperationId::SimdUnary)
            storeVector(fp, destination, std::bit_cast<numerics::SimdUnaryKernel>(kernel)(first));
        else if constexpr (Id == OperationId::SimdBinary)
            storeVector(
                fp,
                destination,
                std::bit_cast<numerics::SimdBinaryKernel>(kernel)(first, vectorAt(fp, slotOperand<2>(pc))));
        else if constexpr (Id == OperationId::SimdTernary)
            storeVector(fp,
                        destination,
                        std::bit_cast<numerics::SimdTernaryKernel>(kernel)(
                            first, vectorAt(fp, slotOperand<2>(pc)), vectorAt(fp, slotOperand<3>(pc))));
        else if constexpr (Id == OperationId::SimdTest)
            fp[destination] = std::bit_cast<numerics::SimdTestKernel>(kernel)(first).bits;
        else
        {
            static_assert(Id == OperationId::SimdShift,
                          "every vector operation of Operations.def has a body");
            storeVector(fp,
                        destination,
                        std::bit_cast<numerics::SimdShiftKernel>(kernel)(
                            first, static_cast<uint32_t>(fp[slotOperand<2>(pc)])));
        }
        return next<Id>(state);
    }
}

/// The wide-arithmetic kernel of an instruction (numerics/Integer.hpp), the same the reference interpreter
/// runs: two {low, high} pairs to one, or two i64 to their full product. nullptr for any other instruction.
template <binary::Opcode>
inline constexpr auto WideKernel = nullptr;

template <>
inline constexpr auto WideKernel<binary::Opcode::I64Add128> = &numerics::add128;
template <>
inline constexpr auto WideKernel<binary::Opcode::I64Sub128> = &numerics::sub128;
template <>
inline constexpr auto WideKernel<binary::Opcode::I64MulWideS> = &numerics::mulWideS;
template <>
inline constexpr auto WideKernel<binary::Opcode::I64MulWideU> = &numerics::mulWideU;

/// A wide-arithmetic operation (WideArithmeticTable): its kernel over its operands' slots, the result's low
/// half to its destination slot and the high half to the slot after it, once every operand is read.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow wideOperation(State& state) noexcept
{
    constexpr auto Kernel = WideKernel<WideArithmeticTable[detail::wideArithmeticRowOf(Id)].opcode>;
    auto* const fp = state.fp;
    auto const* pc = state.pc;
    auto result = numerics::Halves {};
    if constexpr (operationRow(Id).slots == 5)
        result = Kernel(numerics::Halves { fp[slotOperand<1>(pc)], fp[slotOperand<2>(pc)] },
                        numerics::Halves { fp[slotOperand<3>(pc)], fp[slotOperand<4>(pc)] });
    else
        result = Kernel(fp[slotOperand<1>(pc)], fp[slotOperand<2>(pc)]);
    auto const destination = slotOperand<0>(pc);
    fp[destination] = result[0];
    fp[destination + 1] = result[1];
    return next<Id>(state);
}

/// Runs reference operation @p Id: ref.null, ref.func, ref.is_null or ref.as_non_null.
/// @param state The registers; pc is left at the operation that runs next.
/// @return Flow::Continue to go on, or the null reference's trap.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow referenceOperation(State& state) noexcept
{
    auto* fp = state.fp;
    auto const* pc = state.pc;
    if constexpr (Id == OperationId::RefNull)
    {
        // The immediate is the bottom of the null's hierarchy, which names no type (lowerRefNull()).
        auto const null = nullSlots(heapOf(immediateOperand<Id, 0>(pc)));
        std::ranges::copy(null, fp + slotOperand<0>(pc));
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::RefFunc)
    {
        auto const function =
            state.context->instance->functions[static_cast<std::size_t>(immediateOperand<Id, 0>(pc))];
        storeReference(runtime::Ref { .kind = runtime::RefKind::Func,
                                      .heap = { .kind = binary::AbstractHeapType::Func },
                                      .address = function },
                       referenceSlots(fp, slotOperand<0>(pc)));
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::RefIsNull)
    {
        fp[slotOperand<0>(pc)] = isNullReference(fp[slotOperand<1>(pc)]) ? 1U : 0U;
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::RefAsNonNull)
    {
        if (isNullReference(fp[slotOperand<1>(pc)])) [[unlikely]]
            return trapFlow(runtime::TrapCode::NullReference);
        moveSlots(fp, slotOperand<0>(pc), slotOperand<1>(pc), 2);
        return next<Id>(state);
    }
}

/// Runs memory.size or memory.grow, operation @p Id.
/// @param state The registers; pc is left at the operation that runs next.
/// @return Flow::Continue to go on, or how execution stops.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow memoryPagesOperation(State& state) noexcept
{
    auto* fp = state.fp;
    auto const* pc = state.pc;
    if constexpr (Id == OperationId::MemorySize)
    {
        auto const& memory = state.context->store.memory(
            state.context->instance->memories[static_cast<std::size_t>(immediateOperand<Id, 0>(pc))]);
        // Pages of a memory of i32 addresses number below 2^32, so the slot holds them zero-extended. A
        // shared memory's length is loaded sequentially consistently (D3, D4).
        fp[slotOperand<0>(pc)] = memory.sizeBytes() / binary::pageSize(memory.type);
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::MemoryGrow)
    {
        static_cast<void>(runStep(state,
                                  growMemory,
                                  slotOperand<0>(pc),
                                  slotOperand<1>(pc),
                                  static_cast<uint32_t>(immediateOperand<Id, 0>(pc))));
        return next<Id>(state);
    }
}

/// An atomic load, store or read-modify-write (AtomicAccess): its checks in runtime::AtomicTrapOrderTable's
/// order against the length read now, after an observed body's AtomicPoll before it (D4), then the access
/// (runtime::executeAtomicAccess()), as the reference runs it.
[[nodiscard]] inline Flow atomicAccess(State& state) noexcept
{
    constexpr auto Id = OperationId::AtomicAccess;
    auto* const fp = state.fp;
    auto const* pc = state.pc;
    auto const named = immediateOperand<Id, 1>(pc);
    auto const& row = binary::AtomicAccessTable[secondIndexOf(named)];
    auto const& operation = binary::atomicOperationRow(row.operation);
    auto const base = slotOperand<0>(pc);
    auto operands = runtime::AtomicOperands {};
    std::ranges::copy(std::span { fp + base + 1, operation.valueOperands }, operands.begin());
    auto& memory = state.context->store.memory(state.context->instance->memories[firstIndexOf(named)]);
    auto const address = narrowToAddressType(fp[base], memory.type.limits.addressType);
    auto const view = runtime::atomicMemoryOf(memory);
    auto const effective = runtime::checkAtomicAddress(
        runtime::AtomicAddressUse::Access, view, address, immediateOperand<Id, 0>(pc), row.widthBytes);
    if (!effective) [[unlikely]]
        return leaveTrapped(*state.context, state.stepsLeft, effective.error());
    auto const result = runtime::executeAtomicAccess(
        row, view, runtime::maskedAtomicAddress(*effective, view, row.widthBytes), operands);
    if (operation.valueResults != 0)
        fp[base] = result;
    return next<Id>(state);
}

/// memory.atomic.wait32 and wait64 (AtomicWait, D7): the checks in runtime::AtomicTrapOrderTable's order (an
/// unshared memory traps), the AtomicWait poll, its only one, then the store's wait.
[[nodiscard]] inline Flow atomicWait(State& state) noexcept
{
    constexpr auto Id = OperationId::AtomicWait;
    auto* const fp = state.fp;
    auto const* pc = state.pc;
    auto const base = slotOperand<0>(pc);
    auto const named = immediateOperand<Id, 1>(pc);
    auto const width = secondIndexOf(named);
    auto& memory = state.context->store.memory(state.context->instance->memories[firstIndexOf(named)]);
    auto const address = narrowToAddressType(fp[base], memory.type.limits.addressType);
    auto const view = runtime::atomicMemoryOf(memory);
    auto const effective = runtime::checkAtomicAddress(
        runtime::AtomicAddressUse::Wait, view, address, immediateOperand<Id, 0>(pc), width);
    if (!effective) [[unlikely]]
        return leaveTrapped(*state.context, state.stepsLeft, effective.error());
    if (auto const polled = state.context->gate.poll(runtime::PollSite::AtomicWait, state.stepsLeft); !polled)
        [[unlikely]]
        return leaveTrapped(*state.context, state.stepsLeft, polled.error());
    // The wait's checks trap on an unshared memory before this, so it has a shared one.
    static_assert(runtime::checksAddress(runtime::AtomicAddressUse::Wait, runtime::AtomicCheck::Sharing),
                  "memory.atomic.wait checks sharing, so that it never waits on an unshared memory");
    auto const flow = runStep(
        state,
        waitOnStore,
        base,
        AtomicWaitRequest { .memory = memory.shared().get(),
                            .effective = *effective,
                            .checkedLength = view.length,
                            .expected = runtime::ExpectedValue { .value = fp[base + 1],
                                                                 .widthBytes = static_cast<uint8_t>(width) },
                            .timeoutNanoseconds = static_cast<int64_t>(fp[base + 2]) });
    if (flow != Flow::Continue) [[unlikely]]
        return flow;
    return next<Id>(state);
}

/// memory.atomic.notify (AtomicNotify), after an observed body's AtomicPoll before it: the checks in
/// runtime::AtomicTrapOrderTable's order, then the wake of up to the count of waiters on the address in FIFO
/// order; an unshared memory has none.
[[nodiscard]] inline Flow atomicNotify(State& state) noexcept
{
    constexpr auto Id = OperationId::AtomicNotify;
    auto* const fp = state.fp;
    auto const* pc = state.pc;
    auto const base = slotOperand<0>(pc);
    auto const named = immediateOperand<Id, 1>(pc);
    auto const count = static_cast<uint32_t>(fp[base + 1]);
    auto& memory = state.context->store.memory(state.context->instance->memories[firstIndexOf(named)]);
    auto const address = narrowToAddressType(fp[base], memory.type.limits.addressType);
    auto const view = runtime::atomicMemoryOf(memory);
    auto const effective = runtime::checkAtomicAddress(
        runtime::AtomicAddressUse::Notify, view, address, immediateOperand<Id, 0>(pc), secondIndexOf(named));
    if (!effective) [[unlikely]]
        return leaveTrapped(*state.context, state.stepsLeft, effective.error());
    fp[base] = view.sharing == binary::Sharing::Shared
                   ? memory.shared()->waiters().notify(
                         runtime::maskedAtomicAddress(*effective, view, secondIndexOf(named)), count)
                   : 0U;
    return next<Id>(state);
}

namespace detail
{
    /// The InlineAtomicTable row whose operation, on either memory, @p id is, or NoRow.
    [[nodiscard]] consteval std::size_t inlineAtomicRowOf(OperationId id) noexcept
    {
        auto const row = std::ranges::find_if(InlineAtomicTable, [id](InlineAtomicRow const& row) {
            return row.unshared == id || row.shared == id;
        });
        return row == InlineAtomicTable.end() ? NoRow
                                              : static_cast<std::size_t>(row - InlineAtomicTable.begin());
    }
} // namespace detail

/// An atomic access of the common case (InlineAtomicTable), its checks and its access inline: no call, no
/// table of kernels. The address is i32, so the effective address is below 2^33 and one subtraction gives the
/// bytes left after the access (bytesLeftAfter()), which both the bounds check and the Spectre mask read. The
/// checks run in runtime::AtomicTrapOrderTable's order, after an observed body's AtomicPoll before it (D4):
/// the first that fails is the trap. On an unshared memory 0, the registers' (State::memory0), the access is
/// a plain read and a plain write of the bytes, which no other agent reaches
/// (binary::UnsharedLowering::Plain); on a shared memory, whose length is read sequentially consistently and
/// afresh (D4), it is one sequentially consistent primitive; both kernels are runtime/AtomicKernels.hpp's.
/// Operands wrap to the access's width, and what it reads is zero-extended, as the value's slot holds it.
/// @param state The registers; pc is left at the operation that runs next.
/// @return Flow::Continue to go on, or the trap of the first check that fails.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow inlineAtomicAccess(State& state) noexcept
{
    constexpr auto Row = InlineAtomicTable[detail::inlineAtomicRowOf(Id)];
    constexpr auto Width = uint32_t { Row.widthBytes };
    constexpr auto Shared = Id == Row.shared;
    using T = MemoryWord<Width>;
    using enum binary::AtomicOperation;
    auto* const fp = state.fp;
    auto const* pc = state.pc;
    auto const base = slotOperand<0>(pc);
    auto* bytes = state.memory0;
    auto size = state.memory0Size;
    if constexpr (Shared)
    {
        auto const& shared =
            *state.context->store
                 .memory(
                     state.context->instance->memories[static_cast<std::size_t>(immediateOperand<Id, 1>(pc))])
                 .shared();
        bytes = shared.base();
        size = shared.sizeBytes();
    }
    // An i32 address is held zero-extended, and read as 32 bits all the same (accessMemory()).
    auto const effective = uint64_t { static_cast<uint32_t>(fp[base]) } + immediateOperand<Id, 0>(pc);
    auto const left = bytesLeftAfter<Width>(effective, size);
    if (auto const failed = runtime::firstFailedAtomicCheck(
            runtime::AtomicAddressUse::Access,
            runtime::AtomicAddressFacts {
                .effective = effective,
                .width = Width,
                .sharing = Shared ? binary::Sharing::Shared : binary::Sharing::Unshared,
                .extent = left < 0 ? runtime::AtomicExtent::Beyond : runtime::AtomicExtent::Within }))
        [[unlikely]]
        return trapFlow(*failed);
    // The mask is the sign of the bytes left, spread from the value (runtime::maskOfSign(), maskedOffset()),
    // never from the checks' outcome.
    if constexpr (runtime::HasOptimizationBarrier)
        bytes += effective & runtime::maskOfSign(left);
    else
        bytes += maskedOffset<binary::AddressType::I32, Width>(effective, size);
    // A load has no operand: the slot above its address may lie past the frame; only a compare-exchange has
    // a replacement.
    [[maybe_unused]] auto operand = T {};
    [[maybe_unused]] auto replacement = T {};
    if constexpr (Row.operation != Load)
        operand = static_cast<T>(fp[base + 1]);
    if constexpr (Row.operation == CompareExchange)
        replacement = static_cast<T>(fp[base + 2]);
    auto const old = [&] {
        if constexpr (Shared)
            return runtime::sharedAtomicKernel<Row.operation, T>(bytes, operand, replacement);
        else
            return runtime::plainAtomicKernel<Row.operation, T>(bytes, operand, replacement);
    }();
    if constexpr (Row.operation != Store)
        fp[base] = old;
    return next<Id>(state);
}

/// Runs threads operation @p Id (OperationFamily::Atomics), each as the reference runs its instruction.
/// @param state The registers; pc is left at the operation that runs next.
/// @return Flow::Continue to go on, or how execution stops.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow atomicOperation(State& state) noexcept
{
    if constexpr (Id == OperationId::AtomicAccess)
        return atomicAccess(state);
    else if constexpr (Id == OperationId::AtomicWait)
        return atomicWait(state);
    else if constexpr (Id == OperationId::AtomicNotify)
        return atomicNotify(state);
    else if constexpr (Id == OperationId::AtomicFence)
    {
        std::atomic_thread_fence(std::memory_order_seq_cst);
        return next<Id>(state);
    }
    else
    {
        // Only an observed body has one, which only a store with a poll observer runs (D10).
        static_assert(Id == OperationId::AtomicPoll, "every threads operation has a body");
        if (auto const polled = state.context->gate.poll(runtime::PollSite::Atomic, state.stepsLeft); !polled)
            [[unlikely]]
            return leaveTrapped(*state.context, state.stepsLeft, polled.error());
        return next<Id>(state);
    }
}

/// Whether the debug stop before the instruction of @p ordinal goes to the debugger: every stop does, or
/// that one.
/// @param debug What the stops of the running instance read.
/// @param ordinal The instruction's ordinal in its module.
/// @return Whether it does.
[[nodiscard]] ISOLINE_INTERPRETER_BODY bool isStopAskedFor(runtime::InstanceDebugState const& debug,
                                                           uint32_t ordinal) noexcept
{
    constexpr auto Bits = uint32_t { std::numeric_limits<uint64_t>::digits };
    return debug.attention->load(std::memory_order_relaxed) != 0
           || ((debug.breakpoints[ordinal / Bits] >> (ordinal % Bits)) & 1U) != 0;
}

/// The debug stop: notes where the invocation is, and goes to the debugger where that asked for it. Neither a
/// poll nor a step, so that debug code takes the steps production code does.
/// @param state The registers; pc is left at the instruction it precedes.
/// @return Flow::Continue to go on, or how execution stops.
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow stopBeforeInstruction(State& state) noexcept
{
    constexpr auto Id = OperationId::DebugStop;
    state.context->lastStop = state.pc;
    auto const* const debug = state.context->instance->debug;
    if (debug != nullptr && isStopAskedFor(*debug, secondIndexOf(immediateOperand<Id, 0>(state.pc))))
        [[unlikely]]
        if (auto const flow = runStep(state, debugStop); flow != Flow::Continue)
            return flow;
    return next<Id>(state);
}

/// The operations of a body of their own: control without operands, moves, constants, selects, globals,
/// the accesses of memories other than memory 0, memory.size and memory.grow, the bulk operations, the table
/// operations, the drops, the reference operations, unconditional branches, if, br_table, return, throw and
/// throw_ref.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow specialOperation(State& state) noexcept
{
    auto* fp = state.fp;
    auto const* pc = state.pc;
    if constexpr (Id == OperationId::Unreachable)
        return trapFlow(runtime::TrapCode::Unreachable);
    else if constexpr (Id == OperationId::Nop)
        return next<Id>(state);
    else if constexpr (Id == OperationId::DebugStop)
        return stopBeforeInstruction(state);
    else if constexpr (Id == OperationId::Move64)
    {
        fp[slotOperand<0>(pc)] = fp[slotOperand<1>(pc)];
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::Move128)
    {
        moveSlots(fp, slotOperand<0>(pc), slotOperand<1>(pc), 2);
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::MoveRange)
    {
        moveSlots(fp, slotOperand<0>(pc), slotOperand<1>(pc), immediateOperand<Id, 0>(pc));
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::Const64)
    {
        fp[slotOperand<0>(pc)] = immediateOperand<Id, 0>(pc);
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::Const128)
    {
        auto const destination = slotOperand<0>(pc);
        fp[destination] = immediateOperand<Id, 0>(pc);
        fp[destination + 1] = immediateOperand<Id, 1>(pc);
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::Return)
    {
        return runStep(state, returnFromFunction, slotOperand<0>(pc));
    }
    else if constexpr (Id == OperationId::GlobalGet64 || Id == OperationId::GlobalGet128)
    {
        auto const& global = state.context->store.global(
            state.context->instance->globals[static_cast<std::size_t>(immediateOperand<Id, 0>(pc))]);
        // A global's cell holds the value's words in the slots' own encoding (runtime::encodeWords()).
        constexpr auto Width = Id == OperationId::GlobalGet64 ? 1U : 2U;
        std::ranges::copy(std::span { global.cell.words }.template first<Width>(), fp + slotOperand<0>(pc));
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::GlobalSet64)
    {
        // A scalar's cell keeps its second word 0, as the encoding has it: no write of a wider type reaches
        // it.
        state.context->store
            .global(state.context->instance->globals[static_cast<std::size_t>(immediateOperand<Id, 0>(pc))])
            .cell.words[0] = fp[slotOperand<0>(pc)];
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::GlobalSet128)
    {
        auto& global = state.context->store.global(
            state.context->instance->globals[static_cast<std::size_t>(immediateOperand<Id, 0>(pc))]);
        global.cell.words = { fp[slotOperand<0>(pc)], fp[slotOperand<0>(pc) + 1] };
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::LoadIndexed || Id == OperationId::StoreIndexed)
        return indexedMemoryOperation<Id>(state);
    else if constexpr (Id == OperationId::LoadShared || Id == OperationId::StoreShared)
        return sharedMemoryOperation<Id>(state);
    else if constexpr (operationRow(Id).form == OperationForm::Bulk)
        return bulkOperation<Id>(state);
    else if constexpr (Id == OperationId::TableGet || Id == OperationId::TableSet
                       || Id == OperationId::TableSize || Id == OperationId::TableGrow)
        return tableOperation<Id>(state);
    else if constexpr (Id == OperationId::DataDrop || Id == OperationId::ElemDrop)
    {
        auto const segment = static_cast<uint32_t>(immediateOperand<Id, 0>(pc));
        if constexpr (Id == OperationId::DataDrop)
            dropDataSegment(*state.context, segment);
        else
            dropElementSegment(*state.context, segment);
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::RefNull || Id == OperationId::RefFunc
                       || Id == OperationId::RefIsNull || Id == OperationId::RefAsNonNull)
        return referenceOperation<Id>(state);
    else if constexpr (Id == OperationId::MemorySize || Id == OperationId::MemoryGrow)
        return memoryPagesOperation<Id>(state);
    else if constexpr (Id == OperationId::Select64 || Id == OperationId::Select128)
    {
        // The result goes to the first value's slot, so both values are read before it is written.
        constexpr auto Width = Id == OperationId::Select64 ? 1U : 2U;
        auto const chosen =
            static_cast<uint32_t>(fp[slotOperand<3>(pc)]) != 0 ? slotOperand<1>(pc) : slotOperand<2>(pc);
        moveSlots(fp, slotOperand<0>(pc), chosen, Width);
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::Jump)
        return branchTo<LoopPoll::No>(state, immediateOperand<Id, 0>(pc));
    else if constexpr (Id == OperationId::JumpLoop)
        return branchTo<LoopPoll::Yes>(state, immediateOperand<Id, 0>(pc));
    else if constexpr (Id == OperationId::If)
    {
        if (static_cast<uint32_t>(fp[slotOperand<0>(pc)]) == 0)
            return branchTo<LoopPoll::No>(state, immediateOperand<Id, 0>(pc));
        return next<Id>(state);
    }
    else if constexpr (Id == OperationId::BrTable)
        return branchTable(state);
    else if constexpr (Id == OperationId::Throw)
    {
        return runStep(
            state, throwException, slotOperand<0>(pc), static_cast<uint32_t>(immediateOperand<Id, 0>(pc)));
    }
    else if constexpr (Id == OperationId::ThrowRef)
    {
        return runStep(state, throwReference, slotOperand<0>(pc));
    }
    else
        static_assert(detail::NoOperation<Id>, "every operation of Operations.def has a body");
}

/// Runs GC operation @p Id (OperationFamily::Aggregates), defined in AggregateOperations.hpp, which every
/// translation unit that runs the family includes (SwitchDispatchCold.cpp, TailCallAggregates.cpp).
/// @param state The registers; pc is left at the operation that runs next.
/// @return Flow::Continue to go on, or how execution stops.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow aggregateOperation(State& state) noexcept;

/// Runs operation @p Id at State::pc: its body, chosen by its row.
/// @param state The registers; pc is left at the operation that runs next.
/// @return Flow::Continue to go on, or how execution stops.
template <OperationId Id>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow operation(State& state) noexcept
{
    if constexpr (detail::wideArithmeticRowOf(Id) != detail::NoRow)
        return wideOperation<Id>(state);
    else if constexpr (operationRow(Id).form == OperationForm::MultiplyAdded)
        return multiplyAddOperation<Id>(state);
    else if constexpr (operationRow(Id).family == OperationFamily::Numeric)
        return numericOperation<Id>(state);
    else if constexpr (detail::simdLaneRowOf(Id) != detail::NoRow)
        return laneOperation<Id>(state);
    else if constexpr (operationRow(Id).family == OperationFamily::Simd)
        return simdOperation<Id>(state);
    else if constexpr (operationRow(Id).family == OperationFamily::Memory
                       || operationRow(Id).family == OperationFamily::Memory64)
        return memoryOperation<Id>(state);
    else if constexpr (detail::fusionRowOf(Id) != detail::NoRow)
        return fusedBranch<Id>(state);
    else if constexpr (detail::conditionalBranchRowOf(Id) != detail::NoRow)
        return conditionalBranch<Id>(state);
    else if constexpr (detail::callRowOf(Id) != detail::NoRow)
        return callOperation<Id>(state);
    else if constexpr (operationRow(Id).family == OperationFamily::InlineAtomics)
        return inlineAtomicAccess<Id>(state);
    else if constexpr (operationRow(Id).family == OperationFamily::Atomics)
        return atomicOperation<Id>(state);
    else if constexpr (operationRow(Id).family == OperationFamily::Aggregates)
        return aggregateOperation<Id>(state);
    else
        return specialOperation<Id>(state);
}

} // namespace isoline::interpreter
