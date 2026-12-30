// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/TypeCanon.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/HeapMemory.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/ContextSlotLease.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/Forwarders.hpp>
#include <isoline/runtime/GcHeapView.hpp>
#include <isoline/runtime/HostRoots.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/MemoryView.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/RefSlot.hpp>
#include <isoline/runtime/ReservedSharedMemoryAllocator.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/StableVector.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/Waiting.hpp>
#include <isoline/validate/Subtyping.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::runtime
{

/// The address of a table instance in its store.
using TableAddr = uint32_t;
/// The address of a memory instance in its store.
using MemAddr = uint32_t;
/// The address of a global instance in its store.
using GlobalAddr = uint32_t;

/// A type's supertype display (D11): its declared supertypes from the root of its chain down, then the type
/// itself, so that the ancestor at depth d is ancestors[d]. Whether a type lies below another is then one
/// comparison: the other's depth is at most its own, and its ancestor at that depth is the other.
struct TypeDisplay
{
    uint32_t depth = 0;            ///< Its declared supertypes: 0 for a type without one.
    std::vector<TypeId> ancestors; ///< depth + 1 TypeIds: its chain's root first, itself last.
};

/// The supertype displays of a store's types by TypeId, as a reader keeps them between safepoints: the
/// address of each (Store::displayIndex()), which an interning re-entered from a host function may
/// reallocate, so a reader takes it again after every call that may intern (D11, Review Focus 10).
using DisplayIndex = std::span<TypeDisplay const* const>;

/// Whether the type @p sub is the type @p super or declared below it, transitively, by @p displays: the
/// display check, depth(super) <= depth(sub) and display(sub)[depth(super)] == super, O(1) whatever the
/// depth.
///
/// Precondition: @p sub is interned (indexes @p displays). @p super may be a TypeId not interned yet; no
/// interned type lies below it.
/// @param displays The store's displays (Store::displayIndex()).
/// @param sub The TypeId of the type a value has.
/// @param super The TypeId of the type required of it.
/// @return Whether a reference to @p sub may stand where one to @p super is required.
[[nodiscard]] inline bool isSubtypeByDisplay(DisplayIndex displays, TypeId sub, TypeId super) noexcept
{
    if (super >= displays.size())
        return false;
    auto const& lower = *displays[sub];
    auto const superDepth = displays[super]->depth;
    return superDepth <= lower.depth && lower.ancestors[superDepth] == super;
}

class IDebugHook;    // DebugHook.hpp
class IHostFunction; // HostFunction.hpp
class Store;
struct InstanceDebugState; // DebugHook.hpp

/// A table's slots as generated code reads them: where they start and how many there are. Laid out
/// for generated code, which loads both fields at fixed offsets. Each table instance keeps its own at a
/// stable address (TableInstance::view()), which Store::growTable(), the only change to either field,
/// updates; no generation counts it, so a reader re-reads it after anything that may grow a table.
struct TableView
{
    RefSlot* data = nullptr; ///< The first slot.
    uint64_t size = 0;       ///< How many slots there are.
};
static_assert(std::is_standard_layout_v<TableView> && std::is_trivially_copyable_v<TableView>);
static_assert(offsetof(TableView, data) == 0);
static_assert(offsetof(TableView, size) == sizeof(RefSlot*));
static_assert(sizeof(TableView) == sizeof(RefSlot*) + sizeof(uint64_t));

/// What a store's wait does when a guest would park (D8): fixed when the store is made.
enum class WaitPolicy : uint8_t
{
    Block,   ///< It parks the thread: the default of a synchronous store.
    Trap,    ///< It traps WaitNotAllowed, for a store on a thread that must never park.
    Suspend, ///< It suspends the guest's fiber, so its thread runs other fibers: a component store's.
};

/// The last WaitPolicy enumerator, for checking WaitPolicyTable's size.
inline constexpr auto LastWaitPolicy = WaitPolicy::Suspend;

/// One wait policy: how the documentation names it, and what a wait does under it.
struct WaitPolicyRow
{
    WaitPolicy policy;     ///< The policy.
    std::string_view name; ///< Its name.
    std::string_view rule; ///< What a wait does under it, after its poll and before it compares.
};

/// Every wait policy, one row each, in WaitPolicy order.
inline constexpr auto WaitPolicyTable = std::to_array<WaitPolicyRow>({
    { .policy = WaitPolicy::Block,
      .name = "block",
      .rule = "the wait compares, and parks the thread until a notify, its timeout or an interrupt" },
    { .policy = WaitPolicy::Trap,
      .name = "trap",
      .rule = "the wait traps WaitNotAllowed before it compares, so the thread never parks" },
    { .policy = WaitPolicy::Suspend,
      .name = "suspend",
      .rule =
          "the wait compares, then suspends the guest's fiber, so the thread runs other component threads, "
          "until a notify, its timeout or an interrupt" },
});

static_assert(meta::firstMisplacedRow<LastWaitPolicy>(WaitPolicyTable, &WaitPolicyRow::policy)
                  == meta::NoMisplacedRow,
              "WaitPolicyTable must hold one row per WaitPolicy, at the index of its enumerator");

/// Who holds a store's execution budget: the steps and stack values left (PollGate::lend()).
enum class BudgetState : uint8_t
{
    /// The store's own counts are current: Store::poll(), chargeFrame() and releaseFrame() may run.
    Settled,
    /// Lent to an executor, which counts both down itself until it settles (PollGate::settle()); the
    /// store's counts are stale, so nothing may poll or charge through it.
    Lent,
};

/// Whether a store takes calls into it (runtime::invokeChecked()). Closed while a typed host function whose
/// call settles nothing (a leaf, or a re-entry callable) runs through the generic host path, which every
/// engine but the compiled one calls it through and which lends no budget (BudgetState::Lent) to tell such a
/// call by: a call into the store from it is refused there as the compiled engine refuses one made while the
/// budget is lent (owner ruling 1 of #416 milestone 2). CallsInScope sets it.
enum class CallsIn : uint8_t
{
    Open,   ///< A call into the store runs.
    Closed, ///< A call into the store is refused, HostFailure{LeafReentry}, nothing run or charged.
};

/// The two states every frame's charge and release Require (Store::chargeFrame(), releaseFrame()): no poll
/// observer running, and the budget Settled. Both are zero then, and they share one 16-bit word, so that a
/// frame tests both with one compare instead of two (issue #44); a violation is then named by the check that
/// fails, the observer's first.
struct FrameAdmission
{
    BudgetState budget = BudgetState::Settled;           ///< Who holds the steps and stack values left.
    PollObservation observation = PollObservation::Idle; ///< Whether the poll observer is running.
};

static_assert(sizeof(FrameAdmission) == sizeof(uint16_t) && std::is_trivially_copyable_v<FrameAdmission>,
              "FrameAdmission is one 16-bit word, which Store::requireFrameAdmitted() reads whole");
static_assert(std::to_underlying(BudgetState::Settled) == 0 && std::to_underlying(PollObservation::Idle) == 0,
              "a frame is admitted where FrameAdmission's word is zero");

/// A function instance: a module's function, or a host function.
struct FunctionInstance
{
    TypeId typeId; ///< Its type's identity in the store (Store::type), which call_indirect compares.
    uint32_t moduleInstance; ///< A module function: the instance that defines it.
    uint32_t codeIndex;      ///< A module function: its index in that module's code section.
    /// A host function: its implementation, shared with whoever else holds it; null for a module
    /// function.
    std::shared_ptr<IHostFunction> host;
    /// typeId's function type, set by the store as it adds the function (Store::functionType() reads it):
    /// the types never move, and a function's is always a function type, which the store checks once here
    /// rather than at every call.
    binary::FuncType const* type = nullptr;
    /// A host function that reads or writes a context slot: its access (IHostFunction::contextSlot()), which
    /// the store copies as it adds the function, so that a call tells one without asking the implementation.
    std::optional<ContextSlotAccess> contextSlot = std::nullopt;

    /// Whether this is a host function.
    /// @return Whether host is set.
    [[nodiscard]] bool isHost() const noexcept { return host != nullptr; }
};

/// A table instance: its type, and its slots.
///
/// How many slots there are is private, so that only the store, which charges growth against its budget,
/// changes it; it keeps view() current with every change (Store::growTable()). What a slot holds anyone with
/// the table may write, but only with a slot a store made (RefSlot, Store::slotOf()), so that a slot's row
/// is always its word's.
class TableInstance
{
  public:
    /// @param type Its type as allocated.
    /// @param slots Its slots.
    TableInstance(binary::TableType type, std::vector<RefSlot> slots) noexcept;

    /// A move keeps the slots' storage, so the view moves with them; the moved-from table is left with
    /// no slots and a view of none. Unlike MemoryInstance, whose storage is behind a pointer, the moves
    /// are written out, so that neither side's view is a copy of the other's.
    TableInstance(TableInstance&& other) noexcept;
    /// @copydoc TableInstance(TableInstance&&)
    TableInstance& operator=(TableInstance&& other) noexcept;
    TableInstance(TableInstance const&) = delete;
    TableInstance& operator=(TableInstance const&) = delete;
    ~TableInstance() = default;

    binary::TableType type; ///< Its type as allocated; its current size is size().

    /// How many slots it has.
    /// @return The count.
    [[nodiscard]] std::size_t size() const noexcept { return _slots.size(); }

    /// The reference slot @p index holds.
    /// @param index A slot's index (checked: below size()).
    /// @return The reference, in its stored form.
    [[nodiscard]] Ref element(std::size_t index) const noexcept;

    /// Its slots, which a guest or the embedder may write, with slots a store made, but never resize.
    /// @return The slots; valid until the next growTable() of the table.
    [[nodiscard]] std::span<RefSlot> slots() noexcept { return _slots; }

    /// @copydoc slots()
    [[nodiscard]] std::span<RefSlot const> slots() const noexcept { return _slots; }

    /// Its slots as generated code reads them, at an address stable for the table's lifetime: always
    /// slots()'s data and size, since growTable() updates it whenever they change.
    /// @return The view.
    [[nodiscard]] TableView const& view() const noexcept { return _view; }

  private:
    friend class Store;

    /// Makes the view what the slots are now.
    void refreshView() noexcept;

    std::vector<RefSlot> _slots; ///< Its slots.
    TableView _view;             ///< The slots' data and size (view()).
};

/// A memory instance: its type, and its storage: from the store's IMemoryAllocator for an unshared memory, a
/// SharedLinearMemory for a shared one, which several stores may hold.
///
/// The storage is private, so that a const instance reads its bytes only as const, and only the store,
/// which charges growth against its budget, grows it.
class MemoryInstance
{
  public:
    /// An unshared memory.
    /// @param type Its type as allocated; unshared (checked).
    /// @param memory Its storage (checked: not null).
    ///
    /// Unlike TableInstance, it keeps the implicit moves: the storage sits behind a pointer that a move
    /// hands over, so the view copied with it stays the moved-to instance's. The moved-from instance
    /// holds no storage and a stale view: it may only be destroyed or assigned to.
    MemoryInstance(binary::MemoryType type, std::unique_ptr<ILinearMemory> memory);

    /// A shared memory, defined by the store or imported from another.
    /// @param memory The memory (checked: not null); its type is this instance's.
    /// @param chargedBytes What the store charged for it against StoreLimits::maxMemoryBytes: its
    ///                     effective maximum where the store defined it, 0 where it imported it (D4).
    MemoryInstance(std::shared_ptr<SharedLinearMemory> memory, uint64_t chargedBytes);

    binary::MemoryType type; ///< Its type as allocated; its size is sizeBytes() / pageSize(type).

    /// Its contents, a whole number of pages; re-fetched after every grow and host call. Precondition
    /// (checked): the memory is unshared. A shared memory's bytes are no span, as a span would invite a data
    /// race (D5): its callers use shared() and its primitives, and the lint row shared-memory-bytes lists
    /// every caller with how it checks the sharing.
    /// @return The storage's bytes.
    [[nodiscard]] std::span<std::byte> bytes() noexcept
    {
        Require(_memory != nullptr);
        return _memory->bytes();
    }

    /// @copydoc bytes()
    [[nodiscard]] std::span<std::byte const> bytes() const noexcept
    {
        Require(_memory != nullptr);
        return std::as_const(*_memory).bytes();
    }

    /// Its contents, as bytes() returns them, without bytes()'s check: for the interpreter's hot paths, where
    /// lowering or a test the caller just made decided the memory is unshared (the lint row
    /// shared-memory-bytes lists each caller with that decision). Precondition (unchecked): the memory is
    /// unshared.
    /// @return The storage's bytes.
    [[nodiscard]] std::span<std::byte> unsharedBytes() noexcept { return _memory->bytes(); }

    /// @copydoc unsharedBytes()
    [[nodiscard]] std::span<std::byte const> unsharedBytes() const noexcept
    {
        return std::as_const(*_memory).bytes();
    }

    /// Its shared memory, if it is shared.
    /// @return The memory; null for an unshared one.
    [[nodiscard]] std::shared_ptr<SharedLinearMemory> const& shared() const noexcept { return _shared; }

    /// Its size in bytes, of either storage: a shared memory's a seq_cst load of its length, which an
    /// agent of another store may grow at any time.
    /// @return The bytes, a whole number of pages.
    [[nodiscard]] uint64_t sizeBytes() const noexcept
    {
        return _shared != nullptr ? _shared->sizeBytes() : std::as_const(*_memory).bytes().size();
    }

    /// Its storage, read-only: its tail and guard past the end (keepsItsTail()). Precondition (checked): the
    /// memory is unshared.
    /// @return The storage.
    [[nodiscard]] ILinearMemory const& storage() const noexcept
    {
        Require(_memory != nullptr);
        return *_memory;
    }

    /// Its bytes as generated code reads them, at an address stable for the memory's lifetime: an unshared
    /// memory's always bytes()'s data and size, since a grow, the only change to either
    /// (ILinearMemory::grow()), updates it, and while Store::memoryGeneration() is unchanged, so is every
    /// unshared memory's view. A shared memory's is the one its SharedLinearMemory embeds
    /// (SharedLinearMemory::view()), whose length is the memory's own atomic: every store sharing it reads
    /// the same view (D4).
    /// @return The view.
    [[nodiscard]] MemoryView const& view() const noexcept
    {
        return _shared != nullptr ? _shared->view() : _view;
    }

  private:
    friend class Store;

    /// Grows the storage to @p newBytes, zeroed, asking it for the tail the new size needs
    /// (ILinearMemory::grow(), GrowRequest), and updates the view: only the store, which charges the growth
    /// against its budget, grows a memory. A storage that cannot keep that tail refuses with Guard.
    /// Preconditions (checked), the storage's contract: a grow it grants leaves exactly @p newBytes and the
    /// tail (keepsItsTail()), one it refuses leaves the bytes where and as large as they were (where only if
    /// there are any: an empty view views nothing), so that the view and the store's generation stay true; a
    /// refusal could not undo a grow already made. Precondition (checked): the memory is unshared.
    /// @param newBytes The new size in bytes.
    /// @return Nothing, or the storage's refusal.
    [[nodiscard]] std::expected<void, Refusal> grow(uint64_t newBytes) noexcept;

    /// What the store charged for it: an unshared memory's size, a shared one's charge at creation.
    [[nodiscard]] uint64_t chargedBytes() const noexcept
    {
        return _shared != nullptr ? _sharedCharge : std::as_const(*_memory).bytes().size();
    }

    std::unique_ptr<ILinearMemory> _memory; ///< An unshared memory's storage; null for a shared one.
    /// An unshared memory's bytes' data and size (view()); empty for a shared one, whose view is its
    /// SharedLinearMemory's.
    MemoryView _view {};
    std::shared_ptr<SharedLinearMemory> _shared; ///< A shared memory; null for an unshared one.
    uint64_t _sharedCharge = 0;                  ///< What the store charged for a shared memory.
};

/// A global instance: its type and its raw cell, the value's two words (RawValue), which every engine
/// reads and writes in the same encoding, generated code in place.
struct GlobalInstance
{
    binary::GlobalType type; ///< Its type.
    RawValue cell;           ///< Its current value, encoded (encodeValue()).

    /// Its current value, decoded as its type.
    /// @return The value.
    [[nodiscard]] Value value() const noexcept { return decodeValue(cell, type.type); }

    /// Makes @p value its current value. Preconditions (checked): @p value is of its type's kind, as
    /// validation guarantees global.set's operand and the embedder's checked writes are, and a null names
    /// no concrete type (encodeWords()): every entry point stores it normalized (normalizedNull()).
    /// @param value The value.
    void assign(Value const& value) noexcept
    {
        Require(kindOf(value) == type.type.kind);
        cell = encodeValue(value);
    }
};

/// A tag instance: what marks an exception, and the types of the payload it carries.
///
/// It names its type by TypeId only, as a FunctionInstance does: Store::type() reads the type, whose
/// params are the payload's types. A copy per tag would make a module of many tags of one wide type
/// cost the store memory of the tag count times the type's size.
struct TagInstance
{
    TypeId typeId = 0; ///< Its type's identity in the store, which an import of it must name.
};

/// An exception instance: what throw allocates, and an exnref refers to.
struct ExceptionInstance
{
    TagAddr tag = 0;            ///< The tag it was thrown with; handlers catch by it.
    std::vector<Value> payload; ///< The tag's params' values, in order.
};

/// An external value: an entity of the store an import binds to or an export names.
struct ExternValue
{
    binary::ExternKind kind; ///< The kind of entity.
    uint32_t address;        ///< Its address in the store, in the address space of kind.

    bool operator==(ExternValue const&) const = default;
};

/// A module instance: a module's entities, as store addresses in its index spaces' order.
struct ModuleInstance
{
    /// The validated module it instantiates, whose frame shapes give its functions' stack costs; null
    /// only for a module instance the embedder assembled, which has no code (Store::addModuleInstance()
    /// checks it).
    std::shared_ptr<validate::ValidatedModule const> validated;
    std::shared_ptr<binary::Module const> module; ///< validated's module, sharing its ownership.

    /// The code its executor runs, made of validated by that executor's engine, sharing its ownership;
    /// null for the reference engine, which runs the validated module itself, and for a module
    /// instance the embedder assembled.
    std::shared_ptr<ModuleCode const> code;

    std::vector<TypeId> types;       ///< Its type section's types, by type index.
    std::vector<FuncAddr> functions; ///< The function index space: imports first.
    std::vector<TableAddr> tables;   ///< The table index space: imports first.
    std::vector<MemAddr> memories;   ///< The memory index space: imports first.
    std::vector<GlobalAddr> globals; ///< The global index space: imports first.
    std::vector<TagAddr> tags;       ///< The tag index space: imports first.

    /// The element segments' references, by segment index; nullopt once dropped.
    std::vector<std::optional<std::vector<Ref>>> elements;

    /// The data segments' bytes, viewing module, by segment index; nullopt once dropped.
    std::vector<std::optional<std::span<std::byte const>>> data;

    /// Its exports, in the module's order.
    std::vector<std::pair<std::string, ExternValue>> exports;

    /// What the stops of its debug code read; null where its store has no debugger, and nothing stops. Set by
    /// its executor before any of its code runs (ICodeExecutor::prepareInstance()).
    InstanceDebugState const* debug = nullptr;
};

/// The services a store reaches the host through, injected at construction.
struct StoreServices
{
    /// Allocates every linear memory of the store; referenced, so it must outlive the store.
    IMemoryAllocator& allocator;

    /// The layout guard-page code relies on (std::nullopt: explicit bounds checks, which rely on
    /// nothing). Each memory must then provide what memoryRequirementsFor() derives from it for the
    /// memory's type, or is refused with Guard: none for memory64 and custom page sizes, which stay
    /// explicitly checked. Precondition (checked): well-formed (isWellFormed()).
    std::optional<MemoryLayout> guardPageLayout = std::nullopt;

    /// Observes every poll (Store::poll()); none when null. Referenced, so it must outlive the store.
    IPollObserver* pollObserver = nullptr;

    /// What an executor of debug code (DebugCode::Emitted) tells of the guest; none when null. Referenced, so
    /// it must outlive the store.
    IDebugHook* debugHook = nullptr;

    /// How the invocations' floating-point scopes read and set the rounding mode: the C library's,
    /// unless a test stands in another (FloatEnvironmentScope). Referenced, so it must outlive the store.
    IRoundingMode* roundingMode = &libraryRoundingMode();

    /// The store's dispatch rows (Store::dispatchRows()), for an executor whose code calls through them
    /// (DispatchRows::Kept), reserved for StoreLimits::maxFunctionInstances functions; none otherwise, so
    /// that the interpreters' stores reserve none.
    std::optional<DispatchRowTable> dispatchRows = std::nullopt;

    /// Reserves the address space of every shared memory the store defines. Referenced, so it must outlive
    /// the store; never null (checked).
    ///
    /// Wired with a global by default, a documented exception to configuration at construction: the default
    /// is the bare runtime::Store's, the tests' and CompileOne's (some 180 constructions), and is
    /// reservedSharedMemoryAllocator(), over a process-wide SystemVirtualMemory that bypasses
    /// EngineConfig::virtualMemory. Every api path injects its engine's allocator
    /// (Engine::sharedMemoryAllocator()), so no embedder's store reaches the default. Follow-up: make the
    /// field required and give the tests a runtime::testing helper.
    ISharedMemoryAllocator* sharedAllocator = &reservedSharedMemoryAllocator();

    /// The limits of every shared memory the store defines (SharedMemoryLimitTable). Its maxBytes does not
    /// cap them: only what is left of StoreLimits::maxMemoryBytes does (D4).
    SharedMemoryOptions sharedMemoryOptions {};

    /// What every wait of the store parks through and measures its deadline on (D7): the process's slice
    /// waiter on the steady clock, unless an embedder or a test stands in another, such as an environment
    /// parking on a wake seam (SystemWaitEnvironment::create()). Its interrupt wake, if any, is the store's
    /// Interrupter's. Referenced, so it must outlive the store; never null (checked).
    IWaitEnvironment* waitEnvironment = &systemWaitEnvironment();

    /// What a wait does when a guest would park (D8). Suspend comes with a waitEnvironment whose waiter parks
    /// a fiber (ParkTarget::Fiber), and such an environment with Suspend: the constructor checks both.
    WaitPolicy waitPolicy = WaitPolicy::Block;

    /// What the GC heap reserves its halves from: the host's allocator, unless a host or a test injects
    /// another. Referenced, so it must outlive the store; never null.
    garbagecollection::IHeapMemory* heapMemory = &garbagecollection::hostHeapMemory();

    /// Builds the store's collector, once, at construction: the Cheney copying collector by default (D4). A
    /// factory rather than a collector, so that the services stay copyable; a test injects another, as a
    /// StressCollector over a poisoning copying collector. Never null.
    std::unique_ptr<garbagecollection::ICollector> (*collector)() =
        garbagecollection::CollectorTable[std::to_underlying(garbagecollection::CollectorKind::Copying)]
            .factory;

    /// The store's tag in the handles its host roots give out (D9): from 1 to MaxStoreTag, assigned by the
    /// api's engine so that another store's handle is told apart (RefError::WrongStore).
    StoreTag storeTag = 1;

    /// The generation a new host-root slot starts at: 1, but for a test that starts it just below
    /// RetiredGeneration, to see a slot retired before its generation wraps.
    uint32_t firstHostRootGeneration = 1;
};

/// How Store::allocateArray() fills a new array's elements.
enum class ArrayFill : uint8_t
{
    Default, ///< Every element its type's default: zero, or a null of its heap (array.new_default).
    Repeat,  ///< Every element the one pending value (array.new).
    Each,    ///< Element i the pending value i (array.new_fixed).
    Bytes,   ///< The elements' stored bytes, little-endian, in order, from ArrayInit::bytes (array.new_data).
};

/// What Store::allocateArray() fills a new array with.
struct ArrayInit
{
    ArrayFill fill = ArrayFill::Default; ///< How.
    /// ArrayFill::Bytes's bytes, as many as the elements take (length times their storage size); they never
    /// lie in the GC heap, which an allocation may move.
    std::span<std::byte const> bytes {};
};

/// The store: every function, table, memory, global and module instance, addressed by index.
///
/// Instances are never removed, and adding one never moves the others, so a reference to an
/// instance stays valid as long as the store. There are two exceptions: releaseTrailing(), which drops
/// the tables and memories of an instantiation that failed before anything referred to them; and the
/// exceptions, which a collection reclaims once nothing reaches them (addException()), their slots staying
/// where they are.
///
/// Every resource a guest can claim is capped by the store's StoreLimits, fixed at construction: the
/// counts of memories, tables, instances and tags, the bytes of all memories and the elements of all
/// tables together, and the type units of the interned types. The store keeps running totals, which
/// allocation and growth charge.
class Store
{
  public:
    /// Constructs an empty store.
    /// @param limits What execution and the store's entities may claim.
    /// @param services What the store allocates memories through and who observes its polls;
    ///                 referenced, so they must outlive the store.
    explicit Store(StoreLimits limits, StoreServices services);

    /// A store's instances are addressed by index and its types handed out by reference (type()),
    /// so it stays where it was constructed: it is neither copied nor moved.
    Store(Store const&) = delete;
    Store(Store&&) = delete;
    Store& operator=(Store const&) = delete;
    Store& operator=(Store&&) = delete;
    /// Preconditions (checked): it runs on the thread's own context; no invocation is held there
    /// (SharedInvocationScope, abandonHeldInvocations()); and none is in progress or held on any other
    /// context (a fiber suspended in one).
    ~Store();

    /// Interns a recursion group: the TypeId of the first type of the group equal to it, added if there
    /// is none, the group's other types at the TypeIds that follow. Groups are equal iso-recursively,
    /// type by type in group form (binary::groupForm()), so equal groups of two modules share their
    /// TypeIds position by position, and a type equal in shape to one of another group, or of another
    /// position, does not share it. A group added gets the next TypeIds, typeCount() before the call
    /// onwards, so that instantiation can tell the TypeIds a module's types will get before it interns
    /// them, and charges its typeUnits() against StoreLimits::maxTypes.
    ///
    /// Precondition (checked): @p group is in group form: every reference out of it a TypeId of this
    /// store, every reference into it binary::intraGroupReference() of a position within it, as
    /// interning a module's groups in order makes them.
    /// @param group The group's types, in order, in group form.
    /// @return The TypeId of its first type; LimitExceeded of Types when the group is new and its type
    ///         units exceed those left.
    [[nodiscard]] std::expected<TypeId, LimitExceeded> internRecursionGroup(
        std::span<binary::SubType const> group);

    /// Looks a recursion group up without interning it.
    /// @param group The group's types, in order, in group form (internRecursionGroup()).
    /// @return The TypeId of its first type, or nullopt when no equal group is interned.
    [[nodiscard]] std::optional<TypeId> findRecursionGroup(std::span<binary::SubType const> group) const;

    /// Interns a function type as a recursion group of its own, final and with no supertype: what a host
    /// function's type and every type of a module without GC is, so such types share their TypeId
    /// across modules and the host exactly when they are equal.
    ///
    /// Precondition (checked): @p type is in store form, every concrete type index in it a TypeId of
    /// this store; and a new type fits the type budget: unlike addHostFunction(), which refuses a type
    /// past it, this is for callers that know it fits.
    /// @param type The type, in store form.
    /// @return Its TypeId: equal for equal types.
    [[nodiscard]] TypeId internType(binary::FuncType type);

    /// Looks a function type up as a recursion group of its own (internType()) without interning it.
    /// @param type The type, in store form.
    /// @return Its TypeId, or nullopt when no equal type is interned.
    [[nodiscard]] std::optional<TypeId> findType(binary::FuncType const& type) const;

    /// How many types are interned: the TypeId the next new type gets.
    /// @return The number of interned types.
    [[nodiscard]] TypeId typeCount() const noexcept;

    /// Every two types the store's group lookups have compared so far (internRecursionGroup(),
    /// findRecursionGroup(), and the comparator groupOrder() hands out): the measure their O(log n)
    /// lookup is stated in, which a test bounds so that a linear scan of the groups would show.
    /// @return The comparisons made since the store was constructed.
    [[nodiscard]] uint64_t groupComparisons() const noexcept { return _groupComparisons; }

    /// The order the store's group lookups use, counting into groupComparisons(): for a caller that
    /// keeps groups of its own beside the store's, as instantiation does with the groups a module adds.
    /// @return A transparent lexicographic order of groups in group form; valid as long as the store.
    [[nodiscard]] binary::GroupOrder groupOrder() const noexcept
    {
        return binary::GroupOrder { &_groupComparisons };
    }

    /// The supertype display of the type with TypeId @p id (D11). Displays live in a StableVector, so the
    /// reference, and its ancestors' storage, stay valid while more types are interned, even by a
    /// re-entrant instantiation in the middle of a call.
    ///
    /// Precondition (checked): it exists.
    /// @param id The type's identity.
    /// @return Its display.
    [[nodiscard]] TypeDisplay const& display(TypeId id) const
    {
        Require(id < _displays.size());
        return _displays[id];
    }

    /// Whether the type @p sub is the type @p super or declared below it, transitively: the display
    /// check, depth(super) <= depth(sub) and display(sub)[depth(super)] == super, O(1) whatever the depth.
    ///
    /// Precondition (checked): @p sub is interned. @p super may be a TypeId not interned yet, as
    /// instantiation hands out before it interns a module's groups; no interned type lies below it.
    /// @param sub The TypeId of the type a value has.
    /// @param super The TypeId of the type required of it.
    /// @return Whether a reference to @p sub may stand where one to @p super is required.
    [[nodiscard]] bool isTypeSubtype(TypeId sub, TypeId super) const noexcept
    {
        Require(sub < _displays.size());
        return isSubtypeByDisplay(displayIndex(), sub, super);
    }

    /// The address of every type's supertype display, by TypeId (isSubtypeByDisplay()): what an engine reads
    /// a display through between safepoints. The displays never move; the index may, when a type is interned,
    /// which a host function may do in the middle of a call, so an engine takes it again after every call.
    /// @return The index, valid until the next interning.
    [[nodiscard]] DisplayIndex displayIndex() const noexcept
    {
        auto const addresses = _displays.addresses();
        return DisplayIndex { addresses.data(), addresses.size() };
    }

    /// What interning @p type anew charges against StoreLimits::maxTypes: what it holds, and its supertype
    /// display (D10, D11), depth + 1 TypeIds. A display is bounded by binary::MaxSubtypeDepth, so the
    /// charge is too.
    /// @param type The type.
    /// @param depth Its subtyping depth (subtypeDepths()): 0 for a type without a supertype.
    /// @return depth + 1, plus its params and results for a function type, its fields for a struct type,
    ///         and 1 for an array type, its one element type counted as a field.
    [[nodiscard]] static uint64_t typeUnits(binary::SubType const& type, uint32_t depth) noexcept;

    /// What interning recursion group @p group anew charges against StoreLimits::maxTypes.
    ///
    /// Precondition (checked): @p depths holds one depth per type of @p group.
    /// @param group The group's types.
    /// @param depths Their subtyping depths, position by position (subtypeDepths()).
    /// @return The sum of their typeUnits().
    [[nodiscard]] static uint64_t typeUnits(std::span<binary::SubType const> group,
                                            std::span<uint32_t const> depths) noexcept;

    /// The subtyping depth of each type of recursion group @p group: 0 for a type without a supertype,
    /// one more than its supertype's otherwise, as its display will have it once interned.
    ///
    /// Precondition (checked): @p group is in group form (internRecursionGroup()), and each supertype in
    /// it is interned, pending, or a type before it in the group.
    /// @param group The group's types, in order, in group form.
    /// @param pending The depths of the types to be interned before @p group, from TypeId typeCount() on,
    ///                as an instantiation hands their TypeIds out before it interns them.
    /// @return One depth per type of @p group.
    [[nodiscard]] std::vector<uint32_t> subtypeDepths(std::span<binary::SubType const> group,
                                                      std::span<uint32_t const> pending = {}) const;

    /// The type with TypeId @p id. Precondition (checked): it exists.
    /// @param id The type's identity.
    /// @return The type, every reference a TypeId; the reference stays valid as long as the store.
    [[nodiscard]] binary::SubType const& subType(TypeId id) const
    {
        Require(id < _types.size());
        return *_types[id];
    }

    /// The function type with TypeId @p id. Precondition (checked): it exists and is a function type, as
    /// a function's and a tag's are. Defined inline, as the lookups every call from the host or between
    /// guests makes are (function(), functionType(), moduleInstance()).
    /// @param id The type's identity.
    /// @return The type, in store form; the reference stays valid as long as the store.
    [[nodiscard]] binary::FuncType const& type(TypeId id) const
    {
        auto const* const function = binary::asFuncType(subType(id));
        Require(function != nullptr);
        return *function;
    }

    /// Adds a host function, interning its type as a recursion group of its own, final and with no
    /// supertype (internRecursionGroup()), as internType() does.
    ///
    /// The type budget is shared with the guests' modules, which may have used most of it, so a new
    /// type past what is left of it is refused rather than a failed precondition.
    /// @param type Its type, in store form (checked).
    /// @param function Its implementation; must not be null (checked).
    /// @return Its address; LimitExceeded of Types when its type is new and its type units exceed
    ///         those left, or of Functions when the store holds StoreLimits::maxFunctionInstances already; or
    ///         an AllocationFailure of kind Func when its dispatch row could not be committed
    ///         (reserveFunctions()).
    [[nodiscard]] std::expected<FuncAddr, AllocationError> addHostFunction(
        binary::FuncType type, std::shared_ptr<IHostFunction> function);

    /// Adds a module function. Precondition (checked): room for it was made (reserveFunctions()), as
    /// instantiation makes it for an instance's functions before it changes the store.
    /// @param typeId Its type, interned already.
    /// @param moduleInstance The instance that defines it.
    /// @param codeIndex Its index in that module's code section.
    /// @return Its address.
    [[nodiscard]] FuncAddr addModuleFunction(TypeId typeId, uint32_t moduleInstance, uint32_t codeIndex);

    /// Adds a table of type.limits.min slots, each holding @p init, and charges them against
    /// StoreLimits::maxTableElements.
    ///
    /// Throws std::bad_alloc only when recording the table runs out of memory, and then leaves the store
    /// unchanged: nothing recorded, nothing charged.
    /// @param type Its type.
    /// @param init What every slot starts with.
    /// @return Its address; LimitExceeded when the store holds StoreLimits::maxTables tables already or
    ///         its slots exceed the elements left; otherwise an AllocationFailure when its size is
    ///         past its type's reach (TypeMaximum) or allocation fails (HostMemory).
    [[nodiscard]] std::expected<TableAddr, AllocationError> addTable(binary::TableType type, Ref init);

    /// Adds a zeroed memory of type.limits.min pages, allocated by the store's IMemoryAllocator, and
    /// charges its bytes against StoreLimits::maxMemoryBytes.
    ///
    /// Throws std::bad_alloc only when recording the memory runs out of memory, and then leaves the store
    /// unchanged: nothing recorded, nothing charged, the memory freed.
    ///
    /// A shared type (binary::Sharing::Shared) makes a SharedLinearMemory instead, through
    /// StoreServices::sharedAllocator, reserved for the store's bounds strategy (sharedBoundsStrategyFor())
    /// at its effective maximum: its declared maximum clamped to what is left of maxMemoryBytes less
    /// @p reservedBytes (not to
    /// SharedMemoryOptions::maxBytes, an embedder-created memory's cap) and to the reservable address space.
    /// The store charges that effective maximum once, now, and nothing for its grows (D4); a clamp is noted
    /// in growthRecord().sharedMaximum().
    ///
    /// Precondition (checked): type.pageSizeLog2 is below binary::PageSizeLog2Limit, so that the page
    /// size is a u64, as the decoder guarantees for every module's memory; and a shared type declares a
    /// maximum, as the validator ensures.
    /// @param type Its type.
    /// @return Its address; LimitExceeded when the store holds StoreLimits::maxMemories memories
    ///         already or its bytes exceed those left; otherwise an AllocationFailure: TypeMaximum when
    ///         its size is past its type's reach, the allocator's refusal (Embedder, HostMemory), or
    ///         Guard when the memory provides less guard or reach than its type requires under
    ///         StoreServices::guardPageLayout (memoryRequirementsFor()), or its tail and guard together less
    ///         than its MemoryRequest::requiredTailBytes. A shared memory's minimum past
    ///         its clamped maximum is refused as its clamp's grow refusal (MaximumClampTable).
    /// @param reservedBytes The bytes of maxMemoryBytes a shared memory's clamp leaves to the memories its
    ///        caller adds after it: the minimum bytes of an instance's later memories, so that the
    ///        instance's checkInstanceDemand() holds; ignored for an unshared memory, which takes only its
    ///        minimum.
    [[nodiscard]] std::expected<MemAddr, AllocationError> addMemory(binary::MemoryType type,
                                                                    uint64_t reservedBytes);

    /// addMemory() leaving no bytes to later memories: one added on its own, as an embedder defines one.
    /// @param type Its type.
    /// @return As addMemory(type, 0).
    [[nodiscard]] std::expected<MemAddr, AllocationError> addMemory(binary::MemoryType type)
    {
        return addMemory(type, 0);
    }

    /// Adds a shared memory another store made, as an import of it does (D4): the memory itself, not a
    /// copy, so a grow in either store is seen by both. It charges one memory against
    /// StoreLimits::maxMemories and no bytes: its creator was charged its effective maximum.
    ///
    /// Throws std::bad_alloc only when recording the memory runs out of memory, and then leaves the store
    /// unchanged.
    /// @param memory The memory (checked: not null).
    /// @return Its address in this store; LimitExceeded of Memories when the store holds maxMemories
    ///         already; AllocationFailure of Guard when this store's bounds strategy for it needs more
    ///         address space than its reservation covers (a guard-page store importing an explicitly
    ///         checked memory).
    [[nodiscard]] std::expected<MemAddr, AllocationError> importSharedMemory(
        std::shared_ptr<SharedLinearMemory> memory);

    /// Adds a global. Precondition (checked): @p value is of type.type's kind (GlobalInstance::assign()).
    ///
    /// Throws std::bad_alloc only when recording the global runs out of memory, and then leaves the store
    /// unchanged.
    /// @param type Its type.
    /// @param value Its initial value, of type.type.
    /// @return Its address.
    [[nodiscard]] GlobalAddr addGlobal(binary::GlobalType type, Value value);

    /// Adds a tag.
    /// @param typeId Its type, interned already (checked).
    /// @return Its address: a new tag, distinct from every other, whatever its type; LimitExceeded of
    ///         Tags when the store holds StoreLimits::maxTags tags already, which guests' modules
    ///         share with the embedder.
    [[nodiscard]] std::expected<TagAddr, LimitExceeded> addTag(TypeId typeId);

    /// Allocates an exception, as throw does, or as a host function may to throw one.
    ///
    /// When the arena is full (either cap below), it first collects (collect(),
    /// CollectionCause::ExceptionArenaFull): every exception reachable from the roots, through payloads, is
    /// kept, and the rest reclaimed, their addresses reused by later allocations, the lowest first. The roots
    /// are the store's (escaped exceptions, globals, tables of the any, extern and exn hierarchies, element
    /// segments), the registered root sources (rootSources(): the executors' stacks), the host's handles
    /// (hostRoots()), and @p payload. An address the embedder keeps past the next allocation must be escaped
    /// (markEscaped()). It collects under a host function too: what a host holds of the store is a handle or
    /// an escaped exception (D9).
    ///
    /// The collection polls at PollSite::Collection, charging no step: only an interrupt stops it, and a
    /// stopped collection has reclaimed nothing (the copying collector pauses, the null one abandons it).
    ///
    /// Precondition (checked): no collection is paused (completePausedCollection()).
    /// @param tag The tag it is thrown with; must exist (checked).
    /// @param payload The values it carries, of the tag's params' types (checkValues(), checked).
    /// @return Its address; ExceptionLimitExceeded when the store holds StoreLimits::maxExceptions
    ///         live exceptions, or their payloads would exceed StoreLimits::maxExceptionValues, even
    ///         after a collection; or Interrupted when a poll stopped the collection.
    [[nodiscard]] std::expected<ExnAddr, Trap> addException(TagAddr tag, std::vector<Value> payload);

    /// Escapes the exception @p value refers to, when it is an exnref of a live exception: no collection
    /// reclaims it, nor the exceptions its payload refers to, for the rest of the store's life. What
    /// reaches the embedder or a host past its frame is escaped, so its address can never dangle or
    /// name another exception later. Any other value is left alone.
    /// @param value The value.
    void markEscaped(Value const& value) noexcept;

    /// How many exceptions the store holds: allocated and not reclaimed by a collection.
    /// @return Their count, which StoreLimits::maxExceptions caps.
    [[nodiscard]] std::size_t liveExceptions() const noexcept;

    /// Adds a module instance.
    ///
    /// Precondition (checked): the store holds fewer than StoreLimits::maxInstances instances, as
    /// instantiation checks (checkInstanceDemand()); and the instance has a validated module, or a
    /// module of no code, or none.
    /// @param instance The instance; the module and its entities' addresses, as far as allocated.
    /// @return Its address.
    [[nodiscard]] uint32_t addModuleInstance(ModuleInstance instance);

    /// Checks that one more module instance, and what it will allocate, fits every limit the store
    /// caps: the instance count, the memory, table and tag counts, the memories' bytes, the tables'
    /// elements and the type units, each against what is left of it. Charges nothing: allocating
    /// (addMemory(), addTable(), internType(), addTag(), addModuleInstance()) does.
    /// @param demand What the instance will claim beyond itself.
    /// @return Nothing when it fits; otherwise the first limit, in Limit order, it would exceed.
    [[nodiscard]] std::expected<void, LimitExceeded> checkInstanceDemand(InstanceDemand const& demand) const;

    /// The limits the store was constructed with.
    /// @return Its StoreLimits.
    [[nodiscard]] StoreLimits const& limits() const noexcept { return _limits; }

    /// The traits of the store's collector (StoreServices::collector).
    [[nodiscard]] garbagecollection::CollectorTraits collectorTraits() const noexcept
    {
        return _collector->traits();
    }

    /// The write barrier of the store's collector (CollectorTraits::barrier), which is fixed with it: read
    /// once at construction, so that every invocation's entry, which keeps it, makes no virtual call.
    /// @return Its barrier.
    [[nodiscard]] garbagecollection::BarrierKind collectorBarrier() const noexcept
    {
        return _collectorBarrier;
    }

    /// Whether a struct or array type was ever interned in the store: until one is, no GC object can exist
    /// in it (an object is of such a type), so neither a host call's arguments nor its results hold one.
    /// @return Whether one was.
    [[nodiscard]] bool hasObjectTypes() const noexcept { return _objectTypes == ObjectTypes::Interned; }

    /// Whether a collection is paused (D7): any heap access must complete it first.
    [[nodiscard]] bool isCollectionPaused() const noexcept { return _pausedCause.has_value(); }

    /// Completes a paused collection (D7), re-visiting every current root; nothing when none is paused. Every
    /// entry into guest code calls it first with PollMode::Polls, every host accessor that touches the roots
    /// with PollMode::None.
    /// @param mode Whether it polls: a guest entry polls, and may pause it again; a host accessor completes
    /// it.
    /// @return Nothing once none is paused; Interrupted when a poll paused it again.
    [[nodiscard]] std::expected<void, Trap> completePausedCollection(garbagecollection::PollMode mode)
    {
        // Every host call's return and every instantiation asks: inline, a load and a branch where nothing
        // is paused, as nothing ever is in a store whose code allocates no object.
        if (!_pausedCause.has_value()) [[likely]]
            return {};
        return resumePausedCollection(mode);
    }

    /// Collects the GC heap and the exception arena (D4, D8), under a host function too: what the host holds
    /// is a handle in the root table (hostRoots(), D9), the arguments of every host call in progress
    /// included.
    ///
    /// Precondition (checked): no collection is paused (completePausedCollection()).
    /// @param cause Why.
    /// @return Nothing once it completed, or found no room to copy into (nothing moved); Interrupted when a
    ///         poll stopped it, with nothing reclaimed.
    [[nodiscard]] std::expected<void, Trap> collect(garbagecollection::CollectionCause cause);

    /// How many collections ran to completion in the store's life, a resumed one counted once, when it
    /// completes: a stopped, a skipped or a refused one (no room to copy into) is not. What an embedder or a
    /// test reads to know a collection ran, as a small one does not poll (PollSite::Collection).
    /// @return Their count.
    [[nodiscard]] uint64_t completedCollections() const noexcept { return _completedCollections; }

    /// Allocates a struct of @p type in the GC heap (D4, D5): polls at PollSite::Allocation, charging a step
    /// per AllocationStepBytes of its size, meets a safepoint, and collects when the trigger is due or the
    /// heap has no room to grow into.
    ///
    /// Precondition (checked): no collection is paused; @p type names a struct type of the store; @p fields
    /// holds one value per field, of its storage type's value kind, and lies in no registered root source's
    /// cells (garbagecollection::RootSourceList::holdsCellIn()).
    /// @param type The struct type's TypeId.
    /// @param fields Its field values, in order: a span the caller owns, rooted and rewritten in place while
    ///               the allocation collects, never a view over a registered source's cells (D18).
    /// @return The new struct; or AllocationLimitExceeded when the heap holds no room for it within
    ///         maxGcHeapBytes, or the trap of a poll (Interrupted, StepLimitExceeded).
    [[nodiscard]] std::expected<Ref, Trap> allocateStruct(TypeId type, std::span<Value> fields);

    /// Allocates a struct of @p type in the GC heap as allocateStruct() does, every field its type's default:
    /// zero, or a null of its heap. What struct.new_default allocates, and what an engine that keeps its
    /// field values in roots of its own (the interpreter's frame slots) allocates before it writes them.
    ///
    /// Precondition (checked): no collection is paused; @p type names a struct type of the store.
    /// @param type The struct type's TypeId.
    /// @return The new struct; or AllocationLimitExceeded, or the trap of a poll.
    [[nodiscard]] std::expected<Ref, Trap> allocateDefaultStruct(TypeId type);

    /// Allocates an array of @p type and @p length elements in the GC heap, as allocateStruct() does a
    /// struct.
    ///
    /// Precondition (checked): no collection is paused; @p type names an array type of the store; @p pending
    /// holds one value for ArrayFill::Repeat, @p length for ArrayFill::Each, none otherwise, and lies in no
    /// registered root source's cells, as allocateStruct()'s fields; and @p init's bytes are the elements'
    /// exactly for ArrayFill::Bytes.
    /// @param type The array type's TypeId.
    /// @param length Its element count.
    /// @param init How its elements are filled.
    /// @param pending The values @p init reads, rooted and rewritten in place as allocateStruct()'s fields.
    /// @return The new array; or AllocationLimitExceeded, or the trap of a poll.
    [[nodiscard]] std::expected<Ref, Trap> allocateArray(TypeId type,
                                                         uint32_t length,
                                                         ArrayInit const& init,
                                                         std::span<Value> pending);

    /// The root sources registered with the store (RootCategory::Registrations): each invocation of every
    /// engine registers its stacks here (garbagecollection::RootSourceRegistration) for as long as it runs.
    [[nodiscard]] garbagecollection::RootSourceList& rootSources() noexcept { return _rootSources; }

    /// The object layouts of the store's struct and array types, by TypeId, as a collection reads them.
    [[nodiscard]] garbagecollection::IObjectLayouts const& objectLayouts() const noexcept
    {
        return _objectLayouts;
    }

    /// The store's GC heap (D4).
    [[nodiscard]] garbagecollection::Heap const& heap() const noexcept { return _heap; }

    /// The GC heap and the type displays as generated code reads them (P20b): at a stable address for the
    /// store's life, rewritten whenever the heap moves, flips, grows or bumps, and whenever types are
    /// interned.
    [[nodiscard]] GcHeapView const& gcHeapView() const noexcept { return _gcHeapView; }

    /// gcHeapView(), lent to generated code (a compiled executor's binding): from this call on, every publish
    /// opens an inline-allocation window past the bump pointer (GcHeapView::limit), zeroed ahead. A store no
    /// generated code reads keeps its limit at the bump pointer and zeroes nothing ahead, so interpreters
    /// allocate as they did before inline allocation existed.
    /// @return The view, at its stable address.
    [[nodiscard]] GcHeapView const& lendHeapViewToGeneratedCode() noexcept;

    /// The bytes generated code allocated inline, past the runtime (GcHeapView::limit), as the store adopted
    /// them: a statistic, counted toward the collection trigger as every other allocation's bytes are.
    [[nodiscard]] uint64_t inlineAllocatedBytes() const noexcept { return _inlineAllocatedBytes; }

    /// The GC heap's active half as an engine reads and writes objects through it (D12): valid until the next
    /// safepoint (an allocation, a call, a throw), after which an engine that keeps it reads it again.
    [[nodiscard]] garbagecollection::HeapWindow heapWindow() noexcept { return _heap.window(); }

    /// The first byte of the object at @p object, its header: what an engine reads and writes its fields and
    /// elements through, at its layout's offsets (objectLayouts()). Valid until the next safepoint (an
    /// allocation, a call, a throw), which may move the object.
    ///
    /// Precondition (checked): no collection is paused, and @p object is an object's offset (objectTypeAt()).
    /// @param object A struct's or an array's Ref::address.
    /// @return The object's first byte.
    [[nodiscard]] std::byte* objectAt(garbagecollection::HeapOffset object) noexcept;

    /// Reports a reference stored into the field or element at @p fieldOffset of the object at @p object to
    /// the collector's write barrier (D4, ICollector::recordStore()). Every engine calls it at each reference
    /// store (struct.set, array.set, array.fill, array.copy, array.init_elem) when collectorTraits().barrier
    /// is not BarrierKind::None; an allocation's own initialization is no such store.
    /// @param object The object's offset.
    /// @param fieldOffset The field's or element's offset from the object's start.
    void recordReferenceStore(garbagecollection::HeapOffset object, uint32_t fieldOffset)
    {
        _collector->recordStore(object, fieldOffset);
    }

    /// The store's collector (StoreServices::collector), as a test reads a decorator's record of it
    /// (garbagecollection::testing::RecordingBarrier).
    [[nodiscard]] garbagecollection::ICollector const& collector() const noexcept { return *_collector; }

    /// The TypeId an object's header names, when @p offset can be one: 8-aligned, in the active half, past
    /// its gap and before its bump offset, with a header naming an interned type. What checkValues() asks of
    /// a struct or an array reference a host hands in: it refuses an offset no allocation could have
    /// returned, though it cannot tell an object's start from an 8-aligned word inside one.
    /// @param offset A heap offset, as a struct's or an array's Ref::address.
    /// @return The TypeId, or nullopt.
    [[nodiscard]] std::optional<TypeId> objectTypeAt(garbagecollection::HeapOffset offset) const noexcept;

    /// The layout guard-page code relies on in this store (StoreServices::guardPageLayout).
    /// @return It; std::nullopt where every access is checked explicitly.
    [[nodiscard]] std::optional<MemoryLayout> const& guardPageLayout() const noexcept
    {
        return _guardPageLayout;
    }

    /// Whether the memory at @p address provides what code that accesses it as a memory of @p type relies on
    /// under guardPageLayout() (memoryRequirementsFor()): the check an imported memory meets at
    /// instantiation, as every memory meets it at allocation and after every grow.
    /// Precondition (checked): @p address is a memory of the store.
    /// @param address The memory.
    /// @param type The type its accessing code declares for it (an import's).
    /// @return Whether it provides the guard and the reach.
    [[nodiscard]] bool providesGuardPageLayout(MemAddr address,
                                               binary::MemoryType const& type) const noexcept;

    /// How much of @p limit the store holds: what an embedder reads before adding to a budget the
    /// guests share. StackValues reads the static costs of the frames in progress (chargeFrame()),
    /// NestedInvocations the invocations in progress (InvocationScope), and Steps the steps the
    /// latest outermost invocation took, which it keeps after the invocation ends. CallDepth is the
    /// executor's to count while it runs, so it reads 0.
    /// @param limit The limit.
    /// @return What the store holds of it, in the unit LimitTable names; at most its StoreLimits value.
    [[nodiscard]] uint64_t used(Limit limit) const noexcept;

    /// Charges a frame's static stack cost (StoreLimits::maxStackValues): what an executor does at
    /// every callee entry but a context.get's or context.set's (callContextSlot()), which has no frame. The
    /// charged sum is the store's, so it spans the invocations host functions nest: re-entry cannot multiply
    /// the cap. Precondition (checked): the budget is Settled (budgetState()).
    /// @param cost The frame's cost in stack values.
    /// @return Nothing, the cost charged; or Trap{CallStackExhausted}, nothing charged, when it
    ///         would exceed maxStackValues.
    [[nodiscard]] std::expected<void, Trap> chargeFrame(uint64_t cost) noexcept
    {
        requireFrameAdmitted();
        if (cost > _limits.maxStackValues - _chargedStackValues)
            return trap(TrapCode::CallStackExhausted);
        _chargedStackValues += cost;
        return {};
    }

    /// Gives a frame's charge back (chargeFrame()): what an executor does at every frame's end,
    /// however it ends. Precondition (checked): the budget is Settled (budgetState()), and @p cost is
    /// at most what is charged.
    /// @param cost The cost chargeFrame() charged for the frame.
    void releaseFrame(uint64_t cost) noexcept
    {
        requireFrameAdmitted();
        Require(cost <= _chargedStackValues);
        _chargedStackValues -= cost;
    }

    /// The static stack costs of the frames in progress, over every invocation (chargeFrame()).
    /// @return Their sum; 0 when no frame is in progress.
    [[nodiscard]] uint64_t chargedStackValues() const noexcept { return _chargedStackValues; }

    /// Who holds the execution budget: the store, or an executor it is lent to (PollGate::lend()).
    /// @return Settled unless a lease is outstanding.
    [[nodiscard]] BudgetState budgetState() const noexcept { return _frameAdmission.budget; }

    /// Every function's dispatch row, by function address, at an address that stays fixed as long as the
    /// store: what generated code reads to call through a function address (ExecutionState::dispatchRows).
    /// @return The first row, of address 0, where the store keeps them (StoreServices::dispatchRows); null
    ///         otherwise.
    [[nodiscard]] FunctionDispatch const* dispatchRows() const noexcept
    {
        return _dispatchRows ? _dispatchRows->rows() : nullptr;
    }

    /// How many rows the store's dispatch rows have room for (DispatchRowTable::capacity()), fixed as long as
    /// the store: the bound a misspeculated function address is clamped to
    /// (ExecutionState::dispatchCapacity).
    /// @return It; 0 where the store keeps no rows.
    [[nodiscard]] uint32_t dispatchCapacity() const noexcept
    {
        return _dispatchRows ? _dispatchRows->capacity() : 0;
    }

    /// The table slot that holds @p reference: its word, and for a function's reference that function's row
    /// in the store's dispatch rows (null for any other reference, and where the store keeps no rows). The
    /// one way to make a slot, so that a slot's row is always its word's. The reference is stored in the form
    /// every engine stores it (storedFormOf()): a host's reference may name any heap of its hierarchy.
    /// @param reference A reference checkValues() accepts in this store; a function's address is checked to
    ///                  be one of the store's functions.
    /// @return The slot.
    [[nodiscard]] RefSlot slotOf(Ref const& reference) const noexcept;

    /// Makes room for @p count more functions, before any of them is added (addHostFunction() does it for
    /// itself; instantiation for an instance's functions, before it changes the store): they are checked
    /// against StoreLimits::maxFunctionInstances, and their dispatch rows committed where the store keeps
    /// them.
    /// @param count How many functions are to be added.
    /// @return Nothing; or LimitExceeded of Functions when they exceed what is left of the limit, or an
    ///         AllocationFailure of kind Func, HostMemory, when their rows could not be committed.
    [[nodiscard]] std::expected<void, AllocationError> reserveFunctions(uint64_t count) noexcept;

    /// Binds the dispatch rows of a module instance's own functions to its executor's code and context, in
    /// one pass: what an executor does when it prepares the instance (ICodeExecutor::prepareInstance()). The
    /// rows' typeIds stay as the store wrote them.
    ///
    /// Precondition (checked, once for the run): the store keeps dispatch rows (StoreServices::dispatchRows);
    /// the run's functions are the store's, and module functions: a host function's row keeps null code,
    /// which generated code takes for the host-call path; and @p moduleInstance defines them, the first its
    /// code index 0 and the last its code index @p entries.size() - 1, so that an instance's executor binds
    /// its own functions only, never those it imports with its own context. An instance's own functions are
    /// added in one run of addresses, by code index (instantiation's allocateFunctions()), so its first and
    /// its last bound it; a debug build checks every function between them too (ThisBuildChecksDispatchRuns).
    /// @param first The address of the instance's function of code index 0.
    /// @param moduleInstance The instance being prepared, which must define the functions.
    /// @param entries Each function's entries, by code index, as its executor defines them.
    /// @param context What all of their code runs against, as their executor defines it.
    void bindDispatch(FuncAddr first,
                      uint32_t moduleInstance,
                      std::span<DispatchEntry const> entries,
                      void const* context) noexcept;

    /// How many invocations are in progress on the current stack (InvocationScope, executionContext()): the
    /// outermost and those nested in it. Those of a suspended fiber are its own context's.
    /// @return Their count; 0 when none is.
    [[nodiscard]] uint32_t invocationDepth() const noexcept { return _context->_invocationDepth; }

    /// Whether one more invocation may begin on the current stack (InvocationScope): fewer than
    /// StoreLimits::maxNestedInvocations are in progress on it, and fewer than its own nesting cap, if it has
    /// one (ExecutionContext::nestingCap(): a fiber's, fitted to its host reserve).
    /// @return Nothing when it may; Trap{CallStackExhausted} when it may not.
    [[nodiscard]] std::expected<void, Trap> checkInvocationNesting() const noexcept
    {
        if (!_context->admitsInvocation())
            return trap(TrapCode::CallStackExhausted);
        return {};
    }

    /// How many embedder host functions are running on the store (HostCallScope, HostOrigin::Embedder), on
    /// every stack, nested ones included, suspended fibers' too: the sum over every context the sweep gate
    /// asks for (P12 reconciliation item 21). The component runtime's own host functions are not counted.
    /// @return Their count; 0 when none is running.
    [[nodiscard]] uint32_t hostCallsInProgress() const noexcept;

    /// The root table of the GC references the host holds (D9): every handle the api and a host call give
    /// out. A root source of every collection (garbagecollection::RootCategory::Host).
    [[nodiscard]] HostRootTable& hostRoots() noexcept { return _hostRoots; }

    /// @copydoc hostRoots()
    [[nodiscard]] HostRootTable const& hostRoots() const noexcept { return _hostRoots; }

    /// The innermost host-root scope open on the current stack (ExecutionContext::innermostRootScope()):
    /// where a handle the host takes now goes.
    /// @return It, null when none is open, as a new scope's to set.
    [[nodiscard]] HostRootScope*& innermostRootScope() noexcept { return _context->innermostRootScope(); }

    /// The safepoint of a host function's return (D5), before the guest reads its results: under a collector
    /// whose schedule is EverySafepoint (the stress collector), a collection with CollectionCause::Stress;
    /// nothing otherwise. The results are still the host's handles then, rooted in the call's scope
    /// (callHostFunction()), so a collection here proves them rooted.
    /// @return Nothing; or Interrupted when a poll stopped the collection.
    [[nodiscard]] std::expected<void, Trap> hostReturnSafepoint()
    {
        // Inline, a compare of the schedule the store keeps (_collectionSchedule): every generic host call's
        // return.
        if (_collectionSchedule != garbagecollection::CollectionSchedule::EverySafepoint) [[likely]]
            return {};
        return stressSafepoint({});
    }

    /// How many root sources are registered with the store (rootSources(), RootSourceRegistration): one per
    /// invocation of guest code in progress, of whichever engine, nested ones included.
    /// @return Their count; 0 when no invocation runs.
    [[nodiscard]] std::size_t exceptionRootHolders() const noexcept;

    /// Steps 3 to 6 of D7, for a memory.atomic.wait32 or wait64 its executor has checked (bounds, alignment,
    /// sharing) and polled (PollSite::AtomicWait): the store's wait policy, then the wait on @p memory's
    /// queues through the store's wait environment and interrupter (WaiterTable::wait()).
    /// @param memory The shared memory waited on.
    /// @param address The effective address, within its length and aligned to the width.
    /// @param expected The value expected, and how wide.
    /// @param timeoutNanoseconds The timeout; negative waits forever.
    /// @return Woken, NotEqual or TimedOut; or the trap: WaitNotAllowed under WaitPolicy::Trap, or under
    ///         WaitPolicy::Suspend where no fiber may suspend; Interrupted; WaiterLimitExceeded; or HostTrap
    ///         when the waiter abandoned the wait (ParkEnd::Abandoned), its own trap carried beside.
    [[nodiscard]] std::expected<WaitOutcome, Trap> atomicWait(SharedLinearMemory const& memory,
                                                              uint64_t address,
                                                              ExpectedValue expected,
                                                              int64_t timeoutNanoseconds) const noexcept;

    /// Whether the store has a poll observer (StoreServices::pollObserver): whether executors poll at the
    /// sites whose PollSiteTable row is PollEmission::ObserverOnly.
    /// @return Whether it has one.
    [[nodiscard]] bool isObserved() const noexcept { return _pollObserver != nullptr; }

    /// What an executor of debug code tells of the guest (StoreServices::debugHook), fixed at construction.
    /// @return The hook; null where the store has no debugger.
    [[nodiscard]] IDebugHook* debugHook() const noexcept { return _debugHook; }

    /// What the store's waits do when a guest would park, fixed at construction.
    /// @return The policy.
    [[nodiscard]] WaitPolicy waitPolicy() const noexcept { return _waitPolicy; }

    /// What every wait of the store parks through, and the clock it measures on.
    /// @return The environment; it outlives the store.
    [[nodiscard]] IWaitEnvironment& waitEnvironment() const noexcept { return *_waitEnvironment; }

    /// The store's interrupt, created with it. Shared, so that a watchdog on another thread may keep
    /// it past the store's lifetime.
    /// @return The interrupter; never null.
    [[nodiscard]] std::shared_ptr<Interrupter> const& interrupter() const noexcept { return _interrupter; }

    /// Polls: what an executor calls at every PollSite. It notifies the poll observer, checks the
    /// interrupt, then charges what the site's PollSiteTable row charges against
    /// StoreLimits::maxSteps (stepsCharged(), of no work for a StepCharge::PerGranule row): at one
    /// poll, Interrupted beats StepLimitExceeded. Precondition (checked): the budget is Settled
    /// (budgetState()).
    /// @param site Where execution polls.
    /// @return Nothing to go on; Trap{Interrupted} once the store was interrupted; or
    ///         Trap{StepLimitExceeded}, no step charged, when the outermost invocation took
    ///         maxSteps steps already.
    [[nodiscard]] std::expected<void, Trap> poll(PollSite site) noexcept
    {
        requireUnobserved();
        Require(_frameAdmission.budget == BudgetState::Settled);
        if (_pollObserver != nullptr)
        {
            // The observer must not change the store (IPollObserver), which every changing entry point
            // checks while this is Observing.
            _frameAdmission.observation = PollObservation::Observing;
            _pollObserver->onPoll(site);
            _frameAdmission.observation = PollObservation::Idle;
        }
        if (_interrupt->state() == InterruptState::Interrupted)
            return trap(TrapCode::Interrupted);
        if (PollSiteTable[static_cast<std::size_t>(site)].charge == StepCharge::None)
            return {};
        if (_steps >= _limits.maxSteps)
            return trap(TrapCode::StepLimitExceeded);
        ++_steps;
        return {};
    }

    /// Polls at @p site after @p bytes of the host's own work: poll(), charging stepsCharged() of the
    /// site's row for @p bytes, whole or not at all. What the embedder's bulk work polls by
    /// (PollSite::HostBulk). Precondition (checked): an invocation is in progress or held
    /// (InvocationScope, SharedInvocationScope), whose budget the steps are charged to, and the budget is
    /// Settled (budgetState()).
    /// @param site Where the host polls.
    /// @param bytes The bytes of work done since its last poll.
    /// @return Nothing to go on; Trap{Interrupted} once the store was interrupted; or
    ///         Trap{StepLimitExceeded}, no step charged, when the budget cannot take the charge whole.
    [[nodiscard]] std::expected<void, Trap> poll(PollSite site, uint64_t bytes) noexcept;

    /// Whether an invocation is held open across calls on the current stack (SharedInvocationScope), at any
    /// depth.
    /// @return Whether one is.
    [[nodiscard]] bool isInvocationHeld() const noexcept { return _context->_heldDepth.has_value(); }

    /// Whether an invocation is in progress or held on the current stack: whether there is a step budget that
    /// host work polls against.
    /// @return Whether one is.
    [[nodiscard]] bool isInvoking() const noexcept { return invocationDepth() != 0 || isInvocationHeld(); }

    /// The invocation depth (invocationDepth()) at which the innermost SharedInvocationScope holding a
    /// record was opened: the calls made at that depth record into its record.
    /// @return It; nullopt when none is held.
    [[nodiscard]] std::optional<uint32_t> heldInvocationDepth() const noexcept
    {
        return _context->_heldDepth;
    }

    /// Whether the step budget is held across calls: a SharedInvocationScope opened with no invocation
    /// in progress holds it, and the outermost calls made in it share it.
    /// @return Whether it is.
    [[nodiscard]] bool isStepBudgetHeld() const noexcept { return _stepsHeld == StepsHeld::Yes; }

    /// Whether the store takes calls into it now (CallsIn).
    /// @return Closed while a typed host function whose call settles nothing runs through the generic host
    ///         path; else Open.
    [[nodiscard]] CallsIn callsIn() const noexcept { return _callsIn; }

    /// Sets whose context slots guest code reads and writes from now on (`context.get`, `context.set`): the
    /// component runtime's scheduler, wherever the thread whose code runs changes. Under a ContextSlotLease
    /// the old thread's slots are written back to its storage first, so that is still alive; the same thread
    /// again changes nothing.
    /// @param slots That thread's storage of its ContextSlotCount slots, valid until the next call or the
    ///        store's end; null for no thread.
    void setContextSlots(uint64_t* slots) noexcept
    {
        if (slots == _threadContextSlots)
            return;
        if (_contextSlotLease != nullptr)
            _contextSlotLease->exchange(_threadContextSlots, slots);
        _threadContextSlots = slots;
    }

    /// The live context slots of the component thread whose code runs now (setContextSlots()): the cells of
    /// the store's ContextSlotLease, where it has one, else the thread's storage. Never kept: the thread and
    /// the lease change.
    /// @return Its ContextSlotCount slots; null for no thread, as in a store of core modules alone.
    [[nodiscard]] uint64_t* contextSlots() const noexcept
    {
        return _threadContextSlots != nullptr && _contextSlotLease != nullptr
                   ? _contextSlotLease->_cells.data()
                   : _threadContextSlots;
    }

    /// Whether the store ever added a function that reads or writes a context slot
    /// (FunctionInstance::contextSlot): where not, no code of it reaches one.
    /// @return Whether it did.
    [[nodiscard]] bool hasContextSlotFunctions() const noexcept { return _hasContextSlotFunctions; }

    /// Whether an outermost host entry's step budget is running: an invocation in progress on the thread's
    /// context, or a held one (isStepBudgetHeld()). What an invocation on a fiber's context requires, since
    /// it charges that budget (P12 D6).
    /// @return Whether one is.
    [[nodiscard]] bool isStepBudgetRunning() const noexcept
    {
        return _threadContext._invocationDepth > 0 || isStepBudgetHeld();
    }

    /// The context of the stack the store runs on now (P12 D6): the thread's own
    /// (threadExecutionContext()), or a fiber's that an ExecutionContextSwitch made current.
    /// @return It.
    [[nodiscard]] ExecutionContext& executionContext() noexcept { return *_context; }

    /// The context of the stack the store runs on now.
    /// @return It.
    [[nodiscard]] ExecutionContext const& executionContext() const noexcept { return *_context; }

    /// The context of the thread's own stack, which the store starts on.
    /// @return It.
    [[nodiscard]] ExecutionContext& threadExecutionContext() noexcept { return _threadContext; }

    /// Lets go of every held invocation (SharedInvocationScope), whose scopes then end nothing: what an
    /// owner whose scopes may outlive the store (api::Store) does before the store is destroyed. Their
    /// destructors must then not reach the store (SharedInvocationScope::abandon()). Precondition
    /// (checked): no invocation is in progress: a store is never destroyed while a call runs in it.
    void abandonHeldInvocations() noexcept;

    /// How many module instances the store holds.
    /// @return Their count.
    [[nodiscard]] std::size_t moduleInstanceCount() const noexcept;

    /// How many functions the store holds: every FuncAddr below it exists.
    /// @return Their count.
    [[nodiscard]] std::size_t functionCount() const noexcept { return _functions.size(); }

    /// Whether @p address names an exception this store holds, which an exnref may refer to: one it
    /// allocated (addException()) and no collection reclaimed. A host's address of an exception it never
    /// allocated is not, nor is one a collection reclaimed until an allocation reuses it.
    /// @param address The exception's address.
    /// @return Whether it is below the arena's count and not on its free list.
    [[nodiscard]] bool isLiveException(ExnAddr address) const noexcept;

    /// How many memories the store holds.
    /// @return Their count.
    [[nodiscard]] std::size_t memoryCount() const noexcept;

    /// How many tables the store holds.
    /// @return Their count.
    [[nodiscard]] std::size_t tableCount() const noexcept;

    /// How many tags the store holds: every TagAddr below it exists.
    /// @return Their count.
    [[nodiscard]] std::size_t tagCount() const noexcept { return _tags.size(); }

    /// Drops the tables from @p firstTable and the memories from @p firstMemory on, destroying their
    /// storage and returning their elements and bytes to the budgets: what instantiation does when it
    /// fails to allocate before it registers the instance, so that a retry gets its quota back.
    ///
    /// Precondition (checked): @p firstTable is at most tableCount() and @p firstMemory at most
    /// memoryCount(); nothing refers to the entities dropped.
    /// @param firstTable The first table to drop: tableCount() before the instantiation allocated.
    /// @param firstMemory The first memory to drop: memoryCount() before the instantiation allocated.
    void releaseTrailing(TableAddr firstTable, MemAddr firstMemory) noexcept;

    /// The current refusal scope's first refused grow of each kind (growMemory(), growTable()): what
    /// the embedder reads to learn why a memory.grow or table.grow returned -1. A RefusalScope starts
    /// an empty record and restores the outer one when it ends. Defined inline: every checked invocation
    /// reports it (runtime::invokeChecked()).
    /// @return The record.
    [[nodiscard]] GrowthRecord const& growthRecord() const noexcept { return _context->growthRecord(); }

    /// The function at @p address. Precondition (checked): the address exists. Defined inline: every call
    /// from the host and every direct call between guests looks its callee up here.
    /// @param address The function's address.
    /// @return The function instance.
    [[nodiscard]] FunctionInstance const& function(FuncAddr address) const
    {
        Require(address < _functions.size());
        return _functions[address];
    }
    /// @copydoc function(FuncAddr) const
    [[nodiscard]] FunctionInstance& function(FuncAddr address)
    {
        Require(address < _functions.size());
        return _functions[address];
    }

    /// The type of the function at @p address. Precondition (checked): the address exists.
    /// @param address The function's address.
    /// @return Its type, in store form.
    [[nodiscard]] binary::FuncType const& functionType(FuncAddr address) const
    {
        return *function(address).type;
    }

    /// The table at @p address. Precondition (checked): the address exists.
    /// @param address The table's address.
    /// @return The table instance.
    [[nodiscard]] TableInstance const& table(TableAddr address) const;
    /// @copydoc table(TableAddr) const
    [[nodiscard]] TableInstance& table(TableAddr address);

    /// The memory at @p address. Precondition (checked): the address exists. Defined inline: an interpreter
    /// reads memory 0 here at every entry, and at every call into another instance.
    /// @param address The memory's address.
    /// @return The memory instance.
    [[nodiscard]] MemoryInstance const& memory(MemAddr address) const
    {
        Require(address < _memories.size());
        return _memories[address];
    }
    /// @copydoc memory(MemAddr) const
    [[nodiscard]] MemoryInstance& memory(MemAddr address)
    {
        Require(address < _memories.size());
        return _memories[address];
    }

    /// The global at @p address. Precondition (checked): the address exists. Defined inline: an interpreter's
    /// every global.get and global.set looks its global up here (a C guest's stack pointer, in every call).
    /// @param address The global's address.
    /// @return The global instance.
    [[nodiscard]] GlobalInstance const& global(GlobalAddr address) const
    {
        Require(address < _globals.size());
        return _globals[address];
    }
    /// @copydoc global(GlobalAddr) const
    [[nodiscard]] GlobalInstance& global(GlobalAddr address)
    {
        Require(address < _globals.size());
        return _globals[address];
    }

    /// The tag at @p address. Precondition (checked): the address exists.
    /// @param address The tag's address.
    /// @return The tag instance.
    [[nodiscard]] TagInstance const& tag(TagAddr address) const;

    /// The exception at @p address. Precondition (checked): it is live (isLiveException()).
    /// @param address The exception's address.
    /// @return The exception instance.
    [[nodiscard]] ExceptionInstance const& exception(ExnAddr address) const;

    /// The module instance at @p address. Precondition (checked): the address exists. Defined inline: a call
    /// between guests finds its callee's instance here.
    /// @param address The module instance's address.
    /// @return The module instance.
    [[nodiscard]] ModuleInstance const& moduleInstance(uint32_t address) const
    {
        Require(address < _moduleInstances.size());
        return _moduleInstances[address];
    }
    /// @copydoc moduleInstance(uint32_t) const
    [[nodiscard]] ModuleInstance& moduleInstance(uint32_t address)
    {
        Require(address < _moduleInstances.size());
        return _moduleInstances[address];
    }

    /// Binds function import @p function of module instance @p instance to the function its forwarder calls
    /// (Forwarders.hpp): the element of the forwarder's table, read now, if it is of the forwarder's type. A
    /// call of the import then enters that function at once, as the forwarder would, without the forwarder's
    /// frame, its poll at entry and its call_indirect. That is the forwarder's call only while the element
    /// stays what it is, so the caller binds only an import whose forwarder's table no code can change any
    /// more: the component runtime, which proves it of its plans (component/runtime/Forwarding.hpp).
    /// What the forwarder's frame cost is skipped with it: its poll at entry, one step against
    /// StoreLimits::maxSteps per call, and the call depth and stack it charged. A host function the element
    /// holds sees the importer as its caller (HostContext::callerInstance()), where the forwarder's instance
    /// made the call before.
    /// Precondition (checked): the instance exists and has code, and @p function is one of its function
    /// imports.
    /// @param instance The importing module instance's address.
    /// @param function The import's function index.
    /// @return Bound; or why the import was kept as it was.
    [[nodiscard]] ForwarderBinding bindForwarder(uint32_t instance, uint32_t function);

    /// Grows a memory by @p deltaPages zeroed pages, as memory.grow does, and charges them against
    /// StoreLimits::maxMemoryBytes.
    /// @param address The memory's address.
    /// @param deltaPages The number of pages to add.
    ///
    /// A shared memory grows through SharedLinearMemory::grow(), which charges nothing (D4) and leaves
    /// memoryGeneration() as it is; its refusal is recorded here, in the growing store.
    /// @return The old size in pages; or, the size unchanged, why it was refused: TypeMaximum past the
    ///         memory's maximum or its address type's reach, Limit past the store's bytes left, or the
    ///         memory's own refusal (Embedder, HostMemory); a shared memory's past its clamped maximum. The
    ///         first refusal is recorded in growthRecord().memory().
    [[nodiscard]] std::expected<uint64_t, Refusal> growMemory(MemAddr address, uint64_t deltaPages);

    /// The generation of the store's memories: what an executor that caches a memory's bytes (its base
    /// and size) compares, after code it does not control ran, to learn whether it must read them again.
    ///
    /// The contract, which every executor may rely on:
    /// - It starts at 0 and only ever grows, by one per change, so two reads that compare equal saw the
    ///   same memories; it is 64 bits wide and never wraps in a store's lifetime.
    /// - Every growMemory() that grows a memory by at least one page increments it, whichever memory of
    ///   the store grew and whoever asked (memory.grow, a host function, the embedder through the api),
    ///   and whether or not the storage moved (an embedder-provided memory that moves included): a grow is
    ///   the only way a memory's bytes() change their data or size (ILinearMemory::grow()).
    /// - A refused grow, and a grow by zero pages, leave it unchanged, as they leave every memory.
    /// - Adding a memory (instantiation) and dropping one (releaseTrailing()) leave it unchanged: they
    ///   change no memory that executing code can have read.
    /// So, while it is unchanged, MemoryInstance::bytes() of every memory of the store returns the data
    /// and size it returned when the generation was last read. Shared memories are outside the contract:
    /// another store's agent grows them at any time, so an executor reads a shared memory's bound from its
    /// length (SharedLinearMemory::view()) instead, and its base never moves. Like the rest of the store,
    /// it is read and changed by the one thread that uses the store at a time.
    /// @return The generation.
    [[nodiscard]] uint64_t memoryGeneration() const noexcept { return _memoryGeneration; }

    /// Where memoryGeneration() is kept: for generated code (P5), which loads the generation itself rather
    /// than calling memoryGeneration(). The address is stable for the store's lifetime (a store is neither
    /// copied nor moved), the value is the one memoryGeneration() returns and follows its contract, and it is
    /// written only by growMemory(), on the thread that uses the store.
    /// @return The counter's address.
    [[nodiscard]] uint64_t const* memoryGenerationAddress() const noexcept;

    /// Grows a table by @p delta slots holding @p init, as table.grow does, and charges them against
    /// StoreLimits::maxTableElements.
    /// @param address The table's address.
    /// @param delta The number of slots to add.
    /// @param init What the new slots hold.
    /// @return The old size; or, the size unchanged, why it was refused: TypeMaximum, Limit or
    ///         HostMemory, as growMemory()'s. The first refusal is recorded in growthRecord().table().
    [[nodiscard]] std::expected<uint64_t, Refusal> growTable(TableAddr address, uint64_t delta, Ref init);

    /// Counts every function and tag the store was given: while it stands, no code was added that a thread
    /// has not synchronized with, and no host function or tag that needs a wider host-call scratch
    /// (execution::TypedLane).
    /// @return The count, never 0.
    [[nodiscard]] uint64_t callableGeneration() const noexcept { return _callableGeneration; }

    /// Requires that no poll observer is running: what every entry point of ObserverRefusedEntryPoints
    /// checks first (IPollObserver's contract). Public so that api::Store's writers check it too.
    void requireUnobserved() const noexcept { Require(_frameAdmission.observation == PollObservation::Idle); }

  private:
    friend class RefusalScope;
    friend class HostCallScope;
    friend class InvocationScope;
    friend class ExecutionContextSwitch;
    friend class SharedInvocationScope;
    friend class StepBudgetScope;
    friend class PollGate;
    friend class execution::TypedLane;    // a typed call's entry: the scopes' work, its checks made ahead
    friend class execution::ReentryLane;  // a call back from a re-entry callable: the same, nested
    friend class execution::ReentryEntry; // what such a call keeps, made as it begins
    friend class HostCallCount;
    friend class ContextSlotLease;
    friend class CallsInScope;

    /// Requires both states a frame needs (FrameAdmission) at once, by one compare of their shared word: what
    /// chargeFrame() and releaseFrame() check first. Every frame of every engine runs it, twice.
    void requireFrameAdmitted() const noexcept
    {
        if (std::bit_cast<uint16_t>(_frameAdmission) != 0) [[unlikely]]
            refuseFrame(); // uncovered(frame-refused)
    }

    /// requireFrameAdmitted() on a word that is not zero: checks the states one by one, the observer first,
    /// so that the process ends on the Require that names the one violated. Out of line and [[noreturn]]: no
    /// legal frame reaches it, and a frame keeps its registers across the test as it did across the two
    /// Requires, whose failure returns neither.
    [[noreturn]] void refuseFrame() const noexcept;

    /// Makes @p next the current context. Private: ExecutionContextSwitch is the only way, so that no
    /// switch onto a fiber's context runs without the switching thread's floating-point scope (P12 D7). A
    /// switch is not a poll site and charges nothing (P12 D19). Preconditions (checked): no poll observer
    /// runs; the budget is Settled (budgetState()), as it is in every host call, the only place a fiber
    /// switches; @p next belongs to this store and is not current; and @p next is the thread's own context,
    /// or has no invocation in progress, or an outermost host entry's budget is running
    /// (isStepBudgetRunning()), which a fiber resumed inside a guest call charges.
    /// @param next The context to run on; must outlive its time as the current one.
    /// @return The context current before.
    ExecutionContext& switchExecutionContext(ExecutionContext& next) noexcept;

    /// The steps the latest outermost invocation took so far: what PollGate::reload() counts down from.
    /// @return Its steps, at most StoreLimits::maxSteps.
    [[nodiscard]] uint64_t stepsTaken() const noexcept { return _steps; }

    /// Records the steps the outermost invocation took: what PollGate::commit() writes back.
    /// @param steps Its steps, at most StoreLimits::maxSteps.
    void setStepsTaken(uint64_t steps) noexcept { _steps = steps; }

    /// Whether the step budget is held across outermost calls (SharedInvocationScope).
    enum class StepsHeld : uint8_t
    {
        No,  ///< Every outermost call or instantiation starts a fresh budget.
        Yes, ///< The outermost calls and instantiations share the held budget.
    };

    /// Adds @p function and its dispatch row, whose typeId and address it writes. Precondition: room for it
    /// was made (reserveFunctions()); checked against StoreLimits::maxFunctionInstances, and against the
    /// committed rows where the store keeps them.
    /// @return Its address.
    [[nodiscard]] FuncAddr addFunction(FunctionInstance function);

    /// addMemory() of a shared type: a SharedLinearMemory reserved and charged at its effective maximum,
    /// which leaves @p reservedBytes of the budget to the memories added after it.
    [[nodiscard]] std::expected<MemAddr, AllocationError> addSharedMemory(binary::MemoryType const& type,
                                                                          uint64_t reservedBytes);

    /// What an exception arena slot holds.
    enum class ExceptionSlot : uint8_t
    {
        Held,    ///< A live exception a collection reclaims when nothing reaches it.
        Escaped, ///< A live exception that reached the embedder or a host: never reclaimed.
        Free,    ///< Reclaimed, on the free list until an allocation reuses it.
    };

    /// An exception arena slot: the exception and its state, in one element, so that adding one is a
    /// single allocation that either happens or does not.
    struct ExceptionEntry
    {
        /// The exception; empty when Free, from the end of the collection that reclaimed it.
        ExceptionInstance instance;
        ExceptionSlot slot = ExceptionSlot::Held;
    };

    /// Whether one more exception of @p payloadSize values fits within both caps.
    [[nodiscard]] bool exceptionFits(std::size_t payloadSize) const noexcept;

    class Collection;

    /// A safepoint (D5): under a collector whose schedule is EverySafepoint (the stress collector), a
    /// collection with CollectionCause::Stress; nothing otherwise. The safepoints are a throw and an
    /// allocation, both here, a host function's return (hostReturnSafepoint()), and a call, in the engines.
    /// @param pending The values being allocated, rewritten in place.
    /// @return Nothing; or Interrupted when a poll stopped the collection.
    [[nodiscard]] std::expected<void, Trap> stressSafepoint(std::span<Value> pending);

    /// Completes the collection paused (completePausedCollection(), which checks that one is).
    /// @param mode Whether it polls.
    /// @return Nothing once none is paused; Interrupted when a poll paused it again.
    [[nodiscard]] std::expected<void, Trap> resumePausedCollection(garbagecollection::PollMode mode);

    /// Collects, with @p pending as the roots of the allocation that collects.
    ///
    /// Precondition (checked): no collection is paused.
    /// @param cause Why.
    /// @param pending The values being allocated, not yet in the heap or the arena: rewritten in place.
    /// @param pendingBytes The bytes of the allocation that collects; 0 when none does.
    /// @return Nothing once it completed, or found no room to copy into; Interrupted when a poll stopped it.
    [[nodiscard]] std::expected<void, Trap> collectWith(garbagecollection::CollectionCause cause,
                                                        std::span<Value> pending,
                                                        uint64_t pendingBytes);

    /// Reads _collector's schedule again, after it collected or resumed: a StressCollector's turns from
    /// EverySafepoint to Trigger once its stress collections spent their budget, and the safepoints must then
    /// stop asking it, as a plain run's do, or each would count a completed collection that did nothing.
    void rereadCollectionSchedule() noexcept;

    /// Counts a completed collection of @p cause, and tells the trigger (D5).
    void recordCompletedCollection(garbagecollection::CollectionCause cause) noexcept;

    /// Whether a runtime allocation counts toward the inline window the next publish zeroes ahead
    /// (publishHeapView()).
    enum class WindowDemand : uint8_t
    {
        /// A long array its fill writes in full (array.new's, array.new_data's past InlineFillElements): no
        /// inline allocation would have taken it, and it wants no zero.
        None,
        /// A struct, a default array or a short one: what an inline allocation takes, from zeroed memory.
        Counted,
    };

    /// Reserves @p bytes of the GC heap for a new object (allocateStruct(), allocateArray()): polls, meets a
    /// safepoint, then bumps; when the active half has no room, collects if the trigger is due, else grows,
    /// and on a refused growth collects and tries once more.
    /// @param bytes The object's size (its layout's).
    /// @param pending The values being allocated: rooted, rewritten in place.
    /// @param demand Whether the object is one generated code could have placed inline: what sizes the
    ///               window the next publish zeroes ahead (publishHeapView()).
    /// @return The object's offset, its bytes not yet written; or AllocationLimitExceeded, or a poll's trap.
    [[nodiscard]] std::expected<garbagecollection::HeapOffset, Trap> reserveObject(uint64_t bytes,
                                                                                   std::span<Value> pending,
                                                                                   WindowDemand demand);

    /// What allocateArray() reserves for an array: its bytes, and what it asks of the inline window.
    struct ArrayReservation
    {
        uint64_t bytes;      ///< The array's size (its layout's).
        WindowDemand demand; ///< Counted for a default array or one generated code's fill takes.
    };

    /// The reservation of an array of @p type and @p length filled as @p init says from @p pendingValues
    /// values, its preconditions checked. A frame of its own, as initializeArray() is: allocateArray()'s own
    /// stays small under reserveObject(), deep in a compiled AllocateObject's stub reserve.
    /// @param type The array's type, an array type of the store.
    /// @param length Its length.
    /// @param init How its elements are filled.
    /// @param pendingValues How many values allocateArray() was given.
    /// @return Its reservation.
    [[nodiscard]] ArrayReservation arrayReservationOf(TypeId type,
                                                      uint32_t length,
                                                      ArrayInit const& init,
                                                      std::size_t pendingValues) const;

    /// Writes the array allocateArray() reserved at @p offset: its header, and its elements as @p init says
    /// (of @p pending's values where it names them). A frame of its own, entered once reserveObject()
    /// returned: its locals are not on the stack while the reservation collects or zeroes the inline window
    /// ahead, deep in the stub reserve of a compiled AllocateObject (StackBounds.stubReserveCoversEveryStub).
    /// @param offset The array's heap offset.
    /// @param type Its type, an array type.
    /// @param length Its length.
    /// @param init How its elements are filled.
    /// @param pending The values it is filled with, as allocateArray() took them.
    void initializeArray(garbagecollection::HeapOffset offset,
                         TypeId type,
                         uint32_t length,
                         ArrayInit const& init,
                         std::span<Value const> pending);

    /// Whether a change of the heap left its active region where it was (a bump, an intern) or moved it (a
    /// growth, a collection): what publishHeapView() keeps of the zeroed window past the bump pointer.
    enum class HeapRegion : uint8_t
    {
        Kept,  ///< The region and every byte past the bump pointer as they were.
        Moved, ///< A new region, or a new half: nothing past the bump pointer is known zero.
    };

    /// Whether generated code reads the store's heap view (lendHeapViewToGeneratedCode()): only then does a
    /// publish open, and zero, an inline-allocation window.
    enum class InlineAllocation : uint8_t
    {
        Closed, ///< No generated code reads the view: its limit is the bump pointer.
        Open,   ///< Generated code may allocate inline up to the view's limit.
    };

    /// Writes the heap's and the displays' state into _gcHeapView, after anything that changed either: its
    /// limit the most inline allocation may reach (GcHeapView::limit), the bytes up to it zeroed first; the
    /// bump pointer where the heap may not allocate inline (no generated code reads the view, a stress
    /// collector's, a collection in progress).
    /// @param region Whether the heap's active region moved since the last publish.
    void publishHeapView(HeapRegion region) noexcept;

    /// Adopts the allocations generated code made inline since the last publish (GcHeapView::bump past the
    /// heap's bump pointer): the heap's bump pointer taken there, the bytes counted toward the trigger (D5).
    /// PollGate::settle() runs it whenever generated code settles its budget, before anything may read the
    /// heap; the store's own allocations and collections run it first too.
    void adoptInlineAllocations() noexcept;

    /// Tries to place @p bytes in the active half, growing it once.
    /// @param bytes The object's size.
    /// @return Its offset, or nothing when the heap may not grow to hold it.
    [[nodiscard]] std::optional<garbagecollection::HeapOffset> bumpOrGrow(uint64_t bytes);

    IMemoryAllocator* _allocator;
    std::optional<MemoryLayout> _guardPageLayout; ///< StoreServices::guardPageLayout.
    ISharedMemoryAllocator* _sharedAllocator;
    SharedMemoryOptions _sharedMemoryOptions;
    IPollObserver* _pollObserver;
    IRoundingMode* _roundingMode; ///< How the floating-point scopes switch the rounding mode; never null.
    IWaitEnvironment* _waitEnvironment; ///< What its waits park through; never null.
    WaitPolicy _waitPolicy;
    std::shared_ptr<Interrupter> _interrupter;
    /// _interrupter's, raw: what every poll loads through, sparing the shared_ptr's indirection.
    Interrupter const* _interrupt;
    /// The GC heap's limit (StoreLimits::maxGcHeapBytes), once checked to fit the heap's offsets: what _heap
    /// is built of, after _limits.
    [[nodiscard]] uint64_t checkedGcHeapBytes() const noexcept;

    StoreLimits _limits;
    garbagecollection::Heap _heap; ///< The GC heap, of at most maxGcHeapBytes (D4).
    /// The collector of _heap and the exception arena (D8); never null.
    std::unique_ptr<garbagecollection::ICollector> _collector;
    /// When _collector is asked to collect: its traits' schedule, read at construction and again after each
    /// collection (rereadCollectionSchedule()), the one point where a collector may change it.
    garbagecollection::CollectionSchedule _collectionSchedule;
    /// _collector's barrier (collectorBarrier()), which no collection changes.
    garbagecollection::BarrierKind _collectorBarrier;
    /// The root sources registered with the store (RootCategory::Registrations): the executors' invocations.
    garbagecollection::RootSourceList _rootSources;
    /// The GC references the host holds (RootCategory::Host, D9).
    HostRootTable _hostRoots;
    uint64_t _completedCollections = 0; ///< The collections that ran to completion (completedCollections()).
    /// When a real collection is due (D5): bytes allocated since the last, against the live bytes it left.
    garbagecollection::CollectionTrigger _trigger { garbagecollection::GcTriggerMinimumBytes };
    /// The cause of the collection paused, none where none is (as _collector->isPaused() says, mirrored
    /// where the store starts and resumes collections, so that the hot paths ask without a virtual call):
    /// what its completion records with the trigger.
    std::optional<garbagecollection::CollectionCause> _pausedCause;
    uint64_t _exceptionValues = 0;  ///< The payload values of every exception held.
    uint64_t _memoryBytes = 0;      ///< The bytes of every memory, charged against maxMemoryBytes.
    uint64_t _memoryGeneration = 0; ///< Every successful growth of a memory (memoryGeneration()).
    uint64_t _tableElements = 0;    ///< The slots of every table, charged against maxTableElements.
    uint64_t _typeUnits = 0;        ///< The type units of every interned type, charged against maxTypes.
    uint32_t _hostCalls = 0;        ///< The host functions running, nested ones included.
    uint64_t _steps = 0;            ///< The steps the latest outermost invocation took.
    StepsHeld _stepsHeld = StepsHeld::No;  ///< Whether the step budget is held across outermost calls.
    CallsIn _callsIn = CallsIn::Open;      ///< Whether the store takes calls into it (callsIn()).
    bool _hasContextSlotFunctions = false; ///< hasContextSlotFunctions(), which asks just this.
    /// The current thread's storage of its context slots (setContextSlots()), stale under a lease.
    /// Non-owning.
    uint64_t* _threadContextSlots = nullptr;
    /// Who keeps the current thread's slots in cells of its own; null for none. Non-owning.
    ContextSlotLease* _contextSlotLease = nullptr;
    uint64_t _chargedStackValues = 0; ///< The static costs of the frames in progress.
    uint64_t _callableGeneration = 1; ///< Every function and tag added (callableGeneration()).
    /// Who holds the steps and stack values left, and whether the poll observer is running, which no entry
    /// point that changes the store tolerates.
    FrameAdmission _frameAdmission;
    /// The dispatch rows, by function address, where the store keeps them; they never move.
    std::optional<DispatchRowTable> _dispatchRows;
    StableVector<FunctionInstance> _functions;
    StableVector<TableInstance> _tables;
    StableVector<MemoryInstance> _memories;
    StableVector<GlobalInstance> _globals;
    StableVector<TagInstance> _tags;
    StableVector<ExceptionEntry> _exceptions; ///< The exception arena, by ExnAddr.
    std::vector<ExnAddr> _freeExceptions;     ///< The Free slots, highest first: the lowest on top.
    std::vector<uint8_t> _exceptionMarks;     ///< A collection's mark per slot, kept to reuse its capacity.
    StableVector<ModuleInstance> _moduleInstances;
    /// The contexts other than the current one with an invocation in progress or held on them
    /// (ExecutionContext::hasInvocations()): fibers suspended in an invocation, which a store must not be
    /// destroyed under.
    uint32_t _contextsAway = 0;
    ExecutionContext _threadContext; ///< The thread's own stack's, which belongs to this store.
    ExecutionContext* _context;      ///< The current stack's; never null.

    /// An interned recursion group: where its types start, and its types resolved.
    struct InternedGroup
    {
        TypeId first;                       ///< The TypeId of its first type.
        std::vector<binary::SubType> types; ///< Its types, every reference a TypeId (resolveGroupForm()).
        /// The layout of each of its types' objects, by position; none for a function type, which has none.
        std::vector<std::optional<garbagecollection::ObjectLayout>> layouts;
    };

    /// The store's object layouts as a collection reads them (garbagecollection::IObjectLayouts): by TypeId,
    /// from the interned groups, which never move.
    class StoreLayouts final: public garbagecollection::IObjectLayouts
    {
      public:
        /// The layouts of @p store's interned types.
        /// @param store The store; it outlives the layouts.
        explicit StoreLayouts(Store const& store) noexcept: _store { &store } {}

        /// @copydoc garbagecollection::IObjectLayouts::layoutOf
        [[nodiscard]] garbagecollection::ObjectLayout const& layoutOf(
            uint32_t typeId) const noexcept override;

      private:
        Store const* _store; ///< The store; never null.
    };

    /// The display of @p type, to be interned at TypeId @p id with the group that starts at TypeId @p first.
    ///
    /// Precondition (checked): its supertype lies before it: interned, or at a TypeId of the group below
    /// @p id, whose display @p group holds.
    /// @param type The type, in store form.
    /// @param id Its TypeId.
    /// @param first The TypeId of its group's first type.
    /// @param group The displays of its group's types before it.
    /// @return Its display: its supertype's ancestors, then @p id.
    [[nodiscard]] TypeDisplay displayOf(binary::SubType const& type,
                                        TypeId id,
                                        TypeId first,
                                        std::span<TypeDisplay const> group) const;

    /// Every two types the group lookups compared (groupComparisons()); the order counts through a
    /// pointer to it, so a const lookup counts too.
    mutable uint64_t _groupComparisons = 0;
    /// Every interned recursion group, in group form, and its types. An ordered map, not a hash table:
    /// types are the guest's to choose, and a lookup costs O(log n) comparisons whatever they are.
    std::map<std::vector<binary::SubType>, InternedGroup, binary::GroupOrder> _groups { binary::GroupOrder {
        &_groupComparisons } };
    /// The interned types by TypeId, pointing into _groups' resolved types, which never move.
    std::vector<binary::SubType const*> _types;
    /// The object layout of every interned type by TypeId, pointing into _groups' layouts, which never move;
    /// null for a function type.
    std::vector<garbagecollection::ObjectLayout const*> _layouts;
    /// Whether a struct or array type was ever interned (hasObjectTypes()): set once, never cleared.
    enum class ObjectTypes : uint8_t
    {
        None,     ///< Only function types: no GC object can exist.
        Interned, ///< A struct or array type was interned.
    };
    ObjectTypes _objectTypes = ObjectTypes::None; ///< See ObjectTypes.
    StoreLayouts _objectLayouts { *this };        ///< _layouts as a collection reads them.
    /// The supertype display of every interned type, by TypeId (D11); store-wide, and stable in place.
    StableVector<TypeDisplay> _displays;
    /// Each display as generated code reads it, by TypeId (GcHeapView::displays points at it; moved by every
    /// intern): its ancestors are _displays'.
    std::vector<DisplayEntry> _displayEntries;
    GcHeapView _gcHeapView {}; ///< What generated code reads the heap through (gcHeapView()).
    /// The offset up to which the active half past its bump pointer is zero (publishHeapView()).
    uint64_t _zeroedEnd = 0;
    /// The offset up to which the object bumpOrGrow() reserved last was zero already: _zeroedEnd as the
    /// publish before its bump left it, 0 where the heap grew (allocateArray() zeroes only the rest).
    uint64_t _reservationZeroedEnd = 0;
    /// Whether publishHeapView() opens an inline window (lendHeapViewToGeneratedCode()).
    InlineAllocation _inlineAllocation = InlineAllocation::Closed;
    uint64_t _inlineAllocatedBytes = 0; ///< inlineAllocatedBytes().
    /// The bytes allocated since the last publishHeapView() that wanted zeroed memory: generated code's
    /// inline allocations and the runtime's of WindowDemand::Counted. How far the next publish zeroes ahead
    /// (InlineAllocationMinimumWindowBytes).
    uint64_t _zeroDemandSincePublish = 0;
    IDebugHook* _debugHook; ///< StoreServices::debugHook.
};

/// A store's types as subtyping reads them (validate::ITypeContext), every concrete type index a TypeId:
/// two types compared by their displays (Store::isTypeSubtype()). Past the interned types, the TypeIds an
/// instantiation hands out before it interns the module's groups name @p pending's kinds, in TypeId order;
/// no interned type lies below one of those.
class StoreTypeContext final: public validate::ITypeContext
{
  public:
    /// @param store The store; must outlive this.
    /// @param pending The composite kinds of the types to be interned next, from TypeId store.typeCount()
    ///                on; must outlive this.
    explicit StoreTypeContext(Store const& store,
                              std::span<binary::CompositeKind const> pending = {}) noexcept:
        _store { &store }, _pending { pending }
    {
    }

    /// The composite kind of the type with TypeId @p index. Precondition (checked): it is interned, or one
    /// of the pending types.
    [[nodiscard]] binary::CompositeKind compositeKind(uint32_t index) const noexcept override;

    /// Whether the type with TypeId @p sub is @p super or declared below it. Exact for an interned @p sub,
    /// as instantiation asks it (what an import binds to is in the store): no interned type lies below a
    /// pending one. A pending type's declared supertypes are not known here, only its kind, so for a
    /// pending @p sub it answers whether it is @p super, and no where it is declared below another.
    [[nodiscard]] bool isConcreteSubtype(uint32_t sub, uint32_t super) const noexcept override;

  private:
    Store const* _store;
    std::span<binary::CompositeKind const> _pending;
};

/// The composite kinds of a store's interned types, by TypeId: the CompositeKindLookup for heaps in store
/// form.
struct StoreKinds
{
    Store const* store; ///< The store; must outlive this.

    /// The composite kind of the type with TypeId @p id. Precondition (checked): it is interned.
    /// @param id A TypeId.
    /// @return Its kind.
    [[nodiscard]] binary::CompositeKind operator()(TypeId id) const noexcept
    {
        return binary::compositeKindOf(store->subType(id).composite);
    }
};

/// Scopes the store's growth record to one invocation: it saves the record, starts an empty one, and
/// restores the saved one when it ends, so that a nested call's refused grows never leak into its
/// caller's record and the caller's first refusal survives the nested call.
class RefusalScope
{
  public:
    /// Saves @p store's record and starts an empty one.
    /// @param store The store; must outlive the scope.
    explicit RefusalScope(Store& store) noexcept: RefusalScope { store.executionContext() } {}

    /// Saves @p context's record and starts an empty one: what a caller that holds the store's current
    /// context already (InvocationScope::context()) opens, without loading it again.
    /// @param context The store's current context; must outlive the scope.
    explicit RefusalScope(ExecutionContext& context) noexcept:
        _context { &context }, _outer { std::exchange(context._growthRecord, GrowthRecord {}) }
    {
    }

    /// Restores the record saved at construction.
    ~RefusalScope() { _context->_growthRecord = _outer; }

    RefusalScope(RefusalScope const&) = delete;
    RefusalScope(RefusalScope&&) = delete;
    RefusalScope& operator=(RefusalScope const&) = delete;
    RefusalScope& operator=(RefusalScope&&) = delete;

    /// This scope's record: the first refused grow of each kind since it began, nested scopes' aside.
    /// @return The store's current record.
    [[nodiscard]] GrowthRecord const& record() const noexcept { return _context->_growthRecord; }

  private:
    ExecutionContext* _context; ///< The stack's context it records on: the one current when it began.
    GrowthRecord _outer;        ///< The record of the scope this one is nested in.
};

/// Scopes one invocation of guest code on a store, for as long as it lives: what every entry into
/// guest code opens, runtime::invokeChecked() and runtime::instantiate() (for its whole run, its start
/// function nested in it). It counts the invocation (Store::invocationDepth()), and the outermost one
/// starts a fresh step budget (StoreLimits::maxSteps) that the invocations nested in it share. On every
/// context it pins the floating-point environment to the IEEE defaults (FloatEnvironmentScope), nested ones
/// too, since a host function may change the environment and then re-enter: on a fiber's, the host code
/// running there may have changed it since the switch onto the fiber pinned it (ExecutionContextSwitch),
/// which gives each thread its own back when the fiber suspends or ends.
class InvocationScope
{
  public:
    /// Opens an invocation on @p store. Precondition (checked): one more may begin
    /// (Store::checkInvocationNesting()).
    /// @param store The store; must outlive the scope.
    explicit InvocationScope(Store& store) noexcept;

    /// Ends the invocation. Precondition (checked): the store's budget is Settled (Store::budgetState()): an
    /// executor that lent it settles it on every way out, a trap exit included, so a trap exit that skipped
    /// the settle aborts here, at the boundary, not at a later poll against stale counts.
    ~InvocationScope()
    {
        Require(_store->_frameAdmission.budget == BudgetState::Settled);
        Require(_store->_context == _context);
        --_context->_invocationDepth;
    }

    /// The context the invocation counts on: the store's current one when it began, which it still is while
    /// the scope lives (checked at its end). What a caller reads instead of the store's, which costs a load.
    /// @return The context.
    [[nodiscard]] ExecutionContext& context() const noexcept { return *_context; }

    InvocationScope(InvocationScope const&) = delete;
    InvocationScope(InvocationScope&&) = delete;
    InvocationScope& operator=(InvocationScope const&) = delete;
    InvocationScope& operator=(InvocationScope&&) = delete;

  private:
    /// Counts one more invocation on the store's current context, starting the step budget where it is the
    /// outermost on the thread's own stack: the constructor's work before the floating-point pin, for _store,
    /// the member initialized before it. Preconditions as the constructor's.
    /// @return The context it counted on.
    [[nodiscard]] ExecutionContext& enter() noexcept;

    Store* _store;
    ExecutionContext* _context; ///< The stack's context it counts on: the one current when it began.
    /// The IEEE defaults, for as long as the invocation runs, on every context.
    FloatEnvironmentScope _floatEnvironment;
};

/// Holds one invocation open on a store across several calls, for as long as it lives: what the
/// embedder opens (api::Store::openInvocation()) around the calls of one component call, its realloc,
/// the callee and its post-return. It holds a GrowthRecord at the invocation depth it was opened at:
/// each call made at that depth (invokeChecked()) records its refused grows in it, not in a record of
/// its own, and the record found when it began is given back when it ends. Opened with no invocation in
/// progress, it also holds the step budget: it starts a fresh one, and the outermost calls and
/// instantiations made in it share it, instead of each starting its own. Opened from a host function,
/// the budget is the call's that reached the host, as ever. It counts no invocation
/// (StoreLimits::maxNestedInvocations): a call made in it counts one while it runs, and each hop a host
/// function makes counts one more. Opened while a scope holds a record at the same depth, it joins
/// that scope: it changes and counts nothing.
///
/// It sets no floating-point environment: each call pins its own (InvocationScope). Move-only.
class SharedInvocationScope
{
  public:
    /// Holds an invocation open on @p store at its current depth, or joins the scope holding one there.
    /// @param store The store; must outlive the scope, or let go of it first (abandon()).
    /// Inline, as every direct component call opens one (Task 23b).
    explicit SharedInvocationScope(Store& store) noexcept:
        _store { &store },
        _context { &store.executionContext() },
        _role { _context->_heldDepth == _context->_invocationDepth ? Role::Joins : Role::Holds },
        _depth { _context->_invocationDepth },
        _outerDepth { _context->_heldDepth },
        _outer { _role != Role::Joins ? std::exchange(_context->_growthRecord, GrowthRecord {})
                                      : GrowthRecord {} }
    {
        if (_role == Role::Joins)
            return;
        _context->_heldDepth = _depth;
        // Only a scope opened outside every call on the thread's own stack holds the budget; within one, and
        // on a fiber's stack, the running budget goes on (P12 D6). Decided here, once, for its end too.
        if (_depth == 0 && _context == &store._threadContext)
        {
            _role = Role::HoldsBudget;
            store._steps = 0;
            store._stepsHeld = Store::StepsHeld::Yes;
        }
    }

    /// Ends the invocation it holds, restoring the record saved when it began; a joined one ends nothing.
    /// Precondition (checked): no call made in it is still running (the depth is the one it was opened at).
    ~SharedInvocationScope()
    {
        if (_role == Role::Joins)
            return;
        Require(_store->_context == _context);
        Require(_context->_invocationDepth == _depth && _context->_heldDepth == _depth);
        _context->_growthRecord = _outer;
        _context->_heldDepth = _outerDepth;
        if (_role == Role::HoldsBudget)
            _store->_stepsHeld = Store::StepsHeld::No;
    }

    /// Takes over @p other's invocation; @p other is left holding none.
    SharedInvocationScope(SharedInvocationScope&& other) noexcept;

    SharedInvocationScope(SharedInvocationScope const&) = delete;
    SharedInvocationScope& operator=(SharedInvocationScope const&) = delete;
    SharedInvocationScope& operator=(SharedInvocationScope&&) = delete;

    /// The first refused grow of each kind of the invocation, its calls' included: for a joined scope,
    /// the record of the scope it joined.
    /// @return The store's current record.
    [[nodiscard]] GrowthRecord const& refusedGrowth() const noexcept;

    /// Lets go of the store, which Store::abandonHeldInvocations() released already: the scope then ends
    /// nothing, and its destructor does not reach the store.
    void abandon() noexcept;

  private:
    /// What the scope does to its store.
    enum class Role : uint8_t
    {
        Joins,       ///< It joined an invocation in progress or held, or was moved from: it ends nothing.
        Holds,       ///< It holds the invocation, and ends it.
        HoldsBudget, ///< It holds the invocation and the step budget, and ends both.
    };

    Store* _store;
    ExecutionContext* _context; ///< The stack's context it holds on: the one current when it began.
    Role _role;
    uint32_t _depth;                     ///< The invocation depth it was opened at.
    std::optional<uint32_t> _outerDepth; ///< The held depth it found, given back when it ends.
    GrowthRecord _outer;                 ///< The record saved when it began holding.
};

/// Lends the calls made while it lives a step budget of their own, within a call in progress: what a debugger
/// calls the paused guest under, so that evaluating an expression uses up none of the guest's steps. The
/// steps taken are put back as it ends. Scopes nest, each lending its own.
///
/// Meanwhile Store::used(Limit::Steps) reads as if all of StoreLimits::maxSteps but the budget were taken. It
/// costs only who opens one: a poll counts as it always does.
class StepBudgetScope
{
  public:
    /// Lends @p steps, or StoreLimits::maxSteps where that is less. Preconditions (checked): a step budget is
    /// running (Store::isStepBudgetRunning()), as the next call would begin one of its own otherwise, and it
    /// is Settled (Store::budgetState()), as in every host call.
    /// @param store The store; must outlive the scope.
    /// @param steps The steps the calls may take together.
    StepBudgetScope(Store& store, uint64_t steps) noexcept;

    /// Puts back the steps taken before. Precondition (checked): the budget is Settled.
    ~StepBudgetScope();

    StepBudgetScope(StepBudgetScope const&) = delete;
    StepBudgetScope(StepBudgetScope&&) = delete;
    StepBudgetScope& operator=(StepBudgetScope const&) = delete;
    StepBudgetScope& operator=(StepBudgetScope&&) = delete;

  private:
    Store* _store;
    uint64_t _taken; ///< The steps the call in progress took before.
};

/// Who defined a host function (IHostFunction::origin()): whether its locals may hold exceptions no sweep
/// sees.
enum class HostOrigin : uint8_t
{
    /// The embedder's: counted by Store::hostCallsInProgress(). What it holds of the store is a handle in the
    /// root table or an escaped exception (D9), so collections run under it.
    Embedder,
    /// The component runtime's own (P12): it holds no exception past its call, so it does not hold the
    /// sweep off.
    Component,
};

/// Counts a host function call in progress on a store (Store::hostCallsInProgress(), an embedder's only)
/// for as long as it lives: what an executor opens around every host function it runs. When the host
/// function returns, it re-establishes the IEEE floating-point defaults (establishFloatDefaults()), so that
/// a host that changed the environment cannot change the results of the guest code that called it.
class HostCallScope
{
  public:
    /// Counts one more host call on @p store, if an embedder's.
    /// @param store The store; must outlive the scope.
    /// @param origin Who defined the host function.
    HostCallScope(Store& store, HostOrigin origin) noexcept;

    /// Gives the count back, and re-establishes the floating-point defaults.
    ~HostCallScope();

    HostCallScope(HostCallScope const&) = delete;
    HostCallScope(HostCallScope&&) = delete;
    HostCallScope& operator=(HostCallScope const&) = delete;
    HostCallScope& operator=(HostCallScope&&) = delete;

  private:
    Store* _store;
    HostOrigin _origin; ///< Whether the call counts.
};

/// Counts an embedder's host function call in progress on a store (Store::hostCallsInProgress()) for as long
/// as it lives, and does nothing else: what a re-entry callable's checked call back opens around itself
/// (execution::reenterChecked()), its call already in progress, whose floating-point environment is the
/// host's own to keep (D10): HostCallScope would reset it when the call back returns.
class HostCallCount
{
  public:
    /// Counts one more host call on @p store.
    /// @param store The store; must outlive the count.
    explicit HostCallCount(Store& store) noexcept: _store { &store } { ++_store->_hostCalls; }

    /// Gives the count back.
    ~HostCallCount() { --_store->_hostCalls; }

    HostCallCount(HostCallCount const&) = delete;
    HostCallCount(HostCallCount&&) = delete;
    HostCallCount& operator=(HostCallCount const&) = delete;
    HostCallCount& operator=(HostCallCount&&) = delete;

  private:
    Store* _store;
};

} // namespace isoline::runtime
