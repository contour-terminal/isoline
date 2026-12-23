// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheck.hpp>
#include <isoline/runtime/ValueCheckTables.hpp>
#include <isoline/runtime/ValueWords.hpp>

using isoline::binary::AbstractHeapType;
using isoline::binary::ExnRef;
using isoline::binary::ExternRef;
using isoline::binary::FuncRef;
using isoline::binary::FuncType;
using isoline::binary::HeapType;
using isoline::binary::Nullable;
using isoline::binary::NullExnRef;
using isoline::binary::ValueKind;
using isoline::binary::ValueType;
using isoline::runtime::Abrupt;
using isoline::runtime::checkValues;
using isoline::runtime::ExnAddr;
using isoline::runtime::F32;
using isoline::runtime::F64;
using isoline::runtime::FuncAddr;
using isoline::runtime::haveKinds;
using isoline::runtime::HeapMemoryAllocator;
using isoline::runtime::HostFailure;
using isoline::runtime::HostFailureKind;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::MismatchKind;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::StoreServices;
using isoline::runtime::Thrown;
using isoline::runtime::TypeId;
using isoline::runtime::V128;
using isoline::runtime::Value;
using isoline::runtime::ValueMismatch;

namespace
{

/// A host function that does nothing.
constexpr auto NoHost =
    [](isoline::runtime::HostContext&,
       std::span<isoline::runtime::Value const>,
       std::span<isoline::runtime::Value>) noexcept -> std::expected<void, isoline::runtime::Abrupt> {
    return {};
};

/// @p items as the values a host passes.
template <typename... Items>
std::vector<Value> values(Items... items)
{
    return std::vector<Value> { Value { items }... };
}

/// @p items as the types the values must be of.
template <typename... Items>
std::vector<ValueType> types(Items... items)
{
    return std::vector<ValueType> { items... };
}

/// A non-null reference to the function at @p address.
Ref funcRef(FuncAddr address)
{
    return Ref { .kind = RefKind::Func, .heap = FuncRef.heap, .address = address };
}

/// A non-null reference to the host object @p address.
Ref externRef(uint32_t address)
{
    return Ref { .kind = RefKind::Extern, .heap = ExternRef.heap, .address = address };
}

/// A reference to the exception at @p address.
Ref exnRef(uint32_t address)
{
    return Ref { .kind = RefKind::Exn, .heap = ExnRef.heap, .address = address };
}

/// The null reference of @p heap.
Ref nullOf(AbstractHeapType heap)
{
    return Ref { .kind = RefKind::Null, .heap = HeapType { .kind = heap }, .address = 0 };
}

/// The null funcref.
Ref nullFunc()
{
    return nullOf(AbstractHeapType::Func);
}

/// The null externref.
Ref nullExtern()
{
    return nullOf(AbstractHeapType::Extern);
}

/// (ref func): a funcref that must not be null.
ValueType nonNullFunc()
{
    return isoline::binary::NonNullFuncRef;
}

/// (ref $t), $t the store type @p typeId.
ValueType refTo(TypeId typeId)
{
    return isoline::binary::concreteRef(typeId, Nullable::No);
}

/// The mismatch @p kind at @p index, as checkValues returns it.
std::expected<void, ValueMismatch> mismatch(MismatchKind kind, uint32_t index)
{
    return std::unexpected { ValueMismatch { .kind = kind, .index = index } };
}

/// A store with a function taking an i32, one taking an i64, and an exception.
struct CheckedStore
{
    CheckedStore():
        store { StoreLimits {}, StoreServices { .allocator = allocator } },
        takesI32 { store
                       .addHostFunction(FuncType { .params = { isoline::binary::I32 }, .results = {} },
                                        isoline::runtime::makeHostFunction(NoHost))
                       .value() },
        takesI64 { store
                       .addHostFunction(FuncType { .params = { isoline::binary::I64 }, .results = {} },
                                        isoline::runtime::makeHostFunction(NoHost))
                       .value() },
        typeTakingI32 { store.function(takesI32).typeId },
        exception { store.addException(store.addTag(store.internType(FuncType {})).value(), {}).value() }
    {
    }

    HeapMemoryAllocator allocator; ///< Allocates the store's memories; it has none.
    Store store;                   ///< The store.
    FuncAddr takesI32;             ///< A function of type [i32] -> [].
    FuncAddr takesI64;             ///< A function of type [i64] -> [].
    TypeId typeTakingI32;          ///< The type of takesI32.
    uint32_t exception;            ///< A live exception.
};

} // namespace

TEST_CASE("ValueCheck.haveKinds")
{
    static_assert(noexcept(haveKinds(std::span<Value const> {}, std::span<ValueType const> {})));
    CHECK(haveKinds(values(I32 {}, I64 {}), types(isoline::binary::I32, isoline::binary::I64)));
    CHECK_FALSE(haveKinds(values(I64 {}), types(isoline::binary::I32)));
    CHECK_FALSE(haveKinds(values(I32 {}), types(isoline::binary::I32, isoline::binary::I32)));
}

TEST_CASE("ValueCheck.checkValuesRejectsEveryMismatch")
{
    auto const fixture = CheckedStore {};
    auto const& store = fixture.store;
    auto const takesI32 = fixture.takesI32;
    auto const takesI64 = fixture.takesI64;
    auto const typeTakingI32 = fixture.typeTakingI32;

    CHECK(checkValues(store, values(externRef(1)), types(FuncRef)) == mismatch(MismatchKind::Heap, 0));
    CHECK(checkValues(store, values(funcRef(999)), types(FuncRef))
          == mismatch(MismatchKind::ForeignReference, 0));
    CHECK(checkValues(store, values(nullFunc()), types(nonNullFunc()))
          == mismatch(MismatchKind::NotNullable, 0));
    CHECK(checkValues(store, values(funcRef(takesI64)), types(refTo(typeTakingI32)))
          == mismatch(MismatchKind::Heap, 0));
    CHECK(checkValues(store, values(I32 {}, F32 {}), types(isoline::binary::I32, isoline::binary::I64))
          == mismatch(MismatchKind::Kind, 1));
    CHECK(checkValues(store, values(), types(isoline::binary::I32)) == mismatch(MismatchKind::Count, 0));
    CHECK(checkValues(store, values(funcRef(takesI32), nullExtern()), types(refTo(typeTakingI32), ExternRef))
              .has_value());
}

TEST_CASE("ValueCheck.countIsCheckedFirst")
{
    // Values that do not pair up with their types are not compared one by one: the count is the
    // mismatch, at the first position one list lacks.
    auto const fixture = CheckedStore {};
    CHECK(checkValues(fixture.store, values(F32 {}, I32 {}), types(isoline::binary::I32))
          == mismatch(MismatchKind::Count, 1));
    CHECK(checkValues(fixture.store, values(I32 {}), types()) == mismatch(MismatchKind::Count, 0));
    CHECK(checkValues(fixture.store, values(), types()).has_value());
}

TEST_CASE("ValueCheck.functionReferences")
{
    auto const fixture = CheckedStore {};
    auto const& store = fixture.store;
    auto const nullableTo = isoline::binary::concreteRef(fixture.typeTakingI32, Nullable::Yes);
    auto const noFunc = ValueType { .kind = ValueKind::Ref,
                                    .nullable = Nullable::Yes,
                                    .heap = { .kind = AbstractHeapType::NoFunc } };

    // Any function is a funcref, and a (ref null $t) of its type.
    CHECK(checkValues(store, values(funcRef(fixture.takesI64)), types(FuncRef)).has_value());
    CHECK(checkValues(store, values(funcRef(fixture.takesI32)), types(nullableTo)).has_value());
    CHECK(checkValues(store, values(funcRef(fixture.takesI32)), types(nonNullFunc())).has_value());
    // No function is in nofunc, whose only value is null.
    CHECK(checkValues(store, values(funcRef(fixture.takesI32)), types(noFunc))
          == mismatch(MismatchKind::Heap, 0));
    // A function's heap is checked before its address: an externref slot refuses any funcref.
    CHECK(checkValues(store, values(funcRef(999)), types(ExternRef)) == mismatch(MismatchKind::Heap, 0));
    // A missing function is foreign whichever function type is asked for.
    CHECK(checkValues(store, values(funcRef(999)), types(nullableTo))
          == mismatch(MismatchKind::ForeignReference, 0));
}

TEST_CASE("ValueCheck.nullReferences")
{
    auto const fixture = CheckedStore {};
    auto const& store = fixture.store;
    auto const nullableTo = isoline::binary::concreteRef(fixture.typeTakingI32, Nullable::Yes);

    // A null of any heap of the type's hierarchy will do: its own type is the hierarchy's bottom.
    CHECK(checkValues(store, values(nullOf(AbstractHeapType::NoFunc)), types(FuncRef)).has_value());
    CHECK(checkValues(store, values(nullFunc()), types(nullableTo)).has_value());
    CHECK(checkValues(store, values(nullOf(AbstractHeapType::Exn)), types(NullExnRef)).has_value());
    CHECK(checkValues(store, values(nullOf(AbstractHeapType::NoExtern)), types(ExternRef)).has_value());
    // A null of another hierarchy will not.
    CHECK(checkValues(store, values(nullExtern()), types(FuncRef)) == mismatch(MismatchKind::Heap, 0));
    CHECK(checkValues(store, values(nullFunc()), types(ExnRef)) == mismatch(MismatchKind::Heap, 0));
    // bot belongs to no hierarchy, and a host's out-of-range heap to none either: neither reaches a
    // precondition.
    CHECK(checkValues(store, values(nullOf(AbstractHeapType::Bot)), types(FuncRef))
          == mismatch(MismatchKind::Heap, 0));
    CHECK(checkValues(store, values(nullOf(static_cast<AbstractHeapType>(0xFF))), types(FuncRef))
          == mismatch(MismatchKind::Heap, 0));
    // A non-nullable type refuses null before its heap is looked at.
    CHECK(checkValues(store, values(nullExtern()), types(refTo(fixture.typeTakingI32)))
          == mismatch(MismatchKind::NotNullable, 0));
}

TEST_CASE("ValueCheck.hostAndExceptionReferences")
{
    auto const fixture = CheckedStore {};
    auto const& store = fixture.store;
    auto const nonNullExtern = ValueType { .kind = ValueKind::Ref,
                                           .nullable = Nullable::No,
                                           .heap = { .kind = AbstractHeapType::Extern } };

    // A host object's address is the embedder's: any is accepted, in extern only.
    CHECK(checkValues(store, values(externRef(0xFFFF'FFFF)), types(nonNullExtern)).has_value());
    CHECK(checkValues(store, values(externRef(1)), types(ExnRef)) == mismatch(MismatchKind::Heap, 0));
    // The bottom of extern, (ref noextern), holds no host object: only null, which it refuses too.
    auto const nonNullNoExtern = ValueType { .kind = ValueKind::Ref,
                                             .nullable = Nullable::No,
                                             .heap = { .kind = AbstractHeapType::NoExtern } };
    CHECK(checkValues(store, values(externRef(1)), types(nonNullNoExtern))
          == mismatch(MismatchKind::Heap, 0));

    // An exception must be live in this store: one it never allocated is foreign (carried from P2).
    CHECK(checkValues(store, values(exnRef(fixture.exception)), types(ExnRef)).has_value());
    CHECK(store.isLiveException(fixture.exception));
    CHECK_FALSE(store.isLiveException(fixture.exception + 1));
    CHECK(checkValues(store, values(exnRef(fixture.exception + 1)), types(ExnRef))
          == mismatch(MismatchKind::ForeignReference, 0));
    // In exn only: nullexnref holds no exception.
    CHECK(checkValues(store, values(exnRef(fixture.exception)), types(NullExnRef))
          == mismatch(MismatchKind::Heap, 0));
    CHECK(checkValues(store, values(exnRef(fixture.exception)), types(FuncRef))
          == mismatch(MismatchKind::Heap, 0));
}

namespace
{

/// (ref null @p heap), or (ref @p heap) when @p nullable is No.
ValueType refOf(AbstractHeapType heap, Nullable nullable = Nullable::Yes)
{
    return ValueType { .kind = ValueKind::Ref, .nullable = nullable, .heap = { .kind = heap } };
}

/// A store holding a struct of the subtype and an array: TypeIds 0 (sub (struct)), 1 (sub 0 (struct)),
/// 2 (array i8), and a function and an exception.
struct GcStore
{
    static constexpr auto SuperStruct = TypeId { 0 };
    static constexpr auto SubStruct = TypeId { 1 };
    static constexpr auto Bytes = TypeId { 2 };

    GcStore(): store { StoreLimits {}, StoreServices { .allocator = allocator } }
    {
        auto const open = [](std::optional<TypeId> supertype, isoline::binary::CompositeType composite) {
            return isoline::binary::SubType { .finality = isoline::binary::Finality::Open,
                                              .supertype = supertype,
                                              .composite = std::move(composite) };
        };
        REQUIRE(store.internRecursionGroup(std::array { open(std::nullopt, isoline::binary::StructType {}) })
                == SuperStruct);
        REQUIRE(store.internRecursionGroup(std::array { open(SuperStruct, isoline::binary::StructType {}) })
                == SubStruct);
        auto const bytes = isoline::binary::ArrayType {
            .element = { .storage = { .packed = isoline::binary::PackedType::I8 } }
        };
        REQUIRE(store.internRecursionGroup(std::array { isoline::binary::SubType { .composite = bytes } })
                == Bytes);
        function = store.addHostFunction(FuncType {}, isoline::runtime::makeHostFunction(NoHost)).value();
        exception = store.addException(store.addTag(store.internType(FuncType {})).value(), {}).value();
        structure = store.allocateStruct(SubStruct, {}).value();
        array = store.allocateArray(Bytes, 4, {}, {}).value();
    }

    /// The referent of each kind, viewed by @p view.
    [[nodiscard]] Ref referenceOf(RefKind kind, AbstractHeapType view) const
    {
        auto const address = [&]() -> uint32_t {
            switch (kind)
            {
                case RefKind::Func: return function;
                case RefKind::Exn: return exception;
                case RefKind::Struct: return structure.address;
                case RefKind::Array: return array.address;
                case RefKind::I31: return 0x7FFF'FFFF;
                case RefKind::Extern: return 42;
                case RefKind::Null: return 0;
            }
            return 0;
        }();
        return Ref { .kind = kind, .heap = { .kind = view }, .address = address };
    }

    HeapMemoryAllocator allocator; ///< Allocates the store's memories; it has none.
    Store store;                   ///< The store.
    FuncAddr function = 0;         ///< A function of type [] -> [].
    uint32_t exception = 0;        ///< A live exception.
    Ref structure;                 ///< A struct of SubStruct.
    Ref array;                     ///< An array of Bytes, four long.
};

} // namespace

TEST_CASE("ValueCheck.garbageCollectedReferences")
{
    // A struct, an array or an i31 viewed by any: eq takes each, struct, array and i31 their own kind, none
    // and every other hierarchy none of them.
    auto const fixture = GcStore {};
    auto const& store = fixture.store;
    struct Row
    {
        RefKind kind;
        AbstractHeapType heap;
        bool accepted;
    };
    for (auto const& row: std::to_array<Row>({
             { RefKind::Struct, AbstractHeapType::Any, true },
             { RefKind::Struct, AbstractHeapType::Eq, true },
             { RefKind::Struct, AbstractHeapType::Struct, true },
             { RefKind::Struct, AbstractHeapType::Array, false },
             { RefKind::Struct, AbstractHeapType::I31, false },
             { RefKind::Struct, AbstractHeapType::None, false },
             { RefKind::Array, AbstractHeapType::Eq, true },
             { RefKind::Array, AbstractHeapType::Array, true },
             { RefKind::Array, AbstractHeapType::Struct, false },
             { RefKind::I31, AbstractHeapType::Eq, true },
             { RefKind::I31, AbstractHeapType::I31, true },
             { RefKind::I31, AbstractHeapType::Struct, false },
             { RefKind::I31, AbstractHeapType::Func, false },
             { RefKind::I31, AbstractHeapType::Extern, false },
         }))
    {
        INFO("kind " << static_cast<int>(row.kind) << ", heap " << static_cast<int>(row.heap));
        auto const checked = checkValues(
            store, values(fixture.referenceOf(row.kind, AbstractHeapType::Any)), types(refOf(row.heap)));
        if (row.accepted)
            CHECK(checked.has_value());
        else
            CHECK(checked == mismatch(MismatchKind::Heap, 0));
    }
    // An offset no allocation returned, an array claimed as a struct, and an i31 past 31 bits are foreign.
    auto const anyRef = refOf(AbstractHeapType::Any);
    auto const foreign = [&](RefKind kind, uint32_t address) {
        return checkValues(
            store,
            values(Ref { .kind = kind, .heap = { .kind = AbstractHeapType::Any }, .address = address }),
            types(anyRef));
    };
    CHECK(foreign(RefKind::Struct, fixture.structure.address + 4)
          == mismatch(MismatchKind::ForeignReference, 0));
    CHECK(foreign(RefKind::Struct, store.heap().bumpOffset()) == mismatch(MismatchKind::ForeignReference, 0));
    CHECK(foreign(RefKind::Struct, 0) == mismatch(MismatchKind::ForeignReference, 0));
    CHECK(foreign(RefKind::Struct, fixture.array.address) == mismatch(MismatchKind::ForeignReference, 0));
    CHECK(foreign(RefKind::Array, fixture.structure.address) == mismatch(MismatchKind::ForeignReference, 0));
    CHECK(foreign(RefKind::I31, 0x8000'0000) == mismatch(MismatchKind::ForeignReference, 0));
}

TEST_CASE("ValueCheck.externalizedStructChecksAsExtern")
{
    // A struct externalized is an externref, whatever its referent; a host object internalized an anyref,
    // but no eqref.
    auto const fixture = GcStore {};
    auto const& store = fixture.store;
    auto const externalized = fixture.referenceOf(RefKind::Struct, AbstractHeapType::Extern);
    CHECK(checkValues(store, values(externalized), types(ExternRef)).has_value());
    CHECK(checkValues(store, values(externalized), types(refOf(AbstractHeapType::Any)))
          == mismatch(MismatchKind::Heap, 0));
    CHECK(checkValues(store, values(externalized), types(refOf(AbstractHeapType::Struct)))
          == mismatch(MismatchKind::Heap, 0));
    CHECK(checkValues(store, values(externalized), types(refOf(AbstractHeapType::NoExtern)))
          == mismatch(MismatchKind::Heap, 0));
    auto const internalized = fixture.referenceOf(RefKind::Extern, AbstractHeapType::Any);
    CHECK(checkValues(store, values(internalized), types(refOf(AbstractHeapType::Any))).has_value());
    CHECK(checkValues(store, values(internalized), types(refOf(AbstractHeapType::Eq)))
          == mismatch(MismatchKind::Heap, 0));
    CHECK(checkValues(store, values(internalized), types(ExternRef)) == mismatch(MismatchKind::Heap, 0));
}

TEST_CASE("ValueCheck.concreteStructFamilyIsAny")
{
    // A concrete struct type is any's hierarchy: its subtype's struct is one, its supertype's would not be,
    // an array never is, and its null is none's.
    auto const fixture = GcStore {};
    auto const& store = fixture.store;
    auto const structure = fixture.referenceOf(RefKind::Struct, AbstractHeapType::Any);
    auto const array = fixture.referenceOf(RefKind::Array, AbstractHeapType::Any);
    CHECK(checkValues(store, values(structure), types(refTo(GcStore::SuperStruct))).has_value());
    CHECK(checkValues(store, values(structure), types(refTo(GcStore::SubStruct))).has_value());
    CHECK(checkValues(store, values(array), types(refTo(GcStore::SuperStruct)))
          == mismatch(MismatchKind::Heap, 0));
    CHECK(checkValues(store, values(array), types(refTo(GcStore::Bytes))).has_value());
    CHECK(checkValues(store,
                      values(fixture.referenceOf(RefKind::I31, AbstractHeapType::Any)),
                      types(refTo(GcStore::SuperStruct)))
          == mismatch(MismatchKind::Heap, 0));
    auto const nullable = isoline::binary::concreteRef(GcStore::SuperStruct, Nullable::Yes);
    CHECK(checkValues(store, values(nullOf(AbstractHeapType::None)), types(nullable)).has_value());
    CHECK(checkValues(store, values(nullOf(AbstractHeapType::NoFunc)), types(nullable))
          == mismatch(MismatchKind::Heap, 0));

    // A struct of the supertype is no (ref $sub).
    auto mutableStore = GcStore {};
    auto const above = mutableStore.store.allocateStruct(GcStore::SuperStruct, {}).value();
    CHECK(checkValues(mutableStore.store, values(above), types(refTo(GcStore::SubStruct)))
          == mismatch(MismatchKind::Heap, 0));
    CHECK(checkValues(mutableStore.store, values(above), types(refTo(GcStore::SuperStruct))).has_value());
}

TEST_CASE("ValueCheck.everyViewRowExercised")
{
    // Each ViewTable row is accepted by its view's top; every other pairing of a non-null kind and a top
    // is refused, so no row is dead and none missing.
    auto const fixture = GcStore {};
    auto const& store = fixture.store;
    auto const tops = std::to_array(
        { AbstractHeapType::Func, AbstractHeapType::Extern, AbstractHeapType::Exn, AbstractHeapType::Any });
    auto accepted = std::size_t { 0 };
    for (auto const kind:
         { RefKind::Func, RefKind::Extern, RefKind::Exn, RefKind::Struct, RefKind::Array, RefKind::I31 })
        for (auto const top: tops)
        {
            INFO("kind " << static_cast<int>(kind) << ", view " << static_cast<int>(top));
            auto const isRow = std::ranges::any_of(isoline::runtime::ViewTable, [&](auto const& row) {
                return row.kind == kind && row.view == top;
            });
            auto const checked =
                checkValues(store, values(fixture.referenceOf(kind, top)), types(refOf(top)));
            if (isRow)
            {
                CHECK(checked.has_value());
                ++accepted;
            }
            else
                CHECK(checked == mismatch(MismatchKind::Heap, 0));
        }
    CHECK(accepted == isoline::runtime::ViewTable.size());
}

TEST_CASE("ValueCheck.nullIsStoredAsBottom")
{
    // Every reference type's default is the null of its hierarchy's bottom, with type index 0 and address 0;
    // it checks as that type, and its one-word form gives it back exactly.
    auto const fixture = GcStore {};
    auto const& store = fixture.store;
    struct Row
    {
        ValueType type;
        AbstractHeapType bottom;
    };
    for (auto const& row: std::to_array<Row>({
             { FuncRef, AbstractHeapType::NoFunc },
             { ExternRef, AbstractHeapType::NoExtern },
             { ExnRef, AbstractHeapType::NoExn },
             { refOf(AbstractHeapType::Any), AbstractHeapType::None },
             { refOf(AbstractHeapType::Eq), AbstractHeapType::None },
             { refOf(AbstractHeapType::I31), AbstractHeapType::None },
             { refOf(AbstractHeapType::Struct), AbstractHeapType::None },
             { refOf(AbstractHeapType::Array), AbstractHeapType::None },
             { refOf(AbstractHeapType::None), AbstractHeapType::None },
             { isoline::binary::concreteRef(GcStore::SubStruct, Nullable::Yes), AbstractHeapType::None },
             { isoline::binary::concreteRef(GcStore::Bytes, Nullable::Yes), AbstractHeapType::None },
             { isoline::binary::concreteRef(store.function(fixture.function).typeId, Nullable::Yes),
               AbstractHeapType::NoFunc },
         }))
    {
        INFO("bottom " << static_cast<int>(row.bottom));
        auto const value = isoline::runtime::defaultValue(row.type, isoline::runtime::StoreKinds { &store });
        auto const& null = std::get<Ref>(value);
        CHECK(null == Ref { .kind = RefKind::Null, .heap = { .kind = row.bottom }, .address = 0 });
        CHECK(checkValues(store, values(null), types(row.type)).has_value());
        CHECK(isoline::runtime::referenceOfWord(isoline::runtime::referenceWord(null)) == null);
    }
}

TEST_CASE("ValueCheck.referencesEqualIgnoresView")
{
    // ref.eq compares referents: a struct equals itself externalized, two objects differ, i31s by payload,
    // and every null equals every other, whatever its hierarchy.
    auto const fixture = GcStore {};
    using isoline::runtime::referencesEqual;
    auto const structure = fixture.referenceOf(RefKind::Struct, AbstractHeapType::Any);
    auto const externalized = fixture.referenceOf(RefKind::Struct, AbstractHeapType::Extern);
    CHECK(structure != externalized);
    CHECK(referencesEqual(structure, externalized));
    CHECK_FALSE(referencesEqual(structure, fixture.referenceOf(RefKind::Array, AbstractHeapType::Any)));
    auto const i31 = [](uint32_t payload) {
        return Ref { .kind = RefKind::I31, .heap = { .kind = AbstractHeapType::Any }, .address = payload };
    };
    CHECK(referencesEqual(i31(5), i31(5)));
    CHECK_FALSE(referencesEqual(i31(5), i31(6)));
    CHECK_FALSE(referencesEqual(i31(5), structure));
    CHECK(referencesEqual(nullOf(AbstractHeapType::None), nullOf(AbstractHeapType::NoExtern)));
    CHECK_FALSE(referencesEqual(nullOf(AbstractHeapType::None), structure));
    CHECK_FALSE(referencesEqual(structure, nullOf(AbstractHeapType::None)));
}

TEST_CASE("ValueCheck.reclaimedExceptionIsForeign")
{
    // Two exceptions nothing refers to, in a store of two: the third allocation's sweep reclaims both
    // and reuses the lowest address, so an exnref to the other one is stale: refused, not read.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxExceptions = 2 }, StoreServices { .allocator = allocator } };
    auto const tag = store.addTag(store.internType(FuncType {})).value();
    auto const first = store.addException(tag, {}).value();
    auto const second = store.addException(tag, {}).value();
    CHECK(store.addException(tag, {}).value() == first);
    CHECK(store.liveExceptions() == 1);
    CHECK_FALSE(store.isLiveException(second));
    CHECK(checkValues(store, values(exnRef(second)), types(ExnRef))
          == mismatch(MismatchKind::ForeignReference, 0));
}

TEST_CASE("ValueCheck.kindsBeforeReferences")
{
    auto const fixture = CheckedStore {};
    auto const& store = fixture.store;
    // A reference where a number is due, and a number where a reference is, are kinds apart.
    CHECK(checkValues(store, values(nullFunc()), types(isoline::binary::I32))
          == mismatch(MismatchKind::Kind, 0));
    CHECK(checkValues(store, values(I32 {}), types(FuncRef)) == mismatch(MismatchKind::Kind, 0));
    // A reference of a kind no RefKind names is no reference at all.
    auto const unnamed = Ref { .kind = static_cast<RefKind>(0xFF), .heap = FuncRef.heap, .address = 0 };
    CHECK(checkValues(store, values(unnamed), types(FuncRef)) == mismatch(MismatchKind::Kind, 0));
    // The first mismatch is reported.
    CHECK(checkValues(store,
                      values(I32 {}, externRef(1), funcRef(999)),
                      types(isoline::binary::I32, FuncRef, FuncRef))
          == mismatch(MismatchKind::Heap, 1));
}

TEST_CASE("ValueCheck.exceptionPayloadsAreChecked")
{
    // Store::addException checks its payload as host values are, so a payload of the tag's types
    // is accepted (one of other types is a precondition violation, which hosts are kept from).
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const function =
        store.addHostFunction(FuncType {}, isoline::runtime::makeHostFunction(NoHost)).value();
    auto const tag =
        store.addTag(store.internType(FuncType { .params = { FuncRef }, .results = {} })).value();
    CHECK(store.addException(tag, values(funcRef(function))).has_value());
    auto const last = store.addException(tag, values(nullFunc()));
    REQUIRE(last.has_value());

    // A host allocates exceptions through its context, which checks the payload instead of failing the
    // store's precondition: a payload of another type is the host's failure, and the process lives on.
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    auto const host =
        store
            .addHostFunction(
                FuncType {},
                isoline::runtime::makeHostFunction([tag](isoline::runtime::HostContext& context,
                                                         std::span<Value const>,
                                                         std::span<Value>) noexcept
                                                       -> std::expected<void, Abrupt> {
                    return context.addException(tag, values(externRef(1))).and_then([](ExnAddr exception) {
                        return std::expected<void, Abrupt> { std::unexpected {
                            Abrupt { Thrown { .exception = exception } } } };
                    });
                }))
            .value();
    CHECK(isoline::runtime::invokeChecked(store, interpreter, host, {}, {}).outcome
          == std::unexpected { Abrupt {
              HostFailure { .kind = HostFailureKind::ArgumentMismatch,
                            .code = 0,
                            .mismatch = ValueMismatch { .kind = MismatchKind::Heap, .index = 0 } } } });
    CHECK_FALSE(store.isLiveException(*last + 1)); // nothing was allocated after it
}

TEST_CASE("ValueCheck.nanPayloadsPassThrough")
{
    // A float's bits are its value: a NaN of any payload, signalling ones included, is of its type.
    auto const fixture = CheckedStore {};
    CHECK(checkValues(fixture.store,
                      values(F32 { 0x7FA0'0001 },
                             F64 { 0xFFF0'0000'0000'0001 },
                             V128 { .lanes = { 0x7FA0'0001'FFC0'0002, 0x7FF0'0000'0000'0003 } }),
                      types(isoline::binary::F32, isoline::binary::F64, isoline::binary::V128))
              .has_value());
}

TEST_CASE("ValueCheck.declaredSubtypesAndCompositeKinds")
{
    // TypeIds 0 (sub (func)), 1 (sub 0 (func)), 2 (struct): a function of type 1 is a (ref 0), one of
    // type 0 no (ref 1); a struct type's hierarchy is any's, so nofunc's null is not its and none's is.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const open = [](std::optional<TypeId> supertype, isoline::binary::CompositeType composite) {
        return isoline::binary::SubType { .finality = isoline::binary::Finality::Open,
                                          .supertype = supertype,
                                          .composite = std::move(composite) };
    };
    REQUIRE(store.internRecursionGroup(std::array { open(std::nullopt, FuncType {}) }) == 0U);
    REQUIRE(store.internRecursionGroup(std::array { open(0, FuncType {}) }) == 1U);
    REQUIRE(store.internRecursionGroup(
                std::array { isoline::binary::SubType { .composite = isoline::binary::StructType {} } })
            == 2U);
    auto const below = store.addModuleFunction(1, 0, 0);
    auto const above = store.addModuleFunction(0, 0, 0);
    CHECK(checkValues(store, values(funcRef(below)), types(refTo(0))).has_value());
    CHECK(checkValues(store, values(funcRef(below)), types(refTo(1))).has_value());
    CHECK(checkValues(store, values(funcRef(above)), types(refTo(1))) == mismatch(MismatchKind::Heap, 0));
    // A function is never a struct.
    CHECK(checkValues(store, values(funcRef(below)), types(isoline::binary::concreteRef(2, Nullable::Yes)))
          == mismatch(MismatchKind::Heap, 0));
    auto const nullableStruct = isoline::binary::concreteRef(2, Nullable::Yes);
    CHECK(checkValues(store, values(nullOf(AbstractHeapType::None)), types(nullableStruct)).has_value());
    CHECK(checkValues(store, values(nullOf(AbstractHeapType::NoFunc)), types(nullableStruct))
          == mismatch(MismatchKind::Heap, 0));
    // A null claiming a concrete heap belongs to that type's hierarchy; one claiming a TypeId the store
    // does not hold belongs to none.
    auto const nullOfType = [](TypeId id) {
        return Ref { .kind = RefKind::Null,
                     .heap = { .kind = AbstractHeapType::Concrete, .typeIndex = id },
                     .address = 0 };
    };
    CHECK(checkValues(store, values(nullOfType(2)), types(nullableStruct)).has_value());
    CHECK(checkValues(store, values(nullOfType(0)), types(nullableStruct))
          == mismatch(MismatchKind::Heap, 0));
    CHECK(checkValues(store, values(nullOfType(0)), types(FuncRef)).has_value());
    CHECK(checkValues(store, values(nullOfType(99)), types(FuncRef)) == mismatch(MismatchKind::Heap, 0));
}
