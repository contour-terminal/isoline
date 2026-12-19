// SPDX-License-Identifier: Apache-2.0
// x86-64's lowering of garbage collection (P20b Task 23): its selection rows, read (X86_64Gc), and the code
// they make, run against the reference interpreter (CompiledGc). Garbage collection stays out of
// compiledFeatures() until Task 26, so both compile through a target that lowers it ahead of
// CompilerFeatureTable (SelectionOptions::lowered, InstanceOptions::lowered; compiledFeaturesFor()).

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::Feature;
using isoline::compiler::SpectreGuard;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::x86_64::SelectionRowId;
using isoline::compiler::x86_64::SelectionTable;
using isoline::compiler::x86_64::testing::namesOf;
using isoline::compiler::x86_64::testing::SelectionOptions;
using isoline::compiler::x86_64::testing::selectOf;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::InstanceOptions;
using isoline::runtime::I32;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

/// Every garbage-collection row: what X86_64Gc.everySelectionRowExercised holds each to a hit.
constexpr auto GcRows = std::to_array<SelectionRowId>({
    SelectionRowId::HeapBase,
    SelectionRowId::AllocateStruct,
    SelectionRowId::AllocateArray,
    SelectionRowId::LoadField,
    SelectionRowId::StoreField,
    SelectionRowId::WriteBarrier,
    SelectionRowId::ArrayLength,
    SelectionRowId::CheckArrayIndex,
    SelectionRowId::TestCast,
    SelectionRowId::BulkArray,
    SelectionRowId::RefEq,
    SelectionRowId::RefI31,
    SelectionRowId::I31Get,
    SelectionRowId::ConvertView,
});

/// A module whose functions use every GC instruction, each taking an i32 and returning one: what the rows
/// are selected from and the compiled code is run against the reference interpreter by.
constexpr auto GcModule = std::string_view { R"((module
  (type $s (sub (struct (field (mut i32)) (field (mut (ref null $s))))))
  (type $t (sub $s (struct (field (mut i32)) (field (mut (ref null $s))) (field i64))))
  (type $a (array (mut i32)))
  (type $w (array (mut i16)))
  (type $fa (array (mut funcref)))
  (type $f (func (result i32)))
  (data $d "\01\00\00\00\02\00\00\00\03\00\00\00")
  (elem $e func $f0)
  (func $f0 (type $f) (i32.const 7))
  (func (param i32) (result i32)
    (local $x (ref null $s))
    (local.set $x (struct.new $s (local.get 0) (ref.null $s)))
    (struct.set $s 1 (local.get $x) (local.get $x))
    (struct.set $s 0 (local.get $x) (i32.add (local.get 0) (i32.const 1)))
    (i32.add (struct.get $s 0 (local.get $x))
             (struct.get $s 0 (struct.get $s 1 (local.get $x)))))
  (func (param i32) (result i32)
    (local $y (ref null $a))
    (local $p (ref null $w))
    (local.set $y (array.new $a (local.get 0) (i32.const 3)))
    (array.set $a (local.get $y) (i32.const 0) (i32.const 5))
    (drop (array.new_default $a (i32.const 2)))
    (local.set $p (array.new_fixed $w 2 (i32.const -1) (i32.const 2)))
    (drop (array.new_data $a $d (i32.const 0) (i32.const 2)))
    (array.fill $a (local.get $y) (i32.const 1) (i32.const 9) (i32.const 1))
    (array.copy $a $a (local.get $y) (i32.const 2) (local.get $y) (i32.const 0) (i32.const 1))
    (array.init_data $a $d (local.get $y) (i32.const 0) (i32.const 8) (i32.const 1))
    (i32.add (i32.add (i32.add (array.get $a (local.get $y) (i32.const 0))
                               (i32.mul (array.get $a (local.get $y) (i32.const 1)) (i32.const 10)))
                      (i32.mul (array.get $a (local.get $y) (i32.const 2)) (i32.const 100)))
             (i32.add (array.len (local.get $y)) (array.get_s $w (local.get $p) (i32.const 0)))))
  (func (param i32) (result i32)
    (local $o anyref)
    (local.set $o (if (result anyref) (local.get 0)
                    (then (struct.new $t (i32.const 1) (ref.null $s) (i64.const 2)))
                    (else (ref.i31 (i32.const 5)))))
    (i32.add
      (i32.add (ref.test (ref $s) (local.get $o))
               (i32.shl (ref.test (ref null eq) (local.get $o)) (i32.const 1)))
      (i32.add (i32.shl (ref.test (ref $a) (local.get $o)) (i32.const 2))
               (i32.add (i32.shl (ref.test (ref $f) (ref.func $f0)) (i32.const 3))
                        (i32.shl (ref.test (ref i31) (local.get $o)) (i32.const 4))))))
  (func (param i32) (result i32)
    (local $i (ref i31))
    (local.set $i (ref.i31 (local.get 0)))
    (i32.add (i31.get_s (local.get $i))
             (i32.add (i31.get_u (local.get $i))
                      (ref.eq (local.get $i)
                              (ref.cast (ref eq) (any.convert_extern (extern.convert_any (local.get $i))))))))
  (func (param i32) (result i32)
    (local $z (ref null $fa))
    (local.set $z (array.new_elem $fa $e (i32.const 0) (i32.const 1)))
    (array.init_elem $fa $e (local.get $z) (i32.const 0) (i32.const 0) (i32.const 1))
    (i32.add (array.len (local.get $z)) (local.get 0)))
  (func (param i32) (result i32)
    (struct.get $s 0
      (block $l (result (ref $s))
        (drop (br_on_cast $l anyref (ref $s) (struct.new $s (local.get 0) (ref.null $s))))
        (unreachable)))))
)" };

/// The code indices of GcModule's functions under test, past $f0.
constexpr auto GcFunctions = std::to_array<uint32_t>({ 1, 2, 3, 4, 5, 6 });

/// The features the GC tests compile with: the compiled ones and garbage collection.
[[nodiscard]] isoline::FeatureSet withGarbageCollection()
{
    return isoline::compiler::compiledFeatures().with(Feature::GarbageCollection);
}

/// Selection options of function @p codeIndex under @p spectre, garbage collection lowered and translated.
[[nodiscard]] SelectionOptions gcSelection(uint32_t codeIndex, SpectreGuard spectre = SpectreGuard::Enabled)
{
    auto options = SelectionOptions {};
    options.spectre = spectre;
    options.translation.codeIndex = codeIndex;
    options.translation.features = isoline::compiler::translatedFeatures().with(Feature::GarbageCollection);
    options.lowered = isoline::compiler::moduleFeatures(isoline::compiler::machine::Architecture::X64)
                          .with(Feature::GarbageCollection);
    return options;
}

/// The module of WebAssembly text @p wat, encoded (it must compile).
[[nodiscard]] std::vector<std::byte> bytesOf(std::string_view wat)
{
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// A compile of this host's backend in Deterministic mode with garbage collection.
[[nodiscard]] isoline::compiler::CompileConfig gcConfig()
{
    auto config = isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Deterministic, {});
    config.features = withGarbageCollection();
    return config;
}

/// An instance's options whose target lowers garbage collection ahead of CompilerFeatureTable.
[[nodiscard]] InstanceOptions gcOptions()
{
    auto options = InstanceOptions {};
    options.lowered = isoline::compiler::moduleFeatures(isoline::compiler::machine::Architecture::X64)
                          .with(Feature::GarbageCollection);
    return options;
}

/// Whether this host runs the x86-64 code the executed cases compile.
[[nodiscard]] bool runsX64()
{
    return isoline::execution::testing::hostRuns(isoline::compiler::machine::Architecture::X64);
}

/// @p wat compiled with garbage collection and instantiated (Require).
[[nodiscard]] std::unique_ptr<CompiledInstance> gcInstance(
    std::string_view wat,
    InstanceOptions options = gcOptions(),
    isoline::execution::testing::IrRewrite rewrite = {})
{
    auto created = CompiledInstance::create(
        isoline::execution::testing::moduleOf(wat), gcConfig(), std::move(options), std::move(rewrite));
    if (!created)
        UNSCOPED_INFO("refused: " << isoline::compiler::describe(created.error()));
    REQUIRE(created.has_value());
    return std::move(*created);
}

/// The one i32 a call of @p codeIndex returned, or its trap.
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

TEST_CASE("X86_64Gc.everySelectionRowExercised")
{
    // Every GC row is selected by one of GcModule's functions, each of which allocates and encodes too.
    auto const bytes = bytesOf(GcModule);
    auto hits = std::vector<uint64_t>(GcRows.size(), 0);
    for (auto const codeIndex: GcFunctions)
    {
        INFO("function " << codeIndex);
        auto const selected = selectOf(bytes, gcSelection(codeIndex));
        CHECK_FALSE(isoline::compiler::x86_64::testing::encodedOf(*selected).empty());
        for (auto const [position, row]: core::views::enumerate(GcRows))
            hits[static_cast<std::size_t>(position)] += selected->statistics.hitsOf(row);
    }
    for (auto const [position, row]: core::views::enumerate(GcRows))
    {
        INFO("row never selected: " << SelectionTable[static_cast<std::size_t>(row)].name);
        CHECK(hits[static_cast<std::size_t>(position)] != 0);
    }
}

TEST_CASE("X86_64Gc.encodingsMatchLlvmMc")
{
    // The GC lowering adds no encoding: every instruction it selects is a row of Encodings.def, which
    // scripts/check-encodings.py holds to llvm-mc's bytes (EncodingSamples). Each function's machine code
    // names only such rows, and encodes.
    auto const bytes = bytesOf(GcModule);
    for (auto const codeIndex: GcFunctions)
    {
        INFO("function " << codeIndex);
        auto const selected = selectOf(bytes, gcSelection(codeIndex));
        auto const& function = *selected->function;
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const instruction: function.instructions(isoline::compiler::machine::BlockId { block }))
            {
                auto const opcode = function.instruction(instruction).opcode;
                INFO("opcode " << opcode);
                CHECK((isoline::compiler::x86_64::mnemonicOf(opcode).has_value()
                       || isoline::compiler::x86_64::pseudoOf(opcode).has_value()));
            }
        CHECK_FALSE(isoline::compiler::x86_64::testing::encodedOf(*selected).empty());
    }
}

TEST_CASE("CompiledGc.arrayIndexClampedUnderSpectre")
{
    // array.get's index is compared with the length, trapped on past it, and then, under
    // SpectreGuard::Enabled alone, replaced by 0 with a cmov of the function's 0 before it forms the
    // element's address (D12): a misspeculated index reads the first element, never past the array.
    constexpr auto Wat = std::string_view { R"((module
      (type $a (array (mut i32)))
      (func (param (ref $a) i32) (result i32) (array.get $a (local.get 0) (local.get 1))))
    )" };
    auto const bytes = bytesOf(Wat);
    auto const enabled = namesOf(*selectOf(bytes, gcSelection(0, SpectreGuard::Enabled))->function);
    auto const disabled = namesOf(*selectOf(bytes, gcSelection(0, SpectreGuard::Disabled))->function);
    INFO(isoline::compiler::x86_64::testing::joined(enabled)
         << "\n"
         << isoline::compiler::x86_64::testing::joined(disabled));
    auto const clamped = std::vector<std::string_view> { "Cmp32RR", "trap-if", "Cmovcc64RM" };
    CHECK(isoline::compiler::x86_64::testing::findRun(enabled, clamped).has_value());
    CHECK_FALSE(std::ranges::contains(disabled, std::string_view { "Cmovcc64RM" }));
}

TEST_CASE("CompiledGc.matchesTheReference")
{
    // Every function of GcModule, compiled with garbage collection, returns what the reference interpreter
    // returns for the same argument.
    if (!runsX64())
        SKIP("this host does not run x86-64 code");
    auto const module = isoline::execution::testing::moduleOf(GcModule);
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
    if (!runsX64())
        SKIP("this host does not run x86-64 code");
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
    if (!runsX64())
        SKIP("this host does not run x86-64 code");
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
    if (!runsX64())
        SKIP("this host does not run x86-64 code");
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
    if (!runsX64())
        SKIP("this host does not run x86-64 code");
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
    if (!runsX64())
        SKIP("this host does not run x86-64 code");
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
    if (!runsX64())
        SKIP("this host does not run x86-64 code");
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
