// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/AsyncBuiltins.hpp>

#include <core/Assert.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/Limits.hpp>
#include <isoline/component/canonical/GuestMemory.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/BuiltinCalls.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/component/validate/Subtyping.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/HostCall.hpp>

namespace isoline::component::runtime
{

using canonical::TrapCode;
using canonical::trapOf;

namespace
{

    /// The function type `func(v: result)` of a `task.return` of @p result, whose lowering is its core type.
    [[nodiscard]] types::FunctionTypeInfo taskReturnType(std::optional<types::TypeId> result)
    {
        auto type = types::FunctionTypeInfo {};
        if (result)
            type.params.emplace_back(types::SharedName { std::string { "v" } }, *result);
        return type;
    }

    /// Whether `task.return`'s options @p given are the task's @p task (definitions.py's LiftOptions.equal):
    /// the string encoding, and the memory when `task.return` names one. One that names none needs none (its
    /// result holds no pointer), as Wasmtime 51 rules (concurrent.rs, task_return), so a lift with a memory
    /// may return a scalar result through a `task.return` without one (cross-abi-calls).
    [[nodiscard]] bool sameLiftOptions(ResolvedOptions const& given, ResolvedOptions const& task) noexcept
    {
        if (given.encoding != task.encoding)
            return false;
        return !given.memory || (task.memory && given.memory->address() == task.memory->address());
    }

    /// Whether `task.return`'s result type @p given is the task's @p task (definitions.py compares them
    /// structurally): equal ids are equal types; two definitions of one structure are two ids, compared by
    /// the validator's equality (Wasmtime 51 compares interned type indices, structural too).
    [[nodiscard]] bool sameResult(types::TypeArena const& arena,
                                  std::optional<types::TypeId> given,
                                  std::optional<types::TypeId> task)
    {
        if (given == task)
            return true;
        if (!given || !task)
            return false;
        auto const none = validate::ResourceMapping {};
        auto relation = validate::TypeRelation { arena, arena, none, ComponentLimits {} };
        return relation.isEqual(*given, *task).has_value();
    }

    /// `task.return`'s core function.
    class TaskReturn final: public isoline::api::IHostFunction
    {
      public:
        explicit TaskReturn(BuiltinBinding binding): _binding { std::move(binding) } {}

        [[nodiscard]] std::expected<void, isoline::api::Abrupt> call(
            isoline::api::HostContext& /*context*/,
            std::span<isoline::api::Value const> args,
            std::span<isoline::api::Value> /*results*/) noexcept override
        {
            auto returned = taskReturn(_binding, args);
            if (returned)
                return {};
            return std::unexpected { abruptOf(_binding.host, std::move(returned.error())) };
        }

      private:
        BuiltinBinding _binding;
    };

    /// definitions.py's unpack_event (2329-2335): @p event's index and payload at @p pointer of the binding's
    /// memory, each as `store` writes a u32.
    /// @return The event's code; or UnalignedPointer or OutOfBounds.
    [[nodiscard]] std::expected<uint32_t, Trap> unpackEvent(ComponentStore& store,
                                                            BuiltinBinding const& binding,
                                                            uint64_t pointer,
                                                            Event const& event)
    {
        // Validation gives each event built-in a memory.
        Require(binding.options.memory.has_value());
        auto memory = GuestMemory { store,
                                    *binding.options.memory,
                                    binding.options.realloc,
                                    binding.options.pointer,
                                    store.instanceState(binding.instance),
                                    MemoryViewing::None };
        for (auto const& [offset, value]:
             std::to_array<std::pair<uint64_t, uint32_t>>({ { 0, event.p1 }, { 4, event.p2 } }))
        {
            auto const address = pointer + offset;
            auto bytes = std::array<std::byte, 4> {};
            for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
                bytes[index] = static_cast<std::byte>((value >> (8U * index)) & 0xFFU);
            if (auto checked = canonical::checkRange(address, bytes.size(), 4, memory.size()); !checked)
                return std::unexpected { std::move(checked.error()) };
            if (auto written = memory.write(address, bytes); !written)
                return std::unexpected { std::move(written.error()) }; // uncovered(defence)
        }
        return static_cast<uint32_t>(event.code);
    }

    /// The registration of a thread thread.new-indirect made in its instance's thread table, undone when the
    /// thread's entry goes, however the thread ends (definitions.py's unregister_thread, its table half).
    class ThreadRegistration
    {
      public:
        explicit ThreadRegistration(ComponentInstanceState& instance) noexcept: _instance { &instance } {}
        ThreadRegistration(ThreadRegistration const&) = delete;
        ThreadRegistration& operator=(ThreadRegistration const&) = delete;
        ThreadRegistration(ThreadRegistration&&) = delete;
        ThreadRegistration& operator=(ThreadRegistration&&) = delete;
        ~ThreadRegistration() { leave(); }

        /// Registers @p thread, once.
        /// @return Its index; or Threads at the table's cap.
        [[nodiscard]] std::expected<uint32_t, Trap> enter(Thread& thread)
        {
            Require(_thread == nullptr);
            auto added = _instance->threads.add(thread);
            if (added)
                _thread = &thread;
            return added;
        }

        /// Unregisters the thread, if it still is.
        void leave() noexcept
        {
            if (_thread != nullptr)
                _instance->threads.remove(*std::exchange(_thread, nullptr));
        }

      private:
        ComponentInstanceState* _instance;
        Thread* _thread = nullptr;
    };

} // namespace

std::expected<void, CallError> taskReturn(BuiltinBinding const& binding,
                                          std::span<isoline::api::Value const> flatArgs)
{
    auto& host = binding.host;
    if (host.resources().instances()[binding.instance].mayLeave == MayLeave::No)
        return std::unexpected { CallError { trapOf(TrapCode::CannotLeave) } };
    // definitions.py's current_task(): the innermost call's. A task lifted without `async` returns its
    // results itself, and one on its caller's stack has no function of its own to return from.
    auto* const task = host.currentTask();
    auto const* const function = task != nullptr ? task->function() : nullptr;
    if (function == nullptr || function->options.abi == canonical::AsyncOption::Sync)
        return std::unexpected { CallError { trapOf(TrapCode::TaskSynchronous, "task.return") } };
    // Another component's arena is another component's task.
    auto const& type = (*function->side.arena)[function->type];
    if (binding.side.arena != function->side.arena
        || !sameResult(*binding.side.arena, binding.valueType, type.result)
        || !sameLiftOptions(binding.options, function->options))
        return std::unexpected { CallError { trapOf(TrapCode::TaskReturnMismatch) } };
    return host.returnFromTask(*task, binding, flatArgs);
}

std::expected<void, CallError> deliverTaskReturn(ComponentStore& store,
                                                 Task& task,
                                                 BuiltinBinding const& binding,
                                                 std::span<isoline::api::Value const> flatArgs)
{
    auto const* const function = task.function();
    Require(function != nullptr);
    auto const& type = (*function->side.arena)[function->type];
    auto& resources = store.resources();
    auto handles =
        ResourceOperations { resources, store.ends(), binding.instance, *binding.side.bindings, task.id() };
    auto memory = std::optional<GuestMemory> {};
    if (binding.options.memory)
        memory.emplace(store,
                       *binding.options.memory,
                       binding.options.realloc,
                       binding.options.pointer,
                       store.instanceState(binding.instance),
                       MemoryViewing::None);
    auto context = canonical::LiftContext { .arena = *binding.side.arena,
                                            .layouts = binding.side.layouts->all(),
                                            .memory = memory ? &*memory : nullptr,
                                            .encoding = binding.options.encoding,
                                            .budget = store.liveBytes(),
                                            .handles = handles,
                                            .scratch = store.scratch(),
                                            .pointer = binding.options.pointer };
    auto const results =
        type.result ? std::vector<types::TypeId> { *type.result } : std::vector<types::TypeId> {};
    return liftFromGuest(store, context, handles, results, flatArgs, canonical::MaxFlatParams, type.handles)
        .and_then([&](PassedValues values) { return task.returnResult(std::move(values)); });
}

BuiltinFunction makeTaskReturn(BuiltinBinding const& binding)
{
    auto const signature = canonical::flattenFunction(*binding.side.layouts,
                                                      taskReturnType(binding.valueType),
                                                      binding.options.abiOptions(),
                                                      canonical::FlattenContext::Lower);
    return BuiltinFunction { .type = coreFunctionType(signature),
                             .function = std::make_shared<TaskReturn>(binding) };
}

std::expected<void, Trap> backpressureInc(IBuiltinHost& host, uint32_t instance)
{
    auto& state = host.resources().instances()[instance];
    Require(state.backpressure < MaxBackpressure);
    if (state.backpressure + 1 == MaxBackpressure)
        return std::unexpected { trapOf(TrapCode::BackpressureOverflow) };
    ++state.backpressure;
    return {};
}

std::expected<void, Trap> backpressureDec(IBuiltinHost& host, uint32_t instance)
{
    auto& state = host.resources().instances()[instance];
    if (state.backpressure == 0)
        return std::unexpected { trapOf(TrapCode::BackpressureUnderflow) };
    --state.backpressure;
    return {};
}

std::expected<void, CallError> taskCancel(IBuiltinHost& host, uint32_t instance)
{
    if (auto left = checkMayLeave(host, instance); !left)
        return std::unexpected { CallError { std::move(left.error()) } };
    // definitions.py's trap_if(not task.opts.async_): only a task lifted `async` resolves itself.
    auto* const task = host.currentTask();
    auto const* const function = task != nullptr ? task->function() : nullptr;
    if (function == nullptr || function->options.abi == canonical::AsyncOption::Sync)
        return std::unexpected { CallError { trapOf(TrapCode::TaskSynchronous, "task.cancel") } };
    return task->cancel();
}

std::expected<uint32_t, CallError> subtaskCancel(ComponentStore& store,
                                                 uint32_t instance,
                                                 canonical::AsyncOption async,
                                                 uint32_t index)
{
    auto& resources = store.resources();
    if (auto left = checkMayLeave(store, instance); !left)
        return std::unexpected { CallError { std::move(left.error()) } };
    auto found = waitableAt(resources.instances(), instance, index, WaitableKind::Subtask);
    if (!found)
        return std::unexpected { CallError { std::move(found.error()) } };
    auto& subtask = static_cast<Subtask&>(**found);
    if (subtask.resolveDelivered())
        return std::unexpected { CallError { trapOf(TrapCode::SubtaskDelivered) } };
    if (subtask.cancellationRequested())
        return std::unexpected { CallError { trapOf(TrapCode::CancelRequested) } };
    if (subtask.waitableSet() != nullptr)
        return std::unexpected { CallError { trapOf(TrapCode::WaitableSyncAndAsync) } };
    if (!subtask.resolved())
    {
        subtask.markCancellationRequested();
        // Not in a set (checked above), so the synchronous wait begins.
        auto waiting = subtask.beginSyncWait();
        Require(waiting.has_value());
        // An unresolved subtask's callee is a lifted function's task, or an asynchronous host call.
        auto const handle = subtask.onCancel();
        Require(handle.has_value());
        if (auto requested = requestCancellation(store, *handle); !requested)
            return std::unexpected { std::move(requested.error()) };
        if (async == canonical::AsyncOption::Sync && !subtask.resolved())
            if (auto waited = currentThreadOf(store).waitUntil(SubtaskResolved { .subtask = &subtask },
                                                               Cancellable::No);
                !waited)
                return std::unexpected { CallError { std::move(waited.error()) } };
        if (!subtask.resolved())
            return SubtaskBlocked;
    }
    // Its resolution's event, taken now, delivers it: (SUBTASK, index, state).
    Require(subtask.hasPendingEvent());
    auto const event = subtask.takePendingEvent();
    Require(event.code == EventCode::Subtask && event.p1 == index && subtask.resolveDelivered());
    return event.p2;
}

std::expected<void, Trap> subtaskDrop(ComponentStore& store, uint32_t instance, uint32_t index)
{
    auto& resources = store.resources();
    if (auto left = checkMayLeave(store, instance); !left)
        return left;
    auto found = waitableAt(resources.instances(), instance, index, WaitableKind::Subtask);
    if (!found)
        return std::unexpected { std::move(found.error()) };
    auto& subtask = static_cast<Subtask&>(**found);
    if (!subtask.resolveDelivered())
        return std::unexpected { trapOf(TrapCode::DropUnresolvedSubtask) };
    if (auto removed = resources.instances()[instance].handles.remove(index); !removed)
        return std::unexpected { std::move(removed.error()) }; // uncovered(defence)
    // The callee's task, if its threads run on, reports to it no more.
    if (auto const handle = subtask.onCancel())
        detachCaller(store, *handle);
    subtask.drop();
    store.waitables().destroy(subtask);
    return {};
}

std::expected<uint32_t, Trap> waitableSetNew(ComponentStore& store, uint32_t instance)
{
    if (auto left = checkMayLeave(store, instance); !left)
        return std::unexpected { std::move(left.error()) };
    auto made = store.waitables().createSet();
    if (!made)
        return std::unexpected { std::move(made.error()) };
    auto added = store.instanceState(instance).handles.add(WaitableSetEntry { .set = &made->get() });
    if (!added)
        store.waitables().destroy(made->get());
    return added;
}

std::expected<uint32_t, Trap> waitableSetWait(ComponentStore& store,
                                              BuiltinBinding const& binding,
                                              uint32_t set,
                                              uint64_t pointer)
{
    if (auto left = checkMayLeave(store, binding.instance); !left)
        return std::unexpected { std::move(left.error()) };
    auto found = waitableSetAt(store.resources().instances(), binding.instance, set);
    if (!found)
        return std::unexpected { std::move(found.error()) };
    // A set with a waiter is never dropped (DropSetWithWaiters), so it outlives the wait.
    return (*found)->wait(currentThreadOf(store)).and_then([&](Event const& event) {
        return unpackEvent(store, binding, pointer, event);
    });
}

std::expected<uint32_t, Trap> waitableSetPoll(ComponentStore& store,
                                              BuiltinBinding const& binding,
                                              uint32_t set,
                                              uint64_t pointer)
{
    if (auto left = checkMayLeave(store, binding.instance); !left)
        return std::unexpected { std::move(left.error()) };
    auto found = waitableSetAt(store.resources().instances(), binding.instance, set);
    if (!found)
        return std::unexpected { std::move(found.error()) };
    return unpackEvent(store, binding, pointer, (*found)->poll());
}

std::expected<void, Trap> waitableSetDrop(ComponentStore& store, uint32_t instance, uint32_t set)
{
    if (auto left = checkMayLeave(store, instance); !left)
        return left;
    auto found = waitableSetAt(store.resources().instances(), instance, set);
    if (!found)
        return std::unexpected { std::move(found.error()) };
    // Every check before the handle goes: a refused drop keeps it.
    if (auto dropped = (*found)->drop(); !dropped)
        return dropped;
    if (auto removed = store.instanceState(instance).handles.remove(set); !removed)
        return std::unexpected { std::move(removed.error()) }; // uncovered(defence)
    store.waitables().destroy(**found);
    return {};
}

std::expected<void, Trap> waitableJoin(IBuiltinHost& host, uint32_t instance, uint32_t waitable, uint32_t set)
{
    auto& instances = host.resources().instances();
    if (auto left = checkMayLeave(host, instance); !left)
        return left;
    auto entry = instances[instance].handles.get(waitable);
    if (!entry)
        return std::unexpected { std::move(entry.error()) };
    auto const* const found = std::get_if<WaitableEntry>(&entry->get());
    if (found == nullptr)
        return std::unexpected { wrongHandleKind(
            waitable, handleKindWords(HandleEntry { WaitableEntry {} }), entry->get()) };
    auto& member = *found->waitable;
    // definitions.py's trap_if(w.has_sync_waiter), in Wasmtime 51's words, which the suite asserts
    // (reentrance.wast:864).
    if (member.syncWaiter() == SyncWaiter::Waiting)
        return std::unexpected { trapOf(TrapCode::WaitableSyncAndAsync) };
    if (set == 0)
    {
        member.join(nullptr);
        return {};
    }
    auto target = waitableSetAt(instances, instance, set);
    if (!target)
        return std::unexpected { std::move(target.error()) };
    member.join(*target);
    return {};
}

std::expected<uint32_t, Trap> threadIndex(IBuiltinHost& host, uint32_t instance)
{
    if (auto left = checkMayLeave(host, instance); !left)
        return std::unexpected { std::move(left.error()) };
    // A thread that runs guest code entered its instance, which registered it.
    auto const index = currentThreadOf(host).index();
    Require(index.has_value());
    return *index;
}

std::expected<uint32_t, Trap> threadNewIndirect(ComponentStore& store,
                                                BuiltinBinding const& binding,
                                                uint64_t element,
                                                uint64_t closure)
{
    // definitions.py's canon_thread_new_indirect checks may_leave first.
    if (auto left = checkMayLeave(store, binding.instance); !left)
        return std::unexpected { std::move(left.error()) };
    Require(binding.table.has_value() && binding.startType.has_value());
    // definitions.py's current_task(): the thread belongs to it, whether it runs on threads of its own
    // (liftCall()) or on its caller's stack (a guest destructor's or a start function's, whose task then ends
    // with the thread, TaskTable::endWhenThreadless()). There is one, as there is a current thread
    // (currentThreadOf()).
    auto* const task = store.currentTask();
    Require(task != nullptr);
    // definitions.py's ftbl.get(fi) and trap_if(f.t != ft): the core traps of call_indirect.
    auto& core = store.coreStore();
    auto const reference = core.tableGet(*binding.table, element);
    if (!reference)
        return std::unexpected { canonical::fromCore(
            isoline::api::Trap { isoline::api::TrapCode::UndefinedElement, static_cast<int64_t>(element) }) };
    auto function = core.function(*reference);
    if (!function)
    {
        if (function.error() == isoline::api::FunctionRefError::Null)
            return std::unexpected { canonical::fromCore(isoline::api::Trap {
                isoline::api::TrapCode::UninitializedElement, static_cast<int64_t>(element) }) };
        // uncovered-begin(defence)
        return std::unexpected { canonical::fromCore(
            isoline::api::Trap { isoline::api::TrapCode::IndirectCallTypeMismatch }) };
        // uncovered-end(defence)
    }
    if (function->type() != *binding.startType)
        return std::unexpected { canonical::fromCore(
            isoline::api::Trap { isoline::api::TrapCode::IndirectCallTypeMismatch }) };
    auto& instance = store.instanceState(binding.instance);
    // The instance's table holds seatless threads too, which the scheduler's cap does not count: its room
    // first, so that registering the new thread cannot fail.
    if (auto reserved = instance.threads.reserveOne(); !reserved)
        return std::unexpected { std::move(reserved.error()) };
    auto const registration = std::make_shared<ThreadRegistration>(instance);
    auto const argument =
        function->type().params.front().kind == isoline::api::ValueKind::I64
            ? isoline::api::Value { isoline::api::I64 { .bits = closure } }
            : isoline::api::Value { isoline::api::I32 { .bits = static_cast<uint32_t>(closure) } };
    auto made = store.scheduler().createThread(
        *task,
        [&store, start = *function, argument, registration](Thread& self) -> std::expected<void, CallError> {
            auto const args = std::array { argument };
            if (auto called = store.coreStore().call(start, args, {}); !called)
                return std::unexpected { fromCallError(called.error(), store.pendingTrap()) };
            if (auto checked = recheckStore(store); !checked)
                return checked;
            // definitions.py's unregister_thread: it leaves the table, and a task's last thread may not leave
            // it unresolved.
            registration->leave();
            if (self.task().threadCount() == 1 && self.task().state() != Task::State::Resolved)
                return std::unexpected { CallError { trapOf(TrapCode::TaskUnresolved) } };
            return {};
        });
    if (!made)
        return std::unexpected { std::move(made.error()) };
    // reserveOne() made room, and nothing ran since.
    auto index = registration->enter(made->get());
    Require(index.has_value());
    return index;
}

std::expected<void, Trap> threadResumeLater(IBuiltinHost& host, uint32_t instance, uint32_t thread)
{
    auto& state = host.resources().instances()[instance];
    if (auto left = checkMayLeave(host, instance); !left)
        return left;
    auto* const other = state.threads.at(thread);
    if (other == nullptr)
        return std::unexpected { trapOf(TrapCode::UnknownThread, thread) };
    if (other->state() != ThreadState::Suspended)
        return std::unexpected { trapOf(TrapCode::ResumeNotSuspended) };
    other->resumeLater();
    return {};
}

// A switch site (scripts/check-thread-local.py): the current thread blocks.
ISOLINE_FIBER_SWITCH_SITE std::expected<uint32_t, Trap> threadSwitch(IBuiltinHost& host,
                                                                     uint32_t instance,
                                                                     Switch kind,
                                                                     std::optional<uint32_t> other)
{
    Require(other.has_value() == (kind != Switch::Suspend && kind != Switch::Yield));
    if (auto left = checkMayLeave(host, instance); !left)
        return std::unexpected { std::move(left.error()) };
    auto& thread = currentThreadOf(host);
    auto target = [&]() -> std::expected<Thread*, Trap> {
        if (!other)
            return nullptr;
        // definitions.py's trap_if(i == thread.index) of a promotion; a resume of itself finds it running.
        if ((kind == Switch::SuspendThenPromote || kind == Switch::YieldThenPromote)
            && thread.index() == *other)
            return std::unexpected { trapOf(TrapCode::ResumeNotSuspended) };
        auto* const found = host.resources().instances()[instance].threads.at(*other);
        if (found == nullptr)
            return std::unexpected { trapOf(TrapCode::UnknownThread, *other) };
        if ((kind == Switch::SuspendThenResume || kind == Switch::YieldThenResume)
            && found->state() != ThreadState::Suspended)
            return std::unexpected { trapOf(TrapCode::ResumeNotSuspended) };
        return found;
    }();
    if (!target)
        return std::unexpected { std::move(target.error()) };
    auto switched = [&]() -> std::expected<WaitOutcome, Trap> {
        switch (kind)
        {
            case Switch::Suspend: return thread.suspend(Cancellable::No);
            case Switch::Yield: return thread.yield(Cancellable::No);
            case Switch::SuspendThenResume: return thread.suspendThenResume(**target, Cancellable::No);
            case Switch::YieldThenResume: return thread.yieldThenResume(**target, Cancellable::No);
            case Switch::SuspendThenPromote: return thread.suspendThenPromote(**target, Cancellable::No);
            case Switch::YieldThenPromote: return thread.yieldThenPromote(**target, Cancellable::No);
        }
        // uncovered-begin(exhaustive-switch)
        std::unreachable();
    }();
    // uncovered-end(exhaustive-switch)
    // A built-in's wait is never cancellable, so it only ever resumes.
    return switched.transform([](WaitOutcome) { return uint32_t { 0 }; });
}

namespace
{

    /// The core type of a `context.get` or `context.set`: its first immediate, i32 or i64 (validated).
    [[nodiscard]] isoline::api::ValueType contextTypeOf(BuiltinBinding const& binding) noexcept
    {
        ISOLINE_PRECONDITION(binding.immediates.size() == 2);
        return static_cast<binary::CoreValueKind>(binding.immediates[0]) == binary::CoreValueKind::I64
                   ? isoline::api::ValueType { .kind = isoline::api::ValueKind::I64 }
                   : CoreI32;
    }

    /// The core function of a `context.get` or `context.set`, @p direction: its type @p type, and its slot,
    /// its second immediate, 0 or 1 (validated). It reaches the current thread's slots through the core
    /// store, where the scheduler publishes them (IStackSwitcher::publishContextSlots()), and takes no host
    /// call.
    [[nodiscard]] BuiltinFunction makeContextAccess(BuiltinBinding const& binding,
                                                    isoline::runtime::ContextSlotDirection direction,
                                                    isoline::api::FuncType type)
    {
        auto const isWide = contextTypeOf(binding).kind == isoline::api::ValueKind::I64;
        return BuiltinFunction {
            .type = std::move(type),
            .function = isoline::runtime::makeContextSlotFunction(isoline::runtime::ContextSlotAccess {
                .direction = direction,
                .width = isWide ? isoline::runtime::ContextSlotWidth::Bits64
                                : isoline::runtime::ContextSlotWidth::Bits32,
                .slot = static_cast<uint8_t>(binding.immediates[1]) }),
        };
    }

    /// Whether a `subtask.cancel` takes `async`: its one immediate.
    [[nodiscard]] canonical::AsyncOption asyncImmediateOf(BuiltinBinding const& binding) noexcept
    {
        ISOLINE_PRECONDITION(binding.immediates.size() == 1);
        return binding.immediates[0] != 0 ? canonical::AsyncOption::Async : canonical::AsyncOption::Sync;
    }

    /// A thread switch's core function: () -> (i32), or (i32 index) -> (i32) for one naming the other thread.
    [[nodiscard]] BuiltinFunction makeSwitch(BuiltinBinding const& binding, Switch kind)
    {
        auto const named = kind != Switch::Suspend && kind != Switch::Yield;
        return asyncBuiltin(binding,
                            i32Type(named ? 1 : 0, 1),
                            [&host = binding.host, instance = binding.instance, kind, named](
                                std::span<isoline::api::Value const> args) {
                                auto const other = named ? std::optional<uint32_t> { indexArgument(args[0]) }
                                                         : std::optional<uint32_t> {};
                                return oneResult(threadSwitch(host, instance, kind, other));
                            });
    }

} // namespace

BuiltinFunction makeBackpressureInc(BuiltinBinding const& binding)
{
    return asyncBuiltin(binding, i32Type(0, 0), [&host = binding.host, instance = binding.instance](auto) {
        return noResult(backpressureInc(host, instance));
    });
}

BuiltinFunction makeBackpressureDec(BuiltinBinding const& binding)
{
    return asyncBuiltin(binding, i32Type(0, 0), [&host = binding.host, instance = binding.instance](auto) {
        return noResult(backpressureDec(host, instance));
    });
}

BuiltinFunction makeTaskCancel(BuiltinBinding const& binding)
{
    return asyncBuiltin(binding,
                        i32Type(0, 0),
                        [&host = binding.host, instance = binding.instance](
                            auto) -> std::expected<std::optional<uint64_t>, CallError> {
                            if (auto cancelled = taskCancel(host, instance); !cancelled)
                                return std::unexpected { std::move(cancelled.error()) };
                            return std::optional<uint64_t> {};
                        });
}

BuiltinFunction makeContextGet(BuiltinBinding const& binding)
{
    return makeContextAccess(binding,
                             isoline::runtime::ContextSlotDirection::Get,
                             isoline::api::FuncType { .params = {}, .results = { contextTypeOf(binding) } });
}

BuiltinFunction makeContextSet(BuiltinBinding const& binding)
{
    return makeContextAccess(binding,
                             isoline::runtime::ContextSlotDirection::Set,
                             isoline::api::FuncType { .params = { contextTypeOf(binding) }, .results = {} });
}

BuiltinFunction makeSubtaskCancel(BuiltinBinding const& binding)
{
    return asyncBuiltin(binding,
                        i32Type(1, 1),
                        [&store = storeOf(binding),
                         instance = binding.instance,
                         async = asyncImmediateOf(binding)](std::span<isoline::api::Value const> args) {
                            return oneResult(subtaskCancel(store, instance, async, indexArgument(args[0])));
                        });
}

BuiltinFunction makeSubtaskDrop(BuiltinBinding const& binding)
{
    return asyncBuiltin(
        binding,
        i32Type(1, 0),
        [&store = storeOf(binding), instance = binding.instance](std::span<isoline::api::Value const> args) {
            return noResult(subtaskDrop(store, instance, indexArgument(args[0])));
        });
}

BuiltinFunction makeWaitableSetNew(BuiltinBinding const& binding)
{
    return asyncBuiltin(
        binding, i32Type(0, 1), [&store = storeOf(binding), instance = binding.instance](auto) {
            return oneResult(waitableSetNew(store, instance));
        });
}

BuiltinFunction makeWaitableSetWait(BuiltinBinding const& binding)
{
    return asyncBuiltin(
        binding,
        isoline::api::FuncType { .params = { CoreI32, pointerValueType(binding.options.pointer) },
                                 .results = { CoreI32 } },
        [&store = storeOf(binding), binding](std::span<isoline::api::Value const> args) {
            return oneResult(waitableSetWait(store, binding, indexArgument(args[0]), bitsOf(args[1])));
        });
}

BuiltinFunction makeWaitableSetPoll(BuiltinBinding const& binding)
{
    return asyncBuiltin(
        binding,
        isoline::api::FuncType { .params = { CoreI32, pointerValueType(binding.options.pointer) },
                                 .results = { CoreI32 } },
        [&store = storeOf(binding), binding](std::span<isoline::api::Value const> args) {
            return oneResult(waitableSetPoll(store, binding, indexArgument(args[0]), bitsOf(args[1])));
        });
}

BuiltinFunction makeWaitableSetDrop(BuiltinBinding const& binding)
{
    return asyncBuiltin(
        binding,
        i32Type(1, 0),
        [&store = storeOf(binding), instance = binding.instance](std::span<isoline::api::Value const> args) {
            return noResult(waitableSetDrop(store, instance, indexArgument(args[0])));
        });
}

BuiltinFunction makeWaitableJoin(BuiltinBinding const& binding)
{
    return asyncBuiltin(
        binding,
        i32Type(2, 0),
        [&host = binding.host, instance = binding.instance](std::span<isoline::api::Value const> args) {
            return noResult(waitableJoin(host, instance, indexArgument(args[0]), indexArgument(args[1])));
        });
}

BuiltinFunction makeThreadIndex(BuiltinBinding const& binding)
{
    return asyncBuiltin(binding, i32Type(0, 1), [&host = binding.host, instance = binding.instance](auto) {
        return oneResult(threadIndex(host, instance));
    });
}

BuiltinFunction makeThreadNewIndirect(BuiltinBinding const& binding)
{
    Require(binding.table.has_value() && binding.startType.has_value());
    auto& store = storeOf(binding);
    auto const index = store.coreStore().tableType(*binding.table);
    Require(index.has_value());
    auto const indexType = index->limits.addressType == isoline::binary::AddressType::I64
                               ? isoline::api::ValueType { .kind = isoline::api::ValueKind::I64 }
                               : CoreI32;
    return asyncBuiltin(binding,
                        isoline::api::FuncType { .params = { indexType, binding.startType->params.front() },
                                                 .results = { CoreI32 } },
                        [&store, binding](std::span<isoline::api::Value const> args) {
                            return oneResult(
                                threadNewIndirect(store, binding, bitsOf(args[0]), bitsOf(args[1])));
                        });
}

BuiltinFunction makeThreadResumeLater(BuiltinBinding const& binding)
{
    return asyncBuiltin(
        binding,
        i32Type(1, 0),
        [&host = binding.host, instance = binding.instance](std::span<isoline::api::Value const> args) {
            return noResult(threadResumeLater(host, instance, indexArgument(args[0])));
        });
}

BuiltinFunction makeThreadSuspend(BuiltinBinding const& binding)
{
    return makeSwitch(binding, Switch::Suspend);
}

BuiltinFunction makeThreadYield(BuiltinBinding const& binding)
{
    return makeSwitch(binding, Switch::Yield);
}

BuiltinFunction makeThreadSuspendThenResume(BuiltinBinding const& binding)
{
    return makeSwitch(binding, Switch::SuspendThenResume);
}

BuiltinFunction makeThreadYieldThenResume(BuiltinBinding const& binding)
{
    return makeSwitch(binding, Switch::YieldThenResume);
}

BuiltinFunction makeThreadSuspendThenPromote(BuiltinBinding const& binding)
{
    return makeSwitch(binding, Switch::SuspendThenPromote);
}

BuiltinFunction makeThreadYieldThenPromote(BuiltinBinding const& binding)
{
    return makeSwitch(binding, Switch::YieldThenPromote);
}

} // namespace isoline::component::runtime
