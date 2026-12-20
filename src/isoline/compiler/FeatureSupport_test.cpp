// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/validate/ValidatedModule.hpp>
#include <isoline/validate/Validator.hpp>

using isoline::Feature;
using isoline::FeatureCount;
using isoline::FeatureSet;
using isoline::binary::concreteRef;
using isoline::binary::FuncType;
using isoline::binary::GlobalType;
using isoline::binary::Limits;
using isoline::binary::Mutability;
using isoline::binary::Nullable;
using isoline::binary::Opcode;
using isoline::binary::TableType;
using isoline::binary::testing::encodeValueType;
using isoline::binary::testing::ModuleBuilder;
using isoline::compiler::checkModule;
using isoline::compiler::checkModuleWithin;
using isoline::compiler::checkOpcode;
using isoline::compiler::checkValueType;
using isoline::compiler::compiledFeatures;
using isoline::compiler::compiledFeaturesOf;
using isoline::compiler::compiledPartOf;
using isoline::compiler::CompileError;
using isoline::compiler::CompileErrorCode;
using isoline::compiler::CompilerFeatureRow;
using isoline::compiler::CompilerFeatureTable;
using isoline::compiler::CompilerSupport;
using isoline::compiler::EveryTarget;
using isoline::compiler::moduleFeatures;
using isoline::compiler::moduleFeaturesOf;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::ArchitectureSet;
using isoline::compiler::machine::ArchitectureTable;
using isoline::validate::ValidatedModule;

namespace
{

/// The features P21b compiles: threads.
constexpr auto P21bFeatures = FeatureSet::none().with(Feature::Threads);

/// The features P20b compiles: garbage collection, flipped to Compiled by its Task 26.
constexpr auto P20bFeatures = FeatureSet::none().with(Feature::GarbageCollection);

/// The features P5b compiles and offers, each flipped to Compiled by its sub-phase's gate task (Decision D2):
/// exception handling, by Task 17 (P5b-b); SIMD and relaxed SIMD, by Task 28 (P5b-c).
constexpr auto P5bFeatures =
    FeatureSet::none().with(Feature::ExceptionHandling).with(Feature::Simd).with(Feature::RelaxedSimd);

/// The features the compiler defers: none (P5's to P5b all compile now, and garbage collection since P20b).
constexpr auto DeferredFeatures = FeatureSet::none();

/// The features P5b translates but no target lowers yet (Task 5's ruling, CompilerSupport::Intermediate):
/// none since P5b Task 26 staged relaxed SIMD on arm64 (exception handling left the set when P5b Tasks 14 and
/// 15 staged it, tail calls with Task 7, SIMD when Task 25 staged it on arm64).
constexpr auto IntermediateFeatures = FeatureSet::none();

/// The features P5b-a compiles, flipped to Compiled together by its gate, Task 9 (Decision D2): typed
/// function references, wide arithmetic and tail calls (return_call_ref needs the first and the last, and the
/// flip carries the gate).
constexpr auto P5bAFeatures = FeatureSet::none()
                                  .with(Feature::TypedFunctionReferences)
                                  .with(Feature::WideArithmetic)
                                  .with(Feature::TailCall);

/// The features compiled but not yet offered (Decision D2): none since P5b Task 28 flipped SIMD and relaxed
/// SIMD, the last staged rows.
constexpr auto StagedFeatures = FeatureSet::none();

/// (ref null 0): a nullable reference to the module's first type.
constexpr auto RefNullType0 = concreteRef(0, Nullable::Yes);

Limits atLeast(uint64_t min)
{
    return Limits { .min = min, .max = std::nullopt };
}

/// @p builder's module, decoded and validated with every feature; fails the test unless it is valid.
std::shared_ptr<ValidatedModule const> validated(ModuleBuilder const& builder)
{
    auto module = ValidatedModule::load(builder.build(), FeatureSet::all(), isoline::binary::DecodeLimits {});
    REQUIRE(module.has_value());
    return std::move(*module);
}

/// @p builder's module, as validated() but admitting the proposals no engine runs yet
/// (validate::UnrunnableProposals): what checkModule() must still refuse.
std::shared_ptr<ValidatedModule const> validatedUnrunnable(ModuleBuilder const& builder)
{
    auto module = ValidatedModule::load(builder.build(),
                                        FeatureSet::all(),
                                        isoline::binary::DecodeLimits {},
                                        isoline::validate::BodyOrder::InSectionOrder,
                                        FeatureSet::none());
    REQUIRE(module.has_value());
    return std::move(*module);
}

/// The refusal of @p feature's use in @p function.
CompileError unsupported(Feature feature, std::optional<uint32_t> function)
{
    return CompileError { .code = CompileErrorCode::UnsupportedFeature,
                          .feature = feature,
                          .function = function };
}

/// Appends @p tail to @p bytes.
std::vector<uint8_t> concat(std::vector<uint8_t> bytes, std::vector<uint8_t> const& tail)
{
    bytes.insert(bytes.end(), tail.begin(), tail.end());
    return bytes;
}

/// checkModule() of @p module for every target, which today's table answers alike: no row is staged for one
/// target alone. Fails the test when two targets answer differently.
std::expected<void, CompileError> checkOnEveryTarget(ValidatedModule const& module)
{
    auto const first = checkModule(module, ArchitectureTable.front().architecture);
    for (auto const& row: ArchitectureTable)
        REQUIRE(checkModule(module, row.architecture) == first);
    return first;
}

/// checkModuleWithin() of @p module against every feature the targets compile but exception handling:
/// what a walk of a type position that only exception handling reaches refuses, now that both targets compile
/// the feature (P5b Tasks 14 and 15).
std::expected<void, CompileError> checkWithoutExceptions(ValidatedModule const& module)
{
    return isoline::compiler::checkModuleWithin(module, moduleFeatures().without(Feature::ExceptionHandling));
}

/// checkModuleWithin() of @p module against every feature the targets compile but SIMD and relaxed SIMD: what
/// a walk of a SIMD position refuses, now that both targets compile SIMD (P5b Task 28).
std::expected<void, CompileError> checkWithoutSimd(ValidatedModule const& module)
{
    return isoline::compiler::checkModuleWithin(
        module, moduleFeatures().without(Feature::Simd).without(Feature::RelaxedSimd));
}

/// CompilerFeatureTable as it would be with @p feature's row Staged and lowered by @p lowered alone.
std::array<CompilerFeatureRow, FeatureCount> stagedOn(Feature feature, ArchitectureSet lowered)
{
    auto table = CompilerFeatureTable;
    auto& row = table[static_cast<std::size_t>(feature)];
    row.support = CompilerSupport::Staged;
    row.lowered = lowered;
    return table;
}

} // namespace

TEST_CASE("FeatureSupport.tableIsComplete")
{
    REQUIRE(CompilerFeatureTable.size() == FeatureCount);
    auto deferred = FeatureSet::none();
    auto intermediate = FeatureSet::none();
    auto staged = FeatureSet::none();
    auto compiled = FeatureSet::none();
    for (auto const index: std::views::iota(std::size_t { 0 }, FeatureCount))
    {
        auto const& row = CompilerFeatureTable[index];
        INFO("row " << index << ": " << isoline::featureRow(row.feature).name);
        CHECK(static_cast<std::size_t>(row.feature) == index);
        switch (row.support)
        {
            case CompilerSupport::Deferred:
                deferred = deferred.with(row.feature);
                CHECK(row.plan == "P5b");
                CHECK(row.lowered == isoline::compiler::NoTarget);
                break;
            case CompilerSupport::Intermediate:
                intermediate = intermediate.with(row.feature);
                CHECK(row.plan == "P5b");
                CHECK(row.lowered == isoline::compiler::NoTarget);
                break;
            case CompilerSupport::Staged:
                staged = staged.with(row.feature);
                CHECK(row.plan == "P5b");
                // A staged row is lowered by both targets before its flip, as SIMD's were from P5b Task 23.
                CHECK(row.lowered == EveryTarget);
                break;
            case CompilerSupport::Compiled:
                compiled = compiled.with(row.feature);
                CHECK(row.plan
                      == (P21bFeatures.has(row.feature)                                   ? "P21b"
                          : P20bFeatures.has(row.feature)                                 ? "P20b"
                          : P5bFeatures.has(row.feature) || P5bAFeatures.has(row.feature) ? "P5b"
                                                                                          : "P5"));
                CHECK(row.lowered == EveryTarget);
                break;
        }
    }
    CHECK(deferred == DeferredFeatures);
    CHECK(intermediate == IntermediateFeatures);
    CHECK(staged == StagedFeatures);
    CHECK(compiled.includes(P5bFeatures));
    // checkModule() refuses what no target lowers yet, Intermediate as Deferred, on every target alike.
    for (auto const& target: ArchitectureTable)
    {
        for (auto const& row: CompilerFeatureTable)
            CHECK(isoline::compiler::refusesModules(row.feature, target.architecture)
                  == (deferred.has(row.feature) || intermediate.has(row.feature)));
        CHECK(moduleFeatures(target.architecture) == compiled);
    }
    // Every plan's feature, and the ones another plan already compiles (P21b's threads): every Feature today.
    CHECK(isoline::compiler::plannedFeatures() == FeatureSet::all());
    CHECK(moduleFeatures() == compiled);
    CHECK(compiledFeatures() == compiled);
    static_assert(compiledFeatures().has(Feature::Simd) && compiledFeatures().has(Feature::RelaxedSimd));
    static_assert(compiledFeatures().has(Feature::Memory64));
    static_assert(compiledFeatures().has(Feature::ExceptionHandling));
}

TEST_CASE("FeatureSupport.refusesByUseNotBySet")
{
    CHECK(checkOpcode(Opcode::I32Add, 0).has_value());
    // No feature is deferred since P5b Tasks 11 and 18 (exception handling and SIMD are translated): throw is
    // translated, and refused by use only outside the features translation lowers.
    CHECK(checkOpcode(Opcode::Throw, 3).has_value());
    auto const refused = isoline::compiler::checkOpcodeWithin(
        Opcode::Throw, 3, isoline::compiler::translatedFeatures().without(Feature::ExceptionHandling));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == CompileErrorCode::UnsupportedFeature);
    CHECK(refused.error().feature == Feature::ExceptionHandling);
    CHECK(refused.error().function == 3);

    // return_call_ref needs tail calls and typed function references, both of which translation admits (tail
    // calls are Intermediate: translated, refused by checkModule()).
    CHECK(checkOpcode(Opcode::ReturnCallRef, 1).has_value());

    // Every MVP and compiled-proposal instruction is accepted, and every instruction of a deferred one
    // refused with a feature it needs; an intermediate one's is translated.
    for (auto const& info: isoline::binary::OpcodeTable)
    {
        INFO(info.text);
        auto const checked = checkOpcode(info.opcode, 0);
        CHECK(checked.has_value() == moduleFeatures().includes(info.required));
        if (!checked)
        {
            REQUIRE(checked.error().feature.has_value());
            CHECK(info.required.has(*checked.error().feature));
        }
    }

    // A module validated with every feature on, which uses none the compiler defers, compiles: every
    // position the walk checks holds a compiled type.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } })
        .importFunction("m", "f", 0)
        .importTable("m", "t", TableType { .element = isoline::binary::FuncRef, .limits = atLeast(1) })
        .importMemory("m", "memory", atLeast(1))
        .importGlobal("m", "g", GlobalType { .type = isoline::binary::I32, .mutability = Mutability::Const })
        .table(TableType { .element = isoline::binary::FuncRef, .limits = atLeast(1) }, { 0xD0, 0x70 })
        .global(GlobalType { .type = isoline::binary::I64, .mutability = Mutability::Var }, { 0x42, 0x07 })
        .element({ 0x05, 0x70, 0x01, 0xD0, 0x70, 0x0B }) // passive funcref (ref.null func)
        .element({ 0x01, 0x00, 0x01, 0x00 })             // passive elem func 0: function indices
        .data({ 0x00, 0x41, 0x00, 0x0B, 0x01, 0xAA })    // memory 0 at 0: one byte
        .function(0,
                  { isoline::binary::F64, isoline::binary::ExternRef },
                  {
                      0x02, 0x40, 0x0B,                   // block end
                      0x02, 0x7F, 0x41, 0x01, 0x0B, 0x1A, // block (result i32) i32.const 1 end; drop
                      0x41, 0x01, 0x41, 0x02, 0x41, 0x00, 0x1C, 0x01, 0x7F, 0x1A, // select (result i32); drop
                      0xD0, 0x70, 0x1A,                                           // ref.null func; drop
                      0x20, 0x00, 0x41, 0x01, 0x6A, // local.get 0; i32.const 1; i32.add
                  });
    CHECK(checkOnEveryTarget(*validated(builder)).has_value());
}

TEST_CASE("FeatureSupport.refusesAnExceptionHeapInAnImportedGlobal")
{
    // (import "m" "g" (global exnref)): no body refers to it, yet a walk without exception handling refuses
    // it; both targets stage the feature (P5b Tasks 14 and 15), so both admit it.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .importGlobal(
            "m", "g", GlobalType { .type = isoline::binary::ExnRef, .mutability = Mutability::Const });
    auto const module = validated(builder);
    auto const checked = checkWithoutExceptions(*module);
    REQUIRE_FALSE(checked.has_value());
    CHECK(checked.error() == unsupported(Feature::ExceptionHandling, std::nullopt));
    CHECK(checkOnEveryTarget(*module).has_value());
}

TEST_CASE("FeatureSupport.refusesGarbageCollectionTypes")
{
    // A type only GC declares, though no instruction uses it: a struct, an array, a function type open to
    // subtypes, and a final one declaring a supertype, whose call_indirect would need the subtype check. A
    // walk without garbage collection refuses each; every target admits it since P20b compiles the feature.
    auto const checkTypes = [](std::initializer_list<std::vector<uint8_t>> entries) {
        auto builder = ModuleBuilder {};
        for (auto const& entry: entries)
            builder.typeEntry(entry);
        auto const module = validated(builder);
        CHECK(checkOnEveryTarget(*module).has_value());
        return isoline::compiler::checkModuleWithin(*module,
                                                    moduleFeatures().without(Feature::GarbageCollection));
    };
    auto const garbageCollection = std::unexpected { unsupported(Feature::GarbageCollection, std::nullopt) };
    CHECK(checkTypes({ { 0x5F, 0x00 } }) == garbageCollection);                   // (struct)
    CHECK(checkTypes({ { 0x5E, 0x7F, 0x00 } }) == garbageCollection);             // (array i32)
    CHECK(checkTypes({ { 0x50, 0x00, 0x60, 0x00, 0x00 } }) == garbageCollection); // (sub (func))
    CHECK(checkTypes({ { 0x50, 0x00, 0x60, 0x00, 0x00 }, { 0x4F, 0x01, 0x00, 0x60, 0x00, 0x00 } })
          == garbageCollection); // (sub final 0 (func)) after its open supertype
    // A final function type of no supertype, written as a sub type, is the MVP's.
    CHECK(checkTypes({ { 0x4F, 0x00, 0x60, 0x00, 0x00 } }).has_value());
}

TEST_CASE("FeatureSupport.checksEveryTypePosition")
{
    // One row per type position: each module uses a deferred feature there and nowhere else, so a
    // walk that skipped the position would let it through.
    struct Row
    {
        std::string_view position;                 ///< Where the type is.
        std::function<void(ModuleBuilder&)> build; ///< Adds it to a module with type 0 = [] -> [].
        CompileError expected;                     ///< checkModule()'s refusal.
    };
    auto const rows = std::vector<Row> {
        { .position = "a function type, an import's",
          .build =
              [](ModuleBuilder& builder) {
                  builder.type(FuncType { .params = { isoline::binary::V128 }, .results = {} })
                      .importFunction("m", "f", 1);
              },
          .expected = unsupported(Feature::Simd, std::nullopt) },
        { .position = "a function type's result",
          .build =
              [](ModuleBuilder& builder) {
                  builder.type(FuncType { .params = {}, .results = { isoline::binary::V128 } });
              },
          .expected = unsupported(Feature::Simd, std::nullopt) },
        { .position = "an imported table's element",
          .build =
              [](ModuleBuilder& builder) {
                  builder.importTable(
                      "m", "t", TableType { .element = isoline::binary::ExnRef, .limits = atLeast(1) });
              },
          .expected = unsupported(Feature::ExceptionHandling, std::nullopt) },
        { .position = "an imported tag",
          .build = [](ModuleBuilder& builder) { builder.importTag("m", "e", 0); },
          .expected = unsupported(Feature::ExceptionHandling, std::nullopt) },
        { .position = "a table's element",
          .build =
              [](ModuleBuilder& builder) {
                  builder.table(TableType { .element = isoline::binary::ExnRef, .limits = atLeast(1) });
              },
          .expected = unsupported(Feature::ExceptionHandling, std::nullopt) },
        { .position = "a tag",
          .build = [](ModuleBuilder& builder) { builder.tag(0); },
          .expected = unsupported(Feature::ExceptionHandling, std::nullopt) },
        { .position = "a global's type",
          .build =
              [](ModuleBuilder& builder) {
                  builder.global(
                      GlobalType { .type = isoline::binary::ExnRef, .mutability = Mutability::Const },
                      { 0xD0, 0x69 });
              },
          .expected = unsupported(Feature::ExceptionHandling, std::nullopt) },
        { .position = "an element segment's type",
          .build =
              [](ModuleBuilder& builder) {
                  // A passive segment of exnref with no items.
                  builder.element(
                      concat(concat({ 0x05 }, encodeValueType(isoline::binary::ExnRef)), { 0x00 }));
              },
          .expected = unsupported(Feature::ExceptionHandling, std::nullopt) },
        { .position = "a local",
          .build = [](ModuleBuilder& builder) { builder.function(0, { isoline::binary::V128 }, {}); },
          .expected = unsupported(Feature::Simd, 0) },
        { .position = "a block type",
          .build =
              [](ModuleBuilder& builder) {
                  // block (result v128) unreachable end; drop
                  builder.function(0, {}, { 0x02, 0x7B, 0x00, 0x0B, 0x1A });
              },
          .expected = unsupported(Feature::Simd, 0) },
        { .position = "a typed select, in dead code",
          .build =
              [](ModuleBuilder& builder) {
                  // unreachable; select (result v128); drop
                  builder.function(0, {}, { 0x00, 0x1C, 0x01, 0x7B, 0x1A });
              },
          .expected = unsupported(Feature::Simd, 0) },
        { .position = "a body's opcode",
          .build =
              [](ModuleBuilder& builder) {
                  // v128.const 0, drop: an opcode no target lowers (tail calls are staged on arm64 since P5b
                  // Task 7, so return_call no longer is one).
                  auto body = std::vector<uint8_t> { 0xFD, 0x0C };
                  body.resize(body.size() + 16, 0);
                  body.push_back(0x1A);
                  builder.function(0, {}, body);
              },
          .expected = unsupported(Feature::Simd, 0) },
    };
    for (auto const& row: rows)
    {
        INFO(row.position);
        auto builder = ModuleBuilder {};
        builder.type(FuncType {});
        row.build(builder);
        // A position only exception handling reaches is walked against a set without it, which both targets
        // stage now; SIMD's positions likewise against a set without SIMD, both targets lowering it since
        // P5b Task 23.
        auto const module = validated(builder);
        auto const checked = [&] {
            if (row.expected.feature == Feature::ExceptionHandling)
                return checkWithoutExceptions(*module);
            if (row.expected.feature == Feature::Simd)
                return checkWithoutSimd(*module);
            return checkOnEveryTarget(*module);
        }();
        REQUIRE_FALSE(checked.has_value());
        CHECK(checked.error() == row.expected);
    }
}

TEST_CASE("FeatureSupport.typedReferencesSkipsOnlyTailCalls")
{
    // Typed function references are compiled (P5b Decision D2, flipped with tail calls by Task 9): every
    // opcode and type position of theirs compiles, return_call_ref included, and the engine offers both.
    static_assert(compiledFeatures().has(Feature::TypedFunctionReferences));
    static_assert(moduleFeatures().has(Feature::TypedFunctionReferences));
    for (auto const opcode: { Opcode::CallRef, Opcode::RefAsNonNull, Opcode::BrOnNull, Opcode::BrOnNonNull })
    {
        INFO(isoline::binary::opcodeInfo(opcode).text);
        CHECK(checkOpcode(opcode, 0).has_value());
    }
    // Translation admits it, and checkModule() its module on both targets, which lower tail calls since P5b
    // Tasks 6 (x86-64) and 7 (arm64).
    CHECK(checkOpcode(Opcode::ReturnCallRef, 4).has_value());
    auto tailCallRef = ModuleBuilder {};
    tailCallRef.type(FuncType {})
        .type(FuncType { .params = { RefNullType0 }, .results = {} })
        .function(1, {}, { 0x20, 0x00, 0x15, 0x00 }); // local.get 0; return_call_ref 0
    CHECK(checkOnEveryTarget(*validated(tailCallRef)).has_value());
    // The positions only a typed reference reached: initializers and ref.null's heap, and a concrete type in
    // an imported global, a table and a segment.
    struct Row
    {
        std::string_view position;                 ///< Where the typed reference is.
        std::function<void(ModuleBuilder&)> build; ///< Adds it to a module with type 0 = [] -> [].
    };
    auto const rows = std::vector<Row> {
        { .position = "an imported global's type",
          .build =
              [](ModuleBuilder& builder) {
                  builder.importGlobal(
                      "m", "g", GlobalType { .type = RefNullType0, .mutability = Mutability::Const });
              } },
        { .position = "a table's element and initializer",
          .build =
              [](ModuleBuilder& builder) {
                  builder.table(TableType { .element = RefNullType0, .limits = atLeast(1) }, { 0xD0, 0x00 });
              } },
        { .position = "a global's initializer",
          .build =
              [](ModuleBuilder& builder) {
                  builder.global(
                      GlobalType { .type = isoline::binary::FuncRef, .mutability = Mutability::Const },
                      { 0xD0, 0x00 });
              } },
        { .position = "an element segment's type and item",
          .build =
              [](ModuleBuilder& builder) {
                  builder.element(
                      concat(concat({ 0x05 }, encodeValueType(RefNullType0)), { 0x01, 0xD0, 0x00, 0x0B }));
              } },
        { .position = "ref.null's heap, in a body",
          .build = [](ModuleBuilder& builder) { builder.function(0, {}, { 0xD0, 0x00, 0x1A }); } },
    };
    for (auto const& row: rows)
    {
        INFO(row.position);
        auto builder = ModuleBuilder {};
        builder.type(FuncType {});
        row.build(builder);
        CHECK(checkOnEveryTarget(*validated(builder)).has_value());
    }
}

TEST_CASE("FeatureSupport.wideArithmeticCompiled")
{
    // Wide arithmetic compiles on both targets (P5b Decision D9), its row flipped with tail calls' and typed
    // references' by the gate task (D2): every instruction of it, and a module of them, compiles, and the
    // engine offers it.
    static_assert(compiledFeatures().has(Feature::WideArithmetic));
    static_assert(moduleFeatures().has(Feature::WideArithmetic));
    for (auto const opcode:
         { Opcode::I64Add128, Opcode::I64Sub128, Opcode::I64MulWideS, Opcode::I64MulWideU })
    {
        INFO(isoline::binary::opcodeInfo(opcode).text);
        CHECK(checkOpcode(opcode, 0).has_value());
    }
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { isoline::binary::I64, isoline::binary::I64 },
                            .results = { isoline::binary::I64, isoline::binary::I64 } });
    // local.get 0; local.get 1; local.get 0; local.get 1; i64.add128; i64.mul_wide_u
    builder.function(0, {}, { 0x20, 0x00, 0x20, 0x01, 0x20, 0x00, 0x20, 0x01, 0xFC, 0x13, 0xFC, 0x16 });
    CHECK(checkOnEveryTarget(*validated(builder)).has_value());
}

TEST_CASE("FeatureSupport.p5bARowsFlipped")
{
    // P5b Task 9, Decision D2: P5b-a's three rows are Compiled, lowered by every target, P5b's plan, and in
    // the one constexpr set the engine offers, on every host.
    static_assert(compiledFeatures().includes(P5bAFeatures));
    for (auto const feature: { Feature::TailCall, Feature::TypedFunctionReferences, Feature::WideArithmetic })
    {
        auto const& row = CompilerFeatureTable[static_cast<std::size_t>(feature)];
        INFO(isoline::featureRow(feature).name);
        CHECK(row.support == CompilerSupport::Compiled);
        CHECK(row.lowered == EveryTarget);
        CHECK(row.plan == "P5b");
        CHECK(P5bAFeatures.has(feature));
    }
    CHECK(compiledFeatures().includes(P5bAFeatures.withPrerequisites()));
}

TEST_CASE("FeatureSupport.stagedOnOneTargetIsRefusedOnTheOther")
{
    // A row staged for one target alone, its other lowering still open (how a feature's x86-64 and arm64
    // tasks land apart): a module that uses it passes checkModule() for that target and is refused
    // UnsupportedFeature for the other, by an opcode as by a type position, so no selection row of the other
    // target ever sees it.
    struct Row
    {
        std::string_view position;                 ///< Where the staged feature is used.
        Feature feature;                           ///< The feature staged for one target.
        std::function<void(ModuleBuilder&)> build; ///< Adds its use to a module with type 0 = [] -> [].
        CompileError refused;                      ///< checkModule()'s refusal on the other target.
    };
    auto const rows = std::vector<Row> {
        { .position = "a body's opcode",
          .feature = Feature::TailCall,
          .build = [](ModuleBuilder& builder) { builder.function(0, {}, { 0x12, 0x00 }); }, // return_call 0
          .refused = unsupported(Feature::TailCall, 0) },
        { .position = "an imported global's type",
          .feature = Feature::TypedFunctionReferences,
          .build =
              [](ModuleBuilder& builder) {
                  builder.importGlobal(
                      "m", "g", GlobalType { .type = RefNullType0, .mutability = Mutability::Const });
              },
          .refused = unsupported(Feature::TypedFunctionReferences, std::nullopt) },
    };
    for (auto const& row: rows)
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {});
        row.build(builder);
        auto const module = validated(builder);
        for (auto const& staged: ArchitectureTable)
        {
            INFO(row.position << ", staged for architecture " << static_cast<int>(staged.architecture));
            auto const table = stagedOn(row.feature, ArchitectureSet {}.with(staged.architecture));
            for (auto const& target: ArchitectureTable)
            {
                auto const checked = checkModuleWithin(*module, moduleFeaturesOf(table, target.architecture));
                if (target.architecture == staged.architecture)
                    CHECK(checked.has_value());
                else
                    CHECK(checked == std::unexpected { row.refused });
            }
        }
    }
}

TEST_CASE("FeatureSupport.compiledFeaturesIgnoreStaging")
{
    // compiledFeatures() is one constexpr set on every host (P5b Decision D2): its Compiled rows alone. No
    // row short of Compiled joins it, however many targets lower it, so a row staged for one target, or for
    // both, is never offered before its flip. Every row is Compiled since P5b Task 28, so each is staged in
    // turn: the staging takes it, and it alone, out of the set.
    static_assert(compiledFeatures() == compiledFeaturesOf(CompilerFeatureTable));
    auto const stagings = std::to_array<ArchitectureSet>({
        ArchitectureSet {}.with(Architecture::X64),
        ArchitectureSet {}.with(Architecture::Arm64),
        EveryTarget,
    });
    for (auto const& row: CompilerFeatureTable)
    {
        for (auto const& lowered: stagings)
        {
            INFO(isoline::featureRow(row.feature).name);
            CHECK(compiledFeaturesOf(stagedOn(row.feature, lowered))
                  == compiledFeatures().without(row.feature));
        }
    }
}

TEST_CASE("FeatureSupport.compiledPartLeavesOutWhatIsNotCompiled")
{
    // compiledPartOf() narrows a choice to the table's Compiled rows: every row as it is keeps the compiled
    // part of the choice (all of it but the rows short of Compiled, none since P20b compiled garbage
    // collection), and a row staged, for one target or for both, takes its feature, and it alone, out of it.
    auto const chosen = FeatureSet::all();
    CHECK(compiledPartOf(CompilerFeatureTable, chosen) == compiledFeatures());
    CHECK(compiledPartOf(CompilerFeatureTable, FeatureSet::none()) == FeatureSet::none());
    for (auto const& row: CompilerFeatureTable)
        for (auto const& lowered: { ArchitectureSet {}.with(Architecture::X64),
                                    ArchitectureSet {}.with(Architecture::Arm64),
                                    EveryTarget })
        {
            INFO(isoline::featureRow(row.feature).name);
            CHECK(compiledPartOf(stagedOn(row.feature, lowered), chosen)
                  == compiledFeatures().without(row.feature));
        }
}

TEST_CASE("FeatureSupport.admittedFeaturesAreTheCompiledAndTheDeferredRows")
{
    // admittedFeaturesOf(): a compiled engine's configuration may name a Compiled row's feature or a Deferred
    // one's (refused by use), never an Intermediate or Staged one's, which the compiler translates or
    // compiles in part. Each row in turn is given each support short of Compiled.
    static_assert(isoline::compiler::admittedFeatures()
                  == isoline::compiler::admittedFeaturesOf(CompilerFeatureTable));
    CHECK(isoline::compiler::admittedFeatures().includes(compiledFeatures()));
    for (auto const& row: CompilerFeatureTable)
    {
        INFO(isoline::featureRow(row.feature).name);
        CHECK(isoline::compiler::admittedFeatures().has(row.feature)
              == (row.support == CompilerSupport::Compiled || row.support == CompilerSupport::Deferred));
        auto table = CompilerFeatureTable;
        auto& changed = table.at(static_cast<std::size_t>(row.feature));
        changed.lowered = isoline::compiler::NoTarget;
        for (auto const support: { CompilerSupport::Deferred, CompilerSupport::Intermediate })
        {
            changed.support = support;
            CHECK(isoline::compiler::admittedFeaturesOf(table).has(row.feature)
                  == (support == CompilerSupport::Deferred));
        }
        CHECK_FALSE(
            isoline::compiler::admittedFeaturesOf(stagedOn(row.feature, EveryTarget)).has(row.feature));
    }
}

TEST_CASE("FeatureSupport.loweredColumnAgreesWithSupport")
{
    // lowersAsSupported(), the table's static_assert, at run time: every row as it is, and each support with
    // a lowered column it must refuse (D2: none for Deferred and Intermediate, at least one for Staged, every
    // target for Compiled).
    using isoline::compiler::lowersAsSupported;
    using isoline::compiler::NoTarget;
    for (auto const& row: CompilerFeatureTable)
    {
        INFO(isoline::featureRow(row.feature).name);
        CHECK(lowersAsSupported(row));
    }
    auto const oneTarget = ArchitectureSet {}.with(Architecture::X64);
    struct Case
    {
        CompilerSupport support;
        ArchitectureSet lowered;
        bool agrees;
    };
    for (auto const& [support, lowered, agrees]: std::to_array<Case>({
             { CompilerSupport::Deferred, NoTarget, true },
             { CompilerSupport::Deferred, oneTarget, false },
             { CompilerSupport::Intermediate, NoTarget, true },
             { CompilerSupport::Intermediate, EveryTarget, false },
             { CompilerSupport::Staged, oneTarget, true },
             { CompilerSupport::Staged, EveryTarget, true },
             { CompilerSupport::Staged, NoTarget, false },
             { CompilerSupport::Compiled, EveryTarget, true },
             { CompilerSupport::Compiled, oneTarget, false },
             { CompilerSupport::Compiled, NoTarget, false },
         }))
    {
        INFO("support " << static_cast<int>(support));
        auto row = CompilerFeatureTable.front();
        row.support = support;
        row.lowered = lowered;
        CHECK(lowersAsSupported(row) == agrees);
    }
}

TEST_CASE("FeatureSupport.plannedFeaturesKeepOutALaterPlan")
{
    // plannedFeatures(), the Compiler's bound, is plannedFeaturesOf() the table. On a copied row moved to a
    // later plan: one not compiled yet is left out, whatever its support short of Compiled; one another plan
    // already compiles (as P21b's threads) is kept; and a P5b row is kept whatever its support, since the end
    // of P5b compiles it. Every expectation is relative to the other rows (`others`), never to the live
    // table's own rows, which the plans' tasks change.
    using isoline::compiler::NoTarget;
    using isoline::compiler::plannedFeaturesOf;
    static_assert(isoline::compiler::plannedFeatures() == plannedFeaturesOf(CompilerFeatureTable));
    auto table = CompilerFeatureTable;
    auto const others = plannedFeaturesOf(CompilerFeatureTable).without(Feature::Simd);
    auto& later = table[static_cast<std::size_t>(Feature::Simd)];
    later.plan = "P30";
    for (auto const support:
         { CompilerSupport::Deferred, CompilerSupport::Intermediate, CompilerSupport::Staged })
    {
        INFO("support " << static_cast<int>(support));
        later.support = support;
        later.lowered = support == CompilerSupport::Staged ? EveryTarget : NoTarget;
        CHECK(plannedFeaturesOf(table) == others);
    }
    later.support = CompilerSupport::Compiled;
    later.lowered = EveryTarget;
    CHECK(plannedFeaturesOf(table) == others.with(Feature::Simd));
    later.plan = "P5b";
    later.support = CompilerSupport::Deferred;
    later.lowered = NoTarget;
    CHECK(plannedFeaturesOf(table) == others.with(Feature::Simd));
}

TEST_CASE("FeatureSupport.refusesModulesBeforeStaged")
{
    // A support refuses modules until it is Staged: Deferred and Intermediate do, Staged and Compiled do not.
    // Asked at run time, where the table's static_asserts ask only at compile time.
    for (auto const& [support, refuses]: { std::pair { CompilerSupport::Deferred, true },
                                           std::pair { CompilerSupport::Intermediate, true },
                                           std::pair { CompilerSupport::Staged, false },
                                           std::pair { CompilerSupport::Compiled, false } })
    {
        INFO("support " << static_cast<int>(support));
        CHECK(isoline::compiler::refusesModules(support) == refuses);
    }
}

TEST_CASE("FeatureSupport.translatedAndModuleFeaturesFollowTheirTable")
{
    // translatedFeatures() and moduleFeatures() are their *Of() of the table. Every row is Compiled since
    // P5b, so a copied row is moved back: a Deferred one leaves both sets, an Intermediate one only the
    // module set (translation lowers it, no target compiles its modules), a Staged one neither.
    using isoline::compiler::NoTarget;
    using isoline::compiler::translatedFeaturesOf;
    static_assert(isoline::compiler::translatedFeatures() == translatedFeaturesOf(CompilerFeatureTable));
    static_assert(moduleFeatures() == moduleFeaturesOf(std::span(CompilerFeatureTable)));
    auto const translated = translatedFeaturesOf(CompilerFeatureTable);
    auto const modules = moduleFeaturesOf(std::span(CompilerFeatureTable));
    struct Case
    {
        CompilerSupport support;
        ArchitectureSet lowered;
        bool translates;
        bool compilesModules;
    };
    for (auto const& [support, lowered, translates, compilesModules]: std::to_array<Case>({
             { CompilerSupport::Deferred, NoTarget, false, false },
             { CompilerSupport::Intermediate, NoTarget, true, false },
             { CompilerSupport::Staged, ArchitectureSet {}.with(Architecture::X64), true, true },
         }))
    {
        INFO("support " << static_cast<int>(support));
        auto table = CompilerFeatureTable;
        auto& row = table[static_cast<std::size_t>(Feature::Simd)];
        row.support = support;
        row.lowered = lowered;
        CHECK(translatedFeaturesOf(table) == (translates ? translated : translated.without(Feature::Simd)));
        CHECK(moduleFeaturesOf(std::span<CompilerFeatureRow const>(table))
              == (compilesModules ? modules : modules.without(Feature::Simd)));
    }
}

TEST_CASE("FeatureSupport.checkValueType")
{
    CHECK(checkValueType(isoline::binary::I64, std::nullopt).has_value());
    CHECK(checkValueType(isoline::binary::FuncRef, std::nullopt).has_value());
    CHECK(checkValueType(isoline::binary::ExternRef, 2).has_value());
    CHECK(checkValueType(isoline::binary::NonNullFuncRef, std::nullopt).has_value());
    CHECK(checkValueType(isoline::binary::V128, 2).has_value()); // translated since P5b Task 18
    CHECK(checkValueType(concreteRef(5, Nullable::No), std::nullopt).has_value());
    // An exnref is translated (exception handling is Intermediate, P5b Task 11); checkModule() refuses it.
    CHECK(checkValueType(isoline::binary::ExnRef, std::nullopt).has_value());
    CHECK(checkValueType(isoline::binary::NullExnRef, 0).has_value());

    // Within a narrower set, a type of a feature left out is refused naming it, and one of no feature is not.
    auto const withoutSimd = isoline::compiler::translatedFeatures().without(isoline::Feature::Simd);
    auto const refused = isoline::compiler::checkValueTypeWithin(isoline::binary::V128, 3, withoutSimd);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().feature == isoline::Feature::Simd);
    CHECK(refused.error().function == 3);
    CHECK(isoline::compiler::checkValueTypeWithin(isoline::binary::I64, 3, withoutSimd).has_value());
}

TEST_CASE("FeatureSupport.checkValuesLowered")
{
    // A target that lowers no SIMD refuses a function holding a v128 value, and lowers one without; a target
    // that lowers SIMD lowers both.
    using isoline::binary::FuncType;
    using isoline::compiler::translation::testing::oneFunction;
    using isoline::compiler::translation::testing::translateOf;
    auto const vector =
        translateOf(oneFunction(FuncType { .params = { isoline::binary::V128 }, .results = {} }, {}, {}));
    auto const scalar =
        translateOf(oneFunction(FuncType { .params = { isoline::binary::I64 }, .results = {} }, {}, {}));
    REQUIRE(vector->function.has_value());
    REQUIRE(scalar->function.has_value());
    auto const withoutSimd = isoline::compiler::translatedFeatures().without(isoline::Feature::Simd);
    auto const refused = isoline::compiler::checkValuesLowered(*vector->function, withoutSimd, 7);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == isoline::compiler::CompileErrorCode::UnsupportedFeature);
    CHECK(refused.error().feature == isoline::Feature::Simd);
    CHECK(refused.error().function == 7);
    CHECK(isoline::compiler::checkValuesLowered(*scalar->function, withoutSimd, 7).has_value());
    CHECK(isoline::compiler::checkValuesLowered(*vector->function, isoline::compiler::translatedFeatures(), 7)
              .has_value());
}

TEST_CASE("FeatureSupport.acceptsASharedMemory")
{
    // A shared memory needs threads, which P21b compiles: a module that declares or imports one, no atomic
    // instruction anywhere, is accepted as an unshared memory is (Position::SharedMemory refuses nothing the
    // compiler lowers). Validated past UnrunnableProposals, so that the answer is checkModule()'s own.
    auto const shared = isoline::binary::MemoryType { .limits = Limits { .min = 1, .max = 2 },
                                                      .sharing = isoline::binary::Sharing::Shared };
    auto const unshared = isoline::binary::MemoryType { .limits = Limits { .min = 1, .max = 2 } };
    SECTION("defined")
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {}).memory(shared);
        CHECK(checkOnEveryTarget(*validatedUnrunnable(builder)).has_value());
    }
    SECTION("imported")
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {}).importMemory("m", "memory", shared);
        CHECK(checkOnEveryTarget(*validatedUnrunnable(builder)).has_value());
    }
    SECTION("unshared, defined and imported")
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {}).importMemory("m", "memory", unshared).memory(unshared);
        CHECK(checkOnEveryTarget(*validatedUnrunnable(builder)).has_value());
    }
}

TEST_CASE("FeatureSupport.checkOpcodeWithin")
{
    // checkOpcode() against the features translation is told it lowers: a threads instruction is lowered
    // under compiledFeatures(), which holds Threads since P21b, and refused without it; an instruction of no
    // proposal is lowered under none.
    for (auto const opcode: { Opcode::I32AtomicLoad, Opcode::AtomicFence, Opcode::MemoryAtomicWait32 })
    {
        CHECK(isoline::compiler::checkOpcodeWithin(opcode, 3, compiledFeatures().without(Feature::Threads))
              == std::unexpected { unsupported(Feature::Threads, 3) });
        CHECK(isoline::compiler::checkOpcodeWithin(opcode, 3, compiledFeatures()).has_value());
        CHECK(checkOpcode(opcode, 3).has_value());
    }
    CHECK(isoline::compiler::checkOpcodeWithin(Opcode::I32Add, 0, FeatureSet::none()).has_value());
    CHECK(isoline::compiler::checkOpcodeWithin(Opcode::ReturnCall, 0, FeatureSet::none())
          == std::unexpected { unsupported(Feature::TailCall, 0) });
}

TEST_CASE("FrameRule.wideRateCoversWideValues")
{
    using isoline::compiler::wideValuesOf;
    using isoline::compiler::machine::maximumFrameBytes;
    using isoline::compiler::machine::WideValues;
    // Every place a v128 enters a frame makes the module wide; scalars and references alone keep it narrow.
    struct Row
    {
        std::string_view what;
        std::function<void(ModuleBuilder&)> build;
        WideValues expected;
    };
    auto const rows = std::vector<Row> {
        { .what = "a scalar function",
          .build = [](ModuleBuilder& builder) { builder.function(0, { isoline::binary::I64 }, {}); },
          .expected = WideValues::No },
        { .what = "a reference-only function",
          .build =
              [](ModuleBuilder& builder) {
                  builder.function(0, { isoline::binary::FuncRef, isoline::binary::ExternRef }, {});
              },
          .expected = WideValues::No },
        { .what = "one v128 local",
          .build = [](ModuleBuilder& builder) { builder.function(0, { isoline::binary::V128 }, {}); },
          .expected = WideValues::Yes },
        { .what = "a v128 parameter of a type no function has",
          .build =
              [](ModuleBuilder& builder) {
                  builder.type(FuncType { .params = { isoline::binary::V128 }, .results = {} })
                      .function(0, {}, {});
              },
          .expected = WideValues::Yes },
        { .what = "a v128 result of a type no function has",
          .build =
              [](ModuleBuilder& builder) {
                  builder.type(FuncType { .params = {}, .results = { isoline::binary::V128 } })
                      .function(0, {}, {});
              },
          .expected = WideValues::Yes },
        { .what = "an imported v128 global",
          .build =
              [](ModuleBuilder& builder) {
                  builder.importGlobal(
                      "env",
                      "g",
                      GlobalType { .type = isoline::binary::V128, .mutability = Mutability::Const });
              },
          .expected = WideValues::Yes },
        { .what = "a v128 global",
          .build =
              [](ModuleBuilder& builder) {
                  // v128.const 0 (16 zero bytes)
                  auto init = std::vector<uint8_t> { 0xFD, 0x0C };
                  init.resize(init.size() + 16, 0);
                  builder.global(
                      GlobalType { .type = isoline::binary::V128, .mutability = Mutability::Const }, init);
              },
          .expected = WideValues::Yes },
        { .what = "a block type",
          .build =
              [](ModuleBuilder& builder) {
                  // block (result v128) unreachable end; drop
                  builder.function(0, {}, { 0x02, 0x7B, 0x00, 0x0B, 0x1A });
              },
          .expected = WideValues::Yes },
        { .what = "a typed select, in dead code",
          .build =
              [](ModuleBuilder& builder) {
                  // unreachable; select (result v128); drop
                  builder.function(0, {}, { 0x00, 0x1C, 0x01, 0x7B, 0x1A });
              },
          .expected = WideValues::Yes },
        { .what = "a try_table type",
          .build =
              [](ModuleBuilder& builder) {
                  // try_table (result v128) (no catches) unreachable end; drop
                  builder.function(0, {}, { 0x1F, 0x7B, 0x00, 0x00, 0x0B, 0x1A });
              },
          .expected = WideValues::Yes },
        { .what = "a relaxed SIMD instruction, in dead code",
          .build =
              [](ModuleBuilder& builder) {
                  // unreachable; i8x16.relaxed_swizzle; drop
                  builder.function(0, {}, { 0x00, 0xFD, 0x80, 0x02, 0x1A });
              },
          .expected = WideValues::Yes },
        { .what = "a SIMD instruction",
          .build =
              [](ModuleBuilder& builder) {
                  // i32.const 0; i8x16.splat; drop
                  builder.function(0, {}, { 0x41, 0x00, 0xFD, 0x0F, 0x1A });
              },
          .expected = WideValues::Yes },
    };
    constexpr auto Cost = uint64_t { 1'000 };
    for (auto const& row: rows)
    {
        INFO(row.what);
        auto builder = ModuleBuilder {};
        builder.type(FuncType {});
        row.build(builder);
        auto const values = wideValuesOf(*validated(builder));
        CHECK(values == row.expected);
        // Every target's rule, {32, 64, 256}: the wide rate for the whole frame cost of a wide function.
        for (auto const& target: isoline::compiler::machine::targetRows())
        {
            auto const perValue = uint64_t { row.expected == WideValues::Yes ? 64U : 32U };
            CHECK(maximumFrameBytes(target.frameRule, Cost, values) == (perValue * Cost) + 256);
        }
    }
}

TEST_CASE("FeatureSupport.typedReferencesCompiled")
{
    // P5b Tasks 6 and 7, Decisions D2 and D7: a target that lowers tail calls and typed function references
    // runs their spec files whole. tests/spec/compiled-skips.txt (whose rows the spec tests add to
    // each file's pin, on the target a row names or on every one) counts no skip of a function-references or
    // tail-call file there: the skips that remain name the other target alone. Their rows flipped to Compiled
    // on both targets with the gate task (Task 9).
    constexpr auto Files = std::to_array<std::string_view>({ "core/return_call",
                                                             "core/return_call_indirect",
                                                             "core/return_call_ref",
                                                             "core/call_ref",
                                                             "core/br_on_null",
                                                             "core/br_on_non_null",
                                                             "core/ref_as_non_null",
                                                             "core/local_init" });
    struct Spelling
    {
        Architecture architecture; ///< The target.
        std::string_view name;     ///< How compiled-skips.txt names it.
    };
    constexpr auto Spellings =
        std::to_array<Spelling>({ { .architecture = Architecture::X64, .name = "X64" },
                                  { .architecture = Architecture::Arm64, .name = "Arm64" } });
    auto file = std::ifstream { std::string { ISOLINE_SOURCE_DIR } + "/tests/spec/compiled-skips.txt" };
    REQUIRE(file.is_open());
    auto skipsOn = std::array<uint64_t, Spellings.size()> {};
    auto line = std::string {};
    while (std::getline(file, line))
    {
        if (line.empty() || line.starts_with('#'))
            continue;
        auto fields = std::istringstream { line };
        auto source = std::string {};
        auto path = std::string {};
        auto count = uint64_t { 0 };
        auto architecture = std::string {};
        fields >> source >> path >> count >> architecture;
        if (source != "wasm3" || !std::ranges::contains(Files, std::string_view { path }))
            continue;
        INFO(line);
        for (auto const [index, spelling]: core::views::enumerate(Spellings))
            if (architecture.empty() || architecture == spelling.name)
                skipsOn[static_cast<std::size_t>(index)] += count;
    }
    auto const& tailCalls =
        isoline::compiler::CompilerFeatureTable[static_cast<std::size_t>(Feature::TailCall)];
    auto const& references =
        isoline::compiler::CompilerFeatureTable[static_cast<std::size_t>(Feature::TypedFunctionReferences)];
    CHECK(tailCalls.lowered == EveryTarget);
    for (auto const [index, spelling]: core::views::enumerate(Spellings))
    {
        INFO(spelling.name);
        auto const lowered = tailCalls.lowered.contains(spelling.architecture)
                             && references.lowered.contains(spelling.architecture);
        CHECK((skipsOn[static_cast<std::size_t>(index)] == 0) == lowered);
    }
}
