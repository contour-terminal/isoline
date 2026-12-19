// SPDX-License-Identifier: Apache-2.0
// The store's asynchronous host calls below the API (P12 D11): a guest's synchronous and asynchronous lowers
// of a host function that completes later, from any thread, fails, is cancelled or never completes, and the
// completions that arrive when nobody waits for them any more.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <functional>
#include <latch>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/Completions.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/HostCalls.hpp>
#include <isoline/component/runtime/PassedValues.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/testing/StackThread.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/component/runtime/testing/Watchdog.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/testing/ReportedContractChecks.hpp>
#include <isoline/testing/JoiningThread.hpp>

using isoline::component::canonical::TrapCode;
using isoline::component::canonical::ValueBuilder;
using isoline::component::canonical::Values;
using isoline::component::runtime::CallError;
using isoline::component::runtime::CancelHandle;
using isoline::component::runtime::CompletionHandle;
using isoline::component::runtime::ComponentStore;
using isoline::component::runtime::HostCompletion;
using isoline::component::runtime::IAsyncHostCallee;
using isoline::component::runtime::ICompletionWork;
using isoline::component::runtime::ITaskCaller;
using isoline::component::runtime::PassedValues;
using isoline::component::runtime::ResolvedImports;
using isoline::component::runtime::StoreState;
using isoline::component::runtime::Subtask;
using isoline::component::runtime::testing::ArgumentOwnership;
using isoline::component::runtime::testing::asyncOptions;
using isoline::component::runtime::testing::call;
using isoline::component::runtime::testing::CallOutcome;
using isoline::component::runtime::testing::componentOfText;
using isoline::component::runtime::testing::embedderFailure;
using isoline::component::runtime::testing::Engines;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::HarnessOptions;
using isoline::component::runtime::testing::trapCodeOf;
using isoline::component::runtime::testing::u32Result;
using isoline::component::runtime::testing::Watchdog;
using isoline::runtime::testing::ReportedContractChecks;
using isoline::testing::JoiningThread;

namespace
{

/// The longest a test waits before it fails.
constexpr auto Deadline = std::chrono::seconds { 10 };

/// How long a racing case runs at most, whatever its round count.
constexpr auto StressBudget = std::chrono::milliseconds { 500 };

using HostResult = std::expected<void, isoline::api::HostFailure>;
using Completion = std::shared_ptr<HostCompletion>;

/// An asynchronous host function `async func(x: u32) -> u32` running a test's body.
class AsyncHost final: public IAsyncHostCallee
{
  public:
    using Body = std::function<HostResult(ComponentStore&, Values, Completion)>;

    explicit AsyncHost(Body body): _body { std::move(body) } {}

    [[nodiscard]] HostResult start(ComponentStore& store,
                                   Values args,
                                   Completion completion) noexcept override
    {
        ++starts;
        return _body(store, std::move(args), std::move(completion));
    }

    void argumentEndsSettled(ComponentStore&,
                             std::span<isoline::component::canonical::EndValue const>) noexcept override
    {
    }

    uint32_t starts = 0; ///< How often it started.

  private:
    Body _body;
};

/// A component whose exports call its import `host: async func(x: u32) -> u32` with 7: `sync` (async-typed)
/// and `typed` (sync-typed) lower it synchronously and return its result; `async` lowers it asynchronously,
/// waits for the subtask when it did not return at once, and returns the lower's status, the subtask's last
/// state and the result, packed; `cancel` cancels the subtask, synchronously, and packs the same, as does
/// `cancel-async`, whose cancel does not wait (a cancel that would block traps at the drop after it); `leave`
/// returns 0 with the subtask unresolved; `leave-then-trap` traps then. `trap`, of another instance, runs on
/// its caller's stack. `relay` (async-typed), of a third, lowers `typed` synchronously and returns its
/// result: `typed`'s sync-callee loop then runs on the relay's fiber.
constexpr auto HostCaller = std::string_view { R"((component
  (import "host" (func $host async (param "x" u32) (result u32)))
  (component $Trap
    (core module $m (func (export "trap") unreachable))
    (core instance $i (instantiate $m))
    (func (export "trap") (canon lift (core func $i "trap"))))
  (instance $trap (instantiate $Trap))
  (component $Guest
    (import "host" (func $host async (param "x" u32) (result u32)))
    (core module $libc (memory (export "mem") 1))
    (core instance $libc (instantiate $libc))
    (alias core export $libc "mem" (core memory $mem))
    (core func $host-sync (canon lower (func $host)))
    (core func $host-async (canon lower (func $host) async (memory $mem)))
    (core func $return (canon task.return (result u32)))
    (core func $set-new (canon waitable-set.new))
    (core func $join (canon waitable.join))
    (core func $wait (canon waitable-set.wait (memory $mem)))
    (core func $cancel (canon subtask.cancel))
    (core func $cancel-async (canon subtask.cancel async))
    (core func $subtask-drop (canon subtask.drop))
    (core func $set-drop (canon waitable-set.drop))
    (core module $m
      (import "" "mem" (memory 1))
      (import "" "host-sync" (func $host-sync (param i32) (result i32)))
      (import "" "host-async" (func $host-async (param i32 i32) (result i32)))
      (import "" "return" (func $return (param i32)))
      (import "" "set-new" (func $set-new (result i32)))
      (import "" "join" (func $join (param i32 i32)))
      (import "" "wait" (func $wait (param i32 i32) (result i32)))
      (import "" "cancel" (func $cancel (param i32) (result i32)))
      (import "" "cancel-async" (func $cancel-async (param i32) (result i32)))
      (import "" "subtask-drop" (func $subtask-drop (param i32)))
      (import "" "set-drop" (func $set-drop (param i32)))
      (func $start (result i32) (call $host-async (i32.const 7) (i32.const 16)))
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
      (func $pack (param $status i32) (param $state i32) (result i32)
        (i32.or (i32.shl (local.get $status) (i32.const 16))
          (i32.or (i32.shl (local.get $state) (i32.const 8)) (i32.load (i32.const 16)))))
      (func (export "sync") (call $return (call $host-sync (i32.const 7))))
      (func (export "typed") (result i32) (call $host-sync (i32.const 7)))
      (func (export "async") (local $status i32)
        (local.set $status (call $start))
        (call $return (call $pack (local.get $status) (call $await (local.get $status)))))
      (func (export "cancel") (local $status i32) (local $state i32)
        (local.set $status (call $start))
        (local.set $state (call $cancel (i32.shr_u (local.get $status) (i32.const 4))))
        (call $subtask-drop (i32.shr_u (local.get $status) (i32.const 4)))
        (call $return (call $pack (local.get $status) (local.get $state))))
      (func (export "cancel-async") (local $status i32) (local $state i32)
        (local.set $status (call $start))
        (local.set $state (call $cancel-async (i32.shr_u (local.get $status) (i32.const 4))))
        (call $subtask-drop (i32.shr_u (local.get $status) (i32.const 4)))
        (call $return (call $pack (local.get $status) (local.get $state))))
      (func (export "leave") (drop (call $start)) (call $return (i32.const 0)))
      (func (export "leave-then-trap") (drop (call $start)) unreachable))
    (core instance $i (instantiate $m (with "" (instance
      (export "mem" (memory $mem))
      (export "host-sync" (func $host-sync))
      (export "host-async" (func $host-async))
      (export "return" (func $return))
      (export "set-new" (func $set-new))
      (export "join" (func $join))
      (export "wait" (func $wait))
      (export "cancel" (func $cancel))
      (export "cancel-async" (func $cancel-async))
      (export "subtask-drop" (func $subtask-drop))
      (export "set-drop" (func $set-drop))))))
    (func (export "sync") async (result u32) (canon lift (core func $i "sync") async))
    (func (export "typed") (result u32) (canon lift (core func $i "typed")))
    (func (export "async") async (result u32) (canon lift (core func $i "async") async))
    (func (export "cancel") async (result u32) (canon lift (core func $i "cancel") async))
    (func (export "cancel-async") async (result u32) (canon lift (core func $i "cancel-async") async))
    (func (export "leave") async (result u32) (canon lift (core func $i "leave") async))
    (func (export "leave-then-trap") async (result u32) (canon lift (core func $i "leave-then-trap") async)))
  (instance $guest (instantiate $Guest (with "host" (func $host))))
  (component $Relay
    (import "typed" (func $typed (result u32)))
    (core func $typed (canon lower (func $typed)))
    (core func $return (canon task.return (result u32)))
    (core module $m
      (import "" "typed" (func $typed (result i32)))
      (import "" "return" (func $return (param i32)))
      (func (export "relay") (call $return (call $typed))))
    (core instance $i (instantiate $m (with "" (instance
      (export "typed" (func $typed))
      (export "return" (func $return))))))
    (func (export "relay") async (result u32) (canon lift (core func $i "relay") async)))
  (instance $relay (instantiate $Relay (with "typed" (func $guest "typed"))))
  (export "relay" (func $relay "relay"))
  (export "host" (func $host))
  (export "trap" (func $trap "trap"))
  (export "sync" (func $guest "sync"))
  (export "typed" (func $guest "typed"))
  (export "async" (func $guest "async"))
  (export "cancel" (func $guest "cancel"))
  (export "cancel-async" (func $guest "cancel-async"))
  (export "leave" (func $guest "leave"))
  (export "leave-then-trap" (func $guest "leave-then-trap"))))" };

/// What `async` and `cancel` return.
/// @param status What the lower returned.
/// @param state The subtask's last state.
/// @param value The result written, 0 for none.
[[nodiscard]] constexpr uint32_t packed(uint32_t status, Subtask::State state, uint32_t value)
{
    return (status << 16U) | (static_cast<uint32_t>(state) << 8U) | value;
}

/// What the asynchronous lower of a call that did not return at once returns: Started, at the caller's
/// table's first index.
constexpr auto StartedAtOne = (1U << 4U) | 1U;

/// Produces the u32 @p value.
[[nodiscard]] auto returning(uint32_t value)
{
    return [value](ValueBuilder& results) -> HostResult {
        results.scalar(value);
        return {};
    };
}

/// @p options, with the feature `cancel-async`'s non-blocking `subtask.cancel` needs.
[[nodiscard]] HarnessOptions withAsyncCancel(HarnessOptions options)
{
    options.features = options.features.with(isoline::component::ComponentFeature::MoreAsyncBuiltins);
    return options;
}

/// A store of HostCaller over one asynchronous host function.
struct HostRig
{
    explicit HostRig(AsyncHost::Body body,
                     HarnessOptions const& options = asyncOptions(isoline::api::ExecutionEngine::Reference)):
        host { std::make_shared<AsyncHost>(std::move(body)) },
        imports { .values = { std::shared_ptr<IAsyncHostCallee> { host } }, .imports = { 0 } },
        harness { componentOfText(HostCaller), withAsyncCancel(options) },
        instance { harness.instance(imports) },
        liveBefore { store().liveBytes()->live() }
    {
    }

    [[nodiscard]] ComponentStore& store() const { return *harness.store; }

    /// Calls the export @p name, its loop's wait under a watchdog.
    [[nodiscard]] CallOutcome callExport(std::string_view name) const
    {
        auto const watchdog = Watchdog { store().coreStore().interrupter(), Deadline };
        return call(store(), instance, name);
    }

    /// Instantiates the component once more, over the same host function.
    /// @return The instance.
    [[nodiscard]] uint32_t anotherInstance()
    {
        auto const another = harness.instance(imports);
        liveBefore = store().liveBytes()->live();
        return another;
    }

    /// CHECKs that no host call is left, nor anything it charged.
    void checkNothingLeft() const
    {
        CHECK(store().hostCalls().size() == 0);
        CHECK(store().completions().outstanding() == 0);
        CHECK(store().liveBytes()->live() == liveBefore);
    }

    std::shared_ptr<AsyncHost> host;
    ResolvedImports imports; ///< Every instance's: the host.
    Harness harness;
    uint32_t instance;   ///< The first instance.
    uint64_t liveBefore; ///< The live bytes charged once the last instance was made.
};

/// A completion's work running a test's body.
class BodyWork final: public ICompletionWork
{
  public:
    using Body = std::function<std::expected<void, CallError>(ComponentStore&)>;

    explicit BodyWork(Body body): _body { std::move(body) } {}

    [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& store) noexcept override
    {
        return _body(store);
    }

  private:
    Body _body;
};

/// Opens a record for @p body, and posts it.
/// @param store The store.
/// @param body What its work runs.
/// @return Its handle, or none when the store has no room for it.
[[nodiscard]] std::optional<CompletionHandle> postWork(ComponentStore& store, BodyWork::Body body)
{
    auto opened = store.completions().open(std::make_shared<BodyWork>(std::move(body)));
    if (!opened)
        return std::nullopt;
    opened->post();
    return *opened;
}

/// Where the embedder calls `host` from in a test: `sync`'s side (the same arena), and a type there with one
/// u32 parameter and a u32 result, as `host` has.
struct HostView
{
    isoline::component::runtime::InstanceSide const* side = nullptr; ///< `sync`'s side.
    isoline::component::types::FunctionTypeId type {};               ///< `host`'s type there.
};

/// The HostView of @p instance in @p store.
[[nodiscard]] HostView hostView(ComponentStore& store, uint32_t instance)
{
    auto const& side = store
                           .lifted(std::get<isoline::component::runtime::LiftedRef>(
                               store.function(instance, "sync").value()))
                           .side;
    for (auto const id: std::views::iota(uint32_t { 0 }, uint32_t { 64 }))
    {
        auto const candidate = isoline::component::types::FunctionTypeId { id };
        if ((*side.arena)[candidate].params.size() == 1)
            return HostView { .side = &side, .type = candidate };
    }
    return HostView { .side = &side };
}

/// `host`'s argument, 21, built in @p view's types.
[[nodiscard]] Values hostArgument(ComponentStore& store, HostView const& view)
{
    auto const& arena = *view.side->arena;
    auto const params = std::vector { arena[view.type].params.front().second };
    auto builder = ValueBuilder { arena, params, store.liveBytes() };
    builder.scalar(uint32_t { 21 });
    auto built = builder.finish();
    REQUIRE(built.has_value());
    return std::move(*built);
}

/// Calls @p instance's re-export of the host function from the host, as the embedder does, under a watchdog.
/// @param store The store.
/// @param instance The instance whose `host` export is called, and whose side the call is made from.
/// @param ownership Whether the argument is handed over or only lent.
/// @return The call's outcome.
[[nodiscard]] CallOutcome callHostExport(ComponentStore& store,
                                         uint32_t instance,
                                         ArgumentOwnership ownership)
{
    auto const function = store.function(instance, "host");
    REQUIRE(function.has_value());
    auto const view = hostView(store, instance);
    auto const& side = *view.side;
    auto const type = view.type;
    auto const watchdog = Watchdog { store.coreStore().interrupter(), Deadline };
    auto built = hostArgument(store, view);
    auto start = [&]() -> std::expected<PassedValues, CallError> {
        if (ownership == ArgumentOwnership::Owned)
            return PassedValues::withoutOwns(std::move(built));
        return PassedValues {
            store, std::cref(built), (*side.arena)[type].handles, isoline::component::runtime::OwnHolder::Host
        };
    };
    auto outcome = CallOutcome { .result = {} };
    auto resolve = [&](PassedValues values) -> std::expected<void, CallError> {
        outcome.values.emplace(values.take());
        return {};
    };
    outcome.result =
        isoline::component::runtime::callComponentFunction(store, *function, side, type, start, resolve);
    return outcome;
}

/// The host's threads, joined at its end: the store they post to may be gone by then.
using Threads = std::vector<JoiningThread>;

} // namespace

TEST_CASE("HostCalls.settledDuringStartReturnsAtOnce")
{
    // Settled by the time start() returns: an asynchronous lower returns Returned, the result written, with
    // no subtask in the caller's table; a synchronous one never blocks.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto rig = HostRig { [](ComponentStore&, Values args, Completion const& completion) -> HostResult {
                            completion->resolve(returning(args.root(0).scalar<uint32_t>() + 1));
                            return {};
                        },
                         asyncOptions(engine) };
    CHECK(u32Result(rig.callExport("sync")) == 8);
    CHECK(u32Result(rig.callExport("typed")) == 8);
    CHECK(u32Result(rig.callExport("async")) == packed(2, Subtask::State::Returned, 8));
    CHECK(rig.host->starts == 3);
    rig.checkNothingLeft();
}

TEST_CASE("HostCalls.settledLaterFromAnotherThread", "[threading]")
{
    // The host settles on a thread of its own, after start() returned: the store waits for it, wherever the
    // call waits (the caller's fiber, the sync-callee loop of `typed`, a waitable set), and builds the
    // results on its own thread.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto builtOn = std::vector<std::thread::id> {};
    auto threads = Threads {};
    auto rig = HostRig { [&](ComponentStore&, Values args, Completion completion) -> HostResult {
                            // The arguments are the host's, past start() and on another thread.
                            threads.emplace_back([&builtOn,
                                                  args = std::make_shared<Values>(std::move(args)),
                                                  completion = std::move(completion)] {
                                std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
                                auto const value = args->root(0).scalar<uint32_t>() + 1;
                                completion->resolve([&builtOn, value](ValueBuilder& results) -> HostResult {
                                    builtOn.push_back(std::this_thread::get_id());
                                    results.scalar(value);
                                    return {};
                                });
                            });
                            return {};
                        },
                         asyncOptions(engine) };
    CHECK(u32Result(rig.callExport("sync")) == 8);
    CHECK(u32Result(rig.callExport("typed")) == 8);
    CHECK(u32Result(rig.callExport("async")) == packed(StartedAtOne, Subtask::State::Returned, 8));
    threads.clear();
    CHECK(builtOn == std::vector(3, std::this_thread::get_id()));
    rig.checkNothingLeft();
}

TEST_CASE("HostCalls.abandonedCompletionDeadlocks", "[threading]")
{
    // The host lets its completion die unsettled, in start() or later on its own thread while the store's
    // loop is parked: the call never resolves, and is outstanding no more, so the caller deadlocks.
    isoline::fiber::testing::requireFiberBackends();
    auto const name = GENERATE(as<std::string_view> {}, "sync", "typed", "async");
    auto const later = GENERATE(false, true);
    auto threads = Threads {};
    auto rig = HostRig { [&](ComponentStore&, Values, Completion completion) -> HostResult {
        if (later)
            threads.emplace_back([completion = std::move(completion)]() mutable {
                std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
                completion.reset();
            });
        return {};
    } };
    auto const expected = name == "typed" ? TrapCode::BlockSync : TrapCode::Deadlock;
    CHECK(trapCodeOf(rig.callExport(name)) == expected);
    CHECK(rig.store().state() == StoreState::LockedDown);
    CHECK(rig.store().scheduler().liveThreads() == 0);
    rig.checkNothingLeft();
}

TEST_CASE("HostCalls.hostFailureEndsTheCall", "[threading]")
{
    // However the host fails, the call ends in its failure and the store locks down, as for a synchronous
    // host function. A completion it keeps past a failed start() settles nothing.
    isoline::fiber::testing::requireFiberBackends();
    enum class How : uint8_t
    {
        Start,       ///< start() returns it, the completion kept.
        During,      ///< fail() during start().
        Later,       ///< fail() on another thread.
        Producer,    ///< The producer returns it.
        WrongResult, ///< The producer builds no result.
    };
    auto const how = GENERATE(How::Start, How::During, How::Later, How::Producer, How::WrongResult);
    auto const name = GENERATE(as<std::string_view> {}, "sync", "async");
    auto threads = Threads {};
    auto kept = Completion {};
    auto rig = HostRig { [&](ComponentStore&, Values, Completion completion) -> HostResult {
        switch (how)
        {
            case How::Start: kept = std::move(completion); return std::unexpected { embedderFailure(7) };
            case How::During: completion->fail(embedderFailure(7)); return {};
            case How::Later:
                threads.emplace_back(
                    [completion = std::move(completion)] { completion->fail(embedderFailure(7)); });
                return {};
            case How::Producer:
                completion->resolve(
                    [](ValueBuilder&) -> HostResult { return std::unexpected { embedderFailure(7) }; });
                return {};
            case How::WrongResult:
                completion->resolve([](ValueBuilder&) -> HostResult { return {}; });
                return {};
        }
        return {};
    } };
    auto const outcome = rig.callExport(name);
    REQUIRE_FALSE(outcome.result.has_value());
    auto const* const failure = std::get_if<isoline::api::HostFailure>(&outcome.result.error());
    REQUIRE(failure != nullptr);
    if (how == How::WrongResult)
        CHECK(failure->kind == isoline::api::HostFailureKind::ResultMismatch);
    else
        CHECK(*failure == embedderFailure(7));
    CHECK(rig.store().state() == StoreState::LockedDown);
    CHECK(rig.store().scheduler().liveThreads() == 0);
    rig.checkNothingLeft();
    if (kept)
        kept->resolve(returning(1));
    rig.checkNothingLeft();
}

TEST_CASE("HostCalls.failedStartEndsItsCallAtOnce")
{
    // A host function that fails in start() ends its call there, not only at the unwind of the outermost
    // entry: under a loop's work, the failed call is gone when the export returns, and its record's bytes
    // with it.
    isoline::fiber::testing::requireFiberBackends();
    auto kept = std::vector<Completion> {};
    auto calls = std::optional<std::size_t> {};
    auto outstanding = std::optional<uint32_t> {};
    auto failed = std::optional<CallOutcome> {};
    auto instance = uint32_t { 0 };
    auto settling = std::optional<CompletionHandle> {};
    auto rig = HostRig { [&](ComponentStore& store, Values, Completion completion) -> HostResult {
        if (!kept.empty())
            return std::unexpected { embedderFailure(7) };
        kept.push_back(std::move(completion));
        settling = postWork(store, [&](ComponentStore& running) {
            settling->release();
            failed = call(running, instance, "sync");
            calls = running.hostCalls().size();
            outstanding = running.completions().outstanding();
            return std::expected<void, CallError> {};
        });
        return {};
    } };
    instance = rig.anotherInstance();
    CHECK(trapCodeOf(rig.callExport("sync")) == TrapCode::CannotEnter);
    REQUIRE(failed.has_value());
    REQUIRE_FALSE(failed->result.has_value());
    CHECK(calls == 1);
    CHECK(outstanding == 1);
}

TEST_CASE("HostCalls.cancellationReachesTheHost")
{
    // subtask.cancel runs the host's callback on the store's thread, before it returns. The host answers
    // cancelled(), then or never, or resolves anyway; one that registers its callback after the request hears
    // of it in the next drain.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto called = 0U;
    SECTION("cancelled in the callback")
    {
        auto rig = HostRig { [&](ComponentStore&, Values, Completion const& completion) -> HostResult {
                                completion->onCancel([&called, completion] {
                                    ++called;
                                    completion->cancelled();
                                });
                                return {};
                            },
                             asyncOptions(engine) };
        // Settled under the request, delivered before the cancel returns: even one that does not wait sees
        // it.
        auto const how = GENERATE(as<std::string_view> {}, "cancel", "cancel-async");
        CHECK(u32Result(rig.callExport(how))
              == packed(StartedAtOne, Subtask::State::CancelledBeforeReturned, 0));
        CHECK(called == 1);
        rig.checkNothingLeft();
    }
    SECTION("resolved anyway")
    {
        auto rig = HostRig { [&](ComponentStore&, Values, Completion const& completion) -> HostResult {
                                completion->onCancel([&called, completion] {
                                    ++called;
                                    completion->resolve(returning(9));
                                });
                                return {};
                            },
                             asyncOptions(engine) };
        CHECK(u32Result(rig.callExport("cancel")) == packed(StartedAtOne, Subtask::State::Returned, 9));
        CHECK(called == 1);
        rig.checkNothingLeft();
    }
    SECTION("the callback registered after the request")
    {
        auto threads = Threads {};
        auto rig = HostRig { [&](ComponentStore&, Values, Completion completion) -> HostResult {
                                threads.emplace_back([&called, completion = std::move(completion)] {
                                    std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
                                    completion->onCancel([&called, completion] {
                                        ++called;
                                        completion->cancelled();
                                    });
                                });
                                return {};
                            },
                             asyncOptions(engine) };
        CHECK(u32Result(rig.callExport("cancel"))
              == packed(StartedAtOne, Subtask::State::CancelledBeforeReturned, 0));
        threads.clear();
        CHECK(called == 1);
        rig.checkNothingLeft();
    }
    SECTION("the completion abandoned")
    {
        // Nothing answers the request, as for the reference's never-return.
        auto rig = HostRig { [&](ComponentStore&, Values, Completion const&) -> HostResult { return {}; },
                             asyncOptions(engine) };
        CHECK(trapCodeOf(rig.callExport("cancel")) == TrapCode::Deadlock);
        rig.checkNothingLeft();
    }
}

TEST_CASE("HostCalls.cancellationRacesTheHostsAnswer", "[threading]")
{
    // Once the caller asked for a cancellation, the cancel callback and the host's other threads may each
    // answer, at times the guest's own timing picks: the first answer wins, and every later one, whichever
    // it is and from whichever thread, does nothing.
    isoline::fiber::testing::requireFiberBackends();
    enum class First : uint8_t
    {
        Resolved,  ///< Another thread resolves, then the callback answers cancelled().
        Cancelled, ///< The callback answers cancelled(), then another thread resolves.
    };
    auto const first = GENERATE(First::Resolved, First::Cancelled);
    auto const how = GENERATE(as<std::string_view> {}, "cancel", "cancel-async");
    auto const elsewhere = [](Completion const& completion, auto settle) {
        JoiningThread { [completion, settle] { settle(*completion); } }.join();
    };
    auto const resolving = [](HostCompletion& completion) {
        completion.resolve(returning(9));
    };
    auto const everyAnswer = [](HostCompletion& completion) {
        completion.resolve(returning(3));
        completion.fail(embedderFailure(7));
        completion.cancelled();
    };
    auto kept = Completion {};
    auto rig = HostRig { [&](ComponentStore&, Values, Completion completion) -> HostResult {
        completion->onCancel([&, completion] {
            if (first == First::Resolved)
            {
                elsewhere(completion, resolving);
                completion->cancelled();
            }
            else
            {
                completion->cancelled();
                elsewhere(completion, everyAnswer);
            }
        });
        kept = std::move(completion);
        return {};
    } };
    auto const expected = first == First::Resolved
                              ? packed(StartedAtOne, Subtask::State::Returned, 9)
                              : packed(StartedAtOne, Subtask::State::CancelledBeforeReturned, 0);
    CHECK(u32Result(rig.callExport(how)) == expected);
    CHECK(rig.store().state() != StoreState::LockedDown);
    // And after the call ended.
    elsewhere(kept, everyAnswer);
    kept.reset();
    rig.checkNothingLeft();
}

TEST_CASE("HostCalls.lockdownDropsWhatTheHostStillHolds")
{
    // A store that locks down while host calls are outstanding ends them in its release (reconciliation item
    // 9): what the host handed over or hands over later is dropped, never run, and its bytes are back. A
    // callback that holds the completion itself keeps nothing alive.
    isoline::fiber::testing::requireFiberBackends();
    auto const watched = std::make_shared<int>(0);
    auto completions = std::vector<Completion> {};
    auto ran = 0U;
    auto rig = HostRig { [&](ComponentStore&, Values, Completion completion) -> HostResult {
        completion->onCancel([&ran, watched, completion] { ++ran; });
        completions.push_back(std::move(completion));
        return {};
    } };
    CHECK(u32Result(rig.callExport("leave")) == 0);
    CHECK(rig.store().hostCalls().size() == 1);
    CHECK(rig.store().completions().outstanding() == 1);
    auto const produce = [&ran, watched](ValueBuilder&) -> HostResult {
        ++ran;
        return {};
    };
    SECTION("settled before, undrained")
    {
        completions.front()->resolve(produce);
        CHECK(watched.use_count() == 4);
    }
    SECTION("settled after")
    {
    }
    CHECK(trapCodeOf(rig.callExport("leave-then-trap")) == TrapCode::Core);
    rig.checkNothingLeft();
    // The completions' settlements hold no producer and no callback any more: `produce` and `watched` are
    // left.
    CHECK(watched.use_count() == 2);
    if (completions.size() == 2)
        completions.back()->resolve(produce);
    CHECK(watched.use_count() == 2);
    rig.harness.store.reset();
    completions.clear();
    CHECK(ran == 0);
}

TEST_CASE("HostCalls.settledAfterTheStoreIsGoneDoesNothing")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const watched = std::make_shared<int>(0);
    auto completions = std::vector<Completion> {};
    auto ran = 0U;
    auto rig = HostRig { [&](ComponentStore&, Values, Completion completion) -> HostResult {
        completions.push_back(std::move(completion));
        return {};
    } };
    CHECK(u32Result(rig.callExport("leave")) == 0);
    CHECK(u32Result(rig.callExport("leave")) == 0);
    CHECK(u32Result(rig.callExport("leave")) == 0);
    rig.harness.store.reset();
    completions[0]->resolve([&ran, watched](ValueBuilder&) -> HostResult {
        ++ran;
        return {};
    });
    completions[1]->fail(embedderFailure());
    completions[2]->onCancel([&ran, watched] { ++ran; });
    CHECK(watched.use_count() == 1);
    completions.clear();
    CHECK(ran == 0);
}

TEST_CASE("HostCalls.settlingRacesTheStoresEnd", "[threading]")
{
    // A host thread settles one call, abandons another and registers a callback for the third while the store
    // goes: whichever side comes second drops what the other handed over, and nothing runs.
    isoline::fiber::testing::requireFiberBackends();
    auto const began = std::chrono::steady_clock::now();
    auto kept = 0U;
    auto ran = std::atomic<uint32_t> { 0 };
    for (auto const round: std::views::iota(0U, 500U))
    {
        if (round > 2 && std::chrono::steady_clock::now() - began >= StressBudget)
            break;
        auto const watched = std::make_shared<int>(0);
        auto completions = std::vector<Completion> {};
        auto rig = HostRig { [&](ComponentStore&, Values, Completion completion) -> HostResult {
            completions.push_back(std::move(completion));
            return {};
        } };
        for ([[maybe_unused]] auto const each: { 0, 1, 2 })
            REQUIRE(call(rig.store(), rig.instance, "leave").result.has_value());
        auto start = std::latch { 2 };
        {
            auto host = JoiningThread { [&] {
                start.arrive_and_wait();
                completions[0]->resolve([&ran, watched](ValueBuilder&) -> HostResult {
                    ++ran;
                    return {};
                });
                completions[1].reset();
                // It holds its own completion: a cycle, were the callback kept.
                completions[2]->onCancel([&ran, watched, self = completions[2]] { ++ran; });
            } };
            start.arrive_and_wait();
            rig.harness.store.reset();
        }
        if (watched.use_count() != 1)
            ++kept;
    }
    CHECK(kept == 0);
    CHECK(ran == 0);
}

TEST_CASE("HostCalls.interruptEndsTheWait", "[threading]")
{
    isoline::fiber::testing::requireFiberBackends();
    auto const name = GENERATE(as<std::string_view> {}, "sync", "typed", "async");
    auto kept = std::vector<Completion> {};
    auto interrupting = JoiningThread {};
    auto rig = HostRig { [&](ComponentStore& store, Values, Completion completion) -> HostResult {
        kept.push_back(std::move(completion));
        interrupting = JoiningThread { [interrupter = store.coreStore().interrupter()] {
            std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
            interrupter->interrupt();
        } };
        return {};
    } };
    CHECK(trapCodeOf(call(rig.store(), rig.instance, name)) == TrapCode::Interrupted);
    CHECK(rig.store().state() == StoreState::LockedDown);
    rig.checkNothingLeft();
}

TEST_CASE("HostCalls.recordsAreCharged")
{
    // Each outstanding call is charged HostCallBytes: a guest that keeps the host waiting runs into
    // maxLiveValueBytes, and the call refused never starts the host.
    isoline::fiber::testing::requireFiberBackends();
    auto options = asyncOptions(isoline::api::ExecutionEngine::Reference);
    options.limits.maxLiveValueBytes = isoline::component::runtime::HostCallBytes * 8;
    auto kept = std::vector<Completion> {};
    auto rig = HostRig { [&](ComponentStore&, Values, Completion completion) -> HostResult {
                            kept.push_back(std::move(completion));
                            return {};
                        },
                         options };
    auto refused = std::optional<CallOutcome> {};
    for ([[maybe_unused]] auto const each: std::views::iota(0, 8))
        if (auto outcome = rig.callExport("leave"); !outcome.result && !refused)
            refused = std::move(outcome);
    REQUIRE(refused.has_value());
    CHECK(trapCodeOf(*refused) == TrapCode::LiveValueBytes);
    CHECK(rig.host->starts == kept.size());
    CHECK(rig.host->starts >= 1);
    CHECK(rig.host->starts < 8);
    rig.checkNothingLeft();
}

TEST_CASE("HostCalls.calledByTheEmbedder", "[threading]")
{
    // A re-exported asynchronous host function called from the host: waited for as an async export is. The
    // host function keeps arguments the embedder only lent.
    isoline::fiber::testing::requireFiberBackends();
    auto const ownership = GENERATE(ArgumentOwnership::Owned, ArgumentOwnership::Lent);
    auto settles = true;
    auto threads = Threads {};
    auto rig = HostRig { [&](ComponentStore&, Values args, Completion completion) -> HostResult {
        if (settles)
            threads.emplace_back(
                [args = std::make_shared<Values>(std::move(args)), completion = std::move(completion)] {
                    std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
                    completion->resolve(returning(args->root(0).scalar<uint32_t>() * 2));
                });
        return {};
    } };
    auto& store = rig.store();
    auto const callHost = [&] {
        return callHostExport(store, rig.instance, ownership);
    };
    CHECK(u32Result(callHost()) == 42);
    CHECK(rig.store().completions().outstanding() == 0);
    settles = false;
    CHECK(trapCodeOf(callHost()) == TrapCode::Deadlock);
    CHECK(store.state() == StoreState::LockedDown);
    CHECK(trapCodeOf(callHost()) == TrapCode::CannotEnter);
    threads.clear();
    rig.checkNothingLeft();
}

TEST_CASE("HostCalls.detachedCallerHearsNothing")
{
    // A caller that goes before its call settles detaches itself, with the store live (part B's pending
    // call does): what a later drain delivers reaches nobody, and the results are never built.
    isoline::fiber::testing::requireFiberBackends();
    class LeavingCaller final: public ITaskCaller
    {
      public:
        explicit LeavingCaller(Values args): _args { std::move(args) } {}

        void callBegun(CancelHandle handle) noexcept override { begun = handle; }

        [[nodiscard]] std::expected<PassedValues, CallError> start() override
        {
            return PassedValues::withoutOwns(std::move(_args));
        }

        [[nodiscard]] std::expected<void, CallError> resolve(std::optional<PassedValues> results) override
        {
            ++resolved;
            if (results)
                results->delivered();
            return {};
        }

        std::optional<CancelHandle> begun {}; ///< The call's handle, once it began.
        uint32_t resolved = 0;                ///< How often it heard of the call's end.

      private:
        Values _args;
    };
    auto kept = Completion {};
    auto rig = HostRig { [&](ComponentStore&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    } };
    auto& store = rig.store();
    auto const view = hostView(store, rig.instance);
    auto caller = LeavingCaller { hostArgument(store, view) };
    auto const started =
        isoline::component::runtime::startHostCall(store, rig.host, *view.side, view.type, caller);
    REQUIRE(started.has_value());
    CHECK(caller.begun == *started);
    isoline::component::runtime::detachCaller(store, *started);
    auto produced = 0U;
    kept->resolve([&produced](ValueBuilder& results) -> HostResult {
        ++produced;
        results.scalar(uint32_t { 1 });
        return {};
    });
    auto const drained = store.completions().drain(store);
    REQUIRE(drained.has_value());
    CHECK(*drained == 1);
    CHECK(caller.resolved == 0);
    CHECK(produced == 0);
    CHECK(store.state() != StoreState::LockedDown);
    kept.reset();
    rig.checkNothingLeft();
}

TEST_CASE("HostCalls.nestedCallRunsOnlyItsCalleesInstance")
{
    // D12: a call under the store's loop (a work's, here) of an async-typed export runs only the callee
    // instance's loop, as definitions.py ticks only at nesting depth 0. A thread of another instance made
    // ready meanwhile waits for the loop below, which runs it once the nested call returned.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto starts = 0U;
    auto first = Completion {};
    auto other = uint32_t { 0 };
    auto inner = std::optional<CallOutcome> {};
    auto liveAfter = std::optional<std::size_t> {};
    auto rig = HostRig { [&](ComponentStore& store, Values, Completion completion) -> HostResult {
                            if (++starts == 1)
                            {
                                first = std::move(completion);
                                std::ignore = postWork(store, [&](ComponentStore& running) {
                                    // Ready the top-level call's thread, then call the other instance.
                                    first->resolve(returning(3));
                                    inner = call(running, other, "sync");
                                    liveAfter = running.scheduler().liveThreads();
                                    return std::expected<void, CallError> {};
                                });
                                return {};
                            }
                            std::ignore = postWork(store, [completion](ComponentStore&) {
                                completion->resolve(returning(5));
                                return std::expected<void, CallError> {};
                            });
                            return {};
                        },
                         asyncOptions(engine) };
    other = rig.anotherInstance();
    CHECK(u32Result(rig.callExport("async")) == packed(StartedAtOne, Subtask::State::Returned, 3));
    REQUIRE(inner.has_value());
    CHECK(u32Result(*inner) == 5);
    // The top-level call's thread, ready, was left for the top-level loop.
    CHECK(liveAfter == 1);
    CHECK(rig.store().scheduler().liveThreads() == 0);
    CHECK(rig.store().hostCalls().size() == 0);
}

TEST_CASE("HostCalls.nestedLoopWaitsOnlyForItsInstancesHostCalls")
{
    // The nested call's loop resumes only its callee instance's threads, so only a host call of theirs can
    // let it go on: with nothing else outstanding but the top-level call's, which only the loop below could
    // deliver, it is BlockSync at once, not a wait for ever.
    isoline::fiber::testing::requireFiberBackends();
    auto starts = 0U;
    auto first = Completion {};
    auto other = uint32_t { 0 };
    auto inner = std::optional<CallOutcome> {};
    auto rig = HostRig { [&](ComponentStore& store, Values, Completion completion) -> HostResult {
        if (++starts == 1)
        {
            first = std::move(completion);
            std::ignore = postWork(store, [&](ComponentStore& running) {
                inner = call(running, other, "sync");
                return std::expected<void, CallError> {};
            });
        }
        // The nested call's completion is dropped unsettled: it never resolves.
        return {};
    } };
    other = rig.anotherInstance();
    CHECK(trapCodeOf(rig.callExport("async")) == TrapCode::CannotEnter);
    REQUIRE(inner.has_value());
    CHECK(trapCodeOf(*inner) == TrapCode::BlockSync);
    CHECK(rig.store().scheduler().liveThreads() == 0);
    CHECK(rig.store().hostCalls().size() == 0);
}

TEST_CASE("HostCalls.nestedHostCalleeRunsOnlyItsInstancesCompletions")
{
    // D12: a work calls an async host function (`host`, of another instance) from host code, under the
    // store's loop. As for an async-typed export, only the callee instance's loop runs: a thread of the first
    // instance, ready meanwhile, is left for the loop below.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto starts = 0U;
    auto first = Completion {};
    auto other = uint32_t { 0 };
    auto inner = std::optional<CallOutcome> {};
    auto liveAfter = std::optional<std::size_t> {};
    auto rig = HostRig { [&](ComponentStore& store, Values, Completion completion) -> HostResult {
                            if (++starts == 1)
                            {
                                first = std::move(completion);
                                std::ignore = postWork(store, [&](ComponentStore& running) {
                                    // Ready the top-level call's thread, then call the host from `other`.
                                    first->resolve(returning(3));
                                    inner = callHostExport(running, other, ArgumentOwnership::Owned);
                                    liveAfter = running.scheduler().liveThreads();
                                    return std::expected<void, CallError> {};
                                });
                                return {};
                            }
                            std::ignore = postWork(store, [completion](ComponentStore&) {
                                completion->resolve(returning(5));
                                return std::expected<void, CallError> {};
                            });
                            return {};
                        },
                         asyncOptions(engine) };
    other = rig.anotherInstance();
    CHECK(u32Result(rig.callExport("async")) == packed(StartedAtOne, Subtask::State::Returned, 3));
    REQUIRE(inner.has_value());
    CHECK(u32Result(*inner) == 5);
    // The top-level call's thread, ready, was left for the top-level loop.
    CHECK(liveAfter == 1);
    CHECK(rig.store().scheduler().liveThreads() == 0);
    CHECK(rig.store().hostCalls().size() == 0);
}

TEST_CASE("HostCalls.nestedHostCalleeWaitsOnlyForItsInstancesHostCalls")
{
    // The nested host call's loop waits only for host calls of its callee's instance: with its completion
    // abandoned and only the top-level call's (of the other instance) outstanding, which only the loop below
    // could deliver, it is BlockSync at once, not a wait for ever.
    isoline::fiber::testing::requireFiberBackends();
    auto starts = 0U;
    auto first = Completion {};
    auto other = uint32_t { 0 };
    auto inner = std::optional<CallOutcome> {};
    auto rig = HostRig { [&](ComponentStore& store, Values, Completion completion) -> HostResult {
        if (++starts == 1)
        {
            first = std::move(completion);
            std::ignore = postWork(store, [&](ComponentStore& running) {
                inner = callHostExport(running, other, ArgumentOwnership::Owned);
                return std::expected<void, CallError> {};
            });
        }
        // The nested call's completion is dropped unsettled: it never resolves.
        return {};
    } };
    other = rig.anotherInstance();
    CHECK(trapCodeOf(rig.callExport("async")) == TrapCode::CannotEnter);
    REQUIRE(inner.has_value());
    CHECK(trapCodeOf(*inner) == TrapCode::BlockSync);
    CHECK(rig.store().scheduler().liveThreads() == 0);
    CHECK(rig.store().hostCalls().size() == 0);
}

TEST_CASE("HostCalls.settlementResolvedBeforeTheCancelRequestHoldsAgainstTheCancel")
{
    // The other order of the race: the worker's answer is claimed and published before the cancellation is
    // requested, so the cancel callback's answer, which follows the request, loses and does nothing (no
    // abort), and the call ends with the worker's answer.
    auto rig = HostRig { [](ComponentStore&, Values, Completion const&) -> HostResult { return {}; } };
    auto& store = rig.store();
    auto const record = store.completions().open(std::make_shared<BodyWork>(
        [](ComponentStore&) noexcept { return std::expected<void, CallError> {}; }));
    REQUIRE(record.has_value());
    auto settlement = isoline::component::runtime::HostSettlement { *record };
    settlement.settle(isoline::component::runtime::HostOutcome { returning(9) });
    settlement.requestCancel();
    settlement.settleCancelled();
    CHECK(settlement.isAwaited());
    auto const taken = settlement.takeOutcome();
    REQUIRE(taken.has_value());
    CHECK(std::holds_alternative<isoline::component::runtime::ResultProducer>(*taken));
    CHECK_FALSE(settlement.takeOutcome().has_value());
    CHECK_FALSE(settlement.isAwaited());
    settlement.end();
    auto const drained = store.completions().drain(store);
    REQUIRE(drained.has_value());
    record->release();
    rig.checkNothingLeft();
}

namespace
{
/// A caller of an asynchronous host function whose on_start a test scripts; nobody resolves it.
class StartingCaller final: public isoline::component::runtime::ITaskCaller
{
  public:
    using Started = std::expected<isoline::component::runtime::PassedValues, CallError>;

    explicit StartingCaller(std::function<Started()> start): _start { std::move(start) } {}

    void callBegun(isoline::component::runtime::CancelHandle /*handle*/) noexcept override {}

    [[nodiscard]] Started start() override { return _start(); }

    [[nodiscard]] std::expected<void, CallError> resolve(
        std::optional<isoline::component::runtime::PassedValues> /*results*/) override
    {
        resolved = true;
        return {};
    }

    bool resolved = false; ///< Whether the call resolved.

  private:
    std::function<Started()> _start;
};
} // namespace

TEST_CASE("HostCalls.callersStartEndsTheCallBeforeTheHosts")
{
    // Whatever the caller's on_start ends in, the host is not started, and nothing of the call stays.
    isoline::fiber::testing::requireFiberBackends();
    using isoline::component::runtime::PassedValues;
    auto rig = HostRig { [](ComponentStore&, Values, Completion const&) -> HostResult { return {}; } };
    auto& store = rig.store();
    auto const& exported = isoline::component::runtime::testing::liftedExport(store, rig.instance, "sync");
    auto const& arena = *exported.side.arena;
    auto const string = std::vector { arena.primitive(isoline::component::types::ValueKind::String) };
    auto builder = ValueBuilder {
        arena, string, std::make_shared<isoline::component::canonical::LiveBytesBudget>(uint64_t { 1 } << 16U)
    };
    builder.string(std::string(1000, 'x'));
    auto const lent = builder.finish();
    REQUIRE(lent.has_value());
    auto const lend = [&] {
        return PassedValues { store,
                              std::cref(*lent),
                              isoline::component::types::HandleContent::None,
                              isoline::component::runtime::OwnHolder::Host };
    };
    auto const failureOf = [&](StartingCaller& caller) {
        auto const started =
            isoline::component::runtime::startHostCall(store, rig.host, exported.side, exported.type, caller);
        REQUIRE_FALSE(started.has_value());
        CHECK(rig.host->starts == 0);
        CHECK_FALSE(caller.resolved);
        CHECK(store.hostCalls().size() == 0);
        return started.error();
    };

    SECTION("a failure")
    {
        auto caller = StartingCaller { []() -> StartingCaller::Started {
            return std::unexpected { CallError { embedderFailure(5) } };
        } };
        CHECK(std::get<isoline::api::HostFailure>(failureOf(caller)).code == 5);
    }
    SECTION("a store locked down")
    {
        auto caller = StartingCaller { [&]() -> StartingCaller::Started {
            store.lockDown();
            return lend();
        } };
        CHECK(trapCodeOf(failureOf(caller)) == TrapCode::CannotEnter);
    }
    SECTION("arguments the store has no room to keep")
    {
        auto& budget = *store.liveBytes();
        auto taken = uint64_t { 0 };
        auto caller = StartingCaller { [&]() -> StartingCaller::Started {
            taken = budget.available();
            if (!budget.charge(taken))
                return std::unexpected { CallError { embedderFailure(6) } };
            return lend();
        } };
        auto const error = failureOf(caller);
        budget.release(taken);
        CHECK(trapCodeOf(error) == TrapCode::LiveValueBytes);
    }
}

TEST_CASE("HostCalls.cancellingACallThatEndedDoesNothing")
{
    auto rig = HostRig { [](ComponentStore&, Values, Completion const&) -> HostResult { return {}; } };
    using isoline::component::runtime::CancelHandle;
    CHECK(isoline::component::runtime::requestCancellation(
              rig.store(), CancelHandle { .callee = isoline::component::runtime::TaskId { 999 } })
              .has_value());
    CHECK(isoline::component::runtime::requestCancellation(
              rig.store(), CancelHandle { .callee = isoline::component::runtime::HostCallId { 999 } })
              .has_value());
}

TEST_CASE("HostCalls.swallowedNestedTrapEndsTheCall")
{
    // Host code that calls an export which traps, drops the error and reports success: the store is locked
    // down, so the call ends CannotEnter, whether the host settled it or not.
    isoline::fiber::testing::requireFiberBackends();
    auto const settles = GENERATE(false, true);
    auto instance = uint32_t { 0 };
    auto rig = HostRig { [&](ComponentStore& store, Values, Completion const& completion) -> HostResult {
        std::ignore = call(store, instance, "trap");
        if (settles)
            completion->resolve([](ValueBuilder& results) -> HostResult {
                results.scalar(uint32_t { 1 });
                return {};
            });
        return {};
    } };
    instance = rig.instance;
    auto const outcome = rig.callExport("sync");
    CHECK(trapCodeOf(outcome) == TrapCode::CannotEnter);
    rig.checkNothingLeft();
}

TEST_CASE("HostCalls.hostFailureSurvivesASwallowedNestedTrap")
{
    // Host code that calls an export which traps, drops the error, and then fails its call: the call ends
    // in the host's failure, as a synchronous host function's does, not in the CannotEnter of the store
    // the swallowed trap locked down.
    isoline::fiber::testing::requireFiberBackends();
    auto const trapping = [](ComponentStore& store, uint32_t instance) {
        std::ignore = call(store, instance, "trap");
        REQUIRE(store.state() == StoreState::LockedDown);
    };
    auto instance = uint32_t { 0 };
    SECTION("in start()")
    {
        auto rig = HostRig { [&](ComponentStore& store, Values, Completion const& completion) -> HostResult {
            trapping(store, instance);
            completion->fail(embedderFailure(7));
            return {};
        } };
        instance = rig.instance;
        auto const outcome = rig.callExport("sync");
        REQUIRE_FALSE(outcome.result.has_value());
        auto const* const failure = std::get_if<isoline::api::HostFailure>(&outcome.result.error());
        REQUIRE(failure != nullptr);
        CHECK(*failure == embedderFailure(7));
        rig.checkNothingLeft();
    }
    SECTION("in the cancel callback")
    {
        auto rig = HostRig { [&](ComponentStore& store, Values, Completion const& completion) -> HostResult {
            completion->onCancel([&store, &instance, &trapping, completion] {
                trapping(store, instance);
                completion->fail(embedderFailure(7));
            });
            return {};
        } };
        instance = rig.instance;
        auto const outcome = rig.callExport("cancel");
        REQUIRE_FALSE(outcome.result.has_value());
        auto const* const failure = std::get_if<isoline::api::HostFailure>(&outcome.result.error());
        REQUIRE(failure != nullptr);
        CHECK(*failure == embedderFailure(7));
        rig.checkNothingLeft();
    }
}

TEST_CASE("HostCalls.workTrappingUnderTheLoopUnwindsAfterIt", "[threading]")
{
    // A host's completion calls a trapping export while canonLift()'s loop runs on the host's stack, and
    // drops the error. The loop is an entry of its own (ActiveCall), so the lockdown unwinds nothing under
    // it; the loop runs no thread and no completion after that, and its call fails and unwinds as the
    // outermost entry.
    isoline::fiber::testing::requireFiberBackends();
    class TrappingWork final: public ICompletionWork
    {
      public:
        explicit TrappingWork(uint32_t instance) noexcept: _instance { instance } {}

        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& store) noexcept override
        {
            auto const function = store.function(_instance, "trap");
            if (!function)
                return {};
            auto const& lifted = store.lifted(std::get<isoline::component::runtime::LiftedRef>(*function));
            auto start = [&]() -> std::expected<isoline::component::runtime::PassedValues, CallError> {
                auto built = ValueBuilder { *lifted.side.arena, {}, store.liveBytes() }.finish();
                if (!built)
                    return std::unexpected { CallError { embedderFailure() } };
                return isoline::component::runtime::PassedValues::withoutOwns(std::move(*built));
            };
            auto resolve =
                [](isoline::component::runtime::PassedValues const&) -> std::expected<void, CallError> {
                return {};
            };
            trapped = !isoline::component::runtime::canonLift(store, lifted, start, resolve).has_value();
            stateAfter = store.state();
            threadsAfter = store.scheduler().liveThreads();
            hostCallsAfter = store.hostCalls().size();
            return {};
        }

        bool trapped = false;                         ///< Whether the call failed.
        std::optional<StoreState> stateAfter {};      ///< The store's state right after.
        std::optional<std::size_t> threadsAfter {};   ///< Its threads right after: not unwound yet.
        std::optional<std::size_t> hostCallsAfter {}; ///< Its host calls right after.

      private:
        uint32_t _instance;
    };

    auto kept = std::vector<Completion> {};
    auto work = std::shared_ptr<TrappingWork> {};
    auto produced = 0U;
    auto threads = Threads {};
    auto rig = HostRig { [&](ComponentStore& store, Values, Completion completion) -> HostResult {
        auto record = store.completions().open(work);
        if (!record)
            return std::unexpected { embedderFailure() };
        // Posted before the completion settles: the drain that runs it must not run the producer after it.
        threads.emplace_back([&produced, record = *record, completion] {
            std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
            record.post();
            completion->resolve([&produced](ValueBuilder& results) -> HostResult {
                ++produced;
                results.scalar(uint32_t { 1 });
                return {};
            });
        });
        kept.push_back(std::move(completion));
        return {};
    } };
    work = std::make_shared<TrappingWork>(rig.instance);
    CHECK(trapCodeOf(rig.callExport("sync")) == TrapCode::CannotEnter);
    threads.clear();
    CHECK(work->trapped);
    CHECK(work->stateAfter == StoreState::LockedDown);
    CHECK(work->threadsAfter == 1);
    CHECK(work->hostCallsAfter == 1);
    CHECK(produced == 0);
    CHECK(rig.store().scheduler().liveThreads() == 0);
    CHECK(rig.store().hostCalls().size() == 0);
    CHECK(rig.store().resources().tasks().size() == 0);
}

TEST_CASE("HostCalls.workCallsAnExportWhoseLoopDrains")
{
    // A host's work calls a sync-typed export whose guest awaits another host call: that call's loop drains
    // under the running drain, and delivers it. Nothing else could, as the outer drain waits for the inner
    // call. Three deep, each call in an instance of its own (a sync-typed one takes one call at a time), and
    // each gets its own results.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto instances = std::vector<uint32_t> {};
    auto inner = std::vector<CallOutcome> {};
    auto depth = 0U;
    auto rig = HostRig { [&](ComponentStore& store, Values, Completion const& completion) -> HostResult {
                            auto const mine = ++depth;
                            auto const posted =
                                postWork(store, [&, mine, completion](ComponentStore& running) {
                                    if (mine < instances.size())
                                        inner.push_back(call(running, instances[mine], "typed"));
                                    completion->resolve(returning(mine * 10));
                                    return std::expected<void, CallError> {};
                                });
                            return posted ? HostResult {} : std::unexpected { embedderFailure() };
                        },
                         asyncOptions(engine) };
    instances = { rig.instance, rig.anotherInstance(), rig.anotherInstance() };
    CHECK(u32Result(rig.callExport("typed")) == 10);
    REQUIRE(inner.size() == 2);
    CHECK(u32Result(inner[0]) == 30);
    CHECK(u32Result(inner[1]) == 20);
    CHECK(rig.store().hostCalls().size() == 0);
    CHECK(rig.store().scheduler().liveThreads() == 0);
}

TEST_CASE("HostCalls.workBlockingOnAFiberLeavesItsDrainSuspended")
{
    // The sync-callee loop of `relay`'s call runs on the relay's fiber, and so do the works it drains. One
    // calls an export that blocks: the fiber suspends with its drain under way, and the store's loop on the
    // host's stack runs the rest of what was posted, in post order, and what the blocked call waits for. The
    // first drain then goes on and finds nothing left.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto order = std::vector<std::string_view> {};
    auto other = uint32_t { 0 };
    auto inner = std::optional<CallOutcome> {};
    auto const noting = [&order](std::string_view what, Completion completion) {
        return [&order, what, completion = std::move(completion)](ComponentStore&) {
            order.push_back(what);
            if (completion)
                completion->resolve(returning(5));
            return std::expected<void, CallError> {};
        };
    };
    auto rig = HostRig { [&](ComponentStore& store, Values, Completion const& completion) -> HostResult {
                            if (inner || !order.empty())
                            {
                                std::ignore = postWork(store, noting("settles the blocked call", completion));
                                return {};
                            }
                            std::ignore = postWork(store, [&, completion](ComponentStore& running) {
                                order.emplace_back("blocks");
                                inner = call(running, other, "sync");
                                order.emplace_back("goes on");
                                completion->resolve(returning(1));
                                return std::expected<void, CallError> {};
                            });
                            std::ignore = postWork(store, noting("posted second", nullptr));
                            return {};
                        },
                         asyncOptions(engine) };
    other = rig.anotherInstance();
    CHECK(u32Result(rig.callExport("relay")) == 1);
    REQUIRE(inner.has_value());
    CHECK(u32Result(*inner) == 5);
    CHECK(order
          == std::vector<std::string_view> {
              "blocks", "posted second", "settles the blocked call", "goes on" });
    CHECK(rig.store().hostCalls().size() == 0);
}

TEST_CASE("HostCalls.worksNestNoDeeperThanInvocations")
{
    // Each work calls an export whose host call posts the next such work, without end: no guest frame lies
    // between two loops, so each drain counts as an invocation on its stack, and one past the stack's cap
    // traps. On the host's stack each work calls `sync`, whose nested loop is its instance's; on a fiber,
    // under `relay`, each calls `typed` of an instance of its own (a sync-typed export takes one call at a
    // time), whose sync-callee loop drains on that same fiber, up to the cap fitted to it. Either way a
    // level takes no more of the stack than the hop the cap is fitted to.
    isoline::fiber::testing::requireFiberBackends();
    auto const nesting = GENERATE(1U, 6U, 20U);
    enum class Where : uint8_t
    {
        HostStack, ///< `sync`, from the top-level loop's works.
        Fiber,     ///< `typed`, under `relay`.
    };
    auto const where = GENERATE(Where::HostStack, Where::Fiber);
    auto const onFiber = where == Where::Fiber;
    auto options = asyncOptions(isoline::api::ExecutionEngine::Reference);
    options.limits.maxNestedCalls = nesting;
    auto kept = std::vector<Completion> {};
    auto stack = std::vector<std::uintptr_t> {};
    auto deepest = std::optional<CallOutcome> {};
    auto instances = std::vector<uint32_t> {};
    auto rig = HostRig { [&](ComponentStore& store, Values, Completion completion) -> HostResult {
                            kept.push_back(std::move(completion));
                            std::ignore = postWork(store, [&](ComponentStore& running) {
                                auto const level = stack.size();
                                stack.push_back(isoline::component::runtime::testing::stackAddress());
                                auto outcome =
                                    onFiber && level + 1 < instances.size()
                                        ? call(running, instances[level + 1], "typed")
                                        : call(running, instances.front(), onFiber ? "typed" : "sync");
                                if (!deepest)
                                    deepest = std::move(outcome);
                                return std::expected<void, CallError> {};
                            });
                            return {};
                        },
                         options };
    instances.push_back(rig.instance);
    if (onFiber)
        for ([[maybe_unused]] auto const level: std::views::iota(0U, nesting + 1))
            instances.push_back(rig.anotherInstance());
    auto const top = rig.callExport(onFiber ? "relay" : "sync");
    if (onFiber && nesting == 1)
    {
        // `relay` takes the one invocation the cap allows: `typed`, its call, is past it, before any work.
        CHECK(trapCodeOf(top) == TrapCode::Core);
        CHECK(stack.empty());
        return;
    }
    CHECK(trapCodeOf(top) == TrapCode::CannotEnter);
    REQUIRE(deepest.has_value());
    REQUIRE_FALSE(deepest->result.has_value());
    auto const& trap = std::get<isoline::component::canonical::Trap>(deepest->result.error());
    CHECK(trap.code == TrapCode::Core);
    REQUIRE(trap.core.has_value());
    CHECK(trap.core == isoline::api::TrapCode::CallStackExhausted);
    UNSCOPED_INFO("levels " << stack.size() << ", nesting " << nesting
                            << (onFiber ? ", on a fiber" : ", on the host's stack"));
    if (onFiber)
        CHECK(stack.size() == nesting - 1); // `relay` is the fiber's first invocation
    else
        CHECK(stack.size() == nesting);
    if (stack.size() > 1)
        CHECK((stack.front() - stack.back()) / (stack.size() - 1)
              <= isoline::runtime::buildHopCost().bytesPerHop);
    CHECK(rig.store().scheduler().liveThreads() == 0);
    CHECK(rig.store().hostCalls().size() == 0);
}

TEST_CASE("HostCalls.endlessWorkEnds")
{
    // A work that posts itself again each time keeps its loop busy, and never the drain that runs it: the
    // loop ends with an interrupt, or, when the work calls the guest, with the entry's step budget.
    isoline::fiber::testing::requireFiberBackends();
    auto const name = GENERATE(as<std::string_view> {}, "sync", "typed");
    auto options = asyncOptions(isoline::api::ExecutionEngine::Reference);
    auto kept = std::vector<Completion> {};
    auto handle = std::optional<CompletionHandle> {};
    auto runs = 0U;
    SECTION("interrupted")
    {
        auto rig = HostRig { [&](ComponentStore& store, Values, Completion completion) -> HostResult {
                                kept.push_back(std::move(completion));
                                handle = postWork(store, [&](ComponentStore& running) {
                                    handle->post();
                                    if (++runs == 1000)
                                        running.coreStore().interrupter()->interrupt();
                                    return std::expected<void, CallError> {};
                                });
                                return {};
                            },
                             options };
        CHECK(trapCodeOf(rig.callExport(name)) == TrapCode::Interrupted);
        CHECK(runs == 1000);
        CHECK(rig.store().state() == StoreState::LockedDown);
    }
    SECTION("out of steps")
    {
        options.storeLimits.maxSteps = 2'000;
        auto last = std::optional<CallOutcome> {};
        auto instance = uint32_t { 0 };
        auto rig = HostRig { [&](ComponentStore& store, Values, Completion completion) -> HostResult {
                                if (!kept.empty())
                                {
                                    completion->resolve(returning(1));
                                    return {};
                                }
                                kept.push_back(std::move(completion));
                                handle = postWork(store, [&](ComponentStore& running) {
                                    handle->post();
                                    ++runs;
                                    last = call(running, instance, "async");
                                    return std::expected<void, CallError> {};
                                });
                                return {};
                            },
                             options };
        instance = rig.instance;
        CHECK(trapCodeOf(rig.callExport("sync")) == TrapCode::CannotEnter);
        CHECK(runs > 1);
        REQUIRE(last.has_value());
        REQUIRE_FALSE(last->result.has_value());
        auto const& trap = std::get<isoline::component::canonical::Trap>(last->result.error());
        REQUIRE(trap.core.has_value());
        CHECK(trap.core == isoline::api::TrapCode::StepLimitExceeded);
    }
}

TEST_CASE("HostCalls.producerWaitingForItsOwnCallDeadlocks")
{
    // A producer calls an export that awaits a host call nobody settles. The producer's own call is settled,
    // so it is outstanding no more, and the inner loop, its callee instance's (D12), finds that nothing can
    // come: it is BlockSync, rather than parked for a call that only the frames below it would end.
    isoline::fiber::testing::requireFiberBackends();
    auto const name = GENERATE(as<std::string_view> {}, "sync", "typed");
    auto other = uint32_t { 0 };
    auto inner = std::optional<CallOutcome> {};
    auto first = true;
    auto settling = std::optional<CompletionHandle> {};
    auto rig = HostRig { [&](ComponentStore& store, Values, Completion completion) -> HostResult {
        if (!std::exchange(first, false))
            return {}; // abandoned
        settling = postWork(store, [&, completion = std::move(completion)](ComponentStore& /*running*/) {
            settling->release();
            completion->resolve([&, name](ValueBuilder& results) -> HostResult {
                CHECK(store.completions().outstanding() == 0);
                inner = call(store, other, name);
                results.scalar(uint32_t { 1 });
                return {};
            });
            return std::expected<void, CallError> {};
        });
        return {};
    } };
    other = rig.anotherInstance();
    CHECK(trapCodeOf(rig.callExport("sync")) == TrapCode::CannotEnter);
    REQUIRE(inner.has_value());
    CHECK(trapCodeOf(*inner) == TrapCode::BlockSync);
}

TEST_CASE("HostCalls.releaseThatIsNotTheLastOneWakesTheWait", "[threading]")
{
    // One call is abandoned while the loop is parked for two: the wake finds the other outstanding, and the
    // loop waits again, for its results or until it is abandoned too.
    isoline::fiber::testing::requireFiberBackends();
    auto const name = GENERATE(as<std::string_view> {}, "sync", "typed", "async");
    auto const resolves = GENERATE(true, false);
    auto first = Completion {};
    auto threads = Threads {};
    auto rig = HostRig { [&](ComponentStore&, Values, Completion completion) -> HostResult {
        if (!first)
        {
            first = std::move(completion);
            return {};
        }
        threads.emplace_back([&first, resolves, completion = std::move(completion)]() mutable {
            std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
            first.reset();
            std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
            if (resolves)
                completion->resolve(returning(8));
            completion.reset();
        });
        return {};
    } };
    REQUIRE(u32Result(rig.callExport("leave")) == 0);
    auto const outcome = rig.callExport(name);
    threads.clear();
    if (!resolves)
        CHECK(trapCodeOf(outcome) == (name == "typed" ? TrapCode::BlockSync : TrapCode::Deadlock));
    else if (name == "async")
        CHECK(u32Result(outcome) == packed((2U << 4U) | 1U, Subtask::State::Returned, 8));
    else
        CHECK(u32Result(outcome) == 8);
    CHECK(rig.store().hostCalls().size() == 0);
    CHECK(rig.store().completions().outstanding() == 0);
}

TEST_CASE("HostCalls.settledTwiceIsAContractViolation", "[.contract]")
{
    // Hidden: CTest runs it alone and expects the report
    // (isoline_component_contract_completion_settled_twice).
    ReportedContractChecks const checks;
    isoline::fiber::testing::requireFiberBackends();
    auto kept = Completion {};
    auto rig = HostRig { [&](ComponentStore&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    } };
    std::ignore = call(rig.store(), rig.instance, "leave");
    kept->resolve(returning(1));
    kept->fail(embedderFailure());
    std::puts("contract-test: the check let the second settlement through");
    FAIL("a completion was settled twice without a contract violation");
}

TEST_CASE("HostCalls.cancelledUnaskedIsAContractViolation", "[.contract]")
{
    // Hidden: CTest runs it alone and expects the report
    // (isoline_component_contract_completion_cancelled_unasked).
    ReportedContractChecks const checks;
    isoline::fiber::testing::requireFiberBackends();
    auto kept = Completion {};
    auto rig = HostRig { [&](ComponentStore&, Values, Completion completion) -> HostResult {
        kept = std::move(completion);
        return {};
    } };
    std::ignore = call(rig.store(), rig.instance, "leave");
    kept->cancelled();
    std::puts("contract-test: the check let the cancellation through");
    FAIL("a completion nobody asked to cancel was cancelled without a contract violation");
}
