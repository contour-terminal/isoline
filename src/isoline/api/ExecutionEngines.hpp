// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/EngineUse.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/Profiler.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/runtime/ContextSlot.hpp>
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
    /// The threads' alternate signal stacks (Engine::alternateStack()).
    std::shared_ptr<platform::IAlternateStack> const& alternateStack;
    /// Whether the process runs on a shadow stack (Engine::shadowStacks()).
    platform::ShadowStackEnforcement shadowStacks = platform::ShadowStackEnforcement::Enforced;
};

/// A store's executor, or why the engine cannot make one for the store.
using ExecutorOutcome = std::expected<std::unique_ptr<runtime::ICodeExecutor>, StoreError>;

/// One engine: its name, what its code depends on, the precondition its configuration meets, the code it
/// makes of a module, its executor, and what a thread running its stores needs.
struct EngineRow
{
    runtime::ExecutionEngine engine; ///< The engine.
    std::string_view name;           ///< How command lines name it: reference, interpreter or compiled.
    /// Whether its stores keep dispatch rows (runtime::StoreServices::dispatchRows): Kept for code that calls
    /// through them.
    runtime::DispatchRows dispatchRows;
    /// The proposals it validates but does not run yet: a valid module that uses one is refused once typed
    /// in full (validate::ValidationErrorCode::UnsupportedProposal), as Engine::load() validates with it.
    FeatureSet unrunnable;
    /// Whether an Engine may be constructed of @p config, whose engine is the row's: what Engine's
    /// constructor checks of it beyond the feature set's closure.
    bool (*admits)(EngineConfig const& config);
    /// The code the engine runs @p module with, made under @p config (whose identity is @p identity, which a
    /// compile is configured by), a compile taking the imports @p contextSlots for context slot accesses and
    /// polling @p cancellation; null for an engine that runs the validated module itself.
    CodeOutcome (*code)(validate::ValidatedModule const& module,
                        std::span<runtime::ContextSlotImport const> contextSlots,
                        EngineConfig const& config,
                        EngineIdentity const& identity,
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

/// Whether a store of @p row's engine may hold GC objects: whether the engine runs garbage collection (its
/// unrunnable proposals do not hold it), whose code then roots every object its frames hold. A store of an
/// engine that does not defines no struct or array type (InvalidTypeReason::ObjectsUnrooted: the compiled
/// engine's before P20b, whose frames rooted exnref alone; none since), and with no type no object can exist:
/// a GC module is refused at its load, and another store's object by its handle's store tag.
/// @param row An engine's row.
/// @return Whether it may.
[[nodiscard]] constexpr bool runsObjects(EngineRow const& row) noexcept
{
    return !row.unrunnable.has(Feature::GarbageCollection);
}

/// The row named @p name.
/// @param name A name, as EngineRow::name spells it.
/// @return Its row, or null when no engine has that name.
[[nodiscard]] EngineRow const* rowNamed(std::string_view name) noexcept;

/// The layout guard-page code of @p config relies on, which its stores lay their memories out with and its
/// compiled executors serve: EngineConfig::guardPages' layout; std::nullopt for explicit bounds checks.
/// @param config An engine's configuration.
/// @return The layout, or std::nullopt.
[[nodiscard]] std::optional<runtime::MemoryLayout> guardPageLayoutOf(EngineConfig const& config) noexcept;

/// Whether a store with a poll observer must refuse @p module, loaded by an engine of @p identity
/// (ObserverPollsMissing, P21 D10): its code is made without the observer-only poll sites, and the
/// module has one, a threads instruction but a wait (binary::pollsAtomic()). Compiled code lacks them unless
/// asked for (ObserverPolls::Emitted), and the interpreter's debug code always does; its production code has
/// an observed body for every function with one, and the reference interpreter polls there itself.
/// Store::instantiate() refuses by it, and so does a test tool that instantiates through the engine's row
/// itself.
/// @param identity The identity of the engine that made the module's code.
/// @param module The module.
/// @return Whether an observed store must refuse it.
[[nodiscard]] bool lacksObserverPolls(EngineIdentity const& identity, binary::Module const& module) noexcept;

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

/// checkCompiledHost() on this host: its architecture, its float row and @p config's CPU probe (the host's
/// CPUID where it names none). What a compiled load, a precompile and a load of precompiled code check first,
/// before any compile or seal.
/// @param config The engine's configuration.
/// @return Nothing; or checkCompiledHost()'s refusal.
[[nodiscard]] std::expected<void, LoadError> checkCompiledHere(EngineConfig const& config) noexcept;

/// The profiler sink @p config's output goes to: none for ProfilerOutput::None, else its sink or the host's.
/// @param config The engine's configuration.
/// @return The sink, null for none; or ProfilerUnavailable where the host has none.
[[nodiscard]] std::expected<std::shared_ptr<execution::IProfilerSink>, LoadError> profilerSinkOf(
    EngineConfig const& config);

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
