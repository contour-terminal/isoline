// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/testing/ResourceDoubles.hpp>
#include <isoline/component/runtime/testing/StackThread.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>

using isoline::component::canonical::ResourceValue;
using isoline::component::canonical::TrapCode;
using isoline::component::canonical::ValueBuilder;
using isoline::component::canonical::Values;
using isoline::component::runtime::CallError;
using isoline::component::runtime::ComponentStore;
using isoline::component::runtime::FiberPolicy;
using isoline::component::runtime::GuestImplementor;
using isoline::component::runtime::HostResourceIdentity;
using isoline::component::runtime::HostResourceImport;
using isoline::component::runtime::IHostCallee;
using isoline::component::runtime::IHostResourceDestructor;
using isoline::component::runtime::InstantiationFailureKind;
using isoline::component::runtime::PassedValues;
using isoline::component::runtime::ResolvedImports;
using isoline::component::runtime::StoreState;
using isoline::component::runtime::TaskExclusivity;
using isoline::component::runtime::TaskInProgress;
using isoline::component::runtime::Thread;
using isoline::component::runtime::testing::asyncOptions;
using isoline::component::runtime::testing::call;
using isoline::component::runtime::testing::CallOutcome;
using isoline::component::runtime::testing::componentOfText;
using isoline::component::runtime::testing::embedderFailure;
using isoline::component::runtime::testing::Engines;
using isoline::component::runtime::testing::enginesWithCompiled;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::HarnessOptions;
using isoline::component::runtime::testing::hostFunction;
using isoline::component::runtime::testing::importsOf;
using isoline::component::runtime::testing::liftedExport;
using isoline::component::runtime::testing::RecordingDestructor;
using isoline::component::runtime::testing::trapCodeOf;

namespace
{

/// The options of a harness of the async and threading built-ins on @p engine, its calls on fibers as
/// @p fibers says, its polls seen by @p observer.
[[nodiscard]] HarnessOptions unwindOptions(isoline::api::ExecutionEngine engine,
                                           isoline::api::IPollObserver* observer = nullptr,
                                           FiberPolicy fibers = FiberPolicy::Static)
{
    auto options = asyncOptions(engine, fibers);
    options.features = options.features.with(isoline::component::ComponentFeature::Threading)
                           .with(isoline::component::ComponentFeature::MoreAsyncBuiltins);
    options.observer = observer;
    return options;
}

/// @p options with the component caps @p limits.
[[nodiscard]] HarnessOptions withLimits(HarnessOptions options,
                                        isoline::component::ComponentLimits const& limits)
{
    options.limits = limits;
    return options;
}

/// A callee component G, importing a resource type `r` and exporting:
/// - `block`, sync: raises G's backpressure, so a later async-typed call of G waits to enter;
/// - `hold`, stackful: takes an own<r>, then waits on an empty set forever (waitable-set.wait);
/// - `lent`, stackful: the same with a borrow<r>;
/// - `p`, stackful: suspends its thread forever (thread.suspend);
/// - `s`, stackful: waits on an empty set forever;
/// - `str`, sync: returns the string "x", which its caller lowers through its `realloc`;
/// - `trap`, sync: traps.
constexpr auto CalleeG = std::string_view { R"(
  (component $G
    (import "r" (type $r (sub resource)))
    (core module $libc (memory (export "mem") 1))
    (core instance $libc (instantiate $libc))
    (alias core export $libc "mem" (core memory $mem))
    (core func $bp.inc (canon backpressure.inc))
    (core func $set-new (canon waitable-set.new))
    (core func $wait (canon waitable-set.wait (memory $mem)))
    (core func $suspend (canon thread.suspend))
    (core module $m
      (import "" "mem" (memory 1))
      (import "" "bp.inc" (func $bp.inc))
      (import "" "set-new" (func $set-new (result i32)))
      (import "" "wait" (func $wait (param i32 i32) (result i32)))
      (import "" "suspend" (func $suspend (result i32)))
      (data (i32.const 16) "\18\00\00\00\01\00\00\00x")
      (func (export "block") (call $bp.inc))
      (func (export "hold") (param i32) (drop (call $wait (call $set-new) (i32.const 0))))
      (func (export "p") (drop (call $suspend)))
      (func (export "s") (drop (call $wait (call $set-new) (i32.const 0))))
      (func (export "str") (result i32) (i32.const 16))
      (func (export "trap") unreachable))
    (core instance $i (instantiate $m (with "" (instance
      (export "mem" (memory $mem))
      (export "bp.inc" (func $bp.inc))
      (export "set-new" (func $set-new))
      (export "wait" (func $wait))
      (export "suspend" (func $suspend))))))
    (func (export "block") (canon lift (core func $i "block")))
    (func (export "hold") async (param "h" (own $r)) (canon lift (core func $i "hold") async))
    (func (export "lent") async (param "h" (borrow $r)) (canon lift (core func $i "hold") async))
    (func (export "p") async (canon lift (core func $i "p") async))
    (func (export "s") async (canon lift (core func $i "s") async))
    (func (export "str") (result string) (canon lift (core func $i "str") (memory $mem)))
    (func (export "trap") (canon lift (core func $i "trap"))))
  (instance $g (instantiate $G (with "r" (type $r))))
)" };

/// A root component over CalleeG, importing the resource type `r`, `mk` (which makes an own<r>) and `mark`,
/// whose export `f` (async-typed, lifted without `async`) runs @p body, an expression of no value, then
/// traps (`unreachable`). Its core module imports $mk, $mark, $cancel (subtask.cancel), $subtask-drop,
/// $drop-r (resource.drop of r) and the lowers of G: $block, $str (sync; the string lowered through a
/// `realloc` that calls waitable-set.new) and $hold, $lent, $p, $s (async). Its export `trap` is G's.
[[nodiscard]] std::string rootOverG(std::string_view body)
{
    return std::string { R"((component
  (import "r" (type $r (sub resource)))
  (import "mk" (func $mk (result (own $r))))
  (import "mark" (func $mark))
)" } + std::string { CalleeG }
           + R"(
  (core func $set-new (canon waitable-set.new))
  (core module $libc
    (import "" "set-new" (func $set-new (result i32)))
    (memory (export "mem") 1)
    (func (export "realloc") (param i32 i32 i32 i32) (result i32) (drop (call $set-new)) (i32.const 64)))
  (core instance $libc (instantiate $libc (with "" (instance (export "set-new" (func $set-new))))))
  (alias core export $libc "mem" (core memory $mem))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $mk-core (canon lower (func $mk)))
  (core func $mark-core (canon lower (func $mark)))
  (core func $block (canon lower (func $g "block")))
  (core func $str (canon lower (func $g "str") (memory $mem) (realloc $realloc)))
  (core func $hold (canon lower (func $g "hold") async))
  (core func $lent (canon lower (func $g "lent") async))
  (core func $p (canon lower (func $g "p") async))
  (core func $s (canon lower (func $g "s") async))
  (core func $cancel (canon subtask.cancel))
  (core func $subtask-drop (canon subtask.drop))
  (core func $drop-r (canon resource.drop $r))
  (core module $m
    (import "" "mk" (func $mk (result i32)))
    (import "" "mark" (func $mark))
    (import "" "cancel" (func $cancel (param i32) (result i32)))
    (import "" "subtask-drop" (func $subtask-drop (param i32)))
    (import "" "drop-r" (func $drop-r (param i32)))
    (import "" "block" (func $block))
    (import "" "str" (func $str (param i32)))
    (import "" "hold" (func $hold (param i32) (result i32)))
    (import "" "lent" (func $lent (param i32) (result i32)))
    (import "" "p" (func $p (result i32)))
    (import "" "s" (func $s (result i32)))
    (func (export "f") (result i32)
      )" + std::string { body }
           + R"(
      unreachable))
  (core instance $i (instantiate $m (with "" (instance
    (export "mk" (func $mk-core))
    (export "mark" (func $mark-core))
    (export "cancel" (func $cancel))
    (export "subtask-drop" (func $subtask-drop))
    (export "drop-r" (func $drop-r))
    (export "block" (func $block))
    (export "str" (func $str))
    (export "hold" (func $hold))
    (export "lent" (func $lent))
    (export "p" (func $p))
    (export "s" (func $s))))))
  (export "trap" (func $g "trap"))
  (func (export "f") async (result u32) (canon lift (core func $i "f"))))
)";
}

/// A component whose async-typed export `f`, lifted stackful, calls its import `mark` before and after a
/// `thread.yield`, then returns.
constexpr auto MarksAroundAYield = std::string_view { R"((component
  (import "mark" (func $mark))
  (core func $mark (canon lower (func $mark)))
  (core func $yield (canon thread.yield))
  (core func $task.return (canon task.return))
  (core module $m
    (import "" "mark" (func $mark))
    (import "" "yield" (func $yield (result i32)))
    (import "" "task.return" (func $task.return))
    (func (export "f") (call $mark) (drop (call $yield)) (call $mark) (call $task.return)))
  (core instance $i (instantiate $m (with "" (instance
    (export "mark" (func $mark))
    (export "yield" (func $yield))
    (export "task.return" (func $task.return))))))
  (func (export "f") async (canon lift (core func $i "f") async)))
)" };

/// The guest frames below which DeepWaiter's `deep` blocks.
constexpr auto DeepFrames = uint32_t { 500 };

/// A component importing `mark`, whose sync export `f` calls the async-typed `deep` of a nested component
/// through an `async` lower and returns: `deep` recurses DeepFrames deep, then waits on an empty set forever,
/// each frame calling `mark` after the one below it returned. Its export `stop` calls `mark` and returns.
[[nodiscard]] std::string deepWaiter()
{
    return std::string { R"((component
  (import "mark" (func $mark))
  (component $G
    (import "mark" (func $mark))
    (core module $libc (memory (export "mem") 1))
    (core instance $libc (instantiate $libc))
    (alias core export $libc "mem" (core memory $mem))
    (core func $mark (canon lower (func $mark)))
    (core func $set-new (canon waitable-set.new))
    (core func $wait (canon waitable-set.wait (memory $mem)))
    (core module $m
      (import "" "mark" (func $mark))
      (import "" "set-new" (func $set-new (result i32)))
      (import "" "wait" (func $wait (param i32 i32) (result i32)))
      (func $down (param $left i32)
        (if (local.get $left)
          (then (call $down (i32.sub (local.get $left) (i32.const 1))))
          (else (drop (call $wait (call $set-new) (i32.const 0)))))
        (call $mark))
      (func (export "deep") (call $down (i32.const )" }
           + std::to_string(DeepFrames) + R"())))
    (core instance $i (instantiate $m (with "" (instance
      (export "mark" (func $mark))
      (export "set-new" (func $set-new))
      (export "wait" (func $wait))))))
    (func (export "deep") async (canon lift (core func $i "deep") async)))
  (instance $g (instantiate $G (with "mark" (func $mark))))
  (core func $mark (canon lower (func $mark)))
  (core func $deep (canon lower (func $g "deep") async))
  (core module $m
    (import "" "mark" (func $mark))
    (import "" "deep" (func $deep (result i32)))
    (func (export "f") (drop (call $deep)))
    (func (export "stop") (call $mark)))
  (core instance $i (instantiate $m (with "" (instance
    (export "mark" (func $mark))
    (export "deep" (func $deep))))))
  (func (export "f") (canon lift (core func $i "f")))
  (func (export "stop") (canon lift (core func $i "stop"))))
)";
}

/// A component whose export `make` returns an own of its resource `r`, whose destructor calls the import
/// `host`. Its export `trap` is a nested component's, which traps.
constexpr auto DestructorCallsHost = std::string_view { R"((component
  (import "host" (func $host))
  (component $C
    (core module $m (func (export "trap") unreachable))
    (core instance $i (instantiate $m))
    (func (export "trap") (canon lift (core func $i "trap"))))
  (instance $c (instantiate $C))
  (core func $host (canon lower (func $host)))
  (core module $d
    (import "" "host" (func $host))
    (func (export "dtor") (param i32) (call $host)))
  (core instance $d (instantiate $d (with "" (instance (export "host" (func $host))))))
  (type $r (resource (rep i32) (dtor (core func $d "dtor"))))
  (core func $new (canon resource.new $r))
  (core module $m
    (import "" "new" (func $new (param i32) (result i32)))
    (func (export "make") (result i32) (call $new (i32.const 7))))
  (core instance $i (instantiate $m (with "" (instance (export "new" (func $new))))))
  (export $re "r" (type $r))
  (func (export "make") (result (own $re)) (canon lift (core func $i "make")))
  (export "trap" (func $c "trap")))
)" };

/// Counts the HostReturn polls once armed.
class HostReturnCounter final: public isoline::api::IPollObserver
{
  public:
    void onPoll(isoline::api::PollSite site) noexcept override
    {
        if (armed == Armed::Yes && site == isoline::api::PollSite::HostReturn)
            ++hostReturns;
    }

    /// Whether it counts.
    enum class Armed : uint8_t
    {
        No,
        Yes,
    };

    Armed armed = Armed::No;  ///< Whether it counts.
    uint32_t hostReturns = 0; ///< The HostReturn polls counted.
};

/// A host function that makes the own 7 of @p resource.
[[nodiscard]] std::shared_ptr<IHostCallee> makerOf(std::shared_ptr<HostResourceIdentity const> resource)
{
    return hostFunction([resource = std::move(resource)](
                            ComponentStore& store,
                            Values const&,
                            ValueBuilder& results) -> std::expected<void, isoline::api::HostFailure> {
        auto const type = store.hostResourceTypeOf(*resource);
        if (!type)
            return std::unexpected { embedderFailure() };
        results.resource(ResourceValue { .type = *type, .rep = 7 });
        return {};
    });
}

/// A host resource's destructor that records each representation, and whether its store was busy.
class BusyDestructor final: public IHostResourceDestructor
{
  public:
    void destroy(uint32_t rep) noexcept override
    {
        destroyed.push_back(rep);
        activeCalls = store != nullptr ? store->activeCalls() : 0;
    }

    ComponentStore const* store = nullptr; ///< The store whose calls it counts.
    uint32_t activeCalls = 0;              ///< The calls in progress at the last destruction.
    std::vector<uint32_t> destroyed {};    ///< Each representation destroyed, in order.
};

/// A component importing the resource type `r`, `mk` (which makes an own<r>), and the host functions
/// `peek`, of a borrow<r>, and `host` and the async-typed `later`, of nothing. Its core module imports $mk,
/// $peek, $peek-guest (a nested component's, which traps), $host and $later (lowered async). It holds
/// @p functions.
[[nodiscard]] std::string borrowerOf(std::string_view functions)
{
    return std::string { R"((component
  (import "r" (type $r (sub resource)))
  (import "mk" (func $mk (result (own $r))))
  (import "peek" (func $peek (param "b" (borrow $r))))
  (import "host" (func $host))
  (import "later" (func $later async))
  (component $C
    (import "r" (type $r (sub resource)))
    (core module $m
      (func (export "peek") (param i32) unreachable)
      (func (export "trap") unreachable))
    (core instance $i (instantiate $m))
    (func (export "peek") (param "b" (borrow $r)) (canon lift (core func $i "peek")))
    (func (export "trap") (canon lift (core func $i "trap"))))
  (instance $c (instantiate $C (with "r" (type $r))))
  (core func $mk-core (canon lower (func $mk)))
  (core func $peek-core (canon lower (func $peek)))
  (core func $peek-guest (canon lower (func $c "peek")))
  (core func $host-core (canon lower (func $host)))
  (core func $later-core (canon lower (func $later) async))
  (core module $m
    (import "" "mk" (func $mk (result i32)))
    (import "" "peek" (func $peek (param i32)))
    (import "" "peek-guest" (func $peek-guest (param i32)))
    (import "" "host" (func $host))
    (import "" "later" (func $later (result i32)))
)" } + std::string { functions }
           + R"()
  (core instance $i (instantiate $m (with "" (instance
    (export "mk" (func $mk-core))
    (export "peek" (func $peek-core))
    (export "peek-guest" (func $peek-guest))
    (export "host" (func $host-core))
    (export "later" (func $later-core))))))
  (func (export "f") (canon lift (core func $i "f")))
  (export "trap" (func $c "trap"))
  (export "host" (func $host))))";
}

/// borrowerOf() @p functions on @p engine, its imports bound: `peek` and `later` fail as embedderFailure(),
/// `host` runs the host function given.
struct BorrowerRig
{
    explicit BorrowerRig(std::string_view functions,
                         isoline::api::ExecutionEngine engine,
                         std::shared_ptr<IHostCallee> host):
        harness { componentOfText(borrowerOf(functions)), asyncOptions(engine) }
    {
        destructor->store = harness.store.get();
        imports.values.emplace_back(HostResourceImport { .identity = resource, .destructor = destructor });
        imports.values.emplace_back(makerOf(resource));
        imports.values.emplace_back(failing());
        imports.values.emplace_back(std::move(host));
        imports.values.emplace_back(failing());
        imports.imports = { 0, 1, 2, 3, 4 };
    }

    /// A host function that fails as embedderFailure().
    [[nodiscard]] static std::shared_ptr<IHostCallee> failing()
    {
        return hostFunction([](ComponentStore&,
                               Values const&,
                               ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
            return std::unexpected { embedderFailure() };
        });
    }

    std::shared_ptr<HostResourceIdentity const> resource =
        std::make_shared<HostResourceIdentity const>(HostResourceIdentity { .name = "r" });
    std::shared_ptr<BusyDestructor> destructor = std::make_shared<BusyDestructor>();
    ResolvedImports imports {};
    Harness harness;
};

/// A root over CalleeG, instantiated with the host resource type `r` (destroyed by a RecordingDestructor),
/// `mk`, which makes the own<r> 7, and `mark`, which arms the harness's HostReturnCounter, then runs the
/// rig's @p onMark, if any.
struct UnwindRig
{
    explicit UnwindRig(std::string_view body,
                       isoline::api::ExecutionEngine engine,
                       std::function<void(ComponentStore&)> onMark = {},
                       isoline::component::ComponentLimits const& limits = {}):
        marked { std::move(onMark) },
        harness { componentOfText(rootOverG(body)), withLimits(unwindOptions(engine, &counter), limits) }
    {
        auto imports = ResolvedImports {};
        imports.values.emplace_back(HostResourceImport { .identity = resource, .destructor = destructor });
        imports.values.emplace_back(makerOf(resource));
        imports.values.emplace_back(hostFunction([this](ComponentStore& store, Values const&, ValueBuilder&)
                                                     -> std::expected<void, isoline::api::HostFailure> {
            counter.armed = HostReturnCounter::Armed::Yes;
            if (marked)
                marked(store);
            return {};
        }));
        imports.imports = { 0, 1, 2 };
        instance = harness.instance(imports);
    }

    std::shared_ptr<HostResourceIdentity const> resource =
        std::make_shared<HostResourceIdentity const>(HostResourceIdentity { .name = "r" });
    std::shared_ptr<RecordingDestructor> destructor = std::make_shared<RecordingDestructor>();
    HostReturnCounter counter {};
    std::function<void(ComponentStore&)> marked; ///< What `mark` runs.
    Harness harness;
    uint32_t instance = 0;
};

} // namespace

TEST_CASE("Unwind.lockdownGivesEverythingBack")
{
    // D13: three threads block (waitable-set.wait holding an own<r> it was passed, thread.suspend, and a
    // backpressure wait to enter G), then `f` traps. The outermost entry unwinds them and releases what they
    // held at the trap, not at the store's end, running no guest code and taking no HostReturn poll.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto threadsInside = std::size_t { 0 };
    auto rig = UnwindRig { R"(
      (drop (call $hold (call $mk)))
      (drop (call $p))
      (call $block)
      (drop (call $s))
      (call $mark))",
                           engine,
                           [&](ComponentStore& store) { threadsInside = store.scheduler().liveThreads(); } };
    auto& store = *rig.harness.store;
    auto const baselineLiveBytes = store.liveBytes()->live();
    auto const baselineHandles = store.resources().budget().used();

    auto const outcome = call(store, rig.instance, "f");
    CHECK(trapCodeOf(outcome) == TrapCode::Core); // the original trap, never Unwound
    CHECK(threadsInside == 4);                    // f's and the three blocked
    CHECK(store.state() == StoreState::LockedDown);
    CHECK(store.scheduler().liveThreads() == 0);
    CHECK(store.liveBytes()->live() == baselineLiveBytes);
    CHECK(store.resources().budget().used() == baselineHandles);
    CHECK(rig.destructor->destroyed.size() == 1); // the own the blocked `hold` held
    CHECK_FALSE(store.pendingTrap().isPending());
    // Only `mark`'s own return polled: the unwound built-ins returned without a poll.
    CHECK(rig.counter.hostReturns == 1);

    // While locked down, every entry is refused; the store's end destroys nothing more.
    CHECK(trapCodeOf(call(store, rig.instance, "f")) == TrapCode::CannotEnter);
    rig.harness.store.reset();
    CHECK(rig.destructor->destroyed.size() == 1);
}

TEST_CASE("Unwind.cancelBeforeStartLeavesTheOwnsWithTheCaller")
{
    // An async call's arguments are lifted when its callee starts (on_start), as definitions.py and Wasmtime
    // 51 lift them: a subtask cancelled before its callee started leaves the own it was passed in the
    // caller's table, which drops it itself. So a guest that does so in a loop orphans nothing (P12's carry
    // on ResourceStore::adoptOrphans()): the handle budget stays put and every own is destroyed as dropped.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto limits = isoline::component::ComponentLimits {};
    limits.maxHandles = 16;
    auto handlesAtMark = uint32_t { 0 };
    auto destroyedAtMark = std::size_t { 0 };
    UnwindRig rig { R"(
      (local $n i32) (local $own i32) (local $h i32) (local $s i32)
      (call $block)
      (loop $again
        (local.set $own (call $mk))
        (local.set $h (call $hold (local.get $own)))
        (local.set $s (i32.or (local.get $s) (i32.and (local.get $h) (i32.const 15))))
        (local.set $h (i32.shr_u (local.get $h) (i32.const 4)))
        (local.set $s (i32.or (local.get $s) (i32.shl (call $cancel (local.get $h)) (i32.const 8))))
        (call $subtask-drop (local.get $h))
        (call $drop-r (local.get $own))
        (local.set $n (i32.add (local.get $n) (i32.const 1)))
        (br_if $again (i32.lt_u (local.get $n) (i32.const 64))))
      (if (i32.ne (local.get $s) (i32.const 0x300)) (then (return (local.get $s))))
      (call $mark))",
                    engine,
                    [&](ComponentStore& store) {
                        handlesAtMark = store.resources().budget().used();
                        destroyedAtMark = rig.destructor->destroyed.size();
                    },
                    limits };
    auto& store = *rig.harness.store;

    auto const outcome = call(store, rig.instance, "f");
    // Every lower answered STARTING (0) and every cancel CANCELLED_BEFORE_STARTED (3), else `f` returns what
    // they answered.
    CHECK(trapCodeOf(outcome) == TrapCode::Core); // the body's `unreachable`, after `mark`
    CHECK(destroyedAtMark == 64);
    CHECK(handlesAtMark <= 4);
    rig.harness.store.reset();
    CHECK(rig.destructor->destroyed.size() == 64);
}

TEST_CASE("Unwind.deepCompiledFramesUnwind")
{
    // A call returns with a thread blocked DeepFrames guest frames deep; the interrupter then stops another
    // call. The lockdown ends every frame of the fiber as a trap does, compiled ones included, running no
    // guest code after the wait, and leaves no invocation or frame charged.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(enginesWithCompiled()));
    auto const mode =
        GENERATE(isoline::api::ExecutionMode::Production, isoline::api::ExecutionMode::Deterministic);
    auto options = unwindOptions(engine);
    options.mode = mode;
    // Room for the recursion, and a native stack a fiber affords where a Deterministic one must cover it.
    options.storeLimits = isoline::api::StoreLimits { .maxCallDepth = 2 * DeepFrames,
                                                      .maxStackValues = uint64_t { 1 } << 16,
                                                      .maxNestedInvocations = 8 };
    auto harness = Harness { componentOfText(deepWaiter()), options };
    auto marks = uint32_t { 0 };
    auto const instance =
        harness.instance(importsOf({ hostFunction([&](ComponentStore& store, Values const&, ValueBuilder&)
                                                      -> std::expected<void, isoline::api::HostFailure> {
            ++marks;
            store.coreStore().interrupter()->interrupt();
            return {};
        }) }));
    auto& store = *harness.store;
    // A Deterministic compiled entry refuses a thread with less native stack left than the grant the options
    // above need (a Windows main thread has 1 MiB), so both calls run on a thread of a stack that holds it.
    auto stack = std::size_t { 4 } << 20;
    if (auto const rule = isoline::api::hostFrameRule();
        rule && engine == isoline::api::ExecutionEngine::Compiled)
        stack += isoline::api::requiredNativeStack(*rule, options.storeLimits, isoline::api::WideValues::No);
    auto entered = false;
    auto liveAfterEnter = std::size_t { 0 };
    auto marksAfterEnter = uint32_t { 0 };
    auto outcome = CallOutcome {};
    isoline::component::runtime::testing::runOnStack(stack, [&] {
        entered = call(store, instance, "f").result.has_value();
        liveAfterEnter = store.scheduler().liveThreads();
        marksAfterEnter = marks;
        outcome = call(store, instance, "stop");
    });
    REQUIRE(entered);
    REQUIRE(liveAfterEnter == 1);
    CHECK(marksAfterEnter == 0);

    CHECK(trapCodeOf(outcome) == TrapCode::Interrupted);
    CHECK(marks == 1); // stop's own
    CHECK(store.state() == StoreState::LockedDown);
    CHECK(store.scheduler().liveThreads() == 0);
    CHECK(store.coreStore().used(isoline::api::Limit::NestedInvocations) == 0);
    CHECK(store.coreStore().used(isoline::api::Limit::StackValues) == 0);
    CHECK_FALSE(store.pendingTrap().isPending());
}

TEST_CASE("Unwind.pendingTrapIsTheLockdowns")
{
    // The trap that locks the store down is raised by a built-in (waitable-set.new in a `realloc`, which
    // may not leave) and crosses core frames as the carrier, while a thread is blocked: the caller gets it,
    // and the unwind after it leaves the carrier free.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto rig = UnwindRig { R"(
      (drop (call $s))
      (call $str (i32.const 0)))",
                           engine };
    auto& store = *rig.harness.store;

    auto const outcome = call(store, rig.instance, "f");
    CHECK(trapCodeOf(outcome) == TrapCode::CannotLeave);
    CHECK(store.state() == StoreState::LockedDown);
    CHECK(store.scheduler().liveThreads() == 0);
    CHECK_FALSE(store.pendingTrap().isPending());
}

TEST_CASE("Unwind.lockdownEndsTheLends")
{
    // A blocked callee was lent a borrow<r>: the lockdown gives back the lend's charge to the handle budget
    // with the slots'.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto rig = UnwindRig { "(drop (call $lent (call $mk)))", engine };
    auto& store = *rig.harness.store;
    auto const baselineHandles = store.resources().budget().used();

    CHECK(trapCodeOf(call(store, rig.instance, "f")) == TrapCode::Core);
    CHECK(store.scheduler().liveThreads() == 0);
    CHECK(store.resources().budget().used() == baselineHandles);
    CHECK(rig.destructor->destroyed.size() == 1);
}

TEST_CASE("Unwind.onlyTheOutermostEntry")
{
    // A host function swallows a nested call's trap while the call it runs in goes on, on the host's stack:
    // the store is locked down, but nothing is unwound or released until that call returns.
    auto const engine = GENERATE(from_range(Engines));
    auto nested = std::optional<TrapCode> {};
    auto destroyedInside = std::size_t { 1 };
    auto handlesInside = uint32_t { 0 };
    auto instance = uint32_t { 0 };
    auto rig = std::optional<BorrowerRig> {};
    rig.emplace(R"((func (export "f") (drop (call $mk)) (call $host)))",
                engine,
                hostFunction([&](ComponentStore& store,
                                 Values const&,
                                 ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
                    nested = trapCodeOf(call(store, instance, "trap"));
                    destroyedInside = rig->destructor->destroyed.size();
                    handlesInside = store.resources().budget().used();
                    return {};
                }));
    instance = rig->harness.instance(rig->imports);
    auto& store = *rig->harness.store;

    CHECK(trapCodeOf(call(store, instance, "f")) == TrapCode::CannotEnter);
    CHECK(nested == TrapCode::Core);
    CHECK(destroyedInside == 0);
    CHECK(handlesInside == 1);
    CHECK(rig->destructor->destroyed == std::vector<uint32_t> { 7 });
    CHECK(store.resources().budget().used() == 0);
}

TEST_CASE("Unwind.onlyTheOutermostEntryOnAFiber")
{
    // The same on a fiber, with another thread blocked: both stay until f's call returns.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto nested = std::optional<TrapCode> {};
    auto destroyedInside = std::size_t { 1 };
    auto threadsInside = std::size_t { 0 };
    auto rig = std::optional<UnwindRig> {};
    rig.emplace(R"((drop (call $hold (call $mk))) (call $mark))", engine, [&](ComponentStore& store) {
        nested = trapCodeOf(call(store, rig->instance, "trap"));
        destroyedInside = rig->destructor->destroyed.size();
        threadsInside = store.scheduler().liveThreads();
    });
    auto& store = *rig->harness.store;

    CHECK(trapCodeOf(call(store, rig->instance, "f")) == TrapCode::CannotEnter);
    CHECK(nested == TrapCode::Core);
    CHECK(destroyedInside == 0);
    CHECK(threadsInside == 2); // f's and hold's
    CHECK(rig->destructor->destroyed == std::vector<uint32_t> { 7 });
    CHECK(store.scheduler().liveThreads() == 0);
}

TEST_CASE("Unwind.notUnderARunningThread")
{
    // A thread the scheduler runs with no entry counted on the host's stack: the running thread alone holds
    // the unwind off while a call it made traps, its own frames being live.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto rig = UnwindRig { "", engine };
    auto& store = *rig.harness.store;
    auto& task = store.resources().tasks().begin(rig.instance, TaskExclusivity::Shared);
    auto nested = std::optional<TrapCode> {};
    auto activeInside = uint32_t { 1 };
    auto threadsInside = std::size_t { 0 };
    auto const made = store.scheduler().createThread(task, [&](Thread&) -> std::expected<void, CallError> {
        nested = trapCodeOf(call(store, rig.instance, "trap"));
        activeInside = store.activeCalls();
        threadsInside = store.scheduler().liveThreads();
        return {};
    });
    REQUIRE(made.has_value());

    auto const scope = store.coreStore().openInvocation(); // as an entry holds
    REQUIRE(store.scheduler().resume(made->get()).has_value());
    CHECK(nested == TrapCode::Core);
    CHECK(activeInside == 0);
    CHECK(threadsInside == 1);
    CHECK(store.state() == StoreState::LockedDown);
    store.unwindIfLockedDown();
    CHECK(store.resources().tasks().size() == 0);
}

TEST_CASE("Unwind.schedulerLoopIsInAnEntry")
{
    // f's thread yields, so its lift returned and the call runs the scheduler, which resumes it, on the
    // host's stack: the call is still counted there, where its caller's and its subtask's frames are live.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(MarksAroundAYield), asyncOptions(engine) };
    auto activeInside = std::vector<uint32_t> {};
    auto const instance =
        harness.instance(importsOf({ hostFunction([&](ComponentStore& store, Values const&, ValueBuilder&)
                                                      -> std::expected<void, isoline::api::HostFailure> {
            activeInside.push_back(store.activeCalls());
            return {};
        }) }));
    REQUIRE(call(*harness.store, instance, "f").result.has_value());
    REQUIRE(activeInside.size() == 2);
    CHECK(activeInside.front() > 0); // under the lift
    CHECK(activeInside.back() > 0);  // under the scheduler's loop
    CHECK(harness.store->activeCalls() == 0);
}

TEST_CASE("Unwind.hostDropsDestructorIsAnEntry")
{
    // The host drops a guest own, off any call: the destructor's host import swallows a nested call's trap,
    // while the destructor's task and its frames are live on the host's stack.
    auto const engine = GENERATE(from_range(Engines));
    auto harness = Harness { componentOfText(DestructorCallsHost), asyncOptions(engine) };
    auto instance = uint32_t { 0 };
    auto nested = std::optional<TrapCode> {};
    auto activeInside = uint32_t { 0 };
    auto tasksInside = std::size_t { 0 };
    instance =
        harness.instance(importsOf({ hostFunction([&](ComponentStore& store, Values const&, ValueBuilder&)
                                                      -> std::expected<void, isoline::api::HostFailure> {
            nested = trapCodeOf(call(store, instance, "trap"));
            activeInside = store.activeCalls();
            tasksInside = store.resources().tasks().size();
            return {};
        }) }));
    auto& store = *harness.store;
    auto const made = call(store, instance, "make");
    REQUIRE(made.values.has_value());
    auto const own = made.values->root(0).resource();
    auto const* const guest = std::get_if<GuestImplementor>(&store.resources().types()[own.type]);
    REQUIRE(guest != nullptr);

    auto const destroyed = store.callGuestDestructor(*guest, guest->componentInstance, own.rep);
    REQUIRE_FALSE(destroyed.has_value());
    CHECK(destroyed.error().code == TrapCode::CannotEnter);
    CHECK(nested == TrapCode::Core);
    CHECK(activeInside == 2); // the drop's and its host call's
    CHECK(tasksInside == 1);
    CHECK(store.activeCalls() == 0);
    store.unwindIfLockedDown(); // as the host's drop does (api ComponentStore::drop())
    CHECK(store.resources().tasks().size() == 0);
}

TEST_CASE("Unwind.startFunctionIsAnEntry")
{
    // A failure nested in a core start function, whose frames and the calls under it are live on the host's
    // stack: the instantiation is the outermost entry, so it unwinds and releases once they are gone.
    auto const engine = GENERATE(from_range(Engines));
    auto const failed = [&](std::string_view start) {
        auto rig = BorrowerRig { std::string { "(func (export \"f\")) (func $start " } + std::string { start }
                                     + ") (start $start)",
                                 engine,
                                 BorrowerRig::failing() };
        auto& store = *rig.harness.store;
        auto const instantiated = rig.harness.instantiate(rig.imports);
        REQUIRE_FALSE(instantiated.has_value());
        CHECK(store.state() == StoreState::LockedDown);
        CHECK(rig.destructor->destroyed == std::vector<uint32_t> { 7 });
        CHECK(store.resources().budget().used() == 0);
        CHECK(store.liveBytes()->live() == 0);
        CHECK(store.resources().tasks().size() == 0);
        CHECK(store.activeCalls() == 0);
        return instantiated.error().kind;
    };

    SECTION("a host callee lent a borrow fails")
    {
        CHECK(failed("(call $peek (call $mk))") == InstantiationFailureKind::HostFailure);
    }
    SECTION("a component callee lent a borrow traps")
    {
        CHECK(failed("(call $peek-guest (call $mk))") == InstantiationFailureKind::Trap);
    }
    SECTION("a host callee lowered async fails")
    {
        CHECK(failed("(drop (call $mk)) (drop (call $later))") == InstantiationFailureKind::HostFailure);
    }
}

TEST_CASE("Unwind.hostCalleeCalledByTheHost")
{
    // A host function the component re-exports fails as the outermost entry: what the store held goes back.
    auto const engine = GENERATE(from_range(Engines));
    auto rig = BorrowerRig { R"((func (export "f") (drop (call $mk))))", engine, BorrowerRig::failing() };
    auto const instance = rig.harness.instance(rig.imports);
    auto& store = *rig.harness.store;
    REQUIRE(call(store, instance, "f").result.has_value());
    CHECK(store.resources().budget().used() == 1);

    auto const function = store.function(instance, "host");
    REQUIRE(function.has_value());
    auto const& lifted = liftedExport(store, instance, "f"); // the same type, `func()`
    auto start = [&]() -> std::expected<PassedValues, CallError> {
        return PassedValues::withoutOwns(
            ValueBuilder { *lifted.side.arena, {}, store.liveBytes() }.finish().value());
    };
    auto resolve = [](PassedValues const&) -> std::expected<void, CallError> {
        return {};
    };
    auto const called = isoline::component::runtime::callComponentFunction(
        store, *function, lifted.side, lifted.type, start, resolve);
    REQUIRE_FALSE(called.has_value());
    CHECK(std::get<isoline::api::HostFailure>(called.error()) == embedderFailure());
    CHECK(rig.destructor->destroyed == std::vector<uint32_t> { 7 });
    CHECK(store.resources().budget().used() == 0);
}

TEST_CASE("Unwind.storeIsBusyUntilReleased")
{
    // A host destructor the release runs finds the store as busy as inside any call.
    auto const engine = GENERATE(from_range(Engines));
    auto rig = BorrowerRig { R"((func (export "f") (drop (call $mk)) unreachable))",
                             engine,
                             BorrowerRig::failing() };
    auto const instance = rig.harness.instance(rig.imports);
    CHECK(trapCodeOf(call(*rig.harness.store, instance, "f")) == TrapCode::Core);
    CHECK(rig.destructor->destroyed == std::vector<uint32_t> { 7 });
    CHECK(rig.destructor->activeCalls == 1);
    CHECK(rig.harness.store->activeCalls() == 0);
}

namespace
{

/// A component whose `trap` sets its thread's context slot 0 to 42 and traps, whose `keep` sets it to 7, and
/// whose `first` returns it.
constexpr auto SetsContextAndTraps = std::string_view { R"((component
  (core func $get (canon context.get i32 0))
  (core func $set (canon context.set i32 0))
  (core module $m
    (import "" "get" (func $get (result i32)))
    (import "" "set" (func $set (param i32)))
    (func (export "trap") (call $set (i32.const 42)) unreachable)
    (func (export "keep") (call $set (i32.const 7)))
    (func (export "first") (result i32) (call $get)))
  (core instance $i (instantiate $m (with "" (instance (export "get" (func $get)) (export "set" (func $set))))))
  (func (export "trap") (canon lift (core func $i "trap")))
  (func (export "keep") (canon lift (core func $i "keep")))
  (func (export "first") (result u32) (canon lift (core func $i "first"))))
)" };

} // namespace

TEST_CASE("Unwind.trapLeavesTheNextCallItsOwnSlots")
{
    // A thread sets context slot 0 and its core code traps. The core call is made below the canonical ABI,
    // whose calls lock the store down at a trap, so that the store still runs guest code: a call of a second
    // instance of the component starts with slots of its own, and a call the trapped one was nested in goes
    // on with its own.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(enginesWithCompiled()));
    CAPTURE(engine);
    auto harness = Harness { componentOfText(SetsContextAndTraps), unwindOptions(engine) };
    auto& store = *harness.store;
    auto const trapping = harness.instance();
    auto const other = harness.instance();
    auto& runtime = isoline::api::testing::RuntimeAccess::runtimeOf(store.coreStore());
    auto const run = [&](std::string_view name, std::span<isoline::api::Value> results) {
        return store.coreStore().call(liftedExport(store, trapping, name).core, {}, results).has_value();
    };
    SECTION("on a fiber of its own")
    {
        auto isTrapped = false;
        auto& task = store.resources().tasks().begin(trapping, TaskExclusivity::Exclusive);
        auto thread = store.scheduler().createThread(task, [&](Thread&) -> std::expected<void, CallError> {
            isTrapped = !run("trap", {});
            return {};
        });
        REQUIRE(thread.has_value());
        {
            auto const active = isoline::component::runtime::ActiveCall { store };
            auto const scope = store.coreStore().openInvocation();
            REQUIRE(store.scheduler().resume(thread->get()));
        }
        store.resources().tasks().end(task.id());
        CHECK(isTrapped);
    }
    SECTION("nested in a call on the host's stack")
    {
        auto const begin = [&] {
            return TaskInProgress::begin(
                store.resources().tasks(), store.scheduler(), store.instanceState(trapping));
        };
        auto const enclosing = begin();
        REQUIRE(enclosing.has_value());
        REQUIRE(run("keep", {}));
        {
            auto const nested = begin();
            REQUIRE(nested.has_value());
            CHECK_FALSE(run("trap", {}));
        }
        auto results = std::array<isoline::api::Value, 1> {};
        REQUIRE(run("first", results));
        CHECK(std::get<isoline::api::I32>(results[0]).bits == 7);
    }
    CHECK(runtime.contextSlots() == nullptr);
    REQUIRE(store.state() == StoreState::Live);
    CHECK(isoline::component::runtime::testing::u32Result(call(store, other, "first")) == 0);
}
