// SPDX-License-Identifier: Apache-2.0
//
// Typed host functions (docs/design/typed-host-functions.md): what every engine runs through their generic
// call, and the thunk compiled code calls natively, by its own words.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <bit>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/runtime/TypedHostFunction.hpp>
#include <isoline/runtime/TypedValue.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::api::V128;
using isoline::runtime::Abrupt;
using isoline::runtime::RawValue;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::TypedHostFrame;
using isoline::runtime::TypedHostKind;
using isoline::runtime::TypedHostRecord;
using isoline::runtime::TypedHostResult;

static_assert(isoline::runtime::IsTypedHostSignature<uint32_t(uint32_t)>);
static_assert(isoline::runtime::IsTypedHostSignature<void()>);
static_assert(isoline::runtime::IsTypedHostSignature<std::tuple<int64_t, float>(V128, double)>);
static_assert(!isoline::runtime::IsTypedHostSignature<uint32_t(isoline::runtime::Ref)>);
static_assert(!isoline::runtime::IsTypedHostSignature<isoline::runtime::Ref()>);

namespace
{

/// A guest calling one import of each signature the cases make, each through an export of its own.
constexpr auto Guest = std::string_view { R"((module
  (import "host" "identity" (func $identity (param i32) (result i32)))
  (import "host" "mixed" (func $mixed (param i64 f32 f64) (result f64)))
  (import "host" "nothing" (func $nothing))
  (import "host" "vector" (func $vector (param v128) (result v128)))
  (import "host" "swap" (func $swap (param i32 i64) (result i64 i32)))
  (func (export "identity") (param i32) (result i32) (call $identity (local.get 0)))
  (func (export "mixed") (param i64 f32 f64) (result f64) (call $mixed (local.get 0) (local.get 1) (local.get 2)))
  (func (export "nothing") (call $nothing))
  (func (export "vector") (param v128) (result v128) (call $vector (local.get 0)))
  (func (export "swap") (param i32 i64) (result i64 i32) (call $swap (local.get 0) (local.get 1))))
)" };

/// The function type of @p params to @p results.
isoline::api::FuncType typeOf(std::vector<isoline::binary::ValueType> params,
                              std::vector<isoline::binary::ValueType> results)
{
    return isoline::api::FuncType { .params = std::move(params), .results = std::move(results) };
}

/// The guest instantiated on @p row's engine with typed host functions for its imports; @p identity is its
/// "identity" import.
struct Linked
{
    explicit Linked(isoline::api::testing::EngineRow const& row,
                    std::shared_ptr<isoline::api::IHostFunction> identity):
        engine { configOf(row) }, allocator { engine.defaultMemoryAllocator() }, store { engine, *allocator }
    {
        using isoline::binary::F32;
        using isoline::binary::F64;
        using isoline::binary::I32;
        using isoline::binary::I64;
        auto imports = isoline::api::Imports {};
        imports.define("host", "identity", typeOf({ I32 }, { I32 }), std::move(identity));
        imports.define(
            "host",
            "mixed",
            typeOf({ I64, F32, F64 }, { F64 }),
            isoline::api::makeTypedHostFunction<double(int64_t, float, double)>(
                [](int64_t a, float b, double c) noexcept { return (static_cast<double>(a) * b) + c; }));
        imports.define("host",
                       "nothing",
                       typeOf({}, {}),
                       isoline::api::makeTypedHostFunction<void()>([this]() noexcept { ++nothingCalls; }));
        imports.define("host",
                       "vector",
                       typeOf({ isoline::binary::V128 }, { isoline::binary::V128 }),
                       isoline::api::makeTypedHostFunction<V128(V128)>([](V128 value) noexcept {
                           return V128 { .lanes = { value.lanes[1], value.lanes[0] } };
                       }));
        imports.define("host",
                       "swap",
                       typeOf({ I32, I64 }, { I64, I32 }),
                       isoline::api::makeTypedHostFunction<std::tuple<int64_t, uint32_t>(uint32_t, int64_t)>(
                           [](uint32_t a, int64_t b) noexcept { return std::tuple { b, a }; }));
        auto bytes = isoline::text::compileText(Guest, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto const module = engine.load(*bytes);
        REQUIRE(module.has_value());
        auto made = store.instantiate(*module, imports);
        REQUIRE(made.has_value());
        instance.emplace(*made);
    }

    /// An engine configuration of @p row's engine.
    static isoline::api::EngineConfig configOf(isoline::api::testing::EngineRow const& row)
    {
        auto config = isoline::api::EngineConfig {};
        config.engine = row.engine;
        config.dispatch = row.dispatch;
        config.features = row.features;
        config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
        return config;
    }

    isoline::api::Engine engine;
    std::unique_ptr<isoline::api::IMemoryAllocator> allocator;
    isoline::api::Store store;
    std::optional<isoline::api::Instance> instance;
    int nothingCalls = 0;
};

/// The identity leaf.
auto identity()
{
    return isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
        [](uint32_t value) noexcept { return value; });
}

/// The trap of @p result, if it is one.
template <typename Result>
std::optional<TrapCode> trapOf(Result const& result)
{
    if (result)
        return std::nullopt;
    auto const* const trap = std::get_if<isoline::api::Trap>(&result.error().detail);
    return trap != nullptr ? std::optional { trap->code } : std::nullopt;
}

/// The thunk of @p record, called with @p words.
template <typename... Words>
TypedHostResult callThunk(TypedHostRecord const& record, TypedHostFrame& frame, Words... words)
{
    using Thunk = TypedHostResult (*)(void const*, TypedHostFrame*, decltype(uint64_t { words })...) noexcept;
    return std::bit_cast<Thunk>(record.thunk)(record.callable, &frame, uint64_t { words }...);
}

} // namespace

TEST_CASE("TypedHostFunction.everyEngineCallsItThroughItsGenericCall", "[typed-host]")
{
    auto const row = GENERATE(from_range(isoline::api::testing::engineRows()));
    CAPTURE(row);
    auto linked = Linked { row, identity() };
    auto& store = linked.store;
    auto const& instance = *linked.instance;
    CHECK(instance.typed<uint32_t(uint32_t)>("identity")->call(store, 41) == 41U);
    CHECK(instance.typed<double(int64_t, float, double)>("mixed")->call(store, 3, 1.5F, 0.25) == 4.75);
    REQUIRE(instance.typed<void()>("nothing")->call(store).has_value());
    CHECK(linked.nothingCalls == 1);
    auto const swapped = instance.typed<V128(V128)>("vector")->call(store, V128 { .lanes = { 1, 2 } });
    REQUIRE(swapped.has_value());
    CHECK(swapped->lanes == std::array<uint64_t, 2> { 2, 1 });
    auto const pair =
        instance.typed<std::tuple<int64_t, uint32_t>(uint32_t, int64_t)>("swap")->call(store, 7, -9);
    CHECK(pair == std::tuple<int64_t, uint32_t> { -9, 7 });
}

TEST_CASE("TypedHostFunction.anAbruptEndEndsTheCall", "[typed-host]")
{
    auto const row = GENERATE(from_range(isoline::api::testing::engineRows()));
    CAPTURE(row);
    auto linked = Linked { row,
                           isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                               [](uint32_t value) noexcept -> std::expected<uint32_t, Abrupt> {
                                   if (value == 3)
                                       return std::unexpected { Abrupt { Trap { TrapCode::HostTrap, 3 } } };
                                   return value;
                               }) };
    auto const call = linked.instance->typed<uint32_t(uint32_t)>("identity");
    auto const trapped = call->call(linked.store, 3);
    CHECK(trapOf(trapped) == TrapCode::HostTrap);
    CHECK(call->call(linked.store, 4) == 4U);
}

TEST_CASE("TypedHostFunction.aContextCallableIsGivenTheCallsContext", "[typed-host]")
{
    auto const row = GENERATE(from_range(isoline::api::testing::engineRows()));
    CAPTURE(row);
    auto callers = std::vector<std::optional<uint32_t>> {};
    auto linked = Linked { row,
                           isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                               [&](isoline::api::HostContext& context, uint32_t value) noexcept {
                                   callers.push_back(context.callerInstance());
                                   return value + 1;
                               }) };
    CHECK(linked.instance->typed<uint32_t(uint32_t)>("identity")->call(linked.store, 1) == 2U);
    REQUIRE(callers.size() == 1);
    CHECK(callers[0].has_value());
}

TEST_CASE("TypedHostFunction.itsRecordIsForItsOwnTypeAlone", "[typed-host]")
{
    using isoline::binary::I32;
    using isoline::binary::I64;
    auto const leaf = identity();
    auto const* const record = leaf->typedRecord(typeOf({ I32 }, { I32 }));
    REQUIRE(record != nullptr);
    CHECK(record->kind == TypedHostKind::Leaf);
    CHECK(record->callable != nullptr);
    CHECK(leaf->typedRecord(typeOf({ I64 }, { I32 })) == nullptr);
    CHECK(leaf->typedRecord(typeOf({ I32 }, {})) == nullptr);
    auto const context =
        isoline::api::makeTypedHostFunction<void()>([](isoline::api::HostContext&) noexcept {});
    REQUIRE(context->typedRecord(typeOf({}, {})) != nullptr);
    CHECK(context->typedRecord(typeOf({}, {}))->kind == TypedHostKind::Context);
    CHECK(isoline::api::makeHostFunction([](isoline::api::HostContext&,
                                            std::span<isoline::api::Value const>,
                                            std::span<isoline::api::Value>) noexcept
                                             -> std::expected<void, Abrupt> {
              return {};
          })->typedRecord(typeOf({}, {}))
          == nullptr);
}

TEST_CASE("TypedHostFunction.theThunkTakesWordsAndReturnsOneResultInItsValue", "[typed-host]")
{
    using isoline::binary::F32;
    using isoline::binary::F64;
    using isoline::binary::I64;
    auto const function = isoline::api::makeTypedHostFunction<double(int64_t, float, double)>(
        [](int64_t a, float b, double c) noexcept { return (static_cast<double>(a) * b) + c; });
    auto const* const record = function->typedRecord(typeOf({ I64, F32, F64 }, { F64 }));
    REQUIRE(record != nullptr);
    auto frame = TypedHostFrame {};
    auto const result = callThunk(*record,
                                  frame,
                                  static_cast<uint64_t>(int64_t { -2 }),
                                  uint64_t { std::bit_cast<uint32_t>(1.5F) },
                                  std::bit_cast<uint64_t>(0.25));
    CHECK(result.status == isoline::runtime::TypedHostSucceeded);
    CHECK(std::bit_cast<double>(result.value) == -2.75);
}

TEST_CASE("TypedHostFunction.theThunkTakesAVectorAsTheHostPassesOneAndReturnsItWhole", "[typed-host]")
{
    auto const function =
        isoline::api::makeTypedHostFunction<V128(uint32_t, V128)>([](uint32_t shift, V128 value) noexcept {
            return V128 { .lanes = { value.lanes[1] + shift, value.lanes[0] } };
        });
    auto const* const record = function->typedRecord(
        typeOf({ isoline::binary::I32, isoline::binary::V128 }, { isoline::binary::V128 }));
    REQUIRE(record != nullptr);
    auto frame = TypedHostFrame {};
#if ISOLINE_TYPED_HOST_NATIVE_VECTORS
    // A native vector in, a native vector out (arm64, x86-64 System V): no move between the register files.
    using Native = isoline::runtime::typed::NativeVector;
    using Thunk = Native (*)(void const*, TypedHostFrame*, uint64_t, Native) noexcept;
    auto const result = std::bit_cast<Thunk>(record->thunk)(
        record->callable, &frame, 5, isoline::runtime::typed::nativeVectorOf(10, 20));
    CHECK(std::bit_cast<std::array<uint64_t, 2>>(result) == std::array<uint64_t, 2> { 25, 10 });
#else
    // Two words in, the low 64 bits first; the result whole in the result's two words.
    auto const result = callThunk(*record, frame, uint64_t { 5 }, uint64_t { 10 }, uint64_t { 20 });
    CHECK(result.status == 25U);
    CHECK(result.value == 10U);
#endif
    // Its status apart in the frame.
    CHECK(frame.vectorStatus == isoline::runtime::TypedHostSucceeded);
}

TEST_CASE("TypedHostFunction.aVectorIsTwoWordsTheLowFirst", "[typed-host]")
{
    // A V128 as the thunk of words takes it, where the host passes no native vector (Microsoft x64): its two
    // words, the low 64 bits first.
    auto const words = std::array<uint64_t, 2> { 0x1122'3344'5566'7788, 0x99AA'BBCC'DDEE'FF00 };
    CHECK(isoline::runtime::typed::TypedValue<V128>::fromWords(words.data()).lanes
          == std::array<uint64_t, 2> { 0x1122'3344'5566'7788, 0x99AA'BBCC'DDEE'FF00 });
}

TEST_CASE("TypedHostFunction.theThunkReturnsSeveralResultsInCells", "[typed-host]")
{
    using isoline::binary::I32;
    using isoline::binary::I64;
    auto const function =
        isoline::api::makeTypedHostFunction<std::tuple<int64_t, uint32_t>(uint32_t, int64_t)>(
            [](uint32_t a, int64_t b) noexcept { return std::tuple { b, a }; });
    auto const* const record = function->typedRecord(typeOf({ I32, I64 }, { I64, I32 }));
    REQUIRE(record != nullptr);
    auto cells = std::array<RawValue, 2> {};
    auto frame = TypedHostFrame { .results = cells.data() };
    auto const result =
        callThunk(*record, frame, uint64_t { 0xFFFF'FFFF }, static_cast<uint64_t>(int64_t { -3 }));
    CHECK(result.status == isoline::runtime::TypedHostSucceeded);
    CHECK(std::bit_cast<std::array<uint64_t, 2>>(cells[0])
          == std::array<uint64_t, 2> { static_cast<uint64_t>(-3), 0 });
    CHECK(std::bit_cast<std::array<uint64_t, 2>>(cells[1]) == std::array<uint64_t, 2> { 0xFFFF'FFFF, 0 });
}

TEST_CASE("TypedHostFunction.theThunkLeavesAnAbruptEndInTheFrame", "[typed-host]")
{
    using isoline::binary::I32;
    auto const function = isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
        [](uint32_t value) noexcept -> std::expected<uint32_t, Abrupt> {
            if (value == 0)
                return std::unexpected { Abrupt { Trap { TrapCode::HostTrap, 7 } } };
            return value;
        });
    auto const* const record = function->typedRecord(typeOf({ I32 }, { I32 }));
    REQUIRE(record != nullptr);
    auto abrupt = std::optional<Abrupt> {};
    auto frame = TypedHostFrame { .abrupt = &abrupt };
    auto const ended = callThunk(*record, frame, uint64_t { 0 });
    CHECK(ended.status == isoline::runtime::TypedHostAbrupt);
    REQUIRE(abrupt.has_value());
    auto const* const trap = std::get_if<Trap>(&*abrupt);
    REQUIRE(trap != nullptr);
    CHECK(trap->code == TrapCode::HostTrap);
    CHECK(trap->subject == 7);
    auto const returned = callThunk(*record, frame, uint64_t { 9 });
    CHECK(returned.status == isoline::runtime::TypedHostSucceeded);
    CHECK(returned.value == 9U);
}

TEST_CASE("TypedHostFunction.anArgumentAfterAVectorIsItsOwn", "[typed-host]")
{
    auto const function = isoline::api::makeTypedHostFunction<uint64_t(V128, uint32_t)>(
        [](V128 value, uint32_t extra) noexcept {
            return (value.lanes[0] * 100) + (value.lanes[1] * 10) + extra;
        });
    auto const* const record = function->typedRecord(
        typeOf({ isoline::binary::V128, isoline::binary::I32 }, { isoline::binary::I64 }));
    REQUIRE(record != nullptr);
    auto frame = TypedHostFrame {};
#if ISOLINE_TYPED_HOST_NATIVE_VECTORS
    using Thunk = TypedHostResult (*)(
        void const*, TypedHostFrame*, isoline::runtime::typed::NativeVector, uint64_t) noexcept;
    auto const result = std::bit_cast<Thunk>(record->thunk)(
        record->callable, &frame, isoline::runtime::typed::nativeVectorOf(1, 2), 3);
#else
    // The word after a V128's two.
    auto const result = callThunk(*record, frame, uint64_t { 1 }, uint64_t { 2 }, uint64_t { 3 });
#endif
    CHECK(result.status == isoline::runtime::TypedHostSucceeded);
    CHECK(result.value == 123U);
}
TEST_CASE("TypedHostFunction.aVectorResultsAbruptEndLeavesTheNextCallItsOwn", "[typed-host]")
{
    // A V128 result's status waits in the frame (TypedHostFrame::vectorStatus), spent once read: a trap, then
    // a call that returns, on every engine.
    auto const row = GENERATE(from_range(isoline::api::testing::engineRows()));
    CAPTURE(row);
    auto config = isoline::api::EngineConfig {};
    config.engine = row.engine;
    config.dispatch = row.dispatch;
    config.features = row.features;
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    auto const engine = isoline::api::Engine { config };
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = isoline::api::Store { engine, *allocator };
    auto imports = isoline::api::Imports {};
    imports.define("host",
                   "vector",
                   typeOf({ isoline::binary::V128 }, { isoline::binary::V128 }),
                   isoline::api::makeTypedHostFunction<V128(V128)>(
                       [](V128 value) noexcept -> std::expected<V128, Abrupt> {
                           if (value.lanes[0] == 13)
                               return std::unexpected { Abrupt { Trap { TrapCode::HostTrap } } };
                           return V128 { .lanes = { value.lanes[1], value.lanes[0] } };
                       }));
    auto bytes = isoline::text::compileText(R"((module
  (import "host" "vector" (func $vector (param v128) (result v128)))
  (func (export "swap") (param v128) (result v128) (call $vector (local.get 0))))
)",
                                            isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto const instance = store.instantiate(*module, imports);
    REQUIRE(instance.has_value());
    auto const call = instance->typed<V128(V128)>("swap");
    REQUIRE(call.has_value());
    CHECK(trapOf(call->call(store, V128 { .lanes = { 13, 1 } })) == TrapCode::HostTrap);
    auto const swapped = call->call(store, V128 { .lanes = { 2, 3 } });
    REQUIRE(swapped.has_value());
    CHECK(swapped->lanes == std::array<uint64_t, 2> { 3, 2 });
    CHECK(trapOf(call->call(store, V128 { .lanes = { 13, 0 } })) == TrapCode::HostTrap);
}

TEST_CASE("TypedHostFunction.aContextCallablesVectorResultComesBackWhole", "[typed-host]")
{
    // A context callable's V128 result, behind an f32 argument, on every engine: through the executor's frame
    // on the compiled one, its status in the frame (TypedHostContextReturned) and the vector whole.
    auto const row = GENERATE(from_range(isoline::api::testing::engineRows()));
    CAPTURE(row);
    auto config = isoline::api::EngineConfig {};
    config.engine = row.engine;
    config.dispatch = row.dispatch;
    config.features = row.features;
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    auto const engine = isoline::api::Engine { config };
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = isoline::api::Store { engine, *allocator };
    auto callers = std::vector<std::optional<uint32_t>> {};
    auto imports = isoline::api::Imports {};
    imports.define(
        "host",
        "vector",
        typeOf({ isoline::binary::F32, isoline::binary::V128 }, { isoline::binary::V128 }),
        isoline::api::makeTypedHostFunction<V128(float, V128)>(
            [&callers](isoline::api::HostContext& context, float scale, V128 value) noexcept {
                callers.push_back(context.callerInstance());
                return V128 { .lanes = { value.lanes[1], value.lanes[0] + static_cast<uint64_t>(scale) } };
            }));
    auto bytes = isoline::text::compileText(R"((module
  (import "host" "vector" (func $vector (param f32 v128) (result v128)))
  (func (export "swap") (param f32 v128) (result v128) (call $vector (local.get 0) (local.get 1))))
)",
                                            isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto const instance = store.instantiate(*module, imports);
    REQUIRE(instance.has_value());
    auto const call = instance->typed<V128(float, V128)>("swap");
    REQUIRE(call.has_value());
    auto const swapped = call->call(store, 2.0F, V128 { .lanes = { 5, 7 } });
    REQUIRE(swapped.has_value());
    CHECK(swapped->lanes == std::array<uint64_t, 2> { 7, 7 });
    REQUIRE(callers.size() == 1);
    CHECK(callers[0].has_value());
}
