// SPDX-License-Identifier: Apache-2.0
// Garbage collection in compiled code, run against the reference interpreter (P20b Tasks 23 and 24): the code
// this host's backend makes of every GC instruction (x86-64's LoweringAggregates.cpp on an x86-64 host,
// arm64's on an arm64 one, natively or under qemu-user: scripts/arm64-cross.sh), the heap's and the displays'
// safepoint reloads, ref.eq, the heap-bound check and call_indirect's subtype slow path. Garbage collection
// stays out of compiledFeatures() until Task 26, so it compiles through a target that lowers it ahead of
// CompilerFeatureTable (InstanceOptions::lowered; compiledFeaturesFor()). Compiled and then skipped on a host
// whose code no backend makes.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/testing/GcModule.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::Feature;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::testing::GcFunctions;
using isoline::compiler::testing::GcModule;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::runtime::I32;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

/// A compile of this host's backend in Deterministic mode with garbage collection.
[[nodiscard]] isoline::compiler::CompileConfig gcConfig()
{
    auto config = isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Deterministic, {});
    config.features = isoline::compiler::compiledFeatures().with(Feature::GarbageCollection);
    return config;
}

/// An instance's options whose target, this host's backend, lowers garbage collection ahead of
/// CompilerFeatureTable.
[[nodiscard]] InstanceOptions gcOptions()
{
    auto options = InstanceOptions {};
    options.lowered =
        isoline::compiler::moduleFeatures(gcConfig().target.architecture).with(Feature::GarbageCollection);
    return options;
}

/// Skips the case where this host runs no code of the backend gcConfig() compiles for.
void skipUnlessRunnable()
{
    if (!isoline::execution::testing::hostRuns(gcConfig().target.architecture))
        SKIP("this host runs no code of a backend that lowers garbage collection");
}

/// @p wat compiled with garbage collection and instantiated (Require).
[[nodiscard]] std::unique_ptr<CompiledInstance> gcInstance(
    std::string_view wat,
    InstanceOptions options = gcOptions(),
    isoline::execution::testing::IrRewrite rewrite = {})
{
    auto created = CompiledInstance::create(moduleOf(wat), gcConfig(), std::move(options), std::move(rewrite));
    if (!created)
        UNSCOPED_INFO("refused: " << isoline::compiler::describe(created.error()));
    REQUIRE(created.has_value());
    return std::move(*created);
}

/// The one i32 a call returned, or its trap.
[[nodiscard]] std::expected<uint32_t, TrapCode> i32Of(
    std::expected<std::vector<Value>, isoline::runtime::Abrupt> const& outcome)
{
    if (!outcome)
    {
        auto const* trap = std::get_if<isoline::runtime::Trap>(&outcome.error());
        REQUIRE(trap != nullptr);
        return std::unexpected { trap->code };
    }
    REQUIRE(outcome->size() == 1);
    return std::get<I32>(outcome->front()).bits;
}

} // namespace

TEST_CASE("CompiledGc.matchesTheReference")
{
    // Every function of GcModule, compiled with garbage collection, returns what the reference interpreter
    // returns for the same argument.
    skipUnlessRunnable();
    auto const module = moduleOf(GcModule);
    auto instance = gcInstance(GcModule);
    for (auto const codeIndex: GcFunctions)
        for (auto const argument: { uint32_t { 0 }, uint32_t { 1 }, uint32_t { 0x4000'0001 } })
        {
            INFO("function " << codeIndex << " of " << argument);
            auto const arguments = std::array<Value, 1> { I32 { argument } };
            auto const expected = isoline::execution::testing::runReference(module, codeIndex, arguments);
            CHECK(i32Of(instance->call(codeIndex, arguments)) == i32Of(expected.outcome));
        }
}

TEST_CASE("CompiledGc.heapBaseReloadedAfterCall")
{
    // A struct allocated before a call whose allocations collect (P20b Task 22's ask: a moved root reloaded
    // after a real allocation): the collections move it, its root cell is rewritten, and the read after the
    // call reloads heapBase from the view the collections rewrote.
    skipUnlessRunnable();
    constexpr auto Wat = std::string_view { R"((module
      (type $s (struct (field (mut i32))))
      (type $b (array (mut i8)))
      (func $churn (param i32)
        (loop $l
          (drop (array.new_default $b (i32.const 1000)))
          (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))))
      (func (param i32) (result i32)
        (local $a (ref null $s))
        (local.set $a (struct.new $s (i32.const 42)))
        (call $churn (local.get 0))
        (struct.set $s 0 (local.get $a) (i32.add (struct.get $s 0 (local.get $a)) (i32.const 1)))
        (struct.get $s 0 (local.get $a))))
    )" };
    auto instance = gcInstance(Wat);
    auto const before = instance->store().completedCollections();
    auto const arguments = std::array<Value, 1> { I32 { 10'000 } };
    CHECK(i32Of(instance->call(1, arguments)) == 43U);
    CHECK(instance->store().completedCollections() > before);
}

TEST_CASE("CompiledGc.displayIndexReloadedAfterCall")
{
    // A host import interns 10^4 types, which moves the store's display entries; the cast after it reads
    // the entries' new address from the view (D11's safepoint-reload field), and passes.
    skipUnlessRunnable();
    constexpr auto Wat = std::string_view { R"((module
      (type $s (sub (struct (field i32))))
      (type $t (sub $s (struct (field i32) (field i32))))
      (import "host" "intern" (func $intern))
      (func (result i32)
        (local $o anyref)
        (local.set $o (struct.new $t (i32.const 1) (i32.const 2)))
        (call $intern)
        (i32.add (ref.test (ref $s) (local.get $o)) (i32.shl (ref.test (ref $t) (local.get $o)) (i32.const 1)))))
    )" };
    auto moved = false;
    auto options = gcOptions();
    options.imports = [&moved](isoline::runtime::Store& store) {
        auto* const writable = &store;
        auto const intern = store.addHostFunction(
            isoline::binary::FuncType {},
            isoline::runtime::makeHostFunction([writable, &moved](isoline::runtime::HostContext& /*context*/,
                                                                  std::span<Value const> /*arguments*/,
                                                                  std::span<Value> /*results*/) noexcept
                                                   -> std::expected<void, isoline::runtime::Abrupt> {
                auto const* const before = writable->gcHeapView().displays;
                auto previous = std::optional<isoline::runtime::TypeId> {};
                for (auto const count: std::views::iota(0, 10'000))
                {
                    std::ignore = count;
                    auto field = isoline::binary::ValueType { .kind = isoline::binary::ValueKind::I32 };
                    if (previous)
                        field = isoline::binary::ValueType {
                            .kind = isoline::binary::ValueKind::Ref,
                            .heap = { .kind = isoline::binary::AbstractHeapType::Concrete,
                                      .typeIndex = *previous }
                        };
                    auto const group = std::array { isoline::binary::SubType {
                        .composite = isoline::binary::StructType {
                            .fields = { isoline::binary::FieldType { .storage = { .value = field } } } } } };
                    auto const interned = writable->internRecursionGroup(group);
                    if (!interned)
                        return std::unexpected { isoline::runtime::Abrupt {
                            isoline::runtime::Trap { TrapCode::HostTrap } } };
                    previous = *interned;
                }
                moved = writable->gcHeapView().displays != before;
                return {};
            }));
        REQUIRE(intern.has_value());
        return std::vector<isoline::runtime::ExternValue> { isoline::runtime::ExternValue {
            .kind = isoline::binary::ExternKind::Func, .address = *intern } };
    };
    auto instance = gcInstance(Wat, std::move(options));
    CHECK(i32Of(instance->call(0, {})) == 3U);
    CHECK(moved);
}

TEST_CASE("CompiledGc.refEqIgnoresView")
{
    // ref.eq compares kind and address, never the view (D2): an i31 externalized and internalized again is
    // equal to itself, two structs of equal fields are not, and a null equals a null of another view.
    skipUnlessRunnable();
    constexpr auto Wat = std::string_view { R"((module
      (type $s (struct (field i32)))
      (func (param i32) (result i32)
        (local $x eqref)
        (local.set $x (struct.new $s (local.get 0)))
        (i32.add
          (i32.add
            (ref.eq (local.get $x)
                    (ref.cast eqref (any.convert_extern (extern.convert_any (local.get $x)))))
            (i32.shl (ref.eq (local.get $x) (struct.new $s (local.get 0))) (i32.const 1)))
          (i32.add
            (i32.shl (ref.eq (ref.i31 (local.get 0)) (ref.i31 (i32.add (local.get 0) (i32.const 0)))) (i32.const 2))
            (i32.shl (ref.eq (ref.null none)
                             (ref.cast eqref (any.convert_extern (ref.null noextern)))) (i32.const 3))))))
    )" };
    auto instance = gcInstance(Wat);
    auto const arguments = std::array<Value, 1> { I32 { 9 } };
    CHECK(i32Of(instance->call(0, arguments)) == 0b1101U);
}

TEST_CASE("CompiledGc.heapBoundCheckCatchesCorruptOffset")
{
    // A struct.get whose object is rewritten to a corrupt Ref (an i31's word, whose address is the
    // argument): its offset lies past the active half, and the bound check traps HeapCorrupted (D12), never
    // a host fault.
    skipUnlessRunnable();
    constexpr auto Wat = std::string_view { R"((module
      (type $s (struct (field i32)))
      (func (param i32) (result i32)
        (local $o (ref null $s))
        (local.set $o (struct.new $s (i32.const 1)))
        (i32.add (i31.get_u (ref.i31 (local.get 0))) (struct.get $s 0 (local.get $o)))))
    )" };
    auto const corrupt = [](isoline::compiler::intermediate::Function& function) {
        auto boxed = std::optional<isoline::compiler::intermediate::ValueId> {};
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        {
            auto const& instruction = function.instruction(index);
            if (instruction.operation == Operation::RefI31)
                boxed = function.operands(instruction.results)[0];
            if (instruction.operation == Operation::LoadField && boxed)
                function.operands(instruction.operands)[1] = *boxed;
        }
    };
    auto instance = gcInstance(Wat, gcOptions(), corrupt);
    auto const arguments = std::array<Value, 1> { I32 { 0x7FFF'0000 } };
    CHECK(i32Of(instance->call(0, arguments)) == std::unexpected { TrapCode::HeapCorrupted });
}

TEST_CASE("CompiledGc.callIndirectSubtypeSlowPath")
{
    // call_indirect of a type that is not final: a callee of a subtype passes through the CastSlow stub's
    // display check, one of the type itself without it, and one of an unrelated type traps.
    skipUnlessRunnable();
    constexpr auto Wat = std::string_view { R"((module
      (type $f (sub (func (result i32))))
      (type $g (sub $f (func (result i32))))
      (type $h (func (result i32)))
      (table 3 funcref)
      (elem (i32.const 0) func $fg $ff $fh)
      (func $fg (type $g) (i32.const 11))
      (func $ff (type $f) (i32.const 22))
      (func $fh (type $h) (i32.const 33))
      (func (param i32) (result i32) (call_indirect (type $f) (local.get 0))))
    )" };
    auto const module = isoline::execution::testing::moduleOf(Wat);
    auto instance = gcInstance(Wat);
    for (auto const slot: { uint32_t { 0 }, uint32_t { 1 }, uint32_t { 2 } })
    {
        INFO("slot " << slot);
        auto const arguments = std::array<Value, 1> { I32 { slot } };
        auto const expected = isoline::execution::testing::runReference(module, 3, arguments);
        CHECK(i32Of(instance->call(3, arguments)) == i32Of(expected.outcome));
    }
    auto const third = std::array<Value, 1> { I32 { 2 } };
    CHECK(i32Of(instance->call(3, third)) == std::unexpected { TrapCode::IndirectCallTypeMismatch });
}

TEST_CASE("CompiledGc.movedRootReloadedAfterAllocation")
{
    // A struct held in a local across allocations of the same function that collect, once and many times
    // (P20b Task 22's ask): each collection moves it, rewrites its root cell, and the read after reloads both
    // the root and heapBase.
    skipUnlessRunnable();
    constexpr auto Wat = std::string_view { R"((module
      (type $s (struct (field (mut i32))))
      (type $b (array (mut i8)))
      (func (param i32) (result i32)
        (local $a (ref null $s))
        (local.set $a (struct.new $s (i32.const 42)))
        (loop $l
          (drop (array.new_default $b (i32.const 1000)))
          (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
        (struct.get $s 0 (local.get $a))))
    )" };
    for (auto const count: { 1U, 1'100U, 10'000U })
    {
        auto instance = gcInstance(Wat);
        auto const arguments = std::array<Value, 1> { I32 { count } };
        INFO("count " << count);
        CHECK(i32Of(instance->call(0, arguments)) == 42U);
        CHECK((count == 1 || instance->store().completedCollections() != 0));
    }
}
