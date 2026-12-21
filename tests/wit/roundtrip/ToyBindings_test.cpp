// SPDX-License-Identifier: Apache-2.0
// The toy world's generated bindings (tests/wit/golden/toy/) driven by a guest (P14a Tasks 8–9): sync and
// async functions, a resource's constructor, methods, static function and drop, a stale handle, an own moved
// to the host, reserved names, the call observer, and the export binder.
#include <core/async/Task.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/component/api/Bindings.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/HostStreams.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <toy/BoundFunctions.hpp>
#include <toy/ResourceTypes.hpp>
#include <toy/example/host.hpp>
#include <toy/example/run.hpp>
#include <toy/example/types.hpp>

namespace
{

namespace api = isoline::component::api;
namespace typed = isoline::component::api::typed;
namespace types = toy::generated::example::types;
namespace host = toy::generated::example::host;
namespace run = toy::generated::example::run;

template <typename T>
using HostResult = typed::HostResult<T>;

/// What the host saw.
struct Log
{
    int destroyed = 0;                ///< Counters destroyed.
    std::vector<uint32_t> released;   ///< The values of counters moved to the host.
    std::vector<std::string> reached; ///< The paths the observer saw.
};

/// The failure of a function the guest does not call.
[[nodiscard]] isoline::api::HostFailure notExercised()
{
    return typed::bindingFailure(typed::BindingFailureCode::NoObject);
}

class Counter final: public types::ICounter
{
  public:
    Counter(uint32_t value, std::shared_ptr<Log> log): _value { value }, _log { std::move(log) } {}
    Counter(Counter const&) = delete;
    Counter& operator=(Counter const&) = delete;
    Counter(Counter&&) = delete;
    Counter& operator=(Counter&&) = delete;
    ~Counter() override { ++_log->destroyed; }

    HostResult<uint32_t> get(typed::HostCall& /*call*/) noexcept override { return _value; }

    HostResult<void> add(typed::HostCall& /*call*/, uint32_t amount) noexcept override
    {
        _value += amount;
        return {};
    }

    core::async::Task<HostResult<uint32_t>> waitFor(typed::HostCall /*call*/, uint32_t target) override
    {
        co_return target;
    }

    [[nodiscard]] uint32_t value() const noexcept { return _value; }

  private:
    uint32_t _value;
    std::shared_ptr<Log> _log;
};

[[nodiscard]] uint32_t valueOf(types::ICounter const& counter)
{
    return dynamic_cast<Counter const&>(counter).value();
}

class TypesHost final: public types::IHost
{
  public:
    TypesHost(toy::generated::ResourceTypes const& resources, std::shared_ptr<Log> log):
        _resources { &resources }, _log { std::move(log) }
    {
    }

    HostResult<std::unique_ptr<types::ICounter>> makeCounter(typed::HostCall& /*call*/,
                                                             uint32_t start) noexcept override
    {
        return std::make_unique<Counter>(start, _log);
    }

    HostResult<typed::Own<types::ICounter>> counterMerge(typed::HostCall& call,
                                                         typed::Own<types::ICounter> a,
                                                         typed::Borrow<types::ICounter> b) noexcept override
    {
        auto const& type = _resources->exampleTypesCounter;
        auto taken = call.release(type, a);
        if (!taken)
            return std::unexpected { taken.error() };
        auto* const other = call.object<types::ICounter>(type, b);
        if (other == nullptr)
            return std::unexpected { notExercised() };
        _log->released.push_back(valueOf(**taken));
        auto merged = std::make_unique<Counter>(valueOf(**taken) + valueOf(*other), _log);
        return call.adopt<types::ICounter>(type, std::move(merged));
    }

  private:
    toy::generated::ResourceTypes const* _resources;
    std::shared_ptr<Log> _log;
};

class HostFunctions final: public host::IHost
{
  public:
    HostFunctions(toy::generated::ResourceTypes const& resources, std::shared_ptr<Log> log):
        _resources { &resources }, _log { std::move(log) }
    {
    }

    HostResult<std::string> greet(typed::HostCall& /*call*/, std::string name) noexcept override
    {
        return "hello " + name;
    }

    core::async::Task<HostResult<uint64_t>> tick(typed::HostCall /*call*/) override
    {
        co_return uint64_t { 42 };
    }

    HostResult<std::vector<std::tuple<typed::Own<host::ICounter>, std::string>>> pairs(
        typed::HostCall& /*call*/, typed::Borrow<host::ICounter> /*seed*/) noexcept override
    {
        return std::unexpected { notExercised() };
    }

    HostResult<std::optional<typed::Own<host::ICounter>>> maybe(typed::HostCall& /*call*/,
                                                                bool /*present*/) noexcept override
    {
        return std::unexpected { notExercised() };
    }

    HostResult<std::expected<typed::Own<host::ICounter>, host::ErrorCode>> fallible(
        typed::HostCall& /*call*/, bool /*fail*/) noexcept override
    {
        return std::unexpected { notExercised() };
    }

    HostResult<uint32_t> take(typed::HostCall& call, typed::Own<host::ICounter> c) noexcept override
    {
        auto taken = call.release(_resources->exampleTypesCounter, c);
        if (!taken)
            return std::unexpected { taken.error() };
        auto const value = valueOf(**taken);
        _log->released.push_back(value);
        return value;
    }

    HostResult<api::HostStream<uint8_t>> letters(typed::HostCall& /*call*/) noexcept override
    {
        return std::unexpected { notExercised() };
    }

    HostResult<api::HostFuture<std::expected<typed::Unit, host::ErrorCode>>> done(
        typed::HostCall& /*call*/) noexcept override
    {
        return std::unexpected { notExercised() };
    }

    HostResult<api::HostStream<typed::Own<host::ICounter>>> counters(typed::HostCall& /*call*/,
                                                                     uint32_t /*n*/) noexcept override
    {
        return std::unexpected { notExercised() };
    }

    HostResult<uint64_t> sum(typed::HostCall& /*call*/,
                             typed::PassedStream<uint32_t> /*values*/) noexcept override
    {
        return std::unexpected { notExercised() };
    }

    HostResult<host::Point> describe(typed::HostCall& /*call*/,
                                     host::Shape /*s*/,
                                     host::Permissions /*p*/,
                                     host::Everything /*e*/) noexcept override
    {
        return std::unexpected { notExercised() };
    }

    HostResult<uint32_t> newFunction(typed::HostCall& /*call*/,
                                     uint32_t callParameter,
                                     uint32_t interfaceParameter) noexcept override
    {
        return callParameter * interfaceParameter;
    }

  private:
    toy::generated::ResourceTypes const* _resources;
    std::shared_ptr<Log> _log;
};

class RecordingObserver final: public typed::ICallObserver
{
  public:
    explicit RecordingObserver(std::shared_ptr<Log> log): _log { std::move(log) } {}

    void reached(typed::BoundFunction const& function) noexcept override
    {
        _log->reached.emplace_back(function.path);
    }

  private:
    std::shared_ptr<Log> _log;
};

/// A guest of the toy world that drives the host by handle index, and exports `run`.
constexpr auto Guest = std::string_view { R"((component
  (import "toy:example/types@0.1.0" (instance $types
    (export "counter" (type $c (sub resource)))
    (export "[constructor]counter" (func (param "start" u32) (result (own $c))))
    (export "[method]counter.get" (func (param "self" (borrow $c)) (result u32)))
    (export "[method]counter.add" (func (param "self" (borrow $c)) (param "amount" u32)))
    (export "[method]counter.wait-for" (func async (param "self" (borrow $c)) (param "target" u32) (result u32)))
    (export "[static]counter.merge" (func (param "a" (own $c)) (param "b" (borrow $c)) (result (own $c))))))
  (alias export $types "counter" (type $counter))
  (alias export $types "[constructor]counter" (func $make))
  (alias export $types "[method]counter.get" (func $get))
  (alias export $types "[method]counter.add" (func $add))
  (alias export $types "[method]counter.wait-for" (func $wait-for))
  (alias export $types "[static]counter.merge" (func $merge))
  (import "toy:example/host@0.1.0" (instance $host
    (export "counter" (type $c (eq $counter)))
    (export "tick" (func async (result u64)))
    (export "take" (func (param "c" (own $c)) (result u32)))
    (export "new" (func (param "call" u32) (param "interface" u32) (result u32)))))
  (alias export $host "tick" (func $tick))
  (alias export $host "take" (func $take))
  (alias export $host "new" (func $new))
  (core func $make-l (canon lower (func $make)))
  (core func $get-l (canon lower (func $get)))
  (core func $add-l (canon lower (func $add)))
  (core func $wait-for-l (canon lower (func $wait-for)))
  (core func $merge-l (canon lower (func $merge)))
  (core func $tick-l (canon lower (func $tick)))
  (core func $take-l (canon lower (func $take)))
  (core func $new-l (canon lower (func $new)))
  (core func $drop (canon resource.drop $counter))
  (core module $m
    (import "" "make" (func $make (param i32) (result i32)))
    (import "" "get" (func $get (param i32) (result i32)))
    (import "" "add" (func $add (param i32 i32)))
    (import "" "wait-for" (func $wait-for (param i32 i32) (result i32)))
    (import "" "merge" (func $merge (param i32 i32) (result i32)))
    (import "" "tick" (func $tick (result i64)))
    (import "" "take" (func $take (param i32) (result i32)))
    (import "" "new" (func $new (param i32 i32) (result i32)))
    (import "" "drop" (func $drop (param i32)))
    (func (export "make") (param i32) (result i32) (call $make (local.get 0)))
    (func (export "get") (param i32) (result i32) (call $get (local.get 0)))
    (func (export "add") (param i32 i32) (call $add (local.get 0) (local.get 1)))
    (func (export "wait-for") (param i32 i32) (result i32) (call $wait-for (local.get 0) (local.get 1)))
    (func (export "merge") (param i32 i32) (result i32) (call $merge (local.get 0) (local.get 1)))
    (func (export "tick") (result i64) (call $tick))
    (func (export "take") (param i32) (result i32) (call $take (local.get 0)))
    (func (export "new") (param i32 i32) (result i32) (call $new (local.get 0) (local.get 1)))
    (func (export "drop") (param i32) (call $drop (local.get 0)))
    (func (export "run") (result i32) (i32.const 0)))
  (core instance $i (instantiate $m (with "" (instance
    (export "make" (func $make-l)) (export "get" (func $get-l)) (export "add" (func $add-l))
    (export "wait-for" (func $wait-for-l)) (export "merge" (func $merge-l)) (export "tick" (func $tick-l))
    (export "take" (func $take-l)) (export "new" (func $new-l)) (export "drop" (func $drop))))))
  (func (export "make") (param "v" u32) (result u32) (canon lift (core func $i "make")))
  (func (export "get") (param "h" u32) (result u32) (canon lift (core func $i "get")))
  (func (export "add") (param "h" u32) (param "a" u32) (canon lift (core func $i "add")))
  (func (export "wait-for") (param "h" u32) (param "t" u32) (result u32) (canon lift (core func $i "wait-for")))
  (func (export "merge") (param "a" u32) (param "b" u32) (result u32) (canon lift (core func $i "merge")))
  (func (export "tick") (result u64) (canon lift (core func $i "tick")))
  (func (export "take") (param "h" u32) (result u32) (canon lift (core func $i "take")))
  (func (export "new") (param "a" u32) (param "b" u32) (result u32) (canon lift (core func $i "new")))
  (func (export "drop") (param "h" u32) (canon lift (core func $i "drop")))
  (func $run (result (result)) (canon lift (core func $i "run")))
  (instance $run (export "run" (func $run)))
  (export "toy:example/run@0.1.0" (instance $run)))
)" };

/// A store of Guest with the toy world's bindings defined.
struct Rig
{
    Rig(): component { harness.load(isoline::component::runtime::testing::componentOfText(Guest)) }
    {
        auto const definedTypes =
            types::define(linker, resources, std::make_shared<TypesHost>(resources, log), &observer);
        REQUIRE(definedTypes.has_value());
        auto const definedHost =
            host::define(linker, resources, std::make_shared<HostFunctions>(resources, log), &observer);
        REQUIRE(definedHost.has_value());
        auto made = store.instantiate(component, linker);
        REQUIRE(made.has_value());
        instance.emplace(std::move(*made));
    }

    template <typename Signature, typename... Args>
    [[nodiscard]] auto call(std::string_view name, Args... args)
    {
        auto function = typed::TypedFunction<Signature>::bind(*instance, name);
        REQUIRE(function.has_value());
        return (*function)(args...);
    }

    [[nodiscard]] uint32_t make(uint32_t value)
    {
        auto const handle = call<uint32_t(uint32_t)>("make", value);
        REQUIRE(handle.has_value());
        return *handle;
    }

    api::testing::ApiHarness harness {};
    toy::generated::ResourceTypes resources = toy::generated::ResourceTypes::create();
    api::Component component;
    std::shared_ptr<Log> log = std::make_shared<Log>();
    RecordingObserver observer { log };
    api::Linker linker { api::ComponentConfig {} };
    api::ComponentStore store = harness.store();
    std::optional<api::ComponentInstance> instance {};
};

} // namespace

TEST_CASE("ToyBindings.syncAndAsyncRoundTrip")
{
    auto rig = Rig {};
    auto const product = rig.call<uint32_t(uint32_t, uint32_t)>("new", 6U, 7U);
    REQUIRE(product.has_value());
    CHECK(*product == 42);
    auto const ticked = rig.call<uint64_t()>("tick");
    REQUIRE(ticked.has_value());
    CHECK(*ticked == 42);
}

TEST_CASE("ToyBindings.resourceLifecycle")
{
    auto rig = Rig {};
    auto const handle = rig.make(5);
    REQUIRE(rig.call<void(uint32_t, uint32_t)>("add", handle, 3U).has_value());
    auto const value = rig.call<uint32_t(uint32_t)>("get", handle);
    REQUIRE(value.has_value());
    CHECK(*value == 8);
    auto const waited = rig.call<uint32_t(uint32_t, uint32_t)>("wait-for", handle, 9U);
    REQUIRE(waited.has_value());
    CHECK(*waited == 9);
    CHECK(rig.log->destroyed == 0);
    REQUIRE(rig.call<void(uint32_t)>("drop", handle).has_value());
    CHECK(rig.log->destroyed == 1);
}

TEST_CASE("ToyBindings.staleBorrowTraps")
{
    auto rig = Rig {};
    auto const handle = rig.make(5);
    REQUIRE(rig.call<void(uint32_t)>("drop", handle).has_value());
    auto const reachedBefore = rig.log->reached.size();
    CHECK_FALSE(rig.call<uint32_t(uint32_t)>("get", handle).has_value());
    // The method never ran: the stale handle trapped before the glue.
    CHECK(rig.log->reached.size() == reachedBefore);
}

TEST_CASE("ToyBindings.ownsMoveToTheHost")
{
    auto rig = Rig {};
    auto const first = rig.make(2);
    auto const second = rig.make(3);
    auto const merged = rig.call<uint32_t(uint32_t, uint32_t)>("merge", first, second);
    REQUIRE(merged.has_value());
    auto const value = rig.call<uint32_t(uint32_t)>("get", *merged);
    REQUIRE(value.has_value());
    CHECK(*value == 5);
    CHECK(rig.log->released == std::vector<uint32_t> { 2 });
    // The first moved to the host, which dropped it; the guest's handle to it is gone.
    CHECK(rig.log->destroyed == 1);
    auto const taken = rig.call<uint32_t(uint32_t)>("take", second);
    REQUIRE(taken.has_value());
    CHECK(*taken == 3);
    CHECK(rig.log->destroyed == 2);
}

TEST_CASE("ToyBindings.observerSeesImports")
{
    auto rig = Rig {};
    std::ignore = rig.call<uint32_t(uint32_t, uint32_t)>("new", 1U, 1U);
    auto const handle = rig.make(1);
    std::ignore = rig.call<uint32_t(uint32_t)>("take", handle);
    CHECK(rig.log->reached
          == std::vector<std::string> {
              "toy:example/host#new", "toy:example/types#counter.constructor", "toy:example/host#take" });
}

TEST_CASE("ToyBindings.exportBinderCallsGuest")
{
    auto rig = Rig {};
    auto exports = run::Exports::bind(*rig.instance, rig.resources, &rig.observer);
    REQUIRE(exports.has_value());
    auto const outcome = exports->run();
    REQUIRE(outcome.has_value());
    CHECK(outcome->has_value());
    CHECK(rig.log->reached == std::vector<std::string> { "toy:example/run#run" });
}

TEST_CASE("ToyBindings.wrongWorldFailsBind")
{
    auto harness = api::testing::ApiHarness {};
    auto const component = harness.load(isoline::component::runtime::testing::componentOfText(
        R"((component (core module $m) (core instance $i (instantiate $m))))"));
    auto store = harness.store();
    auto const linker = api::Linker { api::ComponentConfig {} };
    auto instance = store.instantiate(component, linker);
    REQUIRE(instance.has_value());
    auto const resources = toy::generated::ResourceTypes::create();
    CHECK_FALSE(run::Exports::bind(*instance, resources, nullptr).has_value());
}
