// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <utility>

#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::api::testing
{

/// Test-only access to what an api::Module keeps from the embedder: the validated module its
/// descriptions point into, and its engine's code; and the validated module an api::ValidationProof holds.
/// Not part of the embedding API.
struct ModuleAccess
{
    /// The validated module @p module describes.
    /// @param module The module.
    /// @return Its validated module, shared with every copy of @p module.
    [[nodiscard]] static std::shared_ptr<validate::ValidatedModule const> const& validatedOf(
        Module const& module) noexcept
    {
        return module.validated();
    }

    /// The validated module @p proof vouches for.
    /// @param proof The proof.
    /// @return Its validated module, shared with every module loaded with it.
    [[nodiscard]] static std::shared_ptr<validate::ValidatedModule const> const& validatedOf(
        ValidationProof const& proof) noexcept
    {
        return proof._module;
    }

    /// The code @p module's engine made of it, which every instance of it runs.
    /// @param module The module.
    /// @return Its code; null for the reference engine's, which runs the validated module itself.
    [[nodiscard]] static std::shared_ptr<runtime::ModuleCode const> const& codeOf(
        Module const& module) noexcept
    {
        return module.code();
    }

    /// @p module with @p code in place of its engine's: what a case hands a store to see how it treats code
    /// its engine could have made but does not yet (a module marked wide before any v128 compiles).
    /// @param module The module whose validated module and engine identity it keeps.
    /// @param code The code it runs instead.
    /// @return The rewrapped module; @p module is unchanged.
    [[nodiscard]] static Module withCode(Module const& module,
                                         std::shared_ptr<runtime::ModuleCode const> code)
    {
        auto const slots = module.contextSlots();
        return Module { Module::Key {},
                        module.validated(),
                        module.engine(),
                        std::move(code),
                        { slots.begin(), slots.end() } };
    }

    /// The module an engine of @p engine would make of @p validated and @p code.
    /// @param validated The validated module.
    /// @param engine The engine's identity.
    /// @param code Its code; null for the reference engine.
    /// @return The module.
    [[nodiscard]] static Module moduleOf(std::shared_ptr<validate::ValidatedModule const> validated,
                                         EngineIdentity const& engine,
                                         std::shared_ptr<runtime::ModuleCode const> code)
    {
        return Module { Module::Key {}, std::move(validated), engine, std::move(code), {} };
    }
};

} // namespace isoline::api::testing
