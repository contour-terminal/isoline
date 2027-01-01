// SPDX-License-Identifier: Apache-2.0
// Asynchronous host functions and the explicit event loop through the API (P12 D11, D12): a linker's async
// host function, settled during its start, later, from another thread, never, with a failure or cancelled;
// the calls an embedder starts (callAsync), drives (tick, runUntil) and cancels; the loop refused from inside
// the store; work deferred to the next turn.
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/component/runtime/testing/Watchdog.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/runtime/testing/ReportedContractChecks.hpp>
#include <isoline/testing/JoiningThread.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::component::api::ComponentCallError;
using isoline::component::api::ComponentCallFailure;
using isoline::component::api::ComponentConfig;
using isoline::component::api::ComponentFunction;
using isoline::component::api::ComponentInstance;
using isoline::component::api::ComponentStore;
using isoline::component::api::FunctionTypeSpec;
using isoline::component::api::HostComponentContext;
using isoline::component::api::HostResourceType;
using isoline::component::api::IAsyncHostComponentFunction;
using isoline::component::api::IHostCompletion;
using isoline::component::api::IHostResourceDestructor;
using isoline::component::api::IStoreWaker;
using isoline::component::api::Linker;
using isoline::component::api::PendingCall;
using isoline::component::api::PendingState;
using isoline::component::api::RunOutcome;
using isoline::component::api::StoreEmbedding;
using isoline::component::api::TickResult;
using isoline::component::api::testing::ApiHarness;
using isoline::component::api::testing::hostFunction;
using isoline::component::api::testing::instanceOf;
using isoline::component::api::testing::lookup;
using isoline::component::api::testing::require;
using isoline::component::api::testing::u32Of;
using isoline::component::binary::Asyncness;
using isoline::component::canonical::TrapCode;
using isoline::component::canonical::ValueBuilder;
using isoline::component::canonical::Values;
using isoline::component::runtime::testing::asyncOptions;
using isoline::component::runtime::testing::Watchdog;
using isoline::runtime::testing::ReportedContractChecks;
using isoline::testing::JoiningThread;

namespace
{

using HostResult = std::expected<void, isoline::api::HostFailure>;
using Completion = std::shared_ptr<IHostCompletion>;
using CallResult = std::expected<Values, ComponentCallError>;

/// The longest a test waits for another thread before it fails.
constexpr auto Deadline = std::chrono::seconds { 10 };

/// An embedder's failure with @p code.
[[nodiscard]] isoline::api::HostFailure embedderFailure(uint32_t code = 0)
{
    return isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::Embedder,
                                       .code = code,
                                       .mismatch = std::nullopt };
}

/// Produces the u32 @p value.
[[nodiscard]] auto returning(uint32_t value)
{
    return [value](ValueBuilder& results) -> HostResult {
        results.scalar(value);
        return {};
    };
}

/// An asynchronous host function running a test's body.
class AsyncBody final: public IAsyncHostComponentFunction
{
  public:
    using Body = std::function<HostResult(HostComponentContext&, Values, Completion)>;

    explicit AsyncBody(Body body): _body { std::move(body) } {}

    [[nodiscard]] HostResult start(HostComponentContext& context,
                                   Values args,
                                   Completion completion) noexcept override
    {
        return _body(context, std::move(args), std::move(completion));
    }

  private:
    Body _body;
};

/// Counts the destructions of a host resource.
class CountingDestructor final: public IHostResourceDestructor
{
  public:
    void destroy(uint32_t) noexcept override { ++destroyed; }

    uint32_t destroyed = 0; ///< How often it ran.
};

/// The bytes of the component @p source gives as text; the text must compile.
[[nodiscard]] std::vector<std::byte> componentText(std::string_view source)
{
    auto bytes =
        isoline::text::compileText(source, isoline::text::TextLimits {}, isoline::component::text::Forms);
    if (!bytes)
        UNSCOPED_INFO(std::format("{}:{}", bytes.error().position.line, bytes.error().position.column));
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// A component over the host's `host: async func(x: u32) -> u32`, `host-own: async func() -> own<r>`, and the
/// synchronous `probe`, `before` and `after`. Its exports: `sync` (async-typed) lowers `host` synchronously
/// with 7 and returns its result; `async` lowers it asynchronously, waits for the subtask when it did not
/// return at once, and returns the lower's status, the subtask's last state and the result, packed;
/// `pass-own` (async-typed) lowers `host` synchronously, then `host-own`, and returns the own it got;
/// `give` (async-typed) gets an own from `host-own`, lowers `host` and then passes the own to
/// `take: async func(own: own<r>)`; `take-own` (async-typed) takes an own and fifteen u32 and returns 1;
/// `cancellable` (async-typed, with a callback) waits on a waitable set, which a cancellation request ends:
/// its callback then cancels the task; `probe`, of an instance of its own, is sync-typed and runs on its
/// caller's stack: it calls `probe` and returns 0; `run`, of an instance of its own, is lifted with a
/// callback: it calls `before` and yields, and its callback calls `after` and returns. `host` and `host-own`
/// are re-exported, and `probe` as `host-probe`.
constexpr auto Guest = std::string_view { R"((component
  (import "r" (type $r (sub resource)))
  (import "host" (func $host async (param "x" u32) (result u32)))
  (import "host-own" (func $host-own async (result (own $r))))
  (import "take" (func $take async (param "own" (own $r))))
  (import "probe" (func $probe))
  (import "before" (func $before))
  (import "after" (func $after))
  (component $Caller
    (import "r" (type $r (sub resource)))
    (import "host" (func $host async (param "x" u32) (result u32)))
    (import "host-own" (func $host-own async (result (own $r))))
    (import "take" (func $take async (param "own" (own $r))))
    (core module $libc (memory (export "mem") 1))
    (core instance $libc (instantiate $libc))
    (alias core export $libc "mem" (core memory $mem))
    (core func $host-sync (canon lower (func $host)))
    (core func $host-async (canon lower (func $host) async (memory $mem)))
    (core func $host-own-sync (canon lower (func $host-own)))
    (core func $take-sync (canon lower (func $take)))
    (core func $return (canon task.return (result u32)))
    (core func $return-own (canon task.return (result (own $r))))
    (core func $task-cancel (canon task.cancel))
    (core func $set-new (canon waitable-set.new))
    (core func $join (canon waitable.join))
    (core func $wait (canon waitable-set.wait (memory $mem)))
    (core func $subtask-drop (canon subtask.drop))
    (core func $set-drop (canon waitable-set.drop))
    (core module $m
      (import "" "mem" (memory 1))
      (import "" "host-sync" (func $host-sync (param i32) (result i32)))
      (import "" "host-async" (func $host-async (param i32 i32) (result i32)))
      (import "" "host-own-sync" (func $host-own-sync (result i32)))
      (import "" "take-sync" (func $take-sync (param i32)))
      (import "" "return" (func $return (param i32)))
      (import "" "return-own" (func $return-own (param i32)))
      (import "" "task-cancel" (func $task-cancel))
      (import "" "set-new" (func $set-new (result i32)))
      (import "" "join" (func $join (param i32 i32)))
      (import "" "wait" (func $wait (param i32 i32) (result i32)))
      (import "" "subtask-drop" (func $subtask-drop (param i32)))
      (import "" "set-drop" (func $set-drop (param i32)))
      (func $await (param $status i32) (result i32)
        (local $set i32)
        (if (i32.eq (i32.and (local.get $status) (i32.const 15)) (i32.const 2))
          (then (return (i32.const 2))))
        (local.set $set (call $set-new))
        (call $join (i32.shr_u (local.get $status) (i32.const 4)) (local.get $set))
        (drop (call $wait (local.get $set) (i32.const 32)))
        (call $subtask-drop (i32.shr_u (local.get $status) (i32.const 4)))
        (call $set-drop (local.get $set))
        (i32.load (i32.const 36)))
      (func (export "sync") (call $return (call $host-sync (i32.const 7))))
      (func (export "async") (local $status i32)
        (local.set $status (call $host-async (i32.const 7) (i32.const 16)))
        (call $return
          (i32.or (i32.shl (local.get $status) (i32.const 16))
            (i32.or (i32.shl (call $await (local.get $status)) (i32.const 8)) (i32.load (i32.const 16))))))
      (func (export "pass-own") (drop (call $host-sync (i32.const 7))) (call $return-own (call $host-own-sync)))
      (func (export "give") (local $own i32)
        (local.set $own (call $host-own-sync))
        (drop (call $host-sync (i32.const 7)))
        (call $take-sync (local.get $own))
        (call $return (i32.const 0)))
      (func (export "take-own") (param i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32) (call $return (i32.const 1)))
      (func (export "cancellable") (result i32) (i32.or (i32.shl (call $set-new) (i32.const 4)) (i32.const 2)))
      (func (export "cancellable-cb") (param $code i32) (param i32 i32) (result i32)
        (if (i32.eq (local.get $code) (i32.const 6))
          (then (call $task-cancel) (return (i32.const 0))))
        (call $return (i32.const 0))
        (i32.const 0)))
    (core instance $i (instantiate $m (with "" (instance
      (export "mem" (memory $mem))
      (export "host-sync" (func $host-sync))
      (export "host-async" (func $host-async))
      (export "host-own-sync" (func $host-own-sync))
      (export "take-sync" (func $take-sync))
      (export "return" (func $return))
      (export "return-own" (func $return-own))
      (export "task-cancel" (func $task-cancel))
      (export "set-new" (func $set-new))
      (export "join" (func $join))
      (export "wait" (func $wait))
      (export "subtask-drop" (func $subtask-drop))
      (export "set-drop" (func $set-drop))))))
    (func (export "sync") async (result u32) (canon lift (core func $i "sync") async))
    (func (export "async") async (result u32) (canon lift (core func $i "async") async))
    (func (export "pass-own") async (result (own $r)) (canon lift (core func $i "pass-own") async))
    (func (export "give") async (result u32) (canon lift (core func $i "give") async))
    (func (export "take-own") async (param "own" (own $r)) (param "a" u32) (param "b" u32) (param "c" u32) (param "d" u32) (param "e" u32) (param "f" u32) (param "g" u32) (param "h" u32) (param "i" u32) (param "j" u32) (param "k" u32) (param "l" u32) (param "m" u32) (param "n" u32) (param "o" u32) (result u32) (canon lift (core func $i "take-own") async))
    (func (export "cancellable") async (result u32)
      (canon lift (core func $i "cancellable") async (callback (core func $i "cancellable-cb")))))
  (instance $caller
    (instantiate $Caller (with "r" (type $r)) (with "host" (func $host)) (with "host-own" (func $host-own))
      (with "take" (func $take))))
  (component $Inline
    (import "probe" (func $probe))
    (core func $probe (canon lower (func $probe)))
    (core module $m
      (import "" "probe" (func $probe))
      (func (export "probe") (result i32) (call $probe) (i32.const 0)))
    (core instance $i (instantiate $m (with "" (instance (export "probe" (func $probe))))))
    (func (export "probe") (result u32) (canon lift (core func $i "probe"))))
  (instance $inline (instantiate $Inline (with "probe" (func $probe))))
  (component $Yielder
    (import "before" (func $before))
    (import "after" (func $after))
    (core func $before (canon lower (func $before)))
    (core func $after (canon lower (func $after)))
    (core func $return (canon task.return))
    (core module $m
      (import "" "before" (func $before))
      (import "" "after" (func $after))
      (import "" "return" (func $return))
      (func (export "run") (result i32) (call $before) (i32.const 1))
      (func (export "cb") (param i32 i32 i32) (result i32) (call $after) (call $return) (i32.const 0)))
    (core instance $i (instantiate $m (with "" (instance
      (export "before" (func $before))
      (export "after" (func $after))
      (export "return" (func $return))))))
    (func (export "run") async (canon lift (core func $i "run") async (callback (core func $i "cb")))))
  (instance $yielder (instantiate $Yielder (with "before" (func $before)) (with "after" (func $after))))
  (export "sync" (func $caller "sync"))
  (export "async" (func $caller "async"))
  (export "pass-own" (func $caller "pass-own"))
  (export "give" (func $caller "give"))
  (export "take-own" (func $caller "take-own"))
  (export "cancellable" (func $caller "cancellable"))
  (export "probe" (func $inline "probe"))
  (export "run" (func $yielder "run"))
  (export "host-probe" (func $probe))
  (export "host" (func $host))
  (export "host-own" (func $host-own))))" };

/// What `async` returns.
[[nodiscard]] constexpr uint32_t packed(uint32_t status, uint32_t state, uint32_t value)
{
    return (status << 16U) | (state << 8U) | value;
}

/// The asynchronous lower's status of a call that did not return at once: Started, at the caller's first
/// index.
constexpr auto StartedAtOne = (1U << 4U) | 1U;

/// The subtask state Returned, as `async` packs it.
constexpr auto ReturnedState = 2U;

/// A store of Guest, its host functions running the rig's bodies.
struct Rig
{
    /// @param limits The store's limits.
    /// @param waker The store's waker; none when null.
    explicit Rig(isoline::component::ComponentLimits const& limits = {},
                 std::shared_ptr<IStoreWaker> waker = nullptr):
        store { std::make_unique<ComponentStore>(harness.engine,
                                                 harness.allocator,
                                                 ComponentConfig { .limits = limits },
                                                 StoreEmbedding { .waker = std::move(waker) }) }
    {
        auto& types = linker.types();
        auto const u32 = types.primitive(isoline::component::types::ValueKind::U32);
        require(linker.defineResource("r", resource));
        auto const own = linker.ownType(resource);
        REQUIRE(own.has_value());
        require(linker.defineAsyncFunction(
            "host",
            FunctionTypeSpec { .params = { { "x", u32 } }, .result = u32, .asyncness = Asyncness::Async },
            std::make_shared<AsyncBody>(
                [this](HostComponentContext& context, Values args, Completion completion) {
                    ++starts;
                    return host(context, std::move(args), std::move(completion));
                })));
        require(linker.defineAsyncFunction(
            "host-own",
            FunctionTypeSpec { .params = {}, .result = *own, .asyncness = Asyncness::Async },
            std::make_shared<AsyncBody>(
                [this](HostComponentContext& context, Values, Completion const& completion) {
                    auto fresh = context.newOwn(resource, 5);
                    if (!fresh)
                        return HostResult { std::unexpected { embedderFailure(99) } };
                    completion->resolve([value = *fresh](ValueBuilder& results) -> HostResult {
                        results.resource(value);
                        return {};
                    });
                    return HostResult {};
                })));
        auto taking =
            FunctionTypeSpec { .params = {}, .result = std::nullopt, .asyncness = Asyncness::Async };
        taking.params.emplace_back("own", *own);
        require(linker.defineAsyncFunction(
            "take",
            taking,
            std::make_shared<AsyncBody>([this](HostComponentContext&, Values, Completion const& completion) {
                ++takes;
                completion->resolve([](ValueBuilder&) -> HostResult { return {}; });
                return HostResult {};
            })));
        auto const sync = [](std::function<HostResult(HostComponentContext&)>& body) {
            return hostFunction(
                [&body](HostComponentContext& context, Values const&, ValueBuilder&) -> HostResult {
                    return body ? body(context) : HostResult {};
                });
        };
        require(linker.defineFunction("probe", FunctionTypeSpec {}, sync(probe)));
        require(linker.defineFunction("before", FunctionTypeSpec {}, sync(before)));
        require(linker.defineFunction("after", FunctionTypeSpec {}, sync(after)));
        instance = instanceOf(store->instantiate(component, linker));
    }

    /// The export @p name.
    [[nodiscard]] ComponentFunction function(std::string_view name) const
    {
        auto found = lookup(*instance, name);
        REQUIRE(found.has_value());
        return *found;
    }

    /// The arguments of the export @p name: none, or 7.
    [[nodiscard]] Values argumentsOf(ComponentFunction const& function) const
    {
        auto builder = instance->argumentsFor(function);
        REQUIRE(builder.has_value());
        if (function.type()->params.size() == 1)
            builder->scalar(uint32_t { 7 });
        auto built = builder->finish();
        REQUIRE(built.has_value());
        return std::move(*built);
    }

    /// Calls the export @p name, blocking.
    [[nodiscard]] CallResult call(std::string_view name)
    {
        auto const exported = function(name);
        return instance->call(exported, argumentsOf(exported));
    }

    /// Starts the export @p name (REQUIREd to start).
    [[nodiscard]] PendingCall callAsync(std::string_view name) const
    {
        auto const exported = function(name);
        auto started = store->callAsync(exported, argumentsOf(exported));
        REQUIRE(started.has_value());
        return std::move(*started);
    }

    ApiHarness harness {};
    isoline::component::api::Component component { harness.load(
        componentText(Guest),
        ComponentConfig { .features = asyncOptions(isoline::api::ExecutionEngine::Reference).features }) };
    std::shared_ptr<CountingDestructor> destructor = std::make_shared<CountingDestructor>();
    HostResourceType resource { "r", destructor };
    Linker linker { ComponentConfig {} };
    std::unique_ptr<ComponentStore> store; ///< The store of `instance`.
    std::optional<ComponentInstance> instance {};
    /// What `host` does; by default it echoes its argument at once.
    AsyncBody::Body host =
        [](HostComponentContext&, Values args, Completion const& completion) -> HostResult {
        completion->resolve(returning(args.root(0).scalar<uint32_t>()));
        return {};
    };
    std::function<HostResult(HostComponentContext&)> probe {};  ///< What `probe` does.
    std::function<HostResult(HostComponentContext&)> before {}; ///< What `before` does.
    std::function<HostResult(HostComponentContext&)> after {};  ///< What `after` does.
    uint32_t starts = 0;                                        ///< How often `host` started.
    uint32_t takes = 0;                                         ///< How often `take` started.
};

/// The failure of a call that failed (REQUIREd).
template <typename T>
[[nodiscard]] ComponentCallError failureOf(std::expected<T, ComponentCallError> const& called)
{
    REQUIRE_FALSE(called.has_value());
    return called.error();
}

/// The trap a call failed with (REQUIREd).
template <typename T>
[[nodiscard]] isoline::component::canonical::Trap trapOf(std::expected<T, ComponentCallError> const& called)
{
    auto const error = failureOf(called);
    auto const* const trap = std::get_if<isoline::component::canonical::Trap>(&error.detail);
    REQUIRE(trap != nullptr);
    return *trap;
}

} // namespace

TEST_CASE("AsyncHost.resolveDuringStartReturnsImmediately")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    CHECK(u32Of(rig.call("async")) == packed(2, ReturnedState, 7));
}

TEST_CASE("AsyncHost.resolveLaterGivesStartedSubtask")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    auto pending = rig.callAsync("async");
    CHECK(pending.state() == PendingState::Running);
    CHECK(rig.store->tick() == TickResult::AwaitingHost);
    kept->resolve(returning(9));
    kept.reset();
    CHECK(rig.store->runUntil(pending) == RunOutcome::Done);
    REQUIRE(pending.state() == PendingState::Returned);
    CHECK(u32Of(pending.takeResults()) == packed(StartedAtOne, ReturnedState, 9));
    CHECK(failureOf(pending.takeResults()).failure == ComponentCallFailure::NotResolved);
    CHECK(rig.store->tick() == TickResult::Idle);
}

TEST_CASE("AsyncHost.syncLowerBlocksUntilResolve", "[threading]")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto const watchdog = Watchdog { rig.store->interrupter(), Deadline };
    auto resolver = JoiningThread {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        resolver = JoiningThread { [completion = std::move(completion)] {
            std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
            completion->resolve(returning(42));
        } };
        return {};
    };
    CHECK(u32Of(rig.call("sync")) == 42);
}

TEST_CASE("AsyncHost.resultsBuiltOnStoreThread", "[threading]")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto const watchdog = Watchdog { rig.store->interrupter(), Deadline };
    auto resolver = JoiningThread {};
    auto builtOn = std::optional<std::thread::id> {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        resolver = JoiningThread { [&builtOn, completion = std::move(completion)] {
            completion->resolve([&builtOn](ValueBuilder& results) -> HostResult {
                builtOn = std::this_thread::get_id();
                results.scalar(uint32_t { 1 });
                return {};
            });
        } };
        return {};
    };
    CHECK(u32Of(rig.call("sync")) == 1);
    CHECK(builtOn == std::this_thread::get_id());
}

TEST_CASE("AsyncHost.abandonedCompletionDeadlocks")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    rig.host = [](HostComponentContext&, Values, Completion const&) -> HostResult {
        return {};
    };
    auto const called = rig.call("sync");
    auto const trap = trapOf(called);
    CHECK(failureOf(called).failure == ComponentCallFailure::Trap);
    CHECK(trap.code == TrapCode::Deadlock);
    CHECK(trap.message() == "deadlock detected: event loop cannot make further progress");
    CHECK(rig.store->isLockedDown());
}

TEST_CASE("AsyncHost.runUntilReturnsIdle")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    rig.host = [](HostComponentContext&, Values, Completion const&) -> HostResult {
        return {};
    };
    auto pending = rig.callAsync("sync");
    CHECK(rig.store->runUntil(pending) == RunOutcome::Idle);
    CHECK(pending.state() == PendingState::Running);
    CHECK(failureOf(pending.takeResults()).failure == ComponentCallFailure::NotResolved);
    CHECK_FALSE(rig.store->isLockedDown());
    CHECK(rig.store->tick() == TickResult::Idle);
}

TEST_CASE("AsyncHost.runUntilTimesOut")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    auto pending = rig.callAsync("async");
    auto const began = std::chrono::steady_clock::now();
    CHECK(rig.store->runUntil(pending, std::chrono::milliseconds { 20 }) == RunOutcome::TimedOut);
    auto const took = std::chrono::steady_clock::now() - began;
    CHECK(took >= std::chrono::milliseconds { 20 });
    CHECK(took < Deadline);
    // The call runs on, and the store is live: a completion later ends it.
    CHECK(pending.state() == PendingState::Running);
    CHECK_FALSE(rig.store->isLockedDown());
    kept->resolve(returning(3));
    kept.reset();
    CHECK(rig.store->runUntil(pending, Deadline) == RunOutcome::Done);
    CHECK(u32Of(pending.takeResults()) == packed(StartedAtOne, ReturnedState, 3));
}

TEST_CASE("AsyncHost.runUntilWithNoTimeLeftRunsWhatIsReady")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    auto pending = rig.callAsync("async");
    CHECK(rig.store->runUntil(pending, std::chrono::nanoseconds { 0 }) == RunOutcome::TimedOut);
    // A negative timeout is no time either.
    CHECK(rig.store->runUntil(pending, std::chrono::nanoseconds { -1 }) == RunOutcome::TimedOut);
    kept->resolve(returning(4));
    kept.reset();
    CHECK(rig.store->runUntil(pending, std::chrono::nanoseconds { 0 }) == RunOutcome::Done);
    CHECK(pending.state() == PendingState::Returned);
}

TEST_CASE("AsyncHost.runUntilWithATimeoutIsIdleWhenNothingCanChange")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    rig.host = [](HostComponentContext&, Values, Completion const&) -> HostResult {
        return {};
    };
    auto pending = rig.callAsync("sync");
    CHECK(rig.store->runUntil(pending, Deadline) == RunOutcome::Idle);
    CHECK(pending.state() == PendingState::Running);
}

TEST_CASE("AsyncHost.failLocksDown")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    auto pending = rig.callAsync("async");
    kept->fail(embedderFailure(7));
    auto const ran = rig.store->runUntil(pending);
    auto const error = failureOf(ran);
    CHECK(error.failure == ComponentCallFailure::HostFailure);
    auto const* const failure = std::get_if<isoline::api::HostFailure>(&error.detail);
    REQUIRE(failure != nullptr);
    CHECK(failure->code == 7);
    CHECK(rig.store->isLockedDown());
    CHECK(pending.state() == PendingState::Failed);
    CHECK(failureOf(pending.takeResults()).failure == ComponentCallFailure::LockedDown);
    CHECK(failureOf(rig.store->runUntil(pending)).failure == ComponentCallFailure::LockedDown);
    CHECK(failureOf(rig.store->tick()).failure == ComponentCallFailure::LockedDown);
}

TEST_CASE("AsyncHost.cancelRunsOnCancelOnStoreThread")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto ranOn = std::optional<std::thread::id> {};
    rig.host = [&](HostComponentContext&, Values, Completion const& completion) -> HostResult {
        auto* const answer = completion.get();
        completion->onCancel([&ranOn, answer, completion] {
            ranOn = std::this_thread::get_id();
            answer->cancelled();
        });
        return {};
    };
    auto pending = rig.callAsync("host");
    CHECK(pending.state() == PendingState::Running);
    REQUIRE(pending.cancel().has_value());
    CHECK(ranOn == std::this_thread::get_id());
    CHECK(pending.state() == PendingState::Cancelled);
    CHECK(failureOf(pending.takeResults()).failure == ComponentCallFailure::Cancelled);
    CHECK(pending.cancel().has_value()); // resolved: nothing to do
    CHECK(rig.store->runUntil(pending) == RunOutcome::Done);
    CHECK_FALSE(rig.store->isLockedDown());
}

TEST_CASE("AsyncHost.runUntilIsInterruptible", "[threading]")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    auto pending = rig.callAsync("sync");
    auto const interrupter = rig.store->interrupter();
    auto const interrupting = JoiningThread { [interrupter] {
        std::this_thread::sleep_for(std::chrono::milliseconds { 20 });
        interrupter->interrupt();
    } };
    CHECK(failureOf(rig.store->runUntil(pending)).failure == ComponentCallFailure::Interrupted);
    CHECK(rig.store->isLockedDown());
}

TEST_CASE("AsyncHost.tickInsideHostFunctionRefused")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto ticked = std::optional<std::expected<TickResult, ComponentCallError>> {};
    auto ran = std::optional<std::expected<RunOutcome, ComponentCallError>> {};
    auto other = std::optional<PendingCall> {};
    rig.host = [&](HostComponentContext& context, Values, Completion const& completion) -> HostResult {
        ticked = context.store().tick();
        // callAsync() is allowed in here (the reference's Store.invoke), runUntil() is not.
        auto started =
            context.store().callAsync(rig.function("probe"), rig.argumentsOf(rig.function("probe")));
        if (started)
        {
            ran = context.store().runUntil(*started);
            other.emplace(std::move(*started));
        }
        completion->resolve(returning(3));
        return {};
    };
    auto pending = rig.callAsync("sync");
    CHECK(rig.store->runUntil(pending) == RunOutcome::Done);
    CHECK(u32Of(pending.takeResults()) == 3);
    REQUIRE(ticked.has_value());
    CHECK(failureOf(*ticked).failure == ComponentCallFailure::LoopReentered);
    REQUIRE(ran.has_value());
    CHECK(failureOf(*ran).failure == ComponentCallFailure::LoopReentered);
    REQUIRE(other.has_value());
    CHECK(other->state() == PendingState::Returned);
    CHECK(u32Of(other->takeResults()) == 0);
    CHECK_FALSE(rig.store->isLockedDown());
}

TEST_CASE("AsyncHost.reentrantCallNeedingTopLevelLoopTraps")
{
    // From a synchronous host function, a call of an async export whose task waits on a subtask that only the
    // host could resolve: the nested call runs its callee instance's loop only, which cannot block.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    rig.host = [](HostComponentContext&, Values, Completion const&) -> HostResult {
        return {};
    };
    auto nested = std::optional<CallResult> {};
    rig.probe = [&](HostComponentContext&) -> HostResult {
        nested = rig.call("async");
        return {};
    };
    std::ignore = rig.call("probe");
    REQUIRE(nested.has_value());
    auto const trap = trapOf(*nested);
    CHECK(trap.code == TrapCode::BlockSync);
    CHECK(trap.message() == "cannot block a synchronous task before returning");
}

TEST_CASE("AsyncHost.deferToNextTurnRunsBeforeThreads")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto events = std::vector<int> {};
    auto deferred = std::optional<std::expected<void, isoline::component::canonical::Trap>> {};
    rig.before = [&](HostComponentContext& context) -> HostResult {
        deferred = context.deferToNextTurn([&events](HostComponentContext&) -> HostResult {
            events.push_back(1);
            return {};
        });
        return {};
    };
    rig.after = [&](HostComponentContext&) -> HostResult {
        events.push_back(2);
        return {};
    };
    auto pending = rig.callAsync("run");
    REQUIRE(deferred.has_value());
    CHECK(deferred->has_value());
    CHECK(events.empty());
    CHECK(rig.store->runUntil(pending) == RunOutcome::Done);
    CHECK(events == std::vector<int> { 1, 2 });
    CHECK(pending.state() == PendingState::Returned);
}

TEST_CASE("AsyncHost.deferredWorkIsNoLongerOutstandingWhileItRuns")
{
    // A deferred work releases its record before it runs (carry 6): it is outstanding until then, and no
    // longer while the host's code runs, which may run a loop that waits for what is outstanding.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto outstandingWhileRunning = std::optional<uint32_t> {};
    rig.probe = [&](HostComponentContext& context) -> HostResult {
        std::ignore = context.deferToNextTurn([&](HostComponentContext& inner) -> HostResult {
            outstandingWhileRunning = inner.store().runtime().completions().outstanding();
            return {};
        });
        return {};
    };
    auto pending = rig.callAsync("probe");
    CHECK(pending.state() == PendingState::Returned);
    CHECK(rig.store->runtime().completions().outstanding() == 1);
    CHECK(rig.store->tick() == TickResult::Idle);
    CHECK(outstandingWhileRunning == 0U);
    CHECK(rig.store->tick() == TickResult::Idle);
}

TEST_CASE("AsyncHost.workCallUnderTickRunsOnlyItsCalleesInstance")
{
    // tick() is an entry of its own (carry 1): a deferred work's call of an export is nested, and runs only
    // its callee instance's loop, never the thread of another call the work's own drain made ready.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    auto stateAfterNested = std::optional<PendingState> {};
    auto nested = std::optional<std::expected<Values, ComponentCallError>> {};
    auto pending = std::optional<PendingCall> {};
    rig.host = [&](HostComponentContext& context, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        std::ignore = context.deferToNextTurn([&](HostComponentContext&) -> HostResult {
            // Readies `async`'s thread in the nested loop's drain, which it must not run.
            kept->resolve(returning(4));
            nested = rig.call("run");
            stateAfterNested = pending->state();
            return {};
        });
        return {};
    };
    pending.emplace(rig.callAsync("async"));
    CHECK(rig.store->tick() == TickResult::Ran);
    REQUIRE(nested.has_value());
    CHECK(nested->has_value());
    CHECK(stateAfterNested == PendingState::Running);
    CHECK(rig.store->runUntil(*pending) == RunOutcome::Done);
    CHECK(u32Of(pending->takeResults()) == packed(StartedAtOne, ReturnedState, 4));
}

TEST_CASE("AsyncHost.detachedHostCallStaysOutstandingAndItsFailureLocksDown")
{
    // A PendingCall's end detaches its call, which runs on (carry 3): the host may still settle it, so the
    // loop waits for it rather than call the store idle, and a failure it settles with is the store's, as
    // Wasmtime's event loop returns a host task's error whoever awaits it.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    std::ignore = rig.callAsync("host");
    CHECK(rig.store->tick() == TickResult::AwaitingHost);
    kept->fail(embedderFailure(5));
    auto const ticked = rig.store->tick();
    auto const error = failureOf(ticked);
    CHECK(error.failure == ComponentCallFailure::HostFailure);
    auto const* const failure = std::get_if<isoline::api::HostFailure>(&error.detail);
    REQUIRE(failure != nullptr);
    CHECK(failure->code == 5);
    CHECK(rig.store->isLockedDown());
}

TEST_CASE("AsyncHost.detachedHostCallsResultsAreNeverBuilt")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    std::ignore = rig.callAsync("host");
    auto built = false;
    kept->resolve([&built](ValueBuilder& results) -> HostResult {
        built = true;
        results.scalar(uint32_t { 1 });
        return {};
    });
    CHECK(rig.store->tick() == TickResult::Idle);
    CHECK_FALSE(built);
    CHECK_FALSE(rig.store->isLockedDown());
}

TEST_CASE("AsyncHost.detachedGuestCallRunsOn")
{
    // A PendingCall's end lets go of an exported guest function's call, which runs on: its task still reports
    // to the store's record, which discards what it returns, so that its task.return does not trap
    // CannotEnter and the store goes on (fix round 1, C1).
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    std::ignore = rig.callAsync("async");
    REQUIRE(kept != nullptr);
    CHECK(rig.store->tick() == TickResult::AwaitingHost);
    kept->resolve(returning(4));
    kept.reset();
    CHECK(rig.store->tick() == TickResult::Ran);
    CHECK(rig.store->tick() == TickResult::Idle);
    CHECK_FALSE(rig.store->isLockedDown());
    CHECK(rig.store->runtime().completions().outstanding() == 0);
    // Its record ended with the call's resolution: nobody holds the handle.
    CHECK(rig.store->pendingCallCount() == 0);
    CHECK(u32Of(rig.call("probe")) == 0);
}

TEST_CASE("AsyncHost.detachedGuestCallsOwnIsDestroyedOnce")
{
    // The own a dropped handle's guest call returns is discarded with its results: orphaned to the store,
    // which destroys it at its end, once.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    std::ignore = rig.callAsync("pass-own");
    REQUIRE(kept != nullptr);
    kept->resolve(returning(1));
    kept.reset();
    CHECK(rig.store->tick() == TickResult::Ran);
    CHECK(rig.store->tick() == TickResult::Idle);
    CHECK_FALSE(rig.store->isLockedDown());
    CHECK(rig.destructor->destroyed == 0);
    rig.store.reset();
    CHECK(rig.destructor->destroyed == 1);
}

TEST_CASE("AsyncHost.detachedGuestCallEndsWithTheStore")
{
    // A dropped handle's guest call that never resolves keeps its record in the store, which ends with it,
    // the guest still blocked; the host settling it afterwards does nothing.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    std::ignore = rig.callAsync("pass-own");
    CHECK(rig.store->tick() == TickResult::AwaitingHost);
    rig.store.reset();
    REQUIRE(kept != nullptr);
    kept->resolve(returning(1));
    kept.reset();
    CHECK(rig.destructor->destroyed == 0);
}

TEST_CASE("AsyncHost.detachedUnstartedGuestCallStartsLater")
{
    // From a host function, a call of an export whose instance is held exclusively cannot start yet; its
    // handle dropped there, the outer loop still starts it later, with the arguments the store keeps, rather
    // than trap CannotEnter in Task::start (C1).
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto befores = 0;
    auto afters = 0;
    auto beforesAtStart = 0;
    auto startedState = std::optional<PendingState> {};
    rig.before = [&](HostComponentContext& context) -> HostResult {
        if (++befores > 1)
            return {};
        auto const run = rig.function("run");
        auto started = context.store().callAsync(run, rig.argumentsOf(run));
        beforesAtStart = befores;
        if (started)
            startedState = started->state();
        return {};
    };
    rig.after = [&](HostComponentContext&) -> HostResult {
        ++afters;
        return {};
    };
    auto pending = rig.callAsync("run");
    CHECK(rig.store->runUntil(pending) == RunOutcome::Done);
    CHECK(startedState == PendingState::Running);
    CHECK(beforesAtStart == 1);
    auto turns = 0;
    while (turns < 16 && rig.store->tick() == TickResult::Ran)
        ++turns;
    CHECK(rig.store->tick() == TickResult::Idle);
    CHECK(befores == 2);
    CHECK(afters == 2);
    CHECK_FALSE(rig.store->isLockedDown());
}

TEST_CASE("AsyncHost.cancelUnstartedGuestCallee")
{
    // A guest callee that has not started is cancelled at once (M3): it never runs, and its arguments go
    // back.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto befores = 0;
    auto cancelled = std::optional<std::expected<void, ComponentCallError>> {};
    auto stateAfter = std::optional<PendingState> {};
    auto taken = std::optional<ComponentCallFailure> {};
    rig.before = [&](HostComponentContext& context) -> HostResult {
        if (++befores > 1)
            return {};
        auto const run = rig.function("run");
        auto started = context.store().callAsync(run, rig.argumentsOf(run));
        if (!started)
            return {};
        cancelled = started->cancel();
        stateAfter = started->state();
        if (auto results = started->takeResults(); !results)
            taken = results.error().failure;
        return {};
    };
    auto pending = rig.callAsync("run");
    CHECK(rig.store->runUntil(pending) == RunOutcome::Done);
    REQUIRE(cancelled.has_value());
    CHECK(cancelled->has_value());
    CHECK(stateAfter == PendingState::Cancelled);
    CHECK(taken == ComponentCallFailure::Cancelled);
    CHECK(rig.store->tick() == TickResult::Idle);
    CHECK(befores == 1);
    CHECK_FALSE(rig.store->isLockedDown());
}

TEST_CASE("AsyncHost.cancelStartedCancellableGuestCallee")
{
    // A started guest callee in a cancellable wait learns of the request as the reference says (M3): its
    // callback is told, and cancels the task, which resolves cancelled. Nothing else does that, so a cancel
    // that did nothing leaves the call Running.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto pending = rig.callAsync("cancellable");
    CHECK(pending.state() == PendingState::Running);
    REQUIRE(pending.cancel().has_value());
    // The loop never waits (tick()), so a cancel that did nothing fails here instead of blocking.
    while (rig.store->tick() == TickResult::Ran)
    {
    }
    CHECK(pending.state() == PendingState::Cancelled);
    CHECK_FALSE(rig.store->isLockedDown());
}

TEST_CASE("AsyncHost.cancelStartedGuestCallee")
{
    // A started guest callee that cannot be cancelled where it waits is not (M3): `async` waits without
    // being cancellable, so it returns anyway once the host resolved.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    auto pending = rig.callAsync("async");
    REQUIRE(pending.cancel().has_value());
    CHECK(pending.state() == PendingState::Running);
    REQUIRE(kept != nullptr);
    kept->resolve(returning(4));
    kept.reset();
    CHECK(rig.store->runUntil(pending) == RunOutcome::Done);
    CHECK(pending.state() == PendingState::Returned);
    CHECK(u32Of(pending.takeResults()) == packed(StartedAtOne, ReturnedState, 4));
    CHECK_FALSE(rig.store->isLockedDown());
}

TEST_CASE("AsyncHost.callAsyncWithoutRoomForArgumentsRefuses")
{
    // A budget with room for the arguments but not for the copy callAsync() keeps refuses the call, nothing
    // having run, and leaves the store as it was (M2): it is not locked down, and its loop still runs. The
    // budget is what an unlimited store has live once the arguments are built, so any charge for the copy
    // exceeds it.
    isoline::fiber::testing::requireFiberBackends();
    // The budget is one byte short of what an unlimited store has live while it keeps the copy: it holds the
    // arguments and every store's own bytes, but not the copy, whatever it is charged.
    auto const room = [] {
        auto probe = Rig {};
        auto const exported = probe.function("host");
        auto const args = probe.argumentsOf(exported);
        auto const before = probe.store->runtime().liveBytes()->live();
        auto const started = probe.store->callAsync(exported, args);
        REQUIRE(started.has_value());
        auto const kept = probe.store->runtime().liveBytes()->live();
        REQUIRE(kept > before);
        return kept - 1;
    }();
    auto rig = Rig { isoline::component::ComponentLimits { .maxLiveValueBytes = room } };
    auto const exported = rig.function("host");
    auto const args = rig.argumentsOf(exported);
    auto const refused = rig.store->callAsync(exported, args);
    auto const error = failureOf(refused);
    CHECK(error.failure == ComponentCallFailure::NoRoomForArguments);
    auto const* const trap = std::get_if<isoline::component::canonical::Trap>(&error.detail);
    REQUIRE(trap != nullptr);
    CHECK(trap->code == TrapCode::LiveValueBytes);
    CHECK(rig.starts == 0);
    CHECK(rig.store->pendingCallCount() == 0);
    CHECK_FALSE(rig.store->isLockedDown());
    CHECK(rig.store->tick() == TickResult::Idle);
}

TEST_CASE("AsyncHost.refusedCallAsyncLeavesTheOwnsWithTheHost")
{
    // A callAsync() refused for want of room for its copy (M4) leaves the host holding each own it passed,
    // as it did before the call: the embedder goes on using the handle.
    isoline::fiber::testing::requireFiberBackends();
    // The own and fifteen u32 for `take-own`; none when the budget has no room for them.
    using Built = std::optional<std::pair<isoline::component::api::ResourceValue, Values>>;
    auto const arguments = [](Rig& rig) -> Built {
        auto const own =
            rig.store->hostResource(rig.resource, 5, isoline::component::canonical::Ownership::Own);
        if (!own)
            return std::nullopt;
        auto builder = rig.instance->argumentsFor(rig.function("take-own"));
        REQUIRE(builder.has_value());
        builder->resource(*own);
        for (auto const value: std::views::iota(uint32_t { 1 }, uint32_t { 16 }))
            builder->scalar(value);
        auto built = builder->finish();
        if (!built)
            return std::nullopt;
        return std::pair { *own, std::move(*built) };
    };
    // The smallest budget the arguments fit in: building them takes a little more than they stay, and the
    // call releases the host's entry of the own, which frees less than the copy of fifteen u32 needs, so a
    // store with that budget has no room for the copy. The search starts well below what they take.
    auto const needed = [&] {
        auto probe = Rig {};
        auto const built = arguments(probe);
        REQUIRE(built.has_value());
        return probe.store->runtime().liveBytes()->live();
    }();
    auto rig = std::optional<Rig> {};
    auto built = Built {};
    for (auto const limit: std::views::iota(needed - 64, needed + 2048))
    {
        built.reset();
        rig.emplace(isoline::component::ComponentLimits { .maxLiveValueBytes = limit });
        built = arguments(*rig);
        if (built)
            break;
    }
    REQUIRE(built.has_value());
    auto const& [own, args] = *built;
    CHECK(rig->store->hostHolds(own) == 1);
    CHECK(failureOf(rig->store->callAsync(rig->function("take-own"), args)).failure
          == ComponentCallFailure::NoRoomForArguments);
    CHECK(rig->store->hostHolds(own) == 1);
    CHECK_FALSE(rig->store->isLockedDown());
    REQUIRE(rig->store->drop(own).has_value());
    CHECK(rig->destructor->destroyed == 1);
}

TEST_CASE("AsyncHost.failingDeferredWorkLocksDown")
{
    // A deferred work fails as a host function does (M4): the turn returns its failure, and the store locks
    // down.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    rig.probe = [&](HostComponentContext& context) -> HostResult {
        std::ignore = context.deferToNextTurn(
            [](HostComponentContext&) -> HostResult { return std::unexpected { embedderFailure(11) }; });
        return {};
    };
    std::ignore = rig.callAsync("probe");
    auto const ticked = rig.store->tick();
    auto const error = failureOf(ticked);
    CHECK(error.failure == ComponentCallFailure::HostFailure);
    auto const* const failure = std::get_if<isoline::api::HostFailure>(&error.detail);
    REQUIRE(failure != nullptr);
    CHECK(failure->code == 11);
    CHECK(rig.store->isLockedDown());
}

TEST_CASE("AsyncHost.completionAfterStoreDropIsIgnored")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    auto pending = rig.callAsync("async");
    rig.store.reset();
    kept->resolve(returning(1));
    CHECK(pending.state() == PendingState::Failed);
    CHECK(failureOf(pending.takeResults()).failure == ComponentCallFailure::StoreDeleted);
    CHECK(failureOf(pending.cancel()).failure == ComponentCallFailure::StoreDeleted);
}

namespace
{

/// A store waker counting its wakes, from any thread.
class CountingStoreWaker final: public IStoreWaker
{
  public:
    void wake() noexcept override { wakes.fetch_add(1, std::memory_order_relaxed); }

    std::atomic<uint32_t> wakes { 0 }; ///< How often it was woken.
};

} // namespace

TEST_CASE("AsyncHost.storeWakerHearsACompletionFromAnotherThread", "[threading]")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const waker = std::make_shared<CountingStoreWaker>();
    auto rig = Rig { {}, waker };
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    auto pending = rig.callAsync("async");
    CHECK(rig.store->tick() == TickResult::AwaitingHost);
    auto const before = waker->wakes.load();
    {
        auto const resolver = JoiningThread { [&kept] {
            kept->resolve(returning(9));
            kept.reset();
        } };
    }
    // The completion arrived: an embedder's event loop, woken, ticks the store on.
    CHECK(waker->wakes.load() > before);
    CHECK(rig.store->runUntil(pending) == RunOutcome::Done);
    CHECK(u32Of(pending.takeResults()) == packed(StartedAtOne, ReturnedState, 9));
}

TEST_CASE("AsyncHost.storeWakerSilentOnceTheStoreIsGone")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const waker = std::make_shared<CountingStoreWaker>();
    auto rig = Rig { {}, waker };
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    auto pending = rig.callAsync("async");
    rig.instance.reset();
    rig.store.reset();
    auto const before = waker->wakes.load();
    kept->resolve(returning(1));
    kept.reset();
    CHECK(waker->wakes.load() == before);
    // The store let go of its waker: the embedder's is the last reference.
    CHECK(waker.use_count() == 1);
}

TEST_CASE("AsyncHost.untakenResultsEndWithTheStore")
{
    // A PendingCall's results, never taken, end with the store, before the owns the host holds are destroyed
    // (carry 5): the own among them is destroyed once, and the handle outliving the store reads nothing of
    // it.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto pending = rig.callAsync("host-own");
    CHECK(pending.state() == PendingState::Returned);
    rig.store.reset();
    CHECK(rig.destructor->destroyed == 1);
    CHECK(pending.state() == PendingState::Failed);
}

TEST_CASE("AsyncHost.takenResultsAreTheHosts")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto pending = rig.callAsync("host-own");
    auto results = pending.takeResults();
    REQUIRE(results.has_value());
    auto const own = results->root(0).resource();
    CHECK(rig.store->hostHolds(own) == 1);
    REQUIRE(rig.store->drop(own).has_value());
    CHECK(rig.destructor->destroyed == 1);
}

TEST_CASE("AsyncHost.callAsyncRefusesAsCallDoes")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto other = Rig {};
    auto const foreign = other.function("sync");
    CHECK(failureOf(rig.store->callAsync(foreign, other.argumentsOf(foreign))).failure
          == ComponentCallFailure::ForeignFunction);
    // A call of another store, though this store has one of the same id.
    auto const mine = rig.callAsync("sync");
    auto pending = other.callAsync("sync");
    CHECK(failureOf(rig.store->runUntil(pending)).failure == ComponentCallFailure::ForeignFunction);
    auto const exported = rig.function("sync");
    CHECK(failureOf(rig.store->callAsync(exported, other.argumentsOf(foreign))).failure
          == ComponentCallFailure::ArgumentMismatch);
    CHECK_FALSE(rig.store->isLockedDown());
    auto moved = std::move(pending);
    CHECK(moved.state() == PendingState::Returned);
}

TEST_CASE("AsyncHost.pendingCallMoves")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = std::vector<Completion> {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept.push_back(std::move(completion));
        return {};
    };
    auto first = rig.callAsync("async");
    auto second = rig.callAsync("cancellable");
    // What a move leaves behind is part of the contract, read through a name of its own.
    auto& emptied = second;
    CHECK(rig.store->pendingCallCount() == 2);
    // Assigned over, the first call is let go; the second is the first handle's now.
    first = std::move(second);
    REQUIRE(first.cancel().has_value());
    CHECK(rig.store->tick().has_value());
    CHECK(first.state() == PendingState::Cancelled);
    CHECK(failureOf(first.takeResults()).failure == ComponentCallFailure::Cancelled);

    // Assigned to itself, a handle keeps its call.
    auto& same = first;
    first = std::move(same);
    CHECK(first.state() == PendingState::Cancelled);

    // Moved from, it holds no call: nothing to take, nothing to cancel.
    auto const third = std::move(first);
    CHECK(third.state() == PendingState::Cancelled);
    CHECK(emptied.state() == PendingState::Failed);
    CHECK(failureOf(emptied.takeResults()).failure == ComponentCallFailure::NotResolved);
    CHECK(emptied.cancel().has_value());
}

TEST_CASE("AsyncHost.aLockedDownStoreRefusesEachOperation")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    auto pending = rig.callAsync("host");
    auto const exported = rig.function("sync");
    auto const arguments = rig.argumentsOf(exported);
    CHECK(pending.state() == PendingState::Running);
    rig.probe = [](HostComponentContext&) -> HostResult {
        return std::unexpected { embedderFailure(1) };
    };
    std::ignore = rig.call("probe");
    REQUIRE(rig.store->isLockedDown());
    CHECK(pending.state() == PendingState::Failed);
    CHECK(failureOf(pending.takeResults()).failure == ComponentCallFailure::LockedDown);
    CHECK(failureOf(pending.cancel()).failure == ComponentCallFailure::LockedDown);
    CHECK(failureOf(rig.store->runUntil(pending)).failure == ComponentCallFailure::LockedDown);
    CHECK(failureOf(rig.store->tick()).failure == ComponentCallFailure::LockedDown);
    CHECK(failureOf(rig.store->callAsync(exported, arguments)).failure == ComponentCallFailure::LockedDown);
}

TEST_CASE("AsyncHost.aMovedFromStoreRefusesEachOperation")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto const pending = rig.callAsync("sync");
    auto const exported = rig.function("sync");
    auto const arguments = rig.argumentsOf(exported);
    CHECK(rig.store->pendingCallCount() == 1);
    auto const held = rig.store->used(isoline::api::Limit::InstanceBytes);
    auto const moved = ComponentStore { std::move(*rig.store) };
    // It holds nothing of any limit, nor values; the other has all of it.
    CHECK(held > 0);
    CHECK(rig.store->used(isoline::api::Limit::InstanceBytes) == 0);
    CHECK(moved.used(isoline::api::Limit::InstanceBytes) == held);
    CHECK(rig.store->liveValues().expired());
    CHECK_FALSE(moved.liveValues().expired());
    CHECK(rig.store->pendingCallCount() == 0);
    CHECK(moved.pendingCallCount() == 1);
    CHECK(failureOf(rig.store->tick()).failure == ComponentCallFailure::StoreDeleted);
    CHECK(failureOf(rig.store->runUntil(pending)).failure == ComponentCallFailure::StoreDeleted);
    CHECK(failureOf(rig.store->callAsync(exported, arguments)).failure == ComponentCallFailure::StoreDeleted);
    CHECK(pending.state() == PendingState::Returned);
}

TEST_CASE("AsyncHost.resultsPastMaxHostOwnsLockDown")
{
    // The own the call returned joins the host's when it is taken: one more than the host may hold.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig { isoline::component::ComponentLimits { .maxHostOwns = 1 } };
    auto pending = rig.callAsync("host-own");
    REQUIRE(pending.state() == PendingState::Returned);
    REQUIRE(
        rig.store->hostResource(rig.resource, 6, isoline::component::canonical::Ownership::Own).has_value());
    CHECK(trapOf(pending.takeResults()).code == TrapCode::HostOwns);
    CHECK(rig.store->isLockedDown());
    // Both the result's resource and the host's own end with the store, once each.
    rig.store.reset();
    CHECK(rig.destructor->destroyed == 2);
}

TEST_CASE("AsyncHost.argumentsPastMaxHostOwnsFailTheCall")
{
    // The own the guest passes joins the host's as the function starts: the host holds its one own already.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig { isoline::component::ComponentLimits { .maxHostOwns = 1 } };
    rig.host = [&](HostComponentContext& context, Values, Completion const& completion) -> HostResult {
        if (!context.newOwn(rig.resource, 6))
            return std::unexpected { embedderFailure(98) };
        completion->resolve(returning(0));
        return {};
    };
    CHECK(failureOf(rig.call("give")).failure == ComponentCallFailure::ResourceExhausted);
    CHECK(rig.takes == 0);
    CHECK(rig.store->isLockedDown());

    auto roomy = Rig {};
    CHECK(u32Of(roomy.call("give")) == 0);
    CHECK(roomy.takes == 1);
}

TEST_CASE("AsyncHost.callAsyncOfAnOwnPassedTwiceIsRefused")
{
    // Each own is the host's once: a released handle is none to pass.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto const own = rig.store->hostResource(rig.resource, 5, isoline::component::canonical::Ownership::Own);
    REQUIRE(own.has_value());
    auto const taking = rig.function("take-own");
    auto builder = rig.instance->argumentsFor(taking);
    REQUIRE(builder.has_value());
    builder->resource(*own);
    for (auto const value: std::views::iota(uint32_t { 1 }, uint32_t { 16 }))
        builder->scalar(value);
    auto const built = builder->finish();
    REQUIRE(built.has_value());
    REQUIRE(rig.store->callAsync(taking, *built).has_value());
    CHECK(failureOf(rig.store->callAsync(taking, *built)).failure == ComponentCallFailure::ArgumentMismatch);
    CHECK_FALSE(rig.store->isLockedDown());
}

TEST_CASE("AsyncHost.callAsyncOfAReexportedHostFunctionReturnsAtOnce")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto calls = 0;
    rig.probe = [&](HostComponentContext&) -> HostResult {
        ++calls;
        return {};
    };
    auto pending = rig.callAsync("host-probe");
    CHECK(calls == 1);
    REQUIRE(pending.state() == PendingState::Returned);
    auto const results = pending.takeResults();
    REQUIRE(results.has_value());
    CHECK(results->rootCount() == 0);
}

TEST_CASE("AsyncHost.aCallDroppedUnderItsProducerResolvesNobody")
{
    // The results' producer is host code, under which the embedder may let go of the call: what it built goes
    // to nobody.
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    auto kept = Completion {};
    rig.host = [&](HostComponentContext&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    };
    auto pending = std::optional { rig.callAsync("host") };
    auto produced = 0;
    kept->resolve([&](ValueBuilder& results) -> HostResult {
        ++produced;
        pending.reset();
        results.scalar(uint32_t { 9 });
        return {};
    });
    kept.reset();
    CHECK(rig.store->tick().has_value());
    CHECK(produced == 1);
    CHECK(rig.store->pendingCallCount() == 0);
    CHECK_FALSE(rig.store->isLockedDown());
    CHECK(rig.store->tick() == TickResult::Idle);
}

TEST_CASE("AsyncHost.deferToNextTurnRefusals")
{
    isoline::fiber::testing::requireFiberBackends();
    using Deferred = std::optional<std::expected<void, isoline::component::canonical::Trap>>;
    auto const nothing = [](HostComponentContext&) -> HostResult {
        return {};
    };

    SECTION("a store locked down under the caller")
    {
        auto rig = Rig {};
        auto deferred = Deferred {};
        auto nested = false;
        rig.probe = [&](HostComponentContext& context) -> HostResult {
            if (nested)
                return std::unexpected { embedderFailure(1) };
            nested = true;
            std::ignore = rig.call("probe");
            deferred = context.deferToNextTurn(nothing);
            return {};
        };
        std::ignore = rig.call("probe");
        REQUIRE(deferred.has_value());
        REQUIRE_FALSE(deferred->has_value());
        CHECK(deferred->error().code == TrapCode::CannotEnter);
    }

    SECTION("a budget with no room for its record")
    {
        auto rig = Rig { isoline::component::ComponentLimits { .maxLiveValueBytes = 4096 } };
        auto deferred = Deferred {};
        rig.probe = [&](HostComponentContext& context) -> HostResult {
            // Every deferral keeps its record until the next turn: the budget ends before the tries do.
            for ([[maybe_unused]] auto const attempt: std::views::iota(0, 4096))
                if (deferred = context.deferToNextTurn(nothing); !deferred->has_value())
                    return {};
            return {};
        };
        std::ignore = rig.call("probe");
        REQUIRE(deferred.has_value());
        REQUIRE_FALSE(deferred->has_value());
        CHECK(deferred->error().code == TrapCode::LiveValueBytes);
    }
}

TEST_CASE("AsyncHost.secondSettleIsAContractViolation", "[.contract]")
{
    // Hidden: CTest runs it alone and expects the report
    // (isoline_component_contract_async_host_settled_twice).
    ReportedContractChecks const checks;
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    rig.host = [](HostComponentContext&, Values, Completion const& completion) -> HostResult {
        completion->resolve(returning(1));
        completion->resolve(returning(2));
        return {};
    };
    std::ignore = rig.call("sync");
    std::puts("contract-test: the check let the second settlement through");
    FAIL("a completion was settled twice without a contract violation");
}

TEST_CASE("AsyncHost.cancelledWithoutRequestIsAContractViolation", "[.contract]")
{
    // Hidden: CTest runs it alone and expects the report
    // (isoline_component_contract_async_host_cancelled_unasked).
    ReportedContractChecks const checks;
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig {};
    rig.host = [](HostComponentContext&, Values, Completion const& completion) -> HostResult {
        completion->cancelled();
        return {};
    };
    std::ignore = rig.call("sync");
    std::puts("contract-test: the check let the cancellation through");
    FAIL("a completion nobody asked to cancel was cancelled without a contract violation");
}

namespace
{

/// A component over the host's sync-typed `wait: func(x: u32) -> u32`, which the host implements as a
/// blocking host function. `sync` (sync-typed, lifted synchronously) and `callback` (async-typed, lifted with
/// a callback) each lower `wait` synchronously with 7 and return its result.
constexpr auto BlockingGuest = std::string_view { R"((component
  (import "wait" (func $wait (param "x" u32) (result u32)))
  (core func $wait (canon lower (func $wait)))
  (core func $return (canon task.return (result u32)))
  (core module $m
    (import "" "wait" (func $wait (param i32) (result i32)))
    (import "" "return" (func $return (param i32)))
    (func (export "sync") (result i32) (call $wait (i32.const 7)))
    (func (export "callback") (result i32) (call $return (call $wait (i32.const 7))) (i32.const 0))
    (func (export "callback-cb") (param i32 i32 i32) (result i32) (unreachable)))
  (core instance $i (instantiate $m (with "" (instance
    (export "wait" (func $wait))
    (export "return" (func $return))))))
  (func (export "sync") (result u32) (canon lift (core func $i "sync")))
  (func (export "callback") async (result u32)
    (canon lift (core func $i "callback") async (callback (core func $i "callback-cb")))))
)" };

/// A store of BlockingGuest whose `wait` keeps its completion for the test to settle.
struct BlockingRig
{
    BlockingRig()
    {
        auto const u32 = linker.types().primitive(isoline::component::types::ValueKind::U32);
        require(linker.defineAsyncFunction(
            "wait",
            FunctionTypeSpec { .params = { { "x", u32 } }, .result = u32, .asyncness = Asyncness::Sync },
            std::make_shared<AsyncBody>([this](HostComponentContext&, Values args, Completion completion) {
                argument = args.root(0).scalar<uint32_t>();
                if (onStart)
                    onStart(std::move(completion));
                else
                    kept = std::move(completion);
                return HostResult {};
            })));
        instance = instanceOf(store->instantiate(component, linker));
    }

    /// Starts the export @p name (REQUIREd to start).
    [[nodiscard]] PendingCall callAsync(std::string_view name) const
    {
        auto const exported = lookup(*instance, name);
        REQUIRE(exported.has_value());
        auto builder = instance->argumentsFor(*exported);
        REQUIRE(builder.has_value());
        auto built = builder->finish();
        REQUIRE(built.has_value());
        auto started = store->callAsync(*exported, *built);
        REQUIRE(started.has_value());
        return std::move(*started);
    }

    ApiHarness harness {};
    isoline::component::api::Component component { harness.load(
        componentText(BlockingGuest),
        ComponentConfig { .features = asyncOptions(isoline::api::ExecutionEngine::Reference).features }) };
    Linker linker { ComponentConfig {} };
    std::unique_ptr<ComponentStore> store { std::make_unique<ComponentStore>(harness.store()) };
    std::optional<ComponentInstance> instance {};
    Completion kept {};                         ///< The completion of `wait`'s call, once it started.
    std::function<void(Completion)> onStart {}; ///< Takes the completion instead of `kept`, when set.
    std::optional<uint32_t> argument {};        ///< What `wait` was passed.
};

} // namespace

TEST_CASE("AsyncHost.blockingHostFunctionSuspendsACallbackTask")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = BlockingRig {};
    auto pending = rig.callAsync("callback");
    // The guest waits on its own thread: the store's turn returns, awaiting the host, rather than blocking.
    CHECK(rig.store->tick() == TickResult::AwaitingHost);
    REQUIRE(rig.kept != nullptr);
    CHECK(rig.argument == 7U);
    CHECK(pending.state() == PendingState::Running);
    rig.kept->resolve(returning(9));
    rig.kept.reset();
    CHECK(rig.store->runUntil(pending) == RunOutcome::Done);
    REQUIRE(pending.state() == PendingState::Returned);
    CHECK(u32Of(pending.takeResults()) == 9);
    CHECK_FALSE(rig.store->isLockedDown());
}

TEST_CASE("AsyncHost.blockingHostFunctionSuspendsASyncLiftedExport", "[threading]")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = BlockingRig {};
    auto const watchdog = Watchdog { rig.store->interrupter(), Deadline };
    auto resolver = JoiningThread {};
    rig.onStart = [&resolver](Completion completion) {
        resolver = JoiningThread { [completion = std::move(completion)] {
            std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
            completion->resolve(returning(11));
        } };
    };
    // A sync-lifted export's call waits on its caller's stack until the host completes the blocking call.
    auto const exported = lookup(*rig.instance, "sync");
    REQUIRE(exported.has_value());
    auto builder = rig.instance->argumentsFor(*exported);
    REQUIRE(builder.has_value());
    auto built = builder->finish();
    REQUIRE(built.has_value());
    CHECK(u32Of(rig.instance->call(*exported, *built)) == 11);
    CHECK(rig.argument == 7U);
}
