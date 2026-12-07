// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/RunnableHere.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileConfig.hpp>

namespace isoline::api
{

compiler::CompileConfig compileConfigOf(EngineIdentity const& identity)
{
    // Every argument named, none defaulted: what the identity does not carry would otherwise compile under
    // a default the identity cannot tell apart.
    auto config = compiler::CompileConfig {
        identity.target,
        identity.mode,
        identity.spectre,
        identity.compileLimits,
        identity.guardLayout ? compiler::BoundsMode::GuardPages : compiler::BoundsMode::Explicit,
        identity.guardLayout.value_or(runtime::MemoryLayout {}),
        // No engine compiles threads yet (CompilerFeatureTable's Threads row), so no module of one has an
        // observer-only site, and both settings compile it alike: the identity carries the setting once
        // P21b's targets select the atomics (Task 18, the P8 key row).
        compiler::ObserverPolls::Omitted,
    };
    // Exact arity (P8 D2): a field added to CompileConfig fails to compile here until the identity carries it
    // and the constructor call above sets it from there.
    [[maybe_unused]] auto const& [target, mode, spectre, limits, boundsMode, layout, observerPolls] = config;
    return config;
}

} // namespace isoline::api
