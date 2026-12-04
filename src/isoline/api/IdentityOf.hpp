// SPDX-License-Identifier: Apache-2.0
#pragma once

// The one computation of an EngineIdentity (P8 D1), in isoline_identity: standard-library only, like
// EngineIdentity.hpp, and held to it by the same lint.

#include <optional>

#include <isoline/Features.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/SpectreGuard.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/interpreter/DispatchKind.hpp>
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
};

/// The canonical target of the interpreted engines, whose code depends on no target: every interpreting
/// engine's identity names it, whatever target its inputs name.
inline constexpr compiler::machine::TargetDescription InterpretedTarget {};

/// The identity of an engine of @p inputs: the only function that builds one, which EngineConfig::identity()
/// calls too. Each input the engine's code does not depend on (engines::EngineUseTable) takes
/// EngineIdentity's default: an interpreting engine has InterpretedTarget, no layout, the default guard and
/// caps; only the interpreter keeps its dispatch.
/// @param inputs The engine's settings.
/// @return Its identity.
[[nodiscard]] EngineIdentity identityOf(IdentityInputs const& inputs) noexcept;

} // namespace isoline::api
