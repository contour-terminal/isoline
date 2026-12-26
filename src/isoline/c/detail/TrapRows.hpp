// SPDX-License-Identifier: Apache-2.0
//
// How a call's failure reads in C (plan P17a, Task 15): one row per api::CallFailure, runtime::TrapCode,
// runtime::Refusal, runtime::HostFailureKind and runtime::MismatchKind, each its C constant and, where a trap
// says it, its message. Each table is held complete against its enumeration's last enumerator, so a new
// failure, trap or refusal is a row here.
#pragma once

#include <array>
#include <cstddef>
#include <ranges>
#include <string_view>

#include <isoline/api/CallError.hpp>
#include <isoline/c/func.h>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::c::detail
{

/// One way a call fails: its C failure, and the message of a trap that says nothing more.
struct CallFailureRow
{
    api::CallFailure failure;        ///< The C++ failure.
    isoline_call_failure_t cFailure; ///< Its C constant.
    std::string_view text;           ///< What a trap of it says, when nothing more specific does.
};

/// Every api::CallFailure, in enumerator order. A call refused before the guest ran (another store's
/// function, a deleted store) is an argument mismatch to C, as wasm.h has no other channel.
inline constexpr auto CallFailureRows = std::to_array<CallFailureRow>({
    { api::CallFailure::Trap, ISOLINE_CALL_FAILURE_TRAP, "the guest trapped" },
    { api::CallFailure::Interrupted, ISOLINE_CALL_FAILURE_INTERRUPTED, "interrupted" },
    { api::CallFailure::HostFailure, ISOLINE_CALL_FAILURE_HOST_FAILURE, "a host function failed" },
    { api::CallFailure::UncaughtException, ISOLINE_CALL_FAILURE_UNCAUGHT_EXCEPTION, "uncaught exception" },
    { api::CallFailure::ArgumentMismatch,
      ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH,
      "the arguments or the result count are not of the function's type" },
    { api::CallFailure::ForeignHandle,
      ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH,
      "the function is another store's" },
    { api::CallFailure::StoreDeleted, ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH, "store deleted" },
});

/// One trap code: its C constant, which is its enumerator's number.
struct TrapCodeRow
{
    runtime::TrapCode code;    ///< The C++ code.
    isoline_trap_code_t cCode; ///< Its C constant.
};

/// Every runtime::TrapCode, in enumerator order.
inline constexpr auto TrapCodeRows = std::to_array<TrapCodeRow>({
    { runtime::TrapCode::Unreachable, ISOLINE_TRAP_UNREACHABLE },
    { runtime::TrapCode::IntegerDivideByZero, ISOLINE_TRAP_INTEGER_DIVIDE_BY_ZERO },
    { runtime::TrapCode::IntegerOverflow, ISOLINE_TRAP_INTEGER_OVERFLOW },
    { runtime::TrapCode::InvalidConversionToInteger, ISOLINE_TRAP_INVALID_CONVERSION_TO_INTEGER },
    { runtime::TrapCode::OutOfBoundsMemoryAccess, ISOLINE_TRAP_OUT_OF_BOUNDS_MEMORY_ACCESS },
    { runtime::TrapCode::OutOfBoundsTableAccess, ISOLINE_TRAP_OUT_OF_BOUNDS_TABLE_ACCESS },
    { runtime::TrapCode::UndefinedElement, ISOLINE_TRAP_UNDEFINED_ELEMENT },
    { runtime::TrapCode::UninitializedElement, ISOLINE_TRAP_UNINITIALIZED_ELEMENT },
    { runtime::TrapCode::IndirectCallTypeMismatch, ISOLINE_TRAP_INDIRECT_CALL_TYPE_MISMATCH },
    { runtime::TrapCode::NullFunctionReference, ISOLINE_TRAP_NULL_FUNCTION_REFERENCE },
    { runtime::TrapCode::NullReference, ISOLINE_TRAP_NULL_REFERENCE },
    { runtime::TrapCode::CallStackExhausted, ISOLINE_TRAP_CALL_STACK_EXHAUSTED },
    { runtime::TrapCode::HostTrap, ISOLINE_TRAP_HOST_TRAP },
    { runtime::TrapCode::NullExceptionReference, ISOLINE_TRAP_NULL_EXCEPTION_REFERENCE },
    { runtime::TrapCode::ExceptionLimitExceeded, ISOLINE_TRAP_EXCEPTION_LIMIT_EXCEEDED },
    { runtime::TrapCode::Interrupted, ISOLINE_TRAP_INTERRUPTED },
    { runtime::TrapCode::StepLimitExceeded, ISOLINE_TRAP_STEP_LIMIT_EXCEEDED },
    { runtime::TrapCode::StackBoundsUnavailable, ISOLINE_TRAP_STACK_BOUNDS_UNAVAILABLE },
    { runtime::TrapCode::UnalignedAtomic, ISOLINE_TRAP_UNALIGNED_ATOMIC },
    { runtime::TrapCode::ExpectedSharedMemory, ISOLINE_TRAP_EXPECTED_SHARED_MEMORY },
    { runtime::TrapCode::WaiterLimitExceeded, ISOLINE_TRAP_WAITER_LIMIT_EXCEEDED },
    { runtime::TrapCode::WaitNotAllowed, ISOLINE_TRAP_WAIT_NOT_ALLOWED },
    { runtime::TrapCode::CastFailure, ISOLINE_TRAP_CAST_FAILURE },
    { runtime::TrapCode::ArrayOutOfBounds, ISOLINE_TRAP_ARRAY_OUT_OF_BOUNDS },
    { runtime::TrapCode::NullStructReference, ISOLINE_TRAP_NULL_STRUCT_REFERENCE },
    { runtime::TrapCode::NullArrayReference, ISOLINE_TRAP_NULL_ARRAY_REFERENCE },
    { runtime::TrapCode::NullI31Reference, ISOLINE_TRAP_NULL_I31_REFERENCE },
    { runtime::TrapCode::AllocationLimitExceeded, ISOLINE_TRAP_ALLOCATION_LIMIT_EXCEEDED },
    { runtime::TrapCode::HeapCorrupted, ISOLINE_TRAP_HEAP_CORRUPTED },
});

/// One refusal: its C constant.
struct RefusalRow
{
    runtime::Refusal refusal;   ///< The C++ refusal.
    isoline_refusal_t cRefusal; ///< Its C constant.
};

/// Every runtime::Refusal, in enumerator order.
inline constexpr auto RefusalRows = std::to_array<RefusalRow>({
    { runtime::Refusal::TypeMaximum, ISOLINE_REFUSAL_TYPE_MAXIMUM },
    { runtime::Refusal::Limit, ISOLINE_REFUSAL_LIMIT },
    { runtime::Refusal::HostMemory, ISOLINE_REFUSAL_HOST_MEMORY },
    { runtime::Refusal::Guard, ISOLINE_REFUSAL_GUARD },
    { runtime::Refusal::Embedder, ISOLINE_REFUSAL_EMBEDDER },
});

/// What a host failure says, by its kind, when it reaches the caller as itself (no trap of the C layer's
/// stands for it).
inline constexpr auto HostFailureTexts = std::to_array<std::string_view>({
    "a host function failed",
    "a host function's results are not of its type",
    "a host function was given values not of their types",
    "a typed host function called into its store while the budget was lent to its caller",
});

/// What an argument mismatch says, by its MismatchKind.
inline constexpr auto MismatchTexts = std::to_array<std::string_view>({
    "the argument or result count is not the function's",
    "an argument is not of its type's kind",
    "a reference argument is outside its type's heap",
    "a null argument where the type admits none",
    "a reference argument names what the store does not hold",
});

/// Whether @p rows hold one row per enumerator of @p last's enumeration, each at its enumerator's index, read
/// through @p column.
template <typename Row, std::size_t Count, typename Enum>
[[nodiscard]] consteval auto isInOrder(std::array<Row, Count> const& rows, Enum Row::* column, Enum last)
    -> bool
{
    if (Count != static_cast<std::size_t>(last) + 1)
        return false;
    for (auto const index: std::views::iota(std::size_t { 0 }, Count))
        if (static_cast<std::size_t>(rows[index].*column) != index)
            return false;
    return true;
}

/// Whether each row's C constant, read through @p cColumn, is its index: the C numbers are the C++ ones.
template <typename Row, std::size_t Count, typename CValue>
[[nodiscard]] consteval auto cIsIndex(std::array<Row, Count> const& rows, CValue Row::* cColumn) -> bool
{
    for (auto const index: std::views::iota(std::size_t { 0 }, Count))
        if (static_cast<std::size_t>(rows[index].*cColumn) != index)
            return false;
    return true;
}

static_assert(isInOrder(CallFailureRows, &CallFailureRow::failure, api::LastCallFailure),
              "CallFailureRows: one row per api::CallFailure, in order");
static_assert(isInOrder(TrapCodeRows, &TrapCodeRow::code, runtime::LastTrapCode)
                  && cIsIndex(TrapCodeRows, &TrapCodeRow::cCode),
              "TrapCodeRows: one row per runtime::TrapCode, in order, its C constant its number");
static_assert(isInOrder(RefusalRows, &RefusalRow::refusal, runtime::LastRefusal)
                  && cIsIndex(RefusalRows, &RefusalRow::cRefusal),
              "RefusalRows: one row per runtime::Refusal, in order, its C constant its number");
static_assert(HostFailureTexts.size() == static_cast<std::size_t>(runtime::LastHostFailureKind) + 1,
              "HostFailureTexts: one text per runtime::HostFailureKind");
static_assert(MismatchTexts.size() == static_cast<std::size_t>(runtime::LastMismatchKind) + 1,
              "MismatchTexts: one text per runtime::MismatchKind");

/// The row of @p failure.
[[nodiscard]] constexpr auto callFailureRow(api::CallFailure failure) noexcept -> CallFailureRow const&
{
    return CallFailureRows[static_cast<std::size_t>(failure)];
}

} // namespace isoline::c::detail
