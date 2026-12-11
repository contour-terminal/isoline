// SPDX-License-Identifier: Apache-2.0
// The async half's built-ins (P12 Task 4c): task.return.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <expected>
#include <optional>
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
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>

using isoline::component::canonical::TrapCode;
using isoline::component::runtime::BuiltinBinding;
using isoline::component::runtime::CallArguments;
using isoline::component::runtime::CallError;
using isoline::component::runtime::CancelHandle;
using isoline::component::runtime::FiberPolicy;
using isoline::component::runtime::ITaskCaller;
using isoline::component::runtime::LiftedFunction;
using isoline::component::runtime::ResolvedOptions;
using isoline::component::runtime::TaskExclusivity;
using isoline::component::runtime::TaskId;
using isoline::component::runtime::taskReturn;
using isoline::component::runtime::testing::call;
using isoline::component::runtime::testing::componentOfText;
using isoline::component::runtime::testing::CoreStore;
using isoline::component::runtime::testing::Engines;
using isoline::component::runtime::testing::FakeBuiltinHost;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::stagedOptions;
using isoline::component::runtime::testing::trapCodeOf;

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

} // namespace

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
