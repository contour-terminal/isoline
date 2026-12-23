// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Clock.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/MemoryLayout.hpp>

/// The benchmarks' half that is not a composition root: one guest run on an Isoline engine, timed by an
/// injected clock, and the guest lock that pins what is run. BenchmarkRunner's main reads the real clock and
/// the files; the tests hand in a manual clock and the committed guests.
namespace isoline::benchmarks
{

/// How a run's call is to end.
enum class RunOutcome : uint8_t
{
    Returns,          ///< run() returns its checksum: a benchmark guest.
    TrapsOutOfBounds, ///< run() traps on an out-of-bounds memory access: the first-fault row's module.
};

/// What to run: a guest's bytes, the iterations its run() repeats its kernel, and how often run() is called.
struct GuestRunRequest
{
    std::span<std::byte const> module; ///< The guest's bytes: it imports nothing and exports run(i32) -> i64.
    uint32_t iterations = 0;           ///< run()'s argument; 0 does the guest's setup alone.
    /// How many times run() is called on the one instance: 1 for a benchmark, many for the host→guest call
    /// round trip (with iterations 0, each call is the entry and the setup).
    uint32_t invocations = 1;
    /// How each call ends; a call that ends otherwise fails the run (CallFailed).
    RunOutcome outcome = RunOutcome::Returns;
    /// Given the store once the guest is instantiated in it, before the first call and in no phase's time:
    /// how a test sees what a run is made of. Empty for none.
    std::function<void(api::Store&)> onInstantiated {};
};

/// What a run computed and how long its phases took by the injected clock.
struct GuestRunResult
{
    uint64_t checksum = 0;          ///< The last run()'s result, as its bits; 0 where it trapped as asked.
    core::SteadyDuration load {};   ///< Loading (decoding, validation, lowering) and instantiation.
    core::SteadyDuration invoke {}; ///< Every run() call together.
};

/// Why a guest did not run to its checksum.
enum class GuestRunError : uint8_t
{
    LoadFailed,        ///< The engine refused the module.
    InstantiateFailed, ///< Instantiating it failed.
    NoRunExport,       ///< It exports no function named run.
    CallFailed,        ///< run() did not end as asked, or did not take an i32 and return an i64.
    PrepareFailed,     ///< The engine could not prepare the calling thread (api::Engine::prepareThread()).
};

/// A failed run: the step that failed, and what the engine said.
struct GuestRunFailure
{
    GuestRunError error = GuestRunError::LoadFailed; ///< The step.
    std::string detail;                              ///< The engine's description of the failure.
};

/// The name of @p error, as reports print it.
/// @param error The error.
/// @return Its name: load, instantiate, export, call or prepare.
[[nodiscard]] std::string_view nameOf(GuestRunError error) noexcept;

/// The features isoline-benchmark constructs its engines with: WebAssembly 3.0 and wide arithmetic, every
/// feature a guest of the lock is built with (WasmToolsFeatureTable), as P5b's cells run "with all features
/// on" (docs/design/p5b-compiler-language-completion.md D20). configuredForEngine() narrows the compiled
/// engine to what it compiles.
inline constexpr auto BenchmarkFeatures = FeatureSet::wasm3().with(Feature::WideArithmetic);

/// @p config readied for its engine as an embedder readies it: an engine that compiles (its row's
/// api::engines::CompileUse) is given the language subset it compiles (compiler::compiledFeatures()) and the
/// CPU features its code may use, which the embedder names; the interpreters take @p config as it is.
/// @param config The engine, its dispatch and the rest of its configuration.
/// @param cpu The CPU features compiled code may use: the running CPU's, where the code runs where it
/// compiles.
/// @return The configuration.
[[nodiscard]] api::EngineConfig configuredForEngine(api::EngineConfig config,
                                                    compiler::machine::CpuFeatures cpu);

/// How the compiled engine checks a guest's memory accesses.
enum class BoundsChecks : uint8_t
{
    Explicit,   ///< Every access checked by the code (the default).
    GuardPages, ///< Left to the guard pages of a published layout (api::GuardPageMode).
};

/// One way isoline-benchmark's --bounds runs the compiled engine: a row of BoundsTable.
struct BoundsRow
{
    std::string_view name;                                          ///< As --bounds names it.
    BoundsChecks checks = BoundsChecks::Explicit;                   ///< How accesses are checked.
    runtime::LayoutRow layout = runtime::LayoutRow::WasmtimeParity; ///< The layout, under GuardPages alone.
    /// The cap of the stores' memories, which a Capped layout reserves.
    uint64_t memoryCapBytes = runtime::StoreLimits {}.maxMemoryBytes;
};

/// The memory cap of the guard-capped row: Contour's present one, 32 MiB, as in the spec runner's
/// guard-capped run. Below 4 GiB, so that its code checks the index and leaves only the offset to the guard
/// (runtime::BoundsStrategy::IndexOnly), where Wasmtime parity's elides the check.
inline constexpr auto CappedMemoryBytes = uint64_t { 32 } << 20;

/// Every --bounds: explicit checks, and guard pages of each published layout (runtime::MemoryLayoutTable).
inline constexpr auto BoundsTable = std::to_array<BoundsRow>({
    { .name = "explicit" },
    { .name = "guard-parity",
      .checks = BoundsChecks::GuardPages,
      .layout = runtime::LayoutRow::WasmtimeParity },
    { .name = "guard-capped",
      .checks = BoundsChecks::GuardPages,
      .layout = runtime::LayoutRow::Capped,
      .memoryCapBytes = CappedMemoryBytes },
});

/// The row of BoundsTable named @p name.
/// @param name As --bounds names it.
/// @return The row, or null for a name no row has.
[[nodiscard]] BoundsRow const* boundsNamed(std::string_view name) noexcept;

/// @p config under @p row's bounds checks: its stores' memories capped at the row's cap and, for guard pages,
/// the row's layout under that cap on pages of @p pageSize, its faults handled by @p faultHandler.
/// @param config The engine.
/// @param row The bounds.
/// @param faultHandler The process's fault handler; used by guard pages alone (checked there: not null).
/// @param pageSize The system's page size.
/// @return The configuration.
[[nodiscard]] api::EngineConfig withBounds(api::EngineConfig config,
                                           BoundsRow const& row,
                                           std::shared_ptr<execution::FaultHandler> faultHandler,
                                           uint64_t pageSize);

/// The first-fault row's module: one page of memory, and run(i32) -> i64 loading 8 bytes at its argument plus
/// an offset of one page. The index is in bounds and the offset past the end, so that the access faults in
/// the guard under either layout (elided, or the index checked and the offset folded), and is checked
/// explicitly without guard pages. Run with RunOutcome::TrapsOutOfBounds.
/// @return Its bytes.
[[nodiscard]] std::span<std::byte const> outOfBoundsModule() noexcept;

/// Loads, instantiates and runs a guest on an engine of @p config, as an embedder does: on a thread the
/// engine prepared, its memories from the engine's default allocator (guard mode's reserved memories). An
/// engine of debug code (EngineConfig::debugCode) runs it under an attached debugger, whose one breakpoint is
/// in a function that never runs.
/// @param config The engine: its execution engine, dispatch, debug code, features and bounds checks.
/// @param request The guest and how to call it.
/// @param clock Times the load and the calls.
/// @return The checksum and the phases' times, or the step that failed.
[[nodiscard]] std::expected<GuestRunResult, GuestRunFailure> runGuest(api::EngineConfig const& config,
                                                                      GuestRunRequest const& request,
                                                                      core::IClock const& clock);

/// One guest of benchmarks/guests.lock: its file, its pinned SHA-256, the features it was built with, and the
/// kernel it was built from, frozen by its SHA-256.
struct GuestRow
{
    std::string file {};     ///< Its file name in benchmarks/guests, e.g. shootout-fib2.wasm.
    std::string sha256 {};   ///< The SHA-256 of its bytes, in lowercase hex.
    std::string features {}; ///< The wasm-tools feature list it validates under, as build-guests.sh wrote it.
    /// The kernel it was built from, relative to benchmarks/ (sources/...); empty for a guest built from no
    /// kernel there (the QuickJS guests).
    std::string source {};
    std::string sourceSha256 {}; ///< The SHA-256 of that kernel, in lowercase hex; empty where source is.
};

/// Why a guest lock was refused.
struct GuestLockError
{
    std::size_t line = 0; ///< The 1-based line at fault.
    std::string reason;   ///< What is wrong with it.
};

/// Parses benchmarks/guests.lock: per guest a `<guest>.wasm = <sha256>` row, a `<guest>.wasm.features =
/// <list>` row, and for a guest built from a kernel `<guest>.wasm.source = <path>` and
/// `<guest>.wasm.source-sha256 = <sha256>` rows; '#' starts a comment.
/// @param text The lock's contents.
/// @return Its guests in the order of their hash rows, each with its attributes, or the first line at fault:
/// one that is no row, a hash that is not 64 hex digits, an attribute of no guest, a guest without its
/// features row, or one with a source but no source hash, or the reverse.
[[nodiscard]] std::expected<std::vector<GuestRow>, GuestLockError> parseGuestLock(std::string_view text);

/// A feature as wasm-tools names it in a guest's feature list, and the Isoline feature it is: none for the
/// MVP and the parts of it Isoline has no switch for.
struct WasmToolsFeatureRow
{
    std::string_view name;          ///< wasm-tools's name (`wasm-tools validate --features`).
    std::optional<Feature> feature; ///< Isoline's, where it has one.
};

/// Every feature a guest's feature list may name. Adding a guest that uses another feature is adding a row.
inline constexpr auto WasmToolsFeatureTable = std::to_array<WasmToolsFeatureRow>({
    { .name = "mvp", .feature = std::nullopt },
    { .name = "mutable-global", .feature = std::nullopt },
    { .name = "sign-extension", .feature = Feature::SignExtension },
    { .name = "saturating-float-to-int", .feature = Feature::NonTrappingFloatToInt },
    { .name = "bulk-memory", .feature = Feature::BulkMemory },
    { .name = "multi-value", .feature = Feature::MultiValue },
    { .name = "reference-types", .feature = Feature::ReferenceTypes },
    { .name = "simd", .feature = Feature::Simd },
    { .name = "relaxed-simd", .feature = Feature::RelaxedSimd },
    { .name = "exceptions", .feature = Feature::ExceptionHandling },
    { .name = "tail-call", .feature = Feature::TailCall },
    { .name = "function-references", .feature = Feature::TypedFunctionReferences },
    { .name = "wide-arithmetic", .feature = Feature::WideArithmetic },
    { .name = "gc", .feature = Feature::GarbageCollection },
});

/// The Isoline features a guest was built with: its feature list, by WasmToolsFeatureTable.
/// @param row The guest.
/// @return The features, or what names a feature the table has no row for.
[[nodiscard]] std::expected<FeatureSet, std::string> featuresOf(GuestRow const& row);

} // namespace isoline::benchmarks
