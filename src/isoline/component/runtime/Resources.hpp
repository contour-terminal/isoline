// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Extern.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/ComponentPlan.hpp>
#include <isoline/component/runtime/ElementTypes.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace isoline::component::runtime
{

using canonical::ResourceValue;

/// What destroys the resources of a host resource type: called once per own handle dropped, and once
/// per own handle a guest table still holds when its store is destroyed. The api layer re-exports it.
class IHostResourceDestructor
{
  public:
    virtual ~IHostResourceDestructor() = default;

    /// Destroys the resource @p rep represents. It must not throw, and runs no guest code.
    /// @param rep The resource's representation.
    virtual void destroy(uint32_t rep) noexcept = 0;
};

/// A host resource type's representation, as a handle holds it: one the host gave, a uint32_t (checked),
/// while a guest's `(rep i64)` resource may have any 64-bit one.
/// @param rep The representation a handle or a handle value holds.
/// @return It, as the host's API passes it.
[[nodiscard]] inline uint32_t hostRepresentation(uint64_t rep) noexcept
{
    Require(rep <= std::numeric_limits<uint32_t>::max());
    return static_cast<uint32_t>(rep);
}

/// A host resource type's identity: one token shared by every copy of one api::HostResourceType, so
/// two imports a host defines from one type are one resource type (how `resource1-again` aliases
/// `resource1`). Compared by address, never by name. The api layer re-exports it.
struct HostResourceIdentity
{
    std::string name; ///< Its name, for messages only.
};

/// A resource type a guest's `(type (resource …))` defines, as one instantiation executed it.
struct GuestImplementor
{
    uint32_t componentInstance = 0; ///< The component instance that implements it.
    /// Its `dtor`, the core function that destroys one; none for a resource without a destructor.
    std::optional<isoline::api::Function> destructor {};
    /// Its `(rep …)`: i32, or i64 (🐘), which `resource.new`, `resource.rep` and the destructor pass.
    binary::CoreValueKind rep = binary::CoreValueKind::I32;
};

/// A resource type a host defines.
struct HostImplementor
{
    std::shared_ptr<HostResourceIdentity const> identity;   ///< Its identity token; never null.
    std::shared_ptr<IHostResourceDestructor> destructor {}; ///< What destroys one; null for nothing.
};

/// Who implements a resource type: a component instance or the host (definitions.py's ResourceType's
/// `impl` and `dtor`).
using ResourceImplementor = std::variant<GuestImplementor, HostImplementor>;

/// The core type a resource type's representation is passed as: a guest's `(rep …)`; a host's is i32.
/// @param implementor The resource type's implementor.
/// @return I32 or I64.
[[nodiscard]] inline binary::CoreValueKind representationOf(ResourceImplementor const& implementor) noexcept
{
    if (auto const* const guest = std::get_if<GuestImplementor>(&implementor))
        return guest->rep;
    return binary::CoreValueKind::I32;
}

/// The runtime resource types of one ComponentStore (D5): one per execution of a resource definition,
/// so two instances of one component have two, never equal however alike; and one per host resource
/// type the store binds. Index 0 is no type, so a value-initialized ResourceTypeIndex names none.
class ResourceTypeTable
{
  public:
    /// An empty table.
    /// @param cap The most types it holds (ComponentLimits::maxResourceTypes).
    explicit ResourceTypeTable(uint32_t cap) noexcept: _cap { cap } {}

    /// Mints a fresh resource type: one per DefineResourceType executed.
    /// @param implementor Who implements it.
    /// @return Its index; or ResourceTypes when the table holds its cap already.
    /// @throws std::bad_alloc When it cannot be stored.
    [[nodiscard]] std::expected<ResourceTypeIndex, Trap> create(ResourceImplementor implementor);

    /// Who implements @p type.
    /// @param type A type of this table (checked).
    /// @return Its implementor.
    [[nodiscard]] ResourceImplementor const& operator[](ResourceTypeIndex type) const noexcept;

    /// Whether @p type is a type of this table: what to check of an index the host hands in.
    /// @param type Any index.
    /// @return Whether create() returned it.
    [[nodiscard]] bool contains(ResourceTypeIndex type) const noexcept
    {
        return type.value != 0 && type.value <= _types.size();
    }

    /// The types minted.
    /// @return Their count.
    [[nodiscard]] std::size_t size() const noexcept { return _types.size(); }

  private:
    uint32_t _cap;
    std::vector<ResourceImplementor> _types {};
};

/// Whether a component instance may call out of itself now (definitions.py's `may_leave`): cleared
/// while its `realloc` and `post-return` run.
enum class MayLeave : uint8_t
{
    No,  ///< It may not: a `canon lower`, `resource.new` or `resource.drop` traps CannotLeave.
    Yes, ///< It may.
};

/// The cap of an instance's backpressure counter (the spec's 2^16): `backpressure.inc` traps rather than
/// count to it, as Wasmtime 51's u16 counter overflows (BackpressureOverflow); it holds MaxBackpressure - 1
/// at most. Task 5 checks it in `backpressure.inc`, the one place the counter grows.
inline constexpr auto MaxBackpressure = uint32_t { 1 } << 16U;

/// What the canonical ABI keeps per component instance. Task 15 adds what its calls keep.
struct ComponentInstanceState
{
    /// A fresh instance: an empty table, free to leave.
    /// @param number Its instance number in its store.
    /// @param budget The store's handle budget.
    /// @param maxIndex The greatest handle index its table hands out.
    /// @param maxThreads The most threads its thread table holds.
    /// @param canBlock Whether it may block.
    /// @param threadUse Whether its code reads its thread.
    ComponentInstanceState(uint32_t number,
                           HandleBudget& budget,
                           uint32_t maxIndex,
                           uint32_t maxThreads,
                           CanBlock canBlock,
                           ThreadUse threadUse) noexcept:
        number { number },
        handles { budget, maxIndex },
        canBlock { canBlock },
        threadUse { threadUse },
        threads { maxThreads }
    {
    }

    uint32_t number;                   ///< Its instance number in its store: what its tasks name.
    HandleTable handles;               ///< Its handle table.
    MayLeave mayLeave = MayLeave::Yes; ///< Whether it may leave.
    /// Whether it may block (its plan's canBlockOf(), or Yes when the store forces fibers): where its calls
    /// run, fixed when its plan runs.
    CanBlock canBlock = CanBlock::No;
    /// Whether its code reads its thread (its plan's threadUseOf()): a direct route's call, which keeps no
    /// thread record, may not run it.
    ThreadUse threadUse = ThreadUse::None;
    uint32_t backpressure =
        0; ///< Its backpressure counter (`backpressure.inc`/`.dec`), below MaxBackpressure.
    uint32_t waitingToEnter = 0;       ///< The tasks waiting for its backpressure to clear.
    Thread* exclusiveThread = nullptr; ///< The thread that holds its exclusive lock; null when free.
    ThreadIndexTable threads;          ///< Its threads, by index.
};

/// Every component instance of a store, by instance number, each with its handle table. Instances are
/// never removed, and their states never move.
class InstanceTables
{
  public:
    /// No instance.
    /// @param budget The store's handle budget, which every table charges; it outlives this.
    /// @param maxIndex The greatest handle index a table hands out (HandleTable).
    /// @param maxThreads The most threads each instance's thread table holds.
    explicit InstanceTables(HandleBudget& budget,
                            uint32_t maxThreads,
                            uint32_t maxIndex = HandleTableMaxLength) noexcept:
        _budget { &budget }, _maxIndex { maxIndex }, _maxThreads { maxThreads }
    {
    }

    /// Adds an instance with an empty table, which cannot block. The caller counts instances
    /// (maxComponentInstances).
    /// @return Its number.
    /// @throws std::bad_alloc When it cannot be stored.
    [[nodiscard]] uint32_t add();

    /// Adds an instance with an empty table.
    /// @param canBlock Whether it may block (P12 D2).
    /// @param threadUse Whether its code reads its thread.
    /// @return Its number.
    /// @throws std::bad_alloc When it cannot be stored.
    [[nodiscard]] uint32_t add(CanBlock canBlock, ThreadUse threadUse);

    /// The instance @p instance.
    /// @param instance A number add() returned (checked).
    /// @return Its state.
    [[nodiscard]] ComponentInstanceState& operator[](uint32_t instance) noexcept;

    /// The instances added.
    /// @return Their count.
    [[nodiscard]] std::size_t size() const noexcept { return _instances.size(); }

    /// The store's handle budget.
    /// @return It.
    [[nodiscard]] HandleBudget& budget() const noexcept { return *_budget; }

  private:
    HandleBudget* _budget;
    uint32_t _maxIndex;
    uint32_t _maxThreads;
    std::deque<ComponentInstanceState> _instances {};
};

/// What the types of a side's arena stand for in one component instance: the runtime resource type of each
/// resource, one its definitions created or the one an import supplied; and the identity of each type a
/// stream or a future of one of its functions passes (ElementTypeTable).
class ResourceBindings
{
  public:
    /// Binds @p resource to @p type.
    /// @param resource A resource of the side's arena.
    /// @param type The runtime type it stands for.
    /// @throws std::bad_alloc When it cannot be stored.
    void bind(types::ResourceTypeId resource, ResourceTypeIndex type)
    {
        _types.insert_or_assign(resource, type);
    }

    /// @param resource A resource of the side's arena.
    /// @return Whether bind() gave it a runtime type.
    [[nodiscard]] bool isBound(types::ResourceTypeId resource) const noexcept
    {
        return _types.contains(resource);
    }

    /// The runtime type @p resource stands for.
    /// @param resource A bound resource (checked: validation binds every resource a function names).
    /// @return Its runtime type.
    [[nodiscard]] ResourceTypeIndex operator[](types::ResourceTypeId resource) const noexcept;

    /// Binds the value type @p type to its identity in the store.
    /// @param type A value type of the side's arena, not bound yet (checked).
    /// @param id Its identity.
    /// @throws std::bad_alloc When it cannot be stored.
    void bindElementType(types::TypeId type, ElementTypeId id);

    /// @param type A value type of the side's arena.
    /// @return Whether bindElementType() gave it an identity.
    [[nodiscard]] bool isElementTypeBound(types::TypeId type) const noexcept
    {
        return _elementTypes.contains(type);
    }

    /// The identity of @p type in the store.
    /// @param type A bound value type (checked: instantiation identifies every type an end of a function
    ///        passes, before the function can be called).
    /// @return Its identity.
    [[nodiscard]] ElementTypeId elementTypeOf(types::TypeId type) const noexcept;

  private:
    std::map<types::ResourceTypeId, ResourceTypeIndex> _types {};
    std::map<types::TypeId, ElementTypeId> _elementTypes {};
};

/// The resource state of one store: the handle budget, every instance's table, the runtime resource
/// types and the tasks in progress. Destroying it destroys every host resource a guest table still owns
/// (IHostResourceDestructor::destroy(), once each); no guest destructor runs.
class ResourceStore
{
  public:
    /// Empty state.
    /// @param limits Its caps: maxHandles and maxResourceTypes.
    /// @param maxIndex The greatest handle index a table hands out (HandleTable).
    explicit ResourceStore(ComponentLimits const& limits, uint32_t maxIndex = HandleTableMaxLength) noexcept:
        _budget { limits.maxHandles },
        _instances { _budget, limits.maxThreads, maxIndex },
        _types { limits.maxResourceTypes }
    {
    }

    ResourceStore(ResourceStore const&) = delete;
    ResourceStore& operator=(ResourceStore const&) = delete;
    ResourceStore(ResourceStore&&) = delete;
    ResourceStore& operator=(ResourceStore&&) = delete;
    /// Destroys every host resource an own handle of a table holds, then the tables. Precondition
    /// (checked): no task is in progress.
    ~ResourceStore();

    /// Destroys every host resource an own handle of a table holds, removing the handle: a store's
    /// teardown, which runs host code only. A second call destroys nothing more. Precondition
    /// (checked): no task is in progress, so no call is running in the store.
    void destroyHostResources() noexcept;

    /// Ends every lend, destroys every host resource as destroyHostResources() does, then empties every
    /// handle table, releasing its slots: a locked-down store's records once its threads unwound (D13).
    /// Precondition (checked): no task is in progress.
    void releaseHandles() noexcept;

    /// @return The handle budget.
    [[nodiscard]] HandleBudget& budget() noexcept { return _budget; }
    /// @return The instances.
    [[nodiscard]] InstanceTables& instances() noexcept { return _instances; }
    /// @return The runtime resource types.
    [[nodiscard]] ResourceTypeTable& types() noexcept { return _types; }
    /// @return The runtime resource types.
    [[nodiscard]] ResourceTypeTable const& types() const noexcept { return _types; }
    /// @return The tasks in progress.
    [[nodiscard]] TaskTable& tasks() noexcept { return _tasks; }

    /// Keeps owns no table holds any more for the store's end or lockdown, which destroys each host resource
    /// among them once, as it destroys the ones a table still holds: what a failed lowering leaves of owns
    /// whose guest holder locked the store down (ComponentStore::undeliver()). Uncapped, as it needs no cap:
    /// every path here fails in a way that locks the store down (a trap, or a host call's HostOwns or
    /// ResourceExhausted), after which no guest runs, so the list grows by one failure's owns at most. An
    /// async call lifts its arguments when its callee starts (on_start), so a subtask cancelled before that
    /// orphans nothing: its owns stay in the caller's table
    /// (Unwind.cancelBeforeStartLeavesTheOwnsWithTheCaller).
    /// @param owns The owns.
    /// @throws std::bad_alloc When they cannot be stored.
    void adoptOrphans(std::span<ResourceValue const> owns);

  private:
    HandleBudget _budget;
    InstanceTables _instances;
    ResourceTypeTable _types;
    TaskTable _tasks {};
    std::vector<ResourceValue> _orphans {}; ///< adoptOrphans(): destroyed at the store's end or lockdown.
};

/// The trap of the handle at @p index being of @p found where @p expected is wanted, worded as the
/// component-model suite asserts it ("expected guest-defined resource but found a different
/// guest-defined resource").
/// @param types The store's resource types; both are of it.
/// @param index The handle index.
/// @param expected The type wanted.
/// @param found The handle's type.
/// @return WrongHandleType.
/// @throws std::bad_alloc When the message cannot be stored.
[[nodiscard]] Trap wrongHandleType(ResourceTypeTable const& types,
                                   uint32_t index,
                                   ResourceTypeIndex expected,
                                   ResourceTypeIndex found);

/// The handle at @p index of @p instance's table, if it is a resource handle of @p type: what
/// `resource.rep`, `resource.drop`, lift_own and lift_borrow check first.
/// @param resources The store's resource state.
/// @param instance The instance whose table it is.
/// @param type The runtime type expected.
/// @param index The guest's handle index.
/// @return The handle, for the operation at hand only; or UnknownHandle or WrongHandleType.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<std::reference_wrapper<ResourceHandle>, Trap> resourceHandleAt(
    ResourceStore& resources, uint32_t instance, ResourceTypeIndex type, uint32_t index);

/// The waitable at @p index of @p instance's table, if it is one of @p kind: what the waitable
/// built-ins check first.
/// @param instances The store's instance tables.
/// @param instance The instance whose table it is (checked).
/// @param index The guest's handle index.
/// @param kind The kind expected.
/// @return The waitable; or UnknownHandle, or WrongHandleType for any other entry.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<Waitable*, Trap> waitableAt(InstanceTables& instances,
                                                        uint32_t instance,
                                                        uint32_t index,
                                                        WaitableKind kind);

/// The waitable set at @p index of @p instance's table: what the waitable-set built-ins check first.
/// @param instances The store's instance tables.
/// @param instance The instance whose table it is (checked).
/// @param index The guest's handle index.
/// @return The set; or UnknownHandle, or WrongHandleType for any other entry.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<WaitableSet*, Trap> waitableSetAt(InstanceTables& instances,
                                                              uint32_t instance,
                                                              uint32_t index);

class End;
class EndTable;

/// The stream or future end at @p index of @p instance's table, if it is one of @p kind carrying @p elements:
/// what a lift and the stream and future built-ins check first (definitions.py's isinstance, then
/// `end.t != t`).
/// @param instances The store's instance tables.
/// @param instance The instance whose table it is (checked).
/// @param index The guest's handle index.
/// @param kind The end kind expected.
/// @param elements What its elements must be.
/// @return The end; or UnknownHandle, or WrongHandleType for any other entry or an end of other elements.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<End*, Trap> endAt(
    InstanceTables& instances, uint32_t instance, uint32_t index, WaitableKind kind, ElementTypeId elements);

/// The scope a side's borrows belong to (definitions.py's LiftLowerContext.borrow_scope): the Task of
/// the call a callee is entered by, where borrows are lowered; the Subtask of the call a caller makes,
/// where borrows are lifted; none where no borrow may pass (a `realloc`, a result).
using BorrowScope = std::variant<std::monostate, TaskId, Subtask*>;

/// The handle operations of one side of a canonical call, on its instance's table (definitions.py's
/// lift_own, lift_borrow, lower_own, lower_borrow, lift_async_value and lower_async_value). Every check
/// precedes every change: a trap leaves the table as it was (definitions.py removes before it checks, which
/// nothing can observe once the trap locked the store down, but which would free a lent handle's slot).
class ResourceOperations final: public canonical::HandleOps
{
  public:
    /// The operations of @p instance's side.
    /// @param resources The store's resource state.
    /// @param ends The store's stream and future ends.
    /// @param instance The side's component instance.
    /// @param bindings The runtime type each resource of the side's arena stands for in it.
    /// @param scope Where the side's borrows belong.
    ResourceOperations(ResourceStore& resources,
                       EndTable& ends,
                       uint32_t instance,
                       ResourceBindings const& bindings,
                       BorrowScope scope) noexcept:
        _resources { &resources },
        _ends { &ends },
        _instance { instance },
        _bindings { &bindings },
        _scope { scope }
    {
    }

    [[nodiscard]] std::expected<ResourceValue, Trap> liftOwn(types::ResourceTypeId type,
                                                             uint32_t index) override;
    /// Precondition (checked): the scope is a Subtask.
    [[nodiscard]] std::expected<ResourceValue, Trap> liftBorrow(types::ResourceTypeId type,
                                                                uint32_t index) override;
    /// @return As HandleOps::lowerOwn(); or WrongHandleType, naming the rep, when @p value is not of
    ///         the type @p type stands for.
    [[nodiscard]] std::expected<uint32_t, Trap> lowerOwn(types::ResourceTypeId type,
                                                         ResourceValue value) override;
    /// Precondition (checked): the scope is a TaskId of a task in progress.
    /// @return As HandleOps::lowerBorrow(); or WrongHandleType as lowerOwn() reports it.
    [[nodiscard]] std::expected<uint32_t, Trap> lowerBorrow(types::ResourceTypeId type,
                                                            ResourceValue value) override;

    [[nodiscard]] std::expected<canonical::EndValue, Trap> liftEnd(types::TypeArena const& arena,
                                                                   types::TypeId type,
                                                                   uint32_t index) override;
    [[nodiscard]] std::expected<uint32_t, Trap> lowerEnd(types::TypeArena const& arena,
                                                         types::TypeId type,
                                                         canonical::EndValue value) override;

    /// Undoes a lowering that failed: removes every own handle lowerOwn() and every end's handle
    /// lowerEnd() added to the side's table, so the owns and the ends, which no instance holds again, stay
    /// with whoever passed them (nothing is destroyed). Only for a lowering no guest code
    /// has seen the result of: a `realloc` during it may not leave, so it changed no handle.
    void rollBackLoweredOwns() noexcept;

    /// The owns liftOwn() took out of the side's table so far, handed over once: what a lift that fails
    /// later leaves in no table (ComponentStore::undeliver() takes them back). A lift that succeeds hands
    /// them on in its values, and the list is dropped with the operations.
    /// @return The owns, in the order lifted.
    [[nodiscard]] std::vector<ResourceValue> takeLiftedOwns() noexcept
    {
        return std::exchange(_liftedOwns, {});
    }

  private:
    /// An end lowerEnd() gave the side's instance.
    struct LoweredEnd
    {
        uint32_t index;    ///< Its handle index there.
        runtime::End* end; ///< It; the store's table owns it.
    };

    /// The handle table of the side's instance.
    [[nodiscard]] HandleTable& table() noexcept;

    /// Checks that @p value is of the runtime type @p type stands for.
    [[nodiscard]] std::expected<ResourceTypeIndex, Trap> checkLowered(types::ResourceTypeId type,
                                                                      ResourceValue value) const;

    ResourceStore* _resources;
    EndTable* _ends;
    uint32_t _instance;
    ResourceBindings const* _bindings;
    BorrowScope _scope;
    std::vector<uint32_t> _loweredOwns {};     ///< The own handles lowerOwn() added, by index.
    std::vector<LoweredEnd> _loweredEnds {};   ///< The ends lowerEnd() added.
    std::vector<ResourceValue> _liftedOwns {}; ///< The owns liftOwn() took out of the table.
};

} // namespace isoline::component::runtime
