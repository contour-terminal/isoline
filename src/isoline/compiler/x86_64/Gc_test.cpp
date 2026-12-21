// SPDX-License-Identifier: Apache-2.0
// x86-64's lowering of garbage collection (P20b Task 23): its selection rows, read (X86_64Gc), and its
// array index clamp (CompiledGc.arrayIndexClampedUnderSpectre); the code they make runs against the reference
// interpreter in execution/CompiledGc_test.cpp, on this host's backend. Garbage collection was out of
// compiledFeatures() until Task 26, so selection lowers it through SelectionOptions::lowered, which now names
// what CompilerFeatureTable does.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/testing/GcModule.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::Feature;
using isoline::compiler::SpectreGuard;
using isoline::compiler::testing::GcFunctions;
using isoline::compiler::testing::GcModule;
using isoline::compiler::x86_64::SelectionRowId;
using isoline::compiler::x86_64::SelectionTable;
using isoline::compiler::x86_64::testing::namesOf;
using isoline::compiler::x86_64::testing::SelectionOptions;
using isoline::compiler::x86_64::testing::selectOf;

namespace
{

/// Every garbage-collection row: what X86_64Gc.everySelectionRowExercised holds each to a hit.
constexpr auto GcRows = std::to_array<SelectionRowId>({
    SelectionRowId::HeapBase,
    SelectionRowId::AllocateStruct,
    SelectionRowId::AllocateArray,
    SelectionRowId::ReserveObject,
    SelectionRowId::ReserveArray,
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

TEST_CASE("X86_64Gc.arrayCheckedOnceAheadOfALoop")
{
    // An array whose length is read ahead of a loop free of collection sites is checked there only: the
    // loop's heapBase is the one before it (ShareHeapBases) and its blocks start from their dominator's
    // checks, so the loop forms no offset of its own and checks no header, only each index against the
    // length and each element's end against the bound (D12). A call in the loop, a collection site, keeps
    // the loop's own heapBase and check.
    constexpr auto Wat = std::string_view { R"((module
      (type $a (array (mut i32)))
      (func $f)
      (func (param (ref $a)) (result i32)
        (local $i i32) (local $s i32) (local $n i32)
        (local.set $n (array.len (local.get 0)))
        (block $done (loop $next
          (br_if $done (i32.ge_u (local.get $i) (local.get $n)))
          (local.set $s (i32.add (local.get $s) (array.get $a (local.get 0) (local.get $i))))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $next)))
        (local.get $s))
      (func (param (ref $a)) (result i32)
        (local $i i32) (local $s i32) (local $n i32)
        (local.set $n (array.len (local.get 0)))
        (block $done (loop $next
          (br_if $done (i32.ge_u (local.get $i) (local.get $n)))
          (call $f)
          (local.set $s (i32.add (local.get $s) (array.get $a (local.get 0) (local.get $i))))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $next)))
        (local.get $s)))
    )" };
    for (auto const& [codeIndex, offsets, boundChecks]: { std::tuple { 1U, 1, 2 }, std::tuple { 2U, 2, 3 } })
    {
        auto options = gcSelection(codeIndex);
        options.optimization = isoline::compiler::x86_64::testing::Optimization::Passes;
        auto const names = namesOf(*selectOf(bytesOf(Wat), options)->function);
        INFO("function " << codeIndex << ": " << isoline::compiler::x86_64::testing::joined(names));
        CHECK(std::ranges::count(names, std::string_view { "Shr64RI8" }) == offsets);
        CHECK(std::ranges::count(names, std::string_view { "Cmp64RR" }) == boundChecks);
    }
}

TEST_CASE("X86_64Gc.arrayCheckedOncePerBlock")
{
    // Two array.get and an array.len of one array in one block check its header against the heap's bound
    // and load its length once: its offset is formed once (one shr of its Ref word), each index still
    // checked against the length and each element's end against the bound (D12).
    constexpr auto Wat = std::string_view { R"((module
      (type $a (array (mut i32)))
      (func (param (ref $a) i32 i32) (result i32)
        (i32.add (i32.add (array.get $a (local.get 0) (local.get 1)) (array.get $a (local.get 0) (local.get 2)))
                 (array.len (local.get 0)))))
    )" };
    auto const names = namesOf(*selectOf(bytesOf(Wat), gcSelection(0))->function);
    INFO(isoline::compiler::x86_64::testing::joined(names));
    CHECK(std::ranges::count(names, std::string_view { "Shr64RI8" }) == 1);
    CHECK(std::ranges::count(names, std::string_view { "Cmp32RR" }) == 2);
    // The header's reach and each element's end: three bound checks.
    CHECK(std::ranges::count(names, std::string_view { "Cmp64RR" }) == 3);
}
