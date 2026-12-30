// SPDX-License-Identifier: Apache-2.0
#pragma once

// The sealing seams of the compiled engine (P8 D11): not installed and not exported by module isoline
// (isoline_core's PRIVATE sources, outside its header set), since they turn bytes into sealed, executable
// code with no check of where the bytes came from. Engine::load(), Engine::loadPrecompiled() and
// Engine::precompile() reach them, after the MAC or the trusted channel; the engine's own tests call them
// directly.

#include <expected>
#include <memory>
#include <span>

#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/Profiler.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::api::engines
{

/// What sealedCodeOf() makes a module's code of.
struct SealedCodeInput
{
    validate::ValidatedModule const& module; ///< The module the code was compiled from.
    EngineConfig const& config;              ///< The engine's configuration.
    /// The code's metadata (not null). Where it holds its bytes (@p sealed is null), they are released once
    /// sealed: the sealed copy is the module's code, a second one would only stay alive beside it.
    std::shared_ptr<compiler::CompiledCode> code;
    /// What seals @p code's bytes when @p sealed is null; the engine's (Engine's constructor gives every
    /// compiled engine one).
    execution::ICodeMemory& memory;
    /// The code, sealed straight from a compile's code buffer; null where @p code holds its bytes, which
    /// @p memory then seals.
    std::unique_ptr<execution::ISealedCode> sealed;
    /// Where the sealed code is told of; null for none (EngineConfig::profilerOutput None).
    std::shared_ptr<execution::IProfilerSink> profiler;
};

/// The one route from compiled code to the code a Module holds, shared by a fresh compile and a load of
/// precompiled code, so that both run the same: the code sealed (unless it is, and then its bytes released),
/// registered with the engine's fault handler in guard mode (CompiledModuleCode::create()), then told to the
/// profiler.
/// @param input The code and what it is sealed for.
/// @return The code; or PrecompiledRefused{FaultHandlerMissing} for guard-page code on an engine without a
///         fault handler (before any seal), EngineUnavailable where sealing or registering it was refused, or
///         the profiler's refusal.
[[nodiscard]] CodeOutcome sealedCodeOf(SealedCodeInput input);

/// The compiled engine's code of @p module under @p config, its bytes held and nothing sealed: what
/// Engine::precompile() writes into a payload. The host is checked first, as for a load
/// (checkCompiledHere()).
/// @param module The module.
/// @param contextSlots Its imports compiled as context slot accesses (Engine::precompileWithProof()).
/// @param config A compiled engine's configuration.
/// @param identity @p config's identity (EngineConfig::identity()), which the compile is configured by.
/// @return The code; or why the host or the compiler refused it.
[[nodiscard]] std::expected<compiler::CompiledCode, LoadError> precompiledCodeOf(
    validate::ValidatedModule const& module,
    std::span<runtime::ContextSlotImport const> contextSlots,
    EngineConfig const& config,
    EngineIdentity const& identity);

} // namespace isoline::api::engines
