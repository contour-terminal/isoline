// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Aggregates.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Roots.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/runtime/HostRoots.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

// The host's handles (P20 Task 13, D9): scoped and owned roots, their generations and their limit.

using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::ExecutionEngine;
using isoline::api::FieldType;
using isoline::api::GlobalType;
using isoline::api::HeapMemoryAllocator;
using isoline::api::I32;
using isoline::api::Limit;
using isoline::api::Limits;
using isoline::api::Mutability;
using isoline::api::OwnedRoot;
using isoline::api::Ref;
using isoline::api::RefError;
using isoline::api::RefKind;
using isoline::api::RootScope;
using isoline::api::Store;
using isoline::api::StoreLimits;
using isoline::api::StoreOptions;
using isoline::api::StructType;
using isoline::api::TableType;
using isoline::api::Value;
using isoline::api::ValueType;
using isoline::runtime::HostRootScope;
using isoline::runtime::HostRootTable;
using isoline::runtime::RetiredGeneration;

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

/// (ref null any).
ValueType const anyRef { .kind = isoline::binary::ValueKind::Ref,
                         .nullable = isoline::binary::Nullable::Yes,
                         .heap = { .kind = AbstractHeap::Any } };

/// A store of the reference interpreter of @p limits.
struct RootFixture
{
    explicit RootFixture(StoreLimits const& limits = {}):
        store { engine, allocator, StoreOptions { .limits = limits } }
    {
    }

    Engine engine { EngineConfig { .engine = ExecutionEngine::Reference } };
    HeapMemoryAllocator allocator;
    Store store;

    /// A new (struct (field (mut i32))) of @p mark, as a handle in the innermost scope.
    [[nodiscard]] Ref newBox(uint32_t mark)
    {
        auto const type = store.defineStructType(
            StructType { .fields = { FieldType { .storage = { .value = isoline::binary::I32 },
                                                 .mutability = Mutability::Var } } });
        REQUIRE(type.has_value());
        auto const made = store.newStruct(*type, std::vector<Value> { I32 { mark } });
        REQUIRE(made.has_value());
        return *made;
    }

    /// The mark of the box @p handle names.
    [[nodiscard]] uint32_t markOf(Ref const& handle)
    {
        auto const value = store.structGet(handle, 0);
        REQUIRE(value.has_value());
        return std::get<I32>(*value).bits;
    }
};

/// A struct object in store form at heap offset @p offset: what a root table holds.
Ref objectAt(uint32_t offset)
{
    return Ref { .kind = RefKind::Struct, .heap = { .kind = AbstractHeap::Any }, .address = offset };
}

} // namespace

TEST_CASE("RootScope.releasedHandleIsRefused")
{
    // D9: a handle whose scope ended is refused, never read; and once its slot is reused for another object,
    // the old handle's generation tells it apart, so it never reads the new one.
    auto fixture = RootFixture {};
    auto released = std::optional<Ref> {};
    {
        auto const scope = RootScope { fixture.store };
        released = fixture.newBox(1);
        CHECK(fixture.markOf(*released) == 1);
    }
    CHECK(refusalOf(fixture.store.structGet(*released, 0)) == RefError::Released);
    auto const scope = RootScope { fixture.store };
    auto const reused = fixture.newBox(2);
    REQUIRE((reused.address & ((1U << isoline::runtime::HandleSlotBits) - 1U))
            == (released->address & ((1U << isoline::runtime::HandleSlotBits) - 1U)));
    CHECK(refusalOf(fixture.store.structGet(*released, 0)) == RefError::Released);
    CHECK(refusalOf(fixture.store.own(*released)) == RefError::Released);
    CHECK(fixture.markOf(reused) == 2);
}

TEST_CASE("RootScope.slotRetiredBeforeGenerationWraps")
{
    // D9: a slot whose generation reaches RetiredGeneration is never reused, so no generation wraps onto a
    // live slot; the next handle takes a new slot.
    auto table = HostRootTable { 1, 16, RetiredGeneration - 1 };
    auto* innermost = static_cast<HostRootScope*>(nullptr);
    auto first = Ref {};
    {
        auto scope = HostRootScope { table, innermost };
        first = table.scoped(objectAt(8), &scope).value();
        CHECK(first.heap.typeIndex == RetiredGeneration - 1);
        CHECK(table.resolve(first).value().address == 8);
    }
    CHECK(refusalOf(table.resolve(first)) == RefError::Released);
    auto scope = HostRootScope { table, innermost };
    auto const second = table.scoped(objectAt(16), &scope).value();
    CHECK((second.address & 0xFFFFFU) == 1); // slot 0 is retired
    CHECK(table.used() == 1);
    // A handle forged with the retired generation does not resolve either.
    auto forged = first;
    forged.heap.typeIndex = RetiredGeneration;
    CHECK(refusalOf(table.resolve(forged)) == RefError::Released);
    CHECK(table.resolve(second).value().address == 16);
}

TEST_CASE("RootScope.lifoNesting")
{
    // Scopes nest LIFO: the inner one's handles go when it ends, the outer one's stay until it does.
    auto fixture = RootFixture {};
    auto outerHandle = std::optional<Ref> {};
    auto innerHandle = std::optional<Ref> {};
    {
        auto const outer = RootScope { fixture.store };
        outerHandle = fixture.newBox(1);
        {
            auto const inner = RootScope { fixture.store };
            innerHandle = fixture.newBox(2);
            CHECK(fixture.store.used(Limit::HostRoots) == 2);
        }
        CHECK(refusalOf(fixture.store.structGet(*innerHandle, 0)) == RefError::Released);
        CHECK(fixture.markOf(*outerHandle) == 1);
        CHECK(fixture.store.used(Limit::HostRoots) == 1);
    }
    CHECK(refusalOf(fixture.store.structGet(*outerHandle, 0)) == RefError::Released);
    CHECK(fixture.store.used(Limit::HostRoots) == 0);
}

TEST_CASE("Contract.RootScope.closedOutOfOrder", "[.contract]")
{
    // A scope ended before one opened after it on its stack would leave the stack's innermost scope dangling.
    auto table = HostRootTable { 1, 16, 1 };
    auto* innermost = static_cast<HostRootScope*>(nullptr);
    auto outer = std::optional<HostRootScope> {};
    outer.emplace(table, innermost);
    auto const inner = HostRootScope { table, innermost };
    REQUIRE(innermost == &inner);
    isoline::runtime::testing::endAtContractViolation();
    outer.reset();
    FAIL("SURVIVED: a root scope closed out of order");
}

TEST_CASE("OwnedRoot.survivesCollections")
{
    // An owned handle outlives the scope it was taken in, and reaches its object across collections, each of
    // which moves it.
    auto fixture = RootFixture {};
    auto owned = std::optional<OwnedRoot> {};
    {
        auto const scope = RootScope { fixture.store };
        owned = fixture.store.own(fixture.newBox(5)).value();
    }
    auto& runtime = isoline::api::testing::runtimeOf(fixture.store);
    auto const before = owned->ref();
    for (auto const round: { 1, 2, 3 })
    {
        INFO("collection " << round);
        REQUIRE(fixture.store.collect().has_value());
        CHECK(fixture.markOf(owned->ref()) == 5);
    }
    CHECK(runtime.completedCollections() >= 3);
    CHECK(owned->ref() == before); // the handle never changes; its slot does
    // Moved, it still holds one slot; reset, it releases it.
    auto moved = std::move(*owned);
    CHECK(fixture.store.used(Limit::HostRoots) == 1);
    CHECK(fixture.markOf(moved.ref()) == 5);
    owned.reset();
    CHECK(fixture.store.used(Limit::HostRoots) == 1);
}

TEST_CASE("OwnedRoot.limitIsMaxHostRoots")
{
    // Every handle held, scoped or owned, counts against StoreLimits::maxHostRoots.
    auto fixture = RootFixture { StoreLimits { .maxHostRoots = 3 } };
    auto const scope = RootScope { fixture.store };
    auto const box = fixture.newBox(1);
    auto first = std::optional { fixture.store.own(box).value() };
    auto const second = fixture.store.own(box).value();
    CHECK(fixture.store.used(Limit::HostRoots) == 3);
    CHECK(refusalOf(fixture.store.own(box)) == RefError::LimitExceeded);
    CHECK(fixture.store.structGet(box, 0).has_value()); // a number needs no handle
    first.reset();
    CHECK(fixture.store.used(Limit::HostRoots) == 2);
    CHECK(fixture.store.own(box).has_value());
    CHECK(fixture.markOf(second.ref()) == 1);
}

TEST_CASE("OwnedRoot.outlivesItsStore")
{
    // An owned handle destroyed after its store releases nothing: the store, and its table, are gone.
    auto owned = std::optional<OwnedRoot> {};
    {
        auto fixture = RootFixture {};
        auto const scope = RootScope { fixture.store };
        owned = fixture.store.own(fixture.newBox(1)).value();
    }
    owned.reset();
    SUCCEED();
}

TEST_CASE("RootScope.globalsAndTablesHandOutHandles")
{
    // D9: a value globalValue() or tableGet() reads is a handle in the innermost scope; setGlobal(),
    // tableSet() and a define take one, and refuse a released one.
    auto fixture = RootFixture {};
    auto& store = fixture.store;
    auto const scope = RootScope { store };
    auto const global =
        store.defineGlobal(GlobalType { .type = anyRef, .mutability = Mutability::Var }, fixture.newBox(4));
    REQUIRE(global.has_value());
    auto const table =
        store.defineTable(TableType { .element = anyRef,
                                      .limits = Limits { .min = 2,
                                                         .max = std::nullopt,
                                                         .addressType = isoline::binary::AddressType::I32 } },
                          fixture.newBox(6));
    REQUIRE(table.has_value());
    REQUIRE(store.collect().has_value());
    CHECK(fixture.markOf(std::get<Ref>(store.globalValue(*global).value())) == 4);
    CHECK(fixture.markOf(store.tableGet(*table, 1).value()) == 6);

    auto released = Ref {};
    {
        auto const inner = RootScope { store };
        released = fixture.newBox(8);
        REQUIRE(store.setGlobal(*global, released).has_value());
        REQUIRE(store.tableSet(*table, 0, released).has_value());
    }
    REQUIRE(store.collect().has_value());
    CHECK(fixture.markOf(std::get<Ref>(store.globalValue(*global).value())) == 8);
    CHECK(fixture.markOf(store.tableGet(*table, 0).value()) == 8);
    CHECK(refusalOf(store.setGlobal(*global, released)) == isoline::api::GlobalAccessError::ValueMismatch);
    CHECK(refusalOf(store.tableSet(*table, 0, released)) == isoline::api::TableAccessError::ValueMismatch);
}

TEST_CASE("RootScope.tableRefusals")
{
    // A root table holds handles for objects only: a scoped non-object is held as itself, an owned one is
    // refused. Its handles carry its tag. Slots retired before their generation wraps are never reused, so a
    // table that retired every slot its handles can address refuses the next one, though it holds none.
    auto table = HostRootTable { 7, 1, RetiredGeneration - 1 };
    CHECK(table.tag() == 7);
    auto const null = Ref {};
    CHECK(table.scoped(null, nullptr).value() == null);
    CHECK(refusalOf(table.owned(null)) == RefError::NotAnObject);
    for ([[maybe_unused]] auto const slot: std::views::iota(0U, 1U << isoline::runtime::HandleSlotBits))
        table.release(table.owned(objectAt(8)).value());
    CHECK(table.used() == 0);
    CHECK(refusalOf(table.owned(objectAt(8))) == RefError::LimitExceeded);
}

TEST_CASE("OwnedRoot.moveAssignment")
{
    // A move-assigned owned handle releases the one it held and takes the other's slot; assigned to itself,
    // it keeps its own.
    auto fixture = RootFixture {};
    auto first = std::optional<OwnedRoot> {};
    auto second = std::optional<OwnedRoot> {};
    {
        auto const scope = RootScope { fixture.store };
        first = fixture.store.own(fixture.newBox(1)).value();
        second = fixture.store.own(fixture.newBox(2)).value();
    }
    CHECK(std::as_const(isoline::api::testing::runtimeOf(fixture.store)).hostRoots().used() == 2);
    *first = std::move(*second);
    CHECK(fixture.store.used(Limit::HostRoots) == 1);
    CHECK(fixture.markOf(first->ref()) == 2);
    auto& self = *first;
    *first = std::move(self);
    CHECK(fixture.markOf(first->ref()) == 2);
    first.reset();
    CHECK(fixture.store.used(Limit::HostRoots) == 0);
}

TEST_CASE("RootScope.storeTagsSharedOnceAllLeased")
{
    // D9: every store leases a tag of its own while one is free; past MaxStoreTag of them, tags are shared,
    // round robin, every one still from 1 to MaxStoreTag.
    auto leases = std::deque<isoline::api::detail::StoreTagLease> {};
    for ([[maybe_unused]] auto const lease: std::views::iota(0U, isoline::runtime::MaxStoreTag + 2U))
        leases.emplace_back();
    auto tags = std::set<isoline::runtime::StoreTag> {};
    for (auto const& lease: leases)
    {
        CHECK(lease.tag() >= 1);
        CHECK(lease.tag() <= isoline::runtime::MaxStoreTag);
        tags.insert(lease.tag());
    }
    CHECK(tags.size() < leases.size());
}
