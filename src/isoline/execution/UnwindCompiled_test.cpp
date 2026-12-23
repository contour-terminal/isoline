// SPDX-License-Identifier: Apache-2.0
// The unwinder and the roots run under generated code (P5b Tasks 13–15, Decisions D15–D17): what
// Unwinder_test and CompiledRoots_test check on synthetic frames, checked on the frames the host's backend
// builds, against the reference interpreter. The Unwind polls in order, the steps used, the stack values
// charged and the call depth after a catch at every depth from 0 to 200; an uncaught exception leaving
// through the trampoline; an exception crossing a host frame and a nested invocation; a sweep's visits; the
// root cells' values; and a throw across a module boundary with the exception arena full. Each case runs
// where the host executes the code of a backend that lowers exception handling (x86-64 since P5b Task 14),
// and skips elsewhere.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/HostArchitecture.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/StackMaps.hpp>
#include <isoline/execution/FrameWalker.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/Unwinder.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::Feature;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::compileModule;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::runtime::Abrupt;
using isoline::runtime::ExecutionMode;
using isoline::runtime::I32;
using isoline::runtime::Limit;
using isoline::runtime::PollSite;
using isoline::runtime::Thrown;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

using Called = std::expected<std::vector<Value>, Abrupt>;

/// Both execution modes.
constexpr auto Modes = std::to_array({ ExecutionMode::Deterministic, ExecutionMode::Production });

/// Skips the calling case unless this host runs compiled code of a backend that lowers exception handling.
void requireCompiledExceptions()
{
    if (!hostRunsCompiledCode())
        SKIP("this host runs no compiled code");
    auto const architecture = hostConfig(ExecutionMode::Deterministic, {}).target.architecture;
    if (isoline::compiler::refusesModules(Feature::ExceptionHandling, architecture))
        SKIP("this host's backend does not lower exception handling yet");
}

/// @p config without exception handling and garbage collection: the configuration of a module compiled
/// without sites (D15), since a compile that holds garbage collection makes every call one (P20 Decision D5).
[[nodiscard]] isoline::compiler::CompileConfig withoutSites(isoline::compiler::CompileConfig config)
{
    config.features = config.features.without(Feature::ExceptionHandling).without(Feature::GarbageCollection);
    return config;
}

/// @p module compiled for this host with exception handling and tail calls among its features, in @p mode,
/// and instantiated with @p options.
[[nodiscard]] std::unique_ptr<CompiledInstance> compiled(
    std::shared_ptr<isoline::validate::ValidatedModule const> const& module,
    ExecutionMode mode,
    InstanceOptions options = {})
{
    auto config = hostConfig(mode, {});
    config.features = config.features.with(Feature::ExceptionHandling).with(Feature::TailCall);
    auto instance = CompiledInstance::create(module, config, std::move(options));
    if (!instance)
        UNSCOPED_INFO("refused: " << describe(instance.error()));
    REQUIRE(instance.has_value());
    return std::move(*instance);
}

/// Records every poll, in order.
class PollRecorder final: public isoline::runtime::IPollObserver
{
  public:
    void onPoll(PollSite site) noexcept override { _sites.push_back(site); }

    /// The polls so far.
    [[nodiscard]] std::vector<PollSite> const& sites() const noexcept { return _sites; }

  private:
    std::vector<PollSite> _sites;
};

/// What a probe saw of its store.
struct Probed
{
    uint64_t stackValues = 0; ///< chargedStackValues().
    uint64_t steps = 0;       ///< used(Steps).

    [[nodiscard]] bool operator==(Probed const&) const = default;
};

/// Imports of a host function "host" "probe" of no parameters that records what its store holds into
/// @p probed.
[[nodiscard]] std::function<std::vector<isoline::runtime::ExternValue>(isoline::runtime::Store&)> probeImport(
    std::vector<Probed>& probed)
{
    return [&probed](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType { .params = {}, .results = {} },
            isoline::runtime::makeHostFunction(
                [&probed](isoline::runtime::HostContext& context,
                          std::span<Value const> /*arguments*/,
                          std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                    auto const& seen = context.store();
                    probed.push_back(Probed { .stackValues = seen.chargedStackValues(),
                                              .steps = seen.used(Limit::Steps) });
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
}

/// Recursion of depth n that throws at its bottom, caught by the function that started it, which probes its
/// store after the catch, then recurses m deep without throwing (the call depth the catch left, which a frame
/// whose depth was not given back would exhaust sooner), and probes again before it returns.
constexpr auto Recursion = std::string_view { R"((module
  (import "host" "probe" (func $probe))
  (tag $e (param i32))
  (func $recurse (param i32)
    (if (i32.eqz (local.get 0)) (then (throw $e (i32.const 7))))
    (call $recurse (i32.sub (local.get 0) (i32.const 1))))
  ;; 1: catches the recursion's throw, then goes m deep.
  (func (param i32 i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (call $recurse (local.get 0)))
      (i32.const -1)
      (return))
    (call $probe)
    (call $deep (local.get 1))
    (i32.add (local.get 0))
    (call $probe))
  ;; 2: does not catch.
  (func (param i32) (result i32) (call $recurse (local.get 0)) (i32.const 0))
  (func $deep (param i32)
    (if (i32.eqz (local.get 0)) (then (return)))
    (call $deep (i32.sub (local.get 0) (i32.const 1))))
))" };

/// The call depth Recursion's cases run under: what its catcher and $deep reach exactly.
constexpr auto RecursionDepth = uint32_t { 300 };

/// The polls of @p sites but the Instantiation ones: a CompiledInstance's store was instantiated before its
/// first call, the reference's for each.
[[nodiscard]] std::vector<PollSite> invocationPolls(std::vector<PollSite> sites)
{
    std::erase(sites, PollSite::Instantiation);
    return sites;
}

/// Whether @p called ended with an uncaught exception.
[[nodiscard]] bool threw(Called const& called)
{
    return !called && std::holds_alternative<Thrown>(called.error());
}

} // namespace

TEST_CASE("Unwind.compiledMatchesTheReference")
{
    // At every depth from 0 to 200, in both modes: the outcome, the polls in order (the Unwind ones among
    // them), the steps used and the stack values charged after the catch, as the reference interpreter's; and
    // the call depth the catch left, which the executor counts and the store cannot show, through the
    // deepest recursion after it that fits the limit and the one past it, which traps as the reference's
    // does. Physical and logical frames are kept apart by the unwinder; only the logical ones show here.
    requireCompiledExceptions();
    auto const module = moduleOf(Recursion);
    auto limits = isoline::execution::testing::HarnessLimits;
    limits.maxCallDepth = RecursionDepth;
    // The catcher and $deep's m + 1 frames.
    auto const deepest = RecursionDepth - 2;
    for (auto const mode: Modes)
    {
        auto probed = std::vector<Probed> {};
        auto polls = PollRecorder {};
        auto instance = compiled(
            module,
            mode,
            InstanceOptions { .limits = limits, .observer = &polls, .imports = probeImport(probed) });
        for (auto const depth: std::views::iota(0U, 201U))
            for (auto const deep: { deepest, deepest + 1 })
            {
                INFO("mode " << static_cast<int>(mode) << ", depth " << depth << ", then " << deep);
                auto const arguments = std::vector<Value> { I32 { depth }, I32 { deep } };
                probed.clear();
                polls = PollRecorder {};
                auto const outcome = instance->call(1, arguments);
                auto const compiledProbed = probed;
                auto const compiledPolls = polls.sites();
                probed.clear();
                auto referencePolls = PollRecorder {};
                auto const reference = runReference(module,
                                                    1,
                                                    arguments,
                                                    InstanceOptions { .limits = limits,
                                                                      .observer = &referencePolls,
                                                                      .imports = probeImport(probed) });
                CHECK(outcome == reference.outcome);
                if (deep == deepest)
                    CHECK(outcome == Called { std::vector<Value> { I32 { depth + 7 } } });
                else
                    CHECK(outcome
                          == Called { std::unexpected { Abrupt { Trap { TrapCode::CallStackExhausted } } } });
                CHECK(compiledProbed == probed);
                CHECK(invocationPolls(compiledPolls) == invocationPolls(referencePolls.sites()));
                CHECK(instance->store().chargedStackValues() == 0);
            }
    }
}

TEST_CASE("Unwind.uncaughtBecomesThrownAtTheTrampoline")
{
    // No frame catches: the walk reaches the invocation's entry adapter, the stub leaves the exception
    // pending as Thrown, and the trap exit takes it out of the invocation through the trampoline, every
    // frame's depth and charge given back. The exception is the one thrown, its payload intact, and the
    // instance runs on.
    requireCompiledExceptions();
    auto const module = moduleOf(Recursion);
    for (auto const mode: Modes)
    {
        auto probed = std::vector<Probed> {};
        auto instance = compiled(module, mode, InstanceOptions { .imports = probeImport(probed) });
        for (auto const depth: { 0U, 1U, 30U })
        {
            INFO("depth " << depth);
            auto const arguments = std::vector<Value> { I32 { depth } };
            auto const outcome = instance->call(2, arguments);
            REQUIRE(threw(outcome));
            CHECK(threw(runReference(module, 2, arguments, InstanceOptions { .imports = probeImport(probed) })
                            .outcome));
            auto const& exception = instance->store().exception(std::get<Thrown>(outcome.error()).exception);
            CHECK(exception.payload == std::vector<Value> { I32 { 7 } });
            CHECK(instance->store().chargedStackValues() == 0);
            CHECK(instance->state().exitFramePointer == 0);
        }
        // Every frame's depth given back: the deepest recursion the limit allows still runs.
        CHECK(instance->call(
                  1,
                  std::vector<Value> { I32 { 3 },
                                       I32 { isoline::execution::testing::HarnessLimits.maxCallDepth - 2 } })
              == Called { std::vector<Value> { I32 { 10 } } });
    }
}

namespace
{

/// A catcher around a host function that invokes the guest again: "inner" throws through the nested
/// invocation, which leaves as Thrown, which the host returns; CallHost unwinds from the dispatched call's
/// site, and the catcher catches it.
constexpr auto ThroughHost = std::string_view { R"((module
  (import "host" "reenter" (func $reenter (param i32)))
  (tag $e (param i32))
  ;; 1: thrown in the nested invocation.
  (func $inner (param i32) (throw $e (i32.mul (local.get 0) (i32.const 2))))
  ;; 2: caught in the outer one.
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (call $reenter (local.get 0)))
      (i32.const -1)
      (return))
    (i32.add (i32.const 100)))
  ;; 3: thrown and caught in the nested invocation, which overwrites the exit frame there.
  (func $selfCaught (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (throw $e (local.get 0)))
      (i32.const -1)))
))" };

/// The imports of ThroughHost: "reenter", which invokes function @p inner of its caller's instance with its
/// argument, then, where that ended normally, throws an exception of the caller's tag 0 of its argument + 1
/// itself; either way it returns the Thrown.
[[nodiscard]] std::function<std::vector<isoline::runtime::ExternValue>(isoline::runtime::Store&)>
reenterImport(uint32_t inner)
{
    return [inner](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = {} },
            isoline::runtime::makeHostFunction(
                [inner](isoline::runtime::HostContext& context,
                        std::span<Value const> arguments,
                        std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                    auto const caller = context.callerInstance();
                    if (!caller)
                        return std::unexpected { Abrupt { Trap { TrapCode::Unreachable } } };
                    auto const& instance = context.store().moduleInstance(*caller);
                    auto results = std::vector<Value>(inner == 3 ? 1U : 0U);
                    if (auto const invoked = context.invoke(instance.functions[inner], arguments, results);
                        !invoked)
                        return invoked;
                    auto const exception = context.addException(
                        instance.tags[0],
                        std::vector<Value> { I32 { std::get<I32>(arguments[0]).bits + 1 } });
                    if (!exception)
                        return std::unexpected { exception.error() };
                    return std::unexpected { Abrupt { Thrown { .exception = *exception } } };
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
}

} // namespace

TEST_CASE("Unwind.crossesAHostFrame")
{
    // The exception "inner" throws leaves its nested invocation as Thrown, crosses the host frame that
    // invoked it, and unwinds from the outer invocation's dispatched call's site to the catcher, as the
    // reference interpreter ends it, with the same polls.
    requireCompiledExceptions();
    auto const module = moduleOf(ThroughHost);
    auto const options = InstanceOptions { .imports = reenterImport(1) };
    for (auto const mode: Modes)
    {
        auto polls = isoline::runtime::testing::PollCounter {};
        auto withPolls = options;
        withPolls.observer = &polls;
        auto instance = compiled(module, mode, withPolls);
        auto const arguments = std::vector<Value> { I32 { 21 } };
        auto const outcome = instance->call(1, arguments);
        auto referencePolls = isoline::runtime::testing::PollCounter {};
        auto referenceOptions = options;
        referenceOptions.observer = &referencePolls;
        CHECK(outcome == runReference(module, 1, arguments, referenceOptions).outcome);
        CHECK(outcome == Called { std::vector<Value> { I32 { 142 } } });
        for (auto const& row: isoline::runtime::PollSiteTable)
        {
            INFO(row.name);
            CHECK(polls.count(row.site) == referencePolls.count(row.site));
        }
        CHECK(instance->store().chargedStackValues() == 0);
    }
}

TEST_CASE("Unwind.reentrantHostKeepsTheOuterExit")
{
    // The host invokes a function that throws and catches inside the nested invocation, which records exit
    // frames of its own; then the host throws. CallHost unwinds from the outer invocation's exit frame, which
    // the nested one's scope gave back (ExitFrameScope, P5b D17), so the outer catcher catches, as the
    // reference does.
    requireCompiledExceptions();
    auto const module = moduleOf(ThroughHost);
    auto const options = InstanceOptions { .imports = reenterImport(3) };
    for (auto const mode: Modes)
    {
        auto instance = compiled(module, mode, options);
        auto const arguments = std::vector<Value> { I32 { 5 } };
        auto const outcome = instance->call(1, arguments);
        CHECK(outcome == runReference(module, 1, arguments, options).outcome);
        CHECK(outcome == Called { std::vector<Value> { I32 { 106 } } });
        CHECK(instance->state().exitFramePointer == 0);
    }
}

namespace
{

/// Throws in a loop, each exception caught by catch_all_ref and kept in $a, the one before in $b, under a
/// caller that keeps one of its own in $x: three frames' locals the sweeps of a small arena read, the dead
/// ones among them.
constexpr auto Sweeps = std::string_view { R"((module
  (import "host" "probe" (func $probe))
  (tag $e (param i32))
  (func $loop (param i32) (result i32) (local $a exnref) (local $b exnref) (local $i i32)
    (block $done
      (loop $again
        (br_if $done (i32.ge_u (local.get $i) (local.get 0)))
        (local.set $b (local.get $a))
        (local.set $a
          (block $h (result exnref)
            (try_table (catch_all_ref $h) (throw $e (local.get $i)))
            (unreachable)))
        (local.set $i (i32.add (local.get $i) (i32.const 1)))
        (br $again)))
    (call $probe)
    (local.get $i))
  ;; code 1: keeps one exception of its own, then runs the loop.
  (func (param i32) (result i32) (local $x exnref)
    (local.set $x
      (block $h (result exnref)
        (try_table (catch_all_ref $h) (throw $e (i32.const 99)))
        (unreachable)))
    (call $loop (local.get 0)))
))" };

} // namespace

TEST_CASE("CompiledRoots.sweepVisitsTheReferenceCount")
{
    // With the exception arena small, every throw past it first collects (Store::addException()): each
    // collection reads the root cells of every compiled frame and counts the opaque items as the reference's
    // roots count its locals and operands, so the Collection polls (none for a collection of fewer than
    // CollectionPollItems units, P20 D7) and the collections completed are the reference's; and where the
    // live exnrefs fill the arena, ExceptionLimitExceeded fires at the reference's throw: in Deterministic
    // mode, whose code roots the abstract stack as the reference does (P20 D6).
    requireCompiledExceptions();
    auto const module = moduleOf(Sweeps);
    for (auto const exceptions: { 4U, 2U })
        for (auto const mode: Modes)
        {
            INFO("arena " << exceptions << ", mode " << static_cast<int>(mode));
            auto limits = isoline::execution::testing::HarnessLimits;
            limits.maxExceptions = exceptions;
            auto probed = std::vector<Probed> {};
            auto polls = isoline::runtime::testing::PollCounter {};
            auto instance = compiled(
                module,
                mode,
                InstanceOptions { .limits = limits, .observer = &polls, .imports = probeImport(probed) });
            auto const arguments = std::vector<Value> { I32 { 12 } };
            auto const outcome = instance->call(1, arguments);
            auto const compiledProbed = probed;
            probed.clear();
            auto referencePolls = isoline::runtime::testing::PollCounter {};
            auto const reference = runReference(module,
                                                1,
                                                arguments,
                                                InstanceOptions { .limits = limits,
                                                                  .observer = &referencePolls,
                                                                  .imports = probeImport(probed) });
            CHECK(reference.collections != 0);
            if (exceptions == 4)
                CHECK(reference.outcome == Called { std::vector<Value> { I32 { 12 } } });
            else
                CHECK(reference.outcome
                      == Called { std::unexpected { Abrupt { Trap { TrapCode::ExceptionLimitExceeded } } } });
            if (mode == isoline::runtime::ExecutionMode::Production)
            {
                // Production code roots the live exnrefs alone (RootPolicy::Live, P20 D6, since P20b compiles
                // garbage collection): its collections free the dead ones the reference keeps, so it succeeds
                // where the reference fills the arena, never the reverse, and where both succeed it collects
                // no more often.
                CHECK(outcome == Called { std::vector<Value> { I32 { 12 } } });
                if (exceptions == 4)
                    CHECK(instance->store().completedCollections() <= reference.collections);
                continue;
            }
            CHECK(outcome == reference.outcome);
            CHECK(compiledProbed == probed);
            CHECK(polls.count(PollSite::Collection) == referencePolls.count(PollSite::Collection));
            CHECK(instance->store().completedCollections() == reference.collections);
        }
}

TEST_CASE("StackMaps.rootCellsHoldTheValue")
{
    // At a call's site, each root cell of the caller's frame holds an exnref of its root set, as the word
    // generated code keeps (decodeReferenceWord(cell) == root): read by a host function the caller passes the
    // exnref it holds in its locals, through the exit frame's walk. A local is written to its cell at
    // local.set, so both locals' cells hold it at the second call.
    requireCompiledExceptions();
    constexpr auto Wat = std::string_view { R"((module
  (import "host" "check" (func $check (param exnref)))
  (tag $e (param i32))
  (func (param i32) (result i32) (local $x exnref) (local $y exnref)
    (local.set $x
      (block $h (result exnref)
        (try_table (catch_all_ref $h) (throw $e (local.get 0)))
        (unreachable)))
    (call $check (local.get $x))
    (local.set $y (local.get $x))
    (call $check (local.get $y))
    (i32.const 1))
))" };
    CompiledInstance* running = nullptr;
    auto matches = std::vector<std::size_t> {};
    auto options = InstanceOptions {};
    options.imports = [&](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType { .params = { isoline::binary::ExnRef }, .results = {} },
            isoline::runtime::makeHostFunction(
                [&](isoline::runtime::HostContext& /*context*/,
                    std::span<Value const> arguments,
                    std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                    auto const root = std::get<isoline::runtime::Ref>(arguments[0]);
                    auto walker =
                        isoline::execution::FrameWalker { *running->record().codeIndex, running->state() };
                    auto const frame = walker.next();
                    REQUIRE(frame.has_value());
                    auto const* site = isoline::execution::exceptionSiteOf(*frame);
                    REQUIRE(site != nullptr);
                    auto const& code = *frame->code.code;
                    auto const& map = code.stackMaps[site->stackMap];
                    auto matched = std::size_t { 0 };
                    for (auto const slot:
                         std::span { code.stackMapSlots }.subspan(map.firstSlot, map.slotCount))
                    {
                        auto word = uint64_t { 0 };
                        std::memcpy(&word,
                                    reinterpret_cast<void const*>(
                                        frame->framePointer
                                        + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(slot))),
                                    sizeof(word));
                        auto const cell = isoline::execution::decodeReferenceWord(word);
                        CHECK((cell == root || cell.kind == isoline::runtime::RefKind::Null));
                        matched += cell == root ? 1U : 0U;
                    }
                    matches.push_back(matched);
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto const module = moduleOf(Wat);
    for (auto const mode: Modes)
    {
        INFO("mode " << static_cast<int>(mode));
        auto instance = compiled(module, mode, options);
        running = instance.get();
        matches.clear();
        CHECK(instance->call(0, std::vector<Value> { I32 { 4 } })
              == Called { std::vector<Value> { I32 { 1 } } });
        // $x's cell at the first call; $x's and $y's at the second. Production code roots the live references
        // alone (RootPolicy::Live, P20 D6): $x, live past the first call, and at the second none, both locals
        // being dead past it.
        CHECK(matches
              == (mode == isoline::runtime::ExecutionMode::Production ? std::vector<std::size_t> { 1, 0 }
                                                                      : std::vector<std::size_t> { 1, 2 }));
    }
}

TEST_CASE("Unwind.crossModuleThrowWithTheArenaFull")
{
    // A calls B, a compiled import from another module, with the exception arena full and an exnref live in
    // A. B's throw sweeps first: the sweep finds A's root through A's CallDispatched site, reclaims nothing,
    // and ExceptionLimitExceeded fires at that throw, as the reference's roots would have it. With room for
    // one more, B's exception is thrown and A catches it.
    requireCompiledExceptions();
    constexpr auto Thrower = std::string_view { R"((module
  (tag $e (export "e") (param i32))
  (func (export "throw") (param i32) (throw $e (local.get 0)))
))" };
    constexpr auto Holder = std::string_view { R"((module
  (import "b" "throw" (func $throw (param i32)))
  (import "b" "e" (tag $e (param i32)))
  (func (export "run") (param i32) (result i32) (local $kept exnref)
    (local.set $kept
      (block $h (result exnref)
        (try_table (catch_all_ref $h) (throw $e (i32.const 1)))
        (unreachable)))
    (block $caught (result i32)
      (try_table (catch $e $caught) (call $throw (local.get 0)))
      (i32.const -1)
      (return))
    (i32.add (i32.const 100))
    (i32.add (ref.is_null (local.get $kept))))
))" };
    for (auto const exceptions: { 1U, 2U })
        for (auto const mode: Modes)
        {
            INFO("arena " << exceptions << ", mode " << static_cast<int>(mode));
            auto limits = isoline::execution::testing::HarnessLimits;
            limits.maxExceptions = exceptions;
            auto thrower = compiled(moduleOf(Thrower), mode, InstanceOptions { .limits = limits });
            auto const& own = thrower->store().moduleInstance(thrower->context().moduleInstance);
            using isoline::runtime::ExternValue;
            auto const holder = thrower->instantiateBeside(
                moduleOf(Holder),
                { ExternValue { .kind = isoline::binary::ExternKind::Func, .address = own.functions[0] },
                  ExternValue { .kind = isoline::binary::ExternKind::Tag, .address = own.tags[0] } });
            REQUIRE(holder.has_value());
            auto const result = thrower->invoke((*holder)[1], std::vector<Value> { I32 { 5 } });
            if (exceptions == 1)
                CHECK(result
                      == Called { std::unexpected { Abrupt { Trap { TrapCode::ExceptionLimitExceeded } } } });
            else
                CHECK(result == Called { std::vector<Value> { I32 { 105 } } });
            CHECK(thrower->store().chargedStackValues() == 0);
        }
}

TEST_CASE("Unwind.acrossModulesWithAndWithoutSites")
{
    requireCompiledExceptions();
    // A frame of a module compiled without exception handling, its calls no sites (D15, frames without
    // sites), between the thrower and the catcher, both of modules with sites: the walk leaves it as a frame
    // without handlers, never reading its context slot, and the catch lands in the catcher's own frame.
    constexpr auto Thrower = std::string_view { R"((module
  (tag $e (export "e") (param i32))
  (func (export "throw") (param i32) (throw $e (local.get 0)))
))" };
    constexpr auto Plain = std::string_view { R"((module
  (import "a" "throw" (func $throw (param i32)))
  (func (export "pass") (param i32) (call $throw (i32.add (local.get 0) (i32.const 1))))
))" };
    constexpr auto Catcher = std::string_view { R"((module
  (import "p" "pass" (func $pass (param i32)))
  (import "a" "e" (tag $e (param i32)))
  (func (export "catch") (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (call $pass (local.get 0)))
      (i32.const -1))
    (i32.add (i32.const 100)))
))" };
    // The host's configuration offers exception handling since the P5b-b gate (Task 17), and garbage
    // collection since P20b: both left out here.
    auto const plainConfig = withoutSites(hostConfig(ExecutionMode::Deterministic, {}));
    auto const plain = compileModule(*moduleOf(Plain), plainConfig);
    REQUIRE(plain.has_value());
    CHECK((*plain)->compiled().exceptionSites.empty());
    auto thrower = compiled(moduleOf(Thrower), ExecutionMode::Deterministic);
    auto const& own = thrower->store().moduleInstance(thrower->context().moduleInstance);
    using isoline::runtime::ExternValue;
    // The plain module compiled without the feature, in the same store: its frame has no site.
    auto const passing = thrower->instantiateBeside(
        moduleOf(Plain),
        plainConfig,
        { ExternValue { .kind = isoline::binary::ExternKind::Func, .address = own.functions[0] } });
    REQUIRE(passing.has_value());
    REQUIRE(thrower->besideCode().size() == 1);
    CHECK(thrower->besideCode()[0]->compiled().exceptionSites.empty());
    CHECK_FALSE(thrower->besideCode()[0]->compiled().config.features.has(Feature::ExceptionHandling));
    auto const catcher = thrower->instantiateBeside(
        moduleOf(Catcher),
        { ExternValue { .kind = isoline::binary::ExternKind::Func, .address = (*passing)[1] },
          ExternValue { .kind = isoline::binary::ExternKind::Tag, .address = own.tags[0] } });
    REQUIRE(catcher.has_value());
    CHECK(thrower->invoke((*catcher)[1], std::vector<Value> { I32 { 5 } })
          == Called { std::vector<Value> { I32 { 106 } } });
}

TEST_CASE("Unwind.noStaleExitFrame")
{
    requireCompiledExceptions();
    // Module X records sites: A calls D, whose host call records its exit and returns normally; D returns. A
    // then calls B of module Y, compiled without the feature, whose CallHost records no exit, and whose host
    // throws. The exit a stub recorded is spent when it returns, so the walk from B's CallHost starts at none
    // and the exception leaves as Thrown, never at D's frame, which has returned (an invariant's abort, or a
    // frame's charge released twice). An engine compiles all its modules with one feature set (D15), so a
    // site-less module beside one with sites arises only here.
    constexpr auto X = std::string_view { R"((module
  (import "h" "ok" (func $ok))
  (table (export "t") 1 funcref)
  (func $d (call $ok))
  (func (result i32)
    (call $d)
    (block $h (try_table (catch_all $h) (call_indirect (i32.const 0))) (return (i32.const 0)))
    (i32.const 1))
))" };
    constexpr auto Y = std::string_view { R"((module
  (import "x" "t" (table 1 funcref))
  (import "h" "throws" (func $throws))
  (func $b (call $throws))
  (elem (i32.const 0) $b)
))" };
    auto tag = isoline::runtime::TagAddr {};
    auto throws = isoline::runtime::FuncAddr {};
    auto options = InstanceOptions {};
    options.imports = [&](isoline::runtime::Store& store) {
        tag = store.addTag(store.internType(isoline::binary::FuncType {})).value();
        auto const ok = store.addHostFunction(
            isoline::binary::FuncType {},
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext& /*context*/,
                   std::span<Value const> /*arguments*/,
                   std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> { return {}; }));
        auto const thrower = store.addHostFunction(
            isoline::binary::FuncType {},
            isoline::runtime::makeHostFunction(
                [&](isoline::runtime::HostContext& context,
                    std::span<Value const> /*arguments*/,
                    std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                    auto const exception = context.addException(tag, {});
                    if (!exception)
                        return std::unexpected { exception.error() };
                    return std::unexpected { Abrupt { Thrown { .exception = *exception } } };
                }));
        REQUIRE(ok.has_value());
        REQUIRE(thrower.has_value());
        throws = *thrower;
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *ok } };
    };
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        auto const plainConfig = withoutSites(hostConfig(mode, {}));
        auto x = compiled(moduleOf(X), mode, options);
        auto const& own = x->store().moduleInstance(x->context().moduleInstance);
        using isoline::runtime::ExternValue;
        auto const y = x->instantiateBeside(
            moduleOf(Y),
            plainConfig,
            { ExternValue { .kind = isoline::binary::ExternKind::Table, .address = own.tables[0] },
              ExternValue { .kind = isoline::binary::ExternKind::Func, .address = throws } });
        REQUIRE(y.has_value());
        REQUIRE(x->besideCode().back()->compiled().exceptionSites.empty());
        CHECK(threw(x->call(1, {})));
        // And again: the instance runs on, every frame released.
        CHECK(threw(x->call(1, {})));
    }
}
