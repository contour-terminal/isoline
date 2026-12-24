// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/Calls.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

using canonical::Trap;
using canonical::TrapCode;
using canonical::trapOf;

namespace
{
    /// The core value type of a flat core value kind, by CoreValueKind's order.
    constexpr auto CoreValueTypes = std::to_array<isoline::binary::ValueType>({
        isoline::binary::I32,
        isoline::binary::I64,
        isoline::binary::F32,
        isoline::binary::F64,
    });
    static_assert(CoreValueTypes.size() == static_cast<std::size_t>(binary::CoreValueKind::F64) + 1);

    /// Ends a Subtask's lends while it lives, however the call ends (definitions.py's deliver_resolve).
    class SubtaskInProgress
    {
      public:
        explicit SubtaskInProgress(InstanceTables& instances) noexcept: _instances { &instances } {}
        SubtaskInProgress(SubtaskInProgress const&) = delete;
        SubtaskInProgress& operator=(SubtaskInProgress const&) = delete;
        SubtaskInProgress(SubtaskInProgress&&) = delete;
        SubtaskInProgress& operator=(SubtaskInProgress&&) = delete;
        ~SubtaskInProgress() { subtask.deliverResolve(*_instances); }

        Subtask subtask {}; ///< The subtask.

      private:
        InstanceTables* _instances;
    };

    /// The parameter types of @p function.
    [[nodiscard]] std::vector<types::TypeId> parameterTypes(types::FunctionTypeInfo const& function)
    {
        auto result = std::vector<types::TypeId> {};
        result.reserve(function.params.size());
        for (auto const& param: function.params)
            result.push_back(param.second);
        return result;
    }

    /// The result types of @p function: none or one.
    [[nodiscard]] std::vector<types::TypeId> resultTypes(types::FunctionTypeInfo const& function)
    {
        if (function.result)
            return { *function.result };
        return {};
    }

    /// A view of each root of @p values.
    [[nodiscard]] std::vector<canonical::ValueView> rootsOf(canonical::Values const& values)
    {
        auto views = std::vector<canonical::ValueView> {};
        views.reserve(values.rootCount());
        for (auto const index: std::views::iota(std::size_t { 0 }, values.rootCount()))
            views.push_back(values.root(index));
        return views;
    }

    /// The guest memory of a canonical side, if its options give one.
    [[nodiscard]] std::optional<GuestMemory> memoryOf(ComponentStore& store,
                                                      ResolvedOptions const& options,
                                                      ComponentInstanceState& instance,
                                                      MemoryViewing viewing,
                                                      isoline::api::MemoryBytes const* bytes = nullptr)
    {
        if (!options.memory)
            return std::nullopt;
        return std::make_optional<GuestMemory>(
            store, *options.memory, options.realloc, options.pointer, instance, viewing, bytes);
    }

    /// lower_flat_values of a callee's @p arguments (MaxFlatParams), then the owned ones end. Each realloc
    /// re-checks the store itself (GuestMemory::reallocate()). A failed lowering passed no own: those it
    /// added leave the callee's table, and the arguments', never delivered, go back to their holder
    /// (PassedValues).
    [[nodiscard]] std::expected<std::vector<isoline::api::Value>, CallError> lowerArguments(
        canonical::LiftContext& context,
        ResourceOperations& handles,
        types::FunctionTypeInfo const& type,
        PassedValues arguments)
    {
        auto const params = parameterTypes(type);
        auto flatArgs = [&] {
            auto const views = rootsOf(arguments.values());
            Require(views.size() == params.size());
            return canonical::lowerFlat(context, params, views, canonical::MaxFlatParams, std::nullopt);
        }();
        if (!flatArgs)
        {
            handles.rollBackLoweredOwns();
            return std::unexpected { CallError { std::move(flatArgs.error()) } };
        }
        arguments.delivered();
        return std::move(*flatArgs);
    }

    /// canon_lift's body (canonLift() guards it).
    [[nodiscard]] std::expected<void, CallError> liftedCall(ComponentStore& store,
                                                            LiftedFunction const& function,
                                                            OnStart onStart,
                                                            OnResolve onResolve)
    {
        auto const& side = function.side;
        auto const& type = (*side.arena)[function.type];
        auto& resources = store.resources();
        auto const task =
            TaskInProgress::begin(resources.tasks(), store.scheduler(), store.instanceState(side.instance));
        if (!task)
            return std::unexpected { CallError { task.error() } };
        auto handles =
            ResourceOperations { resources, store.ends(), side.instance, *side.bindings, task->id() };
        auto memory =
            memoryOf(store, function.options, store.instanceState(side.instance), MemoryViewing::None);
        auto context = canonical::LiftContext { .arena = *side.arena,
                                                .layouts = side.layouts->all(),
                                                .memory = memory ? &*memory : nullptr,
                                                .encoding = function.options.encoding,
                                                .budget = store.liveBytes(),
                                                .handles = handles,
                                                .scratch = store.scratch(),
                                                .pointer = function.options.pointer };

        // task.start(), then lower_flat_values into the callee; owned arguments end once lowered.
        auto started = onStart();
        if (!started)
            return std::unexpected { std::move(started.error()) };
        // on_start is the caller's code: an embedder's may have called into the store and swallowed a trap.
        if (auto checked = recheckStore(store); !checked)
            return checked;
        auto flatArgs = lowerArguments(context, handles, type, std::move(*started));
        if (!flatArgs)
            return std::unexpected { std::move(flatArgs.error()) };

        auto const signature = canonical::flattenFunction(
            *side.layouts, type, function.options.abiOptions(), canonical::FlattenContext::Lift);
        auto flatResults = std::vector<isoline::api::Value>(signature.results.size());
        if (auto called = store.coreStore().call(function.core, *flatArgs, flatResults); !called)
            return std::unexpected { fromCallError(called.error(), store.pendingTrap()) };
        // Defence in depth: every host function of the store re-checks after its host returns, so a core
        // call that succeeded in a locked-down store is one P12's paths may add, not one this layer makes.
        if (auto checked = recheckStore(store); !checked)
            return checked; // uncovered(defence)

        // lift_flat_values, then task.return_: on_resolve sees the results before post-return runs.
        auto results = liftFromGuest(
            store, context, handles, resultTypes(type), flatResults, canonical::MaxFlatResults, type.handles);
        if (!results)
            return std::unexpected { std::move(results.error()) };
        if (auto resolved = resources.tasks().resolve(task->id()); !resolved)
            return std::unexpected { CallError { std::move(resolved.error()) } };
        if (auto delivered = onResolve(std::move(*results)); !delivered)
            return delivered;
        // on_resolve, like on_start, may have re-entered the store and swallowed a trap: no post-return then.
        if (auto checked = recheckStore(store); !checked)
            return checked;

        if (function.options.postReturn)
        {
            auto const cleared = MayLeaveCleared { store.instanceState(side.instance) };
            if (auto called = store.coreStore().call(*function.options.postReturn, flatResults, {}); !called)
                return std::unexpected { fromCallError(called.error(), store.pendingTrap()) };
        }
        return recheckStore(store);
    }

    /// A host callee's call (callComponentFunction() guards it).
    [[nodiscard]] std::expected<void, CallError> hostCall(ComponentStore& store,
                                                          IHostCallee& callee,
                                                          InstanceSide const& resultSide,
                                                          types::FunctionTypeId resultType,
                                                          OnStart onStart,
                                                          OnResolve onResolve)
    {
        auto started = onStart();
        if (!started)
            return std::unexpected { std::move(started.error()) };
        // The ends among the arguments are this call's to settle once it does, whatever calls it makes or
        // others make meanwhile; without room for their list, the owns go back undelivered.
        auto ends = endsOf(started->values());
        if (!ends)
            return std::unexpected { CallError { std::move(ends.error()) } }; // uncovered(host-memory)
        // The owns among the arguments are the callee's from here on, however its call ends.
        started->delivered();
        auto run = [&](canonical::ValueBuilder& builder) {
            return callee.call(store, started->values(), builder);
        };
        // A lowering of the results that fails gives their owns back to the host (PassedValues).
        auto results = hostResults(store, callee, resultSide, resultType, run);
        if (results)
            removeReturnedEnds(*ends, results->values());
        if (!ends->empty())
            callee.argumentEndsSettled(store, *ends);
        return std::move(results).and_then(onResolve);
    }

    /// The codes a callback-lifted core function and its callback return, in the low four bits
    /// (definitions.py's CallbackCode); the rest is a waitable set's handle index.
    enum class CallbackCode : uint8_t
    {
        Exit = 0,  ///< The task is done.
        Yield = 1, ///< Call the callback again once the instance's exclusive lock is free.
        Wait = 2,  ///< Call the callback with the next event of the waitable set named.
    };

    /// The greatest callback code the ABI defines.
    constexpr auto MaxCallbackCode = static_cast<uint32_t>(CallbackCode::Wait);

    /// The caller of a call whose frames hold it (definitions.py's on_start and on_resolve): a canon_lift's
    /// waiting caller, or a synchronous canon_lower, whose Subtask the two callables resolve. Going away, it
    /// detaches itself from the call (Review Focus B1): a caller whose frames unwind is never resolved after.
    class StackCaller final: public ITaskCaller
    {
      public:
        StackCaller(ComponentStore& store, OnStart onStart, OnResolve onResolve) noexcept:
            _store { &store }, _onStart { onStart }, _onResolve { onResolve }
        {
        }
        StackCaller(StackCaller const&) = delete;
        StackCaller& operator=(StackCaller const&) = delete;
        StackCaller(StackCaller&&) = delete;
        StackCaller& operator=(StackCaller&&) = delete;
        ~StackCaller() override
        {
            if (_callee)
                detachCaller(*_store, *_callee);
        }

        void callBegun(CancelHandle handle) noexcept override { _callee = handle; }

        [[nodiscard]] std::expected<PassedValues, CallError> start() override { return _onStart(); }

        [[nodiscard]] std::expected<void, CallError> resolve(std::optional<PassedValues> results) override
        {
            // Only `subtask.cancel` resolves a call without results, and a waited-for call has no subtask
            // handle to cancel it through.
            Require(results.has_value());
            return _onResolve(std::move(*results));
        }

      private:
        ComponentStore* _store;
        OnStart _onStart;
        OnResolve _onResolve;
        std::optional<CancelHandle> _callee {}; ///< The call, once it began: detached when this goes.
    };

    /// An implicit thread's place in its instance while it runs (definitions.py's enter_implicit_thread's
    /// effects, undone by exit_implicit_thread however the thread ends): the exclusive lock, if it holds it
    /// then, and its index in the instance's thread table.
    class ImplicitThreadScope
    {
      public:
        ImplicitThreadScope(ComponentInstanceState& instance, Thread& thread) noexcept:
            _instance { &instance }, _thread { &thread }
        {
        }
        ImplicitThreadScope(ImplicitThreadScope const&) = delete;
        ImplicitThreadScope& operator=(ImplicitThreadScope const&) = delete;
        ImplicitThreadScope(ImplicitThreadScope&&) = delete;
        ImplicitThreadScope& operator=(ImplicitThreadScope&&) = delete;
        ~ImplicitThreadScope()
        {
            if (_instance->exclusiveThread == _thread)
                _instance->exclusiveThread = nullptr;
            if (_thread->index())
                _instance->threads.remove(*_thread);
        }

      private:
        ComponentInstanceState* _instance;
        Thread* _thread;
    };

    /// Calls the core function @p function with @p args, for one i32 result: a callback-lifted core
    /// function's or its callback's packed code.
    [[nodiscard]] std::expected<uint32_t, CallError> callForCode(ComponentStore& store,
                                                                 isoline::api::Function const& function,
                                                                 std::span<isoline::api::Value const> args)
    {
        auto results = std::array<isoline::api::Value, 1> {};
        if (auto called = store.coreStore().call(function, args, results); !called)
            return std::unexpected { fromCallError(called.error(), store.pendingTrap()) };
        if (auto checked = recheckStore(store); !checked)
            return std::unexpected { std::move(checked.error()) };
        return std::get<isoline::api::I32>(results[0]).bits;
    }

    /// Counts a task waiting to enter its instance while it lives (definitions.py's num_waiting_to_enter).
    class WaitingToEnter
    {
      public:
        explicit WaitingToEnter(ComponentInstanceState& instance) noexcept: _instance { &instance }
        {
            ++_instance->waitingToEnter;
        }
        WaitingToEnter(WaitingToEnter const&) = delete;
        WaitingToEnter& operator=(WaitingToEnter const&) = delete;
        WaitingToEnter(WaitingToEnter&&) = delete;
        WaitingToEnter& operator=(WaitingToEnter&&) = delete;
        ~WaitingToEnter() { --_instance->waitingToEnter; }

      private:
        ComponentInstanceState* _instance;
    };

    /// The callee's side of an implicit thread's call: its task's handle operations, its memory, and the
    /// lift context over both, for its arguments and its results.
    class CalleeContext
    {
      public:
        CalleeContext(ComponentStore& store, LiftedFunction const& function, Task const& task):
            handles {
                store.resources(), store.ends(), function.side.instance, *function.side.bindings, task.id()
            },
            memory { memoryOf(
                store, function.options, store.instanceState(function.side.instance), MemoryViewing::None) },
            context { .arena = *function.side.arena,
                      .layouts = function.side.layouts->all(),
                      .memory = memory ? &*memory : nullptr,
                      .encoding = function.options.encoding,
                      .budget = store.liveBytes(),
                      .handles = handles,
                      .scratch = store.scratch(),
                      .pointer = function.options.pointer }
        {
        }
        CalleeContext(CalleeContext const&) = delete;
        CalleeContext& operator=(CalleeContext const&) = delete;
        CalleeContext(CalleeContext&&) = delete;
        CalleeContext& operator=(CalleeContext&&) = delete;
        ~CalleeContext() = default;

        ResourceOperations handles;        ///< The task's handle operations.
        std::optional<GuestMemory> memory; ///< The callee's memory, if its options give one.
        canonical::LiftContext context;    ///< The lift context over both.
    };

    /// enter_implicit_thread's effects once the thread enters (the exclusive lock, for an async-typed task
    /// that needs it, and its index in the thread table, both undone by an ImplicitThreadScope the caller
    /// holds), then task.start and lower_flat_values of the arguments into the callee (definitions.py's
    /// thread_func, 2057-2079).
    /// @param callee The callee's side, which the caller keeps for the results.
    /// @return The flat arguments; or the trap or failure of a step.
    [[nodiscard]] std::expected<std::vector<isoline::api::Value>, CallError> enterAndLower(
        ComponentStore& store, LiftedFunction const& function, Thread& thread, CalleeContext& callee)
    {
        auto& task = thread.task();
        auto const& type = (*function.side.arena)[function.type];
        auto& instance = store.instanceState(function.side.instance);
        if (type.asyncness == binary::Asyncness::Async && task.needsExclusive())
        {
            Require(instance.exclusiveThread == nullptr);
            instance.exclusiveThread = &thread;
        }
        if (auto registered = instance.threads.add(thread); !registered)
            return std::unexpected { CallError { std::move(registered.error()) } };
        auto started = task.start();
        if (!started)
            return std::unexpected { std::move(started.error()) };
        if (auto checked = recheckStore(store); !checked)
            return std::unexpected { std::move(checked.error()) };
        return lowerArguments(callee.context, callee.handles, type, std::move(*started));
    }

    /// definitions.py's exit_implicit_thread: its task's last thread may not leave it unresolved.
    [[nodiscard]] std::expected<void, CallError> exitImplicitThread(Task const& task)
    {
        if (task.threadCount() == 1 && task.state() != Task::State::Resolved)
            return std::unexpected { CallError { trapOf(TrapCode::TaskUnresolved) } };
        return {};
    }

    /// An implicit thread of a stackful or synchronous lift, on its own fiber: definitions.py's thread_func
    /// (2057-2117) without the callback loop. It enters at once: one that had to wait to enter was staged
    /// (runStagedThread()).
    [[nodiscard]] std::expected<void, CallError> runImplicitThread(ComponentStore& store,
                                                                   LiftedFunction const& function,
                                                                   Thread& thread)
    {
        auto& task = thread.task();
        auto const& side = function.side;
        auto const& type = (*side.arena)[function.type];
        auto& instance = store.instanceState(side.instance);
        auto const& options = function.options;

        auto const scope = ImplicitThreadScope { instance, thread };
        auto callee = CalleeContext { store, function, task };
        auto flatArgs = enterAndLower(store, function, thread, callee);
        if (!flatArgs)
            return std::unexpected { std::move(flatArgs.error()) };

        if (options.abi == canonical::AsyncOption::Sync)
        {
            auto const signature = canonical::flattenFunction(
                *side.layouts, type, options.abiOptions(), canonical::FlattenContext::Lift);
            auto flatResults = std::vector<isoline::api::Value>(signature.results.size());
            if (auto called = store.coreStore().call(function.core, *flatArgs, flatResults); !called)
                return std::unexpected { fromCallError(called.error(), store.pendingTrap()) };
            if (auto checked = recheckStore(store); !checked)
                return checked;
            auto results = liftFromGuest(store,
                                         callee.context,
                                         callee.handles,
                                         resultTypes(type),
                                         flatResults,
                                         canonical::MaxFlatResults,
                                         type.handles);
            if (!results)
                return std::unexpected { std::move(results.error()) };
            if (auto returned = task.returnResult(std::move(*results)); !returned)
                return returned;
            if (auto checked = recheckStore(store); !checked)
                return checked;
            if (options.postReturn)
            {
                auto const cleared = MayLeaveCleared { instance };
                if (auto called = store.coreStore().call(*options.postReturn, flatResults, {}); !called)
                    return std::unexpected { fromCallError(called.error(), store.pendingTrap()) };
            }
            if (auto checked = recheckStore(store); !checked)
                return checked; // uncovered(defence)
        }
        else
        {
            if (auto called = store.coreStore().call(function.core, *flatArgs, {}); !called)
                return std::unexpected { fromCallError(called.error(), store.pendingTrap()) };
            if (auto checked = recheckStore(store); !checked)
                return checked;
        }
        return exitImplicitThread(task);
    }

    /// Checks that a call starting to enter its instance, after it waited with no fiber (staged, or parked at
    /// CallbackLoop's Entering stop), has no cancellation pending. requestCancellation() resolves the
    /// cancellation of such a call at once, on its canceller's stack, and releases its thread (#246), and
    /// nothing else marks one pending: so it is cancelled before it would enter (definitions.py's
    /// enter_implicit_thread, 440-449) and never reaches its start with one.
    /// @param task Its task.
    void requireNoCancelPending(Task const& task) noexcept
    {
        ISOLINE_INVARIANT(!task.hasPendingCancel());
    }

    /// A staged implicit thread's start (#246): an async-typed stackful callee that could not enter its
    /// instance when called waited with no fiber (Scheduler::createStagedThread()), and a tick starts it once
    /// the instance lets it enter. A cancellation that came meanwhile resolved it already
    /// (requireNoCancelPending()).
    [[nodiscard]] std::expected<void, CallError> runStagedThread(ComponentStore& store,
                                                                 LiftedFunction const& function,
                                                                 Thread& thread)
    {
        requireNoCancelPending(thread.task());
        return runImplicitThread(store, function, thread);
    }

    /// Whether an async-typed call of @p function, with its task @p task, must wait to enter its instance
    /// (definitions.py's enter_implicit_thread, 425-439): the instance has backpressure, or its exclusive
    /// lock is held when the task needs it, or calls wait to enter already, which go first.
    [[nodiscard]] bool mustWaitToEnter(LiftedFunction const& function,
                                       Task const& task,
                                       ComponentInstanceState const& instance) noexcept
    {
        return (*function.side.arena)[function.type].asyncness == binary::Asyncness::Async
               && (!isReady(NoBackpressure { .task = &task, .instance = &instance })
                   || instance.waitingToEnter != 0);
    }

    /// A callback-lifted implicit thread (D1, reconciliation item 14): definitions.py's thread_func with its
    /// callback loop (2057-2117), one core call per step. Each step runs on a worker fiber of its own and
    /// ends where the loop would block (waiting to enter, YIELD, WAIT) or at EXIT; what the loop needs
    /// between steps (where it stopped, the thread's place in its instance, the set it waits on) is kept
    /// here, owned by the thread, never on a fiber. So a waiting callback task holds no stack.
    class CallbackLoop
    {
      public:
        CallbackLoop(ComponentStore& store, LiftedFunction const& function) noexcept:
            _store { &store }, _function { &function }
        {
        }
        CallbackLoop(CallbackLoop const&) = delete;
        CallbackLoop& operator=(CallbackLoop const&) = delete;
        CallbackLoop(CallbackLoop&&) = delete;
        CallbackLoop& operator=(CallbackLoop&&) = delete;
        ~CallbackLoop() = default;

        /// The loop's next core call, on @p thread's worker fiber.
        /// @param thread The task's implicit thread, which owns this.
        /// @return Where it parks; nullopt once it exited; or its trap or failure.
        [[nodiscard]] std::expected<std::optional<Park>, CallError> step(Thread& thread)
        {
            auto& task = thread.task();
            auto& instance = _store->instanceState(_function->side.instance);
            auto packed = std::expected<uint32_t, CallError> {};
            switch (_stop)
            {
                case Stop::Fresh: {
                    // enter_implicit_thread: an async-typed task waits for its instance's backpressure to
                    // clear, behind any task already waiting (mustWaitToEnter(), parked with no fiber).
                    if (mustWaitToEnter(*_function, task, instance))
                    {
                        _entering.emplace(instance);
                        _stop = Stop::Entering;
                        return Park { .ready = NoBackpressure { .task = &task, .instance = &instance },
                                      .cancellable = Cancellable::No };
                    }
                    packed = start(thread);
                    break;
                }
                case Stop::Entering: {
                    // A cancellation that came while it waited resolved it already
                    // (requireNoCancelPending()).
                    _entering.reset();
                    requireNoCancelPending(task);
                    packed = start(thread);
                    break;
                }
                case Stop::Yielded:
                case Stop::Waiting: packed = resumeAfterWait(thread, instance); break;
            }
            if (!packed)
                return std::unexpected { std::move(packed.error()) };
            return loop(thread, instance, *packed);
        }

      private:
        /// Where the loop stopped last.
        enum class Stop : uint8_t
        {
            Fresh,    ///< Nowhere: the thread never ran.
            Entering, ///< Waiting to enter its instance.
            Yielded,  ///< At YIELD: for its instance's exclusive lock to be free.
            Waiting,  ///< At WAIT: for an event of _set.
        };

        /// Enters the instance, starts the task, lowers its arguments and calls the core function.
        /// @return The packed code it returned.
        [[nodiscard]] std::expected<uint32_t, CallError> start(Thread& thread)
        {
            _scope.emplace(_store->instanceState(_function->side.instance), thread);
            auto callee = CalleeContext { *_store, *_function, thread.task() };
            auto flatArgs = enterAndLower(*_store, *_function, thread, callee);
            if (!flatArgs)
                return std::unexpected { std::move(flatArgs.error()) };
            return callForCode(*_store, _function->core, *flatArgs);
        }

        /// Takes the event its wait ended with (a delivered cancellation first), takes the exclusive lock
        /// again and calls the callback with the event.
        /// @return The packed code the callback returned.
        [[nodiscard]] std::expected<uint32_t, CallError> resumeAfterWait(Thread& thread,
                                                                         ComponentInstanceState& instance)
        {
            auto event = Event {};
            if (thread.task().deliverPendingCancel() == CancelDelivery::Delivered)
                event = Event { .code = EventCode::TaskCancelled, .p1 = 0, .p2 = 0 };
            else if (_stop == Stop::Waiting)
                event = _set->takePendingEvent();
            _waiting.reset();
            _set = nullptr;
            instance.exclusiveThread = &thread;
            return callback(event);
        }

        /// Calls the callback with @p event.
        /// @return The packed code it returned.
        [[nodiscard]] std::expected<uint32_t, CallError> callback(Event const& event)
        {
            auto const args = std::array<isoline::api::Value, 3> {
                isoline::api::I32 { static_cast<uint32_t>(event.code) },
                isoline::api::I32 { event.p1 },
                isoline::api::I32 { event.p2 },
            };
            return callForCode(*_store, *_function->options.callback, args);
        }

        /// The callback loop of definitions.py's thread_func (2087-2115) from the packed code @p packed:
        /// until it is EXIT, a pending cancellation is delivered to the callback at once; otherwise the
        /// thread gives up the exclusive lock and parks, cancellably (YIELD: until the lock is free; WAIT:
        /// until the waitable set at the code's index has an event).
        /// @return Where it parks; nullopt at EXIT; or its trap or failure.
        [[nodiscard]] std::expected<std::optional<Park>, CallError> loop(Thread& thread,
                                                                         ComponentInstanceState& instance,
                                                                         uint32_t packed)
        {
            auto& task = thread.task();
            while (true)
            {
                auto const code = packed & 0xFU;
                auto const index = packed >> 4U;
                if (code > MaxCallbackCode)
                    return std::unexpected { CallError { trapOf(TrapCode::CallbackCode) } };
                if (static_cast<CallbackCode>(code) == CallbackCode::Exit)
                    return exitImplicitThread(task).transform([] { return std::optional<Park> {}; });
                if (task.deliverPendingCancel() == CancelDelivery::Delivered)
                {
                    auto next = callback(Event { .code = EventCode::TaskCancelled, .p1 = 0, .p2 = 0 });
                    if (!next)
                        return std::unexpected { std::move(next.error()) };
                    packed = *next;
                    continue;
                }
                instance.exclusiveThread = nullptr;
                if (static_cast<CallbackCode>(code) == CallbackCode::Yield)
                {
                    _stop = Stop::Yielded;
                    return Park { .ready = ExclusiveFree { .instance = &instance },
                                  .cancellable = Cancellable::Yes };
                }
                auto entry = instance.handles.get(index);
                if (!entry)
                    return std::unexpected { CallError { std::move(entry.error()) } };
                auto const* set = std::get_if<WaitableSetEntry>(&entry->get());
                if (set == nullptr)
                    return std::unexpected { CallError {
                        wrongHandleKind(index, "waitable set", entry->get()) } };
                // The one cancellable wait on a set (with YIELD): a cancellation may wake it, and its resume
                // delivers a pending one before the members' events.
                _set = set->set;
                _waiting.emplace(_set->beginWaiting());
                _stop = Stop::Waiting;
                return Park { .ready = CallbackWait { .instance = &instance, .task = &task, .set = _set },
                              .cancellable = Cancellable::Yes };
            }
        }

        ComponentStore* _store;
        LiftedFunction const* _function;
        Stop _stop = Stop::Fresh;
        std::optional<WaitingToEnter> _entering {};   ///< Counted as waiting to enter, while it is.
        std::optional<ImplicitThreadScope> _scope {}; ///< Its place in its instance, once it entered.
        WaitableSet* _set = nullptr;                  ///< The set it waits on at WAIT.
        std::optional<SetWaitScope> _waiting {};      ///< Counted as _set's waiter, while it is.
    };
} // namespace

bool runsInline(ComponentStore& store, LiftedFunction const& function) noexcept
{
    return store.instanceState(function.side.instance).canBlock == CanBlock::No
           && (*function.side.arena)[function.type].asyncness == binary::Asyncness::Sync
           && function.options.abi == canonical::AsyncOption::Sync;
}

std::expected<PassedValues, CallError> liftFromGuest(ComponentStore& store,
                                                     canonical::LiftContext& context,
                                                     ResourceOperations& handles,
                                                     std::span<types::TypeId const> types,
                                                     std::span<isoline::api::Value const> flat,
                                                     uint32_t maxFlat,
                                                     types::HandleContent content)
{
    auto lifted = canonical::liftFlat(context, types, flat, maxFlat);
    if (!lifted)
    {
        // liftOwn() takes each own out of the guest's table as it goes: those lifted before the failure are
        // in no value, and go back to the guest, whose trap locks the store down.
        store.undeliver(handles.takeLiftedOwns(), OwnHolder::Guest);
        return std::unexpected { CallError { std::move(lifted.error()) } };
    }
    return PassedValues { store, std::move(*lifted), content, OwnHolder::Guest };
}

// A switch site (scripts/check-thread-local.py): it resumes the implicit thread it makes.
ISOLINE_FIBER_SWITCH_SITE std::expected<CancelHandle, CallError> liftCall(ComponentStore& store,
                                                                          LiftedFunction const& function,
                                                                          ITaskCaller& caller) noexcept
{
    if (store.state() == StoreState::LockedDown)
        return std::unexpected { CallError { trapOf(TrapCode::CannotEnter) } };
    if (runsInline(store, function))
    {
        // A call that cannot block resolves before it returns: there is nothing left to cancel.
        auto start = [&] {
            return caller.start();
        };
        auto resolve = [&](PassedValues values) {
            return caller.resolve(std::move(values));
        };
        auto const active = ActiveCall { store };
        return liftedCall(store, function, start, resolve).transform([] { return CancelHandle {}; });
    }
    // definitions.py's needs_exclusive: all but a stackful async callee hold the instance's exclusive lock.
    auto const& options = function.options;
    auto const exclusivity = options.abi == canonical::AsyncOption::Async && !options.callback
                                 ? TaskExclusivity::Shared
                                 : TaskExclusivity::Exclusive;
    auto& tasks = store.resources().tasks();
    auto& task = tasks.begin(function.side.instance, exclusivity, caller, function);
    auto const id = task.id();
    auto const handle = CancelHandle { .callee = id };
    // Before anything runs: a caller whose frames go detaches the task, however the call ends.
    caller.callBegun(handle);
    auto& instance = store.instanceState(function.side.instance);
    // #246, Wasmtime 51's stage_call(): a stackful callee that may not enter yet waits with no fiber, counted
    // as waiting to enter until it starts, and takes its stack only then.
    auto const staged = !options.callback && mustWaitToEnter(function, task, instance);
    auto thread = [&] {
        if (staged)
            return store.scheduler().createStagedThread(
                task,
                [&store, &function, entering = std::make_shared<WaitingToEnter>(instance)](
                    Thread& self) mutable {
                    entering.reset();
                    return runStagedThread(store, function, self);
                },
                NoBackpressure { .task = &task, .instance = &instance });
        if (!options.callback)
            return store.scheduler().createThread(
                task, [&store, &function](Thread& self) { return runImplicitThread(store, function, self); });
        // Reconciliation item 14: a worker fiber per core call; the loop's state lives with the thread.
        return store.scheduler().createWorkerThread(
            task, [loop = std::make_shared<CallbackLoop>(store, function)](Thread& self) {
                return loop->step(self);
            });
    }();
    if (!thread)
    {
        // A refused thread leaves nothing behind: the task ended with its thread if one was made.
        if (tasks.find(id) != nullptr)
            tasks.end(id);
        return std::unexpected { CallError { std::move(thread.error()) } };
    }
    task.bindImplicitThread(thread->get());
    // A staged thread waits: a tick starts it once its instance lets it enter.
    if (staged)
        return handle;
    auto const active = ActiveCall { store };
    // The task may end in this resume: from here on it is named by its id only.
    if (auto resumed = store.scheduler().resume(thread->get()); !resumed)
        return std::unexpected { std::move(resumed.error()) };
    // D10's sync-callee loop: the callee instance's ready threads run until the task resolves.
    if ((*function.side.arena)[function.type].asyncness == binary::Asyncness::Sync)
        if (auto ran = store.scheduler().runInstanceUntil(function.side.instance,
                                                          TaskResolved { .tasks = &tasks, .task = id });
            !ran)
            return std::unexpected { std::move(ran.error()) };
    return handle;
}

std::expected<CancelHandle, CallError> startHostCall(ComponentStore& store,
                                                     std::shared_ptr<IAsyncHostCallee> const& callee,
                                                     InstanceSide const& resultSide,
                                                     types::FunctionTypeId resultType,
                                                     ITaskCaller& caller) noexcept
{
    if (store.state() == StoreState::LockedDown)
        return std::unexpected { CallError { trapOf(TrapCode::CannotEnter) } };
    ISOLINE_PRECONDITION(callee != nullptr);
    auto const active = ActiveCall { store };
    // The record first, and with it every allocation of the call: a call the store has no room for, or the
    // host no memory, leaves its arguments with the caller, and the host is never started.
    auto begun = [&]() noexcept -> std::expected<std::shared_ptr<HostCall>, Trap> {
        try
        {
            return store.hostCalls().begin(callee, resultSide, resultType, caller);
        }
        catch (std::bad_alloc const&)
        {
            // uncovered-begin(host-memory)
            return std::unexpected { trapOf(TrapCode::HostCallOutOfMemory) };
        }
        // uncovered-end(host-memory)
    }();
    if (!begun)
        return std::unexpected { CallError { std::move(begun.error()) } };
    auto const& call = *begun;
    auto const handle = CancelHandle { .callee = call->id() };
    caller.callBegun(handle);
    auto outcome = [&]() -> std::expected<void, CallError> {
        auto started = caller.start();
        if (!started)
            return std::unexpected { std::move(started.error()) };
        // on_start is the caller's code: an embedder's may have called into the store and swallowed a trap.
        if (auto checked = recheckStore(store); !checked)
            return checked;
        auto args = std::move(*started).keep(store.liveBytes());
        if (!args)
            return std::unexpected { CallError { std::move(args.error()) } };
        // The ends among them are the callee's to settle once the call does (argumentEndsSettled()).
        auto ends = endsOf(*args);
        if (!ends)
            return std::unexpected { CallError { std::move(ends.error()) } }; // uncovered(host-memory)
        call->keepArgumentEnds(std::move(*ends));
        if (auto ran = callee->start(store, std::move(*args), call->takeHostEnd()); !ran)
            return std::unexpected { CallError { ran.error() } };
        // What the host settled meanwhile, on this thread or another, is delivered now.
        return call->deliverSettlement(store);
    }();
    if (!outcome)
    {
        // The host may keep its end, and settle it later: nothing hears it.
        call->settleArgumentEnds(store);
        store.hostCalls().end(call->id());
        return std::unexpected { std::move(outcome.error()) };
    }
    return handle;
}

std::expected<PassedValues, CallError> hostResults(
    ComponentStore& store,
    IHostFunctionPolicy& callee,
    InstanceSide const& side,
    types::FunctionTypeId type,
    CallbackRef<std::expected<void, isoline::api::HostFailure>(canonical::ValueBuilder&)> produce)
{
    auto const& function = (*side.arena)[type];
    auto builder = canonical::ValueBuilder { *side.arena, resultTypes(function), store.liveBytes() };
    if (auto produced = produce(builder); !produced)
        return std::unexpected { CallError { produced.error() } };
    if (auto checked = recheckStore(store); !checked)
        return std::unexpected { std::move(checked.error()) };
    auto built = builder.finish();
    if (!built)
    {
        if (built.error().code == canonical::ValueErrorCode::Budget)
            return std::unexpected { CallError {
                trapOf(TrapCode::LiveValueBytes, store.liveBytes()->limit()) } };
        return std::unexpected { CallError { isoline::api::HostFailure {
            .kind = isoline::api::HostFailureKind::ResultMismatch, .code = 0, .mismatch = std::nullopt } } };
    }
    // It takes their owns from the host, whose they are again unless they are delivered.
    if (auto checked = callee.checkResults(store, *built); !checked)
        return std::unexpected { CallError { checked.error() } };
    return PassedValues { store, std::move(*built), function.handles, OwnHolder::Host };
}

void detachCaller(ComponentStore& store, CancelHandle handle) noexcept
{
    std::visit(core::Overloaded {
                   [&](TaskId id) {
                       if (auto* const task = store.resources().tasks().find(id))
                           task->detachCaller();
                   },
                   [&](HostCallId id) {
                       if (auto const call = store.hostCalls().find(id))
                           call->detachCaller();
                   },
               },
               handle.callee);
}

// A switch site (scripts/check-thread-local.py): it resumes the callee's implicit thread.
ISOLINE_FIBER_SWITCH_SITE std::expected<void, CallError> requestCancellation(ComponentStore& store,
                                                                             CancelHandle handle) noexcept
{
    // It runs the callee's thread or the host's code, neither of which a call at a debugger's stop may.
    if (store.scheduler().isHeld()) [[unlikely]]
        return std::unexpected { CallError { store.scheduler().refuseWait() } };
    if (auto const* const hostCall = std::get_if<HostCallId>(&handle.callee))
    {
        // Held here: the callback is host code, under which the call may end.
        auto const call = store.hostCalls().find(*hostCall);
        if (call == nullptr)
            return {};
        call->settlement().requestCancel();
        return call->deliverSettlement(store);
    }
    auto* const task = store.resources().tasks().find(std::get<TaskId>(handle.callee));
    if (task == nullptr || (task->state() != Task::State::Initial && task->state() != Task::State::Started))
        return {};
    auto const initial = task->state() == Task::State::Initial;
    task->markPendingCancel();
    auto* const thread = task->implicitThread();
    // Not started, its implicit thread waits to enter, with no fiber (#246: staged, or parked at
    // CallbackLoop's Entering stop): the cancellation is delivered and resolves it here, on the canceller's
    // stack, and the thread is released without ever taking one (definitions.py's enter_implicit_thread,
    // 440-449). Started, only a cancellable wait that is ready is ended.
    if (thread == nullptr || thread->state() != ThreadState::Waiting)
        return {};
    if (initial && !thread->hasFiber())
    {
        auto const delivered = task->deliverPendingCancel();
        ISOLINE_INVARIANT(delivered == CancelDelivery::Delivered);
        auto cancelled = task->cancel();
        // The task may end with its thread: it is not named again.
        store.scheduler().releaseFiberless(*thread);
        return cancelled;
    }
    if (!initial && (thread->cancellable() != Cancellable::Yes || !thread->ready()))
        return {};
    return store.scheduler().resume(*thread);
}

namespace
{

    /// Makes a call with @p begin for a caller that waits for it, and waits: the embedder, a host function,
    /// or a resource destructor's drop. On a fiber its innermost thread waits; on the host's stack the
    /// store's top-level loop runs (reconciliation item 10), Deadlock when nothing can change; nested under
    /// another entry there (host code: a host function, a loop's work), only @p nested runs, as
    /// definitions.py ticks only at nesting depth 0 (D12). The caller counts as an entry (ActiveCall), and
    /// holds the invocation.
    /// @param begin `std::expected<CancelHandle, CallError>(ITaskCaller&)`: makes the call.
    /// @param nested `std::expected<void, CallError>(ReadyPredicate)`: the callee's own loop.
    template <typename Begin, typename Nested>
    [[nodiscard]] std::expected<void, CallError> callAndWait(
        ComponentStore& store, OnStart onStart, OnResolve onResolve, Begin begin, Nested nested)
    {
        auto subtask = Subtask {};
        auto resolve = [&](PassedValues values) -> std::expected<void, CallError> {
            if (auto resolved = onResolve(std::move(values)); !resolved)
                return resolved;
            subtask.resolve(Subtask::State::Returned, {});
            return {};
        };
        auto caller = StackCaller { store, onStart, resolve };
        if (auto begun = begin(caller); !begun)
            return std::unexpected { std::move(begun.error()) };
        if (!subtask.resolved())
        {
            auto const done = SubtaskResolved { .subtask = &subtask };
            // On a fiber its innermost thread waits: the fiber's own, or a seatless one, which refuses
            // (BlockSync). On the host's stack, under an inline call's seatless thread too (its host import
            // re-entering the store), the scheduler runs, as the direct route, which keeps none, does: the
            // store's top-level loop for the outermost entry, the callee's own under any other.
            if (store.scheduler().currentThread() != nullptr)
            {
                if (auto waited = store.currentThread()->waitUntil(done, Cancellable::No); !waited)
                    return std::unexpected { CallError { std::move(waited.error()) } };
            }
            else if (store.activeCalls() > 1)
            {
                if (auto ran = nested(done); !ran)
                    return ran;
            }
            else
            {
                auto ran = store.scheduler().runUntil(done);
                if (!ran)
                    return std::unexpected { std::move(ran.error()) };
                if (*ran == RunOutcome::Idle)
                    return std::unexpected { CallError { trapOf(TrapCode::Deadlock) } };
            }
        }
        return recheckStore(store);
    }

} // namespace

std::expected<void, CallError> canonLift(ComponentStore& store,
                                         LiftedFunction const& function,
                                         OnStart onStart,
                                         OnResolve onResolve) noexcept
{
    if (store.state() == StoreState::LockedDown)
        return std::unexpected { CallError { trapOf(TrapCode::CannotEnter) } };
    // One invocation: argument reallocs, the callee and post-return share its step budget and record.
    auto const scope = store.coreStore().openInvocation();
    auto outcome = [&]() -> std::expected<void, CallError> {
        // Counted until it ends, the scheduler it may run included: its caller's and its subtask's frames are
        // live until then.
        auto const active = ActiveCall { store };
        if (runsInline(store, function))
            return liftedCall(store, function, onStart, onResolve);
        return callAndWait(
            store,
            onStart,
            onResolve,
            [&](ITaskCaller& caller) { return liftCall(store, function, caller); },
            [&](ReadyPredicate done) {
                return store.scheduler().runInstanceUntil(function.side.instance, done);
            });
    }();
    if (!outcome)
    {
        store.lockDown();
        // The outermost entry unwinds the threads the trap left blocked (D13).
        store.unwindIfLockedDown();
    }
    return outcome;
}

std::expected<void, CallError> recheckFailure(ComponentStore& store)
{
    if (auto pending = store.pendingTrap().take())
        return std::unexpected { CallError { std::move(*pending) } }; // uncovered(pending-after-success)
    // recheckStore() found a trap pending or the store locked down: with none pending, it is locked down.
    return std::unexpected { CallError { trapOf(TrapCode::CannotEnter) } };
}

std::optional<isoline::api::MemoryBytes> memoryBytesOf(ComponentStore& store,
                                                       ResolvedOptions const& options) noexcept
{
    if (!options.memory)
        return std::nullopt;
    auto bytes = store.coreStore().memoryBytes(*options.memory);
    ISOLINE_INVARIANT(bytes.has_value()); // the options' memory is the store's
    return *bytes;
}

std::optional<DirectPlan> directPlanOf(ComponentStore& store,
                                       LiftedRef function,
                                       canonical::CoreSignature const& signature)
{
    auto const& lifted = store.lifted(function);
    auto const& side = lifted.side;
    auto const& type = (*side.arena)[lifted.type];
    // The direct route's typed ABI is 32-bit only (P12 D16): a 64-bit memory's function takes the Values
    // route. A callee that runs on a thread of its own (D2) takes liftCall()'s, and one whose instance reads
    // its thread the Values route, whose inline call has a seatless thread (the direct route keeps none). So
    // does one that needs a task (needsTaskOf()): a direct call pushes none. All decided here, at bind, so
    // that the direct route has no per-call branch.
    if (needsTaskOf(type) == NeedsTask::Yes || lifted.options.pointer != canonical::PointerType::I32
        || !runsInline(store, lifted) || store.instanceState(side.instance).threadUse == ThreadUse::Reads)
        return std::nullopt;
    Require(canonical::flattenFunction(
                *side.layouts, type, canonical::AbiOptions {}, canonical::FlattenContext::Lift)
            == signature);
    auto const resultSpills =
        type.result && (*side.layouts)[*type.result].flat.size() > canonical::MaxFlatResults;
    auto plan = DirectPlan {};
    plan._function = &lifted;
    plan._store = &store;
    plan._lifted = function;
    plan._instance = &store.instanceState(side.instance);
    plan._memory = memoryBytesOf(store, lifted.options);
    plan._params = static_cast<uint32_t>(signature.params.size());
    plan._results = static_cast<uint32_t>(signature.results.size());
    plan._parameters =
        canonical::flatParamsShape(*side.layouts, type, canonical::PointerType::I32, canonical::MaxFlatParams)
                == canonical::FlatShape::Fits
            ? Passing::Flat
            : Passing::Indirect;
    plan._result = resultSpills ? Passing::Indirect : Passing::Flat;
    plan._postReturn = lifted.options.postReturn ? PostReturn::Runs : PostReturn::None;
    return plan;
}

NeedsTask needsTaskOf(types::FunctionTypeInfo const& type) noexcept
{
    // An async call's task is what P12's built-ins (task.return, context.get and set, backpressure) ask for.
    if (type.handles != types::HandleContent::None || type.asyncness != binary::Asyncness::Sync)
        return NeedsTask::Yes;
    return NeedsTask::No;
}

// uncovered-begin(no-handles)
std::expected<canonical::ResourceValue, Trap> NoHandleOps::liftOwn(types::ResourceTypeId, uint32_t) noexcept
{
    ISOLINE_PRECONDITION(false);
    return std::unexpected { trapOf(TrapCode::CannotEnter) };
}

std::expected<canonical::ResourceValue, Trap> NoHandleOps::liftBorrow(types::ResourceTypeId,
                                                                      uint32_t) noexcept
{
    ISOLINE_PRECONDITION(false);
    return std::unexpected { trapOf(TrapCode::CannotEnter) };
}

std::expected<uint32_t, Trap> NoHandleOps::lowerOwn(types::ResourceTypeId, canonical::ResourceValue) noexcept
{
    ISOLINE_PRECONDITION(false);
    return std::unexpected { trapOf(TrapCode::CannotEnter) };
}

std::expected<uint32_t, Trap> NoHandleOps::lowerBorrow(types::ResourceTypeId,
                                                       canonical::ResourceValue) noexcept
{
    ISOLINE_PRECONDITION(false);
    return std::unexpected { trapOf(TrapCode::CannotEnter) };
}

std::expected<canonical::EndValue, Trap> NoHandleOps::liftEnd(types::TypeArena const&,
                                                              types::TypeId,
                                                              uint32_t) noexcept
{
    ISOLINE_PRECONDITION(false);
    return std::unexpected { trapOf(TrapCode::CannotEnter) };
}

std::expected<uint32_t, Trap> NoHandleOps::lowerEnd(types::TypeArena const&,
                                                    types::TypeId,
                                                    canonical::EndValue) noexcept
{
    ISOLINE_PRECONDITION(false);
    return std::unexpected { trapOf(TrapCode::CannotEnter) };
}
// uncovered-end(no-handles)

std::expected<void, CallError> callComponentFunction(ComponentStore& store,
                                                     ComponentFunction const& function,
                                                     InstanceSide const& resultSide,
                                                     types::FunctionTypeId resultType,
                                                     OnStart onStart,
                                                     OnResolve onResolve) noexcept
{
    if (auto const* lifted = std::get_if<LiftedRef>(&function))
        return canonLift(store, store.lifted(*lifted), onStart, onResolve);
    if (store.state() == StoreState::LockedDown)
        return std::unexpected { CallError { trapOf(TrapCode::CannotEnter) } };
    // Checked here, outside the lambda below: GCC 16.2 miscompiles a contract inside a lambda.
    auto const* const hostCallee = std::get_if<std::shared_ptr<IHostCallee>>(&function);
    ISOLINE_PRECONDITION(hostCallee == nullptr || *hostCallee != nullptr);
    auto outcome = [&]() noexcept -> std::expected<void, CallError> {
        auto const active = ActiveCall { store };
        if (hostCallee != nullptr)
            return hostCall(store, **hostCallee, resultSide, resultType, onStart, onResolve);
        // The threads its wait runs charge a running step budget (D6), as a lifted callee's do.
        auto const scope = store.coreStore().openInvocation();
        return callAndWait(
            store,
            onStart,
            onResolve,
            [&](ITaskCaller& caller) {
                return startHostCall(store,
                                     std::get<std::shared_ptr<IAsyncHostCallee>>(function),
                                     resultSide,
                                     resultType,
                                     caller);
            },
            [&](ReadyPredicate done) {
                return store.scheduler().runHostCallsUntil(resultSide.instance, done);
            });
    }();
    if (!outcome)
    {
        store.lockDown();
        // Once the call is no longer counted: the outermost entry unwinds the threads left blocked (D13).
        store.unwindIfLockedDown();
    }
    return outcome;
}

std::span<std::byte> GuestMemory::range(uint64_t address, std::size_t length)
{
    // One look-up of the memory: the core store bounds the range as checkRange() does, in 64-bit
    // arithmetic, but an empty range is in it wherever it starts. Only that and a refusal ask its size.
    if (length != 0)
        if (auto range = _store->coreStore().memoryRange(*_memory, address, length))
            return *range;
    return {};
}

void GuestMemory::renewViewFromStore() noexcept
{
    auto const whole = _store->coreStore().memoryView(*_memory);
    ISOLINE_INVARIANT(whole.has_value()); // the options' memory is the store's
    view(*whole);
}

std::expected<void, Trap> GuestMemory::readAccess(uint64_t address, std::span<std::byte> out)
{
    renewView();
    if (hasView())
        return read(address, out);
    auto const range = this->range(address, out.size());
    if (range.size() != out.size() || out.empty())
        return canonical::checkRange(address, out.size(), 1, sizeAccess());
    std::ranges::copy(range, out.begin());
    return {};
}

std::expected<void, Trap> GuestMemory::writeAccess(uint64_t address, std::span<std::byte const> bytes)
{
    renewView();
    if (hasView())
        return write(address, bytes);
    auto const range = this->range(address, bytes.size());
    if (range.size() != bytes.size() || bytes.empty())
        return canonical::checkRange(address, bytes.size(), 1, sizeAccess());
    std::ranges::copy(bytes, range.begin());
    return {};
}

std::expected<uint64_t, Trap> GuestMemory::reallocate(uint64_t old,
                                                      uint64_t oldSize,
                                                      uint64_t alignment,
                                                      uint64_t newSize)
{
    Require(_realloc->has_value());
    if (_store->state() == StoreState::LockedDown)
        return std::unexpected { trapOf(TrapCode::CannotEnter) };
    // definitions.py's reallocate: four arguments and a result of the memory's pointer type, which
    // validation held the realloc's core type to. Each argument fits it: a block lies in the memory.
    auto const args = std::to_array<isoline::api::Value>({ canonical::pointerValue(_pointer, old),
                                                           canonical::pointerValue(_pointer, oldSize),
                                                           canonical::pointerValue(_pointer, alignment),
                                                           canonical::pointerValue(_pointer, newSize) });
    // definitions.py's reallocate invokes the realloc as a lifted call: a task and thread of its own. It runs
    // with may_leave cleared, so only a built-in that reads its thread (context.get/set) could see them: an
    // instance with none (ThreadUse::None) is spared both, on this hot path (D19), and the task's own path
    // stays out of line (D20).
    if (_instance->threadUse == ThreadUse::Reads) [[unlikely]]
        return reallocateInTask(args);
    auto result = isoline::api::Value {};
    if (auto called = callRealloc(args, result); !called)
        return std::unexpected { std::move(called.error()) };
    return reallocated(result);
}

std::expected<uint64_t, Trap> GuestMemory::reallocateInTask(std::span<isoline::api::Value const> args)
{
    auto result = isoline::api::Value {};
    {
        auto const call = TaskInProgress::begin(_store->resources().tasks(), _store->scheduler(), *_instance);
        if (!call)
            return std::unexpected { call.error() };
        if (auto called = callRealloc(args, result); !called)
            return std::unexpected { std::move(called.error()) };
    }
    return reallocated(result);
}

std::expected<void, Trap> GuestMemory::callRealloc(std::span<isoline::api::Value const> args,
                                                   isoline::api::Value& result)
{
    auto const cleared = MayLeaveCleared { *_instance };
    auto const called = _store->coreStore().call(**_realloc, args, std::span { &result, 1 });
    // The realloc may have grown and moved the memory, whether it returned or trapped.
    dropView();
    if (!called)
        return std::unexpected { failedRealloc(called.error()) };
    return {};
}

std::expected<uint64_t, Trap> GuestMemory::reallocated(isoline::api::Value const& result)
{
    // Defence in depth, as after a callee: the realloc ran with may_leave cleared, so it reached no host.
    if (auto checked = recheckStore(*_store); !checked)
        return std::unexpected { asTrap(std::move(checked.error())) }; // uncovered(defence)
    // The block's writes follow.
    renewView();
    return canonical::pointerBits(_pointer, result);
}

canonical::Trap GuestMemory::failedRealloc(isoline::api::CallError const& error)
{
    return asTrap(fromCallError(error, _store->pendingTrap()));
}

std::expected<void, Trap> GuestMemory::poll()
{
    auto polled =
        _store->coreStore().poll(isoline::api::BulkGranule { .bytes = isoline::api::BulkPollBytes });
    // The store's poll observer is host code, which may have grown the memory.
    dropView();
    if (!polled)
        return std::unexpected { asTrap(fromCallError(polled.error(), _store->pendingTrap())) };
    return {};
}

uint64_t GuestMemory::sizeAccess()
{
    renewView();
    if (hasView())
        return size();
    auto const size = _store->coreStore().memorySize(*_memory);
    Require(size.has_value());
    return size->bytes;
}

std::expected<void, isoline::api::Abrupt> LoweredFunction::call(
    isoline::api::HostContext& context,
    std::span<isoline::api::Value const> args,
    std::span<isoline::api::Value> results) noexcept
{
    std::ignore = context;
    auto outcome = run(args, results);
    if (outcome)
        return {};
    _store->lockDown();
    if (auto* trap = std::get_if<Trap>(&outcome.error()))
    {
        // The trap crosses the core frames as the carrier; the call that sees it fail takes it back.
        _store->pendingTrap().raise(std::move(*trap));
        return std::unexpected { isoline::api::Abrupt { canonical::carrierTrap() } };
    }
    return std::unexpected { isoline::api::Abrupt { std::get<isoline::api::HostFailure>(outcome.error()) } };
}

std::shared_ptr<canonical::LiveBytesBudget> LoweredFunction::argumentBudget() const
{
    // A host callee with a cap of its own lifts its arguments into a budget of that cap within the
    // store's; every other callee, into the store's.
    auto const cap =
        std::visit(core::Overloaded {
                       [](LiftedRef) -> std::optional<uint64_t> { return std::nullopt; },
                       [](auto const& host) -> std::optional<uint64_t> { return host->maxArgumentBytes(); },
                   },
                   _callee);
    if (!cap)
        return _store->liveBytes();
    return std::make_shared<canonical::LiveBytesBudget>(*cap, _store->liveBytes());
}

Passing LoweredFunction::resultPassing(InstanceSide const& caller, types::FunctionTypeId type) noexcept
{
    auto const& function = (*caller.arena)[type];
    return function.result && (*caller.layouts)[*function.result].flat.size() > canonical::MaxFlatResults
               ? Passing::Indirect
               : Passing::Flat;
}

std::expected<void, CallError> LoweredFunction::runDirect(std::span<isoline::api::Value const> args,
                                                          std::span<isoline::api::Value> results,
                                                          ComponentInstanceState& caller)
{
    // callComponentFunction()'s guard of a host callee, and run()'s side, without a canonical::Values. A
    // direct route's type holds no handle: its subtask lends none, so it has no lends to end.
    auto const active = ActiveCall { *_store };
    auto handles = NoHandleOps {};
    auto memory =
        memoryOf(*_store, _options, caller, MemoryViewing::Whole, _memoryBytes ? &*_memoryBytes : nullptr);
    // The arguments are lifted from it first: one view now, rather than one through the first access.
    if (memory)
        memory->renewView();
    auto context = canonical::LiftContext { .arena = *_caller.arena,
                                            .layouts = _caller.layouts->all(),
                                            .memory = memory ? &*memory : nullptr,
                                            .encoding = _options.encoding,
                                            .budget = _store->liveBytes(),
                                            .handles = handles,
                                            .scratch = _store->scratch(),
                                            .pointer = _options.pointer };
    auto const resultsSpill = _result == Passing::Indirect;
    auto call = DirectHostCall {
        .store = *_store,
        .context = context,
        .budget = *_store->liveBytes(),
        .callCap = _directCap,
        .args = args.first(args.size() - (resultsSpill ? 1 : 0)),
        .results = results,
        .resultPointer = resultsSpill
                             ? std::optional<uint32_t> { std::get<isoline::api::I32>(args.back()).bits }
                             : std::nullopt,
    };
    // The route re-checked the store once its host returned, and every realloc of its results re-checks it.
    return _direct->call(call);
}

LoweringMode LoweredFunction::modeOf(ComponentStore& store,
                                     InstanceSide const& caller,
                                     types::FunctionTypeId type,
                                     ResolvedOptions const& options,
                                     ComponentFunction const& callee,
                                     IDirectHostCallee const* direct) noexcept
{
    if (options.abi == canonical::AsyncOption::Async
        || (*caller.arena)[type].asyncness == binary::Asyncness::Async)
        return LoweringMode::Concurrent;
    // Decided at bind (D2): the callee's instance was made before the lowering that names it.
    if (auto const* lifted = std::get_if<LiftedRef>(&callee);
        lifted != nullptr && !runsInline(store, store.lifted(*lifted)))
        return LoweringMode::Concurrent;
    return direct != nullptr ? LoweringMode::Direct : LoweringMode::Inline;
}

template <typename Call>
std::expected<void, CallError> LoweredFunction::runValues(std::span<isoline::api::Value const> args,
                                                          std::span<isoline::api::Value> results,
                                                          Call&& call)
{
    auto& resources = _store->resources();
    auto& caller = _store->instanceState(_caller.instance);
    auto const& type = (*_caller.arena)[_type];
    auto lends = SubtaskInProgress { resources.instances() };
    auto handles =
        ResourceOperations { resources, _store->ends(), _caller.instance, *_caller.bindings, &lends.subtask };
    auto memory = memoryOf(*_store, _options, caller, MemoryViewing::None);
    auto const budget = argumentBudget();
    auto context = canonical::LiftContext { .arena = *_caller.arena,
                                            .layouts = _caller.layouts->all(),
                                            .memory = memory ? &*memory : nullptr,
                                            .encoding = _options.encoding,
                                            .budget = budget,
                                            .handles = handles,
                                            .scratch = _store->scratch(),
                                            .pointer = _options.pointer };

    // Results that do not fit flat go where the last argument points (lower_flat_values's out_param).
    auto const resultsSpill = _result == Passing::Indirect;
    auto const params = parameterTypes(type);
    auto const flatParams = args.first(args.size() - (resultsSpill ? 1 : 0));
    auto const resultPointer =
        resultsSpill ? std::optional<uint64_t> { canonical::pointerBits(_options.pointer, args.back()) }
                     : std::nullopt;

    auto start = [&]() -> std::expected<PassedValues, CallError> {
        lends.subtask.markStarted();
        return liftFromGuest(
            *_store, context, handles, params, flatParams, canonical::MaxFlatParams, type.handles);
    };
    auto resolve = [&](PassedValues values) -> std::expected<void, CallError> {
        auto const views = rootsOf(values.values());
        auto lowered =
            canonical::lowerFlat(context, resultTypes(type), views, canonical::MaxFlatResults, resultPointer);
        if (!lowered)
        {
            // The owns among the results stay the callee's: undelivered, they go back (PassedValues).
            handles.rollBackLoweredOwns();
            return std::unexpected { CallError { std::move(lowered.error()) } };
        }
        values.delivered();
        Require(lowered->size() == results.size());
        std::ranges::copy(*lowered, results.begin());
        lends.subtask.resolve(Subtask::State::Returned, {});
        return {};
    };
    return std::forward<Call>(call)(lends.subtask, OnStart { start }, OnResolve { resolve });
}

std::expected<void, CallError> LoweredFunction::run(std::span<isoline::api::Value const> args,
                                                    std::span<isoline::api::Value> results)
{
    // Guest code runs only in a call or an instantiation, which a lockdown ends at once.
    if (_store->state() == StoreState::LockedDown)
        return std::unexpected { CallError { trapOf(TrapCode::CannotEnter) } }; // uncovered(defence)
    auto& caller = _store->instanceState(_caller.instance);
    if (caller.mayLeave == MayLeave::No)
        return std::unexpected { CallError { trapOf(TrapCode::CannotLeave) } };
    switch (_mode)
    {
        case LoweringMode::Direct: return runDirect(args, results, caller);
        case LoweringMode::Concurrent:
            return _options.abi == canonical::AsyncOption::Async ? runConcurrentAsync(args, results)
                                                                 : runConcurrentSync(args, results);
        case LoweringMode::Inline: break;
    }
    // callComponentFunction() re-checked the store after its callee, and a realloc of the results after
    // itself.
    return runValues(args, results, [&](Subtask&, OnStart start, OnResolve resolve) {
        return callComponentFunction(*_store, _callee, _caller, _type, start, resolve);
    });
}

std::expected<void, CallError> LoweredFunction::runConcurrentSync(std::span<isoline::api::Value const> args,
                                                                  std::span<isoline::api::Value> results)
{
    return runValues(
        args,
        results,
        [&](Subtask& subtask, OnStart start, OnResolve resolve) -> std::expected<void, CallError> {
            // definitions.py's canon_lower, synchronous: the stack Subtask is the callee's caller.
            auto taskCaller = StackCaller { *_store, start, resolve };
            if (auto called = callConcurrently(taskCaller); !called)
                return std::unexpected { std::move(called.error()) };
            if (subtask.resolved())
                return recheckStore(*_store);
            // D10: it waits on its own fiber. A call on its caller's stack may not block (a start function,
            // an inline call, a guest destructor, which definitions.py lifts synchronously, 2235-2240): its
            // seatless thread refuses (BlockSync), on a fiber as on the host's stack. There is always a
            // thread: only an async-typed callee is unresolved here, and an instance that lowers one
            // synchronously may block (canBlockOf()), so no direct call, which keeps none, runs its code.
            auto* const thread = _store->currentThread();
            Require(thread != nullptr);
            if (auto waited = thread->waitUntil(SubtaskResolved { .subtask = &subtask }, Cancellable::No);
                !waited)
                return std::unexpected { CallError { std::move(waited.error()) } };
            return recheckStore(*_store);
        });
}

std::expected<void, CallError> LoweredFunction::callConcurrently(ITaskCaller& caller)
{
    auto const begun = [](CancelHandle) {
    };
    return std::visit(core::Overloaded {
                          [&](LiftedRef lifted) {
                              return liftCall(*_store, _store->lifted(lifted), caller).transform(begun);
                          },
                          [&](std::shared_ptr<IHostCallee> const&) {
                              auto start = [&] {
                                  return caller.start();
                              };
                              auto resolve = [&](PassedValues values) {
                                  return caller.resolve(std::move(values));
                              };
                              return callComponentFunction(*_store, _callee, _caller, _type, start, resolve);
                          },
                          [&](std::shared_ptr<IAsyncHostCallee> const& callee) {
                              return startHostCall(*_store, callee, _caller, _type, caller).transform(begun);
                          },
                      },
                      _callee);
}

/// The Subtask of an asynchronous canon_lower (definitions.py's canon_lower with `async`, 2149-2214): the
/// callee's caller, kept by the store's WaitableStore until it is dropped or the store goes, so it holds
/// what lifting the arguments and lowering the results needs after the lower returned: the flat arguments,
/// up to MaxFlatAsyncParams and the out pointer, and the lowering, which the core store keeps for its life.
/// Once its handle is in the caller's table, each start and resolution sets its pending event (on_progress).
class AsyncLowerSubtask final: public Subtask, public ITaskCaller
{
  public:
    /// The subtask of one call of @p lower with @p args (checked: at most MaxFlatAsyncParams + 1).
    AsyncLowerSubtask(LoweredFunction const& lower, std::span<isoline::api::Value const> args) noexcept:
        _lower { &lower }, _argCount { args.size() }
    {
        ISOLINE_PRECONDITION(args.size() <= _args.size());
        std::ranges::copy(args, _args.begin());
    }

    void callBegun(CancelHandle handle) noexcept override { bindCancel(handle); }

    [[nodiscard]] std::expected<PassedValues, CallError> start() override
    {
        progress();
        markStarted();
        auto& store = *_lower->_store;
        auto const& side = _lower->_caller;
        auto const& type = (*side.arena)[_lower->_type];
        auto handles =
            ResourceOperations { store.resources(), store.ends(), side.instance, *side.bindings, this };
        auto memory =
            memoryOf(store, _lower->_options, store.instanceState(side.instance), MemoryViewing::None);
        auto const budget = _lower->argumentBudget();
        auto context = contextOf(handles, memory, budget);
        // An out pointer follows the parameters when the function has a result.
        auto const flatParams = std::span { _args }.first(_argCount - (type.result ? 1 : 0));
        return liftFromGuest(store,
                             context,
                             handles,
                             parameterTypes(type),
                             flatParams,
                             canonical::MaxFlatAsyncParams,
                             type.handles);
    }

    [[nodiscard]] std::expected<void, CallError> resolve(std::optional<PassedValues> results) override
    {
        progress();
        if (!results)
        {
            // definitions.py's on_resolve(None): a cancellation this subtask requested resolved the call.
            Require(cancellationRequested());
            Subtask::resolve(state() == State::Starting ? State::CancelledBeforeStarted
                                                        : State::CancelledBeforeReturned,
                             {});
            return {};
        }
        auto& store = *_lower->_store;
        auto const& side = _lower->_caller;
        auto const& type = (*side.arena)[_lower->_type];
        auto handles =
            ResourceOperations { store.resources(), store.ends(), side.instance, *side.bindings, this };
        auto memory =
            memoryOf(store, _lower->_options, store.instanceState(side.instance), MemoryViewing::None);
        auto context = contextOf(handles, memory, store.liveBytes());
        // No result passes flat (max_flat_results is 0): one goes where the out pointer points.
        auto const resultPointer = type.result ? std::optional<uint64_t> { canonical::pointerBits(
                                                     _lower->_options.pointer, _args[_argCount - 1]) }
                                               : std::nullopt;
        auto const views = rootsOf(results->values());
        auto lowered = canonical::lowerFlat(context, resultTypes(type), views, 0, resultPointer);
        if (!lowered)
        {
            handles.rollBackLoweredOwns();
            return std::unexpected { CallError { std::move(lowered.error()) } };
        }
        results->delivered();
        Subtask::resolve(State::Returned, {});
        return {};
    }

    /// Its call reports to it no more, so nothing is lowered where its out pointer points, whatever the host
    /// or the callee still does; the handles it borrows are free again; and to a guest that asks, it was
    /// cancelled.
    void abandon() noexcept override
    {
        if (!resolved())
        {
            if (auto const handle = onCancel())
                detachCaller(*_lower->_store, *handle);
            progress();
            Subtask::resolve(state() == State::Starting ? State::CancelledBeforeStarted
                                                        : State::CancelledBeforeReturned,
                             {});
        }
        deliverResolve(_lower->_store->resources().instances());
        Subtask::abandon();
    }

    /// Its handle is at @p index of the caller's table: from now on, its progress is an event there.
    /// @param index The handle's index.
    void attach(uint32_t index) noexcept { _index = index; }

  private:
    /// The caller's lift context over @p handles, @p memory and @p budget, which outlive it.
    [[nodiscard]] canonical::LiftContext contextOf(
        ResourceOperations& handles,
        std::optional<GuestMemory>& memory,
        std::shared_ptr<canonical::LiveBytesBudget> const& budget) const
    {
        auto const& side = _lower->_caller;
        return canonical::LiftContext { .arena = *side.arena,
                                        .layouts = side.layouts->all(),
                                        .memory = memory ? &*memory : nullptr,
                                        .encoding = _lower->_options.encoding,
                                        .budget = budget,
                                        .handles = handles,
                                        .scratch = _lower->_store->scratch(),
                                        .pointer = _lower->_options.pointer };
    }

    /// definitions.py's on_progress: once attached, its event, taken later, delivers its resolution and
    /// reports `(SUBTASK, index, state)`.
    void progress()
    {
        if (!_index)
            return;
        setPendingEvent([this]() {
            if (resolved())
                deliverResolve(_lower->_store->resources().instances());
            return Event { .code = EventCode::Subtask, .p1 = *_index, .p2 = static_cast<uint32_t>(state()) };
        });
    }

    LoweredFunction const* _lower;
    std::array<isoline::api::Value, canonical::MaxFlatAsyncParams + 1> _args {};
    std::size_t _argCount;
    std::optional<uint32_t> _index {}; ///< Its handle's index in the caller's table, once there.
};

std::expected<void, CallError> LoweredFunction::runConcurrentAsync(std::span<isoline::api::Value const> args,
                                                                   std::span<isoline::api::Value> results)
{
    auto made = _store->waitables().create<AsyncLowerSubtask>(*this, args);
    if (!made)
        return std::unexpected { CallError { std::move(made.error()) } };
    auto& subtask = made->get();
    // A subtask the caller never gets a handle to: its lends end, the callee's task, if it runs on, reports
    // to it no more, and its charge goes back.
    auto const release = [&] {
        subtask.deliverResolve(_store->resources().instances());
        if (auto const handle = subtask.onCancel())
            detachCaller(*_store, *handle);
        _store->waitables().destroy(subtask);
    };
    auto called = callConcurrently(subtask);
    if (!called)
    {
        release();
        return called;
    }
    Require(results.size() == 1);
    if (subtask.resolved())
    {
        // Returned at once: no handle, no event.
        release();
        results[0] = isoline::api::I32 { static_cast<uint32_t>(Subtask::State::Returned) };
        return {};
    }
    auto index = _store->instanceState(_caller.instance)
                     .handles.add(WaitableEntry { .kind = WaitableKind::Subtask, .waitable = &subtask });
    if (!index)
    {
        release();
        return std::unexpected { CallError { std::move(index.error()) } };
    }
    subtask.attach(*index);
    results[0] = isoline::api::I32 { static_cast<uint32_t>(subtask.state()) | (*index << 4U) };
    return {};
}

isoline::api::FuncType loweredCoreType(InstanceSide const& side,
                                       types::FunctionTypeId type,
                                       canonical::AbiOptions const& options)
{
    return coreFunctionType(canonical::flattenFunction(
        *side.layouts, (*side.arena)[type], options, canonical::FlattenContext::Lower));
}

isoline::api::FuncType coreFunctionType(canonical::CoreSignature const& signature)
{
    auto result = isoline::api::FuncType {};
    for (auto const kind: signature.params)
        result.params.push_back(CoreValueTypes[static_cast<std::size_t>(kind)]);
    for (auto const kind: signature.results)
        result.results.push_back(CoreValueTypes[static_cast<std::size_t>(kind)]);
    return result;
}

CallError fromCallError(isoline::api::CallError const& error, canonical::PendingTrap& pending)
{
    // The first trap raised ends the call: one waiting in the carrier precedes whatever the core
    // call reported on its way out.
    if (auto taken = pending.take())
        return CallError { std::move(*taken) };
    if (auto const* trap = std::get_if<isoline::api::Trap>(&error.detail))
        return CallError { canonical::fromCore(*trap) };
    if (auto const* failure = std::get_if<isoline::api::HostFailure>(&error.detail))
        return CallError { *failure };
    if (std::holds_alternative<isoline::api::UncaughtException>(error.detail))
        return CallError { trapOf(TrapCode::UncaughtException) };
    // A mismatch or a foreign handle: the component layer calls only its store's functions, with values
    // of their flattened types.
    Require(false);
    return CallError { trapOf(TrapCode::CannotEnter) }; // uncovered(unreachable)
}

CallError DirectCall::calleeError(isoline::api::CallError const& error)
{
    // A core signature of a component function holds numbers only, so a reference of any store the caller
    // wrote is a mismatch of its kind, never a foreign handle.
    if (auto const* mismatch = std::get_if<isoline::api::ValueMismatch>(&error.detail))
        return CallError { isoline::api::HostFailure {
            .kind = isoline::api::HostFailureKind::ArgumentMismatch, .code = 0, .mismatch = *mismatch } };
    return fromCallError(error, _store->pendingTrap());
}

Trap asTrap(CallError error)
{
    if (auto* trap = std::get_if<Trap>(&error))
        return std::move(*trap);
    return canonical::fromCore(canonical::carrierTrap());
}

} // namespace isoline::component::runtime
