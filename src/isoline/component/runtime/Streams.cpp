// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/Streams.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/component/canonical/GuestMemory.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Growth.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

using canonical::TrapCode;
using canonical::trapOf;

namespace
{
    /// The ValueKind of @p type's elements, when it has a payload.
    [[nodiscard]] std::optional<types::ValueKind> elementKind(ElementType const& type) noexcept
    {
        if (!type.element)
            return std::nullopt;
        return (*type.arena)[*type.element].kind;
    }

    /// The memory of a guest buffer at @p site, looked up afresh at each access (MemoryViewing::None): guest
    /// code may grow and move it between two copies of a pending buffer.
    /// @param site A typed buffer's, whose options give a memory (checked).
    [[nodiscard]] GuestMemory memoryAt(ComponentStore& store, GuestBufferSite const& site) noexcept
    {
        auto const& options = *site.options;
        ISOLINE_PRECONDITION(options.memory.has_value());
        return GuestMemory { store,
                             *options.memory,
                             options.realloc,
                             options.pointer,
                             store.instanceState(site.instance),
                             MemoryViewing::None };
    }

    /// The memory of @p buffer, as memoryAt().
    [[nodiscard]] GuestMemory memoryOf(GuestBuffer const& buffer) noexcept
    {
        return memoryAt(buffer.store(), buffer.site());
    }

    /// A lift or lower context of @p buffer's side, over @p memory and @p handles; its borrows belong to no
    /// call (definitions.py's borrow_scope = None), as a payload holds none.
    [[nodiscard]] canonical::LiftContext contextOf(GuestBuffer const& buffer,
                                                   GuestMemory& memory,
                                                   ResourceOperations& handles) noexcept
    {
        auto const& site = buffer.site();
        return canonical::LiftContext { .arena = *site.side.arena,
                                        .layouts = site.side.layouts->all(),
                                        .memory = &memory,
                                        .encoding = site.options->encoding,
                                        .budget = buffer.store().liveBytes(),
                                        .handles = handles,
                                        .scratch = buffer.store().scratch(),
                                        .pointer = site.options->pointer,
                                        .polls = buffer.polls() };
    }

    /// Values of no root: the elements of a payload of none, which carry no value.
    [[nodiscard]] canonical::Values noValues(GuestBuffer const& buffer)
    {
        auto builder = canonical::ValueBuilder { *buffer.site().side.arena, {}, buffer.store().liveBytes() };
        auto values = builder.finish();
        Guarantee(values.has_value());
        return std::move(*values);
    }

    /// Whether copyElements() may move the elements between @p from and @p to as bytes: one integer kind, or
    /// none, on both sides. A float is lifted, which canonicalizes its NaNs, so it takes the generic path.
    [[nodiscard]] bool bytesAdmitted(GuestBuffer const& from, GuestBuffer const& to) noexcept
    {
        auto const kind = elementKind(from.elementType());
        auto const integer = !kind || (*kind >= types::ValueKind::S8 && *kind <= types::ValueKind::U64);
        return integer && kind == elementKind(to.elementType());
    }

    /// Whether @p type's elements may hold an own.
    [[nodiscard]] bool holdsOwns(ElementType const& type) noexcept
    {
        return type.element && types::holds((*type.arena)[*type.element].handles, types::HandleContent::Own);
    }

    /// The order a copy moves its run's chunks in.
    enum class ChunkOrder : uint8_t
    {
        FrontToBack, ///< The reference's order of lifts, lowerings and handles.
        BackToFront, ///< For a reader's run that starts inside the writer's, in one memory.
    };

    /// The order of a copy of @p count elements from @p from to @p to: back to front when the reader's run
    /// starts inside the writer's in one memory, so that no chunk is overwritten before it is read and the
    /// reader sees the writer's elements as they were, as the reference's read-then-write does; else front
    /// to back.
    [[nodiscard]] ChunkOrder chunkOrderOf(GuestBuffer const& from,
                                          GuestBuffer const& to,
                                          uint32_t count) noexcept
    {
        auto const& source = from.site().options->memory;
        auto const& destination = to.site().options->memory;
        auto const oneMemory = source && destination && source->address() == destination->address();
        auto const end = from.pointer() + (uint64_t { count } * from.elementBytes());
        if (oneMemory && to.pointer() > from.pointer() && to.pointer() < end)
        {
            // Back to front reverses the order of the lowerings, so of their `realloc` calls and of the
            // handles they add: unobservable only for numbers or none. One memory is one instance's, whose
            // copies move nothing else (definitions.py:966, IntraComponentNonNumeric).
            ISOLINE_PRECONDITION(isNoneOrNumber(from.elementType()));
            return ChunkOrder::BackToFront;
        }
        return ChunkOrder::FrontToBack;
    }

    /// Calls @p step with the offset and the length of each run of at most @p chunk that makes up
    /// [0, @p total), in @p order.
    /// @return Nothing, or the first trap a step returned; no step runs after it.
    template <typename Step>
    [[nodiscard]] std::expected<void, canonical::Trap> forEachChunk(uint64_t total,
                                                                    uint64_t chunk,
                                                                    ChunkOrder order,
                                                                    Step const& step)
    {
        auto runs = std::views::iota(uint64_t { 0 }, (total + chunk - 1) / chunk)
                    | std::views::transform([total, chunk](uint64_t index) {
                          auto const offset = index * chunk;
                          return std::pair { offset, std::min(chunk, total - offset) };
                      });
        auto const each = [&step](auto ordered) -> std::expected<void, canonical::Trap> {
            for (auto const [offset, length]: ordered)
            {
                if (auto done = step(offset, length); !done)
                    return done;
            }
            return {};
        };
        if (order == ChunkOrder::BackToFront)
            return each(runs | std::views::reverse);
        return each(runs);
    }

    /// copyElements()' byte path: @p count elements' bytes, in chunks of a ScratchPool buffer, each read
    /// wholly before it is written, in chunkOrderOf()'s order.
    [[nodiscard]] std::expected<void, canonical::Trap> copyBytes(GuestBuffer& from,
                                                                 GuestBuffer& to,
                                                                 uint32_t count)
    {
        Require(from.elementBytes() == to.elementBytes());
        auto const total = uint64_t { count } * from.elementBytes();
        if (total != 0)
        {
            auto source = memoryOf(from);
            auto destination = memoryOf(to);
            auto const lease = from.store().scratch().lease();
            auto const chunk = lease.bytes();
            auto polls = canonical::BulkPolls {};
            auto copied =
                forEachChunk(total,
                             chunk.size(),
                             chunkOrderOf(from, to, count),
                             [&](uint64_t offset, uint64_t length) -> std::expected<void, canonical::Trap> {
                                 auto const bytes = chunk.first(static_cast<std::size_t>(length));
                                 if (auto read = source.read(from.pointer() + offset, bytes); !read)
                                     return read; // uncovered(defence)
                                 if (auto written = destination.write(to.pointer() + offset, bytes); !written)
                                     return written; // uncovered(defence)
                                 return polls.copied(source, length);
                             });
            if (!copied)
                return copied;
        }
        from.advance(count);
        to.advance(count);
        return {};
    }

    /// After a write of @p values failed: the owns the read lifted are in no table (a failed lowering rolls
    /// back what it added), so they go back to their holder, as PassedValues gives a call's back.
    /// @param guestFrom The writer's buffer, when it is a guest's.
    /// @param guestTo The reader's buffer, when it is a guest's.
    void undeliverUnwritten(GuestBuffer const* guestFrom,
                            GuestBuffer const* guestTo,
                            canonical::Values const& values)
    {
        auto const* const guest = guestFrom != nullptr ? guestFrom : guestTo;
        if (guest != nullptr && holdsOwns(guest->elementType()))
            guest->store().undeliver(ownsOf(values),
                                     guestFrom != nullptr ? OwnHolder::Guest : OwnHolder::Host);
    }

    /// copyElements()' generic path between two guest buffers: CopyChunkElements at a time through the lift
    /// and the lower, each chunk lifted wholly before it is lowered, in chunkOrderOf()'s order; both advance
    /// once every chunk moved.
    [[nodiscard]] std::expected<void, canonical::Trap> copyGuestElements(ReadableGuestBuffer& from,
                                                                         WritableGuestBuffer& to,
                                                                         uint32_t count)
    {
        auto copied =
            forEachChunk(count,
                         CopyChunkElements,
                         chunkOrderOf(from, to, count),
                         [&](uint64_t offset, uint64_t length) -> std::expected<void, canonical::Trap> {
                             auto const skip = static_cast<uint32_t>(offset);
                             auto const elements = static_cast<uint32_t>(length);
                             auto values = from.lift(skip, elements);
                             if (!values)
                                 return std::unexpected { std::move(values.error()) };
                             auto lowered = to.lower(*values, skip, elements);
                             if (!lowered)
                                 undeliverUnwritten(&from, &to, *values);
                             return lowered;
                         });
        if (!copied)
            return copied;
        from.advance(count);
        to.advance(count);
        return {};
    }

    /// copyElements()' generic path with a host buffer on either side: CopyChunkElements at a time, each
    /// read before it is written, front to back (a host buffer lies in no guest memory).
    [[nodiscard]] std::expected<void, canonical::Trap> copyThroughHost(IReadableBuffer& from,
                                                                       IWritableBuffer& to,
                                                                       uint32_t count)
    {
        auto const* const guestFrom = dynamic_cast<GuestBuffer const*>(&from);
        auto const* const guestTo = dynamic_cast<GuestBuffer const*>(&to);
        return forEachChunk(
            count,
            CopyChunkElements,
            ChunkOrder::FrontToBack,
            [&](uint64_t /*offset*/, uint64_t length) -> std::expected<void, canonical::Trap> {
                auto const elements = static_cast<uint32_t>(length);
                auto values = from.read(elements);
                if (!values)
                    return std::unexpected { std::move(values.error()) };
                auto written = to.write(*values, elements);
                if (!written)
                    undeliverUnwritten(guestFrom, guestTo, *values);
                return written;
            });
    }
} // namespace

ElementType elementsOf(types::TypeArena const& arena,
                       types::TypeId type,
                       ResourceBindings const& bindings) noexcept
{
    auto const element = types::payloadOf(arena[type]);
    return ElementType { .arena = &arena,
                         .element = element,
                         .identity = element ? bindings.elementTypeOf(*element) : NoElement };
}

bool isNoneOrNumber(ElementType const& type) noexcept
{
    auto const kind = elementKind(type);
    return !kind || (*kind >= types::ValueKind::S8 && *kind <= types::ValueKind::F64);
}

EndKindRow const& endKindRow(WaitableKind kind) noexcept
{
    ISOLINE_PRECONDITION(kind != WaitableKind::Subtask);
    return EndKindTable[static_cast<std::size_t>(kind) - 1];
}

// -------------------------------------------------------------------------------------------------
// GuestBuffer, copyElements

std::expected<canonical::Values, canonical::Trap> ReadableGuestBuffer::read(uint32_t count)
{
    auto values = lift(0, count);
    if (values)
        advance(count);
    return values;
}

std::span<std::byte> GuestBuffer::directBytes() const
{
    if (!_type.element || remain() == 0)
        return {};
    auto memory = memoryOf(*this);
    return memory.range(_pointer, std::size_t { remain() } * _elementBytes);
}

std::expected<canonical::Values, canonical::Trap> ReadableGuestBuffer::lift(uint32_t skip, uint32_t count)
{
    Require(uint64_t { skip } + count <= remain());
    if (!elementType().element)
        return noValues(*this);
    auto memory = memoryOf(*this);
    auto handles = ResourceOperations {
        store().resources(), store().ends(), site().instance, *site().side.bindings, {}
    };
    auto context = contextOf(*this, memory, handles);
    auto values = canonical::loadElements(
        context, *elementType().element, pointer() + (uint64_t { skip } * elementBytes()), count);
    keepPolls(context.polls);
    // The owns lifted so far are in no table: they go back as a failed call's do.
    if (!values)
        store().undeliver(handles.takeLiftedOwns(), OwnHolder::Guest);
    return values;
}

std::expected<void, canonical::Trap> WritableGuestBuffer::write(canonical::Values const& elements,
                                                                uint32_t count)
{
    auto lowered = lower(elements, 0, count);
    if (lowered)
        advance(count);
    return lowered;
}

std::expected<void, canonical::Trap> WritableGuestBuffer::lower(canonical::Values const& elements,
                                                                uint32_t skip,
                                                                uint32_t count)
{
    Require(uint64_t { skip } + count <= remain());
    if (!elementType().element)
        return {};
    Require(elements.rootCount() == count);
    auto memory = memoryOf(*this);
    auto handles = ResourceOperations {
        store().resources(), store().ends(), site().instance, *site().side.bindings, {}
    };
    auto context = contextOf(*this, memory, handles);
    auto stored = canonical::storeElements(
        context, *elementType().element, elements, pointer() + (uint64_t { skip } * elementBytes()));
    keepPolls(context.polls);
    if (!stored)
        handles.rollBackLoweredOwns();
    return stored;
}

GuestBuffer::GuestBuffer(ComponentStore& store,
                         GuestBufferSite const& site,
                         ElementType const& type,
                         uint64_t pointer,
                         uint32_t length,
                         uint32_t elementBytes) noexcept:
    _store { &store },
    _site { site },
    _type { type },
    _pointer { pointer },
    _length { length },
    _elementBytes { elementBytes }
{
}

void GuestBuffer::advance(uint32_t count) noexcept
{
    ISOLINE_PRECONDITION(count <= remain());
    _pointer += uint64_t { count } * _elementBytes;
    _progress += count;
}

std::expected<std::unique_ptr<GuestBuffer>, canonical::Trap> makeGuestBuffer(ComponentStore& store,
                                                                             GuestBufferSite const& site,
                                                                             ElementType const& type,
                                                                             CopyDirection direction,
                                                                             uint64_t pointer,
                                                                             uint64_t length)
{
    Require(site.options != nullptr);
    if (length > BufferMaxLength)
        return std::unexpected { trapOf(TrapCode::StreamOpTooBig) };
    auto elementBytes = uint32_t { 0 };
    if (type.element)
    {
        auto const& layout = (*site.side.layouts)[*type.element];
        auto const pointerType = site.options->pointer;
        elementBytes = canonical::elementSize(layout, pointerType);
        // definitions.py's GuestBuffer: a typed buffer's pointer is aligned and in bounds, a zero-length
        // one's too (component-model 36b9b95).
        auto memory = memoryAt(store, site);
        if (auto inRange = canonical::checkRange(pointer,
                                                 length * elementBytes,
                                                 canonical::elementAlignment(layout, pointerType),
                                                 memory.size());
            !inRange)
            return std::unexpected { std::move(inRange.error()) };
    }
    auto const count = static_cast<uint32_t>(length);
    if (direction == CopyDirection::Write)
        return std::make_unique<ReadableGuestBuffer>(store, site, type, pointer, count, elementBytes);
    return std::make_unique<WritableGuestBuffer>(store, site, type, pointer, count, elementBytes);
}

std::expected<void, canonical::Trap> copyElements(IReadableBuffer& from, IWritableBuffer& to, uint32_t count)
{
    Require(count <= from.remain() && count <= to.remain());
    auto* const readable = dynamic_cast<ReadableGuestBuffer*>(&from);
    auto* const writable = dynamic_cast<WritableGuestBuffer*>(&to);
    if (readable == nullptr || writable == nullptr)
        return copyThroughHost(from, to, count);
    if (bytesAdmitted(*readable, *writable))
        return copyBytes(*readable, *writable, count);
    return copyGuestElements(*readable, *writable, count);
}

// -------------------------------------------------------------------------------------------------
// End

End::End(
    EndTable& table, EndRef ref, WaitableKind kind, ElementType type, std::optional<uint32_t> owner) noexcept:
    _table { &table }, _ref { ref }, _kind { kind }, _type { type }, _owner { owner }
{
    ISOLINE_PRECONDITION(kind != WaitableKind::Subtask);
}

std::expected<void, canonical::Trap> End::admitCopy(binary::Asyncness asyncness,
                                                    CopyDirection direction) const
{
    auto const& row = endKindRow(_kind);
    Require(direction == row.direction);
    // definitions.py's copy: the end's state, as Wasmtime 51 words its traps, then its set.
    if (copyingOrCancelling())
        return std::unexpected { trapOf(TrapCode::ConcurrentFutureStreamOp) };
    if (_state == EndState::Done)
        return std::unexpected { trapOf(row.done) };
    if (waitableSet() != nullptr && asyncness == binary::Asyncness::Sync)
        return std::unexpected { trapOf(TrapCode::WaitableSyncAndAsync) };
    return {};
}

std::expected<void, canonical::Trap> End::copyAdmitted(std::unique_ptr<IElementBuffer> buffer,
                                                       CopyDirection direction)
{
    Require(buffer != nullptr && direction == endKindRow(_kind).direction && _state == EndState::Idle);
    setAge(WaitableAge::New);
    return copyLinked(std::move(buffer));
}

std::expected<void, canonical::Trap> End::copyLinked(std::unique_ptr<IElementBuffer> buffer)
{
    Require(_buffer == nullptr);
    auto const reading = endKindRow(_kind).direction == CopyDirection::Read;
    _state = EndState::Copying;
    if (_other == nullptr)
    {
        // The other end dropped, and told this one so: the copy reports that at once.
        Require(hasPendingEvent());
        return {};
    }
    if (_other->_host != nullptr)
    {
        // The host's end: the guest's buffer stays here (definitions.py's self.buffer = buffer), and the host
        // serves it now, or once it wakes the end.
        _buffer = std::move(buffer);
        return serveHost();
    }
    if (_other->_buffer == nullptr)
    {
        _buffer = std::move(buffer);
        return {};
    }
    auto& theirs = *_other->_buffer;
    // definitions.py's End.copy: a copy within one instance moves numbers only, a zero-length one too
    // (component-model 36b9b95).
    if (_owner && _owner == _other->_owner && !isNoneOrNumber(_type))
        return std::unexpected { trapOf(TrapCode::IntraComponentNonNumeric) };
    if (buffer->remain() > 0 && theirs.remain() > 0)
    {
        auto const count = std::min(buffer->remain(), theirs.remain());
        auto* const from = dynamic_cast<IReadableBuffer*>(reading ? &theirs : buffer.get());
        auto* const to = dynamic_cast<IWritableBuffer*>(reading ? buffer.get() : &theirs);
        Require(from != nullptr && to != nullptr);
        if (auto moved = copyElements(*from, *to, count); !moved)
            return moved;
        notify(buffer->progress());
        _other->notify(theirs.progress());
        if (theirs.remain() == 0)
            _other->_buffer.reset();
        return {};
    }
    if (buffer->remain() > 0 || (reading && theirs.remain() == 0))
    {
        // A zero-length copy pending on the other side is a readiness probe: it completes now, and this
        // copy waits in its place.
        _other->notify(0);
        _other->_buffer.reset();
        _buffer = std::move(buffer);
        return {};
    }
    notify(0);
    return {};
}

std::expected<void, canonical::Trap> End::cancel(binary::Asyncness asyncness)
{
    // definitions.py's cancel_copy: the end's state, then its sync waiter, then its set.
    if (_state != EndState::Copying)
    {
        auto const operation = endKindRow(_kind).operation;
        return std::unexpected { trapOf(TrapCode::CancelWithoutCopy, operation, operation) };
    }
    if (syncWaiter() == SyncWaiter::Waiting)
        return std::unexpected { trapOf(TrapCode::ConcurrentFutureStreamOp) };
    if (waitableSet() != nullptr && asyncness == binary::Asyncness::Sync)
        return std::unexpected { trapOf(TrapCode::WaitableSyncAndAsync) };
    // A copy the host serves now (its producer called into the store): the serve asks it to finish once it
    // answered, as Wasmtime 51 sets a host copy's cancel flag and blocks. A synchronous cancel then waits for
    // the event that answer brings, as definitions.py's cancel_copy waits for the copy: from a thread the
    // host's call resumed, it comes. No canceller runs on the serve's own thread or stack, which holds the
    // host's frame: a guest runs inside a serve only through a call the host makes, whose thread and fiber
    // are its own (a sync cancel may block, so its call has a fiber). Should the serve's answer need this
    // very wait (that call's own thread cancels), nothing can make progress, and the loop it waits in traps
    // (D10).
    auto const served =
        _other != nullptr && _other->_host != nullptr && _other->_host->serve() != HostServe::Idle;
    _state = EndState::CancellingCopy;
    if (hasPendingEvent() || served)
        return {};
    // D11: the host is asked to finish first; D9: whatever it answers, the end is notified now.
    if (_other != nullptr && _other->_host != nullptr && _buffer != nullptr)
        return serveHost();
    notify(0);
    return {};
}

void End::abandonCopy() noexcept
{
    if (!copyingOrCancelling())
        return;
    // The buffer goes, so no host may be reading or writing it: a serve is a frame of the call that began the
    // copy, or of a thread it made, and both are gone.
    ISOLINE_INVARIANT(_other == nullptr || _other->_host == nullptr
                      || _other->_host->serve() == HostServe::Idle);
    if (_state == EndState::Copying)
        // A host that fails to finish is not heard: the call that asked is gone.
        std::ignore = cancel(binary::Asyncness::Async);
    if (!hasPendingEvent())
    {
        resetBuffer();
        notify(0);
    }
    std::ignore = takePendingEvent();
}

std::expected<void, canonical::Trap> End::admitDrop() const
{
    // The drop built-ins' checks of the end's state.
    auto const& row = endKindRow(_kind);
    if (copyingOrCancelling())
        return std::unexpected { trapOf(row.dropBusy) };
    if (row.dropBeforeDone && _state != EndState::Done)
        return std::unexpected { trapOf(*row.dropBeforeDone) };
    return {};
}

std::expected<void, canonical::Trap> End::dropEnd()
{
    if (auto admitted = admitDrop(); !admitted)
        return admitted;
    dropUnchecked();
    return {};
}

void End::dropUnchecked() noexcept
{
    ISOLINE_PRECONDITION(!copyingOrCancelling());
    if (_other != nullptr)
    {
        auto* const other = std::exchange(_other, nullptr);
        ISOLINE_PRECONDITION(other->_other == this);
        other->_other = nullptr;
        if (other->_host != nullptr && _host == nullptr)
            // The host holds no handle on the end in its place: it goes with the guest's, which releases the
            // host's side.
            other->destroy();
        else if (other->_state != EndState::Done && !other->hasPendingEvent())
            other->notify(0);
    }
    destroy();
}

void End::destroy() noexcept
{
    Waitable::drop();
    _table->free(_ref);
}

std::expected<void, canonical::Trap> End::forward(End& source, End& destination)
{
    auto const& row = endKindRow(source._kind);
    Require(row.direction == CopyDirection::Read && destination._kind == row.peer);
    Require(source._state == EndState::Idle && destination._state == EndState::Idle);
    if (source._other == &destination || source._other == nullptr || destination._other == nullptr)
    {
        source.dropUnchecked();
        destination.dropUnchecked();
        return {};
    }
    if (auto admitted = admitForwardPair(source, destination); !admitted)
        return admitted;
    auto* const writable = source._other;
    auto* const readable = destination._other;
    writable->_other = readable;
    readable->_other = writable;
    // The forwarded ends leave their tables: nothing refers to them any more.
    source._other = nullptr;
    destination._other = nullptr;
    source.destroy();
    destination.destroy();
    // A host's end on either side serves the other's pending copy now.
    for (auto* const guest: { writable, readable })
        if (guest->_buffer != nullptr && guest->_other->_host != nullptr && !guest->hasPendingEvent())
            return guest->serveHost();
    if (writable->_buffer == nullptr || readable->_buffer == nullptr)
        return {};
    auto* const smaller = readable->_buffer->remain() > writable->_buffer->remain() ? writable : readable;
    auto buffer = std::move(smaller->_buffer);
    return smaller->copyLinked(std::move(buffer));
}

std::expected<void, canonical::Trap> End::admitForwardPair(End const& source, End const& destination)
{
    // A host on both sides would have to serve the other host, which no serve does (D11): refused, not left
    // to wait for the store's end. Wasmtime 51 pipes a host's producer into a host's consumer itself. Two
    // ends of one pair, or one whose other end dropped, drop instead (forward()).
    if (source._other == &destination || source._other == nullptr || destination._other == nullptr)
        return {};
    if (source._other->_host != nullptr && destination._other->_host != nullptr)
        return std::unexpected { trapOf(TrapCode::ForwardHostToHost, endKindRow(source._kind).familyWord) };
    return {};
}

std::expected<void, canonical::Trap> End::admitLift() const
{
    auto const& row = endKindRow(_kind);
    Require(row.liftBusy && row.liftDone); // a readable end
    if (copyingOrCancelling())
        return std::unexpected { trapOf(*row.liftBusy) };
    if (_state == EndState::Done)
        return std::unexpected { trapOf(*row.liftDone) };
    if (waitableSet() != nullptr)
        return std::unexpected { trapOf(TrapCode::LiftInWaitableSet, row.familyWord) };
    return {};
}

std::expected<void, canonical::Trap> End::admitForward() const
{
    // definitions.py's forward: trap_if(state != IDLE), in the suite's words, then
    // trap_if(in_waitable_set()).
    auto const& row = endKindRow(_kind);
    if (copyingOrCancelling())
        return std::unexpected { trapOf(TrapCode::ForwardBusy, row.familyWord) };
    if (_state == EndState::Done)
        return std::unexpected { trapOf(row.forwardDone) };
    if (waitableSet() != nullptr)
        return std::unexpected { trapOf(TrapCode::ForwardInWaitableSet, row.familyWord) };
    return {};
}

std::expected<void, canonical::Trap> End::serveHost()
{
    Require(_other != nullptr && _other->_host != nullptr && _buffer != nullptr);
    // Never re-entered for the same end (HostServe): a wake or a cancel that comes while the host serves is
    // left to this frame, which nothing frees under it.
    Require(_other->_host->serve() == HostServe::Idle);
    auto* const table = _table;
    auto const self = _ref;
    auto* const host = _other;
    auto const hostRef = host->_ref;
    auto* const buffer = _buffer.get();
    // Held across the serve, as the frames of the host's adapters are.
    auto const endpoint = host->_host->sharedEndpoint();
    // Asked again, no wake awaited, the peer is not outstanding while it serves: a loop the host runs
    // meanwhile does not wait for it.
    table->setAwait(*host->_host, HostAwait::Idle);
    auto finish = HostFinish::No;
    auto answer = std::expected<HostProgress, isoline::api::HostFailure> { HostProgress::Pending };
    while (true)
    {
        // D11: a cancelled copy asks the host to finish, here or once a serve it came in answered.
        finish = _state == EndState::CancellingCopy ? HostFinish::Yes : HostFinish::No;
        host->_host->setServe(HostServe::Serving);
        answer = endpoint->serve(*buffer, finish, host->_host->record());
        // The host may have called into the store, which neither frees nor rebinds a served end; but a
        // lockdown's release may have run once its entries ended: what it changed is checked here.
        if (table->find(self) != this || _other != host || table->find(hostRef) != host
            || _buffer.get() != buffer)
        {
            if (table->find(hostRef) == host)
                host->_host->setServe(HostServe::Idle); // uncovered(defence)
            return {};
        }
        auto const woken = host->_host->serve() == HostServe::Woken;
        host->_host->setServe(HostServe::Idle);
        if (!answer || *answer != HostProgress::Pending || finish == HostFinish::Yes)
            break;
        // Pending: a cancel or a wake that came while it served asks again, as Wasmtime 51 polls a producer
        // again whose waker was woken during its poll.
        if (_state != EndState::CancellingCopy && !woken)
            break;
    }
    if (!answer)
        return std::unexpected { trapOf(TrapCode::HostEndFailed) };
    if (*answer == HostProgress::Pending && finish == HostFinish::No)
    {
        table->setAwait(*host->_host, HostAwait::Awaiting);
        return {};
    }
    if (*answer == HostProgress::Cancelled && finish == HostFinish::No)
        // Wasmtime 51 likewise refuses a cancellation nobody asked for.
        return std::unexpected { trapOf(TrapCode::HostEndFailed) };
    if (*answer == HostProgress::Completed && _buffer->progress() == 0 && _buffer->remain() > 0)
        // Completed with nothing moved by the whole copy, over all its asks, asked for something: the guest
        // would ask again and spin. Wasmtime 51 fails the poll alike, counting the copy, not the poll
        // (futures_and_streams.rs:2779-2792 producers, :2926-2939 consumers).
        return std::unexpected { trapOf(TrapCode::HostEndFailed) };
    // A final answer, or Pending to HostFinish::Yes, which D9 cancels at once: the buffer goes now, so no
    // later wake writes through it.
    auto const progress = _buffer->progress();
    _buffer.reset();
    if (*answer == HostProgress::Dropped)
    {
        _other = nullptr;
        host->_other = nullptr;
        host->destroy();
    }
    notify(progress);
    return {};
}

std::expected<void, canonical::Trap> End::wakeHost()
{
    if (_host == nullptr || _other == nullptr)
        return {};
    if (_host->serve() != HostServe::Idle)
    {
        // A wake while it serves, from its own produce() or a loop that runs inside it: the serve on the
        // stack asks again once it answered Pending.
        _host->setServe(HostServe::Woken);
        return {};
    }
    auto& guest = *_other;
    if (guest._state != EndState::Copying || guest._buffer == nullptr || guest.hasPendingEvent())
        return {};
    return guest.serveHost();
}

void End::rekey(uint32_t owner, uint32_t index, ElementType type) noexcept
{
    // A guest takes the end: the host's hold is suspended, not ended, as the lowering may yet roll back.
    if (!_owner.has_value() && _hostHold.has_value())
        --_table->_hostHeld;
    _owner = owner;
    _index = index;
    _type = type;
}

void End::release() noexcept
{
    if (_owner.has_value() && _hostHold.has_value())
        ++_table->_hostHeld;
    _owner = std::nullopt;
    _index = 0;
}

void End::holdForHost(uint64_t hold) noexcept
{
    ISOLINE_PRECONDITION(!_owner.has_value());
    if (!_hostHold.has_value())
        ++_table->_hostHeld;
    _hostHold = hold;
}

void End::endHostHold() noexcept
{
    if (!_owner.has_value() && _hostHold.has_value())
        --_table->_hostHeld;
    _hostHold.reset();
}

void StreamEnd::notify(uint32_t progress)
{
    Require(progress <= BufferMaxLength);
    setPendingEvent([this, progress] {
        resetBuffer();
        auto result = CopyResult::Completed;
        if (other() == nullptr)
        {
            Require(state() != EndState::Done);
            result = CopyResult::Dropped;
            setState(EndState::Done);
        }
        else if (state() == EndState::CancellingCopy)
        {
            result = CopyResult::Cancelled;
            setState(EndState::Idle);
        }
        else
        {
            Require(state() == EndState::Copying);
            setState(EndState::Idle);
        }
        return Event { .code = endKindRow(kind()).code,
                       .p1 = index(),
                       .p2 = static_cast<uint32_t>(result) | (progress << 4U) };
    });
}

void FutureEnd::notify(uint32_t progress)
{
    Require(progress <= 1);
    setPendingEvent([this, progress] {
        auto result = CopyResult::Completed;
        if (progress == 1)
        {
            Require(copyingOrCancelling() && !hasBuffer());
            setState(EndState::Done);
        }
        else if (other() == nullptr)
        {
            Require(state() != EndState::Done);
            resetBuffer();
            setState(EndState::Done);
            result = CopyResult::Dropped;
        }
        else
        {
            Require(state() == EndState::CancellingCopy);
            resetBuffer();
            setState(EndState::Idle);
            result = CopyResult::Cancelled;
        }
        return Event { .code = endKindRow(kind()).code, .p1 = index(), .p2 = static_cast<uint32_t>(result) };
    });
}

// -------------------------------------------------------------------------------------------------
// EndTable

namespace
{
    /// The end of @p kind at @p ref of @p table.
    /// @throws std::bad_alloc When it cannot be allocated.
    [[nodiscard]] std::unique_ptr<End> makeEnd(EndTable& table,
                                               EndRef ref,
                                               WaitableKind kind,
                                               ElementType const& type,
                                               std::optional<uint32_t> owner)
    {
        switch (kind)
        {
            case WaitableKind::ReadableStream:
                return std::make_unique<ReadableStreamEnd>(table, ref, type, owner);
            case WaitableKind::WritableStream:
                return std::make_unique<WritableStreamEnd>(table, ref, type, owner);
            case WaitableKind::ReadableFuture:
                return std::make_unique<ReadableFutureEnd>(table, ref, type, owner);
            case WaitableKind::WritableFuture:
                return std::make_unique<WritableFutureEnd>(table, ref, type, owner);
            case WaitableKind::Subtask: break; // uncovered(not-an-end)
        }
        Require(false); // an end kind (checked by endKindRow())
        return nullptr; // uncovered(not-an-end)
    }
} // namespace

EndTable::~EndTable()
{
    destroyAll();
}

void EndTable::endCopies() noexcept
{
    for (auto& slot: _slots)
        if (slot.end != nullptr)
            slot.end->resetBuffer();
}

void EndTable::keepCopies() noexcept
{
    for (auto const& slot: _slots)
        if (slot.end != nullptr)
            slot.end->setAge(WaitableAge::Kept);
}

void EndTable::abandonNewCopies() noexcept
{
    // By place: the host, asked to finish, may drop its end, which leaves the table.
    for (auto const slot: std::views::iota(std::size_t { 0 }, _slots.size()))
        if (auto* const end = _slots[slot].end.get(); end != nullptr && end->age() == WaitableAge::New)
            end->abandonCopy();
}

void EndTable::destroyAll() noexcept
{
    for (auto const& slot: _slots)
        if (slot.end != nullptr)
            free(slot.end->ref());
    // Their storage goes too, as what the ends were charged paid for it: every slot made later is of a later
    // generation than the ones gone, so a stale reference still finds nothing.
    for (auto const& slot: _slots)
        _firstGeneration = std::max(_firstGeneration, slot.generation);
    std::exchange(_slots, {}).clear();
    std::exchange(_free, {}).clear();
}

std::expected<std::pair<EndRef, EndRef>, canonical::Trap> EndTable::newPair(WaitableKind readable,
                                                                            ElementType type,
                                                                            std::optional<uint32_t> owner)
{
    auto const& row = endKindRow(readable);
    Require(row.direction == CopyDirection::Read);
    if (auto charged = _budget->charge(2 * EndBytes); !charged)
        return std::unexpected { trapOf(TrapCode::LiveValueBytes, _budget->limit()) };
    auto taken = std::vector<uint32_t> {};
    try
    {
        taken.reserve(2);
        taken.push_back(takeSlot());
        taken.push_back(takeSlot());
        auto const readerRef = EndRef { .slot = taken[0], .generation = _slots[taken[0]].generation };
        auto const writerRef = EndRef { .slot = taken[1], .generation = _slots[taken[1]].generation };
        auto reader = makeEnd(*this, readerRef, row.kind, type, owner);
        auto writer = makeEnd(*this, writerRef, row.peer, type, owner);
        reader->_other = writer.get();
        writer->_other = reader.get();
        _slots[taken[0]].end = std::move(reader);
        _slots[taken[1]].end = std::move(writer);
        _live += 2;
        return std::pair { readerRef, writerRef };
    }
    catch (...)
    {
        // The slots taken go back unused; _free has room for every slot.
        for (auto const slot: taken)
            _free.push_back(slot);
        _budget->release(2 * EndBytes);
        throw;
    }
}

End* EndTable::find(EndRef ref) noexcept
{
    if (ref.slot >= _slots.size())
        return nullptr;
    auto& slot = _slots[ref.slot];
    if (slot.generation != ref.generation)
        return nullptr;
    return slot.end.get();
}

uint32_t EndTable::takeSlot()
{
    if (!_free.empty())
    {
        auto const slot = _free.back();
        _free.pop_back();
        return slot;
    }
    reserveOneMore(_slots);
    _free.reserve(_slots.capacity());
    _slots.push_back(Slot { .end = nullptr, .generation = _firstGeneration });
    return static_cast<uint32_t>(_slots.size() - 1);
}

void EndTable::free(EndRef ref) noexcept
{
    auto const* const held = find(ref);
    ISOLINE_PRECONDITION(held != nullptr);
    auto& slot = _slots[ref.slot];
    // The generation moves on first: the end's destructor runs with its reference already stale.
    if (++slot.generation == 0)
        slot.generation = 1; // uncovered(generation-wrap): 0 is no end's

    auto end = std::move(slot.end);
    if (end->_host != nullptr)
    {
        setAwait(*end->_host, HostAwait::Idle);
        --_hostPeers;
    }
    if (end->_hostHold.has_value() && !end->_owner.has_value())
        --_hostHeld;
    _free.push_back(ref.slot);
    --_live;
    _budget->release(EndBytes);
    end.reset();
}

std::expected<void, canonical::Trap> EndTable::attachHost(EndRef ref,
                                                          std::shared_ptr<IHostEndpoint> endpoint,
                                                          CompletionQueue& completions)
{
    auto* const end = find(ref);
    Require(end != nullptr && !end->_owner.has_value() && end->_host == nullptr && endpoint != nullptr);
    auto record = completions.open(makeHostWake(ref));
    if (!record)
        return std::unexpected { std::move(record.error()) };
    try
    {
        end->_host = std::make_unique<HostPeer>(std::move(endpoint), *record);
    }
    catch (...)
    {
        record->release();
        throw;
    }
    ++_hostPeers;
    if (end->_other != nullptr && end->_other->_buffer != nullptr && !end->_other->hasPendingEvent())
        record->post();
    return {};
}

uint32_t EndTable::awaitedHostPeersOf(uint32_t instance) const noexcept
{
    // Asked on each idle turn of a loop: most turns find no host peer awaited, and scan nothing.
    if (_awaitedHostPeers == 0)
        return 0;
    return static_cast<uint32_t>(std::ranges::count_if(_slots, [instance](Slot const& slot) {
        auto const* const end = slot.end.get();
        return end != nullptr && end->_host != nullptr && end->_host->await() == HostAwait::Awaiting
               && end->_other != nullptr && end->_other->_owner == instance;
    }));
}

void EndTable::setAwait(HostPeer& peer, HostAwait await) noexcept
{
    if (peer.await() == await)
        return;
    if (await == HostAwait::Awaiting)
        ++_awaitedHostPeers;
    else
        --_awaitedHostPeers;
    peer.setAwait(await);
}

} // namespace isoline::component::runtime
