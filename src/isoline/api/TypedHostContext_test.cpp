// SPDX-License-Identifier: Apache-2.0
//
// Typed context callables (docs/design/typed-host-functions.md): their native call, through the executor's
// frame around it, against the generic host-call path with the same callable, on the compiled engine.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/testing/StressCollector.hpp>
#include <isoline/runtime/HostRoots.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/text/TopLevel.hpp>

namespace
{

using isoline::api::TrapCode;
using isoline::runtime::Abrupt;

/// The guest: once and run as the leaf tests', inner to call back into, caught to catch the host's exception,
/// a memory the host reads, and a tag the host throws.
constexpr auto Guest = std::string_view { R"((module
  (type $t (func (param i32) (result i32)))
  (import "host" "f" (func $f (type $t)))
  (tag $e (export "e") (param i32))
  (memory (export "memory") 1)
  (data (i32.const 0) "\2a\00\00\00")
  (func (export "inner") (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
  (func (export "once") (param i32) (result i32) (call $f (local.get 0)))
  (func (export "caught") (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (return (call $f (local.get 0))))
      (unreachable)))
  (func (export "run") (param $n i32) (result i32) (local $value i32)
    (block (loop
      (br_if 1 (i32.eqz (local.get $n)))
      (local.set $value (call $f (i32.add (local.get $value) (i32.const 1))))
      (local.set $n (i32.sub (local.get $n) (i32.const 1)))
      (br 0)))
    (local.get $value)))
)" };

/// How the host function is made: natively typed, or today's generic one.
enum class Path : uint8_t
{
    Generic,
    Typed,
};

/// What the host function does with its HostContext.
enum class Behaviour : uint8_t
{
    Echo,    ///< Returns its argument.
    Reenter, ///< Calls the guest's inner with its argument, and doubles what it returns.
    Throw,   ///< Throws tag e with 99 for argument 7; else returns its argument.
    Memory,  ///< Adds the caller's memory's first word (42).
    Forge,   ///< Throws an exception the store never allocated for argument 7; else returns its argument.
};

/// The addresses a host function reaches the guest by, known once it is instantiated.
struct Reach
{
    isoline::api::FuncAddr inner = 0;
    isoline::api::TagAddr tag = 0;
};

/// The host function's body, one for both paths.
std::expected<uint32_t, Abrupt> behave(Behaviour behaviour,
                                       Reach const& reach,
                                       isoline::api::HostContext& context,
                                       uint32_t value)
{
    switch (behaviour)
    {
        case Behaviour::Echo: return value;
        case Behaviour::Reenter: {
            auto const arguments = std::array { isoline::api::Value { isoline::api::I32 { value } } };
            auto results = std::array { isoline::api::Value { isoline::api::I32 {} } };
            if (auto const invoked = context.invoke(reach.inner, arguments, results); !invoked)
                return std::unexpected { invoked.error() };
            return 2 * std::get<isoline::api::I32>(results[0]).bits;
        }
        case Behaviour::Throw: {
            if (value != 7)
                return value;
            auto payload = std::vector { isoline::api::Value { isoline::api::I32 { 99 } } };
            auto const exception = context.addException(reach.tag, std::move(payload));
            if (!exception)
                return std::unexpected { exception.error() };
            return std::unexpected { Abrupt { isoline::runtime::Thrown { .exception = *exception } } };
        }
        case Behaviour::Forge: {
            if (value != 7)
                return value;
            constexpr auto Forged = isoline::runtime::ExnAddr { 0xF0F0 };
            return std::unexpected { Abrupt { isoline::runtime::Thrown { .exception = Forged } } };
        }
        case Behaviour::Memory: {
            auto const memory = context.callerMemory(0);
            if (!memory)
                return std::unexpected { Abrupt { isoline::runtime::Trap { TrapCode::HostTrap } } };
            auto word = uint32_t { 0 };
            std::memcpy(&word, memory->data(), sizeof(word));
            return value + word;
        }
    }
    return value;
}

/// The limits a call runs under.
struct Setting
{
    uint64_t maxSteps = UINT64_MAX;
    uint64_t maxStackValues = uint64_t { 1 } << 22;
    bool observed = false;
};

/// Records every poll.
class Polls final: public isoline::runtime::IPollObserver
{
  public:
    void onPoll(isoline::runtime::PollSite site) noexcept override { sites.push_back(site); }
    std::vector<isoline::runtime::PollSite> sites;
};

/// What one call ended with.
struct Outcome
{
    std::optional<uint32_t> value;
    std::size_t detail = 0; ///< The CallError::Detail alternative, where it failed.
    std::optional<TrapCode> trap;
    uint64_t steps = 0;
    std::vector<isoline::runtime::PollSite> polls;
    bool instantiated = true;
};

/// Calls @p exportName(@p argument) of the guest, its import made @p path's way with @p behaviour.
Outcome callGuest(
    Path path, Behaviour behaviour, Setting setting, std::string_view exportName, uint32_t argument)
{
    auto config = isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Compiled };
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    config.store.maxSteps = setting.maxSteps;
    config.store.maxStackValues = setting.maxStackValues;
    auto const engine = isoline::api::Engine { config };
    auto const allocator = engine.defaultMemoryAllocator();
    auto polls = Polls {};
    auto options = isoline::api::StoreOptions {};
    if (setting.observed)
        options.observer = &polls;
    auto store = isoline::api::Store { engine, *allocator, options };
    auto reach = Reach {};
    auto function =
        path == Path::Typed
            ? isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                  [&](isoline::api::HostContext& context, uint32_t value) noexcept {
                      return behave(behaviour, reach, context, value);
                  })
            : isoline::api::makeHostFunction(
                  [&](isoline::api::HostContext& context,
                      std::span<isoline::api::Value const> arguments,
                      std::span<isoline::api::Value> results) noexcept -> std::expected<void, Abrupt> {
                      auto const result =
                          behave(behaviour, reach, context, std::get<isoline::api::I32>(arguments[0]).bits);
                      if (!result)
                          return std::unexpected { result.error() };
                      results[0] = isoline::api::Value { isoline::api::I32 { *result } };
                      return {};
                  });
    auto imports = isoline::api::Imports {};
    imports.define(
        "host",
        "f",
        isoline::api::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        std::move(function));
    auto bytes = isoline::text::compileText(Guest, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto const instance = store.instantiate(*module, imports);
    if (!instance)
        return Outcome { .value = std::nullopt,
                         .detail = 0,
                         .trap = std::nullopt,
                         .steps = 0,
                         .polls = {},
                         .instantiated = false };
    reach.inner = instance->function("inner")->address();
    reach.tag = instance->tag("e")->address();
    auto const call = instance->typed<uint32_t(uint32_t)>(exportName);
    REQUIRE(call.has_value());
    auto outcome = Outcome {};
    auto const result = call->call(store, argument);
    if (result)
        outcome.value = *result;
    else
    {
        outcome.detail = result.error().detail.index();
        if (auto const* const trap = std::get_if<isoline::api::Trap>(&result.error().detail))
            outcome.trap = trap->code;
    }
    outcome.steps = store.used(isoline::api::Limit::Steps);
    outcome.polls = polls.sites;
    return outcome;
}

/// The same call, both ways.
void checkAgreement(Behaviour behaviour, Setting setting, std::string_view exportName, uint32_t argument)
{
    CAPTURE(static_cast<int>(behaviour), setting.maxSteps, setting.maxStackValues, setting.observed);
    auto const generic = callGuest(Path::Generic, behaviour, setting, exportName, argument);
    auto const typed = callGuest(Path::Typed, behaviour, setting, exportName, argument);
    CHECK(typed.value == generic.value);
    CHECK(typed.detail == generic.detail);
    CHECK(typed.trap == generic.trap);
    CHECK(typed.steps == generic.steps);
    CHECK(typed.polls == generic.polls);
    CHECK(typed.instantiated == generic.instantiated);
}

/// A guest with object types whose import the host re-enters it through: make returns a new struct, raise
/// throws, so that the host takes a handle of the struct, or pins the exception, in its call's scope.
constexpr auto ObjectGuest = std::string_view { R"((module
  (type $s (struct (field i32)))
  (type $t (func (param i32) (result i32)))
  (import "host" "f" (func $f (type $t)))
  (tag $e)
  (func (export "make") (param i32) (result (ref null $s)) (struct.new $s (local.get 0)))
  (func (export "raise") (param i32) (result i32) (throw $e))
  (func (export "once") (param i32) (result i32) (call $f (local.get 0))))
)" };

/// What a re-entering host call of ObjectGuest left behind.
struct Reentered
{
    std::optional<uint32_t> value; ///< What once returned.
    uint64_t heldHostRoots = 0;    ///< The host's root slots still held after it (HostRootTable::used()).
    uint64_t collections = 0;      ///< The collections the store completed.
};

/// Calls ObjectGuest's once(5) on the compiled engine under @p collector, its import made @p path's way,
/// which re-enters the guest's @p target (make or raise) and swallows how that ended.
Reentered reenterObjectGuest(Path path,
                             std::string_view target,
                             std::unique_ptr<isoline::garbagecollection::ICollector> (*collector)())
{
    auto config = isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Compiled };
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    auto const engine = isoline::api::Engine { config };
    auto const allocator = engine.defaultMemoryAllocator();
    auto const store =
        isoline::api::testing::RuntimeAccess::storeWithCollector(engine, *allocator, collector);
    auto reentered = isoline::api::FuncAddr { 0 };
    auto const body = [&](isoline::api::HostContext& context, uint32_t value) {
        auto const arguments = std::array { isoline::api::Value { isoline::api::I32 { value } } };
        auto results = std::array { isoline::api::Value { isoline::api::I32 {} } };
        std::ignore = context.invoke(reentered, arguments, results);
        return value;
    };
    auto function =
        path == Path::Typed
            ? isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                  [&](isoline::api::HostContext& context, uint32_t value) noexcept {
                      return body(context, value);
                  })
            : isoline::api::makeHostFunction(
                  [&](isoline::api::HostContext& context,
                      std::span<isoline::api::Value const> arguments,
                      std::span<isoline::api::Value> results) noexcept -> std::expected<void, Abrupt> {
                      results[0] = isoline::api::Value { isoline::api::I32 {
                          body(context, std::get<isoline::api::I32>(arguments[0]).bits) } };
                      return {};
                  });
    auto imports = isoline::api::Imports {};
    imports.define(
        "host",
        "f",
        isoline::api::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        std::move(function));
    auto bytes = isoline::text::compileText(ObjectGuest, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto const instance = store->instantiate(*module, imports);
    REQUIRE(instance.has_value());
    reentered = instance->function(target)->address();
    auto const call = instance->typed<uint32_t(uint32_t)>("once");
    REQUIRE(call.has_value());
    auto const result = call->call(*store, 5);
    auto const& runtime = isoline::api::testing::runtimeOf(*store);
    return Reentered { .value = result ? std::optional { *result } : std::nullopt,
                       .heldHostRoots = runtime.hostRoots().used(),
                       .collections = runtime.completedCollections() };
}

/// The copying collector, every engine's default.
auto const copyingCollector =
    isoline::garbagecollection::CollectorTable[std::to_underlying(
                                                   isoline::garbagecollection::CollectorKind::Copying)]
        .factory;

} // namespace

TEST_CASE("TypedHostContext.reentersTheGuest", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    CHECK(callGuest(Path::Typed, Behaviour::Reenter, Setting {}, "once", 20).value == 42U);
    checkAgreement(Behaviour::Reenter, Setting {}, "run", 3);
    checkAgreement(Behaviour::Reenter, Setting { .observed = true }, "run", 3);
}

TEST_CASE("TypedHostContext.aThrownExceptionIsCaughtByTheGuest", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    CHECK(callGuest(Path::Typed, Behaviour::Throw, Setting {}, "caught", 7).value == 99U);
    checkAgreement(Behaviour::Throw, Setting {}, "caught", 7);
    checkAgreement(Behaviour::Throw, Setting {}, "caught", 8);
    // Uncaught, it leaves the call as an uncaught exception, as through the generic path.
    checkAgreement(Behaviour::Throw, Setting {}, "once", 7);
}

TEST_CASE("TypedHostContext.aForgedExceptionIsAResultMismatch", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    // An exception the store does not hold is no exception a handler may read: a HostFailure, as through the
    // generic path (checkHostOutcome()), caught or not.
    checkAgreement(Behaviour::Forge, Setting {}, "caught", 7);
    checkAgreement(Behaviour::Forge, Setting {}, "once", 7);
    checkAgreement(Behaviour::Forge, Setting {}, "run", 9);
}

TEST_CASE("TypedHostContext.readsTheCallersMemory", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    CHECK(callGuest(Path::Typed, Behaviour::Memory, Setting {}, "once", 1).value == 43U);
    checkAgreement(Behaviour::Memory, Setting {}, "once", 1);
}

TEST_CASE("TypedHostContext.agreesWithTheGenericPathAtEveryLimit", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    auto const behaviour = GENERATE(Behaviour::Echo, Behaviour::Reenter);
    auto const steps = GENERATE(range(uint64_t { 0 }, uint64_t { 30 }));
    checkAgreement(behaviour, Setting { .maxSteps = steps }, "run", 4);
    auto const values = GENERATE(range(uint64_t { 0 }, uint64_t { 12 }));
    checkAgreement(behaviour, Setting { .maxStackValues = values }, "run", 4);
}

TEST_CASE("TypedHostContext.reentryHandlesEndWithTheCall", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    // A typed context callable's call is a host call's scope for the host roots too (P20 D9), as the generic
    // path's is (runtime::callHostFunction()): the handle of an object a re-entry returned, and the exception
    // a re-entry threw, pinned for the host's frame, are released when the call returns, not kept for the
    // store's life (found by the P20b fuzz lanes: the compiled engine kept them alive, a struct past a
    // collection, and two exceptions past the arena's collections).
    auto const target = GENERATE(std::string_view { "make" }, std::string_view { "raise" });
    CAPTURE(target);
    for (auto const path: { Path::Generic, Path::Typed })
    {
        CAPTURE(static_cast<int>(path));
        auto const reentered = reenterObjectGuest(path, target, copyingCollector);
        CHECK(reentered.value == 5U);
        CHECK(reentered.heldHostRoots == 0);
    }
}

TEST_CASE("TypedHostContext.theHostReturnIsASafepoint", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    // A host function's return is a safepoint (P20 D5), where the stress collector collects: a typed context
    // callable's as the generic path's, so that each collects as often as the reference does.
    auto const target = GENERATE(std::string_view { "make" }, std::string_view { "raise" });
    CAPTURE(target);
    auto const generic =
        reenterObjectGuest(Path::Generic, target, isoline::garbagecollection::testing::makeStressCollector);
    auto const typed =
        reenterObjectGuest(Path::Typed, target, isoline::garbagecollection::testing::makeStressCollector);
    CHECK(generic.collections != 0);
    CHECK(typed.collections == generic.collections);
    CHECK(typed.heldHostRoots == 0);
}
