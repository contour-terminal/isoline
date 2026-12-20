// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/ElementTypes.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/testing/ResourceDoubles.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/component/types/TypeArena.hpp>

using isoline::component::ComponentLimit;
using isoline::component::ComponentLimits;
using isoline::component::canonical::LiveBytesBudget;
using isoline::component::runtime::ElementTypeId;
using isoline::component::runtime::ElementTypeTable;
using isoline::component::runtime::InstantiationFailureKind;
using isoline::component::runtime::NoElement;
using isoline::component::runtime::ResourceBindings;
using isoline::component::runtime::ResourceTypeIndex;
using isoline::component::runtime::StoreState;
using isoline::component::runtime::UnidentifiedElement;
using isoline::component::runtime::testing::CountingMeter;
using isoline::component::types::DefinedType;
using isoline::component::types::ResourceTypeId;
using isoline::component::types::SharedName;
using isoline::component::types::TypeArena;
using isoline::component::types::TypeId;
using isoline::component::types::ValueKind;

namespace
{

/// An instance of a component of its own: an arena, and what its resources are bound to.
struct Side
{
    /// A type of the arena.
    [[nodiscard]] TypeId intern(DefinedType type)
    {
        auto const id = arena.intern(std::move(type));
        REQUIRE(id.has_value());
        return *id;
    }

    /// A resource of the arena, bound to the runtime type @p bound.
    [[nodiscard]] ResourceTypeId resource(uint32_t bound)
    {
        auto const id = arena.newResource({});
        REQUIRE(id.has_value());
        bindings.bind(*id, ResourceTypeIndex { bound });
        return *id;
    }

    /// @p kind of @p children, as the definition @p nominal.
    [[nodiscard]] TypeId of(ValueKind kind, std::vector<std::optional<TypeId>> children, uint32_t nominal = 0)
    {
        return intern(DefinedType { .kind = kind, .children = std::move(children), .nominal = nominal });
    }

    TypeArena arena { ComponentLimits {} };
    ResourceBindings bindings {};
};

/// The identity @p table gives @p type of @p side.
[[nodiscard]] ElementTypeId identityIn(ElementTypeTable& table, Side& side, TypeId type)
{
    auto meter = CountingMeter {};
    REQUIRE(table.identify(side.arena, type, side.bindings, meter).has_value());
    return side.bindings.elementTypeOf(type);
}

/// The labels "e<number>-l0", "e<number>-l1", ….
[[nodiscard]] std::vector<SharedName> labelsOf(std::size_t number, std::size_t count)
{
    auto labels = std::vector<SharedName> {};
    labels.reserve(count);
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
        labels.emplace_back(std::format("e{}-l{}", number, index));
    return labels;
}

/// Sees the store's polls: counts them, and interrupts the store at one of them.
class InterruptingObserver final: public isoline::api::IPollObserver
{
  public:
    void onPoll(isoline::api::PollSite site) noexcept override
    {
        if (site != isoline::api::PollSite::HostBulk)
            return;
        ++polls;
        if (interrupter)
            interrupter->interrupt();
    }

    std::size_t polls = 0;                                     ///< The host-bulk polls seen.
    std::shared_ptr<isoline::api::Interrupter> interrupter {}; ///< Raised at each, if given.
};

/// A component lifting a function that takes a @p param, a type over the exported `$e` of definition
/// @p named, and nothing of it ever called.
[[nodiscard]] std::string taking(std::string_view named, std::string_view param)
{
    return std::format(R"((component
      (type $n {})
      (export $e "e" (type $n))
      (core module $m (memory (export "m") 1) (func (export "f") (param i32)))
      (core instance $i (instantiate $m))
      (func (export "f") (param "p" {}) (canon lift (core func $i "f")))))",
                       named,
                       param);
}

/// An enum of @p count labels, in text.
[[nodiscard]] std::string enumOf(std::size_t count)
{
    auto text = std::string { "(enum" };
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
        text += std::format(" \"l{}\"", index);
    return text + ")";
}

/// A component that lifts @p lifts functions, each of @p count parameters of the type @p param (`u8`, or
/// `$s`, a stream of them), nothing of them ever called.
[[nodiscard]] std::string manyParams(std::size_t count, std::size_t lifts, std::string_view param)
{
    auto signature = std::string {};
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
        signature += std::format(" (param \"p{}\" {})", index, param);
    auto text = std::string { R"((component
      (type $s (stream u8))
      (core module $m (memory (export "m") 1) (func (export "f") (param i32))
        (func (export "r") (param i32 i32 i32 i32) (result i32) i32.const 0))
      (core instance $i (instantiate $m)))" };
    for (auto const index: std::views::iota(std::size_t { 0 }, lifts))
        text += std::format("\n(func (export \"f{}\"){} (canon lift (core func $i \"f\") (memory (core "
                            "memory $i \"m\")) (realloc (core func $i \"r\"))))",
                            index,
                            signature);
    return text + ")";
}

} // namespace

TEST_CASE("ElementTypes.oneIdentityPerStructureAndResource")
{
    // definitions.py's `t == t` over types of any arena: definitions of one structure are one type, and a
    // resource is what its instance bound it to. The same with a digest that parts nothing.
    auto const digestMask = GENERATE(std::numeric_limits<uint64_t>::max(), uint64_t { 0 });
    auto budget = LiveBytesBudget { uint64_t { 1 } << 20U };
    auto table = ElementTypeTable { budget, digestMask };
    auto lhs = Side {};
    auto rhs = Side {};
    auto const same = [&](TypeId left, TypeId right) {
        auto const identity = identityIn(table, lhs, left);
        CHECK(identity != UnidentifiedElement);
        CHECK(identity != NoElement);
        return identity == identityIn(table, rhs, right);
    };
    auto const u8 = lhs.arena.primitive(ValueKind::U8);
    auto const u16 = lhs.arena.primitive(ValueKind::U16);
    CHECK(same(u8, u8));
    CHECK_FALSE(same(u8, u16));

    // Two definitions of one structure, at any depth, in arenas that number them differently.
    auto const first = lhs.of(ValueKind::Option, { u8 }, 1);
    auto const again = lhs.of(ValueKind::Option, { u8 }, 2);
    REQUIRE(first != again);
    std::ignore = rhs.of(ValueKind::List, { u16 });
    auto const other = rhs.of(ValueKind::Option, { u8 }, 7);
    CHECK(same(first, other));
    CHECK(same(again, other));
    CHECK(same(lhs.of(ValueKind::Tuple, { first, again }), rhs.of(ValueKind::Tuple, { other, other })));

    // Kind, labels, length, order, count and which payload is there each tell types apart.
    auto const list = [](Side& side, std::optional<TypeId> element, ValueKind kind) {
        return side.of(kind, { element });
    };
    auto const fixed = [&](Side& side, uint32_t length) {
        return side.intern({ .kind = ValueKind::FixedList, .children = { u8 }, .length = length });
    };
    auto const record = [&](Side& side, std::string_view label) {
        return side.intern({ .kind = ValueKind::Record,
                             .children = { u8 },
                             .labels = { SharedName { std::string { label } } } });
    };
    auto const enumeration = [](Side& side, std::vector<SharedName> labels) {
        return side.intern({ .kind = ValueKind::Enum, .labels = std::move(labels) });
    };
    CHECK(same(fixed(lhs, 4), fixed(rhs, 4)));
    CHECK(same(record(lhs, "a"), record(rhs, "a")));
    CHECK(same(enumeration(lhs, { "a", "bc" }), enumeration(rhs, { "a", "bc" })));
    CHECK_FALSE(same(first, list(rhs, u8, ValueKind::List)));
    CHECK_FALSE(same(fixed(lhs, 4), fixed(rhs, 5)));
    CHECK_FALSE(same(record(lhs, "a"), record(rhs, "b")));
    CHECK_FALSE(same(enumeration(lhs, { "a", "bc" }), enumeration(rhs, { "ab", "c" })));
    CHECK_FALSE(same(enumeration(lhs, { "a", "bc" }), enumeration(rhs, { "a" })));
    CHECK_FALSE(same(enumeration(lhs, { "a" }),
                     rhs.intern({ .kind = ValueKind::Flags, .labels = { SharedName { "a" } } })));
    CHECK_FALSE(same(lhs.of(ValueKind::Tuple, { u8, u16 }), rhs.of(ValueKind::Tuple, { u16, u8 })));
    CHECK_FALSE(same(lhs.of(ValueKind::Tuple, { u8, u8 }), rhs.of(ValueKind::Tuple, { u8, u8, u8 })));
    CHECK_FALSE(same(lhs.of(ValueKind::Result, { u8, std::nullopt }),
                     rhs.of(ValueKind::Result, { std::nullopt, u8 })));

    // Streams and futures inside an element: their family, and the payload they have or have not.
    auto const stream = lhs.of(ValueKind::Stream, {});
    CHECK(same(stream, rhs.of(ValueKind::Stream, {})));
    CHECK(same(list(lhs, u8, ValueKind::Stream), list(rhs, u8, ValueKind::Stream)));
    CHECK_FALSE(same(stream, rhs.of(ValueKind::Future, {})));
    CHECK_FALSE(same(stream, list(rhs, u8, ValueKind::Stream)));
    CHECK_FALSE(same(list(lhs, u8, ValueKind::Stream), list(rhs, u16, ValueKind::Stream)));

    // Resources: the instance's binding decides, not the arena's name for it, at any depth.
    auto const r = lhs.resource(1);
    auto const s = lhs.resource(1);
    auto const t = rhs.resource(1);
    auto const v = rhs.resource(2);
    auto const own = [](Side& side, ResourceTypeId resource, ValueKind kind = ValueKind::Own) {
        return side.intern({ .kind = kind, .resource = resource });
    };
    CHECK(identityIn(table, lhs, own(lhs, r)) == identityIn(table, lhs, own(lhs, s)));
    CHECK(same(own(lhs, r), own(rhs, t)));
    CHECK_FALSE(same(own(lhs, r), own(rhs, v)));
    CHECK_FALSE(same(own(lhs, r), own(rhs, t, ValueKind::Borrow)));
    auto const streamOf = [&](Side& side, ResourceTypeId resource) {
        return list(side, list(side, own(side, resource), ValueKind::List), ValueKind::Stream);
    };
    CHECK(same(streamOf(lhs, s), streamOf(rhs, t)));
    CHECK_FALSE(same(streamOf(lhs, s), streamOf(rhs, v)));

    // Another instance of the same component, its resource another runtime type.
    auto rebound = ResourceBindings {};
    rebound.bind(r, ResourceTypeIndex { 3 });
    rebound.bind(s, ResourceTypeIndex { 1 });
    auto meter = CountingMeter {};
    REQUIRE(table.identify(lhs.arena, streamOf(lhs, r), rebound, meter).has_value());
    REQUIRE(table.identify(lhs.arena, streamOf(lhs, s), rebound, meter).has_value());
    CHECK(rebound.elementTypeOf(streamOf(lhs, r)) != lhs.bindings.elementTypeOf(streamOf(lhs, s)));
    CHECK(rebound.elementTypeOf(streamOf(lhs, s)) == lhs.bindings.elementTypeOf(streamOf(lhs, s)));
}

TEST_CASE("ElementTypes.workIsTheTypesOwnSize")
{
    // Two definitions of one structure, one sharing what the other repeats: 900 tuples of one enum 900 times
    // over against 900 of the 900 enums in order, 500 labels an enum. Comparing the two graphs takes a step
    // per pair of types and all the labels of each, 400 million; here each label is hashed once and, on the
    // second side, compared once, and each tuple is its own 900 children.
    constexpr auto Enums = std::size_t { 900 };
    constexpr auto Labels = std::size_t { 500 };
    auto budget = LiveBytesBudget { uint64_t { 1 } << 24U };
    auto table = std::optional<ElementTypeTable> { std::in_place, budget };
    auto const enums = [&](Side& side) {
        auto types = std::vector<std::optional<TypeId>> {};
        for (auto const number: std::views::iota(std::size_t { 0 }, Enums))
            types.emplace_back(side.intern({ .kind = ValueKind::Enum, .labels = labelsOf(number, Labels) }));
        return types;
    };
    auto repeating = Side {};
    auto ordered = Side {};
    auto rows = std::vector<std::optional<TypeId>> {};
    for (auto const& each: enums(repeating))
        rows.emplace_back(repeating.of(ValueKind::Tuple, std::vector<std::optional<TypeId>>(Enums, each)));
    auto const left = repeating.of(ValueKind::Tuple, rows);
    auto const row = ordered.of(ValueKind::Tuple, enums(ordered));
    auto const right = ordered.of(ValueKind::Tuple, std::vector<std::optional<TypeId>>(Enums, row));

    auto meter = CountingMeter {};
    REQUIRE(table->identify(repeating.arena, left, repeating.bindings, meter).has_value());
    REQUIRE(table->identify(ordered.arena, right, ordered.bindings, meter).has_value());
    CHECK(repeating.bindings.elementTypeOf(left) != ordered.bindings.elementTypeOf(right));
    // Each type and child looked at once, a side's tuples and root and its enums; the labels hashed on both
    // sides; and the second side's enums, of digests the table holds, compared once, themselves and theirs.
    constexpr auto Tuple = uint64_t { 1 + Enums };
    constexpr auto Visits = ((Enums + 1) * Tuple) + Enums + (2 * Tuple) + Enums;
    constexpr auto Compared = Enums + (Enums * Labels);
    CHECK(meter.steps() == Visits + (2 * Enums * Labels) + Compared);
    // An enum held once for both, the tuples of each.
    CHECK(table->size() == Enums + (Enums + 1) + 2);
    CHECK(budget.live()
          == (table->size() * ElementTypeTable::BytesPerStructure)
                 + (((2 * Enums) + Enums + 1 + 2) * ElementTypeTable::BytesPerType));

    // Identified already: a type costs nothing again.
    auto const steps = meter.steps();
    auto const bytes = budget.live();
    REQUIRE(table->identify(ordered.arena, right, ordered.bindings, meter).has_value());
    CHECK(meter.steps() == steps);
    CHECK(budget.live() == bytes);
    table.reset();
    CHECK(budget.live() == 0);
}

TEST_CASE("ElementTypes.workPastACapIsRefused")
{
    // A step or a byte short, the identification ends in the cap's refusal; the bytes come back with the
    // table.
    auto const build = [](Side& side) {
        auto const label = std::string(1000, 'a');
        auto const tag = side.intern({ .kind = ValueKind::Enum, .labels = { SharedName { label } } });
        return side.of(ValueKind::Stream, { side.of(ValueKind::Tuple, { tag, tag }) });
    };
    auto steps = uint64_t { 0 };
    auto bytes = uint64_t { 0 };
    {
        auto budget = LiveBytesBudget { uint64_t { 1 } << 20U };
        auto table = ElementTypeTable { budget };
        auto side = Side {};
        auto meter = CountingMeter {};
        REQUIRE(table.identify(side.arena, build(side), side.bindings, meter).has_value());
        steps = meter.steps();
        bytes = budget.live();
        // The stream, the tuple of two and the enum, then the label's bytes.
        CHECK(steps == 2 + 3 + 1 + 1 + (1000 / 64));
    }
    for (auto const allowed: std::views::iota(uint64_t { 0 }, steps + 1))
    {
        auto budget = LiveBytesBudget { uint64_t { 1 } << 20U };
        auto side = Side {};
        {
            auto table = ElementTypeTable { budget };
            auto meter = CountingMeter { allowed };
            auto const done = table.identify(side.arena, build(side), side.bindings, meter);
            REQUIRE(done.has_value() == (allowed == steps));
            if (!done)
                CHECK(std::get<ComponentLimit>(done.error().detail) == ComponentLimit::InstantiationSteps);
        }
        CHECK(budget.live() == 0);
    }
    // Whichever of the type and its inner types the bytes end at.
    for (auto const allowed: std::views::iota(uint64_t { 0 }, bytes))
    {
        auto budget = LiveBytesBudget { allowed };
        auto side = Side {};
        {
            auto table = ElementTypeTable { budget };
            auto meter = CountingMeter {};
            auto const done = table.identify(side.arena, build(side), side.bindings, meter);
            REQUIRE_FALSE(done.has_value());
            CHECK(done.error().kind == InstantiationFailureKind::LimitExceeded);
            CHECK(std::get<ComponentLimit>(done.error().detail) == ComponentLimit::LiveValueBytes);
        }
        CHECK(budget.live() == 0);
    }
}

TEST_CASE("ElementTypes.comparingPastACapIsRefused")
{
    // A structure another component defined already is compared with the one held, each step of it charged: a
    // step short, its identification is refused too, wherever the comparison stands.
    auto const build = [](Side& side) {
        auto const tag = side.intern(
            { .kind = ValueKind::Enum,
              .labels = { SharedName { std::string(1000, 'a') }, SharedName { std::string { "b" } } } });
        return side.of(ValueKind::Stream, { side.of(ValueKind::Tuple, { tag, tag }) });
    };
    auto budget = LiveBytesBudget { uint64_t { 1 } << 20U };
    auto table = ElementTypeTable { budget };
    auto first = Side {};
    auto unmetered = CountingMeter {};
    // A meter is whoever pays for the work, owned as one.
    auto const owned = std::unique_ptr<isoline::component::runtime::IIdentificationMeter> {
        std::make_unique<CountingMeter>(uint64_t { 0 })
    };
    CHECK_FALSE(owned->charge(1).has_value());
    auto const held = build(first);
    REQUIRE(table.identify(first.arena, held, first.bindings, unmetered).has_value());
    auto const needed = [&] {
        auto side = Side {};
        auto meter = CountingMeter {};
        REQUIRE(table.identify(side.arena, build(side), side.bindings, meter).has_value());
        return meter.steps();
    }();
    CHECK(needed > unmetered.steps());
    for (auto const allowed: std::views::iota(uint64_t { 0 }, needed))
    {
        auto side = Side {};
        auto meter = CountingMeter { allowed };
        auto const done = table.identify(side.arena, build(side), side.bindings, meter);
        REQUIRE_FALSE(done.has_value());
        CHECK(std::get<ComponentLimit>(done.error().detail) == ComponentLimit::InstantiationSteps);
    }
}

TEST_CASE("ElementTypes.instantiationPaysForEndsOnly")
{
    // The work is a step of the instantiation, polled as it goes, and done for the functions whose type
    // holds an end; a component without one charges no step, no byte and no poll more.
    using isoline::component::runtime::testing::asyncOptions;
    using isoline::component::runtime::testing::componentOfText;
    using isoline::component::runtime::testing::Harness;
    constexpr auto Labels = std::size_t { 3000 };
    auto const plain = componentOfText(taking(enumOf(Labels), "$e"));
    auto const ended = componentOfText(taking(enumOf(Labels), "(stream $e)"));
    auto options = asyncOptions(isoline::api::ExecutionEngine::Reference);
    auto observer = InterruptingObserver {};
    options.observer = &observer;

    // Past the few steps of the plan, well short of the labels.
    options.limits.maxInstantiationSteps = 200;
    {
        auto harness = Harness { plain, options };
        REQUIRE(harness.instantiate().has_value());
        CHECK(harness.store->liveBytes()->live() == 0);
        CHECK(observer.polls == 0);
    }
    {
        auto harness = Harness { ended, options };
        auto const refused = harness.instantiate();
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().kind == InstantiationFailureKind::LimitExceeded);
        CHECK(std::get<ComponentLimit>(refused.error().detail) == ComponentLimit::InstantiationSteps);
        CHECK(harness.store->state() == StoreState::LockedDown);
    }
    options.limits.maxInstantiationSteps = Labels + 200;
    {
        auto harness = Harness { ended, options };
        REQUIRE(harness.instantiate().has_value());
        CHECK(harness.store->liveBytes()->live() > 0);
        CHECK(observer.polls == Labels / 1024);
    }
    {
        auto harness = Harness { ended, options };
        observer.interrupter = harness.store->coreStore().interrupter();
        auto const interrupted = harness.instantiate();
        REQUIRE_FALSE(interrupted.has_value());
        CHECK(interrupted.error().kind == InstantiationFailureKind::Trap);
        CHECK(std::get<isoline::component::canonical::Trap>(interrupted.error().detail).code
              == isoline::component::canonical::TrapCode::Interrupted);
        CHECK(harness.store->state() == StoreState::LockedDown);
    }
}

TEST_CASE("ElementTypes.theWalkOverAFunctionsParametersIsCharged")
{
    // Each lift of a function that holds an end walks its parameters: a step each and one for the result,
    // before the walk, however often the types are known by then; and the walk polls the store.
    using isoline::component::runtime::testing::asyncOptions;
    using isoline::component::runtime::testing::componentOfText;
    using isoline::component::runtime::testing::Harness;
    constexpr auto Params = std::size_t { 2000 };
    // The fewest steps an instantiation of @p text takes: it fails below, and succeeds from there.
    auto const fewestSteps = [](std::string const& text) {
        auto options = asyncOptions(isoline::api::ExecutionEngine::Reference);
        using Steps = decltype(options.limits.maxInstantiationSteps);
        auto lowest = Steps { 0 };
        auto highest = Steps { 1 } << 20U;
        while (lowest < highest)
        {
            auto const middle = lowest + ((highest - lowest) / 2);
            options.limits.maxInstantiationSteps = middle;
            auto harness = Harness { componentOfText(text), options };
            if (harness.instantiate().has_value())
                highest = middle;
            else
                lowest = middle + 1;
        }
        return lowest;
    };
    // What a second lift costs without an end in it is its plan's steps only; with one, the walk comes on top
    // (the stream's type is identified by then, which costs nothing more).
    auto const plainExtra =
        fewestSteps(manyParams(Params, 2, "u8")) - fewestSteps(manyParams(Params, 1, "u8"));
    auto const endedExtra =
        fewestSteps(manyParams(Params, 2, "$s")) - fewestSteps(manyParams(Params, 1, "$s"));
    CHECK(endedExtra - plainExtra == Params + 1);

    auto options = asyncOptions(isoline::api::ExecutionEngine::Reference);
    auto observer = InterruptingObserver {};
    options.observer = &observer;
    {
        auto harness = Harness { componentOfText(manyParams(Params, 1, "$s")), options };
        REQUIRE(harness.instantiate().has_value());
        // The walk, and the few steps of the stream's own type: past one poll, short of a second.
        CHECK(observer.polls == 1);
    }
    {
        auto harness = Harness { componentOfText(manyParams(Params, 1, "$s")), options };
        observer.interrupter = harness.store->coreStore().interrupter();
        auto const interrupted = harness.instantiate();
        REQUIRE_FALSE(interrupted.has_value());
        CHECK(interrupted.error().kind == InstantiationFailureKind::Trap);
        CHECK(harness.store->state() == StoreState::LockedDown);
    }
}

TEST_CASE("ElementTypes.everySideOfAFunctionIsIdentified")
{
    // A parameter or a result, lifted or lowered: what its end carries is identified by the time the function
    // can be called, once however many functions name the type.
    using isoline::component::canonical::ValueBuilder;
    using isoline::component::canonical::Values;
    using isoline::component::runtime::ComponentStore;
    using isoline::component::runtime::ResolvedImports;
    using isoline::component::runtime::testing::asyncOptions;
    using isoline::component::runtime::testing::componentOfText;
    using isoline::component::runtime::testing::Harness;
    using isoline::component::runtime::testing::hostFunction;
    struct Shape
    {
        std::string_view signature; ///< The function's type.
        std::string_view core;      ///< The core function lifted to it.
    };
    auto const shape = GENERATE(Shape { .signature = R"((param "p" $s))", .core = "(param i32)" },
                                Shape { .signature = "(result $s)", .core = "(result i32) i32.const 0" });
    auto const isLifted = GENERATE(true, false);
    CAPTURE(shape.signature, isLifted);
    auto const text = isLifted ? std::format(R"((component
      (type $s (stream u8))
      (core module $m (func (export "f") {1}))
      (core instance $i (instantiate $m))
      (func (export "f") {0} (canon lift (core func $i "f")))
      (func (export "g") {0} (canon lift (core func $i "f")))))",
                                             shape.signature,
                                             shape.core)
                               : std::format(R"((component
      (type $s (stream u8))
      (import "f" (func $f {0}))
      (core func (canon lower (func $f)))
      (core func (canon lower (func $f)))))",
                                             shape.signature);
    auto harness = Harness { componentOfText(text), asyncOptions(isoline::api::ExecutionEngine::Reference) };
    auto imports = ResolvedImports {};
    if (!isLifted)
    {
        imports.values.emplace_back(
            hostFunction([](ComponentStore&,
                            Values const&,
                            ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> { return {}; }));
        imports.imports = { 0 };
    }
    REQUIRE(harness.instantiate(imports).has_value());
    // The stream and the u8.
    CHECK(harness.store->liveBytes()->live()
          == 2 * (ElementTypeTable::BytesPerType + ElementTypeTable::BytesPerStructure));
}
