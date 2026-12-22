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
#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/runtime/Waiting.hpp>

namespace isoline::component::runtime
{

class ComponentStore;
class CompletionQueue;

/// The live value bytes each outstanding host call's record is charged (CompletionRecord), whatever its size,
/// so that the store's maxLiveValueBytes caps the host calls a guest can keep waiting at once.
inline constexpr uint64_t HostCallBytes = 512;

/// What a completion does once drained: run on the store's thread by CompletionQueue::drain(), once per
/// drain its record was posted for.
///
/// Its lifetime protects what complete() reads, not its record's: a release from another thread does not wait
/// out a complete() whose record the running drain popped already (CompletionHandle::release()). The drain
/// holds the work until complete() returns, so what complete() reads is the work's own, or held by it. A host
/// that releases the record and then frees something complete() reads by reference frees it too early.
///
/// A work ends on whichever thread drops its last reference: the store's (a release, a drain or close()), or
/// a host thread that released it or held one, which may be after the store is gone. Its destructor may
/// therefore do only what any thread may, at any time: post and release through handles, which do nothing
/// once the queue is closed or gone, and give back bytes to a LiveBytesBudget it shares. It never opens,
/// drains or attaches, which are the store's thread's alone, and reaches neither the store nor anything the
/// store owns.
class ICompletionWork
{
  public:
    virtual ~ICompletionWork() = default;

    /// Runs the completion on the store's thread. It may open, post and release records of the same queue,
    /// its own included; a record it posts runs in the next drain. It may call into the store: an event loop
    /// under such a call drains the queue in turn, so a record posted again by then runs inside this one.
    /// Such a loop also waits for as long as a record is outstanding: so a work whose record nobody posts
    /// again releases it before it calls into the store, or a call that can never return parks, rather than
    /// deadlock.
    /// @param store The store whose queue drained it.
    /// @return Nothing; or the trap or host failure it ended in, which is the running loop's: it ends the
    ///         entry the loop is of, and locks the store down, as a thread's does.
    [[nodiscard]] virtual std::expected<void, CallError> complete(ComponentStore& store) noexcept = 0;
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

/// One outstanding host call's (or host end's) record (the plan's HostCallRecord): the intrusive node a
/// completion posts, and what draining it does. Preallocated in its queue's slab when the call starts, so
/// that post() never allocates; charged HostCallBytes to the store's live value bytes while open. Its
/// address is stable until close() (the slab is a deque that only grows until then), and a released record is
/// reused. Every access goes through its address, never through the slab, so that only open() and close()
/// touch the slab's structure. Its fields change only under its queue's lock, but for a new record's slot,
/// which open() sets before any handle reaches it.
struct CompletionRecord
{
    CompletionRecord* next = nullptr;              ///< The record posted after it, while Posted.
    CompletionRecord* previous = nullptr;          ///< The record posted before it, while Posted.
    std::shared_ptr<ICompletionWork> work {};      ///< What a drain runs; null while Free.
    uint64_t generation = 0;                       ///< Bumped at each release, so a stale handle misses.
    uint64_t sequence = 0;                         ///< Its post's number, while Posted: grows along the FIFO.
    CompletionState state = CompletionState::Free; ///< Where it stands.
    uint32_t slot = 0;                             ///< Its index in the slab.
    uint32_t nextFree = 0;                         ///< The next free slot, while Free.
};

static_assert(sizeof(CompletionRecord) <= HostCallBytes,
              "HostCallBytes charges at least a record's own size");

/// A weak handle on one open record of a CompletionQueue: what a host completion holds, and posts and
/// releases through, from any thread. Copyable. It neither keeps the store alive nor the record open: a post
/// or a release through it after the store is gone (its queue closed or destroyed) does nothing, and so
/// does either after the record was released.
class CompletionHandle
{
  public:
    /// Posts the record, from any thread: links it at its queue's FIFO's end, unless it is posted already (a
    /// post is idempotent until drained), released, or its queue closed or gone; and wakes the attached wait.
    /// Never allocates.
    void post() const noexcept;

    /// Releases the record and its bytes, from any thread: it is no longer outstanding, no later drain runs
    /// it, and a post or a release through any handle on it does nothing. A posted record leaves the FIFO
    /// unrun, in O(1). Wakes the attached wait, which looks again at what is outstanding. The work's last
    /// reference may be dropped here (ICompletionWork's thread rule).
    ///
    /// From another thread than the store's, it does not wait out a running drain: when that drain popped the
    /// record already, its work's complete() may still run, or begin, after this returned. The work's own
    /// lifetime protects what complete() reads (ICompletionWork). It cannot wait: complete() may itself
    /// release, or wait for the thread that does.
    ///
    /// Nothing when the record was released already, as for a post, its slot reused or not: a record may have
    /// two owners that release it, on two threads (a task's end and its host work's), and whichever comes
    /// second does nothing. Nothing too once its queue is closed or gone, which released every record: so a
    /// work's end, or an owner that outlives the store, may release what it holds.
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

/// The atomic waits suspended on a store's fibers (WaitPolicy::Suspend), as a loop that parks sees them: what
/// a notify from any OS thread, an interrupt or a deadline may end without the host, so that the loop parks
/// for them as for an outstanding completion, until the earliest of their deadlines.
struct SuspendedWaits
{
    uint32_t count = 0; ///< The waits suspended; 0 for none.
    /// The earliest finite deadline among them, on the clock of the store's wait environment;
    /// MonotonicForever when none has one.
    isoline::runtime::MonotonicTime earliestDeadline = isoline::runtime::MonotonicForever;
};

/// The host's completions as a store's loops see them (P12 D10, D12): what they run between threads, and what
/// they wait for when no thread is ready. A seam of the Scheduler: a ComponentStore's queue and its waiter,
/// or a test's.
class IHostCompletions
{
  public:
    virtual ~IHostCompletions() = default;

    /// Runs what was posted (CompletionQueue::drain()).
    /// @return Nothing; or why the loop may not go on: a work's failure, an interrupt, works nested past the
    ///         stack's cap (CallStackExhausted), or a store that a work left locked down, its failure
    ///         swallowed.
    [[nodiscard]] virtual std::expected<void, CallError> drain() = 0;

    /// The host calls and ends a completion may still arrive for, read after a drain.
    /// @return Their count.
    [[nodiscard]] virtual uint32_t outstanding() const noexcept = 0;

    /// The host calls made from @p instance's side that a completion may still arrive for, read after a
    /// drain: what alone can make one of its threads ready.
    /// @param instance The instance.
    /// @return Their count.
    [[nodiscard]] virtual uint32_t outstandingOf(uint32_t instance) const noexcept = 0;

    /// Parks the store's thread until a completion is posted or released (at once when one was, or with
    /// nothing outstanding and no wait suspended), a suspended wait is woken (wake()), the earliest deadline
    /// of
    /// @p suspended passes, or the store is interrupted. It may return spuriously: the loop drains, and reads
    /// outstanding() and the suspended waits again.
    /// @param suspended The atomic waits suspended on the store's fibers, which it parks for too.
    /// @return Nothing; or Interrupted.
    [[nodiscard]] virtual std::expected<void, CallError> wait(SuspendedWaits const& suspended) = 0;

    /// The time now on the clock wait()'s deadlines are measured on (SuspendedWaits::earliestDeadline): what
    /// a loop with a deadline of its own reads (Scheduler::runUntil()).
    /// @return The time.
    [[nodiscard]] virtual isoline::runtime::MonotonicTime now() const noexcept = 0;

    /// Ends the park of wait(), from any OS thread, or makes the next wait() return at once when none parks:
    /// what a notify of an atomic wait suspended on a fiber calls (FiberWaiter::unpark()), under the lock of
    /// its stripe. Allocates nothing; it may take the completions' own lock, after the stripe's.
    virtual void wake() noexcept = 0;

  protected:
    IHostCompletions() = default;
    IHostCompletions(IHostCompletions const&) = default;
    IHostCompletions& operator=(IHostCompletions const&) = default;
    IHostCompletions(IHostCompletions&&) = default;
    IHostCompletions& operator=(IHostCompletions&&) = default;
};

/// What tells an embedder that a store's loop has something new to look at (the P17b amendment's store
/// waker): a completion posted for it, a record released, or a wake of a fiber-suspended atomic wait. So an
/// embedder that drives the store from its own event loop (ComponentStore::tick()) turns it when there is
/// work, instead of polling. It is a hint: it may come spuriously, on any thread, the store's own included,
/// and several may come for one turn. A post, release or wake that finds the store's completion queue closed
/// calls it no more, and the interrupter never calls it.
class IStoreWaker
{
  public:
    virtual ~IStoreWaker() = default;

    /// The store's loop has something new to look at. Called outside every lock of the store; it must not
    /// block, nor call into the store.
    virtual void wake() noexcept = 0;

  protected:
    IStoreWaker() = default;
    IStoreWaker(IStoreWaker const&) = default;
    IStoreWaker& operator=(IStoreWaker const&) = default;
    IStoreWaker(IStoreWaker&&) = default;
    IStoreWaker& operator=(IStoreWaker&&) = default;
};

/// What else than a completion may end a loop's park on a CompletionQueue (CompletionQueue::attach()).
enum class LoopWakes : uint8_t
{
    CompletionsOnly, ///< Only a post or a release: with nothing outstanding, it does not park.
    AlsoWake, ///< A wake() too (an atomic wait suspended on a fiber): it parks with nothing outstanding.
};

/// Whether a CompletionQueue holds a wake() that found no wait attached.
enum class WakePending : uint8_t
{
    No,  ///< None: the next attach() parks, if nothing else ends it.
    Yes, ///< One: the next attach() is woken at once.
};

/// The attachment of a parked wait to a CompletionQueue (CompletionQueue::attach()): detaches it when it
/// ends, on every exit of the wait, so that no post or release reads the wait's record once the scope is
/// gone.
class [[nodiscard]] CompletionAttachment
{
  public:
    CompletionAttachment(CompletionAttachment const&) = delete;
    CompletionAttachment& operator=(CompletionAttachment const&) = delete;
    CompletionAttachment(CompletionAttachment&&) = delete;
    CompletionAttachment& operator=(CompletionAttachment&&) = delete;
    /// Detaches the wait, waiting out a post or a release still waking its record.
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
/// The lock order is the queue's lock, then the attached waiter's own (IAtomicWaiter): a post or a release
/// unparks under the queue's lock, as a notify unparks under its stripe's. No thread_local, no cached thread
/// identity (P12 D7). Owned through a std::shared_ptr only (create()).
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

    /// An empty, open queue that tells @p waker of each post, each release and each wake() (IStoreWaker),
    /// until it closes.
    /// @param budget The store's live value bytes, which each open record is charged HostCallBytes of.
    /// @param waker The embedder's waker, which the queue holds until it is destroyed; none when null.
    /// @return It, shared, so that its handles can hold it weakly.
    /// @throws std::bad_alloc When it cannot be allocated.
    [[nodiscard]] static std::shared_ptr<CompletionQueue> create(
        std::shared_ptr<canonical::LiveBytesBudget> budget, std::shared_ptr<IStoreWaker> waker);

    /// For create() only.
    /// @throws std::bad_alloc When the slab's first block cannot be allocated: some standard libraries'
    ///         deques (libstdc++'s) allocate one when empty.
    CompletionQueue(Key /*key*/,
                    std::shared_ptr<canonical::LiveBytesBudget> budget,
                    std::shared_ptr<IStoreWaker> waker);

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
    /// stops at the last post there was then, so a record posted meanwhile (a work's own included) waits for
    /// the next drain. A drained record is open again: a later post links it anew. The lock is not held while
    /// a work runs.
    ///
    /// The order: of two posts, the earlier's work begins first, and each post's work runs once.
    ///
    /// A work may call into the store, whose loops drain again: whether an export loops is its guest's
    /// choice, so it is no contract a work could keep. The inner drain runs what is posted by then, the outer
    /// one's rest included, which then finds nothing left of its own: so a call under a work never waits for
    /// a posted completion that only the frames below it would run. The drains need not end in reverse order
    /// either: a work on a fiber may block, its drain suspended with it. What ends such nesting is the
    /// stack's cap on invocations, of which the loops count each drain as one (StoreCompletions::drain()).
    ///
    /// It ends early at the first work that fails, at an interrupt, and at a store that is locked down (a
    /// work may have swallowed the trap that did it): the rest stays posted, never run, until the store
    /// releases it.
    /// @param store The store the queue is the completions of, handed to each work.
    /// @return How many works ran; or the failure of the one it ended at; or Interrupted.
    [[nodiscard]] std::expected<std::size_t, CallError> drain(ComponentStore& store) noexcept;

    /// The records open or posted: the calls and host ends a completion may still arrive for.
    /// @return Their count.
    [[nodiscard]] uint32_t outstanding() const noexcept;

    /// Whether a drain would find a record to run.
    /// @return Whether one is posted.
    [[nodiscard]] bool hasPosted() const noexcept;

    /// Attaches the parked wait a post or a release wakes, until the returned scope ends. While attached, the
    /// first of either moves @p record off WaitState::Queued and unparks it through record.waiter, as a
    /// notify does. Attached with a post pending, or with nothing outstanding, the record is Notified at
    /// once: so a post or the last release between the loop's drain and its park is not lost, and no wait
    /// parks for a completion that cannot come. A woken loop drains, and looks at outstanding() again. The
    /// scope's end detaches the wait and waits out a post or a release still waking the record, so the record
    /// may end after the scope. The store's thread only, while the queue is open, one wait at a time
    /// (checked); the waiter is its wait environment's (IWaitEnvironment::waiter(), reconciliation item 16).
    /// @param record The wait's record, Queued, with its waiter set (checked); it outlives the scope.
    /// @return The scope the wait is attached for.
    [[nodiscard]] CompletionAttachment attach(isoline::runtime::WaitRecord& record) noexcept;

    /// attach(), for a loop that parks for what @p wakes says: with LoopWakes::AlsoWake, a wake() may end
    /// the park too, so the record is not Notified at once for nothing outstanding; a wake() that landed
    /// since the last attach still is, as a post that landed before is.
    /// @param record The wait's record, as attach()'s.
    /// @param wakes What else than a completion may end the park.
    /// @return The scope the wait is attached for.
    [[nodiscard]] CompletionAttachment attach(isoline::runtime::WaitRecord& record, LoopWakes wakes) noexcept;

    /// Wakes the attached wait, from any OS thread, without a record of its own: what an atomic wait
    /// suspended on a fiber is notified through (IHostCompletions::wake()). With no wait attached, the next
    /// attach() is woken at once, so that a wake between the loop's look at its threads and its park is not
    /// lost. Allocates nothing; nothing once the queue is closed.
    void wake() noexcept;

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

    /// Tells the embedder's waker, if any: outside the lock, after a post, a release or a wake that found
    /// the queue open.
    void wakeEmbedder() const noexcept;

    /// Unlinks @p record from the FIFO under the lock in O(1) (checked: it is posted).
    void unlinkLocked(CompletionRecord& record) noexcept;

    std::shared_ptr<canonical::LiveBytesBudget> _budget; ///< What open records are charged to.
    /// Told of each post, release and wake, outside the lock, until the queue closes; none when null. Held
    /// for the queue's life, so that a post that holds the queue alive (CompletionHandle) reaches it.
    std::shared_ptr<IStoreWaker> _waker;
    /// The layer's one lock: guards everything below, but for the structure of _slab (not its records).
    mutable std::mutex _mutex;
    /// Every record, open or free. Its records are under the lock; its structure is not: only open() and
    /// close(), on the store's thread, read or change it, so that open() grows it outside the lock and
    /// nothing allocates under it (P12 D11). Everything else reaches a record through its address (a
    /// handle's, the FIFO's), never through the deque.
    std::deque<CompletionRecord> _slab {};
    uint32_t _freeHead = NoSlot;                       ///< The first free slot.
    CompletionRecord* _head = nullptr;                 ///< The FIFO's first posted record.
    CompletionRecord* _tail = nullptr;                 ///< The FIFO's last posted record.
    uint64_t _posts = 0;                               ///< The posts so far: the sequence of the last.
    uint32_t _outstanding = 0;                         ///< The records not Free.
    isoline::runtime::WaitRecord* _attached = nullptr; ///< The parked wait to wake; none when null.
    QueueState _state = QueueState::Open;              ///< Closed once close() ran.
    WakePending _wakePending = WakePending::No;        ///< A wake() no attached wait took yet.
};

} // namespace isoline::component::runtime
