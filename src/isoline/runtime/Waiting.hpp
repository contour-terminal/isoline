// SPDX-License-Identifier: Apache-2.0
#pragma once

// How a wait parks its thread and measures its deadline (D7): through one injected seam, IWaitEnvironment,
// which pairs a waiter with the clock it measures deadlines on, so that the two cannot be mismatched. The
// library never parks but through an IAtomicWaiter and never reads a clock but through an IMonotonicClock.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>

#include <isoline/binary/Opcode.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/InterruptWake.hpp>

namespace isoline::runtime
{

/// How a wait that did not trap ended: the rows of WaitOutcomeTable, whose result codes are the Wasm ones.
enum class WaitOutcome : uint8_t
{
    Woken,    ///< A notify woke it: 0.
    NotEqual, ///< The value read was not the one expected, so it never parked: 1.
    TimedOut, ///< Its timeout passed first: 2.
};

/// The last WaitOutcome enumerator, for checking WaitOutcomeTable's size.
inline constexpr auto LastWaitOutcome = WaitOutcome::TimedOut;

/// One wait outcome: the i32 memory.atomic.wait32 and wait64 push for it, and its spec name.
struct WaitOutcomeRow
{
    WaitOutcome outcome;   ///< The outcome.
    uint32_t resultCode;   ///< What the wait instruction pushes.
    std::string_view name; ///< The threads proposal's name for it.
};

/// Every wait outcome, one row each, in WaitOutcome order.
inline constexpr auto WaitOutcomeTable = std::to_array<WaitOutcomeRow>({
    { .outcome = WaitOutcome::Woken, .resultCode = 0, .name = "ok" },
    { .outcome = WaitOutcome::NotEqual, .resultCode = 1, .name = "not-equal" },
    { .outcome = WaitOutcome::TimedOut, .resultCode = 2, .name = "timed-out" },
});

static_assert(meta::firstMisplacedRow<LastWaitOutcome>(WaitOutcomeTable, &WaitOutcomeRow::outcome)
                  == meta::NoMisplacedRow,
              "WaitOutcomeTable must hold one row per WaitOutcome, at the index of its enumerator");

/// What a wait instruction pushes for @p outcome.
/// @param outcome How the wait ended.
/// @return Its row's result code: 0, 1 or 2.
[[nodiscard]] constexpr uint32_t waitResultCode(WaitOutcome outcome) noexcept
{
    return WaitOutcomeTable[static_cast<std::size_t>(outcome)].resultCode;
}

/// The poll an atomic instruction takes (D7 step 2): PollSite::AtomicWait for memory.atomic.wait32 and
/// wait64, the only poll they take, and PollSite::Atomic for every other threads instruction, notify and
/// fence included.
/// @param opcode A threads instruction.
/// @return The site it polls at.
[[nodiscard]] constexpr PollSite atomicPollSite(binary::Opcode opcode) noexcept
{
    auto const isWait =
        opcode == binary::Opcode::MemoryAtomicWait32 || opcode == binary::Opcode::MemoryAtomicWait64;
    return isWait ? PollSite::AtomicWait : PollSite::Atomic;
}

/// Where a wait's record stands (WaitRecord::state).
enum class WaitState : uint8_t
{
    Queued, ///< In its stripe's list (or attached to a completion queue): a notify (or a post or a release of
            ///< a completion) may wake it.
    Waking, ///< A notify (or a post or a release) is waking its waiter, under the stripe's (or queue's) lock:
            ///< it still reads it.
    Notified, ///< A notify (or a post or a release) woke it, and no longer reads it: the wait may return.
    Removed,  ///< The wait dequeued it itself, timed out or interrupted.
};

/// A point on a monotonic clock, in nanoseconds since an epoch of the clock's own.
struct MonotonicTime
{
    uint64_t nanoseconds = 0; ///< Since the clock's epoch.

    auto operator<=>(MonotonicTime const&) const = default;
};

/// The deadline of a wait that never times out.
inline constexpr auto MonotonicForever = MonotonicTime { std::numeric_limits<uint64_t>::max() };

/// A wait's deadline: @p now plus @p timeoutNanoseconds, saturating at MonotonicForever.
/// @param now The clock's reading when the wait began.
/// @param timeoutNanoseconds The wait's i64 timeout; negative waits forever.
/// @return MonotonicForever for a negative timeout or a sum past it, else the sum.
[[nodiscard]] constexpr MonotonicTime waitDeadline(MonotonicTime now, int64_t timeoutNanoseconds) noexcept
{
    if (timeoutNanoseconds < 0)
        return MonotonicForever;
    auto const timeout = static_cast<uint64_t>(timeoutNanoseconds);
    if (timeout >= MonotonicForever.nanoseconds - now.nanoseconds)
        return MonotonicForever;
    return MonotonicTime { now.nanoseconds + timeout };
}

/// When a parked wait gives up, and the clock's reading that deadline was computed from: the reading a
/// waiter's first check measures against, so that a wait reads its clock once before it parks, and not at all
/// when it never times out.
struct ParkDeadline
{
    MonotonicTime until = MonotonicForever; ///< The deadline; MonotonicForever never passes.
    MonotonicTime readAt {};                ///< The reading until was computed from; unread (0) when forever.

    /// Whether the wait ever times out.
    /// @return Whether until is not MonotonicForever.
    [[nodiscard]] constexpr bool isFinite() const noexcept { return until != MonotonicForever; }
};

/// The value a wait expects to read, and how wide it is.
struct ExpectedValue
{
    uint64_t value = 0;     ///< The expected value; for a 4-byte wait, its low 32 bits.
    uint8_t widthBytes = 4; ///< 4 for memory.atomic.wait32, 8 for wait64.
};

/// A monotonic clock: what every deadline of a wait is measured on.
class IMonotonicClock
{
  public:
    virtual ~IMonotonicClock() = default;

    /// The time now. Never decreases.
    /// @return The time since the clock's epoch.
    [[nodiscard]] virtual MonotonicTime now() const noexcept = 0;
};

/// The deadline of a wait of @p timeoutNanoseconds that begins now: waitDeadline() of one reading of
/// @p clock, and no reading at all for a negative timeout, which waits forever.
/// @param clock The clock the wait's waiter is paired with.
/// @param timeoutNanoseconds The wait's i64 timeout; negative waits forever.
/// @return The deadline and the reading it was computed from.
[[nodiscard]] ParkDeadline parkDeadline(IMonotonicClock const& clock, int64_t timeoutNanoseconds) noexcept;

class IAtomicWaiter;

/// How a waiter's park() left its wait (WaitRecord::parkEnd): what WaiterTable::wait() decides on besides the
/// record's state, its interrupt and its deadline.
enum class ParkEnd : uint8_t
{
    Returned,  ///< It parked until its record, its interrupt or its deadline ended it: the wait decides.
    Refused,   ///< It could not park here at all (a fiber waiter on no fiber): the wait traps WaitNotAllowed.
    Abandoned, ///< Its fiber unwinds, so the wait ends unfinished: it traps HostTrap, the waiter's own trap
               ///< carried beside it, and the guest never runs on as if it were woken.
};

/// One parked wait: intrusive, on the waiting thread's stack, so a wait allocates nothing. It is in its
/// stripe's list only while state is WaitState::Queued, and only the stripe's lock changes the list.
struct WaitRecord
{
    uint64_t address = 0;            ///< The effective address it waits on.
    IAtomicWaiter* waiter = nullptr; ///< What parked it, and what a notify wakes it through.
    std::atomic<WaitState> state { WaitState::Queued }; ///< Where it stands.
    WaitRecord* previous = nullptr;                     ///< The record queued before it in its stripe.
    WaitRecord* next = nullptr;                         ///< The record queued after it in its stripe.
    /// How park() left the wait: set by the waiter, on the waiting thread, before park() returns.
    ParkEnd parkEnd = ParkEnd::Returned;
};

/// Parks a waiting thread and wakes it: a store's half of a wait (D7).
///
/// The lock order is the waker's, then the waiter's own: unpark() is called under the lock of what wakes the
/// record (a stripe's for a notify, a component store's completion queue's for a post or a release) and never
/// takes one, and park() is called with none held and holds no lock of its own when it returns. So a waiter
/// of the embedder's whose unpark() takes a lock must not have it held around anything that wakes: a host
/// that posts or releases a completion with that lock held deadlocks, as the wake takes it again.
class IAtomicWaiter
{
  public:
    virtual ~IAtomicWaiter() = default;

    /// Parks the calling thread. Returns once @p record's state is no longer Queued, @p interrupter was
    /// interrupted, or @p deadline has passed on the paired clock; a slice that ends or a spurious wake
    /// re-checks all three and parks again, so it never returns on a slice alone. The clock is read only for
    /// a finite deadline, and only once the record and the interrupter are checked. A waiter that cannot
    /// park, or gives the wait up, returns at once and says so in @p record's parkEnd (ParkEnd), which it
    /// leaves Returned otherwise.
    /// @param record The wait's record, queued.
    /// @param deadline The deadline, on the clock the environment pairs with this waiter, and the reading it
    ///                 was computed from, which the first check may measure against instead of the clock.
    /// @param interrupter The parking store's interrupter.
    virtual void park(WaitRecord& record,
                      ParkDeadline const& deadline,
                      Interrupter const& interrupter) noexcept = 0;

    /// Wakes the thread parked on @p record. Called by a notify under the stripe's lock, or by a completion's
    /// post or release under its queue's, after it set the record's state to Waking, and returns before the
    /// waker sets it to Notified and the lock drops, so the record is alive throughout. It may take no lock
    /// that its embedder holds around a post, a release or a notify.
    /// @param record The record notified.
    virtual void unpark(WaitRecord& record) noexcept = 0;
};

/// What a wait environment's waiter parks (IWaitEnvironment::parkTarget()), which a store's wait policy must
/// match (StoreServices::waitPolicy).
enum class ParkTarget : uint8_t
{
    Thread, ///< The calling OS thread: WaitPolicy::Block's (and Trap's, which never parks).
    Fiber,  ///< The guest's fiber, the thread running on: WaitPolicy::Suspend's.
};

/// The waiter a store parks through and the clock it measures deadlines on, injected as one so they cannot
/// be mismatched (StoreServices::waitEnvironment).
class IWaitEnvironment
{
  public:
    virtual ~IWaitEnvironment() = default;

    /// What its waiter parks: the thread, unless it suspends fibers.
    /// @return ParkTarget::Thread, unless an environment says otherwise.
    [[nodiscard]] virtual ParkTarget parkTarget() const noexcept { return ParkTarget::Thread; }

    /// The waiter every wait of the store parks through.
    /// @return It; as long-lived as the environment.
    [[nodiscard]] virtual IAtomicWaiter& waiter() noexcept = 0;

    /// The clock the waiter measures deadlines on.
    /// @return It; as long-lived as the environment.
    [[nodiscard]] virtual IMonotonicClock const& clock() const noexcept = 0;

    /// What an interrupt of the store wakes so that a parked wait ends at once: the waiter itself where it
    /// parks on a wake seam (ParkWakeTable), none where it parks in slices.
    /// @return The wake, which the store's Interrupter shares; null when the waiter parks in slices.
    [[nodiscard]] virtual std::shared_ptr<IInterruptWake> interruptWake() const noexcept = 0;
};

/// What one wait needs of its store: its environment's waiter and clock, its interrupter, and its memory's
/// waiter limit. Built by the store for each wait.
struct WaitContext
{
    IAtomicWaiter& waiter;          ///< What it parks through.
    IMonotonicClock const& clock;   ///< What its deadline is measured on.
    Interrupter const& interrupter; ///< The store's interrupter.
    uint32_t maxWaiters;            ///< SharedMemoryOptions::maxWaiters of the memory.
};

/// A clock a ConditionWaiter can sleep on: a monotonic clock that also waits on a condition variable until
/// one of its own times. Only such a clock pairs with a ConditionWaiter, so the slices it sleeps are measured
/// on the clock its deadlines are.
class IConditionClock: public IMonotonicClock
{
  public:
    /// Blocks on @p condition, releasing @p lock, until it is notified, a spurious wake, or @p deadline on
    /// this clock; @p lock is held again when it returns.
    /// @param condition What to wait on.
    /// @param lock The lock of @p condition's predicate, held.
    /// @param deadline When to return at the latest.
    virtual void waitUntil(std::condition_variable& condition,
                           std::unique_lock<std::mutex>& lock,
                           MonotonicTime deadline) const noexcept = 0;
};

/// The system's monotonic clock: std::chrono::steady_clock, from its own epoch.
class SteadyClock final: public IConditionClock
{
  public:
    [[nodiscard]] MonotonicTime now() const noexcept override;
    void waitUntil(std::condition_variable& condition,
                   std::unique_lock<std::mutex>& lock,
                   MonotonicTime deadline) const noexcept override;
};

/// The system's monotonic clock, which keeps no state: the one every SystemWaitEnvironment measures on.
/// @return The process's one.
[[nodiscard]] SteadyClock const& steadyClock() noexcept;

/// The slice a ConditionWaiter parks for at the most before it re-checks the interrupt, by default: short
/// enough for an interrupt to end a parked wait within spec §7's p99 of 10 ms.
inline constexpr auto DefaultWaitInterruptSlice =
    std::chrono::nanoseconds { std::chrono::milliseconds { 1 } };

/// A waiter that parks on a condition variable in slices: the fallback where no wake seam exists (Windows
/// and macOS until a ParkWakeTable row does, or an embedder that injects none). An interrupt is seen at the
/// end of the slice it falls in.
///
/// Any number of threads may park on one at once: unpark() wakes them all, and each re-checks its own record.
class ConditionWaiter final: public IAtomicWaiter
{
  public:
    /// A waiter sleeping on @p clock in slices of @p slice.
    /// @param clock What it sleeps on and measures deadlines on; referenced, so it must outlive the waiter.
    /// @param slice The longest it parks before re-checking the interrupt; positive (checked).
    ConditionWaiter(IConditionClock const& clock, std::chrono::nanoseconds slice) noexcept;

    void park(WaitRecord& record,
              ParkDeadline const& deadline,
              Interrupter const& interrupter) noexcept override;
    void unpark(WaitRecord& record) noexcept override;

  private:
    IConditionClock const& _clock;
    std::chrono::nanoseconds _slice;
    std::mutex _mutex;                  ///< Orders a park's check against an unpark's notify.
    std::condition_variable _condition; ///< What the parked threads sleep on.
};

/// The wake seams a parked wait can sleep on, so that an interrupt ends it at once (D7): the rows of
/// ParkWakeTable.
enum class ParkWake : uint8_t
{
    Futex,   ///< FUTEX_WAIT on a word the waiter owns; a wake bumps it and calls FUTEX_WAKE.
    EventFd, ///< poll() on an eventfd; a wake writes to it through a latch.
    Pipe,    ///< poll() on a pipe's read end; a wake writes a byte through a latch.
};

/// The last ParkWake enumerator, for checking ParkWakeTable's size.
inline constexpr auto LastParkWake = ParkWake::Pipe;

/// The hosts a park-wake row is built on.
enum class ParkWakeHost : uint8_t
{
    Linux, ///< Linux only.
    Posix, ///< Every POSIX system, Linux included.
};

/// One wake seam: how it parks, how it wakes, and where it exists.
struct ParkWakeRow
{
    ParkWake wake;         ///< The seam.
    std::string_view name; ///< How the documentation names it.
    ParkWakeHost host;     ///< The hosts that have it.
    /// What its wake() calls: an atomic read-modify-write and one async-signal-safe system call.
    std::string_view wakeCalls;
};

/// Every wake seam, one row each, in ParkWake order.
inline constexpr auto ParkWakeTable = std::to_array<ParkWakeRow>({
    { .wake = ParkWake::Futex,
      .name = "futex",
      .host = ParkWakeHost::Linux,
      .wakeCalls = "fetch_add, load, futex(FUTEX_WAKE) when one sleeps" },
    { .wake = ParkWake::EventFd,
      .name = "eventfd",
      .host = ParkWakeHost::Linux,
      .wakeCalls = "exchange, write" },
    { .wake = ParkWake::Pipe, .name = "pipe", .host = ParkWakeHost::Posix, .wakeCalls = "exchange, write" },
});

static_assert(meta::firstMisplacedRow<LastParkWake>(ParkWakeTable, &ParkWakeRow::wake)
                  == meta::NoMisplacedRow,
              "ParkWakeTable must hold one row per ParkWake, at the index of its enumerator");

/// Why a park-wake waiter could not be made.
enum class ParkWakeError : uint8_t
{
    Unavailable,   ///< This host has no such row (ParkWakeRow::host).
    HostResources, ///< The system refused a descriptor it needs, or the memory.
};

/// How long a parked wait spins before it first blocks on its wake seam (ParkWakeWaiter::park()), counted in
/// the CPU's spin-wait hint (x86's pause, arm64's isb), after each of which it re-checks its record, its
/// interrupt and a finite deadline. The unit is a hint, not a time: one hint lasts from a few to some tens of
/// nanoseconds by core, about 2-10x apart, so one count spins for different times on different hosts. A
/// notify that lands within the spin wakes the wait with no system call on either side; a wait that is not
/// notified that soon has burned its core for the whole spin before it blocks.
struct ParkSpin
{
    uint32_t relaxes = 0; ///< The spin-wait hints before the first block; 0 never spins, and blocks at once.

    /// Whether two spins are the same.
    [[nodiscard]] constexpr bool operator==(ParkSpin const&) const noexcept = default;
};

/// The spin a wake seam's waiter parks with unless its maker names another (EngineConfig::parkSpin): none, so
/// that a wait blocks at once, as Wasmtime's does (its park_timeout is a futex wait).
inline constexpr auto DefaultParkSpin = ParkSpin { 0 };

/// How many spin steps a finite deadline's check spans: a spin reads its clock only at every such step, so
/// that a clock read (tens of nanoseconds) does not outweigh the pause it checks after; a spin may then run
/// up to this many steps less one past its deadline.
inline constexpr uint32_t ParkSpinClockStride = 32;

/// A waiter that parks on a wake seam, and is also the store's interrupt wake (IInterruptWake), so the
/// record's waiter and the interrupt's wake are one object: an interrupt ends a parked wait at once.
///
/// One thread parks on it at a time, as one store runs on one thread at a time: an environment that parks on
/// a seam serves one store, and park() checks it. A second parker would lose wakes on a descriptor row,
/// whose arm() drains the byte a wake wrote for the other. Its wake() and unpark() may be called from any
/// thread at once, and wake() from a signal handler.
class ParkWakeWaiter: public IAtomicWaiter, public IInterruptWake
{
  public:
    /// Parks until the record leaves Queued, the interrupt, or @p deadline: it spins first (spin()), then
    /// re-arms before every check, so a wake between a check and the block is never lost. A finite deadline
    /// caps the spin too: every ParkSpinClockStride-th step reads the clock. The first check measures from
    /// the deadline's own reading, so a wait that blocks without spinning first may overshoot its deadline by
    /// the time from that reading to the block (its stripe lock and enqueue); a wait never ends early.
    /// Requires that no other thread parks on it meanwhile (checked).
    void park(WaitRecord& record,
              ParkDeadline const& deadline,
              Interrupter const& interrupter) noexcept final;

    /// Signals the seam.
    void unpark(WaitRecord& record) noexcept final;

    /// Signals the seam: an atomic read-modify-write and one async-signal-safe system call.
    void wake() noexcept final;

    /// How long park() spins before it first blocks.
    /// @return The spin it was made with.
    [[nodiscard]] ParkSpin spin() const noexcept { return _spin; }

  protected:
    /// A waiter measuring deadlines on @p clock.
    /// @param clock Referenced by park() only, so it must outlive every park, not the waiter: an Interrupter
    ///              may hold the waiter past its environment and call wake().
    /// @param spin How long park() spins before it first blocks.
    ParkWakeWaiter(IMonotonicClock const& clock, ParkSpin spin) noexcept;

    /// Arms the seam before a check: what a signal after it is measured against.
    /// @return A ticket block() compares against.
    [[nodiscard]] virtual uint32_t arm() noexcept = 0;

    /// Blocks until a signal after the arm() that returned @p ticket, a spurious wake, or @p timeout.
    /// @param ticket What arm() returned.
    /// @param timeout How long at the most; none waits for a signal.
    virtual void block(uint32_t ticket, std::optional<std::chrono::nanoseconds> timeout) noexcept = 0;

    /// Signals the seam. Async-signal-safe.
    virtual void signal() noexcept = 0;

    /// One step of park()'s spin: the CPU's spin-wait hint (x86's pause, arm64's isb). Virtual so that a test
    /// can land a wake inside the spin.
    virtual void relax() noexcept;

  private:
    IMonotonicClock const* _clock;
    ParkSpin _spin;
    std::atomic<bool> _isParked { false }; ///< A thread parks on it now: what park() refuses a second one on.
};

/// How a host makes one of its park-wake rows.
struct ParkWakeFactory
{
    ParkWake wake; ///< The row.
    /// Makes a waiter of it, measuring deadlines on the clock given and spinning as the spin says.
    std::expected<std::shared_ptr<ParkWakeWaiter>, ParkWakeError> (*create)(IMonotonicClock const& clock,
                                                                            ParkSpin spin) noexcept;
};

/// The park-wake rows this host has, one factory each: defined per host (WaitingLinux.cpp,
/// WaitingOtherPosix.cpp, WaitingWindows.cpp), none on Windows.
/// @return The factories, in ParkWake order.
[[nodiscard]] std::span<ParkWakeFactory const> hostParkWakeFactories() noexcept;

/// Makes a waiter parking on @p wake.
/// @param wake The row.
/// @param clock What it measures deadlines on.
/// @param spin How long its park() spins before it first blocks.
/// @param factories The rows to make it from: this host's, unless a test names others.
/// @return The waiter; or Unavailable where @p factories lack the row, HostResources where the system refused
/// it.
[[nodiscard]] std::expected<std::shared_ptr<ParkWakeWaiter>, ParkWakeError> makeParkWakeWaiter(
    ParkWake wake,
    IMonotonicClock const& clock,
    ParkSpin spin,
    std::span<ParkWakeFactory const> factories = hostParkWakeFactories()) noexcept;

/// The production wait environment: SteadyClock, paired with a ConditionWaiter that parks in slices, or with
/// a waiter on a wake seam (ParkWakeTable), which is also the store's interrupt wake.
class SystemWaitEnvironment final: public IWaitEnvironment
{
  public:
    /// An environment parking in slices on a condition variable, any number of stores and threads at once.
    /// @param waitInterruptSlice The slice (ConditionWaiter); positive (checked).
    explicit SystemWaitEnvironment(std::chrono::nanoseconds waitInterruptSlice) noexcept;

    /// An environment parking on @p wake's seam: one store's, as one thread parks on it at a time (checked:
    /// ParkWakeWaiter::park()).
    /// @param wake The row.
    /// @param spin How long its waiter spins before it first blocks.
    /// @param factories The rows to make its waiter from: this host's, unless a test names others.
    /// @return The environment; or why its waiter could not be made (makeParkWakeWaiter()).
    [[nodiscard]] static std::expected<std::unique_ptr<SystemWaitEnvironment>, ParkWakeError> create(
        ParkWake wake,
        ParkSpin spin,
        std::span<ParkWakeFactory const> factories = hostParkWakeFactories()) noexcept;

    /// The futex environment of one store that names none and may wait (D7): its wake ends a parked wait at
    /// the store's interrupt at once. The futex costs no descriptor; the other seams would, per store, so a
    /// store parks in slices on a condition variable where the host lacks the futex row.
    /// @param spin How long its waiter spins before it first blocks (EngineConfig::parkSpin).
    /// @param factories The rows to look for the futex row in: this host's, unless a test names others.
    /// @return The environment, which serves the one store: one thread parks on it at a time; or null where
    /// @p factories lack the futex row or the system refused it.
    [[nodiscard]] static std::unique_ptr<SystemWaitEnvironment> futexForOneStore(
        ParkSpin spin, std::span<ParkWakeFactory const> factories = hostParkWakeFactories()) noexcept;

    SystemWaitEnvironment(SystemWaitEnvironment const&) = delete;
    SystemWaitEnvironment(SystemWaitEnvironment&&) = delete;
    SystemWaitEnvironment& operator=(SystemWaitEnvironment const&) = delete;
    SystemWaitEnvironment& operator=(SystemWaitEnvironment&&) = delete;
    ~SystemWaitEnvironment() override = default;

    [[nodiscard]] IAtomicWaiter& waiter() noexcept override;
    [[nodiscard]] IMonotonicClock const& clock() const noexcept override;
    [[nodiscard]] std::shared_ptr<IInterruptWake> interruptWake() const noexcept override;

  private:
    /// Through create() only: parking on @p seam.
    explicit SystemWaitEnvironment(std::shared_ptr<ParkWakeWaiter> seam) noexcept;

    // Exactly one of the two is set; both measure on steadyClock().
    std::optional<ConditionWaiter> _sliced; ///< The waiter of an environment parking in slices.
    std::shared_ptr<ParkWakeWaiter> _seam;  ///< The waiter of one parking on a seam.
};

/// The environment every store parks through unless its services name another
/// (StoreServices::waitEnvironment): SteadyClock and a ConditionWaiter of DefaultWaitInterruptSlice, which
/// any number of stores share.
/// @return The process's one.
[[nodiscard]] IWaitEnvironment& systemWaitEnvironment() noexcept;

} // namespace isoline::runtime
