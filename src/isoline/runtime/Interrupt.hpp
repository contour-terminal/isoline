// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <utility>

#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/InterruptWake.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
{

/// Whether a store was interrupted.
enum class InterruptState : uint8_t
{
    Running,     ///< Not interrupted: execution goes on.
    Interrupted, ///< Interrupted, for good: every poll from now on ends the call.
};

/// A store's interrupt: raised from any thread, wait-free and lock-free, and never cleared.
///
/// Raising it ends the call in progress at its next poll that tests the interrupt (Store::poll()), at most
/// one loop iteration later in Production code, whose back edges a callee's entry poll may cover
/// (docs/compiler.md, "Back edges that call"); and every later call or
/// instantiation fails at its first poll, before any guest instruction runs. The store owns one from
/// construction (Store::interrupter()) and hands it out shared, so a watchdog may hold it past the
/// store's lifetime.
///
/// It may share the ownership of a wake (IInterruptWake), fixed at construction, which interrupt() calls
/// after raising the flag: what ends a wait parked on a wake seam at once (D7), instead of at its next slice.
class Interrupter
{
  public:
    /// An interrupter with no wake: a parked wait sees the interrupt at its next slice.
    Interrupter() noexcept = default;

    /// An interrupter that wakes @p wake on every interrupt.
    /// @param wake What interrupt() wakes, shared so that it outlives the store; none when null.
    explicit Interrupter(std::shared_ptr<IInterruptWake> wake) noexcept:
        _wake { std::move(wake) }, _wakeTarget { _wake.get() }
    {
    }

    /// Interrupts: one release store to a lock-free atomic, then one call of the wake, if any, which is
    /// wait-free and async-signal-safe too (IInterruptWake). Callable from any thread, any number of
    /// times, and from a signal handler, through a raw pointer taken before (the shared_ptr a store hands
    /// out is not async-signal-safe to copy).
    void interrupt() noexcept
    {
        _stepWord.store(InterruptedStepWord, std::memory_order_release);
        if (_wakeTarget != nullptr)
            _wakeTarget->wake();
    }

    /// Whether interrupt() was called: one acquire load.
    /// @return Interrupted once interrupt() was called on any thread, Running before.
    [[nodiscard]] InterruptState state() const noexcept
    {
        return _stepWord.load(std::memory_order_acquire) == RunningStepWord ? InterruptState::Running
                                                                            : InterruptState::Interrupted;
    }

    /// The step word while running: the one step a charging poll takes.
    static constexpr auto RunningStepWord = uint64_t { 1 };

    /// The step word once interrupted: no countdown is higher.
    static constexpr auto InterruptedStepWord = ~uint64_t { 0 };

    /// Where generated code that tests one byte of the step word reads it: its most significant byte, 0 while
    /// running and 0xFF once interrupted, on the little-endian targets it is made for. The least significant
    /// one is set in both states.
    static constexpr auto InterruptByteOffset = int32_t { 7 };

    /// The interrupt itself, for generated code, which tests it at every poll with one plain load and no
    /// other way: the step word, RunningStepWord or InterruptedStepWord. The load is only a hint. Acting on
    /// an interrupt goes through Store::poll(), which reads state(), the same atomic, with acquire, so the
    /// argument holds on every target and not by x86-64's store order alone.
    /// @return The word's address; stable, and valid as long as the interrupter.
    [[nodiscard]] std::atomic<uint64_t> const* stepWordForGeneratedCode() const noexcept
    {
        return &_stepWord;
    }

  private:
    std::atomic<uint64_t> _stepWord { RunningStepWord };
    std::shared_ptr<IInterruptWake> _wake; ///< Shares the wake's ownership; never read by interrupt().
    /// _wake's, raw: what interrupt() calls through, one plain load.
    IInterruptWake* _wakeTarget = nullptr;

    static_assert(std::atomic<uint64_t>::is_always_lock_free, "interrupt() must be wait-free");
    static_assert(sizeof(std::atomic<uint64_t>) == sizeof(uint64_t),
                  "generated code reads the step word as eight bytes");
    static_assert(RunningStepWord >> (8 * InterruptByteOffset) == 0
                      && InterruptedStepWord >> (8 * InterruptByteOffset) != 0,
                  "generated code tests the interrupt byte against 0");
};

/// The places every executor polls the store (Store::poll()): the rows of PollSiteTable, in order.
enum class PollSite : uint8_t
{
    FunctionEntry, ///< Every callee entry but a context.get's or context.set's.
    LoopBackEdge,  ///< Every transfer of control to a loop label.
    HostReturn,    ///< Every return from a host function: a context.get or context.set runs none.
    BulkGranule,   ///< Every granule of a bulk memory or table operation; an interrupt or a spent step
                   ///< budget there leaves the granules before it written (partial writes).
    Instantiation, ///< Instantiation's entry, and before its start function.
    Unwind,        ///< Every UnwindPollItems labels and catch clauses an exception unwinds past.
    Collection,    ///< Before every garbagecollection::CollectionPollItems units of a collection's work.
    HostBulk,      ///< The embedder's poll of its own bulk work (api::Store::poll()): a component
                   ///< call's copies and transcodes, at least every BulkPollBytes bytes; and the host's
                   ///< copies to and from an array (api::Store::arrayReadBytes(), arrayWriteBytes()).
    Atomic,        ///< Every atomic instruction but a wait, when the store has a poll observer (D7, D10).
    AtomicWait,    ///< Every memory.atomic.wait32 and wait64: the only poll a wait takes (D7).
    Allocation,    ///< Every allocation of a GC object, before it bumps (D5): GC work is charged here.
};

/// The last PollSite enumerator, for checking PollSiteTable's size.
inline constexpr auto LastPollSite = PollSite::Allocation;

/// What a poll charges against the step budget (StoreLimits::maxSteps).
enum class StepCharge : uint8_t
{
    None,              ///< Nothing: the poll only notifies the observer and checks the interrupt.
    OneStep,           ///< One step.
    PerGranule,        ///< A step per BulkPollBytes of the work done since the last poll, at least one.
    PerAllocationUnit, ///< A step per AllocationStepBytes of the object allocated, rounded up (D5).
};

/// The last StepCharge enumerator, for checking StepChargeTable; it must name whichever is listed last above.
inline constexpr auto LastStepCharge = StepCharge::PerAllocationUnit;

/// The bytes of a bulk memory operation between two polls: memory.fill, memory.copy, memory.init
/// and instantiation's data segment copies poll before each granule of this many bytes.
inline constexpr auto BulkPollBytes = uint64_t { 65'536 };

/// The bytes of a GC object one step pays for (D5): an allocation charges a step per this many bytes of its
/// size, rounded up, whether or not it then collects, so that a collection's work is paid for in advance.
inline constexpr auto AllocationStepBytes = uint64_t { 64 };

/// One way a poll charges: how the documentation names it.
struct StepChargeRow
{
    StepCharge charge;     ///< The charge.
    std::string_view name; ///< How the documentation names it.
};

/// Every StepCharge, one row each, in StepCharge order.
inline constexpr auto StepChargeTable = std::to_array<StepChargeRow>({
    { .charge = StepCharge::None, .name = "no step" },
    { .charge = StepCharge::OneStep, .name = "one step" },
    { .charge = StepCharge::PerGranule, .name = "a step per 65536 bytes, at least one" },
    { .charge = StepCharge::PerAllocationUnit, .name = "a step per 64 bytes allocated, rounded up" },
});

static_assert(meta::firstMisplacedRow<LastStepCharge>(StepChargeTable, &StepChargeRow::charge)
                  == meta::NoMisplacedRow,
              "StepChargeTable must hold one row per StepCharge, at the index of its enumerator");

/// The steps a poll charges: the published rule every engine, and every embedder's bulk work,
/// reproduces.
/// @param charge What its site charges (PollSiteRow::charge).
/// @param bytes The bytes of work done since the last poll, or of the object allocated; only
///              StepCharge::PerGranule and StepCharge::PerAllocationUnit read them.
/// @return 0, 1, max(1, bytes / BulkPollBytes), or ceil(bytes / AllocationStepBytes).
[[nodiscard]] constexpr uint64_t stepsCharged(StepCharge charge, uint64_t bytes) noexcept
{
    switch (charge)
    {
        case StepCharge::None: return 0;
        case StepCharge::OneStep: return 1;
        case StepCharge::PerGranule: return bytes < BulkPollBytes ? 1 : bytes / BulkPollBytes;
        case StepCharge::PerAllocationUnit: return (bytes + AllocationStepBytes - 1) / AllocationStepBytes;
    }
    return 1; // uncovered(exhaustive-switch)
}

/// The elements of a bulk table operation between two polls: table.fill, table.copy, table.init,
/// instantiation's element segment copies and its evaluation of element segment items.
inline constexpr auto BulkPollElements = BulkPollBytes / sizeof(Ref);
static_assert(BulkPollElements == 4'096,
              "the element granule is published, and so part of every engine's contract");

/// The labels, catch clauses and frames an exception unwinds past between two polls.
inline constexpr auto UnwindPollItems = uint64_t { 4'096 };

/// When an executor emits a poll site's polls.
enum class PollEmission : uint8_t
{
    Always,       ///< Whether or not the store has a poll observer.
    ObserverOnly, ///< Only when the store has a poll observer: production and unobserved runs pay nothing.
};

/// Whether a poll site is a schedule point: a Wasm-level place where a deterministic scheduler may hand
/// execution to another agent (D10), the same in every engine.
enum class SchedulePoint : uint8_t
{
    No,  ///< Not a schedule point.
    Yes, ///< A schedule point.
};

/// One poll site: where it is, and the limit it publishes.
struct PollSiteRow
{
    PollSite site;                                ///< The site.
    std::string_view name;                        ///< Its name, as the documentation spells it.
    std::string_view rule;                        ///< The published limit: where exactly an executor polls.
    StepCharge charge;                            ///< What a poll there charges.
    PollEmission emission = PollEmission::Always; ///< When executors emit its polls.
    SchedulePoint schedulePoint = SchedulePoint::No; ///< Whether it is a schedule point.
};

/// Every poll site, one row each, in PollSite order.
inline constexpr auto PollSiteTable = std::to_array<PollSiteRow>({
    { .site = PollSite::FunctionEntry,
      .name = "function entry",
      .rule = "every callee entry, before its first instruction: call, call_indirect, call_ref, the "
              "tail calls return_call*, host callees, and the embedder's entry (but never a component's "
              "context.get or context.set, whose access every engine makes itself); before the call depth "
              "and the frame's stack charge are checked, so a call refused for its stack has cost its "
              "step, and a spent step budget traps before an exhausted stack",
      .charge = StepCharge::OneStep,
      .schedulePoint = SchedulePoint::Yes },
    { .site = PollSite::LoopBackEdge,
      .name = "loop back-edge",
      .rule = "every transfer of control to a loop label, whatever the instruction: br, br_if, "
              "br_table, br_on_null, br_on_non_null, br_on_cast, br_on_cast_fail, and a try_table catch "
              "clause",
      .charge = StepCharge::OneStep,
      .schedulePoint = SchedulePoint::Yes },
    { .site = PollSite::HostReturn,
      .name = "host return",
      .rule = "every return from a host function, whatever it returned (a component's context.get or "
              "context.set runs none); an interrupt, and then a spent step budget, replaces its outcome",
      .charge = StepCharge::OneStep },
    { .site = PollSite::BulkGranule,
      .name = "bulk granule",
      .rule = "before every 65536 bytes of memory.fill, memory.copy, memory.init and instantiation's "
              "data copies, and every 4096 elements of table.fill, table.copy, "
              "table.init and instantiation's element copies and element item evaluation; for the arrays, "
              "before every 65536 bytes of numeric or packed elements, or 4096 reference elements, of "
              "array.new and array.new_default past one granule, array.new_data, array.new_elem, "
              "array.fill, array.copy, array.init_data and array.init_elem; copies visit their granules "
              "backwards when the destination is above the source",
      .charge = StepCharge::OneStep },
    { .site = PollSite::Instantiation,
      .name = "instantiation",
      .rule = "on entry to instantiation, and before the start function when the module has one",
      .charge = StepCharge::OneStep },
    { .site = PollSite::Unwind,
      .name = "unwind",
      .rule = "every 4096 labels, catch clauses and frames an exception unwinds past",
      .charge = StepCharge::None },
    { .site = PollSite::Collection,
      .name = "collection",
      .rule = "before every 4096 units of a collection's work, never before its first; a collection runs "
              "at an allocation once the bytes allocated since the last real collection reach the bytes "
              "live after it (1 MiB at the least) or the heap has no room, when an exception is allocated "
              "on a full arena, and when the host asks (Store::collect), under a host function too; its "
              "units, in order: each escaped exception, each global, each slot of each table whose element "
              "type is in the any, extern or exn hierarchy, each item of each element segment not dropped, "
              "each operand and each local of every active frame of every invocation in progress, the "
              "earliest first (every one, none pruned as dead), each slot of the host's root table, each "
              "value of the object or the payload being allocated; under the null collector, each "
              "reference field of each object of the heap; then what those reach: each 64 bytes of each "
              "object copied, and each payload value of each exception reached, once per exception; it "
              "charges no step, so only an interrupt stops it, before it reclaims anything: the copying "
              "collector pauses, and the next access to the heap (an entry into guest code, a host "
              "function's return, the host's use of the store) completes it, the null collector abandons "
              "it; the allocation, throw or Store::collect ends with Interrupted",
      .charge = StepCharge::None },
    { .site = PollSite::HostBulk,
      .name = "host bulk",
      .rule = "where the embedder polls its own bulk work (Store::poll), at least every 65536 bytes of a "
              "component call's copies and transcodes, and before every 65536 bytes of a larger "
              "Store::arrayReadBytes or arrayWriteBytes; it charges the step budget of the invocation in "
              "progress, which an invocation scope (Store::openInvocation) shares between the calls made "
              "directly in it, and a charge the budget cannot take whole is refused, charging nothing",
      .charge = StepCharge::PerGranule },
    { .site = PollSite::Atomic,
      .name = "atomic",
      .rule = "before every atomic instruction other than memory.atomic.wait32 and memory.atomic.wait64, "
              "memory.atomic.notify and atomic.fence included, once its operands are popped and before its "
              "bounds and alignment checks, so a trapping access polls too; only when the store has a poll "
              "observer, so it charges nothing and an unobserved run takes none",
      .charge = StepCharge::None,
      .emission = PollEmission::ObserverOnly,
      .schedulePoint = SchedulePoint::Yes },
    { .site = PollSite::AtomicWait,
      .name = "atomic wait",
      .rule = "before every memory.atomic.wait32 and memory.atomic.wait64, after its bounds, alignment and "
              "sharing "
              "checks and before its wait policy is applied: the only poll a wait takes, so a spin on a wait "
              "whose "
              "timeout is 0 is metered as a loop is",
      .charge = StepCharge::OneStep,
      .schedulePoint = SchedulePoint::Yes },
    { .site = PollSite::Allocation,
      .name = "allocation",
      .rule = "before every allocation of a GC object (struct.new*, array.new*, a constant expression's), "
              "before it bumps, whether or not it then collects; it charges a step per 64 bytes of the "
              "object's size, rounded up, the size its type's layout gives, the same in every engine",
      .charge = StepCharge::PerAllocationUnit },
});

static_assert(meta::firstMisplacedRow<LastPollSite>(PollSiteTable, &PollSiteRow::site)
                  == meta::NoMisplacedRow,
              "PollSiteTable must hold one row per PollSite, at the index of its enumerator");

/// Whether a store's poll observer is running (Store::poll()).
enum class PollObservation : uint8_t
{
    Idle,      ///< No observer is running.
    Observing, ///< IPollObserver::onPoll() is running: the store must not change.
};

/// One entry point a poll observer must not call: it writes the store, which an executor may hold in its
/// own state across the poll (memory 0's base and bound, a table's view, a global it cached, the countdown),
/// or, a read of the GC heap, would complete a paused collection, or read an object one is moving.
struct ObserverRefusalRow
{
    std::string_view entryPoint; ///< The entry point, qualified.
    std::string_view writes;     ///< What it writes.
};

/// Every entry point that writes the store, which Requires that no poll observer is running
/// (Store::requireUnobserved(), PollObservation::Idle) and ends the process otherwise. Exhaustive for the
/// embedder's reach: api::Store reaches the runtime only through these or through read-only paths, and its
/// own writers are listed. Each row has a contract case of its own (api/ObserverContract_test.cpp, the
/// "Contract.Observer." rows of tests/CMakeLists.txt). Not listed: the runtime's own poll machinery,
/// PollGate::lend(), commit() (Store::setStepsTaken()) and settle(), which run around polls and never inside
/// an observer, and Store::sweepExceptions(), which only addException() calls (checked there too). The GC
/// writers' rows are what lets compiled code keep a heap base across a loop's back edge (ShareHeapBases): a
/// poll's observer can neither collect, which moves the heap, nor allocate.
inline constexpr auto ObserverRefusedEntryPoints = std::to_array<ObserverRefusalRow>({
    { .entryPoint = "runtime::Store::growMemory", .writes = "a memory's size, and maybe its base" },
    { .entryPoint = "runtime::Store::growTable", .writes = "a table's size, and maybe its elements' place" },
    { .entryPoint = "runtime::Store::internType", .writes = "the type registry" },
    { .entryPoint = "runtime::Store::addHostFunction", .writes = "the functions and their dispatch rows" },
    { .entryPoint = "runtime::Store::addModuleFunction", .writes = "the functions and their dispatch rows" },
    { .entryPoint = "runtime::Store::addTable", .writes = "the tables" },
    { .entryPoint = "runtime::Store::addMemory", .writes = "the memories" },
    { .entryPoint = "runtime::Store::importSharedMemory", .writes = "the memories" },
    { .entryPoint = "runtime::Store::addGlobal", .writes = "the globals" },
    { .entryPoint = "runtime::Store::addTag", .writes = "the tags" },
    { .entryPoint = "runtime::Store::addException", .writes = "the exceptions, and may sweep them" },
    { .entryPoint = "runtime::Store::addModuleInstance", .writes = "the module instances (instantiation)" },
    { .entryPoint = "runtime::Store::releaseTrailing", .writes = "drops tables and memories" },
    { .entryPoint = "runtime::Store::poll", .writes = "the step count (a re-entrant poll)" },
    { .entryPoint = "runtime::Store::chargeFrame", .writes = "the charged stack values" },
    { .entryPoint = "runtime::Store::releaseFrame", .writes = "the charged stack values" },
    { .entryPoint = "runtime::Store::bindDispatch", .writes = "a dispatch row" },
    { .entryPoint = "runtime::InvocationScope", .writes = "anything: an invocation re-enters the guest" },
    { .entryPoint = "runtime::Store::collectWith",
      .writes = "the GC heap: moves every object (collect(), a stress safepoint, a full exception arena)" },
    { .entryPoint = "runtime::Store::reserveObject",
      .writes = "the GC heap: a new object, maybe a collection (allocateStruct(), allocateArray())" },
    { .entryPoint = "api::Store::setGlobal", .writes = "a global's value" },
    { .entryPoint = "api::Store::tableSet", .writes = "a table element" },
    { .entryPoint = "api::Store::memoryRange", .writes = "a memory's bytes (the mutable view)" },
    { .entryPoint = "api::Store::collect", .writes = "the GC heap: moves every object" },
    { .entryPoint = "api::Store::newStruct", .writes = "the GC heap: a new object, maybe a collection" },
    { .entryPoint = "api::Store::newArray", .writes = "the GC heap: a new object, maybe a collection" },
    { .entryPoint = "api::Store::newArrayFromBytes",
      .writes = "the GC heap: a new object, maybe a collection" },
    { .entryPoint = "api::Store::structSet", .writes = "a struct's field" },
    { .entryPoint = "api::Store::arraySet", .writes = "an array's element" },
    { .entryPoint = "api::Store::arrayReadBytes",
      .writes = "the GC heap: completes a paused collection (and reads what a running one moves)" },
    { .entryPoint = "api::Store::arrayWriteBytes", .writes = "an array's elements" },
    { .entryPoint = "api::Instance::call", .writes = "anything: an invocation re-enters the guest" },
    { .entryPoint = "api::Instance::memoryRange", .writes = "a memory's bytes (the mutable view)" },
});

/// Observes every poll of a store: what poll-counting tests and profilers use.
///
/// The observer may read the store and never write it, and that is a checked contract. It runs in the middle
/// of an instruction, where an executor holds the store's state in its own registers: memory 0's base and
/// bound, a table's view, globals it cached, the step countdown. A write from the observer would be missed or
/// would leave a dangling pointer, so while onPoll() runs every entry point of ObserverRefusedEntryPoints
/// Requires PollObservation::Idle and ends the process otherwise. Reads stay legal:
/// api::Store::globalValue(), tableGet(), memorySize(), the read-only memoryRange(), and the types; they mark
/// an escaped exception (Store::markEscaped()), which is bookkeeping that allocates and moves nothing. The
/// observer may also interrupt the store (Interrupter::interrupt()).
///
/// The read-only memoryRange() is api::Store's const overload, so an observer reaches it through a const
/// store: `std::as_const(store).memoryRange(memory, offset, length)`. Called on a non-const store, overload
/// resolution picks the writable view, which is refused, and the process ends. api::Instance has no
/// read-only view: its memoryRange() and call() are refused (their own rows above), so an observer reads an
/// instance's memory through the const store.
///
/// Under the compiled engine onPoll() runs inside a runtime stub, on the stack generated code left: within
/// the stub reserve its prologues keep free (16 KiB, the stub's own frames at most 8 KiB of it). An observer
/// keeps its own frames shallow.
class IPollObserver
{
  public:
    virtual ~IPollObserver() = default;

    /// Called at every poll, before the interrupt is checked, on the executing thread. It may read the store
    /// and must not write it (the class's contract, checked).
    /// @param site Where execution polled.
    virtual void onPoll(PollSite site) noexcept = 0;
};

} // namespace isoline::runtime
