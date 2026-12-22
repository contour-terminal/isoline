// SPDX-License-Identifier: Apache-2.0
//
// engine.h: keyed engine options, engines built through the engine choice the command line uses, their
// limits, availability and thread preparation.
#include <isoline/api/Engine.hpp>

#include <core/Random.hpp>

#include <algorithm>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/api/EngineChoice.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/c/detail/EngineRows.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/isoline.h>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/PageSizeProbe.hpp>

namespace isoline::c::detail
{

namespace
{
    /// The fault-handler provider of the C API's engine choice: the C API asks for explicit bounds alone,
    /// so the choice never asks it, and the library installs no signal handler (plan P17a, D12).
    class NoFaultHandlers final: public api::IFaultHandlerProvider
    {
      public:
        [[nodiscard]] auto handler() -> api::FaultHandlerResult override
        {
            return std::unexpected { execution::FaultHandlerError::InstallRefused };
        }
    };

    /// What the engine choice reads about the host: its CPU and page-size probes, and no fault handler.
    /// @return The environment, of process-lifetime objects.
    [[nodiscard]] auto hostEnvironment() -> api::EngineChoiceEnvironment
    {
        static auto const cpuProbe = execution::HostCpuFeatureProbe {};
        static auto const pageSizeProbe = execution::HostPageSizeProbe {};
        static auto faultHandlers = NoFaultHandlers {};
        return api::EngineChoiceEnvironment { .cpuProbe = cpuProbe,
                                              .pageSizeProbe = pageSizeProbe,
                                              .faultHandlers = faultHandlers };
    }

    /// An INVALID_ARGUMENT error saying @p message.
    [[nodiscard]] auto invalid(std::string_view message) noexcept -> isoline_error_t*
    {
        return newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
    }

    /// An UNKNOWN_OPTION error saying @p message.
    [[nodiscard]] auto unknown(std::string_view message) noexcept -> isoline_error_t*
    {
        return newError(ISOLINE_ERROR_UNKNOWN_OPTION, 0, message);
    }

    /// The row of the C constant @p value in @p rows, by its column @p column.
    template <typename Row, std::size_t Count, typename Value>
    [[nodiscard]] auto rowOf(std::array<Row, Count> const& rows, Value Row::* column, Value value) noexcept
        -> Row const*
    {
        return findRow(rows, column, value);
    }

    /// The configuration of the engine @p options describe, and the engine the embedder asked for, resolved.
    struct ChosenConfig
    {
        api::EngineConfig config;           ///< The configuration.
        isoline_execution_engine_t cEngine; ///< The engine, resolved.
    };

    /// The configuration @p options describe, checked as the Engine's constructor checks it, so that every
    /// refusal is a value.
    [[nodiscard]] auto chooseConfig(isoline_engine_options_t const& options)
        -> std::expected<ChosenConfig, isoline_error_t*>
    {
        auto const request = requestOf(options);
        if (auto const closed = request.features.checkPrerequisites(); !closed)
            return std::unexpected { makeError(closed.error()) };
        auto chosen = api::chooseEngine(request, hostEnvironment());
        if (!chosen)
            return std::unexpected { makeError(chosen.error()) };
        auto config = std::move(chosen->config);
        auto const isCompiled = config.engine == runtime::ExecutionEngine::Compiled;
        if (isCompiled
            && rowOf(CpuFeatureChoiceRows, &CpuFeatureChoiceRow::cChoice, options.cpuChoice)->source
                   == CpuFeatureSource::Explicit)
            config.cpuFeatures = options.explicitCpuFeatures;
        if (isCompiled)
            if (auto const here = api::checkCompiledHere(config); !here)
                return std::unexpected { makeError(here.error()) };
        // The engine choice narrows the compiled engine's proposals, each closed over its prerequisites, and
        // sizes the deterministic grant: what the engine's constructor checks holds. Checked all the same, so
        // that a choice that drifts is refused rather than asserted.
        if (auto const closed = config.features.checkPrerequisites(); !closed)
            return std::unexpected { makeError(closed.error()) };
        auto const* const row = api::engines::rowOf(config.engine);
        if (row == nullptr || !row->admits(config))
            return std::unexpected { newError(
                ISOLINE_ERROR_ENGINE_UNAVAILABLE,
                0,
                "the engine does not admit the configuration the options give") };
        auto const cEngine = std::ranges::find(ExecutionEngineRows,
                                               std::optional { config.engine },
                                               &ExecutionEngineRow::engine)
                                 ->cEngine;
        return ChosenConfig { .config = std::move(config), .cEngine = cEngine };
    }
} // namespace

auto requestOf(isoline_engine_options_t const& options) -> api::EngineChoiceRequest
{
    auto const* const engineRow = rowOf(ExecutionEngineRows, &ExecutionEngineRow::cEngine, options.engine);
    auto const* const choiceRow =
        rowOf(CpuFeatureChoiceRows, &CpuFeatureChoiceRow::cChoice, options.cpuChoice);
    return api::EngineChoiceRequest {
        .features = options.features,
        .engine = engineRow->engine.value_or(api::bestExecutionEngine().engine),
        .mode = options.mode,
        .bounds = api::BoundsChoice::Explicit,
        .cpuFeatures = choiceRow->choice,
        .load = api::LoadLimits { .maxModuleBytes = options.maxModuleBytes },
        .store = options.limits.store,
    };
}

auto makeEngineState(isoline_engine_options_t const& options)
    -> std::expected<std::shared_ptr<EngineState const>, isoline_error_t*>
{
    auto chosen = chooseConfig(options);
    if (!chosen)
        return std::unexpected { chosen.error() };
    auto key =
        options.cacheKey
            ? cache::MacKey::fromBytes(*options.cacheKey)
            : std::expected<cache::MacKey, cache::KeyError> { cache::MacKey::generate(core::systemRandom()) };
    // A key of the options' is MacKey::Bytes long by its type: fromBytes() cannot refuse it.
    if (!key)
        return std::unexpected {
            newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, "the cache key is not 32 bytes")
        }; // uncovered(fixed-size-key)
    return std::make_shared<EngineState const>(api::Engine { std::move(chosen->config) },
                                               chosen->cEngine,
                                               options.limits.maxForeignObjects,
                                               *std::move(key));
}

auto engineOf(wasm_engine_t const& engine) noexcept -> api::Engine const&
{
    return engine.state->engine;
}

} // namespace isoline::c::detail

namespace detail = isoline::c::detail;

namespace
{

/// The immortal out-of-memory error: what a function returns when it cannot allocate.
auto outOfMemory() noexcept -> isoline_error_t*
{
    return detail::hostMemoryExhaustedError();
}

} // namespace

isoline_error_t* ISOLINE_CALL isoline_engine_options_new(isoline_engine_options_t** outOptions) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outOptions == nullptr)
                return detail::invalid("isoline_engine_options_new: the out parameter is NULL");
            *outOptions = std::make_unique<isoline_engine_options_t>().release();
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_engine_options_delete(isoline_engine_options_t* options) noexcept
{
    delete options;
}

isoline_error_t* ISOLINE_CALL isoline_engine_options_set_cache_key(isoline_engine_options_t* options,
                                                                   uint8_t const* key,
                                                                   size_t size) noexcept
{
    if (options == nullptr || key == nullptr)
        return detail::invalid("isoline_engine_options_set_cache_key: an argument is NULL");
    if (size != isoline::cache::MacKey::Bytes)
        return detail::invalid("the cache key is not 32 bytes");
    auto& kept = options->cacheKey.emplace();
    std::ranges::copy(std::as_bytes(std::span { key, size }), kept.begin());
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_engine_options_set_engine(isoline_engine_options_t* options,
                                                                isoline_execution_engine_t engine) noexcept
{
    if (options == nullptr)
        return detail::invalid("isoline_engine_options_set_engine: the options are NULL");
    if (detail::findRow(detail::ExecutionEngineRows, &detail::ExecutionEngineRow::cEngine, engine) == nullptr)
        return detail::invalid("no engine has that number");
    options->engine = engine;
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_engine_options_set_mode(isoline_engine_options_t* options,
                                                              isoline_execution_mode_t mode) noexcept
{
    if (options == nullptr)
        return detail::invalid("isoline_engine_options_set_mode: the options are NULL");
    auto const* const row =
        detail::findRow(detail::ExecutionModeRows, &detail::ExecutionModeRow::cMode, mode);
    if (row == nullptr)
        return detail::invalid("no mode has that number");
    options->mode = row->mode;
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_engine_options_set_feature_set(isoline_engine_options_t* options,
                                                                     isoline_feature_set_t set) noexcept
{
    if (options == nullptr)
        return detail::invalid("isoline_engine_options_set_feature_set: the options are NULL");
    auto const* const row = detail::findRow(detail::FeatureSetRows, &detail::FeatureSetRow::cSet, set);
    if (row == nullptr)
        return detail::invalid("no feature set has that number");
    options->features = row->set;
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_engine_options_set_feature(isoline_engine_options_t* options,
                                                                 isoline_feature_t feature,
                                                                 isoline_feature_state_t state) noexcept
{
    if (options == nullptr)
        return detail::invalid("isoline_engine_options_set_feature: the options are NULL");
    auto const* const row = detail::featureRow(feature);
    if (row == nullptr)
        return detail::unknown("no proposal has that number");
    switch (state)
    {
        case ISOLINE_FEATURE_DISABLED:
            options->features = options->features.without(row->feature);
            return nullptr;
        case ISOLINE_FEATURE_ENABLED:
            options->features = options->features.with(row->feature);
            return nullptr;
        default: return detail::invalid("no feature state has that number");
    }
}

isoline_error_t* ISOLINE_CALL
isoline_engine_options_add_prerequisites(isoline_engine_options_t* options) noexcept
{
    if (options == nullptr)
        return detail::invalid("isoline_engine_options_add_prerequisites: the options are NULL");
    options->features = options->features.withPrerequisites();
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_engine_options_set_limit(isoline_engine_options_t* options,
                                                               isoline_limit_t limit,
                                                               uint64_t value) noexcept
{
    if (options == nullptr)
        return detail::invalid("isoline_engine_options_set_limit: the options are NULL");
    auto const* const row = detail::limitRow(limit);
    if (row == nullptr)
        return detail::unknown("no limit has that number");
    if (value > row->maximum)
        return detail::invalid("the value is past the limit's width");
    row->set(options->limits, value);
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_engine_options_set_module_byte_limit(isoline_engine_options_t* options,
                                                                           uint64_t bytes) noexcept
{
    if (options == nullptr)
        return detail::invalid("isoline_engine_options_set_module_byte_limit: the options are NULL");
    options->maxModuleBytes = bytes;
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_engine_options_set_cpu_features(isoline_engine_options_t* options,
                                                                      isoline_cpu_feature_choice_t choice,
                                                                      isoline_cpu_feature_t const* features,
                                                                      size_t count) noexcept
{
    if (options == nullptr)
        return detail::invalid("isoline_engine_options_set_cpu_features: the options are NULL");
    auto const* const row =
        detail::findRow(detail::CpuFeatureChoiceRows, &detail::CpuFeatureChoiceRow::cChoice, choice);
    if (row == nullptr)
        return detail::invalid("no CPU-feature choice has that number");
    if (features == nullptr && count != 0)
        return detail::newError(
            ISOLINE_ERROR_INVALID_ARGUMENT, 0, "the CPU features are NULL, their count not 0");
    if (row->source != detail::CpuFeatureSource::Explicit && count != 0)
        return detail::newError(
            ISOLINE_ERROR_INVALID_ARGUMENT, 0, "CPU features are given only with EXPLICIT");
    auto set = isoline::compiler::machine::CpuFeatures {};
    // Only with a count of 0 may the pointer be NULL, so the span is never made of NULL and a size.
    for (auto const key: count == 0 ? std::span<isoline_cpu_feature_t const> {}
                                    : std::span<isoline_cpu_feature_t const> { features, count })
    {
        auto const* const feature = detail::cpuFeatureRow(key);
        if (feature == nullptr)
            return detail::unknown("no CPU feature has that number");
        set = set.with(feature->feature);
    }
    options->cpuChoice = choice;
    options->explicitCpuFeatures = set;
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_engine_new(isoline_engine_options_t const* options,
                                                 wasm_engine_t** outEngine) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (options == nullptr || outEngine == nullptr)
                return detail::invalid("isoline_engine_new: an argument is NULL");
            auto state = detail::makeEngineState(*options);
            if (!state)
                return state.error();
            *outEngine = std::make_unique<wasm_engine_t>(std::move(*state)).release();
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL
isoline_config_set_engine_options(wasm_config_t* config, isoline_engine_options_t const* options) noexcept
{
    if (config == nullptr || options == nullptr)
        return detail::invalid("isoline_config_set_engine_options: an argument is NULL");
    config->options = *options;
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_engine_limit(wasm_engine_t const* engine,
                                                   isoline_limit_t limit,
                                                   uint64_t* outValue) noexcept
{
    if (engine == nullptr || outValue == nullptr)
        return detail::invalid("isoline_engine_limit: an argument is NULL");
    auto const* const row = detail::limitRow(limit);
    if (row == nullptr)
        return detail::unknown("no limit has that number");
    *outValue = row->get(detail::LimitValues { .store = engine->state->engine.config().store,
                                               .maxForeignObjects = engine->state->maxForeignObjects });
    return nullptr;
}

isoline_execution_engine_t ISOLINE_CALL isoline_engine_execution_engine(wasm_engine_t const* engine) noexcept
{
    return engine == nullptr ? isoline_execution_engine_t { ISOLINE_EXECUTION_ENGINE_DEFAULT }
                             : engine->state->cEngine;
}

isoline_error_t* ISOLINE_CALL isoline_engine_availability(isoline_execution_engine_t engine) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (detail::findRow(detail::ExecutionEngineRows, &detail::ExecutionEngineRow::cEngine, engine)
                == nullptr)
                return detail::invalid("no engine has that number");
            // What an engine of the defaults but this one would be refused with, made as isoline_engine_new()
            // makes it: the same checks, so the two never disagree.
            auto const chosen = detail::chooseConfig(isoline_engine_options_t { .engine = engine });
            return chosen ? nullptr : chosen.error();
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_engine_prepare_thread(
    wasm_engine_t const* engine, isoline_thread_preparation_t** outPreparation) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (engine == nullptr || outPreparation == nullptr)
                return detail::invalid("isoline_engine_prepare_thread: an argument is NULL");
            auto token = engine->state->engine.prepareThread();
            if (!token)
                return detail::makeError(token.error());
            *outPreparation = std::make_unique<isoline_thread_preparation_t>(std::move(*token)).release();
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_thread_preparation_delete(isoline_thread_preparation_t* preparation) noexcept
{
    delete preparation;
}

char const* ISOLINE_CALL isoline_limit_name(isoline_limit_t limit) noexcept
{
    auto const* const row = detail::limitRow(limit);
    return row == nullptr ? nullptr : row->name.data();
}

char const* ISOLINE_CALL isoline_feature_name(isoline_feature_t feature) noexcept
{
    auto const* const row = detail::featureRow(feature);
    // FeatureTable's names are string literals, NUL-terminated after their view.
    return row == nullptr ? nullptr
                          : isoline::FeatureTable[static_cast<std::size_t>(row->feature)].name.data();
}

bool ISOLINE_CALL isoline_error_feature(isoline_error_t const* error, isoline_feature_t* outFeature) noexcept
{
    auto const* const feature = error == nullptr ? nullptr : std::get_if<isoline::Feature>(&error->extra);
    if (feature == nullptr || outFeature == nullptr)
        return false;
    *outFeature = detail::CFeatureRows[static_cast<std::size_t>(*feature)].key;
    return true;
}

bool ISOLINE_CALL isoline_error_limit(isoline_error_t const* error, isoline_limit_t* outLimit) noexcept
{
    auto const* const limit =
        error == nullptr ? nullptr : std::get_if<isoline::runtime::Limit>(&error->extra);
    if (limit == nullptr || outLimit == nullptr)
        return false;
    *outLimit = detail::limitRow(*limit).key;
    return true;
}
