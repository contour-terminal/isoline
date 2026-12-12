// SPDX-License-Identifier: Apache-2.0
// The async half's built-ins: task.return (P12 Task 4c); the task, subtask, waitable, backpressure, context
// and thread built-ins (Task 5).
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <expected>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/AsyncBuiltins.hpp>
#include <isoline/component/runtime/Builtins.hpp>
#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/testing/ResourceDoubles.hpp>
#include <isoline/component/runtime/testing/SchedulerFixtures.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>

using isoline::component::canonical::TrapCode;
using isoline::component::runtime::backpressureDec;
using isoline::component::runtime::backpressureInc;
using isoline::component::runtime::BuiltinBinding;
using isoline::component::runtime::CallArguments;
using isoline::component::runtime::CallError;
using isoline::component::runtime::CancelHandle;
using isoline::component::runtime::contextGet;
using isoline::component::runtime::contextSet;
using isoline::component::runtime::FiberPolicy;
using isoline::component::runtime::ITaskCaller;
using isoline::component::runtime::LiftedFunction;
using isoline::component::runtime::MaxBackpressure;
using isoline::component::runtime::MayLeave;
using isoline::component::runtime::ResolvedOptions;
using isoline::component::runtime::taskCancel;
using isoline::component::runtime::TaskExclusivity;
using isoline::component::runtime::TaskId;
using isoline::component::runtime::taskReturn;
using isoline::component::runtime::testing::call;
using isoline::component::runtime::testing::componentOfText;
using isoline::component::runtime::testing::CoreStore;
using isoline::component::runtime::testing::Engines;
using isoline::component::runtime::testing::FakeBuiltinHost;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::HarnessOptions;
using isoline::component::runtime::testing::SchedulerHarness;
using isoline::component::runtime::testing::stagedOptions;
using isoline::component::runtime::testing::trapCodeOf;
using isoline::component::runtime::testing::u32Result;

namespace
{

/// A component exporting `f`, typed `func() -> u32` with @p asyncness after `func`, lifted without `async`:
/// its core function calls `task.return`.
[[nodiscard]] std::string syncLiftCallingTaskReturn(std::string_view asyncness)
{
    return std::string { R"((component
      (core func $task.return (canon task.return (result u32)))
      (core module $m
        (import "" "task.return" (func $task.return (param i32)))
        (func (export "f") (result i32) (call $task.return (i32.const 1)) (i32.const 1)))
      (core instance $i (instantiate $m (with "" (instance (export "task.return" (func $task.return))))))
      (func (export "f") )" }
           + std::string { asyncness } + R"( (result u32) (canon lift (core func $i "f")))))";
}

/// A caller task.return never reaches: the fake host delivers nothing to it.
class UnreachedCaller final: public ITaskCaller
{
  public:
    void taskBegun(CancelHandle /*handle*/) noexcept override {}

    [[nodiscard]] std::expected<CallArguments, CallError> start() override
    {
        FAIL("the caller was asked to start");
        return std::unexpected { CallError { isoline::component::canonical::trapOf(TrapCode::CannotEnter) } };
    }

    [[nodiscard]] std::expected<void, CallError> resolve(
        std::optional<isoline::component::canonical::Values> /*results*/) override
    {
        FAIL("the caller was resolved");
        return {};
    }
};

/// A caller that records how it was resolved.
class RecordingCaller final: public ITaskCaller
{
  public:
    void taskBegun(CancelHandle /*handle*/) noexcept override {}

    [[nodiscard]] std::expected<CallArguments, CallError> start() override
    {
        FAIL("the caller was asked to start");
        return std::unexpected { CallError { isoline::component::canonical::trapOf(TrapCode::CannotEnter) } };
    }

    [[nodiscard]] std::expected<void, CallError> resolve(
        std::optional<isoline::component::canonical::Values> results) override
    {
        resolutions.push_back(results.has_value());
        return {};
    }

    std::vector<bool> resolutions {}; ///< Per resolution, whether it carried results.
};

/// The value of @p result, REQUIREd to hold one.
template <typename T, typename E>
[[nodiscard]] T required(std::expected<T, E> result)
{
    REQUIRE(result.has_value());
    return std::move(*result);
}

/// An async-lifted function `func()`, for a task the fake host names.
class AsyncFunction
{
  public:
    AsyncFunction():
        _type { required(_arena.add(isoline::component::types::FunctionTypeInfo {
            .asyncness = isoline::component::binary::Asyncness::Async,
            .params = {},
            .result = std::nullopt })) },
        _layouts { required(isoline::component::canonical::computeLayouts(_arena)) },
        _function { .side =
                        isoline::component::runtime::InstanceSide {
                            .instance = 0, .arena = &_arena, .layouts = &_layouts, .bindings = &_bindings },
                    .core = _core.destructor(),
                    .type = _type,
                    .options = ResolvedOptions { .abi = isoline::component::canonical::AsyncOption::Async } }
    {
    }

    /// @return The function.
    [[nodiscard]] LiftedFunction const& function() const noexcept { return _function; }

  private:
    isoline::component::types::TypeArena _arena { isoline::component::ComponentLimits {} };
    isoline::component::types::FunctionTypeId _type;
    isoline::component::canonical::LayoutTable _layouts;
    isoline::component::runtime::ResourceBindings _bindings {};
    CoreStore _core {};
    LiftedFunction _function;
};

/// The options of a harness of every feature Task 5's built-ins need: staged async, its stackful form,
/// threading and the more async built-ins, on @p engine.
[[nodiscard]] HarnessOptions threadingOptions(isoline::api::ExecutionEngine engine)
{
    auto options = stagedOptions(engine);
    options.features = options.features.with(isoline::component::ComponentFeature::Threading)
                           .with(isoline::component::ComponentFeature::MoreAsyncBuiltins);
    return options;
}

/// A callee component G, instantiated as $g, exporting:
/// - `block`, sync: raises G's backpressure, so a later async-typed call of G waits to enter;
/// - `g`, callback-lifted: YIELDs once, then returns; its callback cancels the task on TASK_CANCELLED;
/// - `w`, callback-lifted: WAITs on a set of its own forever, unless cancelled (as `g`'s callback);
/// - `s`, stackful: waits on an empty set forever, cancellable never;
/// - `drop-w`, sync: drops the set `w` waits on.
/// Then the root's lowers of them: $block, $drop-w (sync) and $g, $w, $s (async).
constexpr auto CalleeG = std::string_view { R"(
  (component $G
    (core module $libc (memory (export "mem") 1))
    (core instance $libc (instantiate $libc))
    (alias core export $libc "mem" (core memory $mem))
    (core func $task.return (canon task.return))
    (core func $task.cancel (canon task.cancel))
    (core func $bp.inc (canon backpressure.inc))
    (core func $set-new (canon waitable-set.new))
    (core func $set-drop (canon waitable-set.drop))
    (core func $wait (canon waitable-set.wait (memory $mem)))
    (core module $m
      (import "" "task.return" (func $task.return))
      (import "" "task.cancel" (func $task.cancel))
      (import "" "bp.inc" (func $bp.inc))
      (import "" "set-new" (func $set-new (result i32)))
      (import "" "set-drop" (func $set-drop (param i32)))
      (import "" "wait" (func $wait (param i32 i32) (result i32)))
      (global $wset (mut i32) (i32.const 0))
      (func (export "block") (call $bp.inc))
      (func (export "g") (result i32) (i32.const 1))
      (func (export "w") (result i32)
        (global.set $wset (call $set-new))
        (i32.or (i32.shl (global.get $wset) (i32.const 4)) (i32.const 2)))
      (func (export "cb") (param $code i32) (param i32 i32) (result i32)
        (if (i32.eq (local.get $code) (i32.const 6))
          (then (call $task.cancel) (return (i32.const 0))))
        (call $task.return)
        (i32.const 0))
      (func (export "s") (drop (call $wait (call $set-new) (i32.const 0))))
      (func (export "drop-w") (call $set-drop (global.get $wset))))
    (core instance $i (instantiate $m (with "" (instance
      (export "task.return" (func $task.return))
      (export "task.cancel" (func $task.cancel))
      (export "bp.inc" (func $bp.inc))
      (export "set-new" (func $set-new))
      (export "set-drop" (func $set-drop))
      (export "wait" (func $wait))))))
    (func (export "block") (canon lift (core func $i "block")))
    (func (export "g") async (canon lift (core func $i "g") async (callback (core func $i "cb"))))
    (func (export "w") async (canon lift (core func $i "w") async (callback (core func $i "cb"))))
    (func (export "s") async (canon lift (core func $i "s") async))
    (func (export "drop-w") (canon lift (core func $i "drop-w"))))
  (instance $g (instantiate $G))
  (core func $block (canon lower (func $g "block")))
  (core func $drop-w (canon lower (func $g "drop-w")))
  (core func $g (canon lower (func $g "g") async))
  (core func $w (canon lower (func $g "w") async))
  (core func $s (canon lower (func $g "s") async))
)" };

/// A root component calling CalleeG: its async-typed export `f`, lifted without `async`, runs @p body, an i32
/// expression over the locals $h and $s and memory "mem" (a page), with every subtask and waitable built-in
/// imported: $cancel, $cancel-async, $subtask-drop, $set-new, $set-drop, $join, $wait, $poll, and the lowers
/// of CalleeG.
[[nodiscard]] std::string rootCallingG(std::string_view body)
{
    return std::string { "(component" } + std::string { CalleeG } + R"(
  (core module $libc (memory (export "mem") 1))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core func $cancel (canon subtask.cancel))
  (core func $cancel-async (canon subtask.cancel async))
  (core func $subtask-drop (canon subtask.drop))
  (core func $set-new (canon waitable-set.new))
  (core func $set-drop (canon waitable-set.drop))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core func $poll (canon waitable-set.poll (memory $mem)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "block" (func $block))
    (import "" "drop-w" (func $drop-w))
    (import "" "g" (func $g (result i32)))
    (import "" "w" (func $w (result i32)))
    (import "" "s" (func $s (result i32)))
    (import "" "cancel" (func $cancel (param i32) (result i32)))
    (import "" "cancel-async" (func $cancel-async (param i32) (result i32)))
    (import "" "subtask-drop" (func $subtask-drop (param i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "set-drop" (func $set-drop (param i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    (import "" "poll" (func $poll (param i32 i32) (result i32)))
    (func (export "f") (result i32) (local $h i32) (local $s i32)
      )" + std::string { body }
           + R"())
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "block" (func $block))
    (export "drop-w" (func $drop-w))
    (export "g" (func $g))
    (export "w" (func $w))
    (export "s" (func $s))
    (export "cancel" (func $cancel))
    (export "cancel-async" (func $cancel-async))
    (export "subtask-drop" (func $subtask-drop))
    (export "set-new" (func $set-new))
    (export "set-drop" (func $set-drop))
    (export "join" (func $join))
    (export "wait" (func $wait))
    (export "poll" (func $poll))))))
  (func (export "f") async (result u32) (canon lift (core func $i "f"))))
)";
}

/// What `f` of rootCallingG(@p body) did on @p engine.
[[nodiscard]] isoline::component::runtime::testing::CallOutcome callRootCallingG(
    std::string_view body, isoline::api::ExecutionEngine engine)
{
    auto harness = Harness { componentOfText(rootCallingG(body)), threadingOptions(engine) };
    return call(*harness.store, harness.instance(), "f");
}

} // namespace

TEST_CASE("AsyncBuiltins.contextIsPerThread")
{
    // definitions.py's canon_context_get/set: the slots are the current thread's (Thread.storage), so two
    // threads of one task each read their own; off a thread there is none to read.
    auto harness = SchedulerHarness {};
    auto host = FakeBuiltinHost {};
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto const idle = [](isoline::component::runtime::Thread&) -> std::expected<void, CallError> {
        return {};
    };
    auto first = harness.scheduler().createThread(task, idle);
    auto second = harness.scheduler().createThread(task, idle);
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());

    host.thread = &first->get();
    REQUIRE(contextSet(host, 0, 7).has_value());
    host.thread = &second->get();
    REQUIRE(contextSet(host, 0, 9).has_value());
    REQUIRE(contextSet(host, 1, 11).has_value());
    CHECK(contextGet(host, 0) == 9U);
    CHECK(contextGet(host, 1) == 11U);
    host.thread = &first->get();
    CHECK(contextGet(host, 0) == 7U);
    CHECK(contextGet(host, 1) == 0U);
    host.thread = nullptr;
    CHECK(trapCodeOf(CallError { contextGet(host, 0).error() }) == TrapCode::BlockSync);
    CHECK(trapCodeOf(CallError { contextSet(host, 0, 1).error() }) == TrapCode::BlockSync);
}

TEST_CASE("AsyncBuiltins.backpressureBounds")
{
    // definitions.py's canon_backpressure_inc/dec: the counter stays in [0, 2^16), each bound a trap that
    // changes nothing.
    auto host = FakeBuiltinHost {};
    REQUIRE(host.resources().instances().add() == 0);
    auto const& state = host.resources().instances()[0];
    CHECK(trapCodeOf(CallError { backpressureDec(host, 0).error() }) == TrapCode::BackpressureUnderflow);
    CHECK(state.backpressure == 0);
    for ([[maybe_unused]] auto const count: std::views::iota(uint32_t { 1 }, MaxBackpressure))
        REQUIRE(backpressureInc(host, 0).has_value());
    CHECK(state.backpressure == MaxBackpressure - 1);
    CHECK(trapCodeOf(CallError { backpressureInc(host, 0).error() }) == TrapCode::BackpressureOverflow);
    CHECK(state.backpressure == MaxBackpressure - 1);
    REQUIRE(backpressureDec(host, 0).has_value());
    CHECK(state.backpressure == MaxBackpressure - 2);
}

TEST_CASE("AsyncBuiltins.taskCancelNotDelivered")
{
    // definitions.py's canon_task_cancel and Task.cancel: only a task lifted `async` whose cancellation was
    // delivered resolves cancelled, its caller told without results.
    auto host = FakeBuiltinHost {};
    REQUIRE(host.resources().instances().add() == 0);
    auto lifted = AsyncFunction {};
    auto caller = RecordingCaller {};
    auto& task = host.resources().tasks().begin(0, TaskExclusivity::Exclusive, caller, lifted.function());

    CHECK(trapCodeOf(taskCancel(host, 0).error()) == TrapCode::TaskSynchronous);
    host.task = &task;
    CHECK(trapCodeOf(taskCancel(host, 0).error()) == TrapCode::TaskNotCancelled);
    task.markStarted();
    CHECK(trapCodeOf(taskCancel(host, 0).error()) == TrapCode::TaskNotCancelled);
    task.markPendingCancel();
    CHECK(trapCodeOf(taskCancel(host, 0).error()) == TrapCode::TaskNotCancelled);
    host.resources().instances()[0].mayLeave = MayLeave::No;
    REQUIRE(task.deliverPendingCancel() == isoline::component::runtime::CancelDelivery::Delivered);
    CHECK(trapCodeOf(taskCancel(host, 0).error()) == TrapCode::CannotLeave);
    host.resources().instances()[0].mayLeave = MayLeave::Yes;
    CHECK(caller.resolutions.empty());
    REQUIRE(taskCancel(host, 0).has_value());
    CHECK(caller.resolutions == std::vector<bool> { false });
    CHECK(task.state() == isoline::component::runtime::Task::State::Resolved);
    CHECK(trapCodeOf(taskCancel(host, 0).error()) == TrapCode::TaskNotCancelled);
    host.resources().tasks().end(task.id());
}

TEST_CASE("AsyncBuiltins.taskReturnChecksThroughItsHost")
{
    // task.return reaches its store only through IBuiltinHost: it checks the host's current task, and hands
    // only what passes to the host to deliver. A task.return naming a memory must name the task's; one naming
    // none matches any (Wasmtime 51).
    auto core = CoreStore {};
    auto const memoryType = isoline::binary::MemoryType {
        .limits = isoline::binary::Limits { .min = 1,
                                            .max = std::nullopt,
                                            .addressType = isoline::binary::AddressType::I32 }
    };
    auto const taskMemory = core.store.defineMemory(memoryType);
    auto const otherMemory = core.store.defineMemory(memoryType);
    REQUIRE(taskMemory.has_value());
    REQUIRE(otherMemory.has_value());
    auto arena = isoline::component::types::TypeArena { isoline::component::ComponentLimits {} };
    auto const u32 = arena.primitive(isoline::component::types::ValueKind::U32);
    auto const type = arena.add(isoline::component::types::FunctionTypeInfo {
        .asyncness = isoline::component::binary::Asyncness::Async, .params = {}, .result = u32 });
    REQUIRE(type.has_value());
    auto const layouts = isoline::component::canonical::computeLayouts(arena);
    REQUIRE(layouts.has_value());
    auto const bindings = isoline::component::runtime::ResourceBindings {};
    auto const side = isoline::component::runtime::InstanceSide {
        .instance = 0, .arena = &arena, .layouts = &*layouts, .bindings = &bindings
    };
    auto const function = LiftedFunction {
        .side = side,
        .core = core.destructor(),
        .type = *type,
        .options = ResolvedOptions { .memory = *taskMemory,
                                     .abi = isoline::component::canonical::AsyncOption::Async },
    };
    auto host = FakeBuiltinHost {};
    REQUIRE(host.resources().instances().add() == 0);
    auto caller = UnreachedCaller {};
    auto& task = host.resources().tasks().begin(0, TaskExclusivity::Exclusive, caller, function);
    auto const bindingNaming = [&](std::optional<isoline::api::Memory> memory) {
        return BuiltinBinding { .host = host,
                                .instance = 0,
                                .type = {},
                                .side = side,
                                .options = ResolvedOptions { .memory = std::move(memory) },
                                .valueType = u32,
                                .table = std::nullopt };
    };
    auto const args = std::to_array<isoline::api::Value>({ isoline::api::I32 { 7 } });

    // No current task: nothing to return from.
    CHECK(trapCodeOf(taskReturn(bindingNaming(std::nullopt), args).error()) == TrapCode::TaskSynchronous);
    host.task = &task;
    CHECK(trapCodeOf(taskReturn(bindingNaming(*otherMemory), args).error()) == TrapCode::TaskReturnMismatch);
    CHECK(host.returned.empty());
    CHECK(taskReturn(bindingNaming(*taskMemory), args).has_value());
    CHECK(taskReturn(bindingNaming(std::nullopt), args).has_value());
    CHECK(host.returned == std::vector<TaskId> { task.id(), task.id() });
    host.resources().tasks().end(task.id());
}

TEST_CASE("AsyncBuiltins.taskReturnFromSyncTaskTraps")
{
    // definitions.py's canon_task_return: `trap_if(not task.opts.async_)`, whether the task runs on the
    // caller's stack (sync type) or on a thread of its own (async type), and whether fibers are forced.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const fibers = GENERATE(FiberPolicy::Static, FiberPolicy::Always);
    auto const asyncness = GENERATE(std::string_view {}, std::string_view { "async" });
    CAPTURE(asyncness);
    auto harness =
        Harness { componentOfText(syncLiftCallingTaskReturn(asyncness)), stagedOptions(engine, fibers) };
    CHECK(trapCodeOf(call(*harness.store, harness.instance(), "f")) == TrapCode::TaskSynchronous);
}

TEST_CASE("AsyncBuiltins.waitWritesEvent")
{
    // definitions.py's canon_waitable_set_wait and unpack_event: the wait ends with g's resolution, its code
    // returned, its index and payload written as two little-endian u32 at the pointer. A poll before it finds
    // NONE (0, 0).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const outcome = callRootCallingG(R"(
      (local.set $h (i32.shr_u (call $g) (i32.const 4)))
      (local.set $s (call $set-new))
      (call $join (local.get $h) (local.get $s))
      (i32.store (i32.const 16) (i32.const -1))
      (drop (call $poll (local.get $s) (i32.const 16)))
      (i32.or (i32.shl (i32.load (i32.const 16)) (i32.const 24))
        (i32.or (call $wait (local.get $s) (i32.const 8))
          (i32.or (i32.shl (i32.load (i32.const 8)) (i32.const 8))
                  (i32.shl (i32.load (i32.const 12)) (i32.const 16))))))",
                                          engine);
    // Code SUBTASK (1), index 1, state RETURNED (2); the poll wrote index 0.
    CHECK(u32Result(outcome) == (1U | (1U << 8U) | (2U << 16U)));
}

TEST_CASE("AsyncBuiltins.eventPointerTraps")
{
    // unpack_event stores each u32 as `store` does: aligned to 4, inside the memory; the first one is written
    // before the second traps.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const pollAt = [&](std::string_view pointer) {
        return callRootCallingG(std::string { "(call $poll (call $set-new) (i32.const " }
                                    + std::string { pointer } + "))",
                                engine);
    };
    CHECK(trapCodeOf(pollAt("2")) == TrapCode::UnalignedPointer);
    CHECK(trapCodeOf(pollAt("65532")) == TrapCode::OutOfBounds);
    CHECK(u32Result(pollAt("65528")) == 0);
}

TEST_CASE("AsyncBuiltins.dropSetWithWaiters")
{
    // definitions.py's WaitableSet.drop: a set a thread waits on (w's callback WAIT) is not dropped.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const outcome = callRootCallingG("(drop (call $w)) (call $drop-w) (i32.const 0)", engine);
    CHECK(trapCodeOf(outcome) == TrapCode::DropSetWithWaiters);
}

TEST_CASE("AsyncBuiltins.waitableSetLifecycle")
{
    // waitable-set.new, waitable.join and waitable-set.drop: a set with a member is not dropped; once the
    // member left (join 0), it is, and its handle is gone.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(trapCodeOf(callRootCallingG(R"(
      (local.set $h (i32.shr_u (call $w) (i32.const 4)))
      (local.set $s (call $set-new))
      (call $join (local.get $h) (local.get $s))
      (call $set-drop (local.get $s))
      (i32.const 0))",
                                      engine))
          == TrapCode::DropSetWithMembers);
    CHECK(trapCodeOf(callRootCallingG(R"(
      (local.set $h (i32.shr_u (call $w) (i32.const 4)))
      (local.set $s (call $set-new))
      (call $join (local.get $h) (local.get $s))
      (call $join (local.get $h) (i32.const 0))
      (call $set-drop (local.get $s))
      (call $set-drop (local.get $s))
      (i32.const 0))",
                                      engine))
          == TrapCode::UnknownHandle);
    CHECK(trapCodeOf(callRootCallingG("(call $join (i32.const 1) (i32.const 0)) (i32.const 0)", engine))
          == TrapCode::UnknownHandle);
    CHECK(trapCodeOf(callRootCallingG("(call $join (call $set-new) (i32.const 0)) (i32.const 0)", engine))
          == TrapCode::WrongHandleType);
}

TEST_CASE("AsyncBuiltins.subtaskCancelInSet")
{
    // definitions.py's canon_subtask_cancel: trap_if(subtask.in_waitable_set()).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const cancel = GENERATE(std::string_view { "$cancel" }, std::string_view { "$cancel-async" });
    CAPTURE(cancel);
    auto const outcome = callRootCallingG(std::string { R"(
      (local.set $h (i32.shr_u (call $w) (i32.const 4)))
      (local.set $s (call $set-new))
      (call $join (local.get $h) (local.get $s))
      (call )" } + std::string { cancel } + " (local.get $h))",
                                          engine);
    CHECK(trapCodeOf(outcome) == TrapCode::WaitableSyncAndAsync);
}

TEST_CASE("AsyncBuiltins.subtaskDropUnresolved")
{
    // definitions.py's Subtask.drop: trap_if(not self.resolve_delivered()); once delivered, it drops.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(trapCodeOf(callRootCallingG(
              "(call $subtask-drop (i32.shr_u (call $w) (i32.const 4))) (i32.const 0)", engine))
          == TrapCode::DropUnresolvedSubtask);
    // Cancelled and delivered: the handle drops, and is gone.
    CHECK(trapCodeOf(callRootCallingG(R"(
      (local.set $h (i32.shr_u (call $w) (i32.const 4)))
      (drop (call $cancel (local.get $h)))
      (call $subtask-drop (local.get $h))
      (call $subtask-drop (local.get $h))
      (i32.const 0))",
                                      engine))
          == TrapCode::UnknownHandle);
}

TEST_CASE("AsyncBuiltins.joinWithSyncWaiter")
{
    // definitions.py's canon_waitable_join: trap_if(w.has_sync_waiter), in Wasmtime 51's words
    // (reentrance.wast:864). R's `start` cancels s's subtask
    // synchronously, which s (stackful, never cancellable) never answers, so it waits with a sync waiter on
    // it; R's `join`, another task of R, then joins that subtask.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const text = std::string { R"((component
  (component $R)" } + std::string { CalleeG }
                      + R"(
    (core func $cancel (canon subtask.cancel))
    (core func $join (canon waitable.join))
    (core module $m
      (import "" "s" (func $s (result i32)))
      (import "" "cancel" (func $cancel (param i32) (result i32)))
      (import "" "join" (func $join (param i32 i32)))
      (global $h (mut i32) (i32.const 0))
      (func (export "start")
        (global.set $h (i32.shr_u (call $s) (i32.const 4)))
        (drop (call $cancel (global.get $h))))
      (func (export "join") (call $join (global.get $h) (i32.const 0))))
    (core instance $i (instantiate $m (with "" (instance
      (export "s" (func $s)) (export "cancel" (func $cancel)) (export "join" (func $join))))))
    (func (export "start") async (canon lift (core func $i "start")))
    (func (export "join") (canon lift (core func $i "join"))))
  (instance $r (instantiate $R))
  (core func $start (canon lower (func $r "start") async))
  (core func $join (canon lower (func $r "join")))
  (core module $m
    (import "" "start" (func $start (result i32)))
    (import "" "join" (func $join))
    (func (export "f") (result i32) (drop (call $start)) (call $join) (i32.const 0)))
  (core instance $i (instantiate $m (with "" (instance (export "start" (func $start)) (export "join" (func $join))))))
  (func (export "f") async (result u32) (canon lift (core func $i "f"))))
)";
    auto harness = Harness { componentOfText(text), threadingOptions(engine) };
    CHECK(trapCodeOf(call(*harness.store, harness.instance(), "f")) == TrapCode::WaitableSyncAndAsync);
}

TEST_CASE("AsyncBuiltins.cancelBeforeStartDeliversCancelledBeforeStarted")
{
    // definitions.py's request_cancellation of an INITIAL task: its implicit thread, waiting to enter behind
    // G's backpressure, is resumed at once, delivers the cancellation and resolves: the subtask reads
    // CANCELLED_BEFORE_STARTED (3), synchronously or not, and its resolution is delivered (it drops).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const callee = GENERATE(std::string_view { "$g" }, std::string_view { "$s" });
    auto const cancel = GENERATE(std::string_view { "$cancel" }, std::string_view { "$cancel-async" });
    CAPTURE(callee, cancel);
    auto const outcome = callRootCallingG(std::string { R"(
      (call $block)
      (local.set $h (call )" } + std::string { callee }
                                              + R"())
      (local.set $s (i32.and (local.get $h) (i32.const 15)))
      (local.set $h (i32.shr_u (local.get $h) (i32.const 4)))
      (local.set $s (i32.or (i32.shl (local.get $s) (i32.const 8)) (call )"
                                              + std::string { cancel } + R"( (local.get $h))))
      (call $subtask-drop (local.get $h))
      (local.get $s))",
                                          engine);
    // The lower returned STARTING (0); the cancel, 3.
    CHECK(u32Result(outcome) == 3U);
}

TEST_CASE("AsyncBuiltins.cancelStartedCallbackDeliversTaskCancelled")
{
    // A started callback task blocked at WAIT is cancellable and ready once a cancellation is pending: it is
    // resumed at once, its callback gets TASK_CANCELLED and cancels the task, CANCELLED_BEFORE_RETURNED (4).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const cancel = GENERATE(std::string_view { "$cancel" }, std::string_view { "$cancel-async" });
    CAPTURE(cancel);
    auto const outcome = callRootCallingG(std::string { R"(
      (local.set $h (i32.shr_u (call $w) (i32.const 4)))
      (call )" } + std::string { cancel } + R"( (local.get $h)))",
                                          engine);
    CHECK(u32Result(outcome) == 4U);
    // Cancelling again, or after the resolution was delivered, traps.
    CHECK(trapCodeOf(callRootCallingG(R"(
      (local.set $h (i32.shr_u (call $w) (i32.const 4)))
      (drop (call $cancel (local.get $h)))
      (call $cancel (local.get $h)))",
                                      engine))
          == TrapCode::SubtaskDelivered);
}

TEST_CASE("AsyncBuiltins.cancelStackfulIsNeverDelivered")
{
    // definitions.py: a stackful thread is never cancellable, so the cancellation stays pending. An async
    // cancel answers BLOCKED, and a second one traps; a synchronous one waits for a resolution that never
    // comes: the event loop deadlocks.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(u32Result(callRootCallingG("(call $cancel-async (i32.shr_u (call $s) (i32.const 4)))", engine))
          == 0xFFFF'FFFFU);
    CHECK(trapCodeOf(callRootCallingG(R"(
      (local.set $h (i32.shr_u (call $s) (i32.const 4)))
      (drop (call $cancel-async (local.get $h)))
      (call $cancel-async (local.get $h)))",
                                      engine))
          == TrapCode::CancelRequested);
    CHECK(trapCodeOf(callRootCallingG("(call $cancel (i32.shr_u (call $s) (i32.const 4)))", engine))
          == TrapCode::Deadlock);
}
