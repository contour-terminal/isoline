// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineChoice.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/cache/IdentityEncoding.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/testing/DebuggedGuest.hpp>
#include <isoline/debug/testing/DebuggerAccess.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/Interpreter.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/interpreter/testing/Engines.hpp>
#include <isoline/interpreter/testing/Lowering.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/StoredValues.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

// The engine option for debug code, a store's debugger, and what the interpreter tells the debugger's hook.

using isoline::FeatureSet;
using isoline::api::DebugCode;
using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::EngineMismatch;
using isoline::api::ExecutionEngine;
using isoline::api::HeapMemoryAllocator;
using isoline::api::Imports;
using isoline::api::InstantiateError;
using isoline::api::Limit;
using isoline::api::Module;
using isoline::api::ObserverPollsMissing;
using isoline::api::Store;
using isoline::api::StoreError;
using isoline::api::StoreLimits;
using isoline::api::StoreOptions;
using isoline::api::Trap;
using isoline::api::TrapCode;
using isoline::api::Value;
using isoline::debug::BreakpointError;
using isoline::debug::BreakpointErrorCode;
using isoline::debug::BreakpointId;
using isoline::debug::Debugger;
using isoline::debug::DebuggerOptions;
using isoline::debug::FrameKind;
using isoline::debug::PausedGuest;
using isoline::debug::Resume;
using isoline::debug::ResumeKind;
using isoline::debug::StopAtEntry;
using isoline::debug::StopReason;
using isoline::debug::testing::DebuggedGuest;
using isoline::interpreter::Dispatch;
using isoline::runtime::DebugPosition;
using isoline::runtime::DebugVerdict;
using isoline::runtime::I32;
using isoline::runtime::IDebuggedInvocation;
using isoline::runtime::InstanceDebugState;
using isoline::runtime::testing::PollCounter;
namespace runtime = isoline::runtime;

namespace
{

/// A handler of a debugger that is asked for no stop.
class SilentHandler final: public isoline::debug::IDebugHandler
{
  public:
    [[nodiscard]] isoline::debug::Resume onStop(isoline::debug::PausedGuest& /*guest*/) override
    {
        return {};
    }
};

/// The interpreter's configuration under @p dispatch, with debug code or without.
[[nodiscard]] EngineConfig interpreterConfig(DebugCode debugCode,
                                             Dispatch dispatch = isoline::api::bestDispatch())
{
    return EngineConfig { .features = FeatureSet::all(),
                          .engine = ExecutionEngine::Interpreter,
                          .dispatch = dispatch,
                          .debugCode = debugCode };
}

/// The bytes of the module @p wat (REQUIRE: it compiles).
[[nodiscard]] std::vector<std::byte> wasmOf(std::string_view wat)
{
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// The module @p wat loaded by @p engine (REQUIRE: it loads).
[[nodiscard]] Module loadText(Engine const& engine, std::string_view wat)
{
    auto module = engine.load(wasmOf(wat));
    REQUIRE(module.has_value());
    return *module;
}

/// Sums 1 to its argument in a loop; "divide" divides 1 by its argument.
constexpr auto LoopGuest = std::string_view { R"((module
    (func (export "sum") (param $n i32) (result i32) (local $sum i32)
        (loop $next
            (local.set $sum (i32.add (local.get $sum) (local.get $n)))
            (br_if $next (local.tee $n (i32.sub (local.get $n) (i32.const 1)))))
        (local.get $sum))
    (func (export "divide") (param i32) (result i32) (i32.div_u (i32.const 1) (local.get 0)))))" };

/// What a call gave, and the steps it took.
struct Outcome
{
    std::optional<Value> result;  ///< Its one result; none where it trapped.
    std::optional<TrapCode> trap; ///< Its trap; none where it returned.
    uint64_t steps = 0;           ///< Limit::Steps after it.

    [[nodiscard]] bool operator==(Outcome const&) const = default;
};

/// @p options, fitted to this thread: the default nestings need more stack than a thread of 1 MiB has, which
/// is what a Windows program's first thread gets.
[[nodiscard]] StoreOptions fitted(StoreOptions options)
{
    options.stackFit = isoline::api::StackFit::FitToThisThread;
    return options;
}

/// The enumerator @p error is.
[[nodiscard]] std::string_view nameOf(StoreError error)
{
    switch (error)
    {
        case StoreError::NativeStackTooSmall: return "NativeStackTooSmall";
        case StoreError::StackBoundsUnavailable: return "StackBoundsUnavailable";
        case StoreError::NoBackendForHost: return "NoBackendForHost";
        case StoreError::HostMemory: return "HostMemory";
        case StoreError::DebugCodeMissing: return "DebugCodeMissing";
        case StoreError::DebuggerWithObserver: return "DebuggerWithObserver";
        case StoreError::DebuggerInUse: return "DebuggerInUse";
    }
    return "no StoreError";
}

/// How Store::create() ended: the error's name, or "made".
[[nodiscard]] std::string_view outcomeOf(std::expected<std::unique_ptr<Store>, StoreError> const& created)
{
    return created ? "made" : nameOf(created.error());
}

/// Calls LoopGuest's export @p name with @p argument in a store of @p engine and @p options.
[[nodiscard]] Outcome callLoopGuest(Engine const& engine,
                                    StoreOptions const& options,
                                    std::string_view name,
                                    uint32_t argument)
{
    auto allocator = HeapMemoryAllocator {};
    auto const store = Store::create(engine, allocator, fitted(options));
    REQUIRE(outcomeOf(store) == "made");
    auto const instance = (*store)->instantiate(loadText(engine, LoopGuest), Imports {});
    REQUIRE(instance.has_value());
    auto const function = instance->function(name);
    REQUIRE(function.has_value());
    auto const arguments = std::array { Value { I32 { argument } } };
    auto results = std::array<Value, 1> {};
    auto const called = instance->call(*function, arguments, results);
    auto outcome = Outcome { .result = std::nullopt, .trap = std::nullopt, .steps = 0 };
    if (called)
        outcome.result = results[0];
    else
    {
        REQUIRE(std::holds_alternative<Trap>(called.error().detail));
        outcome.trap = std::get<Trap>(called.error().detail).code;
    }
    outcome.steps = (*store)->used(Limit::Steps);
    return outcome;
}

/// A hook that asks for every stop or for chosen ones, records where each was, and answers as told.
class RecordingHook final: public runtime::IDebugHook
{
  public:
    /// What onStop() does after recording; goes on where empty.
    using Answer = std::function<DebugVerdict(IDebuggedInvocation&)>;

    /// @param attention Non-zero: every stop goes to the hook.
    /// @param breakpoints One bit per instruction ordinal: the stops that go to it anyway.
    /// @param answer What onStop() answers.
    RecordingHook(uint32_t attention, uint64_t breakpoints, Answer answer = {}):
        _attention { attention },
        _breakpoints { breakpoints },
        _state { .attention = &_attention, .breakpoints = _breakpoints.data() },
        _answer { std::move(answer) }
    {
    }

    [[nodiscard]] InstanceDebugState const* stateOf(runtime::ModuleInstance const& /*instance*/,
                                                    uint32_t /*address*/) override
    {
        return &_state;
    }

    void entered(IDebuggedInvocation& invocation) noexcept override { running.push_back(&invocation); }

    [[nodiscard]] DebugVerdict left(IDebuggedInvocation& invocation) noexcept override
    {
        balanced = balanced && !running.empty() && running.back() == &invocation;
        if (!running.empty())
            running.pop_back();
        ++leftCount;
        if (atLeft)
            atLeft(invocation);
        return DebugVerdict::Continue;
    }

    [[nodiscard]] DebugVerdict onStop(IDebuggedInvocation& invocation, uint32_t depth) noexcept override
    {
        balanced = balanced && !running.empty() && running.back() == &invocation;
        auto frames = std::vector<DebugPosition> {};
        for (auto const frame: std::views::iota(uint32_t { 0 }, invocation.frameCount()))
            frames.push_back(invocation.position(frame));
        stops.push_back(std::move(frames));
        depths.push_back(depth);
        return _answer ? _answer(invocation) : DebugVerdict::Continue;
    }

    void onTrap(IDebuggedInvocation& invocation, Trap const& trap) noexcept override
    {
        balanced = balanced && !running.empty() && running.back() == &invocation;
        traps.push_back(trap.code);
        if (atTrap)
            atTrap();
    }

    /// Asks for no stop but the breakpoints' from now on.
    void stopAsking() noexcept { _attention.store(0, std::memory_order_relaxed); }

    std::vector<std::vector<DebugPosition>> stops;    ///< Each stop's frames, the newest first.
    std::vector<uint32_t> depths;                     ///< The depth each stop was given.
    std::vector<IDebuggedInvocation*> running;        ///< The invocations entered and not left.
    uint32_t leftCount = 0;                           ///< The invocations left.
    std::vector<TrapCode> traps;                      ///< The traps told of.
    std::function<void()> atTrap;                     ///< What onTrap() does after recording, where set.
    std::function<void(IDebuggedInvocation&)> atLeft; ///< What left() does after recording, where set.
    bool balanced = true; ///< Whether every stop and leave named the newest invocation running.

  private:
    std::atomic<uint32_t> _attention;
    std::array<uint64_t, 1> _breakpoints; ///< Enough for the guests below, of at most 64 instructions.
    InstanceDebugState _state;
    Answer _answer;
};

/// Modules of debug code in a store whose hook is given: api::Store makes only the debugger's own.
class HookedGuest
{
  public:
    /// Instantiates @p wat, which imports nothing, under @p dispatch, its start function run (REQUIRE), in a
    /// store of @p limits.
    /// @param slotMemory What its invocations' slot chunks come from; must outlive the guest.
    HookedGuest(std::string_view wat,
                Dispatch dispatch,
                runtime::IDebugHook& hook,
                StoreLimits const& limits = {},
                std::pmr::memory_resource& slotMemory = *std::pmr::new_delete_resource()):
        HookedGuest { dispatch, hook, limits, slotMemory }
    {
        _address = instantiate(wat);
    }

    /// Instantiates @p wat, whose one import is the function @p host of type (i32) -> (i32), likewise.
    HookedGuest(std::string_view wat,
                Dispatch dispatch,
                runtime::IDebugHook& hook,
                std::shared_ptr<runtime::IHostFunction> host):
        HookedGuest { dispatch, hook, StoreLimits {}, *std::pmr::new_delete_resource() }
    {
        auto const function =
            _store.addHostFunction(isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                                               .results = { isoline::binary::I32 } },
                                   std::move(host));
        REQUIRE(function.has_value());
        _address = instantiate(wat, *function);
    }

    /// Instantiates another module @p wat, its one import the function at @p imported where it has one
    /// (REQUIRE).
    /// @return The instance's address.
    [[nodiscard]] uint32_t instantiate(std::string_view wat,
                                       std::optional<runtime::FuncAddr> imported = std::nullopt)
    {
        auto const bytes = wasmOf(wat);
        auto const module =
            isoline::validate::ValidatedModule::load(bytes,
                                                     FeatureSet::all(),
                                                     isoline::binary::DecodeLimits {},
                                                     isoline::validate::BodyOrder::InSectionOrder,
                                                     FeatureSet::none());
        REQUIRE(module.has_value());
        auto const code = isoline::interpreter::testing::lowered(
            *module,
            isoline::interpreter::LoweringConfig { .dispatch = _dispatch, .debugCode = DebugCode::Emitted });
        auto imports = std::vector<runtime::ExternValue> {};
        if (imported)
            imports.push_back({ .kind = isoline::binary::ExternKind::Func, .address = *imported });
        auto const address = runtime::instantiate(_store, _executor, *module, code, imports);
        REQUIRE(address.has_value());
        return *address;
    }

    /// Calls the module's function @p index of one i32 parameter and one i32 result.
    [[nodiscard]] std::expected<Value, runtime::Abrupt> call(uint32_t index, uint32_t argument)
    {
        return callIn(_address, index, argument);
    }

    /// Calls the function @p index, of one i32 parameter and one i32 result, of the instance at @p instance.
    [[nodiscard]] std::expected<Value, runtime::Abrupt> callIn(uint32_t instance,
                                                               uint32_t index,
                                                               uint32_t argument)
    {
        auto const arguments = std::array { Value { I32 { argument } } };
        auto results = std::array<Value, 1> {};
        return runtime::invokeChecked(
                   _store, _executor, _store.moduleInstance(instance).functions.at(index), arguments, results)
            .outcome.transform([&] { return results[0]; });
    }

    /// The store.
    [[nodiscard]] runtime::Store& store() noexcept { return _store; }

    /// The module instance's address.
    [[nodiscard]] uint32_t address() const noexcept { return _address; }

  private:
    /// The store and its executor, no module instantiated.
    HookedGuest(Dispatch dispatch,
                runtime::IDebugHook& hook,
                StoreLimits const& limits,
                std::pmr::memory_resource& slotMemory):
        _dispatch { dispatch },
        _store { limits, runtime::StoreServices { .allocator = _allocator, .debugHook = &hook } },
        _executor { dispatch, DebugCode::Emitted, slotMemory }
    {
    }

    Dispatch _dispatch;
    HeapMemoryAllocator _allocator;
    runtime::Store _store;
    isoline::interpreter::Interpreter _executor;
    uint32_t _address = 0;
};

/// Function 1 calls function 0, which adds one: ordinals 0 to 3 are function 0's, 4 to 6 function 1's.
constexpr auto CallingGuest = std::string_view { R"((module
    (func $increment (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
    (func (param i32) (result i32) (call $increment (local.get 0)))))" };

/// Ordinals 0 to 2 are the outer function's, which calls the host function (the import), 3 to 6 the nested
/// one's, which adds one and which reenterGuest() calls, and 7 to 9 a throwing one's.
constexpr auto ReenteringGuest = std::string_view { R"((module
    (import "host" "reenter" (func $reenter (param i32) (result i32)))
    (tag $oops)
    (func (param i32) (result i32) (call $reenter (local.get 0)))
    (func (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
    (func (param i32) (result i32) nop (throw $oops))))" };

/// A host function that invokes function @p index of the instance that called it with its own argument.
[[nodiscard]] std::shared_ptr<runtime::IHostFunction> reenterGuest(uint32_t index)
{
    return runtime::makeHostFunction(
        [index](runtime::HostContext& context,
                std::span<Value const> args,
                std::span<Value> results) noexcept -> std::expected<void, runtime::Abrupt> {
            auto const& caller = context.store().moduleInstance(context.callerInstance().value());
            return context.invoke(caller.functions.at(index), args, results);
        });
}

/// The dispatches this build compiled, one per run of the calling test case.
[[nodiscard]] Dispatch eachDispatch()
{
    return GENERATE(from_range(isoline::api::availableDispatches()));
}

} // namespace

TEST_CASE("Debugger.engineIdentityTellsDebugCodeApart")
{
    auto const production = interpreterConfig(DebugCode::Omitted).identity();
    auto const debug = interpreterConfig(DebugCode::Emitted).identity();
    CHECK(production != debug);
    CHECK(production.debugCode == DebugCode::Omitted);
    CHECK(debug.debugCode == DebugCode::Emitted);
    CHECK(isoline::cache::encodeIdentity(production) != isoline::cache::encodeIdentity(debug));
    CHECK(isoline::cache::decodeIdentity(isoline::cache::encodeIdentity(debug)) == debug);
    // The code of the other engines does not depend on it.
    for (auto const engine: { ExecutionEngine::Reference, ExecutionEngine::Compiled })
    {
        auto inputs = isoline::api::IdentityInputs { .engine = engine };
        auto const plain = isoline::api::identityOf(inputs);
        inputs.debugCode = DebugCode::Emitted;
        CHECK(isoline::api::identityOf(inputs) == plain);
    }
}

TEST_CASE("Debugger.debugCodeNeedsTheInterpreter")
{
    // Engine's constructor checks it (Contract.Engine.debugCodeNeedsTheInterpreter); chooseEngine(), which
    // configures an engine from what a person asked for, refuses it with a value.
    auto const cpu = isoline::execution::HostCpuFeatureProbe {};
    auto const pages = isoline::execution::HostPageSizeProbe {};
    class NoHandler final: public isoline::api::IFaultHandlerProvider
    {
      public:
        [[nodiscard]] isoline::api::FaultHandlerResult handler() override
        {
            return std::unexpected { isoline::execution::FaultHandlerError::NoHostTarget };
        }
    };
    auto handlers = NoHandler {};
    auto const environment = isoline::api::EngineChoiceEnvironment { .cpuProbe = cpu,
                                                                     .pageSizeProbe = pages,
                                                                     .faultHandlers = handlers };
    auto const choose = [&](ExecutionEngine engine) {
        return isoline::api::chooseEngine(
            isoline::api::EngineChoiceRequest { .engine = engine, .debugCode = DebugCode::Emitted },
            environment);
    };
    for (auto const engine: { ExecutionEngine::Reference, ExecutionEngine::Compiled })
    {
        auto const refused = choose(engine);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().reason == isoline::api::EngineChoiceError::DebugCodeNeedsInterpreter);
    }
    auto const chosen = choose(ExecutionEngine::Interpreter);
    REQUIRE(chosen.has_value());
    CHECK(chosen->config.debugCode == DebugCode::Emitted);
    CHECK(chosen->inputs.debugCode == DebugCode::Emitted);
}

TEST_CASE("Debugger.codeOfAnotherEngineHasNoStops")
{
    CHECK(runtime::ModuleCode { ExecutionEngine::Compiled }.debugStops().empty());
}

TEST_CASE("Contract.Engine.debugCodeNeedsTheInterpreter", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    std::ignore =
        Engine { EngineConfig { .engine = ExecutionEngine::Reference, .debugCode = DebugCode::Emitted } };
    FAIL("SURVIVED: an engine of debug code that is not the interpreter");
}

TEST_CASE("Debugger.aProductionStoreRefusesADebugModule")
{
    auto const production = Engine { interpreterConfig(DebugCode::Omitted) };
    auto const debug = Engine { interpreterConfig(DebugCode::Emitted) };
    auto allocator = HeapMemoryAllocator {};
    auto productionStore = Store { production, allocator };
    auto debugStore = Store { debug, allocator };
    auto const refused = productionStore.instantiate(loadText(debug, LoopGuest), Imports {});
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == InstantiateError { EngineMismatch {} });
    auto const refusedByDebug = debugStore.instantiate(loadText(production, LoopGuest), Imports {});
    REQUIRE_FALSE(refusedByDebug.has_value());
    CHECK(refusedByDebug.error() == InstantiateError { EngineMismatch {} });
}

TEST_CASE("Debugger.storeRefusesADebuggerWithoutDebugCode")
{
    auto handler = SilentHandler {};
    auto debugger = Debugger { handler };
    auto allocator = HeapMemoryAllocator {};
    for (auto const engine: { ExecutionEngine::Reference, ExecutionEngine::Interpreter })
    {
        auto const refused = Store::create(Engine { EngineConfig { .engine = engine } },
                                           allocator,
                                           StoreOptions { .limits = std::nullopt, .debugger = &debugger });
        CHECK(outcomeOf(refused) == "DebugCodeMissing");
    }
    // A refusal leaves the debugger free.
    CHECK(outcomeOf(Store::create(Engine { interpreterConfig(DebugCode::Emitted) },
                                  allocator,
                                  fitted(StoreOptions { .limits = std::nullopt, .debugger = &debugger })))
          == "made");
}

TEST_CASE("Debugger.storeRefusesADebuggerBesideAPollObserver")
{
    auto handler = SilentHandler {};
    auto debugger = Debugger { handler };
    auto observer = PollCounter {};
    auto allocator = HeapMemoryAllocator {};
    auto const refused =
        Store::create(Engine { interpreterConfig(DebugCode::Emitted) },
                      allocator,
                      StoreOptions { .limits = std::nullopt, .observer = &observer, .debugger = &debugger });
    CHECK(outcomeOf(refused) == "DebuggerWithObserver");
}

TEST_CASE("Debugger.oneDebuggerServesOneLiveStore")
{
    auto handler = SilentHandler {};
    auto debugger = Debugger { handler };
    auto allocator = HeapMemoryAllocator {};
    auto const engine = Engine { interpreterConfig(DebugCode::Emitted) };
    auto const options = StoreOptions { .limits = std::nullopt, .debugger = &debugger };
    auto const module = loadText(engine, LoopGuest);
    {
        auto const first = Store::create(engine, allocator, fitted(options));
        REQUIRE(outcomeOf(first) == "made");
        CHECK((*first)->instantiate(module, Imports {}).has_value());
        CHECK(outcomeOf(Store::create(engine, allocator, options)) == "DebuggerInUse");
        // Another thread's store may find it free, and taken only then.
        CHECK(isoline::debug::testing::DebuggerAccess::attach(debugger) == nullptr);
        // The refused store did not free it.
        CHECK(outcomeOf(Store::create(engine, allocator, options)) == "DebuggerInUse");
    }
    {
        // A store refused for another reason once it had the debugger gives it back.
        auto limits = StoreLimits {};
        limits.maxNestedInvocations = 10'000'000;
        auto const refused =
            Store::create(engine, allocator, StoreOptions { .limits = limits, .debugger = &debugger });
        CHECK(outcomeOf(refused) == "NativeStackTooSmall");
    }
    // The constructor takes it as create() does.
    auto store = Store { engine, allocator, options };
    CHECK(store.instantiate(module, Imports {}).has_value());
    CHECK(outcomeOf(Store::create(engine, allocator, options)) == "DebuggerInUse");
}

TEST_CASE("Contract.Store.debuggerServesOneLiveStore", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto handler = SilentHandler {};
    auto debugger = Debugger { handler };
    auto allocator = HeapMemoryAllocator {};
    auto const engine = Engine { interpreterConfig(DebugCode::Emitted) };
    auto const options = StoreOptions { .limits = std::nullopt, .debugger = &debugger };
    auto stores = std::vector<std::unique_ptr<Store>> {};
    stores.push_back(std::make_unique<Store>(engine, allocator, options));
    stores.push_back(std::make_unique<Store>(engine, allocator, options));
    FAIL("SURVIVED: two live stores of one debugger");
}

TEST_CASE("Contract.Debugger.outlivesItsStore", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto handler = SilentHandler {};
    auto allocator = HeapMemoryAllocator {};
    auto debugger = std::make_unique<Debugger>(handler);
    auto const store = Store { Engine { interpreterConfig(DebugCode::Emitted) },
                               allocator,
                               StoreOptions { .limits = std::nullopt, .debugger = debugger.get() } };
    REQUIRE(store.used(Limit::Steps) == 0);
    debugger.reset();
    FAIL("SURVIVED: a debugger destroyed before its store");
}

TEST_CASE("Debugger.instancesOfOneModuleShareItsBreakpoints")
{
    auto handler = SilentHandler {};
    auto debugger = Debugger { handler };
    auto allocator = HeapMemoryAllocator {};
    auto const engine = Engine { interpreterConfig(DebugCode::Emitted) };
    auto store = Store { engine, allocator, StoreOptions { .limits = std::nullopt, .debugger = &debugger } };
    auto const stateOf = [&](Module const& module) {
        auto const instance = store.instantiate(module, Imports {});
        REQUIRE(instance.has_value());
        auto const address = isoline::api::testing::RuntimeAccess::addressOf(*instance);
        auto const* const state = isoline::api::testing::runtimeOf(store).moduleInstance(address).debug;
        REQUIRE(state != nullptr);
        return state;
    };
    auto const module = loadText(engine, LoopGuest);
    // 70 nops and the end: a second word of breakpoints.
    auto wat = std::string { "(module (func" };
    for ([[maybe_unused]] auto const each: std::views::iota(0, 70))
        wat += " nop";
    auto const other = loadText(engine, wat + "))");

    auto const* const first = stateOf(module);
    auto const* const breakpoints = first->breakpoints;
    auto const* const others = stateOf(other);
    auto const* const second = stateOf(module);
    CHECK(second->breakpoints == breakpoints);
    CHECK(others->breakpoints != breakpoints);
    // What the first instance was given still stands.
    CHECK(first->breakpoints == breakpoints);
    // One word of attention for the whole store.
    CHECK(first->attention != nullptr);
    CHECK(others->attention == first->attention);
    CHECK(second->attention == first->attention);
    // No stop is asked for, in every word of either.
    CHECK(first->attention->load() == 0);
    CHECK(first->breakpoints[0] == 0);
    CHECK(std::ranges::all_of(std::span { others->breakpoints, 2 }, [](uint64_t word) { return word == 0; }));
}

TEST_CASE("Debugger.observedDebugStoreRefusesAtomicsCode")
{
    // Debug code has no observed bodies, so its atomics poll nothing an observer could see.
    constexpr auto AtomicGuest =
        std::string_view { "(module (memory 1) (func (result i32) (i32.atomic.load (i32.const 0))))" };
    auto const engine = Engine { interpreterConfig(DebugCode::Emitted) };
    auto const atomics = loadText(engine, AtomicGuest);
    auto observer = PollCounter {};
    auto allocator = HeapMemoryAllocator {};
    auto observed =
        Store { engine, allocator, StoreOptions { .limits = std::nullopt, .observer = &observer } };
    auto const refused = observed.instantiate(atomics, Imports {});
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == InstantiateError { ObserverPollsMissing {} });
    CHECK(observed.instantiate(loadText(engine, LoopGuest), Imports {}).has_value());
    CHECK(Store { engine, allocator }.instantiate(atomics, Imports {}).has_value());
    // The production interpreter lowers an observed body for it.
    auto const production = Engine { interpreterConfig(DebugCode::Omitted) };
    auto observedProduction =
        Store { production, allocator, StoreOptions { .limits = std::nullopt, .observer = &observer } };
    CHECK(observedProduction.instantiate(loadText(production, AtomicGuest), Imports {}).has_value());
}

TEST_CASE("Debugger.debugEngineWithoutADebuggerRunsAsProduction")
{
    // And so it does with one that never stops.
    auto const dispatch = eachDispatch();
    auto const production = Engine { interpreterConfig(DebugCode::Omitted, dispatch) };
    auto const debug = Engine { interpreterConfig(DebugCode::Emitted, dispatch) };
    auto handler = SilentHandler {};
    auto debugger = Debugger { handler };
    auto const debugged = StoreOptions { .limits = std::nullopt, .debugger = &debugger };

    auto const sum = callLoopGuest(production, {}, "sum", 100);
    CHECK(sum.result == Value { I32 { 5050 } });
    CHECK(sum.steps == 100); // the loop's back-edges, and the call's entry
    CHECK(callLoopGuest(debug, {}, "sum", 100) == sum);
    CHECK(callLoopGuest(debug, debugged, "sum", 100) == sum);

    auto const trapped = callLoopGuest(production, {}, "divide", 0);
    CHECK(trapped.trap == TrapCode::IntegerDivideByZero);
    CHECK(callLoopGuest(debug, {}, "divide", 0) == trapped);
    CHECK(callLoopGuest(debug, debugged, "divide", 0) == trapped);

    // The step limit cuts all of them off at the same step.
    auto limits = StoreLimits {};
    limits.maxSteps = 50;
    auto const limited = callLoopGuest(production, { .limits = limits }, "sum", 100);
    CHECK(limited.trap == TrapCode::StepLimitExceeded);
    CHECK(callLoopGuest(debug, { .limits = limits }, "sum", 100) == limited);
    CHECK(callLoopGuest(debug, { .limits = limits, .debugger = &debugger }, "sum", 100) == limited);
}

TEST_CASE("Debugger.preparesAnInstanceBeforeItsStartFunction")
{
    auto hook = RecordingHook { 1, 0 };
    auto guest = HookedGuest { "(module (func $start nop) (start $start))", eachDispatch(), hook };
    // nop, then the function's end.
    CHECK(hook.stops.size() == 2);
    CHECK(guest.store().moduleInstance(guest.address()).debug != nullptr);
    CHECK(hook.leftCount == 1);
    CHECK(hook.balanced);
}

TEST_CASE("Debugger.hookSeesEveryStopInOrder")
{
    auto hook = RecordingHook { 1, 0 };
    auto guest = HookedGuest { CallingGuest, eachDispatch(), hook };
    CHECK(guest.call(1, 41) == Value { I32 { 42 } });
    auto const at = [&](uint32_t codeIndex, uint32_t instruction) {
        return DebugPosition { .instance = guest.address(),
                               .codeIndex = codeIndex,
                               .instruction = instruction };
    };
    // In the callee, the caller stands at its call.
    CHECK(hook.stops
          == std::vector<std::vector<DebugPosition>> { { at(1, 0) },
                                                       { at(1, 1) },
                                                       { at(0, 0), at(1, 1) },
                                                       { at(0, 1), at(1, 1) },
                                                       { at(0, 2), at(1, 1) },
                                                       { at(0, 3), at(1, 1) },
                                                       { at(1, 2) } });
    CHECK(hook.depths == std::vector<uint32_t> { 1, 1, 2, 2, 2, 2, 1 });
    CHECK(hook.leftCount == 1);
    CHECK(hook.running.empty());
    CHECK(hook.balanced);
}

TEST_CASE("Debugger.hookSeesOnlyTheInstructionsAskedFor")
{
    // Without attention, only an instruction whose bit is set goes to the hook: ordinal 2, function 0's add.
    auto hook = RecordingHook { 0, 0b0100 };
    auto guest = HookedGuest { CallingGuest, eachDispatch(), hook };
    CHECK(guest.call(1, 1) == Value { I32 { 2 } });
    REQUIRE(hook.stops.size() == 1);
    CHECK(hook.stops[0][0].codeIndex == 0);
    CHECK(hook.stops[0][0].instruction == 2);
}

TEST_CASE("Debugger.aStopCostsNoStep")
{
    auto const dispatch = eachDispatch();
    /// How "sum" (LoopGuest's function 0) of 100 ended, and the steps it took.
    struct Run
    {
        std::expected<Value, runtime::Abrupt> outcome;
        uint64_t steps = 0;
        std::size_t stops = 0;
    };
    auto const run = [&](uint32_t attention, StoreLimits const& limits) {
        auto hook = RecordingHook { attention, 0 };
        auto guest = HookedGuest { LoopGuest, dispatch, hook, limits };
        auto const outcome = guest.call(0, 100);
        return Run { .outcome = outcome,
                     .steps = guest.store().used(Limit::Steps),
                     .stops = hook.stops.size() };
    };
    auto const checkAlike = [&](StoreLimits const& limits) {
        auto const idle = run(0, limits);
        auto const stopped = run(1, limits);
        CHECK(idle.stops == 0);
        CHECK(stopped.stops > 100);
        CHECK(stopped.outcome == idle.outcome);
        CHECK(stopped.steps == idle.steps);
        return stopped;
    };
    auto const whole = checkAlike(StoreLimits {});
    CHECK(whole.outcome == Value { I32 { 5050 } });
    CHECK(whole.steps == 100);
    // A budget that runs out does so at the same step.
    auto limits = StoreLimits {};
    limits.maxSteps = 50;
    auto const cut = checkAlike(limits);
    REQUIRE_FALSE(cut.outcome.has_value());
    CHECK(std::get<Trap>(cut.outcome.error()).code == TrapCode::StepLimitExceeded);
}

TEST_CASE("Debugger.hookSeesAnInvocationWithinAnother")
{
    // guest -> host -> guest: an invocation of its own, whose stops count the frames of both.
    auto hook = RecordingHook { 1, 0 };
    auto guest = HookedGuest { ReenteringGuest, eachDispatch(), hook, reenterGuest(2) };
    CHECK(guest.call(1, 41) == Value { I32 { 42 } });
    auto const at = [&](uint32_t codeIndex, uint32_t instruction) {
        return DebugPosition { .instance = guest.address(),
                               .codeIndex = codeIndex,
                               .instruction = instruction };
    };
    CHECK(hook.stops
          == std::vector<std::vector<DebugPosition>> { { at(0, 0) },
                                                       { at(0, 1) },
                                                       { at(1, 0) },
                                                       { at(1, 1) },
                                                       { at(1, 2) },
                                                       { at(1, 3) },
                                                       { at(0, 2) } });
    CHECK(hook.depths == std::vector<uint32_t> { 1, 1, 2, 2, 2, 2, 1 });
    CHECK(hook.leftCount == 2);
    CHECK(hook.running.empty());
    CHECK(hook.balanced);
}

TEST_CASE("Debugger.hookIsToldOfInvocationsAnExceptionLeaves")
{
    // Nothing catches it: it ends the invocation that throws, and through the host function the one that
    // called it.
    auto hook = RecordingHook { 1, 0 };
    auto guest = HookedGuest { ReenteringGuest, eachDispatch(), hook, reenterGuest(3) };
    auto const isThrown = [](std::expected<Value, runtime::Abrupt> const& outcome) {
        return !outcome.has_value() && std::holds_alternative<runtime::Thrown>(outcome.error());
    };
    CHECK(isThrown(guest.call(3, 0)));
    CHECK(hook.depths == std::vector<uint32_t> { 1, 1 });
    CHECK(hook.leftCount == 1);
    CHECK(hook.running.empty());
    CHECK(isThrown(guest.call(1, 0)));
    CHECK(hook.depths == std::vector<uint32_t> { 1, 1, 1, 1, 2, 2 });
    CHECK(hook.leftCount == 3);
    CHECK(hook.running.empty());
    CHECK(hook.balanced);
}

TEST_CASE("Debugger.positionNamesEachFramesInstance")
{
    // A function of one instance calls an imported one of another, of another module, in one invocation.
    auto hook = RecordingHook { 1, 0 };
    auto guest = HookedGuest { CallingGuest, eachDispatch(), hook };
    auto const imported = guest.store().moduleInstance(guest.address()).functions.at(0);
    auto const importer = guest.instantiate(R"((module
        (import "other" "increment" (func $increment (param i32) (result i32)))
        (func (param i32) (result i32) (call $increment (local.get 0)))))",
                                            imported);
    REQUIRE(importer != guest.address());
    CHECK(guest.callIn(importer, 1, 41) == Value { I32 { 42 } });
    auto const caller = [&](uint32_t instruction) {
        return DebugPosition { .instance = importer, .codeIndex = 0, .instruction = instruction };
    };
    auto const callee = [&](uint32_t instruction) {
        return DebugPosition { .instance = guest.address(), .codeIndex = 0, .instruction = instruction };
    };
    CHECK(hook.stops
          == std::vector<std::vector<DebugPosition>> { { caller(0) },
                                                       { caller(1) },
                                                       { callee(0), caller(1) },
                                                       { callee(1), caller(1) },
                                                       { callee(2), caller(1) },
                                                       { callee(3), caller(1) },
                                                       { caller(2) } });
    CHECK(hook.balanced);
}

TEST_CASE("Debugger.anOuterInvocationStandsAtItsCall")
{
    // Only the nested invocation has a breakpoint (ordinal 4, its i32.const), so that nothing but the idle
    // stops the outer one ran past says where it stands.
    auto outer = std::vector<DebugPosition> {};
    auto* recorded = static_cast<RecordingHook*>(nullptr);
    auto hook = RecordingHook { 0, 0b1'0000, [&](IDebuggedInvocation&) {
                                   if (recorded->running.size() == 2)
                                       outer.push_back(recorded->running.front()->position(0));
                                   return DebugVerdict::Continue;
                               } };
    recorded = &hook;
    auto guest = HookedGuest { ReenteringGuest, eachDispatch(), hook, reenterGuest(2) };
    CHECK(guest.call(1, 41) == Value { I32 { 42 } });
    REQUIRE(hook.stops.size() == 1);
    CHECK(hook.stops[0]
          == std::vector { DebugPosition { .instance = guest.address(), .codeIndex = 1, .instruction = 1 } });
    CHECK(outer
          == std::vector { DebugPosition { .instance = guest.address(), .codeIndex = 0, .instruction = 1 } });
}

namespace
{

/// A guest whose function 2 tail-calls the host function (the import) by the instructions put in: function 1
/// is the nested one, whose first instruction (ordinal 0) has the breakpoint; 3 calls 2; 4 calls 3; and 5
/// calls 2, then the host function itself.
constexpr auto TailCallingGuest = std::string_view { R"((module
    (type $unary (func (param i32) (result i32)))
    (import "host" "reenter" (func $reenter (type $unary)))
    (table funcref (elem $reenter))
    (func (type $unary) (local.get 0))
    (func $tail (type $unary) nop nop nop {})
    (func $caller (type $unary) (call $tail (local.get 0)))
    (func (type $unary) (call $caller (local.get 0)))
    (func (type $unary) (call $reenter (call $tail (local.get 0))))))" };

/// Every tail call that may reach a host function.
constexpr auto TailCallsOfTheHost = std::to_array<std::string_view>({
    "(return_call $reenter (local.get 0))",
    "(return_call_indirect (type $unary) (local.get 0) (i32.const 0))",
    "(return_call_ref $unary (local.get 0) (ref.func $reenter))",
});

} // namespace

TEST_CASE("Debugger.anOuterInvocationStandsBelowATailCallOfTheHost")
{
    // The tail-calling frame is gone while the host function runs, so the invocation's frames are those
    // below it, the newest at its call of the function that is gone.
    auto const tailCall = GENERATE(from_range(TailCallsOfTheHost));
    CAPTURE(tailCall);
    auto outer = std::vector<std::vector<DebugPosition>> {};
    auto* recorded = static_cast<RecordingHook*>(nullptr);
    auto hook =
        RecordingHook { 0, 0b1, [&](IDebuggedInvocation&) {
                           auto const& waiting = *recorded->running.front();
                           auto frames = std::vector<DebugPosition> {};
                           for (auto const frame: std::views::iota(uint32_t { 0 }, waiting.frameCount()))
                               frames.push_back(waiting.position(frame));
                           outer.push_back(std::move(frames));
                           return DebugVerdict::Continue;
                       } };
    recorded = &hook;
    auto guest = HookedGuest {
        std::vformat(TailCallingGuest, std::make_format_args(tailCall)), eachDispatch(), hook, reenterGuest(1)
    };
    auto const at = [&](uint32_t codeIndex, uint32_t instruction) {
        return DebugPosition { .instance = guest.address(),
                               .codeIndex = codeIndex,
                               .instruction = instruction };
    };
    using Frames = std::vector<std::vector<DebugPosition>>;
    SECTION("below one frame")
    {
        CHECK(guest.call(3, 42) == Value { I32 { 42 } });
        CHECK(outer == Frames { { at(2, 1) } });
        CHECK(hook.depths == std::vector<uint32_t> { 2 });
    }
    SECTION("below two")
    {
        CHECK(guest.call(4, 42) == Value { I32 { 42 } });
        CHECK(outer == Frames { { at(2, 1), at(3, 1) } });
        CHECK(hook.depths == std::vector<uint32_t> { 3 });
    }
    SECTION("the only frame: none is left")
    {
        CHECK(guest.call(2, 42) == Value { I32 { 42 } });
        CHECK(outer == Frames { {} });
        CHECK(hook.depths == std::vector<uint32_t> { 1 });
    }
    SECTION("and then a call of the host from the frame that went on")
    {
        CHECK(guest.call(5, 42) == Value { I32 { 42 } });
        CHECK(outer == Frames { { at(4, 1) }, { at(4, 2) } });
    }
    CHECK(hook.running.empty());
    CHECK(hook.balanced);
}

TEST_CASE("Debugger.hookIsToldOfAnInvocationThatTraps")
{
    auto hook = RecordingHook { 0, 0 };
    auto guest = HookedGuest { LoopGuest, eachDispatch(), hook };
    auto const trapped = guest.call(1, 0);
    REQUIRE_FALSE(trapped.has_value());
    CHECK(std::get<Trap>(trapped.error()).code == TrapCode::IntegerDivideByZero);
    CHECK(hook.traps == std::vector { TrapCode::IntegerDivideByZero });
    CHECK(hook.leftCount == 1);
    CHECK(hook.running.empty());
    CHECK(hook.balanced);
}

TEST_CASE("Debugger.aPausedInvocationHoldsNoReturnedFrames")
{
    // Function 0 calls function 1, which takes much slot memory and returns, by recursing or by its size;
    // then it stops at a nop, or traps. The hook may call the guest there, on the budget function 1's frames
    // gave back: their slots are free by then, and the paused frame is whole, before the calls and after.
    struct Callee
    {
        std::string_view name;
        std::string body;
    };
    auto manyLocals = std::string { "(local" };
    for ([[maybe_unused]] auto const local: std::views::iota(0, 5'000))
        manyLocals += " i64";
    auto const callees = std::vector<Callee> {
        { .name = "a deep recursion",
          .body = "(if (result i32) (local.get 0)"
                  " (then (call $callee (i32.sub (local.get 0) (i32.const 1)))) (else (i32.const 0)))" },
        { .name = "a big frame", .body = manyLocals + ") (local.get 0)" },
    };
    auto const& callee = callees[GENERATE_REF(range(std::size_t { 0 }, callees.size()))];
    auto const traps = GENERATE(false, true);
    CAPTURE(callee.name, traps);
    constexpr auto Argument = uint32_t { 5'000 };
    // Ordinal 5, after the local's two instructions and the call's three.
    constexpr auto PausesAt = uint64_t { 0b10'0000 };

    auto memory = isoline::interpreter::testing::CountingResource {};
    auto guest = std::optional<HookedGuest> {};
    auto pauses = 0;
    auto const pause = [&](IDebuggedInvocation& invocation) {
        ++pauses;
        CHECK(memory.held() <= (isoline::interpreter::FirstChunkSlots + isoline::interpreter::SpareChunkSlots)
                                   * sizeof(isoline::interpreter::Slot));
        auto const frame = std::vector { Value { I32 { Argument } }, Value { runtime::I64 { 7 } } };
        auto locals = std::vector<Value> {};
        invocation.readLocals(0, locals);
        CHECK(locals == frame);
        CHECK(guest->call(1, Argument).has_value());
        invocation.readLocals(0, locals);
        CHECK(locals == frame);
    };
    auto hook = RecordingHook { 0, traps ? 0 : PausesAt, [&](IDebuggedInvocation& invocation) {
                                   pause(invocation);
                                   return DebugVerdict::Continue;
                               } };
    hook.atTrap = [&] {
        pause(*hook.running.back());
    };
    guest.emplace(std::format(R"((module
        (func (param i32) (result i32) (local i64) (local.set 1 (i64.const 7))
            (drop (call $callee (local.get 0))) {} (local.get 0))
        (func $callee (param i32) (result i32) {})))",
                              traps ? "unreachable" : "nop",
                              callee.body),
                  eachDispatch(),
                  hook,
                  StoreLimits { .maxCallDepth = 2 * Argument },
                  memory);
    auto const outcome = guest->call(0, Argument);
    CHECK(pauses == 1);
    CHECK(outcome.has_value() != traps);
    if (outcome)
        CHECK(*outcome == Value { I32 { Argument } });
}

TEST_CASE("Debugger.aTrapWithoutAFrameHoldsNoSlots")
{
    // Function 0, whose frame is big, tail-calls a function whose frame the stack budget refuses: no frame is
    // left, and function 0's slots are free while the hook runs, which may call the guest.
    auto const locals = [](int count) {
        auto text = std::string { "(local" };
        for ([[maybe_unused]] auto const local: std::views::iota(0, count))
            text += " i64";
        return text + ")";
    };
    auto memory = isoline::interpreter::testing::CountingResource {};
    auto guest = std::optional<HookedGuest> {};
    auto hook = RecordingHook { 0, 0 };
    hook.atTrap = [&] {
        CHECK(hook.running.back()->frameCount() == 0);
        CHECK(memory.held() <= isoline::interpreter::SpareChunkSlots * sizeof(isoline::interpreter::Slot));
        CHECK(guest->call(2, 3) == Value { I32 { 3 } });
    };
    guest.emplace(std::format(R"((module
        (func (param i32) (result i32) {} (return_call $refused (local.get 0)))
        (func $refused (param i32) (result i32) {} (local.get 0))
        (func (param i32) (result i32) (local.get 0))))",
                              locals(5'000),
                              locals(20'000)),
                  eachDispatch(),
                  hook,
                  StoreLimits { .maxStackValues = 10'000 },
                  memory);
    CHECK_FALSE(guest->call(0, 1).has_value());
    CHECK(hook.traps == std::vector { TrapCode::CallStackExhausted });
}

TEST_CASE("Debugger.aCollectionAtATrapKeepsTheLocalsAlone")
{
    // The table.set traps with an object among its operands, which it may have used: only the one in the
    // local is kept.
    auto hook = RecordingHook { 0, 0 };
    auto guest = HookedGuest { R"((module (type $box (struct (field i32)))
        (table 1 (ref null $box))
        (func (param i32) (result i32) (local $kept (ref null $box))
            (local.set $kept (struct.new $box (local.get 0)))
            (table.set 0 (i32.const 1) (struct.new $box (i32.const 7)))
            (struct.get $box 0 (local.get $kept)))))",
                               eachDispatch(),
                               hook };
    // Where the next object goes, from the heap's start: how many bytes the objects before it take.
    auto const taken = [&guest]() -> uint64_t {
        auto& store = guest.store();
        auto const next = store.allocateDefaultStruct(store.moduleInstance(guest.address()).types.at(0));
        REQUIRE(next.has_value());
        return next->address - store.heapWindow().start;
    };
    auto before = uint64_t { 0 };
    auto after = uint64_t { 0 };
    hook.atTrap = [&] {
        before = taken();
        CHECK(guest.store().collect(isoline::garbagecollection::CollectionCause::HostRequest).has_value());
        after = taken();
    };
    auto const trapped = guest.call(0, 42);
    REQUIRE_FALSE(trapped.has_value());
    CHECK(std::get<Trap>(trapped.error()).code == TrapCode::OutOfBoundsTableAccess);
    CHECK(hook.traps.size() == 1);
    CHECK(after > 0);
    CHECK(before == 2 * after);
    // The store runs on.
    CHECK(guest.store().collect(isoline::garbagecollection::CollectionCause::HostRequest).has_value());
}

TEST_CASE("Debugger.terminateEndsTheInvocation")
{
    auto hook = RecordingHook { 1, 0, [](IDebuggedInvocation&) { return DebugVerdict::Terminate; } };
    auto guest = HookedGuest { CallingGuest, eachDispatch(), hook };
    auto const ended = guest.call(1, 1);
    REQUIRE_FALSE(ended.has_value());
    CHECK(std::get<Trap>(ended.error()).code == TrapCode::Interrupted);
    CHECK(hook.stops.size() == 1);
    // The store stays usable, which an interrupted one does not.
    hook.stopAsking();
    CHECK(guest.call(1, 1) == Value { I32 { 2 } });
}

TEST_CASE("Debugger.guestGoesOnWithWhatAStopChanged")
{
    auto* store = static_cast<runtime::Store*>(nullptr);
    auto changed = true;
    SECTION("memory 0, grown and so moved")
    {
        // The load reads the page the first stop added.
        auto hook = RecordingHook { 0, 0b0001, [&](IDebuggedInvocation&) {
                                       changed = changed && store->growMemory(0, 1).has_value();
                                       return DebugVerdict::Continue;
                                   } };
        auto guest = HookedGuest { R"((module (memory 1) (data (i32.const 0) "\2a")
            (func (param i32) (result i32)
                (i32.add (i32.load (local.get 0)) (i32.load (i32.const 0))))))",
                                   eachDispatch(),
                                   hook };
        store = &guest.store();
        CHECK(guest.call(0, 65'536) == Value { I32 { 42 } });
        CHECK(hook.stops.size() == 1);
    }
    SECTION("objects, moved by a collection that finds every operand")
    {
        // The first object is garbage, so that the others move: one kept in a local, one an operand.
        auto hook = RecordingHook {
            1,
            0,
            [&](IDebuggedInvocation&) {
                changed =
                    changed
                    && store->collect(isoline::garbagecollection::CollectionCause::HostRequest).has_value();
                return DebugVerdict::Continue;
            }
        };
        auto guest = HookedGuest { R"((module (type $box (struct (field i32)))
            (func (param i32) (result i32) (local $kept (ref null $box))
                (drop (struct.new $box (i32.const 7)))
                (local.set $kept (struct.new $box (local.get 0)))
                (i32.add
                    (struct.get $box 0 (struct.new $box (i32.const 2)))
                    (struct.get $box 0 (local.get $kept))))))",
                                   eachDispatch(),
                                   hook };
        store = &guest.store();
        CHECK(guest.call(0, 40) == Value { I32 { 42 } });
        CHECK(hook.stops.size() > 10);
    }
    CHECK(changed);
}

namespace
{

/// A store in which an interrupted collection pauses while a stop runs it: the table's slots, which it walks
/// before any frame's, take it past its first poll. Function 0 keeps an object of its argument across the
/// stop before its struct.get (ordinal 4); function 1 allocates one at the instruction it stops before
/// (ordinal 7).
constexpr auto PausingGuest = std::string_view { R"((module (type $box (struct (field i32)))
    (table {} (ref null $box) (struct.new $box (i32.const 9)))
    (func (param i32) (result i32) (local $kept (ref null $box))
        (local.set $kept (struct.new $box (local.get 0)))
        (struct.get $box 0 (local.get $kept)))
    (func (param i32) (result i32) (struct.get $box 0 (struct.new $box (local.get 0))))))" };

/// PausingGuest's stops: before function 0's struct.get, and before function 1's struct.new.
constexpr auto PausingGuestStops = uint64_t { 0b1001'0000 };

/// The slots of a table whose rest, once a collection paused within it, a resumed slice finishes before it
/// would poll.
constexpr auto FinishedByOneSlice = isoline::garbagecollection::CollectionPollItems + 64;

/// The slots of a table a resumed slice does not finish: it polls, and pauses again.
constexpr auto PausedAgainBySlice = 4 * FinishedByOneSlice;

/// A guest whose store is interrupted at its one stop, during which a collection then pauses.
class PausedAtAStop
{
  public:
    /// @param tableSize PausingGuest's table's slots.
    /// @param verdict How the hook has the guest go on.
    PausedAtAStop(uint64_t tableSize, DebugVerdict verdict):
        _hook { 0, PausingGuestStops, [this, verdict](IDebuggedInvocation&) {
                   auto& store = _guest->store();
                   store.interrupter()->interrupt();
                   auto const collected =
                       store.collect(isoline::garbagecollection::CollectionCause::HostRequest);
                   _wasPaused = !collected.has_value() && store.isCollectionPaused();
                   return verdict;
               } }
    {
        auto const wat = std::vformat(PausingGuest, std::make_format_args(tableSize));
        _guest.emplace(wat, eachDispatch(), _hook);
    }

    PausedAtAStop(PausedAtAStop const&) = delete;
    PausedAtAStop(PausedAtAStop&&) = delete;
    PausedAtAStop& operator=(PausedAtAStop const&) = delete;
    PausedAtAStop& operator=(PausedAtAStop&&) = delete;
    ~PausedAtAStop() = default;

    /// Calls function @p index with 42; REQUIREs that a collection paused at its stop.
    [[nodiscard]] std::expected<Value, runtime::Abrupt> call(uint32_t index)
    {
        auto outcome = _guest->call(index, 42);
        REQUIRE(_hook.stops.size() == 1);
        REQUIRE(_wasPaused);
        CHECK(_hook.leftCount == 1);
        CHECK(_hook.running.empty());
        CHECK(_hook.balanced);
        return outcome;
    }

    /// Has the hook complete the paused collection as it is told of the trap (REQUIRE: it is paused).
    void completeAtTrap()
    {
        _hook.atTrap = [this] {
            auto& store = _guest->store();
            REQUIRE(store.isCollectionPaused());
            CHECK(store.completePausedCollection(isoline::garbagecollection::PollMode::None).has_value());
        };
    }

    /// Has the hook do @p look as it is told that the invocation ended.
    void lookAtLeft(std::function<void(IDebuggedInvocation&)> look) { _hook.atLeft = std::move(look); }

    /// The store.
    [[nodiscard]] runtime::Store& store() noexcept { return _guest->store(); }

  private:
    RecordingHook _hook;
    std::optional<HookedGuest> _guest;
    bool _wasPaused = false;
};

/// Whether @p outcome is Trap{Interrupted}.
[[nodiscard]] bool isInterrupted(std::expected<Value, runtime::Abrupt> const& outcome)
{
    return !outcome.has_value() && std::holds_alternative<Trap>(outcome.error())
           && std::get<Trap>(outcome.error()).code == TrapCode::Interrupted;
}

} // namespace

TEST_CASE("Debugger.aStopCompletesACollectionPausedInIt")
{
    // The guest runs on without a poll, so it must find the heap whole.
    auto guest = PausedAtAStop { FinishedByOneSlice, DebugVerdict::Continue };
    CHECK(guest.call(0) == Value { I32 { 42 } });
    CHECK_FALSE(guest.store().isCollectionPaused());
    CHECK(guest.store().completedCollections() == 1);
}

TEST_CASE("Debugger.aTrapCompletesACollectionPausedAsItIsReported")
{
    auto hook = RecordingHook { 0, 0 };
    auto guest = HookedGuest { std::format(R"((module (type $box (struct (field i32)))
        (table {} (ref null $box) (struct.new $box (i32.const 9)))
        (func (param i32) (result i32) unreachable)))",
                                           FinishedByOneSlice),
                               eachDispatch(),
                               hook };
    auto& store = guest.store();
    hook.atTrap = [&store] {
        store.interrupter()->interrupt();
        CHECK_FALSE(store.collect(isoline::garbagecollection::CollectionCause::HostRequest).has_value());
        CHECK(store.isCollectionPaused());
    };
    auto const trapped = guest.call(0, 0);
    REQUIRE_FALSE(trapped.has_value());
    // Its own trap, not the interrupt's.
    CHECK(std::get<Trap>(trapped.error()).code == TrapCode::Unreachable);
    CHECK_FALSE(store.isCollectionPaused());
    CHECK(store.completedCollections() == 1);
}

TEST_CASE("Debugger.anAllocationAfterAStopFindsNoCollectionPaused")
{
    auto guest = PausedAtAStop { FinishedByOneSlice, DebugVerdict::Continue };
    // The interrupt stays raised, and an allocation polls (PollSite::Allocation).
    CHECK(isInterrupted(guest.call(1)));
    CHECK_FALSE(guest.store().isCollectionPaused());
}

TEST_CASE("Debugger.aStopEndsTheCallWhereItsCollectionPausesAgain")
{
    auto guest = PausedAtAStop { PausedAgainBySlice, DebugVerdict::Continue };
    CHECK(isInterrupted(guest.call(0)));
    CHECK(guest.store().isCollectionPaused());
    // The frames are gone from the end of the roots, so the collection still completes.
    CHECK(guest.store().completePausedCollection(isoline::garbagecollection::PollMode::None).has_value());
    CHECK(guest.store().completedCollections() == 1);
}

TEST_CASE("Debugger.aTrapFindsACollectionPausedAndMayCompleteIt")
{
    // The frame that trapped still stands: the collection visits it again.
    auto guest = PausedAtAStop { PausedAgainBySlice, DebugVerdict::Continue };
    guest.completeAtTrap();
    CHECK(isInterrupted(guest.call(0)));
    CHECK_FALSE(guest.store().isCollectionPaused());
    CHECK(guest.store().completedCollections() == 1);
}

TEST_CASE("Debugger.anInvocationIsLeftWithItsCollectionPaused")
{
    // What left() reads before it completes the collection is where the object was, not where it is.
    auto guest = PausedAtAStop { PausedAgainBySlice, DebugVerdict::Continue };
    auto looked = 0;
    guest.lookAtLeft([&](IDebuggedInvocation& invocation) {
        ++looked;
        auto& store = guest.store();
        auto const kept = [&] {
            auto locals = std::vector<Value> {};
            invocation.readLocals(0, locals);
            return std::get<runtime::Ref>(locals.at(1));
        };
        CHECK(store.isCollectionPaused());
        auto const early = kept();
        CHECK(store.completePausedCollection(isoline::garbagecollection::PollMode::None).has_value());
        auto const settled = kept();
        CHECK(early.address != settled.address);
        auto const type = store.objectTypeAt(settled.address);
        CHECK(type.has_value());
        if (type)
            CHECK(runtime::readStored(store.objectAt(settled.address)
                                          + store.objectLayouts().layoutOf(*type).fieldOffsets[0],
                                      isoline::garbagecollection::StorageKind::I32,
                                      isoline::binary::Extension::Zero)
                  == Value { I32 { 42 } });
    });
    CHECK(isInterrupted(guest.call(0)));
    CHECK(looked == 1);
    CHECK(guest.store().completedCollections() == 1);
}

TEST_CASE("Debugger.terminateWithACollectionPausedEndsTheCall")
{
    // Interrupted either way, and no guest code runs on: the collection is completed as far as the return
    // of a host function would complete it.
    SECTION("the collection completes")
    {
        auto guest = PausedAtAStop { FinishedByOneSlice, DebugVerdict::Terminate };
        CHECK(isInterrupted(guest.call(0)));
        CHECK_FALSE(guest.store().isCollectionPaused());
    }
    SECTION("the collection pauses again")
    {
        auto guest = PausedAtAStop { PausedAgainBySlice, DebugVerdict::Terminate };
        CHECK(isInterrupted(guest.call(0)));
        CHECK(guest.store().isCollectionPaused());
        CHECK(guest.store().completePausedCollection(isoline::garbagecollection::PollMode::None).has_value());
    }
}

// What a debugger's client sees, of guests that really stop (debug/testing/DebuggedGuest.hpp).

namespace
{

/// 0: local.get, i32.const, i32.add, end. 1: local.get, call, call, end.
constexpr auto TwoCalls = std::string_view { R"((module (type $unary (func (param i32) (result i32)))
    (func $leaf (type $unary) (i32.add (local.get 0) (i32.const 1)))
    (func (export "main") (type $unary) (call $leaf (call $leaf (local.get 0))))))" };

/// The host function (function 0) is called by 1, and tail-called by 2, which 3 calls; 4 is a leaf, and 5
/// calls 3.
constexpr auto HostCalls = std::string_view { R"((module (type $unary (func (param i32) (result i32)))
    (import "host" "call" (func $host (type $unary)))
    (func (export "calls") (type $unary) (call $host (local.get 0)))
    (func $tail (export "tailCalls") (type $unary) (return_call $host (local.get 0)))
    (func $below (export "below") (type $unary) (call $tail (local.get 0)))
    (func (export "leaf") (type $unary) (i32.add (local.get 0) (i32.const 1)))
    (func (export "belowTwo") (type $unary) (call $below (local.get 0)))))" };

using Stops = std::vector<std::string>;
using isoline::debug::testing::isInterrupted;

} // namespace

TEST_CASE("Debugger.stopsBeforeTheInstruction")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    // 0: i32.const, local.get, i32.store, local.get, end.
    auto const module = debugged.load("a", R"((module (memory (export "memory") 1)
        (func (export "main") (param i32) (result i32)
            (i32.store (i32.const 0) (local.get 0)) (local.get 0))))");
    auto const instance = debugged.instantiate(module);
    auto const memory = instance.memory("memory").value();
    auto const stored = [&] {
        return std::to_integer<int>(instance.memoryRange(memory, 0, 1).value()[0]);
    };
    auto const store = debugged.breakAt(module, 0, 2);
    auto const after = debugged.breakAt(module, 0, 3);
    auto seen = std::vector<std::pair<std::optional<BreakpointId>, int>> {};
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        CHECK(guest.reason() == StopReason::Breakpoint);
        seen.emplace_back(guest.breakpoint(), stored());
        return std::nullopt;
    };
    CHECK(debugged.call(instance, "main", 42) == 42U);
    CHECK(debugged.stops == Stops { "Breakpoint a0:2", "Breakpoint a0:3" });
    CHECK(seen == decltype(seen) { { store, 0 }, { after, 42 } });
}

TEST_CASE("Debugger.stopsInAStartFunction")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const module = debugged.load("a", "(module (func $start nop) (start $start))");
    // Before anything of it is instantiated.
    std::ignore = debugged.breakAt(module, 0, 0);
    debugged.resumes = { Resume { ResumeKind::StepOver } };
    std::ignore = debugged.instantiate(module);
    CHECK(debugged.stops == Stops { "Breakpoint a0:0", "Step a0:1" });
}

TEST_CASE("Debugger.stopsInEveryInstanceOfAModule")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const module = debugged.load("a", TwoCalls);
    auto const other = debugged.load("b", TwoCalls);
    auto const before = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 1, 0);
    auto const later = debugged.instantiate(module);
    auto const unrelated = debugged.instantiate(other);
    auto instances = std::vector<uint32_t> {};
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        instances.push_back(guest.frames().front().instance);
        return std::nullopt;
    };
    for (auto const& instance: { before, later, unrelated })
        CHECK(debugged.call(instance, "main", 1) == 3U);
    CHECK(debugged.stops == Stops { "Breakpoint a1:0", "Breakpoint a1:0" });
    REQUIRE(instances.size() == 2);
    CHECK(instances[0] != instances[1]);
}

TEST_CASE("Debugger.aHandlerMayClearAndSetBreakpoints")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const module = debugged.load("a", TwoCalls);
    auto const instance = debugged.instantiate(module);
    auto current = debugged.breakAt(module, 0, 0);
    auto next = uint32_t { 1 };
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        CHECK(guest.breakpoint() == current);
        CHECK(debugged.debugger().clearBreakpoint(current).has_value());
        if (next < 4)
            current = debugged.breakAt(module, 0, next++);
        return std::nullopt;
    };
    CHECK(debugged.call(instance, "main", 1) == 3U);
    // Each set the next one, and the last none: the second call stops nowhere.
    CHECK(
        debugged.stops
        == Stops {
            "Breakpoint a0:0 a1:1", "Breakpoint a0:1 a1:1", "Breakpoint a0:2 a1:1", "Breakpoint a0:3 a1:1" });
}

TEST_CASE("Debugger.twoBreakpointsAtOnePlaceClearSeparately")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const module = debugged.load("a", TwoCalls);
    auto const instance = debugged.instantiate(module);
    auto const first = debugged.breakAt(module, 1, 2);
    auto const second = debugged.breakAt(module, 1, 2);
    CHECK(first != second);
    auto seen = std::vector<std::optional<BreakpointId>> {};
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        seen.push_back(guest.breakpoint());
        return std::nullopt;
    };
    CHECK(debugged.call(instance, "main", 1) == 3U);
    CHECK(debugged.debugger().clearBreakpoint(first).has_value());
    CHECK(debugged.call(instance, "main", 1) == 3U);
    CHECK(debugged.debugger().clearBreakpoint(second).has_value());
    CHECK(debugged.call(instance, "main", 1) == 3U);
    // One stop for both, by the first; then the second alone; then none.
    CHECK(seen == std::vector<std::optional<BreakpointId>> { first, second });
    // A number is not used again.
    auto const third = debugged.breakAt(module, 1, 2);
    CHECK(third != first);
    CHECK(third != second);
    auto const noSuchBreakpoint =
        std::unexpected { BreakpointError { .code = BreakpointErrorCode::NoSuchBreakpoint } };
    CHECK(debugged.debugger().clearBreakpoint(first) == noSuchBreakpoint);
    CHECK(debugged.debugger().clearBreakpoint(BreakpointId {}) == noSuchBreakpoint);
}

TEST_CASE("Debugger.refusesABreakpointThatCannotStop")
{
    auto debugged = DebuggedGuest { isoline::api::bestDispatch() };
    auto const module = debugged.load("a", TwoCalls);
    auto const start = module.at(0, 1);
    auto const inside =
        isoline::debug::CodeLocation { .function = start.function, .offset = start.offset + 1 };
    CHECK(debugged.debugger().setBreakpoint(module.module, inside)
          == std::unexpected {
              BreakpointError { .code = BreakpointErrorCode::NotAStop, .nextStop = module.at(0, 2) } });
    auto const production = Engine { interpreterConfig(DebugCode::Omitted) };
    CHECK(debugged.debugger().setBreakpoint(loadText(production, TwoCalls), start)
          == std::unexpected { BreakpointError { .code = BreakpointErrorCode::NoDebugCode } });
}

TEST_CASE("Debugger.pausesFromAnotherThread")
{
    // The guest loops for ever, and says that it runs through the host function.
    auto debugged = DebuggedGuest { eachDispatch() };
    auto isRunning = std::atomic<bool> { false };
    debugged.imports.define(
        "host",
        "started",
        isoline::binary::FuncType {},
        runtime::makeHostFunction(
            [&isRunning](runtime::HostContext&,
                         std::span<Value const>,
                         std::span<Value>) noexcept -> std::expected<void, runtime::Abrupt> {
                isRunning.store(true);
                isRunning.notify_one();
                return {};
            }));
    auto const module = debugged.load("a", R"((module (import "host" "started" (func $started))
        (func (export "main") (param i32) (result i32) (call $started) (loop $again (br $again)) unreachable)))");
    auto const instance = debugged.instantiate(module);
    debugged.resumes = { Resume { ResumeKind::Terminate } };
    auto asking = std::thread { [&] {
        isRunning.wait(false);
        debugged.debugger().requestPause();
    } };
    auto const outcome = debugged.call(instance, "main", 0);
    asking.join();
    CHECK(isInterrupted(outcome));
    REQUIRE(debugged.stops.size() == 1);
    CHECK(debugged.stops[0].starts_with("Pause a0:"));
}

TEST_CASE("Debugger.anotherThreadServesAPausedGuest", "[threading]")
{
    // As a client whose user talks to another thread: the handler tells it of the stop, and waits until it
    // has read and changed a local, set one breakpoint and cleared another.
    enum class Turn : uint8_t
    {
        Guest,  ///< The guest runs, or its handler goes on.
        Client, ///< The other thread serves the paused guest.
        Over,   ///< The call ended: a thread that still waits for a stop waits in vain.
    };
    struct Served
    {
        std::optional<Value> local {};
        bool isLocalSet = false;
        bool isBreakpointSet = false;
        bool isBreakpointCleared = false;
    };
    // The one local of the newest frame.
    auto const localOf = [](PausedGuest& guest) -> std::optional<Value> {
        auto const locals = guest.locals(0);
        if (!locals || locals->size() != 1)
            return std::nullopt;
        auto const* const value = std::get_if<Value>(&locals->front());
        return value != nullptr ? std::optional { *value } : std::nullopt;
    };
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const module = debugged.load("a", TwoCalls);
    auto const instance = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 1, 1);
    auto const cleared = debugged.breakAt(module, 1, 2);

    auto mutex = std::mutex {};
    auto changed = std::condition_variable {};
    auto turn = Turn::Guest;
    auto* paused = static_cast<PausedGuest*>(nullptr);
    auto served = Served {};
    auto localAfterwards = std::optional<Value> {};
    auto client = std::thread { [&] {
        auto lock = std::unique_lock { mutex };
        changed.wait(lock, [&] { return turn != Turn::Guest; });
        if (turn == Turn::Over)
            return;
        served.local = localOf(*paused);
        served.isLocalSet = paused->setLocal(0, 0, I32 { 10 }).has_value();
        served.isBreakpointSet =
            debugged.debugger().setBreakpoint(module.module, module.at(1, 3)).has_value();
        served.isBreakpointCleared = debugged.debugger().clearBreakpoint(cleared).has_value();
        turn = Turn::Guest;
        changed.notify_all();
    } };
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        auto lock = std::unique_lock { mutex };
        if (paused != nullptr)
        {
            localAfterwards = localOf(guest);
            return std::nullopt;
        }
        paused = &guest;
        turn = Turn::Client;
        changed.notify_all();
        changed.wait(lock, [&] { return turn == Turn::Guest; });
        return std::nullopt;
    };
    auto const outcome = debugged.call(instance, "main", 1);
    {
        auto const lock = std::scoped_lock { mutex };
        turn = Turn::Over;
    }
    changed.notify_all();
    client.join();

    CHECK(served.local == Value { I32 { 1 } });
    CHECK(served.isLocalSet);
    CHECK(localAfterwards == Value { I32 { 10 } });
    CHECK(served.isBreakpointSet);
    CHECK(served.isBreakpointCleared);
    // The copy of the local pushed before the stop is what the guest adds to.
    CHECK(outcome == 3U);
    CHECK(debugged.stops == Stops { "Breakpoint a1:1", "Breakpoint a1:3" });
}

TEST_CASE("Debugger.aPauseIsKeptUntilAStopAnswersIt")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const module = debugged.load("a", TwoCalls);
    auto const instance = debugged.instantiate(module);
    SECTION("asked for before the call")
    {
        debugged.debugger().requestPause();
        debugged.debugger().requestPause();
        CHECK(debugged.call(instance, "main", 1) == 3U);
        CHECK(debugged.stops == Stops { "Pause a1:0" });
    }
    SECTION("answered by a stop for another reason")
    {
        std::ignore = debugged.breakAt(module, 1, 0);
        std::ignore = debugged.breakAt(module, 1, 1);
        debugged.debugger().requestPause();
        // The first stop says that it does, and the next one, which nobody asked for, that it does not.
        auto answers = std::vector<bool> {};
        debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
            answers.push_back(guest.answersPauseRequest());
            return std::nullopt;
        };
        CHECK(debugged.call(instance, "main", 1) == 3U);
        CHECK(debugged.stops == Stops { "Breakpoint a1:0", "Breakpoint a1:1" });
        CHECK(answers == std::vector { true, false });
    }
    SECTION("passed on by a stop that is not shown")
    {
        std::ignore = debugged.breakAt(module, 1, 0);
        debugged.resumes = { Resume { ResumeKind::Proceed } };
        debugged.debugger().requestPause();
        auto answers = std::vector<bool> {};
        debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
            answers.push_back(guest.answersPauseRequest());
            return std::nullopt;
        };
        CHECK(debugged.call(instance, "main", 1) == 3U);
        CHECK(debugged.stops == Stops { "Breakpoint a1:0", "Pause a1:0" });
        CHECK(answers == std::vector { true, true });
    }
    SECTION("asked for while the guest is paused")
    {
        std::ignore = debugged.breakAt(module, 1, 0);
        debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
            if (guest.reason() == StopReason::Breakpoint)
                debugged.debugger().requestPause();
            return std::nullopt;
        };
        CHECK(debugged.call(instance, "main", 1) == 3U);
        CHECK(debugged.stops == Stops { "Breakpoint a1:0", "Pause a1:1" });
    }
}

TEST_CASE("Debugger.stopsAtEntryOfTheOutermostCallOnly")
{
    auto debugged = DebuggedGuest { eachDispatch(), DebuggerOptions { .entry = StopAtEntry::Yes } };
    debugged.defineHost({ 4 });
    auto const module = debugged.load("a", HostCalls);
    auto const instance = debugged.instantiate(module);
    // The host function's call of 3 is a nested one.
    CHECK(debugged.call(instance, "calls", 1) == 2U);
    CHECK(debugged.call(instance, "leaf", 1) == 2U);
    CHECK(debugged.stops == Stops { "Entry a0:0", "Entry a3:0" });
    // A breakpoint there wins, with one stop, and a start function is an outermost call.
    std::ignore = debugged.breakAt(module, 3, 0);
    debugged.stops.clear();
    CHECK(debugged.call(instance, "leaf", 1) == 2U);
    std::ignore = debugged.instantiate(debugged.load("b", "(module (func $start nop) (start $start))"));
    CHECK(debugged.stops == Stops { "Breakpoint a3:0", "Entry b0:0" });
}

TEST_CASE("Debugger.breakpointWinsOverAStepEndingThere")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const module = debugged.load("a", TwoCalls);
    auto const instance = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 1, 0);
    SECTION("where the step ends")
    {
        std::ignore = debugged.breakAt(module, 1, 1);
        debugged.resumes = { Resume { ResumeKind::StepOver } };
        CHECK(debugged.call(instance, "main", 1) == 3U);
        CHECK(debugged.stops == Stops { "Breakpoint a1:0", "Breakpoint a1:1" });
    }
    SECTION("during the step, which it ends")
    {
        // In what the step goes over: the handler goes on, and the step does not end later.
        auto const inside = debugged.breakAt(module, 0, 2);
        debugged.resumes = { Resume { .kind = ResumeKind::StepOver, .within = { module.range(1, 0, 3) } } };
        debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
            if (guest.breakpoint() == inside)
                CHECK(debugged.debugger().clearBreakpoint(inside).has_value());
            return std::nullopt;
        };
        CHECK(debugged.call(instance, "main", 1) == 3U);
        CHECK(debugged.stops == Stops { "Breakpoint a1:0", "Breakpoint a0:2 a1:1" });
    }
}

TEST_CASE("Debugger.proceedGoesOnAsIfNotStopped")
{
    // Function 1 calls function 0 twice, by its instructions 1 and 2.
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const module = debugged.load("a", TwoCalls);
    auto const instance = debugged.instantiate(module);
    auto const proceed = Resume { ResumeKind::Proceed };
    auto const run = [&](std::initializer_list<Resume> resumes) {
        debugged.resumes = resumes;
        debugged.stops.clear();
        CHECK(debugged.call(instance, "main", 1) == 3U);
        return debugged.stops;
    };
    SECTION("in what a step goes over")
    {
        std::ignore = debugged.breakAt(module, 1, 1);
        std::ignore = debugged.breakAt(module, 0, 2);
        CHECK(run({ Resume { ResumeKind::StepOver }, proceed, Resume {}, Resume {} })
              == Stops { "Breakpoint a1:1", "Breakpoint a0:2 a1:1", "Step a1:2", "Breakpoint a0:2 a1:2" });
        // Continue ends the step.
        CHECK(run({ Resume { ResumeKind::StepOver }, Resume {}, Resume {} })
              == Stops { "Breakpoint a1:1", "Breakpoint a0:2 a1:1", "Breakpoint a0:2 a1:2" });
    }
    SECTION("in the stepping frame, within the step's offsets")
    {
        std::ignore = debugged.breakAt(module, 1, 0);
        std::ignore = debugged.breakAt(module, 1, 1);
        auto const line = Resume { .kind = ResumeKind::StepOver, .within = { module.range(1, 0, 3) } };
        CHECK(run({ line, proceed }) == Stops { "Breakpoint a1:0", "Breakpoint a1:1", "Step a1:3" });
        CHECK(run({ line, Resume {} }) == Stops { "Breakpoint a1:0", "Breakpoint a1:1" });
    }
    SECTION("where the step ends")
    {
        std::ignore = debugged.breakAt(module, 1, 0);
        std::ignore = debugged.breakAt(module, 1, 1);
        CHECK(run({ Resume { ResumeKind::StepOver }, proceed, Resume { ResumeKind::StepOver } })
              == Stops { "Breakpoint a1:0", "Breakpoint a1:1", "Step a1:1", "Step a1:2" });
        // A step reported as ended does not go on.
        CHECK(run({ Resume { ResumeKind::StepOver }, proceed, proceed })
              == Stops { "Breakpoint a1:0", "Breakpoint a1:1", "Step a1:1" });
    }
    SECTION("without a step")
    {
        std::ignore = debugged.breakAt(module, 1, 0);
        CHECK(run({ proceed }) == Stops { "Breakpoint a1:0" });
    }
    SECTION("with a pause pending")
    {
        std::ignore = debugged.breakAt(module, 1, 0);
        debugged.debugger().requestPause();
        CHECK(run({ proceed, proceed }) == Stops { "Breakpoint a1:0", "Pause a1:0" });
    }
    SECTION("with a pause asked for during a step")
    {
        std::ignore = debugged.breakAt(module, 1, 1);
        auto const inside = debugged.breakAt(module, 0, 2);
        debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
            if (guest.breakpoint() == inside)
            {
                CHECK(debugged.debugger().clearBreakpoint(inside).has_value());
                debugged.debugger().requestPause();
            }
            return std::nullopt;
        };
        CHECK(run({ Resume { ResumeKind::StepOver }, proceed, proceed })
              == Stops { "Breakpoint a1:1", "Breakpoint a0:2 a1:1", "Pause a0:2 a1:1", "Step a1:2" });
    }
    SECTION("with a second breakpoint there, which the handler clears")
    {
        auto const first = debugged.breakAt(module, 1, 0);
        auto const second = debugged.breakAt(module, 1, 0);
        debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
            CHECK(guest.breakpoint() == first);
            CHECK(debugged.debugger().clearBreakpoint(second).has_value());
            return std::nullopt;
        };
        CHECK(run({ proceed, proceed }) == Stops { "Breakpoint a1:0" });
    }
    SECTION("with a second breakpoint there")
    {
        auto const first = debugged.breakAt(module, 1, 0);
        auto const second = debugged.breakAt(module, 1, 0);
        auto seen = std::vector<std::optional<BreakpointId>> {};
        debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
            seen.push_back(guest.breakpoint());
            // One set here now is for the next time.
            if (guest.breakpoint() == second)
                std::ignore = debugged.breakAt(module, 1, 0);
            return std::nullopt;
        };
        CHECK(run({ proceed, proceed }) == Stops { "Breakpoint a1:0", "Breakpoint a1:0" });
        CHECK(seen == std::vector<std::optional<BreakpointId>> { first, second });
    }
}

TEST_CASE("Debugger.proceedReportsEveryReasonInOrder")
{
    auto debugged = DebuggedGuest { eachDispatch(), DebuggerOptions { .entry = StopAtEntry::Yes } };
    auto const module = debugged.load("a", TwoCalls);
    auto const instance = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 1, 0);
    debugged.debugger().requestPause();
    debugged.resumes = { Resume { ResumeKind::Proceed },
                         Resume { ResumeKind::Proceed },
                         Resume { ResumeKind::StepOver } };
    CHECK(debugged.call(instance, "main", 1) == 3U);
    CHECK(debugged.stops == Stops { "Breakpoint a1:0", "Entry a1:0", "Pause a1:0", "Step a1:1" });
}

TEST_CASE("Debugger.showsAHostFrameBetweenInvocations")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const stopsOf = [&](std::vector<uint32_t> hostCalls, std::string_view name) {
        debugged.defineHost(std::move(hostCalls));
        auto const module = debugged.load("a", HostCalls);
        auto const instance = debugged.instantiate(module);
        std::ignore = debugged.breakAt(module, 3, 0);
        debugged.stops.clear();
        CHECK(debugged.call(instance, name, 1) == 2U);
        return debugged.stops;
    };
    CHECK(stopsOf({ 4 }, "calls") == Stops { "Breakpoint a3:0 host a0:1" });
    // A frame that tail-called the host function is gone, the invocation's only one too.
    CHECK(stopsOf({ 4 }, "below") == Stops { "Breakpoint a3:0 host a2:1" });
    CHECK(stopsOf({ 4 }, "belowTwo") == Stops { "Breakpoint a3:0 host a2:1 a4:1" });
    CHECK(stopsOf({ 4 }, "tailCalls") == Stops { "Breakpoint a3:0 host" });
}

TEST_CASE("Debugger.listsEveryInvocationInProgress")
{
    // Each call of the host function calls "calls" again, down to 0, and then the leaf.
    auto debugged = DebuggedGuest { eachDispatch() };
    auto depth = 0;
    debugged.imports.define(
        "host",
        "call",
        isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        runtime::makeHostFunction(
            [&depth](runtime::HostContext& context,
                     std::span<Value const> args,
                     std::span<Value> results) noexcept -> std::expected<void, runtime::Abrupt> {
                auto const& caller = context.store().moduleInstance(context.callerInstance().value());
                return context.invoke(caller.functions.at(++depth < 3 ? 1 : 4), args, results);
            }));
    auto const module = debugged.load("a", HostCalls);
    auto const instance = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 3, 0);
    debugged.resumes = { Resume { ResumeKind::StepOut }, Resume { ResumeKind::StepOut } };
    CHECK(debugged.call(instance, "calls", 1) == 2U);
    CHECK(debugged.stops
          == Stops { "Breakpoint a3:0 host a0:1 host a0:1 host a0:1",
                     "Step a0:2 host a0:1 host a0:1",
                     "Step a0:2 host a0:1" });
}

TEST_CASE("Debugger.stopsRightAfterATailCalledHostFunctionReturned")
{
    // The invocation stood below the tail call while the host function ran; now it stands at its own stop.
    auto debugged = DebuggedGuest { eachDispatch() };
    debugged.defineHost({ 4 });
    auto const module = debugged.load("a", HostCalls);
    auto const instance = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 2, 2);
    debugged.resumes = { Resume { ResumeKind::StepOver } };
    CHECK(debugged.call(instance, "belowTwo", 1) == 2U);
    CHECK(debugged.stops == Stops { "Breakpoint a2:2 a4:1", "Step a4:2" });
}

TEST_CASE("Debugger.terminateEndsTheOutermostCall")
{
    // The host function swallows the trap of the call the handler ends, and calls on.
    auto debugged = DebuggedGuest { eachDispatch() };
    debugged.defineHost({ 4, 4 }, DebuggedGuest::Failures::Swallowed);
    auto const module = debugged.load("a", HostCalls);
    auto const instance = debugged.instantiate(module);
    auto const breakpoint = debugged.breakAt(module, 3, 0);
    debugged.resumes = { Resume { ResumeKind::Terminate } };
    CHECK(isInterrupted(debugged.call(instance, "calls", 1)));
    // Neither the second call nor the outer guest stopped again.
    CHECK(debugged.stops == Stops { "Breakpoint a3:0 host a0:1" });
    CHECK(debugged.debugger().clearBreakpoint(breakpoint).has_value());
    CHECK(debugged.call(instance, "calls", 1) == 2U);
    CHECK(debugged.stops.size() == 1);
}

TEST_CASE("Debugger.terminateEndsACallThatStopsNoMore")
{
    // The host function swallows the trap, and the guest runs no instruction after it.
    enum class HostEnds : uint8_t
    {
        Returning,
        Throwing,
        Trapping,
    };
    auto const ends = GENERATE(HostEnds::Returning, HostEnds::Throwing, HostEnds::Trapping);
    CAPTURE(ends);
    auto debugged = DebuggedGuest { eachDispatch() };
    debugged.imports.define(
        "host",
        "call",
        isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        runtime::makeHostFunction(
            [ends](runtime::HostContext& context,
                   std::span<Value const> args,
                   std::span<Value> results) noexcept -> std::expected<void, runtime::Abrupt> {
                auto const& caller = context.store().moduleInstance(context.callerInstance().value());
                std::ignore = context.invoke(caller.functions.at(1), args, results);
                if (ends == HostEnds::Trapping)
                    return std::unexpected { runtime::Abrupt { Trap { TrapCode::Unreachable } } };
                if (ends == HostEnds::Throwing)
                    return std::unexpected { context.addException(caller.tags.at(0), {})
                                                 .transform([](runtime::ExnAddr exception) {
                                                     return runtime::Abrupt { runtime::Thrown { exception } };
                                                 })
                                                 .value() };
                return {};
            }));
    auto const module = debugged.load("a", R"((module (type $unary (func (param i32) (result i32)))
        (import "host" "call" (func $host (type $unary)))
        (tag $oops)
        (func (export "leaf") (type $unary) (local.get 0))
        (func (export "calls") (type $unary) (call $host (local.get 0)))
        (func (export "tailCalls") (type $unary) (return_call $host (local.get 0)))))");
    auto const instance = debugged.instantiate(module);
    auto const breakpoint = debugged.breakAt(module, 0, 0);
    for (auto const* const name: { "tailCalls", "calls" })
    {
        CAPTURE(name);
        debugged.stops.clear();
        debugged.resumes = { Resume { ResumeKind::Terminate } };
        CHECK(isInterrupted(debugged.call(instance, name, 1)));
        CHECK(debugged.stops.size() == 1);
    }
    CHECK(debugged.debugger().clearBreakpoint(breakpoint).has_value());
    CHECK(debugged.call(instance, "leaf", 1) == 1U);
    // Undisturbed, each call ends as its host function says.
    CHECK(debugged.call(instance, "tailCalls", 1).has_value() == (ends == HostEnds::Returning));
    CHECK_FALSE(isInterrupted(debugged.call(instance, "tailCalls", 1)));
}

TEST_CASE("Debugger.aTerminationLeavesTheCallsOfAnotherStackAlone")
{
    // The host function swallows the termination, and calls on: on its own stack, which is being ended, and
    // then on another, which is not.
    auto debugged = DebuggedGuest { eachDispatch() };
    auto here = std::optional<uint32_t> {};
    auto there = std::optional<uint32_t> {};
    debugged.imports.define(
        "host",
        "call",
        isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        runtime::makeHostFunction(
            [&](runtime::HostContext& context,
                std::span<Value const> args,
                std::span<Value> results) noexcept -> std::expected<void, runtime::Abrupt> {
                auto const leaf =
                    context.store().moduleInstance(context.callerInstance().value()).functions.at(1);
                auto const called = [&]() -> std::optional<uint32_t> {
                    auto result = std::array<Value, 1> {};
                    if (!context.invoke(leaf, args, result))
                        return std::nullopt;
                    return std::get<runtime::I32>(result[0]).bits;
                };
                std::ignore = called();
                here = called();
                auto& store = isoline::api::testing::RuntimeAccess::runtimeOf(debugged.store());
                auto other = runtime::ExecutionContext { store };
                {
                    auto const on = runtime::ExecutionContextSwitch { store, other };
                    there = called();
                }
                results[0] = args[0];
                return {};
            }));
    auto const module = debugged.load("a", R"((module (type $unary (func (param i32) (result i32)))
        (import "host" "call" (func $host (type $unary)))
        (func (export "leaf") (type $unary) (local.get 0))
        (func (export "calls") (type $unary) (call $host (local.get 0)))))");
    auto const instance = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 0, 0);
    debugged.resumes = { Resume { ResumeKind::Terminate } };
    CHECK(isInterrupted(debugged.call(instance, "calls", 7)));
    CHECK(here == std::nullopt);
    CHECK(there == 7U);
    // The call that was ended on its first stop, and the one on the other stack.
    CHECK(debugged.stops == Stops { "Breakpoint a0:0 host a1:1", "Breakpoint a0:0" });
}

TEST_CASE("Debugger.aPauseDuringAStepEndsIt")
{
    // What the step goes over calls a host function, which asks for the pause.
    auto debugged = DebuggedGuest { eachDispatch() };
    debugged.imports.define(
        "host",
        "pause",
        isoline::binary::FuncType {},
        runtime::makeHostFunction(
            [&debugged](runtime::HostContext&,
                        std::span<Value const>,
                        std::span<Value>) noexcept -> std::expected<void, runtime::Abrupt> {
                debugged.debugger().requestPause();
                return {};
            }));
    // 0: call, local.get, end. 1: local.get, call, end.
    auto const module = debugged.load("a", R"((module (import "host" "pause" (func $pause))
        (func $callee (param i32) (result i32) (call $pause) (local.get 0))
        (func (export "main") (param i32) (result i32) (call $callee (local.get 0)))))");
    auto const instance = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 1, 1);
    debugged.resumes = { Resume { ResumeKind::StepOver } };
    CHECK(debugged.call(instance, "main", 1) == 1U);
    CHECK(debugged.stops == Stops { "Breakpoint a1:1", "Pause a0:1 a1:1" });
}

TEST_CASE("Debugger.keepsOnlyTheModulesItNeeds")
{
    auto debugged = DebuggedGuest { isoline::api::bestDispatch() };
    auto const module = debugged.load("a", TwoCalls);
    auto const code = std::weak_ptr { module.module.code() };
    auto const holders = code.use_count();
    auto const setAndClear = [&] {
        // Refused, then set twice and cleared.
        CHECK_FALSE(debugged.debugger().setBreakpoint(module.module, {}).has_value());
        auto const first = debugged.breakAt(module, 0, 0);
        auto const second = debugged.breakAt(module, 0, 1);
        CHECK(debugged.debugger().clearBreakpoint(first).has_value());
        CHECK(debugged.debugger().clearBreakpoint(second).has_value());
    };
    setAndClear();
    CHECK(code.use_count() == holders);
    // An instance's stops read its module's bits, so that stays until the store is gone.
    auto const instance = debugged.instantiate(module);
    setAndClear();
    std::ignore = debugged.breakAt(module, 1, 0);
    CHECK(debugged.call(instance, "main", 1) == 3U);
    CHECK(debugged.stops == Stops { "Breakpoint a1:0" });
}

TEST_CASE("Debugger.aGuestCallInTheHandlerStopsNowhere")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    debugged.defineHost({ 4 });
    auto const module = debugged.load("a", HostCalls);
    auto const instance = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 3, 0);
    auto evaluated = std::vector<std::expected<uint32_t, isoline::api::CallError>> {};
    debugged.intercept = [&](PausedGuest&) -> std::optional<Resume> {
        // Past the same breakpoint, through a host call, and before the frames are asked for.
        evaluated.push_back(debugged.call(instance, "calls", 40));
        return std::nullopt;
    };
    debugged.resumes = { Resume { ResumeKind::StepOver } };
    CHECK(debugged.call(instance, "calls", 1) == 2U);
    CHECK(debugged.stops == Stops { "Breakpoint a3:0 host a0:1", "Step a3:1 host a0:1" });
    CHECK(evaluated == decltype(evaluated) { 41U, 41U });
}

TEST_CASE("Debugger.outlivesItsStoreAndServesAnother")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const module = debugged.load("a", TwoCalls);
    auto const forgotten = debugged.load("b", TwoCalls);
    auto const breakpoint = debugged.breakAt(module, 1, 0);
    CHECK(debugged.call(debugged.instantiate(module), "main", 1) == 3U);
    CHECK(debugged.call(debugged.instantiate(forgotten), "main", 1) == 3U);
    CHECK(debugged.stops == Stops { "Breakpoint a1:0" });
    debugged.openStore();
    // The breakpoint holds in the new store, and may be set, too, for a module only the old one had.
    CHECK(debugged.call(debugged.instantiate(module), "main", 1) == 3U);
    CHECK(debugged.stops.size() == 2);
    std::ignore = debugged.breakAt(forgotten, 0, 3);
    CHECK(debugged.call(debugged.instantiate(forgotten), "main", 1) == 3U);
    CHECK(debugged.stops.size() == 4);
    debugged.closeStore();
    CHECK(debugged.debugger().clearBreakpoint(breakpoint).has_value());
}

TEST_CASE("Debugger.aPauseNobodyAnsweredEndsWithItsStore")
{
    // Asked for as the program ended, it does not stop the next one, whose debugger is the same.
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const module = debugged.load("a", TwoCalls);
    CHECK(debugged.call(debugged.instantiate(module), "main", 1) == 3U);
    debugged.debugger().requestPause();
    debugged.closeStore();
    SECTION("asked for before the store ended")
    {
        debugged.openStore();
        CHECK(debugged.call(debugged.instantiate(module), "main", 1) == 3U);
        CHECK(debugged.stops.empty());
    }
    SECTION("asked for again between the stores")
    {
        debugged.debugger().requestPause();
        debugged.openStore();
        CHECK(debugged.call(debugged.instantiate(module), "main", 1) == 3U);
        CHECK(debugged.stops == Stops { "Pause a1:0" });
    }
    SECTION("asked for before a store that could not be made")
    {
        debugged.debugger().requestPause();
        // Refused once it has the debugger: no thread's stack has the bytes to be set aside.
        auto const engine = Engine { interpreterConfig(DebugCode::Emitted) };
        auto allocator = HeapMemoryAllocator {};
        auto const refused =
            Store::create(engine,
                          allocator,
                          StoreOptions { .limits = std::nullopt,
                                         .stackFit = isoline::api::StackFit::FitToThisThread,
                                         .reservedStackBytes = std::numeric_limits<std::size_t>::max() / 2,
                                         .debugger = &debugged.debugger() });
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error() == StoreError::NativeStackTooSmall);
        debugged.openStore();
        CHECK(debugged.call(debugged.instantiate(module), "main", 1) == 3U);
        CHECK(debugged.stops == Stops { "Pause a1:0" });
    }
}

TEST_CASE("Debugger.knowsTheModuleOfNoOtherInstance")
{
    auto debugged = DebuggedGuest { isoline::api::bestDispatch() };
    auto const module = debugged.load("a", TwoCalls);
    auto const instance = debugged.instantiate(module);
    std::ignore = debugged.breakAt(module, 1, 0);
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        auto frame = guest.frames().front();
        CHECK(guest.moduleOf(frame) != nullptr);
        frame.instance += 1;
        CHECK(guest.moduleOf(frame) == nullptr);
        CHECK(guest.moduleOf({ .kind = FrameKind::Host }) == nullptr);
        return std::nullopt;
    };
    CHECK(debugged.call(instance, "main", 1) == 3U);
    CHECK(debugged.stops.size() == 1);
}
