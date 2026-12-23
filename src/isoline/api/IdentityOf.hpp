// SPDX-License-Identifier: Apache-2.0
#pragma once

// The one computation of an EngineIdentity (P8 D1), in isoline_identity: standard-library only, like
// EngineIdentity.hpp, and held to it by the same lint.

#include <optional>

#include <isoline/Features.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/ObserverPolls.hpp>
#include <isoline/compiler/RowContextEntry.hpp>
#include <isoline/compiler/SpectreGuard.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/interpreter/DispatchKind.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>

namespace isoline::api
{

/// What an embedder knows of an engine without constructing one: its settings, with the target and the
/// layout as the embedder computes them (its own HostCpuFeatureProbe or named CPU features, its own
/// HostPageSizeProbe and runtime::layoutOf()). identityOf() canonicalizes it.
struct IdentityInputs
{
    ExecutionEngine engine = ExecutionEngine::Reference;              ///< The engine.
    ExecutionMode mode = ExecutionMode::Production;                   ///< Its mode.
    FeatureSet features {};                                           ///< Its feature set.
    compiler::SpectreGuard spectre = compiler::SpectreGuard::Enabled; ///< The compiled engine's guard.
    compiler::CompileLimits compileLimits {};                         ///< The compiled engine's caps.
    compiler::machine::TargetDescription target {};                   ///< The compiled engine's target.
    /// The compiled engine's guard-page layout; none for explicit bounds checks.
    std::optional<runtime::MemoryLayout> guardLayout {};
    /// The interpreter's dispatch.
    interpreter::Dispatch dispatch = interpreter::Dispatch::Switch;
    /// Whether the compiled engine emits the observer-only poll sites.
    compiler::ObserverPolls observerPolls = compiler::ObserverPolls::Omitted;
    /// Whether the compiled engine's Spectre clamps are followed by a speculation barrier.
    compiler::SpeculationBarrier speculationBarrier = compiler::SpeculationBarrier::None;
    /// How the compiled engine's calls through a dispatch row enter the row's context.
    compiler::RowContextEntry rowContextEntry = compiler::RowContextEntry::SameInstanceKept;
    /// Whether the interpreter lowers debug code.
    runtime::DebugCode debugCode = runtime::DebugCode::Omitted;
};

/// The canonical target of the interpreted engines, whose code depends on no target: every interpreting
/// engine's identity names it, whatever target its inputs name.
inline constexpr compiler::machine::TargetDescription InterpretedTarget {};

/// The proposals of @p chosen that the compiler compiles. Both sets are closed over their prerequisites, so
/// what they share is too.
/// @param chosen The proposals asked for.
/// @return The proposals of @p chosen within compiler::compiledFeatures().
[[nodiscard]] FeatureSet compiledPart(FeatureSet chosen) noexcept;

/// The memory layout of guard pages on this host (D14): CMake selects the one definition that is linked,
/// HostLayoutRowDefault.cpp or HostLayoutRowFreeBsd.cpp. What chooseEngine() lays guard pages out by, and
/// what an embedder computes the same layout with (runtime::layoutOf()).
/// @return WasmtimeParity on Linux, macOS and Windows; Capped on FreeBSD.
[[nodiscard]] runtime::LayoutRow hostLayoutRow() noexcept;

/// The target the compiled engine generates code for on this host: this build's architecture and
/// operating-system ABI (HostTarget.hpp's; x86-64's where no architecture is the host's), with @p features.
/// What EngineConfig::identityInputs() names, and what an embedder names alike.
/// @param features The CPU features the code may use: a probe's, or none for the architecture's baseline.
/// @return The target.
[[nodiscard]] compiler::machine::TargetDescription hostTarget(
    compiler::machine::CpuFeatures features) noexcept;

/// The identity of an engine of @p inputs: the only function that builds one, which EngineConfig::identity()
/// calls too. Each input the engine's code does not depend on (engines::EngineUseTable) takes
/// EngineIdentity's default: an interpreting engine has InterpretedTarget, no layout, the default guard and
/// caps; only the interpreter keeps its dispatch and its DebugCode. A compiled engine's features are narrowed
/// to what its compiler compiles (compiledPart()), as chooseEngine() narrows the engine's own: an embedder
/// that names the proposals it asked for computes the identity of the engine those proposals configure.
/// @param inputs The engine's settings.
/// @return Its identity.
[[nodiscard]] EngineIdentity identityOf(IdentityInputs const& inputs) noexcept;

} // namespace isoline::api
