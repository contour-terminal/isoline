// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/TypeCanon.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/garbagecollection/testing/StressCollector.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/RecordingVirtualMemory.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/GcHeapView.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/PollGate.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/DispatchRows.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/runtime/testing/ProvidedMemory.hpp>
#include <isoline/runtime/testing/TableElements.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::binary::AddressType;
using isoline::binary::ExternKind;
using isoline::binary::FuncRef;
using isoline::binary::FuncType;
using isoline::binary::GlobalType;
using isoline::binary::Limits;
using isoline::binary::MemoryType;
using isoline::binary::Mutability;
using isoline::binary::TableType;
using isoline::binary::testing::ModuleBuilder;
using isoline::runtime::AllocationError;
using isoline::runtime::AllocationFailure;
using isoline::runtime::BudgetState;
using isoline::runtime::DispatchEntry;
using isoline::runtime::DispatchRows;
using isoline::runtime::FuncAddr;
using isoline::runtime::FunctionDispatch;
using isoline::runtime::GrowthRecord;
using isoline::runtime::HeapMemoryAllocator;
using isoline::runtime::I32;
using isoline::runtime::IMemoryAllocator;
using isoline::runtime::InstanceDemand;
using isoline::runtime::InstantiationError;
using isoline::runtime::InvocationScope;
using isoline::runtime::Limit;
using isoline::runtime::LimitExceeded;
using isoline::runtime::MemoryLayout;
using isoline::runtime::PollSite;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Refusal;
using isoline::runtime::RefusalScope;
using isoline::runtime::SharedInvocationScope;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::StoreRecords;
using isoline::runtime::StoreServices;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;
using isoline::runtime::testing::GrowDecision;
using isoline::runtime::testing::keptDispatchRows;
using isoline::runtime::testing::ProvidedMemoryAllocator;
using isoline::runtime::testing::ProvidedReach;
using isoline::runtime::testing::ReallocatingMemoryAllocator;

namespace
{

/// A host function that does nothing.
constexpr auto NoHost =
    [](isoline::runtime::HostContext&,
       std::span<isoline::runtime::Value const>,
       std::span<isoline::runtime::Value>) noexcept -> std::expected<void, isoline::runtime::Abrupt> {
    return {};
};

/// The default page size, 64 KiB.
constexpr auto PageSize = isoline::binary::pageSize(MemoryType {});

/// Limits of at least @p min, unbounded, of i32 addresses.
Limits atLeast(uint64_t min)
{
    return Limits { .min = min, .max = std::nullopt, .addressType = AddressType::I32 };
}

/// The null funcref, which a new table's slots hold.
constexpr auto NullFunction = Ref { .kind = RefKind::Null, .heap = FuncRef.heap, .address = 0 };

/// A store of given limits, and an interpreter to instantiate modules in it.
class LimitedStore
{
  public:
    /// @param limits The store's limits.
    /// @param allocator Allocates its memories; must outlive this.
    LimitedStore(StoreLimits limits, IMemoryAllocator& allocator):
        _store { limits, StoreServices { .allocator = allocator } }
    {
    }

    /// @param limits The store's limits; its memories are allocated on the heap.
    explicit LimitedStore(StoreLimits limits): LimitedStore { limits, _heap } {}

    /// @param limits The store's limits; its memories are allocated on the heap.
    /// @param rows The store's dispatch rows: none, or reserved for limits.maxFunctionInstances functions.
    LimitedStore(StoreLimits limits, std::optional<isoline::runtime::DispatchRowTable> rows):
        _store { limits, StoreServices { .allocator = _heap, .dispatchRows = std::move(rows) } }
    {
    }

    /// Decodes, validates and instantiates @p builder's module, which must be valid.
    /// @param builder The module.
    /// @param imports What its imports bind to.
    /// @return The instance's address, or why instantiation failed.
    std::expected<uint32_t, InstantiationError> instantiate(
        ModuleBuilder const& builder, std::vector<isoline::runtime::ExternValue> const& imports = {})
    {
        auto validated = isoline::validate::ValidatedModule::load(
            builder.build(), isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
        REQUIRE(validated.has_value());
        return isoline::runtime::instantiate(_store, _interpreter, std::move(*validated), imports);
    }

    [[nodiscard]] Store& store() noexcept { return _store; }

  private:
    HeapMemoryAllocator _heap;
    Store _store;
    isoline::reference::ReferenceInterpreter _interpreter;
};

/// A module of @p count memories of @p pages pages each.
ModuleBuilder moduleWithMemories(uint32_t count, uint64_t pages)
{
    auto builder = ModuleBuilder {};
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
        builder.memory(atLeast(pages));
    return builder;
}

/// A module of one funcref table of @p elements elements for each of @p tables.
ModuleBuilder moduleWithTables(std::vector<uint64_t> const& tables)
{
    auto builder = ModuleBuilder {};
    for (auto const elements: tables)
        builder.table(TableType { .element = FuncRef, .limits = atLeast(elements) });
    return builder;
}

/// The LimitExceeded an instantiation failed with, which it must have.
LimitExceeded limitOf(std::expected<uint32_t, InstantiationError> const& result)
{
    REQUIRE_FALSE(result.has_value());
    REQUIRE(std::holds_alternative<LimitExceeded>(result.error()));
    return std::get<LimitExceeded>(result.error());
}

} // namespace

TEST_CASE("Store.constAccessors")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const one = Limits { .min = 1, .max = std::nullopt, .addressType = AddressType::I32 };
    auto const function =
        store.addHostFunction(FuncType {}, isoline::runtime::makeHostFunction(NoHost)).value();
    auto const table = store.addTable(TableType { .element = FuncRef, .limits = one },
                                      Ref { .kind = RefKind::Null, .heap = FuncRef.heap, .address = 0 });
    auto const memory = store.addMemory(MemoryType { .limits = one });
    auto const global = store.addGlobal(
        GlobalType { .type = isoline::binary::I32, .mutability = Mutability::Const }, I32 { .bits = 7 });
    REQUIRE(table.has_value());
    REQUIRE(memory.has_value());

    // A const store answers through the const overloads, with the same instances.
    auto const& view = static_cast<Store const&>(store);
    CHECK(view.function(function).isHost());
    CHECK(isoline::runtime::testing::elementsOf(view.table(*table)).size() == 1);
    CHECK(view.memory(*memory).bytes().size() == PageSize);
    CHECK(view.global(global).value() == Value { I32 { .bits = 7 } });
    CHECK(&view.global(global) == &store.global(global));
}

TEST_CASE("Store.addressTypesBoundGrowth", "[memory]")
{
    // A guest can name sizes no host can hold; the store refuses them without allocating.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const at64 = Limits { .min = 1, .max = std::nullopt, .addressType = AddressType::I64 };
    auto const memory = store.addMemory(MemoryType { .limits = at64 });
    auto const table = store.addTable(TableType { .element = FuncRef, .limits = at64 },
                                      Ref { .kind = RefKind::Null, .heap = FuncRef.heap, .address = 0 });
    REQUIRE(memory.has_value());
    REQUIRE(table.has_value());
    // Past 2^48 pages, the memory64 reach; past the store's 4 GiB of memory; past 2^64 - 1 slots, and
    // past what a byte count of slots can express.
    CHECK(store.growMemory(*memory, uint64_t { 1 } << 48) == std::unexpected { Refusal::TypeMaximum });
    CHECK(store.growMemory(*memory, uint64_t { 1 } << 20) == std::unexpected { Refusal::Limit });
    CHECK(store.growTable(*table, ~uint64_t { 0 }, Ref {}) == std::unexpected { Refusal::TypeMaximum });
    CHECK(store.growTable(*table, uint64_t { 1 } << 62, Ref {}) == std::unexpected { Refusal::TypeMaximum });
    CHECK(store.memory(*memory).bytes().size() == PageSize);
    CHECK(isoline::runtime::testing::elementsOf(store.table(*table)).size() == 1);
    // What the store grants, it grows by.
    CHECK(store.growMemory(*memory, 1) == 1U);
    CHECK(store.growTable(*table, 1, Ref {}) == 1U);
}

TEST_CASE("Store.byteGranularMemory", "[memory]")
{
    // A memory of 1-byte pages holds as many bytes as pages, and grows by bytes.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const memory =
        store.addMemory(MemoryType { .limits = Limits { .min = 3, .max = std::nullopt }, .pageSizeLog2 = 0 });
    REQUIRE(memory.has_value());
    CHECK(store.memory(*memory).bytes().size() == 3);
    CHECK(store.growMemory(*memory, 1) == 3U);
    CHECK(store.memory(*memory).bytes().size() == 4);
    // An i32 memory of 1-byte pages reaches 2^32 - 1 bytes, not 2^32.
    CHECK(store.growMemory(*memory, 0xFFFF'FFFC) == std::unexpected { Refusal::TypeMaximum });
    // With i64 addresses it reaches 2^64 - 1 pages, which no product overflows to grant: the store
    // still refuses what is past its 4 GiB.
    auto const wide = store.addMemory(
        MemoryType { .limits = Limits { .min = 0, .max = std::nullopt, .addressType = AddressType::I64 },
                     .pageSizeLog2 = 0 });
    REQUIRE(wide.has_value());
    CHECK(store.growMemory(*wide, ~uint64_t { 0 }) == std::unexpected { Refusal::Limit });
    CHECK(store.growMemory(*wide, (uint64_t { 1 } << 32) + 1) == std::unexpected { Refusal::Limit });
    CHECK(store.growMemory(*wide, 16) == 0U);
    CHECK(store.memory(*wide).bytes().size() == 16);
}

TEST_CASE("Store.internTypeHashConses")
{
    using isoline::binary::concreteRef;
    using isoline::binary::Nullable;
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const takesI32 = store.internType(FuncType { .params = { isoline::binary::I32 }, .results = {} });
    auto const returnsI32 = store.internType(FuncType { .params = {}, .results = { isoline::binary::I32 } });
    CHECK(store.internType(FuncType { .params = { isoline::binary::I32 }, .results = {} }) == takesI32);
    CHECK(returnsI32 != takesI32);
    // A type naming another names it by its TypeId, so two such types are equal when the ids are.
    auto const takesRef =
        store.internType(FuncType { .params = { concreteRef(takesI32, Nullable::No) }, .results = {} });
    CHECK(store.internType(FuncType { .params = { concreteRef(takesI32, Nullable::No) }, .results = {} })
          == takesRef);
    CHECK(store.internType(FuncType { .params = { concreteRef(returnsI32, Nullable::No) }, .results = {} })
          != takesRef);
    CHECK(store.internType(FuncType { .params = { concreteRef(takesI32, Nullable::Yes) }, .results = {} })
          != takesRef);
    // Functions intern their types.
    auto const host = store
                          .addHostFunction(FuncType { .params = { isoline::binary::I32 }, .results = {} },
                                           isoline::runtime::makeHostFunction(NoHost))
                          .value();
    CHECK(store.function(host).typeId == takesI32);
    auto const defined = store.addModuleFunction(returnsI32, 0, 0);
    CHECK(store.function(defined).typeId == returnsI32);
    // Element by element: GCC 16 at -O3 reads a whole FuncType comparison's empty vector as a potential
    // null dereference (-Wnull-dereference).
    auto const& hostType = store.functionType(host);
    REQUIRE(hostType.params.size() == 1);
    CHECK(hostType.params.front() == isoline::binary::I32);
    CHECK(hostType.results.empty());
}

TEST_CASE("Store.findTypeDoesNotIntern")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const takesI32 = FuncType { .params = { isoline::binary::I32 }, .results = {} };
    CHECK(store.typeCount() == 0);
    CHECK(store.findType(takesI32) == std::nullopt);
    CHECK(store.typeCount() == 0);
    // A new type gets the next TypeId, typeCount() before it, and is found from then on.
    auto const id = store.internType(takesI32);
    CHECK(id == 0);
    CHECK(store.typeCount() == 1);
    CHECK(store.findType(takesI32) == id);
    CHECK(store.internType(FuncType {}) == 1);
    CHECK(store.internType(takesI32) == id);
    CHECK(store.typeCount() == 2);
}

TEST_CASE("Store.typeContextSeesPendingTypesByIdentityOnly")
{
    // Past the interned types, the TypeIds an instantiation hands out first name the pending kinds; a pending
    // type is a subtype of itself only, as its declared supertypes are not known yet.
    using isoline::binary::CompositeKind;
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const interned = store.internType(FuncType {});
    auto const pending = std::array { CompositeKind::Struct, CompositeKind::Array };
    auto const context = isoline::runtime::StoreTypeContext { store, pending };
    auto const first = store.typeCount();
    CHECK(context.compositeKind(interned) == CompositeKind::Func);
    CHECK(context.compositeKind(first) == CompositeKind::Struct);
    CHECK(context.compositeKind(first + 1) == CompositeKind::Array);
    CHECK(context.isConcreteSubtype(interned, interned));
    CHECK(context.isConcreteSubtype(first, first));
    CHECK_FALSE(context.isConcreteSubtype(first + 1, first));
    CHECK_FALSE(context.isConcreteSubtype(first, interned));
}

TEST_CASE("Store.typeRoundTrip")
{
    using isoline::binary::concreteRef;
    using isoline::binary::Nullable;
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const empty = FuncType {};
    auto const wide =
        FuncType { .params = { isoline::binary::I64, FuncRef }, .results = { isoline::binary::F32 } };
    auto const emptyId = store.internType(empty);
    auto const wideId = store.internType(wide);
    auto const typed = FuncType { .params = { concreteRef(wideId, Nullable::Yes) }, .results = {} };
    auto const typedId = store.internType(typed);
    CHECK(store.type(emptyId) == empty);
    CHECK(store.type(wideId) == wide);
    CHECK(store.type(typedId) == typed);
    // A reference stays valid as the store interns more.
    auto const& kept = store.type(wideId);
    for (auto const count: std::views::iota(uint32_t { 0 }, uint32_t { 100 }))
        std::ignore =
            store.internType(FuncType { .params = std::vector(count, isoline::binary::I32), .results = {} });
    CHECK(kept == wide);
}

TEST_CASE("Store.tagsAreDistinct")
{
    // Every tag added is a tag of its own, whatever its type; equal types share their TypeId.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const type = FuncType { .params = { isoline::binary::I32 }, .results = {} };
    auto const first = store.addTag(store.internType(type)).value();
    auto const second = store.addTag(store.internType(type)).value();
    CHECK(first != second);
    CHECK(store.tag(first).typeId == store.tag(second).typeId);
    CHECK(store.findType(type) == store.tag(first).typeId);
}

TEST_CASE("Store.tagNamesItsTypeOnly")
{
    // A tag holds its TypeId and nothing else: its payload's types are read through the store, so a
    // tag of a wide type costs no more than one of an empty type.
    static_assert(sizeof(isoline::runtime::TagInstance) == sizeof(isoline::runtime::TypeId));
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const wide = FuncType { .params = std::vector(1000, isoline::binary::I32), .results = {} };
    auto const tag = store.addTag(store.internType(wide)).value();
    CHECK(store.type(store.tag(tag).typeId) == wide);
    CHECK(store.addException(tag, std::vector<Value>(1000, I32 { .bits = 1 })).has_value());
}

namespace
{

/// An exnref to the exception at @p address.
Ref exnRef(isoline::runtime::ExnAddr address)
{
    return Ref { .kind = RefKind::Exn, .heap = isoline::binary::ExnRef.heap, .address = address };
}

/// Roots of the values it holds, as an executor's stacks are.
class HeldRoots final: public isoline::garbagecollection::IRootSource
{
  public:
    /// @param held The values it keeps.
    explicit HeldRoots(std::vector<Value> held): _held { std::move(held) } {}

    /// @param held The values it visits.
    /// @param opaque How many more it keeps of a type that holds no reference, which it only counts.
    HeldRoots(std::vector<Value> held, uint64_t opaque): _held { std::move(held) }, _opaque { opaque } {}

    [[nodiscard]] isoline::garbagecollection::RootWalk visitRoots(
        isoline::garbagecollection::RootVisitor& visitor) override
    {
        if (visitor.visitCells(isoline::garbagecollection::RootEncoding::ValueCell, std::span { _held })
            == isoline::garbagecollection::RootWalk::Stop)
            return isoline::garbagecollection::RootWalk::Stop;
        return visitor.visitOpaque(_opaque);
    }

  private:
    std::vector<Value> _held;
    uint64_t _opaque = 0;
};

/// A store of 16 exceptions and a tag of one i32 param.
struct ExceptionArena
{
    ExceptionArena():
        store { StoreLimits { .maxExceptions = 16 }, StoreServices { .allocator = allocator } },
        tag { store.addTag(store.internType(FuncType { .params = { isoline::binary::I32 }, .results = {} }))
                  .value() }
    {
    }

    /// Allocates @p rounds exceptions, each dropped at once; every allocation must succeed.
    void dropRounds(int rounds)
    {
        for ([[maybe_unused]] auto const round: std::views::iota(0, rounds))
            REQUIRE(store.addException(tag, { I32 { .bits = 7 } }).has_value());
    }

    HeapMemoryAllocator allocator;
    Store store;
    isoline::runtime::TagAddr tag;
};

} // namespace

TEST_CASE("Store.exceptionLimits")
{
    using isoline::runtime::TrapCode;
    auto allocator = HeapMemoryAllocator {};
    auto const payload = [](std::size_t count) {
        return std::vector<Value>(count, I32 { .bits = 7 });
    };

    SECTION("the number of exceptions")
    {
        auto store = Store { StoreLimits { .maxExceptions = 2 }, StoreServices { .allocator = allocator } };
        auto const tag = store.addTag(store.internType(FuncType {})).value();
        // Escaped, so that the sweep a full arena takes reclaims neither.
        auto const first = store.addException(tag, {});
        REQUIRE(first.has_value());
        store.markEscaped(exnRef(*first));
        auto const second = store.addException(tag, {});
        REQUIRE(second.has_value());
        store.markEscaped(exnRef(*second));
        auto const third = store.addException(tag, {});
        REQUIRE_FALSE(third.has_value());
        CHECK(third.error() == Trap { TrapCode::ExceptionLimitExceeded });
        CHECK(isoline::runtime::specMessage(third.error()) == "exception limit exceeded");
        CHECK(store.exception(*first).tag == tag);
    }

    SECTION("the values of their payloads")
    {
        auto store =
            Store { StoreLimits { .maxExceptionValues = 3 }, StoreServices { .allocator = allocator } };
        using isoline::binary::I32;
        auto const none = store.addTag(store.internType(FuncType {})).value();
        auto const one =
            store.addTag(store.internType(FuncType { .params = { I32 }, .results = {} })).value();
        auto const two =
            store.addTag(store.internType(FuncType { .params = { I32, I32 }, .results = {} })).value();
        // Each escaped, so that no sweep reclaims it.
        auto const add = [&](isoline::runtime::TagAddr tag, std::size_t count) {
            auto const added = store.addException(tag, payload(count));
            if (added)
                store.markEscaped(exnRef(*added));
            return added;
        };
        auto const first = add(two, 2);
        REQUIRE(first.has_value());
        CHECK(store.exception(*first).payload == payload(2));
        CHECK(add(two, 2).error() == Trap { TrapCode::ExceptionLimitExceeded });
        CHECK(add(one, 1).has_value());
        CHECK(add(none, 0).has_value());
        CHECK_FALSE(add(one, 1).has_value());
    }
}

TEST_CASE("Store.escapedExceptionsAreKept")
{
    // An escaped exception survives the sweeps of 20 rounds of drops in a store of 16, its payload
    // intact; the dropped ones are reclaimed, so the arena never traps.
    auto arena = ExceptionArena {};
    auto& store = arena.store;
    auto const kept = store.addException(arena.tag, { I32 { .bits = 42 } }).value();
    store.markEscaped(exnRef(kept));
    arena.dropRounds(20);
    CHECK(store.isLiveException(kept));
    CHECK(store.exception(kept).payload == std::vector<Value> { I32 { .bits = 42 } });
    CHECK(store.liveExceptions() <= 16);
    CHECK(store.used(Limit::Exceptions) == store.liveExceptions());
    // Marking anything but a live exnref changes nothing.
    store.markEscaped(I32 { .bits = 1 });
    store.markEscaped(exnRef(1'000));
}

TEST_CASE("Store.collectionKeepsItsRoots")
{
    // What a registered root, a table, a global, an element segment or an escaped exception's payload
    // refers to survives 20 rounds of drops; what nothing refers to is reclaimed and its address
    // reused, lowest first.
    auto arena = ExceptionArena {};
    auto& store = arena.store;
    auto const exnTag =
        store.addTag(store.internType(FuncType { .params = { isoline::binary::ExnRef }, .results = {} }))
            .value();
    auto const rooted = store.addException(arena.tag, { I32 { .bits = 1 } }).value();
    auto const tabled = store.addException(arena.tag, { I32 { .bits = 2 } }).value();
    auto const globaled = store.addException(arena.tag, { I32 { .bits = 3 } }).value();
    auto const inPayload = store.addException(arena.tag, { I32 { .bits = 4 } }).value();
    auto const carrier = store.addException(exnTag, { exnRef(inPayload) }).value();
    store.markEscaped(exnRef(carrier));
    auto const table = store.addTable(TableType { .element = isoline::binary::ExnRef, .limits = atLeast(1) },
                                      exnRef(tabled));
    REQUIRE(table.has_value());
    std::ignore = store.addGlobal(
        GlobalType { .type = isoline::binary::ExnRef, .mutability = Mutability::Var }, exnRef(globaled));
    auto const segmented = store.addException(arena.tag, { I32 { .bits = 5 } }).value();
    auto segments = isoline::runtime::ModuleInstance {};
    segments.elements = { std::nullopt, std::vector { exnRef(segmented) } };
    std::ignore = store.addModuleInstance(std::move(segments));
    auto roots = HeldRoots { { exnRef(rooted), I32 { .bits = 9 }, exnRef(rooted) } }; // twice: reached once
    auto none = HeldRoots { {} };
    auto newestNone = HeldRoots { {} };
    // Three registrations, the rooted one in the middle of the store's list, which ends first.
    using isoline::garbagecollection::RootSourceRegistration;
    auto oldest = std::optional<RootSourceRegistration> {};
    oldest.emplace(store.rootSources(), none);
    auto middle = std::optional<RootSourceRegistration> {};
    middle.emplace(store.rootSources(), roots);
    auto const newest = RootSourceRegistration { store.rootSources(), newestNone };
    arena.dropRounds(20);
    for (auto const& [address, bits]: std::to_array<std::pair<isoline::runtime::ExnAddr, uint32_t>>(
             { { rooted, 1 }, { tabled, 2 }, { globaled, 3 }, { inPayload, 4 }, { segmented, 5 } }))
    {
        CAPTURE(address);
        REQUIRE(store.isLiveException(address));
        CHECK(store.exception(address).payload == std::vector<Value> { I32 { .bits = bits } });
    }
    middle.reset();
    oldest.reset();
    // Unregistered, the root no longer keeps its exception: the next full arena reclaims it, and the
    // lowest address, its own, goes to the next exception.
    arena.dropRounds(16);
    REQUIRE(store.isLiveException(rooted));
    CHECK(store.exception(rooted).payload == std::vector<Value> { I32 { .bits = 7 } });
    CHECK(store.exception(carrier).payload == std::vector<Value> { exnRef(inPayload) });
}

namespace
{

/// A store of 2 exceptions whose collection does 3 × CollectionPollItems + 1 units of work: the slots of a
/// null exnref table, then nothing more, the 2 exceptions being reached by nothing.
struct MeteredCollection
{
    /// The polls the collection takes: before units 4096, 8192 and 12'288, never before the first.
    static constexpr auto Polls = uint64_t { 3 };

    /// @param trigger Where its poll counter triggers; none when nullopt.
    /// @param collector The store's collector.
    explicit MeteredCollection(std::optional<isoline::runtime::testing::PollTrigger> trigger = {},
                               isoline::garbagecollection::CollectorKind collector =
                                   isoline::garbagecollection::CollectorKind::Copying):
        counter { trigger },
        store { StoreLimits { .maxExceptions = 2, .maxSteps = 1 },
                StoreServices {
                    .allocator = allocator,
                    .pollObserver = &counter,
                    .collector =
                        isoline::garbagecollection::CollectorTable[std::to_underlying(collector)].factory } },
        tag { store.addTag(store.internType(FuncType {})).value() }
    {
        auto const nullExn =
            Ref { .kind = RefKind::Null, .heap = isoline::binary::ExnRef.heap, .address = 0 };
        REQUIRE(store
                    .addTable(TableType { .element = isoline::binary::ExnRef,
                                          .limits = atLeast(
                                              (3 * isoline::garbagecollection::CollectionPollItems) + 1) },
                              nullExn)
                    .has_value());
        REQUIRE(store.addException(tag, {}).has_value());
        REQUIRE(store.addException(tag, {}).has_value());
    }

    HeapMemoryAllocator allocator;
    isoline::runtime::testing::PollCounter counter;
    Store store;
    isoline::runtime::TagAddr tag;
};

/// The rows of every collector a store can be given.
auto const& everyCollector()
{
    return isoline::garbagecollection::CollectorTable;
}

} // namespace

TEST_CASE("Store.collectionChargesNoSteps")
{
    // 12'289 units: a poll before every 4096 of them past the first, none charging a step, so a budget of
    // one step, spent before the collection, stops nothing (controller ruling, 2026-12-04).
    auto metered = MeteredCollection {};
    auto& store = metered.store;
    auto const invocation = InvocationScope { store };
    REQUIRE(store.poll(PollSite::FunctionEntry).has_value());
    REQUIRE(store.used(Limit::Steps) == 1);
    REQUIRE(store.addException(metered.tag, {}).has_value());
    CHECK(metered.counter.count(PollSite::Collection) == MeteredCollection::Polls);
    CHECK(store.used(Limit::Steps) == 1);
    CHECK(store.liveExceptions() == 1);
    CHECK(store.completedCollections() == 1);
}

TEST_CASE("Store.collectionCountsRootsAsItReadsThem")
{
    // A source may count the values of a type that holds no reference instead of visiting them: the
    // collection takes the polls reading them would.
    auto const pollsOf = [](HeldRoots roots) {
        auto counter = isoline::runtime::testing::PollCounter { std::nullopt };
        auto allocator = HeapMemoryAllocator {};
        auto store = Store { StoreLimits { .maxExceptions = 2 },
                             StoreServices { .allocator = allocator, .pollObserver = &counter } };
        auto const tag = store.addTag(store.internType(FuncType {})).value();
        auto const invocation = InvocationScope { store };
        auto const registration =
            isoline::garbagecollection::RootSourceRegistration { store.rootSources(), roots };
        REQUIRE(store.addException(tag, {}).has_value());
        REQUIRE(store.addException(tag, {}).has_value());
        REQUIRE(store.addException(tag, {}).has_value());
        return counter.count(PollSite::Collection);
    };
    constexpr auto Granule = isoline::garbagecollection::CollectionPollItems;
    for (auto const& [handed, counted]:
         std::to_array<std::pair<uint64_t, uint64_t>>({ { 0, 0 },
                                                        { 0, 1 },
                                                        { 1, Granule - 1 },
                                                        { 1, Granule },
                                                        { 3, 2 * Granule },
                                                        { Granule, Granule + 7 } }))
    {
        INFO(handed << " handed out, " << counted << " counted");
        auto const values = [](uint64_t count) {
            return std::vector<Value>(count, I32 { .bits = 1 });
        };
        auto const read = pollsOf(HeldRoots { values(handed + counted) });
        CHECK(pollsOf(HeldRoots { values(handed), counted }) == read);
        // A poll before every CollectionPollItems of the roots, never before the first.
        auto const units = handed + counted;
        CHECK(read == (units == 0 ? 0 : (units - 1) / Granule));
    }
}

TEST_CASE("Store.interruptStopsACollectionWithinCountedRoots")
{
    // The polls of counted roots are polls as every other: an interrupt observed at the second, which falls
    // within them, stops the collection there, and the allocation reports Interrupted with nothing
    // reclaimed. The copying collector pauses; completed, it reclaims both exceptions.
    auto counter = isoline::runtime::testing::PollCounter { isoline::runtime::testing::PollTrigger {
        .site = PollSite::Collection, .ordinal = 2 } };
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxExceptions = 2 },
                         StoreServices { .allocator = allocator, .pollObserver = &counter } };
    counter.interruptAtTrigger(store.interrupter());
    auto const tag = store.addTag(store.internType(FuncType {})).value();
    auto roots = HeldRoots { {}, 3 * isoline::garbagecollection::CollectionPollItems };
    {
        auto const invocation = InvocationScope { store };
        auto const registration =
            isoline::garbagecollection::RootSourceRegistration { store.rootSources(), roots };
        REQUIRE(store.addException(tag, {}).has_value());
        REQUIRE(store.addException(tag, {}).has_value());
        auto const added = store.addException(tag, {});
        REQUIRE_FALSE(added.has_value());
        CHECK(added.error() == Trap { TrapCode::Interrupted });
        CHECK(counter.count(PollSite::Collection) == 2);
        CHECK(store.liveExceptions() == 2);
        CHECK(store.isCollectionPaused());
        // A stopped collection has not completed.
        CHECK(store.completedCollections() == 0);
    }
    REQUIRE(store.completePausedCollection(isoline::garbagecollection::PollMode::None).has_value());
    CHECK_FALSE(store.isCollectionPaused());
    CHECK(store.liveExceptions() == 0);
    // Resumed to its end, it counts once; with none paused, completing counts nothing more.
    CHECK(store.completedCollections() == 1);
    REQUIRE(store.completePausedCollection(isoline::garbagecollection::PollMode::None).has_value());
    CHECK(store.completedCollections() == 1);
}

TEST_CASE("Store.interruptStopsACollectionWithinOneGranule")
{
    // Raised at the second poll, which observes it: under every collector, the collection stops there,
    // reclaims nothing, and the allocation reports Interrupted.
    for (auto const& row: everyCollector())
    {
        CAPTURE(row.name);
        auto metered = MeteredCollection {
            isoline::runtime::testing::PollTrigger { .site = PollSite::Collection, .ordinal = 2 }, row.kind
        };
        auto& store = metered.store;
        metered.counter.interruptAtTrigger(store.interrupter());
        auto const invocation = InvocationScope { store };
        auto const added = store.addException(metered.tag, {});
        REQUIRE_FALSE(added.has_value());
        CHECK(added.error() == Trap { TrapCode::Interrupted });
        CHECK(metered.counter.count(PollSite::Collection) == 2);
        CHECK(metered.counter.pollsAfterTrigger() == 0);
        CHECK(store.liveExceptions() == 2);
        CHECK(store.isLiveException(0));
        CHECK(store.isLiveException(1));
        // The copying collector pauses (D7); the null collector abandons, as P3's sweep did.
        CHECK(store.isCollectionPaused() == (row.kind == isoline::garbagecollection::CollectorKind::Copying));
        CHECK(store.completedCollections() == 0);
    }
}

TEST_CASE("Store.stoppedCollectionLeavesTheStoreUsable")
{
    // An interrupt stops the collection at its second poll: nothing is reclaimed. The next entry completes
    // it (here as a host accessor does, unpolled, the interrupt being sticky), and the allocation takes the
    // lowest address it reclaimed, charging no step.
    auto metered = MeteredCollection { isoline::runtime::testing::PollTrigger { .site = PollSite::Collection,
                                                                                .ordinal = 2 } };
    auto& store = metered.store;
    metered.counter.interruptAtTrigger(store.interrupter());
    {
        auto const invocation = InvocationScope { store };
        auto const added = store.addException(metered.tag, {});
        REQUIRE_FALSE(added.has_value());
        CHECK(added.error() == Trap { TrapCode::Interrupted });
        CHECK(store.liveExceptions() == 2);
    }
    REQUIRE(store.isCollectionPaused());
    REQUIRE(store.completePausedCollection(isoline::garbagecollection::PollMode::None).has_value());
    CHECK(store.liveExceptions() == 0);
    auto const invocation = InvocationScope { store };
    auto const added = store.addException(metered.tag, {});
    REQUIRE(added.has_value());
    CHECK(*added == 0);
    CHECK(store.used(Limit::Steps) == 0);
    CHECK(store.liveExceptions() == 1);
    CHECK_FALSE(store.isLiveException(1));
}

TEST_CASE("Store.collectionStoppedWhileTracingReclaimsNothing")
{
    // An escaped exception of 5000 values in a store of 2: the third allocation's collection reaches it,
    // then traces those values; its first poll, before unit 4096, comes while tracing and sees an
    // interrupt. Nothing is reclaimed, the unescaped exception included, under every collector.
    for (auto const& row: everyCollector())
    {
        CAPTURE(row.name);
        auto counter = isoline::runtime::testing::PollCounter { isoline::runtime::testing::PollTrigger {
            .site = PollSite::Collection, .ordinal = 1 } };
        auto allocator = HeapMemoryAllocator {};
        auto store = Store {
            StoreLimits { .maxExceptions = 2 },
            StoreServices { .allocator = allocator, .pollObserver = &counter, .collector = row.factory }
        };
        counter.interruptAtTrigger(store.interrupter());
        auto const wide = store
                              .addTag(store.internType(FuncType {
                                  .params = std::vector(5000, isoline::binary::I32), .results = {} }))
                              .value();
        auto const empty = store.addTag(store.internType(FuncType {})).value();
        auto const escaped = store.addException(wide, std::vector<Value>(5000, I32 { .bits = 3 })).value();
        store.markEscaped(exnRef(escaped));
        auto const dropped = store.addException(empty, {}).value();
        {
            auto const invocation = InvocationScope { store };
            auto const added = store.addException(empty, {});
            REQUIRE_FALSE(added.has_value());
            CHECK(added.error() == Trap { TrapCode::Interrupted });
            CHECK(counter.count(PollSite::Collection) == 1);
            CHECK(store.liveExceptions() == 2);
            CHECK(store.isLiveException(dropped));
            CHECK(store.exception(escaped).payload.size() == 5000);
        }
        // Completed, the paused one reclaims the dropped exception and keeps the escaped one.
        REQUIRE(store.completePausedCollection(isoline::garbagecollection::PollMode::None).has_value());
        if (row.kind == isoline::garbagecollection::CollectorKind::Copying)
            CHECK_FALSE(store.isLiveException(dropped));
        CHECK(store.isLiveException(escaped));
    }
}
TEST_CASE("Store.stressCollectsAtEveryThrow")
{
    // A throw is a safepoint (carry (d)): under the stress collector every allocation of an exception first
    // collects, so a dropped one never outlives the next throw, while an escaped one and what its payload
    // refers to survive every one. The plain copying collector waits for the arena to fill.
    auto const liveAfterEachDrop = [](std::unique_ptr<isoline::garbagecollection::ICollector> (
                                       *collector)()) {
        auto allocator = HeapMemoryAllocator {};
        auto store = Store { StoreLimits { .maxExceptions = 16 },
                             StoreServices { .allocator = allocator, .collector = collector } };
        auto const tag =
            store.addTag(store.internType(FuncType { .params = { isoline::binary::ExnRef }, .results = {} }))
                .value();
        auto const nullExn =
            Ref { .kind = RefKind::Null, .heap = isoline::binary::ExnRef.heap, .address = 0 };
        auto const inner = store.addException(tag, { nullExn }).value();
        auto const escaped = store.addException(tag, { exnRef(inner) }).value();
        store.markEscaped(exnRef(escaped));
        auto live = std::vector<std::size_t> {};
        for ([[maybe_unused]] auto const round: std::views::iota(0, 40))
        {
            REQUIRE(store.addException(tag, { nullExn }).has_value());
            live.push_back(store.liveExceptions());
        }
        CHECK(store.isLiveException(inner));
        CHECK(store.exception(escaped).payload == std::vector<Value> { exnRef(inner) });
        return live;
    };
    auto const stressed = liveAfterEachDrop(isoline::garbagecollection::testing::makeStressCollector);
    CHECK(std::ranges::all_of(stressed, [](std::size_t live) { return live == 3; }));
    auto const plain = liveAfterEachDrop(
        isoline::garbagecollection::CollectorTable[std::to_underlying(
                                                       isoline::garbagecollection::CollectorKind::Copying)]
            .factory);
    CHECK(std::ranges::max(plain) == 16);
}

TEST_CASE("Store.sweepPassesOverAFreeSlot")
{
    // A sweep the payloads' cap forces while a slot an earlier sweep freed is still free: it reclaims the
    // unreferenced exception, leaves the free slot as it is, and the allocation takes the lowest address.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxExceptionValues = 2 }, StoreServices { .allocator = allocator } };
    using isoline::binary::I32;
    auto const one = store.addTag(store.internType(FuncType { .params = { I32 }, .results = {} })).value();
    auto const two =
        store.addTag(store.internType(FuncType { .params = { I32, I32 }, .results = {} })).value();
    auto const value = Value { isoline::runtime::I32 { .bits = 7 } };
    REQUIRE(store.addException(one, { value }).value() == 0);
    REQUIRE(store.addException(one, { value }).value() == 1);
    // A third value exceeds the cap: the sweep reclaims both, and slot 1 stays free.
    REQUIRE(store.addException(one, { value }).value() == 0);
    REQUIRE(store.liveExceptions() == 1);
    // Two more exceed it again: the sweep reclaims slot 0 and passes over slot 1.
    auto const added = store.addException(two, { value, value });
    REQUIRE(added.has_value());
    CHECK(*added == 0);
    CHECK(store.liveExceptions() == 1);
    CHECK_FALSE(store.isLiveException(1));
    CHECK(store.exception(*added).payload.size() == 2);
}

TEST_CASE("Store.memoryLimitIsStoreWide")
{
    // 100 memories of one page in a store of 10 pages in all: refused before any is allocated.
    auto limited = LimitedStore { StoreLimits { .maxMemoryBytes = 10 * PageSize } };
    auto& store = limited.store();
    CHECK(limitOf(limited.instantiate(moduleWithMemories(100, 1))) == LimitExceeded { Limit::MemoryBytes });
    CHECK(store.moduleInstanceCount() == 0);
    CHECK(store.memoryCount() == 0);
    // The whole budget is still there.
    CHECK(limited.instantiate(moduleWithMemories(10, 1)).has_value());
    CHECK(store.memoryCount() == 10);
    // And now spent.
    CHECK(limitOf(limited.instantiate(moduleWithMemories(1, 1))) == LimitExceeded { Limit::MemoryBytes });
    CHECK(limited.instantiate(moduleWithMemories(1, 0)).has_value());
}

TEST_CASE("Store.growPastLimitIsRefused", "[memory]")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxMemoryBytes = 2 * PageSize, .maxTableElements = 2 },
                         StoreServices { .allocator = allocator } };
    auto const memory = store.addMemory(MemoryType { .limits = atLeast(1) });
    REQUIRE(memory.has_value());
    CHECK(store.growMemory(*memory, 1) == 1U);
    CHECK(store.growMemory(*memory, 1) == std::unexpected { Refusal::Limit });
    // Past an i32 memory's 2^16 pages: the type's reach, whatever the budget.
    CHECK(store.growMemory(*memory, uint64_t { 1 } << 40) == std::unexpected { Refusal::TypeMaximum });
    CHECK(store.memory(*memory).bytes().size() == 2 * PageSize);

    auto const table = store.addTable(TableType { .element = FuncRef, .limits = atLeast(1) }, NullFunction);
    REQUIRE(table.has_value());
    CHECK(store.growTable(*table, 1, NullFunction) == 1U);
    CHECK(store.growTable(*table, 1, NullFunction) == std::unexpected { Refusal::Limit });
    CHECK(isoline::runtime::testing::elementsOf(store.table(*table)).size() == 2);
}

TEST_CASE("Store.tableLimitIsStoreWide")
{
    auto limited = LimitedStore { StoreLimits { .maxTableElements = 1'024 } };
    auto& store = limited.store();
    CHECK(limitOf(limited.instantiate(moduleWithTables({ 600, 600 })))
          == LimitExceeded { Limit::TableElements });
    CHECK(store.moduleInstanceCount() == 0);
    CHECK(store.tableCount() == 0);
    CHECK(limited.instantiate(moduleWithTables({ 1'024 })).has_value());
    CHECK(store.tableCount() == 1);
}

TEST_CASE("Store.instanceCountIsCapped")
{
    auto limited = LimitedStore { StoreLimits { .maxInstances = 2 } };
    CHECK(limited.instantiate(ModuleBuilder {}).has_value());
    CHECK(limited.instantiate(ModuleBuilder {}).has_value());
    CHECK(limitOf(limited.instantiate(ModuleBuilder {})) == LimitExceeded { Limit::Instances });
    CHECK(limited.store().moduleInstanceCount() == 2);
}

TEST_CASE("Store.entityCountsAreCapped")
{
    auto limited = LimitedStore { StoreLimits { .maxMemories = 2, .maxTables = 1 } };
    auto& store = limited.store();
    CHECK(limitOf(limited.instantiate(moduleWithMemories(3, 0))) == LimitExceeded { Limit::Memories });
    CHECK(limitOf(limited.instantiate(moduleWithTables({ 0, 0 }))) == LimitExceeded { Limit::Tables });
    CHECK(store.memoryCount() == 0);
    CHECK(store.tableCount() == 0);
    CHECK(limited.instantiate(moduleWithMemories(2, 0)).has_value());
    // An embedder's own memory or table is capped alike.
    CHECK(store.addMemory(MemoryType { .limits = atLeast(0) })
          == std::unexpected { AllocationError { LimitExceeded { Limit::Memories } } });
    REQUIRE(store.addTable(TableType { .element = FuncRef, .limits = atLeast(0) }, NullFunction).has_value());
    CHECK(store.addTable(TableType { .element = FuncRef, .limits = atLeast(0) }, NullFunction)
          == std::unexpected { AllocationError { LimitExceeded { Limit::Tables } } });
    CHECK(store.memoryCount() == 2);
    CHECK(store.tableCount() == 1);
}

TEST_CASE("Store.addRefusesPastTheBudgetAndTheType")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxMemoryBytes = PageSize, .maxTableElements = 4 },
                         StoreServices { .allocator = allocator } };
    CHECK(store.addMemory(MemoryType { .limits = atLeast(2) })
          == std::unexpected { AllocationError { LimitExceeded { Limit::MemoryBytes } } });
    CHECK(store.addTable(TableType { .element = FuncRef, .limits = atLeast(5) }, NullFunction)
          == std::unexpected { AllocationError { LimitExceeded { Limit::TableElements } } });
    // An embedder's memory type validation would refuse: past an i32 memory's 2^16 pages.
    CHECK(store.addMemory(MemoryType { .limits = atLeast((uint64_t { 1 } << 16) + 1) })
          == std::unexpected { AllocationError {
              AllocationFailure { .kind = ExternKind::Memory, .reason = Refusal::TypeMaximum } } });
    CHECK(store.memoryCount() == 0);
    CHECK(store.tableCount() == 0);
    // What fits is charged: one page and four elements leave nothing.
    REQUIRE(store.addMemory(MemoryType { .limits = atLeast(1) }).has_value());
    REQUIRE(store.addTable(TableType { .element = FuncRef, .limits = atLeast(4) }, NullFunction).has_value());
    CHECK(store.addMemory(MemoryType { .limits = atLeast(1) })
          == std::unexpected { AllocationError { LimitExceeded { Limit::MemoryBytes } } });
    CHECK(store.addTable(TableType { .element = FuncRef, .limits = atLeast(1) }, NullFunction)
          == std::unexpected { AllocationError { LimitExceeded { Limit::TableElements } } });
}

TEST_CASE("Store.checkInstanceDemandCommitsNothing")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxMemoryBytes = PageSize, .maxTags = 1 },
                         StoreServices { .allocator = allocator } };
    auto const fitting = InstanceDemand { .memories = 1, .memoryBytes = PageSize, .tags = 1 };
    CHECK(store.checkInstanceDemand(fitting).has_value());
    CHECK(store.checkInstanceDemand(fitting).has_value());
    CHECK(store.checkInstanceDemand(InstanceDemand { .memoryBytes = PageSize + 1 })
          == std::unexpected { LimitExceeded { Limit::MemoryBytes } });
    CHECK(store.checkInstanceDemand(InstanceDemand { .tags = 2 })
          == std::unexpected { LimitExceeded { Limit::Tags } });
    // A saturated demand is refused, not wrapped.
    CHECK(store.checkInstanceDemand(InstanceDemand { .tableElements = ~uint64_t { 0 } })
          == std::unexpected { LimitExceeded { Limit::TableElements } });
    CHECK(store.memoryCount() == 0);
    CHECK(store.moduleInstanceCount() == 0);
}

TEST_CASE("Store.typeLimitIsStoreWide")
{
    // Types are weighted by what they hold: one of 1000 params takes 1'001 type units.
    auto const wide = [](std::size_t params) {
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = std::vector(params, isoline::binary::I32), .results = {} });
        return builder;
    };
    auto limited = LimitedStore { StoreLimits { .maxTypes = 1'000 } };
    auto& store = limited.store();
    CHECK(limitOf(limited.instantiate(wide(1'000))) == LimitExceeded { Limit::Types });
    CHECK(store.typeCount() == 0);
    CHECK(store.moduleInstanceCount() == 0);
    // 999 params take 1'000 units: the whole budget.
    CHECK(limited.instantiate(wide(999)).has_value());
    CHECK(store.typeCount() == 1);
    // A type the store holds already costs nothing more; a new one, however small, is refused.
    CHECK(limited.instantiate(wide(999)).has_value());
    CHECK(limitOf(limited.instantiate(wide(0))) == LimitExceeded { Limit::Types });
    CHECK(store.typeCount() == 1);
}

TEST_CASE("Store.hostAdditionsShareTheGuestsBudgets")
{
    // A guest's module takes 91 of the store's 100 type units and both its tags. The embedder's host
    // function of a new type past what is left, and a third tag, are refused, and the process lives
    // on; what still fits, and a type the store holds already, are added.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = std::vector(90, isoline::binary::I32), .results = {} }).tag(0).tag(0);
    auto limited = LimitedStore { StoreLimits { .maxTypes = 100, .maxTags = 2 } };
    auto& store = limited.store();
    auto const instance = limited.instantiate(builder);
    REQUIRE(instance.has_value());
    CHECK(store.used(Limit::Types) == 91);
    CHECK(store.used(Limit::Tags) == 2);

    auto const host = isoline::runtime::makeHostFunction(NoHost);
    auto const ofWidth = [](std::size_t params) {
        return FuncType { .params = std::vector(params, isoline::binary::I32), .results = {} };
    };
    CHECK(store.addHostFunction(ofWidth(9), host)
          == std::unexpected { AllocationError { LimitExceeded { Limit::Types } } });
    CHECK(store.typeCount() == 1);
    CHECK(store.addHostFunction(ofWidth(90), host).has_value());
    CHECK(store.addHostFunction(ofWidth(8), host).has_value());
    CHECK(store.used(Limit::Types) == 100);
    CHECK(store.addHostFunction(FuncType {}, host)
          == std::unexpected { AllocationError { LimitExceeded { Limit::Types } } });

    auto const typeId = store.tag(store.moduleInstance(*instance).tags.at(0)).typeId;
    CHECK(store.addTag(typeId) == std::unexpected { LimitExceeded { Limit::Tags } });
    CHECK(store.used(Limit::Tags) == 2);
}

TEST_CASE("Store.usedReadsEveryLimit")
{
    // What the store holds of each limit, in that limit's unit; with no invocation in progress, and
    // none taken yet, the invocations' limits read 0.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    REQUIRE(store.addMemory(MemoryType { .limits = atLeast(2) }).has_value());
    REQUIRE(store.addTable(TableType { .element = FuncRef, .limits = atLeast(3) }, NullFunction).has_value());
    REQUIRE(store.addTable(TableType { .element = FuncRef, .limits = atLeast(4) }, NullFunction).has_value());
    auto const tag =
        store.addTag(store.internType(FuncType { .params = { isoline::binary::I32 }, .results = {} }))
            .value();
    REQUIRE(store.addException(tag, { I32 { .bits = 1 } }).has_value());
    REQUIRE(store.addException(tag, { I32 { .bits = 2 } }).has_value());
    std::ignore = store.addModuleInstance(isoline::runtime::ModuleInstance {});
    // Of the tag's type, which the store holds already: one function, no type units.
    REQUIRE(store
                .addHostFunction(FuncType { .params = { isoline::binary::I32 }, .results = {} },
                                 isoline::runtime::makeHostFunction(NoHost))
                .has_value());
    struct Row
    {
        Limit limit;
        uint64_t used;
    };
    static constexpr auto Rows = std::to_array<Row>({
        { .limit = Limit::CallDepth, .used = 0 },
        { .limit = Limit::StackValues, .used = 0 },
        { .limit = Limit::NestedInvocations, .used = 0 },
        { .limit = Limit::MemoryBytes, .used = 2 * PageSize },
        { .limit = Limit::TableElements, .used = 7 },
        { .limit = Limit::Memories, .used = 1 },
        { .limit = Limit::Tables, .used = 2 },
        { .limit = Limit::Instances, .used = 1 },
        { .limit = Limit::Exceptions, .used = 2 },
        { .limit = Limit::ExceptionValues, .used = 2 },
        { .limit = Limit::Types, .used = 2 },
        { .limit = Limit::Tags, .used = 1 },
        { .limit = Limit::Steps, .used = 0 },
        { .limit = Limit::Functions, .used = 1 },
        // The heap charges its own reservation, and the root table its slots: no entity claims either.
        { .limit = Limit::GcHeapBytes, .used = 0 },
        { .limit = Limit::HostRoots, .used = 0 },
        // The instance's own, and a record for each of the entities above.
        { .limit = Limit::InstanceBytes,
          .used = isoline::runtime::ModuleInstanceBytes
                  + isoline::runtime::recordBytes(StoreRecords {
                      .functions = 1, .tables = 2, .memories = 1, .tags = 1, .types = 1, .typeUnits = 2 }) },
    });
    static_assert(isoline::meta::firstMisplacedRow<isoline::runtime::LastLimit>(Rows, &Row::limit)
                  == isoline::meta::NoMisplacedRow);
    for (auto const& row: Rows)
    {
        INFO("limit: " << static_cast<int>(row.limit));
        CHECK(store.used(row.limit) == row.used);
    }
}

namespace
{

/// A module of a function, and one passive element segment of @p items references to it.
ModuleBuilder moduleWithItems(uint32_t items)
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).function(0, {}, {});
    auto entry = std::vector<uint8_t> { 0x01, 0x00 }; // passive, of function indices
    std::ranges::copy(isoline::binary::testing::encodeU64(items), std::back_inserter(entry));
    entry.insert(entry.end(), items, 0);
    builder.element(std::move(entry));
    return builder;
}

} // namespace

TEST_CASE("Store.instanceBytesRefuseAWholeInstance")
{
    // An instance's element items count 16 bytes each before one of them is evaluated: past what is left, the
    // instantiation is refused and the store is as it was.
    constexpr auto Items = uint32_t { 10'000 };
    auto const bytesOfOne = [&] {
        auto measured = LimitedStore { StoreLimits {} };
        REQUIRE(measured.instantiate(moduleWithItems(Items)).has_value());
        return measured.store().used(Limit::InstanceBytes);
    }();
    CHECK(bytesOfOne > uint64_t { Items } * 16);
    CHECK(bytesOfOne < uint64_t { Items } * 17);

    auto exact = LimitedStore { StoreLimits { .maxInstanceBytes = bytesOfOne } };
    CHECK(exact.instantiate(moduleWithItems(Items)).has_value());
    CHECK(limitOf(exact.instantiate(ModuleBuilder {})) == LimitExceeded { Limit::InstanceBytes });
    CHECK(exact.store().moduleInstanceCount() == 1);

    auto short1 = LimitedStore { StoreLimits { .maxInstanceBytes = bytesOfOne - 1 } };
    auto& store = short1.store();
    CHECK(limitOf(short1.instantiate(moduleWithItems(Items))) == LimitExceeded { Limit::InstanceBytes });
    CHECK(store.used(Limit::InstanceBytes) == 0);
    CHECK(store.moduleInstanceCount() == 0);
    CHECK(store.functionCount() == 0);
    CHECK(store.typeCount() == 0);
    // Nothing of the refused one is left counted.
    CHECK(short1.instantiate(moduleWithItems(Items / 2)).has_value());
}

TEST_CASE("Store.instanceBytesCountAHostsEntities")
{
    // A host function, and its type, are refused as an instance is; a global, which has nothing to be refused
    // with, is counted, and leaves nothing rather than less than nothing.
    auto allocator = HeapMemoryAllocator {};
    auto const oneFunction =
        isoline::runtime::recordBytes(StoreRecords { .functions = 1, .types = 1, .typeUnits = 1 });
    auto store =
        Store { StoreLimits { .maxInstanceBytes = oneFunction }, StoreServices { .allocator = allocator } };
    auto const define = [&](FuncType type) {
        return store.addHostFunction(std::move(type), isoline::runtime::makeHostFunction(NoHost));
    };
    auto const refused = std::unexpected { AllocationError { LimitExceeded { Limit::InstanceBytes } } };
    CHECK(define(FuncType { .params = { isoline::binary::I32 }, .results = {} }) == refused);
    CHECK(store.typeCount() == 0);
    REQUIRE(define(FuncType {}).has_value());
    CHECK(store.used(Limit::InstanceBytes) == oneFunction);
    CHECK(define(FuncType {}) == refused);
    CHECK(store.functionCount() == 1);
    std::ignore = store.addGlobal(GlobalType { .type = isoline::binary::I32 }, I32 { .bits = 1 });
    CHECK(store.used(Limit::InstanceBytes) > oneFunction);
    CHECK(define(FuncType {}) == refused);
    CHECK(store.checkInstanceDemand(InstanceDemand { .ownBytes = 1 })
          == std::unexpected { LimitExceeded { Limit::InstanceBytes } });
}

TEST_CASE("Store.chargeInstanceBytesTakesAllOrNothing")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxInstanceBytes = 100 }, StoreServices { .allocator = allocator } };
    CHECK(store.chargeInstanceBytes(60).has_value());
    CHECK(store.chargeInstanceBytes(41) == std::unexpected { LimitExceeded { Limit::InstanceBytes } });
    CHECK(store.chargeInstanceBytes(~uint64_t { 0 })
          == std::unexpected { LimitExceeded { Limit::InstanceBytes } });
    CHECK(store.used(Limit::InstanceBytes) == 60);
    CHECK(store.chargeInstanceBytes(40).has_value());
    CHECK(store.used(Limit::InstanceBytes) == 100);
}

TEST_CASE("Store.tagLimitIsStoreWide")
{
    auto const tags = [](uint32_t count) {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {});
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
            builder.tag(0);
        return builder;
    };
    auto limited = LimitedStore { StoreLimits { .maxTags = 2 } };
    CHECK(limitOf(limited.instantiate(tags(3))) == LimitExceeded { Limit::Tags });
    CHECK(limited.store().moduleInstanceCount() == 0);
    CHECK(limited.instantiate(tags(2)).has_value());
    CHECK(limitOf(limited.instantiate(tags(1))) == LimitExceeded { Limit::Tags });
    CHECK(limited.instantiate(tags(0)).has_value());
}

TEST_CASE("Store.functionLimitRefusesAWholeInstance")
{
    // maxFunctionInstances caps the store's functions, an instance's own counted before it changes the store:
    // one past what is left adds no instance and no function, with dispatch rows or without.
    auto const functions = [](uint32_t count) {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {});
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
            builder.function(0, {}, {});
        return builder;
    };
    for (auto const rows: { DispatchRows::Omitted, DispatchRows::Kept })
    {
        INFO("rows kept: " << (rows == DispatchRows::Kept));
        auto limited = LimitedStore { StoreLimits { .maxFunctionInstances = 3 },
                                      isoline::runtime::testing::dispatchRowsOf(rows, 3) };
        CHECK(limitOf(limited.instantiate(functions(4))) == LimitExceeded { Limit::Functions });
        CHECK(limited.store().moduleInstanceCount() == 0);
        CHECK(limited.store().functionCount() == 0);
        CHECK(limited.instantiate(functions(3)).has_value());
        CHECK(limitOf(limited.instantiate(functions(1))) == LimitExceeded { Limit::Functions });
        CHECK(limited.store().moduleInstanceCount() == 1);
        CHECK(limited.store().functionCount() == 3);
        CHECK(limited.instantiate(functions(0)).has_value());
    }
}

TEST_CASE("Store.refusedRowsRefuseTheInstance")
{
    // The host refuses to commit the pages of an instance's dispatch rows: the instantiation is refused
    // AllocationFailure{Func, HostMemory} before it changes the store, and the next one, the host willing,
    // instantiates.
    auto system = isoline::platform::SystemVirtualMemory {};
    // The reservation is the first call; the commit the second, refused; its undo the third.
    auto const memory = std::make_shared<isoline::platform::testing::RecordingVirtualMemory>(
        system,
        isoline::platform::testing::CallRefusal {
            .call = 2, .failure = { .error = isoline::platform::VirtualMemoryError::ProtectRefused } });
    auto rows = isoline::runtime::DispatchRowTable::reserve(memory, 16);
    REQUIRE(rows.has_value());
    auto limited = LimitedStore { StoreLimits { .maxFunctionInstances = 16 }, std::move(*rows) };
    auto builder = ModuleBuilder {};
    builder.type(FuncType {});
    builder.function(0, {}, {});
    auto const refused = limited.instantiate(builder);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error()
          == InstantiationError { isoline::runtime::AllocationFailure {
              .kind = isoline::binary::ExternKind::Func, .reason = isoline::runtime::Refusal::HostMemory } });
    CHECK(limited.store().moduleInstanceCount() == 0);
    CHECK(limited.store().functionCount() == 0);
    CHECK(limited.instantiate(builder).has_value());
    CHECK(limited.store().functionCount() == 1);
}

TEST_CASE("Store.importsClaimNoBudget")
{
    // The store's whole memory budget and its one memory are spent on an embedder's memory; a module
    // that imports it, rather than defining one, still instantiates.
    auto limited = LimitedStore { StoreLimits { .maxMemoryBytes = PageSize, .maxMemories = 1 } };
    auto& store = limited.store();
    auto const memory = store.addMemory(MemoryType { .limits = atLeast(1) });
    REQUIRE(memory.has_value());
    auto importing = ModuleBuilder {};
    importing.importMemory("env", "memory", atLeast(1));
    auto const imports =
        std::vector { isoline::runtime::ExternValue { .kind = ExternKind::Memory, .address = *memory } };
    CHECK(limited.instantiate(importing, imports).has_value());
    CHECK(limitOf(limited.instantiate(moduleWithMemories(1, 0))) == LimitExceeded { Limit::Memories });
}

namespace
{

/// Limits from @p min to @p max pages or elements, of i32 addresses.
Limits between(uint64_t min, uint64_t max)
{
    return Limits { .min = min, .max = max, .addressType = AddressType::I32 };
}

/// A memory of 1 to 4 pages.
MemoryType oneToFourPages()
{
    return MemoryType { .limits = between(1, 4) };
}

/// The embedder's decision that grants every grow.
GrowDecision grantAll(uint64_t /*newBytes*/)
{
    return GrowDecision::Grant;
}

constexpr auto KiB = uint64_t { 1 } << 10;
constexpr auto MiB = uint64_t { 1 } << 20;
constexpr auto GiB = uint64_t { 1 } << 30;

/// Allocates on the heap, and keeps the last request.
class RecordingAllocator final: public IMemoryAllocator
{
  public:
    [[nodiscard]] std::expected<std::unique_ptr<isoline::runtime::ILinearMemory>, Refusal> allocate(
        isoline::runtime::MemoryRequest const& request) noexcept override
    {
        last = request;
        return _heap.allocate(request);
    }

    std::optional<isoline::runtime::MemoryRequest> last; ///< The last request.

  private:
    HeapMemoryAllocator _heap;
};

} // namespace

TEST_CASE("Store.refusesAShortGuard")
{
    // Contour's layout: every memory32 of 64 KiB pages needs the 32 MiB guard, and no reach.
    auto const capped = MemoryLayout { .reservationBytes = 32 * MiB, .guardBytes = 32 * MiB };
    auto const refusedForItsGuard = std::unexpected { AllocationError {
        AllocationFailure { .kind = ExternKind::Memory, .reason = Refusal::Guard } } };

    auto shortGuard = ProvidedMemoryAllocator { 4 * PageSize, (32 * MiB) - (4 * KiB), grantAll };
    auto store =
        Store { StoreLimits {}, StoreServices { .allocator = shortGuard, .guardPageLayout = capped } };
    CHECK(store.addMemory(oneToFourPages()) == refusedForItsGuard);
    CHECK(store.memoryCount() == 0);

    // The heap's memories have no guard at all.
    auto heap = HeapMemoryAllocator {};
    auto guarded = Store { StoreLimits {}, StoreServices { .allocator = heap, .guardPageLayout = capped } };
    CHECK(guarded.addMemory(oneToFourPages()) == refusedForItsGuard);

    // A guard as large as required is enough.
    auto exact = ProvidedMemoryAllocator { 4 * PageSize, 32 * MiB, grantAll };
    auto store2 = Store { StoreLimits {}, StoreServices { .allocator = exact, .guardPageLayout = capped } };
    CHECK(store2.addMemory(oneToFourPages()).has_value());

    // In explicit mode no memory needs one.
    auto unguarded = Store { StoreLimits {}, StoreServices { .allocator = heap } };
    CHECK(unguarded.addMemory(oneToFourPages()).has_value());
}

TEST_CASE("Store.growKeepsTheGuard")
{
    // A provided mapping of 64 MiB under Contour's layout: its guard is what the mapping leaves behind the
    // bytes, and must stay 32 MiB. A grow to 32 MiB keeps it exactly; one past it is the memory breaking its
    // contract, which the store checks (the canary's store-grow-below-the-guard case).
    auto const capped = MemoryLayout { .reservationBytes = 32 * MiB, .guardBytes = 32 * MiB };
    auto allocator = ProvidedMemoryAllocator { 64 * MiB, ProvidedReach { 64 * MiB }, grantAll };
    auto store =
        Store { StoreLimits {}, StoreServices { .allocator = allocator, .guardPageLayout = capped } };
    auto const memory = store.addMemory(MemoryType { .limits = between(1, 1'024) });
    REQUIRE(memory.has_value());
    CHECK(store.growMemory(*memory, 511) == 1);
    CHECK(store.memory(*memory).bytes().size() == 32 * MiB);
}

TEST_CASE("Store.refusesAShortReach")
{
    // The parity layout elides every check of a memory32, so the memory must stay inaccessible up to
    // the reservation and its guard: 4 GiB + 32 MiB from its first byte.
    auto const parity = MemoryLayout { .reservationBytes = 4 * GiB, .guardBytes = 32 * MiB };
    auto const refusedForItsGuard = std::unexpected { AllocationError {
        AllocationFailure { .kind = ExternKind::Memory, .reason = Refusal::Guard } } };
    auto const requiredReach = (4 * GiB) + (32 * MiB);

    // A guard of 32 MiB behind the bytes holds the guard, but not the reach.
    auto guardOnly = ProvidedMemoryAllocator { 4 * PageSize, 32 * MiB, grantAll };
    auto store =
        Store { StoreLimits {}, StoreServices { .allocator = guardOnly, .guardPageLayout = parity } };
    CHECK(store.addMemory(oneToFourPages()) == refusedForItsGuard);

    // A provided memory reaching 4 GiB only is one guard short.
    auto fourGiB = ProvidedMemoryAllocator { 4 * PageSize, ProvidedReach { 4 * GiB }, grantAll };
    auto store2 = Store { StoreLimits {}, StoreServices { .allocator = fourGiB, .guardPageLayout = parity } };
    CHECK(store2.addMemory(oneToFourPages()) == refusedForItsGuard);

    // One byte short is refused, the reach itself accepted.
    auto oneShort = ProvidedMemoryAllocator { 4 * PageSize, ProvidedReach { requiredReach - 1 }, grantAll };
    auto store3 =
        Store { StoreLimits {}, StoreServices { .allocator = oneShort, .guardPageLayout = parity } };
    CHECK(store3.addMemory(oneToFourPages()) == refusedForItsGuard);
    auto exact = ProvidedMemoryAllocator { 4 * PageSize, ProvidedReach { requiredReach }, grantAll };
    auto store4 = Store { StoreLimits {}, StoreServices { .allocator = exact, .guardPageLayout = parity } };
    CHECK(store4.addMemory(oneToFourPages()).has_value());

    // A guard of 2^64 - 1 covers any reach: the check never wraps bytes + guard.
    auto endless = ProvidedMemoryAllocator { 4 * PageSize, std::numeric_limits<uint64_t>::max(), grantAll };
    auto store5 = Store { StoreLimits {}, StoreServices { .allocator = endless, .guardPageLayout = parity } };
    CHECK(store5.addMemory(oneToFourPages()).has_value());

    // The request names both, for an allocator that sizes its reservation from them.
    auto heap = RecordingAllocator {};
    auto recorded = Store { StoreLimits {}, StoreServices { .allocator = heap, .guardPageLayout = parity } };
    CHECK(recorded.addMemory(oneToFourPages()) == refusedForItsGuard);
    REQUIRE(heap.last.has_value());
    CHECK(heap.last->requiredGuardBytes == 32 * MiB);
    CHECK(heap.last->requiredReachBytes == requiredReach);
}

TEST_CASE("Store.providedMemoryGrowthIsTheEmbeddersCall")
{
    auto decisions = std::vector<uint64_t> {};
    auto allocator = ProvidedMemoryAllocator { 4 * PageSize, 0, [&](uint64_t bytes) {
                                                  decisions.push_back(bytes);
                                                  return bytes <= 2 * PageSize ? GrowDecision::Grant
                                                                               : GrowDecision::Refuse;
                                              } };
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const memory = store.addMemory(oneToFourPages());
    REQUIRE(memory.has_value());
    auto const* const data = store.memory(*memory).bytes().data();

    CHECK(store.growMemory(*memory, 1) == 1U);
    CHECK(decisions == std::vector { 2 * PageSize });
    CHECK(store.memory(*memory).bytes().size() == 2 * PageSize);
    // The embedder's memory never moves.
    CHECK(store.memory(*memory).bytes().data() == data);
    CHECK(store.growthRecord() == GrowthRecord {});

    CHECK(store.growMemory(*memory, 1) == std::unexpected { Refusal::Embedder });
    CHECK(decisions == std::vector { 2 * PageSize, 3 * PageSize });
    CHECK(store.memory(*memory).bytes().size() == 2 * PageSize);
    CHECK(store.growthRecord()
          == GrowthRecord { { .memory = Refusal::Embedder, .table = std::nullopt, .sharedMaximum = {} } });

    // Past the type's maximum the store refuses without asking the embedder.
    CHECK(store.growMemory(*memory, 3) == std::unexpected { Refusal::TypeMaximum });
    CHECK(decisions.size() == 2);
    // The record keeps the first refusal.
    CHECK(store.growthRecord()
          == GrowthRecord { { .memory = Refusal::Embedder, .table = std::nullopt, .sharedMaximum = {} } });
}

namespace
{

/// An embedder's storage that refuses with whatever it is told to, documented or not: a heap memory
/// whose every grow returns growRefusal, from an allocator whose allocate() returns allocateRefusal
/// when one is set.
class MisreportingAllocator final: public IMemoryAllocator
{
  public:
    /// @param allocateRefusal What allocate() returns, or nullopt to allocate.
    /// @param growRefusal What every grow() of an allocated memory returns.
    MisreportingAllocator(std::optional<Refusal> allocateRefusal, Refusal growRefusal):
        _allocateRefusal { allocateRefusal }, _growRefusal { growRefusal }
    {
    }

    [[nodiscard]] std::expected<std::unique_ptr<isoline::runtime::ILinearMemory>, Refusal> allocate(
        isoline::runtime::MemoryRequest const& request) noexcept override
    {
        if (_allocateRefusal)
            return std::unexpected { *_allocateRefusal };
        return std::make_unique<Memory>(request.initialBytes, _growRefusal);
    }

  private:
    /// A memory of a fixed size, refusing every grow.
    class Memory final: public isoline::runtime::ILinearMemory
    {
      public:
        Memory(uint64_t size, Refusal growRefusal):
            _bytes(static_cast<std::size_t>(size)), _growRefusal { growRefusal }
        {
        }

        [[nodiscard]] std::span<std::byte> bytes() noexcept override { return _bytes; }
        [[nodiscard]] std::span<std::byte const> bytes() const noexcept override { return _bytes; }
        [[nodiscard]] uint64_t guardBytes() const noexcept override { return 0; }
        [[nodiscard]] uint64_t tailBytes() const noexcept override { return 0; }
        [[nodiscard]] std::expected<void, Refusal> grow(
            isoline::runtime::GrowRequest const& /*request*/) noexcept override
        {
            return std::unexpected { _growRefusal };
        }

      private:
        std::vector<std::byte> _bytes;
        Refusal _growRefusal;
    };

    std::optional<Refusal> _allocateRefusal;
    Refusal _growRefusal;
};

} // namespace

TEST_CASE("Store.storageRefusalsAreAttributedToTheEmbedder")
{
    // An allocator or a memory may report only its own refusals; one that claims the store's (Limit,
    // TypeMaximum) is refusing on its own account, so it reads as the embedder's, never as a store
    // limit the guest reached.
    struct Row
    {
        Refusal reported;   ///< What the allocator or memory returns.
        Refusal allocation; ///< What addMemory reports for it.
        Refusal growth;     ///< What growMemory reports for it.
    };
    static constexpr auto Rows = std::to_array<Row>({
        { .reported = Refusal::TypeMaximum, .allocation = Refusal::Embedder, .growth = Refusal::Embedder },
        { .reported = Refusal::Limit, .allocation = Refusal::Embedder, .growth = Refusal::Embedder },
        { .reported = Refusal::HostMemory, .allocation = Refusal::HostMemory, .growth = Refusal::HostMemory },
        { .reported = Refusal::Guard, .allocation = Refusal::Guard, .growth = Refusal::Guard },
        { .reported = Refusal::Embedder, .allocation = Refusal::Embedder, .growth = Refusal::Embedder },
    });
    // One row per refusal, each at the index of its enumerator, so none is tested twice and none left out.
    static_assert(isoline::meta::firstMisplacedRow<isoline::runtime::LastRefusal>(Rows, &Row::reported)
                  == isoline::meta::NoMisplacedRow);
    for (auto const& row: Rows)
    {
        INFO("reported: " << static_cast<int>(row.reported));
        auto refusing = MisreportingAllocator { row.reported, row.reported };
        auto refusingStore = Store { StoreLimits {}, StoreServices { .allocator = refusing } };
        CHECK(refusingStore.addMemory(oneToFourPages())
              == std::unexpected { AllocationError {
                  AllocationFailure { .kind = ExternKind::Memory, .reason = row.allocation } } });

        auto growing = MisreportingAllocator { std::nullopt, row.reported };
        auto growingStore = Store { StoreLimits {}, StoreServices { .allocator = growing } };
        auto const memory = growingStore.addMemory(oneToFourPages());
        REQUIRE(memory.has_value());
        CHECK(growingStore.growMemory(*memory, 1) == std::unexpected { row.growth });
        CHECK(growingStore.growthRecord()
              == GrowthRecord { { .memory = row.growth, .table = std::nullopt, .sharedMaximum = {} } });
    }
}

TEST_CASE("Store.growingByNothingAsksNobody")
{
    // memory.grow 0 returns the size, whatever the embedder would decide, and records nothing.
    auto decisions = std::vector<uint64_t> {};
    auto allocator = ProvidedMemoryAllocator { 4 * PageSize, 0, [&](uint64_t bytes) {
                                                  decisions.push_back(bytes);
                                                  return GrowDecision::Refuse;
                                              } };
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const memory = store.addMemory(oneToFourPages());
    REQUIRE(memory.has_value());

    CHECK(store.growMemory(*memory, 0) == 1U);
    CHECK(decisions.empty());
    CHECK(store.growthRecord() == GrowthRecord {});
    CHECK(store.memory(*memory).bytes().size() == PageSize);
}

TEST_CASE("Store.memoryGenerationCountsEveryGrowth")
{
    // The generation moves by one per memory that grew, whichever it was, and stays where nothing grew:
    // refused grows, grows by nothing, and adding a memory.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    CHECK(store.memoryGeneration() == 0);
    auto const first = store.addMemory(oneToFourPages());
    REQUIRE(first.has_value());
    auto const second = store.addMemory(oneToFourPages());
    REQUIRE(second.has_value());
    CHECK(store.memoryGeneration() == 0);

    CHECK(store.growMemory(*first, 1) == 1U);
    CHECK(store.memoryGeneration() == 1);
    CHECK(store.growMemory(*second, 2) == 1U);
    CHECK(store.memoryGeneration() == 2);

    CHECK(store.growMemory(*first, 0) == 2U);
    CHECK(store.growMemory(*first, 3) == std::unexpected { Refusal::TypeMaximum });
    CHECK(store.memoryGeneration() == 2);

    auto const third = store.addMemory(oneToFourPages());
    REQUIRE(third.has_value());
    CHECK(store.memoryGeneration() == 2);
}

TEST_CASE("Store.memoryGenerationIgnoresDroppedMemories")
{
    // Dropping the memories of a failed instantiation (releaseTrailing()) changes no memory code read, so the
    // generation stays; its address is the same throughout, and holds what memoryGeneration() returns.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const* const counter = store.memoryGenerationAddress();
    auto const kept = store.addMemory(oneToFourPages());
    REQUIRE(kept.has_value());
    CHECK(store.growMemory(*kept, 1) == 1U);
    CHECK(*counter == 1);
    auto const firstDropped = static_cast<isoline::runtime::MemAddr>(store.memoryCount());
    auto const dropped = store.addMemory(oneToFourPages());
    REQUIRE(dropped.has_value());
    CHECK(store.growMemory(*dropped, 1) == 1U);
    CHECK(store.memoryGeneration() == 2);
    store.releaseTrailing(static_cast<isoline::runtime::TableAddr>(store.tableCount()), firstDropped);
    CHECK(store.memoryCount() == 1);
    CHECK(store.memoryGeneration() == 2);
    CHECK(store.memoryGenerationAddress() == counter);
    CHECK(*counter == store.memoryGeneration());
}

TEST_CASE("Store.memoryGenerationIgnoresARefusingEmbedder")
{
    // An embedder that declines the grow leaves the memory, and so the generation, as they were.
    auto allocator = ProvidedMemoryAllocator { 4 * PageSize, 0, [](uint64_t bytes) {
                                                  return bytes <= 2 * PageSize ? GrowDecision::Grant
                                                                               : GrowDecision::Refuse;
                                              } };
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const memory = store.addMemory(oneToFourPages());
    REQUIRE(memory.has_value());
    CHECK(store.growMemory(*memory, 1) == 1U);
    CHECK(store.memoryGeneration() == 1);
    CHECK(store.growMemory(*memory, 1) == std::unexpected { Refusal::Embedder });
    CHECK(store.memoryGeneration() == 1);
}

TEST_CASE("Store.growthRecordIsPerKind")
{
    auto allocator = ProvidedMemoryAllocator { PageSize, 0, grantAll };
    auto store = Store { StoreLimits { .maxTableElements = 1 }, StoreServices { .allocator = allocator } };
    auto const table = store.addTable(TableType { .element = FuncRef, .limits = atLeast(1) }, NullFunction);
    REQUIRE(table.has_value());
    auto const memory = store.addMemory(oneToFourPages());
    REQUIRE(memory.has_value());

    CHECK(store.growTable(*table, 1, NullFunction) == std::unexpected { Refusal::Limit });
    CHECK(store.growthRecord()
          == GrowthRecord { { .memory = std::nullopt, .table = Refusal::Limit, .sharedMaximum = {} } });
    // A refused table.grow does not mask a later memory refusal: past its one-page buffer.
    CHECK(store.growMemory(*memory, 1) == std::unexpected { Refusal::Embedder });
    CHECK(store.growthRecord()
          == GrowthRecord { { .memory = Refusal::Embedder, .table = Refusal::Limit, .sharedMaximum = {} } });
}

TEST_CASE("Store.secondProvidedMemoryIsRefused")
{
    auto allocator = ProvidedMemoryAllocator { 4 * PageSize, 0, grantAll };
    auto limited = LimitedStore { StoreLimits {}, allocator };
    auto builder = ModuleBuilder {};
    builder.memory(oneToFourPages()).memory(oneToFourPages());
    auto const result = limited.instantiate(builder);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error()
          == InstantiationError {
              AllocationFailure { .kind = ExternKind::Memory, .reason = Refusal::Embedder } });
}

TEST_CASE("Store.failedInstantiationReleasesItsAllocations")
{
    auto allocator = ProvidedMemoryAllocator { 4 * PageSize, 0, grantAll };
    auto limited = LimitedStore { StoreLimits { .maxTableElements = 1'024 }, allocator };
    auto& store = limited.store();
    auto builder = moduleWithTables({ 600 });
    builder.memory(oneToFourPages()).memory(oneToFourPages());
    auto const result = limited.instantiate(builder);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error()
          == InstantiationError {
              AllocationFailure { .kind = ExternKind::Memory, .reason = Refusal::Embedder } });
    CHECK(store.moduleInstanceCount() == 0);
    CHECK(store.tableCount() == 0);
    CHECK(store.memoryCount() == 0);

    // The 600 elements are back in the budget: a table of all 1'024 fits.
    CHECK(limited.instantiate(moduleWithTables({ 1'024 })).has_value());
    CHECK(store.tableCount() == 1);
}

TEST_CASE("Store.releaseTrailingReturnsTheBudgets")
{
    auto limited = LimitedStore { StoreLimits { .maxMemoryBytes = 2 * PageSize, .maxTableElements = 10 } };
    auto& store = limited.store();
    REQUIRE(store.addMemory(MemoryType { .limits = atLeast(1) }).has_value());
    REQUIRE(store.addTable(TableType { .element = FuncRef, .limits = atLeast(4) }, NullFunction).has_value());
    REQUIRE(store.addMemory(MemoryType { .limits = atLeast(1) }).has_value());
    REQUIRE(store.addTable(TableType { .element = FuncRef, .limits = atLeast(6) }, NullFunction).has_value());

    store.releaseTrailing(1, 1);
    CHECK(store.tableCount() == 1);
    CHECK(store.memoryCount() == 1);
    // One page and six elements are free again, and no more.
    CHECK(store.addMemory(MemoryType { .limits = atLeast(1) }).has_value());
    CHECK(store.addTable(TableType { .element = FuncRef, .limits = atLeast(6) }, NullFunction).has_value());
    CHECK(store.addTable(TableType { .element = FuncRef, .limits = atLeast(1) }, NullFunction)
          == std::unexpected { AllocationError { LimitExceeded { Limit::TableElements } } });

    // Releasing nothing changes nothing.
    store.releaseTrailing(static_cast<uint32_t>(store.tableCount()),
                          static_cast<uint32_t>(store.memoryCount()));
    CHECK(store.tableCount() == 2);
}

TEST_CASE("Store.everyMemoryKeepsTheTailItsSizeNeeds")
{
    using isoline::runtime::MaxAccessWidth;
    using isoline::runtime::requiredTailBytesOf;
    auto const refused = std::unexpected { AllocationError {
        AllocationFailure { .kind = ExternKind::Memory, .reason = Refusal::Guard } } };
    auto const bytePages = [](uint64_t min, uint64_t max) {
        return MemoryType { .limits = between(min, max), .pageSizeLog2 = 0 };
    };
    auto const noPages = MemoryType { .limits = between(0, 1) };

    // The heap's memories: a masked access of MaxAccessWidth bytes at the base of a memory of no bytes, of
    // small pages or of large ones, stays within its storage.
    auto heap = HeapMemoryAllocator {};
    auto onTheHeap = Store { StoreLimits {}, StoreServices { .allocator = heap } };
    for (auto const& type: { bytePages(0, 4), noPages })
    {
        auto const address = onTheHeap.addMemory(type);
        REQUIRE(address.has_value());
        auto const& linear = std::as_const(onTheHeap).memory(*address).storage();
        CHECK(linear.bytes().empty());
        CHECK(linear.tailBytes() + linear.guardBytes() >= MaxAccessWidth);
    }

    // An embedder's memory of exactly its size: refused wherever it holds fewer than MaxAccessWidth bytes,
    // whatever its pages, taken once it holds that many.
    auto exact = MisreportingAllocator { std::nullopt, Refusal::Embedder };
    auto store = Store { StoreLimits {}, StoreServices { .allocator = exact } };
    CHECK(store.addMemory(bytePages(4, 8)) == refused);
    CHECK(store.addMemory(bytePages(0, 8)) == refused);
    CHECK(store.addMemory(noPages) == refused);
    CHECK(store.memoryCount() == 0);
    CHECK(store.addMemory(bytePages(MaxAccessWidth, MaxAccessWidth)).has_value());
    CHECK(store.addMemory(oneToFourPages()).has_value());

    // One byte short, of readable slack and guard together, is refused; exactly enough is taken.
    for (auto const guard: { uint64_t { 0 }, uint64_t { 1 } })
    {
        INFO("guard " << guard);
        auto shortOfIt = ProvidedMemoryAllocator { MaxAccessWidth - 1 - guard, guard, grantAll };
        auto withLess = Store { StoreLimits {}, StoreServices { .allocator = shortOfIt } };
        CHECK(withLess.addMemory(bytePages(0, 1)) == refused);
        auto enough = ProvidedMemoryAllocator { MaxAccessWidth - guard, guard, grantAll };
        auto withEnough = Store { StoreLimits {}, StoreServices { .allocator = enough } };
        CHECK(withEnough.addMemory(bytePages(0, 1)).has_value());
    }

    // A provided buffer of 16 bytes, whose tail shrinks by what each grow adds, keeps the rule at every size.
    auto provided = ProvidedMemoryAllocator { 16, 0, grantAll };
    auto withProvided = Store { StoreLimits {}, StoreServices { .allocator = provided } };
    auto const address = withProvided.addMemory(bytePages(0, 16));
    REQUIRE(address.has_value());
    auto size = uint64_t { 0 };
    for (auto const target:
         { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 8 }, uint64_t { 15 }, uint64_t { 16 } })
    {
        INFO("size " << target);
        if (target > size)
            REQUIRE(withProvided.growMemory(*address, target - size).has_value());
        size = target;
        auto const& linear = std::as_const(withProvided).memory(*address).storage();
        CHECK(linear.bytes().size() == size);
        CHECK(linear.tailBytes() + linear.guardBytes() >= requiredTailBytesOf(size));
        CHECK(isoline::runtime::keepsItsTail(linear));
    }
}

TEST_CASE("Store.growRefusesATailTheMemoryCannotKeep")
{
    // An embedder's memory that keeps 4 bytes past its end after a grow: a grow to a size that needs more is
    // refused with Guard, recorded, and leaves the memory, its generation and the store's budget as they
    // were; the request asks for exactly the new size's tail, so a size that needs 4 is taken.
    using isoline::runtime::MaxAccessWidth;
    auto allocator = ReallocatingMemoryAllocator { MaxAccessWidth, 4 };
    auto store =
        Store { StoreLimits { .maxMemoryBytes = MaxAccessWidth }, StoreServices { .allocator = allocator } };
    auto const address = store.addMemory(MemoryType { .limits = between(0, 64), .pageSizeLog2 = 0 });
    REQUIRE(address.has_value());
    auto const& linear = std::as_const(store).memory(*address).storage();
    auto const* const data = linear.bytes().data();
    auto const generation = store.memoryGeneration();

    for (auto const delta: { uint64_t { 1 }, MaxAccessWidth - 5 })
    {
        INFO("delta " << delta);
        CHECK(store.growMemory(*address, delta) == std::unexpected { Refusal::Guard });
        CHECK(store.growthRecord()
              == GrowthRecord { { .memory = Refusal::Guard, .table = std::nullopt, .sharedMaximum = {} } });
        CHECK(linear.bytes().empty());
        CHECK(linear.bytes().data() == data);
        CHECK(linear.tailBytes() == MaxAccessWidth);
        CHECK(store.memoryGeneration() == generation);
    }

    // Exactly the slack's worth of tail, then the whole budget: nothing was charged for the refusals.
    CHECK(store.growMemory(*address, MaxAccessWidth - 4) == 0U);
    CHECK(linear.bytes().size() == MaxAccessWidth - 4);
    CHECK(store.growMemory(*address, 4) == MaxAccessWidth - 4);
    CHECK(linear.bytes().size() == MaxAccessWidth);
    CHECK(store.memoryGeneration() == generation + 2);
}

TEST_CASE("Store.memoryRequestNamesItsBounds")
{
    auto allocator = RecordingAllocator {};
    auto store = Store { StoreLimits { .maxMemoryBytes = (3 * PageSize) + 100 },
                         StoreServices { .allocator = allocator } };

    // Bounded by its type's maximum.
    REQUIRE(store.addMemory(MemoryType { .limits = between(1, 2) }).has_value());
    REQUIRE(allocator.last.has_value());
    CHECK(allocator.last->initialBytes == PageSize);
    CHECK(allocator.last->maximumBytes == 2 * PageSize);
    // Explicit mode requires neither a guard nor a reach.
    CHECK(allocator.last->requiredGuardBytes == 0);
    CHECK(allocator.last->requiredReachBytes == 0);
    CHECK(allocator.last->requiredTailBytes == 0);

    // Bounded by the store's limit, rounded down to whole pages.
    REQUIRE(store.addMemory(MemoryType { .limits = atLeast(0) }).has_value());
    CHECK(allocator.last->initialBytes == 0);
    CHECK(allocator.last->maximumBytes == 3 * PageSize);
    // A memory of no bytes needs the whole width past its end, whatever its pages.
    CHECK(allocator.last->requiredTailBytes == isoline::runtime::MaxAccessWidth);
    REQUIRE(store.addMemory(MemoryType { .limits = atLeast(0), .pageSizeLog2 = 0 }).has_value());
    CHECK(allocator.last->maximumBytes == (3 * PageSize) + 100);
    CHECK(allocator.last->requiredTailBytes == isoline::runtime::MaxAccessWidth);
}

TEST_CASE("Store.refusalScopeRestoresTheOuterRecord")
{
    auto limited = LimitedStore { StoreLimits { .maxTableElements = 1 } };
    auto& store = limited.store();
    auto const table =
        store.addTable(TableType { .element = FuncRef, .limits = between(1, 2) }, NullFunction);
    REQUIRE(table.has_value());
    auto const outerRecord =
        GrowthRecord { { .memory = std::nullopt, .table = Refusal::Limit, .sharedMaximum = {} } };

    SECTION("the outer record survives a nested refusal")
    {
        CHECK(store.growTable(*table, 1, NullFunction) == std::unexpected { Refusal::Limit });
        {
            auto const inner = RefusalScope { store };
            CHECK(store.growthRecord() == GrowthRecord {});
            CHECK(store.growTable(*table, 5, NullFunction) == std::unexpected { Refusal::TypeMaximum });
            CHECK(inner.record()
                  == GrowthRecord {
                      { .memory = std::nullopt, .table = Refusal::TypeMaximum, .sharedMaximum = {} } });
        }
        CHECK(store.growthRecord() == outerRecord);
    }
    SECTION("a nested refusal does not leak into an outer scope that had none")
    {
        {
            auto const inner = RefusalScope { store };
            CHECK(store.growTable(*table, 1, NullFunction) == std::unexpected { Refusal::Limit });
            CHECK(inner.record() == outerRecord);
        }
        CHECK(store.growthRecord() == GrowthRecord {});
    }
}

TEST_CASE("Store.interruptBeatsStepLimitAtOnePoll")
{
    // A budget of 2 steps: two polls that charge one each spend it, and the third traps. Unwind charges
    // none, so it polls on. Once interrupted, every poll is Interrupted, the spent budget aside.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxSteps = 2 }, StoreServices { .allocator = allocator } };
    auto const invocation = InvocationScope { store };
    CHECK(store.poll(PollSite::FunctionEntry).has_value());
    CHECK(store.poll(PollSite::LoopBackEdge).has_value());
    CHECK(store.poll(PollSite::LoopBackEdge) == isoline::runtime::trap(TrapCode::StepLimitExceeded));
    CHECK(store.poll(PollSite::Unwind).has_value());
    CHECK(store.used(Limit::Steps) == 2);
    store.interrupter()->interrupt();
    CHECK(store.poll(PollSite::LoopBackEdge) == isoline::runtime::trap(TrapCode::Interrupted));
    CHECK(store.poll(PollSite::Unwind) == isoline::runtime::trap(TrapCode::Interrupted));
}

TEST_CASE("Store.everySiteChargesWhatItsRowSays")
{
    // One poll per site, in a budget of exactly the sites that charge a step: all of them pass, and
    // the count is what the table says.
    auto charging = uint64_t { 0 };
    for (auto const& row: isoline::runtime::PollSiteTable)
        charging += row.charge == isoline::runtime::StepCharge::None ? 0U : 1U;
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxSteps = charging }, StoreServices { .allocator = allocator } };
    auto const invocation = InvocationScope { store };
    for (auto const& row: isoline::runtime::PollSiteTable)
        CHECK(store.poll(row.site).has_value());
    CHECK(store.used(Limit::Steps) == charging);
    CHECK(store.poll(PollSite::Unwind).has_value());
    CHECK(store.poll(PollSite::FunctionEntry) == isoline::runtime::trap(TrapCode::StepLimitExceeded));
}

TEST_CASE("Store.stepBudgetIsTheOutermostInvocations")
{
    // 3 steps per outermost invocation, which the one nested in it shares; 2 invocations at once.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxNestedInvocations = 2, .maxSteps = 3 },
                         StoreServices { .allocator = allocator } };
    {
        auto const outer = InvocationScope { store };
        CHECK(store.used(Limit::NestedInvocations) == 1);
        CHECK(store.poll(PollSite::FunctionEntry).has_value());
        CHECK(store.poll(PollSite::FunctionEntry).has_value());
        {
            auto const nested = InvocationScope { store };
            CHECK(store.invocationDepth() == 2);
            CHECK(store.checkInvocationNesting() == isoline::runtime::trap(TrapCode::CallStackExhausted));
            CHECK(store.poll(PollSite::FunctionEntry).has_value());
            CHECK(store.poll(PollSite::FunctionEntry) == isoline::runtime::trap(TrapCode::StepLimitExceeded));
        }
        CHECK(store.poll(PollSite::FunctionEntry) == isoline::runtime::trap(TrapCode::StepLimitExceeded));
    }
    // The steps taken stay readable after the invocation, until the next outermost one starts afresh.
    CHECK(store.used(Limit::NestedInvocations) == 0);
    CHECK(store.used(Limit::Steps) == 3);
    CHECK(store.checkInvocationNesting().has_value());
    auto const again = InvocationScope { store };
    CHECK(store.used(Limit::Steps) == 0);
    CHECK(store.poll(PollSite::FunctionEntry).has_value());
}

TEST_CASE("Store.frameChargesCapTheirSum")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxStackValues = 10 }, StoreServices { .allocator = allocator } };
    CHECK(store.chargeFrame(6).has_value());
    // A charge past the cap charges nothing.
    CHECK(store.chargeFrame(5) == isoline::runtime::trap(TrapCode::CallStackExhausted));
    CHECK(store.chargedStackValues() == 6);
    CHECK(store.chargeFrame(4).has_value());
    CHECK(store.used(Limit::StackValues) == 10);
    CHECK(store.chargeFrame(1) == isoline::runtime::trap(TrapCode::CallStackExhausted));
    CHECK(store.chargeFrame(std::numeric_limits<uint64_t>::max())
          == isoline::runtime::trap(TrapCode::CallStackExhausted));
    store.releaseFrame(4);
    store.releaseFrame(6);
    CHECK(store.chargedStackValues() == 0);
    CHECK(store.chargeFrame(10).has_value());
}

TEST_CASE("Store.sharedInvocationRestoresTheRecord", "[memory]")
{
    // A held invocation starts an empty record, and gives the one it found back when it ends; one that
    // joins reads the record of the invocation it joined.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxMemoryBytes = 65'536 }, StoreServices { .allocator = allocator } };
    auto const memory = store.addMemory(MemoryType { .limits = Limits { .min = 1, .max = std::nullopt } });
    REQUIRE(memory.has_value());
    CHECK(store.growMemory(*memory, 1) == std::unexpected { Refusal::Limit });
    auto const before = store.growthRecord();
    REQUIRE(before == GrowthRecord { { .memory = Refusal::Limit, .table = {}, .sharedMaximum = {} } });
    {
        auto const held = SharedInvocationScope { store };
        CHECK(store.isInvocationHeld());
        CHECK(held.refusedGrowth() == GrowthRecord {});
        auto const joined = SharedInvocationScope { store };
        CHECK(&joined.refusedGrowth() == &held.refusedGrowth());
    }
    CHECK_FALSE(store.isInvocationHeld());
    CHECK(store.growthRecord() == before);
}

namespace
{

/// The dispatch row of @p address in @p store, as generated code finds it: rows + address.
FunctionDispatch const& dispatchRowOf(Store const& store, FuncAddr address)
{
    REQUIRE(store.dispatchRows() != nullptr);
    REQUIRE(address < store.functionCount());
    return store.dispatchRows()[address];
}

} // namespace

TEST_CASE("Store.dispatchRowsAreStable")
{
    // Every function added, host or module, gets a dispatch row with its TypeId, its own function address and
    // no code; adding more, across many pages, moves no row: the rows stay where the store was made with
    // them.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {},
                         StoreServices { .allocator = allocator, .dispatchRows = keptDispatchRows() } };
    auto const* const rows = store.dispatchRows();
    REQUIRE(rows != nullptr);
    CHECK(store.dispatchCapacity() == StoreLimits {}.maxFunctionInstances);
    auto const nullary = store.internType(FuncType {});
    auto const unary = store.internType(FuncType { .params = { isoline::binary::I32 }, .results = {} });
    auto const host = store.addHostFunction(FuncType {}, isoline::runtime::makeHostFunction(NoHost));
    REQUIRE(host.has_value());
    constexpr auto Count = uint32_t { 10'000 };
    REQUIRE(store.reserveFunctions(Count - 1).has_value());
    auto addresses = std::vector<FuncAddr> { *host };
    auto pointers = std::vector<FunctionDispatch const*> { &dispatchRowOf(store, *host) };
    for (auto const index: std::views::iota(uint32_t { 1 }, Count))
    {
        auto const address = store.addModuleFunction(index % 2 == 0 ? nullary : unary, 0, index);
        addresses.push_back(address);
        pointers.push_back(&dispatchRowOf(store, address));
    }
    CHECK(store.dispatchRows() == rows);
    CHECK(store.functionCount() == Count);
    for (auto const index: std::views::iota(std::size_t { 0 }, addresses.size()))
    {
        auto const address = addresses[index];
        INFO("function " << address);
        auto const& current = dispatchRowOf(store, address);
        REQUIRE(&current == pointers[index]);
        REQUIRE(&current == rows + address);
        CHECK(current.typeId == store.function(address).typeId);
        CHECK(current.address == address);
        CHECK(current.code == nullptr);
        CHECK(current.context == nullptr);
    }
}

TEST_CASE("Store.bindDispatchWritesTheModuleFunctionsRow")
{
    // An executor binds its instance's functions' code and context, in one run; no other row changes.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {},
                         StoreServices { .allocator = allocator, .dispatchRows = keptDispatchRows() } };
    auto const typeId = store.internType(FuncType {});
    REQUIRE(store.reserveFunctions(4).has_value());
    auto const other = store.addModuleFunction(typeId, 0, 0);
    auto const first = store.addModuleFunction(typeId, 1, 0);
    auto const second = store.addModuleFunction(typeId, 1, 1);
    auto const after = store.addModuleFunction(typeId, 2, 0);
    auto const code = std::array<std::byte, 4> {};
    auto const context = 7;
    auto const entries = std::array { DispatchEntry { .code = code.data(), .tailCode = &code[1] },
                                      DispatchEntry { .code = &code[2], .tailCode = nullptr } };
    store.bindDispatch(first, 1, entries, &context);
    CHECK(dispatchRowOf(store, first).code == code.data());
    CHECK(dispatchRowOf(store, first).tailCode == &code[1]);
    CHECK(dispatchRowOf(store, second).code == &code[2]);
    CHECK(dispatchRowOf(store, second).tailCode == nullptr);
    for (auto const address: { first, second })
    {
        CHECK(dispatchRowOf(store, address).context == &context);
        CHECK(dispatchRowOf(store, address).typeId == typeId);
        CHECK(dispatchRowOf(store, address).address == address);
    }
    for (auto const address: { other, after })
    {
        CHECK(dispatchRowOf(store, address).code == nullptr);
        CHECK(dispatchRowOf(store, address).context == nullptr);
    }
}

TEST_CASE("Store.dispatchRowsOnlyWhenKept")
{
    // A store made without rows, as the interpreters' are, has none however many functions it adds; one made
    // with them has a row per function, within their capacity.
    auto allocator = HeapMemoryAllocator {};
    auto const rows = GENERATE(DispatchRows::Omitted, DispatchRows::Kept);
    auto store = Store { StoreLimits {},
                         StoreServices { .allocator = allocator,
                                         .dispatchRows = isoline::runtime::testing::dispatchRowsOf(rows) } };
    auto const typeId = store.internType(FuncType {});
    constexpr auto Functions = uint32_t { 5'000 };
    REQUIRE(store.reserveFunctions(Functions).has_value());
    for (auto const index: std::views::iota(uint32_t { 0 }, Functions))
        std::ignore = store.addModuleFunction(typeId, 0, index);
    INFO("rows kept: " << (rows == DispatchRows::Kept));
    CHECK((store.dispatchRows() == nullptr) == (rows == DispatchRows::Omitted));
    CHECK(store.dispatchCapacity() == (rows == DispatchRows::Kept ? StoreLimits {}.maxFunctionInstances : 0));
}

TEST_CASE("Store.functionsPastTheLimitAreRefused")
{
    // maxFunctionInstances caps the host functions and every instance's together, in a store with rows or
    // without: reserving past what is left is refused Functions and adds nothing.
    auto allocator = HeapMemoryAllocator {};
    auto const rows = GENERATE(DispatchRows::Omitted, DispatchRows::Kept);
    INFO("rows kept: " << (rows == DispatchRows::Kept));
    auto store =
        Store { StoreLimits { .maxFunctionInstances = 3 },
                StoreServices { .allocator = allocator,
                                .dispatchRows = isoline::runtime::testing::dispatchRowsOf(rows, 3) } };
    auto const typeId = store.internType(FuncType {});
    CHECK(store.reserveFunctions(4)
          == std::unexpected { AllocationError { LimitExceeded { Limit::Functions } } });
    auto const host = store.addHostFunction(FuncType {}, isoline::runtime::makeHostFunction(NoHost));
    REQUIRE(host.has_value());
    REQUIRE(store.reserveFunctions(2).has_value());
    std::ignore = store.addModuleFunction(typeId, 0, 0);
    std::ignore = store.addModuleFunction(typeId, 0, 1);
    CHECK(store.used(Limit::Functions) == 3);
    CHECK(store.reserveFunctions(1)
          == std::unexpected { AllocationError { LimitExceeded { Limit::Functions } } });
    CHECK(store.addHostFunction(FuncType {}, isoline::runtime::makeHostFunction(NoHost))
          == std::unexpected { AllocationError { LimitExceeded { Limit::Functions } } });
    CHECK(store.functionCount() == 3);
}

TEST_CASE("Store.heapAndCollectorFromServices")
{
    // The heap is the limit's size at most; the collector is the copying one unless the services name
    // another, and a fresh store has no collection paused.
    using isoline::garbagecollection::MovesObjects;
    auto allocator = HeapMemoryAllocator {};
    auto limits = StoreLimits {};
    limits.maxGcHeapBytes = 1U << 20U;
    auto const copying = Store { limits, StoreServices { .allocator = allocator } };
    CHECK(copying.heap().maxBytes() == limits.maxGcHeapBytes);
    CHECK(copying.collectorTraits().moves == MovesObjects::Yes);
    CHECK_FALSE(copying.isCollectionPaused());
    auto const null = Store { limits,
                              StoreServices { .allocator = allocator,
                                              .collector = isoline::garbagecollection::makeNullCollector } };
    CHECK(null.collectorTraits().moves == MovesObjects::No);
    CHECK_FALSE(null.isCollectionPaused());
}

TEST_CASE("Store.layoutsByTypeId")
{
    // Every struct and array type the store interns has its objects' layout at its TypeId, the one
    // layoutOf() computes, in every group; a function type has none to ask for.
    using isoline::binary::ArrayType;
    using isoline::binary::FieldType;
    using isoline::binary::StructType;
    using isoline::binary::SubType;
    auto const structure = SubType { .composite = StructType { .fields = std::vector(3, FieldType {}) } };
    auto const array = SubType { .composite = ArrayType {} };
    auto const function = SubType { .composite = FuncType {} };
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    REQUIRE(store.internRecursionGroup(std::vector { structure, function, array }) == 0U);
    REQUIRE(store.internRecursionGroup(std::vector { array, structure }) == 3U);
    auto const& layouts = store.objectLayouts();
    auto const expectedStruct = isoline::garbagecollection::layoutOf(structure.composite);
    auto const expectedArray = isoline::garbagecollection::layoutOf(array.composite);
    for (auto const typeId: { 0U, 4U })
    {
        INFO("struct TypeId " << typeId);
        CHECK(layouts.layoutOf(typeId).fieldOffsets == expectedStruct.fieldOffsets);
        CHECK(layouts.layoutOf(typeId).fixedBytes == expectedStruct.fixedBytes);
    }
    for (auto const typeId: { 2U, 3U })
    {
        INFO("array TypeId " << typeId);
        CHECK(layouts.layoutOf(typeId).elementBytes == expectedArray.elementBytes);
        CHECK(layouts.layoutOf(typeId).headerBytes == expectedArray.headerBytes);
    }
}

// The contract checks: each ends the process on purpose, so the unit run skips them and CTest runs
// each alone (tests/CMakeLists.txt).

TEST_CASE("Contract.Store.gcHeapWithinTheOffsetRange", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto limits = StoreLimits {};
    limits.maxGcHeapBytes = isoline::garbagecollection::MaxHeapBytes + 1;
    std::ignore = Store { limits, StoreServices { .allocator = allocator } };
    FAIL("SURVIVED: a GC heap limit past both halves' u32 offsets");
}

TEST_CASE("Contract.Store.hostRootsWithinTheSlotBits", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto limits = StoreLimits {};
    limits.maxHostRoots = isoline::runtime::MaxHostRoots + 1;
    std::ignore = Store { limits, StoreServices { .allocator = allocator } };
    FAIL("SURVIVED: a host root limit past a handle's slot bits");
}

TEST_CASE("Contract.Store.sharedMemoryHasNoSpan", "[.contract]")
{
    // A shared memory's bytes are reached through its primitives only (D5): bytes() would hand out a span
    // other agents write meanwhile.
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const address = store.addMemory(isoline::binary::MemoryType {
        .limits = { .min = 1, .max = 1 }, .sharing = isoline::binary::Sharing::Shared });
    REQUIRE(address.has_value());
    std::ignore = store.memory(*address).bytes();
    FAIL("SURVIVED: a span of a shared memory's bytes");
}

TEST_CASE("Contract.Store.addGlobalOfItsOwnKind", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    std::ignore =
        store.addGlobal(GlobalType { .type = isoline::binary::I32, .mutability = Mutability::Const },
                        isoline::runtime::I64 { .bits = 1 });
    FAIL("SURVIVED: an i32 global added with an i64 value");
}

TEST_CASE("Contract.Store.internRecursionGroupInGroupForm", "[.contract]")
{
    // A group naming a TypeId the store does not hold yet is not in group form: a reference into the
    // group must be marked with its position (binary::intraGroupReference()), or it would name whatever
    // type comes to have that TypeId.
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const group = std::array { isoline::binary::SubType {
        .composite = FuncType { .params = { isoline::binary::concreteRef(0, isoline::binary::Nullable::Yes) },
                                .results = {} } } };
    std::ignore = store.internRecursionGroup(group);
    FAIL("SURVIVED: a group naming a type the store does not hold");
}

TEST_CASE("Contract.Store.guardPageLayoutIsWellFormed", "[.contract]")
{
    // A guard larger than MaximumGuardBytes is no layout the code can rely on: the store refuses to be made
    // with it.
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto const layout =
        isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                         .guardBytes = isoline::runtime::MaximumGuardBytes + 1 };
    [[maybe_unused]] auto const store =
        Store { StoreLimits {}, StoreServices { .allocator = allocator, .guardPageLayout = layout } };
    FAIL("SURVIVED: a store made with a guard past MaximumGuardBytes");
}

TEST_CASE("Contract.Store.grownMemoryKeepsItsTail", "[.contract]")
{
    // An embedder's memory that drops its tail when it grows breaks ILinearMemory's contract, which the store
    // checks after the grow: a refusal could not undo it.
    isoline::runtime::testing::endAtContractViolation();
    class Shedding final: public isoline::runtime::ILinearMemory
    {
      public:
        [[nodiscard]] std::span<std::byte> bytes() noexcept override
        {
            return std::span { _storage }.first(static_cast<std::size_t>(_size));
        }
        [[nodiscard]] std::span<std::byte const> bytes() const noexcept override
        {
            return std::span { _storage }.first(static_cast<std::size_t>(_size));
        }
        [[nodiscard]] uint64_t guardBytes() const noexcept override { return 0; }
        [[nodiscard]] uint64_t tailBytes() const noexcept override
        {
            return _size == 0 ? _storage.size() : 0;
        }
        /// Grows whatever tail the request asks for: it lies.
        [[nodiscard]] std::expected<void, Refusal> grow(
            isoline::runtime::GrowRequest const& request) noexcept override
        {
            _size = request.newBytes;
            return {};
        }

      private:
        std::vector<std::byte> _storage = std::vector<std::byte>(64);
        uint64_t _size = 0;
    };
    class SheddingAllocator final: public IMemoryAllocator
    {
      public:
        [[nodiscard]] std::expected<std::unique_ptr<isoline::runtime::ILinearMemory>, Refusal> allocate(
            isoline::runtime::MemoryRequest const& /*request*/) noexcept override
        {
            return std::make_unique<Shedding>();
        }
    };
    auto allocator = SheddingAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const address = store.addMemory(MemoryType { .limits = between(0, 4), .pageSizeLog2 = 0 });
    REQUIRE(address.has_value());
    std::ignore = store.growMemory(*address, 1);
    FAIL("SURVIVED: a memory grew past the tail its size needs");
}

TEST_CASE("Store.stepBudgetScopeLendsAndPutsBack")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxSteps = 10 }, StoreServices { .allocator = allocator } };
    auto const invocation = isoline::runtime::InvocationScope { store };
    // As many polls as go on, by the store and by a gate made before the scope, as a paused engine's was.
    auto gate = isoline::runtime::PollGate { store };
    auto const pollsLeft = [&store] {
        auto polls = 0;
        while (store.poll(PollSite::LoopBackEdge))
            ++polls;
        return polls;
    };
    REQUIRE(store.poll(PollSite::LoopBackEdge).has_value());
    REQUIRE(store.used(Limit::Steps) == 1);
    {
        auto const lent = isoline::runtime::StepBudgetScope { store, 4 };
        CHECK(gate.reload() == 4);
        REQUIRE(store.poll(PollSite::LoopBackEdge).has_value());
        {
            // At most the store's own limit, whatever is left outside.
            auto const inner = isoline::runtime::StepBudgetScope { store, 1000 };
            CHECK(gate.reload() == 10);
            CHECK(pollsLeft() == 10);
        }
        CHECK(pollsLeft() == 3);
        auto const none = isoline::runtime::StepBudgetScope { store, 0 };
        CHECK(pollsLeft() == 0);
    }
    CHECK(store.used(Limit::Steps) == 1);
    CHECK(gate.reload() == 9);
}

TEST_CASE("Contract.Store.stepBudgetScopeNeedsARunningBudget", "[.contract]")
{
    // Outside every call the next one would begin a budget of its own, and the lent one bound nothing.
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    std::ignore = isoline::runtime::StepBudgetScope { store, 1 };
    FAIL("SURVIVED: a step budget lent outside every call");
}

TEST_CASE("Contract.Store.stepBudgetScopeNeedsASettledBudget", "[.contract]")
{
    // While generated code holds the steps left, the store's count is stale, and would be put back so.
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto gate = isoline::runtime::PollGate { store };
    {
        auto const invocation = isoline::runtime::InvocationScope { store };
        std::ignore = gate.lend();
        std::ignore = isoline::runtime::StepBudgetScope { store, 1 };
    }
    FAIL("SURVIVED: a step budget lent while generated code held one");
}

TEST_CASE("Contract.Store.lentBudgetForbidsStorePolls", "[.contract]")
{
    // While the budget is lent the store's step count is stale: a poll through it would charge
    // against steps generated code has taken already.
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto gate = isoline::runtime::PollGate { store };
    std::ignore = gate.lend();
    REQUIRE(store.budgetState() == BudgetState::Lent);
    std::ignore = store.poll(PollSite::LoopBackEdge);
    FAIL("SURVIVED: a store poll while the budget was lent");
}

TEST_CASE("Contract.Store.lentBudgetForbidsChargingFrames", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto gate = isoline::runtime::PollGate { store };
    std::ignore = gate.lend();
    std::ignore = store.chargeFrame(1);
    FAIL("SURVIVED: a frame charged through the store while the budget was lent");
}

TEST_CASE("Contract.Store.invocationEndsSettled", "[.contract]")
{
    // An invocation that ends with its budget lent has skipped a settle on its way out: the steps and stack
    // values generated code counted down are lost, so its scope refuses to end there.
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto gate = isoline::runtime::PollGate { store };
    {
        auto const scope = isoline::runtime::InvocationScope { store };
        std::ignore = gate.lend();
    }
    FAIL("SURVIVED: an invocation ended with its budget lent");
}

TEST_CASE("Contract.Store.lentBudgetForbidsReleasingFrames", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    REQUIRE(store.chargeFrame(1).has_value());
    auto gate = isoline::runtime::PollGate { store };
    std::ignore = gate.lend();
    store.releaseFrame(1);
    FAIL("SURVIVED: a frame released through the store while the budget was lent");
}

TEST_CASE("Contract.Store.bindOnlyModuleFunctions", "[.contract]")
{
    // A host function's row keeps null code: compiled call_indirect takes that for CallHost.
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {},
                         StoreServices { .allocator = allocator, .dispatchRows = keptDispatchRows() } };
    auto const host = store.addHostFunction(FuncType {}, isoline::runtime::makeHostFunction(NoHost));
    REQUIRE(host.has_value());
    auto const code = 1;
    auto const entries = std::array { DispatchEntry { .code = &code } };
    store.bindDispatch(*host, 0, entries, nullptr);
    FAIL("SURVIVED: a host function's dispatch row bound to code");
}

TEST_CASE("Contract.Store.bindOnlyExistingFunctions", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {},
                         StoreServices { .allocator = allocator, .dispatchRows = keptDispatchRows() } };
    auto const code = 1;
    auto const entries = std::array { DispatchEntry { .code = &code } };
    store.bindDispatch(0, 0, entries, nullptr);
    FAIL("SURVIVED: a dispatch row bound past the last function");
}

TEST_CASE("Contract.Store.bindOnlyTheInstancesOwnFunctions", "[.contract]")
{
    // An instance's executor binds the functions its instance defines; one it imports keeps the row its
    // own instance's executor bound, with that instance's context.
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {},
                         StoreServices { .allocator = allocator, .dispatchRows = keptDispatchRows() } };
    REQUIRE(store.reserveFunctions(1).has_value());
    auto const imported = store.addModuleFunction(store.internType(FuncType {}), 0, 0);
    auto const code = 1;
    auto const entries = std::array { DispatchEntry { .code = &code } };
    store.bindDispatch(imported, 1, entries, nullptr);
    FAIL("SURVIVED: an instance bound a function another instance defines");
}

TEST_CASE("Contract.Store.bindOnlyTheInstancesRun", "[.contract]")
{
    // An executor binds the whole run of its instance's own functions, from code index 0: a run that starts
    // elsewhere is not the one the entries are indexed for.
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {},
                         StoreServices { .allocator = allocator, .dispatchRows = keptDispatchRows() } };
    auto const typeId = store.internType(FuncType {});
    REQUIRE(store.reserveFunctions(3).has_value());
    std::ignore = store.addModuleFunction(typeId, 0, 0);
    auto const second = store.addModuleFunction(typeId, 0, 1);
    std::ignore = store.addModuleFunction(typeId, 0, 2);
    auto const code = 1;
    auto const entries = std::array { DispatchEntry { .code = &code }, DispatchEntry { .code = &code } };
    store.bindDispatch(second, 0, entries, nullptr);
    FAIL("SURVIVED: an instance's functions bound from past their first");
}

TEST_CASE("Contract.Store.bindOnlyAnUnbrokenRun", "[.contract]")
{
    // An instance's own functions are one run of addresses by code index (allocateFunctions()): a run whose
    // ends are the instance's but whose interior is another's is no such run. Checked in debug builds only
    // (DispatchRunCheck), which bind every row without it.
    if constexpr (isoline::runtime::ThisBuildChecksDispatchRuns
                  == isoline::runtime::DispatchRunCheck::Skipped)
        SKIP("a release build checks only the run's ends");
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {},
                         StoreServices { .allocator = allocator, .dispatchRows = keptDispatchRows() } };
    auto const typeId = store.internType(FuncType {});
    REQUIRE(store.reserveFunctions(3).has_value());
    auto const first = store.addModuleFunction(typeId, 0, 0);
    std::ignore = store.addModuleFunction(typeId, 1, 0);
    std::ignore = store.addModuleFunction(typeId, 0, 2);
    auto const code = 1;
    auto const entries = std::array { DispatchEntry { .code = &code },
                                      DispatchEntry { .code = &code },
                                      DispatchEntry { .code = &code } };
    store.bindDispatch(first, 0, entries, nullptr);
    FAIL("SURVIVED: a run bound across another instance's function");
}

TEST_CASE("Contract.Store.bindOnlyWhereRowsAreKept", "[.contract]")
{
    // A store that omits the rows has none to bind.
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const function = store.addModuleFunction(store.internType(FuncType {}), 0, 0);
    auto const code = 1;
    auto const entries = std::array { DispatchEntry { .code = &code } };
    store.bindDispatch(function, 0, entries, nullptr);
    FAIL("SURVIVED: a dispatch row bound on a store that omits them");
}

namespace
{

/// (rec (type (func (param (ref null $b)))) (type $b (func (result (ref null $a))))) at type index
/// @p first: two function types naming each other, by their indices in the module.
constexpr std::array<uint8_t, 12> mutualFunctionsAt(uint8_t first)
{
    return { 0x4E, 0x02, 0x60, 0x01, 0x63, static_cast<uint8_t>(first + 1),
             0x00, 0x60, 0x00, 0x01, 0x63, first };
}

/// The same two types at each other's positions: (rec (type (func (result (ref null 1))))
/// (type (func (param (ref null 0))))).
constexpr auto SwappedMutualFunctions =
    std::to_array<uint8_t>({ 0x4E, 0x02, 0x60, 0x00, 0x01, 0x63, 0x01, 0x60, 0x01, 0x63, 0x00, 0x00 });

/// (rec (type (func)) (type (func))): two types equal in shape to a bare (func).
constexpr auto TwoEmptyFunctions = std::to_array<uint8_t>({ 0x4E, 0x02, 0x60, 0x00, 0x00, 0x60, 0x00, 0x00 });

/// (type (func)), without a rec: a recursion group of one.
constexpr auto EmptyFunction = std::to_array<uint8_t>({ 0x60, 0x00, 0x00 });

/// (rec): a recursion group of no types.
constexpr auto EmptyGroup = std::to_array<uint8_t>({ 0x4E, 0x00 });

/// A module of the type section entries @p entries, in order.
ModuleBuilder moduleOfTypes(std::initializer_list<std::span<uint8_t const>> entries)
{
    auto builder = ModuleBuilder {};
    for (auto const entry: entries)
        builder.typeEntry(std::vector(entry.begin(), entry.end()));
    return builder;
}

} // namespace

TEST_CASE("Store.twoModulesShareGroupTypeIds")
{
    auto limited = LimitedStore { StoreLimits {} };
    auto& store = limited.store();
    auto const typesOf = [&](ModuleBuilder const& builder) {
        auto const instance = limited.instantiate(builder);
        REQUIRE(instance.has_value());
        return store.moduleInstance(*instance).types;
    };
    // One module declares the group, then (func); another (func), then the group: equal TypeIds position
    // by position, whatever the type indices.
    auto const first = typesOf(moduleOfTypes({ mutualFunctionsAt(0), EmptyFunction }));
    REQUIRE(first.size() == 3);
    CHECK(first == std::vector<isoline::runtime::TypeId> { 0, 1, 2 });
    auto const second = typesOf(moduleOfTypes({ EmptyFunction, mutualFunctionsAt(1) }));
    CHECK(second == std::vector<isoline::runtime::TypeId> { 2, 0, 1 });
    CHECK(store.typeCount() == 3);
    // The interned group names its own types by TypeId.
    auto const& takes = store.type(first[0]);
    REQUIRE(takes.params.size() == 1);
    CHECK(takes.params.front().heap.typeIndex == first[1]);
    auto const& returns = store.type(first[1]);
    REQUIRE(returns.results.size() == 1);
    CHECK(returns.results.front().heap.typeIndex == first[0]);
    // The same types at each other's positions are another group, and so are two types shaped like (func)
    // in one group: neither shares a TypeId with what came before.
    CHECK(typesOf(moduleOfTypes({ SwappedMutualFunctions }))
          == std::vector<isoline::runtime::TypeId> { 3, 4 });
    CHECK(typesOf(moduleOfTypes({ TwoEmptyFunctions, TwoEmptyFunctions }))
          == std::vector<isoline::runtime::TypeId> { 5, 6, 5, 6 });
    CHECK(store.typeCount() == 7);
}

TEST_CASE("Store.emptyRecursionGroupDefinesNoType")
{
    // (rec) is a valid group of no types: it takes no type index, and the types around it keep theirs.
    auto limited = LimitedStore { StoreLimits {} };
    auto& store = limited.store();
    auto const instance = limited.instantiate(moduleOfTypes({ EmptyGroup, EmptyFunction, EmptyGroup }));
    REQUIRE(instance.has_value());
    auto const& types = store.moduleInstance(*instance).types;
    REQUIRE(types.size() == 1);
    CHECK(store.type(types.front()) == FuncType {});
}

TEST_CASE("Store.functionTypesWithoutGarbageCollectionKeepTheirIdentity")
{
    // Without GC every type is a final function type in a group of its own: equal types share their
    // TypeId across modules and the host, exactly as call_indirect and import matching compare them.
    auto limited = LimitedStore { StoreLimits {} };
    auto& store = limited.store();
    auto const typeOf = [&](ModuleBuilder const& builder, uint32_t index) {
        auto validated = isoline::validate::ValidatedModule::load(
            builder.build(), isoline::FeatureSet::wasm2(), isoline::binary::DecodeLimits {});
        REQUIRE(validated.has_value());
        auto executor = isoline::reference::ReferenceInterpreter {};
        auto const instance = isoline::runtime::instantiate(store, executor, std::move(*validated), {});
        REQUIRE(instance.has_value());
        return store.moduleInstance(*instance).types.at(index);
    };
    auto const takesI32 = FuncType { .params = { isoline::binary::I32 }, .results = {} };
    auto one = ModuleBuilder {};
    one.type(takesI32);
    auto other = ModuleBuilder {};
    other.type(FuncType {})
        .type(FuncType { .params = {}, .results = { isoline::binary::I64 } })
        .type(takesI32);
    auto const id = typeOf(one, 0);
    CHECK(typeOf(other, 2) == id);
    CHECK(typeOf(other, 0) != id);
    CHECK(store.findType(takesI32) == id);
    auto const host = store.addHostFunction(takesI32, isoline::runtime::makeHostFunction(NoHost));
    REQUIRE(host.has_value());
    CHECK(store.function(*host).typeId == id);
    CHECK(store.internType(FuncType {}) == typeOf(other, 0));
    // A type one module names by its TypeId is the same type in every module.
    auto const& subType = store.subType(id);
    CHECK(subType.finality == isoline::binary::Finality::Final);
    CHECK_FALSE(subType.supertype.has_value());
}

TEST_CASE("Store.groupChargesTypeUnits")
{
    using isoline::binary::ArrayType;
    using isoline::binary::FieldType;
    using isoline::binary::StructType;
    using isoline::binary::SubType;
    // A struct type costs 1 + its fields, an array type 2, a function type 1 + its params and results.
    auto const structure = SubType { .composite = StructType { .fields = std::vector(3, FieldType {}) } };
    auto const array = SubType { .composite = ArrayType {} };
    auto const function = SubType { .composite = FuncType { .params = { isoline::binary::I32 },
                                                            .results = { isoline::binary::I32 } } };
    CHECK(Store::typeUnits(structure, 0) == 4);
    CHECK(Store::typeUnits(array, 0) == 2);
    CHECK(Store::typeUnits(function, 0) == 3);
    auto const group = std::vector { structure, array, function };
    CHECK(Store::typeUnits(group, std::vector<uint32_t>(3, 0)) == 9);

    // A new group charges all its types at once; a group the store holds already charges nothing.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxTypes = 10 }, StoreServices { .allocator = allocator } };
    auto const interned = store.internRecursionGroup(group);
    REQUIRE(interned.has_value());
    CHECK(*interned == 0);
    CHECK(store.typeCount() == 3);
    CHECK(store.used(Limit::Types) == 9);
    CHECK(store.internRecursionGroup(group) == interned);
    CHECK(store.findRecursionGroup(group) == interned);
    CHECK(store.used(Limit::Types) == 9);
    // What fits is added; a group past what is left is refused whole, the store's types as they were.
    auto const empty = std::vector { SubType { .composite = StructType {} } };
    CHECK(store.internRecursionGroup(empty) == 3U);
    CHECK(store.used(Limit::Types) == 10);
    auto const pair = std::vector { array, array };
    CHECK(store.internRecursionGroup(pair) == std::unexpected { LimitExceeded { Limit::Types } });
    CHECK(store.findRecursionGroup(pair) == std::nullopt);
    CHECK(store.typeCount() == 4);
    CHECK(store.used(Limit::Types) == 10);
    // So is one whose records are more than the store's instances may take.
    auto const needed = store.used(Limit::InstanceBytes);
    auto tight =
        Store { StoreLimits { .maxInstanceBytes = needed - 1 }, StoreServices { .allocator = allocator } };
    REQUIRE(tight.internRecursionGroup(group) == 0U);
    auto const held = tight.used(Limit::InstanceBytes);
    CHECK(tight.internRecursionGroup(empty) == std::unexpected { LimitExceeded { Limit::InstanceBytes } });
    CHECK(tight.findRecursionGroup(empty) == std::nullopt);
    CHECK(tight.typeCount() == 3);
    CHECK(tight.used(Limit::InstanceBytes) == held);

    // Instantiation charges a module's groups the same way, before it interns any.
    auto limited = LimitedStore { StoreLimits { .maxTypes = 5 } };
    // (rec (type (struct (field i32) (field i32) (field i32))) (type (array i32))): 4 + 2 units.
    constexpr auto Aggregates = std::to_array<uint8_t>(
        { 0x4E, 0x02, 0x5F, 0x03, 0x7F, 0x00, 0x7F, 0x00, 0x7F, 0x00, 0x5E, 0x7F, 0x00 });
    auto const builder = moduleOfTypes({ Aggregates });
    CHECK(limitOf(limited.instantiate(builder)) == LimitExceeded { Limit::Types });
    CHECK(limited.store().typeCount() == 0);
    auto roomy = LimitedStore { StoreLimits { .maxTypes = 6 } };
    REQUIRE(roomy.instantiate(builder).has_value());
    CHECK(roomy.store().used(Limit::Types) == 6);
    CHECK(roomy.store().typeCount() == 2);
}

TEST_CASE("Store.displayDepthChargesTypeUnits")
{
    using isoline::binary::Finality;
    using isoline::binary::intraGroupReference;
    using isoline::binary::StructType;
    using isoline::binary::SubType;
    // A type's display holds depth + 1 TypeIds, and costs them (D10): (sub (struct)) 1, each sub type below
    // it one more than its supertype, whether that one is of its group, of the store, or of a group an
    // instantiation adds before it.
    auto const open = SubType { .finality = Finality::Open, .composite = StructType {} };
    auto const below = [&](uint32_t supertype) {
        auto type = open;
        type.supertype = supertype;
        return type;
    };
    CHECK(Store::typeUnits(open, 0) == 1);
    CHECK(Store::typeUnits(open, 5) == 6);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    // (rec t0 (sub t0) (sub t1)): depths 0, 1, 2.
    auto const chain = std::vector { open, below(intraGroupReference(0)), below(intraGroupReference(1)) };
    CHECK(store.subtypeDepths(chain) == std::vector<uint32_t> { 0, 1, 2 });
    REQUIRE(store.internRecursionGroup(chain) == 0U);
    CHECK(store.used(Limit::Types) == 1 + 2 + 3);
    for (auto const id: { 0U, 1U, 2U })
        CHECK(store.display(id).ancestors.size() == store.display(id).depth + 1);
    // (sub 2) of the store, then a type below a pending TypeId 4, at depth 3 + 1.
    auto const next = std::vector { below(2) };
    CHECK(store.subtypeDepths(next) == std::vector<uint32_t> { 3 });
    CHECK(store.subtypeDepths(std::vector { below(4) }, std::vector<uint32_t> { 7, 3 })
          == std::vector<uint32_t> { 4 });
    REQUIRE(store.internRecursionGroup(next) == 3U);
    CHECK(store.used(Limit::Types) == 6 + 4);
    CHECK(store.display(3).depth == 3);

    // Instantiation charges the same: (type (sub (struct))) (type (sub 0 (struct))) (type (sub 1 (struct)))
    // costs 1 + 2 + 3, each its own group, the later ones below types it has not interned yet.
    constexpr auto Root = std::to_array<uint8_t>({ 0x50, 0x00, 0x5F, 0x00 });
    constexpr auto BelowRoot = std::to_array<uint8_t>({ 0x50, 0x01, 0x00, 0x5F, 0x00 });
    constexpr auto BelowThat = std::to_array<uint8_t>({ 0x50, 0x01, 0x01, 0x5F, 0x00 });
    auto const builder = moduleOfTypes({ Root, BelowRoot, BelowThat });
    auto limited = LimitedStore { StoreLimits { .maxTypes = 5 } };
    CHECK(limitOf(limited.instantiate(builder)) == LimitExceeded { Limit::Types });
    CHECK(limited.store().typeCount() == 0);
    auto roomy = LimitedStore { StoreLimits { .maxTypes = 6 } };
    REQUIRE(roomy.instantiate(builder).has_value());
    CHECK(roomy.store().used(Limit::Types) == 6);
}

namespace
{

/// A reference supertype walk over the store's types, the display check's oracle: whether @p super
/// lies on the chain of declared supertypes from @p sub, @p sub included.
bool isOnSupertypeChain(Store const& store, isoline::runtime::TypeId sub, isoline::runtime::TypeId super)
{
    auto current = std::optional { sub };
    while (current)
    {
        if (*current == super)
            return true;
        current = store.subType(*current).supertype;
    }
    return false;
}

/// An open struct type of one field naming TypeId @p named, below TypeId @p supertype if given: distinct
/// for each @p named, so every one interns anew.
isoline::binary::SubType openStructNaming(isoline::runtime::TypeId named,
                                          std::optional<isoline::runtime::TypeId> supertype)
{
    using isoline::binary::FieldType;
    using isoline::binary::StorageType;
    return isoline::binary::SubType {
        .finality = isoline::binary::Finality::Open,
        .supertype = supertype,
        .composite =
            isoline::binary::StructType {
                .fields = { FieldType { .storage = StorageType { .packed = isoline::binary::PackedType::None,
                                                                 .value = isoline::binary::concreteRef(
                                                                     named, isoline::binary::Nullable::Yes) },
                                        .mutability = Mutability::Const } } }
    };
}

/// A fixed-seed xorshift64 generator, so that every run and every platform builds the same hierarchy.
class Xorshift
{
  public:
    /// A number below @p bound, which must not be 0.
    uint32_t below(uint32_t bound) noexcept
    {
        _state ^= _state << 13U;
        _state ^= _state >> 7U;
        _state ^= _state << 17U;
        return static_cast<uint32_t>(_state % bound);
    }

  private:
    uint64_t _state = 0x9E37'79B9'7F4A'7C15;
};

} // namespace

TEST_CASE("Store.displayCheckMatchesChainWalk")
{
    // A random forest of types, every one at depth 63 or less, each below a random earlier type or none;
    // then 10 000 random pairs, the display check against the walk up the declared supertypes.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto random = Xorshift {};
    REQUIRE(store.internRecursionGroup(std::array { isoline::binary::SubType {} }) == 0U);
    constexpr auto Types = uint32_t { 2'000 };
    for (auto const id: std::views::iota(uint32_t { 1 }, Types))
    {
        auto supertype = std::optional<isoline::runtime::TypeId> {};
        // One in eight starts a new chain; the rest extend a random type with room below it.
        if (random.below(8) != 0)
            if (auto const candidate = random.below(id); store.display(candidate).depth < 63)
                supertype = candidate;
        // Named type id - 1 makes the group distinct from every one before it.
        REQUIRE(store.internRecursionGroup(std::array { openStructNaming(id - 1, supertype) }) == id);
    }
    auto deepest = uint32_t { 0 };
    for (auto const id: std::views::iota(uint32_t { 0 }, Types))
    {
        auto const& display = store.display(id);
        REQUIRE(display.ancestors.size() == display.depth + 1);
        REQUIRE(display.ancestors.back() == id);
        deepest = std::max(deepest, display.depth);
    }
    CHECK(deepest >= 10);
    auto related = 0;
    for ([[maybe_unused]] auto const pair: std::views::iota(0, 10'000))
    {
        auto const sub = random.below(Types);
        // Half the pairs ask about an ancestor, so that both answers are well represented.
        auto const& ancestors = store.display(sub).ancestors;
        auto const super = random.below(2) == 0
                               ? ancestors[random.below(static_cast<uint32_t>(ancestors.size()))]
                               : random.below(Types);
        auto const expected = isOnSupertypeChain(store, sub, super);
        related += expected ? 1 : 0;
        INFO("sub " << sub << " super " << super);
        REQUIRE(store.isTypeSubtype(sub, super) == expected);
    }
    CHECK(related > 4'000);
    CHECK(related < 9'000);
    // Every type is its own subtype, at its own depth.
    for (auto const id: std::views::iota(uint32_t { 0 }, Types))
        REQUIRE(store.isTypeSubtype(id, id));
    // A TypeId not interned yet has no interned subtype.
    CHECK_FALSE(store.isTypeSubtype(0, Types));
}

TEST_CASE("Store.displaysStableAcrossReentrantIntern")
{
    // A host function the guest calls instantiates a module of 10 000 new types below one of its caller's:
    // a re-entrant intern, while the caller's frame runs. A display's address, taken in the host function
    // before, and its ancestors' storage, stay put across it.
    using isoline::binary::Nullable;
    using isoline::binary::testing::encodeValueType;
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    constexpr auto Root = std::to_array<uint8_t>({ 0x50, 0x00, 0x5F, 0x00 });
    constexpr auto BelowRoot = std::to_array<uint8_t>({ 0x50, 0x01, 0x00, 0x5F, 0x00 });
    constexpr auto NewTypes = uint32_t { 10'000 };
    // The host function's (func) is TypeId 0, so Root and BelowRoot get 1 and 2, the inner types 3 on.
    constexpr auto RootId = isoline::runtime::TypeId { 1 };
    constexpr auto BelowRootId = isoline::runtime::TypeId { 2 };
    // The inner module: Root and BelowRoot, the TypeIds of its caller's, then types 2 … 10 001, each
    // (sub 1 (struct (field (ref null <the one before>)))).
    auto inner = moduleOfTypes({ Root, BelowRoot });
    for (auto const index: std::views::iota(uint32_t { 2 }, NewTypes + 2))
    {
        auto entry = std::vector<uint8_t> { 0x50, 0x01, 0x01, 0x5F, 0x01 };
        auto const field = encodeValueType(isoline::binary::concreteRef(index - 1, Nullable::Yes));
        entry.insert(entry.end(), field.begin(), field.end());
        entry.push_back(0x00); // immutable
        inner.typeEntry(std::move(entry));
    }
    auto const innerModule = isoline::validate::ValidatedModule::load(
        inner.build(), isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
    REQUIRE(innerModule.has_value());

    struct Observed
    {
        isoline::runtime::TypeDisplay const* display = nullptr;
        isoline::runtime::TypeId const* ancestors = nullptr;
        std::vector<isoline::runtime::TypeId> before;
        bool isInstantiated = false;
    };
    auto observed = Observed {};
    auto const reenter =
        [&](isoline::runtime::HostContext&,
            std::span<isoline::runtime::Value const>,
            std::span<isoline::runtime::Value>) noexcept -> std::expected<void, isoline::runtime::Abrupt> {
        observed.display = &store.display(BelowRootId);
        observed.ancestors = observed.display->ancestors.data();
        observed.before = observed.display->ancestors;
        observed.isInstantiated =
            isoline::runtime::instantiate(store, interpreter, *innerModule, {}).has_value();
        return {};
    };
    auto const host = store.addHostFunction(FuncType {}, isoline::runtime::makeHostFunction(reenter));
    REQUIRE(host.has_value());
    // The caller: Root, BelowRoot and (func); its function 1 calls the imported host function.
    auto outer = moduleOfTypes({ Root, BelowRoot });
    outer.type(FuncType {}).importFunction("host", "reenter", 2).function(2, {}, { 0x10, 0x00 });
    auto const outerModule = isoline::validate::ValidatedModule::load(
        outer.build(), isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
    REQUIRE(outerModule.has_value());
    auto const caller = isoline::runtime::instantiate(
        store,
        interpreter,
        *outerModule,
        std::vector { isoline::runtime::ExternValue { .kind = ExternKind::Func, .address = *host } });
    REQUIRE(caller.has_value());
    REQUIRE(store.typeCount() == 3);
    REQUIRE(store.moduleInstance(*caller).types.at(0) == RootId);
    REQUIRE(store.moduleInstance(*caller).types.at(1) == BelowRootId);

    auto const outcome = isoline::runtime::invokeChecked(
        store, interpreter, store.moduleInstance(*caller).functions.at(1), {}, {});
    REQUIRE(outcome.outcome.has_value());
    REQUIRE(observed.isInstantiated);
    CHECK(store.typeCount() == NewTypes + 3);
    CHECK(&store.display(BelowRootId) == observed.display);
    CHECK(store.display(BelowRootId).ancestors.data() == observed.ancestors);
    CHECK(observed.display->ancestors == observed.before);
    CHECK(observed.display->depth == 1);
    CHECK(store.display(NewTypes + 2).ancestors
          == std::vector<isoline::runtime::TypeId> { RootId, BelowRootId, NewTypes + 2 });
    CHECK(store.isTypeSubtype(NewTypes + 2, RootId));
}

TEST_CASE("Store.finalityOrASupertypeSeparatesTypeIds")
{
    // A module's (sub (func)) is open, the host's (func) final: equal in shape, other types. A module's
    // (sub final (func)) is the host's; (sub 0 (func)) differs from both, by its supertype.
    auto limited = LimitedStore { StoreLimits {} };
    auto& store = limited.store();
    constexpr auto OpenFunction = std::to_array<uint8_t>({ 0x50, 0x00, 0x60, 0x00, 0x00 });
    constexpr auto FinalFunction = std::to_array<uint8_t>({ 0x4F, 0x00, 0x60, 0x00, 0x00 });
    constexpr auto BelowFirst = std::to_array<uint8_t>({ 0x50, 0x01, 0x00, 0x60, 0x00, 0x00 });
    auto const instance = limited.instantiate(moduleOfTypes({ OpenFunction, FinalFunction, BelowFirst }));
    REQUIRE(instance.has_value());
    auto const types = store.moduleInstance(*instance).types;
    REQUIRE(types.size() == 3);
    auto const host = store.addHostFunction(FuncType {}, isoline::runtime::makeHostFunction(NoHost));
    REQUIRE(host.has_value());
    auto const hostType = store.function(*host).typeId;
    CHECK(types[0] != hostType);
    CHECK(types[1] == hostType);
    CHECK(types[2] != types[0]);
    CHECK(types[2] != hostType);
    CHECK(store.typeCount() == 3);
    // Only the declared supertype relates them.
    CHECK(store.isTypeSubtype(types[2], types[0]));
    CHECK_FALSE(store.isTypeSubtype(types[0], types[2]));
    CHECK_FALSE(store.isTypeSubtype(hostType, types[0]));
    CHECK_FALSE(store.isTypeSubtype(types[0], hostType));
}

TEST_CASE("Store.groupLookupsStayLinearithmic")
{
    // A chain of 4 096 groups, each a struct naming the type before it, so every one is new and every
    // lookup compares against groups that differ from it. Instantiation looks each group up four times
    // (the store's and its own map while resolving, then the store's find and insert while interning), and
    // each lookup descends a red-black tree whose balanced inserts keep it near log2 n deep. At each node it
    // compares up to four types: libc++ orders the two groups both ways (key < node, then node < key;
    // libstdc++ asks one of them), and each order of two groups of one asks a < b and b < a. That makes
    // c = 4 * 4 = 16 comparisons per group and level, where a linear scan of the groups seen would make
    // n^2 / 2 (8.4 million here, 10 times the bound).
    constexpr auto Count = uint32_t { 4'096 };
    constexpr auto Log2Count = uint64_t { 12 };
    constexpr auto Bound = uint64_t { 16 } * Count * Log2Count;
    auto builder = ModuleBuilder {};
    builder.typeEntry({ 0x5F, 0x00 });
    for (auto const index: std::views::iota(uint32_t { 1 }, Count))
    {
        // (type (struct (field (ref null <index - 1>)))), the index as a LEB128 s33 heap type.
        auto entry = std::vector<uint8_t> { 0x5F, 0x01, 0x63 };
        auto const previous = index - 1;
        if (previous < 64)
            entry.push_back(static_cast<uint8_t>(previous));
        else
            entry.insert(
                entry.end(),
                { static_cast<uint8_t>(0x80 | (previous & 0x7F)), static_cast<uint8_t>(previous >> 7) });
        entry.push_back(0x00);
        builder.typeEntry(entry);
    }
    auto limited = LimitedStore { StoreLimits {} };
    REQUIRE(limited.instantiate(builder).has_value());
    auto const& store = limited.store();
    CHECK(store.typeCount() == Count);
    CHECK(store.groupComparisons() > 0);
    CHECK(store.groupComparisons() <= Bound);
    // A second instantiation finds every group: still no more than the bound.
    auto const before = store.groupComparisons();
    REQUIRE(limited.instantiate(builder).has_value());
    CHECK(store.typeCount() == Count);
    CHECK(store.groupComparisons() - before <= Bound);
}

TEST_CASE("Contract.Store.supertypeBeforeItsSubtype", "[.contract]")
{
    // A supertype is interned before its sub type, as validation's forward-use check makes it: a group
    // whose first type names its second as its supertype has no depth, and no display, to extend.
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const forward = isoline::binary::SubType { .finality = isoline::binary::Finality::Open,
                                                    .supertype = isoline::binary::intraGroupReference(1),
                                                    .composite = isoline::binary::StructType {} };
    auto const open = isoline::binary::SubType { .finality = isoline::binary::Finality::Open,
                                                 .supertype = std::nullopt,
                                                 .composite = isoline::binary::StructType {} };
    std::ignore = store.internRecursionGroup(std::array { forward, open });
    FAIL("SURVIVED: a group naming a later type of its own as a supertype");
}

namespace
{
/// What builds a store's collector (StoreServices::collector).
using CollectorFactory = std::unique_ptr<isoline::garbagecollection::ICollector> (*)();

/// The default collector's factory: the copying collector.
constexpr auto CopyingFactory =
    isoline::garbagecollection::CollectorTable[std::to_underlying(
                                                   isoline::garbagecollection::CollectorKind::Copying)]
        .factory;

/// A store with a struct type of an i8, an i64 and an anyref field (TypeId 0), and an array type of i32
/// elements (TypeId 1), its GC heap of @p maxGcHeapBytes.
struct AllocatingStore
{
    static constexpr auto StructType = isoline::runtime::TypeId { 0 };
    static constexpr auto ArrayType = isoline::runtime::TypeId { 1 };

    /// @param maxGcHeapBytes Its GC heap limit.
    /// @param collector What builds its collector.
    /// @param trigger Where its poll counter triggers; none when nullopt.
    explicit AllocatingStore(uint64_t maxGcHeapBytes = uint64_t { 1 } << 30,
                             CollectorFactory collector = CopyingFactory,
                             std::optional<isoline::runtime::testing::PollTrigger> trigger = {}):
        counter { trigger },
        store { StoreLimits { .maxGcHeapBytes = maxGcHeapBytes },
                StoreServices { .allocator = allocator, .pollObserver = &counter, .collector = collector } }
    {
        using isoline::binary::AbstractHeapType;
        using isoline::binary::FieldType;
        using isoline::binary::PackedType;
        using isoline::binary::StorageType;
        using isoline::binary::SubType;
        using isoline::binary::ValueKind;
        auto const anyRef =
            isoline::binary::ValueType { .kind = ValueKind::Ref, .heap = { .kind = AbstractHeapType::Any } };
        auto const structure =
            SubType { .composite = isoline::binary::StructType {
                          .fields = {
                              FieldType { .storage = { .packed = PackedType::I8 } },
                              FieldType { .storage = { .value = { .kind = ValueKind::I64 } } },
                              FieldType { .storage = { .value = anyRef } },
                          } } };
        auto const array = SubType { .composite = isoline::binary::ArrayType {} };
        REQUIRE(store.internRecursionGroup(std::vector { structure }) == StructType);
        REQUIRE(store.internRecursionGroup(std::vector { array }) == ArrayType);
    }

    HeapMemoryAllocator allocator;
    isoline::runtime::testing::PollCounter counter;
    Store store;
};

/// The @p bytes at @p offset into the object @p reference refers to.
template <typename Bits>
[[nodiscard]] Bits objectBits(Store const& store, Ref const& reference, uint64_t offset)
{
    auto bits = Bits {};
    std::memcpy(&bits, store.heap().at(reference.address) + offset, sizeof(bits));
    return bits;
}
} // namespace

TEST_CASE("Store.allocationWritesHeaderAndFields")
{
    auto allocating = AllocatingStore {};
    auto& store = allocating.store;
    auto fields = std::vector<isoline::runtime::Value> {
        I32 { 0x1'2345 },
        isoline::runtime::I64 { 0x0102'0304'0506'0708 },
        Ref { .heap = { .kind = isoline::binary::AbstractHeapType::None } }
    };
    auto const made = store.allocateStruct(AllocatingStore::StructType, fields);
    REQUIRE(made.has_value());
    CHECK(made->kind == RefKind::Struct);
    auto const& layout = store.objectLayouts().layoutOf(AllocatingStore::StructType);
    CHECK(objectBits<uint32_t>(store, *made, isoline::garbagecollection::ObjectTypeIdOffset)
          == AllocatingStore::StructType);
    // A packed field keeps the i32's low bits.
    CHECK(objectBits<uint8_t>(store, *made, layout.fieldOffsets[0]) == 0x45);
    CHECK(objectBits<uint64_t>(store, *made, layout.fieldOffsets[1]) == 0x0102'0304'0506'0708);
    CHECK(objectBits<uint64_t>(store, *made, layout.fieldOffsets[2])
          == isoline::runtime::referenceWord(std::get<Ref>(fields[2])));

    auto pending = std::vector<isoline::runtime::Value> { I32 { 7 } };
    auto const repeated = store.allocateArray(
        AllocatingStore::ArrayType, 3, { .fill = isoline::runtime::ArrayFill::Repeat }, pending);
    REQUIRE(repeated.has_value());
    CHECK(repeated->kind == RefKind::Array);
    CHECK(objectBits<uint32_t>(store, *repeated, isoline::garbagecollection::ArrayLengthOffset) == 3);
    for (auto const index: std::views::iota(0U, 3U))
        CHECK(
            objectBits<uint32_t>(store, *repeated, isoline::garbagecollection::ArrayHeaderBytes + (index * 4))
            == 7);
    auto const data = std::array { std::byte { 1 }, std::byte { 0 }, std::byte { 0 }, std::byte { 0 } };
    auto const copied = store.allocateArray(
        AllocatingStore::ArrayType, 1, { .fill = isoline::runtime::ArrayFill::Bytes, .bytes = data }, {});
    REQUIRE(copied.has_value());
    CHECK(objectBits<uint8_t>(store, *copied, isoline::garbagecollection::ArrayHeaderBytes) == 1);
}

TEST_CASE("Store.inlineWindowOpensOnlyForGeneratedCode")
{
    // A store no generated code reads keeps the view's limit at the bump pointer, zeroing nothing ahead: the
    // interpreters allocate as they did before inline allocation. Lending the view opens the window.
    auto allocating = AllocatingStore {};
    auto& store = allocating.store;
    auto fields = std::vector<isoline::runtime::Value> {
        I32 { 1 },
        isoline::runtime::I64 { 2 },
        Ref { .heap = { .kind = isoline::binary::AbstractHeapType::None } }
    };
    REQUIRE(store.allocateStruct(AllocatingStore::StructType, fields).has_value());
    CHECK(store.gcHeapView().limit == store.gcHeapView().bump);

    auto const& lent = store.lendHeapViewToGeneratedCode();
    CHECK(&lent == &store.gcHeapView());
    CHECK(lent.limit > lent.bump);
    CHECK(lent.limit - lent.bump <= isoline::runtime::InlineAllocationWindowBytes);
    // Every publish after keeps it open.
    REQUIRE(store.allocateStruct(AllocatingStore::StructType, fields).has_value());
    CHECK(lent.limit > lent.bump);
}

TEST_CASE("Store.defaultArraysAreZeroAroundTheInlineWindow")
{
    // allocateArray() leaves alone the bytes the inline window's publish zeroed ahead of the bump pointer,
    // and zeroes the rest: an array that ends past the window, or lands in a half a collection used before,
    // of dirty garbage, reads its defaults all the same.
    constexpr auto Limit = uint64_t { 256 } << 10;
    auto allocating = AllocatingStore { Limit };
    auto& store = allocating.store;
    std::ignore = store.lendHeapViewToGeneratedCode();
    for (auto const round: std::views::iota(0U, 400U))
    {
        auto dirt = std::vector<isoline::runtime::Value> { I32 { 0xFFFF'FFFFU } };
        REQUIRE(
            store
                .allocateArray(
                    AllocatingStore::ArrayType, 256, { .fill = isoline::runtime::ArrayFill::Repeat }, dirt)
                .has_value());
        auto const length = 1 + ((round * 997U) % 6'000U);
        auto const made = store.allocateArray(AllocatingStore::ArrayType, length, {}, {});
        REQUIRE(made.has_value());
        for (auto const index: std::views::iota(0U, length))
            REQUIRE(
                objectBits<uint32_t>(store, *made, isoline::garbagecollection::ArrayHeaderBytes + (index * 4))
                == 0);
    }
    CHECK(store.completedCollections() > 0);
}

TEST_CASE("Store.filledArraysZeroOnlyTheirHeaderAndPadding")
{
    // An array its fill writes in full (ArrayFill::Repeat, ArrayFill::Bytes) is zeroed only where the fill
    // does not reach: its header, and the padding past its last element, which reads zero even where the
    // array lands on dirty garbage of a half a collection used before.
    constexpr auto Limit = uint64_t { 256 } << 10;
    auto allocating = AllocatingStore { Limit };
    auto& store = allocating.store;
    std::ignore = store.lendHeapViewToGeneratedCode();
    auto const bytes = std::array { std::byte { 1 }, std::byte { 2 }, std::byte { 3 }, std::byte { 4 } };
    for (auto const round: std::views::iota(0U, 400U))
    {
        auto dirt = std::vector<isoline::runtime::Value> { I32 { 0xFFFF'FFFFU } };
        REQUIRE(
            store
                .allocateArray(
                    AllocatingStore::ArrayType, 255, { .fill = isoline::runtime::ArrayFill::Repeat }, dirt)
                .has_value());
        // An odd length of i32 elements: 4 bytes of padding past the last.
        auto const length = 1 + (2 * ((round * 997U) % 3'000U));
        auto value = std::vector<isoline::runtime::Value> { I32 { 7 } };
        auto const repeated = store.allocateArray(
            AllocatingStore::ArrayType, length, { .fill = isoline::runtime::ArrayFill::Repeat }, value);
        REQUIRE(repeated.has_value());
        auto const end = isoline::garbagecollection::ArrayHeaderBytes + (length * 4);
        REQUIRE(objectBits<uint32_t>(store, *repeated, end - 4) == 7);
        REQUIRE(objectBits<uint32_t>(store, *repeated, end) == 0);
        REQUIRE(objectBits<uint32_t>(store, *repeated, isoline::garbagecollection::ArrayLengthOffset)
                == length);
        auto const copied =
            store.allocateArray(AllocatingStore::ArrayType,
                                1,
                                { .fill = isoline::runtime::ArrayFill::Bytes, .bytes = bytes },
                                {});
        REQUIRE(copied.has_value());
        REQUIRE(objectBits<uint32_t>(store, *copied, isoline::garbagecollection::ArrayHeaderBytes + 4) == 0);
    }
    CHECK(store.completedCollections() > 0);
}

TEST_CASE("Store.inlineWindowGrowsWithTheZeroedMemoryAllocated")
{
    // A publish zeroes ahead twice the zeroed memory allocated since the last, at least
    // InlineAllocationMinimumWindowBytes: a long array its fill writes in full wants none, so it leaves the
    // window at the least; a default array, which an inline allocation could have taken, widens it.
    auto allocating = AllocatingStore {};
    auto& store = allocating.store;
    auto const& view = store.lendHeapViewToGeneratedCode();
    auto value = std::vector<isoline::runtime::Value> { I32 { 7 } };
    REQUIRE(store
                .allocateArray(
                    AllocatingStore::ArrayType, 2'000, { .fill = isoline::runtime::ArrayFill::Repeat }, value)
                .has_value());
    CHECK(view.limit - view.bump <= isoline::runtime::InlineAllocationMinimumWindowBytes);
    REQUIRE(store.allocateArray(AllocatingStore::ArrayType, 2'000, {}, {}).has_value());
    CHECK(view.limit - view.bump > isoline::runtime::InlineAllocationMinimumWindowBytes);
    CHECK(view.limit - view.bump <= isoline::runtime::InlineAllocationWindowBytes);
}

TEST_CASE("Store.allocationChargesStepsPerSixtyFourBytes")
{
    // D5: ceil(bytes / 64) steps at PollSite::Allocation, the object's size its layout's.
    auto allocating = AllocatingStore {};
    auto& store = allocating.store;
    auto const invocation = InvocationScope { store };
    // A header of 16 bytes and 100 i32 elements: 416 bytes, 7 steps.
    REQUIRE(store.allocateArray(AllocatingStore::ArrayType, 100, {}, {}).has_value());
    CHECK(store.used(Limit::Steps) == 7);
    // A header of 16 bytes and 12 elements: 64 bytes exactly, one step.
    REQUIRE(store.allocateArray(AllocatingStore::ArrayType, 12, {}, {}).has_value());
    CHECK(store.used(Limit::Steps) == 8);
    CHECK(allocating.counter.count(PollSite::Allocation) == 2);
    STATIC_CHECK(isoline::runtime::stepsCharged(isoline::runtime::StepCharge::PerAllocationUnit, 65) == 2);
}

TEST_CASE("Store.allocationPastLimitTrapsAllocationLimitExceeded")
{
    constexpr auto Limit = uint64_t { 256 } << 10;
    auto allocating = AllocatingStore { Limit };
    auto& store = allocating.store;
    // No half may hold more than half of the limit.
    auto const tooLarge = store.allocateArray(AllocatingStore::ArrayType, (Limit / 2) / 4, {}, {});
    REQUIRE_FALSE(tooLarge.has_value());
    CHECK(tooLarge.error().code == isoline::runtime::TrapCode::AllocationLimitExceeded);
    // Garbage never fills it: a collection reclaims what nothing reaches.
    for ([[maybe_unused]] auto const index: std::views::iota(0, 1'000))
        REQUIRE(store.allocateArray(AllocatingStore::ArrayType, 256, {}, {}).has_value());
    CHECK(store.completedCollections() > 0);
}

TEST_CASE("Store.collectionReserveIsChargedToTheLimit")
{
    // D4: both halves count against maxGcHeapBytes, so a guest holds at most half of it live.
    constexpr auto Limit = uint64_t { 256 } << 10;
    auto allocating = AllocatingStore { Limit };
    auto& store = allocating.store;
    auto held = std::array<isoline::runtime::Value, 2> { Ref {}, Ref {} };
    auto roots = isoline::garbagecollection::ValueSpanRoots { held };
    auto const registration =
        isoline::garbagecollection::RootSourceRegistration { store.rootSources(), roots };
    constexpr auto Elements = uint32_t { (48U << 10) / 4 };
    auto const first = store.allocateArray(AllocatingStore::ArrayType, Elements, {}, {});
    REQUIRE(first.has_value());
    held[0] = *first;
    auto const second = store.allocateArray(AllocatingStore::ArrayType, Elements, {}, {});
    REQUIRE(second.has_value());
    held[1] = *second;
    // 96 KiB live: a third 48 KiB fits no half of 128 KiB, however often it collects.
    auto const third = store.allocateArray(AllocatingStore::ArrayType, Elements, {}, {});
    REQUIRE_FALSE(third.has_value());
    CHECK(third.error().code == isoline::runtime::TrapCode::AllocationLimitExceeded);
    // The live arrays survived, moved or not.
    CHECK(std::get<Ref>(held[0]).kind == RefKind::Array);
    CHECK(store.heap().reservedBytes() <= Limit);
}

TEST_CASE("Store.stressCollectionsLeaveTheTriggerAlone")
{
    // A stress collection at every safepoint changes nothing but where objects lie: the real collections,
    // the trigger's, come at the same allocations as in a plain run, one more completed collection each.
    auto const collectionsPerAllocation = [](CollectorFactory collector) {
        auto allocating = AllocatingStore { uint64_t { 1 } << 30, collector };
        auto& store = allocating.store;
        auto const invocation = InvocationScope { store };
        auto counts = std::vector<uint64_t> {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, 600))
        {
            auto const before = store.completedCollections();
            REQUIRE(store.allocateArray(AllocatingStore::ArrayType, 1'000, {}, {}).has_value());
            counts.push_back(store.completedCollections() - before);
        }
        return counts;
    };
    auto const plain = collectionsPerAllocation(CopyingFactory);
    CHECK(std::ranges::count(plain, 1U) > 0);
    auto expected = plain;
    for (auto& count: expected)
        ++count;
    CHECK(collectionsPerAllocation(isoline::garbagecollection::testing::makeStressCollector) == expected);
}

TEST_CASE("Store.spentStressBudgetEndsTheStressSafepoints")
{
    // A StressCollector's schedule turns to Trigger once its budget is spent: the store reads it again after
    // each collection, so that its safepoints ask for no stress collection past the budget, and none is
    // counted as completed. Read once at construction, every safepoint counted one that collected nothing.
    auto allocating =
        AllocatingStore { uint64_t { 1 } << 30, [] {
                             return isoline::garbagecollection::testing::makeStressCollectorWithin(
                                 isoline::garbagecollection::testing::StressBudget {
                                     .units = 3 * isoline::garbagecollection::CollectionPollItems });
                         } };
    auto plain = AllocatingStore { uint64_t { 1 } << 30, CopyingFactory };
    auto const invocation = InvocationScope { allocating.store };
    auto const plainInvocation = InvocationScope { plain.store };
    for ([[maybe_unused]] auto const index: std::views::iota(0, 600))
    {
        REQUIRE(allocating.store.allocateArray(AllocatingStore::ArrayType, 1'000, {}, {}).has_value());
        REQUIRE(plain.store.allocateArray(AllocatingStore::ArrayType, 1'000, {}, {}).has_value());
    }
    CHECK(plain.store.completedCollections() > 0);
    CHECK(allocating.store.completedCollections() == plain.store.completedCollections() + 3);
}

namespace
{

/// The stress collector's factory: every allocation collects and moves every object.
constexpr auto StressFactory = isoline::garbagecollection::testing::makeStressCollector;

/// Allocates a struct of AllocatingStore::StructType whose i8 field is @p mark.
Ref markedStruct(Store& store, uint8_t mark)
{
    auto fields = std::vector<Value> { I32 { mark },
                                       isoline::runtime::I64 { 0 },
                                       Ref { .heap = { .kind = isoline::binary::AbstractHeapType::None } } };
    auto const made = store.allocateStruct(AllocatingStore::StructType, fields);
    REQUIRE(made.has_value());
    return *made;
}

/// The i8 field of the struct @p reference refers to, as markedStruct() wrote it.
uint8_t markOf(Store const& store, Ref const& reference)
{
    REQUIRE(reference.kind == RefKind::Struct);
    return objectBits<uint8_t>(
        store, reference, store.objectLayouts().layoutOf(AllocatingStore::StructType).fieldOffsets[0]);
}

/// Allocates @p count garbage arrays: under the stress collector, as many collections.
void allocateGarbage(Store& store, int count)
{
    for ([[maybe_unused]] auto const index: std::views::iota(0, count))
        REQUIRE(store.allocateArray(AllocatingStore::ArrayType, 4, {}, {}).has_value());
}

} // namespace

TEST_CASE("Store.globalsTablesSegmentsAreRoots")
{
    // Each object is reached by one path alone: a global, an anyref table, an externref table holding it
    // externalized, an exnref table through an exception's payload, and an element segment. Under the stress
    // collector every allocation moves them all, and each path must be updated.
    auto allocating = AllocatingStore { uint64_t { 1 } << 30, StressFactory };
    auto& store = allocating.store;
    auto const anyRef =
        isoline::binary::ValueType { .kind = isoline::binary::ValueKind::Ref,
                                     .heap = { .kind = isoline::binary::AbstractHeapType::Any } };
    auto const global =
        store.addGlobal(GlobalType { .type = anyRef, .mutability = Mutability::Var }, markedStruct(store, 1));
    auto const anyTable =
        store.addTable(TableType { .element = anyRef, .limits = atLeast(1) }, markedStruct(store, 2));
    REQUIRE(anyTable.has_value());
    auto externalized = markedStruct(store, 3);
    externalized.heap.kind = isoline::binary::AbstractHeapType::Extern;
    auto const externTable = store.addTable(
        TableType { .element = isoline::binary::ExternRef, .limits = atLeast(1) }, externalized);
    REQUIRE(externTable.has_value());
    auto const tag = store.addTag(store.internType(FuncType { .params = { anyRef }, .results = {} })).value();
    auto const exception = store.addException(tag, { markedStruct(store, 4) }).value();
    auto const exnTable = store.addTable(
        TableType { .element = isoline::binary::ExnRef, .limits = atLeast(1) }, exnRef(exception));
    REQUIRE(exnTable.has_value());
    auto segments = isoline::runtime::ModuleInstance {};
    segments.elements = { std::vector { markedStruct(store, 5) } };
    auto const instance = store.addModuleInstance(std::move(segments));

    allocateGarbage(store, 8);
    CHECK(store.completedCollections() >= 8);
    CHECK(markOf(store, std::get<Ref>(store.global(global).value())) == 1);
    CHECK(markOf(store, isoline::runtime::testing::elementsOf(store.table(*anyTable))[0]) == 2);
    auto const kept = isoline::runtime::testing::elementsOf(store.table(*externTable))[0];
    CHECK(kept.heap.kind == isoline::binary::AbstractHeapType::Extern);
    CHECK(markOf(store, kept) == 3);
    REQUIRE(store.isLiveException(exception));
    CHECK(markOf(store, std::get<Ref>(store.exception(exception).payload[0])) == 4);
    CHECK(markOf(store, (*store.moduleInstance(instance).elements[0])[0]) == 5);
}

TEST_CASE("Store.escapedExceptionPinsItsPayloadObjects")
{
    // An exception the host holds (escaped) keeps the objects its payload names, moved and updated.
    auto allocating = AllocatingStore { uint64_t { 1 } << 30, StressFactory };
    auto& store = allocating.store;
    auto const anyRef =
        isoline::binary::ValueType { .kind = isoline::binary::ValueKind::Ref,
                                     .heap = { .kind = isoline::binary::AbstractHeapType::Any } };
    auto const tag =
        store.addTag(store.internType(FuncType { .params = { anyRef, anyRef }, .results = {} })).value();
    // The payload is rooted while its second object allocates, which moves the first.
    auto payload = std::vector<Value> { Ref {}, Ref {} };
    {
        auto roots = isoline::garbagecollection::ValueSpanRoots { payload };
        auto const registration =
            isoline::garbagecollection::RootSourceRegistration { store.rootSources(), roots };
        payload[0] = markedStruct(store, 6);
        payload[1] = markedStruct(store, 7);
    }
    auto const exception = store.addException(tag, std::move(payload)).value();
    store.markEscaped(exnRef(exception));
    allocateGarbage(store, 4);
    REQUIRE(store.isLiveException(exception));
    auto const& kept = store.exception(exception).payload;
    CHECK(markOf(store, std::get<Ref>(kept[0])) == 6);
    CHECK(markOf(store, std::get<Ref>(kept[1])) == 7);
}

TEST_CASE("Store.exceptionArenaFullCollectsBoth")
{
    // A full exception arena collects the GC heap with it: one collection reclaims the unreached exceptions
    // and the garbage objects alike.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxExceptions = 2 }, StoreServices { .allocator = allocator } };
    auto const array = store
                           .internRecursionGroup(std::vector {
                               isoline::binary::SubType { .composite = isoline::binary::ArrayType {} } })
                           .value();
    auto const tag = store.addTag(store.internType(FuncType {})).value();
    REQUIRE(store.allocateArray(array, 64, {}, {}).has_value());
    REQUIRE(store.heap().usedBytes() > 0);
    REQUIRE(store.addException(tag, {}).has_value());
    REQUIRE(store.addException(tag, {}).has_value());
    auto const before = store.completedCollections();
    REQUIRE(store.addException(tag, {}).has_value());
    CHECK(store.completedCollections() == before + 1);
    CHECK(store.heap().usedBytes() == 0);
    CHECK(store.liveExceptions() == 1);
}

TEST_CASE("Store.instanceCallableAfterInterruptedCollection")
{
    // An interrupt stops a collection at its second poll, inside the roots of a wide anyref table: the
    // copying collector pauses. Interrupts are sticky, so the next call on the instance completes the
    // collection polling, observes the interrupt at once and traps Interrupted before its first guest
    // instruction, the collection still paused. Completed unpolled, as a host accessor does, every root
    // still reaches its object.
    auto allocating = AllocatingStore { uint64_t { 1 } << 30,
                                        CopyingFactory,
                                        isoline::runtime::testing::PollTrigger { .site = PollSite::Collection,
                                                                                 .ordinal = 2 } };
    auto& store = allocating.store;
    auto& counter = allocating.counter;
    counter.interruptAtTrigger(store.interrupter());
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = {}, .results = { isoline::binary::I32 } })
        .function(0, {}, { 0x41, 0x07 }); // i32.const 7
    auto const validated = isoline::validate::ValidatedModule::load(
        builder.build(), isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
    REQUIRE(validated.has_value());
    auto const instance = isoline::runtime::instantiate(store, interpreter, *validated, {});
    REQUIRE(instance.has_value());
    auto const function = store.moduleInstance(*instance).functions.at(0);

    auto const anyRef =
        isoline::binary::ValueType { .kind = isoline::binary::ValueKind::Ref,
                                     .heap = { .kind = isoline::binary::AbstractHeapType::Any } };
    auto const global =
        store.addGlobal(GlobalType { .type = anyRef, .mutability = Mutability::Var }, markedStruct(store, 1));
    constexpr auto TableSize = (4 * isoline::garbagecollection::CollectionPollItems) + 1;
    auto const table =
        store.addTable(TableType { .element = anyRef, .limits = atLeast(TableSize) }, markedStruct(store, 2));
    REQUIRE(table.has_value());
    allocateGarbage(store, 1);
    {
        auto const invocation = InvocationScope { store };
        auto const collected = store.collect(isoline::garbagecollection::CollectionCause::HostRequest);
        REQUIRE_FALSE(collected.has_value());
        CHECK(collected.error() == Trap { TrapCode::Interrupted });
    }
    REQUIRE(store.isCollectionPaused());
    REQUIRE(store.completedCollections() == 0);

    // An instantiation within an invocation the embedder holds open (a component call's) completes it polling
    // too, observes the interrupt and refuses with it, before it instantiates anything. Outside one, there is
    // no budget to poll against: it would complete the collection.
    {
        auto const held = SharedInvocationScope { store };
        auto const instances = store.moduleInstanceCount();
        auto const second = isoline::runtime::instantiate(store, interpreter, *validated, {});
        REQUIRE_FALSE(second.has_value());
        CHECK(second.error() == isoline::runtime::InstantiationError { Trap { TrapCode::Interrupted } });
        CHECK(store.moduleInstanceCount() == instances);
        CHECK(store.isCollectionPaused());
        CHECK(store.completedCollections() == 0);
    }

    auto results = std::array<Value, 1> { I32 { 0 } };
    auto const called = isoline::runtime::invokeChecked(store, interpreter, function, {}, results);
    REQUIRE_FALSE(called.outcome.has_value());
    CHECK(called.outcome.error() == isoline::runtime::Abrupt { Trap { TrapCode::Interrupted } });
    CHECK(counter.count(PollSite::FunctionEntry) == 0);
    CHECK(std::get<I32>(results[0]).bits == 0);
    CHECK(store.isCollectionPaused());
    CHECK(store.completedCollections() == 0);

    REQUIRE(store.completePausedCollection(isoline::garbagecollection::PollMode::None).has_value());
    CHECK_FALSE(store.isCollectionPaused());
    CHECK(store.completedCollections() == 1);
    CHECK(markOf(store, std::get<Ref>(store.global(global).value())) == 1);
    auto const elements = isoline::runtime::testing::elementsOf(store.table(*table));
    CHECK(markOf(store, elements.front()) == 2);
    CHECK(markOf(store, elements.back()) == 2);
    CHECK(elements.front().address == elements.back().address);
}

namespace
{

/// A poll counter's trigger at a collection's first poll, before its unit CollectionPollItems.
constexpr auto FirstCollectionPoll =
    isoline::runtime::testing::PollTrigger { .site = PollSite::Collection, .ordinal = 1 };

/// Adds a table of 3 × CollectionPollItems + 1 null anyrefs to @p store: a collection polls among its slots.
void addWideNullTable(Store& store)
{
    auto const nullableAnyRef =
        isoline::binary::ValueType { .kind = isoline::binary::ValueKind::Ref,
                                     .nullable = isoline::binary::Nullable::Yes,
                                     .heap = { .kind = isoline::binary::AbstractHeapType::Any } };
    REQUIRE(store
                .addTable(TableType { .element = nullableAnyRef,
                                      .limits = atLeast((3 * isoline::garbagecollection::CollectionPollItems)
                                                        + 1) },
                          Ref { .heap = { .kind = isoline::binary::AbstractHeapType::None } })
                .has_value());
}

/// Collects @p allocating's store at a host's request within an invocation, an interrupt raised at its first
/// collection poll, and checks that the collection stopped there: Interrupted, uncompleted.
void checkCollectionStopsAtItsFirstPoll(AllocatingStore& allocating)
{
    auto& store = allocating.store;
    allocating.counter.interruptAtTrigger(store.interrupter());
    auto const invocation = InvocationScope { store };
    auto const collected = store.collect(isoline::garbagecollection::CollectionCause::HostRequest);
    REQUIRE_FALSE(collected.has_value());
    CHECK(collected.error() == Trap { TrapCode::Interrupted });
    CHECK(allocating.counter.count(PollSite::Collection) == 1);
    CHECK(store.completedCollections() == 0);
}

} // namespace

TEST_CASE("Store.allocationStoresEveryStorageKind")
{
    // A struct of an i16, an f32, an f64 and a v128 field keeps each value's bits as its storage kind holds
    // them; an array of nullable anyrefs, filled by default, holds null in every element.
    using isoline::binary::FieldType;
    using isoline::binary::PackedType;
    using isoline::binary::SubType;
    using isoline::binary::ValueKind;
    auto allocating = AllocatingStore {};
    auto& store = allocating.store;
    auto const structure =
        SubType { .composite = isoline::binary::StructType {
                      .fields = {
                          FieldType { .storage = { .packed = PackedType::I16 } },
                          FieldType { .storage = { .value = { .kind = ValueKind::F32 } } },
                          FieldType { .storage = { .value = { .kind = ValueKind::F64 } } },
                          FieldType { .storage = { .value = { .kind = ValueKind::V128 } } },
                      } } };
    auto const nullableAnyRef =
        isoline::binary::ValueType { .kind = ValueKind::Ref,
                                     .nullable = isoline::binary::Nullable::Yes,
                                     .heap = { .kind = isoline::binary::AbstractHeapType::Any } };
    auto const array =
        SubType { .composite =
                      isoline::binary::ArrayType { .element = { .storage = { .value = nullableAnyRef } } } };
    auto const structType = store.internRecursionGroup(std::vector { structure }).value();
    auto const arrayType = store.internRecursionGroup(std::vector { array }).value();

    auto fields =
        std::vector<Value> { I32 { 0x1'2345 },
                             isoline::runtime::F32 { 0x3F80'0000 },
                             isoline::runtime::F64 { 0x4000'0000'0000'0001 },
                             isoline::runtime::V128 { { 0x0102'0304'0506'0708, 0x1112'1314'1516'1718 } } };
    auto const made = store.allocateStruct(structType, fields);
    REQUIRE(made.has_value());
    auto const& offsets = store.objectLayouts().layoutOf(structType).fieldOffsets;
    // A packed field keeps the i32's low bits.
    CHECK(objectBits<uint16_t>(store, *made, offsets[0]) == 0x2345);
    CHECK(objectBits<uint32_t>(store, *made, offsets[1]) == 0x3F80'0000);
    CHECK(objectBits<uint64_t>(store, *made, offsets[2]) == 0x4000'0000'0000'0001);
    CHECK(objectBits<uint64_t>(store, *made, offsets[3]) == 0x0102'0304'0506'0708);
    CHECK(objectBits<uint64_t>(store, *made, offsets[3] + 8) == 0x1112'1314'1516'1718);

    auto const nulls = store.allocateArray(arrayType, 3, {}, {});
    REQUIRE(nulls.has_value());
    auto const& layout = store.objectLayouts().layoutOf(arrayType);
    auto const null = Ref { .heap = { .kind = isoline::binary::AbstractHeapType::None } };
    for (auto const index: std::views::iota(0U, 3U))
        CHECK(objectBits<uint64_t>(store, *nulls, layout.fixedBytes + (index * layout.elementBytes))
              == isoline::runtime::referenceWord(null));
}

TEST_CASE("Store.objectTypeAtRefusesAWordNamingNoType")
{
    // An offset within an array's elements, aligned as an object is, reads their bits where a header's type
    // would lie: a word naming no type of the store is no object's.
    auto allocating = AllocatingStore {};
    auto& store = allocating.store;
    auto pending = std::vector<Value> { I32 { 0xFFFF'FFFF } };
    auto const array = store.allocateArray(
        AllocatingStore::ArrayType, 8, { .fill = isoline::runtime::ArrayFill::Repeat }, pending);
    REQUIRE(array.has_value());
    STATIC_CHECK(isoline::garbagecollection::ArrayHeaderBytes % isoline::garbagecollection::ObjectHeaderBytes
                 == 0);
    CHECK(store.objectTypeAt(array->address) == AllocatingStore::ArrayType);
    CHECK_FALSE(
        store.objectTypeAt(array->address + isoline::garbagecollection::ArrayHeaderBytes).has_value());
    // Nor is an offset no header may begin at: a misaligned one, one past the last object, one in the other
    // half.
    CHECK_FALSE(store.objectTypeAt(array->address + 1).has_value());
    CHECK_FALSE(store.objectTypeAt(store.heap().bumpOffset()).has_value());
    CHECK_FALSE(store.objectTypeAt(array->address ^ isoline::garbagecollection::HalfBit).has_value());
}

TEST_CASE("Store.allocationOfAnEmptyByteArrayCopiesNothing")
{
    // ArrayFill::Bytes of no element: no bytes to copy, only the header.
    auto allocating = AllocatingStore {};
    auto& store = allocating.store;
    auto const empty = store.allocateArray(
        AllocatingStore::ArrayType, 0, { .fill = isoline::runtime::ArrayFill::Bytes }, {});
    REQUIRE(empty.has_value());
    CHECK(objectBits<uint32_t>(store, *empty, isoline::garbagecollection::ArrayLengthOffset) == 0);
}

TEST_CASE("Store.heldInvocationPollsAllocationsAndCollections")
{
    // An invocation the embedder holds open (SharedInvocationScope) has a budget, as a call has: an
    // allocation in it polls, and so does a collection, which an interrupt at its first poll stops.
    auto allocating = AllocatingStore { uint64_t { 1 } << 30, CopyingFactory, FirstCollectionPoll };
    auto& store = allocating.store;
    addWideNullTable(store);
    auto const held = SharedInvocationScope { store };
    REQUIRE(store.allocateArray(AllocatingStore::ArrayType, 4, {}, {}).has_value());
    CHECK(allocating.counter.count(PollSite::Allocation) == 1);
    allocating.counter.interruptAtTrigger(store.interrupter());
    auto const collected = store.collect(isoline::garbagecollection::CollectionCause::HostRequest);
    REQUIRE_FALSE(collected.has_value());
    CHECK(collected.error() == Trap { TrapCode::Interrupted });
    CHECK(allocating.counter.count(PollSite::Collection) == 1);
}

TEST_CASE("Store.collectionOutsideAnInvocationPollsNothing")
{
    // A host's collection outside any invocation has no budget to poll against: an interrupt already raised
    // stops none of its polls, and it completes.
    auto allocating = AllocatingStore { uint64_t { 1 } << 30, CopyingFactory, FirstCollectionPoll };
    auto& store = allocating.store;
    addWideNullTable(store);
    store.interrupter()->interrupt();
    REQUIRE(store.collect(isoline::garbagecollection::CollectionCause::HostRequest).has_value());
    CHECK(allocating.counter.count(PollSite::Collection) == 0);
    CHECK(store.completedCollections() == 1);
    CHECK_FALSE(store.isCollectionPaused());
}

TEST_CASE("Store.interruptAmongEveryRootSourceStopsTheCollection")
{
    // Each root source of the store, wide enough that a collection's first poll comes among its roots: an
    // interrupt there stops the collection at once.
    SECTION("escaped exceptions")
    {
        auto allocating = AllocatingStore { uint64_t { 1 } << 30, CopyingFactory, FirstCollectionPoll };
        auto& store = allocating.store;
        auto const tag = store.addTag(store.internType(FuncType {})).value();
        for ([[maybe_unused]] auto const index:
             std::views::iota(uint64_t { 0 }, isoline::garbagecollection::CollectionPollItems + 1))
        {
            auto const added = store.addException(tag, {});
            REQUIRE(added.has_value());
            store.markEscaped(exnRef(*added));
        }
        checkCollectionStopsAtItsFirstPoll(allocating);
        CHECK(store.liveExceptions() == isoline::garbagecollection::CollectionPollItems + 1);
    }
    SECTION("globals")
    {
        auto allocating = AllocatingStore { uint64_t { 1 } << 30, CopyingFactory, FirstCollectionPoll };
        auto& store = allocating.store;
        for ([[maybe_unused]] auto const index:
             std::views::iota(uint64_t { 0 }, isoline::garbagecollection::CollectionPollItems + 1))
            std::ignore = store.addGlobal(
                GlobalType { .type = isoline::binary::I32, .mutability = Mutability::Const }, I32 { 0 });
        checkCollectionStopsAtItsFirstPoll(allocating);
    }
    SECTION("element segments")
    {
        // A passive segment of CollectionPollItems + 1 references to function 0.
        auto allocating = AllocatingStore { uint64_t { 1 } << 30, CopyingFactory, FirstCollectionPoll };
        auto& store = allocating.store;
        auto segment = std::vector<uint8_t> { 0x01, 0x00 };
        std::ranges::copy(
            isoline::binary::testing::encodeU32(isoline::garbagecollection::CollectionPollItems + 1),
            std::back_inserter(segment));
        segment.resize(segment.size() + isoline::garbagecollection::CollectionPollItems + 1, 0x00);
        auto builder = ModuleBuilder {};
        builder.type(FuncType {}).function(0, {}, {}).element(segment);
        auto const validated = isoline::validate::ValidatedModule::load(
            builder.build(), isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
        REQUIRE(validated.has_value());
        auto interpreter = isoline::reference::ReferenceInterpreter {};
        REQUIRE(isoline::runtime::instantiate(store, interpreter, *validated, {}).has_value());
        checkCollectionStopsAtItsFirstPoll(allocating);
    }
}

TEST_CASE("Store.stoppedAllocationReservesNothing")
{
    // Every stop on an allocation's way to its bytes fails it with the stop's trap, and nothing is reserved:
    // its poll, a stress collection, and the real collection a due trigger or a full heap starts.
    auto const reservesNothing = [](AllocatingStore& allocating, auto const& allocate) {
        auto& store = allocating.store;
        auto const used = store.heap().usedBytes();
        auto const invocation = InvocationScope { store };
        auto const made = allocate(store);
        REQUIRE_FALSE(made.has_value());
        CHECK(made.error() == Trap { TrapCode::Interrupted });
        CHECK(store.heap().usedBytes() == used);
    };
    auto const allocateStruct = [](Store& store) {
        auto fields =
            std::vector<Value> { I32 { 0 },
                                 isoline::runtime::I64 { 0 },
                                 Ref { .heap = { .kind = isoline::binary::AbstractHeapType::None } } };
        return store.allocateStruct(AllocatingStore::StructType, fields);
    };
    SECTION("its poll")
    {
        auto allocating = AllocatingStore {};
        allocating.store.interrupter()->interrupt();
        reservesNothing(allocating, allocateStruct);
        CHECK(allocating.counter.count(PollSite::Allocation) == 1);
    }
    SECTION("a stress collection")
    {
        auto allocating = AllocatingStore { uint64_t { 1 } << 30, StressFactory, FirstCollectionPoll };
        addWideNullTable(allocating.store);
        allocating.counter.interruptAtTrigger(allocating.store.interrupter());
        reservesNothing(allocating, allocateStruct);
        CHECK(allocating.counter.count(PollSite::Collection) == 1);
    }
}

TEST_CASE("Store.stoppedRealCollectionFailsTheAllocation")
{
    // Garbage arrays until a real collection starts, due by the trigger after 1 MiB in a heap of 1 GiB, or
    // for a full half first in a heap of 256 KiB: an interrupt at its first poll fails that allocation, the
    // copying collection paused.
    for (auto const maxGcHeapBytes: { uint64_t { 1 } << 30, uint64_t { 256 } << 10 })
    {
        CAPTURE(maxGcHeapBytes);
        auto allocating = AllocatingStore { maxGcHeapBytes, CopyingFactory, FirstCollectionPoll };
        auto& store = allocating.store;
        addWideNullTable(store);
        allocating.counter.interruptAtTrigger(store.interrupter());
        auto const invocation = InvocationScope { store };
        auto made = store.allocateArray(AllocatingStore::ArrayType, 1'000, {}, {});
        for (auto allocations = 1; made.has_value() && allocations < 1'000; ++allocations)
            made = store.allocateArray(AllocatingStore::ArrayType, 1'000, {}, {});
        REQUIRE_FALSE(made.has_value());
        CHECK(made.error() == Trap { TrapCode::Interrupted });
        CHECK(allocating.counter.count(PollSite::Collection) == 1);
        CHECK(store.completedCollections() == 0);
        CHECK(store.isCollectionPaused());
    }
}

TEST_CASE("Store.throwStoppedByItsStressCollection")
{
    // A throw is a safepoint: under the stress collector it collects, and an interrupt at that collection's
    // first poll fails the throw, its exception never allocated.
    auto counter = isoline::runtime::testing::PollCounter { FirstCollectionPoll };
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {},
                         StoreServices {
                             .allocator = allocator, .pollObserver = &counter, .collector = StressFactory } };
    auto const tag = store.addTag(store.internType(FuncType {})).value();
    addWideNullTable(store);
    counter.interruptAtTrigger(store.interrupter());
    auto const invocation = InvocationScope { store };
    auto const added = store.addException(tag, {});
    REQUIRE_FALSE(added.has_value());
    CHECK(added.error() == Trap { TrapCode::Interrupted });
    CHECK(counter.count(PollSite::Collection) == 1);
    CHECK(store.liveExceptions() == 0);
}
