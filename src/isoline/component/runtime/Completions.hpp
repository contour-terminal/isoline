// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <limits>
#include <memory>
#include <mutex>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/runtime/Waiting.hpp>

namespace isoline::component::runtime
{

class ComponentStore;
class CompletionQueue;

/// The live value bytes each outstanding host call's record is charged (CompletionRecord), whatever its size,
/// so that the store's maxLiveValueBytes caps the host calls a guest can keep waiting at once.
inline constexpr uint64_t HostCallBytes = 256;

/// What a completion does once drained: run on the store's thread by CompletionQueue::drain(), once per
/// drain its record was posted for.
///
/// A work ends on whichever thread drops its last reference: the store's (a release, a drain or close()), or
/// a host thread that held one. Its destructor may therefore post and release through handles, which any
/// thread may, but never open, drain or attach, which are the store's thread's alone.
class ICompletionWork
{
  public:
    virtual ~ICompletionWork() = default;

    /// Runs the completion on the store's thread. It may open, post and release records of the same queue,
    /// its own included; a record it posts runs in the next drain.
    /// @param store The store whose queue drained it.
    virtual void complete(ComponentStore& store) noexcept = 0;
};

/// Where a completion record stands (CompletionRecord::state).
enum class CompletionState : uint8_t
{
    Free,   ///< In the slab's free list: no call holds it.
    Open,   ///< Held by an outstanding call or host end; not posted.
    Posted, ///< In the queue's FIFO, its work to run in the next drain.
};

/// Whether a CompletionQueue still takes posts.
enum class QueueState : uint8_t
{
    Open,   ///< Its store lives: posts link.
    Closed, ///< Its store ended (CompletionQueue::close()): a post or a release does nothing.
};

/// Whether a CompletionQueue's drain() runs: apart from the drain's stop point, which a release may clear
/// before the drain's last work has run, so that a drain from a work is caught whichever record it runs for.
enum class DrainState : uint8_t
{
    Idle,    ///< No drain runs.
    Running, ///< A drain runs, its works among them: another may not begin.
};

/// One outstanding host call's (or host end's) record (the plan's HostCallRecord): the intrusive node a
/// completion posts, and what draining it does. Preallocated in its queue's slab when the call starts, so
/// that post() never allocates; charged HostCallBytes to the store's live value bytes while open. Its
/// address is stable for the queue's life (the slab is a deque that only grows), and a released record is
/// reused. Every access goes through its address, never through the slab, so that only open() and close()
/// touch the slab's structure. Its fields change only under its queue's lock, but for a new record's slot,
/// which open() sets before any handle reaches it.
struct CompletionRecord
{
    CompletionRecord* next = nullptr;              ///< The record posted after it, while Posted.
    CompletionRecord* previous = nullptr;          ///< The record posted before it, while Posted.
    std::shared_ptr<ICompletionWork> work {};      ///< What a drain runs; null while Free.
    uint64_t generation = 0;                       ///< Bumped at each release, so a stale handle misses.
    CompletionState state = CompletionState::Free; ///< Where it stands.
    uint32_t slot = 0;                             ///< Its index in the slab.
    uint32_t nextFree = 0;                         ///< The next free slot, while Free.
};

static_assert(sizeof(CompletionRecord) <= HostCallBytes,
              "HostCallBytes charges at least a record's own size");

/// A weak handle on one open record of a CompletionQueue: what a host completion holds, and posts and
/// releases through, from any thread. Copyable. It neither keeps the store alive nor the record open: a post
/// or a release through it after the store is gone (its queue closed or destroyed) does nothing, and so
/// does a post after the record was released.
class CompletionHandle
{
  public:
    /// Posts the record, from any thread: links it at its queue's FIFO's end, unless it is posted already (a
    /// post is idempotent until drained), released, or its queue closed or gone; and wakes the attached wait.
    /// Never allocates.
    void post() const noexcept;

    /// Releases the record and its bytes, from any thread: no completion arrives for it any more, it is no
    /// longer outstanding, and a post through any handle on it does nothing. A posted record leaves the FIFO
    /// unrun, in O(1). Nothing once its queue is closed or gone, which released every record already: so a
    /// work's end, or an owner that outlives the store, may release what it holds. The work's last
    /// reference may be dropped here (ICompletionWork's thread rule).
    /// Requires the record still open, posted or not, under this handle's generation (checked, while the
    /// queue is open): a record is released once.
    void release() const noexcept;

  private:
    friend class CompletionQueue;

    CompletionHandle(std::weak_ptr<CompletionQueue> queue, CompletionRecord& record) noexcept;

    /// Weak (reconciliation item 16): neither a post nor a release keeps the store.
    std::weak_ptr<CompletionQueue> _queue;
    /// Its record: read only under the queue's lock, after the check that the queue is not Closed (close()
    /// frees the slab while the queue may live on).
    CompletionRecord* _record;
    uint64_t _generation; ///< The record's generation when it was opened.
};

/// The attachment of a parked wait to a CompletionQueue (CompletionQueue::attach()): detaches it when it
/// ends, on every exit of the wait, so that no post reads the wait's record once the scope is gone.
class [[nodiscard]] CompletionAttachment
{
  public:
    CompletionAttachment(CompletionAttachment const&) = delete;
    CompletionAttachment& operator=(CompletionAttachment const&) = delete;
    CompletionAttachment(CompletionAttachment&&) = delete;
    CompletionAttachment& operator=(CompletionAttachment&&) = delete;
    /// Detaches the wait, waiting out a post still waking its record.
    ~CompletionAttachment();

  private:
    friend class CompletionQueue;

    explicit CompletionAttachment(CompletionQueue& queue) noexcept;

    CompletionQueue& _queue; ///< The queue the wait is attached to.
};

/// The completions of one component store's host calls: the layer's one lock. A host completion posts its
/// record from any OS thread; the store's thread drains the posted records in post order, running each
/// one's work, and parks on its wait environment's waiter (attach()) while it awaits one.
///
/// Every record lives in the queue's slab, so a post touches only memory the queue owns; a completion holds
/// the queue weakly (CompletionHandle), so a post that loses a race with the store's end either finds the
/// queue destroyed or, holding it alive for the post's length, finds it closed (close()). This is Wasmtime's
/// shape for host futures (a task of a FuturesUnordered wakes through a weak handle on its ready queue, at
/// most once until polled), with a record of a slab in place of a reference-counted task.
///
/// The lock order is the queue's lock, then the attached waiter's own (IAtomicWaiter): post() unparks under
/// the queue's lock, as a notify unparks under its stripe's. No thread_local, no cached thread identity
/// (P12 D7). Owned through a std::shared_ptr only (create()).
class CompletionQueue: public std::enable_shared_from_this<CompletionQueue>
{
    struct Key
    {
        explicit Key() = default;
    };

  public:
    /// An empty, open queue.
    /// @param budget The store's live value bytes, which each open record is charged HostCallBytes of.
    /// @return It, shared, so that its handles can hold it weakly.
    /// @throws std::bad_alloc When it cannot be allocated.
    [[nodiscard]] static std::shared_ptr<CompletionQueue> create(
        std::shared_ptr<canonical::LiveBytesBudget> budget);

    /// For create() only.
    CompletionQueue(Key /*key*/, std::shared_ptr<canonical::LiveBytesBudget> budget) noexcept;

    CompletionQueue(CompletionQueue const&) = delete;
    CompletionQueue& operator=(CompletionQueue const&) = delete;
    CompletionQueue(CompletionQueue&&) = delete;
    CompletionQueue& operator=(CompletionQueue&&) = delete;
    /// Releases what close() has not (checked: nothing is attached).
    ~CompletionQueue();

    /// Opens a record for a call or host end that a completion may arrive for, charging HostCallBytes first.
    /// The store's thread only, while the queue is open.
    /// @param work What draining the record does; not null (checked).
    /// @return The record's handle; or LiveValueBytes when the budget has no room, nothing changed.
    /// @throws std::bad_alloc When the slab cannot grow; nothing stays charged.
    [[nodiscard]] std::expected<CompletionHandle, canonical::Trap> open(
        std::shared_ptr<ICompletionWork> work);

    /// Runs the work of each record posted when the drain began, in post order, on the store's thread: it
    /// stops at the FIFO's tail as it was then, so a record posted meanwhile (a work's own included) waits
    /// for the next drain. A drained record is open again: a later post links it anew. The lock is not held
    /// while a work runs. Not from a work, nor from another drain (checked).
    /// @param store The store the queue is the completions of, handed to each work.
    /// @return How many works ran.
    [[nodiscard]] std::size_t drain(ComponentStore& store) noexcept;

    /// The records open or posted: the calls and host ends a completion may still arrive for.
    /// @return Their count.
    [[nodiscard]] uint32_t outstanding() const noexcept;

    /// Attaches the parked wait a post wakes, until the returned scope ends. While attached, the first post
    /// after it (or a post already pending when it attaches) moves @p record off WaitState::Queued and
    /// unparks it through record.waiter, as a notify does: so a post between the loop's drain and its park
    /// is not lost. The scope's end detaches it and waits out a post still waking the record, so the record
    /// may end after the scope. The store's thread only, while the queue is open, one wait at a time
    /// (checked); the waiter is its wait environment's (IWaitEnvironment::waiter(), reconciliation item 16).
    /// @param record The wait's record, Queued, with its waiter set (checked); it outlives the scope.
    /// @return The scope the wait is attached for.
    [[nodiscard]] CompletionAttachment attach(isoline::runtime::WaitRecord& record) noexcept;

    /// Closes the queue at its store's end (reconciliation item 9): releases every record, posted or not,
    /// and their bytes, drops their works outside the lock, and turns every later post or release into
    /// nothing.
    /// Idempotent. The store's thread only, nothing attached (checked).
    void close() noexcept;

  private:
    friend class CompletionHandle;
    friend class CompletionAttachment;

    /// The slab's sentinel for "no free slot".
    static constexpr auto NoSlot = std::numeric_limits<uint32_t>::max();

    /// Posts @p handle's record (CompletionHandle::post()), which holds this queue alive for the call.
    /// @param handle A handle on a record of this queue: its own, as only the handle calls it.
    void post(CompletionHandle const& handle) noexcept;

    /// Releases @p handle's record (CompletionHandle::release()), which holds this queue alive for the call.
    /// @param handle A handle on a record of this queue: its own, as only the handle calls it.
    void release(CompletionHandle const& handle) noexcept;

    /// Detaches the attached wait (CompletionAttachment's end).
    void detach() noexcept;

    /// Wakes the attached wait, if any is still Queued, under the lock.
    void wakeLocked() noexcept;

    /// Unlinks @p record from the FIFO under the lock in O(1) (checked: it is posted). When it is the running
    /// drain's last record, that drain's last becomes the record before it: none when it was the head.
    void unlinkLocked(CompletionRecord& record) noexcept;

    std::shared_ptr<canonical::LiveBytesBudget> _budget; ///< What open records are charged to.
    /// The layer's one lock: guards everything below, but for the structure of _slab (not its records).
    mutable std::mutex _mutex;
    /// Every record, open or free. Its records are under the lock; its structure is not: only open() and
    /// close(), on the store's thread, read or change it, so that open() grows it outside the lock and
    /// nothing allocates under it (P12 D11). Everything else reaches a record through its address (a
    /// handle's, the FIFO's), never through the deque.
    std::deque<CompletionRecord> _slab {};
    uint32_t _freeHead = NoSlot;               ///< The first free slot.
    CompletionRecord* _head = nullptr;         ///< The FIFO's first posted record.
    CompletionRecord* _tail = nullptr;         ///< The FIFO's last posted record.
    CompletionRecord* _drainLast = nullptr;    ///< The last record the running drain runs; none when done.
    DrainState _drainState = DrainState::Idle; ///< Whether a drain runs.
    uint32_t _outstanding = 0;                 ///< The records not Free.
    isoline::runtime::WaitRecord* _attached = nullptr; ///< The parked wait a post wakes; none when null.
    QueueState _state = QueueState::Open;              ///< Closed once close() ran.
};

} // namespace isoline::component::runtime
