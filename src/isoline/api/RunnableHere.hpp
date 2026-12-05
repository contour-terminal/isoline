// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>

#include <isoline/Features.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>

namespace isoline::api
{

/// What this host is, as checkIdentityRunnableHere() needs it: read by the embedder from its probes
/// (execution::ICpuFeatureProbe, execution::IPageSizeProbe) before any engine exists.
struct HostFacts
{
    /// This host's architecture and operating-system ABI, and its CPU's features.
    compiler::machine::TargetDescription host;
    uint64_t pageSize = 0;       ///< The page size guard layouts are whole multiples of (non-zero).
    FeatureSet compiledFeatures; ///< What the compiled engine compiles (compiler::compiledFeatures()).
};

/// Whether an engine is constructed with guard pages laid out as @p layout on pages of @p pageSize: the
/// layout is well-formed (runtime::isWellFormed()), its guard a non-zero whole number of pages, its
/// reservation a whole number of them. The one rule checkIdentityRunnableHere() and chooseEngine() both
/// apply.
/// @param layout The layout.
/// @param pageSize The host's page size.
/// @return Whether the Engine's constructor accepts it.
[[nodiscard]] bool layoutFitsPages(runtime::MemoryLayout const& layout, uint64_t pageSize) noexcept;

/// D10: what an Engine constructed from @p identity would Require, or a load of its code would refuse,
/// refused as a value before an engine exists (an `.isoline` names its own identity, and a home directory
/// shared between machines makes another machine's real input). In order: an identity of an interpreter
/// (NotCompiledEngine), another architecture or ABI (WrongTarget), features the compiled engine does not
/// compile or that are not closed over their prerequisites (UnsupportedFeatures), a guard layout that is
/// malformed or no whole number of pages (UnalignedGuard), CPU features the host lacks (MissingCpuFeatures,
/// naming them).
/// @param identity The identity an object names.
/// @param host This host.
/// @return Nothing where an engine of @p identity runs here; otherwise why not.
[[nodiscard]] std::expected<void, PrecompiledRefused> checkIdentityRunnableHere(
    EngineIdentity const& identity, HostFacts const& host) noexcept;

/// The configuration the compiled engine compiles code of @p identity under: its target, mode, Spectre
/// guard and compile limits, and guard pages of its layout where it has one. The one derivation the
/// compile (Engine::load(), Engine::precompile()) and the payload's decode (Engine::loadPrecompiled()) share.
/// Precondition (checked): @p identity's guard layout, if any, is well-formed (runtime::isWellFormed()), as
/// that of every identity an engine has.
/// @param identity A compiled engine's identity.
/// @return Its compile configuration.
[[nodiscard]] compiler::CompileConfig compileConfigOf(EngineIdentity const& identity);

} // namespace isoline::api
