// SPDX-License-Identifier: Apache-2.0
#pragma once
// The stream and future built-ins of the component model's async half (P12 Task 6): `stream.new`,
// `stream.read`, `stream.write`, `stream.cancel-read`, `stream.cancel-write`, `stream.drop-readable`,
// `stream.drop-writable`, `stream.forward`, and their `future` counterparts (definitions.py:2410-2540).

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>

#include <isoline/component/binary/Component.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/Builtins.hpp>
#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/Streams.hpp>

namespace isoline::component::runtime
{

class ComponentStore;

/// What a stream or future built-in does to its ends.
enum class EndOperation : uint8_t
{
    New,     ///< Makes a pair (canon_stream_new, canon_future_new).
    Copy,    ///< Reads or writes through one (copy).
    Cancel,  ///< Cancels its copy (cancel_copy).
    Drop,    ///< Drops one (drop).
    Forward, ///< Splices a readable end into a writable one (forward).
};

/// One row of EndBuiltinTable: a built-in, the end it acts on, and what it does.
struct EndBuiltinRow
{
    binary::CanonBuiltin builtin; ///< The built-in.
    /// The kind of end it takes: the readable one for a `new`, which makes both, and for a `forward`, whose
    /// second end is that kind's EndKindRow::peer.
    WaitableKind kind;
    EndOperation operation; ///< What it does.
};

/// Every stream and future built-in, in enumerator order, from `stream.new` to `future.forward`.
inline constexpr auto EndBuiltinTable = std::to_array<EndBuiltinRow>({
    { binary::CanonBuiltin::StreamNew, WaitableKind::ReadableStream, EndOperation::New },
    { binary::CanonBuiltin::StreamRead, WaitableKind::ReadableStream, EndOperation::Copy },
    { binary::CanonBuiltin::StreamWrite, WaitableKind::WritableStream, EndOperation::Copy },
    { binary::CanonBuiltin::StreamCancelRead, WaitableKind::ReadableStream, EndOperation::Cancel },
    { binary::CanonBuiltin::StreamCancelWrite, WaitableKind::WritableStream, EndOperation::Cancel },
    { binary::CanonBuiltin::StreamDropReadable, WaitableKind::ReadableStream, EndOperation::Drop },
    { binary::CanonBuiltin::StreamDropWritable, WaitableKind::WritableStream, EndOperation::Drop },
    { binary::CanonBuiltin::StreamForward, WaitableKind::ReadableStream, EndOperation::Forward },
    { binary::CanonBuiltin::FutureNew, WaitableKind::ReadableFuture, EndOperation::New },
    { binary::CanonBuiltin::FutureRead, WaitableKind::ReadableFuture, EndOperation::Copy },
    { binary::CanonBuiltin::FutureWrite, WaitableKind::WritableFuture, EndOperation::Copy },
    { binary::CanonBuiltin::FutureCancelRead, WaitableKind::ReadableFuture, EndOperation::Cancel },
    { binary::CanonBuiltin::FutureCancelWrite, WaitableKind::WritableFuture, EndOperation::Cancel },
    { binary::CanonBuiltin::FutureDropReadable, WaitableKind::ReadableFuture, EndOperation::Drop },
    { binary::CanonBuiltin::FutureDropWritable, WaitableKind::WritableFuture, EndOperation::Drop },
    { binary::CanonBuiltin::FutureForward, WaitableKind::ReadableFuture, EndOperation::Forward },
});

static_assert(
    [] {
        auto expected = static_cast<std::size_t>(binary::CanonBuiltin::StreamNew);
        for (auto const& row: EndBuiltinTable)
        {
            if (static_cast<std::size_t>(row.builtin) != expected)
                return false;
            ++expected;
        }
        return expected == static_cast<std::size_t>(binary::CanonBuiltin::FutureForward) + 1;
    }(),
    "EndBuiltinTable must hold one row per stream and future built-in, in enumerator order");

/// The row of @p builtin.
/// @param builtin A stream or future built-in (checked).
/// @return Its EndBuiltinTable row.
[[nodiscard]] EndBuiltinRow const& endBuiltinRow(binary::CanonBuiltin builtin) noexcept;

/// What a `stream.read`, `stream.write`, `future.read` or `future.write` is made for: the end kind it copies
/// through, what the elements are, whether it waits, and where its buffers are. It outlives every buffer it
/// makes, which keeps a pointer to its options.
struct CopyBinding
{
    WaitableKind kind = WaitableKind::ReadableStream; ///< The end kind it copies through.
    ElementType elements {};                          ///< What its stream or future carries.
    /// Whether it waits for its copy to complete (Sync) or returns CopyBlocked (Async): its `async` option.
    binary::Asyncness asyncness = binary::Asyncness::Sync;
    uint32_t instance = 0;      ///< The instance whose core code calls it.
    InstanceSide side {};       ///< That instance's types and bindings.
    ResolvedOptions options {}; ///< Its canonical options, resolved: its buffers' memory and realloc.
};

/// `canon stream.new` and `canon future.new` (definitions.py's canon_stream_new, canon_future_new): a pair of
/// ends, the readable one added to @p instance's table first.
/// @param host The store.
/// @param instance The instance whose core code called it.
/// @param readable WaitableKind::ReadableStream or ReadableFuture (checked).
/// @param elements What the ends carry.
/// @return The readable end's index, ORed with the writable end's shifted left by 32; or CannotLeave,
///         LiveValueBytes, or Handles. A trap after the pair was made leaves it to the store, which a trap
///         locks down, and whose release destroys every end.
/// @throws std::bad_alloc When an end or a trap's message cannot be allocated.
[[nodiscard]] std::expected<uint64_t, Trap> streamNew(IBuiltinHost& host,
                                                      uint32_t instance,
                                                      WaitableKind readable,
                                                      ElementType const& elements);

/// `canon {stream,future}.{read,write}` (definitions.py's copy): checks the end, makes the copy's guest
/// buffer, and copies; a synchronous copy then waits for its event (Waitable::waitForPendingEvent()).
/// @param store The store.
/// @param binding The built-in's binding.
/// @param index The end's handle index.
/// @param pointer The buffer's first element.
/// @param length Its elements: 1 for a future.
/// @return The event's payload, a CopyResult ORed with a stream's progress shifted left by 4; or
///         CopyBlocked for an asynchronous copy that waits; or CannotLeave, UnknownHandle, WrongHandleType,
///         End::copy()'s traps, or Unwound.
/// @throws std::bad_alloc When a buffer, an element or a trap's message cannot be allocated.
[[nodiscard]] std::expected<uint32_t, Trap> copyBuiltin(
    ComponentStore& store, CopyBinding const& binding, uint32_t index, uint64_t pointer, uint64_t length);

/// `canon {stream,future}.cancel-{read,write}` (definitions.py's cancel_copy).
/// @param host The store.
/// @param instance The instance whose core code called it.
/// @param kind The end kind it cancels the copy of.
/// @param elements What the end's stream or future carries.
/// @param asyncness Its `async` immediate: whether it returns CopyBlocked rather than wait for its event.
/// @param index The end's handle index.
/// @return The event's payload; or CopyBlocked; or CannotLeave, UnknownHandle, WrongHandleType,
/// End::cancel()'s
///         traps, or Unwound.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<uint32_t, Trap> cancelCopy(IBuiltinHost& host,
                                                       uint32_t instance,
                                                       WaitableKind kind,
                                                       ElementType const& elements,
                                                       binary::Asyncness asyncness,
                                                       uint32_t index);

/// `canon {stream,future}.drop-{readable,writable}` (definitions.py's drop): the end leaves the table, and
/// its other end is told.
/// @param host The store.
/// @param instance The instance whose core code called it.
/// @param kind The end kind it drops.
/// @param elements What the end's stream or future carries.
/// @param index The end's handle index.
/// @return Nothing; or CannotLeave, UnknownHandle, WrongHandleType, or End::dropEnd()'s traps, the handle
/// kept.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<void, Trap> dropEnd(
    IBuiltinHost& host, uint32_t instance, WaitableKind kind, ElementType const& elements, uint32_t index);

/// `canon {stream,future}.forward` (definitions.py's forward): both ends leave the table, and the readable
/// end's writer feeds the writable end's reader from now on (End::forward()).
/// @param host The store.
/// @param instance The instance whose core code called it.
/// @param readable WaitableKind::ReadableStream or ReadableFuture (checked).
/// @param elements What the ends' streams or futures carry.
/// @param readableIndex The readable end's handle index.
/// @param writableIndex The writable end's handle index.
/// @return Nothing; or CannotLeave; for each end in turn UnknownHandle, WrongHandleType, or
/// End::admitForward()'s
///         traps (UnknownHandle for the writable one when both indices are one, as the readable one's handle
///         is gone by then), then End::admitForwardPair()'s, every one before a handle goes; or the trap the
///         spliced copy ended in.
/// @throws std::bad_alloc When an element or a trap's message cannot be allocated.
[[nodiscard]] std::expected<void, Trap> forwardEnds(IBuiltinHost& host,
                                                    uint32_t instance,
                                                    WaitableKind readable,
                                                    ElementType const& elements,
                                                    uint32_t readableIndex,
                                                    uint32_t writableIndex);

} // namespace isoline::component::runtime
