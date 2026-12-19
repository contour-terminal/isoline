// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <cstdint>
#include <expected>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/interpreter/testing/Engines.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/TableElements.hpp>
#include <isoline/validate/ValidatedModule.hpp>

// Every null is stored as its hierarchy's bottom, nofunc, noextern, noexn or none with type index 0, on every
// engine: whatever made it (ref.null of any heap, a default, table.grow and table.fill, a host, an exception
// payload) and whichever path carried it (a block parameter, select, a local, a call, a table, a global, the
// host boundary). ref.null nofunc and noextern are GC's encodings, which no module here may use yet.

using isoline::binary::AbstractHeapType;
using isoline::binary::FuncType;
using isoline::binary::GlobalType;
using isoline::binary::HeapType;
using isoline::binary::Mutability;
using isoline::binary::Nullable;
using isoline::binary::TableType;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::code;
using isoline::binary::testing::encodeValueType;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::localGet;
using isoline::binary::testing::localSet;
using isoline::binary::testing::ModuleBuilder;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::InstanceOptions;
using isoline::interpreter::testing::Harness;
using isoline::interpreter::testing::referenceAndInterpreterOfEachDispatch;
using isoline::runtime::Abrupt;
using isoline::runtime::ExecutionMode;
using isoline::runtime::ExternValue;
using isoline::runtime::F64;
using isoline::runtime::HostContext;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::makeHostFunction;
using isoline::runtime::RawValue;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Store;
using isoline::runtime::Thrown;
using isoline::runtime::Value;

namespace binary = isoline::binary;

namespace
{

/// (ref null $0): a nullable reference to the module's type 0, a function type.
inline constexpr auto NullableType0 = binary::concreteRef(0, Nullable::Yes);

/// The module's types, by index.
enum class TypeIndex : uint8_t
{
    Nullary,          ///< [] -> []: the concrete type of NullableType0.
    ReturnsFuncRef,   ///< [] -> [funcref]
    ReturnsExternRef, ///< [] -> [externref]
    ReturnsExnRef,    ///< [] -> [exnref]
    ReturnsType0,     ///< [] -> [(ref null $0)]
    Type0ToType0,     ///< [(ref null $0)] -> [(ref null $0)]: a block's type, and the identity's.
    TakesType0,       ///< [(ref null $0)] -> []: the tag's.
    FuncRefToFuncRef, ///< [funcref] -> [funcref]
    TwelveToType0,    ///< [(ref null $0) x 12] -> [(ref null $0)]: arguments past the registers.
};

/// How many parameters TypeIndex::TwelveToType0 takes: more references than any target passes in registers.
inline constexpr auto StackArgumentCount = uint8_t { 12 };

/// The null a host makes up: a funcref null that names a store's type, not its hierarchy's bottom.
inline constexpr auto HostNull = Ref { .kind = RefKind::Null,
                                       .heap = { .kind = AbstractHeapType::Concrete, .typeIndex = 3 },
                                       .address = 0 };

/// One way a null is made or carried, and the bottom it must come back as.
struct NullRow
{
    std::string_view name;   ///< What made it, and the path it took.
    uint32_t function;       ///< The function that returns it.
    std::vector<Value> args; ///< The function's arguments.
    AbstractHeapType bottom; ///< The heap it must come back with: its hierarchy's bottom.
};

/// The function indices of the module nullModule() builds: the imported host function is 0.
enum class FunctionIndex : uint8_t
{
    HostImport,
    RefNullConcrete,
    RefNullFunc,
    RefNullExtern,
    RefNullExn,
    RefNullNoExn,
    DefaultedConcreteLocal,
    DefaultedExternLocal,
    DefaultedTableElement,
    DefaultedExternTableElement,
    DefaultedGlobal,
    DefaultedExternGlobal,
    TableGrow,
    TableFill,
    HostResult,
    ExceptionPayload,
    BlockParameter,
    Select,
    LocalRoundTrip,
    CallRoundTrip,
    Identity,
    TableRoundTrip,
    GlobalRoundTrip,
    HostArgument,
    ThrowsUncaught,
    ElementSegment,
    TableInitializer,
    TailCallRoundTrip,
    CallRefRoundTrip,
    TailCallRefRoundTrip,
    StackArguments,
    LastOfTwelve,
};

/// The index of @p type in the module's type section.
[[nodiscard]] constexpr uint8_t indexOf(TypeIndex type) noexcept
{
    return std::to_underlying(type);
}

/// The index of @p function in the module's function index space.
[[nodiscard]] constexpr uint8_t indexOf(FunctionIndex function) noexcept
{
    return std::to_underlying(function);
}

/// ref.null $0.
[[nodiscard]] Bytes refNullType0()
{
    return { 0xD0, 0x00 };
}

/// The module whose functions, by FunctionIndex, each return a null made or carried one way.
///
/// Table 0 is of (ref null $0), two elements of up to ten; table 1 of externref, one element; table 2 of
/// (ref null $0), one element its initializer ref.null $0 fills. Element segment 0 is passive: two
/// ref.null $0 items. Global 0 is a
/// mutable (ref null $0), global 1 an immutable externref, both null. Tag 0 takes a (ref null $0). The host
/// import returns HostNull. Element segment 1 declares the identity, which ref.func names.
[[nodiscard]] ModuleBuilder nullModule()
{
    auto module = ModuleBuilder {};
    module.type(FuncType {});
    module.type(FuncType { .params = {}, .results = { binary::FuncRef } });
    module.type(FuncType { .params = {}, .results = { binary::ExternRef } });
    module.type(FuncType { .params = {}, .results = { binary::ExnRef } });
    module.type(FuncType { .params = {}, .results = { NullableType0 } });
    module.type(FuncType { .params = { NullableType0 }, .results = { NullableType0 } });
    module.type(FuncType { .params = { NullableType0 }, .results = {} });
    module.type(FuncType { .params = { binary::FuncRef }, .results = { binary::FuncRef } });
    module.type(
        FuncType { .params = std::vector(StackArgumentCount, NullableType0), .results = { NullableType0 } });
    module.importFunction("env", "host", indexOf(TypeIndex::ReturnsFuncRef));
    module.table(TableType { .element = NullableType0, .limits = { .min = 2, .max = 10 } });
    module.table(TableType { .element = binary::ExternRef, .limits = { .min = 1, .max = 1 } });
    module.table(TableType { .element = NullableType0, .limits = { .min = 1, .max = 1 } }, refNullType0());
    // A passive segment of (ref null $0), its two items ref.null $0 expressions.
    module.element(code({ { 0x05 },
                          encodeValueType(NullableType0),
                          { 0x02 },
                          refNullType0(),
                          { 0x0B },
                          refNullType0(),
                          { 0x0B } }));
    module.global(GlobalType { .type = NullableType0, .mutability = Mutability::Var }, refNullType0());
    module.global(GlobalType { .type = binary::ExternRef, .mutability = Mutability::Const }, { 0xD0, 0x6F });
    // A declarative segment of the identity, for ref.func.
    module.element({ 0x03, 0x00, 0x01, indexOf(FunctionIndex::Identity) });
    module.tag(indexOf(TypeIndex::TakesType0));
    auto const type0 = encodeValueType(NullableType0);

    module.function(indexOf(TypeIndex::ReturnsType0), {}, refNullType0());
    module.function(indexOf(TypeIndex::ReturnsFuncRef), {}, { 0xD0, 0x70 });
    module.function(indexOf(TypeIndex::ReturnsExternRef), {}, { 0xD0, 0x6F });
    module.function(indexOf(TypeIndex::ReturnsExnRef), {}, { 0xD0, 0x69 });
    module.function(indexOf(TypeIndex::ReturnsExnRef), {}, { 0xD0, 0x74 });
    module.function(indexOf(TypeIndex::ReturnsType0), { NullableType0 }, localGet(0));
    module.function(indexOf(TypeIndex::ReturnsExternRef), { binary::ExternRef }, localGet(0));
    module.function(indexOf(TypeIndex::ReturnsType0), {}, code({ i32Const(1), { 0x25, 0x00 } }));
    module.function(indexOf(TypeIndex::ReturnsExternRef), {}, code({ i32Const(0), { 0x25, 0x01 } }));
    module.function(indexOf(TypeIndex::ReturnsType0), {}, { 0x23, 0x00 });
    module.function(indexOf(TypeIndex::ReturnsExternRef), {}, { 0x23, 0x01 });
    // table.grow by one with ref.null $0, then table.get of the slot it added (at the old size).
    module.function(indexOf(TypeIndex::ReturnsType0),
                    {},
                    code({ refNullType0(), i32Const(1), { 0xFC, 15, 0x00 }, { 0x25, 0x00 } }));
    // table.fill of both slots with ref.null $0, then table.get of slot 1.
    module.function(
        indexOf(TypeIndex::ReturnsType0),
        {},
        code({ i32Const(0), refNullType0(), i32Const(2), { 0xFC, 17, 0x00 }, i32Const(1), { 0x25, 0x00 } }));
    module.function(indexOf(TypeIndex::ReturnsFuncRef), {}, { 0x10, indexOf(FunctionIndex::HostImport) });
    // block (result (ref null $0)) { try_table catch 0 0 { throw 0 of ref.null $0 } unreachable }
    module.function(indexOf(TypeIndex::ReturnsType0),
                    {},
                    code({ { 0x02 },
                           type0,
                           { 0x1F, 0x40, 0x01, 0x00, 0x00, 0x00 },
                           refNullType0(),
                           { 0x08, 0x00, 0x0B, 0x00, 0x0B } }));
    module.function(indexOf(TypeIndex::ReturnsType0),
                    {},
                    code({ refNullType0(), { 0x02, indexOf(TypeIndex::Type0ToType0), 0x0B } }));
    module.function(indexOf(TypeIndex::ReturnsType0),
                    {},
                    code({ refNullType0(), refNullType0(), i32Const(1), { 0x1C, 0x01 }, type0 }));
    module.function(indexOf(TypeIndex::ReturnsType0),
                    { NullableType0 },
                    code({ refNullType0(), localSet(0), localGet(0) }));
    module.function(indexOf(TypeIndex::ReturnsType0),
                    {},
                    code({ refNullType0(), { 0x10, indexOf(FunctionIndex::Identity) } }));
    module.function(indexOf(TypeIndex::Type0ToType0), {}, localGet(0));
    module.function(indexOf(TypeIndex::ReturnsType0),
                    {},
                    code({ i32Const(1), refNullType0(), { 0x26, 0x00 }, i32Const(1), { 0x25, 0x00 } }));
    module.function(
        indexOf(TypeIndex::ReturnsType0), {}, code({ refNullType0(), { 0x24, 0x00, 0x23, 0x00 } }));
    module.function(indexOf(TypeIndex::FuncRefToFuncRef), {}, localGet(0));
    module.function(indexOf(TypeIndex::Nullary), {}, code({ refNullType0(), { 0x08, 0x00 } }));
    // table.init of table 0's both slots from segment 0, then table.get of slot 1.
    module.function(indexOf(TypeIndex::ReturnsType0),
                    {},
                    code({ i32Const(0),
                           i32Const(0),
                           i32Const(2),
                           { 0xFC, 12, 0x00, 0x00 },
                           i32Const(1),
                           { 0x25, 0x00 } }));
    module.function(indexOf(TypeIndex::ReturnsType0), {}, code({ i32Const(0), { 0x25, 0x02 } }));
    // return_call of the identity; call_ref and return_call_ref of a reference to it.
    module.function(indexOf(TypeIndex::ReturnsType0),
                    {},
                    code({ refNullType0(), { 0x12, indexOf(FunctionIndex::Identity) } }));
    module.function(
        indexOf(TypeIndex::ReturnsType0),
        {},
        code({ refNullType0(),
               { 0xD2, indexOf(FunctionIndex::Identity), 0x14, indexOf(TypeIndex::Type0ToType0) } }));
    module.function(
        indexOf(TypeIndex::ReturnsType0),
        {},
        code({ refNullType0(),
               { 0xD2, indexOf(FunctionIndex::Identity), 0x15, indexOf(TypeIndex::Type0ToType0) } }));
    // A return_call passing twelve nulls, the last of which LastOfTwelve returns: a stack argument.
    auto twelve = Bytes {};
    for ([[maybe_unused]] auto const argument: std::views::iota(uint8_t { 0 }, StackArgumentCount))
        twelve = code({ twelve, refNullType0() });
    module.function(indexOf(TypeIndex::ReturnsType0),
                    {},
                    code({ twelve, { 0x12, indexOf(FunctionIndex::LastOfTwelve) } }));
    module.function(indexOf(TypeIndex::TwelveToType0), {}, localGet(StackArgumentCount - 1));
    return module;
}

/// The imports of nullModule(): a host function that returns HostNull.
[[nodiscard]] std::vector<ExternValue> hostImports(Store& store)
{
    auto const address = store.addHostFunction(
        FuncType { .params = {}, .results = { binary::FuncRef } },
        makeHostFunction([](HostContext&,
                            std::span<Value const>,
                            std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
            results.front() = HostNull;
            return {};
        }));
    REQUIRE(address.has_value());
    return { ExternValue { .kind = binary::ExternKind::Func, .address = *address } };
}

/// Whether @p value is the null of @p bottom, with type index 0.
[[nodiscard]] bool isBottomNull(Value const& value, AbstractHeapType bottom)
{
    return value
           == Value { Ref { .kind = RefKind::Null, .heap = HeapType { .kind = bottom }, .address = 0 } };
}

/// The raw cell of the null of @p bottom, written out: its tag word, RefKind::Null (0) in bits 0 to 7 and the
/// bottom's kind in bits 8 to 15, type index 0, then address 0.
[[nodiscard]] RawValue bottomCell(AbstractHeapType bottom)
{
    return RawValue { .words = { uint64_t { std::to_underlying(bottom) } << 8U, 0 } };
}

} // namespace

namespace
{

/// A funcref null as a host passes it in: its static heap, not its bottom.
inline constexpr auto FuncNull =
    Ref { .kind = RefKind::Null, .heap = { .kind = AbstractHeapType::Func }, .address = 0 };

/// Every way nullModule() makes or carries a null, and the bottom each must come back as.
[[nodiscard]] std::vector<NullRow> nullRows()
{
    return std::vector<NullRow> {
        { .name = "ref.null $t",
          .function = indexOf(FunctionIndex::RefNullConcrete),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "ref.null func",
          .function = indexOf(FunctionIndex::RefNullFunc),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "ref.null extern",
          .function = indexOf(FunctionIndex::RefNullExtern),
          .args = {},
          .bottom = AbstractHeapType::NoExtern },
        { .name = "ref.null exn",
          .function = indexOf(FunctionIndex::RefNullExn),
          .args = {},
          .bottom = AbstractHeapType::NoExn },
        { .name = "ref.null noexn",
          .function = indexOf(FunctionIndex::RefNullNoExn),
          .args = {},
          .bottom = AbstractHeapType::NoExn },
        { .name = "a defaulted (ref null $t) local",
          .function = indexOf(FunctionIndex::DefaultedConcreteLocal),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "a defaulted externref local",
          .function = indexOf(FunctionIndex::DefaultedExternLocal),
          .args = {},
          .bottom = AbstractHeapType::NoExtern },
        { .name = "a defaulted (ref null $t) table element",
          .function = indexOf(FunctionIndex::DefaultedTableElement),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "a defaulted externref table element",
          .function = indexOf(FunctionIndex::DefaultedExternTableElement),
          .args = {},
          .bottom = AbstractHeapType::NoExtern },
        { .name = "a (ref null $t) global initialized by ref.null $t",
          .function = indexOf(FunctionIndex::DefaultedGlobal),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "an externref global initialized by ref.null extern",
          .function = indexOf(FunctionIndex::DefaultedExternGlobal),
          .args = {},
          .bottom = AbstractHeapType::NoExtern },
        { .name = "table.grow with ref.null $t",
          .function = indexOf(FunctionIndex::TableGrow),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "table.fill with ref.null $t",
          .function = indexOf(FunctionIndex::TableFill),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "a host result",
          .function = indexOf(FunctionIndex::HostResult),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "an exception payload",
          .function = indexOf(FunctionIndex::ExceptionPayload),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "through a block parameter",
          .function = indexOf(FunctionIndex::BlockParameter),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "through select",
          .function = indexOf(FunctionIndex::Select),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "through a local",
          .function = indexOf(FunctionIndex::LocalRoundTrip),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "through a call",
          .function = indexOf(FunctionIndex::CallRoundTrip),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "through a table",
          .function = indexOf(FunctionIndex::TableRoundTrip),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "through a global",
          .function = indexOf(FunctionIndex::GlobalRoundTrip),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "a host argument",
          .function = indexOf(FunctionIndex::HostArgument),
          .args = { FuncNull },
          .bottom = AbstractHeapType::NoFunc },
        { .name = "an element segment's ref.null $t item, by table.init",
          .function = indexOf(FunctionIndex::ElementSegment),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "a table initializer's ref.null $t",
          .function = indexOf(FunctionIndex::TableInitializer),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "through a return_call",
          .function = indexOf(FunctionIndex::TailCallRoundTrip),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "through a call_ref",
          .function = indexOf(FunctionIndex::CallRefRoundTrip),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "through a return_call_ref",
          .function = indexOf(FunctionIndex::TailCallRefRoundTrip),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
        { .name = "through a tail call's stack argument",
          .function = indexOf(FunctionIndex::StackArguments),
          .args = {},
          .bottom = AbstractHeapType::NoFunc },
    };
}

/// Checks what an engine left in @p store of @p instance, an instance of nullModule() whose functions ran:
/// every table slot and global is its hierarchy's bottom, a global's raw cell too.
void checkStoredNulls(Store const& store, isoline::runtime::ModuleInstance const& instance)
{
    for (auto const address: instance.tables)
        for (auto const& element: isoline::runtime::testing::elementsOf(store.table(address)))
        {
            auto const bottom = store.table(address).type.element.heap.kind == AbstractHeapType::Extern
                                    ? AbstractHeapType::NoExtern
                                    : AbstractHeapType::NoFunc;
            CHECK(isBottomNull(element, bottom));
        }
    // A global's raw cell, not only its decoded value: the words every engine (and compiled code) reads.
    CHECK(store.global(instance.globals.at(0)).cell == bottomCell(AbstractHeapType::NoFunc));
    CHECK(store.global(instance.globals.at(1)).cell == bottomCell(AbstractHeapType::NoExtern));
}

} // namespace

TEST_CASE("NullNormalization.everyEngineStoresTheBottom")
{
    SECTION("the reference interpreter and the interpreter")
    {
        auto const engine = referenceAndInterpreterOfEachDispatch();
        auto harness = Harness { nullModule(), engine, hostImports };
        for (auto const& row: nullRows())
        {
            CAPTURE(row.name);
            CHECK(isBottomNull(harness.result(row.function, row.args), row.bottom));
        }

        // What the engine left in the store: every table slot and global, and an uncaught exception's
        // payload.
        checkStoredNulls(harness.store(), harness.instance());
        auto const uncaught = harness.outcome(indexOf(FunctionIndex::ThrowsUncaught));
        REQUIRE_FALSE(uncaught.has_value());
        REQUIRE(std::holds_alternative<Thrown>(uncaught.error()));
        auto const& payload = harness.store().exception(std::get<Thrown>(uncaught.error()).exception).payload;
        REQUIRE(payload.size() == 1);
        CHECK(isBottomNull(payload.front(), AbstractHeapType::NoFunc));
    }

    SECTION("the compiled engine")
    {
        // The compiled engine in both modes, compiling for every feature planned for it (all() but what is
        // not planned), tail calls, typed function references and exception handling included: the same
        // rows, and an uncaught exception's payload.
        if (!hostRunsCompiledCode())
            SKIP("this host runs no compiled code");
        auto const bytes = nullModule().build();
        auto const module = isoline::validate::ValidatedModule::load(
            bytes, isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
        REQUIRE(module.has_value());
        for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        {
            CAPTURE(mode);
            auto config = hostConfig(mode, {});
            config.features = isoline::compiler::plannedFeatures();
            auto compiled =
                CompiledInstance::create(*module, config, InstanceOptions { .imports = hostImports });
            INFO((compiled ? std::string { "compiled" } : isoline::compiler::describe(compiled.error())));
            REQUIRE(compiled.has_value());
            auto& store = (*compiled)->store();
            auto const& instance = store.moduleInstance(0);
            for (auto const& row: nullRows())
            {
                CAPTURE(row.name);
                auto const results = (*compiled)->invoke(instance.functions.at(row.function), row.args);
                REQUIRE(results.has_value());
                REQUIRE(results->size() == 1);
                CHECK(isBottomNull(results->front(), row.bottom));
            }
            checkStoredNulls(store, instance);
            auto const uncaught =
                (*compiled)->invoke(instance.functions.at(indexOf(FunctionIndex::ThrowsUncaught)), {});
            REQUIRE_FALSE(uncaught.has_value());
            REQUIRE(std::holds_alternative<Thrown>(uncaught.error()));
            auto const& payload = store.exception(std::get<Thrown>(uncaught.error()).exception).payload;
            REQUIRE(payload.size() == 1);
            CHECK(isBottomNull(payload.front(), AbstractHeapType::NoFunc));
        }
    }
}

TEST_CASE("HostBoundary.hostNullIsNormalized")
{
    // A host's null names a store type, not its hierarchy's bottom: the guest sees nofunc, whether the null
    // came in as an argument or a result, and so does whatever the host stores directly: a table's initial
    // and grown slots, a global, an exception payload.
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto harness = Harness { nullModule(), engine, hostImports };
    CHECK(isBottomNull(harness.result(indexOf(FunctionIndex::HostArgument), { HostNull }),
                       AbstractHeapType::NoFunc));
    CHECK(isBottomNull(harness.result(indexOf(FunctionIndex::HostResult)), AbstractHeapType::NoFunc));

    auto& store = harness.store();
    auto const table =
        store.addTable(TableType { .element = binary::FuncRef, .limits = { .min = 1, .max = 2 } }, HostNull);
    REQUIRE(table.has_value());
    REQUIRE(store.growTable(*table, 1, HostNull).has_value());
    for (auto const& element: isoline::runtime::testing::elementsOf(store.table(*table)))
        CHECK(isBottomNull(element, AbstractHeapType::NoFunc));
    auto const global =
        store.addGlobal(GlobalType { .type = binary::FuncRef, .mutability = Mutability::Var }, HostNull);
    CHECK(isBottomNull(store.global(global).value(), AbstractHeapType::NoFunc));
    auto const exception = store.addException(harness.instance().tags.at(0), { HostNull });
    REQUIRE(exception.has_value());
    CHECK(isBottomNull(store.exception(*exception).payload.front(), AbstractHeapType::NoFunc));
}

TEST_CASE("HostBoundary.hostCalleeSeesTheBottom")
{
    // A host function's arguments are stored values too: called by the guest with ref.null $0, or invoked by
    // a host with a null that names a store type, it sees nofunc.
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto seen = std::vector<Value> {};
    auto module = ModuleBuilder {};
    module.type(FuncType {});
    module.type(FuncType { .params = { binary::FuncRef }, .results = {} });
    module.importFunction("env", "sink", 1);
    module.function(0, {}, code({ refNullType0(), { 0x10, 0x00 } }));
    auto const imports = [&seen](Store& store) {
        auto const address = store.addHostFunction(
            FuncType { .params = { binary::FuncRef }, .results = {} },
            makeHostFunction([&seen](HostContext&,
                                     std::span<Value const> args,
                                     std::span<Value>) noexcept -> std::expected<void, Abrupt> {
                seen.push_back(args.front());
                return {};
            }));
        REQUIRE(address.has_value());
        return std::vector { ExternValue { .kind = binary::ExternKind::Func, .address = *address } };
    };
    auto harness = Harness { module, engine, imports };
    REQUIRE(harness.outcome(1).has_value());
    // This store holds two types, so the null names TypeId 1: HostNull's 3 is no type of it, which
    // checkValues() refuses.
    auto const storeNull = Ref { .kind = RefKind::Null,
                                 .heap = { .kind = AbstractHeapType::Concrete, .typeIndex = 1 },
                                 .address = 0 };
    REQUIRE(harness.outcome(0, { storeNull }).has_value());
    REQUIRE(seen.size() == 2);
    for (auto const& value: seen)
        CHECK(isBottomNull(value, AbstractHeapType::NoFunc));
}

namespace
{

/// anyref: a nullable reference to anything of any's hierarchy.
inline constexpr auto AnyRef = binary::ValueType { .kind = binary::ValueKind::Ref,
                                                   .nullable = Nullable::Yes,
                                                   .heap = { .kind = AbstractHeapType::Any } };

/// The types of structNullModule(), by index.
enum class GcTypeIndex : uint8_t
{
    Struct,         ///< (struct): the concrete type of the nulls made.
    Array,          ///< (array (mut i8))
    ReturnsAnyRef,  ///< [] -> [anyref]
    AnyRefToAnyRef, ///< [anyref] -> [anyref]: the host identity's.
    TakesStruct,    ///< [(ref null $struct)] -> []: the tag's.
    ReturnsStruct,  ///< [] -> [(ref null $struct)]
};

/// The functions of structNullModule(), by index: the imported host identity is 0, the imported host
/// function that makes a null of the struct type up is 1.
enum class GcFunctionIndex : uint8_t
{
    HostIdentity,
    HostStructNull,
    ThrowCaught,
    HostRoundTrip,
    DefaultedLocal,
    DefaultedTableElement,
    ArrayNull,
    GlobalRoundTrip,
    HostResult,
};

/// The index of @p type in structNullModule()'s type section.
[[nodiscard]] constexpr uint8_t indexOf(GcTypeIndex type) noexcept
{
    return std::to_underlying(type);
}

/// The index of @p function in structNullModule()'s function index space.
[[nodiscard]] constexpr uint8_t indexOf(GcFunctionIndex function) noexcept
{
    return std::to_underlying(function);
}

/// ref.null of the module's type @p index.
[[nodiscard]] Bytes refNullOf(GcTypeIndex index)
{
    return { 0xD0, indexOf(index) };
}

/// A module whose functions, by GcFunctionIndex, each return a null of a struct or an array type, made or
/// carried one way: none of them a GC instruction, so every engine runs them today.
///
/// Table 0 is of (ref null $struct), one element. Global 0 is an immutable (ref null $struct), global 1 a
/// mutable anyref, both null. Tag 0 takes a (ref null $struct). The host imports are an identity of anyref
/// and a function that returns a null naming the struct type's TypeId.
[[nodiscard]] ModuleBuilder structNullModule()
{
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5F, 0x00 });
    module.typeEntry({ 0x5E, 0x78, 0x01 });
    module.type(FuncType { .params = {}, .results = { AnyRef } });
    module.type(FuncType { .params = { AnyRef }, .results = { AnyRef } });
    auto const structType = binary::concreteRef(indexOf(GcTypeIndex::Struct), Nullable::Yes);
    module.type(FuncType { .params = { structType }, .results = {} });
    module.type(FuncType { .params = {}, .results = { structType } });
    module.importFunction("env", "identity", indexOf(GcTypeIndex::AnyRefToAnyRef));
    module.importFunction("env", "structNull", indexOf(GcTypeIndex::ReturnsAnyRef));
    module.table(TableType { .element = structType, .limits = { .min = 1, .max = 1 } });
    module.global(GlobalType { .type = structType, .mutability = Mutability::Const },
                  refNullOf(GcTypeIndex::Struct));
    module.global(GlobalType { .type = AnyRef, .mutability = Mutability::Var }, { 0xD0, 0x6E });
    module.tag(indexOf(GcTypeIndex::TakesStruct));
    module.exportEntity("structNull", binary::ExternKind::Global, 0);
    module.exportEntity("any", binary::ExternKind::Global, 1);

    // block (result (ref null $struct)) { try_table catch 0 0 { throw 0 of ref.null $struct } unreachable }
    module.function(indexOf(GcTypeIndex::ReturnsStruct),
                    {},
                    code({ { 0x02 },
                           encodeValueType(structType),
                           { 0x1F, 0x40, 0x01, 0x00, 0x00, 0x00 },
                           refNullOf(GcTypeIndex::Struct),
                           { 0x08, 0x00, 0x0B, 0x00, 0x0B } }));
    module.function(
        indexOf(GcTypeIndex::ReturnsAnyRef),
        {},
        code({ refNullOf(GcTypeIndex::Struct), { 0x10, indexOf(GcFunctionIndex::HostIdentity) } }));
    module.function(indexOf(GcTypeIndex::ReturnsStruct), { structType }, localGet(0));
    module.function(indexOf(GcTypeIndex::ReturnsStruct), {}, code({ i32Const(0), { 0x25, 0x00 } }));
    module.function(indexOf(GcTypeIndex::ReturnsAnyRef), {}, refNullOf(GcTypeIndex::Array));
    // global.set 1 (global.get 0), then global.get 1.
    module.function(indexOf(GcTypeIndex::ReturnsAnyRef), {}, { 0x23, 0x00, 0x24, 0x01, 0x23, 0x01 });
    module.function(
        indexOf(GcTypeIndex::ReturnsAnyRef), {}, { 0x10, indexOf(GcFunctionIndex::HostStructNull) });
    return module;
}

} // namespace

TEST_CASE("NullNormalization.structAndArrayNullsAreNone")
{
    // A struct or an array type's null is none on every engine, its composite kind's bottom: ref.null of the
    // type, a defaulted local or table element, a global, an exception payload a try_table catches, and
    // what crosses the host boundary both ways, from the guest and from a host that names the type.
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto seen = std::vector<Value> {};
    // A null naming the struct type by its TypeId, as a host may make it up; known once instantiated.
    auto hostNull = Ref {};
    auto const imports = [&seen, &hostNull](Store& store) {
        auto const identity = store.addHostFunction(
            FuncType { .params = { AnyRef }, .results = { AnyRef } },
            makeHostFunction([&seen](HostContext&,
                                     std::span<Value const> args,
                                     std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                seen.push_back(args.front());
                results.front() = args.front();
                return {};
            }));
        auto const structNull = store.addHostFunction(
            FuncType { .params = {}, .results = { AnyRef } },
            makeHostFunction([&hostNull](HostContext&,
                                         std::span<Value const>,
                                         std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                results.front() = hostNull;
                return {};
            }));
        REQUIRE(identity.has_value());
        REQUIRE(structNull.has_value());
        return std::vector { ExternValue { .kind = binary::ExternKind::Func, .address = *identity },
                             ExternValue { .kind = binary::ExternKind::Func, .address = *structNull } };
    };
    auto harness = Harness { structNullModule(), engine, imports };
    auto const& instance = harness.instance();
    hostNull = Ref { .kind = RefKind::Null,
                     .heap = { .kind = AbstractHeapType::Concrete,
                               .typeIndex = instance.types.at(indexOf(GcTypeIndex::Struct)) },
                     .address = 0 };
    for (auto const function: { GcFunctionIndex::ThrowCaught,
                                GcFunctionIndex::HostRoundTrip,
                                GcFunctionIndex::DefaultedLocal,
                                GcFunctionIndex::DefaultedTableElement,
                                GcFunctionIndex::ArrayNull,
                                GcFunctionIndex::GlobalRoundTrip,
                                GcFunctionIndex::HostResult })
    {
        CAPTURE(std::to_underlying(function));
        CHECK(isBottomNull(harness.result(indexOf(function)), AbstractHeapType::None));
    }
    CHECK(harness.store().global(instance.globals.at(0)).cell == bottomCell(AbstractHeapType::None));
    CHECK(isBottomNull(isoline::runtime::testing::elementsOf(harness.store().table(instance.tables.at(0)))[0],
                       AbstractHeapType::None));

    // A host's null naming the struct type by its TypeId enters as none: a host function's result (above),
    // an argument the host calls the identity with directly, and an exception payload.
    CHECK(isBottomNull(harness.result(indexOf(GcFunctionIndex::HostIdentity), { hostNull }),
                       AbstractHeapType::None));
    REQUIRE_FALSE(seen.empty());
    for (auto const& value: seen)
        CHECK(isBottomNull(value, AbstractHeapType::None));
    auto const exception = harness.store().addException(instance.tags.at(0), { hostNull });
    REQUIRE(exception.has_value());
    CHECK(isBottomNull(harness.store().exception(*exception).payload.front(), AbstractHeapType::None));
}

TEST_CASE("HostBoundary.onlyReferenceArgumentsAreNormalized")
{
    // invokeChecked() normalizes a host's nulls where the function has a reference parameter, wherever it is
    // among the numbers; a function of numbers alone is entered with its arguments as they are.
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto const mixed = std::vector { binary::I32, binary::FuncRef, binary::I64 };
    auto const numbers = std::vector { binary::I32, binary::I64, binary::F64 };
    auto module = ModuleBuilder {};
    module.type(FuncType { .params = mixed, .results = mixed });
    module.type(FuncType { .params = numbers, .results = numbers });
    module.function(0, {}, code({ localGet(0), localGet(1), localGet(2) }));
    module.function(1, {}, code({ localGet(0), localGet(1), localGet(2) }));
    auto harness = Harness { module, engine };

    // A funcref null of the func heap: of its type, but not its hierarchy's bottom.
    auto const funcNull =
        Ref { .kind = RefKind::Null, .heap = { .kind = AbstractHeapType::Func }, .address = 0 };
    auto const mixedResults = harness.outcome(0, { I32 { .bits = 7 }, funcNull, I64 { .bits = 9 } });
    REQUIRE(mixedResults.has_value());
    REQUIRE(mixedResults->size() == 3);
    CHECK(mixedResults->at(0) == Value { I32 { .bits = 7 } });
    CHECK(isBottomNull(mixedResults->at(1), AbstractHeapType::NoFunc));
    CHECK(mixedResults->at(2) == Value { I64 { .bits = 9 } });

    auto const numberArgs = std::vector<Value> { I32 { .bits = 0xFFFF'FFFF },
                                                 I64 { .bits = 0x8000'0000'0000'0001 },
                                                 F64 { .bits = 0x4009'21FB'5444'2D18 } };
    auto const numberResults = harness.outcome(1, numberArgs);
    REQUIRE(numberResults.has_value());
    CHECK(*numberResults == numberArgs);
}
