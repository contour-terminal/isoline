// SPDX-License-Identifier: Apache-2.0
//
// Values across the C API (detail/Values.hpp): every kind round-trips through wasm_val_t and isoline_val_t,
// NaN payloads kept; an isoline_val_t's reserved bytes are checked; a reference of another store is refused;
// and a GC object a C reference holds stays rooted for as long as the reference does, compared as ref.eq.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <variant>

#include <isoline/api/Roots.hpp>
#include <isoline/c/detail/Refs.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/detail/Values.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;
namespace api = isoline::api;
namespace binary = isoline::binary;
namespace runtime = isoline::runtime;

namespace
{

/// An engine and a store of it, deleted with the world.
struct World
{
    wasm_engine_t* engine = wasm_engine_new();
    wasm_store_t* store = wasm_store_new(engine);

    World() = default;
    World(World const&) = delete;
    World& operator=(World const&) = delete;
    ~World()
    {
        wasm_store_delete(store);
        wasm_engine_delete(engine);
    }

    [[nodiscard]] auto context() const -> detail::StoreContext& { return *store->context; }
};

/// The nullable reference type to @p heap.
auto nullableRef(binary::AbstractHeapType heap) -> binary::ValueType
{
    return binary::ValueType { .kind = binary::ValueKind::Ref,
                               .nullable = binary::Nullable::Yes,
                               .heap = { .kind = heap } };
}

/// The code of @p error, which it deletes.
auto codeOf(isoline_error_t* error) -> isoline_error_code_t
{
    auto const code = isoline_error_code(error);
    isoline_error_delete(error);
    return code;
}

/// @p value through @p CValue and back, of @p type: what the round trip gives.
template <typename CValue>
auto roundTrip(detail::StoreContext& context, api::Value const& value, binary::ValueType const& type)
    -> api::Value
{
    auto cValue = detail::toCValue<CValue>(context, value, type);
    REQUIRE(cValue.has_value());
    auto back = detail::toValue(context, *cValue, type);
    REQUIRE(back.has_value());
    if constexpr (std::is_same_v<CValue, wasm_val_t>)
        wasm_val_delete(&*cValue);
    else
        isoline_val_delete(&*cValue);
    return *back;
}

/// A host function of no parameters and no results, which does nothing.
auto nothing(wasm_val_vec_t const* /*args*/, wasm_val_vec_t* /*results*/) -> wasm_trap_t*
{
    return nullptr;
}

/// A struct type of one mutable i32 field, of @p store.
auto boxType(api::Store& store) -> api::StructTypeHandle
{
    auto type = store.defineStructType(
        binary::StructType { .fields = { binary::FieldType { .storage = { .value = binary::I32 },
                                                             .mutability = binary::Mutability::Var } } });
    REQUIRE(type.has_value());
    return *type;
}

} // namespace

TEST_CASE("Values.roundTripEveryKind", "[c-api][values]")
{
    auto const world = World {};
    auto& context = world.context();
    auto* const type = wasm_functype_new_0_0();
    auto* const function = wasm_func_new(world.store, type, nothing);
    wasm_functype_delete(type);
    auto* const foreign = wasm_foreign_new(world.store);
    REQUIRE((function != nullptr && foreign != nullptr));
    auto const funcRef = *function->reference();
    auto const externRef = *foreign->reference();

    struct Case
    {
        api::Value value;
        binary::ValueType type;
    };
    auto const cases = std::to_array<Case>({
        { api::I32 { 0xFFFF'FFF9 }, binary::I32 },
        { api::I64 { 0x8000'0000'0000'0001 }, binary::I64 },
        // NaNs with payloads, quiet and signalling: their bits cross as they are.
        { api::F32 { 0x7FA0'0001 }, binary::F32 },
        { api::F32 { 0xFFC0'1234 }, binary::F32 },
        { api::F64 { 0x7FF4'0000'0000'0001 }, binary::F64 },
        { api::Value { funcRef }, binary::FuncRef },
        { api::Value { externRef }, binary::ExternRef },
        { api::Value { runtime::nullReference({ .kind = binary::AbstractHeapType::Func }) },
          binary::FuncRef },
        { api::Value { runtime::nullReference({ .kind = binary::AbstractHeapType::Extern }) },
          binary::ExternRef },
        { api::Value { runtime::nullReference({ .kind = binary::AbstractHeapType::Exn }) }, binary::ExnRef },
        { api::Value { runtime::nullReference({ .kind = binary::AbstractHeapType::Any }) },
          nullableRef(binary::AbstractHeapType::Any) },
        { api::Value { runtime::Ref { .kind = runtime::RefKind::I31,
                                      .heap = { .kind = binary::AbstractHeapType::Any },
                                      .address = 0x7FFF'FFFF } },
          nullableRef(binary::AbstractHeapType::I31) },
    });
    for (auto const& [value, valueType]: cases)
    {
        INFO("alternative " << value.index());
        CHECK(roundTrip<wasm_val_t>(context, value, valueType) == value);
        CHECK(roundTrip<isoline_val_t>(context, value, valueType) == value);
    }
    // A function comes back as a function of the store, a foreign object as itself.
    auto held = detail::toCValue<wasm_val_t>(context, api::Value { funcRef }, binary::FuncRef);
    REQUIRE(held.has_value());
    CHECK(held->kind == WASM_FUNCREF);
    CHECK(wasm_func_same(wasm_ref_as_func(held->of.ref), function));
    wasm_val_delete(&*held);
    held = detail::toCValue<wasm_val_t>(context, api::Value { externRef }, binary::ExternRef);
    REQUIRE(held.has_value());
    CHECK(wasm_foreign_same(wasm_ref_as_foreign(held->of.ref), foreign));
    wasm_val_delete(&*held);
    wasm_foreign_delete(foreign);
    wasm_func_delete(function);
}

TEST_CASE("Values.isolineValV128", "[c-api][values]")
{
    auto const world = World {};
    auto& context = world.context();
    auto value = isoline_val_t {};
    value.kind = ISOLINE_VALKIND_V128;
    for (auto const index: std::views::iota(0U, 16U))
        value.of.v128[index] = static_cast<uint8_t>(index * 17U);
    auto const vector = detail::toValue(context, value, binary::V128);
    REQUIRE(vector.has_value());
    // Lowest lane byte first, as memory holds it.
    CHECK(std::get<api::V128>(*vector).lanes[0] == 0x7766'5544'3322'1100);
    CHECK(roundTrip<isoline_val_t>(context, *vector, binary::V128) == *vector);
    // A wasm_val_t has no member to hold one.
    auto const refused = detail::toCValue<wasm_val_t>(context, *vector, binary::V128);
    REQUIRE_FALSE(refused.has_value());
    CHECK(codeOf(refused.error()) == ISOLINE_ERROR_UNSUPPORTED_VALUE);
}

TEST_CASE("Values.nonzeroReservedRefused", "[c-api][values]")
{
    auto const world = World {};
    auto value = isoline_val_t {};
    value.kind = WASM_I32;
    value.of.i32 = 1;
    value.reserved[6] = 1;
    auto const refused = detail::toValue(world.context(), value, binary::I32);
    REQUIRE_FALSE(refused.has_value());
    CHECK(codeOf(refused.error()) == ISOLINE_ERROR_INVALID_ARGUMENT);
}

TEST_CASE("Values.kindMustBeTheTypes", "[c-api][values]")
{
    auto const world = World {};
    auto const value = wasm_val_t { .kind = WASM_I64, .of = { .i64 = 1 } };
    auto const refused = detail::toValue(world.context(), value, binary::I32);
    REQUIRE_FALSE(refused.has_value());
    CHECK(codeOf(refused.error()) == ISOLINE_ERROR_VALUE_MISMATCH);
}

TEST_CASE("Refs.foreignStoreRefRefused", "[c-api][values]")
{
    auto const ours = World {};
    auto const theirs = World {};
    auto* const foreign = wasm_foreign_new(theirs.store);
    REQUIRE(foreign != nullptr);
    auto const value = wasm_val_t { .kind = WASM_EXTERNREF, .of = { .ref = wasm_foreign_as_ref(foreign) } };
    // Another store's object is refused, never taken for one of ours at the same address.
    auto const refused = detail::toValue(ours.context(), value, binary::ExternRef);
    REQUIRE_FALSE(refused.has_value());
    CHECK(codeOf(refused.error()) == ISOLINE_ERROR_VALUE_MISMATCH);
    // Its own store takes it.
    CHECK(detail::toValue(theirs.context(), value, binary::ExternRef).has_value());
    // A reference no value holds (a trap) is refused too.
    auto const message = wasm_message_t { .size = 1, .data = const_cast<char*>("x") };
    auto* const trap = wasm_trap_new(ours.store, &message);
    auto const notAValue = wasm_val_t { .kind = WASM_EXTERNREF, .of = { .ref = wasm_trap_as_ref(trap) } };
    auto const alsoRefused = detail::toValue(ours.context(), notAValue, binary::ExternRef);
    REQUIRE_FALSE(alsoRefused.has_value());
    CHECK(codeOf(alsoRefused.error()) == ISOLINE_ERROR_VALUE_MISMATCH);
    wasm_trap_delete(trap);
    wasm_foreign_delete(foreign);
}

TEST_CASE("Refs.gcObjectRootedPerHandle", "[c-api][values][gc]")
{
    auto const world = World {};
    auto& context = world.context();
    auto& store = context.store();
    auto const type = boxType(store);
    auto const baseline = store.used(runtime::Limit::HostRoots);
    auto cValue = wasm_val_t {};
    {
        // The handle newStruct() gives lives in this scope; the C value outlives it.
        auto const scope = api::RootScope { store };
        auto const made = store.newStruct(type, std::array { api::Value { api::I32 { 41 } } });
        REQUIRE(made.has_value());
        auto converted = detail::toCValue<wasm_val_t>(
            context, api::Value { *made }, nullableRef(binary::AbstractHeapType::Struct));
        REQUIRE(converted.has_value());
        cValue = *converted;
    }
    CHECK(cValue.kind == ISOLINE_VALKIND_ANYREF);
    CHECK(isoline_ref_heap(cValue.of.ref) == ISOLINE_HEAP_STRUCT);
    CHECK(store.used(runtime::Limit::HostRoots) == baseline + 1);
    // A copy shares the root, and a collection, which moves the object, leaves it reachable.
    auto* const copy = wasm_ref_copy(cValue.of.ref);
    CHECK(store.used(runtime::Limit::HostRoots) == baseline + 1);
    REQUIRE(store.collect().has_value());
    {
        auto const scope = api::RootScope { store };
        auto const field = store.structGet(*copy->reference(), 0);
        REQUIRE(field.has_value());
        CHECK(std::get<api::I32>(*field).bits == 41);
    }
    CHECK(wasm_ref_same(copy, cValue.of.ref));
    wasm_val_delete(&cValue);
    CHECK(store.used(runtime::Limit::HostRoots) == baseline + 1);
    wasm_ref_delete(copy);
    CHECK(store.used(runtime::Limit::HostRoots) == baseline);
}

TEST_CASE("Refs.gcSameIsRefEq", "[c-api][values][gc]")
{
    auto const world = World {};
    auto& context = world.context();
    auto& store = context.store();
    auto const type = boxType(store);
    auto const scope = api::RootScope { store };
    auto const one = store.newStruct(type, std::array { api::Value { api::I32 { 1 } } });
    auto const two = store.newStruct(type, std::array { api::Value { api::I32 { 1 } } });
    REQUIRE((one.has_value() && two.has_value()));
    auto const anyRef = nullableRef(binary::AbstractHeapType::Any);
    // Two C references taken to one object, each its own root: the same, as ref.eq finds them.
    auto first = detail::toCValue<wasm_val_t>(context, api::Value { *one }, anyRef);
    auto second = detail::toCValue<wasm_val_t>(context, api::Value { *one }, anyRef);
    auto other = detail::toCValue<wasm_val_t>(context, api::Value { *two }, anyRef);
    REQUIRE((first.has_value() && second.has_value() && other.has_value()));
    CHECK(wasm_ref_same(first->of.ref, second->of.ref));
    CHECK_FALSE(wasm_ref_same(first->of.ref, other->of.ref));
    // Back into the store, a C reference is the object's handle: the store takes it as the value it is.
    auto const back = detail::toValue(context, *second, anyRef);
    REQUIRE(back.has_value());
    CHECK(store.sameReference(std::get<runtime::Ref>(*back), *one).value());
    wasm_val_delete(&*first);
    wasm_val_delete(&*second);
    wasm_val_delete(&*other);
}

TEST_CASE("Refs.gcRootLimitRefused", "[c-api][values][gc]")
{
    auto* const engine = wasm_engine_new();
    auto* options = static_cast<isoline_store_options_t*>(nullptr);
    REQUIRE(isoline_store_options_new(&options) == nullptr);
    REQUIRE(isoline_store_options_set_limit(options, ISOLINE_LIMIT_HOST_ROOTS, 2) == nullptr);
    auto* store = static_cast<wasm_store_t*>(nullptr);
    REQUIRE(isoline_store_new(engine, options, &store) == nullptr);
    isoline_store_options_delete(options);
    auto& context = *store->context;
    auto const type = boxType(context.store());
    {
        // One root the scope holds, one the C reference takes: the next C reference has none left.
        auto const scope = api::RootScope { context.store() };
        auto const made = context.store().newStruct(type, std::array { api::Value { api::I32 { 1 } } });
        REQUIRE(made.has_value());
        auto const anyRef = nullableRef(binary::AbstractHeapType::Any);
        auto first = detail::toCValue<wasm_val_t>(context, api::Value { *made }, anyRef);
        REQUIRE(first.has_value());
        auto const refused = detail::toCValue<wasm_val_t>(context, api::Value { *made }, anyRef);
        REQUIRE_FALSE(refused.has_value());
        CHECK(codeOf(refused.error()) == ISOLINE_ERROR_LIMIT_EXCEEDED);
        wasm_val_delete(&*first);
    }
    wasm_store_delete(store);
    wasm_engine_delete(engine);
}
