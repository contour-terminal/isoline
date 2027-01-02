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
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/Aggregates.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Roots.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/testing/DebuggedGuest.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/HostRoots.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

// What a debugger's client reads and changes of real guests, under every dispatch. A guest stops at its nops,
// or where a test says.

using isoline::api::F32;
using isoline::api::F64;
using isoline::api::I32;
using isoline::api::I64;
using isoline::api::Limit;
using isoline::api::Ref;
using isoline::api::RefKind;
using isoline::api::StoreLimits;
using isoline::api::Trap;
using isoline::api::TrapCode;
using isoline::api::V128;
using isoline::api::Value;
using isoline::binary::AbstractHeapType;
using isoline::binary::Opcode;
using isoline::debug::BorrowedException;
using isoline::debug::DebugError;
using isoline::debug::DebuggerOptions;
using isoline::debug::DebugValue;
using isoline::debug::ExceptionInfo;
using isoline::debug::FrameKind;
using isoline::debug::FunctionDefinition;
using isoline::debug::PausedGuest;
using isoline::debug::Resume;
using isoline::debug::ResumeKind;
using isoline::debug::StopAtEntry;
using isoline::debug::StopOnThrow;
using isoline::debug::StopOnTrap;
using isoline::debug::StopReason;
using isoline::debug::testing::DebuggedGuest;
using isoline::debug::testing::isInterrupted;
using isoline::debug::testing::NamedModule;
using isoline::interpreter::Dispatch;
namespace runtime = isoline::runtime;
namespace binary = isoline::binary;

namespace
{

using Values = std::vector<DebugValue>;

constexpr auto OnTraps = DebuggerOptions { .traps = StopOnTrap::Yes };

/// The dispatches this build compiled, one per run of the calling test case.
[[nodiscard]] Dispatch eachDispatch()
{
    return GENERATE(from_range(isoline::api::availableDispatches()));
}

[[nodiscard]] DebugValue i32(uint32_t bits)
{
    return Value { I32 { bits } };
}

[[nodiscard]] DebugValue i64(uint64_t bits)
{
    return Value { I64 { bits } };
}

/// The null of @p heap's hierarchy, as a guest's is shown.
[[nodiscard]] DebugValue null(AbstractHeapType heap)
{
    return Value { runtime::nullReference(binary::HeapType { .kind = heap }) };
}

/// The reference @p value is (REQUIRE).
[[nodiscard]] Ref refOf(DebugValue const& value)
{
    auto const* const plain = std::get_if<Value>(&value);
    REQUIRE(plain != nullptr);
    REQUIRE(std::holds_alternative<Ref>(*plain));
    return std::get<Ref>(*plain);
}

/// The exception @p value is (REQUIRE).
[[nodiscard]] BorrowedException exceptionOf(DebugValue const& value)
{
    REQUIRE(std::holds_alternative<BorrowedException>(value));
    return std::get<BorrowedException>(value);
}

/// Field 0 of the struct @p value is, an i32 (REQUIRE).
[[nodiscard]] uint32_t boxed(PausedGuest& guest, DebugValue const& value)
{
    auto const field = guest.structField(refOf(value), 0);
    REQUIRE(field.has_value());
    return std::get<I32>(std::get<Value>(*field)).bits;
}

/// A new struct of one constant i32 field, @p value, in @p store: of the type every guest here calls $box.
[[nodiscard]] Ref newBox(isoline::api::Store& store, uint32_t value)
{
    auto const type =
        store.defineStructType({ .fields = { binary::FieldType { .storage = { .value = binary::I32 } } } });
    REQUIRE(type.has_value());
    auto const fields = std::array { Value { I32 { value } } };
    auto const box = store.newStruct(*type, fields);
    REQUIRE(box.has_value());
    return *box;
}

/// Sets a breakpoint at every nop of @p module.
void breakAtNops(DebuggedGuest& debugged, NamedModule const& module)
{
    for (auto const codeIndex:
         std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(module.decoded.code.size())))
    {
        auto const& body = module.decoded.code[codeIndex].body;
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(body.size())))
            if (body[index].opcode == Opcode::Nop)
                std::ignore = debugged.breakAt(module, codeIndex, index);
    }
}

/// Runs the export "main" of @p wat with @p argument, and @p look at each stop, of which there must be
/// @p stops.
/// @return How it ended.
std::expected<uint32_t, isoline::api::CallError> lookAt(DebuggedGuest& debugged,
                                                        std::string_view wat,
                                                        uint32_t argument,
                                                        std::size_t stops,
                                                        std::function<void(PausedGuest&)> const& look)
{
    auto const module = debugged.load("a", wat);
    auto const instance = debugged.instantiate(module);
    breakAtNops(debugged, module);
    auto seen = std::size_t { 0 };
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        ++seen;
        look(guest);
        return Resume {};
    };
    auto outcome = debugged.call(instance, "main", argument);
    CHECK(seen == stops);
    debugged.intercept = {};
    return outcome;
}

/// The error @p outcome is; nothing where it is a value.
template <typename T>
[[nodiscard]] std::optional<DebugError> errorOf(std::expected<T, DebugError> const& outcome)
{
    return outcome.has_value() ? std::nullopt : std::optional { outcome.error() };
}

/// How a call ended, and what it was charged.
struct Outcome
{
    std::optional<uint32_t> result; ///< Its result; none where it failed.
    std::optional<TrapCode> trap;   ///< Its trap; none where it returned.
    uint64_t steps = 0;             ///< Limit::Steps after it.

    [[nodiscard]] bool operator==(Outcome const&) const = default;
};

[[nodiscard]] Outcome outcomeOf(std::expected<uint32_t, isoline::api::CallError> const& called,
                                isoline::api::Store const& store)
{
    auto outcome =
        Outcome { .result = std::nullopt, .trap = std::nullopt, .steps = store.used(Limit::Steps) };
    if (called)
        outcome.result = *called;
    else if (auto const* const trap = std::get_if<Trap>(&called.error().detail))
        outcome.trap = trap->code;
    return outcome;
}

/// Runs the export "main" of @p wat with @p argument in a store of @p limits without a debugger, whose engine
/// makes production code.
[[nodiscard]] Outcome runUndebugged(Dispatch dispatch,
                                    std::string_view wat,
                                    uint32_t argument,
                                    StoreLimits const& limits)
{
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {
        .features = isoline::FeatureSet::all(),
        .engine = isoline::api::ExecutionEngine::Interpreter,
        .dispatch = dispatch } };
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto const store = isoline::api::Store::create(
        engine,
        allocator,
        isoline::api::StoreOptions { .limits = limits, .stackFit = isoline::api::StackFit::FitToThisThread });
    REQUIRE(store.has_value());
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto const instance = (*store)->instantiate(*module, isoline::api::Imports {});
    REQUIRE(instance.has_value());
    auto const arguments = std::array { Value { I32 { argument } } };
    auto results = std::array<Value, 1> {};
    auto const called = instance->call(*instance->function("main"), arguments, results).transform([&] {
        return std::get<I32>(results[0]).bits;
    });
    return outcomeOf(called, **store);
}

/// Reads all there is at a stop: each frame's locals and operands, the globals and the table of @p instance,
/// and what is in every exception and object reached from them, of a struct its first field. None may be
/// refused.
/// @return How many exceptions and structs it looked into.
std::size_t readEverything(PausedGuest& guest, uint32_t instance)
{
    auto pending = Values {};
    auto const take = [&](std::expected<Values, DebugError> const& read) {
        REQUIRE(read.has_value());
        pending.insert(pending.end(), read->begin(), read->end());
    };
    for (auto const frame: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(guest.frames().size())))
    {
        take(guest.locals(frame));
        // The operands of the instruction that trapped are all that is not offered.
        if (guest.reason() == StopReason::Trap && frame == 0)
            CHECK(errorOf(guest.operands(frame)) == DebugError::NotOffered);
        else
            take(guest.operands(frame));
    }
    if (guest.thrown())
        take(guest.thrownPayload());
    auto index = uint32_t { 0 };
    while (auto const value = guest.global(instance, index++))
        pending.push_back(*value);
    if (auto const size = guest.tableSize(instance, 0))
        for (auto const at: std::views::iota(uint64_t { 0 }, *size))
            pending.push_back(guest.tableElement(instance, 0, at).value());
    auto inside = std::size_t { 0 };
    while (!pending.empty())
    {
        auto const value = pending.back();
        pending.pop_back();
        if (auto const* const borrowed = std::get_if<BorrowedException>(&value))
        {
            REQUIRE(guest.exception(*borrowed).has_value());
            ++inside;
            continue;
        }
        auto const* const reference = std::get_if<Ref>(&std::get<Value>(value));
        if (reference == nullptr)
            continue;
        if (reference->kind == RefKind::Struct)
        {
            pending.push_back(guest.structField(*reference, 0).value());
            ++inside;
        }
        else if (reference->kind == RefKind::Array)
            for (auto const element: std::views::iota(uint32_t { 0 }, guest.arrayLength(*reference).value()))
                pending.push_back(guest.arrayElement(*reference, element).value());
    }
    return inside;
}

/// Defines the import "host" @p name of @p debugged, of @p type, as @p function.
template <typename Function>
void defineHost(DebuggedGuest& debugged, std::string name, binary::FuncType type, Function function)
{
    debugged.imports.define(
        "host",
        std::move(name),
        std::move(type),
        runtime::makeHostFunction(
            [function](runtime::HostContext& context,
                       std::span<runtime::Value const> args,
                       std::span<runtime::Value> results) noexcept -> std::expected<void, runtime::Abrupt> {
                return function(context, args, results);
            }));
}

} // namespace

TEST_CASE("PausedGuest.readsEveryValueType")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    defineHost(debugged,
               "object",
               binary::FuncType { .params = {}, .results = { binary::ExternRef } },
               [](auto&, auto, std::span<runtime::Value> results) -> std::expected<void, runtime::Abrupt> {
                   results[0] = Ref { .kind = RefKind::Extern,
                                      .heap = { .kind = AbstractHeapType::Extern },
                                      .address = 77 };
                   return {};
               });
    auto const outcome =
        lookAt(debugged,
               R"((module (type $box (struct (field i32))) (type $row (array i32))
            (import "host" "object" (func $object (result externref)))
            (tag $oops (param i32 i64))
            (func $self (export "main") (param $n i32) (result i32)
                (local $l i64) (local $f f32) (local $d f64) (local $v v128)
                (local $func funcref) (local $host externref) (local $exn exnref)
                (local $i31 anyref) (local $box (ref null $box)) (local $row (ref $row))
                (local $viewed externref) (local $null anyref) (local $unset (ref $box))
                (local.set $l (i64.const -2))
                (local.set $f (f32.const nan:0x200001))
                (local.set $d (f64.const -0.5))
                (local.set $v (v128.const i64x2 3 4))
                (local.set $func (ref.func $self))
                (local.set $host (call $object))
                (local.set $exn (block $caught (result exnref)
                    (try_table (catch_all_ref $caught) (throw $oops (i32.const 5) (i64.const 6)))
                    (unreachable)))
                (local.set $i31 (ref.i31 (i32.const 9)))
                (local.set $box (struct.new $box (i32.const 10)))
                (local.set $row (array.new $row (i32.const 11) (i32.const 2)))
                (local.set $viewed (extern.convert_any (local.get $box)))
                (local.get $n) (local.get $l) (local.get $f) (local.get $d) (local.get $v) (local.get $func)
                (local.get $host) (local.get $exn) (local.get $i31) (local.get $box) (local.get $row)
                (local.get $viewed) (local.get $null)
                nop
                drop drop drop drop drop drop drop drop drop drop drop drop)
            (elem declare func $self)))",
               42,
               1,
               [&](PausedGuest& guest) {
                   auto const locals = guest.locals(0);
                   auto const operands = guest.operands(0);
                   REQUIRE(locals.has_value());
                   REQUIRE(operands.has_value());
                   REQUIRE(locals->size() == 14);
                   REQUIRE(operands->size() == 13);
                   CHECK(locals->at(13) == null(AbstractHeapType::Any)); // not set yet
                   for (auto const& values: { *locals, *operands })
                   {
                       CHECK(values[0] == i32(42));
                       CHECK(values[1] == i64(static_cast<uint64_t>(-2)));
                       CHECK(values[2] == DebugValue { Value { F32 { 0x7FA0'0001 } } });
                       CHECK(values[3] == DebugValue { Value { F64 { 0xBFE0'0000'0000'0000 } } });
                       CHECK(values[4] == DebugValue { Value { V128 { .lanes = { 3, 4 } } } });
                       auto const function = guest.store().function(refOf(values[5]));
                       REQUIRE(function.has_value());
                       CHECK(function->type().params.size() == 1);
                       CHECK(refOf(values[6]).kind == RefKind::Extern);
                       CHECK(refOf(values[6]).address == 77);
                       auto const exception = guest.exception(exceptionOf(values[7]));
                       REQUIRE(exception.has_value());
                       CHECK(exception->payload == Values { i32(5), i64(6) });
                       CHECK(refOf(values[8]).kind == RefKind::I31);
                       CHECK(refOf(values[8]).address == 9);
                       CHECK(boxed(guest, values[9]) == 10);
                       CHECK(guest.arrayLength(refOf(values[10])) == 2);
                       CHECK(guest.arrayElement(refOf(values[10]), 1) == i32(11));
                       CHECK(refOf(values[11]).heap.kind == AbstractHeapType::Extern);
                       CHECK(boxed(guest, values[11]) == 10);
                       CHECK(values[12] == null(AbstractHeapType::Any));
                   }
                   CHECK(exceptionOf(locals->at(7)) == exceptionOf(operands->at(7)));
               });
    CHECK(outcome == 42);
}

TEST_CASE("PausedGuest.readsACallersFrame")
{
    // Each call has operands of its own below its arguments: a run of a call's results, of which one is used
    // up, and an if's params.
    auto const call = GENERATE(as<std::string_view> {},
                               "(call $callee (i32.const 1) (i64.const 2))",
                               "(call_indirect (type $callee) (i32.const 1) (i64.const 2) (i32.const 0))",
                               "(call_ref $callee (i32.const 1) (i64.const 2) (ref.func $callee))",
                               "(call $tail (i32.const 1) (i64.const 2))",
                               "(call $through (i32.const 1) (i64.const 2))",
                               "(call $throughTail (i32.const 1) (i64.const 2))");
    CAPTURE(call);
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const passOn = [](runtime::HostContext& context,
                           std::span<runtime::Value const> args,
                           std::span<runtime::Value> results) -> std::expected<void, runtime::Abrupt> {
        // $callee is the first function after the import.
        return context.invoke(
            context.store().moduleInstance(context.callerInstance().value()).functions.at(1), args, results);
    };
    defineHost(debugged,
               "through",
               binary::FuncType { .params = { binary::I32, binary::I64 }, .results = { binary::I32 } },
               passOn);
    auto const outcome =
        lookAt(debugged,
               std::format(R"((module (type $callee (func (param i32 i64) (result i32)))
            (type $box (struct (field i32)))
            (import "host" "through" (func $through (type $callee)))
            (table funcref (elem $callee))
            (func $callee (type $callee) (local i32)
                (local.set 2 (i32.const 3)) (f32.const 1) nop drop (local.get 0))
            (func $tail (type $callee) (return_call $callee (local.get 0) (local.get 1)))
            (func $throughTail (type $callee) (return_call $through (local.get 0) (local.get 1)))
            (func $results (result i64 (ref $box) i32)
                (i64.const 7) (struct.new $box (i32.const 8)) (i32.const 9))
            (func (export "main") (param i32) (result i32)
                (call $results) drop
                (i32.const 20) (i64.const 21)
                (if (param i32 i64) (result i32) (i32.const 1)
                    (then drop {} i32.add)
                    (else drop))
                (local.set 0) drop drop (local.get 0))
            (elem declare func $callee)))",
                           call),
               6,
               1,
               [&](PausedGuest& guest) {
                   CHECK(guest.locals(0) == Values { i32(1), i64(2), i32(3) });
                   CHECK(guest.operands(0) == Values { Value { F32 { 0x3F80'0000 } } });
                   auto const main = static_cast<uint32_t>(guest.frames().size()) - 1;
                   CHECK(guest.locals(main) == Values { i32(6) });
                   auto const checkCaller = [&] {
                       auto const operands = guest.operands(main);
                       REQUIRE(operands.has_value());
                       REQUIRE(operands->size() == 3);
                       CHECK(operands->at(0) == i64(7));
                       CHECK(boxed(guest, operands->at(1)) == 8);
                       CHECK(operands->at(2) == i32(20));
                   };
                   checkCaller();
                   CHECK(guest.store().collect().has_value());
                   checkCaller();
                   // A host frame between has none, nor is there a frame past the last.
                   for (auto const frame: std::views::iota(uint32_t { 0 }, main))
                       if (guest.frames()[frame].kind == FrameKind::Host)
                       {
                           CHECK(errorOf(guest.locals(frame)) == DebugError::NoSuchFrame);
                           CHECK(errorOf(guest.operands(frame)) == DebugError::NoSuchFrame);
                           CHECK(errorOf(guest.setLocal(frame, 0, I32 { 1 })) == DebugError::NoSuchFrame);
                       }
                   CHECK(errorOf(guest.locals(main + 1)) == DebugError::NoSuchFrame);
                   CHECK(errorOf(guest.operands(main + 1)) == DebugError::NoSuchFrame);
                   CHECK(errorOf(guest.setLocal(main + 1, 0, I32 { 1 })) == DebugError::NoSuchFrame);
               });
    CHECK(outcome == 21);
}

TEST_CASE("PausedGuest.framesAreWholeOnceReturnedOnesAreFreed")
{
    // $big's frame takes memory of its own, and $small's, which replaces it by a tail call, goes back beside
    // its caller's; a host call then frees what no active frame is in. Each active frame reads as it was.
    auto debugged = DebuggedGuest { eachDispatch() };
    defineHost(debugged,
               "free",
               binary::FuncType { .params = {}, .results = {} },
               [](auto&, auto, auto) -> std::expected<void, runtime::Abrupt> { return {}; });
    auto locals = std::string {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, 5'000))
        locals += " i64";
    auto const outcome = lookAt(debugged,
                                std::format(R"((module (import "host" "free" (func $free))
            (func $small (param i32 i64) (result i32) (local i32)
                (local.set 2 (i32.const 3)) (i64.const 4) (call $free) nop drop (local.get 0))
            (func $big (param i32 i64) (result i32) (local{})
                (return_call $small (i32.add (local.get 0) (i32.const 1)) (local.get 1)))
            (func (export "main") (param i32) (result i32)
                (i32.const 20) (call $big (i32.const 1) (i64.const 2)) i32.add)))",
                                            locals),
                                6,
                                1,
                                [](PausedGuest& guest) {
                                    REQUIRE(guest.frames().size() == 2);
                                    CHECK(guest.locals(0) == Values { i32(2), i64(2), i32(3) });
                                    CHECK(guest.operands(0) == Values { i64(4) });
                                    CHECK(guest.locals(1) == Values { i32(6) });
                                    CHECK(guest.operands(1) == Values { i32(20) });
                                });
    CHECK(outcome == 22);
}

TEST_CASE("PausedGuest.readsAFrameWithoutLocals")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const outcome =
        lookAt(debugged,
               R"((module (func $bare nop)
                                    (func (export "main") (param i32) (result i32) (call $bare) (local.get 0))))",
               4,
               1,
               [](PausedGuest& guest) {
                   CHECK(guest.locals(0) == Values {});
                   CHECK(guest.operands(0) == Values {});
                   CHECK(errorOf(guest.setLocal(0, 0, I32 { 1 })) == DebugError::NoSuchLocal);
                   CHECK(guest.locals(1) == Values { i32(4) });
                   CHECK(guest.operands(1) == Values {});
                   CHECK(errorOf(guest.thrownPayload()) == DebugError::NotOffered);
               });
    CHECK(outcome == 4);
}

TEST_CASE("PausedGuest.aWrittenLocalIsUsedAndAPushedCopyIsNot")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    SECTION("in the newest frame")
    {
        auto const outcome = lookAt(debugged,
                                    R"((module (func (export "main") (param i32) (result i32)
                                        (local.get 0) nop (local.get 0) i32.sub)))",
                                    42,
                                    1,
                                    [](PausedGuest& guest) {
                                        CHECK(guest.setLocal(0, 0, I32 { 2 }).has_value());
                                        CHECK(guest.locals(0) == Values { i32(2) });
                                        CHECK(guest.operands(0) == Values { i32(42) });
                                    });
        CHECK(outcome == 40);
    }
    SECTION("in a caller's, over a host function too")
    {
        debugged.defineHost({ 1 });
        auto const outcome = lookAt(debugged,
                                    R"((module (type $unary (func (param i32) (result i32)))
                                        (import "host" "call" (func $host (type $unary)))
                                        (func $callee (type $unary) nop (local.get 0))
                                        (func (export "main") (type $unary)
                                            (local.get 0) (call $host (local.get 0)) drop
                                            (local.get 0) i32.sub)))",
                                    42,
                                    1,
                                    [](PausedGuest& guest) {
                                        REQUIRE(guest.frames().size() == 3);
                                        CHECK(guest.setLocal(2, 0, I32 { 2 }).has_value());
                                        CHECK(guest.locals(2) == Values { i32(2) });
                                        CHECK(guest.locals(0) == Values { i32(42) });
                                    });
        CHECK(outcome == 40);
    }
    SECTION("of every width and place")
    {
        // Each local is set in turn, and no other changes.
        auto const outcome =
            lookAt(debugged,
                   R"((module (type $box (struct (field i32)))
                (func $wide (param v128 i32 (ref null $box) f64) (result i32)
                    (local i32 i32 v128 v128 externref i64)
                    nop
                    (i32.add (local.get 5) (struct.get $box 0 (local.get 2))))
                (func (export "main") (param i32) (result i32)
                    (call $wide (v128.const i64x2 1 1) (i32.const 1) (struct.new $box (i32.const 1))
                        (f64.const 1)))))",
                   0,
                   1,
                   [](PausedGuest& guest) {
                       auto const box = guest.locals(0).value().at(2);
                       auto const made = guest.store().structSet(refOf(box), 0, I32 { 30 });
                       CHECK_FALSE(made.has_value()); // the field is constant
                       auto expected = guest.locals(0).value();
                       REQUIRE(expected.size() == 10);
                       expected[2] = null(AbstractHeapType::Any);
                       // A null of the type itself is stored as every engine stores it, naming no type.
                       auto const& types = isoline::api::testing::runtimeOf(guest.store())
                                               .moduleInstance(guest.frames()[0].instance)
                                               .types;
                       auto const ofBox = isoline::binary::HeapType { .kind = AbstractHeapType::Concrete,
                                                                      .typeIndex = types.at(0) };
                       CHECK(guest.setLocal(0, 2, Ref { .kind = RefKind::Null, .heap = ofBox }).has_value());
                       CHECK(guest.locals(0) == expected);
                       auto const values = std::to_array<Value>({
                           V128 { .lanes = { 100, 101 } },
                           I32 { 102 },
                           std::get<Value>(expected[2]),
                           F64 { 104 },
                           I32 { 105 },
                           I32 { 106 },
                           V128 { .lanes = { 107, 108 } },
                           V128 { .lanes = { 109, 110 } },
                           Ref { .kind = RefKind::Extern,
                                 .heap = { .kind = AbstractHeapType::Extern },
                                 .address = 111 },
                           I64 { 112 },
                       });
                       for (auto const local: std::views::iota(uint32_t { 0 }, uint32_t { 10 }))
                       {
                           CAPTURE(local);
                           CHECK(guest.setLocal(0, local, values.at(local)).has_value());
                           expected[local] = values.at(local);
                           CHECK(guest.locals(0) == expected);
                       }
                       CHECK(errorOf(guest.setLocal(0, 10, I32 { 1 })) == DebugError::NoSuchLocal);
                       // The handle outlives the last use of the object by the guest.
                       CHECK(guest.setLocal(0, 2, refOf(box)).has_value());
                   });
        CHECK(outcome == 107);
    }
}

TEST_CASE("PausedGuest.writtenReferencesSurviveACollection")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const outcome =
        lookAt(debugged,
               R"((module (type $box (struct (field i32)))
            (global $kept (mut (ref null $box)) (ref.null $box))
            (table $boxes 4 (ref null $box))
            (func (export "main") (param i32) (result i32) (local $box (ref null $box))
                nop
                ;; Garbage where the written objects would be, were they not kept.
                (drop (struct.new $box (i32.const 0)))
                (i32.add (struct.get $box 0 (local.get $box))
                    (i32.add (struct.get $box 0 (global.get $kept))
                        (struct.get $box 0 (table.get $boxes (i32.const 3))))))))",
               0,
               1,
               [&](PausedGuest& guest) {
                   auto& store = guest.store();
                   auto const instance = guest.frames()[0].instance;
                   CHECK(guest.setLocal(0, 1, newBox(store, 100)).has_value());
                   CHECK(guest.setGlobal(instance, 0, newBox(store, 20)).has_value());
                   CHECK(guest.setTableElement(instance, 0, 3, newBox(store, 3)).has_value());
                   CHECK(store.collect().has_value());
                   CHECK(boxed(guest, guest.locals(0).value().at(1)) == 100);
                   CHECK(boxed(guest, guest.global(instance, 0).value()) == 20);
                   CHECK(boxed(guest, guest.tableElement(instance, 0, 3).value()) == 3);
               });
    CHECK(outcome == 123);
}

TEST_CASE("PausedGuest.refusesWrongTypesAndForeignReferences")
{
    auto const dispatch = eachDispatch();
    auto other = DebuggedGuest { dispatch };
    auto debugged = DebuggedGuest { dispatch };
    auto const outcome = lookAt(
        debugged,
        R"((module (type $box (struct (field i32))) (type $pair (struct (field i32 i32)))
            (global (mut i32) (i32.const 1))
            (global (mut (ref null $box)) (ref.null $box))
            (table 1 (ref null $box))
            (table 1 funcref)
            (func (export "main") (param i32) (result i32)
                (local $box (ref null $box)) (local $set (ref $box)) (local $func funcref) (local $exn exnref)
                (local $pair (ref null $pair))
                (local.set $set (struct.new $box (i32.const 1)))
                (local.set $pair (struct.new $pair (i32.const 1) (i32.const 2)))
                nop
                (local.get 0))))",
        1,
        1,
        [&](PausedGuest& guest) {
            auto const instance = guest.frames()[0].instance;
            auto const before = guest.locals(0).value();
            auto const box = refOf(before.at(2));
            auto const pair = refOf(before.at(5));
            auto const foreign = newBox(other.store(), 1);
            auto const released = [&] {
                auto const scope = isoline::api::RootScope { guest.store() };
                return newBox(guest.store(), 1);
            }();
            auto const unknown = [](RefKind kind, AbstractHeapType heap) {
                return Ref { .kind = kind, .heap = { .kind = heap }, .address = 1'000'000 };
            };
            auto const anyNull = refOf(null(AbstractHeapType::Any));

            using enum DebugError;
            struct Row
            {
                std::string_view name;
                uint32_t local = 0;
                Value value;
                DebugError error;
            };
            for (auto const& row: std::to_array<Row>({
                     { "another number", 0, I64 { 1 }, TypeMismatch },
                     { "a reference for a number", 0, box, TypeMismatch },
                     { "a number for a reference", 1, I32 { 1 }, TypeMismatch },
                     { "another struct", 1, pair, TypeMismatch },
                     { "null where there is none", 2, anyNull, TypeMismatch },
                     { "a null of another hierarchy", 3, anyNull, TypeMismatch },
                     { "another store's object", 1, foreign, ForeignReference },
                     { "a released handle", 1, released, Expired },
                     { "no function", 3, unknown(RefKind::Func, AbstractHeapType::Func), ForeignReference },
                     { "no exception", 4, unknown(RefKind::Exn, AbstractHeapType::Exn), ForeignReference },
                 }))
            {
                CAPTURE(row.name);
                CHECK(errorOf(guest.setLocal(0, row.local, row.value)) == row.error);
            }
            CHECK(errorOf(guest.setGlobal(instance, 0, F32 { 1 })) == TypeMismatch);
            CHECK(errorOf(guest.setGlobal(instance, 1, pair)) == TypeMismatch);
            CHECK(errorOf(guest.setGlobal(instance, 1, foreign)) == ForeignReference);
            CHECK(errorOf(guest.setGlobal(instance, 1, released)) == Expired);
            CHECK(errorOf(guest.setTableElement(instance, 0, 0, pair)) == TypeMismatch);
            CHECK(errorOf(guest.setTableElement(instance, 0, 0, foreign)) == ForeignReference);
            CHECK(errorOf(guest.setTableElement(instance, 0, 0, released)) == Expired);
            CHECK(
                errorOf(guest.setTableElement(instance, 1, 0, unknown(RefKind::Func, AbstractHeapType::Func)))
                == ForeignReference);

            // Nothing changed, and the right ones are taken.
            auto const after = guest.locals(0).value();
            CHECK(after.at(0) == before.at(0));
            CHECK(after.at(1) == before.at(1));
            CHECK(boxed(guest, after.at(2)) == 1);
            CHECK(guest.global(instance, 0) == i32(1));
            CHECK(guest.global(instance, 1) == null(AbstractHeapType::Any));
            CHECK(guest.tableElement(instance, 0, 0) == null(AbstractHeapType::Any));
            CHECK(guest.setLocal(0, 1, box).has_value());
            CHECK(boxed(guest, guest.locals(0).value().at(1)) == 1);
        });
    CHECK(outcome == 1);
}

TEST_CASE("PausedGuest.reachesUnexportedEntities")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const library = debugged.load("lib", R"((module (global (export "g") (mut i64) (i64.const 5))
        (memory (export "m") 2) (data (i32.const 65536) "\07")))");
    auto const exporter = debugged.instantiate(library);
    debugged.imports.define("lib", "g", exporter.global("g").value());
    debugged.imports.define("lib", "m", exporter.memory("m").value());
    auto const outcome = lookAt(
        debugged,
        R"((module (global $g (import "lib" "g") (mut i64)) (memory (import "lib" "m") 1)
            (global $own (mut i32) (i32.const 11))
            (memory $own 1) (table $t 3 funcref)
            (func $f (export "main") (param i32) (result i32)
                nop
                (i32.add (global.get $own)
                    (i32.add (i32.wrap_i64 (global.get $g))
                        (i32.add (i32.load8_u $own (i32.const 9))
                            (ref.is_null (table.get $t (i32.const 2)))))))
            (elem declare func $f)))",
        0,
        1,
        [&](PausedGuest& guest) {
            auto const instance = guest.frames()[0].instance;
            CHECK(guest.global(instance, 0) == i64(5));
            CHECK(guest.global(instance, 1) == i32(11));
            CHECK(guest.setGlobal(instance, 0, I64 { 1'000 }).has_value());
            CHECK(guest.setGlobal(instance, 1, I32 { 200 }).has_value());
            CHECK(guest.global(instance, 0) == i64(1'000));
            // The import is the exporter's own, which is an instance like any other.
            auto const first = isoline::api::testing::RuntimeAccess::addressOf(exporter);
            CHECK(guest.global(first, 0) == i64(1'000));

            CHECK(guest.memorySize(instance, 0) == 131'072);
            CHECK(guest.memorySize(instance, 1) == 65'536);
            auto byte = std::array { std::byte { 0 } };
            CHECK(guest.readMemory(instance, 0, 65'536, byte).has_value());
            CHECK(byte[0] == std::byte { 7 });
            byte[0] = std::byte { 30 };
            CHECK(guest.writeMemory(instance, 1, 9, byte).has_value());

            CHECK(guest.tableSize(instance, 0) == 3);
            CHECK(guest.tableElement(instance, 0, 2) == null(AbstractHeapType::Func));
            auto const self = Ref {
                .kind = RefKind::Func,
                .heap = { .kind = AbstractHeapType::Func },
                .address =
                    isoline::api::testing::runtimeOf(guest.store()).moduleInstance(instance).functions.at(0)
            };
            CHECK(guest.setTableElement(instance, 0, 2, self).has_value());
            CHECK(guest.tableElement(instance, 0, 2) == DebugValue { Value { self } });

            using enum DebugError;
            CHECK(errorOf(guest.tableElement(instance, 0, 3)) == OutOfBounds);
            CHECK(errorOf(guest.setTableElement(instance, 0, 3, self)) == OutOfBounds);
            CHECK(errorOf(guest.global(instance, 2)) == NoSuchEntity);
            CHECK(errorOf(guest.setGlobal(instance, 2, I32 { 1 })) == NoSuchEntity);
            CHECK(errorOf(guest.tableSize(instance, 1)) == NoSuchEntity);
            CHECK(errorOf(guest.memorySize(instance, 2)) == NoSuchEntity);
            CHECK(errorOf(guest.global(1'000, 0)) == NoSuchInstance);
            CHECK(errorOf(guest.tableElement(1'000, 0, 0)) == NoSuchInstance);
            CHECK(errorOf(guest.readMemory(1'000, 0, 0, byte)) == NoSuchInstance);
        });
    CHECK(outcome == 1'230);
}

TEST_CASE("PausedGuest.tellsWhereAFunctionIsDefined")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const library = debugged.load("lib", R"((module
        (func (export "other") (result i32) (i32.const 1)) (func (export "f") (result i32) (i32.const 2))))");
    auto const exporter = debugged.instantiate(library);
    debugged.imports.define("lib", "f", exporter.function("f").value());
    debugged.defineHost({});
    auto const outcome = lookAt(
        debugged,
        R"((module (import "host" "call" (func $host (param i32) (result i32)))
            (import "lib" "f" (func $f (result i32))) (table $t 4 funcref) (table $objects 1 externref)
            (func $own (export "main") (param i32) (result i32) nop (local.get 0))
            (elem (table $t) (i32.const 0) func $host $f $own)))",
        7,
        1,
        [&](PausedGuest& guest) {
            using enum DebugError;
            auto const instance = guest.frames()[0].instance;
            auto const definitionIn = [&](uint64_t element) {
                return guest.definitionOf(refOf(guest.tableElement(instance, 0, element).value()));
            };
            CHECK(errorOf(definitionIn(0)) == NoSuchEntity);
            CHECK(definitionIn(1)
                  == FunctionDefinition {
                      .instance = isoline::api::testing::RuntimeAccess::addressOf(exporter), .function = 1 });
            CHECK(guest.moduleOf(definitionIn(1).value().instance)->code() == library.module.code());
            CHECK(guest.moduleOf(instance) == guest.moduleOf(guest.frames()[0]));
            CHECK(guest.moduleOf(uint32_t { 1'000 }) == nullptr);
            // The bytes of the function it stands in.
            auto const where = guest.frames()[0].location;
            CHECK(guest.bodyOf(0)
                  == isoline::debug::CodeMap::of(*guest.moduleOf(instance))
                         .value()
                         .bodyOf(where.function)
                         .value());
            CHECK(errorOf(guest.bodyOf(1'000)) == DebugError::NoSuchFrame);
            // The imports come first.
            CHECK(definitionIn(2) == FunctionDefinition { .instance = instance, .function = 2 });
            CHECK(guest.frames()[0].location.function == 2);
            CHECK(errorOf(definitionIn(3)) == TypeMismatch);
            CHECK(errorOf(guest.definitionOf(Ref { .kind = RefKind::Extern, .address = 0 })) == TypeMismatch);
            auto stranger = refOf(guest.tableElement(instance, 0, 2).value());
            stranger.address = 1'000'000;
            CHECK(errorOf(guest.definitionOf(stranger)) == ForeignReference);
        });
    CHECK(outcome == 7);
}

TEST_CASE("PausedGuest.indicesAreNotNarrowed")
{
    // Of 64-bit addresses, an index that is 0 or 1 in its low half is no element, nor a byte.
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const outcome = lookAt(
        debugged,
        R"((module (memory i64 1) (table i64 2 funcref)
                                    (func (export "main") (param i32) (result i32) nop
                                        (i32.load8_u (i64.const 0)))))",
        0,
        1,
        [](PausedGuest& guest) {
            auto const instance = guest.frames()[0].instance;
            auto const nothing = refOf(null(AbstractHeapType::Func));
            auto byte = std::array { std::byte { 5 } };
            CHECK(guest.tableSize(instance, 0) == 2);
            CHECK(guest.tableElement(instance, 0, 1).has_value());
            for (auto const at: { uint64_t { 1 } << 32U, (uint64_t { 1 } << 32U) + 1, ~uint64_t { 0 } })
            {
                CAPTURE(at);
                using enum DebugError;
                CHECK(errorOf(guest.tableElement(instance, 0, at)) == OutOfBounds);
                CHECK(errorOf(guest.setTableElement(instance, 0, at, nothing)) == OutOfBounds);
                CHECK(errorOf(guest.readMemory(instance, 0, at, byte)) == OutOfBounds);
                CHECK(errorOf(guest.writeMemory(instance, 0, at, byte)) == OutOfBounds);
            }
        });
    CHECK(outcome == 0);
}

TEST_CASE("PausedGuest.writesNoException")
{
    // The store gives the one in the field as a plain reference, which may be stale: another exception may
    // have its address.
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const outcome =
        lookAt(debugged,
               R"((module (type $cell (struct (field exnref))) (tag $oops)
            (global (mut exnref) (ref.null exn)) (table 1 exnref)
            (global exnref (ref.null exn)) (global (mut i32) (i32.const 0)) (table 1 funcref)
            (func (export "main") (param i32) (result i32) (local $cell (ref null $cell)) (local exnref)
                (local.set $cell (struct.new $cell (block $caught (result exnref)
                    (try_table (catch_all_ref $caught) (throw $oops))
                    (unreachable))))
                nop (local.get 0))))",
               3,
               1,
               [](PausedGuest& guest) {
                   auto const instance = guest.frames()[0].instance;
                   auto const cell = refOf(guest.locals(0).value().at(1));
                   auto const plain = std::get<Ref>(guest.store().structGet(cell, 0).value());
                   REQUIRE(plain.kind == RefKind::Exn);
                   using enum DebugError;
                   CHECK(errorOf(guest.setLocal(0, 2, plain)) == ForeignReference);
                   CHECK(errorOf(guest.setGlobal(instance, 0, plain)) == ForeignReference);
                   CHECK(errorOf(guest.setTableElement(instance, 0, 0, plain)) == ForeignReference);
                   // Where another reason holds too, the client is told that one.
                   CHECK(errorOf(guest.setLocal(0, 0, plain)) == TypeMismatch);
                   CHECK(errorOf(guest.setLocal(0, 1, plain)) == TypeMismatch);
                   CHECK(errorOf(guest.setGlobal(instance, 1, plain)) == Immutable);
                   CHECK(errorOf(guest.setGlobal(instance, 2, plain)) == TypeMismatch);
                   CHECK(errorOf(guest.setTableElement(instance, 0, 1, plain)) == OutOfBounds);
                   CHECK(errorOf(guest.setTableElement(instance, 1, 0, plain)) == TypeMismatch);
                   auto const none = null(AbstractHeapType::Exn);
                   CHECK(guest.locals(0).value().at(2) == none);
                   CHECK(guest.global(instance, 0) == none);
                   CHECK(guest.tableElement(instance, 0, 0) == none);
                   // A null is no exception.
                   CHECK(guest.setLocal(0, 2, refOf(none)).has_value());
                   CHECK(guest.setGlobal(instance, 0, refOf(none)).has_value());
                   CHECK(guest.setTableElement(instance, 0, 0, refOf(none)).has_value());
               });
    CHECK(outcome == 3);
}

TEST_CASE("PausedGuest.refusesAnImmutableGlobal")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const outcome =
        lookAt(debugged,
               R"((module (global i32 (i32.const 3))
                                    (func (export "main") (param i32) (result i32) nop (global.get 0))))",
               0,
               1,
               [](PausedGuest& guest) {
                   auto const instance = guest.frames()[0].instance;
                   CHECK(errorOf(guest.setGlobal(instance, 0, I32 { 4 })) == DebugError::Immutable);
                   CHECK(guest.global(instance, 0) == i32(3));
               });
    CHECK(outcome == 3);
}

namespace
{
/// What reading and writing around the end of a memory of one page does.
void checkMemoryEnd(PausedGuest& guest)
{
    constexpr auto Size = uint64_t { 65'536 };
    auto const instance = guest.frames()[0].instance;
    auto const four = std::array { std::byte { 1 }, std::byte { 2 }, std::byte { 3 }, std::byte { 4 } };
    auto read = std::array<std::byte, 4> {};
    CHECK(guest.memorySize(instance, 0) == Size);
    for (auto const at: { Size - 3, Size, Size + 1, ~uint64_t { 0 }, ~uint64_t { 0 } - 3 })
    {
        CAPTURE(at);
        CHECK(errorOf(guest.writeMemory(instance, 0, at, four)) == DebugError::OutOfBounds);
        read.fill(std::byte { 9 });
        CHECK(errorOf(guest.readMemory(instance, 0, at, read)) == DebugError::OutOfBounds);
        CHECK(std::ranges::all_of(read, [](std::byte byte) { return byte == std::byte { 9 }; }));
    }
    // Not one byte was written before the end.
    CHECK(guest.readMemory(instance, 0, Size - 4, read).has_value());
    CHECK(read == std::array<std::byte, 4> {});
    CHECK(guest.writeMemory(instance, 0, Size - 4, four).has_value());
    CHECK(guest.readMemory(instance, 0, Size - 4, read).has_value());
    CHECK(read == four);
    // Of no bytes, nothing is refused.
    CHECK(guest.writeMemory(instance, 0, Size + 1, {}).has_value());
    CHECK(guest.readMemory(instance, 0, Size + 1, {}).has_value());
}
} // namespace

TEST_CASE("PausedGuest.aWritePastTheEndWritesNothing")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    CHECK(lookAt(debugged,
                 R"((module (memory 1)
                     (func (export "main") (param i32) (result i32) nop (i32.load (i32.const 65532)))))",
                 0,
                 1,
                 checkMemoryEnd)
          == 0x0403'0201);
}

TEST_CASE("PausedGuest.sharedMemoryReadsAndWrites")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    CHECK(lookAt(debugged,
                 R"((module (memory 1 2 shared)
                     (func (export "main") (param i32) (result i32) nop (i32.atomic.load (i32.const 65532)))))",
                 0,
                 1,
                 checkMemoryEnd)
          == 0x0403'0201);
}

namespace
{
/// Throws as many exceptions as its argument, one at a time, each caught by reference and dropped at the
/// next; a struct in each.
constexpr auto ThrowingGuest = std::string_view { R"((module (type $box (struct (field i32)))
    (tag $oops (param i32 (ref $box)))
    (table 1 exnref) (global $last (mut exnref) (ref.null exn))
    (func $throw (param i32) (throw $oops (local.get 0) (struct.new $box (local.get 0))))
    (func (export "main") (param i32) (result i32) (local $exn exnref) (local $count i32)
        (loop $again
            (local.set $exn (block $caught (result exnref)
                (try_table (catch_all_ref $caught) (call $throw (local.get 0)))
                (unreachable)))
            (global.set $last (local.get $exn))
            (table.set (i32.const 0) (local.get $exn))
            (local.set $count (i32.add (local.get $count) (i32.const 1)))
            (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
        (local.get $count))))" };

/// ThrowingGuest, but the exception caught last is held by a struct's field and an array's element alone.
constexpr auto HoldingGuest = std::string_view { R"((module (type $cell (struct (field exnref)))
    (type $cells (array exnref)) (tag $oops (param i32))
    (global $cell (mut (ref null $cell)) (ref.null $cell))
    (global $cells (mut (ref null $cells)) (ref.null $cells))
    (func $throw (param i32) (throw $oops (local.get 0)))
    (func (export "main") (param i32) (result i32) (local $count i32)
        (loop $again
            (global.set $cell (struct.new $cell (block $caught (result exnref)
                (try_table (catch_all_ref $caught) (call $throw (local.get 0)))
                (unreachable))))
            (global.set $cells
                (array.new $cells (struct.get $cell 0 (global.get $cell)) (i32.const 2)))
            (local.set $count (i32.add (local.get $count) (i32.const 1)))
            (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
        (local.get $count))))" };

/// Allocates as many structs as its argument, all garbage but the last.
constexpr auto AllocatingGuest = std::string_view { R"((module (type $box (struct (field i32 (ref null 0))))
    (table 1 (ref null $box)) (global $last (mut (ref null $box)) (ref.null $box))
    (func (export "main") (param i32) (result i32) (local $box (ref null $box)) (local $count i32)
        (loop $again
            (local.set $box (struct.new $box (local.get 0) (ref.null $box)))
            (global.set $last (local.get $box))
            (local.set $count (i32.add (local.get $count) (i32.const 1)))
            (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
        (local.get $count))))" };

/// Runs @p wat with @p argument under @p limits, stopping at every instruction, and reads everything there.
/// CHECKs that it ends as it does undebugged.
/// @return How it ended.
Outcome checkReadingChangesNothing(Dispatch dispatch,
                                   std::string_view wat,
                                   uint32_t argument,
                                   StoreLimits const& limits)
{
    auto const undebugged = runUndebugged(dispatch, wat, argument, limits);
    auto debugged = DebuggedGuest {
        dispatch, { .entry = StopAtEntry::Yes, .traps = StopOnTrap::Yes, .throws = StopOnThrow::Yes }, limits
    };
    auto const instance = debugged.instantiate(debugged.load("a", wat));
    auto inside = std::size_t { 0 };
    auto sawTrap = false;
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        sawTrap = sawTrap || guest.reason() == StopReason::Trap;
        inside += readEverything(guest, guest.frames()[0].instance);
        return Resume { .kind = ResumeKind::StepIn };
    };
    auto const read = outcomeOf(debugged.call(instance, "main", argument), debugged.store());
    CHECK(read == undebugged);
    CHECK(sawTrap == undebugged.trap.has_value());
    CHECK(inside > argument);
    CHECK(isoline::api::testing::runtimeOf(debugged.store()).hostRoots().used() == 0);
    return read;
}
} // namespace

TEST_CASE("PausedGuest.readingExceptionsLeavesTheGuestsLimitAlone")
{
    auto const dispatch = eachDispatch();
    auto const guest = GENERATE(ThrowingGuest, HoldingGuest);
    // The one caught last and the one thrown fit.
    auto const fitting = checkReadingChangesNothing(dispatch, guest, 40, { .maxExceptions = 2 });
    CHECK(fitting.result == 40);
    // One more would not.
    auto const exceeding = checkReadingChangesNothing(dispatch, guest, 40, { .maxExceptions = 1 });
    CHECK(exceeding.trap == TrapCode::ExceptionLimitExceeded);
}

TEST_CASE("PausedGuest.readingObjectsLeavesTheGuestsHeapAlone")
{
    auto const dispatch = eachDispatch();
    // Found by search: the smallest heap the guest gets by with, and the largest it does not.
    auto const heaps = std::views::iota(uint64_t { 1 }, uint64_t { 64 });
    auto const least = std::ranges::find_if(heaps, [&](uint64_t words) {
        return runUndebugged(dispatch, AllocatingGuest, 60, { .maxGcHeapBytes = 8 * words })
            .result.has_value();
    });
    REQUIRE(least != heaps.end());
    REQUIRE(*least > 1);
    CHECK(checkReadingChangesNothing(dispatch, AllocatingGuest, 60, { .maxGcHeapBytes = 8 * *least }).result
          == 60);
    auto debugged = DebuggedGuest { dispatch, {}, StoreLimits { .maxGcHeapBytes = 8 * (*least - 1) } };
    auto const instance = debugged.instantiate(debugged.load("a", AllocatingGuest));
    CHECK_FALSE(debugged.call(instance, "main", 60).has_value());
}

TEST_CASE("PausedGuest.anExpiredExceptionIsRefused")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const guestText = std::string_view { R"((module (tag $oops (param i32))
        (func $id (export "id") (param i32) (result i32) (local.get 0))
        (func (export "main") (param i32) (result i32) (local exnref)
            (local.set 1 (block $caught (result exnref)
                (try_table (catch_all_ref $caught) (throw $oops (local.get 0)))
                (unreachable)))
            nop nop (local.get 0))))" };
    auto const module = debugged.load("a", guestText);
    auto const instance = debugged.instantiate(module);
    breakAtNops(debugged, module);
    auto last = std::optional<BorrowedException> {};
    auto stops = 0;
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        ++stops;
        auto const borrow = [&] {
            return exceptionOf(guest.locals(0).value().at(1));
        };
        auto const payloadOf = [&](BorrowedException const& borrowed) {
            return guest.exception(borrowed).transform(
                [](ExceptionInfo const& info) { return info.payload; });
        };
        if (last)
            CHECK(errorOf(guest.exception(*last)) == DebugError::Expired);
        auto const first = borrow();
        CHECK(payloadOf(first) == Values { i32(8) });
        // Writing ends no loan.
        CHECK(guest.setLocal(0, 0, I32 { 8 }).has_value());
        CHECK(payloadOf(first) == Values { i32(8) });
        CHECK(first == borrow());

        CHECK(debugged.call(instance, "id", 1) == 1);
        CHECK(errorOf(guest.exception(first)) == DebugError::Expired);
        auto const second = borrow();
        CHECK(first != second);
        CHECK(payloadOf(second) == Values { i32(8) });

        CHECK(guest.store().collect().has_value());
        CHECK(errorOf(guest.exception(second)) == DebugError::Expired);
        last = borrow();
        CHECK(payloadOf(*last) == Values { i32(8) });
        return Resume {};
    };
    CHECK(debugged.call(instance, "main", 8) == 8);
    CHECK(stops == 2);
}

TEST_CASE("PausedGuest.readsAnExceptionInAnObject")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const module = debugged.load("a", R"((module (type $cell (struct (field i8) (field exnref)))
        (type $cells (array exnref)) (tag $oops (param i32))
        (func $id (export "id") (param i32) (result i32) (local.get 0))
        (func (export "main") (param i32) (result i32)
            (local $cell (ref null $cell)) (local $cells (ref null $cells)) (local $exn exnref)
            (local.set $exn (block $caught (result exnref)
                (try_table (catch_all_ref $caught) (throw $oops (local.get 0)))
                (unreachable)))
            (local.set $cell (struct.new $cell (i32.const 255) (local.get $exn)))
            (local.set $cells (array.new $cells (local.get $exn) (i32.const 3)))
            (local.set $exn (ref.null exn))
            nop nop (local.get 0))))");
    auto const instance = debugged.instantiate(module);
    breakAtNops(debugged, module);
    auto last = Values {};
    auto stops = 0;
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        ++stops;
        auto const borrow = [&] {
            auto const locals = guest.locals(0).value();
            auto const field = guest.structField(refOf(locals.at(1)), 1).value();
            auto const element = guest.arrayElement(refOf(locals.at(2)), 2).value();
            CHECK(field == element);
            CHECK(guest.exception(exceptionOf(field)).value().payload == Values { i32(8) });
            return Values { field, element };
        };
        auto const checkExpired = [&](Values const& values) {
            for (auto const& value: values)
                CHECK(errorOf(guest.exception(exceptionOf(value))) == DebugError::Expired);
        };
        checkExpired(last);
        auto const first = borrow();
        CHECK(debugged.call(instance, "id", 1) == 1);
        checkExpired(first);
        auto const second = borrow();
        CHECK(guest.store().collect().has_value());
        checkExpired(second);
        last = borrow();
        return Resume {};
    };
    CHECK(debugged.call(instance, "main", 8) == 8);
    CHECK(stops == 2);
}

TEST_CASE("PausedGuest.readsObjectsAndRefusesWhatIsNone")
{
    auto const dispatch = eachDispatch();
    auto other = DebuggedGuest { dispatch };
    auto debugged = DebuggedGuest { dispatch, {}, StoreLimits { .maxHostRoots = 3 } };
    auto const outcome = lookAt(
        debugged,
        R"((module (type $box (struct (field i32))) (type $outer (struct (field i16) (field (ref $box))))
            (type $boxes (array (ref $box)))
            (func (export "main") (param i32) (result i32)
                (local $outer (ref null $outer)) (local $boxes (ref null $boxes))
                (local.set $outer (struct.new $outer (i32.const -1) (struct.new $box (i32.const 5))))
                (local.set $boxes (array.new $boxes (struct.new $box (i32.const 6)) (i32.const 2)))
                nop (local.get 0))))",
        1,
        1,
        [&](PausedGuest& guest) {
            auto const locals = guest.locals(0).value();
            auto const outer = refOf(locals.at(1));
            auto const boxes = refOf(locals.at(2));
            using enum DebugError;
            auto released = Ref {};
            {
                auto const scope = isoline::api::RootScope { guest.store() };
                released = refOf(guest.structField(outer, 1).value());
                CHECK(guest.structField(released, 0) == i32(5));
                // The third handle is the last.
                CHECK(errorOf(guest.structField(outer, 1)) == HostRootLimit);
                CHECK(errorOf(guest.arrayElement(boxes, 0)) == HostRootLimit);
            }
            CHECK(guest.structField(outer, 0) == i32(0xFFFF));
            CHECK(guest.arrayLength(boxes) == 2);
            CHECK(guest.structField(refOf(guest.arrayElement(boxes, 1).value()), 0) == i32(6));

            CHECK(errorOf(guest.structField(outer, 2)) == OutOfBounds);
            CHECK(errorOf(guest.arrayElement(boxes, 2)) == OutOfBounds);
            CHECK(errorOf(guest.structField(boxes, 0)) == TypeMismatch);
            CHECK(errorOf(guest.arrayLength(outer)) == TypeMismatch);
            CHECK(errorOf(guest.arrayElement(refOf(null(AbstractHeapType::Any)), 0)) == TypeMismatch);
            CHECK(errorOf(guest.structField(released, 0)) == Expired);
            auto const foreign = newBox(other.store(), 1);
            CHECK(errorOf(guest.structField(foreign, 0)) == ForeignReference);
            CHECK(errorOf(guest.arrayLength(foreign)) == ForeignReference);
        });
    CHECK(outcome == 1);
}

TEST_CASE("PausedGuest.readsObjectsOfEveryStorageType")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto const outcome = lookAt(
        debugged,
        R"((module (type $all (struct (field i64 f32 f64 v128 funcref anyref externref (ref null $all) i8)))
            (type $wide (array i64)) (type $vectors (array v128)) (type $functions (array funcref))
            (func $self (export "main") (param i32) (result i32)
                (local (ref null $all) (ref null $wide) (ref null $vectors) (ref null $functions))
                (local.set 1 (struct.new $all (i64.const -2) (f32.const nan:0x200001) (f64.const -0.5)
                    (v128.const i64x2 3 4) (ref.func $self) (ref.i31 (i32.const 9))
                    (extern.convert_any (ref.i31 (i32.const 10))) (ref.null $all) (i32.const -1)))
                (local.set 2 (array.new $wide (i64.const -3) (i32.const 2)))
                (local.set 3 (array.new $vectors (v128.const i64x2 5 6) (i32.const 2)))
                (local.set 4 (array.new $functions (ref.func $self) (i32.const 2)))
                nop (local.get 0))
            (elem declare func $self)))",
        1,
        1,
        [](PausedGuest& guest) {
            auto const locals = guest.locals(0).value();
            auto const field = [&](uint32_t index) {
                return guest.structField(refOf(locals.at(1)), index).value();
            };
            CHECK(field(0) == i64(static_cast<uint64_t>(-2)));
            CHECK(field(1) == DebugValue { Value { F32 { 0x7FA0'0001 } } });
            CHECK(field(2) == DebugValue { Value { F64 { 0xBFE0'0000'0000'0000 } } });
            CHECK(field(3) == DebugValue { Value { V128 { .lanes = { 3, 4 } } } });
            auto const self = guest.function(guest.frames()[0].instance, 0).value();
            CHECK(guest.store().function(refOf(field(4))).value().address() == self.address());
            CHECK(refOf(field(5)).kind == RefKind::I31);
            CHECK(refOf(field(5)).address == 9);
            CHECK(refOf(field(6)).heap.kind == AbstractHeapType::Extern);
            CHECK(refOf(field(6)).address == 10);
            CHECK(field(7) == null(AbstractHeapType::Any));
            CHECK(field(8) == i32(0xFF));

            auto const element = [&](std::size_t array) {
                return guest.arrayElement(refOf(locals.at(array)), 1).value();
            };
            CHECK(element(2) == i64(static_cast<uint64_t>(-3)));
            CHECK(element(3) == DebugValue { Value { V128 { .lanes = { 5, 6 } } } });
            CHECK(refOf(element(4)) == refOf(field(4)));
        });
    CHECK(outcome == 1);
}

TEST_CASE("PausedGuest.anotherStoresExceptionIsRefused")
{
    // At the same stop of the same guest: only the store tells the two apart.
    auto const dispatch = eachDispatch();
    auto lent = std::optional<BorrowedException> {};
    for ([[maybe_unused]] auto const store: std::views::iota(0, 2))
    {
        auto debugged = DebuggedGuest { dispatch };
        auto const outcome = lookAt(debugged,
                                    R"((module (tag $oops)
                                        (func (export "main") (param i32) (result i32) (local exnref)
                                            (local.set 1 (block $caught (result exnref)
                                                (try_table (catch_all_ref $caught) (throw $oops))
                                                (unreachable)))
                                            nop (local.get 0))))",
                                    8,
                                    1,
                                    [&](PausedGuest& guest) {
                                        auto const own = exceptionOf(guest.locals(0).value().at(1));
                                        CHECK(guest.exception(own).has_value());
                                        if (lent)
                                            CHECK(errorOf(guest.exception(*lent)) == DebugError::Expired);
                                        lent = own;
                                    });
        CHECK(outcome == 8);
    }
}

TEST_CASE("PausedGuest.handlesEndWithTheStop")
{
    auto debugged = DebuggedGuest { eachDispatch() };
    auto kept = std::optional<Ref> {};
    auto const outcome =
        lookAt(debugged,
               R"((module (type $box (struct (field i32)))
                                    (func (export "main") (param i32) (result i32) (local $box (ref null $box))
                                        (local.set $box (struct.new $box (local.get 0)))
                                        nop nop (struct.get $box 0 (local.get $box)))))",
               12,
               2,
               [&](PausedGuest& guest) {
                   if (kept)
                   {
                       CHECK(errorOf(guest.setLocal(0, 1, *kept)) == DebugError::Expired);
                       CHECK(guest.store().structGet(*kept, 0).error() == isoline::api::RefError::Released);
                   }
                   auto const box = guest.locals(0).value().at(1);
                   CHECK(boxed(guest, box) == 12);
                   kept = refOf(box);
               });
    CHECK(outcome == 12);
    CHECK(debugged.store().structGet(kept.value(), 0).error() == isoline::api::RefError::Released);
    CHECK(isoline::api::testing::runtimeOf(debugged.store()).hostRoots().used() == 0);
}

TEST_CASE("PausedGuest.aReadPastTheHandleLimitTakesNone")
{
    auto debugged = DebuggedGuest { eachDispatch(), {}, StoreLimits { .maxHostRoots = 3 } };
    auto const outcome =
        lookAt(debugged,
               R"((module (type $box (struct (field i32)))
                                    (global (ref $box) (struct.new $box (i32.const 5)))
                                    (table 1 (ref $box) (struct.new $box (i32.const 5)))
                                    (func (export "main") (param i32) (result i32)
                                        (local $a (ref $box)) (local $b (ref $box))
                                        (local.set $a (global.get 0)) (local.set $b (global.get 0))
                                        nop (local.get 0))))",
               1,
               1,
               [&](PausedGuest& guest) {
                   auto const instance = guest.frames()[0].instance;
                   auto const& roots = isoline::api::testing::runtimeOf(guest.store()).hostRoots();
                   {
                       auto const scope = isoline::api::RootScope { guest.store() };
                       CHECK(guest.locals(0).has_value());
                       CHECK(errorOf(guest.locals(0)) == DebugError::HostRootLimit);
                       CHECK(roots.used() == 2);
                       CHECK(guest.global(instance, 0).has_value());
                       CHECK(errorOf(guest.global(instance, 0)) == DebugError::HostRootLimit);
                       CHECK(errorOf(guest.tableElement(instance, 0, 0)) == DebugError::HostRootLimit);
                   }
                   // The client's own scope gave them back.
                   CHECK(guest.locals(0).has_value());
               });
    CHECK(outcome == 1);
}

TEST_CASE("PausedGuest.aReadIsRefusedOnceEveryHandleSlotIsRetired")
{
    // No limit is reached, but no slot is left: each was retired before its generation wrapped.
    auto debugged = DebuggedGuest { isoline::api::bestDispatch() };
    auto const outcome = lookAt(
        debugged,
        R"((module (type $box (struct (field i32)))
                   (func (export "main") (param i32) (result i32)
                       (local $a (ref null $box)) (local.set $a (struct.new $box (i32.const 5)))
                       nop (local.get 0))))",
        1,
        1,
        [&](PausedGuest& guest) {
            auto& roots = isoline::api::testing::runtimeOf(guest.store()).hostRoots();
            auto const object =
                Ref { .kind = RefKind::Struct, .heap = { .kind = AbstractHeapType::Struct }, .address = 8 };
            auto retired =
                runtime::HostRootTable { roots.tag(), runtime::MaxHostRoots, runtime::RetiredGeneration - 1 };
            for ([[maybe_unused]] auto const slot: std::views::iota(0U, runtime::MaxHostRoots))
                retired.release(retired.owned(object).value());
            REQUIRE(roots.used() == 0);
            roots = std::move(retired);
            CHECK(errorOf(guest.locals(0)) == DebugError::HostRootLimit);
            CHECK(roots.used() == 0);
        });
    CHECK(outcome == 1);
}

namespace
{
/// Keeps a box of its argument in a local, an operand, and an exception's payload, and calls the host's
/// "collect" then; the table makes a collection poll, {} slots before any frame's.
constexpr auto CollectingGuest = std::string_view { R"((module (type $box (struct (field i32)))
    (type $unary (func (param i32) (result i32)))
    (import "host" "collect" (func $collect (type $unary)))
    (tag $oops (param (ref $box)))
    (table {} (ref null $box) (struct.new $box (i32.const 9)))
    (func (export "main") (type $unary) (local $box (ref null $box)) (local $exn exnref)
        ;; Garbage below, so that a collection moves what is kept.
        (drop (struct.new $box (i32.const 0)))
        (local.set $box (struct.new $box (local.get 0)))
        (local.set $exn (block $caught (result exnref)
            (try_table (catch_all_ref $caught) (throw $oops (struct.new $box (local.get 0))))
            (unreachable)))
        (local.get $box) nop (call $collect (local.get 0)) drop
        (struct.get $box 0))))" };

/// CollectingGuest with a table so long that a collection interrupted pauses in it, and once resumed pauses
/// again.
[[nodiscard]] std::string pausingGuest()
{
    auto const slots = 4 * (isoline::garbagecollection::CollectionPollItems + 64);
    return std::vformat(CollectingGuest, std::make_format_args(slots));
}

/// Interrupts @p store and collects, which pauses the collection (REQUIRE).
void pauseCollection(runtime::Store& store)
{
    store.interrupter()->interrupt();
    CHECK_FALSE(store.collect(isoline::garbagecollection::CollectionCause::HostRequest).has_value());
    REQUIRE(store.isCollectionPaused());
}

/// Whether the objects CollectingGuest's frame @p frame keeps are boxes of @p value.
void checkBoxes(PausedGuest& guest, uint32_t frame, uint32_t value)
{
    auto const locals = guest.locals(frame).value();
    CHECK(boxed(guest, locals.at(1)) == value);
    auto const exception = guest.exception(exceptionOf(locals.at(2))).value();
    CHECK(boxed(guest, exception.payload.at(0)) == value);
}
} // namespace

TEST_CASE("PausedGuest.readsPastACollectionPausedByTheHandler")
{
    // Whichever read or write is first finds the heap whole.
    auto const look = GENERATE(
        as<std::function<void(PausedGuest&)>> {},
        [](PausedGuest& guest) { checkBoxes(guest, 0, 6); },
        [](PausedGuest& guest) { CHECK(boxed(guest, guest.operands(0).value().at(0)) == 6); },
        [](PausedGuest& guest) {
            auto const instance = guest.frames()[0].instance;
            CHECK(boxed(guest, guest.tableElement(instance, 0, 1).value()) == 9);
        },
        [](PausedGuest& guest) {
            CHECK(guest.setLocal(0, 1, refOf(null(AbstractHeapType::Any))).has_value());
            CHECK(guest.locals(0).value().at(1) == null(AbstractHeapType::Any));
        });
    auto debugged = DebuggedGuest { eachDispatch() };
    defineHost(debugged,
               "collect",
               { .params = { binary::I32 }, .results = { binary::I32 } },
               [](auto&, auto, auto) -> std::expected<void, runtime::Abrupt> { return {}; });
    auto const outcome = lookAt(debugged, pausingGuest(), 6, 1, [&](PausedGuest& guest) {
        auto& store = isoline::api::testing::runtimeOf(guest.store());
        pauseCollection(store);
        look(guest);
        CHECK_FALSE(store.isCollectionPaused());
    });
    CHECK(isInterrupted(outcome));
}

TEST_CASE("PausedGuest.readsPastACollectionPausedByATrap")
{
    // The host function's return completes the collection it paused, polls, and traps with it paused again.
    auto const traps = GENERATE(StopOnTrap::Yes, StopOnTrap::No);
    auto debugged = DebuggedGuest { eachDispatch(), DebuggerOptions { .traps = traps } };
    auto& store = isoline::api::testing::runtimeOf(debugged.store());
    defineHost(debugged,
               "collect",
               { .params = { binary::I32 }, .results = { binary::I32 } },
               [&store](auto&, auto, auto) -> std::expected<void, runtime::Abrupt> {
                   pauseCollection(store);
                   return {};
               });
    auto reported = false;
    auto const outcome =
        lookAt(debugged, pausingGuest(), 6, traps == StopOnTrap::Yes ? 2 : 1, [&](PausedGuest& guest) {
            if (guest.reason() != StopReason::Trap)
                return;
            reported = true;
            CHECK(store.isCollectionPaused());
            checkBoxes(guest, 0, 6);
            CHECK_FALSE(store.isCollectionPaused());
        });
    CHECK(isInterrupted(outcome));
    CHECK(reported == (traps == StopOnTrap::Yes));
    // Where no handler ran it is still paused, as IDebugHook::left() was told, which reads nothing.
    CHECK(store.completePausedCollection(isoline::garbagecollection::PollMode::None).has_value());
    CHECK(store.completedCollections() == 1);
}

TEST_CASE("PausedGuest.givesTagsByIndex")
{
    // An imported tag, which is the exporter's own, and one that is not exported; the first is thrown, then
    // the other.
    auto debugged = DebuggedGuest { eachDispatch(), { .throws = StopOnThrow::Yes } };
    auto const exporter =
        debugged.instantiate(debugged.load("lib", R"((module (tag (export "e") (param i64))))"));
    auto const exported = exporter.tag("e").value();
    debugged.imports.define("lib", "e", exported);
    auto const instance = debugged.instantiate(debugged.load("a", R"((module
        (tag $shared (import "lib" "e") (param i64)) (tag $own (param i32))
        (func (export "main") (param i32) (result i32)
            (block $caught (try_table (catch_all $caught) (throw $shared (i64.const 1))))
            (throw $own (local.get 0)))))"));
    auto thrown = std::vector<runtime::TagAddr> {};
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        auto const number = guest.frames().front().instance;
        auto const shared = guest.tag(number, 0);
        auto const own = guest.tag(number, 1);
        REQUIRE(shared.has_value());
        REQUIRE(own.has_value());
        CHECK(shared->address() == exported.address());
        CHECK(own->address() != exported.address());
        CHECK(shared->type().params == std::vector { binary::I64 });
        CHECK(own->type().params == std::vector { binary::I32 });
        CHECK(guest.thrown().value().tag == (thrown.empty() ? shared : own)->address());
        thrown.push_back(guest.thrown().value().tag);

        CHECK(errorOf(guest.tag(number, 2)) == DebugError::NoSuchEntity);
        CHECK(errorOf(guest.tag(1'000, 0)) == DebugError::NoSuchInstance);
        return Resume {};
    };
    auto const outcome = debugged.call(instance, "main", 3);
    REQUIRE_FALSE(outcome.has_value());
    REQUIRE(thrown.size() == 2);
    // The one nothing caught.
    CHECK(std::get<isoline::api::UncaughtException>(outcome.error().detail).tag == thrown[1]);
}

TEST_CASE("PausedGuest.showsWhatIsThrown")
{
    auto debugged = DebuggedGuest { eachDispatch(), { .throws = StopOnThrow::Yes } };
    auto const instance = debugged.instantiate(debugged.load("a", R"((module (type $box (struct (field i32)))
        (tag $oops (param i32 (ref $box) exnref)) (tag $none)
        (func (export "main") (param i32) (result i32)
            (block $outer (result exnref)
                (try_table (result exnref) (catch_all_ref $outer)
                    (block $inner (result exnref)
                        (try_table (catch_all_ref $inner)
                            (i64.const 1)
                            (throw $oops (local.get 0) (struct.new $box (i32.const 4))
                                (block $none (result exnref)
                                    (try_table (catch_all_ref $none) (throw $none))
                                    (unreachable))))
                        (unreachable))
                    (throw_ref)))
            (drop) (local.get 0))))"));
    auto seen = std::vector<std::size_t> {};
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        auto const check = [&] {
            auto const payload = guest.thrownPayload();
            REQUIRE(payload.has_value());
            if (!payload->empty())
            {
                REQUIRE(payload->size() == 3);
                CHECK(payload->at(0) == i32(3));
                CHECK(boxed(guest, payload->at(1)) == 4);
                auto const nested = guest.exception(exceptionOf(payload->at(2)));
                REQUIRE(nested.has_value());
                CHECK(nested->payload.empty());
                CHECK(nested->tag != guest.thrown().value().tag);
            }
            return payload->size();
        };
        seen.push_back(check());
        // Asked again once a collection moved them.
        CHECK(guest.store().collect().has_value());
        CHECK(check() == seen.back());
        return Resume {};
    };
    CHECK(debugged.call(instance, "main", 3) == 3);
    // $none, then $oops, then $oops on.
    CHECK(seen == std::vector<std::size_t> { 0, 3, 3 });
}

namespace
{
/// @p count catch clauses that catch nothing here, of the tag $other to the label $out.
[[nodiscard]] std::string clauses(uint64_t count)
{
    auto text = std::string {};
    for ([[maybe_unused]] auto const clause: std::views::iota(uint64_t { 0 }, count))
        text += "(catch $other $out)";
    return text;
}
} // namespace

TEST_CASE("PausedGuest.atATrap")
{
    // The newest frame left of each guest keeps a box and 11 below the call or the instruction that ends it,
    // and its argument in its local.
    struct Row
    {
        std::string_view name;
        std::string body;       ///< "main"'s, over the box and 11.
        bool isOffered = false; ///< Whether the newest frame's operands are.
        StoreLimits limits {};  ///< The store's.
    };
    auto shallow = StoreLimits {};
    shallow.maxStackValues = 1'000;
    auto brief = StoreLimits {};
    brief.maxSteps = 3; // "main", its allocation, and $throws
    auto const many = clauses(runtime::UnwindPollItems + 1);
    auto const row = GENERATE_COPY(from_range(std::vector<Row> {
        { "the instruction trapped", "(i32.div_u (i32.const 1) (i32.const 0))" },
        { "a function it called has no room", "(call $big (local.get 0))", false, shallow },
        { "a function it called has no room for its tail call", "(call $tail (local.get 0))", true, shallow },
        { "a tail-called host function traps", "(call $tailHost (local.get 0))", true },
        { "a host function traps", "(call $host (local.get 0))" },
        { "interrupted as a callee's exception passes",
          std::format(
              "(block $out (result i32) (try_table (result i32) {} (call $interrupted (local.get 0))) "
              "(br $out))",
              many),
          true },
        { "interrupted as its own exception passes",
          std::format("(block $out (result i32) (try_table (result i32) {} (throw $oops)) "
                      "(br $out))",
                      many) },
        { "interrupted as a tail-called host function's exception passes",
          std::format("(block $out (result i32) (try_table (result i32) {} (call $tailThrow (local.get 0))) "
                      "(br $out))",
                      many),
          true },
        { "it caught the exception and polls",
          "(loop $again (try_table (catch $oops $again) (call $throws))) (i32.const 1)",
          false,
          brief },
    }));
    CAPTURE(row.name);
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps, row.limits };
    auto const unary = binary::FuncType { .params = { binary::I32 }, .results = { binary::I32 } };
    defineHost(debugged, "trap", unary, [](auto&, auto, auto) -> std::expected<void, runtime::Abrupt> {
        return std::unexpected { runtime::Abrupt { Trap { TrapCode::Unreachable } } };
    });
    defineHost(debugged,
               "throw",
               unary,
               [](runtime::HostContext& context, auto, auto) -> std::expected<void, runtime::Abrupt> {
                   auto const& store = context.store();
                   auto const& caller = store.moduleInstance(context.callerInstance().value());
                   auto const exception = context.addException(caller.tags.at(0), {});
                   store.interrupter()->interrupt();
                   return std::unexpected { runtime::Abrupt { runtime::Thrown { .exception = *exception } } };
               });
    auto locals = std::string {};
    for ([[maybe_unused]] auto const local: std::views::iota(0, 2'000))
        locals += "i64 ";
    auto const wat = std::format(R"((module (type $box (struct (field i32)))
        (type $unary (func (param i32) (result i32)))
        (import "host" "trap" (func $host (type $unary)))
        (import "host" "throw" (func $throw (type $unary)))
        (tag $oops) (tag $other (param i32))
        (func $big (type $unary) (local {}) (local.get 0))
        (func $tail (type $unary) (return_call $big (local.get 0)))
        (func $tailHost (type $unary) (return_call $host (local.get 0)))
        (func $tailThrow (type $unary) (return_call $throw (local.get 0)))
        (func $interrupted (type $unary) (throw $oops))
        (func $throws (throw $oops))
        (func (export "main") (type $unary)
            (struct.new $box (i32.const 6)) (i32.const 11)
            {}
            (local.set 0) drop drop (local.get 0))))",
                                 locals,
                                 row.body);
    auto const module = debugged.load("a", wat);
    auto const instance = debugged.instantiate(module);
    // The rows whose interrupt is not the host function's: raised as the exception is about to be thrown.
    auto const main = static_cast<uint32_t>(module.decoded.code.size()) - 1;
    for (auto const codeIndex: std::views::iota(uint32_t { 0 }, main + 1))
    {
        auto const& body = module.decoded.code[codeIndex].body;
        auto const thrown = std::ranges::find(body, Opcode::Throw, &binary::Instruction::opcode);
        if (thrown != body.end() && row.limits.maxSteps == StoreLimits {}.maxSteps)
            std::ignore = debugged.breakAt(
                module, codeIndex, static_cast<uint32_t>(std::distance(body.begin(), thrown)));
    }
    auto reported = 0;
    debugged.intercept = [&](PausedGuest& guest) -> std::optional<Resume> {
        if (guest.reason() == StopReason::Breakpoint)
        {
            debugged.store().interrupter()->interrupt();
            return Resume {};
        }
        ++reported;
        REQUIRE(guest.reason() == StopReason::Trap);
        REQUIRE(guest.frames().size() == 1);
        // The operands offered are roots: they are right once a collection moved them.
        if (guest.store().interrupter()->state() == isoline::api::InterruptState::Running)
            CHECK(guest.store().collect().has_value());
        CHECK(guest.locals(0) == Values { i32(21) });
        auto const operands = guest.operands(0);
        if (!row.isOffered)
        {
            CHECK(errorOf(operands) == DebugError::NotOffered);
            return Resume {};
        }
        REQUIRE(operands.has_value());
        REQUIRE(operands->size() == 2);
        CHECK(boxed(guest, operands->at(0)) == 6);
        CHECK(operands->at(1) == i32(11));
        return Resume {};
    };
    CHECK_FALSE(debugged.call(instance, "main", 21).has_value());
    CHECK(reported == 1);
}

TEST_CASE("PausedGuest.outerFramesAtATrapAreWhole")
{
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps };
    auto const outcome = lookAt(debugged,
                                R"((module (type $unary (func (param i32) (result i32)))
                                    (func $divide (type $unary) (i32.const 3) (i32.div_u (i32.const 1) (local.get 0))
                                        i32.add)
                                    (func (export "main") (type $unary)
                                        (i32.const 5) (call $divide (local.get 0)) i32.add)))",
                                0,
                                1,
                                [](PausedGuest& guest) {
                                    CHECK(guest.locals(0) == Values { i32(0) });
                                    CHECK(errorOf(guest.operands(0)) == DebugError::NotOffered);
                                    CHECK(guest.locals(1) == Values { i32(0) });
                                    CHECK(guest.operands(1) == Values { i32(5) });
                                });
    CHECK_FALSE(outcome.has_value());
}

TEST_CASE("PausedGuest.aTrapWithoutAFrameShowsNone")
{
    // The embedder's own call tail-called the function that has no room.
    auto debugged = DebuggedGuest { eachDispatch(), OnTraps };
    defineHost(debugged,
               "trap",
               { .params = { binary::I32 }, .results = { binary::I32 } },
               [](auto&, auto, auto) -> std::expected<void, runtime::Abrupt> {
                   return std::unexpected { runtime::Abrupt { Trap { TrapCode::Unreachable } } };
               });
    auto const outcome =
        lookAt(debugged,
               R"((module (type $unary (func (param i32) (result i32)))
                                    (import "host" "trap" (func $trap (type $unary)))
                                    (func (export "main") (type $unary) (return_call $trap (local.get 0)))))",
               0,
               1,
               [](PausedGuest& guest) {
                   CHECK(guest.frames().empty());
                   CHECK(errorOf(guest.bodyOf(0)) == DebugError::NoSuchFrame);
                   CHECK(errorOf(guest.locals(0)) == DebugError::NoSuchFrame);
                   CHECK(errorOf(guest.operands(0)) == DebugError::NoSuchFrame);
                   CHECK(errorOf(guest.setLocal(0, 0, I32 { 1 })) == DebugError::NoSuchFrame);
               });
    CHECK_FALSE(outcome.has_value());
}
