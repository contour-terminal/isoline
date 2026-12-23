// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Aggregates.hpp>
#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Roots.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/testing/StressCollector.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/text/TopLevel.hpp>

// The host's side of garbage collection (P20 Task 13, D9): handles, the struct and array accessors, and the
// host calls that hand objects across. Every ApiAggregates case runs twice: under the copying collector, and
// under the stress collector (ApiAggregates.stress.*), which moves every object at every safepoint and
// poisons from-space, so that a handle resolved too early reads poison.

using isoline::api::ArrayType;
using isoline::api::CallError;
using isoline::api::CallFailure;
using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::ExecutionEngine;
using isoline::api::FieldType;
using isoline::api::Function;
using isoline::api::FuncType;
using isoline::api::HeapMemoryAllocator;
using isoline::api::HostContext;
using isoline::api::I32;
using isoline::api::I64;
using isoline::api::Imports;
using isoline::api::Instance;
using isoline::api::makeHostFunction;
using isoline::api::Mutability;
using isoline::api::PackedType;
using isoline::api::Ref;
using isoline::api::RefError;
using isoline::api::RefKind;
using isoline::api::RootScope;
using isoline::api::Store;
using isoline::api::StructType;
using isoline::api::StructTypeHandle;
using isoline::api::Trap;
using isoline::api::TrapCode;
using isoline::api::Value;
using isoline::api::ValueType;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::code;
using isoline::binary::testing::localGet;
using isoline::binary::testing::ModuleBuilder;

namespace
{

/// Why @p outcome was refused; none when it succeeded, so that a check never reads the error of a value.
template <typename T, typename E>
std::optional<E> refusalOf(std::expected<T, E> const& outcome)
{
    if (outcome.has_value())
        return std::nullopt;
    return outcome.error();
}

using AbstractHeap = isoline::binary::AbstractHeapType;

/// What builds a store's collector.
using CollectorFactory = std::unique_ptr<isoline::garbagecollection::ICollector> (*)();

/// The copying collector, every engine's default.
CollectorFactory const copying =
    isoline::garbagecollection::CollectorTable[std::to_underlying(
                                                   isoline::garbagecollection::CollectorKind::Copying)]
        .factory;

/// The stress collector: a collection that moves every object at every safepoint, from-space poisoned.
CollectorFactory const stress = isoline::garbagecollection::testing::makeStressCollector;

/// (ref null @p heap) of an abstract heap.
ValueType nullableRef(AbstractHeap heap)
{
    return ValueType { .kind = isoline::binary::ValueKind::Ref,
                       .nullable = isoline::binary::Nullable::Yes,
                       .heap = { .kind = heap } };
}

/// A field of @p type, stored as it is, of @p mutability.
FieldType fieldOf(ValueType type, Mutability mutability = Mutability::Var)
{
    return FieldType { .storage = { .value = type }, .mutability = mutability };
}

/// A packed field of @p packed, mutable.
FieldType packedField(PackedType packed)
{
    return FieldType { .storage = { .packed = packed }, .mutability = Mutability::Var };
}

/// The guest's $box, (struct (field (mut i32))): the type the host's box is, canonically.
StructType boxType()
{
    return StructType { .fields = { fieldOf(isoline::binary::I32) } };
}

/// A GC instruction: 0xFB, its index, then its immediates, each one byte.
Bytes gc(uint8_t index, Bytes const& immediates = {})
{
    auto bytes = Bytes { 0xFB, index };
    bytes.insert(bytes.end(), immediates.begin(), immediates.end());
    return bytes;
}

/// A store of the reference interpreter, which runs GC bodies, its collector chosen.
struct GcFixture
{
    explicit GcFixture(CollectorFactory collector = copying,
                       EngineConfig const& config = EngineConfig { .engine = ExecutionEngine::Reference }):
        engine { config },
        store { isoline::api::testing::RuntimeAccess::storeWithCollector(engine, allocator, collector) }
    {
    }

    Engine engine;
    HeapMemoryAllocator allocator;
    std::unique_ptr<Store> store;

    /// The host's $box type.
    [[nodiscard]] StructTypeHandle box() const { return store->defineStructType(boxType()).value(); }

    /// A new box of @p mark, as a handle in the innermost scope.
    [[nodiscard]] Ref newBox(uint32_t mark) const
    {
        auto const made = store->newStruct(box(), std::vector<Value> { I32 { mark } });
        REQUIRE(made.has_value());
        return *made;
    }

    /// The mark of the box @p handle names.
    [[nodiscard]] uint32_t markOf(Ref const& handle) const
    {
        auto const value = store->structGet(handle, 0);
        REQUIRE(value.has_value());
        return std::get<I32>(*value).bits;
    }

    /// Loads and instantiates @p builder's module.
    [[nodiscard]] Instance instantiate(ModuleBuilder const& builder, Imports const& imports = {}) const
    {
        auto module = engine.load(builder.build());
        REQUIRE(module.has_value());
        auto instance = store->instantiate(*module, imports);
        REQUIRE(instance.has_value());
        return *instance;
    }
};

/// A module whose function "mark" reads the mark of the $box it is given, and whose function "pass" takes an
/// i32 mark, makes a $box of it, hands it to the import "env" "h" (structref → structref), and reads the mark
/// of the box it gets back: what a host call's arguments and results cross as handles.
ModuleBuilder passingModule()
{
    auto builder = ModuleBuilder {};
    builder
        .typeEntry({ 0x5F, 0x01, 0x7F, 0x01 }) // type 0: $box
        .type(FuncType { .params = { nullableRef(AbstractHeap::Struct) },
                         .results = { nullableRef(AbstractHeap::Struct) } })                        // type 1
        .type(FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } }) // type 2
        .importFunction("env", "h", 1)
        .function(2,
                  {},
                  code({ localGet(0),
                         gc(0x00, { 0x00 }), // struct.new $box
                         isoline::binary::testing::call(0),
                         gc(0x16, { 0x00 }), // ref.cast (ref $box)
                         gc(0x02, { 0x00, 0x00 }) }))
        .exportFunction("pass", 1)
        .type(
            FuncType { .params = { nullableRef(AbstractHeap::Struct) }, .results = { isoline::binary::I32 } })
        .function(3, {}, code({ localGet(0), gc(0x16, { 0x00 }), gc(0x02, { 0x00, 0x00 }) }))
        .exportFunction("mark", 2);
    return builder;
}

/// The guest's struct-reading function's import set: "env" "h" calling @p body.
template <typename Body>
Imports importsOf(Body body)
{
    auto imports = Imports {};
    imports.define("env",
                   "h",
                   FuncType { .params = { nullableRef(AbstractHeap::Struct) },
                              .results = { nullableRef(AbstractHeap::Struct) } },
                   makeHostFunction(std::move(body)));
    return imports;
}

/// Calls "pass" of @p instance with @p mark.
std::expected<uint32_t, CallError> pass(Store& store, Instance const& instance, uint32_t mark)
{
    auto results = std::vector<Value>(1);
    auto const function = instance.function("pass");
    REQUIRE(function.has_value());
    auto const args = std::vector<Value> { I32 { mark } };
    return store.call(*function, args, results).transform([&] { return std::get<I32>(results[0]).bits; });
}

// --- The cases, each run under both collectors
// ---------------------------------------------------------------

void structGetSetRoundTrip(CollectorFactory collector)
{
    auto fixture = GcFixture { collector };
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    auto const type = store
                          .defineStructType(StructType { .fields = {
                                                             fieldOf(isoline::binary::I32),
                                                             fieldOf(isoline::binary::I64),
                                                             packedField(PackedType::I8),
                                                             packedField(PackedType::I16),
                                                             fieldOf(nullableRef(AbstractHeap::Struct)),
                                                         } })
                          .value();
    auto const inner = fixture.newBox(41);
    auto const made =
        store.newStruct(type,
                        std::vector<Value> {
                            I32 { 7 }, I64 { uint64_t { 1 } << 40 }, I32 { 0x1FF }, I32 { 0x18001 }, inner });
    REQUIRE(made.has_value());
    CHECK(std::get<I32>(store.structGet(*made, 0).value()).bits == 7);
    CHECK(std::get<I64>(store.structGet(*made, 1).value()).bits == uint64_t { 1 } << 40);
    // A packed field keeps its low bits and reads zero-extended.
    CHECK(std::get<I32>(store.structGet(*made, 2).value()).bits == 0xFF);
    CHECK(std::get<I32>(store.structGet(*made, 3).value()).bits == 0x8001);
    CHECK(fixture.markOf(std::get<Ref>(store.structGet(*made, 4).value())) == 41);

    REQUIRE(store.structSet(*made, 0, I32 { 9 }).has_value());
    REQUIRE(store.structSet(*made, 2, I32 { 0x80 }).has_value());
    REQUIRE(store.structSet(*made, 4, fixture.newBox(42)).has_value());
    REQUIRE(store.collect().has_value());
    CHECK(std::get<I32>(store.structGet(*made, 0).value()).bits == 9);
    CHECK(std::get<I32>(store.structGet(*made, 2).value()).bits == 0x80);
    CHECK(fixture.markOf(std::get<Ref>(store.structGet(*made, 4).value())) == 42);

    // A null field reads back as its hierarchy's bottom (D2).
    REQUIRE(store.structSet(*made, 4, Ref { .kind = RefKind::Null, .heap = { .kind = AbstractHeap::Struct } })
                .has_value());
    auto const null = std::get<Ref>(store.structGet(*made, 4).value());
    CHECK(null.kind == RefKind::Null);
    CHECK(null.heap.kind == AbstractHeap::None);

    CHECK(refusalOf(store.structGet(*made, 5)) == RefError::FieldIndex);
    CHECK(refusalOf(store.structSet(*made, 0, I64 { 1 })) == RefError::TypeMismatch);
    CHECK(refusalOf(store.structGet(Ref {}, 0)) == RefError::NotAnObject);
    CHECK(refusalOf(store.arrayLength(*made)) == RefError::TypeMismatch);
}

void newStructResolvesHandlesAfterAllocating(CollectorFactory collector)
{
    // D9 and Review Focus 1c: the pair is allocated first, then each box's handle resolved. Under the stress
    // collector the pair's allocation moves both boxes; a handle resolved before it would store a from-space
    // offset, which reads poison.
    auto fixture = GcFixture { collector };
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    auto const pair =
        store
            .defineStructType(StructType { .fields = { fieldOf(nullableRef(AbstractHeap::Struct)),
                                                       fieldOf(nullableRef(AbstractHeap::Struct)) } })
            .value();
    auto const first = fixture.newBox(7);
    auto const second = fixture.newBox(9);
    auto const made = store.newStruct(pair, std::vector<Value> { first, second });
    REQUIRE(made.has_value());
    REQUIRE(store.collect().has_value());
    CHECK(fixture.markOf(std::get<Ref>(store.structGet(*made, 0).value())) == 7);
    CHECK(fixture.markOf(std::get<Ref>(store.structGet(*made, 1).value())) == 9);
}

void immutableFieldRefused(CollectorFactory collector)
{
    auto fixture = GcFixture { collector };
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    auto const type =
        store.defineStructType(StructType { .fields = { fieldOf(isoline::binary::I32, Mutability::Const) } })
            .value();
    auto const made = store.newStruct(type, std::vector<Value> { I32 { 3 } }).value();
    CHECK(refusalOf(store.structSet(made, 0, I32 { 4 })) == RefError::Immutable);
    CHECK(std::get<I32>(store.structGet(made, 0).value()).bits == 3);
    auto const array =
        store.defineArrayType(ArrayType { .element = fieldOf(isoline::binary::I32, Mutability::Const) })
            .value();
    auto const elements = store.newArray(array, 2, I32 { 5 }).value();
    CHECK(refusalOf(store.arraySet(elements, 0, I32 { 6 })) == RefError::Immutable);
}

void foreignStoreRefused(CollectorFactory collector)
{
    // D9: a handle carries its store's tag in its address, so another store refuses it before any lookup,
    // though its slot and generation are valid there too.
    auto first = GcFixture { collector };
    auto second = GcFixture { collector };
    auto const firstScope = RootScope { *first.store };
    auto const secondScope = RootScope { *second.store };
    auto const ours = first.newBox(1);
    auto const theirs = second.newBox(2);
    REQUIRE(ours.address != theirs.address); // their tags differ
    CHECK(refusalOf(second.store->structGet(ours, 0)) == RefError::WrongStore);
    CHECK(refusalOf(second.store->own(ours)) == RefError::WrongStore);
    CHECK(first.markOf(ours) == 1);
    CHECK(second.markOf(theirs) == 2);
    // Nor does another store's type make an object here.
    CHECK(refusalOf(second.store->newStruct(first.box(), std::vector<Value> { I32 { 3 } }))
          == RefError::WrongStore);
}

void arraysRoundTrip(CollectorFactory collector)
{
    auto fixture = GcFixture { collector };
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    auto const bytes = store.defineArrayType(ArrayType { .element = packedField(PackedType::I8) }).value();
    auto const made = store.newArray(bytes, 3, I32 { 0x1AB }).value();
    CHECK(store.arrayLength(made).value() == 3);
    CHECK(std::get<I32>(store.arrayGet(made, 2).value()).bits == 0xAB);
    REQUIRE(store.arraySet(made, 1, I32 { 7 }).has_value());
    CHECK(std::get<I32>(store.arrayGet(made, 1).value()).bits == 7);
    CHECK(refusalOf(store.arrayGet(made, 3)) == RefError::OutOfBounds);
    CHECK(refusalOf(store.structGet(made, 0)) == RefError::TypeMismatch);

    auto const boxes =
        store.defineArrayType(ArrayType { .element = fieldOf(nullableRef(AbstractHeap::Struct)) }).value();
    auto const filled = store.newArray(boxes, 4, fixture.newBox(5)).value();
    REQUIRE(store.collect().has_value());
    CHECK(fixture.markOf(std::get<Ref>(store.arrayGet(filled, 3).value())) == 5);
    CHECK(refusalOf(store.newArray(boxes, 1, I32 { 0 })) == RefError::TypeMismatch);
}

void matchesAsRefTest(CollectorFactory collector)
{
    auto fixture = GcFixture { collector };
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    auto const box = fixture.newBox(1);
    auto const boxType = fixture.box();
    auto const concrete = ValueType { .kind = isoline::binary::ValueKind::Ref,
                                      .nullable = isoline::binary::Nullable::No,
                                      .heap = { .kind = AbstractHeap::Concrete, .typeIndex = boxType.id() } };
    CHECK(store.matches(box, concrete).value());
    CHECK(store.matches(box, nullableRef(AbstractHeap::Eq)).value());
    CHECK_FALSE(store.matches(box, nullableRef(AbstractHeap::Array)).value());
    CHECK_FALSE(store.matches(Ref { .kind = RefKind::Null, .heap = { .kind = AbstractHeap::None } }, concrete)
                    .value());
}

void sameReferenceIsRefEq(CollectorFactory collector)
{
    // Two handles to one object compare unequal as values, and the same as ref.eq finds them, across a
    // collection that moves the object; i31s by value, nulls of one hierarchy alike.
    auto fixture = GcFixture { collector };
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    auto const box = fixture.newBox(1);
    auto const other = fixture.newBox(1);
    auto const kept = store.own(box);
    REQUIRE(kept.has_value());
    CHECK(kept->ref() != box);
    REQUIRE(store.collect().has_value());
    CHECK(store.sameReference(box, kept->ref()).value());
    CHECK_FALSE(store.sameReference(box, other).value());
    auto const i31 = Ref { .kind = RefKind::I31, .heap = { .kind = AbstractHeap::I31 }, .address = 5 };
    CHECK(store.sameReference(i31, i31).value());
    CHECK_FALSE(store.sameReference(i31, box).value());
    auto released = Ref {};
    {
        auto const inner = RootScope { store };
        released = fixture.newBox(2);
    }
    CHECK(store.sameReference(released, box).error() == isoline::api::RefError::Released);
}

void typedCallsTakeHandles(CollectorFactory collector)
{
    // A typed call whose signature has a reference takes the checked path (Store::call()), so a handle
    // crosses it resolved, as it crosses call(); the typed lane, which takes numbers alone, sees none.
    auto fixture = GcFixture { collector };
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    auto const instance = fixture.instantiate(
        passingModule(), importsOf([](HostContext&, std::span<Value const>, std::span<Value>) noexcept {
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    auto const mark = instance.typed<int32_t(Ref)>("mark");
    REQUIRE(mark.has_value());
    auto const box = fixture.newBox(9);
    REQUIRE(store.collect().has_value());
    CHECK(mark->call(store, box).value() == 9);
    auto released = Ref {};
    {
        auto const inner = RootScope { store };
        released = fixture.newBox(10);
    }
    auto const refused = mark->call(store, released);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().failure() == CallFailure::ArgumentMismatch);
}

void hostCallsCrossAsHandles(CollectorFactory collector)
{
    // A host call's argument reaches the host as a handle rooted for the call; its result, a handle too,
    // reaches the guest resolved, past the host's return, a safepoint the stress collector collects at.
    auto fixture = GcFixture { collector };
    auto& store = *fixture.store;
    auto seen = std::optional<Ref> {};
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([&](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept {
            seen = std::get<Ref>(args[0]);
            results[0] = args[0];
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    CHECK(pass(store, instance, 17).value() == 17);
    // The handle's scope, the call's, has ended: it is released.
    REQUIRE(seen.has_value());
    CHECK(refusalOf(store.structGet(*seen, 0)) == RefError::Released);
}

void genericCallRootsArgumentsAndResults(CollectorFactory collector)
{
    // A store with struct types takes Store::call()'s handle path (a store without one skips it, holding no
    // object): its argument, a handle, enters resolved, and survives the struct.new that follows reading it,
    // where the stress collector moves every object; both results, the argument and the new box, reach the
    // host as handles in its scope, so they survive the host's own collection after the call.
    auto fixture = GcFixture { collector };
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    auto builder = ModuleBuilder {};
    builder
        .typeEntry({ 0x5F, 0x01, 0x7F, 0x01 }) // type 0: $box
        .type(
            FuncType { .params = { nullableRef(AbstractHeap::Struct) },
                       .results = { nullableRef(AbstractHeap::Struct), nullableRef(AbstractHeap::Struct) } })
        .function(1,
                  {},
                  code({ localGet(0),
                         localGet(0),
                         gc(0x16, { 0x00 }),       // ref.cast (ref $box)
                         gc(0x02, { 0x00, 0x00 }), // struct.get $box 0
                         isoline::binary::testing::i32Const(1),
                         { 0x6A },              // i32.add
                         gc(0x00, { 0x00 }) })) // struct.new $box
        .exportFunction("next", 0);
    auto const instance = fixture.instantiate(builder);
    REQUIRE(isoline::api::testing::runtimeOf(store).hasObjectTypes());
    auto const box = fixture.newBox(40);
    auto results = std::vector<Value>(2);
    REQUIRE(store.call(instance.function("next").value(), std::vector<Value> { box }, results).has_value());
    REQUIRE(store.collect().has_value());
    CHECK(fixture.markOf(std::get<Ref>(results[0])) == 40);
    CHECK(fixture.markOf(std::get<Ref>(results[1])) == 41);
    CHECK(fixture.markOf(box) == 40);
}

} // namespace

TEST_CASE("ApiAggregates.structGetSetRoundTrip")
{
    structGetSetRoundTrip(copying);
}

TEST_CASE("ApiAggregates.stress.structGetSetRoundTrip")
{
    structGetSetRoundTrip(stress);
}

TEST_CASE("ApiAggregates.newStructResolvesHandlesAfterAllocating")
{
    newStructResolvesHandlesAfterAllocating(copying);
}

TEST_CASE("ApiAggregates.stress.newStructResolvesHandlesAfterAllocating")
{
    newStructResolvesHandlesAfterAllocating(stress);
}

TEST_CASE("ApiAggregates.immutableFieldRefused")
{
    immutableFieldRefused(copying);
}

TEST_CASE("ApiAggregates.stress.immutableFieldRefused")
{
    immutableFieldRefused(stress);
}

TEST_CASE("ApiAggregates.foreignStoreRefused")
{
    foreignStoreRefused(copying);
}

TEST_CASE("ApiAggregates.stress.foreignStoreRefused")
{
    foreignStoreRefused(stress);
}

TEST_CASE("ApiAggregates.arraysRoundTrip")
{
    arraysRoundTrip(copying);
}

TEST_CASE("ApiAggregates.stress.arraysRoundTrip")
{
    arraysRoundTrip(stress);
}

TEST_CASE("ApiAggregates.matchesAsRefTest")
{
    matchesAsRefTest(copying);
}

TEST_CASE("ApiAggregates.stress.matchesAsRefTest")
{
    matchesAsRefTest(stress);
}

TEST_CASE("ApiAggregates.sameReferenceIsRefEq")
{
    sameReferenceIsRefEq(copying);
}

TEST_CASE("ApiAggregates.stress.sameReferenceIsRefEq")
{
    sameReferenceIsRefEq(stress);
}

TEST_CASE("ApiAggregates.hostCallsCrossAsHandles")
{
    hostCallsCrossAsHandles(copying);
}

TEST_CASE("ApiAggregates.stress.hostCallsCrossAsHandles")
{
    hostCallsCrossAsHandles(stress);
}

TEST_CASE("ApiAggregates.genericCallRootsArgumentsAndResults")
{
    genericCallRootsArgumentsAndResults(copying);
}

TEST_CASE("ApiAggregates.stress.genericCallRootsArgumentsAndResults")
{
    genericCallRootsArgumentsAndResults(stress);
}

TEST_CASE("ApiAggregates.definedTypeIsTheGuests")
{
    // A host's struct type is the guest's of the same shape, canonically: the guest's box is the host's.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([&](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept {
            CHECK(store
                      .matches(std::get<Ref>(args[0]),
                               ValueType { .kind = isoline::binary::ValueKind::Ref,
                                           .heap = { .kind = AbstractHeap::Concrete,
                                                     .typeIndex = fixture.box().id() } })
                      .value());
            results[0] = args[0];
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    CHECK(pass(store, instance, 3).value() == 3);
    // A field naming a concrete heap is a module's own business.
    auto const concrete = ValueType { .kind = isoline::binary::ValueKind::Ref,
                                      .heap = { .kind = AbstractHeap::Concrete, .typeIndex = 0 } };
    CHECK_FALSE(store.defineStructType(StructType { .fields = { fieldOf(concrete) } }).has_value());
}

TEST_CASE("HostCall.argumentsRootedForTheCall")
{
    // D9: a host function that collects, then reads its argument: the argument is a handle rooted for the
    // call, so the collection moved its object and the handle still reaches it.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto read = std::optional<uint32_t> {};
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([&](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept {
            auto const before = isoline::api::testing::runtimeOf(store).completedCollections();
            REQUIRE(store.collect().has_value());
            CHECK(isoline::api::testing::runtimeOf(store).completedCollections() == before + 1);
            read = fixture.markOf(std::get<Ref>(args[0]));
            results[0] = args[0];
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    CHECK(pass(store, instance, 23).value() == 23);
    CHECK(read == 23);
}

TEST_CASE("HostCall.resultsRootedPastTheHostReturn")
{
    // Task 12's carry: a host function's results are no roots of any engine. They stay the host's handles,
    // rooted in the call's scope, through the host's return, a safepoint where the stress collector moves
    // every object, and are resolved only past it, before the guest reads them. The host hands back a box of
    // its own, which only the result's handle holds.
    auto fixture = GcFixture { stress };
    auto& store = *fixture.store;
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([&](HostContext&, std::span<Value const>, std::span<Value> results) noexcept {
            results[0] = fixture.newBox(31);
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    CHECK(pass(store, instance, 0).value() == 31);
}

TEST_CASE("HostCall.firstObjectTypeInternedDuringTheCallResolvesItsResult")
{
    // A store without a struct or array type holds no object, so its host calls open no root scope and
    // resolve nothing (Store::hasObjectTypes()). A host that interns the store's first such type while it
    // runs and returns an object of it still hands back a handle: resolved past the host's return, where the
    // stress collector moves every object, before the guest returns it.
    auto fixture = GcFixture { stress };
    auto& store = *fixture.store;
    auto builder = ModuleBuilder {};
    builder
        .type(
            FuncType { .params = { isoline::binary::I32 }, .results = { nullableRef(AbstractHeap::Struct) } })
        .importFunction("env", "h", 0)
        .function(0, {}, code({ localGet(0), isoline::binary::testing::call(0) }))
        .exportFunction("make", 1);
    auto imports = Imports {};
    imports.define(
        "env",
        "h",
        FuncType { .params = { isoline::binary::I32 }, .results = { nullableRef(AbstractHeap::Struct) } },
        makeHostFunction([&](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept {
            results[0] = fixture.newBox(std::get<I32>(args[0]).bits);
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    auto const instance = fixture.instantiate(builder, imports);
    CHECK_FALSE(isoline::api::testing::runtimeOf(store).hasObjectTypes());

    auto const scope = RootScope { store };
    auto results = std::vector<Value>(1);
    auto const function = instance.function("make");
    REQUIRE(function.has_value());
    REQUIRE(store.call(*function, std::vector<Value> { I32 { 37 } }, results).has_value());
    CHECK(isoline::api::testing::runtimeOf(store).hasObjectTypes());
    CHECK(fixture.markOf(std::get<Ref>(results[0])) == 37);
}

TEST_CASE("HostCall.releasedResultRefused")
{
    // A result handle the host released before returning (an OwnedRoot it destroyed) is refused, never read:
    // the call fails with a host failure.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([&](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept {
            auto owned = store.own(std::get<Ref>(args[0])).value();
            results[0] = owned.ref();
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    auto const called = pass(store, instance, 5);
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().failure() == CallFailure::HostFailure);
}

namespace
{

/// The slots of a table wide enough that an interrupted collection pauses within it: its first poll comes
/// after CollectionPollItems roots, and what is left after it takes fewer than that, so a resumed slice
/// completes before it would poll.
constexpr auto PausingTableSize = isoline::garbagecollection::CollectionPollItems + 64;

/// Fills a store's roots with a table of @p tableSize slots, each naming one box of @p mark, owned by the
/// result: what an interrupted collection pauses within.
isoline::api::OwnedRoot pauseCollectionOver(GcFixture& fixture,
                                            uint32_t mark,
                                            uint64_t tableSize = PausingTableSize)
{
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    auto const box = fixture.newBox(mark);
    auto owned = store.own(box).value();
    REQUIRE(store
                .defineTable(
                    isoline::api::TableType {
                        .element = nullableRef(AbstractHeap::Any),
                        .limits = isoline::api::Limits { .min = tableSize,
                                                         .max = std::nullopt,
                                                         .addressType = isoline::binary::AddressType::I32 } },
                    box)
                .has_value());
    return owned;
}

} // namespace

TEST_CASE("Store.hostAccessCompletesPausedCollection")
{
    // D7: an interrupted collection pauses; the next host access of an object, through an owned handle,
    // completes it first, unpolled, and reads the object where the collection moved it.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto& runtime = isoline::api::testing::runtimeOf(store);
    auto const owned = pauseCollectionOver(fixture, 12);
    store.interrupter()->interrupt();
    {
        auto const invocation = store.openInvocation();
        REQUIRE_FALSE(store.collect().has_value());
    }
    REQUIRE(runtime.isCollectionPaused());
    // A paused walk resumes by count, so only the latest registration may end until it completes.
    CHECK(runtime.rootSources().unregistering() == isoline::garbagecollection::Unregistering::TailOnly);
    auto const before = runtime.completedCollections();
    CHECK(fixture.markOf(owned.ref()) == 12);
    CHECK_FALSE(runtime.isCollectionPaused());
    CHECK(runtime.completedCollections() == before + 1);
    CHECK(runtime.rootSources().unregistering() == isoline::garbagecollection::Unregistering::Any);
}

TEST_CASE("Store.hostReturnCompletesPausedCollection")
{
    // D7: a host function collects, interrupted: the collection pauses within the wide table. Its return into
    // the guest completes the collection, polling, before any guest code runs; the interrupt, sticky, then
    // ends the call at the host's return poll, so the guest frame never resumes on a half-collected heap.
    // The result the host handed back is its handle all along, and the box is where the collection put it.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto& runtime = isoline::api::testing::runtimeOf(store);
    auto const owned = pauseCollectionOver(fixture, 14);
    auto pausedInHost = false;
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([&](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept {
            store.interrupter()->interrupt();
            auto const collected = store.collect();
            CHECK_FALSE(collected.has_value());
            pausedInHost = runtime.isCollectionPaused();
            results[0] = args[0];
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    auto const before = runtime.completedCollections();
    auto const called = pass(store, instance, 3);
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().detail == CallError::Detail { Trap { TrapCode::Interrupted } });
    CHECK(pausedInHost);
    CHECK_FALSE(runtime.isCollectionPaused());
    CHECK(runtime.completedCollections() == before + 1);
    CHECK(fixture.markOf(owned.ref()) == 14);
}

TEST_CASE("Store.hostReturnPausesAgainOnAWideHeap")
{
    // D7: as above, but the table is so wide that the completion at the host's return, which polls, meets
    // the sticky interrupt again before it is done: the collection pauses again, the call ends Interrupted
    // before any guest code runs, and the next host access completes it, unpolled.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto& runtime = isoline::api::testing::runtimeOf(store);
    auto const owned = pauseCollectionOver(fixture, 15, 4 * PausingTableSize);
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([&](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept {
            store.interrupter()->interrupt();
            CHECK_FALSE(store.collect().has_value());
            results[0] = args[0];
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    auto const before = runtime.completedCollections();
    auto const called = pass(store, instance, 3);
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().detail == CallError::Detail { Trap { TrapCode::Interrupted } });
    CHECK(runtime.isCollectionPaused());
    CHECK(runtime.completedCollections() == before);
    CHECK(fixture.markOf(owned.ref()) == 15);
    CHECK_FALSE(runtime.isCollectionPaused());
}

TEST_CASE("ApiAggregates.typedCallsTakeHandles")
{
    typedCallsTakeHandles(copying);
}

TEST_CASE("ApiAggregates.stress.typedCallsTakeHandles")
{
    typedCallsTakeHandles(stress);
}

// --- Refusals and the host-call paths no other case takes (the P20a gate's coverage)
// ---------------------------------------------------------------------------------

namespace
{

/// A store of the reference interpreter of @p limits, with the copying collector.
struct LimitedFixture
{
    explicit LimitedFixture(isoline::api::StoreLimits const& limits):
        store { engine, allocator, isoline::api::StoreOptions { .limits = limits } }
    {
    }

    Engine engine { EngineConfig { .engine = ExecutionEngine::Reference } };
    HeapMemoryAllocator allocator;
    Store store;
};

/// (global (mut anyref)).
isoline::api::GlobalType anyGlobal()
{
    return isoline::api::GlobalType { .type = nullableRef(AbstractHeap::Any), .mutability = Mutability::Var };
}

/// (table 1 anyref).
isoline::api::TableType anyTable()
{
    return isoline::api::TableType { .element = nullableRef(AbstractHeap::Any),
                                     .limits = isoline::api::Limits {
                                         .min = 1,
                                         .max = std::nullopt,
                                         .addressType = isoline::binary::AddressType::I32 } };
}

void refusals(CollectorFactory collector)
{
    // Every refusal of the host's object accessors, each before it changes anything: a field or an element
    // of a concrete heap, a non-object owned, a field count or a value of another type, a released handle
    // (stored, read through, set into, or defining a global or a table), a field or an element index past
    // the end, and an array type of another store.
    auto fixture = GcFixture { collector };
    auto other = GcFixture { collector };
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    auto const concrete = ValueType { .kind = isoline::binary::ValueKind::Ref,
                                      .heap = { .kind = AbstractHeap::Concrete, .typeIndex = 0 } };
    CHECK_FALSE(store.defineArrayType(ArrayType { .element = fieldOf(concrete) }).has_value());
    CHECK(refusalOf(store.own(Ref {})) == RefError::NotAnObject);
    CHECK(refusalOf(store.newStruct(fixture.box(), std::vector<Value> {})) == RefError::TypeMismatch);
    CHECK(refusalOf(store.newStruct(fixture.box(), std::vector<Value> { I64 { 1 } }))
          == RefError::TypeMismatch);
    auto released = Ref {};
    {
        auto const inner = RootScope { store };
        released = fixture.newBox(1);
    }
    auto const holder =
        store.defineStructType(StructType { .fields = { fieldOf(nullableRef(AbstractHeap::Struct)) } })
            .value();
    CHECK(refusalOf(store.newStruct(holder, std::vector<Value> { released })) == RefError::Released);
    CHECK(refusalOf(store.structSet(released, 0, I32 { 1 })) == RefError::Released);
    CHECK_FALSE(store.defineGlobal(anyGlobal(), released).has_value());
    CHECK_FALSE(store.defineTable(anyTable(), released).has_value());
    auto const box = fixture.newBox(2);
    CHECK(refusalOf(store.structSet(box, 1, I32 { 1 })) == RefError::FieldIndex);
    CHECK_FALSE(store.arrayGet(box, 0).has_value());
    auto const boxes =
        store.defineArrayType(ArrayType { .element = fieldOf(nullableRef(AbstractHeap::Struct)) }).value();
    auto const array = store.newArray(boxes, 2, box).value();
    CHECK(refusalOf(store.arraySet(released, 0, box)) == RefError::Released);
    CHECK(refusalOf(store.arraySet(array, 2, box)) == RefError::OutOfBounds);
    CHECK(refusalOf(store.arraySet(array, 0, I32 { 1 })) == RefError::TypeMismatch);
    auto const third = fixture.newBox(3);
    REQUIRE(store.arraySet(array, 1, third).has_value());
    REQUIRE(store.collect().has_value());
    CHECK(fixture.markOf(std::get<Ref>(store.arrayGet(array, 1).value())) == 3);
    auto const theirs =
        other.store->defineArrayType(ArrayType { .element = fieldOf(isoline::binary::I32) }).value();
    CHECK(refusalOf(store.newArray(theirs, 1, I32 { 0 })) == RefError::WrongStore);
}

} // namespace

TEST_CASE("ApiAggregates.refusals")
{
    refusals(copying);
}

TEST_CASE("ApiAggregates.stress.refusals")
{
    refusals(stress);
}

TEST_CASE("ApiAggregates.heapLimitRefusesAllocation")
{
    // An object past what the GC heap may hold is refused as LimitExceeded, struct and array alike.
    auto fixture = LimitedFixture { isoline::api::StoreLimits { .maxGcHeapBytes = 64 } };
    auto& store = fixture.store;
    auto const scope = RootScope { store };
    auto const wide = store
                          .defineStructType(StructType {
                              .fields = std::vector<FieldType>(9, fieldOf(isoline::binary::I64)) })
                          .value();
    CHECK(refusalOf(store.newStruct(wide, std::vector<Value>(9, I64 { 0 }))) == RefError::LimitExceeded);
    auto const numbers =
        store.defineArrayType(ArrayType { .element = fieldOf(isoline::binary::I32) }).value();
    CHECK(refusalOf(store.newArray(numbers, 64, I32 { 0 })) == RefError::LimitExceeded);
}

TEST_CASE("ApiAggregates.everyEngineDefinesObjectTypes")
{
    // Every engine runs GC since P20b gave compiled frames stack maps that root every GC reference
    // (engines::runsObjects()): its stores define struct and array types, as the interpreters' do. Until
    // P20b, a compiled store refused them (InvalidType{ObjectsUnrooted}), its frames rooting exnref alone.
    auto const row = GENERATE(from_range(isoline::api::testing::engineRows()));
    CAPTURE(row.name);
    // Store::create() checks maxNestedInvocations nestings of an interpreter against the creating thread's
    // stack, and the default 100 of a debug or MSVC build's (runtime::nestedInvocationBytes(), 13 KB each)
    // outgrow the 1 MiB that Windows gives the test's main thread; a few are all this case nests.
    auto const engine = Engine { isoline::api::testing::contract::configOf(
        isoline::api::StoreLimits { .maxNestedInvocations = 4 }, row) };
    auto allocator = HeapMemoryAllocator {};
    auto const created = Store::create(engine, allocator, isoline::api::StoreOptions {});
    REQUIRE(created.has_value());
    auto const& store = *created;
    CHECK(store->defineStructType(boxType()).has_value());
    CHECK(store->defineArrayType(ArrayType { .element = fieldOf(isoline::binary::I32) }).has_value());
}

TEST_CASE("ApiAggregates.externalizedObjectStaysRootedInAGuestFrame")
{
    // P20a's final review: a host-made object passed as an externref (its handle viewed by extern, as
    // extern.convert_any makes it) reaches the guest as a plain externref parameter. A collection while a
    // frame holds it moves the object; a frame that did not root it kept a from-space offset, so that the
    // field read after failed its precondition, and a table.set of the stale value made the next collection
    // forward garbage. Every engine's frame roots it: after a collection the guest reads the field, stores
    // the reference into a table, collects again, and reads the field through the table; the host then reads
    // the object the table kept.
    constexpr auto Text = std::string_view { R"((module
        (type $box (struct (field (mut i32))))
        (import "env" "collect" (func $collect))
        (table $kept 1 externref)
        (func (export "hold") (param externref) (result i32)
            (call $collect)
            (struct.get $box 0 (ref.cast (ref $box) (any.convert_extern (local.get 0))))
            (table.set $kept (i32.const 0) (local.get 0))
            (call $collect)
            (struct.get $box 0
                (ref.cast (ref $box) (any.convert_extern (table.get $kept (i32.const 0)))))
            (i32.add))
        (func (export "kept") (result externref) (table.get $kept (i32.const 0))))
    )" };
    auto const row = GENERATE(from_range(isoline::api::testing::engineRows()));
    CAPTURE(row.name);
    // Store::create() checks maxNestedInvocations nestings of an interpreter against the creating thread's
    // stack, and the default 100 of a debug or MSVC build's (runtime::nestedInvocationBytes(), 13 KB each)
    // outgrow the 1 MiB that Windows gives the test's main thread; a few are all this case nests.
    auto const engine = Engine { isoline::api::testing::contract::configOf(
        isoline::api::StoreLimits { .maxNestedInvocations = 4 }, row) };
    auto allocator = HeapMemoryAllocator {};
    auto const created = Store::create(engine, allocator, isoline::api::StoreOptions {});
    REQUIRE(created.has_value());
    auto const& store = *created;
    auto const bytes = isoline::text::compileText(Text, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto collections = 0;
    auto imports = Imports {};
    imports.define("env",
                   "collect",
                   FuncType {},
                   makeHostFunction([&](HostContext&, std::span<Value const>, std::span<Value>) noexcept {
                       REQUIRE(store->collect().has_value());
                       ++collections;
                       return std::expected<void, isoline::api::Abrupt> {};
                   }));
    auto const instance = store->instantiate(*module, imports);
    REQUIRE(instance.has_value());
    auto const type = store->defineStructType(boxType());
    REQUIRE(type.has_value());
    // Garbage first, so that the collection moves the object the guest holds.
    for ([[maybe_unused]] auto const garbage: std::views::iota(0, 64))
        REQUIRE(store->newStruct(*type, std::vector<Value> { I32 { 0 } }).has_value());
    auto object = store->newStruct(*type, std::vector<Value> { I32 { 21 } });
    REQUIRE(object.has_value());
    auto externalized = *object;
    externalized.heap.kind = isoline::binary::AbstractHeapType::Extern;
    auto const hold = instance->function("hold");
    REQUIRE(hold.has_value());
    auto results = std::vector<Value>(1);
    auto const args = std::vector<Value> { externalized };
    REQUIRE(store->call(*hold, args, results).has_value());
    CHECK(collections == 2);
    CHECK(std::get<I32>(results[0]).bits == 42U);
    // The table's reference, read by the host after both collections, is the object still.
    auto const kept = instance->function("kept");
    REQUIRE(kept.has_value());
    REQUIRE(store->call(*kept, {}, results).has_value());
    auto internalized = std::get<Ref>(results[0]);
    REQUIRE(internalized.kind == RefKind::Struct);
    internalized.heap.kind = isoline::binary::AbstractHeapType::Any;
    CHECK(std::get<I32>(store->structGet(internalized, 0).value()).bits == 21U);
}

TEST_CASE("ApiAggregates.hostRootLimitRefusesReads")
{
    // A global's or a table's object read by the host is a handle in its innermost scope: past
    // maxHostRoots, the read is refused, the object stays where it is.
    auto fixture = LimitedFixture { isoline::api::StoreLimits { .maxHostRoots = 1 } };
    auto& store = fixture.store;
    auto global = std::optional<isoline::api::Global> {};
    auto table = std::optional<isoline::api::Table> {};
    {
        auto const scope = RootScope { store };
        auto const type = store.defineStructType(boxType()).value();
        auto const box = store.newStruct(type, std::vector<Value> { I32 { 4 } }).value();
        global = store.defineGlobal(anyGlobal(), box).value();
        table = store.defineTable(anyTable(), box).value();
    }
    auto const scope = RootScope { store };
    auto const held = std::get<Ref>(store.globalValue(*global).value());
    CHECK(refusalOf(store.globalValue(*global)) == isoline::api::GlobalAccessError::HostRootLimit);
    CHECK(refusalOf(store.tableGet(*table, 0)) == isoline::api::TableAccessError::HostRootLimit);
    CHECK(std::get<I32>(store.structGet(held, 0).value()).bits == 4);
}

TEST_CASE("HostCall.hostRootLimitRefusesArguments")
{
    // A host function's object argument is its handle, in the call's scope: past maxHostRoots the call
    // traps with AllocationLimitExceeded before the host runs.
    auto fixture = LimitedFixture { isoline::api::StoreLimits { .maxHostRoots = 0 } };
    auto& store = fixture.store;
    auto module = fixture.engine.load(passingModule().build());
    REQUIRE(module.has_value());
    auto ran = false;
    auto const instance =
        store
            .instantiate(
                *module,
                importsOf([&](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept {
                    ran = true;
                    results[0] = args[0];
                    return std::expected<void, isoline::api::Abrupt> {};
                }))
            .value();
    auto const called = pass(store, instance, 1);
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().detail == CallError::Detail { Trap { TrapCode::AllocationLimitExceeded } });
    CHECK_FALSE(ran);
}

TEST_CASE("HostCall.failuresInAStoreWithObjects")
{
    // In a store with object types, a host function's own failure ends the call as it is, and a result of
    // another type is a result mismatch.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto fails = true;
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([&](HostContext&,
                      std::span<Value const> /*args*/,
                      std::span<Value> results) noexcept -> std::expected<void, isoline::api::Abrupt> {
            if (fails)
                return std::unexpected { isoline::api::Abrupt {
                    isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::Embedder,
                                                .code = 9,
                                                .mismatch = std::nullopt } } };
            results[0] = I32 { 1 };
            return {};
        }));
    auto const failed = pass(store, instance, 1);
    REQUIRE_FALSE(failed.has_value());
    CHECK(failed.error().failure() == CallFailure::HostFailure);
    fails = false;
    auto const mismatched = pass(store, instance, 1);
    REQUIRE_FALSE(mismatched.has_value());
    CHECK(mismatched.error().failure() == CallFailure::HostFailure);
}

TEST_CASE("HostCall.firstObjectTypeInternedByAFailingHost")
{
    // A host that interns the store's first object type and fails, or returns a handle it released, ends
    // the call as a store without object types would: its failure as it is, the released handle refused.
    auto builder = ModuleBuilder {};
    builder
        .type(
            FuncType { .params = { isoline::binary::I32 }, .results = { nullableRef(AbstractHeap::Struct) } })
        .importFunction("env", "h", 0)
        .function(0, {}, code({ localGet(0), isoline::binary::testing::call(0) }))
        .exportFunction("make", 1);
    for (auto const which: { 0U, 1U })
    {
        INFO("host " << which);
        auto fixture = GcFixture {};
        auto& store = *fixture.store;
        auto imports = Imports {};
        imports.define(
            "env",
            "h",
            FuncType { .params = { isoline::binary::I32 }, .results = { nullableRef(AbstractHeap::Struct) } },
            makeHostFunction([&](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept
                                 -> std::expected<void, isoline::api::Abrupt> {
                auto const box = fixture.box();
                if (std::get<I32>(args[0]).bits == 0)
                    return std::unexpected { isoline::api::Abrupt {
                        isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::Embedder,
                                                    .code = 3,
                                                    .mismatch = std::nullopt } } };
                auto const inner = RootScope { store };
                results[0] = store.newStruct(box, std::vector<Value> { I32 { 1 } }).value();
                return {};
            }));
        auto const instance = fixture.instantiate(builder, imports);
        REQUIRE_FALSE(isoline::api::testing::runtimeOf(store).hasObjectTypes());
        auto results = std::vector<Value>(1);
        auto const function = instance.function("make");
        REQUIRE(function.has_value());
        auto const called = store.call(*function, std::vector<Value> { I32 { which } }, results);
        REQUIRE_FALSE(called.has_value());
        CHECK(called.error().failure() == CallFailure::HostFailure);
    }
}

TEST_CASE("HostCall.invokeTakesHandles")
{
    // D9: a host function that invokes a guest function with an object passes its handle, resolved past a
    // paused collection's completion; a released handle is an argument mismatch, never read.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto mark = std::optional<Function> {};
    auto read = std::optional<uint32_t> {};
    auto releasedRefused = false;
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([&](HostContext& context, std::span<Value const> args, std::span<Value> results) noexcept {
            auto marks = std::vector<Value>(1);
            if (context.invoke(mark->address(), args, marks).has_value())
                read = std::get<I32>(marks[0]).bits;
            auto released = Ref {};
            {
                auto const inner = RootScope { store };
                released = fixture.newBox(2);
            }
            auto const refused = context.invoke(mark->address(), std::vector<Value> { released }, marks);
            releasedRefused =
                !refused.has_value() && std::holds_alternative<isoline::api::HostFailure>(refused.error());
            results[0] = args[0];
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    mark = instance.function("mark").value();
    CHECK(pass(store, instance, 17).value() == 17);
    CHECK(read == 17);
    CHECK(releasedRefused);
}

TEST_CASE("HostCall.invokeStopsAtAPausedCollection")
{
    // D7: an object argument's handle is resolved once a paused collection completes, polling: a host that
    // invokes with one while the interrupt that paused it stays raised is stopped there, Interrupted, as
    // is an embedder's call with one.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto const owned = pauseCollectionOver(fixture, 19, 4 * PausingTableSize);
    auto mark = std::optional<Function> {};
    auto invoked = std::optional<std::expected<void, isoline::api::Abrupt>> {};
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([&](HostContext& context, std::span<Value const> args, std::span<Value> results) noexcept {
            store.interrupter()->interrupt();
            CHECK_FALSE(store.collect().has_value());
            auto marks = std::vector<Value>(1);
            invoked = context.invoke(mark->address(), args, marks);
            results[0] = args[0];
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    mark = instance.function("mark").value();
    CHECK_FALSE(pass(store, instance, 3).has_value());
    REQUIRE(invoked.has_value());
    REQUIRE_FALSE(invoked->has_value());
    CHECK(invoked->error() == isoline::api::Abrupt { Trap { TrapCode::Interrupted } });

    auto& runtime = isoline::api::testing::runtimeOf(store);
    REQUIRE(runtime.isCollectionPaused());
    auto marks = std::vector<Value>(1);
    auto const called = store.call(*mark, std::vector<Value> { owned.ref() }, marks);
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().detail == CallError::Detail { Trap { TrapCode::Interrupted } });
}

TEST_CASE("HostCall.stressSafepointAtTheReturnStops")
{
    // D5: under the stress collector, a host function's return is a collection; one an interrupt the host
    // raised stops ends the call Interrupted before the guest reads the results.
    auto fixture = GcFixture { stress };
    auto& store = *fixture.store;
    auto const owned = pauseCollectionOver(fixture, 21, 4 * PausingTableSize);
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([&](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept {
            store.interrupter()->interrupt();
            results[0] = args[0];
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    auto const called = pass(store, instance, 3);
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().detail == CallError::Detail { Trap { TrapCode::Interrupted } });
    CHECK(fixture.markOf(owned.ref()) == 21);
}

TEST_CASE("ApiAggregates.vectorFieldRoundTrip")
{
    // A v128 field keeps all 16 bytes through the host's accessors, across a collection that moves it.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    auto const type = store
                          .defineStructType(StructType {
                              .fields = { fieldOf(ValueType { .kind = isoline::binary::ValueKind::V128 }) } })
                          .value();
    auto const vector = isoline::api::V128 { .lanes = { 0x0706050403020100, 0x0F0E0D0C0B0A0908 } };
    auto const made = store.newStruct(type, std::vector<Value> { vector }).value();
    REQUIRE(store.collect().has_value());
    CHECK(store.structGet(made, 0).value() == Value { vector });
}

namespace
{

/// A module whose function "run" calls the import "env" "h" of no params and results, and whose function
/// "catch" returns the exnref of its tag "e", thrown and caught.
ModuleBuilder borrowingModule()
{
    auto const caught = Bytes { 0x02, 0x69, 0x1F, 0x40, 0x01, 0x03, 0x00, 0x08, 0x00, 0x0B, 0x00, 0x0B };
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .type(FuncType { .params = {}, .results = { isoline::binary::ExnRef } })
        .importFunction("env", "h", 0)
        .tag(0)
        .function(0, {}, code({ isoline::binary::testing::call(0) }))
        .function(1, {}, code({ caught }))
        .exportFunction("run", 1)
        .exportFunction("catch", 2)
        .exportEntity("e", isoline::api::ExternKind::Tag, 0);
    return builder;
}

/// What a host function of borrowingModule() saw: its invoke() of "catch" and its addException() of "e".
struct Borrowed
{
    std::optional<std::expected<void, isoline::api::Abrupt>> invoked;
    std::optional<bool> added;
};

/// Instantiates borrowingModule() in @p store, whose host function invokes "catch" and makes an exception of
/// "e", and runs "run": what the host saw.
Borrowed borrowIn(Engine const& engine, Store& store)
{
    auto module = engine.load(borrowingModule().build());
    REQUIRE(module.has_value());
    auto borrowed = Borrowed {};
    auto function = std::optional<Function> {};
    auto tag = std::optional<isoline::runtime::TagAddr> {};
    auto imports = Imports {};
    imports.define(
        "env",
        "h",
        FuncType {},
        makeHostFunction([&](HostContext& context, std::span<Value const>, std::span<Value>) noexcept {
            auto results = std::vector<Value>(1);
            borrowed.invoked = context.invoke(function->address(), {}, results);
            borrowed.added = context.addException(*tag, {}).has_value();
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    auto const instance = store.instantiate(*module, imports).value();
    function = instance.function("catch").value();
    tag = instance.tag("e")->address();
    auto const run = instance.function("run").value();
    REQUIRE(store.call(run, {}, {}).has_value());
    return borrowed;
}

} // namespace

TEST_CASE("HostCall.borrowedExceptionsArePinned")
{
    // D9: an exnref a host function's invoke() returns, or its addException() makes, is borrowed for the
    // host's frame: pinned in its scope, which counts against maxHostRoots. Past it, both are refused.
    {
        auto fixture = GcFixture {};
        auto const borrowed = borrowIn(fixture.engine, *fixture.store);
        REQUIRE(borrowed.invoked.has_value());
        CHECK(borrowed.invoked->has_value());
        CHECK(borrowed.added == true);
    }
    auto fixture = LimitedFixture { isoline::api::StoreLimits { .maxHostRoots = 0 } };
    auto const borrowed = borrowIn(fixture.engine, fixture.store);
    REQUIRE(borrowed.invoked.has_value());
    REQUIRE_FALSE(borrowed.invoked->has_value());
    CHECK(borrowed.invoked->error() == isoline::api::Abrupt { Trap { TrapCode::AllocationLimitExceeded } });
    CHECK(borrowed.added == false);
}

TEST_CASE("HostCall.addExceptionRefusesAReleasedHandle")
{
    // A payload's object is the host's handle, resolved past a paused collection's completion: a released
    // one is an argument mismatch.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto& runtime = isoline::api::testing::runtimeOf(store);
    auto const tag = runtime
                         .addTag(runtime.internType(isoline::binary::FuncType {
                             .params = { nullableRef(AbstractHeap::Struct) }, .results = {} }))
                         .value();
    auto refused = false;
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([&](HostContext& context, std::span<Value const> args, std::span<Value> results) noexcept {
            auto released = Ref {};
            {
                auto const inner = RootScope { store };
                released = fixture.newBox(2);
            }
            auto const added = context.addException(tag, std::vector<Value> { released });
            refused = !added.has_value() && std::holds_alternative<isoline::api::HostFailure>(added.error());
            results[0] = args[0];
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    CHECK(pass(store, instance, 4).value() == 4);
    CHECK(refused);
}

TEST_CASE("Store.callStopsAtAPausedCollection")
{
    // D7: an embedder's call with an object argument completes a paused collection first, polling, before
    // it resolves the handle: while the interrupt that paused it stays raised, the call ends Interrupted.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto const owned = pauseCollectionOver(fixture, 23, 8 * PausingTableSize);
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept {
            results[0] = args[0];
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    store.interrupter()->interrupt();
    {
        auto const invocation = store.openInvocation();
        REQUIRE_FALSE(store.collect().has_value());
    }
    REQUIRE(isoline::api::testing::runtimeOf(store).isCollectionPaused());
    // Raised again: the invocation that paused the collection ended.
    store.interrupter()->interrupt();
    auto marks = std::vector<Value>(1);
    auto const called =
        store.call(instance.function("mark").value(), std::vector<Value> { owned.ref() }, marks);
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().detail == CallError::Detail { Trap { TrapCode::Interrupted } });
}

TEST_CASE("Store.nestedCallStopsAtAPausedCollection")
{
    // D7, inside an invocation: a host function's collection pauses, interrupted, and its own call of the
    // guest with an object argument completes it first, polling. The interrupt still raised and the table
    // wide enough for the completion to poll, the nested call ends Interrupted before it resolves the handle.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto const owned = pauseCollectionOver(fixture, 16, 4 * PausingTableSize);
    auto mark = std::optional<Function> {};
    auto nested = std::optional<CallError> {};
    auto const instance = fixture.instantiate(
        passingModule(),
        importsOf([&](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept {
            store.interrupter()->interrupt();
            CHECK_FALSE(store.collect().has_value());
            auto marks = std::vector<Value>(1);
            auto const called = store.call(*mark, std::vector<Value> { owned.ref() }, marks);
            if (!called)
                nested = called.error();
            results[0] = args[0];
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    mark = instance.function("mark").value();
    auto const called = pass(store, instance, 3);
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().detail == CallError::Detail { Trap { TrapCode::Interrupted } });
    REQUIRE(nested.has_value());
    CHECK(nested->detail == CallError::Detail { Trap { TrapCode::Interrupted } });
    CHECK(fixture.markOf(owned.ref()) == 16);
}

TEST_CASE("Store.collectionPausesWithinCompiledFrames")
{
    // A collection a host function runs, interrupted, pauses at its first poll, CollectionPollItems units
    // into the walk: within the compiled frame below the host call, among its root cells (a function of more
    // live anyref locals than that) or among the values its map only counts (one of as many i32 locals). Its
    // return completes the collection, polling, meets the sticky interrupt again, and ends the call
    // Interrupted.
    auto const rows = isoline::api::testing::engineRows();
    auto const compiled =
        std::ranges::find(rows, ExecutionEngine::Compiled, &isoline::api::testing::EngineRow::engine);
    if (compiled == rows.end())
        SKIP("this build runs no compiled code");
    constexpr auto Locals = isoline::garbagecollection::CollectionPollItems + 64;
    // Each anyref local a select of the anyref parameter on a condition of the i32 one: a reference of its
    // own, which no pass folds to another or to a constant.
    auto live = std::string { "(func (export \"live\") (param anyref i32) (result i32)" };
    auto counted = std::string { "(func (export \"counted\") (param anyref i32) (result i32)" };
    for ([[maybe_unused]] auto const index: std::views::iota(uint64_t { 0 }, Locals))
    {
        live += " (local anyref)";
        counted += " (local i32)";
    }
    for (auto const index: std::views::iota(uint64_t { 2 }, Locals + 2))
        live += std::format(" (local.set {} (select (result anyref) (ref.null any) (local.get 0)"
                            " (i32.add (local.get 1) (i32.const {}))))",
                            index,
                            index);
    live += " (drop (call $h)) (i32.const 0)";
    counted += " (call $h)";
    for (auto const index: std::views::iota(uint64_t { 2 }, Locals + 2))
    {
        live += std::format(" (i32.add (ref.is_null (local.get {})))", index);
        counted += std::format(" (i32.add (local.get {}))", index);
    }
    auto const wat = std::format(R"((module
  (type $box (struct (field (mut i32))))
  (import "env" "h" (func $h (result i32)))
  {})
  {}))
)",
                                 live,
                                 counted);
    for (auto const function: { std::string_view { "live" }, std::string_view { "counted" } })
    {
        INFO(function);
        auto fixture =
            GcFixture { copying,
                        isoline::api::testing::contract::configOf(isoline::api::StoreLimits {}, *compiled) };
        auto& store = *fixture.store;
        auto& runtime = isoline::api::testing::runtimeOf(store);
        auto paused = false;
        auto imports = Imports {};
        imports.define(
            "env",
            "h",
            FuncType { .params = {}, .results = { isoline::binary::I32 } },
            makeHostFunction([&](HostContext&, std::span<Value const>, std::span<Value> results) noexcept {
                store.interrupter()->interrupt();
                CHECK_FALSE(store.collect().has_value());
                paused = runtime.isCollectionPaused();
                results[0] = I32 { 0 };
                return std::expected<void, isoline::api::Abrupt> {};
            }));
        auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto const module = fixture.engine.load(*bytes);
        REQUIRE(module.has_value());
        auto const instance = store.instantiate(*module, imports);
        REQUIRE(instance.has_value());
        auto results = std::vector<Value>(1);
        auto const called =
            store.call(instance->function(function).value(),
                       std::vector<Value> {
                           Ref { .heap = { .kind = isoline::binary::AbstractHeapType::None } }, I32 { 1 } },
                       results);
        REQUIRE_FALSE(called.has_value());
        CHECK(called.error().detail == CallError::Detail { Trap { TrapCode::Interrupted } });
        CHECK(paused);
    }
}

namespace
{

/// A module whose function "make" returns a new $box of 5, and whose function "throw" throws one as the
/// payload of its tag (param structref).
ModuleBuilder objectResultModule()
{
    auto builder = ModuleBuilder {};
    builder
        .typeEntry({ 0x5F, 0x01, 0x7F, 0x01 }) // type 0: $box
        .type(FuncType { .params = {}, .results = { nullableRef(AbstractHeap::Struct) } })
        .type(FuncType { .params = { nullableRef(AbstractHeap::Struct) }, .results = {} })
        .type(FuncType {})
        .tag(2)
        .function(1, {}, code({ isoline::binary::testing::i32Const(5), gc(0x00, { 0x00 }) }))
        .function(3, {}, code({ isoline::binary::testing::i32Const(5), gc(0x00, { 0x00 }), { 0x08, 0x00 } }))
        .exportFunction("make", 0)
        .exportFunction("throw", 1);
    return builder;
}

/// A poll observer that interrupts its store at the first collection poll once armed.
class CollectionInterrupter final: public isoline::runtime::IPollObserver
{
  public:
    void onPoll(isoline::runtime::PollSite site) noexcept override
    {
        if (!_isArmed || site != isoline::runtime::PollSite::Collection)
            return;
        _isArmed = false;
        _interrupter->interrupt();
    }

    /// Interrupts @p interrupter at the next collection poll: an attach-style call, as the store this
    /// observes is constructed with it.
    void arm(std::shared_ptr<isoline::runtime::Interrupter> interrupter) noexcept
    {
        _interrupter = std::move(interrupter);
        _isArmed = true;
    }

  private:
    std::shared_ptr<isoline::runtime::Interrupter> _interrupter;
    bool _isArmed = false;
};

} // namespace

TEST_CASE("Store.resultHandlesPastTheHostRootLimit")
{
    // An object among a call's results, or in an uncaught exception's payload, reaches the embedder as its
    // handle in the innermost scope: past maxHostRoots, the call reports AllocationLimitExceeded.
    auto fixture = LimitedFixture { isoline::api::StoreLimits { .maxHostRoots = 0 } };
    auto& store = fixture.store;
    auto module = fixture.engine.load(objectResultModule().build());
    REQUIRE(module.has_value());
    auto const instance = store.instantiate(*module, {}).value();
    auto results = std::vector<Value>(1);
    auto const made = store.call(instance.function("make").value(), {}, results);
    REQUIRE_FALSE(made.has_value());
    CHECK(made.error().detail == CallError::Detail { Trap { TrapCode::AllocationLimitExceeded } });
    auto const thrown = store.call(instance.function("throw").value(), {}, {});
    REQUIRE_FALSE(thrown.has_value());
    CHECK(thrown.error().detail == CallError::Detail { Trap { TrapCode::AllocationLimitExceeded } });
}

TEST_CASE("HostCall.stressCollectionAtTheReturnInterrupted")
{
    // D5: under the stress collector, a host function's return is a collection, before the guest reads the
    // results; one an interrupt stops ends the call Interrupted. The interrupt is raised at that
    // collection's first poll, which a table wider than CollectionPollItems makes it take.
    auto engine = Engine { EngineConfig { .engine = ExecutionEngine::Reference } };
    auto allocator = HeapMemoryAllocator {};
    auto observer = CollectionInterrupter {};
    auto options = isoline::api::StoreOptions {};
    options.observer = &observer;
    auto store = isoline::api::testing::RuntimeAccess::storeWithCollector(engine, allocator, stress, options);
    auto const type = store->defineStructType(boxType()).value();
    auto const scope = RootScope { *store };
    auto const box = store->newStruct(type, std::vector<Value> { I32 { 25 } }).value();
    REQUIRE(store
                ->defineTable(
                    isoline::api::TableType {
                        .element = nullableRef(AbstractHeap::Any),
                        .limits = isoline::api::Limits { .min = 4 * PausingTableSize,
                                                         .max = std::nullopt,
                                                         .addressType = isoline::binary::AddressType::I32 } },
                    box)
                .has_value());
    auto module = engine.load(passingModule().build());
    REQUIRE(module.has_value());
    auto const instance =
        store
            ->instantiate(
                *module,
                importsOf([&](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept {
                    observer.arm(store->interrupter());
                    results[0] = args[0];
                    return std::expected<void, isoline::api::Abrupt> {};
                }))
            .value();
    auto const called = pass(*store, instance, 3);
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().detail == CallError::Detail { Trap { TrapCode::Interrupted } });
}

TEST_CASE("HostCall.resultsStartAsDefaultsWithoutObjects")
{
    // In a store without object types, a host function's results start as their types' defaults, which a
    // host that writes none returns: zeros of every numeric type.
    auto fixture = GcFixture {};
    auto& store = *fixture.store;
    auto const type = FuncType { .params = {},
                                 .results = { isoline::binary::I32,
                                              isoline::binary::I64,
                                              isoline::binary::F32,
                                              isoline::binary::F64,
                                              ValueType { .kind = isoline::binary::ValueKind::V128 } } };
    auto builder = ModuleBuilder {};
    builder.type(type).importFunction("env", "h", 0).exportFunction("h", 0);
    auto imports = Imports {};
    imports.define("env",
                   "h",
                   type,
                   makeHostFunction([](HostContext&, std::span<Value const>, std::span<Value>) noexcept {
                       return std::expected<void, isoline::api::Abrupt> {};
                   }));
    auto const instance = fixture.instantiate(builder, imports);
    REQUIRE_FALSE(isoline::api::testing::runtimeOf(store).hasObjectTypes());
    auto results = std::vector<Value>(5);
    REQUIRE(store.call(instance.function("h").value(), {}, results).has_value());
    CHECK(results
          == std::vector<Value> {
              I32 {}, I64 {}, isoline::api::F32 {}, isoline::api::F64 {}, isoline::api::V128 {} });
}

// --- Bulk copies between the host and an array of numbers
// ---------------------------------------------------------------------------------

namespace
{

using isoline::api::ArrayTypeHandle;
using isoline::api::BulkPollBytes;
using isoline::api::PollSite;
using isoline::runtime::testing::PollCounter;
using isoline::runtime::testing::PollTrigger;

/// One element type the bulk copies take.
struct ElementRow
{
    std::string_view name;          ///< How a report names it.
    FieldType element;              ///< The element, mutable.
    std::size_t bytes;              ///< Its size.
    uint64_t (*bits)(Value const&); ///< The bits arrayGet() reads of it.
};

/// The bits of the @p Number that @p value holds.
template <typename Number>
uint64_t bitsOf(Value const& value)
{
    return std::get<Number>(value).bits;
}

/// Every element type the bulk copies take, one row each.
std::vector<ElementRow> elementRows()
{
    using isoline::api::F32;
    using isoline::api::F64;
    return {
        { .name = "i8", .element = packedField(PackedType::I8), .bytes = 1, .bits = bitsOf<I32> },
        { .name = "i16", .element = packedField(PackedType::I16), .bytes = 2, .bits = bitsOf<I32> },
        { .name = "i32", .element = fieldOf(isoline::binary::I32), .bytes = 4, .bits = bitsOf<I32> },
        { .name = "i64", .element = fieldOf(isoline::binary::I64), .bytes = 8, .bits = bitsOf<I64> },
        { .name = "f32", .element = fieldOf(isoline::binary::F32), .bytes = 4, .bits = bitsOf<F32> },
        { .name = "f64", .element = fieldOf(isoline::binary::F64), .bytes = 8, .bits = bitsOf<F64> },
    };
}

/// @p count bytes that differ from their neighbours and, a prime period apart, from granule to granule.
std::vector<std::byte> patterned(std::size_t count, std::size_t seed = 0)
{
    auto bytes = std::vector<std::byte>(count);
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
        bytes[index] = static_cast<std::byte>(((index + seed) % 251) + 1);
    return bytes;
}

/// The number whose little-endian bytes are @p bytes, whatever the host's byte order.
uint64_t littleEndian(std::span<std::byte const> bytes)
{
    auto value = uint64_t { 0 };
    for (auto const byte: bytes | std::views::reverse)
        value = (value << 8U) | std::to_integer<uint64_t>(byte);
    return value;
}

/// (array (mut i8)) of @p store.
ArrayTypeHandle bytesType(Store& store)
{
    return store.defineArrayType(ArrayType { .element = packedField(PackedType::I8) }).value();
}

/// Every byte of the array @p array of @p size bytes.
std::vector<std::byte> bytesOf(Store& store, Ref const& array, std::size_t size)
{
    auto bytes = std::vector<std::byte>(size);
    REQUIRE(store.arrayReadBytes(array, 0, bytes).has_value());
    return bytes;
}

void arrayBytesRoundTrip(CollectorFactory collector)
{
    // For every element type: an array made of bytes reads back as them, whole and in part, after a
    // collection moved it; each element is the number its little-endian bytes make; and a write changes its
    // range alone.
    auto fixture = GcFixture { collector };
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    for (auto const& row: elementRows())
    {
        CAPTURE(row.name);
        auto const type = store.defineArrayType(ArrayType { .element = row.element }).value();
        auto expected = patterned(4 * row.bytes);
        auto const made = store.newArrayFromBytes(type, expected);
        REQUIRE(made.has_value());
        REQUIRE(store.collect().has_value());
        CHECK(store.arrayLength(*made).value() == 4);
        CHECK(bytesOf(store, *made, expected.size()) == expected);

        auto part = std::vector<std::byte>(2 * row.bytes);
        REQUIRE(store.arrayReadBytes(*made, 1, part).has_value());
        CHECK(std::ranges::equal(part, std::span { expected }.subspan(row.bytes, part.size())));

        auto const written = patterned(2 * row.bytes, 100);
        REQUIRE(store.arrayWriteBytes(*made, 1, written).has_value());
        std::ranges::copy(written, std::span { expected }.subspan(row.bytes).begin());
        REQUIRE(store.collect().has_value());
        CHECK(bytesOf(store, *made, expected.size()) == expected);
        for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 4 }))
            CHECK(row.bits(store.arrayGet(*made, index).value())
                  == littleEndian(std::span { expected }.subspan(index * row.bytes, row.bytes)));
    }
}

void arrayBytesOfEverySize(CollectorFactory collector)
{
    // No element, one, and one past a poll granule, of every element type.
    auto fixture = GcFixture { collector };
    auto& store = *fixture.store;
    for (auto const& row: elementRows())
        for (auto const count:
             { std::size_t { 0 }, std::size_t { 1 }, std::size_t { (BulkPollBytes / row.bytes) + 1 } })
        {
            CAPTURE(row.name, count);
            auto const scope = RootScope { store };
            auto const type = store.defineArrayType(ArrayType { .element = row.element }).value();
            auto const first = patterned(count * row.bytes);
            auto const made = store.newArrayFromBytes(type, first);
            REQUIRE(made.has_value());
            CHECK(store.arrayLength(*made).value() == count);
            CHECK(bytesOf(store, *made, first.size()) == first);
            auto const second = patterned(first.size(), 7);
            REQUIRE(store.arrayWriteBytes(*made, 0, second).has_value());
            CHECK(bytesOf(store, *made, second.size()) == second);
        }
}

void arrayBytesRefusals(CollectorFactory collector)
{
    auto fixture = GcFixture { collector };
    auto other = GcFixture { collector };
    auto& store = *fixture.store;
    auto const scope = RootScope { store };
    auto const otherScope = RootScope { *other.store };
    // Both directions refuse alike, and copy nothing.
    auto const refusalsOf = [&store](Ref const& array, uint32_t first, std::size_t size) {
        auto const untouched = patterned(size, 50);
        auto buffer = untouched;
        auto const read = refusalOf(store.arrayReadBytes(array, first, buffer));
        CHECK(buffer == untouched);
        CHECK(refusalOf(store.arrayWriteBytes(array, first, buffer)) == read);
        return read;
    };

    auto const shorts = store.defineArrayType(ArrayType { .element = packedField(PackedType::I16) }).value();
    auto const contents = patterned(6);
    auto const array = store.newArrayFromBytes(shorts, contents).value(); // three elements
    CHECK(refusalsOf(array, 0, 8) == RefError::OutOfBounds);
    CHECK(refusalsOf(array, 2, 4) == RefError::OutOfBounds);
    CHECK(refusalsOf(array, 3, 2) == RefError::OutOfBounds);
    CHECK(refusalsOf(array, UINT32_MAX, 2) == RefError::OutOfBounds); // first + count wraps a u32
    CHECK(refusalsOf(array, 4, 0) == RefError::OutOfBounds);
    CHECK(refusalsOf(array, 3, 0) == std::nullopt); // an empty range at the end
    CHECK(refusalsOf(array, 0, 0) == std::nullopt);
    // No whole number of elements.
    CHECK(refusalsOf(array, 0, 3) == RefError::TypeMismatch);
    CHECK(refusalOf(store.newArrayFromBytes(shorts, patterned(3))) == RefError::TypeMismatch);
    CHECK(bytesOf(store, array, contents.size()) == contents);

    // References are no bytes, whatever the size, and v128s are not carried.
    for (auto const& element: { fieldOf(nullableRef(AbstractHeap::Struct)), fieldOf(isoline::binary::V128) })
    {
        auto const type = store.defineArrayType(ArrayType { .element = element }).value();
        auto const zero =
            element.storage.value.kind == isoline::binary::ValueKind::Ref
                ? Value { Ref { .kind = RefKind::Null, .heap = { .kind = AbstractHeap::Struct } } }
                : Value { isoline::api::V128 {} };
        auto const refused = store.newArray(type, 2, zero).value();
        CHECK(refusalsOf(refused, 0, 16) == RefError::TypeMismatch);
        CHECK(refusalsOf(refused, 0, 0) == RefError::TypeMismatch);
        CHECK(refusalOf(store.newArrayFromBytes(type, patterned(16))) == RefError::TypeMismatch);
    }

    // An immutable array is made and read, never written.
    auto const constants =
        store.defineArrayType(ArrayType { .element = fieldOf(isoline::binary::I32, Mutability::Const) })
            .value();
    auto const immutable = store.newArrayFromBytes(constants, patterned(8)).value();
    CHECK(refusalOf(store.arrayWriteBytes(immutable, 0, patterned(4, 9))) == RefError::Immutable);
    CHECK(bytesOf(store, immutable, 8) == patterned(8));

    // Handles, as arrayGet() refuses them.
    auto released = Ref {};
    {
        auto const inner = RootScope { store };
        released = store.newArrayFromBytes(shorts, contents).value();
    }
    CHECK(refusalsOf(released, 0, 2) == RefError::Released);
    CHECK(refusalsOf(Ref {}, 0, 2) == RefError::NotAnObject);
    CHECK(refusalsOf(fixture.newBox(1), 0, 4) == RefError::TypeMismatch);
    auto const theirs = bytesType(*other.store);
    CHECK(refusalsOf(other.store->newArrayFromBytes(theirs, contents).value(), 0, 2) == RefError::WrongStore);
    CHECK(refusalOf(store.newArrayFromBytes(theirs, contents)) == RefError::WrongStore);
}

void arrayBytesInHostFunctions(CollectorFactory collector)
{
    // On every engine: a host function reads the bytes of the guest's array, writes them, and returns a new
    // array, whose allocation may collect, and does under the stress collector; the guest sees the write in
    // the array its frame holds, and the new array's bytes.
    constexpr auto Text = std::string_view { R"((module
        (type $bytes (array (mut i8)))
        (import "env" "exchange" (func $exchange (param arrayref) (result arrayref)))
        (func (export "run") (result i32) (local $mine (ref null $bytes)) (local $theirs (ref null $bytes))
            (local.set $mine (array.new_fixed $bytes 3 (i32.const 1) (i32.const 2) (i32.const 3)))
            (local.set $theirs (ref.cast (ref $bytes) (call $exchange (local.get $mine))))
            (i32.or
                (i32.shl (array.get_u $bytes (local.get $mine) (i32.const 1)) (i32.const 16))
                (i32.or
                    (i32.shl (array.get_u $bytes (local.get $theirs) (i32.const 1)) (i32.const 8))
                    (array.len (local.get $theirs))))))
    )" };
    auto const row = GENERATE(from_range(isoline::api::testing::engineRows()));
    CAPTURE(row.name);
    auto const engine = Engine { isoline::api::testing::contract::configOf(
        isoline::api::StoreLimits { .maxNestedInvocations = 4 }, row) };
    auto allocator = HeapMemoryAllocator {};
    auto const store = isoline::api::testing::RuntimeAccess::storeWithCollector(engine, allocator, collector);
    auto const compiled = isoline::text::compileText(Text, isoline::text::TextLimits {});
    REQUIRE(compiled.has_value());
    auto module = engine.load(*compiled);
    REQUIRE(module.has_value());
    auto const type = bytesType(*store);
    auto seen = std::vector<std::byte>(3);
    auto imports = Imports {};
    imports.define(
        "env",
        "exchange",
        FuncType { .params = { nullableRef(AbstractHeap::Array) },
                   .results = { nullableRef(AbstractHeap::Array) } },
        makeHostFunction([&](HostContext&, std::span<Value const> args, std::span<Value> results) noexcept {
            auto const array = std::get<Ref>(args[0]);
            CHECK(store->arrayReadBytes(array, 0, seen).has_value());
            auto const made = store->newArrayFromBytes(type, std::array { std::byte { 4 }, std::byte { 5 } });
            REQUIRE(made.has_value());
            CHECK(store->arrayWriteBytes(array, 1, std::array { std::byte { 0xF0 } }).has_value());
            results[0] = *made;
            return std::expected<void, isoline::api::Abrupt> {};
        }));
    auto const instance = store->instantiate(*module, imports);
    REQUIRE(instance.has_value());
    auto results = std::vector<Value>(1);
    REQUIRE(store->call(instance->function("run").value(), {}, results).has_value());
    CHECK(seen == std::vector { std::byte { 1 }, std::byte { 2 }, std::byte { 3 } });
    CHECK(std::get<I32>(results[0]).bits == 0x00F0'0502U);
}

/// A store of the reference interpreter whose polls are counted.
struct PolledFixture
{
    explicit PolledFixture(std::optional<PollTrigger> trigger = std::nullopt,
                           isoline::api::StoreLimits const& limits = {}):
        polls { trigger },
        store { engine, allocator, isoline::api::StoreOptions { .limits = limits, .observer = &polls } }
    {
        polls.interruptAtTrigger(store.interrupter());
    }

    Engine engine { EngineConfig { .engine = ExecutionEngine::Reference } };
    HeapMemoryAllocator allocator;
    PollCounter polls;
    Store store;
};

/// The bytes of three poll granules, the last of one byte.
constexpr auto ThreeGranules = std::size_t { (2 * BulkPollBytes) + 1 };

/// Checks that a poll stopped a read into @p buffer, before all zero, after its first granule.
void checkStoppedAfterOneGranule(std::span<std::byte const> buffer, std::span<std::byte const> source)
{
    CHECK(std::ranges::equal(buffer.first(BulkPollBytes), source.first(BulkPollBytes)));
    CHECK(std::ranges::all_of(buffer.subspan(BulkPollBytes),
                              [](std::byte byte) { return byte == std::byte { 0 }; }));
}

} // namespace

TEST_CASE("ApiAggregates.arrayBytesRoundTrip")
{
    arrayBytesRoundTrip(copying);
}

TEST_CASE("ApiAggregates.stress.arrayBytesRoundTrip")
{
    arrayBytesRoundTrip(stress);
}

TEST_CASE("ApiAggregates.arrayBytesOfEverySize")
{
    arrayBytesOfEverySize(copying);
}

TEST_CASE("ApiAggregates.stress.arrayBytesOfEverySize")
{
    arrayBytesOfEverySize(stress);
}

TEST_CASE("ApiAggregates.arrayBytesRefusals")
{
    arrayBytesRefusals(copying);
}

TEST_CASE("ApiAggregates.stress.arrayBytesRefusals")
{
    arrayBytesRefusals(stress);
}

TEST_CASE("ApiAggregates.arrayBytesInHostFunctions")
{
    arrayBytesInHostFunctions(copying);
}

TEST_CASE("ApiAggregates.stress.arrayBytesInHostFunctions")
{
    arrayBytesInHostFunctions(stress);
}

TEST_CASE("ApiAggregates.arrayBytesLimits")
{
    // Past the heap's limit, whether or not the allocation is tried, and past the host's roots.
    auto small = LimitedFixture { isoline::api::StoreLimits { .maxGcHeapBytes = 64 } };
    auto const type = bytesType(small.store);
    CHECK(refusalOf(small.store.newArrayFromBytes(type, patterned(40))) == RefError::LimitExceeded);
    CHECK(refusalOf(small.store.newArrayFromBytes(type, patterned(49))) == RefError::LimitExceeded);
    CHECK(small.store.newArrayFromBytes(type, patterned(16)).has_value());
    auto rootless = LimitedFixture { isoline::api::StoreLimits { .maxHostRoots = 0 } };
    CHECK(refusalOf(rootless.store.newArrayFromBytes(bytesType(rootless.store), patterned(1)))
          == RefError::LimitExceeded);
}

TEST_CASE("ApiAggregates.arrayBytesPollInAnInvocation")
{
    // As host work does: before every BulkPollBytes bytes of a copy of more than that, a step each, and only
    // in an invocation, which has a budget. Making the array polls at its allocation alone, as newArray().
    auto fixture = PolledFixture {};
    auto& store = fixture.store;
    auto const scope = RootScope { store };
    auto const type = bytesType(store);
    auto const source = patterned(ThreeGranules);
    auto buffer = std::vector<std::byte>(ThreeGranules);
    auto const outside = store.newArrayFromBytes(type, source).value();
    REQUIRE(store.arrayReadBytes(outside, 0, buffer).has_value());
    REQUIRE(store.arrayWriteBytes(outside, 0, buffer).has_value());
    CHECK(fixture.polls.count(PollSite::Allocation) == 0);
    CHECK(fixture.polls.count(PollSite::HostBulk) == 0);

    auto const invocation = store.openInvocation();
    auto const array = store.newArrayFromBytes(type, source).value();
    CHECK(fixture.polls.count(PollSite::Allocation) == 1);
    CHECK(fixture.polls.count(PollSite::HostBulk) == 0);
    REQUIRE(store.arrayReadBytes(array, 0, std::span { buffer }.first(BulkPollBytes)).has_value());
    REQUIRE(store.arrayWriteBytes(array, 0, std::span { buffer }.first(BulkPollBytes)).has_value());
    CHECK(fixture.polls.count(PollSite::HostBulk) == 0);
    REQUIRE(store.arrayReadBytes(array, 0, buffer).has_value());
    CHECK(fixture.polls.count(PollSite::HostBulk) == 3);
    REQUIRE(store.arrayWriteBytes(array, 0, buffer).has_value());
    CHECK(fixture.polls.count(PollSite::HostBulk) == 6);
    CHECK(buffer == source);
}

TEST_CASE("ApiAggregates.arrayBytesInGranulesOfEveryElement")
{
    // The copy in granules, from an element past the first, of every element size: it lands where one
    // unpolled copy would, and leaves the element before the range and the one after it alone.
    for (auto const& row: elementRows())
    {
        CAPTURE(row.name);
        auto fixture = PolledFixture {};
        auto& store = fixture.store;
        auto const scope = RootScope { store };
        auto const type = store.defineArrayType(ArrayType { .element = row.element }).value();
        auto const size = std::size_t { 2 * BulkPollBytes } + row.bytes;
        auto expected = patterned(size + (2 * row.bytes));
        auto const array = store.newArrayFromBytes(type, expected).value();
        auto const invocation = store.openInvocation();
        auto buffer = std::vector<std::byte>(size);
        REQUIRE(store.arrayReadBytes(array, 1, buffer).has_value());
        CHECK(fixture.polls.count(PollSite::HostBulk) == 3);
        CHECK(std::ranges::equal(buffer, std::span { expected }.subspan(row.bytes, size)));

        auto const written = patterned(size, 100);
        REQUIRE(store.arrayWriteBytes(array, 1, written).has_value());
        CHECK(fixture.polls.count(PollSite::HostBulk) == 6);
        std::ranges::copy(written, std::span { expected }.subspan(row.bytes).begin());
        CHECK(bytesOf(store, array, expected.size()) == expected);
    }
}

TEST_CASE("ApiAggregates.arrayBytesChargeTheirAllocation")
{
    // A step per 64 bytes of the array, its 16-byte header included, rounded up, as newArray() charges: a
    // budget of exactly that many makes one array, by either, and one step fewer makes none.
    for (auto const& [size, steps]:
         { std::pair { 0U, 1U }, std::pair { 48U, 1U }, std::pair { 49U, 2U }, std::pair { 1000U, 16U } })
        for (auto const budget: { steps - 1, steps })
        {
            CAPTURE(size, budget);
            auto const refusal = budget == steps ? std::nullopt : std::optional { RefError::LimitExceeded };
            auto const limits = isoline::api::StoreLimits { .maxSteps = budget };
            auto copied = PolledFixture { std::nullopt, limits };
            auto const copiedScope = RootScope { copied.store };
            auto const copiedInvocation = copied.store.openInvocation();
            CHECK(refusalOf(copied.store.newArrayFromBytes(bytesType(copied.store), patterned(size)))
                  == refusal);
            auto filled = PolledFixture { std::nullopt, limits };
            auto const filledScope = RootScope { filled.store };
            auto const filledInvocation = filled.store.openInvocation();
            CHECK(refusalOf(filled.store.newArray(bytesType(filled.store), size, I32 { 0 })) == refusal);
        }
}

TEST_CASE("ApiAggregates.arrayBytesPastTheHeapPollNothing")
{
    // An array larger than the heap's whole limit is refused by its size, ahead of the allocation and its
    // poll.
    auto fixture = PolledFixture { std::nullopt, isoline::api::StoreLimits { .maxGcHeapBytes = 1 << 20 } };
    auto& store = fixture.store;
    auto const scope = RootScope { store };
    auto const type = bytesType(store);
    auto const invocation = store.openInvocation();
    CHECK(refusalOf(store.newArrayFromBytes(type, patterned(1 << 20))) == RefError::LimitExceeded);
    CHECK(fixture.polls.count(PollSite::Allocation) == 0);
}

TEST_CASE("ApiAggregates.arrayBytesStoppedByAnInterrupt")
{
    // Interrupted at the poll before its second granule, a copy is refused, its first granule copied; and an
    // allocation of an interrupted store makes nothing.
    auto const secondGranule = PollTrigger { .site = PollSite::HostBulk, .ordinal = 2 };
    auto const source = patterned(ThreeGranules);
    {
        auto fixture = PolledFixture { secondGranule };
        auto& store = fixture.store;
        auto const scope = RootScope { store };
        auto const type = bytesType(store);
        auto const array = store.newArrayFromBytes(type, source).value();
        auto buffer = std::vector<std::byte>(ThreeGranules);
        auto const invocation = store.openInvocation();
        CHECK(refusalOf(store.arrayReadBytes(array, 0, buffer)) == RefError::LimitExceeded);
        checkStoppedAfterOneGranule(buffer, source);
        auto const& heap = isoline::api::testing::runtimeOf(store).heap();
        auto const used = heap.usedBytes();
        CHECK(used > source.size());
        CHECK(refusalOf(store.newArrayFromBytes(type, source)) == RefError::LimitExceeded);
        CHECK(heap.usedBytes() == used);
    }
    auto fixture = PolledFixture { secondGranule };
    auto& store = fixture.store;
    auto const scope = RootScope { store };
    auto const array =
        store.newArrayFromBytes(bytesType(store), std::vector<std::byte>(ThreeGranules)).value();
    {
        auto const invocation = store.openInvocation();
        CHECK(refusalOf(store.arrayWriteBytes(array, 0, source)) == RefError::LimitExceeded);
    }
    checkStoppedAfterOneGranule(bytesOf(store, array, ThreeGranules), source);
}

TEST_CASE("ApiAggregates.arrayBytesStoppedByTheStepBudget")
{
    // A step per granule: a budget of one step stops the copy before its second.
    auto fixture = PolledFixture { std::nullopt, isoline::api::StoreLimits { .maxSteps = 1 } };
    auto& store = fixture.store;
    auto const scope = RootScope { store };
    auto const source = patterned(ThreeGranules);
    auto const array = store.newArrayFromBytes(bytesType(store), source).value();
    auto buffer = std::vector<std::byte>(ThreeGranules);
    auto const invocation = store.openInvocation();
    CHECK(refusalOf(store.arrayReadBytes(array, 0, buffer)) == RefError::LimitExceeded);
    checkStoppedAfterOneGranule(buffer, source);
}

TEST_CASE("ApiAggregates.arrayBytesCompleteAPausedCollection")
{
    // D7: each of the three completes an interrupted collection first, unpolled, and then does its work.
    using Access = bool (*)(Store&, ArrayTypeHandle const&, Ref const&);
    auto const accesses = std::array<Access, 3> {
        [](Store& store, ArrayTypeHandle const&, Ref const& array) {
            return bytesOf(store, array, 5) == patterned(5);
        },
        [](Store& store, ArrayTypeHandle const&, Ref const& array) {
            return store.arrayWriteBytes(array, 0, patterned(5)).has_value();
        },
        [](Store& store, ArrayTypeHandle const& type, Ref const&) {
            return store.newArrayFromBytes(type, patterned(5)).has_value();
        },
    };
    for (auto const access: accesses)
    {
        auto fixture = GcFixture {};
        auto& store = *fixture.store;
        auto const& runtime = isoline::api::testing::runtimeOf(store);
        auto const scope = RootScope { store };
        auto const type = bytesType(store);
        auto const array = store.newArrayFromBytes(type, patterned(5)).value();
        auto const owned = pauseCollectionOver(fixture, 12);
        store.interrupter()->interrupt();
        {
            auto const invocation = store.openInvocation();
            REQUIRE_FALSE(store.collect().has_value());
        }
        REQUIRE(runtime.isCollectionPaused());
        auto const before = runtime.completedCollections();
        CHECK(access(store, type, array));
        CHECK_FALSE(runtime.isCollectionPaused());
        CHECK(runtime.completedCollections() == before + 1);
        CHECK(bytesOf(store, array, 5) == patterned(5));
    }
}
