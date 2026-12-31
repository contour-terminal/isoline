// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/Threads.hpp>

namespace isoline::component::runtime
{

using canonical::Trap;

class InstanceTables;
class Waitable;
class WaitableSet;
class WaitableStore;

/// What an event reports (definitions.py's EventCode), by the value the guest reads.
enum class EventCode : uint8_t
{
    None = 0,
    Subtask = 1,
    StreamRead = 2,
    StreamWrite = 3,
    FutureRead = 4,
    FutureWrite = 5,
    TaskCancelled = 6,
};

/// An event as the guest receives it (definitions.py's EventTuple): its code, the waitable's handle
/// index, and a payload whose meaning the code gives.
struct Event
{
    EventCode code = EventCode::None; ///< What happened.
    uint32_t p1 = 0;                  ///< The waitable's handle index.
    uint32_t p2 = 0;                  ///< The payload: a subtask's state, a copy's result.

    /// Two events are equal when every member is.
    bool operator==(Event const&) const = default;
};

/// Makes a waitable's pending event when it is taken (definitions.py's pending_event closure), so the
/// event reads the state of that moment. A std::function, not a std::move_only_function, which Apple's
/// libc++ lacks.
using EventProducer = std::function<Event()>;

/// Whether a thread waits on a waitable synchronously (definitions.py's has_sync_waiter).
enum class SyncWaiter : uint8_t
{
    None,    ///< No thread does.
    Waiting, ///< A thread waits for its event, outside any waitable set.
};

/// Whether a call a debugger's client made at a stop began something, which goes with the call where that
/// fails (WaitableStore::abandonNew(), EndTable::abandonNewCopies()).
enum class WaitableAge : uint8_t
{
    New,  ///< It began since the store last kept what it had: a waitable was made, or an end's copy begun.
    Kept, ///< It was there before.
};

/// A pending waitable's place in its set's pending index: its join serial, which orders it, and itself.
using PendingKey = std::pair<uint64_t, Waitable*>;

/// Orders a set's pending index by join serial (D9: a set delivers in join order), counting what it
/// compares so that the hostile-input tests can bound the work of a set's operations.
struct PendingOrder
{
    uint64_t* comparisons = nullptr; ///< Incremented per comparison, unless null.

    /// Whether @p lhs joined before @p rhs.
    /// @param lhs A pending key.
    /// @param rhs Another.
    /// @return true when @p lhs's serial is the smaller.
    [[nodiscard]] bool operator()(PendingKey const& lhs, PendingKey const& rhs) const noexcept
    {
        if (comparisons != nullptr)
            ++*comparisons;
        return lhs.first < rhs.first;
    }
};

/// A set's pending members, in join order.
using PendingIndex = std::set<PendingKey, PendingOrder>;

/// The synchronous wait on a waitable (definitions.py's has_sync_waiter = True ... False): while it
/// lives, the waitable's syncWaiter() is SyncWaiter::Waiting. Waitable::beginSyncWait() makes it.
class SyncWaitScope
{
  public:
    SyncWaitScope(SyncWaitScope&& other) noexcept: _waitable { std::exchange(other._waitable, nullptr) } {}
    SyncWaitScope(SyncWaitScope const&) = delete;
    SyncWaitScope& operator=(SyncWaitScope const&) = delete;
    SyncWaitScope& operator=(SyncWaitScope&&) = delete;
    /// Ends the wait: the waitable has no sync waiter again.
    ~SyncWaitScope();

  private:
    friend class Waitable;
    explicit SyncWaitScope(Waitable& waitable) noexcept;

    Waitable* _waitable;
};

/// A thread's wait on a waitable set (definitions.py's num_waiting += 1 ... -= 1): while it lives, the
/// set counts one more waiter, and drop() traps. WaitableSet::beginWaiting() makes it.
class SetWaitScope
{
  public:
    SetWaitScope(SetWaitScope&& other) noexcept: _set { std::exchange(other._set, nullptr) } {}
    SetWaitScope(SetWaitScope const&) = delete;
    SetWaitScope& operator=(SetWaitScope const&) = delete;
    SetWaitScope& operator=(SetWaitScope&&) = delete;
    /// Ends the wait: the set counts one waiter less.
    ~SetWaitScope();

  private:
    friend class WaitableSet;
    explicit SetWaitScope(WaitableSet& set) noexcept;

    WaitableSet* _set;
};

/// Something a thread can wait on (definitions.py's Waitable): a subtask, or a stream or future end. It
/// holds at most one pending event, and belongs to at most one waitable set, which delivers its members'
/// events in the order they joined (D9).
///
/// Every operation is O(log n) in its set's members: a set keeps its members in an intrusive join-order
/// list and its pending members in an index keyed by join serial, whose node each waitable allocates once,
/// at its first join (which may throw std::bad_alloc), and keeps for its life, so that leaving, joining
/// again and becoming pending never allocate. The store's
/// WaitableStore owns a subtask, its EndTable an end of a stream or a future; a handle table names either by
/// pointer (WaitableEntry).
class Waitable
{
  public:
    Waitable(Waitable const&) = delete;
    Waitable& operator=(Waitable const&) = delete;
    Waitable(Waitable&&) = delete;
    Waitable& operator=(Waitable&&) = delete;
    /// Leaves its set, if it is in one (checked: no thread waits on it synchronously).
    virtual ~Waitable();

    /// Whether an event is pending (definitions.py's has_pending_event).
    /// @return true between a setPendingEvent() and the takePendingEvent() that delivers it.
    [[nodiscard]] bool hasPendingEvent() const noexcept { return static_cast<bool>(_pendingEvent); }

    /// Makes @p producer the pending event, replacing any pending one (set_pending_event); a waitable in a
    /// set becomes one of its pending members.
    /// @param producer Makes the event when it is taken (checked: not empty).
    void setPendingEvent(EventProducer producer) noexcept;

    /// Takes the pending event (get_pending_event): no event is pending afterwards, before the producer
    /// runs, so that it may set the next one.
    /// @return The event its producer makes. Precondition (checked): an event is pending.
    [[nodiscard]] Event takePendingEvent();

    /// Moves the waitable to @p set, at the end of its join order, leaving the set it was in (join);
    /// rejoining its own set moves it to the end too.
    /// @param set The set to join, or null to leave the one it is in. Precondition (checked): no thread
    ///        waits on it synchronously.
    /// @throws std::bad_alloc When its first join cannot allocate its pending-index node, which it keeps for
    ///         its life; it is in no set then.
    void join(WaitableSet* set);

    /// The set it is in (definitions.py's wset).
    /// @return It, or null.
    [[nodiscard]] WaitableSet* waitableSet() const noexcept { return _set; }

    /// Whether a thread waits on it synchronously.
    /// @return SyncWaiter::Waiting while a SyncWaitScope of it lives.
    [[nodiscard]] SyncWaiter syncWaiter() const noexcept { return _syncWaiter; }

    /// Starts a synchronous wait on it, the first half of wait_for_pending_event: the thread then waits
    /// until hasPendingEvent(), and takes the event before the scope ends.
    /// @return The wait, for as long as it lives; or WaitableSyncAndAsync while the waitable is in a set
    ///         (Wasmtime's trap_if_in_waitable_set). Precondition (checked): no thread waits on it already.
    /// @throws std::bad_alloc When the trap's message cannot be stored.
    [[nodiscard]] std::expected<SyncWaitScope, Trap> beginSyncWait();

    /// definitions.py's wait_for_pending_event, then get_pending_event: @p current waits synchronously
    /// until an event is pending, and takes it. It always suspends, even when one is pending already (D9).
    /// @param current The thread that runs now (checked).
    /// @return The event; WaitableSyncAndAsync while the waitable is in a set, without suspending; or Unwound
    ///         when its store unwinds the thread. No sync waiter is left either way.
    /// @throws std::bad_alloc When a trap's message cannot be stored.
    [[nodiscard]] std::expected<Event, Trap> waitForPendingEvent(Thread& current);

    /// Waitable.drop: leaves its set. Precondition (checked): no thread waits on it synchronously.
    void drop() noexcept;

    /// Ends what it waits for, as nobody will take it: the call that made it failed at a debugger's stop
    /// (WaitableStore::abandonNew()). It leaves its set. Precondition (checked): no thread waits on it
    /// synchronously.
    virtual void abandon() noexcept { drop(); }

  protected:
    /// Whether it is new, or its copy for an end.
    [[nodiscard]] WaitableAge age() const noexcept { return _age; }

    /// Says whether it is.
    void setAge(WaitableAge age) noexcept { _age = age; }

    /// A waitable in no set, with no pending event. It allocates nothing: a synchronous call's Subtask, which
    /// never joins a set, lives on the caller's stack for free.
    Waitable() noexcept;

  private:
    friend class SyncWaitScope;
    friend class WaitableSet;
    friend class WaitableStore;

    /// Leaves its set's join-order list and pending index (checked: it is in a set).
    void leave() noexcept;

    EventProducer _pendingEvent {};
    WaitableSet* _set = nullptr;
    Waitable* _previous = nullptr; ///< The member that joined its set before it.
    Waitable* _next = nullptr;     ///< The member that joined its set after it.
    uint64_t _serial = 0;          ///< Its join serial in its set.
    /// Its pending-index node, made on its first join and held here while it is in no set's index, so that
    /// entering one again never allocates.
    PendingIndex::node_type _node {};
    SyncWaiter _syncWaiter = SyncWaiter::None;
    WaitableAge _age = WaitableAge::New;
    std::size_t _storeSlot = 0; ///< Its place in its WaitableStore.
};

/// A set of waitables a thread waits on together (definitions.py's WaitableSet), delivering its
/// members' events in join order (D9: the reference shuffles them unless DETERMINISTIC_PROFILE).
class WaitableSet
{
  public:
    /// A set with no members and no waiters.
    WaitableSet() noexcept;

    WaitableSet(WaitableSet const&) = delete;
    WaitableSet& operator=(WaitableSet const&) = delete;
    WaitableSet(WaitableSet&&) = delete;
    WaitableSet& operator=(WaitableSet&&) = delete;
    /// Detaches every member, which then belongs to no set (checked: no thread waits on it).
    ~WaitableSet();

    /// Whether a member has a pending event (has_pending_event).
    /// @return true when the pending index is not empty.
    [[nodiscard]] bool hasPendingEvent() const noexcept { return !_pending.empty(); }

    /// Takes the pending event of the member that joined first (get_pending_event, D9).
    /// @return Its event. Precondition (checked): a member has one.
    [[nodiscard]] Event takePendingEvent();

    /// waitable-set.poll's answer: the first pending event in join order, or none.
    /// @return It, or Event{} (NONE, 0, 0) when no member has one.
    [[nodiscard]] Event poll();

    /// Starts a thread's wait on the set (num_waiting += 1); the thread then waits until
    /// hasPendingEvent(), and takes the event before the scope ends.
    /// @return The wait, for as long as it lives.
    [[nodiscard]] SetWaitScope beginWaiting() noexcept;

    /// definitions.py's WaitableSet.wait (`waitable-set.wait`): @p current waits, counted as a waiter, until
    /// a member has an event pending, and takes the first in join order. With one pending already it takes
    /// it at once, without suspending, as Wasmtime 51 does and the reference may (D9's one early return;
    /// the reference suite's async/big-interleaving-test asserts it). A built-in,
    /// it blocks not cancellable: a cancellation of its task neither ends the wait nor is delivered by it
    /// (Wasmtime's waitable-set.wait filters Cancelled out too); only a callback's WAIT is cancellable.
    /// @param current The thread that runs now (checked).
    /// @return The event; or Unwound when its store unwinds the thread, no longer counted.
    /// @throws std::bad_alloc When a trap's message cannot be stored.
    [[nodiscard]] std::expected<Event, Trap> wait(Thread& current);

    /// waitable-set.drop's checks (definitions.py's WaitableSet.drop): a set with members or waiters is not
    /// dropped. Wasmtime 51 checks only the waiters (docs/conformance.md).
    /// @return Nothing; or DropSetWithMembers while a waitable is in it, else DropSetWithWaiters while a
    ///         thread waits on it.
    /// @throws std::bad_alloc When the trap's message cannot be stored.
    [[nodiscard]] std::expected<void, Trap> drop() const;

    /// The threads waiting on it (num_waiting).
    /// @return How many SetWaitScopes of it live.
    [[nodiscard]] uint32_t waiting() const noexcept { return _waiting; }

    /// Its members.
    /// @return How many waitables are in it.
    [[nodiscard]] std::size_t members() const noexcept { return _members; }

    /// The comparisons its pending index has made: a measure of its work, which the hostile-input tests
    /// bound (O(log n) per operation).
    /// @return Their count since it was made.
    [[nodiscard]] uint64_t comparisons() const noexcept { return _comparisons; }

  private:
    friend class SetWaitScope;
    friend class Waitable;
    friend class WaitableStore;

    Waitable* _first = nullptr; ///< The member that joined first.
    Waitable* _last = nullptr;  ///< The member that joined last.
    std::size_t _members = 0;
    uint64_t _nextSerial = 0;
    uint64_t _comparisons = 0;
    uint32_t _waiting = 0;
    WaitableAge _age = WaitableAge::New;
    std::size_t _storeSlot = 0; ///< Its place in its WaitableStore.
    PendingIndex _pending;
};

/// A call a component instance makes out of itself (definitions.py's Subtask): the borrows it lifts lend the
/// caller's handles until its resolution is delivered. A synchronous call's lives on the caller's stack and
/// allocates nothing unless it lends; an asynchronous call's is a WaitableStore's, and its handle the
/// caller's.
class Subtask: public Waitable
{
  public:
    /// Where the call is, as `subtask` events report it (the values are the ABI's).
    enum class State : uint8_t
    {
        Starting = 0,                ///< Lifting its arguments.
        Started = 1,                 ///< In the callee.
        Returned = 2,                ///< Returned.
        CancelledBeforeStarted = 3,  ///< Cancelled before the callee started.
        CancelledBeforeReturned = 4, ///< Cancelled before the callee returned.
    };

    /// A subtask that is starting, lending nothing.
    Subtask() noexcept = default;

    Subtask(Subtask const&) = delete;
    Subtask& operator=(Subtask const&) = delete;
    Subtask(Subtask&&) = delete;
    Subtask& operator=(Subtask&&) = delete;
    ~Subtask() override = default;

    /// @return Where the call is.
    [[nodiscard]] State state() const noexcept { return _state; }

    /// Marks the callee started. Precondition (checked): it is starting.
    void markStarted() noexcept;

    /// @return Whether it returned or was cancelled.
    [[nodiscard]] bool resolved() const noexcept { return _state >= State::Returned; }

    /// @return Whether deliverResolve() ran.
    [[nodiscard]] bool resolveDelivered() const noexcept { return _delivery == Delivery::Delivered; }

    /// The handle that cancels the callee's call (definitions.py's on_cancel), once the call made one.
    /// @return It; nullopt before bindCancel().
    [[nodiscard]] std::optional<CancelHandle> onCancel() const noexcept { return _onCancel; }

    /// Keeps the handle that cancels the callee's call, once (checked).
    /// @param handle The callee's.
    void bindCancel(CancelHandle handle) noexcept;

    /// @return Whether `subtask.cancel` asked to cancel it (definitions.py's cancellation_requested).
    [[nodiscard]] bool cancellationRequested() const noexcept
    {
        return _cancellation == Cancellation::Requested;
    }

    /// Records that `subtask.cancel` asked to cancel it.
    void markCancellationRequested() noexcept { _cancellation = Cancellation::Requested; }

    /// definitions.py's add_lender: lends the handle at @p lender to the call, charging the store's handle
    /// budget (one lend each, so no handle's lendCount overflows).
    /// @param instances The store's instances.
    /// @param lender A resource handle's place (checked: it holds one).
    /// @return Nothing; or Handles when the budget is at its limit, nothing lent.
    /// @throws std::bad_alloc When the lender cannot be stored; nothing lent.
    [[nodiscard]] std::expected<void, Trap> addLender(InstanceTables& instances, Lender lender);

    /// The handles it borrows, in the order lent.
    /// @return Them.
    [[nodiscard]] std::span<Lender const> lenders() const noexcept { return _lenders; }

    /// definitions.py's Subtask.resolve: the callee returned or was cancelled.
    /// @param state Returned or one of the cancelled states (checked), once (checked).
    /// @param flatResults The flat results an asynchronous caller reads at delivery; none for a synchronous
    ///        call, which lowers them itself, and nothing is allocated then.
    /// @throws std::bad_alloc When the results cannot be stored; it is unresolved then.
    void resolve(State state, std::span<isoline::api::Value const> flatResults);

    /// The flat results resolve() kept.
    /// @return Them.
    [[nodiscard]] std::span<isoline::api::Value const> flatResults() const noexcept { return _flatResults; }

    /// definitions.py's deliver_resolve: every lend ends, each handle re-found by its place, and the budget
    /// released. Idempotent; a call that ends in a trap before it resolved ends its lends too.
    /// @param instances The store's instances.
    void deliverResolve(InstanceTables& instances) noexcept;

  private:
    /// Whether its resolution was delivered.
    enum class Delivery : uint8_t
    {
        Pending,   ///< Not yet.
        Delivered, ///< deliverResolve() ran.
    };

    /// Whether `subtask.cancel` asked to cancel it.
    enum class Cancellation : uint8_t
    {
        None,      ///< Not asked.
        Requested, ///< Asked.
    };

    State _state = State::Starting;
    Delivery _delivery = Delivery::Pending;
    Cancellation _cancellation = Cancellation::None;
    std::optional<CancelHandle> _onCancel {};         ///< The callee's cancel handle, once bound.
    std::vector<Lender> _lenders {};                  ///< The handles it borrows.
    std::vector<isoline::api::Value> _flatResults {}; ///< resolve()'s results.
};

/// The most host bytes a waitable or a waitable set takes beside its own size, the only part of it that
/// WaitableStore charges: its node in a set's index (or the index's own, where the standard library allocates
/// one), its slot in the store, thrice while the slots grow, what its event's producer captured, a subtask's
/// flat result, and the allocator's headers of these. Each has one handle at most.
inline constexpr auto UnchargedWaitableBytes =
    uint64_t { sizeof(PendingKey) + (4 * sizeof(void*)) + (3 * (sizeof(void*) + sizeof(uint64_t)))
               + (4 * sizeof(void*)) + sizeof(isoline::api::Value) + (4 * std::size_t { 16 }) };

/// The waitables and waitable sets of one ComponentStore: it owns each, from create() to destroy() or its
/// own end, and charges each one's bytes to the store's live value bytes before it is allocated
/// (ComponentLimits::maxLiveValueBytes), so no guest makes the host hold more of them than the cap allows.
/// Destroying is O(1). Not thread-safe: one store runs one call at a time.
class WaitableStore
{
  public:
    /// A store holding nothing.
    /// @param budget The store's live value bytes; it outlives the store.
    explicit WaitableStore(canonical::LiveBytesBudget& budget) noexcept: _budget { &budget } {}

    WaitableStore(WaitableStore const&) = delete;
    WaitableStore& operator=(WaitableStore const&) = delete;
    WaitableStore(WaitableStore&&) = delete;
    WaitableStore& operator=(WaitableStore&&) = delete;
    /// Destroys every waitable, then every set, releasing their bytes (destroyAll()).
    ~WaitableStore();

    /// Destroys every waitable, then every set, releasing their bytes: a store's end, or a locked-down
    /// store's records once its threads unwound (D13). Precondition (checked): no thread waits on any.
    void destroyAll() noexcept;

    /// Makes a waitable of type @p T, charging sizeof(T) first.
    /// @param args What T's constructor takes.
    /// @return It, owned by the store until destroy(); or LiveValueBytes when the budget has no room for
    ///         it, nothing allocated.
    /// @throws std::bad_alloc When it cannot be allocated; nothing stays charged.
    template <typename T, typename... Args>
    [[nodiscard]] std::expected<std::reference_wrapper<T>, Trap> create(Args&&... args)
    {
        static_assert(std::is_base_of_v<Waitable, T>, "WaitableStore makes waitables only");
        reserveWaitableSlot();
        if (auto charged = charge(sizeof(T)); !charged)
            return std::unexpected { std::move(charged.error()) };
        auto made = std::unique_ptr<T> {};
        try
        {
            made = std::make_unique<T>(std::forward<Args>(args)...);
        }
        catch (...)
        {
            // uncovered-begin(host-memory)
            _budget->release(sizeof(T));
            throw;
        }
        // uncovered-end(host-memory)
        auto& waitable = *made;
        adopt(std::move(made), sizeof(T));
        return std::ref(waitable);
    }

    /// Makes a waitable set, charging sizeof(WaitableSet) first.
    /// @return It, owned by the store until destroy(); or LiveValueBytes, nothing allocated.
    /// @throws std::bad_alloc When it cannot be allocated; nothing stays charged.
    [[nodiscard]] std::expected<std::reference_wrapper<WaitableSet>, Trap> createSet();

    /// Destroys @p waitable, which leaves its set, and releases its bytes.
    /// @param waitable One this store made and has not destroyed (checked).
    void destroy(Waitable& waitable) noexcept;

    /// Destroys @p set, whose members then belong to no set, and releases its bytes.
    /// @param set One this store made and has not destroyed (checked).
    void destroy(WaitableSet& set) noexcept;

    /// Counts everything it holds as WaitableAge::Kept: as a call begins that a debugger's client makes
    /// at a stop. O(its waitables and sets).
    void keepAll() noexcept;

    /// Abandons what was made since keepAll(), by a call that failed at a debugger's stop: each new waitable
    /// (Waitable::abandon()), and each new set, whose members, ends among them, leave it. All stay where the
    /// guest's handle tables name them. Precondition (checked): no thread waits on a new one.
    void abandonNew() noexcept;

    /// The waitables it holds.
    /// @return Their count.
    [[nodiscard]] std::size_t waitables() const noexcept { return _waitables.size(); }

    /// The waitable sets it holds.
    /// @return Their count.
    [[nodiscard]] std::size_t sets() const noexcept { return _sets.size(); }

  private:
    /// A waitable the store owns, and the bytes it charged for it.
    struct OwnedWaitable
    {
        std::unique_ptr<Waitable> waitable; ///< It.
        uint64_t bytes = 0;                 ///< What it charged.
    };

    /// Charges @p bytes to the budget.
    /// @return Nothing, or LiveValueBytes; a refused charge changes nothing.
    [[nodiscard]] std::expected<void, Trap> charge(uint64_t bytes);

    /// Makes room for one more waitable, growing the slots geometrically.
    /// @throws std::bad_alloc When they cannot grow; nothing changes.
    void reserveWaitableSlot();

    /// Takes ownership of @p waitable, which charged @p bytes; a slot is reserved (checked).
    void adopt(std::unique_ptr<Waitable> waitable, uint64_t bytes) noexcept;

    canonical::LiveBytesBudget* _budget;
    std::vector<OwnedWaitable> _waitables {};
    std::vector<std::unique_ptr<WaitableSet>> _sets {};
};

} // namespace isoline::component::runtime
