// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/runtime/ContextSlot.hpp>

namespace isoline::component::runtime
{

struct BuiltinBinding;
class ComponentStore;
class EndTable;
class Task;

/// What a canonical built-in reaches of its store while a core instance calls it. Task 15's
/// ComponentStore implements it; tests use a fake.
class IBuiltinHost
{
  public:
    virtual ~IBuiltinHost() = default;

    /// The store's resource state.
    /// @return It.
    [[nodiscard]] virtual ResourceStore& resources() noexcept = 0;

    /// The store's stream and future ends, which the stream and future built-ins make, copy through and drop.
    /// @return Its EndTable.
    [[nodiscard]] virtual EndTable& ends() noexcept = 0;

    /// Where a built-in's trap waits while it crosses the core frames as carrierTrap().
    /// @return The store's carrier.
    [[nodiscard]] virtual canonical::PendingTrap& pendingTrap() noexcept = 0;

    /// The component thread whose code runs now (definitions.py's current_thread(),
    /// Scheduler::innermostThread()): what a built-in reading its thread reads, and what a blocking one
    /// suspends; a seatless one, of a call on its caller's stack, blocks never (BlockSync).
    /// @return It; null on the host's stack outside a call, or in a direct call, which keeps no
    /// thread, as its callee has no built-in that reads or blocks one (directPlanOf()).
    [[nodiscard]] virtual Thread* currentThread() const noexcept = 0;

    /// The task whose code runs now: the innermost call in progress on the current stack (definitions.py's
    /// current_task(), Scheduler::currentTask()).
    /// @return It; null on the host's stack outside a call.
    [[nodiscard]] virtual Task* currentTask() const noexcept = 0;

    /// `task.return`'s delivery, once taskReturn() checked it: lifts @p task's result from @p flatArgs with
    /// @p binding's options and hands it to the task's caller (Task::returnResult()).
    /// @param task The current task, lifted with `async`, whose result type and options @p binding matches.
    /// @param binding The `task.return` built-in's binding.
    /// @param flatArgs The core arguments: the result's flattening.
    /// @return Nothing; or a lift's trap, TaskResolved, BorrowOutstanding, CannotEnter, or the caller's
    ///         failure.
    /// @throws std::bad_alloc When the host cannot allocate.
    [[nodiscard]] virtual std::expected<void, CallError> returnFromTask(
        Task& task, BuiltinBinding const& binding, std::span<isoline::api::Value const> flatArgs) = 0;

    /// Runs a guest resource type's destructor on @p rep, as `resource.drop` does: the destructor lifted
    /// into its implementing instance and lowered into @p callerInstance (definitions.py's
    /// canon_resource_drop), so the call may re-enter the component, nested in the drop.
    /// @param implementor The resource type's implementor; it has a destructor.
    /// @param callerInstance The instance that dropped the handle.
    /// @param rep The resource's representation.
    /// @return Nothing, or the trap the call ended in.
    [[nodiscard]] virtual std::expected<void, Trap> callGuestDestructor(GuestImplementor const& implementor,
                                                                        uint32_t callerInstance,
                                                                        uint64_t rep) = 0;
};

/// `canon resource.new` (definitions.py's canon_resource_new): adds an own handle of @p rep to the
/// instance's table.
/// @param host The store.
/// @param instance The instance whose core code called it, which defines @p type.
/// @param type The runtime resource type of the built-in's type index there.
/// @param rep The representation: an i32's bits, or an i64's for a `(rep i64)` resource.
/// @return The new handle's index; or CannotLeave, or Handles.
/// @throws std::bad_alloc When the host cannot allocate.
[[nodiscard]] std::expected<uint32_t, Trap> resourceNew(IBuiltinHost& host,
                                                        uint32_t instance,
                                                        ResourceTypeIndex type,
                                                        uint64_t rep);

/// `canon resource.drop` (definitions.py's canon_resource_drop): removes the handle at @p index; for an
/// own handle, runs the type's destructor (a host's IHostResourceDestructor::destroy(), or the guest's
/// through IBuiltinHost::callGuestDestructor()) after the handle is gone, so a destructor re-entering
/// the instance finds the slot free; for a borrow, ends its lend to the task it was lent to.
/// @param host The store.
/// @param instance The instance whose core code called it.
/// @param type The runtime resource type of the built-in's type index there.
/// @param index The guest's handle index.
/// @return Nothing; or CannotLeave, UnknownHandle, WrongHandleType, LendOutstanding, BorrowOutstanding
///         for a borrow whose call has ended, or the destructor's trap.
/// @throws std::bad_alloc When the host cannot allocate.
[[nodiscard]] std::expected<void, Trap> resourceDrop(IBuiltinHost& host,
                                                     uint32_t instance,
                                                     ResourceTypeIndex type,
                                                     uint32_t index);

/// `canon resource.rep` (definitions.py's canon_resource_rep): the representation of the handle at
/// @p index.
/// @param host The store.
/// @param instance The instance whose core code called it.
/// @param type The runtime resource type of the built-in's type index there.
/// @param index The guest's handle index.
/// @return The representation; or UnknownHandle or WrongHandleType.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<uint64_t, Trap> resourceRep(IBuiltinHost& host,
                                                        uint32_t instance,
                                                        ResourceTypeIndex type,
                                                        uint32_t index);

/// Whether P11 runs a canonical built-in (R6: the refusal is zero).
enum class BuiltinSupport : uint8_t
{
    Unimplemented, ///< Validation refuses it (🔀, 🧵, 📝 and ➡️ rows): P12 implements it.
    Implemented,   ///< Instantiation makes a core function of it.
};

/// The access a `context.get` or `context.set` makes, from its immediates: its core type, i32 or i64, and its
/// slot (validated).
/// @param direction Which of the two it is.
/// @param immediates Its stored immediates, as binary::CanonDefinition keeps them.
/// @return The access.
[[nodiscard]] isoline::runtime::ContextSlotAccess contextSlotAccessOf(
    isoline::runtime::ContextSlotDirection direction, std::span<uint32_t const> immediates) noexcept;

/// What a built-in's core function is made for: its store, the instance that defines it, what its
/// immediates name there, and its canonical options resolved.
struct BuiltinBinding
{
    IBuiltinHost& host; ///< The store; outlives the function.
    /// The built-in, for a factory that makes the core functions of several (makeEndBuiltin()).
    binary::CanonBuiltin builtin = binary::CanonBuiltin::ResourceNew;
    uint32_t instance = 0;      ///< The component instance whose `canon` defines it.
    ResourceTypeIndex type {};  ///< The runtime resource type of its type index, for a resource built-in.
    InstanceSide side {};       ///< The defining instance's types and bindings.
    ResolvedOptions options {}; ///< Its canonical options, resolved.
    /// The value type it names, in the side's arena: `task.return`'s result, if any, or the stream or future
    /// type of a built-in of BuiltinOperand::EndType.
    std::optional<types::TypeId> valueType {};
    std::optional<isoline::api::Table> table {}; ///< The table it reads (`thread.new-indirect`).
    /// Its stored immediates, as binary::CanonDefinition keeps them (`context.get`'s type and slot,
    /// `subtask.cancel`'s `async`).
    std::vector<uint32_t> immediates {};
    /// The core type of the functions it starts threads with (`thread.new-indirect`).
    std::optional<isoline::api::FuncType> startType {};
    /// The store, for a built-in that reaches past IBuiltinHost (the subtask, waitable-set and
    /// `thread.new-indirect` built-ins); null under a test's host.
    ComponentStore* store = nullptr;
};

/// What a built-in's type-index immediate names, which instantiation resolves into its BuiltinBinding.
enum class BuiltinOperand : uint8_t
{
    None,         ///< Nothing.
    ResourceType, ///< Its first immediate is a resource type: BuiltinBinding::type.
    /// Its second immediate is a core table, BuiltinBinding::table, and its start type is resolved:
    /// BuiltinBinding::startType (`thread.new-indirect`).
    StartTable,
    /// Its first immediate is a stream or a future type, BuiltinBinding::valueType, whose ends' element type
    /// instantiation identifies before the factory runs (ElementTypeTable::identify()).
    EndType,
};

/// A built-in's core function: its core type and implementation, for api::Store::define().
struct BuiltinFunction
{
    isoline::api::FuncType type;                           ///< Its core function type.
    std::shared_ptr<isoline::api::IHostFunction> function; ///< Its implementation; never null.
};

/// Makes a built-in's core function. A trap it raises is stored in IBuiltinHost::pendingTrap() and the
/// core call ends with carrierTrap().
using BuiltinFactory = BuiltinFunction (*)(BuiltinBinding const& binding);

/// One row of BuiltinHandlerTable: a built-in, whether P11 runs it, and what makes its core function.
struct BuiltinHandlerRow
{
    binary::CanonBuiltin builtin; ///< The built-in; equal to its enumerator, past Lift and Lower.
    BuiltinSupport support;       ///< Whether P11 runs it.
    BuiltinFactory factory;       ///< What makes its core function; null when Unimplemented.
    BuiltinOperand operand = BuiltinOperand::None; ///< What its type-index immediate names.
};

/// The core function of `resource.new`: (rep) -> (i32 index), its rep the resource type's `(rep …)`.
[[nodiscard]] BuiltinFunction makeResourceNew(BuiltinBinding const& binding);
/// The core function of `resource.drop`: (i32 index) -> ().
[[nodiscard]] BuiltinFunction makeResourceDrop(BuiltinBinding const& binding);
/// The core function of `resource.rep`: (i32 index) -> (rep), its rep the resource type's `(rep …)`.
[[nodiscard]] BuiltinFunction makeResourceRep(BuiltinBinding const& binding);
/// The core function of `task.return` (AsyncBuiltins.cpp): its result's flattening -> (). Precondition: the
/// binding has a store.
[[nodiscard]] BuiltinFunction makeTaskReturn(BuiltinBinding const& binding);

/// The core functions of the task, subtask, waitable, context and thread built-ins (AsyncBuiltins.cpp), each
/// of the core type validation gives it. Those marked so reach past IBuiltinHost: their binding has a store.
[[nodiscard]] BuiltinFunction makeBackpressureInc(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc
[[nodiscard]] BuiltinFunction makeBackpressureDec(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc
[[nodiscard]] BuiltinFunction makeTaskCancel(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc
/// No host call reaches it: the engines make its access themselves (runtime::callContextSlot()).
[[nodiscard]] BuiltinFunction makeContextGet(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc
/// No host call reaches it: the engines make its access themselves (runtime::callContextSlot()).
[[nodiscard]] BuiltinFunction makeContextSet(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc A store.
[[nodiscard]] BuiltinFunction makeSubtaskCancel(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc A store.
[[nodiscard]] BuiltinFunction makeSubtaskDrop(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc A store.
[[nodiscard]] BuiltinFunction makeWaitableSetNew(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc A store.
[[nodiscard]] BuiltinFunction makeWaitableSetWait(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc A store.
[[nodiscard]] BuiltinFunction makeWaitableSetPoll(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc A store.
[[nodiscard]] BuiltinFunction makeWaitableSetDrop(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc
[[nodiscard]] BuiltinFunction makeWaitableJoin(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc
[[nodiscard]] BuiltinFunction makeThreadIndex(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc A store, a table and a start type.
[[nodiscard]] BuiltinFunction makeThreadNewIndirect(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc
[[nodiscard]] BuiltinFunction makeThreadResumeLater(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc
[[nodiscard]] BuiltinFunction makeThreadSuspend(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc
[[nodiscard]] BuiltinFunction makeThreadYield(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc
[[nodiscard]] BuiltinFunction makeThreadSuspendThenResume(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc
[[nodiscard]] BuiltinFunction makeThreadYieldThenResume(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc
[[nodiscard]] BuiltinFunction makeThreadSuspendThenPromote(BuiltinBinding const& binding);
/// @copydoc makeBackpressureInc
[[nodiscard]] BuiltinFunction makeThreadYieldThenPromote(BuiltinBinding const& binding);

/// The core function of a stream or future built-in (StreamBuiltins.cpp), the one BuiltinBinding::builtin
/// names, of the core type validation gives it. Precondition: the binding has a store and a valueType.
[[nodiscard]] BuiltinFunction makeEndBuiltin(BuiltinBinding const& binding);

/// A row of BuiltinHandlerTable for a built-in that needs no operand.
/// @param builtin The built-in.
/// @param factory What makes its core function.
/// @return Its row.
[[nodiscard]] consteval BuiltinHandlerRow implemented(binary::CanonBuiltin builtin,
                                                      BuiltinFactory factory) noexcept
{
    return BuiltinHandlerRow { .builtin = builtin,
                               .support = BuiltinSupport::Implemented,
                               .factory = factory,
                               .operand = BuiltinOperand::None };
}

/// A row of BuiltinHandlerTable for a stream or future built-in (BuiltinOperand::EndType).
/// @param builtin The built-in.
/// @return Its row.
[[nodiscard]] consteval BuiltinHandlerRow endBuiltin(binary::CanonBuiltin builtin) noexcept
{
    return BuiltinHandlerRow { .builtin = builtin,
                               .support = BuiltinSupport::Implemented,
                               .factory = &makeEndBuiltin,
                               .operand = BuiltinOperand::EndType };
}

/// The first built-in BuiltinHandlerTable holds: `lift` and `lower` are not built-ins of their own but
/// how functions cross (Task 15).
inline constexpr auto FirstHandledBuiltin = binary::CanonBuiltin::ResourceNew;

/// A row of BuiltinHandlerTable that P12 implements.
/// @param builtin The built-in.
/// @return Its row.
[[nodiscard]] consteval BuiltinHandlerRow unimplemented(binary::CanonBuiltin builtin) noexcept
{
    return BuiltinHandlerRow { .builtin = builtin,
                               .support = BuiltinSupport::Unimplemented,
                               .factory = nullptr,
                               .operand = BuiltinOperand::None };
}

/// Every canonical built-in past `lift` and `lower`, in enumerator order, with what runs it.
inline constexpr auto BuiltinHandlerTable = std::to_array<BuiltinHandlerRow>({
    { .builtin = binary::CanonBuiltin::ResourceNew,
      .support = BuiltinSupport::Implemented,
      .factory = &makeResourceNew,
      .operand = BuiltinOperand::ResourceType },
    { .builtin = binary::CanonBuiltin::ResourceDrop,
      .support = BuiltinSupport::Implemented,
      .factory = &makeResourceDrop,
      .operand = BuiltinOperand::ResourceType },
    { .builtin = binary::CanonBuiltin::ResourceRep,
      .support = BuiltinSupport::Implemented,
      .factory = &makeResourceRep,
      .operand = BuiltinOperand::ResourceType },
    implemented(binary::CanonBuiltin::BackpressureInc, &makeBackpressureInc),
    implemented(binary::CanonBuiltin::BackpressureDec, &makeBackpressureDec),
    { .builtin = binary::CanonBuiltin::TaskReturn,
      .support = BuiltinSupport::Implemented,
      .factory = &makeTaskReturn,
      .operand = BuiltinOperand::None },
    implemented(binary::CanonBuiltin::TaskCancel, &makeTaskCancel),
    implemented(binary::CanonBuiltin::ContextGet, &makeContextGet),
    implemented(binary::CanonBuiltin::ContextSet, &makeContextSet),
    implemented(binary::CanonBuiltin::SubtaskCancel, &makeSubtaskCancel),
    implemented(binary::CanonBuiltin::SubtaskDrop, &makeSubtaskDrop),
    endBuiltin(binary::CanonBuiltin::StreamNew),
    endBuiltin(binary::CanonBuiltin::StreamRead),
    endBuiltin(binary::CanonBuiltin::StreamWrite),
    endBuiltin(binary::CanonBuiltin::StreamCancelRead),
    endBuiltin(binary::CanonBuiltin::StreamCancelWrite),
    endBuiltin(binary::CanonBuiltin::StreamDropReadable),
    endBuiltin(binary::CanonBuiltin::StreamDropWritable),
    endBuiltin(binary::CanonBuiltin::StreamForward),
    endBuiltin(binary::CanonBuiltin::FutureNew),
    endBuiltin(binary::CanonBuiltin::FutureRead),
    endBuiltin(binary::CanonBuiltin::FutureWrite),
    endBuiltin(binary::CanonBuiltin::FutureCancelRead),
    endBuiltin(binary::CanonBuiltin::FutureCancelWrite),
    endBuiltin(binary::CanonBuiltin::FutureDropReadable),
    endBuiltin(binary::CanonBuiltin::FutureDropWritable),
    endBuiltin(binary::CanonBuiltin::FutureForward),
    unimplemented(binary::CanonBuiltin::ErrorContextNew),
    unimplemented(binary::CanonBuiltin::ErrorContextDebugMessage),
    unimplemented(binary::CanonBuiltin::ErrorContextDrop),
    implemented(binary::CanonBuiltin::WaitableSetNew, &makeWaitableSetNew),
    implemented(binary::CanonBuiltin::WaitableSetWait, &makeWaitableSetWait),
    implemented(binary::CanonBuiltin::WaitableSetPoll, &makeWaitableSetPoll),
    implemented(binary::CanonBuiltin::WaitableSetDrop, &makeWaitableSetDrop),
    implemented(binary::CanonBuiltin::WaitableJoin, &makeWaitableJoin),
    implemented(binary::CanonBuiltin::ThreadIndex, &makeThreadIndex),
    { .builtin = binary::CanonBuiltin::ThreadNewIndirect,
      .support = BuiltinSupport::Implemented,
      .factory = &makeThreadNewIndirect,
      .operand = BuiltinOperand::StartTable },
    implemented(binary::CanonBuiltin::ThreadResumeLater, &makeThreadResumeLater),
    implemented(binary::CanonBuiltin::ThreadSuspend, &makeThreadSuspend),
    implemented(binary::CanonBuiltin::ThreadYield, &makeThreadYield),
    implemented(binary::CanonBuiltin::ThreadSuspendThenResume, &makeThreadSuspendThenResume),
    implemented(binary::CanonBuiltin::ThreadYieldThenResume, &makeThreadYieldThenResume),
    implemented(binary::CanonBuiltin::ThreadSuspendThenPromote, &makeThreadSuspendThenPromote),
    implemented(binary::CanonBuiltin::ThreadYieldThenPromote, &makeThreadYieldThenPromote),
    unimplemented(binary::CanonBuiltin::ThreadSpawnRef),
    unimplemented(binary::CanonBuiltin::ThreadSpawnIndirect),
    unimplemented(binary::CanonBuiltin::ThreadAvailableParallelism),
});

static_assert(
    [] {
        auto expected = static_cast<std::size_t>(FirstHandledBuiltin);
        for (auto const& row: BuiltinHandlerTable)
        {
            if (static_cast<std::size_t>(row.builtin) != expected
                || (row.support == BuiltinSupport::Implemented) != (row.factory != nullptr))
                return false;
            ++expected;
        }
        return expected == static_cast<std::size_t>(binary::LastCanonBuiltin) + 1;
    }(),
    "BuiltinHandlerTable must hold one row per built-in past lift and lower, in enumerator order, "
    "with a factory exactly when Implemented");

/// The row of @p builtin.
/// @param builtin A built-in past `lift` and `lower` (checked).
/// @return Its BuiltinHandlerTable row.
[[nodiscard]] BuiltinHandlerRow const& builtinHandlerRow(binary::CanonBuiltin builtin) noexcept;

} // namespace isoline::component::runtime
