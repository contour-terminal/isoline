// SPDX-License-Identifier: Apache-2.0
//
// The exceptions a host function borrows (HostContext::addException()'s and invoke()'s), on every engine, in
// a store without object types and in one with them: kept for the host's call, reclaimed after it unless
// something still holds them.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Extern.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Roots.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/runtime/HostRoots.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/testing/FiberDriver.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace
{

using isoline::api::Abrupt;
using isoline::api::CallError;
using isoline::api::HostContext;
using isoline::api::I32;
using isoline::api::Ref;
using isoline::api::StoreLimits;
using isoline::api::Thrown;
using isoline::api::UncaughtException;
using isoline::api::Value;
using isoline::api::testing::EngineRow;
using isoline::api::testing::engineRows;
using isoline::api::testing::runtimeOf;
using isoline::runtime::ExnAddr;

/// The live exceptions the cases' stores have room for, and how often each case goes past it.
constexpr auto ArenaRoom = uint32_t { 4 };
constexpr auto Rounds = uint32_t { 5 } * ArenaRoom;

/// The guest, but for its object type. raise throws $e; once calls the host; caught catches what the host
/// throws and returns its payload; churn(n) throws and catches n exceptions of its own. keep-global,
/// keep-table and give hold what the host throws in a global, in a table and as their result;
/// global-payload and table-payload return the payload of the held one. hold-local holds it in a local across
/// $rounds host calls, then returns its payload.
constexpr auto Guest = std::string_view { R"(
  (type $t (func (param i32) (result i32)))
  (import "host" "f" (func $f (type $t)))
  (tag $e (export "e") (param i32))
  (global $kept (mut exnref) (ref.null exn))
  (table $held 1 exnref)
  (func (export "raise") (param i32) (result i32) (throw $e (local.get 0)))
  (func (export "once") (param i32) (result i32) (call $f (local.get 0)))
  (func (export "caught") (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (return (call $f (local.get 0))))
      (unreachable)))
  (func (export "churn") (param $n i32) (result i32)
    (loop $again
      (drop (block $h (result i32)
        (try_table (catch $e $h) (throw $e (local.get $n)))
        (unreachable)))
      (br_if $again (local.tee $n (i32.sub (local.get $n) (i32.const 1)))))
    (i32.const 0))
  (func $give (export "give") (param i32) (result exnref)
    (block $h (result exnref)
      (try_table (catch_all_ref $h) (drop (call $f (local.get 0))))
      (unreachable)))
  (func $payload (param exnref) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (throw_ref (local.get 0)))
      (unreachable)))
  (func (export "keep-global") (param i32) (result i32)
    (global.set $kept (call $give (local.get 0))) (i32.const 0))
  (func (export "keep-table") (param i32) (result i32)
    (table.set $held (i32.const 0) (call $give (local.get 0))) (i32.const 0))
  (func (export "global-payload") (param i32) (result i32) (call $payload (global.get $kept)))
  (func (export "table-payload") (param i32) (result i32) (call $payload (table.get $held (i32.const 0))))
  (func (export "hold-local") (param $argument i32) (param $rounds i32) (param $other i32) (result i32)
    (local $exception exnref)
    (local.set $exception (call $give (local.get $argument)))
    (loop $again
      (drop (call $f (local.get $other)))
      (br_if $again (local.tee $rounds (i32.sub (local.get $rounds) (i32.const 1)))))
    (call $payload (local.get $exception)))
)" };

/// Whether the guest declares a struct type, by which its store has object types (Store::hasObjectTypes()).
enum class ObjectTypes : uint8_t
{
    None,
    Declared,
};

/// How the host function is made.
enum class Path : uint8_t
{
    Generic, ///< makeHostFunction().
    Typed,   ///< makeTypedHostFunction(), which the compiled engine calls natively.
};

/// What the host function does.
enum class Action : uint8_t
{
    Make,     ///< Makes an exception, drops it, and returns the payload.
    Throw,    ///< Makes an exception and throws it.
    Swallow,  ///< Calls the guest's raise, drops the exception it threw, and returns the payload.
    Rethrow,  ///< Calls the guest's raise and throws on what it threw.
    Escape,   ///< Makes an exception and escapes it, its address noted, and returns the payload.
    Outlast,  ///< Makes an exception, has the guest churn through the arena, and then throws it.
    Scoped,   ///< Makes more exceptions than the arena has room for, each in a RootScope of its own.
    Nest,     ///< Makes an exception, has the guest call the host for Outlast's next payload and then churn,
              ///< and throws its own.
    Hook,     ///< Makes an exception, runs the case's hook, and throws it.
    EndScope, ///< Runs the case's hook, then makes an exception and throws it.
};

/// The host function's argument: @p action with @p payload, below 256.
constexpr uint32_t argumentOf(Action action, uint32_t payload)
{
    return (uint32_t { std::to_underlying(action) } << 8U) | payload;
}

/// How a call ended: with its value, or its error.
using Result = std::expected<uint32_t, CallError>;

/// The guest on an engine, in a store of room for ArenaRoom exceptions, its host function doing what its
/// argument says.
class Subject
{
  public:
    Subject(EngineRow const& row, ObjectTypes objectTypes, Path path):
        _name { std::string { row.name }
                + (objectTypes == ObjectTypes::Declared ? ", object types" : ", no object types")
                + (path == Path::Typed ? ", typed" : ", generic") },
        _engine { isoline::api::testing::contract::configOf(StoreLimits { .maxExceptions = ArenaRoom },
                                                            row) },
        _allocator { _engine.defaultMemoryAllocator() },
        _store { _engine, *_allocator }
    {
        auto const text = std::string { "(module " }
                          + (objectTypes == ObjectTypes::Declared ? "(type (struct (field i32)))" : "")
                          + std::string { Guest } + ")";
        auto const bytes = isoline::text::compileText(text, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto const module = _engine.load(*bytes);
        REQUIRE(module.has_value());
        auto imports = isoline::api::Imports {};
        imports.define("host",
                       "f",
                       isoline::api::FuncType { .params = { isoline::binary::I32 },
                                                .results = { isoline::binary::I32 } },
                       hostFunction(path));
        auto instance = _store.instantiate(*module, imports);
        REQUIRE(instance.has_value());
        _instance.emplace(std::move(*instance));
        _raise = _instance->function("raise")->address();
        _churn = _instance->function("churn")->address();
        _caught = _instance->function("caught")->address();
        _tag = _instance->tag("e")->address();
        REQUIRE(runtimeOf(_store).hasObjectTypes() == (objectTypes == ObjectTypes::Declared));
    }

    /// What a failure calls it: its engine, whether its store has object types, and its host function's path.
    [[nodiscard]] std::string const& name() const noexcept { return _name; }

    /// Calls the export @p name with @p arguments: its one result, or how it failed.
    [[nodiscard]] std::expected<Value, CallError> value(std::string_view name,
                                                        std::vector<Value> const& arguments)
    {
        auto const function = _instance->function(name);
        REQUIRE(function.has_value());
        auto results = std::array { Value { I32 {} } };
        return _store.call(*function, arguments, results).transform([&] { return results[0]; });
    }

    /// value() of an export that returns an i32.
    [[nodiscard]] Result call(std::string_view name, std::vector<Value> const& arguments)
    {
        return value(name, arguments).transform([](Value const& result) {
            return std::get<I32>(result).bits;
        });
    }

    /// Goes past the arena's room with exceptions the host makes and drops, and some the guest throws.
    void churn()
    {
        for (auto const round: std::views::iota(uint32_t { 0 }, Rounds))
            CHECK(call("once", { I32 { argumentOf(Action::Make, round) } }) == Result { round });
        CHECK(call("churn", { I32 { Rounds } }) == Result { 0U });
    }

    /// The store.
    [[nodiscard]] isoline::api::Store& store() noexcept { return _store; }

    /// The store proper.
    [[nodiscard]] isoline::runtime::Store& runtime() noexcept { return runtimeOf(_store); }

    /// The tag of the guest's exceptions.
    [[nodiscard]] isoline::api::TagAddr tag() const noexcept { return _tag; }

    /// The exception Action::Escape escaped last.
    [[nodiscard]] std::optional<ExnAddr> escaped() const noexcept { return _escaped; }

    /// What Action::Hook and Action::EndScope run.
    std::function<void()> hook = [] {
    };

  private:
    /// The import f, made @p path's way.
    [[nodiscard]] std::shared_ptr<isoline::api::IHostFunction> hostFunction(Path path)
    {
        if (path == Path::Typed)
            return isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                [this](HostContext& context, uint32_t argument) noexcept { return act(context, argument); });
        return isoline::api::makeHostFunction([this](HostContext& context,
                                                     std::span<Value const> arguments,
                                                     std::span<Value> results) noexcept {
            return act(context, std::get<I32>(arguments[0]).bits).transform([&](uint32_t result) {
                results[0] = I32 { result };
            });
        });
    }

    /// The host function's body. It asserts nothing: a failed assertion's exception would end the process.
    [[nodiscard]] std::expected<uint32_t, Abrupt> act(HostContext& context, uint32_t argument)
    {
        auto const payload = argument & 0xFFU;
        auto const make = [&] {
            return context.addException(_tag, { I32 { payload } });
        };
        auto const throwIt = [](ExnAddr exception) -> std::expected<uint32_t, Abrupt> {
            return std::unexpected { Abrupt { Thrown { .exception = exception } } };
        };
        auto const invoke = [&](isoline::api::FuncAddr function, uint32_t with) {
            auto const arguments = std::array { Value { I32 { with } } };
            auto results = std::array { Value { I32 {} } };
            return context.invoke(function, arguments, results);
        };
        switch (static_cast<Action>(argument >> 8U))
        {
            case Action::Make: return make().transform([&](ExnAddr) { return payload; });
            case Action::Throw: return make().and_then(throwIt);
            case Action::Swallow: {
                auto const raised = invoke(_raise, payload);
                if (!raised && !std::holds_alternative<Thrown>(raised.error()))
                    return std::unexpected { raised.error() };
                return payload;
            }
            case Action::Rethrow: return invoke(_raise, payload).transform([&] { return payload; });
            case Action::Escape:
                return make().transform([&](ExnAddr exception) {
                    context.markEscaped(Ref { .kind = isoline::api::RefKind::Exn,
                                              .heap = { .kind = isoline::binary::AbstractHeapType::Exn },
                                              .address = exception });
                    _escaped = exception;
                    return payload;
                });
            case Action::Outlast:
                return make().and_then([&](ExnAddr exception) {
                    return invoke(_churn, Rounds).and_then([&] { return throwIt(exception); });
                });
            case Action::Scoped:
                for ([[maybe_unused]] auto const round: std::views::iota(uint32_t { 0 }, Rounds))
                {
                    auto const scope = isoline::api::RootScope { _store };
                    if (auto const made = make(); !made)
                        return std::unexpected { made.error() };
                }
                return payload;
            case Action::Nest:
                return make().and_then([&](ExnAddr exception) {
                    return invoke(_caught, argumentOf(Action::Outlast, payload + 1))
                        .and_then([&] { return invoke(_churn, Rounds); })
                        .and_then([&] { return throwIt(exception); });
                });
            case Action::Hook:
                return make().and_then([&](ExnAddr exception) {
                    hook();
                    return throwIt(exception);
                });
            case Action::EndScope: hook(); return make().and_then(throwIt);
        }
        return payload;
    }

    std::string _name;
    isoline::api::Engine _engine;
    std::shared_ptr<isoline::api::IMemoryAllocator> _allocator;
    isoline::api::Store _store;
    std::optional<isoline::api::Instance> _instance;
    isoline::api::FuncAddr _raise = 0;
    isoline::api::FuncAddr _churn = 0;
    isoline::api::FuncAddr _caught = 0;
    isoline::api::TagAddr _tag = 0;
    std::optional<ExnAddr> _escaped;
};

/// A case's subject, on every engine, in a store as @p objectTypes says, its host function made each way.
[[nodiscard]] Subject generateSubject(ObjectTypes objectTypes)
{
    auto const row = GENERATE(from_range(engineRows()));
    auto const path = GENERATE(Path::Generic, Path::Typed);
    if (objectTypes == ObjectTypes::Declared)
        isoline::api::testing::skipUnlessWithin(row, isoline::api::FeatureSet::wasm3());
    return Subject { row, objectTypes, path };
}

/// generateSubject() in a store without object types and in one with them.
[[nodiscard]] Subject generateSubject()
{
    return generateSubject(GENERATE(ObjectTypes::None, ObjectTypes::Declared));
}

/// Whether @p result is the uncaught exception of @p subject's tag with @p payload.
[[nodiscard]] bool isUncaught(Subject const& subject, Result const& result, uint32_t payload)
{
    return !result
           && result.error().detail
                  == CallError::Detail { UncaughtException { .tag = subject.tag(),
                                                             .payload = { I32 { payload } } } };
}

} // namespace

TEST_CASE("HostExceptions.areReclaimedAfterTheHostsCall")
{
    // More host calls than the arena has room for, each borrowing one exception: made and never thrown,
    // thrown and caught, thrown and uncaught, and the same of one a re-entry threw. None is held once its
    // call is over, so every later one, and the guest's own, finds room. A store without object types once
    // kept every one for its life.
    auto subject = generateSubject();
    INFO(subject.name());
    for (auto const action: { Action::Make, Action::Throw, Action::Swallow, Action::Rethrow })
    {
        CAPTURE(std::to_underlying(action));
        auto const throws = action == Action::Throw || action == Action::Rethrow;
        for (auto const round: std::views::iota(uint32_t { 0 }, Rounds))
        {
            CAPTURE(round);
            auto const argument = argumentOf(action, round);
            CHECK(subject.call("caught", { I32 { argument } }) == Result { round });
            auto const uncaught = subject.call("once", { I32 { argument } });
            CHECK((throws ? isUncaught(subject, uncaught, round) : uncaught == Result { round }));
            CHECK(isUncaught(subject, subject.call("raise", { I32 { round } }), round));
        }
        CHECK(subject.runtime().hostRoots().used() == 0);
    }
}

TEST_CASE("HostExceptions.areReclaimedAfterTheHostsCallInARootScope")
{
    // A RootScope the embedder opened around its calls does not keep what their host functions borrowed.
    auto subject = generateSubject();
    INFO(subject.name());
    auto const scope = isoline::api::RootScope { subject.store() };
    subject.churn();
    CHECK(subject.runtime().hostRoots().used() == 0);
}

TEST_CASE("HostExceptions.areReleasedWithTheHostsOwnRootScope")
{
    // One the host opens releases what it borrowed within it, before its call ends.
    auto subject = generateSubject();
    INFO(subject.name());
    CHECK(subject.call("once", { I32 { argumentOf(Action::Scoped, 42) } }) == Result { 42U });
}

TEST_CASE("HostExceptions.areReclaimedWhereTheHostEndsTheEmbeddersRootScope")
{
    // A host that ends the only RootScope, opened outside its call, and then borrows: for its call still, not
    // for the store's life. (In a store with object types the call's own scope is inside the embedder's,
    // which the host may then not end.)
    auto subject = generateSubject(ObjectTypes::None);
    INFO(subject.name());
    auto scope = std::optional<isoline::api::RootScope> {};
    subject.hook = [&] {
        scope.reset();
    };
    for (auto const round: std::views::iota(uint32_t { 0 }, Rounds))
    {
        scope.emplace(subject.store());
        CHECK(subject.call("caught", { I32 { argumentOf(Action::EndScope, round) } }) == Result { round });
    }
    CHECK(subject.runtime().hostRoots().used() == 0);
}

TEST_CASE("HostExceptions.areEachHostsOwnWhereTheyNest")
{
    // host -> guest -> host, each holding an exception across more of the guest's than the arena has room
    // for: the inner call's return releases its own alone.
    auto subject = generateSubject();
    INFO(subject.name());
    for (auto const round: std::views::iota(uint32_t { 0 }, Rounds))
        CHECK(subject.call("caught", { I32 { argumentOf(Action::Nest, round) } }) == Result { round });
    CHECK(subject.runtime().hostRoots().used() == 0);
}

TEST_CASE("HostExceptions.areKeptByASuspendedHost")
{
    // A host suspended on a fiber keeps the exception it borrowed, while host calls on the thread borrow and
    // release theirs, and throws it once resumed.
    isoline::fiber::testing::requireFiberBackends();
    auto subject = generateSubject();
    INFO(subject.name());
    auto stacks = isoline::fiber::testing::SystemFiberStacks {};
    auto driver = isoline::runtime::testing::FiberDriver { subject.runtime(), stacks };
    subject.hook = [&] {
        driver.suspend();
    };
    auto const held = subject.store().openInvocation();
    auto result = Result {};
    REQUIRE(driver.start([&] { result = subject.call("caught", { I32 { argumentOf(Action::Hook, 42) } }); })
            == isoline::fiber::FiberState::Suspended);
    CHECK(subject.runtime().hostRoots().used() == 1);
    subject.churn();
    CHECK(subject.runtime().hostRoots().used() == 1);
    CHECK(driver.resume() == isoline::fiber::FiberState::Finished);
    CHECK(result == Result { 42U });
    CHECK(subject.runtime().hostRoots().used() == 0);
}

TEST_CASE("HostExceptions.areKeptForTheHostsCall")
{
    // The host makes an exception, has the guest throw more than the arena has room for, and throws its own.
    auto subject = generateSubject();
    INFO(subject.name());
    CHECK(subject.call("caught", { I32 { argumentOf(Action::Outlast, 42) } }) == Result { 42U });
    CHECK(isUncaught(subject, subject.call("once", { I32 { argumentOf(Action::Outlast, 43) } }), 43));
}

TEST_CASE("HostExceptions.areKeptWhileTheGuestHoldsThem")
{
    // An exception the host threw, held past its call by a global, a table, or a local across later host
    // calls.
    auto subject = generateSubject();
    INFO(subject.name());
    REQUIRE(subject.call("keep-global", { I32 { argumentOf(Action::Throw, 42) } }).has_value());
    REQUIRE(subject.call("keep-table", { I32 { argumentOf(Action::Throw, 43) } }).has_value());
    CHECK(subject.call(
              "hold-local",
              { I32 { argumentOf(Action::Throw, 44) }, I32 { Rounds }, I32 { argumentOf(Action::Make, 1) } })
          == Result { 44U });
    subject.churn();
    CHECK(subject.call("global-payload", { I32 { 0 } }) == Result { 42U });
    CHECK(subject.call("table-payload", { I32 { 0 } }) == Result { 43U });
}

TEST_CASE("HostExceptions.areKeptOnceEscaped")
{
    // What the embedder keeps past the host's call: an exception it escaped, and one a guest handed it.
    auto subject = generateSubject();
    INFO(subject.name());
    REQUIRE(subject.call("once", { I32 { argumentOf(Action::Escape, 42) } }) == Result { 42U });
    auto const given = subject.value("give", { I32 { argumentOf(Action::Throw, 43) } });
    REQUIRE(given.has_value());
    subject.churn();
    auto const payloadOf = [&](ExnAddr exception) {
        REQUIRE(subject.runtime().isLiveException(exception));
        return subject.runtime().exception(exception).payload;
    };
    CHECK(payloadOf(subject.escaped().value()) == std::vector { Value { I32 { 42 } } });
    CHECK(payloadOf(std::get<Ref>(*given).address) == std::vector { Value { I32 { 43 } } });
}
