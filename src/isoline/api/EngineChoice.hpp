// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/FaultHandlers.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/execution/Profiler.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>

namespace isoline::api
{

/// How the compiled engine's code bounds-checks, as an embedder asks for it.
enum class BoundsChoice : uint8_t
{
    Explicit,   ///< Every access is checked in code.
    GuardPages, ///< Memories are laid out by the host's row and a fault handler turns a stray access to a
                ///< trap.
};

/// Whose CPU features the compiled engine's code may use.
enum class CpuFeatureChoice : uint8_t
{
    Native,   ///< The host's, as the probe reports them.
    Baseline, ///< None beyond the architecture's baseline: code that runs on any CPU of the architecture.
};

/// What an embedder asks of chooseEngine(): the knobs that decide an engine's identity.
struct EngineChoiceRequest
{
    FeatureSet features = FeatureSet::wasm3();               ///< The proposals asked for.
    ExecutionEngine engine = ExecutionEngine::Compiled;      ///< The engine that runs the code.
    ExecutionMode mode = ExecutionMode::Production;          ///< How it computes what the spec leaves open.
    BoundsChoice bounds = BoundsChoice::Explicit;            ///< The compiled engine's bounds checks.
    CpuFeatureChoice cpuFeatures = CpuFeatureChoice::Native; ///< Whose CPU features the compiled engine uses.
    LoadLimits load {};                                      ///< The limits of loading a module.
    /// The dispatch the interpreter lowers code for (EngineConfig::dispatch): one of availableDispatches()
    /// (the engine's constructor checks it). Part of the identity of the interpreter alone.
    interpreter::Dispatch dispatch = interpreter::bestDispatch();
    /// What the compiled engine tells a profiler (EngineConfig::profilerOutput); never part of the identity.
    execution::ProfilerOutput profilerOutput = execution::ProfilerOutput::None;
    /// Where that output goes (EngineConfig::profilerSink); never part of the identity.
    std::shared_ptr<execution::IProfilerSink> profilerSink = nullptr;
};

/// What chooseEngine() reads about the host: borrowed, and they outlive the call.
struct EngineChoiceEnvironment
{
    execution::ICpuFeatureProbe const& cpuProbe;    ///< The CPU features compiled code may use.
    execution::IPageSizeProbe const& pageSizeProbe; ///< The page size guard pages are laid out in.
    IFaultHandlerProvider& faultHandlers;           ///< The process's guest-fault handler.
};

/// Why chooseEngine() refused a request.
enum class EngineChoiceError : uint8_t
{
    GuardPagesNeedCompiledEngine, ///< Guard pages were asked for an engine other than the compiled one.
    FaultHandlerUnavailable,      ///< Guard pages were asked for, and the fault handler cannot be installed.
    IdentityNotCompiled,          ///< The identity names an engine that has no guard layout to rebuild.
    IdentityNotThisHost,          ///< The identity's architecture or ABI is not this host's.
    IdentityFeaturesNotCompiled,  ///< The identity's proposals are not a closed set within what this build
                                  ///< compiles.
    IdentityLayoutNotThisHost,    ///< The identity's guard layout is not one this host's pages can honour.
};

/// A refused choice: why, and for a fault handler that could not be had, what the handler said.
struct EngineChoiceFailure
{
    EngineChoiceError reason {}; ///< Why chooseEngine() refused.
    /// The handler's own reason, for FaultHandlerUnavailable; empty for every other refusal.
    std::optional<execution::FaultHandlerError> handlerError {};

    /// Two failures are equal when both fields are.
    [[nodiscard]] bool operator==(EngineChoiceFailure const&) const = default;
};

/// An engine's configuration and the inputs of the identity that configuration has, so that an identity a
/// key is derived from is the engine's own. The choice is the single owner of both: config.identityInputs()
/// is always @c inputs, so a field changed on @c config afterwards must be followed by recomputing it.
struct EngineChoice
{
    IdentityInputs inputs; ///< What identityOf() turns into the engine's identity.
    EngineConfig config;   ///< What the engine is constructed with.
};

/// The memory layout of guard pages on this host (D14): CMake selects the one definition that is linked,
/// HostLayoutRowDefault.cpp or HostLayoutRowFreeBsd.cpp.
/// @return WasmtimeParity on Linux, macOS and Windows; Capped on FreeBSD.
[[nodiscard]] runtime::LayoutRow hostLayoutRow() noexcept;

/// The proposals of @p chosen that the compiler compiles. Both sets are closed over their prerequisites, so
/// what they share is too.
/// @param chosen The proposals asked for.
/// @return The proposals of @p chosen within compiler::compiledFeatures().
[[nodiscard]] FeatureSet compiledPart(FeatureSet chosen) noexcept;

/// The configuration of the engine @p request asks for, and its identity's inputs: the one place knobs
/// become an EngineConfig, so that the tool, an embedder and Contour agree on an engine's identity.
///
/// The proposals are narrowed for the compiled engine to the language its compiler covers
/// (compiler::compiledFeatures()). Guard pages lay memories out as hostLayoutRow() says and ask
/// @p environment for the process's one fault handler, which explicit bounds never ask for. The
/// deterministic mode raises the native stack to what its store limits need.
/// @param request The knobs.
/// @param environment The CPU and page-size probes and the fault handler it reads.
/// @return The choice; or GuardPagesNeedCompiledEngine, FaultHandlerUnavailable.
[[nodiscard]] std::expected<EngineChoice, EngineChoiceFailure> chooseEngine(
    EngineChoiceRequest const& request, EngineChoiceEnvironment const& environment);

/// The configuration of the engine whose identity is @p identity, for a module that engine compiled (an
/// object's identity): every field of the identity as it names it, the guard pages with the layout it
/// recorded, so that identityOf() of the result's inputs is @p identity.
///
/// An identity is content of an object, so it is checked against this host and build before an engine is
/// configured from it: whatever it says that the Engine's constructor would assert is a refusal here, never
/// an abort. The result's configuration is always one Engine admits.
/// @param identity The identity to rebuild an engine of.
/// @param load The limits of loading a module.
/// @param environment The CPU and page-size probes and the fault handler it reads.
/// @return The choice; or IdentityNotCompiled for an identity that is not the compiled engine's,
///         IdentityNotThisHost for another architecture or ABI, IdentityFeaturesNotCompiled for proposals
///         this build does not compile (or that are not closed over their prerequisites),
///         IdentityLayoutNotThisHost for a guard layout the host's page size cannot honour,
///         FaultHandlerUnavailable. CPU features the host lacks are not a refusal: a load reports them
///         (EngineUnavailable{MissingCpuFeatures}).
[[nodiscard]] std::expected<EngineChoice, EngineChoiceFailure> chooseEngine(
    EngineIdentity const& identity, LoadLimits const& load, EngineChoiceEnvironment const& environment);

} // namespace isoline::api
