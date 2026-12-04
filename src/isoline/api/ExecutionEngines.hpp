// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/validate/ValidatedModule.hpp>

/// Internal to the API and its test tools: what the API does for each runtime::ExecutionEngine, one row each,
/// so that an engine is added as a row rather than as a case in every place that chooses one.
namespace isoline::api::engines
{

/// What a module's code is, or why the engine refused to make it.
using CodeOutcome = std::expected<std::shared_ptr<runtime::ModuleCode const>, LoadError>;

/// What a store of an engine needs of its executor: the engine's configuration, the store's limits (its own,
/// else its engine's) and where the calling thread's stack ends.
struct ExecutorRequest
{
    EngineConfig const& config;                 ///< The engine's configuration.
    runtime::StoreLimits const& limits;         ///< The store's effective limits.
    execution::IStackBounds const& stackBounds; ///< Where the thread's stack ends; outlives the executor.
};

/// A store's executor, or why the engine cannot make one for the store.
using ExecutorOutcome = std::expected<std::unique_ptr<runtime::ICodeExecutor>, StoreError>;

/// Whether an engine's code depends on a interpreter::Dispatch.
enum class DispatchUse : uint8_t
{
    None = 0, ///< It lowers nothing, and ignores the dispatch.
    Lowered,  ///< It lowers for the dispatch and runs with it: part of its identity, and one this build
              ///< compiled.
};

/// Whether an engine's code depends on the compile configuration: EngineConfig::cpuFeatures, ::spectre and
/// ::compile.
enum class CompileUse : uint8_t
{
    None = 0, ///< It compiles nothing, and ignores them.
    Compiled, ///< It compiles with them: part of its identity.
};

/// One engine: its name, what its code depends on, the precondition its configuration meets, the code it
/// makes of a module, its executor, and what a thread running its stores needs.
struct EngineRow
{
    runtime::ExecutionEngine engine; ///< The engine.
    std::string_view name;           ///< How command lines name it: reference, interpreter or compiled.
    DispatchUse dispatch;            ///< Whether its code depends on the dispatch.
    CompileUse compile;              ///< Whether its code depends on the compile configuration.
    /// Whether its stores keep dispatch rows (runtime::StoreServices::dispatchRows): Kept for code that calls
    /// through them.
    runtime::DispatchRows dispatchRows;
    /// Whether an Engine may be constructed of @p config, whose engine is the row's: what Engine's
    /// constructor checks of it beyond the feature set's closure.
    bool (*admits)(EngineConfig const& config);
    /// The code the engine runs @p module with, made under @p config, a compile polling @p cancellation;
    /// null for an engine that runs the validated module itself.
    CodeOutcome (*code)(validate::ValidatedModule const& module,
                        EngineConfig const& config,
                        compiler::CompileCancellation const& cancellation);
    /// An executor of the engine for one store.
    ExecutorOutcome (*executor)(ExecutorRequest const& request);
    /// The native stack a thread must have left to run a store of @p limits under @p config: what
    /// Store::create() checks the creating thread against.
    uint64_t (*threadStack)(EngineConfig const& config, runtime::StoreLimits const& limits);
};

/// The row of @p engine.
/// @param engine Any value of the type.
/// @return Its row, or null for a value that is no enumerator.
[[nodiscard]] EngineRow const* rowOf(runtime::ExecutionEngine engine) noexcept;

/// The row named @p name.
/// @param name A name, as EngineRow::name spells it.
/// @return Its row, or null when no engine has that name.
[[nodiscard]] EngineRow const* rowNamed(std::string_view name) noexcept;

/// The layout guard-page code of @p config relies on, which its stores lay their memories out with and its
/// compiled executors serve: EngineConfig::guardPages' layout; std::nullopt for explicit bounds checks.
/// @param config An engine's configuration.
/// @return The layout, or std::nullopt.
[[nodiscard]] std::optional<runtime::MemoryLayout> guardPageLayoutOf(EngineConfig const& config) noexcept;

/// How the compiled engine reports a compile error at the API: a spent budget as CompileLimitExceeded, the
/// host's memory as HostMemoryExhausted, every other refusal as CompileRefused.
/// @param error The compile error.
/// @return The load error.
[[nodiscard]] LoadError loadErrorOf(compiler::CompileError const& error) noexcept;

/// How the compiled engine reports its backend refusing this host's target description (an ABI it has no host
/// convention for): EngineUnavailable{TargetRefused}, whatever the compile error names.
/// @param error The backend's refusal.
/// @return The load error.
[[nodiscard]] LoadError targetRefusalOf(compiler::CompileError const& error) noexcept;

/// Whether the compiled engine can run code on a host of @p architecture, whose float row pins as @p pinning,
/// with a CPU of @p cpu, under @p config: the checks a compiled load makes before it compiles, in order.
/// @param config The engine's configuration.
/// @param rows The backends: compiler::machine::targetRows(), or a table a test makes.
/// @param architecture The host's architecture; none for one the compiler does not describe.
/// @param pinning Whether the host's float row pins the control register (HostFloatEnvironmentPinning).
/// @param cpu The running CPU's features.
/// @return Nothing; or NoBackendForHost where @p rows offer no row for @p architecture, GuardPagesWithheld
///         for a guard-mode @p config where that row generates no guard-page code,
///         FloatEnvironmentUnpinned where @p pinning is Portable, CpuFeaturesNotGiven without
///         EngineConfig::cpuFeatures, MissingCpuFeatures where @p cpu lacks one of them.
[[nodiscard]] std::expected<void, EngineUnavailable> checkCompiledHost(
    EngineConfig const& config,
    std::span<compiler::machine::TargetRow const> rows,
    std::optional<compiler::machine::Architecture> architecture,
    runtime::FloatEnvironmentPinning pinning,
    compiler::machine::CpuFeatures cpu) noexcept;

/// The fastest engine a host of @p architecture, whose float row pins as @p pinning, with a CPU of @p cpu
/// runs: the compiled engine where checkCompiledHost() passes an EngineConfig of compiledFeatures() whose
/// cpuFeatures are @p cpu itself, else the interpreter, with the reason. bestExecutionEngine() is this of the
/// running host.
/// @param architecture The host's architecture; none for one the compiler does not describe.
/// @param pinning Whether the host's float row pins the control register (HostFloatEnvironmentPinning).
/// @param cpu The host CPU's features, which the compiled engine is configured with.
/// @return The engine, with the reason the compiled one was passed over.
[[nodiscard]] ExecutionEngineChoice bestExecutionEngineFor(
    std::optional<compiler::machine::Architecture> architecture,
    runtime::FloatEnvironmentPinning pinning,
    compiler::machine::CpuFeatures cpu) noexcept;

} // namespace isoline::api::engines
