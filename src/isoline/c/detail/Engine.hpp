// SPDX-License-Identifier: Apache-2.0
//
// What engine.h's opaque objects are: engine options, which become an api::EngineChoiceRequest; an engine,
// shared by its modules and stores; and wasm.h's config, which holds options.
#pragma once

#include <array>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineChoice.hpp>
#include <isoline/c/detail/EngineRows.hpp>
#include <isoline/c/isoline.h>
#include <isoline/cache/MacKey.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::c::detail
{

/// An engine of the C API, as its modules and stores share it: the C++ engine, the engine the embedder asked
/// for, resolved, and the C layer's own limits.
struct EngineState
{
    api::Engine engine; ///< The engine.
    isoline_execution_engine_t cEngine =
        ISOLINE_EXECUTION_ENGINE_DEFAULT; ///< Its engine, resolved: never the default.
    uint64_t maxForeignObjects = 0;       ///< The foreign objects each of its stores may hold.
    /// What it seals serialized modules with and verifies them under (D10): the options' cache key, else a
    /// key drawn at random when the engine was made, so that its modules round-trip within the process.
    cache::MacKey serializationKey;
};

/// The engine choice request @p options give: the engine resolved (the default is the host's fastest, as
/// `isoline run` resolves it), explicit bounds, and the CPU features of the choice (explicit ones, which the
/// engine choice has no form of, are set afterwards by makeEngineState()).
/// @param options The options.
/// @return The request.
[[nodiscard]] auto requestOf(isoline_engine_options_t const& options) -> api::EngineChoiceRequest;

/// The engine @p options describe, built through api::chooseEngine() as the command line builds one.
/// @param options The options.
/// @return The engine; or the error it was refused with (UNMET_FEATURE_PREREQUISITE, ENGINE_UNAVAILABLE,
///         CPU_FEATURES_MISSING), owned by the caller. Throws std::bad_alloc when the host has no memory.
[[nodiscard]] auto makeEngineState(isoline_engine_options_t const& options)
    -> std::expected<std::shared_ptr<EngineState const>, isoline_error_t*>;

/// The C++ engine of @p engine.
[[nodiscard]] auto engineOf(wasm_engine_t const& engine) noexcept -> api::Engine const&;

} // namespace isoline::c::detail

/// Engine options (engine.h): what an api::EngineChoiceRequest is made of, and the C layer's own.
struct isoline_engine_options_t
{
    std::optional<isoline::runtime::ExecutionEngine> engine {}; ///< The engine asked for; none: the default.
    isoline::runtime::ExecutionMode mode = isoline::runtime::ExecutionMode::Production; ///< Its mode.
    isoline::FeatureSet features = isoline::FeatureSet::wasm3();                        ///< Its proposals.
    /// Whose CPU features: the choice's row, as its setter found it.
    isoline::c::detail::CpuFeatureChoiceRow cpuChoice =
        isoline::c::detail::CpuFeatureChoiceRows[ISOLINE_CPU_FEATURES_HOST_PROBE];
    isoline::compiler::machine::CpuFeatures explicitCpuFeatures {};       ///< Those given, for EXPLICIT.
    isoline::c::detail::LimitValues limits {};                            ///< The limits of its stores.
    uint64_t maxModuleBytes = isoline::api::LoadLimits {}.maxModuleBytes; ///< The largest module it loads.
    /// The key its engine seals serialized modules with (isoline_engine_options_set_cache_key()); none: the
    /// engine draws one.
    std::optional<std::array<std::byte, isoline::cache::MacKey::Bytes>> cacheKey {};
};

/// wasm.h's engine: a share of the engine, which its modules and stores keep alive.
struct wasm_engine_t
{
    std::shared_ptr<isoline::c::detail::EngineState const> state; ///< The engine; never null.
};

/// wasm.h's config: the options wasm_engine_new_with_config() makes its engine of.
struct wasm_config_t
{
    isoline_engine_options_t
        options {}; ///< The options; the defaults until isoline_config_set_engine_options().
};

/// What an engine set up on one thread (isoline_engine_prepare_thread()).
struct isoline_thread_preparation_t
{
    isoline::api::ThreadPreparation token; ///< The engine's token.
};
