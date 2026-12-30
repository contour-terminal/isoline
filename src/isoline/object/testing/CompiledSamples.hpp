// SPDX-License-Identifier: Apache-2.0
#pragma once

// The compiled code the object suites write, read and check: a few modules over everything the compiler
// emits rows for, compiled for every operating system row of every backend.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/machine/testing/ForwardingTarget.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::object::testing
{

/// Modules over what the compiler emits rows for: calls, imports (host scratch), memory accesses (fault sites
/// in guard-page mode), tables, jump tables (data ranges) and loops.
inline constexpr auto Modules = std::to_array<std::string_view>({
    R"((module))",
    R"((module
  (import "host" "f" (func $host (param i32 i64) (result i32)))
  (memory 1) (table 2 funcref) (global $g (mut i64) (i64.const 7))
  (type $t (func (param i32) (result i32)))
  (elem (i32.const 0) $square $square)
  (func $square (type $t) (i32.mul (local.get 0) (local.get 0)))
  (func $sum (param i32) (result i32) (local i32)
    (loop $l
      (local.set 1 (i32.add (local.get 1) (call_indirect (type $t) (local.get 0) (i32.rem_u (local.get 0) (i32.const 2)))))
      (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    (i32.store (i32.const 8) (local.get 1))
    (global.set $g (i64.extend_i32_u (local.get 1)))
    (drop (call $host (local.get 1) (i64.const 3)))
    (i32.load (i32.const 8)))
  (func $switch (param i32) (result i32)
    (block $h (block $g (block $f (block $e (block $d (block $c (block $b (block $a
      (br_table $a $b $c $d $e $f $g $h (local.get 0)))
      (return (i32.const 10))) (return (i32.const 20))) (return (i32.const 30))) (return (i32.const 40)))
      (return (i32.const 50))) (return (i32.const 60))) (return (i32.const 70))) (i32.const 80)))
)",
    R"((module
  (memory 1)
  (func (export "copy") (param i32 i32) (result f64)
    (i64.store offset=16 (local.get 0) (i64.load8_s (local.get 1)))
    (f64.store (local.get 1) (f64.load offset=8 (local.get 0)))
    (f64.load (local.get 1))))
)",
});

/// A module that throws and catches, for the exception records (P5b D15, D16): a throw two frames deep,
/// caught by the inner of two nested try_tables with its exnref (so that the inner handler's parent is the
/// outer, and every site of the function has a root cell: the exnref local), then thrown again and caught by
/// the outer; and a catch_all_ref whose exnref is rethrown with throw_ref. run(x) is x + 1, rethrow(x) is x.
inline constexpr auto ExceptionModule = std::string_view { R"((module
  (tag $e (param i32))
  (func $throw (param i32) (throw $e (local.get 0)))
  (func $through (param i32) (call $throw (local.get 0)))
  (func $run (export "run") (param i32) (result i32) (local $caught exnref) (local $value i32)
    (block $outer (result i32)
      (try_table (catch $e $outer)
        (block $inner (result i32 exnref)
          (try_table (catch_ref $e $inner)
            (call $through (local.get 0)))
          (unreachable))
        (local.set $caught)
        (local.set $value)
        (call $throw (i32.add (local.get $value) (i32.const 1))))
      (i32.const -1)))
  (func $rethrow (export "rethrow") (param i32) (result i32)
    (block $caught (result i32)
      (try_table (catch $e $caught)
        (block $all (result exnref)
          (try_table (catch_all_ref $all)
            (call $throw (local.get 0)))
          (unreachable))
        (throw_ref))
      (i32.const -1)))
))" };

/// A module of vector code whose constants no instruction writes, so that its code carries a pool of them
/// (machine::VectorConstantPool, P5b D11) on every target. Export 0, run(x): lane 2 of
/// (splat(x) + [1 2 3 4]) * [5 6 7 8], that is (x + 3) * 7; export 1, mix(x): lane 0 of
/// splat(x) xor [0x0f0f0f0f 0 0 0x12345678], that is x xor 0x0f0f0f0f.
inline constexpr auto SimdModule = std::string_view { R"((module
  (func (export "run") (param i32) (result i32)
    (i32x4.extract_lane 2
      (i32x4.mul (i32x4.add (i32x4.splat (local.get 0)) (v128.const i32x4 1 2 3 4))
                 (v128.const i32x4 5 6 7 8))))
  (func (export "mix") (param i32) (result i32)
    (i32x4.extract_lane 0
      (v128.xor (i32x4.splat (local.get 0)) (v128.const i32x4 0x0f0f0f0f 0 0 0x12345678))))
))" };

/// A module that imports a `context.get i32 0` and a `context.set i32 0`: run() is what the slot holds plus
/// 42, the slot raised by 41 on the way.
inline constexpr auto ContextSlotModule = std::string_view { R"((module
  (import "env" "get" (func (result i32)))
  (import "env" "set" (func (param i32)))
  (func (export "run") (result i32)
    (call 1 (i32.add (call 0) (i32.const 41)))
    (i32.add (call 0) (i32.const 1))))
)" };

/// ContextSlotModule's imports as the accesses they are.
inline constexpr auto ContextSlotModuleList = std::to_array<runtime::ContextSlotImport>({
    { .function = 0,
      .access = { .direction = runtime::ContextSlotDirection::Get,
                  .width = runtime::ContextSlotWidth::Bits32,
                  .slot = 0 } },
    { .function = 1,
      .access = { .direction = runtime::ContextSlotDirection::Set,
                  .width = runtime::ContextSlotWidth::Bits32,
                  .slot = 0 } },
});

/// @p config with exception handling among its features, as an engine that enables it compiles: its calls
/// are then sites, and its try_tables handlers (P5b D15).
/// @param config The configuration.
/// @return The same, with Feature::ExceptionHandling.
[[nodiscard]] inline compiler::CompileConfig withExceptionHandling(compiler::CompileConfig config)
{
    config.features = config.features.with(Feature::ExceptionHandling);
    return config;
}

/// @p config with garbage collection among its features (P20b): every call and allocation a safepoint, its
/// stack map the moving roots of the config's root policy.
/// @param config The configuration.
/// @return The same, with Feature::GarbageCollection.
[[nodiscard]] inline compiler::CompileConfig withGarbageCollection(compiler::CompileConfig config)
{
    config.features = config.features.with(Feature::GarbageCollection);
    return config;
}

/// A target that lowers garbage collection, as CompilerFeatureTable's row has since P20b Task 26 (before it,
/// ahead of the table: compiler::compiledFeaturesFor()), and forwards every other answer to its backend's.
class GcLoweringTarget: public compiler::machine::testing::ForwardingTarget
{
  public:
    using ForwardingTarget::ForwardingTarget;

    [[nodiscard]] FeatureSet loweredFeatures() const noexcept override
    {
        return ForwardingTarget::loweredFeatures().with(Feature::GarbageCollection);
    }
};

/// The targets code is compiled for: every operating system row of every backend.
inline constexpr auto Targets =
    std::to_array<std::pair<compiler::machine::Architecture, compiler::machine::OperatingSystemAbi>>({
        { compiler::machine::Architecture::X64, compiler::machine::OperatingSystemAbi::SystemV },
        { compiler::machine::Architecture::X64, compiler::machine::OperatingSystemAbi::Windows },
        { compiler::machine::Architecture::Arm64, compiler::machine::OperatingSystemAbi::SystemV },
        { compiler::machine::Architecture::Arm64, compiler::machine::OperatingSystemAbi::Apple },
        { compiler::machine::Architecture::Arm64, compiler::machine::OperatingSystemAbi::Windows },
    });

/// Both bounds modes: explicit checks, and guard pages (which add fault sites).
inline constexpr auto BoundsModes =
    std::to_array({ compiler::BoundsMode::Explicit, compiler::BoundsMode::GuardPages });

/// The layout guard-page code relies on.
inline constexpr auto GuardPageLayout =
    runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20, .guardBytes = uint64_t { 1 } << 16 };

/// A configuration for @p architecture and @p abi in @p boundsMode.
/// @param architecture The backend.
/// @param abi Its operating system row.
/// @param boundsMode How memory accesses are bounded.
/// @return The deterministic-mode configuration of the execution suites, for that target.
[[nodiscard]] inline compiler::CompileConfig configOf(compiler::machine::Architecture architecture,
                                                      compiler::machine::OperatingSystemAbi abi,
                                                      compiler::BoundsMode boundsMode)
{
    auto const base = execution::testing::configFor(architecture, runtime::ExecutionMode::Deterministic, {});
    auto target = base.target;
    target.abi = abi;
    auto const layout =
        boundsMode == compiler::BoundsMode::GuardPages ? GuardPageLayout : runtime::MemoryLayout {};
    return compiler::CompileConfig { target,     base.mode, base.spectre,       base.limits,
                                     boundsMode, layout,    base.observerPolls, base.features };
}

/// The code of @p module compiled for @p config.
/// @param module The module.
/// @param config The configuration.
/// @param contextSlots Its imports compiled as context slot accesses.
/// @return Its code, its bytes held.
[[nodiscard]] inline compiler::CompiledCode compiled(
    validate::ValidatedModule const& module,
    compiler::CompileConfig const& config,
    std::span<runtime::ContextSlotImport const> contextSlots = {})
{
    auto const target = compiler::machine::createTarget(config.target);
    REQUIRE(target.has_value());
    auto arena = runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
    auto const cancellation = compiler::CompileCancellation {};
    auto code = compiler::Compiler { config, **target, arena, cancellation }.compile(module, contextSlots);
    REQUIRE(code.has_value());
    return std::move(*code);
}

/// The code of @p module compiled for @p config by a target that lowers garbage collection
/// (GcLoweringTarget).
/// @param module The module.
/// @param config The configuration, garbage collection among its features (withGarbageCollection()).
/// @return Its code, its bytes held.
[[nodiscard]] inline compiler::CompiledCode compiledWithGc(validate::ValidatedModule const& module,
                                                           compiler::CompileConfig const& config)
{
    auto const target = compiler::machine::createTarget(config.target);
    REQUIRE(target.has_value());
    auto const lowering = GcLoweringTarget { **target };
    auto arena = runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
    auto const cancellation = compiler::CompileCancellation {};
    auto code = compiler::Compiler { config, lowering, arena, cancellation }.compile(module, {});
    REQUIRE(code.has_value());
    return std::move(*code);
}

/// The code of @p wat compiled for @p config.
/// @param wat The module's text.
/// @param config The configuration.
/// @return Its code, its bytes held.
[[nodiscard]] inline compiler::CompiledCode compiled(std::string_view wat,
                                                     compiler::CompileConfig const& config)
{
    return compiled(*execution::testing::moduleOf(wat), config);
}

} // namespace isoline::object::testing
