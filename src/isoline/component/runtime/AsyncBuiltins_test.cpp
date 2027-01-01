// SPDX-License-Identifier: Apache-2.0
// The async half's built-ins: task.return (P12 Task 4c); the task, subtask, waitable, backpressure, context
// and thread built-ins (Task 5).
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/AsyncBuiltins.hpp>
#include <isoline/component/runtime/BuiltinCalls.hpp>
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
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/HostCall.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>

using isoline::component::canonical::Trap;
using isoline::component::canonical::TrapCode;
using isoline::component::canonical::ValueBuilder;
using isoline::component::canonical::Values;
using isoline::component::runtime::backpressureDec;
using isoline::component::runtime::backpressureInc;
using isoline::component::runtime::BuiltinBinding;
using isoline::component::runtime::CallError;
using isoline::component::runtime::CancelHandle;
using isoline::component::runtime::ComponentStore;
using isoline::component::runtime::FiberPolicy;
using isoline::component::runtime::GuestImplementor;
using isoline::component::runtime::InstantiationFailureKind;
using isoline::component::runtime::ITaskCaller;
using isoline::component::runtime::LiftedFunction;
using isoline::component::runtime::MaxBackpressure;
using isoline::component::runtime::MayLeave;
using isoline::component::runtime::PassedValues;
using isoline::component::runtime::ResolvedOptions;
using isoline::component::runtime::StoreState;
using isoline::component::runtime::taskCancel;
using isoline::component::runtime::TaskExclusivity;
using isoline::component::runtime::TaskId;
using isoline::component::runtime::TaskInProgress;
using isoline::component::runtime::taskReturn;
using isoline::component::runtime::testing::asyncOptions;
using isoline::component::runtime::testing::call;
using isoline::component::runtime::testing::compiledCallsIn;
using isoline::component::runtime::testing::componentOfText;
using isoline::component::runtime::testing::CoreStore;
using isoline::component::runtime::testing::embedderFailure;
using isoline::component::runtime::testing::Engines;
using isoline::component::runtime::testing::enginesWithCompiled;
using isoline::component::runtime::testing::FakeBuiltinHost;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::HarnessOptions;
using isoline::component::runtime::testing::hostFunction;
using isoline::component::runtime::testing::importsOf;
using isoline::component::runtime::testing::liftedExport;
using isoline::component::runtime::testing::SchedulerHarness;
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
    void callBegun(CancelHandle /*handle*/) noexcept override {}

    [[nodiscard]] std::expected<PassedValues, CallError> start() override
    {
        FAIL("the caller was asked to start");
        return std::unexpected { CallError { isoline::component::canonical::trapOf(TrapCode::CannotEnter) } };
    }

    [[nodiscard]] std::expected<void, CallError> resolve(std::optional<PassedValues> /*results*/) override
    {
        FAIL("the caller was resolved");
        return {};
    }
};

/// A caller that records how it was resolved.
class RecordingCaller final: public ITaskCaller
{
  public:
    void callBegun(CancelHandle /*handle*/) noexcept override {}

    [[nodiscard]] std::expected<PassedValues, CallError> start() override
    {
        FAIL("the caller was asked to start");
        return std::unexpected { CallError { isoline::component::canonical::trapOf(TrapCode::CannotEnter) } };
    }

    [[nodiscard]] std::expected<void, CallError> resolve(std::optional<PassedValues> results) override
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
/// threading and the more async built-ins, on @p engine, its calls on fibers as @p fibers says.
[[nodiscard]] HarnessOptions threadingOptions(isoline::api::ExecutionEngine engine,
                                              FiberPolicy fibers = FiberPolicy::Static)
{
    auto options = asyncOptions(engine, fibers);
    options.features = options.features.with(isoline::component::ComponentFeature::Threading)
                           .with(isoline::component::ComponentFeature::MoreAsyncBuiltins);
    return options;
}

/// A callee component G, instantiated as $g, exporting:
/// - `block`, sync: raises G's backpressure, so a later async-typed call of G waits to enter;
/// - `g`, callback-lifted: YIELDs once, then returns; its callback cancels the task on TASK_CANCELLED;
/// - `w`, callback-lifted: WAITs on a set of its own forever, unless cancelled (as `g`'s callback);
/// - `s`, stackful: waits on an empty set forever, cancellable never;
/// - `drop-w`, sync: drops the set `w` waits on;
/// - `r`, callback-lifted: YIELDs once; its callback returns, a cancellation included;
/// - `x`, async-typed, lifted without `async`: waits on an empty set forever, holding G's exclusive lock.
/// Then the root's lowers of them: $block, $drop-w (sync) and $g, $w, $s, $r, $x (async).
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
      (func (export "cb-r") (param i32 i32 i32) (result i32) (call $task.return) (i32.const 0))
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
    (func (export "drop-w") (canon lift (core func $i "drop-w")))
    (func (export "r") async (canon lift (core func $i "g") async (callback (core func $i "cb-r"))))
    (func (export "x") async (canon lift (core func $i "s"))))
  (instance $g (instantiate $G))
  (core func $block (canon lower (func $g "block")))
  (core func $drop-w (canon lower (func $g "drop-w")))
  (core func $g (canon lower (func $g "g") async))
  (core func $w (canon lower (func $g "w") async))
  (core func $s (canon lower (func $g "s") async))
  (core func $r (canon lower (func $g "r") async))
  (core func $x (canon lower (func $g "x") async))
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
    (import "" "r" (func $r (result i32)))
    (import "" "x" (func $x (result i32)))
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
    (export "r" (func $r))
    (export "x" (func $x))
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

/// A component whose export `f` (sync-typed, lifted without `async`) runs @p body, an i32 expression, with
/// the thread built-ins imported: $index, $new (thread.new-indirect over table "t" of start type (i32)),
/// $resume-later, $suspend, $yield, and the four switches $suspend-then-resume, $yield-then-resume,
/// $suspend-then-promote, $yield-then-promote. Table slot 0 holds $start, which runs @p start (over its
/// parameter $c) on the new thread; globals $a and $b are free for both, and `read` returns $a | $b << 16.
/// $other, of another type, is declared for ref.func.
[[nodiscard]] std::string threadComponent(std::string_view body, std::string_view start)
{
    return std::string { R"((component
  (core type $start (func (param i32)))
  (core module $libc (table (export "t") 1 funcref))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "t" (core table $t))
  (core func $index (canon thread.index))
  (core func $new (canon thread.new-indirect $start (core table $libc "t")))
  (core func $resume-later (canon thread.resume-later))
  (core func $suspend (canon thread.suspend))
  (core func $yield (canon thread.yield))
  (core func $suspend-then-resume (canon thread.suspend-then-resume))
  (core func $yield-then-resume (canon thread.yield-then-resume))
  (core func $suspend-then-promote (canon thread.suspend-then-promote))
  (core func $yield-then-promote (canon thread.yield-then-promote))
  (core module $m
    (import "" "t" (table 1 funcref))
    (import "" "index" (func $index (result i32)))
    (import "" "new" (func $new (param i32 i32) (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (import "" "suspend" (func $suspend (result i32)))
    (import "" "yield" (func $yield (result i32)))
    (import "" "suspend-then-resume" (func $suspend-then-resume (param i32) (result i32)))
    (import "" "yield-then-resume" (func $yield-then-resume (param i32) (result i32)))
    (import "" "suspend-then-promote" (func $suspend-then-promote (param i32) (result i32)))
    (import "" "yield-then-promote" (func $yield-then-promote (param i32) (result i32)))
    (global $a (mut i32) (i32.const 0))
    (global $b (mut i32) (i32.const 0))
    (elem (i32.const 0) func $start)
    (elem declare func $other)
    (func $other (result i32) (i32.const 0))
    (func $start (param $c i32) )" }
           + std::string { start } + R"()
    (func (export "f") (result i32) (local $t i32) )"
           + std::string { body } + R"()
    (func (export "read") (result i32) (i32.or (global.get $a) (i32.shl (global.get $b) (i32.const 16)))))
  (core instance $i (instantiate $m (with "" (instance
    (export "t" (table $t))
    (export "index" (func $index))
    (export "new" (func $new))
    (export "resume-later" (func $resume-later))
    (export "suspend" (func $suspend))
    (export "yield" (func $yield))
    (export "suspend-then-resume" (func $suspend-then-resume))
    (export "yield-then-resume" (func $yield-then-resume))
    (export "suspend-then-promote" (func $suspend-then-promote))
    (export "yield-then-promote" (func $yield-then-promote))))))
  (func (export "f") (result u32) (canon lift (core func $i "f")))
  (func (export "read") (result u32) (canon lift (core func $i "read"))))
)";
}

/// A component whose resource `r` has a destructor that records its thread's context slot 0 (`seen`, -1
/// until it ran) and then sets it to 99. `f` sets its own slot 0 to 42, makes an own of `r` and drops it,
/// and returns its slot 0; `make` returns an own of `r` to its caller.
constexpr auto DestructorReadsContext = std::string_view { R"((component
  (core func $get (canon context.get i32 0))
  (core func $set (canon context.set i32 0))
  (core module $d
    (import "" "get" (func $get (result i32)))
    (import "" "set" (func $set (param i32)))
    (global $seen (mut i32) (i32.const -1))
    (func (export "dtor") (param i32) (global.set $seen (call $get)) (call $set (i32.const 99)))
    (func (export "seen") (result i32) (global.get $seen)))
  (core instance $d (instantiate $d (with "" (instance (export "get" (func $get)) (export "set" (func $set))))))
  (type $r (resource (rep i32) (dtor (core func $d "dtor"))))
  (core func $new (canon resource.new $r))
  (core func $drop (canon resource.drop $r))
  (core module $m
    (import "" "get" (func $get (result i32)))
    (import "" "set" (func $set (param i32)))
    (import "" "new" (func $new (param i32) (result i32)))
    (import "" "drop" (func $drop (param i32)))
    (func (export "f") (result i32)
      (call $set (i32.const 42))
      (call $drop (call $new (i32.const 1)))
      (call $get))
    (func (export "make") (result i32) (call $new (i32.const 2))))
  (core instance $i (instantiate $m (with "" (instance
    (export "get" (func $get)) (export "set" (func $set)) (export "new" (func $new)) (export "drop" (func $drop))))))
  (export $re "r" (type $r))
  (func (export "f") (result u32) (canon lift (core func $i "f")))
  (func (export "make") (result (own $re)) (canon lift (core func $i "make")))
  (func (export "seen") (result u32) (canon lift (core func $d "seen"))))
)" };

/// A component whose `f(s: string) -> u32` returns its thread's context slot 0; the `realloc` that lowers
/// `s` into it sets its own thread's slot 0 to 99 and bumps from 16.
constexpr auto ReallocSetsContext = std::string_view { R"((component
  (core func $set (canon context.set i32 0))
  (core module $r
    (import "" "set" (func $set (param i32)))
    (memory (export "mem") 1)
    (global $bump (mut i32) (i32.const 16))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32) (local $p i32)
      (call $set (i32.const 99))
      (local.set $p (global.get $bump))
      (global.set $bump (i32.add (local.get $p) (local.get 3)))
      (local.get $p)))
  (core instance $r (instantiate $r (with "" (instance (export "set" (func $set))))))
  (core func $get (canon context.get i32 0))
  (core module $m
    (import "" "get" (func $get (result i32)))
    (func (export "f") (param i32 i32) (result i32) (call $get)))
  (core instance $i (instantiate $m (with "" (instance (export "get" (func $get))))))
  (func (export "f") (param "s" string) (result u32)
    (canon lift (core func $i "f") (memory (core memory $r "mem")) (realloc (core func $r "realloc")))))
)" };

/// A component whose `f(s: string) -> u32` returns the length of `s`, lowered by a `realloc` that bumps from
/// 16; no definition of it reads its thread (ThreadUse::None).
constexpr auto ReallocReadsNoThread = std::string_view { R"((component
  (core module $m
    (memory (export "mem") 1)
    (global $bump (mut i32) (i32.const 16))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32) (local $p i32)
      (local.set $p (global.get $bump))
      (global.set $bump (i32.add (local.get $p) (local.get 3)))
      (local.get $p))
    (func (export "f") (param i32 i32) (result i32) (local.get 1)))
  (core instance $i (instantiate $m))
  (func (export "f") (param "s" string) (result u32)
    (canon lift (core func $i "f") (memory (core memory $i "mem")) (realloc (core func $i "realloc")))))
)" };

/// A component whose resource `r` has a destructor that, given its dropper's thread index as the rep, calls
/// `thread.yield` and `thread.yield-then-promote` of that index (a running thread, not ready) and records 5
/// plus what both returned (`seen`, -1 until it ran). `f` makes an own of `r` with its own index and drops
/// it, returning 0.
constexpr auto DestructorYields = std::string_view { R"((component
  (core func $index (canon thread.index))
  (core func $yield (canon thread.yield))
  (core func $yield-then-promote (canon thread.yield-then-promote))
  (core module $d
    (import "" "yield" (func $yield (result i32)))
    (import "" "yield-then-promote" (func $yield-then-promote (param i32) (result i32)))
    (global $seen (mut i32) (i32.const -1))
    (func (export "dtor") (param $dropper i32)
      (global.set $seen
        (i32.add (i32.const 5) (i32.add (call $yield) (call $yield-then-promote (local.get $dropper))))))
    (func (export "seen") (result i32) (global.get $seen)))
  (core instance $d (instantiate $d (with "" (instance
    (export "yield" (func $yield)) (export "yield-then-promote" (func $yield-then-promote))))))
  (type $r (resource (rep i32) (dtor (core func $d "dtor"))))
  (core func $new (canon resource.new $r))
  (core func $drop (canon resource.drop $r))
  (core module $m
    (import "" "index" (func $index (result i32)))
    (import "" "new" (func $new (param i32) (result i32)))
    (import "" "drop" (func $drop (param i32)))
    (func (export "f") (result i32) (call $drop (call $new (call $index))) (i32.const 0)))
  (core instance $i (instantiate $m (with "" (instance
    (export "index" (func $index)) (export "new" (func $new)) (export "drop" (func $drop))))))
  (func (export "f") (result u32) (canon lift (core func $i "f")))
  (func (export "seen") (result u32) (canon lift (core func $d "seen"))))
)" };

/// A component whose nested B implements resource `r`, with a destructor that calls the host's `probe`,
/// records its thread's context slot 0 (`seen`, -1 until it ran) and sets it to 99; B's `make`, which calls
/// `probe` first, returns an own of `r`. The root's `f` sets its own slot 0 to 42, gets an own from B's
/// `make` and drops it, and returns its slot 0.
constexpr auto ForeignDestructorReadsContext = std::string_view { R"((component
  (import "probe" (func $probe))
  (component $B
    (import "probe" (func $probe))
    (core func $probe (canon lower (func $probe)))
    (core func $get (canon context.get i32 0))
    (core func $set (canon context.set i32 0))
    (core module $d
      (import "" "probe" (func $probe))
      (import "" "get" (func $get (result i32)))
      (import "" "set" (func $set (param i32)))
      (global $seen (mut i32) (i32.const -1))
      (func (export "dtor") (param i32) (call $probe) (global.set $seen (call $get)) (call $set (i32.const 99)))
      (func (export "seen") (result i32) (global.get $seen)))
    (core instance $d (instantiate $d (with "" (instance
      (export "probe" (func $probe)) (export "get" (func $get)) (export "set" (func $set))))))
    (type $r (resource (rep i32) (dtor (core func $d "dtor"))))
    (core func $new (canon resource.new $r))
    (core module $m
      (import "" "probe" (func $probe))
      (import "" "new" (func $new (param i32) (result i32)))
      (func (export "make") (result i32) (call $probe) (call $new (i32.const 1))))
    (core instance $i (instantiate $m (with "" (instance (export "probe" (func $probe)) (export "new" (func $new))))))
    (export $re "r" (type $r))
    (func (export "make") (result (own $re)) (canon lift (core func $i "make")))
    (func (export "seen") (result u32) (canon lift (core func $d "seen"))))
  (instance $b (instantiate $B (with "probe" (func $probe))))
  (alias export $b "r" (type $r))
  (core func $make (canon lower (func $b "make")))
  (core func $drop (canon resource.drop $r))
  (core func $get (canon context.get i32 0))
  (core func $set (canon context.set i32 0))
  (core module $m
    (import "" "make" (func $make (result i32)))
    (import "" "drop" (func $drop (param i32)))
    (import "" "get" (func $get (result i32)))
    (import "" "set" (func $set (param i32)))
    (func (export "f") (result i32)
      (call $set (i32.const 42))
      (call $drop (call $make))
      (call $get)))
  (core instance $i (instantiate $m (with "" (instance
    (export "make" (func $make)) (export "drop" (func $drop)) (export "get" (func $get)) (export "set" (func $set))))))
  (func (export "f") (result u32) (canon lift (core func $i "f")))
  (func (export "seen") (alias export $b "seen")))
)" };

/// A component whose `f` (sync-typed, lifted without `async`) sets its thread's context slot 0 to 7, makes a
/// thread that reads its own slot 0 into `$a` and sets it to 9, switches to it, and once resumed returns its
/// slot 0 << 8 | `$a`.
constexpr auto ThreadsReadTheirOwnContext = std::string_view { R"((component
  (core type $start (func (param i32)))
  (core module $libc (table (export "t") 1 funcref))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "t" (core table $t))
  (core func $get (canon context.get i32 0))
  (core func $set (canon context.set i32 0))
  (core func $index (canon thread.index))
  (core func $new (canon thread.new-indirect $start (core table $libc "t")))
  (core func $resume-later (canon thread.resume-later))
  (core func $suspend-then-resume (canon thread.suspend-then-resume))
  (core module $m
    (import "" "t" (table 1 funcref))
    (import "" "get" (func $get (result i32)))
    (import "" "set" (func $set (param i32)))
    (import "" "index" (func $index (result i32)))
    (import "" "new" (func $new (param i32 i32) (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (import "" "suspend-then-resume" (func $suspend-then-resume (param i32) (result i32)))
    (global $a (mut i32) (i32.const -1))
    (elem (i32.const 0) func $start)
    (func $start (param $c i32)
      (global.set $a (call $get))
      (call $set (i32.const 9))
      (call $resume-later (local.get $c)))
    (func (export "f") (result i32)
      (call $set (i32.const 7))
      (drop (call $suspend-then-resume (call $new (i32.const 0) (call $index))))
      (i32.or (i32.shl (call $get) (i32.const 8)) (global.get $a))))
  (core instance $i (instantiate $m (with "" (instance
    (export "t" (table $t))
    (export "get" (func $get))
    (export "set" (func $set))
    (export "index" (func $index))
    (export "new" (func $new))
    (export "resume-later" (func $resume-later))
    (export "suspend-then-resume" (func $suspend-then-resume))))))
  (func (export "f") (result u32) (canon lift (core func $i "f"))))
)" };

/// A component whose resource `r` has a destructor that makes a thread, which stores its closure 5 in
/// `$b` (`read`), and lets a later tick run it (resume-later); `f` makes an own of `r` and drops it.
constexpr auto DestructorMakesThread = std::string_view { R"((component
  (core type $start (func (param i32)))
  (core module $libc (table (export "t") 1 funcref))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "t" (core table $t))
  (core func $new (canon thread.new-indirect $start (core table $libc "t")))
  (core func $resume-later (canon thread.resume-later))
  (core module $d
    (import "" "t" (table 1 funcref))
    (import "" "new" (func $new (param i32 i32) (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (global $b (mut i32) (i32.const 0))
    (elem (i32.const 0) func $start)
    (func $start (param $c i32) (global.set $b (local.get $c)))
    (func (export "dtor") (param i32) (call $resume-later (call $new (i32.const 0) (i32.const 5))))
    (func (export "read") (result i32) (global.get $b)))
  (core instance $d (instantiate $d (with "" (instance
    (export "t" (table $t)) (export "new" (func $new)) (export "resume-later" (func $resume-later))))))
  (type $r (resource (rep i32) (dtor (core func $d "dtor"))))
  (core func $new-r (canon resource.new $r))
  (core func $drop (canon resource.drop $r))
  (core module $m
    (import "" "new" (func $new (param i32) (result i32)))
    (import "" "drop" (func $drop (param i32)))
    (func (export "f") (result i32) (call $drop (call $new (i32.const 1))) (i32.const 0)))
  (core instance $i (instantiate $m (with "" (instance (export "new" (func $new-r)) (export "drop" (func $drop))))))
  (func (export "f") (result u32) (canon lift (core func $i "f")))
  (func (export "read") (result u32) (canon lift (core func $d "read"))))
)" };

/// DestructorMakesThread, whose thread calls G's async-typed `y` through a synchronous lower instead and
/// stores its result in `$b` (`read`); `y` yields once before it returns 7, so the thread waits in the lower.
constexpr auto DestructorThreadWaitsInSyncLower = std::string_view { R"((component
  (component $G
    (core func $yield (canon thread.yield))
    (core func $task.return (canon task.return (result u32)))
    (core module $m
      (import "" "yield" (func $yield (result i32)))
      (import "" "task.return" (func $task.return (param i32)))
      (func (export "y") (drop (call $yield)) (call $task.return (i32.const 7))))
    (core instance $i (instantiate $m (with "" (instance
      (export "yield" (func $yield)) (export "task.return" (func $task.return))))))
    (func (export "y") async (result u32) (canon lift (core func $i "y") async)))
  (instance $g (instantiate $G))
  (core func $y (canon lower (func $g "y")))
  (core type $start (func (param i32)))
  (core module $libc (table (export "t") 1 funcref))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "t" (core table $t))
  (core func $new (canon thread.new-indirect $start (core table $libc "t")))
  (core func $resume-later (canon thread.resume-later))
  (core module $d
    (import "" "t" (table 1 funcref))
    (import "" "y" (func $y (result i32)))
    (import "" "new" (func $new (param i32 i32) (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (global $b (mut i32) (i32.const 0))
    (elem (i32.const 0) func $start)
    (func $start (param $c i32) (global.set $b (call $y)))
    (func (export "dtor") (param i32) (call $resume-later (call $new (i32.const 0) (i32.const 0))))
    (func (export "read") (result i32) (global.get $b)))
  (core instance $d (instantiate $d (with "" (instance (export "t" (table $t)) (export "y" (func $y))
    (export "new" (func $new)) (export "resume-later" (func $resume-later))))))
  (type $r (resource (rep i32) (dtor (core func $d "dtor"))))
  (core func $new-r (canon resource.new $r))
  (core func $drop (canon resource.drop $r))
  (core module $m
    (import "" "new" (func $new (param i32) (result i32)))
    (import "" "drop" (func $drop (param i32)))
    (func (export "f") (result i32) (call $drop (call $new (i32.const 1))) (i32.const 0)))
  (core instance $i (instantiate $m (with "" (instance (export "new" (func $new-r)) (export "drop" (func $drop))))))
  (func (export "f") (result u32) (canon lift (core func $i "f")))
  (func (export "read") (result u32) (canon lift (core func $d "read"))))
)" };

/// A component whose `f`, lifted without `async` and typed as @p typing says (`async`, or empty for a sync
/// type), makes a thread T2 with its own index as the closure and lets a later tick run it (resume-later),
/// then calls G's async-typed `y` through a synchronous lower; `y` calls G's built-in @p blocking
/// (`thread.yield` or `thread.suspend`) before it returns, so f's thread T1 waits in the lower while T2 runs
/// and calls the built-in @p switching (`thread.suspend-then-…`) with T1's index.
[[nodiscard]] std::string switchesToThreadInSyncLower(std::string_view typing,
                                                      std::string_view switching,
                                                      std::string_view blocking)
{
    return std::string { R"((component
  (component $G
    (core func $block (canon )" }
           + std::string { blocking } + R"())
    (core func $task.return (canon task.return))
    (core module $m
      (import "" "block" (func $block (result i32)))
      (import "" "task.return" (func $task.return))
      (func (export "y") (drop (call $block)) (call $task.return)))
    (core instance $i (instantiate $m (with "" (instance
      (export "block" (func $block)) (export "task.return" (func $task.return))))))
    (func (export "y") async (canon lift (core func $i "y") async)))
  (instance $g (instantiate $G))
  (core func $y (canon lower (func $g "y")))
  (core type $start (func (param i32)))
  (core module $libc (table (export "t") 1 funcref))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "t" (core table $t))
  (core func $index (canon thread.index))
  (core func $new (canon thread.new-indirect $start (core table $libc "t")))
  (core func $resume-later (canon thread.resume-later))
  (core func $switch (canon )"
           + std::string { switching } + R"())
  (core module $m
    (import "" "t" (table 1 funcref))
    (import "" "y" (func $y))
    (import "" "index" (func $index (result i32)))
    (import "" "new" (func $new (param i32 i32) (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (import "" "switch" (func $switch (param i32) (result i32)))
    (elem (i32.const 0) func $start)
    (func $start (param $c i32) (drop (call $switch (local.get $c))))
    (func (export "f") (result i32)
      (call $resume-later (call $new (i32.const 0) (call $index)))
      (call $y)
      (i32.const 0)))
  (core instance $i (instantiate $m (with "" (instance
    (export "t" (table $t))
    (export "y" (func $y))
    (export "index" (func $index))
    (export "new" (func $new))
    (export "resume-later" (func $resume-later))
    (export "switch" (func $switch))))))
  (func (export "f") )"
           + std::string { typing } + R"( (result u32) (canon lift (core func $i "f"))))
)";
}

/// Ticks @p harness's scheduler until no thread is ready, each tick in an invocation of its own, as the
/// embedder's (Task 7's api) does. REQUIREs every tick to succeed.
void tickUntilIdle(Harness& harness)
{
    auto outcome = isoline::component::runtime::TickOutcome::Ran;
    while (outcome == isoline::component::runtime::TickOutcome::Ran)
    {
        auto const ticked = [&] {
            auto const invocation = harness.store->coreStore().openInvocation();
            return harness.store->scheduler().tick();
        }();
        REQUIRE(ticked.has_value());
        outcome = *ticked;
    }
}

} // namespace

/// A component whose core start function sets context slot 0 to 42, reads it back and reads its thread's
/// index, all on the start function's own task: `seen` returns the slot it read, `index` whether
/// `thread.index` answered, and `f`, a later call on a task of its own, its own slot 0.
constexpr auto StartReadsContext = std::string_view { R"((component
  (core func $get (canon context.get i32 0))
  (core func $set (canon context.set i32 0))
  (core func $index (canon thread.index))
  (core module $m
    (import "" "get" (func $get (result i32)))
    (import "" "set" (func $set (param i32)))
    (import "" "index" (func $index (result i32)))
    (global $seen (mut i32) (i32.const 0))
    (global $index (mut i32) (i32.const 0))
    (func $start
      (call $set (i32.const 42))
      (global.set $seen (call $get))
      (global.set $index (i32.add (call $index) (i32.const 1))))
    (start $start)
    (func (export "seen") (result i32) (global.get $seen))
    (func (export "index") (result i32) (global.get $index))
    (func (export "f") (result i32) (call $get)))
  (core instance $i (instantiate $m (with "" (instance
    (export "get" (func $get))
    (export "set" (func $set))
    (export "index" (func $index))))))
  (func (export "seen") (result u32) (canon lift (core func $i "seen")))
  (func (export "index") (result u32) (canon lift (core func $i "index")))
  (func (export "f") (result u32) (canon lift (core func $i "f"))))
)" };

/// A component whose core start function's first built-in calls read its context slots: `seen0` and `seen1`
/// return what it read plus 1 of slot 0 and slot 1, 0 had it not run.
constexpr auto StartReadsFreshContext = std::string_view { R"((component
  (core func $get0 (canon context.get i32 0))
  (core func $get1 (canon context.get i32 1))
  (core module $m
    (import "" "get0" (func $get0 (result i32)))
    (import "" "get1" (func $get1 (result i32)))
    (global $seen0 (mut i32) (i32.const 0))
    (global $seen1 (mut i32) (i32.const 0))
    (func $start
      (global.set $seen0 (i32.add (call $get0) (i32.const 1)))
      (global.set $seen1 (i32.add (call $get1) (i32.const 1))))
    (start $start)
    (func (export "seen0") (result i32) (global.get $seen0))
    (func (export "seen1") (result i32) (global.get $seen1)))
  (core instance $i (instantiate $m (with "" (instance
    (export "get0" (func $get0))
    (export "get1" (func $get1))))))
  (func (export "seen0") (result u32) (canon lift (core func $i "seen0")))
  (func (export "seen1") (result u32) (canon lift (core func $i "seen1"))))
)" };

TEST_CASE("AsyncBuiltins.startFunctionsFirstContextReadIsZero")
{
    // Issue #285: what a start function's thread reads before it wrote anything, in both slots.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(StartReadsFreshContext), threadingOptions(engine) };
    auto const instance = harness.instance();
    CHECK(u32Result(call(*harness.store, instance, "seen0")) == 1);
    CHECK(u32Result(call(*harness.store, instance, "seen1")) == 1);
}

TEST_CASE("AsyncBuiltins.startFunctionHasItsOwnContext")
{
    // A core start function runs as an implicitly sync call into its component instance (the pin's
    // dont-block-start.wast; Wasmtime 51's start_raw enters it as a sync-lifted call, with a GuestThread of
    // its own): its thread-reading built-ins read its own task's thread, whose storage starts [0,0].
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const fibers = GENERATE(FiberPolicy::Static, FiberPolicy::Always);
    auto harness = Harness { componentOfText(StartReadsContext), threadingOptions(engine, fibers) };
    auto const instance = harness.instance();
    CHECK(u32Result(call(*harness.store, instance, "seen")) == 42);
    CHECK(u32Result(call(*harness.store, instance, "index")) != 0);
    CHECK(u32Result(call(*harness.store, instance, "f")) == 0);
}

namespace
{
/// Whether startRunning()'s component imports a host function `probe`.
enum class ProbeImport : uint8_t
{
    No,
    Yes,
};

/// A component whose core start function runs @p body, with the thread built-ins $new (thread.new-indirect
/// over a table whose slot 0 holds $thread, which stores its closure in global $seen), $resume-later and
/// $yield imported (and $probe, a host function without parameters, when @p probe is Yes); `seen` returns
/// the global.
[[nodiscard]] std::string startRunning(std::string_view body, ProbeImport probe = ProbeImport::No)
{
    auto const optional = [&](std::string_view text) {
        return probe == ProbeImport::Yes ? std::string { text } : std::string {};
    };
    return std::string { "(component\n" } + optional(R"(  (import "probe" (func $probe))
  (core func $probe (canon lower (func $probe)))
)") + R"(  (core type $thread (func (param i32)))
  (core module $libc (table (export "t") 1 funcref))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "t" (core table $t))
  (core func $new (canon thread.new-indirect $thread (core table $libc "t")))
  (core func $resume-later (canon thread.resume-later))
  (core func $yield (canon thread.yield))
  (core module $m
    (import "" "t" (table 1 funcref))
    (import "" "new" (func $new (param i32 i32) (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (import "" "yield" (func $yield (result i32)))
)" + optional(R"(    (import "" "probe" (func $probe))
)") + R"(    (global $seen (mut i32) (i32.const -1))
    (elem (i32.const 0) func $thread)
    (func $thread (param $c i32) (global.set $seen (local.get $c)))
    (func $start )"
           + std::string { body } + R"()
    (start $start)
    (func (export "seen") (result i32) (global.get $seen)))
  (core instance $i (instantiate $m (with "" (instance
    (export "t" (table $t))
    (export "new" (func $new))
    (export "resume-later" (func $resume-later))
    (export "yield" (func $yield))
)" + optional(R"(    (export "probe" (func $probe))
)") + R"(  ))))
  (func (export "seen") (result u32) (canon lift (core func $i "seen"))))
)";
}

} // namespace

TEST_CASE("AsyncBuiltins.newIndirectInStartFunction")
{
    // newIndirectInDestructor's twin: the thread joins the start function's task, which resolved once the
    // function returned, so the thread runs on a later tick and ends the task rather than trap
    // TaskUnresolved.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(startRunning(
                                 "(call $resume-later (call $new (i32.const 0) (i32.const 5)))")),
                             threadingOptions(engine) };
    auto const instance = harness.instance();
    CHECK(harness.store->scheduler().liveThreads() == 1);
    tickUntilIdle(harness);
    CHECK(harness.store->state() != StoreState::LockedDown);
    CHECK(harness.store->scheduler().liveThreads() == 0);
    CHECK(harness.store->resources().tasks().size() == 0);
    CHECK(u32Result(call(*harness.store, instance, "seen")) == 5);
}

TEST_CASE("AsyncBuiltins.startFunctionYieldReturnsAtOnce")
{
    // destructorYieldReturnsAtOnce's twin: a yield on the start function's seatless thread returns 0 at once.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness =
        Harness { componentOfText(startRunning("(global.set $seen (i32.add (call $yield) (i32.const 3)))")),
                  threadingOptions(engine) };
    auto const instance = harness.instance();
    CHECK(u32Result(call(*harness.store, instance, "seen")) == 3);
}

TEST_CASE("AsyncBuiltins.threadOutlivesTrappedStartFunction")
{
    // A start function that makes a thread and then traps: the thread and the task it keeps outlive the
    // function's frames, and the lockdown ends both as the instantiation returns (D13), not the store's end.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    // The start function's own probe, called while the thread exists, sees it live (liveThreads() == 1).
    auto liveAtProbe = std::size_t { 0 };
    auto probe = hostFunction([&](ComponentStore& store,
                                  Values const&,
                                  ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
        liveAtProbe = store.scheduler().liveThreads();
        return {};
    });
    auto harness = Harness { componentOfText(startRunning(
                                 "(call $resume-later (call $new (i32.const 0) (i32.const 5))) (call $probe) "
                                 "(unreachable)",
                                 ProbeImport::Yes)),
                             threadingOptions(engine) };
    auto const outcome = harness.instantiate(importsOf({ probe }));
    REQUIRE_FALSE(outcome.has_value());
    REQUIRE(outcome.error().kind == InstantiationFailureKind::Trap);
    CHECK(std::get<Trap>(outcome.error().detail).core == isoline::api::TrapCode::Unreachable);
    CHECK(liveAtProbe == 1);
    CHECK(harness.store->state() == StoreState::LockedDown);
    CHECK(harness.store->scheduler().liveThreads() == 0);
    CHECK(harness.store->resources().tasks().size() == 0);
}

namespace
{
/// A component whose async callback export `y` yields to its loop before it returns; a nested component's
/// start function calls `y` through an `async` lower, so `y`'s parked thread keeps its index in the root's
/// thread table while the root instantiates one more core module, of fields @p last.
[[nodiscard]] std::string instantiatingBesideParkedThread(std::string_view last)
{
    return std::string { R"((component
  (core func $task.return (canon task.return))
  (core module $m
    (import "" "task.return" (func $task.return))
    (func (export "y") (result i32) (i32.const 1))
    (func (export "cb") (param i32 i32 i32) (result i32) (call $task.return) (i32.const 0)))
  (core instance $i (instantiate $m (with "" (instance (export "task.return" (func $task.return))))))
  (func $y async (canon lift (core func $i "y") async (callback (core func $i "cb"))))
  (component $C
    (import "y" (func $y async))
    (core func $lowered (canon lower (func $y) async))
    (core module $m
      (import "" "y" (func $y (result i32)))
      (func $start (drop (call $y)))
      (start $start))
    (core instance (instantiate $m (with "" (instance (export "y" (func $lowered)))))))
  (instance (instantiate $C (with "y" (func $y))))
  (core module $last )" }
           + std::string { last } + R"()
  (core instance (instantiate $last)))
)";
}

} // namespace

TEST_CASE("AsyncBuiltins.startTaskNeedsRoomInTheThreadTable")
{
    // Only a module with a start function calls into the component instance (Wasmtime 51's needs_startup), so
    // only its instantiation needs a thread index; the instance's other threads may have taken the last one.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto options = threadingOptions(engine);
    options.limits.maxThreads = 1;
    SECTION("a module without a start function needs none")
    {
        auto harness = Harness { componentOfText(instantiatingBesideParkedThread("(func)")), options };
        std::ignore = harness.instance();
        CHECK(harness.store->scheduler().liveThreads() == 1);
        tickUntilIdle(harness);
        CHECK(harness.store->scheduler().liveThreads() == 0);
    }
    SECTION("one with a start function traps")
    {
        auto harness =
            Harness { componentOfText(instantiatingBesideParkedThread("(func $start) (start $start)")),
                      options };
        auto const outcome = harness.instantiate();
        REQUIRE_FALSE(outcome.has_value());
        REQUIRE(outcome.error().kind == InstantiationFailureKind::Trap);
        CHECK(std::get<Trap>(outcome.error().detail).code == TrapCode::Threads);
        CHECK(harness.store->state() == StoreState::LockedDown);
    }
}

TEST_CASE("AsyncBuiltins.destructorHasItsOwnContext")
{
    // definitions.py's canon_resource_drop lifts the destructor into a task and thread of its own, whose
    // storage starts [0,0] (Wasmtime 51's GuestThread of the sync call): it reads its own slot 0, and its
    // set leaves the dropping thread's alone, on the caller's stack (Static) or a thread of its own (Always).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const fibers = GENERATE(FiberPolicy::Static, FiberPolicy::Always);
    auto harness = Harness { componentOfText(DestructorReadsContext), threadingOptions(engine, fibers) };
    auto const instance = harness.instance();
    CHECK(u32Result(call(*harness.store, instance, "f")) == 42);
    CHECK(u32Result(call(*harness.store, instance, "seen")) == 0);
}

TEST_CASE("AsyncBuiltins.hostDropRunsTheDestructorOnItsOwnThread")
{
    // The host's drop of a guest own runs the destructor as resource.drop does (api ComponentStore::drop()):
    // on its own thread, so its context built-ins have one to read, off any guest thread.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(DestructorReadsContext), threadingOptions(engine) };
    auto const instance = harness.instance();
    auto const made = call(*harness.store, instance, "make");
    REQUIRE(made.result.has_value());
    REQUIRE(made.values.has_value());
    auto const own = made.values->root(0).resource();
    auto const& types = harness.store->resources().types();
    auto const* const guest = std::get_if<GuestImplementor>(&types[own.type]);
    REQUIRE(guest != nullptr);
    auto const destroyed = harness.store->callGuestDestructor(*guest, guest->componentInstance, own.rep);
    CAPTURE(destroyed.has_value() ? 0U : static_cast<unsigned>(destroyed.error().code));
    CHECK(destroyed.has_value());
    CHECK(u32Result(call(*harness.store, instance, "seen")) == 0);
}

TEST_CASE("AsyncBuiltins.reallocHasItsOwnContext")
{
    // definitions.py's LiftLowerContext.reallocate invokes the realloc as a lifted call, a task and thread of
    // its own: its context.set leaves the slots of the thread it lowers into alone.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const fibers = GENERATE(FiberPolicy::Static, FiberPolicy::Always);
    auto harness = Harness { componentOfText(ReallocSetsContext), threadingOptions(engine, fibers) };
    auto const outcome =
        call(*harness.store, harness.instance(), "f", [](ValueBuilder& args) { args.string("abc"); });
    CHECK(u32Result(outcome) == 0);
}

TEST_CASE("AsyncBuiltins.reallocOfAnInstanceThatReadsNoThreadBeginsNoCall")
{
    // A realloc runs with may_leave cleared, so only context.get/set could see a task and thread of its own:
    // an instance whose code reads no thread (ThreadUse::None) is spared both, and with room for one thread,
    // which f's own call takes, its string still lowers. One that reads its thread (ReallocSetsContext) runs
    // its realloc under a thread of its own, which the full table refuses (Threads).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto options = threadingOptions(engine);
    options.limits.maxThreads = 1;
    auto const lowerAbc = [](ValueBuilder& args) {
        args.string("abc");
    };
    auto spared = Harness { componentOfText(ReallocReadsNoThread), options };
    CHECK(u32Result(call(*spared.store, spared.instance(), "f", lowerAbc)) == 3);
    auto reads = Harness { componentOfText(ReallocSetsContext), options };
    CHECK(trapCodeOf(call(*reads.store, reads.instance(), "f", lowerAbc)) == TrapCode::Threads);
}

TEST_CASE("AsyncBuiltins.reallocOfAnInstanceThatReadsItsThreadFreesItsOwn")
{
    // The realloc of an instance that reads its thread (ThreadUse::Reads) runs under a task and thread of its
    // own (reallocateInTask), and frees both as it returns: the store holds as many live threads and tasks
    // after the call as before it.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(ReallocSetsContext), threadingOptions(engine) };
    auto const instance = harness.instance();
    auto const threadsBefore = harness.store->scheduler().liveThreads();
    auto const tasksBefore = harness.store->resources().tasks().size();
    auto const outcome = call(*harness.store, instance, "f", [](ValueBuilder& args) { args.string("abc"); });
    CHECK(u32Result(outcome) == 0);
    CHECK(harness.store->scheduler().liveThreads() == threadsBefore);
    CHECK(harness.store->resources().tasks().size() == tasksBefore);
}

TEST_CASE("AsyncBuiltins.destructorYieldReturnsAtOnce")
{
    // A destructor's seatless thread has no fiber to suspend: its thread.yield, and a yield-then-promote of a
    // thread that is not ready, return 0 at once (definitions.py's wait_until may, 345-348; Wasmtime 51
    // completes a synchronous task's yield), on the dropper's stack (Static) or its fiber (Always).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const fibers = GENERATE(FiberPolicy::Static, FiberPolicy::Always);
    auto harness = Harness { componentOfText(DestructorYields), threadingOptions(engine, fibers) };
    auto const instance = harness.instance();
    auto const outcome = call(*harness.store, instance, "f");
    CAPTURE(outcome.result.has_value() ? 0U : static_cast<unsigned>(trapCodeOf(outcome)));
    CHECK(u32Result(outcome) == 0);
    CHECK(u32Result(call(*harness.store, instance, "seen")) == 5);
    CHECK(harness.store->scheduler().liveThreads() == 0);
}

TEST_CASE("AsyncBuiltins.foreignDestructorHasItsImplementorsThread")
{
    // B's destructor, dropped from the root, runs under a thread of B's (canon_resource_drop lifts it in the
    // implementor's instance): registered in B's thread table, with context slots of its own, so it reads 0,
    // not the root's 42, and its set leaves the root's slot alone.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const fibers = GENERATE(FiberPolicy::Static, FiberPolicy::Always);
    /// What `probe` saw of the thread that called it.
    struct Probe
    {
        uint32_t instance = 0;     ///< Its task's instance.
        bool isRegistered = false; ///< Whether that instance's thread table holds it at its index.
    };
    auto probes = std::vector<Probe> {};
    auto probe = hostFunction([&](ComponentStore& store,
                                  Values const&,
                                  ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
        auto const* const thread = store.currentThread();
        if (thread == nullptr || !thread->index())
            return std::unexpected { embedderFailure() };
        auto const instance = thread->task().instance();
        probes.push_back(
            Probe { .instance = instance,
                    .isRegistered = store.instanceState(instance).threads.at(*thread->index()) == thread });
        return {};
    });
    auto harness =
        Harness { componentOfText(ForeignDestructorReadsContext), threadingOptions(engine, fibers) };
    auto const root = harness.instance(importsOf({ probe }));
    CHECK(u32Result(call(*harness.store, root, "f")) == 42);
    CHECK(u32Result(call(*harness.store, root, "seen")) == 0);
    REQUIRE(probes.size() == 2);
    // The first probe is B's `make`'s, whose task is B's own.
    CHECK(probes[0].instance != root);
    CHECK(probes[1].instance == probes[0].instance);
    CHECK(probes[0].isRegistered);
    CHECK(probes[1].isRegistered);
}

TEST_CASE("AsyncBuiltins.contextIsPerThread")
{
    // definitions.py's canon_context_get/set: the slots are the current thread's (Thread.storage), so two
    // threads of one task each read their own, whichever's the core store was given last.
    using isoline::runtime::ContextSlotAccess;
    using isoline::runtime::ContextSlotDirection;
    using isoline::runtime::ContextSlotWidth;
    auto harness = SchedulerHarness {};
    auto allocator = isoline::runtime::HeapMemoryAllocator {};
    auto store = isoline::runtime::Store { isoline::runtime::StoreLimits {},
                                           isoline::runtime::StoreServices { .allocator = allocator } };
    auto& task = harness.tasks().begin(0, TaskExclusivity::Shared);
    auto const idle = [](isoline::component::runtime::Thread&) -> std::expected<void, CallError> {
        return {};
    };
    auto first = harness.scheduler().createThread(task, idle);
    auto second = harness.scheduler().createThread(task, idle);
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    auto const accessOf = [](ContextSlotDirection direction, uint8_t slot) {
        return ContextSlotAccess { .direction = direction, .width = ContextSlotWidth::Bits32, .slot = slot };
    };
    auto const set = [&](uint8_t slot, uint32_t value) {
        auto const argument =
            std::array { isoline::runtime::Value { isoline::runtime::I32 { .bits = value } } };
        isoline::runtime::callContextSlot(store, accessOf(ContextSlotDirection::Set, slot), argument, {});
    };
    auto const get = [&](uint8_t slot) {
        auto result = std::array<isoline::runtime::Value, 1> {};
        isoline::runtime::callContextSlot(store, accessOf(ContextSlotDirection::Get, slot), {}, result);
        return std::get<isoline::runtime::I32>(result[0]).bits;
    };

    store.setContextSlots(first->get().storage().data());
    set(0, 7);
    store.setContextSlots(second->get().storage().data());
    set(0, 9);
    set(1, 11);
    CHECK(get(0) == 9U);
    CHECK(get(1) == 11U);
    store.setContextSlots(first->get().storage().data());
    CHECK(get(0) == 7U);
    CHECK(get(1) == 0U);
}

TEST_CASE("AsyncBuiltins.contextIsPerGuestThread")
{
    // context.get/set from guest code: f's thread and the thread it makes each read their own slots, the
    // new one's starting at 0, across a switch and back.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(ThreadsReadTheirOwnContext), threadingOptions(engine) };
    CHECK(u32Result(call(*harness.store, harness.instance(), "f")) == (7U << 8U));
    CHECK(harness.store->scheduler().liveThreads() == 0);
}

namespace
{

/// How guest code reaches `context.get` and `context.set`.
struct ContextRoute
{
    std::string_view name; ///< Its name, for a failure's message.
    std::string_view set;  ///< Sets the slot to local $n.
    std::string_view get;  ///< Reads the slot: an i32.
};

/// Every way a guest calls a function it imports.
constexpr auto ContextRoutes = std::to_array<ContextRoute>({
    { .name = "call", .set = "(call $set (local.get $n))", .get = "(call $get)" },
    { .name = "call_indirect",
      .set = "(call_indirect (type $setter) (local.get $n) (i32.const 1))",
      .get = "(call_indirect (type $getter) (i32.const 0))" },
    { .name = "call_ref",
      .set = "(call_ref $setter (local.get $n) (ref.func $set))",
      .get = "(call_ref $getter (ref.func $get))" },
    { .name = "return_call", .set = "(call $tail-set (local.get $n))", .get = "(call $tail-get)" },
    { .name = "return_call_indirect",
      .set = "(call $tail-set-indirect (local.get $n))",
      .get = "(call $tail-get-indirect)" },
    { .name = "return_call_ref",
      .set = "(call $tail-set-ref (local.get $n))",
      .get = "(call $tail-get-ref)" },
});

/// The same guest code with the calls of the built-ins removed: a global in place of the slot, its frames of
/// the same static cost.
constexpr auto WithoutContextCalls =
    ContextRoute { .name = "none", .set = "(global.set $slot (local.get $n))", .get = "(global.get $slot)" };

/// WithoutContextCalls through two functions of the module's own, as the tail-calling routes go.
constexpr auto WithoutContextCallsInTails =
    ContextRoute { .name = "none", .set = "(call $plain-set (local.get $n))", .get = "(call $plain-get)" };

/// The rounds of contextRounds()'s `f`.
constexpr auto ContextRounds = uint32_t { 100 };

/// A component whose `f` sets slot 0 to each of 0 to ContextRounds - 1 by @p route, reads it back after each,
/// and returns the sum of what it read; and whose `deep` recurses its argument deep, sets slot 0 to 0 there
/// by @p route and returns 5 plus what it reads. `get` is `context.get` itself, lifted.
[[nodiscard]] std::string contextRounds(ContextRoute const& route)
{
    auto text = std::string { R"((component
  (core func $get (canon context.get i32 0))
  (core func $set (canon context.set i32 0))
  (core module $m
    (type $getter (func (result i32)))
    (type $setter (func (param i32)))
    (import "" "get" (func $get (type $getter)))
    (import "" "set" (func $set (type $setter)))
    (table 2 funcref)
    (elem (i32.const 0) func $get $set)
    (global $slot (mut i32) (i32.const 0))
    (func $tail-get (result i32) (return_call $get))
    (func $tail-set (param i32) (return_call $set (local.get 0)))
    (func $tail-get-indirect (result i32) (return_call_indirect (type $getter) (i32.const 0)))
    (func $tail-set-indirect (param i32)
      (return_call_indirect (type $setter) (local.get 0) (i32.const 1)))
    (func $tail-get-ref (result i32) (return_call_ref $getter (ref.func $get)))
    (func $tail-set-ref (param i32) (return_call_ref $setter (local.get 0) (ref.func $set)))
    (func $plain-get (result i32) (global.get $slot))
    (func $plain-set (param i32) (global.set $slot (local.get 0)))
    (func (export "f") (result i32) (local $n i32) (local $sum i32)
      (loop $again
        SET
        (local.set $sum (i32.add (local.get $sum) GET))
        (br_if $again (i32.lt_u (local.tee $n (i32.add (local.get $n) (i32.const 1))) (i32.const ROUNDS))))
      (local.get $sum))
    (func $deep (export "deep") (param $left i32) (result i32) (local $n i32)
      (if (local.get $left)
        (then (return (call $deep (i32.sub (local.get $left) (i32.const 1))))))
      SET
      (i32.add (i32.const 5) GET)))
  (core instance $i (instantiate $m (with "" (instance (export "get" (func $get)) (export "set" (func $set))))))
  (func (export "f") (result u32) (canon lift (core func $i "f")))
  (func (export "deep") (param "left" u32) (result u32) (canon lift (core func $i "deep")))
  (func (export "get") (result u32) (canon lift (core func $get))))
)" };
    auto const rounds = std::to_string(ContextRounds);
    for (auto const& [name, value]: std::to_array<std::pair<std::string_view, std::string_view>>(
             { { "SET", route.set }, { "GET", route.get }, { "ROUNDS", rounds } }))
        for (auto at = text.find(name); at != std::string::npos; at = text.find(name, at + value.size()))
            text.replace(at, name.size(), value);
    return text;
}

/// What a core call ended with, and the steps it took.
struct CoreOutcome
{
    std::expected<uint32_t, isoline::api::TrapCode> result; ///< Its i32, or its trap.
    uint64_t steps = 0;                                     ///< Its steps.
};

/// Calls the core function of the export @p name of @p harness's component instance @p instance with
/// @p args, under a task and thread of its own, on a budget of @p steps.
[[nodiscard]] CoreOutcome coreCallWithin(Harness& harness,
                                         uint32_t instance,
                                         std::string_view name,
                                         std::vector<isoline::api::Value> const& args,
                                         uint64_t steps)
{
    auto& store = *harness.store;
    auto& core = store.coreStore();
    auto& runtime = isoline::api::testing::RuntimeAccess::runtimeOf(core);
    auto const& function = liftedExport(store, instance, name).core;
    auto const task =
        TaskInProgress::begin(store.resources().tasks(), store.scheduler(), store.instanceState(instance));
    REQUIRE(task.has_value());
    auto const invocation = core.openInvocation();
    auto const budget = isoline::runtime::StepBudgetScope { runtime, steps };
    auto const before = core.used(isoline::api::Limit::Steps);
    auto results = std::array<isoline::api::Value, 1> {};
    auto const called = core.call(function, args, results);
    auto const taken = core.used(isoline::api::Limit::Steps) - before;
    if (called)
        return CoreOutcome { .result = std::get<isoline::api::I32>(results[0]).bits, .steps = taken };
    auto const* const trap = std::get_if<isoline::api::Trap>(&called.error().detail);
    REQUIRE(trap != nullptr);
    return CoreOutcome { .result = std::unexpected { trap->code }, .steps = taken };
}

/// More steps than any call here takes.
constexpr auto ManySteps = uint64_t { 1'000'000 };

} // namespace

TEST_CASE("AsyncBuiltins.contextSlotsCostNoStep")
{
    // context.get and context.set take no step in any engine, however the guest reaches them: the code that
    // calls them takes the steps of the same code without the calls, and traps at every lower limit.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(enginesWithCompiled()));
    auto const route = GENERATE(from_range(ContextRoutes));
    CAPTURE(engine, route.name);
    auto const& without =
        route.name.starts_with("return_") ? WithoutContextCallsInTails : WithoutContextCalls;
    auto plain = Harness { componentOfText(contextRounds(without)),
                           threadingOptions(isoline::api::ExecutionEngine::Reference) };
    auto const oracle = coreCallWithin(plain, plain.instance(), "f", {}, ManySteps);
    auto const sum = ContextRounds * (ContextRounds - 1) / 2;
    REQUIRE(oracle.result == sum);
    REQUIRE(oracle.steps >= ContextRounds);

    auto harness = Harness { componentOfText(contextRounds(route)), threadingOptions(engine) };
    auto const instance = harness.instance();
    auto const unlimited = coreCallWithin(harness, instance, "f", {}, ManySteps);
    CHECK(unlimited.result == sum);
    CHECK(unlimited.steps == oracle.steps);
    for (auto const limit: std::views::iota(uint64_t { 0 }, oracle.steps + 1))
    {
        CAPTURE(limit);
        auto const outcome = coreCallWithin(harness, instance, "f", {}, limit);
        CHECK(outcome.steps == limit);
        if (limit < oracle.steps)
            CHECK(outcome.result == std::unexpected { isoline::api::TrapCode::StepLimitExceeded });
        else
            CHECK(outcome.result == sum);
    }
}

namespace
{

/// A component of the context type @p type whose `mixed` sets each slot by a direct call and through a table,
/// in both orders, reads it by the other way and by its own, and returns in how many of those it read another
/// value than was set. The values differ in both halves of a slot. Its functions of code index 0 to 3 are the
/// direct set and get of slot 0, then the same through the table.
[[nodiscard]] std::string mixedContextRoutes(std::string_view type)
{
    auto text = std::string { R"((component
  (core func $get0 (canon context.get TYPE 0))
  (core func $set0 (canon context.set TYPE 0))
  (core func $get1 (canon context.get TYPE 1))
  (core func $set1 (canon context.set TYPE 1))
  (core module $m
    (type $getter (func (result TYPE)))
    (type $setter (func (param TYPE)))
    (import "" "get0" (func $get0 (type $getter)))
    (import "" "set0" (func $set0 (type $setter)))
    (import "" "get1" (func $get1 (type $getter)))
    (import "" "set1" (func $set1 (type $setter)))
    (table 4 funcref)
    (elem (i32.const 0) func $get0 $set0 $get1 $set1)
    (global $wrong (mut i32) (i32.const 0))
    (func (type $setter) (call $set0 (local.get 0)))
    (func (type $getter) (call $get0))
    (func (type $setter) (call_indirect (type $setter) (local.get 0) (i32.const 1)))
    (func (type $getter) (call_indirect (type $getter) (i32.const 0)))
    (func $expect (param $value TYPE) (param $read TYPE)
      (global.set $wrong (i32.add (global.get $wrong) (TYPE.ne (local.get $value) (local.get $read)))))
    (func (export "mixed") (result i32)
      (call $set0 (TYPE.const FIRST))
      (call $set1 (TYPE.const SECOND))
      (call $expect (TYPE.const FIRST) (call_indirect (type $getter) (i32.const 0)))
      (call $expect (TYPE.const SECOND) (call_indirect (type $getter) (i32.const 2)))
      (call $expect (TYPE.const FIRST) (call $get0))
      (call_indirect (type $setter) (TYPE.const SECOND) (i32.const 1))
      (call_indirect (type $setter) (TYPE.const -1) (i32.const 3))
      (call $expect (TYPE.const SECOND) (call $get0))
      (call $expect (TYPE.const -1) (call $get1))
      (call $expect (TYPE.const SECOND) (call_indirect (type $getter) (i32.const 0)))
      (call $set0 (TYPE.const -1))
      (call $expect (TYPE.const -1) (call_indirect (type $getter) (i32.const 0)))
      (call $expect (TYPE.const -1) (call $get1))
      (global.get $wrong)))
  (core instance $i (instantiate $m (with "" (instance
    (export "get0" (func $get0)) (export "set0" (func $set0))
    (export "get1" (func $get1)) (export "set1" (func $set1))))))
  (func (export "mixed") (result u32) (canon lift (core func $i "mixed"))))
)" };
    auto const isWide = type == "i64";
    auto const values = std::to_array<std::pair<std::string_view, std::string_view>>(
        { { "TYPE", type },
          { "FIRST", isWide ? "0x1_8000_0007" : "0x8000_0007" },
          { "SECOND", isWide ? "0x2_8000_0007" : "7" } });
    for (auto const& [name, value]: values)
        for (auto at = text.find(name); at != std::string::npos; at = text.find(name, at + value.size()))
            text.replace(at, name.size(), value);
    return text;
}

} // namespace

TEST_CASE("AsyncBuiltins.inlineAndHostPathsShareTheSlots")
{
    // On the compiled engine a direct call of a context built-in is a load or a store, one through a table
    // the host-call path: either reads what the other set, whole, on the host's stack and on a fiber.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(enginesWithCompiled()));
    auto const fibers = GENERATE(FiberPolicy::Static, FiberPolicy::Always);
    auto const type = GENERATE(std::string_view { "i32" }, std::string_view { "i64" });
    CAPTURE(engine, fibers, type);
    auto options = threadingOptions(engine, fibers);
    options.features = options.features.with(isoline::component::ComponentFeature::Memory64);
    auto harness = Harness { componentOfText(mixedContextRoutes(type)), options };
    if (engine == isoline::api::ExecutionEngine::Compiled)
    {
        auto const& module = harness.component->coreModules()[0];
        CHECK(compiledCallsIn(module, 0) == 0);
        CHECK(compiledCallsIn(module, 1) == 0);
        CHECK(compiledCallsIn(module, 2) == 1);
        CHECK(compiledCallsIn(module, 3) == 1);
    }
    CHECK(u32Result(call(*harness.store, harness.instance(), "mixed")) == 0);
}

TEST_CASE("AsyncBuiltins.contextSlotCalledByTheHostCostsNoStep")
{
    // The embedder's own entry into a built-in: one lifted as it is.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(enginesWithCompiled()));
    CAPTURE(engine);
    auto harness =
        Harness { componentOfText(contextRounds(ContextRoutes.front())), threadingOptions(engine) };
    auto const instance = harness.instance();
    auto const outcome = coreCallWithin(harness, instance, "get", {}, 0);
    CHECK(outcome.result == 0U);
    CHECK(outcome.steps == 0);
    CHECK(u32Result(call(*harness.store, instance, "get")) == 0);
}

TEST_CASE("AsyncBuiltins.contextSlotsAreNoPoll")
{
    // A poll observer sees neither built-in, and still every poll of the code around them.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(enginesWithCompiled()));
    CAPTURE(engine);
    auto polls = isoline::runtime::testing::PollCounter {};
    auto options = threadingOptions(engine);
    options.observer = &polls;
    auto harness = Harness { componentOfText(contextRounds(ContextRoutes.front())), options };
    auto const instance = harness.instance();
    auto const entriesBefore = polls.count(isoline::runtime::PollSite::FunctionEntry);
    auto const returnsBefore = polls.count(isoline::runtime::PollSite::HostReturn);
    auto const edgesBefore = polls.count(isoline::runtime::PollSite::LoopBackEdge);
    REQUIRE(coreCallWithin(harness, instance, "f", {}, ManySteps).result.has_value());
    CHECK(polls.count(isoline::runtime::PollSite::FunctionEntry) == entriesBefore + 1); // f's own
    CHECK(polls.count(isoline::runtime::PollSite::HostReturn) == returnsBefore);
    CHECK(polls.count(isoline::runtime::PollSite::LoopBackEdge) == edgesBefore + ContextRounds - 1);
}

TEST_CASE("AsyncBuiltins.contextSlotsNeedNoFrame")
{
    // At the deepest call maxCallDepth permits, with exactly the stack values its frames take left, an access
    // succeeds: it charges no frame. The tail-calling routes need a frame of the module's own and are left
    // out.
    isoline::fiber::testing::requireFiberBackends();
    constexpr auto Depth = uint32_t { 4 };
    auto const args = std::vector<isoline::api::Value> { isoline::api::I32 { Depth } };
    auto const deepWithin = [&](ContextRoute const& route,
                                isoline::api::ExecutionEngine engine,
                                uint64_t stackValues,
                                uint32_t callDepth) {
        auto options = threadingOptions(engine);
        options.storeLimits.maxCallDepth = callDepth;
        options.storeLimits.maxStackValues = stackValues;
        auto harness = Harness { componentOfText(contextRounds(route)), options };
        return coreCallWithin(harness, harness.instance(), "deep", args, ManySteps).result;
    };
    // The least the frames need, measured without the built-ins.
    auto const reference = isoline::api::ExecutionEngine::Reference;
    auto const candidates = std::views::iota(uint64_t { 1 }, uint64_t { 200 });
    auto const least = std::ranges::find_if(candidates, [&](uint64_t values) {
        return deepWithin(WithoutContextCalls, reference, values, Depth + 1).has_value();
    });
    REQUIRE(least != candidates.end());

    auto const engine = GENERATE(from_range(enginesWithCompiled()));
    CAPTURE(engine, *least);
    for (auto const& route: ContextRoutes | std::views::filter([](ContextRoute const& each) {
                                return !each.name.starts_with("return_");
                            }))
    {
        CAPTURE(route.name);
        CHECK(deepWithin(route, engine, *least, Depth + 1) == 5U);
        CHECK(deepWithin(route, engine, *least, Depth)
              == std::unexpected { isoline::api::TrapCode::CallStackExhausted });
        CHECK(deepWithin(route, engine, *least - 1, Depth + 1)
              == std::unexpected { isoline::api::TrapCode::CallStackExhausted });
    }
}

namespace
{

/// A component whose `f` sets its thread's context slot 0 to 42, calls G's `text`, whose string its `realloc`
/// lowers, reads the slot, drops an own whose destructor runs, reads the slot again, and returns the first
/// reading << 8 | the second. The realloc sets its own thread's slot 0 to 99 and the destructor its own's to
/// 98, each counting its runs, which `runs` returns: the reallocs << 8 | the destructors.
constexpr auto ReallocAndDestructorSetContext = std::string_view { R"((component
  (component $G
    (core module $m
      (memory (export "mem") 1)
      (data (i32.const 16) "\18\00\00\00\03\00\00\00abc")
      (func (export "text") (result i32) (i32.const 16)))
    (core instance $i (instantiate $m))
    (func (export "text") (result string) (canon lift (core func $i "text") (memory (core memory $i "mem")))))
  (instance $g (instantiate $G))
  (core func $get (canon context.get i32 0))
  (core func $set (canon context.set i32 0))
  (core module $inner
    (import "" "set" (func $set (param i32)))
    (memory (export "mem") 1)
    (global $runs (mut i32) (i32.const 0))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32)
      (call $set (i32.const 99))
      (global.set $runs (i32.add (global.get $runs) (i32.const 256)))
      (i32.const 64))
    (func (export "dtor") (param i32)
      (call $set (i32.const 98))
      (global.set $runs (i32.add (global.get $runs) (i32.const 1))))
    (func (export "runs") (result i32) (global.get $runs)))
  (core instance $inner (instantiate $inner (with "" (instance (export "set" (func $set))))))
  (alias core export $inner "mem" (core memory $mem))
  (alias core export $inner "realloc" (core func $realloc))
  (type $r (resource (rep i32) (dtor (core func $inner "dtor"))))
  (core func $new (canon resource.new $r))
  (core func $drop (canon resource.drop $r))
  (core func $text (canon lower (func $g "text") (memory $mem) (realloc $realloc)))
  (core module $m
    (import "" "get" (func $get (result i32)))
    (import "" "set" (func $set (param i32)))
    (import "" "new" (func $new (param i32) (result i32)))
    (import "" "drop" (func $drop (param i32)))
    (import "" "text" (func $text (param i32)))
    (func (export "f") (result i32) (local $first i32)
      (call $set (i32.const 42))
      (call $text (i32.const 0))
      (local.set $first (call $get))
      (call $drop (call $new (i32.const 1)))
      (i32.or (i32.shl (local.get $first) (i32.const 8)) (call $get))))
  (core instance $i (instantiate $m (with "" (instance
    (export "get" (func $get)) (export "set" (func $set)) (export "new" (func $new))
    (export "drop" (func $drop)) (export "text" (func $text))))))
  (func (export "f") (result u32) (canon lift (core func $i "f")))
  (func (export "runs") (result u32) (canon lift (core func $inner "runs"))))
)" };

} // namespace

TEST_CASE("AsyncBuiltins.reallocAndDestructorKeepTheCallersSlots")
{
    // Both run on their caller's stack, nested in its call, under threads of their own: what they set is
    // gone with them, and the caller goes on with its own slots.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(enginesWithCompiled()));
    auto const fibers = GENERATE(FiberPolicy::Static, FiberPolicy::Always);
    CAPTURE(engine);
    auto harness =
        Harness { componentOfText(ReallocAndDestructorSetContext), threadingOptions(engine, fibers) };
    auto const instance = harness.instance();
    CHECK(u32Result(call(*harness.store, instance, "f")) == ((42U << 8U) | 42U));
    CHECK(u32Result(call(*harness.store, instance, "runs")) == ((1U << 8U) | 1U));
}

TEST_CASE("AsyncBuiltins.newIndirectInDestructor")
{
    // definitions.py's canon_thread_new_indirect adds the thread to the current task, a destructor's too:
    // its task outlives the destructor's call while the thread lives, and the thread runs on a later tick.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(DestructorMakesThread), threadingOptions(engine) };
    auto const instance = harness.instance();
    auto const outcome = call(*harness.store, instance, "f");
    CAPTURE(outcome.result.has_value() ? 0U : static_cast<unsigned>(trapCodeOf(outcome)));
    CHECK(u32Result(outcome) == 0);
    tickUntilIdle(harness);
    CHECK(harness.store->scheduler().liveThreads() == 0);
    CHECK(harness.store->resources().tasks().size() == 0);
    CHECK(u32Result(call(*harness.store, instance, "read")) == 5);
}

TEST_CASE("AsyncBuiltins.destructorThreadWaitsInSyncLower")
{
    // #262 item 4: a thread a destructor's thread.new-indirect made runs on a fiber of its own, and its sync
    // lower of an async-typed callee that yields waits for it there, as any thread does (definitions.py's
    // canon_lower: wait_until has no destructor clause); it does not trap BlockSync, as the destructor's own
    // seatless thread would.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(DestructorThreadWaitsInSyncLower), threadingOptions(engine) };
    auto const instance = harness.instance();
    auto const outcome = call(*harness.store, instance, "f");
    CAPTURE(outcome.result.has_value() ? 0U : static_cast<unsigned>(trapCodeOf(outcome)));
    CHECK(u32Result(outcome) == 0);
    tickUntilIdle(harness);
    CHECK(harness.store->state() != StoreState::LockedDown);
    CHECK(harness.store->scheduler().liveThreads() == 0);
    CHECK(u32Result(call(*harness.store, instance, "read")) == 7);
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

TEST_CASE("AsyncBuiltins.taskWhoseCallerLeftTraps")
{
    // A task whose caller went (D15) runs on, with nobody to take arguments from, to resolve to or to tell of
    // its cancellation: each traps, and the task stays as it was.
    auto host = FakeBuiltinHost {};
    REQUIRE(host.resources().instances().add() == 0);
    auto lifted = AsyncFunction {};
    auto caller = UnreachedCaller {};
    auto& task = host.resources().tasks().begin(0, TaskExclusivity::Exclusive, caller, lifted.function());
    task.detachCaller();
    auto const started = task.start();
    REQUIRE_FALSE(started.has_value());
    CHECK(trapCodeOf(started.error()) == TrapCode::CannotEnter);
    CHECK(task.state() == isoline::component::runtime::Task::State::Initial);

    task.markStarted();
    auto const arena = isoline::component::types::TypeArena { isoline::component::ComponentLimits {} };
    auto none =
        isoline::component::canonical::ValueBuilder {
            arena, {}, std::make_shared<isoline::component::canonical::LiveBytesBudget>(1024)
        }
            .finish();
    REQUIRE(none.has_value());
    CHECK(trapCodeOf(task.returnResult(PassedValues::withoutOwns(std::move(*none))).error())
          == TrapCode::CannotEnter);

    task.markPendingCancel();
    REQUIRE(task.deliverPendingCancel() == isoline::component::runtime::CancelDelivery::Delivered);
    // The task's own state first: a borrow it was lent is still out.
    task.borrowCount = 1;
    CHECK(trapCodeOf(task.cancel().error()) == TrapCode::BorrowOutstanding);
    task.borrowCount = 0;
    CHECK(trapCodeOf(task.cancel().error()) == TrapCode::CannotEnter);
    CHECK(task.state() != isoline::component::runtime::Task::State::Resolved);
    host.resources().tasks().end(task.id());
}

namespace
{
/// The trap an outcome carries; nothing when it succeeded.
template <typename T, typename E>
[[nodiscard]] std::optional<TrapCode> trapOfOutcome(std::expected<T, E> const& outcome)
{
    if (outcome)
        return std::nullopt;
    return trapCodeOf(CallError { outcome.error() });
}

/// One built-in that checks may_leave first, called on an instance that may not leave.
struct MayLeaveRow
{
    std::string_view name; ///< The built-in.
    /// Calls it for the instance of the binding.
    std::optional<TrapCode> (*call)(isoline::component::runtime::ComponentStore& store,
                                    BuiltinBinding const& binding);
};

using isoline::component::runtime::Switch;

/// Every built-in of this file that traps while its instance may not leave, but task.cancel
/// (taskCancelNotDelivered).
constexpr auto MayLeaveRows = std::to_array<MayLeaveRow>({
    { "task.return",
      [](auto& /*store*/, auto const& binding) { return trapOfOutcome(taskReturn(binding, {})); } },
    { "subtask.cancel",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::subtaskCancel(
              store, binding.instance, isoline::component::canonical::AsyncOption::Async, 1));
      } },
    { "subtask.drop",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::subtaskDrop(store, binding.instance, 1));
      } },
    { "waitable-set.new",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::waitableSetNew(store, binding.instance));
      } },
    { "waitable-set.wait",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::waitableSetWait(store, binding, 1, 0));
      } },
    { "waitable-set.poll",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::waitableSetPoll(store, binding, 1, 0));
      } },
    { "waitable-set.drop",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::waitableSetDrop(store, binding.instance, 1));
      } },
    { "waitable.join",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::waitableJoin(store, binding.instance, 1, 0));
      } },
    { "thread.index",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::threadIndex(store, binding.instance));
      } },
    { "thread.new-indirect",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::threadNewIndirect(store, binding, 0, 0));
      } },
    { "thread.resume-later",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::threadResumeLater(store, binding.instance, 1));
      } },
    { "thread.suspend",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::threadSwitch(
              store, binding.instance, Switch::Suspend, std::nullopt));
      } },
    { "thread.yield",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::threadSwitch(
              store, binding.instance, Switch::Yield, std::nullopt));
      } },
    { "thread.suspend-then-resume",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::threadSwitch(
              store, binding.instance, Switch::SuspendThenResume, 1U));
      } },
    { "thread.yield-then-resume",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::threadSwitch(
              store, binding.instance, Switch::YieldThenResume, 1U));
      } },
    { "thread.suspend-then-promote",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::threadSwitch(
              store, binding.instance, Switch::SuspendThenPromote, 1U));
      } },
    { "thread.yield-then-promote",
      [](auto& store, auto const& binding) {
          return trapOfOutcome(isoline::component::runtime::threadSwitch(
              store, binding.instance, Switch::YieldThenPromote, 1U));
      } },
});
} // namespace

TEST_CASE("AsyncBuiltins.mayLeaveTrapsFirst")
{
    // definitions.py: each of these built-ins begins with trap_if(not task.inst.may_leave), so on an instance
    // that may not leave it traps CannotLeave before it reads a handle, a thread or memory.
    auto harness = Harness { componentOfText("(component)") };
    auto& store = *harness.store;
    auto const instance = store.resources().instances().add();
    store.resources().instances()[instance].mayLeave = MayLeave::No;
    auto const binding = BuiltinBinding { .host = store, .instance = instance };
    auto const& row = GENERATE(from_range(MayLeaveRows));
    CAPTURE(row.name);
    CHECK(row.call(store, binding) == TrapCode::CannotLeave);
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
        Harness { componentOfText(syncLiftCallingTaskReturn(asyncness)), asyncOptions(engine, fibers) };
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
    // Each built-in that takes a set traps on a handle the table does not hold.
    for (auto const* const body:
         { "(call $wait (i32.const 9) (i32.const 8))",
           "(call $poll (i32.const 9) (i32.const 8))",
           "(call $join (i32.shr_u (call $w) (i32.const 4)) (i32.const 9)) (i32.const 0)",
           "(call $cancel (i32.const 9))" })
    {
        CAPTURE(body);
        CHECK(trapCodeOf(callRootCallingG(body, engine)) == TrapCode::UnknownHandle);
    }
    CHECK(trapCodeOf(callRootCallingG("(call $join (call $set-new) (i32.const 0)) (i32.const 0)", engine))
          == TrapCode::WrongHandleType);
}

TEST_CASE("AsyncBuiltins.waitableSetNewWithoutRoomMakesNothing")
{
    // A set is charged to the live bytes and takes a handle: without room for either the built-in traps, and
    // keeps no set.
    isoline::fiber::testing::requireFiberBackends();
    auto options = asyncOptions(isoline::api::ExecutionEngine::Reference);
    options.limits.maxHandles = 8;
    auto harness = Harness { componentOfText("(component)"), options };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto& budget = *store.liveBytes();
    auto const taken = budget.available();
    REQUIRE(budget.charge(taken).has_value());
    auto const uncharged = isoline::component::runtime::waitableSetNew(store, instance);
    budget.release(taken);
    REQUIRE_FALSE(uncharged.has_value());
    CHECK(uncharged.error().code == TrapCode::LiveValueBytes);
    CHECK(store.waitables().sets() == 0);

    auto refused = std::optional<TrapCode> {};
    auto made = std::size_t { 0 };
    for ([[maybe_unused]] auto const attempt: std::views::iota(0, 16))
    {
        auto const set = isoline::component::runtime::waitableSetNew(store, instance);
        if (!set)
        {
            refused = set.error().code;
            break;
        }
        ++made;
    }
    CHECK(refused == TrapCode::Handles);
    CHECK(store.waitables().sets() == made);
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
    // G's backpressure with no fiber (#246: staged, or parked at the callback loop's Entering stop), is
    // resolved at once, on the canceller's stack: the subtask reads CANCELLED_BEFORE_STARTED (3),
    // synchronously or not, and its resolution is delivered (it drops).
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

TEST_CASE("AsyncBuiltins.cancelStagedCallTakesItsEvent")
{
    // definitions.py's canon_subtask_cancel of a call waiting to enter (#246): the cancellation resolves it
    // while the cancel runs, so the cancel, sync or async, never answers BLOCKED but takes the subtask's
    // event itself and returns its state, CANCELLED_BEFORE_STARTED (3). No event is left for a set the
    // subtask joins afterwards (EVENT_NONE, 0), and its resolution is delivered (it drops).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const callee = GENERATE(std::string_view { "$g" }, std::string_view { "$s" });
    auto const cancel = GENERATE(std::string_view { "$cancel" }, std::string_view { "$cancel-async" });
    CAPTURE(callee, cancel);
    auto const outcome = callRootCallingG(std::string { R"(
      (call $block)
      (local.set $h (i32.shr_u (call )" } + std::string { callee }
                                              + R"() (i32.const 4)))
      (i32.store (i32.const 64) (i32.shl (call )"
                                              + std::string { cancel } + R"( (local.get $h)) (i32.const 8)))
      (local.set $s (call $set-new))
      (call $join (local.get $h) (local.get $s))
      (i32.store (i32.const 64) (i32.or (i32.load (i32.const 64)) (call $poll (local.get $s) (i32.const 0))))
      (call $subtask-drop (local.get $h))
      (i32.load (i32.const 64)))",
                                          engine);
    CHECK(u32Result(outcome) == 0x300U);
}

TEST_CASE("AsyncBuiltins.cancelStagedCallTwiceTraps")
{
    // definitions.py's canon_subtask_cancel: trap_if(subtask.resolve_delivered()). The first cancel of a call
    // waiting to enter delivered its resolution (#246), so a second, sync or async, traps.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const callee = GENERATE(std::string_view { "$g" }, std::string_view { "$s" });
    auto const first = GENERATE(std::string_view { "$cancel" }, std::string_view { "$cancel-async" });
    auto const second = GENERATE(std::string_view { "$cancel" }, std::string_view { "$cancel-async" });
    CAPTURE(callee, first, second);
    auto const outcome = callRootCallingG(std::string { R"(
      (call $block)
      (local.set $h (i32.shr_u (call )" } + std::string { callee }
                                              + R"() (i32.const 4)))
      (drop (call )" + std::string { first } + R"( (local.get $h)))
      (call )" + std::string { second } + " (local.get $h))",
                                          engine);
    CHECK(trapCodeOf(outcome) == TrapCode::SubtaskDelivered);
}

TEST_CASE("AsyncBuiltins.stagedOnTheExclusiveLock")
{
    // definitions.py's enter_implicit_thread (425-439): `x`, async-typed but lifted without `async`, needs
    // G's exclusive lock, which its first call holds while it waits forever. Each later call waits to enter,
    // so its lower answers STARTING (0), not STARTED (1); staged with no fiber (#246), the seven of them fit
    // in a fiber budget of two stacks, which the root and the first call fill.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto body = std::string { "(local.set $s (i32.and (call $x) (i32.const 15)))" };
    for ([[maybe_unused]] auto const made: std::views::iota(0, 7))
        body += "(local.set $s (i32.add (local.get $s) (i32.and (call $x) (i32.const 15))))";
    body += "(local.get $s)";
    auto options = threadingOptions(engine);
    options.limits.maxFiberStackBytes = 2 * options.limits.fiberHostReserveBytes;
    auto harness = Harness { componentOfText(rootCallingG(body)), options };
    CHECK(u32Result(call(*harness.store, harness.instance(), "f")) == 1U);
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

TEST_CASE("AsyncBuiltins.cancelYieldParkedCallbackDeliversTaskCancelled")
{
    // definitions.py (2093-2098): a callback task parked at YIELD is cancellable and ready while its instance
    // is free, so a cancellation resumes it at once: its callback gets TASK_CANCELLED and cancels the task,
    // CANCELLED_BEFORE_RETURNED (4).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const cancel = GENERATE(std::string_view { "$cancel" }, std::string_view { "$cancel-async" });
    CAPTURE(cancel);
    auto const outcome = callRootCallingG(std::string { R"(
      (local.set $h (i32.shr_u (call $g) (i32.const 4)))
      (call )" } + std::string { cancel } + R"( (local.get $h)))",
                                          engine);
    CHECK(u32Result(outcome) == 4U);
}

TEST_CASE("AsyncBuiltins.cancelAnsweredByTaskReturn")
{
    // definitions.py's subtask.cancel: a callee that answers TASK_CANCELLED with `task.return` resolves
    // with its results, so the cancel reads RETURNED (2), not a cancelled state.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const cancel = GENERATE(std::string_view { "$cancel" }, std::string_view { "$cancel-async" });
    CAPTURE(cancel);
    auto const outcome = callRootCallingG(std::string { R"(
      (local.set $h (i32.shr_u (call $r) (i32.const 4)))
      (call )" } + std::string { cancel } + R"( (local.get $h)))",
                                          engine);
    CHECK(u32Result(outcome) == 2U);
}

TEST_CASE("AsyncBuiltins.cancelWhileSiblingHoldsTheLockStaysPending")
{
    // definitions.py's request_cancellation (467-476): a started task is resumed only when its wait is
    // cancellable and ready. `w` waits cancellably, but `x`, a sibling in G, holds G's exclusive lock, so
    // `w` is not ready: the cancellation stays pending, an async cancel answers BLOCKED, and a second traps.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(u32Result(callRootCallingG(R"(
      (local.set $h (i32.shr_u (call $w) (i32.const 4)))
      (drop (call $x))
      (call $cancel-async (local.get $h)))",
                                     engine))
          == 0xFFFF'FFFFU);
    CHECK(trapCodeOf(callRootCallingG(R"(
      (local.set $h (i32.shr_u (call $w) (i32.const 4)))
      (drop (call $x))
      (drop (call $cancel-async (local.get $h)))
      (call $cancel-async (local.get $h)))",
                                      engine))
          == TrapCode::CancelRequested);
}

TEST_CASE("AsyncBuiltins.switchToSelfTraps")
{
    // definitions.py's thread switches: resuming the current thread finds it running, not suspended, and a
    // promotion of itself traps by its index (self-switch-traps.wast).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const kind = GENERATE(std::string_view { "$suspend-then-resume" },
                               std::string_view { "$yield-then-resume" },
                               std::string_view { "$suspend-then-promote" },
                               std::string_view { "$yield-then-promote" });
    CAPTURE(kind);
    auto harness = Harness { componentOfText(threadComponent(
                                 std::string { "(call " } + std::string { kind } + " (call $index))", "")),
                             threadingOptions(engine) };
    CHECK(trapCodeOf(call(*harness.store, harness.instance(), "f")) == TrapCode::ResumeNotSuspended);
}

TEST_CASE("AsyncBuiltins.unknownThreadTraps")
{
    // A thread index the instance's table does not hold.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const kind = GENERATE(std::string_view { "$suspend-then-resume" },
                               std::string_view { "$yield-then-promote" },
                               std::string_view { "$resume-later" });
    CAPTURE(kind);
    auto const body = kind == "$resume-later"
                          ? std::string { "(call $resume-later (i32.const 9)) (i32.const 0)" }
                          : std::string { "(call " } + std::string { kind } + " (i32.const 9))";
    auto harness = Harness { componentOfText(threadComponent(body, "")), threadingOptions(engine) };
    CHECK(trapCodeOf(call(*harness.store, harness.instance(), "f")) == TrapCode::UnknownThread);
}

TEST_CASE("AsyncBuiltins.resumeLaterOfAReadyThreadTraps")
{
    // definitions.py's canon_thread_resume_later: trap_if(not other_thread.suspended()). A thread made to
    // wait once is ready, no longer suspended.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(threadComponent(R"(
      (local.set $t (call $new (i32.const 0) (i32.const 0)))
      (call $resume-later (local.get $t))
      (call $resume-later (local.get $t))
      (i32.const 0))",
                                                             "")),
                             threadingOptions(engine) };
    CHECK(trapCodeOf(call(*harness.store, harness.instance(), "f")) == TrapCode::ResumeNotSuspended);
}

namespace
{
/// A component whose `f: async func() -> u32`, lifted stackful, makes a thread running @p start, makes it
/// wait and returns, its task left to that thread; `$task.return` (param i32) is in scope of both.
[[nodiscard]] std::string leavingItsTaskToAThread(std::string_view start)
{
    return std::string { R"((component
  (core type $start (func (param i32)))
  (core module $libc (table (export "t") 1 funcref))
  (core instance $libc (instantiate $libc))
  (core func $task.return (canon task.return (result u32)))
  (core func $new (canon thread.new-indirect $start (core table $libc "t")))
  (core func $resume-later (canon thread.resume-later))
  (core module $m
    (import "" "t" (table 1 funcref))
    (import "" "task.return" (func $task.return (param i32)))
    (import "" "new" (func $new (param i32 i32) (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (elem (i32.const 0) func $start)
    (func $start (param i32) )" }
           + std::string { start } + R"()
    (func (export "f") (call $resume-later (call $new (i32.const 0) (i32.const 0)))))
  (core instance $i (instantiate $m (with "" (instance
    (export "t" (table $libc "t"))
    (export "task.return" (func $task.return))
    (export "new" (func $new))
    (export "resume-later" (func $resume-later))))))
  (func (export "f") async (result u32) (canon lift (core func $i "f") async))))";
}
} // namespace

TEST_CASE("AsyncBuiltins.lastThreadLeavesItsTaskResolved")
{
    // definitions.py's unregister_thread: a task's last thread may not leave it unresolved.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto resolving = Harness { componentOfText(leavingItsTaskToAThread("(call $task.return (i32.const 7))")),
                               threadingOptions(engine) };
    CHECK(u32Result(call(*resolving.store, resolving.instance(), "f")) == 7);
    auto leaving = Harness { componentOfText(leavingItsTaskToAThread("")), threadingOptions(engine) };
    CHECK(trapCodeOf(call(*leaving.store, leaving.instance(), "f")) == TrapCode::TaskUnresolved);
}

TEST_CASE("AsyncBuiltins.threadInAStoreItsCallerLockedDownTraps")
{
    // The thread's task.return runs the caller's code, which locks the store down and reports success: the
    // thread ends CannotEnter all the same.
    isoline::fiber::testing::requireFiberBackends();
    auto harness = Harness { componentOfText(leavingItsTaskToAThread("(call $task.return (i32.const 7))")),
                             threadingOptions(isoline::api::ExecutionEngine::Reference) };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const outcome = isoline::component::runtime::testing::callWith(
        store,
        isoline::component::runtime::testing::liftedExport(store, instance, "f"),
        [](ValueBuilder&) {},
        isoline::component::runtime::testing::ArgumentOwnership::Owned,
        [&store](auto const&) { store.lockDown(); });
    CHECK(trapCodeOf(outcome) == TrapCode::CannotEnter);
}

TEST_CASE("AsyncBuiltins.newIndirectWithoutAStackTraps")
{
    // A new thread's stack is charged as it is made: with room for f's alone, the built-in traps.
    isoline::fiber::testing::requireFiberBackends();
    auto options = threadingOptions(isoline::api::ExecutionEngine::Reference);
    options.limits.maxFiberStackBytes = options.limits.fiberHostReserveBytes;
    auto harness = Harness { componentOfText(leavingItsTaskToAThread("")), options };
    CHECK(trapCodeOf(call(*harness.store, harness.instance(), "f")) == TrapCode::FiberStackBytes);
}

TEST_CASE("AsyncBuiltins.taskReturnOfAnotherResultTraps")
{
    // definitions.py's canon_task_return: trap_if(result_type != task.ft.result), a result where the task has
    // none, or none where it has one, included.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(R"((component
  (core func $task.return (canon task.return))
  (core module $m
    (import "" "task.return" (func $task.return))
    (func (export "f") (call $task.return)))
  (core instance $i (instantiate $m (with "" (instance (export "task.return" (func $task.return))))))
  (func (export "f") async (result u32) (canon lift (core func $i "f") async))))"),
                             asyncOptions(engine) };
    CHECK(trapCodeOf(call(*harness.store, harness.instance(), "f")) == TrapCode::TaskReturnMismatch);
}

TEST_CASE("AsyncBuiltins.bitsOfEitherWidth")
{
    using isoline::component::runtime::bitsOf;
    CHECK(bitsOf(isoline::api::I32 { .bits = 0xffff'ffff }) == 0xffff'ffffU);
    CHECK(bitsOf(isoline::api::I64 { .bits = 0x1'0000'0002 }) == 0x1'0000'0002U);
}

TEST_CASE("AsyncBuiltins.fullThreadTableRefusesADestructor")
{
    // A guest destructor runs as a call of its own, in a thread of its instance's table.
    isoline::fiber::testing::requireFiberBackends();
    auto options = threadingOptions(isoline::api::ExecutionEngine::Reference);
    options.limits.maxThreads = 1;
    auto harness = Harness { componentOfText(DestructorReadsContext), options };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const made = call(store, instance, "make");
    REQUIRE(made.result.has_value());
    auto const own = made.values->root(0).resource();
    auto const* const guest = std::get_if<GuestImplementor>(&store.resources().types()[own.type]);
    REQUIRE(guest != nullptr);
    auto const held = isoline::component::runtime::TaskInProgress::begin(
        store.resources().tasks(), store.scheduler(), store.instanceState(guest->componentInstance));
    REQUIRE(held.has_value());
    auto const destroyed = store.callGuestDestructor(*guest, guest->componentInstance, own.rep);
    REQUIRE_FALSE(destroyed.has_value());
    CHECK(destroyed.error().code == TrapCode::Threads);
}

TEST_CASE("AsyncBuiltins.trappingReallocOfItsOwnThreadEndsTheCall")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto text = std::string { ReallocSetsContext };
    constexpr auto Sets = std::string_view { "(call $set (i32.const 99))" };
    text.replace(text.find(Sets), Sets.size(), "(call $set (i32.const 99)) (unreachable)");
    auto harness = Harness { componentOfText(text), threadingOptions(engine) };
    auto const outcome =
        call(*harness.store, harness.instance(), "f", [](ValueBuilder& args) { args.string("abc"); });
    CHECK(trapCodeOf(outcome) == TrapCode::Core);
}

TEST_CASE("AsyncBuiltins.resumeLaterRunsOnTick")
{
    // thread.new-indirect makes a suspended thread; resume-later makes it wait, and the next tick runs it,
    // with its closure. Its task resolved already, so it ends quietly.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(threadComponent(R"(
      (local.set $t (call $new (i32.const 0) (i32.const 42)))
      (call $resume-later (local.get $t))
      (local.get $t))",
                                                             "(global.set $a (local.get $c))")),
                             threadingOptions(engine) };
    auto const instance = harness.instance();
    // f's own implicit thread is index 1; the new one takes 2.
    CHECK(u32Result(call(*harness.store, instance, "f")) == 2);
    CHECK(u32Result(call(*harness.store, instance, "read")) == 0);
    CHECK(harness.store->scheduler().liveThreads() == 1);
    // The embedder's tick (Task 7's api) runs in an invocation of its own, as a call does.
    auto const ticked = [&] {
        auto const invocation = harness.store->coreStore().openInvocation();
        return harness.store->scheduler().tick();
    }();
    REQUIRE(ticked.has_value());
    CHECK(*ticked == isoline::component::runtime::TickOutcome::Ran);
    CHECK(harness.store->scheduler().liveThreads() == 0);
    CHECK(u32Result(call(*harness.store, instance, "read")) == 42);
}

TEST_CASE("AsyncBuiltins.threadsSwitchAndKeepTheirContext")
{
    // The implicit thread T1 makes T2 and switches to it (suspend-then-resume); T2 records that it ran and
    // makes T1 wait again (resume-later); T1 then continues on a tick of f's loop. thread.index is each
    // thread's own.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(threadComponent(R"(
      (local.set $t (call $new (i32.const 0) (call $index)))
      (drop (call $suspend-then-resume (local.get $t)))
      (i32.or (i32.shl (local.get $t) (i32.const 8)) (call $index)))",
                                                             R"(
      (global.set $a (call $index))
      (global.set $b (local.get $c))
      (call $resume-later (local.get $c)))")),
                             threadingOptions(engine) };
    auto const instance = harness.instance();
    CHECK(u32Result(call(*harness.store, instance, "f")) == ((2U << 8U) | 1U));
    CHECK(u32Result(call(*harness.store, instance, "read")) == (2U | (1U << 16U)));
    CHECK(harness.store->scheduler().liveThreads() == 0);
}

TEST_CASE("AsyncBuiltins.newIndirectCap")
{
    // thread.new-indirect charges ComponentLimits::maxThreads: with 2, f's thread and one more fit, the third
    // traps Threads.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto options = threadingOptions(engine);
    options.limits.maxThreads = 2;
    auto harness = Harness { componentOfText(threadComponent(R"(
      (drop (call $new (i32.const 0) (i32.const 0)))
      (call $new (i32.const 0) (i32.const 0)))",
                                                             "")),
                             options };
    CHECK(trapCodeOf(call(*harness.store, harness.instance(), "f")) == TrapCode::Threads);
}

TEST_CASE("AsyncBuiltins.newIndirectChecksTheTable")
{
    // definitions.py's ftbl.get(fi) and trap_if(f.t != ft), as call_indirect traps: past the table, a null
    // slot, or a function of another type.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const coreTrap = [&](std::string_view body) {
        auto harness = Harness { componentOfText(threadComponent(body, "")), threadingOptions(engine) };
        auto const outcome = call(*harness.store, harness.instance(), "f");
        REQUIRE_FALSE(outcome.result.has_value());
        auto const* trap = std::get_if<isoline::component::canonical::Trap>(&outcome.result.error());
        REQUIRE(trap != nullptr);
        REQUIRE(trap->code == TrapCode::Core);
        return trap->message();
    };
    CHECK(coreTrap("(call $new (i32.const 5) (i32.const 0))").starts_with("undefined element"));
    CHECK(coreTrap("(table.set (i32.const 0) (ref.null func)) (call $new (i32.const 0) (i32.const 0))")
              .starts_with("uninitialized element"));
    CHECK(coreTrap("(table.set (i32.const 0) (ref.func $other)) (call $new (i32.const 0) (i32.const 0))")
          == "indirect call type mismatch");
}

TEST_CASE("AsyncBuiltins.resumerIsNotSuspended")
{
    // definitions.py's trap_if(not other_thread.suspended()): T1 waits in a synchronous lower, on its
    // subtask's resolution, so it is waiting, not suspended; T2's suspend-then-resume of T1 traps.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(switchesToThreadInSyncLower(
                                 "", "thread.suspend-then-resume", "thread.yield")),
                             threadingOptions(engine) };
    CHECK(trapCodeOf(call(*harness.store, harness.instance(), "f")) == TrapCode::ResumeNotSuspended);
}

TEST_CASE("AsyncBuiltins.promotedResumerIsNotReady")
{
    // resumerIsNotSuspended's twin: definitions.py's suspend_then_promote switches only to a ready thread,
    // and T1, waiting in the lower, is none, so T2 falls back to a plain suspend.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const harnessOf = [&](std::string_view typing, std::string_view blocking) {
        return std::make_unique<Harness>(
            componentOfText(switchesToThreadInSyncLower(typing, "thread.suspend-then-promote", blocking)),
            threadingOptions(engine));
    };
    SECTION("T1 goes on once its callee returned")
    {
        auto const harness = harnessOf("async", "thread.yield");
        CHECK(u32Result(call(*harness->store, harness->instance(), "f")) == 0);
        CHECK(harness->store->scheduler().liveThreads() == 1); // T2, suspended
    }
    SECTION("with a callee that never returns, no thread is ready")
    {
        auto const harness = harnessOf("async", "thread.suspend");
        CHECK(trapCodeOf(call(*harness->store, harness->instance(), "f")) == TrapCode::Deadlock);
        CHECK(harness->store->scheduler().liveThreads() == 0); // unwound (D13)
    }
    SECTION("a sync-typed f runs its own instance's threads only, of which none is ready")
    {
        auto const harness = harnessOf("", "thread.yield");
        CHECK(trapCodeOf(call(*harness->store, harness->instance(), "f")) == TrapCode::BlockSync);
        CHECK(harness->store->scheduler().liveThreads() == 0); // unwound (D13)
    }
}
