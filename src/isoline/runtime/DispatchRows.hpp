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
#include <type_traits>

#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/Limits.hpp>

namespace isoline::runtime
{

/// The address of a function instance in its store.
using FuncAddr = uint32_t;
/// A function type's identity in its store: equal types, of whichever modules, have one TypeId.
using TypeId = uint32_t;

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

/// What an executor binds a module function's dispatch row to (Store::bindDispatch()).
struct DispatchTargets
{
    void const* code = nullptr;     ///< The function's entry (FunctionDispatch::code).
    void const* tailCode = nullptr; ///< Its tail entry, or null for none (FunctionDispatch::tailCode).
    void const* context = nullptr;  ///< What its code runs against (FunctionDispatch::context).
};

/// Whether a store keeps a dispatch row per function: what only an executor whose code calls through the
/// rows needs (api::ExecutionEngines' rows), so that every other store reserves nothing for them.
enum class DispatchRows : uint8_t
{
    Omitted, ///< No rows: nothing may bind one (Store::bindDispatch()).
    Kept,    ///< A row per function, in a DispatchRowTable the store is made with.
};

/// The dispatch rows of one store: a reservation of capacity() rows in an IVirtualMemory, committed in whole
/// pages from its start as functions are added (commit()), and released with it. The rows never move:
/// rows() is fixed for the table's life, so generated code finds row a at rows() + a, its base and its
/// capacity read once from the execution state. A committed row past the store's functions reads as zeros,
/// and a row past what is committed is inaccessible: an address that only a misspeculated path forms, clamped
/// to the capacity (SpectreGuard::Enabled), reads zeros or faults.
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
    /// Releases the reservation. A refused release only leaks address space, which nobody is left to be told
    /// about.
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

  private:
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

    std::shared_ptr<platform::IVirtualMemory> _virtualMemory; ///< The address space of the reservation.
    platform::Region _region;                                 ///< The reservation, owned; empty once moved.
    FunctionDispatch* _rows;                                  ///< _region's base, as rows.
    uint32_t _capacity;                                       ///< The rows _region holds.
    uint32_t _committed = 0;                                  ///< The rows of its committed pages.
    ReservationHealth _health = ReservationHealth::Sound;     ///< Whether commits go on.
};

} // namespace isoline::runtime
