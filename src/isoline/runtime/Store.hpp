// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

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
#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/Forwarders.hpp>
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
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::runtime
{

/// The address of a table instance in its store.
using TableAddr = uint32_t;
/// The address of a memory instance in its store.
using MemAddr = uint32_t;
/// The address of a global instance in its store.
using GlobalAddr = uint32_t;

class IHostFunction; // HostFunction.hpp
class Store;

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

struct ExceptionRootsNode;
class ExceptionRootsRegistration;

/// The exception @p value refers to.
/// @param value The value.
/// @return Its address when it is an exnref to an exception; nullopt for any other value, null included.
[[nodiscard]] inline std::optional<ExnAddr> exceptionOf(Value const& value) noexcept
{
    if (auto const* reference = std::get_if<Ref>(&value); reference && reference->kind == RefKind::Exn)
        return reference->address;
    return std::nullopt;
}

/// What holds exnrefs the store cannot see: an executor's operand and locals stacks. A sweep of the
/// exception arena (Store::addException()) scans every registered one's values
/// (ExceptionRootsRegistration) and reclaims no exception they refer to.
///
/// The roots are a contract every engine reproduces, since what a sweep keeps decides whether a later
/// throw traps, and how many items it visits decides its step charge (PollSite::Sweep): every operand
/// and every local of every active frame, of every invocation in progress. None is pruned as dead,
/// however an engine knows it to be.
/// What the registered holders give a sweep: the values it reads, and how many more it visits without
/// reading them. A value of a type that holds no exnref (a number, a vector) refers to no exception, so a
/// holder may count it instead of handing it out; it is visited, and charged, all the same.
struct ExceptionRoots
{
    std::vector<std::span<Value const>> ranges; ///< The ranges of values the sweep reads.
    uint64_t opaqueItems = 0;                   ///< The items it visits without reading them: no exnref.
};

class IExceptionRoots
{
  public:
    virtual ~IExceptionRoots() = default;

    /// Appends the values the holder keeps: every operand and local of its active frames, as ranges, or
    /// as a count where a value's type holds no exnref (ExceptionRoots::opaqueItems). They must stay
    /// unchanged while the sweep runs, which no guest code does.
    /// @param roots Receives them.
    virtual void appendExceptionRoots(ExceptionRoots& roots) const = 0;
};

/// A function instance: a module's function, or a host function.
struct FunctionInstance
{
    TypeId typeId; ///< Its type's identity in the store (Store::type), which call_indirect compares.
    uint32_t moduleInstance; ///< A module function: the instance that defines it.
    uint32_t codeIndex;      ///< A module function: its index in that module's code section.
    /// A host function: its implementation, shared with whoever else holds it; null for a module
    /// function.
    std::shared_ptr<IHostFunction> host;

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

    /// Makes @p value its current value. Precondition (checked): @p value is of its type's kind, as
    /// validation guarantees global.set's operand and the embedder's checked writes are.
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
};

/// The store: every function, table, memory, global and module instance, addressed by index.
///
/// Instances are never removed, and adding one never moves the others, so a reference to an
/// instance stays valid as long as the store. There are two exceptions: releaseTrailing(), which drops
/// the tables and memories of an instantiation that failed before anything referred to them; and the
/// exceptions, which a sweep reclaims once nothing reaches them (addException()), their slots staying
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

    /// Interns a function type: the TypeId of the type equal to it, added if there is none. A type
    /// added gets the next TypeId, typeCount() before the call, so that instantiation can tell the
    /// TypeIds a module's types will get before it interns them, and charges its typeUnits() against
    /// StoreLimits::maxTypes.
    ///
    /// Precondition (checked): @p type is in store form, every concrete type index in it a TypeId of
    /// this store, as interning a module's types in type order makes them; and a new type fits the
    /// type budget, as instantiation checks (checkInstanceDemand()) and addHostFunction() does.
    /// @param type The type, in store form.
    /// @return Its TypeId: equal for equal types.
    [[nodiscard]] TypeId internType(binary::FuncType type);

    /// Looks a function type up without interning it.
    /// @param type The type, in store form.
    /// @return Its TypeId, or nullopt when no equal type is interned.
    [[nodiscard]] std::optional<TypeId> findType(binary::FuncType const& type) const;

    /// How many types are interned: the TypeId the next new type gets.
    /// @return The number of interned types.
    [[nodiscard]] TypeId typeCount() const noexcept;

    /// What interning @p type anew charges against StoreLimits::maxTypes.
    /// @param type The type.
    /// @return 1 + its params + its results.
    [[nodiscard]] static uint64_t typeUnits(binary::FuncType const& type) noexcept;

    /// The type with TypeId @p id. Precondition (checked): it exists. Defined inline, as the lookups every
    /// call from the host or between guests makes are (function(), functionType(), moduleInstance()).
    /// @param id The type's identity.
    /// @return The type, in store form; the reference stays valid as long as the store.
    [[nodiscard]] binary::FuncType const& type(TypeId id) const
    {
        Require(id < _types.size());
        return *_types[id];
    }

    /// Adds a host function, interning its type (internType()).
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
    /// When the arena is full (either cap below), no embedder host function is running on any stack
    /// (hostCallsInProgress() is 0) and no compiled invocation sits suspended on another stack, it first
    /// sweeps: it marks every exception reachable from the roots, through payloads, and reclaims the rest,
    /// whose addresses later allocations reuse, the lowest first. The roots are the tables', globals' and
    /// element segments' references, the registered IExceptionRoots (the executors' stacks), @p payload, and
    /// every escaped exception (markEscaped()). An address the embedder keeps past the next allocation must
    /// be escaped. No sweep runs under a host function, whose locals are no roots: there the caps hold as
    /// they are.
    ///
    /// A sweep polls at PollSite::Sweep before every SweepPollItems items it visits, each poll charging
    /// a step, so it is metered and interruptible like guest code. A poll that traps abandons the
    /// sweep before it reclaims anything: the store is as it was, the charged steps aside.
    /// @param tag The tag it is thrown with; must exist (checked).
    /// @param payload The values it carries, of the tag's params' types (checkValues(), checked).
    /// @return Its address; ExceptionLimitExceeded when the store holds StoreLimits::maxExceptions
    ///         live exceptions, or their payloads would exceed StoreLimits::maxExceptionValues, even
    ///         after a sweep; or Interrupted or StepLimitExceeded when a poll ended the sweep.
    [[nodiscard]] std::expected<ExnAddr, Trap> addException(TagAddr tag, std::vector<Value> payload);

    /// Escapes the exception @p value refers to, when it is an exnref of a live exception: no sweep
    /// reclaims it, nor the exceptions its payload refers to, for the rest of the store's life. What
    /// reaches the embedder or a host past its frame is escaped, so its address can never dangle or
    /// name another exception later. Any other value is left alone.
    /// @param value The value.
    void markEscaped(Value const& value) noexcept;

    /// How many exceptions the store holds: allocated and not reclaimed by a sweep.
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
    /// every callee entry. The charged sum is the store's, so it spans the invocations host
    /// functions nest: re-entry cannot multiply the cap. Precondition (checked): the budget is
    /// Settled (budgetState()).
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

    /// Binds a module function's dispatch row to its executor's code and context: what an executor
    /// does for its instance's functions when it prepares the instance
    /// (ICodeExecutor::prepareInstance()). The row's typeId stays as the store wrote it.
    ///
    /// Precondition (checked): the store keeps dispatch rows (StoreServices::dispatchRows); @p address
    /// is a function of the store, and a module function: a host function's row keeps null code, which
    /// generated code takes for the host-call path; and @p moduleInstance defines it, so that an
    /// instance's executor binds its own functions only, never those it imports with its own context.
    /// @param address The function's address.
    /// @param moduleInstance The instance being prepared, which must define the function.
    /// @param targets Its entry, its tail entry and its context, as its executor defines them.
    void bindDispatch(FuncAddr address, uint32_t moduleInstance, DispatchTargets const& targets) noexcept;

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

    /// How many holders of exception roots are registered with the store (ExceptionRootsRegistration): one
    /// per invocation of guest code in progress, of whichever engine, nested ones included.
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
    /// allocated (addException()) and no sweep reclaimed. A host's address of an exception it never
    /// allocated is not, nor is one a sweep reclaimed until an allocation reuses it.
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
        return type(function(address).typeId);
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
    friend class ExceptionRootsRegistration;
    friend class PollGate;
    friend class execution::TypedLane; // a typed call's entry: the scopes' work, its checks made ahead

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
        Held,    ///< A live exception a sweep reclaims when nothing reaches it.
        Escaped, ///< A live exception that reached the embedder or a host: never reclaimed.
        Free,    ///< Reclaimed, on the free list until an allocation reuses it.
    };

    /// An exception arena slot: the exception and its state, in one element, so that adding one is a
    /// single allocation that either happens or does not.
    struct ExceptionEntry
    {
        ExceptionInstance instance; ///< The exception; empty when Free.
        ExceptionSlot slot = ExceptionSlot::Held;
    };

    /// Whether one more exception of @p payloadSize values fits within both caps.
    [[nodiscard]] bool exceptionFits(std::size_t payloadSize) const noexcept;

    /// Marks every exception reachable from the roots, @p pending included, and reclaims the rest,
    /// polling at PollSite::Sweep before every SweepPollItems items it visits.
    /// @param pending The payload being added, not yet in the arena.
    /// @return Nothing once swept; the trap of the poll that abandoned it, nothing reclaimed.
    [[nodiscard]] std::expected<void, Trap> sweepExceptions(std::span<Value const> pending);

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
    StoreLimits _limits;
    uint64_t _exceptionValues = 0;  ///< The payload values of every exception held.
    uint64_t _memoryBytes = 0;      ///< The bytes of every memory, charged against maxMemoryBytes.
    uint64_t _memoryGeneration = 0; ///< Every successful growth of a memory (memoryGeneration()).
    uint64_t _tableElements = 0;    ///< The slots of every table, charged against maxTableElements.
    uint64_t _typeUnits = 0;        ///< The type units of every interned type, charged against maxTypes.
    uint32_t _hostCalls = 0;        ///< The host functions running, nested ones included.
    uint64_t _steps = 0;            ///< The steps the latest outermost invocation took.
    StepsHeld _stepsHeld = StepsHeld::No; ///< Whether the step budget is held across outermost calls.
    uint64_t _chargedStackValues = 0;     ///< The static costs of the frames in progress.
    uint64_t _callableGeneration = 1;     ///< Every function and tag added (callableGeneration()).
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
    /// A sweep's executor values (IExceptionRoots), kept to reuse its ranges' capacity.
    ExceptionRoots _sweepRoots;
    ExceptionRootsNode* _exceptionRoots = nullptr; ///< The registered roots' list; non-owning.
    std::vector<uint8_t> _exceptionMarks;          ///< A sweep's mark per slot, kept to reuse its capacity.
    std::vector<ExnAddr> _exceptionWorklist;       ///< A sweep's mark stack, kept to reuse its capacity.
    StableVector<ModuleInstance> _moduleInstances;
    /// The contexts other than the current one with an invocation in progress or held on them
    /// (ExecutionContext::hasInvocations()): fibers suspended in an invocation, which a store must not be
    /// destroyed under.
    uint32_t _contextsAway = 0;
    ExecutionContext _threadContext; ///< The thread's own stack's, which belongs to this store.
    ExecutionContext* _context;      ///< The current stack's; never null.

    /// Every interned type and its TypeId. An ordered map, not a hash table: types are the guest's
    /// to choose, and a lookup costs O(log n) comparisons whatever they are.
    std::map<binary::FuncType, TypeId> _typeIds;
    /// The interned types by TypeId, pointing at _typeIds' keys, which never move.
    std::vector<binary::FuncType const*> _types;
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

/// A place in a store's list of exception roots (ExceptionRootsRegistration).
struct ExceptionRootsNode
{
    IExceptionRoots const* roots = nullptr; ///< The holder.
    ExceptionRootsNode* previous = nullptr; ///< The node before it in the store's list; non-owning.
    ExceptionRootsNode* next = nullptr;     ///< The node after it; non-owning.
};

/// Registers an IExceptionRoots with a store for as long as it lives, so that a sweep keeps what the
/// holder refers to. An intrusive list node: registering allocates nothing. Defined after Store, inline:
/// every invocation of every engine registers its roots on entry and unregisters them on exit.
class ExceptionRootsRegistration
{
  public:
    /// Registers @p roots with @p store.
    /// @param store The store; must outlive the registration.
    /// @param roots The holder; must outlive the registration.
    ExceptionRootsRegistration(Store& store, IExceptionRoots const& roots) noexcept:
        _store { &store }, _node { .roots = &roots, .previous = nullptr, .next = store._exceptionRoots }
    {
        if (_node.next != nullptr)
            _node.next->previous = &_node;
        store._exceptionRoots = &_node;
    }

    /// Unregisters it.
    ~ExceptionRootsRegistration()
    {
        if (_node.previous != nullptr)
            _node.previous->next = _node.next;
        else
            _store->_exceptionRoots = _node.next;
        if (_node.next != nullptr)
            _node.next->previous = _node.previous;
    }

    ExceptionRootsRegistration(ExceptionRootsRegistration const&) = delete;
    ExceptionRootsRegistration(ExceptionRootsRegistration&&) = delete;
    ExceptionRootsRegistration& operator=(ExceptionRootsRegistration const&) = delete;
    ExceptionRootsRegistration& operator=(ExceptionRootsRegistration&&) = delete;

  private:
    Store* _store;            ///< The store it is registered with.
    ExceptionRootsNode _node; ///< Its place in the store's list.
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

/// Who defined a host function (IHostFunction::origin()): whether its locals may hold exceptions no sweep
/// sees.
enum class HostOrigin : uint8_t
{
    /// The embedder's: its locals may hold exceptions the store's roots do not reach, so no sweep runs
    /// while it does (Store::hostCallsInProgress()).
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

} // namespace isoline::runtime
