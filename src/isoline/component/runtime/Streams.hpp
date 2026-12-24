// SPDX-License-Identifier: Apache-2.0
#pragma once
// Streams and futures between guests (P12 Task 6, D8): their ends, the buffers a copy moves elements
// between, and the table that owns the ends. A transcription of definitions.py's Buffer, GuestBuffer, End,
// StreamEnd and FutureEnd (lines 878-1112 at the pin), with the traps the built-ins raise on an end's own
// state checked where the end is.

#include <algorithm>
#include <array>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/component/binary/Component.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/component/runtime/ElementTypes.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/HostEnds.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace isoline::component::runtime
{

class ComponentStore;
class EndTable;

/// The most elements one copy moves (definitions.py's Buffer.MAX_LENGTH): a count fits 28 bits, beside a
/// copy's 4-bit result.
inline constexpr auto BufferMaxLength = (uint32_t { 1 } << 28U) - 1;

/// The most elements copyElements() lifts and lowers at once on its generic path: what one copy holds lifted
/// is bounded by it, not by the copy's count, as the byte path's is by a 4 KiB scratch buffer.
inline constexpr auto CopyChunkElements = uint32_t { 4096 };

/// What an asynchronous copy or cancel returns while its event is still to come (definitions.py's BLOCKED).
inline constexpr auto CopyBlocked = uint32_t { 0xffff'ffff };

/// How a copy ended, the low four bits of its event's payload (definitions.py's CopyResult).
enum class CopyResult : uint8_t
{
    Completed = 0, ///< It moved what it could.
    Dropped = 1,   ///< The other end dropped.
    Cancelled = 2, ///< It was cancelled.
};

/// Where an end is (definitions.py's End.State).
enum class EndState : uint8_t
{
    Idle,           ///< No copy in progress.
    Copying,        ///< A copy in progress.
    CancellingCopy, ///< A copy being cancelled.
    Done,           ///< No copy will ever move an element again.
};

/// Which way an end's copies move elements (definitions.py's is_read).
enum class CopyDirection : uint8_t
{
    Write, ///< Out of the copy's buffer: a writable end's.
    Read,  ///< Into the copy's buffer: a readable end's.
};

/// Whether an end is a stream's or a future's.
enum class EndFamily : uint8_t
{
    Stream, ///< Any number of elements, in copies of any count.
    Future, ///< One element, once.
};

/// An end's place in its EndTable: a slot, and the generation of the end the slot held, so that a reference
/// to an end gone finds nothing once the slot holds another. It is what a stream's or a future's value holds
/// while the end passes between instances.
using EndRef = canonical::EndValue;

/// What a stream's or a future's elements are: a type of the arena of the instance that holds the end, or
/// none for a `stream` or `future` of no payload.
struct ElementType
{
    types::TypeArena const* arena = nullptr; ///< The holder's types; never null.
    std::optional<types::TypeId> element {}; ///< The elements' type of @ref arena, or none.
    /// What the elements are in the store, whoever holds the end: two ends carry one type exactly when
    /// their identities are equal (definitions.py's `end.t != t`). UnidentifiedElement until a stream's or a
    /// future's type gives it (elementsOf()), as which no end is lifted or lowered.
    ElementTypeId identity = UnidentifiedElement;
};

/// The elements of the stream or future type @p type.
/// @param arena The holder's types.
/// @param type A stream or a future type of @p arena (checked).
/// @param bindings The holder's, which identify the payload (ElementTypeTable::identify(), checked).
/// @return What its ends carry.
[[nodiscard]] ElementType elementsOf(types::TypeArena const& arena,
                                     types::TypeId type,
                                     ResourceBindings const& bindings) noexcept;

/// Whether @p type is none or a number (definitions.py's none_or_number_type): what a copy within one
/// instance may move.
/// @param type An element type.
/// @return true for no payload, an integer or a float; false for anything else, `bool` and `char` included.
[[nodiscard]] bool isNoneOrNumber(ElementType const& type) noexcept;

/// What sets one end kind apart: its family, the way it copies, the event it reports, its peer's kind, and
/// the traps the built-ins raise on its state.
struct EndKindRow
{
    WaitableKind kind;        ///< The kind; equal to the row's index past WaitableKind::Subtask.
    EndFamily family;         ///< A stream's or a future's.
    CopyDirection direction;  ///< Which way its copies move elements.
    EventCode code;           ///< The event its copies report.
    WaitableKind peer;        ///< The other end's kind.
    canonical::TrapCode done; ///< A copy on it once it is Done.
    /// A drop of it while it copies: Wasmtime 51's words (handle_table.rs), which remove a readable end's
    /// handle as a lift does, and drop a writable one's (drop-stream.wast:158-160).
    canonical::TrapCode dropBusy;
    std::string_view operation;  ///< Its copy as CancelWithoutCopy names it.
    std::string_view familyWord; ///< Its family as LiftInWaitableSet names it.
    /// A lift of it while it copies: a readable end's, as no writable end is lifted.
    std::optional<canonical::TrapCode> liftBusy;
    /// A lift of it once it is Done: a readable end's.
    std::optional<canonical::TrapCode> liftDone;
    /// A drop of it before it is Done, for the one kind that must finish its copy first.
    std::optional<canonical::TrapCode> dropBeforeDone;
    /// A forward of it once it is Done: the suite's words for a stream's (forward.wast), and for a future's,
    /// which no suite asserts, its EndKindRow::done trap, which says why it is.
    canonical::TrapCode forwardDone;
};

/// Every end kind, one row per WaitableKind past WaitableKind::Subtask, in enumerator order.
inline constexpr auto EndKindTable = std::to_array<EndKindRow>({
    { .kind = WaitableKind::ReadableStream,
      .family = EndFamily::Stream,
      .direction = CopyDirection::Read,
      .code = EventCode::StreamRead,
      .peer = WaitableKind::WritableStream,
      .done = canonical::TrapCode::ReadFromDroppedStream,
      .dropBusy = canonical::TrapCode::RemoveBusyStream,
      .operation = "read",
      .familyWord = "stream",
      .liftBusy = canonical::TrapCode::RemoveBusyStream,
      .liftDone = canonical::TrapCode::LiftDroppedStream,
      .dropBeforeDone = std::nullopt,
      .forwardDone = canonical::TrapCode::ForwardAfterWritableDropped },
    { .kind = WaitableKind::WritableStream,
      .family = EndFamily::Stream,
      .direction = CopyDirection::Write,
      .code = EventCode::StreamWrite,
      .peer = WaitableKind::ReadableStream,
      .done = canonical::TrapCode::WriteToDroppedStream,
      .dropBusy = canonical::TrapCode::DropBusyStream,
      .operation = "write",
      .familyWord = "stream",
      .liftBusy = std::nullopt,
      .liftDone = std::nullopt,
      .dropBeforeDone = std::nullopt,
      .forwardDone = canonical::TrapCode::ForwardAfterReadableDropped },
    { .kind = WaitableKind::ReadableFuture,
      .family = EndFamily::Future,
      .direction = CopyDirection::Read,
      .code = EventCode::FutureRead,
      .peer = WaitableKind::WritableFuture,
      .done = canonical::TrapCode::ReadFromDoneFuture,
      .dropBusy = canonical::TrapCode::RemoveBusyFuture,
      .operation = "read",
      .familyWord = "future",
      .liftBusy = canonical::TrapCode::RemoveBusyFuture,
      .liftDone = canonical::TrapCode::LiftDoneFuture,
      .dropBeforeDone = std::nullopt,
      .forwardDone = canonical::TrapCode::ReadFromDoneFuture },
    { .kind = WaitableKind::WritableFuture,
      .family = EndFamily::Future,
      .direction = CopyDirection::Write,
      .code = EventCode::FutureWrite,
      .peer = WaitableKind::ReadableFuture,
      .done = canonical::TrapCode::WriteToDroppedFuture,
      .dropBusy = canonical::TrapCode::DropBusyFuture,
      .operation = "write",
      .familyWord = "future",
      .liftBusy = std::nullopt,
      .liftDone = std::nullopt,
      .dropBeforeDone = canonical::TrapCode::DropUnwrittenFuture,
      .forwardDone = canonical::TrapCode::WriteToDroppedFuture },
});

static_assert(
    [] {
        auto index = std::size_t { 1 };
        for (auto const& row: EndKindTable)
        {
            if (static_cast<std::size_t>(row.kind) != index)
                return false;
            ++index;
        }
        return index == static_cast<std::size_t>(WaitableKind::WritableFuture) + 1;
    }(),
    "EndKindTable must hold one row per end kind, in WaitableKind order");

/// The row of @p kind.
/// @param kind An end kind (checked: not WaitableKind::Subtask).
/// @return Its EndKindTable row.
[[nodiscard]] EndKindRow const& endKindRow(WaitableKind kind) noexcept;

/// The elements one side of a copy offers or takes (definitions.py's Buffer): how many remain, and how many
/// it moved so far.
class IElementBuffer
{
  public:
    virtual ~IElementBuffer() = default;

    /// The elements it can still move (Buffer.remain).
    [[nodiscard]] virtual uint32_t remain() const noexcept = 0;

    /// The elements it moved so far (GuestBuffer.progress).
    [[nodiscard]] virtual uint32_t progress() const noexcept = 0;

  protected:
    IElementBuffer() = default;
    IElementBuffer(IElementBuffer const&) = default;
    IElementBuffer& operator=(IElementBuffer const&) = default;
    IElementBuffer(IElementBuffer&&) = default;
    IElementBuffer& operator=(IElementBuffer&&) = default;
};

/// A writer's buffer (definitions.py's ReadableBuffer): the elements a copy reads out of it.
class IReadableBuffer: public virtual IElementBuffer
{
  public:
    /// Reads @p count elements (ReadableBuffer.read).
    /// @param count At most remain() (checked).
    /// @return One root per element, none for a payload of none; or the trap their lift ended in.
    [[nodiscard]] virtual std::expected<canonical::Values, canonical::Trap> read(uint32_t count) = 0;
};

/// A reader's buffer (definitions.py's WritableBuffer): the elements a copy writes into it.
class IWritableBuffer: public virtual IElementBuffer
{
  public:
    /// Writes @p count elements (WritableBuffer.write).
    /// @param elements One root per element, or none for a payload of none.
    /// @param count The elements: at most remain(), and elements.rootCount() unless the payload is none
    ///        (checked). A payload of none carries no value, so the count travels apart.
    /// @return Nothing, or the trap their lowering ended in.
    [[nodiscard]] virtual std::expected<void, canonical::Trap> write(canonical::Values const& elements,
                                                                     uint32_t count) = 0;
};

/// Where a guest buffer is: the instance whose memory it lies in, its side, and its canonical options. A
/// pending buffer outlives the built-in call that made it, so it keeps these and rebuilds its memory access
/// and lift context at each copy, never a view of memory across guest code.
struct GuestBufferSite
{
    uint32_t instance = 0;                    ///< The instance, as @ref side names it.
    InstanceSide side {};                     ///< Its types, layouts and resource bindings.
    ResolvedOptions const* options = nullptr; ///< The built-in's options; outlive the buffer; never null.
};

/// A buffer in guest memory (definitions.py's GuestBuffer): @ref length elements from a pointer, moved
/// through the interpretive lift and lower, or as bytes when both sides of a copy are guest buffers of one
/// integer element kind (copyElements()).
class GuestBuffer: public virtual IElementBuffer
{
  public:
    [[nodiscard]] uint32_t remain() const noexcept override { return _length - _progress; }
    [[nodiscard]] uint32_t progress() const noexcept override { return _progress; }

    /// Its store.
    [[nodiscard]] ComponentStore& store() const noexcept { return *_store; }

    /// Where it is.
    [[nodiscard]] GuestBufferSite const& site() const noexcept { return _site; }

    /// What its elements are.
    [[nodiscard]] ElementType const& elementType() const noexcept { return _type; }

    /// The address of its next element.
    [[nodiscard]] uint64_t pointer() const noexcept { return _pointer; }

    /// The bytes of one element in its memory: 0 for a payload of none.
    [[nodiscard]] uint32_t elementBytes() const noexcept { return _elementBytes; }

    /// The guest's bytes of its remaining elements, for a host to move them in place (P12 D11's direct
    /// buffers): valid until guest code runs or the memory grows.
    /// @return remain() elements' bytes; empty when none remain, the payload is none, or they do not lie in
    ///         the memory.
    [[nodiscard]] std::span<std::byte> directBytes() const;

    /// Moves past @p count elements, which a copy moved.
    /// @param count At most remain() (checked).
    void advance(uint32_t count) noexcept;

    /// The bytes its lifts or lowerings copied since their last poll: one count across a copy's chunks, as
    /// one canonical call's (canonical::LiftContext::polls), so that chunks each below a poll's granule poll.
    [[nodiscard]] canonical::BulkPolls polls() const noexcept { return _polls; }

  protected:
    /// A buffer at @p pointer of @p length elements, which makeGuestBuffer() checked.
    GuestBuffer(ComponentStore& store,
                GuestBufferSite const& site,
                ElementType const& type,
                uint64_t pointer,
                uint32_t length,
                uint32_t elementBytes) noexcept;

    /// Keeps @p polls, a lift's or a lowering's count once it ended, for the next one.
    void keepPolls(canonical::BulkPolls polls) noexcept { _polls = polls; }

  private:
    ComponentStore* _store;
    GuestBufferSite _site;
    ElementType _type;
    uint64_t _pointer;
    uint32_t _length;
    uint32_t _elementBytes;
    uint32_t _progress = 0;
    canonical::BulkPolls _polls {};
};

/// definitions.py's ReadableGuestBuffer: a writer's buffer in guest memory. makeGuestBuffer() makes it.
class ReadableGuestBuffer final: public GuestBuffer, public IReadableBuffer
{
  public:
    /// A buffer makeGuestBuffer() checked: as GuestBuffer's constructor.
    ReadableGuestBuffer(ComponentStore& store,
                        GuestBufferSite const& site,
                        ElementType const& type,
                        uint64_t pointer,
                        uint32_t length,
                        uint32_t elementBytes) noexcept:
        GuestBuffer { store, site, type, pointer, length, elementBytes }
    {
    }

    /// GuestBuffer's count, named here so the diamond with the interface is resolved explicitly (MSVC C4250).
    [[nodiscard]] uint32_t remain() const noexcept override { return GuestBuffer::remain(); }
    /// GuestBuffer's count, named here so the diamond with the interface is resolved explicitly (MSVC C4250).
    [[nodiscard]] uint32_t progress() const noexcept override { return GuestBuffer::progress(); }

    /// Lifts @p count elements, then moves past them; on a trap, the owns lifted so far go back to the guest.
    [[nodiscard]] std::expected<canonical::Values, canonical::Trap> read(uint32_t count) override;

    /// Lifts @p count elements from @p skip elements past pointer(), and stays where it is: a copy that moves
    /// its run in chunks, in either order, advances once at its end.
    /// @param skip The elements before the first lifted.
    /// @param count The elements: @p skip and @p count at most remain() (checked).
    /// @return One root per element, none for a payload of none; or the trap their lift ended in, the owns
    ///         lifted so far gone back to the guest.
    [[nodiscard]] std::expected<canonical::Values, canonical::Trap> lift(uint32_t skip, uint32_t count);
};

/// definitions.py's WritableGuestBuffer: a reader's buffer in guest memory. makeGuestBuffer() makes it.
class WritableGuestBuffer final: public GuestBuffer, public IWritableBuffer
{
  public:
    /// A buffer makeGuestBuffer() checked: as GuestBuffer's constructor.
    WritableGuestBuffer(ComponentStore& store,
                        GuestBufferSite const& site,
                        ElementType const& type,
                        uint64_t pointer,
                        uint32_t length,
                        uint32_t elementBytes) noexcept:
        GuestBuffer { store, site, type, pointer, length, elementBytes }
    {
    }

    /// GuestBuffer's count, named here so the diamond with the interface is resolved explicitly (MSVC C4250).
    [[nodiscard]] uint32_t remain() const noexcept override { return GuestBuffer::remain(); }
    /// GuestBuffer's count, named here so the diamond with the interface is resolved explicitly (MSVC C4250).
    [[nodiscard]] uint32_t progress() const noexcept override { return GuestBuffer::progress(); }

    /// Lowers @p count elements, then moves past them; on a trap, the owns lowered so far leave the guest's
    /// table again.
    [[nodiscard]] std::expected<void, canonical::Trap> write(canonical::Values const& elements,
                                                             uint32_t count) override;

    /// Lowers @p count elements from @p skip elements past pointer(), and stays where it is, as lift() does.
    /// @param elements One root per element, or none for a payload of none.
    /// @param skip The elements before the first lowered.
    /// @param count The elements: @p skip and @p count at most remain(), and elements.rootCount() unless the
    ///        payload is none (checked).
    /// @return Nothing; or the trap their lowering ended in, the owns lowered so far out of the guest's
    /// table.
    [[nodiscard]] std::expected<void, canonical::Trap> lower(canonical::Values const& elements,
                                                             uint32_t skip,
                                                             uint32_t count);
};

/// definitions.py's GuestBuffer.__init__: a guest buffer, after its checks.
/// @param store The store; outlives the buffer.
/// @param site Where it is; a typed buffer's options give a memory (checked).
/// @param type What its elements are, of @p site's arena.
/// @param direction CopyDirection::Write for a writer's buffer (a ReadableGuestBuffer), Read for a reader's.
/// @param pointer Its first element.
/// @param length Its elements.
/// @return It; or StreamOpTooBig past BufferMaxLength, then, for a typed buffer of at least one element,
///         UnalignedPointer or OutOfBounds.
/// @throws std::bad_alloc When it or a trap's message cannot be allocated.
[[nodiscard]] std::expected<std::unique_ptr<GuestBuffer>, canonical::Trap> makeGuestBuffer(
    ComponentStore& store,
    GuestBufferSite const& site,
    ElementType const& type,
    CopyDirection direction,
    uint64_t pointer,
    uint64_t length);

/// Moves @p count elements from @p from to @p to in chunks, each read wholly before it is written: as bytes,
/// through ScratchPool leases of 4 KiB, when both are guest buffers of one integer element kind or of none;
/// else CopyChunkElements at a time through the lift and the lower, as the reference does: a float's NaN
/// arrives canonical, and when a write fails the owns its read lifted go back to their holder
/// (ComponentStore::undeliver()). Between two guest buffers, the chunks go back to front when the reader's
/// run starts inside the writer's in one memory, which keeps the overlap intact as the reference's
/// read-then-write does; else front to back, the reference's order of lifts, lowerings and handles. Each
/// guest buffer carries its store, whose pool the byte path leases from.
/// @param from The writer's buffer.
/// @param to The reader's buffer.
/// @param count At most either's remain() (checked).
/// @return Nothing, or the first trap: a lift's, a lowering's, or a poll's.
/// @throws std::bad_alloc When a buffer or a trap's message cannot be allocated.
[[nodiscard]] std::expected<void, canonical::Trap> copyElements(IReadableBuffer& from,
                                                                IWritableBuffer& to,
                                                                uint32_t count);

/// One end of a stream or a future (definitions.py's End): a waitable its holder copies through, linked
/// to its other end until either drops. Its EndTable owns it, from newPair() until it drops.
class End: public Waitable
{
  public:
    End(End const&) = delete;
    End& operator=(End const&) = delete;
    End(End&&) = delete;
    End& operator=(End&&) = delete;
    ~End() override = default;

    /// @return Which end it is.
    [[nodiscard]] WaitableKind kind() const noexcept { return _kind; }

    /// @return Where it is.
    [[nodiscard]] EndState state() const noexcept { return _state; }

    /// @return Its place in its table.
    [[nodiscard]] EndRef ref() const noexcept { return _ref; }

    /// The instance that holds it (definitions.py's owner).
    /// @return It; none while it is lifted, between instances.
    [[nodiscard]] std::optional<uint32_t> owner() const noexcept { return _owner; }

    /// Its handle index in its owner's table (definitions.py's index), which its events report.
    /// @return It; 0 while it has no owner.
    [[nodiscard]] uint32_t index() const noexcept { return _index; }

    /// @return What its elements are, in its owner's types.
    [[nodiscard]] ElementType const& elementType() const noexcept { return _type; }

    /// definitions.py's End.copy with the checks `copy` makes of the end, in its order: the end's state, then
    /// its set; only then is @p makeBuffer called, as `copy` makes its buffer, and the copy of the buffer's
    /// elements to or from the other end completes now when the other end has a copy pending, else waits
    /// until it does.
    /// @param asyncness The built-in's: a synchronous one may not copy through an end in a waitable set.
    /// @param direction Its kind's direction (checked).
    /// @param makeBuffer Makes the copy's buffer (makeGuestBuffer()), or the trap that refuses it: an
    ///        IReadableBuffer for a writable end, an IWritableBuffer for a readable one (checked). Called at
    ///        most once, and not when a check traps.
    /// @return Nothing; or ConcurrentFutureStreamOp while a copy is in progress, its kind's EndKindRow::done
    ///         trap once it is Done, WaitableSyncAndAsync for a synchronous copy while it is in a set, the
    ///         trap @p makeBuffer returns, IntraComponentNonNumeric for a copy within one instance of a
    ///         payload that is not a number, or the trap its elements' move ended in.
    /// @throws std::bad_alloc When a trap's message or an element cannot be allocated.
    template <typename MakeBuffer>
        requires std::convertible_to<std::invoke_result_t<MakeBuffer&>,
                                     std::expected<std::unique_ptr<IElementBuffer>, canonical::Trap>>
    [[nodiscard]] std::expected<void, canonical::Trap> copy(binary::Asyncness asyncness,
                                                            CopyDirection direction,
                                                            MakeBuffer makeBuffer)
    {
        if (auto admitted = admitCopy(asyncness, direction); !admitted)
            return admitted;
        auto buffer = std::expected<std::unique_ptr<IElementBuffer>, canonical::Trap> { makeBuffer() };
        if (!buffer)
            return std::unexpected { std::move(buffer.error()) };
        return copyAdmitted(std::move(*buffer), direction);
    }

    /// definitions.py's End.cancel with the checks `cancel-read` and `cancel-write` make of the end, in their
    /// order: its copy is cancelled, and notified at once when no event is pending (D9's
    /// DETERMINISTIC_PROFILE). Against a host peer the host is asked to finish the copy (HostFinish::Yes)
    /// first, and the end notified as it answers; an answer of Pending notifies Cancelled at once (D9). While
    /// the host serves the copy (a call it makes into the store cancels it), the serve on the stack asks it
    /// to finish once it answered, and the cancel returns with no event yet, as Wasmtime 51's cancel of a
    /// host copy in flight does: a synchronous one then waits for that event, as definitions.py's
    /// cancel_copy waits for the copy. One whose wait the serve's answer needs (the thread of a call the host
    /// made from inside it) waits for nothing that can come: the loop it waits in finds no progress and
    /// traps (D10).
    /// @param asyncness The built-in's: a synchronous one may not cancel through an end in a waitable set.
    /// @return Nothing; or CancelWithoutCopy when no copy is in progress, ConcurrentFutureStreamOp while a
    ///         thread waits on it synchronously, or WaitableSyncAndAsync for a synchronous cancel while it is
    ///         in a set.
    /// @throws std::bad_alloc When a trap's message cannot be stored.
    [[nodiscard]] std::expected<void, canonical::Trap> cancel(binary::Asyncness asyncness);

    /// definitions.py's End.drop, after the checks the drop built-ins make of the end's state: its other end
    /// is told, and it leaves its set and its table, which destroys it. Named apart from Waitable::drop(),
    /// which it ends with and which takes no check.
    /// @return Nothing, the end destroyed; or its kind's EndKindRow::dropBusy trap while it copies, or
    ///         DropUnwrittenFuture for a writable future end that has not written its value, the end kept.
    /// @throws std::bad_alloc When a trap's message cannot be stored.
    [[nodiscard]] std::expected<void, canonical::Trap> dropEnd();

    /// The checks dropEnd() makes of the end's state, without dropping it: for a caller that must take the
    /// end's handle out of its table between the checks and dropUnchecked().
    /// @return Nothing; or what dropEnd() returns for a refused drop.
    /// @throws std::bad_alloc When a trap's message cannot be stored.
    [[nodiscard]] std::expected<void, canonical::Trap> admitDrop() const;

    /// dropEnd() once admitDrop() admitted it: the end's other end is told, and it leaves its set and its
    /// table, which destroys it: nothing of it may be touched afterwards.
    void dropUnchecked() noexcept;

    /// definitions.py's End.forward: @p source's writer feeds @p destination's reader from now on, and both
    /// ends leave their table; or, when they are the two ends of one pair or either's other end dropped, both
    /// drop. Copies pending on both sides of the splice complete as far as the smaller allows.
    /// @param source A readable end, Idle (checked).
    /// @param destination A writable end of the same family, Idle (checked).
    /// @return Nothing; or what admitForwardPair() refuses, nothing changed, or the trap the spliced copy
    ///         ended in.
    /// @throws std::bad_alloc When a trap's message or an element cannot be allocated.
    [[nodiscard]] static std::expected<void, canonical::Trap> forward(End& source, End& destination);

    /// The check forward() makes of the two ends together, beside each one's admitForward(): what the
    /// `forward` built-in makes before either handle goes, as a refused forward keeps them.
    /// @param source A readable end.
    /// @param destination A writable end of the same family.
    /// @return Nothing; or ForwardHostToHost when a host is on both sides, which no serve connects (D11).
    /// @throws std::bad_alloc When a trap's message cannot be stored.
    [[nodiscard]] static std::expected<void, canonical::Trap> admitForwardPair(End const& source,
                                                                               End const& destination);

    /// definitions.py's lower_async_value: the end is held by @p owner at @p index now.
    /// @param owner The instance.
    /// @param index Its handle index there.
    /// @param type Its elements' type in @p owner's types.
    void rekey(uint32_t owner, uint32_t index, ElementType type) noexcept;

    /// The checks lift_async_value makes of a readable end's state, in its order: its copy, then its set.
    /// @return Nothing; or its kind's EndKindRow::liftBusy trap while it copies, EndKindRow::liftDone once
    ///         it is Done, or LiftInWaitableSet.
    /// @throws std::bad_alloc When a trap's message cannot be stored.
    [[nodiscard]] std::expected<void, canonical::Trap> admitLift() const;

    /// The checks `forward` makes of each of its ends, in its order: its state, then its set.
    /// @return Nothing; or ForwardBusy while it copies, its kind's EndKindRow::forwardDone trap once it is
    ///         Done, or ForwardInWaitableSet.
    /// @throws std::bad_alloc When a trap's message cannot be stored.
    [[nodiscard]] std::expected<void, canonical::Trap> admitForward() const;

    /// definitions.py's lift_async_value: the end has no holder now, while it passes between instances. It
    /// keeps its last holder's element type, which what it is lowered as is checked against.
    void release() noexcept;

  protected:
    /// An idle end, linked to no other yet.
    /// @param table Its table, which owns it.
    /// @param ref Its place there.
    /// @param kind Which end it is (checked: not WaitableKind::Subtask).
    /// @param type What its elements are.
    /// @param owner The instance that holds it, if any.
    End(EndTable& table,
        EndRef ref,
        WaitableKind kind,
        ElementType type,
        std::optional<uint32_t> owner) noexcept;

    /// StreamEnd.notify and FutureEnd.notify: sets the event its copy reports, made when it is taken.
    /// @param progress The elements its buffer moved.
    virtual void notify(uint32_t progress) = 0;

    /// @return Its other end, or null once that dropped.
    [[nodiscard]] End* other() const noexcept { return _other; }

  public:
    /// @return The host's side of its other end, when that end is in the host's place; else null.
    [[nodiscard]] HostPeer const* otherHostPeer() const noexcept
    {
        return _other != nullptr ? _other->_host.get() : nullptr;
    }

    /// Whether its other end is still there: none once that dropped, or forward() spliced it away.
    [[nodiscard]] bool isLinked() const noexcept { return _other != nullptr; }

    /// The hold the host keeps the end by (P12 D11): the hold number of the host's handle that claims it, or
    /// 0 when the store holds it for no handle. The end itself carries it, so it is one fact with the end's
    /// owner and cannot outlive what it describes: a guest's lowering suspends it (a lowering rolled back,
    /// release(), resumes it), a guest's lift ends it (endHostHold()), and the end's drop ends it too.
    /// @return It; none while the host does not hold the end.
    [[nodiscard]] std::optional<uint64_t> hostHold() const noexcept
    {
        return _owner.has_value() ? std::nullopt : _hostHold;
    }

    /// The host holds the end by @p hold from now on, in place of any hold it had (EndTable::hostHeld()
    /// counts it once). Precondition (checked): no instance holds it.
    /// @param hold The hold: a handle's number, or 0 for none.
    void holdForHost(uint64_t hold) noexcept;

    /// The host holds the end no more, whether its hold is in force or suspended by a guest's lowering.
    void endHostHold() noexcept;

    /// Serves its other end's pending copy again, after the host's wake (its record's drain): nothing when no
    /// copy is pending, its event is set already, or the end is no host's.
    /// @return Nothing; or the trap the served copy ended in (HostEndFailed for the host's failure).
    [[nodiscard]] std::expected<void, canonical::Trap> wakeHost();

  protected:
    /// Sets where it is.
    void setState(EndState state) noexcept { _state = state; }

    /// Destroys its buffer.
    void resetBuffer() noexcept { _buffer.reset(); }

    /// @return Whether a buffer is held.
    [[nodiscard]] bool hasBuffer() const noexcept { return _buffer != nullptr; }

    /// @return Whether a copy is in progress or being cancelled (definitions.py's copying_or_cancelling).
    [[nodiscard]] bool copyingOrCancelling() const noexcept
    {
        return _state == EndState::Copying || _state == EndState::CancellingCopy;
    }

  private:
    friend class EndTable;

    /// Waitable::drop() takes none of the drop built-ins' checks and leaves the end in its table: an end
    /// drops through dropEnd() only.
    using Waitable::drop;

    /// The checks `copy` makes of the end before it makes its buffer, as copy() documents them.
    [[nodiscard]] std::expected<void, canonical::Trap> admitCopy(binary::Asyncness asyncness,
                                                                 CopyDirection direction) const;

    /// End.copy once admitCopy() admitted it.
    /// @param buffer The copy's buffer (checked: not null, of the end's direction).
    [[nodiscard]] std::expected<void, canonical::Trap> copyAdmitted(std::unique_ptr<IElementBuffer> buffer,
                                                                    CopyDirection direction);

    /// Cancels its copy, if one is in progress, and takes the event of its end, as nobody will: the end is
    /// idle again, or done, and its buffer is gone.
    void abandonCopy() noexcept;

    /// End.copy without the built-ins' checks: what forward() repeats on an end that copies already.
    [[nodiscard]] std::expected<void, canonical::Trap> copyLinked(std::unique_ptr<IElementBuffer> buffer);

    /// Leaves its set and its table, which destroys it: nothing of it may be touched afterwards.
    void destroy() noexcept;

    /// Has the host peer of this guest end serve its pending copy (checked: there is one, with a buffer,
    /// and no serve of it is on the stack), HostFinish::Yes once the end is cancelling, and notifies the end
    /// as the host answers: Completed and Cancelled with the buffer's progress; Dropped with it too, the
    /// host's end destroyed first; Pending not at all, but under HostFinish::Yes, which notifies Cancelled at
    /// once (D9). Pending marks the peer awaited until the copy is served. While the host serves, the peer
    /// is HostServe::Serving: a wake (wakeHost()) or a cancel (cancel()) that comes meanwhile, from a call
    /// the host makes into the store, is left to this serve, which asks again once the host answered Pending.
    /// @return Nothing; or HostEndFailed for the host's failure, for Cancelled answered to HostFinish::No, or
    ///         for Completed when the whole copy, over all its asks, moved nothing though it asked for
    ///         something.
    [[nodiscard]] std::expected<void, canonical::Trap> serveHost();

    EndTable* _table;
    EndRef _ref;
    WaitableKind _kind;
    ElementType _type;
    std::optional<uint32_t> _owner;
    uint32_t _index = 0;
    EndState _state = EndState::Idle;
    End* _other = nullptr;                      ///< Its other end, until either drops.
    std::unique_ptr<IElementBuffer> _buffer {}; ///< Its pending copy's buffer.
    std::unique_ptr<HostPeer> _host {};         ///< The host's side, when it is in the host's place.
    std::optional<uint64_t> _hostHold {};       ///< The host's hold (hostHold()), in force while no owner.
};

/// A stream's end (definitions.py's StreamEnd): its events carry the progress of its copy.
class StreamEnd: public End
{
  protected:
    using End::End;
    void notify(uint32_t progress) override;
};

/// A future's end (definitions.py's FutureEnd): its one copy moves one element, and leaves it Done.
class FutureEnd: public End
{
  protected:
    using End::End;
    void notify(uint32_t progress) override;
};

/// definitions.py's ReadableStreamEnd.
class ReadableStreamEnd final: public StreamEnd
{
  public:
    /// An idle end of @p table at @p ref: as End's constructor.
    ReadableStreamEnd(EndTable& table, EndRef ref, ElementType type, std::optional<uint32_t> owner) noexcept:
        StreamEnd { table, ref, WaitableKind::ReadableStream, type, owner }
    {
    }
};

/// definitions.py's WritableStreamEnd.
class WritableStreamEnd final: public StreamEnd
{
  public:
    /// An idle end of @p table at @p ref: as End's constructor.
    WritableStreamEnd(EndTable& table, EndRef ref, ElementType type, std::optional<uint32_t> owner) noexcept:
        StreamEnd { table, ref, WaitableKind::WritableStream, type, owner }
    {
    }
};

/// definitions.py's ReadableFutureEnd.
class ReadableFutureEnd final: public FutureEnd
{
  public:
    /// An idle end of @p table at @p ref: as End's constructor.
    ReadableFutureEnd(EndTable& table, EndRef ref, ElementType type, std::optional<uint32_t> owner) noexcept:
        FutureEnd { table, ref, WaitableKind::ReadableFuture, type, owner }
    {
    }
};

/// definitions.py's WritableFutureEnd.
class WritableFutureEnd final: public FutureEnd
{
  public:
    /// An idle end of @p table at @p ref: as End's constructor.
    WritableFutureEnd(EndTable& table, EndRef ref, ElementType type, std::optional<uint32_t> owner) noexcept:
        FutureEnd { table, ref, WaitableKind::WritableFuture, type, owner }
    {
    }
};

/// The stream and future ends of one store: a slab of generation-checked slots, each end charged EndBytes
/// to the budget it is given before it is made, and released when it drops. Not thread-safe: one store runs
/// one call at a time.
class EndTable
{
  public:
    /// A table holding no end.
    /// @param budget The store's live value bytes; it outlives the table.
    explicit EndTable(canonical::LiveBytesBudget& budget) noexcept: _budget { &budget } {}

    EndTable(EndTable const&) = delete;
    EndTable& operator=(EndTable const&) = delete;
    EndTable(EndTable&&) = delete;
    EndTable& operator=(EndTable&&) = delete;
    /// Destroys every end it holds (destroyAll()).
    ~EndTable();

    /// Destroys the buffer of every pending copy, the ends kept: what a store's release does before the
    /// handle tables go (ComponentStore's lockdown and end). Nothing may copy through an end afterwards.
    void endCopies() noexcept;

    /// Counts every copy in progress as WaitableAge::Kept: at a debugger's stop, and once a call made there
    /// returned. O(slots).
    void keepCopies() noexcept;

    /// Cancels each copy begun since keepCopies(), by a call that failed at a debugger's stop, so that none
    /// moves an element through the buffer that call gave. The host is asked to finish a copy it serves
    /// (End::cancel()). Precondition (checked): no thread waits on one synchronously.
    void abandonNewCopies() noexcept;

    /// Destroys every end, which leaves its set, releasing their bytes and the storage of every slot: no
    /// EndRef names one afterwards (find()). No other end is told, as none outlives the call. Precondition
    /// (checked): no thread waits on one.
    void destroyAll() noexcept;

    /// definitions.py's new_stream and new_future: two idle ends linked to each other.
    /// @param readable WaitableKind::ReadableStream or ReadableFuture (checked).
    /// @param type What their elements are.
    /// @param owner The instance that holds both, if any.
    /// @return The readable end's place, then the writable end's; or LiveValueBytes when the budget has no
    ///         room for both, nothing made.
    /// @throws std::bad_alloc When they cannot be allocated; nothing stays charged.
    [[nodiscard]] std::expected<std::pair<EndRef, EndRef>, canonical::Trap> newPair(
        WaitableKind readable, ElementType type, std::optional<uint32_t> owner);

    /// The end at @p ref.
    /// @return It; or null when its slot holds no end, or another one since.
    [[nodiscard]] End* find(EndRef ref) noexcept;

    /// @return The ends it holds.
    [[nodiscard]] std::size_t live() const noexcept { return _live; }

    /// @return The ends the host holds (End::hostHold()): what counts beside the host's owns against
    ///         ComponentLimits::maxHostOwns.
    [[nodiscard]] std::size_t hostHeld() const noexcept { return _hostHeld; }

    /// Puts the host in the place of the end at @p ref (P12 D11): its copies are @p endpoint's to serve from
    /// then on, and a post of its new record serves its other end's pending copy again (End::wakeHost()). A
    /// copy already pending there is served at the next drain. The record is opened first.
    /// @param ref An end no instance holds, not the host's yet (checked).
    /// @param endpoint The host's side; not null (checked).
    /// @param completions The store's completion queue, which the record is opened in (HostCallBytes).
    /// @return Nothing; or LiveValueBytes when the budget has no room for the record, nothing changed.
    /// @throws std::bad_alloc When the record or the peer cannot be allocated; nothing changes.
    [[nodiscard]] std::expected<void, canonical::Trap> attachHost(EndRef ref,
                                                                  std::shared_ptr<IHostEndpoint> endpoint,
                                                                  CompletionQueue& completions);

    /// The host peers whose record is open but that await no wake: what the store's loops do not count as
    /// outstanding (StoreCompletions::outstanding()).
    /// @return Their count.
    [[nodiscard]] uint32_t idleHostPeers() const noexcept { return _hostPeers - _awaitedHostPeers; }

    /// The host peers that await a wake for a copy of an end @p instance holds: what alone can make that
    /// copy's thread ready (IHostCompletions::outstandingOf()).
    /// @param instance The instance.
    /// @return Their count.
    [[nodiscard]] uint32_t awaitedHostPeersOf(uint32_t instance) const noexcept;

    /// The host bytes its slots take, free ones and those reserved included.
    /// @return Them: none once destroyAll() ran.
    [[nodiscard]] std::size_t storageBytes() const noexcept
    {
        return (_slots.capacity() * sizeof(Slot)) + (_free.capacity() * sizeof(uint32_t));
    }

  private:
    friend class End;

    /// A slot: an end, or none, and the generation of the end it holds or held last.
    struct Slot
    {
        std::unique_ptr<End> end {}; ///< The end, or none.
        uint32_t generation = 0;     ///< Bumped when the slot is freed.
    };

    /// A free slot for a new end, growing the slab when none is free.
    /// @throws std::bad_alloc When the slab cannot grow; nothing changes.
    [[nodiscard]] uint32_t takeSlot();

    /// Destroys the end at @p ref (checked: it holds one) and frees its slot and bytes.
    void free(EndRef ref) noexcept;

    /// Sets whether @p peer awaits a wake, keeping the count of those that do.
    void setAwait(HostPeer& peer, HostAwait await) noexcept;

    canonical::LiveBytesBudget* _budget;
    std::vector<Slot> _slots {};
    std::vector<uint32_t> _free {}; ///< The free slots; capacity for every slot, so freeing never allocates.
    std::size_t _live = 0;
    std::size_t _hostHeld = 0;      ///< The ends whose host hold is in force (End::hostHold()).
    uint32_t _firstGeneration = 1;  ///< A new slot's: past those of every slot destroyAll() gave back.
    uint32_t _hostPeers = 0;        ///< The ends in the host's place.
    uint32_t _awaitedHostPeers = 0; ///< Those of them whose HostPeer::await() is Awaiting.

  public:
    /// The bytes each end charges to the budget while it lives: the largest end, its slot and its free-list
    /// entry, the largest guest buffer its pending copy may hold, and the host's side it may carry (its
    /// record is charged apart, HostCallBytes, by its queue).
    static constexpr auto BytesPerEnd =
        uint64_t { std::max({ sizeof(ReadableStreamEnd),
                              sizeof(WritableStreamEnd),
                              sizeof(ReadableFutureEnd),
                              sizeof(WritableFutureEnd) })
                   + sizeof(Slot) + sizeof(uint32_t)
                   + std::max(sizeof(ReadableGuestBuffer), sizeof(WritableGuestBuffer)) + sizeof(HostPeer) };
};

/// The bytes each end charges to its store's live value bytes while it lives (EndTable::BytesPerEnd).
inline constexpr auto EndBytes = EndTable::BytesPerEnd;

static_assert(EndBytes >= sizeof(End) + sizeof(GuestBuffer),
              "an end charges at least itself and the guest buffer of its pending copy");

} // namespace isoline::component::runtime
