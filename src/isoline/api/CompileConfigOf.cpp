// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/RunnableHere.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileConfig.hpp>

namespace isoline::api
{

compiler::CompileConfig compileConfigOf(EngineIdentity const& identity)
{
    if (!identity.guardLayout)
        return compiler::CompileConfig {
            identity.target, identity.mode, identity.spectre, identity.compileLimits
        };
    return compiler::CompileConfig { identity.target,
                                     identity.mode,
                                     identity.spectre,
                                     identity.compileLimits,
                                     compiler::BoundsMode::GuardPages,
                                     *identity.guardLayout };
}

} // namespace isoline::api
