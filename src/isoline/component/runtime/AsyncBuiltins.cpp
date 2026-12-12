// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/AsyncBuiltins.hpp>

#include <core/Assert.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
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
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/component/validate/Subtyping.hpp>
#include <isoline/meta/Check.hpp>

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

    /// The abrupt end of a built-in's core call that failed with @p error: a trap crosses the core frames as
    /// the carrier, which the call that sees it fail takes back (A4); a host failure stays one.
    [[nodiscard]] isoline::api::Abrupt abruptOf(IBuiltinHost& host, CallError error)
    {
        if (auto* trap = std::get_if<Trap>(&error))
        {
            host.pendingTrap().raise(std::move(*trap));
            return isoline::api::Abrupt { canonical::carrierTrap() };
        }
        return isoline::api::Abrupt { std::get<isoline::api::HostFailure>(std::move(error)) };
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

    /// What an async built-in's core function runs: its core arguments in, its one result (an i32's or an
    /// i64's bits) out if it has one.
    using AsyncOperation = std::function<std::expected<std::optional<uint64_t>, CallError>(
        std::span<isoline::api::Value const>)>;

    /// The core function of a task, subtask, waitable, context or thread built-in: runs its operation and
    /// writes its result as its core type says.
    class AsyncBuiltin final: public isoline::api::IHostFunction
    {
      public:
        AsyncBuiltin(IBuiltinHost& host, isoline::api::ValueKind result, AsyncOperation operation) noexcept:
            _host { &host }, _result { result }, _operation { std::move(operation) }
        {
        }

        [[nodiscard]] std::expected<void, isoline::api::Abrupt> call(
            isoline::api::HostContext& /*context*/,
            std::span<isoline::api::Value const> args,
            std::span<isoline::api::Value> results) noexcept override
        {
            auto outcome = _operation(args);
            if (!outcome)
                return std::unexpected { abruptOf(*_host, std::move(outcome.error())) };
            // The store checked the results' count against the function's type.
            auto const produced = outcome->has_value();
            ISOLINE_PRECONDITION(results.size() == (produced ? 1U : 0U));
            if (!*outcome)
                return {};
            if (_result == isoline::api::ValueKind::I64)
                results[0] = isoline::api::I64 { .bits = **outcome };
            else
                results[0] = isoline::api::I32 { .bits = static_cast<uint32_t>(**outcome) };
            return {};
        }

      private:
        IBuiltinHost* _host;
        isoline::api::ValueKind _result; ///< The core type of its result, if it has one.
        AsyncOperation _operation;
    };

    /// The bits of an i32 or an i64 core argument.
    [[nodiscard]] uint64_t bitsOf(isoline::api::Value const& value) noexcept
    {
        if (auto const* const wide = std::get_if<isoline::api::I64>(&value))
            return wide->bits;
        ISOLINE_PRECONDITION(std::holds_alternative<isoline::api::I32>(value));
        if (auto const* const narrow = std::get_if<isoline::api::I32>(&value))
            return narrow->bits;
        return 0; // uncovered(defence)
    }

    /// A handle or thread index a built-in took as its i32 argument.
    [[nodiscard]] uint32_t indexArgument(isoline::api::Value const& value) noexcept
    {
        auto const bits = bitsOf(value);
        ISOLINE_PRECONDITION(bits <= std::numeric_limits<uint32_t>::max());
        return static_cast<uint32_t>(bits);
    }

    /// The core i32 type.
    constexpr auto CoreI32 = isoline::api::ValueType { .kind = isoline::api::ValueKind::I32 };

    /// The core type of a pointer of @p pointer.
    [[nodiscard]] isoline::api::ValueType pointerValueType(canonical::PointerType pointer) noexcept
    {
        return pointer == canonical::PointerType::I64
                   ? isoline::api::ValueType { .kind = isoline::api::ValueKind::I64 }
                   : CoreI32;
    }

    /// A built-in's core function of type @p type running @p operation.
    [[nodiscard]] BuiltinFunction asyncBuiltin(BuiltinBinding const& binding,
                                               isoline::api::FuncType type,
                                               AsyncOperation operation)
    {
        auto const result = type.results.empty() ? isoline::api::ValueKind::I32 : type.results.front().kind;
        return BuiltinFunction { .type = std::move(type),
                                 .function = std::make_shared<AsyncBuiltin>(
                                     binding.host, result, std::move(operation)) };
    }

    /// The store a built-in reaching past IBuiltinHost is bound to (checked: the binding has one).
    [[nodiscard]] ComponentStore& storeOf(BuiltinBinding const& binding) noexcept
    {
        ISOLINE_PRECONDITION(binding.store != nullptr);
        return *binding.store;
    }

    /// Nothing, as an operation without a result returns it.
    [[nodiscard]] std::expected<std::optional<uint64_t>, CallError> noResult(
        std::expected<void, Trap> outcome)
    {
        if (!outcome)
            return std::unexpected { CallError { std::move(outcome.error()) } };
        return std::optional<uint64_t> {};
    }

    /// An operation's one result, or its error.
    template <typename T, typename E>
    [[nodiscard]] std::expected<std::optional<uint64_t>, CallError> oneResult(std::expected<T, E> outcome)
    {
        if (!outcome)
            return std::unexpected { CallError { std::move(outcome.error()) } };
        return std::optional<uint64_t> { static_cast<uint64_t>(*outcome) };
    }

    /// The trap of an instance that may not leave now.
    [[nodiscard]] std::expected<void, Trap> checkMayLeave(IBuiltinHost& host, uint32_t instance)
    {
        if (host.resources().instances()[instance].mayLeave == MayLeave::No)
            return std::unexpected { trapOf(TrapCode::CannotLeave) };
        return {};
    }

    /// The current thread: what a built-in reading or blocking its thread needs.
    /// @return It; or BlockSync off one (a start function), where nothing runs on a thread.
    [[nodiscard]] std::expected<std::reference_wrapper<Thread>, Trap> currentThreadOf(IBuiltinHost& host)
    {
        auto* const thread = host.currentThread();
        if (thread == nullptr)
            return std::unexpected { trapOf(TrapCode::BlockSync) };
        return std::ref(*thread);
    }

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
    auto handles = ResourceOperations { resources, binding.instance, *binding.side.bindings, task.id() };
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
    auto lifted = canonical::liftFlat(context, results, flatArgs, canonical::MaxFlatParams);
    if (!lifted)
    {
        // The owns lifted before the failure left the callee's table: they go back, as liftedCall()'s do.
        store.undeliver(handles.takeLiftedOwns(), OwnHolder::Guest);
        return std::unexpected { CallError { std::move(lifted.error()) } };
    }
    return returnToCaller(store, task, std::move(*lifted), type.handles);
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

std::expected<uint64_t, Trap> contextGet(IBuiltinHost& host, uint32_t slot)
{
    return currentThreadOf(host).transform([slot](Thread& thread) noexcept {
        auto const& storage = thread.storage();
        ISOLINE_PRECONDITION(slot < storage.size());
        return storage[slot];
    });
}

std::expected<void, Trap> contextSet(IBuiltinHost& host, uint32_t slot, uint64_t value)
{
    return currentThreadOf(host).transform([slot, value](Thread& thread) noexcept {
        auto& storage = thread.storage();
        ISOLINE_PRECONDITION(slot < storage.size());
        storage[slot] = value;
    });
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
        // An unresolved subtask's callee is a lifted function's task: a host callee resolves at once.
        auto const handle = subtask.onCancel();
        Require(handle.has_value());
        if (auto requested = requestCancellation(store, *handle); !requested)
            return std::unexpected { std::move(requested.error()) };
        if (async == canonical::AsyncOption::Sync && !subtask.resolved())
        {
            auto thread = currentThreadOf(store);
            if (!thread)
                return std::unexpected { CallError { std::move(thread.error()) } };
            if (auto waited =
                    thread->get().waitUntil(SubtaskResolved { .subtask = &subtask }, Cancellable::No);
                !waited)
                return std::unexpected { CallError { std::move(waited.error()) } };
        }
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
        if (auto* task = resources.tasks().find(handle->task))
            task->detachCaller();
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
    auto thread = currentThreadOf(store);
    if (!thread)
        return std::unexpected { std::move(thread.error()) };
    // A set with a waiter is never dropped (DropSetWithWaiters), so it outlives the wait.
    return (*found)->wait(thread->get()).and_then([&](Event const& event) {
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
    return currentThreadOf(host).transform([](Thread const& thread) noexcept {
        // A thread that runs guest code entered its instance, which registered it.
        ISOLINE_INVARIANT(thread.index().has_value());
        return thread.index().value_or(0);
    });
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
    // (liftCall()) or on its caller's stack (a guest destructor's, whose task then ends with the thread,
    // TaskTable::endWhenThreadless()). Off any (a start function), there is no task to add it to.
    auto* const task = store.currentTask();
    if (task == nullptr)
        return std::unexpected { trapOf(TrapCode::BlockSync) };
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
        return std::unexpected { canonical::fromCore(
            isoline::api::Trap { isoline::api::TrapCode::IndirectCallTypeMismatch }) }; // uncovered(defence)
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
    auto current = currentThreadOf(host);
    if (!current)
        return std::unexpected { std::move(current.error()) };
    auto& thread = current->get();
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
        std::unreachable();
    }();
    // A built-in's wait is never cancellable, so it only ever resumes.
    return switched.transform([](WaitOutcome) { return uint32_t { 0 }; });
}

namespace
{

    /// The core type of a built-in taking @p params i32s and returning @p results.
    [[nodiscard]] isoline::api::FuncType i32Type(std::size_t params, std::size_t results)
    {
        return isoline::api::FuncType { .params = std::vector(params, CoreI32),
                                        .results = std::vector(results, CoreI32) };
    }

    /// The core type of a `context.get` or `context.set`: its first immediate, i32 or i64 (validated).
    [[nodiscard]] isoline::api::ValueType contextTypeOf(BuiltinBinding const& binding) noexcept
    {
        ISOLINE_PRECONDITION(binding.immediates.size() == 2);
        return static_cast<binary::CoreValueKind>(binding.immediates[0]) == binary::CoreValueKind::I64
                   ? isoline::api::ValueType { .kind = isoline::api::ValueKind::I64 }
                   : CoreI32;
    }

    /// The slot of a `context.get` or `context.set`: its second immediate, 0 or 1 (validated).
    [[nodiscard]] uint32_t contextSlotOf(BuiltinBinding const& binding) noexcept
    {
        ISOLINE_PRECONDITION(binding.immediates.size() == 2);
        return binding.immediates[1];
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
    return asyncBuiltin(binding,
                        isoline::api::FuncType { .params = {}, .results = { contextTypeOf(binding) } },
                        [&host = binding.host, slot = contextSlotOf(binding)](auto) {
                            return oneResult(contextGet(host, slot));
                        });
}

BuiltinFunction makeContextSet(BuiltinBinding const& binding)
{
    return asyncBuiltin(
        binding,
        isoline::api::FuncType { .params = { contextTypeOf(binding) }, .results = {} },
        [&host = binding.host, slot = contextSlotOf(binding)](std::span<isoline::api::Value const> args) {
            return noResult(contextSet(host, slot, bitsOf(args[0])));
        });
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
