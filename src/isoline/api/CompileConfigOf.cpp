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
        identity.observerPolls,
        identity.features,
        identity.speculationBarrier,
        identity.rowContextEntry,
    };
    // Exact arity (P8 D2): a field added to CompileConfig fails to compile here until the identity carries it
    // and the constructor call above sets it from there. The root policy is the mode's (P20 D6,
    // rootPolicyOf()), which the identity carries: no field of its own until P20b Task 25's key rows.
    [[maybe_unused]] auto const& [target,
                                  mode,
                                  spectre,
                                  limits,
                                  boundsMode,
                                  layout,
                                  observerPolls,
                                  features,
                                  speculationBarrier,
                                  rowContextEntry,
                                  rootPolicy] = config;
    return config;
}

} // namespace isoline::api
