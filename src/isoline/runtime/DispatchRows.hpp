// SPDX-License-Identifier: Apache-2.0
#pragma once

// The dispatch rows of a store whose executor's code calls through them (the compiled engine's): one row per
// function, by function address, in one reservation of address space that never moves, so that generated
// code reaches a function's row as base + address * sizeof(FunctionDispatch), the base and the capacity
// fixed for the store's life (P5b-a flat dispatch).

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <type_traits>
#include <vector>

#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/TypeId.hpp>

namespace isoline::runtime
{

/// The address of a function instance in its store.
using FuncAddr = uint32_t;

/// A function's dispatch row: what a call through a function address reaches. The store adds one row
/// with every function (Store::addHostFunction(), Store::addModuleFunction()) and writes its typeId and
/// address; the executor that runs the function's instance writes code and context (Store::bindDispatch())
/// when it prepares the instance (ICodeExecutor::prepareInstance()). Laid out for generated code, which
/// loads every field at a fixed offset.
struct FunctionDispatch
{
    /// The function's entry, the executor's to define; null for a host function, whose calls take the
    /// host-call path, and for a function no executor bound.
    void const* code = nullptr;
    /// What the code runs against, the executor's to define (its instance context); null when unbound. A host
    /// function's row holds its runtime::TypedHostRecord where it is a typed host function, which the
    /// host-call path calls natively (docs/design/typed-host-functions.md), a context callable's tagged in
    /// its low bit (runtime::TypedHostContextTag); null for every other host function.
    void const* context = nullptr;
    TypeId typeId = 0; ///< The function's type, which call_indirect compares.
    /// The row's own function address, which the store writes with typeId: what the host-call path of a
    /// call through the row passes to CallHost, read from the row rather than carried beside it.
    FuncAddr address = 0;
    /// Where a tail call through the row enters the function with the caller's frame release left to it (its
    /// dispatched tail entry, arm64's machine::TailEntryKind::Dispatched), the executor's to define with
    /// code; null where the function has none (a host function, an unbound one, another target's code), whose
    /// tail callers release their frame and enter at code.
    void const* tailCode = nullptr;
};
static_assert(std::is_standard_layout_v<FunctionDispatch> && std::is_trivially_copyable_v<FunctionDispatch>);
static_assert(offsetof(FunctionDispatch, code) == 0);
static_assert(offsetof(FunctionDispatch, context) == sizeof(void const*));
static_assert(offsetof(FunctionDispatch, typeId) == 2 * sizeof(void const*));
static_assert(offsetof(FunctionDispatch, address) == offsetof(FunctionDispatch, typeId) + sizeof(TypeId));
static_assert(offsetof(FunctionDispatch, tailCode) == offsetof(FunctionDispatch, address) + sizeof(FuncAddr));
// A row is three pointers and two 32-bit words: four pointers wide on a 64-bit host, a power of two that
// generated code strides by with one shift.
static_assert(sizeof(FunctionDispatch) == (3 * sizeof(void const*)) + sizeof(TypeId) + sizeof(FuncAddr));
static_assert(sizeof(void const*) != 8 || sizeof(FunctionDispatch) == 4 * sizeof(void const*));

/// Where a module function's code is entered through its dispatch row (Store::bindDispatch()): the same for
/// every instance of the module, so that its code (execution::CompiledModuleCode) computes them once.
struct DispatchEntry
{
    void const* code = nullptr;     ///< The function's entry (FunctionDispatch::code).
    void const* tailCode = nullptr; ///< Its tail entry, or null for none (FunctionDispatch::tailCode).
};

/// Whether a store keeps a dispatch row per function: what only an executor whose code calls through the
/// rows needs (api::ExecutionEngines' rows), so that every other store reserves nothing for them.
enum class DispatchRows : uint8_t
{
    Omitted, ///< No rows: nothing may bind one (Store::bindDispatch()).
    Kept,    ///< A row per function, in a DispatchRowTable the store is made with.
};

/// Whether Store::bindDispatch() checks every function of an instance's run, or only its two ends: what a
/// debug build, which the tests run, checks, and a release build skips, binding an instance's rows in one
/// pass.
enum class DispatchRunCheck : uint8_t
{
    Skipped,  ///< A release build: the run's ends are checked, its interior trusted to instantiation.
    Enforced, ///< A debug build: every function of the run is the instance's own, at its code index.
};

#ifdef NDEBUG
inline constexpr auto ThisBuildChecksDispatchRuns = DispatchRunCheck::Skipped; ///< This build's choice.
#else
inline constexpr auto ThisBuildChecksDispatchRuns = DispatchRunCheck::Enforced; ///< This build's choice.
#endif

/// The dispatch rows of one store: a reservation of capacity() rows in an IVirtualMemory, committed in whole
/// pages from its start as functions are added (commit()), and released with it. The rows never move:
/// rows() is fixed for the table's life, so generated code finds row a at rows() + a, its base and its
/// capacity read once from the execution state. A committed row past the store's functions reads as zeros,
/// and a row past what is committed is inaccessible: an address that only a misspeculated path forms, clamped
/// to the capacity (SpectreGuard::Enabled), reads zeros or faults.
class DispatchRowPool;

class DispatchRowTable
{
  public:
    /// Reserves the rows of @p capacity functions in @p virtualMemory, committing none: capacity
    /// × sizeof(FunctionDispatch) rounded up to its allocation granularity, at least one granule. The
    /// capacity is never clamped to what the host may reserve (IVirtualMemory::reservableBytes()), so that
    /// the store's limit is the same on every host: a host that cannot reserve it refuses the store. The
    /// reservation counts against a process's address-space limit (RLIMIT_AS) whole, committed or not.
    /// @param virtualMemory Where the rows are reserved (checked: not null); kept alive by the table.
    /// @param capacity The most functions the store may hold (StoreLimits::maxFunctionInstances).
    /// @return The table; or HostMemory when the virtual memory refuses the reservation.
    [[nodiscard]] static std::expected<DispatchRowTable, Refusal> reserve(
        std::shared_ptr<platform::IVirtualMemory> virtualMemory, uint32_t capacity) noexcept;

    DispatchRowTable(DispatchRowTable const&) = delete;
    DispatchRowTable& operator=(DispatchRowTable const&) = delete;
    /// Takes @p other's reservation; @p other holds none after it.
    DispatchRowTable(DispatchRowTable&& other) noexcept;
    /// Releases this table's reservation and takes @p other's; @p other holds none after it.
    DispatchRowTable& operator=(DispatchRowTable&& other) noexcept;
    /// Returns the reservation to the pool it was taken from (DispatchRowPool::take()), which keeps it for
    /// another store or releases it; releases it where it was reserved on its own. A refused release only
    /// leaks address space, which nobody is left to be told about.
    ~DispatchRowTable();

    /// Commits the pages the first @p count rows lie in, past those committed: zeroed by the system.
    /// @param count The rows that must be readable and writable.
    /// @return Nothing; or HostMemory when @p count exceeds the capacity, or the virtual memory refuses the
    ///         commit (which is undone whole; where the undo is refused too, every later commit is refused).
    [[nodiscard]] std::expected<void, Refusal> commit(uint32_t count) noexcept;

    /// The rows, by function address: fixed for the table's life.
    [[nodiscard]] FunctionDispatch* rows() const noexcept { return _rows; }

    /// How many rows the reservation holds: the bound a misspeculated address is clamped to.
    [[nodiscard]] uint32_t capacity() const noexcept { return _capacity; }

    /// How many rows are committed: those of the first committed() function addresses, and the rest of the
    /// last page.
    [[nodiscard]] uint32_t committed() const noexcept { return _committed; }

    /// How many bytes of address space the reservation holds, committed or not: what it counts against
    /// RLIMIT_AS, the capacity's rows rounded up to the allocation granularity.
    [[nodiscard]] uint64_t reservedBytes() const noexcept { return _region.bytes; }

  private:
    friend class DispatchRowPool;

    /// Whether the pages past what is committed are known to be inaccessible.
    enum class ReservationHealth : uint8_t
    {
        Sound,    ///< They are: commits go on.
        Poisoned, ///< A refused commit could not be undone: every later commit is refused.
    };

    /// @param virtualMemory The address space of @p region.
    /// @param region The reservation, which this owns from now on, nothing of it committed.
    /// @param capacity The rows @p region holds.
    DispatchRowTable(std::shared_ptr<platform::IVirtualMemory> virtualMemory,
                     platform::Region region,
                     uint32_t capacity) noexcept;

    /// Ends this table's hold on its reservation, as the destructor and an assignment do: back to its pool
    /// where it has one, else released. Holds none after it.
    void retire() noexcept;

    /// Makes every committed row read as a fresh table's, zeros, for its next store: the committed pages
    /// zeroed in place up to @p maxZeroedBytes of them, decommitted past that (committing none then).
    /// @param maxZeroedBytes The most committed bytes zeroed in place.
    /// @return Whether it was scrubbed; false where it is poisoned or the decommit was refused, when it must
    ///         not be used again.
    [[nodiscard]] bool scrub(uint64_t maxZeroedBytes) noexcept;

    std::shared_ptr<platform::IVirtualMemory> _virtualMemory; ///< The address space of the reservation.
    platform::Region _region;                                 ///< The reservation, owned; empty once moved.
    FunctionDispatch* _rows;                                  ///< _region's base, as rows.
    uint32_t _capacity;                                       ///< The rows _region holds.
    uint32_t _committed = 0;                                  ///< The rows of its committed pages.
    ReservationHealth _health = ReservationHealth::Sound;     ///< Whether commits go on.
    std::shared_ptr<DispatchRowPool> _pool;                   ///< Where it goes back to; null for none.
};

/// The most reservations a DispatchRowPool may be asked to keep (DispatchRowPoolLimits::maxIdleTables): its
/// idle list is allocated whole as it is made, inside the engine's noexcept constructor, so that a bound
/// past this, whose list the host might not have the memory for, is refused there instead.
inline constexpr uint32_t MaxIdleDispatchRowTables = 1'024;

/// The bounds of a DispatchRowPool.
struct DispatchRowPoolLimits
{
    /// The most reservations the pool keeps between stores: 16 by default, at most MaxIdleDispatchRowTables
    /// (checked); 0 keeps none, so that every store reserves its rows and releases them as it ends.
    uint32_t maxIdleTables = 16;
    /// The most address space the reservations the pool keeps hold between them, 512 MiB by default. An
    /// idle reservation commits next to nothing, but counts whole against the process's address-space limit
    /// (RLIMIT_AS) until a store takes it or the engine ends: a table reserves maxFunctionInstances × 32
    /// bytes, 128 MiB under the default StoreLimits, so the default keeps four of those, enough for a
    /// per-request store's successor and a few stores ending at once, at a twelfth of one guard-page linear
    /// memory's 6 GiB reservation. A table that alone exceeds it is never kept.
    uint64_t maxIdleBytes = uint64_t { 512 } << 20;
    /// The most committed bytes of a returned table zeroed in place, 64 KiB by default (2,730 rows): a store
    /// that committed more has them decommitted instead, which is cheaper there and gives the memory back.
    uint64_t maxZeroedBytes = uint64_t { 64 } << 10;
};

/// The dispatch-row reservations of an engine's ended stores, kept for its next ones (#450): a store's
/// table, as it ends, comes back here scrubbed (its committed rows zeroed, or decommitted) instead of
/// unmapped, and the next store of the same capacity takes it instead of reserving its own, so that a
/// per-request store pays for neither the reservation nor the release, nor, within the pages its predecessor
/// committed, the commit and the first write's fault. A table taken from the pool is no different from a
/// fresh one: every committed row reads zero and every row past them is inaccessible.
///
/// It keeps at most maxIdleTables of them, reserving at most maxIdleBytes between them; past either, the
/// least recently returned table is released to make room for the one coming back, so that a capacity no
/// store asks for any more ages out. A store takes the most recently returned table of its capacity.
///
/// Pooling changes what a use after the end does: a rows() pointer kept past its store's end may read, or
/// write, another store's rows instead of faulting on an unmapped reservation.
///
/// Owned by the engine (api::Engine::dispatchRowPool()), shared by every table it hands out, which returns
/// to it whatever thread the store ends on: take() and the return are safe from any thread.
class DispatchRowPool final: public std::enable_shared_from_this<DispatchRowPool>
{
  public:
    /// A pool of reservations in @p virtualMemory, holding none yet; make_shared()'s, as take() hands its
    /// tables a share of it.
    /// @param virtualMemory Where its tables are reserved (checked: not null).
    /// @param limits Its bounds (checked: maxIdleTables at most MaxIdleDispatchRowTables).
    /// @throws std::bad_alloc When the host has no memory for its idle list.
    DispatchRowPool(std::shared_ptr<platform::IVirtualMemory> virtualMemory, DispatchRowPoolLimits limits);

    DispatchRowPool(DispatchRowPool const&) = delete;
    DispatchRowPool& operator=(DispatchRowPool const&) = delete;
    DispatchRowPool(DispatchRowPool&&) = delete;
    DispatchRowPool& operator=(DispatchRowPool&&) = delete;
    ~DispatchRowPool() = default;

    /// The rows of a store of @p capacity functions: an idle reservation of that capacity where the pool
    /// keeps one, else a fresh one (DispatchRowTable::reserve()). Either returns here as it ends, unless
    /// the pool keeps none (DispatchRowPoolLimits::maxIdleTables 0).
    /// Precondition (checked): the pool is owned by a std::shared_ptr.
    /// @param capacity The most functions the store may hold.
    /// @return The table; or HostMemory when the virtual memory refuses a fresh reservation.
    [[nodiscard]] std::expected<DispatchRowTable, Refusal> take(uint32_t capacity) noexcept;

    /// How many reservations the pool holds between stores.
    [[nodiscard]] std::size_t idle() const noexcept;

    /// How many bytes of address space the reservations it holds reserve between them (reservedBytes()).
    [[nodiscard]] uint64_t idleBytes() const noexcept;

    /// Its bounds.
    [[nodiscard]] DispatchRowPoolLimits const& limits() const noexcept { return _limits; }

  private:
    friend class DispatchRowTable;

    /// Takes @p table back from its ended store: released unscrubbed where the pool could never keep it,
    /// else scrubbed and kept, the least recently returned tables released to make room for it.
    /// @param table A table this pool handed out, holding its reservation and no pool.
    void giveBack(DispatchRowTable table) noexcept;

    std::shared_ptr<platform::IVirtualMemory> _virtualMemory; ///< Where fresh tables are reserved.
    DispatchRowPoolLimits _limits;                            ///< Its bounds.
    mutable std::mutex _mutex;                                ///< Guards _idle and _idleBytes.
    /// Scrubbed tables, holding no pool, the least recently returned first; reserved whole.
    std::vector<DispatchRowTable> _idle;
    uint64_t _idleBytes = 0; ///< The sum of _idle's reservedBytes().
};

} // namespace isoline::runtime
