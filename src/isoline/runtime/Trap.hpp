// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>

#include <isoline/meta/EnumRows.hpp>

namespace isoline::runtime
{

/// Why execution trapped.
///
/// The enumerators are the rows of TrapTable, in the same order; adding a trap is adding an
/// enumerator here and a row there.
enum class TrapCode : uint8_t
{
    Unreachable,
    IntegerDivideByZero,
    IntegerOverflow,
    InvalidConversionToInteger,
    OutOfBoundsMemoryAccess,
    OutOfBoundsTableAccess,
    UndefinedElement,
    UninitializedElement,
    IndirectCallTypeMismatch,
    NullFunctionReference,
    NullReference,
    CallStackExhausted,
    HostTrap,
    NullExceptionReference,
    ExceptionLimitExceeded,
    Interrupted,
    StepLimitExceeded,
    StackBoundsUnavailable,
    UnalignedAtomic,
    ExpectedSharedMemory,
    WaiterLimitExceeded,
    WaitNotAllowed,
    CastFailure,
    ArrayOutOfBounds,
    NullStructReference,
    NullArrayReference,
    NullI31Reference,
    AllocationLimitExceeded,
    HeapCorrupted,
};

/// The last TrapCode enumerator, for checking TrapTable's size.
inline constexpr auto LastTrapCode = TrapCode::HeapCorrupted;

/// What the reference interpreter appends to a trap's message.
enum class TrapDetail : uint8_t
{
    None,  ///< Nothing: the message is the row's text.
    Index, ///< The index the trap names (Trap::subject), after a space, as Int64.to_string spells it.
};

/// One trap: its code and the message the spec test suite expects for it.
struct TrapRow
{
    TrapCode code;                ///< The trap.
    std::string_view specMessage; ///< The spec suite's message; HostTrap's is ours, the spec has none.
    TrapDetail detail = TrapDetail::None; ///< What the interpreter appends to it.
};

/// Every trap, one row each, in TrapCode order.
inline constexpr auto TrapTable = std::to_array<TrapRow>({
    { .code = TrapCode::Unreachable, .specMessage = "unreachable" },
    { .code = TrapCode::IntegerDivideByZero, .specMessage = "integer divide by zero" },
    { .code = TrapCode::IntegerOverflow, .specMessage = "integer overflow" },
    { .code = TrapCode::InvalidConversionToInteger, .specMessage = "invalid conversion to integer" },
    { .code = TrapCode::OutOfBoundsMemoryAccess, .specMessage = "out of bounds memory access" },
    { .code = TrapCode::OutOfBoundsTableAccess, .specMessage = "out of bounds table access" },
    // call_indirect's: the interpreter appends the table element's index.
    { .code = TrapCode::UndefinedElement, .specMessage = "undefined element", .detail = TrapDetail::Index },
    { .code = TrapCode::UninitializedElement,
      .specMessage = "uninitialized element",
      .detail = TrapDetail::Index },
    { .code = TrapCode::IndirectCallTypeMismatch, .specMessage = "indirect call type mismatch" },
    // call_ref's, and ref.as_non_null's.
    { .code = TrapCode::NullFunctionReference, .specMessage = "null function reference" },
    { .code = TrapCode::NullReference, .specMessage = "null reference" },
    { .code = TrapCode::CallStackExhausted, .specMessage = "call stack exhausted" },
    { .code = TrapCode::HostTrap, .specMessage = "host trap" },
    // throw_ref's of a null exnref.
    { .code = TrapCode::NullExceptionReference, .specMessage = "null exception reference" },
    // A throw past the store's exception limits (StoreLimits): Isoline's, the spec has none.
    { .code = TrapCode::ExceptionLimitExceeded, .specMessage = "exception limit exceeded" },
    // The store's interrupt was raised (Interrupter): Isoline's, the spec has none.
    { .code = TrapCode::Interrupted, .specMessage = "interrupted" },
    // The outermost invocation spent StoreLimits::maxSteps: Isoline's, the spec has none.
    { .code = TrapCode::StepLimitExceeded, .specMessage = "step limit exceeded" },
    // An entry into compiled code refused before anything ran, because the calling thread's stack bounds are
    // unknown (execution::StackBoundsError::Unavailable), so no native stack limit could be set: Isoline's,
    // the spec has none. Not an exhaustion: the thread may have stack enough, the system did not say.
    { .code = TrapCode::StackBoundsUnavailable, .specMessage = "stack bounds unavailable" },
    // An atomic access whose effective address is not a multiple of its width: the threads proposal's, which
    // the spec interpreter spells "unaligned atomic memory access" and its suite matches by this prefix.
    { .code = TrapCode::UnalignedAtomic, .specMessage = "unaligned atomic" },
    // memory.atomic.wait32 or wait64 on a memory that is not shared: the threads proposal's.
    { .code = TrapCode::ExpectedSharedMemory, .specMessage = "expected shared memory" },
    // A wait past SharedMemoryOptions::maxWaiters agents waiting on its memory at once: Isoline's, the spec
    // has none.
    { .code = TrapCode::WaiterLimitExceeded, .specMessage = "waiter limit exceeded" },
    // A wait in a store whose WaitPolicy is Trap, which must never park its thread: Isoline's, the spec has
    // none.
    { .code = TrapCode::WaitNotAllowed, .specMessage = "wait not allowed" },
    // ref.cast of an operand not of the target type.
    { .code = TrapCode::CastFailure, .specMessage = "cast failure" },
    // An array access, fill, copy or init past an array's length.
    { .code = TrapCode::ArrayOutOfBounds, .specMessage = "out of bounds array access" },
    // struct.get and struct.set of a null.
    { .code = TrapCode::NullStructReference, .specMessage = "null structure reference" },
    // array.get, array.set, array.len and the bulk array instructions of a null.
    { .code = TrapCode::NullArrayReference, .specMessage = "null array reference" },
    // i31.get_s and i31.get_u of a null.
    { .code = TrapCode::NullI31Reference, .specMessage = "null i31 reference" },
    // An allocation past StoreLimits::maxGcHeapBytes that no collection made room for (D4): Isoline's, the
    // spec has none.
    { .code = TrapCode::AllocationLimitExceeded, .specMessage = "allocation limit exceeded" },
    // A heap check found an object header no layout names: Isoline's, the spec has none, and no guest can
    // cause it.
    { .code = TrapCode::HeapCorrupted, .specMessage = "heap corrupted" },
});

static_assert(meta::firstMisplacedRow<LastTrapCode>(TrapTable, &TrapRow::code) == meta::NoMisplacedRow,
              "TrapTable must hold one row per TrapCode, at the index of its enumerator");

/// A trap: execution stopped, and why.
struct Trap
{
    /// Builds a trap; there is no default code, so a trap that forgets to name one does not compile.
    /// @param code Why it trapped.
    /// @param subject The index it names, if any.
    constexpr explicit Trap(TrapCode code, std::optional<int64_t> subject = {}) noexcept:
        code { code }, subject { subject }
    {
    }

    /// Why it trapped.
    TrapCode code;
    /// The index it names, such as call_indirect's table element; empty when it names none.
    ///
    /// The interpreter widens an i32 index to an unsigned 64-bit address and prints that signed
    /// (Int64.to_string), so this holds the address's bits as an int64_t: 2^32 - 1 stays positive,
    /// and only an i64 index of 2^63 or more reads negative.
    std::optional<int64_t> subject;

    bool operator==(Trap const&) const = default;
};

/// A trap that names no index, as the error of a fallible step.
/// @param code Why it trapped.
/// @return The trap, ready to return as a std::expected's error.
[[nodiscard]] constexpr std::unexpected<Trap> trap(TrapCode code) noexcept
{
    return std::unexpected { Trap { code } };
}

/// The message the spec test suite expects for @p code.
/// @param code The trap to describe.
/// @return Its row's message in TrapTable.
[[nodiscard]] constexpr std::string_view specMessage(TrapCode code) noexcept
{
    return TrapTable[static_cast<std::size_t>(code)].specMessage;
}

/// The message the reference interpreter reports for @p trap: its row's message, followed by the
/// index it names, in decimal, when the row's detail is Index.
/// @param trap The trap to describe.
/// @return The message the spec suite's assertions match as a prefix.
[[nodiscard]] inline std::string specMessage(Trap const& trap)
{
    auto const& row = TrapTable[static_cast<std::size_t>(trap.code)];
    if (row.detail == TrapDetail::Index && trap.subject)
        return std::format("{} {}", row.specMessage, *trap.subject);
    return std::string { row.specMessage };
}

} // namespace isoline::runtime
