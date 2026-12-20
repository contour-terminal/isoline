// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/StreamBuiltins.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include <isoline/api/Types.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/BuiltinCalls.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

using canonical::TrapCode;
using canonical::trapOf;

namespace
{

    /// The event @p end's copy or cancel reports, at @p index of its holder's table: taken now when it is
    /// pending; else none for @p asyncness Async, which returns CopyBlocked, or waited for on the current
    /// thread (definitions.py's wait_for_pending_event, then get_pending_event).
    /// @return The event's payload, CopyBlocked, or the wait's trap.
    [[nodiscard]] std::expected<uint32_t, Trap> deliverEvent(IBuiltinHost& host,
                                                             End& end,
                                                             binary::Asyncness asyncness,
                                                             uint32_t index)
    {
        auto const code = endKindRow(end.kind()).code;
        auto event = Event {};
        if (end.hasPendingEvent())
            event = end.takePendingEvent();
        else if (asyncness == binary::Asyncness::Async)
            return CopyBlocked;
        else if (auto waited = end.waitForPendingEvent(currentThreadOf(host)); waited)
            event = *waited;
        else
            return std::unexpected { std::move(waited.error()) };
        // definitions.py asserts it: the end's copy, by its holder's index, never BLOCKED.
        Require(event.code == code && event.p1 == index && event.p2 != CopyBlocked);
        return event.p2;
    }

    /// The `async` of a built-in: its `async` option for a copy, its `async` immediate for a cancel.
    [[nodiscard]] binary::Asyncness asyncnessOf(BuiltinBinding const& binding,
                                                EndOperation operation) noexcept
    {
        if (operation == EndOperation::Cancel)
        {
            // validated: (type, async)
            ISOLINE_PRECONDITION(binding.immediates.size() == 2);
            return binding.immediates[1] != 0 ? binary::Asyncness::Async : binary::Asyncness::Sync;
        }
        return binding.options.abi == canonical::AsyncOption::Async ? binary::Asyncness::Async
                                                                    : binary::Asyncness::Sync;
    }

    /// The core type of a copy (validated): (i32, p, p) -> p for a stream, (i32, p) -> i32 for a future, p
    /// the pointer type of its memory, i32 without one.
    [[nodiscard]] isoline::api::FuncType copyTypeOf(BuiltinBinding const& binding, EndFamily family)
    {
        auto const pointer = pointerValueType(binding.options.pointer);
        if (family == EndFamily::Stream)
            return isoline::api::FuncType { .params = { CoreI32, pointer, pointer }, .results = { pointer } };
        return isoline::api::FuncType { .params = { CoreI32, pointer }, .results = { CoreI32 } };
    }

} // namespace

EndBuiltinRow const& endBuiltinRow(binary::CanonBuiltin builtin) noexcept
{
    auto const offset =
        static_cast<std::size_t>(builtin) - static_cast<std::size_t>(binary::CanonBuiltin::StreamNew);
    ISOLINE_PRECONDITION(builtin >= binary::CanonBuiltin::StreamNew && offset < EndBuiltinTable.size());
    return EndBuiltinTable[offset];
}

std::expected<uint64_t, Trap> streamNew(IBuiltinHost& host,
                                        uint32_t instance,
                                        WaitableKind readable,
                                        ElementType const& elements)
{
    if (auto left = checkMayLeave(host, instance); !left)
        return std::unexpected { std::move(left.error()) };
    auto made = host.ends().newPair(readable, elements, instance);
    if (!made)
        return std::unexpected { std::move(made.error()) };
    auto& handles = host.resources().instances()[instance].handles;
    auto const kinds = std::array { readable, endKindRow(readable).peer };
    auto const refs = std::array { made->first, made->second };
    auto indices = std::array<uint32_t, 2> {};
    for (auto const side: { 0U, 1U })
    {
        auto* const end = host.ends().find(refs[side]);
        Require(end != nullptr);
        auto added = handles.add(WaitableEntry { .kind = kinds[side], .waitable = end });
        if (!added)
            return std::unexpected { std::move(added.error()) };
        end->rekey(instance, *added, elements);
        indices[side] = *added;
    }
    return uint64_t { indices[0] } | (uint64_t { indices[1] } << 32U);
}

std::expected<uint32_t, Trap> copyBuiltin(
    ComponentStore& store, CopyBinding const& binding, uint32_t index, uint64_t pointer, uint64_t length)
{
    if (auto left = checkMayLeave(store, binding.instance); !left)
        return std::unexpected { std::move(left.error()) };
    auto found = endAt(
        store.resources().instances(), binding.instance, index, binding.kind, binding.elements.identity);
    if (!found)
        return std::unexpected { std::move(found.error()) };
    auto& end = **found;
    auto const direction = endKindRow(binding.kind).direction;
    auto const site =
        GuestBufferSite { .instance = binding.instance, .side = binding.side, .options = &binding.options };
    auto copied = end.copy(binding.asyncness, direction, [&] {
        return makeGuestBuffer(store, site, binding.elements, direction, pointer, length)
            .transform([](std::unique_ptr<GuestBuffer> buffer) {
                return std::unique_ptr<IElementBuffer> { std::move(buffer) };
            });
    });
    if (!copied)
        return std::unexpected { std::move(copied.error()) };
    // A synchronous cancel that came, from another stack, while the host served this copy waits for its event
    // (End::cancel()): the event is the cancel's, and this copy returns BLOCKED, as if it had before the
    // cancel came. A synchronous copy cannot, and would wait beside it for that one event: it traps as a
    // cancel of a copy a thread waits for synchronously does.
    if (end.syncWaiter() == SyncWaiter::Waiting)
    {
        if (binding.asyncness == binary::Asyncness::Async)
            return CopyBlocked;
        return std::unexpected { trapOf(TrapCode::ConcurrentFutureStreamOp) };
    }
    return deliverEvent(store, end, binding.asyncness, index);
}

std::expected<uint32_t, Trap> cancelCopy(IBuiltinHost& host,
                                         uint32_t instance,
                                         WaitableKind kind,
                                         ElementType const& elements,
                                         binary::Asyncness asyncness,
                                         uint32_t index)
{
    if (auto left = checkMayLeave(host, instance); !left)
        return std::unexpected { std::move(left.error()) };
    auto found = endAt(host.resources().instances(), instance, index, kind, elements.identity);
    if (!found)
        return std::unexpected { std::move(found.error()) };
    auto& end = **found;
    if (auto cancelled = end.cancel(asyncness); !cancelled)
        return std::unexpected { std::move(cancelled.error()) };
    return deliverEvent(host, end, asyncness, index);
}

std::expected<void, Trap> dropEnd(
    IBuiltinHost& host, uint32_t instance, WaitableKind kind, ElementType const& elements, uint32_t index)
{
    if (auto left = checkMayLeave(host, instance); !left)
        return left;
    auto& instances = host.resources().instances();
    auto found = endAt(instances, instance, index, kind, elements.identity);
    if (!found)
        return std::unexpected { std::move(found.error()) };
    // Every check before the handle goes: a refused drop keeps it, as the trap locks the store down. The
    // handle goes before the end does, so that a failing remove leaves no slot naming a destroyed end.
    auto& end = **found;
    if (auto admitted = end.admitDrop(); !admitted)
        return admitted;
    auto const removed = instances[instance].handles.remove(index);
    Require(removed.has_value());
    end.dropUnchecked();
    return {};
}

std::expected<void, Trap> forwardEnds(IBuiltinHost& host,
                                      uint32_t instance,
                                      WaitableKind readable,
                                      ElementType const& elements,
                                      uint32_t readableIndex,
                                      uint32_t writableIndex)
{
    if (auto left = checkMayLeave(host, instance); !left)
        return left;
    auto& instances = host.resources().instances();
    auto source = endAt(instances, instance, readableIndex, readable, elements.identity);
    if (!source)
        return std::unexpected { std::move(source.error()) };
    if (auto admitted = (*source)->admitForward(); !admitted)
        return admitted;
    // definitions.py removes the readable end's handle before it looks at the writable one's: the same index
    // names no handle any more.
    if (writableIndex == readableIndex)
        return std::unexpected { trapOf(TrapCode::UnknownHandle, writableIndex) };
    auto destination =
        endAt(instances, instance, writableIndex, endKindRow(readable).peer, elements.identity);
    if (!destination)
        return std::unexpected { std::move(destination.error()) };
    if (auto admitted = (*destination)->admitForward(); !admitted)
        return admitted;
    if (auto admitted = End::admitForwardPair(**source, **destination); !admitted)
        return admitted;
    // Every check before the handles go: a refused forward keeps them, as dropEnd() keeps its handle. Both
    // handles go before the ends do (End::forward() destroys them).
    for (auto const index: { readableIndex, writableIndex })
    {
        auto const removed = instances[instance].handles.remove(index);
        Require(removed.has_value());
    }
    return End::forward(**source, **destination);
}

namespace
{
    /// The built-in that copies to or from an end: `stream.read`, `stream.write` and the futures' two.
    /// @param binding What it is bound to.
    /// @param kind Its end's kind.
    /// @param row The built-in's row.
    /// @param elements What the end's copies move.
    [[nodiscard]] BuiltinFunction makeCopyBuiltin(BuiltinBinding const& binding,
                                                  EndKindRow const& kind,
                                                  EndBuiltinRow const& row,
                                                  ElementType const& elements)
    {
        // Shared, so that the options a pending buffer points to stay where they are.
        auto const copy = std::make_shared<CopyBinding const>(
            CopyBinding { .kind = row.kind,
                          .elements = elements,
                          .asyncness = asyncnessOf(binding, row.operation),
                          .instance = binding.instance,
                          .side = binding.side,
                          .options = binding.options });
        auto const future = kind.family == EndFamily::Future;
        return asyncBuiltin(
            binding,
            copyTypeOf(binding, kind.family),
            [&store = storeOf(binding), copy, future](std::span<isoline::api::Value const> args) {
                auto const length = future ? uint64_t { 1 } : bitsOf(args[2]);
                return oneResult(copyBuiltin(store, *copy, indexArgument(args[0]), bitsOf(args[1]), length));
            });
    }
} // namespace

BuiltinFunction makeEndBuiltin(BuiltinBinding const& binding)
{
    auto const& row = endBuiltinRow(binding.builtin);
    Require(binding.valueType.has_value() && binding.side.arena != nullptr
            && binding.side.bindings != nullptr);
    auto const elements = elementsOf(*binding.side.arena, *binding.valueType, *binding.side.bindings);
    auto const& kind = endKindRow(row.kind);
    switch (row.operation)
    {
        case EndOperation::New:
            return asyncBuiltin(
                binding,
                isoline::api::FuncType {
                    .params = {},
                    .results = { isoline::api::ValueType { .kind = isoline::api::ValueKind::I64 } } },
                [&host = binding.host, instance = binding.instance, readable = row.kind, elements](auto) {
                    return oneResult(streamNew(host, instance, readable, elements));
                });
        case EndOperation::Copy: return makeCopyBuiltin(binding, kind, row, elements);
        case EndOperation::Cancel:
            return asyncBuiltin(
                binding,
                i32Type(1, 1),
                [&host = binding.host,
                 instance = binding.instance,
                 endKind = row.kind,
                 elements,
                 asyncness = asyncnessOf(binding, row.operation)](std::span<isoline::api::Value const> args) {
                    return oneResult(
                        cancelCopy(host, instance, endKind, elements, asyncness, indexArgument(args[0])));
                });
        case EndOperation::Drop:
            return asyncBuiltin(
                binding,
                i32Type(1, 0),
                [&host = binding.host, instance = binding.instance, endKind = row.kind, elements](
                    std::span<isoline::api::Value const> args) {
                    return noResult(dropEnd(host, instance, endKind, elements, indexArgument(args[0])));
                });
        case EndOperation::Forward: break;
    }
    return asyncBuiltin(
        binding,
        i32Type(2, 0),
        [&host = binding.host, instance = binding.instance, readable = row.kind, elements](
            std::span<isoline::api::Value const> args) {
            return noResult(forwardEnds(
                host, instance, readable, elements, indexArgument(args[0]), indexArgument(args[1])));
        });
}

} // namespace isoline::component::runtime
