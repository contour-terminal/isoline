// SPDX-License-Identifier: Apache-2.0
// Table slots (P5b-a flat dispatch T3): a reference's word, and the dispatch row a call through the slot
// jumps through, which only a store makes (Store::slotOf()).

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/RefSlot.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheckTables.hpp>
#include <isoline/runtime/testing/DispatchRows.hpp>

namespace
{

using isoline::binary::AbstractHeapType;
using isoline::binary::HeapType;
using isoline::runtime::FuncAddr;
using isoline::runtime::HeapMemoryAllocator;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::StoreServices;
using isoline::runtime::testing::keptDispatchRows;

/// A function type no test calls: () -> ().
[[nodiscard]] isoline::binary::FuncType nothing()
{
    return isoline::binary::FuncType {};
}

/// A host function that does nothing.
[[nodiscard]] std::shared_ptr<isoline::runtime::IHostFunction> idle()
{
    return isoline::runtime::makeHostFunction([](isoline::runtime::HostContext&,
                                                 std::span<isoline::runtime::Value const>,
                                                 std::span<isoline::runtime::Value>) noexcept {
        return std::expected<void, isoline::runtime::Abrupt> {};
    });
}

/// A reference of @p kind to @p heap at @p address.
[[nodiscard]] constexpr Ref referenceOf(RefKind kind, AbstractHeapType heap, uint32_t address) noexcept
{
    return Ref { .kind = kind, .heap = HeapType { .kind = heap, .typeIndex = 0 }, .address = address };
}

} // namespace

TEST_CASE("Store.refWordsRoundTripEveryStoredForm")
{
    // wordOf() and refOf() are each other's inverse on every stored form: each hierarchy's null, and each
    // non-null kind with its kind's heap, at addresses 0, 2^31 and 2^32 - 1; the word is
    // kind | heap.kind << 8 | address << 32.
    auto references =
        std::vector<Ref> { isoline::runtime::nullReference(HeapType { .kind = AbstractHeapType::Func }),
                           isoline::runtime::nullReference(HeapType { .kind = AbstractHeapType::Extern }),
                           isoline::runtime::nullReference(HeapType { .kind = AbstractHeapType::Exn }) };
    for (auto const address: { uint32_t { 0 }, uint32_t { 1U << 31U }, std::numeric_limits<uint32_t>::max() })
    {
        references.push_back(referenceOf(RefKind::Func, AbstractHeapType::Func, address));
        references.push_back(referenceOf(RefKind::Extern, AbstractHeapType::Extern, address));
        references.push_back(referenceOf(RefKind::Exn, AbstractHeapType::Exn, address));
    }
    for (auto const& reference: references)
    {
        CAPTURE(static_cast<int>(reference.kind), static_cast<int>(reference.heap.kind), reference.address);
        auto const word = isoline::runtime::wordOf(reference);
        CHECK((word & 0xFFU) == static_cast<uint8_t>(reference.kind));
        CHECK(((word >> 8U) & 0xFFU) == static_cast<uint8_t>(reference.heap.kind));
        CHECK((word >> 32U) == reference.address);
        CHECK(isoline::runtime::refOf(word) == reference);
    }
}

TEST_CASE("Store.storedFormsNameTheirKindsHeap")
{
    // A host's reference may name any heap of its hierarchy (checkValues() reads a non-null one's kind only);
    // its stored form names the top of its kind's hierarchy, type index 0, and a null its hierarchy's bottom.
    // A non-null GC object keeps its view (D2): an externalized struct stays an externref.
    auto const storedFormOf = [](Ref const& reference) {
        auto const functions = [](uint32_t) noexcept {
            return isoline::binary::CompositeKind::Func;
        };
        return isoline::runtime::storedFormOf(reference, functions);
    };
    auto const concrete = HeapType { .kind = AbstractHeapType::Concrete, .typeIndex = 9 };
    CHECK(storedFormOf(referenceOf(RefKind::Struct, AbstractHeapType::Extern, 8))
          == referenceOf(RefKind::Struct, AbstractHeapType::Extern, 8));
    CHECK(storedFormOf(Ref { .kind = RefKind::Array, .heap = concrete, .address = 3 })
          == referenceOf(RefKind::Array, AbstractHeapType::Any, 3));
    CHECK(storedFormOf(Ref { .kind = RefKind::Func, .heap = concrete, .address = 4 })
          == referenceOf(RefKind::Func, AbstractHeapType::Func, 4));
    CHECK(storedFormOf(Ref { .kind = RefKind::Extern,
                             .heap = HeapType { .kind = AbstractHeapType::NoExtern },
                             .address = 5 })
          == referenceOf(RefKind::Extern, AbstractHeapType::Extern, 5));
    CHECK(storedFormOf(Ref { .kind = RefKind::Null, .heap = concrete, .address = 0 })
          == referenceOf(RefKind::Null, AbstractHeapType::NoFunc, 0));
    CHECK(storedFormOf(referenceOf(RefKind::Exn, AbstractHeapType::Exn, 6))
          == referenceOf(RefKind::Exn, AbstractHeapType::Exn, 6));
    // A reference of no RefKind, as a corrupt word decodes to (refOf()), stays as it is.
    auto const unknown =
        Ref { .kind = static_cast<RefKind>(std::to_underlying(isoline::runtime::LastRefKind) + 1),
              .heap = concrete,
              .address = 7 };
    CHECK(storedFormOf(unknown) == unknown);
}

TEST_CASE("Store.slotsCarryTheirFunctionsRow")
{
    // A store with dispatch rows gives a function's reference its own row, rows() + address, and every other
    // reference none; a store without rows gives none to any. The word is the stored form's, whatever heap
    // the reference named.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {},
                         StoreServices { .allocator = allocator, .dispatchRows = keptDispatchRows() } };
    auto plain = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto functions = std::vector<FuncAddr> {};
    for ([[maybe_unused]] auto const index: { 0, 1, 2 })
    {
        auto const added = store.addHostFunction(nothing(), idle());
        REQUIRE(added.has_value());
        functions.push_back(*added);
        REQUIRE(plain.addHostFunction(nothing(), idle()).has_value());
    }
    REQUIRE(store.dispatchRows() != nullptr);
    for (auto const address: functions)
    {
        CAPTURE(address);
        auto const reference = Ref { .kind = RefKind::Func,
                                     .heap = HeapType { .kind = AbstractHeapType::Concrete, .typeIndex = 3 },
                                     .address = address };
        auto const slot = store.slotOf(reference);
        CHECK(slot.row() == store.dispatchRows() + address);
        CHECK(slot.ref() == referenceOf(RefKind::Func, AbstractHeapType::Func, address));
        CHECK(slot.word() == isoline::runtime::wordOf(slot.ref()));
        CHECK(plain.slotOf(reference).row() == nullptr);
        CHECK(plain.slotOf(reference).word() == slot.word());
    }
    for (auto const& other: { isoline::runtime::nullReference(HeapType { .kind = AbstractHeapType::Func }),
                              isoline::runtime::nullReference(HeapType { .kind = AbstractHeapType::Extern }),
                              referenceOf(RefKind::Extern, AbstractHeapType::Extern, 1) })
    {
        CHECK(store.slotOf(other).row() == nullptr);
        CHECK(store.slotOf(other).ref() == other);
    }
}

TEST_CASE("Store.tableSlotsHoldTheirInitAndGrowthRows")
{
    // The store's own writers, addTable() and growTable(), fill their slots with the init's slot.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {},
                         StoreServices { .allocator = allocator, .dispatchRows = keptDispatchRows() } };
    auto const function = store.addHostFunction(nothing(), idle());
    REQUIRE(function.has_value());
    auto const funcRef = referenceOf(RefKind::Func, AbstractHeapType::Func, *function);
    auto const type = isoline::binary::TableType {
        .element = isoline::binary::FuncRef,
        .limits = { .min = 2, .max = std::nullopt, .addressType = isoline::binary::AddressType::I32 }
    };
    auto const table = store.addTable(type, funcRef);
    REQUIRE(table.has_value());
    REQUIRE(store
                .growTable(
                    *table, 1, isoline::runtime::nullReference(HeapType { .kind = AbstractHeapType::Func }))
                .has_value());
    auto const slots = store.table(*table).slots();
    REQUIRE(slots.size() == 3);
    CHECK(slots[0].row() == store.dispatchRows() + *function);
    CHECK(slots[1] == slots[0]);
    CHECK(slots[2].row() == nullptr);
    CHECK(store.table(*table).element(2).kind == RefKind::Null);
    CHECK(store.table(*table).view().data == slots.data());
}
