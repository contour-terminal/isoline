// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/Streams.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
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
                                        .pointer = site.options->pointer };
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

    /// copyElements()' byte path: @p count elements' bytes, in chunks of a ScratchPool buffer, each read
    /// wholly before it is written; back to front when the reader's run starts past the writer's, so that an
    /// overlapping run of one memory is copied as the reference's read-then-write copies it.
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
            auto const backwards = to.pointer() > from.pointer();
            auto done = uint64_t { 0 };
            while (done < total)
            {
                auto const length = std::min<uint64_t>(chunk.size(), total - done);
                auto const offset = backwards ? total - done - length : done;
                auto const bytes = chunk.first(static_cast<std::size_t>(length));
                if (auto read = source.read(from.pointer() + offset, bytes); !read)
                    return read;
                if (auto written = destination.write(to.pointer() + offset, bytes); !written)
                    return written;
                if (auto polled = polls.copied(source, length); !polled)
                    return polled;
                done += length;
            }
        }
        from.advance(count);
        to.advance(count);
        return {};
    }
} // namespace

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
    Require(count <= remain());
    if (!elementType().element)
    {
        advance(count);
        return noValues(*this);
    }
    auto memory = memoryOf(*this);
    auto handles = ResourceOperations { store().resources(), site().instance, *site().side.bindings, {} };
    auto context = contextOf(*this, memory, handles);
    auto values = canonical::loadElements(context, *elementType().element, pointer(), count);
    if (!values)
    {
        // The owns lifted so far are in no table: they go back as a failed call's do.
        store().undeliver(handles.takeLiftedOwns(), OwnHolder::Guest);
        return values;
    }
    advance(count);
    return values;
}

std::expected<void, canonical::Trap> WritableGuestBuffer::write(canonical::Values const& elements,
                                                                uint32_t count)
{
    Require(count <= remain());
    if (!elementType().element)
    {
        advance(count);
        return {};
    }
    Require(elements.rootCount() == count);
    auto memory = memoryOf(*this);
    auto handles = ResourceOperations { store().resources(), site().instance, *site().side.bindings, {} };
    auto context = contextOf(*this, memory, handles);
    if (auto stored = canonical::storeElements(context, *elementType().element, elements, pointer()); !stored)
    {
        handles.rollBackLoweredOwns();
        return stored;
    }
    advance(count);
    return {};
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
        if (length > 0)
        {
            auto memory = memoryAt(store, site);
            if (auto inRange = canonical::checkRange(pointer,
                                                     length * elementBytes,
                                                     canonical::elementAlignment(layout, pointerType),
                                                     memory.size());
                !inRange)
                return std::unexpected { std::move(inRange.error()) };
        }
    }
    auto const count = static_cast<uint32_t>(length);
    if (direction == CopyDirection::Write)
        return std::make_unique<ReadableGuestBuffer>(store, site, type, pointer, count, elementBytes);
    return std::make_unique<WritableGuestBuffer>(store, site, type, pointer, count, elementBytes);
}

std::expected<void, canonical::Trap> copyElements(IReadableBuffer& from, IWritableBuffer& to, uint32_t count)
{
    Require(count <= from.remain() && count <= to.remain());
    auto* const guestFrom = dynamic_cast<GuestBuffer*>(&from);
    auto* const guestTo = dynamic_cast<GuestBuffer*>(&to);
    if (guestFrom != nullptr && guestTo != nullptr && bytesAdmitted(*guestFrom, *guestTo))
        return copyBytes(*guestFrom, *guestTo, count);
    auto values = from.read(count);
    if (!values)
        return std::unexpected { std::move(values.error()) };
    auto written = to.write(*values, count);
    // As Calls.cpp's deliver(): the owns the read lifted are in no table once the write failed (a failed
    // lowering rolls back what it added), so they go back to their holder.
    auto* const guest = guestFrom != nullptr ? guestFrom : guestTo;
    if (!written && guest != nullptr && holdsOwns(guest->elementType()))
        guest->store().undeliver(ownsOf(*values), guestFrom != nullptr ? OwnHolder::Guest : OwnHolder::Host);
    return written;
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
    if (_other->_buffer == nullptr)
    {
        _buffer = std::move(buffer);
        return {};
    }
    auto& theirs = *_other->_buffer;
    if (buffer->remain() > 0 && theirs.remain() > 0)
    {
        // definitions.py:966: a copy within one instance moves numbers only.
        if (_owner && _owner == _other->_owner && !isNoneOrNumber(_type))
            return std::unexpected { trapOf(TrapCode::IntraComponentNonNumeric) };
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
    _state = EndState::CancellingCopy;
    // D9: DETERMINISTIC_PROFILE notifies at once whatever the other end's owner.
    if (!hasPendingEvent())
        notify(0);
    return {};
}

std::expected<void, canonical::Trap> End::dropEnd()
{
    // The drop built-ins' checks of the end's state.
    auto const& row = endKindRow(_kind);
    if (copyingOrCancelling())
        return std::unexpected { trapOf(row.dropBusy) };
    if (row.dropBeforeDone && _state != EndState::Done)
        return std::unexpected { trapOf(*row.dropBeforeDone) };
    dropUnchecked();
    return {};
}

void End::dropUnchecked() noexcept
{
    ISOLINE_PRECONDITION(!copyingOrCancelling());
    if (_other != nullptr)
    {
        ISOLINE_PRECONDITION(_other->_other == this);
        _other->_other = nullptr;
        if (_other->_state != EndState::Done && !_other->hasPendingEvent())
            _other->notify(0);
        _other = nullptr;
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
    auto* const writable = source._other;
    auto* const readable = destination._other;
    writable->_other = readable;
    readable->_other = writable;
    // The forwarded ends leave their tables: nothing refers to them any more.
    source._other = nullptr;
    destination._other = nullptr;
    source.destroy();
    destination.destroy();
    if (writable->_buffer == nullptr || readable->_buffer == nullptr)
        return {};
    auto* const smaller = readable->_buffer->remain() > writable->_buffer->remain() ? writable : readable;
    auto buffer = std::move(smaller->_buffer);
    return smaller->copyLinked(std::move(buffer));
}

void End::rekey(uint32_t owner, uint32_t index, ElementType type) noexcept
{
    _owner = owner;
    _index = index;
    _type = type;
}

void End::release() noexcept
{
    _owner = std::nullopt;
    _index = 0;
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
            case WaitableKind::Subtask: break;
        }
        Require(false); // an end kind (checked by endKindRow())
        return nullptr;
    }
} // namespace

EndTable::~EndTable()
{
    for (auto& slot: _slots)
        slot.end.reset();
    _budget->release(EndBytes * _live);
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
    _slots.push_back(Slot { .end = nullptr, .generation = 1 });
    return static_cast<uint32_t>(_slots.size() - 1);
}

void EndTable::free(EndRef ref) noexcept
{
    auto const* const held = find(ref);
    ISOLINE_PRECONDITION(held != nullptr);
    auto& slot = _slots[ref.slot];
    // The generation moves on first: the end's destructor runs with its reference already stale.
    if (++slot.generation == 0)
        slot.generation = 1; // 0 is no end's

    auto end = std::move(slot.end);
    _free.push_back(ref.slot);
    --_live;
    _budget->release(EndBytes);
    end.reset();
}

} // namespace isoline::component::runtime
