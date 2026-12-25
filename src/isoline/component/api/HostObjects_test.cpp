// SPDX-License-Identifier: Apache-2.0
// Store-owned host objects and the generated bindings' call support (P14a Task 6, D6).
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/component/api/Bindings.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/HostObjects.hpp>
#include <isoline/component/api/HostStreams.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/Typed.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>

namespace
{

using isoline::component::ComponentLimits;
using isoline::component::api::ComponentConfig;
using isoline::component::api::ComponentInstance;
using isoline::component::api::ComponentStore;
using isoline::component::api::HostComponentContext;
using isoline::component::api::HostResourceType;
using isoline::component::api::IEmbedderState;
using isoline::component::api::IHostObject;
using isoline::component::api::Linker;
using isoline::component::api::testing::ApiHarness;
using isoline::component::api::typed::bindingFailure;
using isoline::component::api::typed::BindingFailureCode;
using isoline::component::api::typed::Borrow;
using isoline::component::api::typed::functionType;
using isoline::component::api::typed::HostCall;
using isoline::component::api::typed::HostResult;
using isoline::component::api::typed::makeTypedHostFunction;
using isoline::component::api::typed::Own;
using isoline::component::api::typed::ResourceTypes;
using isoline::component::api::typed::TypedFunction;

/// What a counter's destruction is seen by: the test's shared count.
struct Destructions
{
    int count = 0;
};

/// A host object: a value, and a share of what outlives it.
class Counter final: public IHostObject
{
  public:
    Counter(uint32_t value, std::shared_ptr<Destructions> destructions):
        _value { value }, _destructions { std::move(destructions) }
    {
    }
    Counter(Counter const&) = delete;
    Counter& operator=(Counter const&) = delete;
    Counter(Counter&&) = delete;
    Counter& operator=(Counter&&) = delete;
    ~Counter() override { ++_destructions->count; }

    [[nodiscard]] uint32_t value() const noexcept { return _value; }

  private:
    uint32_t _value;
    std::shared_ptr<Destructions> _destructions;
};

/// The embedder state of the rig's stores.
struct TestState final: IEmbedderState
{
    int calls = 0; ///< How many make calls saw it.
};

/// An embedder state of another embedder's, wrapping a TestState as the C API's wraps a WASI context.
class WrappingState final: public IEmbedderState
{
  public:
    explicit WrappingState(std::unique_ptr<TestState> wrapped) noexcept: _wrapped { std::move(wrapped) } {}

    [[nodiscard]] IEmbedderState* wrapped() noexcept override { return _wrapped.get(); }

  private:
    std::unique_ptr<TestState> _wrapped;
};

/// A guest that drives the host's `r` by handle index: make(v) -> handle, peek(handle), consume(handle)
/// (moving the own to the host), drop(handle).
constexpr auto Guest = std::string_view { R"((component
  (import "r" (type $r (sub resource)))
  (import "make" (func $make (param "v" u32) (result (own $r))))
  (import "peek" (func $peek (param "self" (borrow $r)) (result u32)))
  (import "consume" (func $consume (param "x" (own $r)) (result u32)))
  (core func $make-l (canon lower (func $make)))
  (core func $peek-l (canon lower (func $peek)))
  (core func $consume-l (canon lower (func $consume)))
  (core func $drop (canon resource.drop $r))
  (core module $m
    (import "" "make" (func $make (param i32) (result i32)))
    (import "" "peek" (func $peek (param i32) (result i32)))
    (import "" "consume" (func $consume (param i32) (result i32)))
    (import "" "drop" (func $drop (param i32)))
    (func (export "make") (param i32) (result i32) (call $make (local.get 0)))
    (func (export "peek") (param i32) (result i32) (call $peek (local.get 0)))
    (func (export "consume") (param i32) (result i32) (call $consume (local.get 0)))
    (func (export "drop") (param i32) (call $drop (local.get 0))))
  (core instance $i (instantiate $m (with "" (instance
    (export "make" (func $make-l)) (export "peek" (func $peek-l))
    (export "consume" (func $consume-l)) (export "drop" (func $drop))))))
  (func (export "make") (param "v" u32) (result u32) (canon lift (core func $i "make")))
  (func (export "peek") (param "h" u32) (result u32) (canon lift (core func $i "peek")))
  (func (export "consume") (param "h" u32) (result u32) (canon lift (core func $i "consume")))
  (func (export "drop") (param "h" u32) (canon lift (core func $i "drop"))))
)" };

/// A store of Guest whose `r` is an object-backed type of Counter objects.
struct Rig
{
    explicit Rig(ComponentLimits const& limits = {},
                 std::unique_ptr<IEmbedderState> state = std::make_unique<TestState>()):
        component { harness.load(isoline::component::runtime::testing::componentOfText(Guest)) }
    {
        require(linker.defineResource("r", type));
        define<Own<Counter>(uint32_t)>(
            "make",
            "v",
            [this](HostComponentContext& context, uint32_t value) noexcept -> HostResult<Own<Counter>> {
                auto call = HostCall { context };
                ++call.state<TestState>().calls;
                return call.adopt(type, std::make_unique<Counter>(value, destructions))
                    .transform([this](auto own) {
                        lastRep = own.hostRep();
                        return own;
                    });
            });
        define<uint32_t(Borrow<Counter>)>(
            "peek",
            "self",
            [this](HostComponentContext& context, Borrow<Counter> self) noexcept -> HostResult<uint32_t> {
                auto* const counter = HostCall { context }.object<Counter>(type, self);
                if (counter == nullptr)
                    return std::unexpected { bindingFailure(BindingFailureCode::NoObject) };
                return counter->value();
            });
        define<uint32_t(Own<Counter>)>(
            "consume",
            "x",
            [this](HostComponentContext& context, Own<Counter> own) noexcept -> HostResult<uint32_t> {
                auto taken = HostCall { context }.release(type, own);
                if (!taken)
                    return std::unexpected { taken.error() };
                auto const value = (*taken)->value();
                released.push_back(std::move(*taken));
                return value;
            });
        store = std::make_unique<ComponentStore>(
            harness.engine, harness.allocator, ComponentConfig { .limits = limits }, std::move(state));
        instance = instanceOf(store->instantiate(component, linker));
    }

    template <typename Signature, typename F>
    void define(std::string_view name, std::string_view parameter, F body)
    {
        auto const names = std::array { parameter };
        auto const spec = functionType<Signature>(linker, resources, names);
        REQUIRE(spec.has_value());
        require(linker.defineFunction(
            std::string { name }, *spec, makeTypedHostFunction<Signature>(std::move(body))));
    }

    static void require(std::expected<void, isoline::component::api::LinkerError> const& outcome)
    {
        REQUIRE(outcome.has_value());
    }

    [[nodiscard]] static ComponentInstance instanceOf(auto outcome)
    {
        REQUIRE(outcome.has_value());
        return std::move(*outcome);
    }

    /// Calls the guest's @p name with @p argument.
    template <typename Signature>
    [[nodiscard]] auto call(std::string_view name, uint32_t argument)
    {
        auto function = TypedFunction<Signature>::bind(*instance, name);
        REQUIRE(function.has_value());
        return (*function)(argument);
    }

    ApiHarness harness {};
    HostResourceType type = HostResourceType::objectBacked("counter");
    ResourceTypes<Counter> resources { type };
    std::shared_ptr<Destructions> destructions = std::make_shared<Destructions>();
    std::vector<std::unique_ptr<Counter>> released {};
    uint32_t lastRep = 0;
    isoline::component::api::Component component;
    Linker linker { ComponentConfig {} };
    std::unique_ptr<ComponentStore> store {};
    std::optional<ComponentInstance> instance {};
};

[[nodiscard]] uint32_t handleOf(
    std::expected<uint32_t, isoline::component::api::ComponentCallError> const& made)
{
    REQUIRE(made.has_value());
    return *made;
}

} // namespace

TEST_CASE("HostObjects.dropDestroysOnce")
{
    auto rig = Rig {};
    auto const handle = handleOf(rig.call<uint32_t(uint32_t)>("make", 7));
    auto const rep = rig.lastRep;
    REQUIRE(rig.store->object(rig.type, rep) != nullptr);
    auto const peeked = rig.call<uint32_t(uint32_t)>("peek", handle);
    REQUIRE(peeked.has_value());
    CHECK(*peeked == 7);
    CHECK(rig.destructions->count == 0);
    REQUIRE(rig.call<void(uint32_t)>("drop", handle).has_value());
    CHECK(rig.destructions->count == 1);
    CHECK(rig.store->object(rig.type, rep) == nullptr);
    CHECK(rig.type.objects()->size() == 0);
    // A host resource type that is not object-backed has no objects.
    CHECK(rig.store->object(HostResourceType { "plain", nullptr }, rep) == nullptr);
}

TEST_CASE("HostObjects.wrappedStateFound")
{
    auto state = std::make_unique<TestState>();
    auto const* const wrapped = state.get();
    auto rig = Rig { ComponentLimits {}, std::make_unique<WrappingState>(std::move(state)) };
    static_cast<void>(handleOf(rig.call<uint32_t(uint32_t)>("make", 5)));
    CHECK(wrapped->calls == 1);
}

TEST_CASE("HostObjects.wrongTypeIsNull")
{
    auto rig = Rig {};
    std::ignore = handleOf(rig.call<uint32_t(uint32_t)>("make", 1));
    auto const other = HostResourceType::objectBacked("other");
    CHECK(rig.store->object(other, rig.lastRep) == nullptr);
    CHECK(rig.store->object(rig.type, rig.lastRep + 1) == nullptr);
    // Another store of the same type finds none of this store's objects.
    auto second = ComponentStore { rig.harness.engine, rig.harness.allocator, ComponentConfig {} };
    CHECK(second.object(rig.type, rig.lastRep) == nullptr);
    CHECK(rig.store->object(rig.type, rig.lastRep) != nullptr);
}

TEST_CASE("HostObjects.releaseMovesOwnership")
{
    auto rig = Rig {};
    auto const handle = handleOf(rig.call<uint32_t(uint32_t)>("make", 3));
    auto const consumed = rig.call<uint32_t(uint32_t)>("consume", handle);
    REQUIRE(consumed.has_value());
    CHECK(*consumed == 3);
    REQUIRE(rig.released.size() == 1);
    CHECK(rig.destructions->count == 0);
    CHECK(rig.store->object(rig.type, rig.lastRep) == nullptr);
    CHECK(rig.type.objects()->size() == 0);
    // The store holds the own no more: nothing of it is left to drop or destroy.
    auto own =
        rig.store->hostResource(rig.type, rig.lastRep, isoline::component::canonical::Ownership::Borrow);
    REQUIRE(own.has_value());
    own->ownership = isoline::component::canonical::Ownership::Own;
    CHECK(rig.store->hostHolds(*own) == 0);
    // The guest's handle is gone: using it again traps.
    CHECK_FALSE(rig.call<uint32_t(uint32_t)>("peek", handle).has_value());
    rig.released.clear();
    CHECK(rig.destructions->count == 1);
}

TEST_CASE("HostObjects.releaseRefusesWhatTheHostDoesNotHold")
{
    auto rig = Rig {};
    std::ignore = handleOf(rig.call<uint32_t(uint32_t)>("make", 3));
    // The guest holds the own, not the host: nothing to release, nothing changed.
    auto const refused = rig.store->release(rig.type, rig.lastRep);
    REQUIRE_FALSE(refused.has_value());
    CHECK(rig.store->object(rig.type, rig.lastRep) != nullptr);
    CHECK(rig.destructions->count == 0);
}

TEST_CASE("HostObjects.aMovedFromStoreRefuses")
{
    auto rig = Rig {};
    std::ignore = handleOf(rig.call<uint32_t(uint32_t)>("make", 3));
    auto moved = ComponentStore { std::move(*rig.store) };
    // The moved-from store has no state: it makes, finds and releases nothing, and the object is not lost.
    auto const made = rig.store->newObject(rig.type, std::make_unique<Counter>(0, rig.destructions));
    REQUIRE_FALSE(made.has_value());
    CHECK(made.error().code == isoline::component::canonical::TrapCode::StoreDeleted);
    CHECK(rig.destructions->count == 1);
    CHECK(rig.store->object(rig.type, rig.lastRep) == nullptr);
    auto const released = rig.store->release(rig.type, rig.lastRep);
    REQUIRE_FALSE(released.has_value());
    CHECK(released.error().code == isoline::component::canonical::TrapCode::StoreDeleted);
    CHECK(moved.object(rig.type, rig.lastRep) != nullptr);
}

TEST_CASE("HostObjects.releaseOfATypeTheStoreNeverBoundTraps")
{
    auto rig = Rig {};
    // A store that instantiated nothing has no instance of the type bound: no own of it can be held there.
    auto other = ComponentStore { rig.harness.engine, rig.harness.allocator, ComponentConfig {} };
    auto const released = other.release(rig.type, 0);
    REQUIRE_FALSE(released.has_value());
    CHECK(released.error().code == isoline::component::canonical::TrapCode::WrongResource);
}

TEST_CASE("HostObjects.capIsHandleBudget")
{
    auto rig = Rig { ComponentLimits { .maxHostOwns = 2 } };
    auto const make = [&] {
        return rig.store->newObject(rig.type, std::make_unique<Counter>(0, rig.destructions));
    };
    REQUIRE(make().has_value());
    REQUIRE(make().has_value());
    auto const third = make();
    REQUIRE_FALSE(third.has_value());
    // The refused object is destroyed, and holds no slot.
    CHECK(rig.destructions->count == 1);
    CHECK(rig.type.objects()->size() == 2);
}

TEST_CASE("HostObjects.storeTeardownDestroysAll")
{
    auto rig = Rig {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, 10))
        std::ignore = handleOf(rig.call<uint32_t(uint32_t)>("make", 1));
    // One the host holds, too.
    REQUIRE(rig.store->newObject(rig.type, std::make_unique<Counter>(0, rig.destructions)).has_value());
    CHECK(rig.type.objects()->size() == 11);
    rig.instance.reset();
    rig.store.reset();
    CHECK(rig.destructions->count == 11);
    CHECK(rig.type.objects()->size() == 0);
}

TEST_CASE("HostObjects.objectSharesOutliveHandle")
{
    // What a host object shares (a file, under D7) outlives the guest's handle while work in flight holds it.
    auto rig = Rig {};
    auto const handle = handleOf(rig.call<uint32_t(uint32_t)>("make", 5));
    auto const share = rig.destructions; // what "work in flight" keeps
    REQUIRE(rig.call<void(uint32_t)>("drop", handle).has_value());
    CHECK(share->count == 1);
    CHECK(share.use_count() == 2);
}

TEST_CASE("Bindings.stateIsTheEmbedderState")
{
    auto rig = Rig {};
    auto* const state = dynamic_cast<TestState*>(rig.store->embedderState());
    REQUIRE(state != nullptr);
    std::ignore = handleOf(rig.call<uint32_t(uint32_t)>("make", 1));
    std::ignore = handleOf(rig.call<uint32_t(uint32_t)>("make", 2));
    CHECK(state->calls == 2);
    // A store made without one has none.
    auto plain = ComponentStore { rig.harness.engine, rig.harness.allocator, ComponentConfig {} };
    CHECK(plain.embedderState() == nullptr);
}

TEST_CASE("Bindings.noObjectFailsTheCall")
{
    // A borrow whose object the host lost (released by hand) fails the call with NoObject, not a crash.
    auto rig = Rig {};
    auto const handle = handleOf(rig.call<uint32_t(uint32_t)>("make", 4));
    auto const taken =
        rig.type.objects()->take(*isoline::component::api::HostEndAccess::stateOf(*rig.store), rig.lastRep);
    REQUIRE(taken != nullptr);
    auto const peeked = rig.call<uint32_t(uint32_t)>("peek", handle);
    REQUIRE_FALSE(peeked.has_value());
}
