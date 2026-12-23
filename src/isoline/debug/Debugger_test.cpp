// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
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
#include <isoline/debug/Debugger.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/Interpreter.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/interpreter/testing/Lowering.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/Store.hpp>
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
using isoline::debug::Debugger;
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

/// A handler of a debugger that never stops.
class SilentHandler final: public isoline::debug::IDebugHandler
{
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

    [[nodiscard]] InstanceDebugState const* stateOf(runtime::ModuleInstance const& /*instance*/) override
    {
        return &_state;
    }

    void entered(IDebuggedInvocation& invocation) noexcept override { running.push_back(&invocation); }

    void left(IDebuggedInvocation& invocation) noexcept override
    {
        balanced = balanced && !running.empty() && running.back() == &invocation;
        if (!running.empty())
            running.pop_back();
        ++leftCount;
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

    /// Asks for no stop but the breakpoints' from now on.
    void stopAsking() noexcept { _attention.store(0, std::memory_order_relaxed); }

    std::vector<std::vector<DebugPosition>> stops; ///< Each stop's frames, the newest first.
    std::vector<uint32_t> depths;                  ///< The depth each stop was given.
    std::vector<IDebuggedInvocation*> running;     ///< The invocations entered and not left.
    uint32_t leftCount = 0;                        ///< The invocations left.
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
    HookedGuest(std::string_view wat,
                Dispatch dispatch,
                runtime::IDebugHook& hook,
                StoreLimits const& limits = {}):
        HookedGuest { dispatch, hook, limits }
    {
        _address = instantiate(wat);
    }

    /// Instantiates @p wat, whose one import is the function @p host of type (i32) -> (i32), likewise.
    HookedGuest(std::string_view wat,
                Dispatch dispatch,
                runtime::IDebugHook& hook,
                std::shared_ptr<runtime::IHostFunction> host):
        HookedGuest { dispatch, hook, StoreLimits {} }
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
    HookedGuest(Dispatch dispatch, runtime::IDebugHook& hook, StoreLimits const& limits):
        _dispatch { dispatch },
        _store { limits, runtime::StoreServices { .allocator = _allocator, .debugHook = &hook } },
        _executor { dispatch, DebugCode::Emitted }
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

TEST_CASE("Debugger.goesOnFromAStop")
{
    // It asks for no stop, so its hook is told of one here, by an invocation of the test's own. The handler
    // and the invocation are held as their interfaces, which destroy them.
    class StoppedInvocation final: public IDebuggedInvocation
    {
      public:
        [[nodiscard]] uint32_t frameCount() const noexcept override { return 1; }
        [[nodiscard]] DebugPosition position(uint32_t /*frame*/) const override { return {}; }
    };
    auto const handler = std::unique_ptr<isoline::debug::IDebugHandler> { std::make_unique<SilentHandler>() };
    auto debugger = Debugger { *handler };
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { Engine { interpreterConfig(DebugCode::Emitted) },
                         allocator,
                         StoreOptions { .limits = std::nullopt, .debugger = &debugger } };
    auto* const hook = isoline::api::testing::runtimeOf(store).debugHook();
    REQUIRE(hook != nullptr);
    auto const invocation = std::unique_ptr<IDebuggedInvocation> { std::make_unique<StoppedInvocation>() };
    CHECK(hook->onStop(*invocation, invocation->frameCount()) == DebugVerdict::Continue);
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
    CHECK(hook.leftCount == 1);
    CHECK(hook.running.empty());
    CHECK(hook.balanced);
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
