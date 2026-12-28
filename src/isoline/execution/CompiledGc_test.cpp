// SPDX-License-Identifier: Apache-2.0
// Garbage collection in compiled code, run against the reference interpreter (P20b Tasks 23 and 24): the code
// this host's backend makes of every GC instruction (x86-64's step rows, StepRows.def, on an x86-64 host,
// arm64's LoweringAggregates.cpp and rows on an arm64 one, natively or under qemu-user:
// scripts/arm64-cross.sh), the heap's and the displays' safepoint reloads, ref.eq, the heap-bound check and
// call_indirect's subtype slow path, and inline allocation. Garbage collection was out of compiledFeatures()
// until Task 26; its compiles still name the feature explicitly (InstanceOptions::lowered;
// compiledFeaturesFor()). Compiled and then skipped on a host whose code no backend makes.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <format>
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
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/testing/GcModule.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Interrupt.hpp>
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
    auto created =
        CompiledInstance::create(moduleOf(wat), gcConfig(), std::move(options), std::move(rewrite));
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

TEST_CASE("CompiledGc.movedRootBeforeATailCall")
{
    // A struct only the frame of $wrap holds while its allocation collects, and which its tail call passes
    // on. The allocation's out-of-line path lies past the tail call's branch, on arm64 in a range of its own:
    // the collection finds the cell there, moves the struct and rewrites the cell the tail call reads. The
    // array takes most of the bytes each iteration allocates, so most collections are its allocation's.
    skipUnlessRunnable();
    constexpr auto Wat = std::string_view { R"((module
      (type $s (struct (field i32)))
      (type $a (array (mut i64)))
      (func $first (param $x (ref $s)) (param $all (ref $a)) (result i32)
        (i32.add (struct.get $s 0 (local.get $x))
                 (i32.wrap_i64 (array.get $a (local.get $all) (i32.const 7)))))
      (func $wrap (param $x (ref $s)) (result i32)
        (return_call $first (local.get $x) (array.new_fixed $a 8
          (i64.const 0) (i64.const 1) (i64.const 2) (i64.const 3)
          (i64.const 4) (i64.const 5) (i64.const 6) (i64.const 7))))
      (func (param $count i32) (result i32)
        (local $wrong i32)
        (loop $l
          (local.set $wrong (i32.add (local.get $wrong)
            (i32.ne (i32.add (local.get $count) (i32.const 7))
                    (call $wrap (struct.new $s (local.get $count))))))
          (br_if $l (local.tee $count (i32.sub (local.get $count) (i32.const 1)))))
        (local.get $wrong)))
    )" };
    auto instance = gcInstance(Wat);
    auto const arguments = std::array<Value, 1> { I32 { 200'000 } };
    CHECK(i32Of(instance->call(2, arguments)) == 0U);
    CHECK(instance->store().completedCollections() > 4);
}

namespace
{

/// A list of `$p` objects built in a loop of the argument's iterations, one struct.new each: the allocations
/// stay inline but where the heap's window is used up (GcHeapView::limit). A struct of an i32 and a
/// reference: 24 bytes (D3).
constexpr auto ListModule = std::string_view { R"((module
  (type $p (struct (field i32) (field (ref null $p))))
  (func (param i32) (result i32)
    (local $l (ref null $p))
    (loop $again
      (local.set $l (struct.new $p (local.get 0) (local.get $l)))
      (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    (i32.add (struct.get $p 0 (local.get $l))
             (struct.get $p 0 (ref.as_non_null (struct.get $p 1 (local.get $l)))))))
)" };

/// The bytes one of ListModule's objects takes.
constexpr auto ListObjectBytes = uint64_t { 24 };

} // namespace

TEST_CASE("CompiledGc.inlineAllocationsSkipTheStub")
{
    // Of 10^4 struct.new, all but those that meet a used-up window, or a heap that must grow first, are
    // placed inline (reserveObject) without the AllocateObject stub: the store adopts their bytes when the
    // call settles (Store::inlineAllocatedBytes()), and what the list holds is the reference's.
    skipUnlessRunnable();
    constexpr auto Count = uint32_t { 10'000 };
    auto instance = gcInstance(ListModule);
    auto const arguments = std::array<Value, 1> { I32 { Count } };
    auto const expected = isoline::execution::testing::runReference(moduleOf(ListModule), 0, arguments);
    CHECK(i32Of(instance->call(0, arguments)) == i32Of(expected.outcome));
    auto const inlined = instance->store().inlineAllocatedBytes();
    CHECK(inlined % ListObjectBytes == 0);
    auto const stubCalls = Count - (inlined / ListObjectBytes);
    INFO("allocations through the stub: " << stubCalls);
    CHECK(stubCalls <= Count / 100);
    // Every byte the store holds was allocated, inline or through the stub.
    CHECK(instance->store().heap().usedBytes() == uint64_t { Count } * ListObjectBytes);
}

TEST_CASE("CompiledGc.structNewDefaultThroughTheStub")
{
    // struct.new_default of a struct with a reference field, 10^4 times: the allocations that meet a used-up
    // window, the first among them, take the AllocateObject stub, which is told struct.new_default, decodes
    // no operand and fills every field with its default, as the inline path does (found by the P20b fuzz
    // lane's unit twin, Differential.compiledJoinsGcLanes: the stub was told struct.new and decoded fields
    // the code never wrote).
    skipUnlessRunnable();
    constexpr auto Wat = std::string_view { R"((module
      (type $s (struct (field (mut i64)) (field (mut anyref)) (field (mut i32))))
      (func (param i32) (result i32)
        (local $n i32) (local $o (ref null $s))
        (loop $again
          (local.set $o (struct.new_default $s))
          (local.set $n (i32.add (local.get $n)
            (i32.add (i32.wrap_i64 (struct.get $s 0 (local.get $o)))
              (i32.add (i32.eqz (ref.is_null (struct.get $s 1 (local.get $o))))
                       (struct.get $s 2 (local.get $o))))))
          (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
        (local.get $n)))
    )" };
    constexpr auto Count = uint32_t { 10'000 };
    auto instance = gcInstance(Wat);
    auto const arguments = std::array<Value, 1> { I32 { Count } };
    CHECK(i32Of(instance->call(0, arguments)) == 0U);
    // Not vacuous: some of them took the stub, whose bytes the store holds beside the inline ones.
    CHECK(instance->store().inlineAllocatedBytes() < instance->store().heap().usedBytes());
}

TEST_CASE("CompiledGc.inlineAllocationChargesAsTheReference")
{
    // An inline allocation charges the steps the runtime's poll at PollSite::Allocation charges, ⌈bytes /
    // 64⌉ (D5): a run of mostly inline allocations takes the reference interpreter's steps exactly, and
    // runs out of a step budget where it does.
    skipUnlessRunnable();
    auto const module = moduleOf(ListModule);
    for (auto const count: { 1U, 100U, 5'000U })
    {
        INFO("count " << count);
        auto instance = gcInstance(ListModule);
        auto const arguments = std::array<Value, 1> { I32 { count } };
        auto const expected = isoline::execution::testing::runReference(module, 0, arguments);
        CHECK(i32Of(instance->call(0, arguments)) == i32Of(expected.outcome));
        CHECK(instance->store().used(isoline::runtime::Limit::Steps) == expected.steps);
    }
    // A budget the loop exhausts halfway: the step limit is met at the same step, an inline allocation's
    // charge among those before it.
    auto const arguments = std::array<Value, 1> { I32 { 5'000 } };
    auto const unlimited = isoline::execution::testing::runReference(module, 0, arguments);
    auto limited = gcOptions();
    auto reference = InstanceOptions {};
    for (auto* options: { &limited, &reference })
        options->limits.maxSteps = unlimited.steps / 2;
    auto instance = gcInstance(ListModule, limited);
    auto const expected = isoline::execution::testing::runReference(module, 0, arguments, reference);
    CHECK(i32Of(expected.outcome) == std::unexpected { TrapCode::StepLimitExceeded });
    CHECK(i32Of(instance->call(0, arguments)) == i32Of(expected.outcome));
    CHECK(instance->store().used(isoline::runtime::Limit::Steps) == expected.steps);
}

TEST_CASE("CompiledGc.collectionMidLoopMatchesTheReference")
{
    // 10^5 allocations, short chains of them live at a time: the trigger comes due mid-loop (D5), the inline
    // window stops short of it, and the allocation that meets it collects through the stub, moving the chain
    // the loop holds. The sum of every value the loop read, and of the chain it walks after, is the
    // reference's, as are the steps and the collections.
    skipUnlessRunnable();
    constexpr auto Wat = std::string_view { R"((module
      (type $p (struct (field i32) (field (ref null $p))))
      (func (param i32) (result i32)
        (local $l (ref null $p))
        (local $sum i32)
        (loop $again
          (local.set $l
            (struct.new $p (local.get 0)
              (if (result (ref null $p)) (i32.and (local.get 0) (i32.const 7))
                (then (local.get $l))
                (else (ref.null $p)))))
          (local.set $sum (i32.add (local.get $sum) (struct.get $p 0 (local.get $l))))
          (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
        (loop $walk
          (local.set $sum (i32.add (local.get $sum) (struct.get $p 0 (local.get $l))))
          (local.set $l (struct.get $p 1 (local.get $l)))
          (br_if $walk (i32.eqz (ref.is_null (local.get $l)))))
        (local.get $sum)))
    )" };
    auto instance = gcInstance(Wat);
    auto const arguments = std::array<Value, 1> { I32 { 100'000 } };
    auto const expected = isoline::execution::testing::runReference(moduleOf(Wat), 0, arguments);
    CHECK(i32Of(instance->call(0, arguments)) == i32Of(expected.outcome));
    CHECK(instance->store().used(isoline::runtime::Limit::Steps) == expected.steps);
    CHECK(instance->store().completedCollections() != 0);
    CHECK(instance->store().completedCollections() == expected.collections);
    CHECK(instance->store().inlineAllocatedBytes() != 0);
}

namespace
{

/// array.new and array.new_default of a length the guest passes, (length, value) each function's parameters,
/// over an i32 array, a packed i8 one and one of references: what each made, read back.
constexpr auto ArrayNewModule = std::string_view { R"((module
  (type $w (array (mut i32)))
  (type $b (array (mut i8)))
  (type $r (array (mut (ref null $w))))
  ;; 0: array.new $w: the sum of its elements, plus its length.
  (func (param i32 i32) (result i32)
    (local $a (ref $w)) (local $i i32) (local $s i32)
    (local.set $a (array.new $w (local.get 1) (local.get 0)))
    (block $done
      (loop $next
        (br_if $done (i32.ge_u (local.get $i) (array.len (local.get $a))))
        (local.set $s (i32.add (local.get $s) (array.get $w (local.get $a) (local.get $i))))
        (local.set $i (i32.add (local.get $i) (i32.const 1)))
        (br $next)))
    (i32.add (local.get $s) (array.len (local.get $a))))
  ;; 1: array.new $b: its length plus its first and last elements, unsigned.
  (func (param i32 i32) (result i32)
    (local $a (ref $b))
    (local.set $a (array.new $b (local.get 1) (local.get 0)))
    (if (result i32) (i32.eqz (local.get 0))
      (then (i32.const 0))
      (else
        (i32.add (array.len (local.get $a))
          (i32.add (array.get_u $b (local.get $a) (i32.const 0))
                   (array.get_u $b (local.get $a) (i32.sub (local.get 0) (i32.const 1))))))))
  ;; 2: array.new_default $r: its null elements, times 3, plus its length.
  (func (param i32 i32) (result i32)
    (local $a (ref $r)) (local $i i32) (local $s i32)
    (local.set $a (array.new_default $r (local.get 0)))
    (block $done
      (loop $next
        (br_if $done (i32.ge_u (local.get $i) (array.len (local.get $a))))
        (local.set $s (i32.add (local.get $s) (ref.is_null (array.get $r (local.get $a) (local.get $i)))))
        (local.set $i (i32.add (local.get $i) (i32.const 1)))
        (br $next)))
    (i32.add (i32.mul (local.get $s) (i32.const 3)) (array.len (local.get $a))))
  ;; 3: array.new_default $w: the sum of its elements, plus its length.
  (func (param i32 i32) (result i32)
    (local $a (ref $w)) (local $i i32) (local $s i32)
    (local.set $a (array.new_default $w (local.get 0)))
    (block $done
      (loop $next
        (br_if $done (i32.ge_u (local.get $i) (array.len (local.get $a))))
        (local.set $s (i32.add (local.get $s) (array.get $w (local.get $a) (local.get $i))))
        (local.set $i (i32.add (local.get $i) (i32.const 1)))
        (br $next)))
    (i32.add (local.get $s) (array.len (local.get $a))))
  ;; 4: array.new $r of one shared array holding the value: the sum of each element's first, plus its length.
  (func (param i32 i32) (result i32)
    (local $a (ref $r)) (local $i i32) (local $s i32)
    (local.set $a (array.new $r (array.new $w (local.get 1) (i32.const 1)) (local.get 0)))
    (block $done
      (loop $next
        (br_if $done (i32.ge_u (local.get $i) (array.len (local.get $a))))
        (local.set $s (i32.add (local.get $s)
          (array.get $w (ref.as_non_null (array.get $r (local.get $a) (local.get $i))) (i32.const 0))))
        (local.set $i (i32.add (local.get $i) (i32.const 1)))
        (br $next)))
    (i32.add (local.get $s) (array.len (local.get $a)))))
)" };

/// How an ArrayNewModule function's array gets its elements.
enum class ElementSource : uint8_t
{
    Default, ///< array.new_default: the inline window's zero, or a null word per element.
    Value,   ///< array.new: the value, stored by the inline path's loop.
};

/// The longest array.new the inline path fills (the translator's InlineFillElements): a longer one takes the
/// AllocateObject stub, whose fill writes a granule at a time.
constexpr auto InlineFillElements = 64U;

/// The functions of ArrayNewModule, the bytes of one element of the array each makes, and its elements'
/// source.
struct ArrayNewFunction
{
    uint32_t codeIndex = 0;
    uint64_t elementBytes = 0;
    ElementSource source = ElementSource::Default;
};

constexpr auto ArrayNewFunctions = std::to_array<ArrayNewFunction>({
    { .codeIndex = 0, .elementBytes = 4, .source = ElementSource::Value },
    { .codeIndex = 1, .elementBytes = 1, .source = ElementSource::Value },
    { .codeIndex = 2, .elementBytes = 8, .source = ElementSource::Default },
    { .codeIndex = 3, .elementBytes = 4, .source = ElementSource::Default },
    { .codeIndex = 4, .elementBytes = 8, .source = ElementSource::Value },
});

/// Checks that @p function of ArrayNewModule, called three times with @p length and @p value, returns and
/// charges what the reference interpreter does each time. A fresh store's first allocation takes the stub,
/// which sets the heap up, and the window a publish zeroes ahead grows with the zeroed memory allocated
/// before it (InlineAllocationMinimumWindowBytes); the third call's are the ones that may be placed inline.
/// @return The bytes the third compiled call placed inline.
[[nodiscard]] uint64_t inlineBytesOfArrayNew(ArrayNewFunction const& function,
                                             uint32_t length,
                                             uint32_t value)
{
    INFO("function " << function.codeIndex << ", length " << length);
    auto instance = gcInstance(ArrayNewModule);
    auto const arguments = std::array<Value, 2> { I32 { length }, I32 { value } };
    auto const expected =
        isoline::execution::testing::runReference(moduleOf(ArrayNewModule), function.codeIndex, arguments);
    for ([[maybe_unused]] auto const call: std::views::iota(0, 2))
    {
        CHECK(i32Of(instance->call(function.codeIndex, arguments)) == i32Of(expected.outcome));
        CHECK(instance->store().used(isoline::runtime::Limit::Steps) == expected.steps);
    }
    auto const before = instance->store().inlineAllocatedBytes();
    CHECK(i32Of(instance->call(function.codeIndex, arguments)) == i32Of(expected.outcome));
    CHECK(instance->store().used(isoline::runtime::Limit::Steps) == expected.steps);
    return instance->store().inlineAllocatedBytes() - before;
}

} // namespace

TEST_CASE("CompiledGc.inlineArrayNewOfRunTimeLength")
{
    // array.new_default of a length the guest computes, and array.new of one up to InlineFillElements, are
    // placed inline (reserveArray) up to the window, their elements filled by a loop without a poll or, for
    // array.new_default, a reference array's null words stored alone; a longer array.new takes the stub. The
    // result and the steps are the reference's either way (⌈bytes / 64⌉, D5), and the array was placed
    // inline where it may be, once the store's heap is set up.
    skipUnlessRunnable();
    for (auto const& function: ArrayNewFunctions)
        for (auto const length: { 0U, 1U, 5U, 7U, 8U, 63U, 64U, 65U, 1'000U })
        {
            auto const bytes = inlineBytesOfArrayNew(function, length, 0x1'0203U);
            CHECK(bytes % 8 == 0);
            if (function.source == ElementSource::Value && length > InlineFillElements)
            {
                // Only function 4's shared one-element array, if anything, was placed inline.
                CHECK(bytes < 16 + (length * function.elementBytes));
                continue;
            }
            CHECK(bytes != 0);
            CHECK(bytes >= 16 + (length * function.elementBytes));
        }
}

TEST_CASE("CompiledGc.arrayPastOneGranuleTakesTheStub")
{
    // An array past one granule of elements (BulkPollBytes / its element's bytes), whose reference allocation
    // polls at PollSite::BulkGranule, never fits the inline window: it takes the AllocateObject stub, and its
    // steps are the reference's; so does an array of exactly one granule, whose header takes it past the
    // window.
    skipUnlessRunnable();
    for (auto const& function: ArrayNewFunctions)
    {
        auto const granule = static_cast<uint32_t>(isoline::runtime::BulkPollBytes / function.elementBytes);
        for (auto const length: { granule, granule + 1 })
        {
            auto const bytes = inlineBytesOfArrayNew(function, length, 3);
            // Function 4's inner one-element array is inline; its outer array of references is not.
            CHECK(bytes == (function.codeIndex == 4 ? 24U : 0U));
        }
    }
}

namespace
{

/// array.copy of a numeric or packed array (i8, i16, i64): (length, destination offset, source offset, count,
/// within one array) each function's parameters. The source's elements are 7i + 1; the result is a hash of
/// the destination's after the copy, or the copy's trap. Function 3 copies from a null where its parameter is
/// 0, else into one.
constexpr auto ArrayCopyModule = std::string_view { R"((module
  (type $b (array (mut i8)))
  (type $h (array (mut i16)))
  (type $q (array (mut i64)))
  (func (param $len i32) (param $d i32) (param $s i32) (param $n i32) (param $same i32) (result i32)
    (local $src (ref $b)) (local $dst (ref $b)) (local $i i32) (local $hash i32)
    (local.set $src (array.new_default $b (local.get $len)))
    (block $done (loop $fill
      (br_if $done (i32.ge_u (local.get $i) (local.get $len)))
      (array.set $b (local.get $src) (local.get $i) (i32.add (i32.mul (local.get $i) (i32.const 7)) (i32.const 1)))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br $fill)))
    (local.set $dst (if (result (ref $b)) (local.get $same)
      (then (local.get $src)) (else (array.new_default $b (local.get $len)))))
    (array.copy $b $b (local.get $dst) (local.get $d) (local.get $src) (local.get $s) (local.get $n))
    (local.set $i (i32.const 0))
    (block $done (loop $hash
      (br_if $done (i32.ge_u (local.get $i) (local.get $len)))
      (local.set $hash (i32.add (i32.mul (local.get $hash) (i32.const 31))
                                (array.get_u $b (local.get $dst) (local.get $i))))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br $hash)))
    (local.get $hash))
  (func (param $len i32) (param $d i32) (param $s i32) (param $n i32) (param $same i32) (result i32)
    (local $src (ref $h)) (local $dst (ref $h)) (local $i i32) (local $hash i32)
    (local.set $src (array.new_default $h (local.get $len)))
    (block $done (loop $fill
      (br_if $done (i32.ge_u (local.get $i) (local.get $len)))
      (array.set $h (local.get $src) (local.get $i) (i32.add (i32.mul (local.get $i) (i32.const 7)) (i32.const 1)))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br $fill)))
    (local.set $dst (if (result (ref $h)) (local.get $same)
      (then (local.get $src)) (else (array.new_default $h (local.get $len)))))
    (array.copy $h $h (local.get $dst) (local.get $d) (local.get $src) (local.get $s) (local.get $n))
    (local.set $i (i32.const 0))
    (block $done (loop $hash
      (br_if $done (i32.ge_u (local.get $i) (local.get $len)))
      (local.set $hash (i32.add (i32.mul (local.get $hash) (i32.const 31))
                                (array.get_u $h (local.get $dst) (local.get $i))))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br $hash)))
    (local.get $hash))
  (func (param $len i32) (param $d i32) (param $s i32) (param $n i32) (param $same i32) (result i32)
    (local $src (ref $q)) (local $dst (ref $q)) (local $i i32) (local $hash i32)
    (local.set $src (array.new_default $q (local.get $len)))
    (block $done (loop $fill
      (br_if $done (i32.ge_u (local.get $i) (local.get $len)))
      (array.set $q (local.get $src) (local.get $i)
        (i64.add (i64.mul (i64.extend_i32_u (local.get $i)) (i64.const 0x100000007)) (i64.const 1)))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br $fill)))
    (local.set $dst (if (result (ref $q)) (local.get $same)
      (then (local.get $src)) (else (array.new_default $q (local.get $len)))))
    (array.copy $q $q (local.get $dst) (local.get $d) (local.get $src) (local.get $s) (local.get $n))
    (local.set $i (i32.const 0))
    (block $done (loop $hash
      (br_if $done (i32.ge_u (local.get $i) (local.get $len)))
      (local.set $hash (i32.add (i32.mul (local.get $hash) (i32.const 31))
        (i32.wrap_i64 (i64.rotl (array.get $q (local.get $dst) (local.get $i)) (i64.extend_i32_u (local.get $i))))))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br $hash)))
    (local.get $hash))
  (func (param i32) (result i32)
    (local $a (ref null $h))
    (local.set $a (array.new_default $h (i32.const 4)))
    (if (local.get 0)
      (then (array.copy $h $h (ref.null $h) (i32.const 0) (local.get $a) (i32.const 0) (i32.const 1)))
      (else (array.copy $h $h (local.get $a) (i32.const 0) (ref.null $h) (i32.const 0) (i32.const 1))))
    (i32.const 1))
))" };

/// One copy of ArrayCopyModule's: its parameters.
struct ArrayCopyCase
{
    uint32_t length;      ///< Both arrays' length.
    uint32_t destination; ///< The destination offset.
    uint32_t source;      ///< The source offset.
    uint32_t count;       ///< The elements copied.
    uint32_t same;        ///< 1 for a copy within one array.
};

/// The copies: within one granule, overlapping either way, empty, out of bounds (a sum that would wrap
/// 32 bits among them), and past one granule of i8 and i16 elements, which take the stub.
constexpr auto ArrayCopyCases = std::to_array<ArrayCopyCase>({
    { 10, 0, 0, 10, 0 },
    { 10, 2, 0, 5, 1 },
    { 10, 0, 2, 5, 1 },
    { 10, 3, 3, 4, 1 },
    { 10, 5, 5, 0, 0 },
    { 10, 0, 0, 0, 1 },
    { 10, 9, 0, 1, 0 },
    { 10, 8, 0, 3, 0 },
    { 10, 0, 8, 3, 0 },
    { 10, 11, 0, 0, 0 },
    { 10, 0xFFFF'FFFFU, 0, 1, 0 },
    { 10, 0, 1, 0xFFFF'FFFFU, 0 },
    { 70'000, 0, 0, 70'000, 0 },
    { 70'000, 1, 0, 65'536, 1 },
    { 70'000, 0, 1, 32'768, 1 },
    { 70'000, 7, 3, 32'769, 1 },
    { 70'000, 100, 0, 8'192, 0 },
});

} // namespace

TEST_CASE("CompiledGc.inlineArrayCopyMatchesTheReference")
{
    // array.copy of numeric and packed elements copies inline where both ranges fit and it takes one granule
    // (copyArrayInline), charging the granule's poll's step as the stub does, and through the BulkArray stub
    // otherwise: each copy's result, or its trap, and its steps are the reference's, overlap in either
    // direction included.
    skipUnlessRunnable();
    auto const module = moduleOf(ArrayCopyModule);
    for (auto const codeIndex: { 0U, 1U, 2U })
        for (auto const& copy: ArrayCopyCases)
        {
            INFO("function " << codeIndex << ": length " << copy.length << ", " << copy.destination << " <- "
                             << copy.source << " x " << copy.count << (copy.same != 0 ? " within one" : ""));
            auto const arguments = std::array<Value, 5> { I32 { copy.length },
                                                          I32 { copy.destination },
                                                          I32 { copy.source },
                                                          I32 { copy.count },
                                                          I32 { copy.same } };
            auto instance = gcInstance(ArrayCopyModule);
            auto const expected = isoline::execution::testing::runReference(module, codeIndex, arguments);
            CHECK(i32Of(instance->call(codeIndex, arguments)) == i32Of(expected.outcome));
            CHECK(instance->store().used(isoline::runtime::Limit::Steps) == expected.steps);
        }
    // A null destination or source traps before anything is checked or polled.
    for (auto const which: { 0U, 1U })
    {
        auto instance = gcInstance(ArrayCopyModule);
        auto const arguments = std::array<Value, 1> { I32 { which } };
        auto const expected = isoline::execution::testing::runReference(module, 3, arguments);
        CHECK(i32Of(expected.outcome) == std::unexpected { TrapCode::NullArrayReference });
        CHECK(i32Of(instance->call(3, arguments)) == i32Of(expected.outcome));
        CHECK(instance->store().used(isoline::runtime::Limit::Steps) == expected.steps);
    }
}

TEST_CASE("CompiledGc.inlineArrayCopyMeetsTheStepLimit")
{
    // Every step budget short of the call's: one runs out at the copy's granule poll, where the inline copy
    // finds no step in the countdown and takes the stub, which meets the limit where the reference does.
    skipUnlessRunnable();
    auto const module = moduleOf(ArrayCopyModule);
    auto const arguments = std::array<Value, 5> { I32 { 3 }, I32 { 1 }, I32 { 0 }, I32 { 2 }, I32 { 1 } };
    auto const unlimited = isoline::execution::testing::runReference(module, 1, arguments);
    REQUIRE(unlimited.outcome.has_value());
    for (auto const limit: std::views::iota(uint64_t { 1 }, unlimited.steps + 1))
    {
        INFO("limit " << limit);
        auto limited = gcOptions();
        auto reference = InstanceOptions {};
        for (auto* options: { &limited, &reference })
            options->limits.maxSteps = limit;
        auto instance = gcInstance(ArrayCopyModule, limited);
        auto const expected = isoline::execution::testing::runReference(module, 1, arguments, reference);
        CHECK(i32Of(instance->call(1, arguments)) == i32Of(expected.outcome));
        CHECK(instance->store().used(isoline::runtime::Limit::Steps) == expected.steps);
    }
}

namespace
{

/// A loop that makes PairsPerIteration structs and arrays into two locals a turn, each kept by the local
/// until the next one replaces it: many short-lived references, two alive at a time, as P20b's campaign
/// generated them. Its frame costs the few stack values of its locals and operands.
constexpr auto PairsPerIteration = 32;

/// ShortLivedModule's text: function 0 takes the iterations, and returns the sum of the structs' fields.
[[nodiscard]] std::string shortLivedModule()
{
    auto text = std::string { R"((module
      (type $s (struct (field (mut i32)) (field (mut (ref null $s)))))
      (type $a (array (mut i64)))
      (func (param i32) (result i32)
        (local $sum i32) (local $s (ref null $s)) (local $a (ref null $a))
        (loop $again
)" };
    for (auto const index: std::views::iota(0, PairsPerIteration))
        text += std::format(
            "          (local.set $s (struct.new $s (i32.const {}) (ref.null $s)))\n"
            "          (local.set $a (array.new_default $a (i32.const 8)))\n"
            "          (local.set $sum (i32.add (local.get $sum) (struct.get $s 0 (local.get $s))))\n",
            index);
    text += R"(          (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
        (i32.add (local.get $sum) (array.len (local.get $a)))))
    )";
    return text;
}

} // namespace

TEST_CASE("CompiledGc.shortLivedReferencesKeepTheFrameRule")
{
    // Each struct.new and array.new_default into a local is a root of its own, listed by the allocations
    // after it until the local is written again. A root's cell is its own from its definition to its last
    // listing, so the roots share a few cells, and the frame stays within its frame rule, which a cell per
    // root for the whole function passed (FrameTooLarge for a module the reference runs: P20b's campaign,
    // runs 50595154425 to 50595176825), on every target in either mode.
    auto const module = moduleOf(shortLivedModule());
    for (auto const& row: isoline::compiler::machine::ArchitectureTable)
        for (auto const mode:
             { isoline::runtime::ExecutionMode::Deterministic, isoline::runtime::ExecutionMode::Production })
        {
            INFO("architecture " << static_cast<int>(row.architecture) << " in mode "
                                 << static_cast<int>(mode));
            auto config = isoline::execution::testing::configFor(row.architecture, mode, {});
            config.features = isoline::compiler::compiledFeatures().with(Feature::GarbageCollection);
            auto const compiled = isoline::execution::testing::compileModule(
                *module,
                config,
                nullptr,
                nullptr,
                {},
                isoline::compiler::moduleFeatures(row.architecture).with(Feature::GarbageCollection));
            if (!compiled)
                UNSCOPED_INFO("refused: " << isoline::compiler::describe(compiled.error()));
            CHECK(compiled.has_value());
        }
    // And on this host the code returns what the reference returns, in its steps and collections: every
    // root its cell held at every allocation that collected, the dead ones the abstract stack keeps too.
    skipUnlessRunnable();
    auto instance = gcInstance(shortLivedModule());
    auto const arguments = std::array<Value, 1> { I32 { 2'000 } };
    auto const expected = isoline::execution::testing::runReference(module, 0, arguments);
    CHECK(i32Of(instance->call(0, arguments)) == i32Of(expected.outcome));
    CHECK(instance->store().used(isoline::runtime::Limit::Steps) == expected.steps);
    CHECK(instance->store().completedCollections() != 0);
    CHECK(instance->store().completedCollections() == expected.collections);
}
