// SPDX-License-Identifier: Apache-2.0
//
// component.h: components loaded with keyed options, through the AOT cache where one is given, and described.
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Cache.hpp>
#include <isoline/c/detail/ComponentErrorRows.hpp>
#include <isoline/c/detail/ComponentHandles.hpp>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/Module.hpp>
#include <isoline/c/isoline.h>
#include <isoline/runtime/ContextSlot.hpp>

namespace component = isoline::component;
namespace detail = isoline::c::detail;

namespace isoline::c::detail
{

auto loadComponent(api::Engine const& engine,
                   component::api::ComponentConfig const& config,
                   std::span<std::byte const> bytes,
                   component::api::ICoreModuleLoader& loader) noexcept
    -> std::expected<component::api::Component, isoline_error_t*>
{
    auto validator = component::api::EngineCoreModuleValidator { engine };
    auto loaded = component::api::Component::load(engine, bytes, config, loader, validator);
    if (loaded)
        return *std::move(loaded);
    auto* const error = makeError(loaded.error());
    // A core module's refusal is the error's cause too, with the code its own load would have.
    if (auto const* const refused = std::get_if<component::api::CoreModuleLoadError>(&loaded.error()))
        return std::unexpected { withCause(error, makeError(refused->error)) };
    return std::unexpected { error };
}

} // namespace isoline::c::detail

namespace
{

/// An INVALID_ARGUMENT error saying @p message.
auto invalid(std::string_view message) noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
}

/// An UNKNOWN_OPTION error saying @p message.
auto unknown(std::string_view message) noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_UNKNOWN_OPTION, 0, message);
}

/// The immortal out-of-memory error.
auto outOfMemory() noexcept -> isoline_error_t*
{
    return detail::hostMemoryExhaustedError();
}

/// Loads core modules through the AOT cache (P17a's single cached path), and without it where the cache
/// fails to serve one, as `isoline run` does.
class CachedCoreModuleLoader final: public component::api::ICoreModuleLoader
{
  public:
    CachedCoreModuleLoader(std::shared_ptr<detail::EngineState const> engine, isoline_cache_t& cache) noexcept
        :
        _engine { std::move(engine) }, _cache { &cache }
    {
    }

    [[nodiscard]] auto load(component::api::CoreModuleKey /*key*/,
                            std::span<std::byte const> bytes,
                            std::span<isoline::runtime::ContextSlotImport const> contextSlots) noexcept
        -> std::expected<isoline::api::Module, isoline::api::LoadError> override
    {
        try
        {
            auto cached = detail::loadCached(_engine, *_cache, bytes, contextSlots);
            if (cached)
                return (*cached)->module;
            isoline_error_delete(cached.error());
        }
        catch (std::bad_alloc const&)
        {
            return std::unexpected { isoline::api::LoadError { isoline::api::HostMemoryExhausted {} } };
        }
        return _engine->engine.load(bytes, contextSlots, isoline::api::LoadCancellation {});
    }

  private:
    std::shared_ptr<detail::EngineState const> _engine;
    isoline_cache_t* _cache;
};

/// The name of @p described's entry @p index, written to @p outName and @p outLength.
auto nameAt(std::span<component::api::ExternDescription const> described,
            std::size_t index,
            char const** outName,
            std::size_t* outLength) noexcept -> isoline_error_t*
{
    if (index >= described.size())
        return detail::newError(ISOLINE_ERROR_OUT_OF_BOUNDS, 0, "the index is past the component's entries");
    std::string_view const name = described[index].name.str();
    *outName = name.data();
    *outLength = name.size();
    return nullptr;
}

} // namespace

isoline_error_t* ISOLINE_CALL isoline_component_options_new(isoline_component_options_t** outOptions) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outOptions == nullptr)
                return invalid("isoline_component_options_new: the out pointer is NULL");
            *outOptions = std::make_unique<isoline_component_options_t>().release();
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_component_options_delete(isoline_component_options_t* options) noexcept
{
    delete options;
}

isoline_error_t* ISOLINE_CALL isoline_component_options_set_feature(isoline_component_options_t* options,
                                                                    isoline_component_feature_t feature,
                                                                    isoline_feature_state_t state) noexcept
{
    if (options == nullptr)
        return invalid("isoline_component_options_set_feature: the options are NULL");
    auto const* const row = detail::componentFeatureRow(feature);
    if (row == nullptr)
        return unknown("no component feature has that number");
    if (state != ISOLINE_FEATURE_DISABLED && state != ISOLINE_FEATURE_ENABLED)
        return invalid("no feature state has that number");
    // The set has no removal: it is made again of every feature that stays on.
    auto features = component::ComponentFeatureSet::defaults();
    for (auto const& each: detail::CComponentFeatureRows)
        if ((each.feature == row->feature) ? state == ISOLINE_FEATURE_ENABLED
                                           : options->config.features.contains(each.feature))
            features = features.with(each.feature);
    options->config.features = features;
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_component_options_set_limit(isoline_component_options_t* options,
                                                                  isoline_component_limit_t limit,
                                                                  uint64_t value) noexcept
{
    if (options == nullptr)
        return invalid("isoline_component_options_set_limit: the options are NULL");
    auto const* const row = detail::componentLimitRow(limit);
    if (row == nullptr)
        return unknown("no component limit has that number");
    if (value > row->maximum)
        return invalid("the value is past the limit's width");
    row->set(options->config.limits, value);
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_component_options_set_cache(isoline_component_options_t* options,
                                                                  isoline_cache_t* cache) noexcept
{
    if (options == nullptr)
        return invalid("isoline_component_options_set_cache: the options are NULL");
    options->cache = cache;
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_component_new(wasm_engine_t* engine,
                                                    isoline_component_options_t const* options,
                                                    uint8_t const* bytes,
                                                    size_t size,
                                                    isoline_component_t** outComponent) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (engine == nullptr || outComponent == nullptr || (bytes == nullptr && size != 0))
                return invalid("isoline_component_new: an argument is NULL");
            auto const defaults = isoline_component_options_t {};
            auto const& chosen = options == nullptr ? defaults : *options;
            // A span of the caller's size, which the decoder checks against maxComponentBytes before it reads
            // a byte: a lying size over a short buffer is refused, never read.
            auto const span = detail::bytesOf(bytes, size);
            auto uncached = component::api::EngineCoreModuleLoader { detail::engineOf(*engine) };
            auto cached =
                chosen.cache == nullptr
                    ? std::optional<CachedCoreModuleLoader> {}
                    : std::optional<CachedCoreModuleLoader> { std::in_place, engine->state, *chosen.cache };
            auto& loader = cached ? static_cast<component::api::ICoreModuleLoader&>(*cached)
                                  : static_cast<component::api::ICoreModuleLoader&>(uncached);
            auto loaded = detail::loadComponent(detail::engineOf(*engine), chosen.config, span, loader);
            if (!loaded)
                return loaded.error();
            *outComponent =
                std::make_unique<isoline_component_t>(isoline_component_t { .component = *std::move(loaded),
                                                                            .engine = engine->state,
                                                                            .config = chosen.config })
                    .release();
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_component_delete(isoline_component_t* component) noexcept
{
    delete component;
}

size_t ISOLINE_CALL isoline_component_import_count(isoline_component_t const* component) noexcept
{
    return component == nullptr ? 0 : component->component.imports().size();
}

size_t ISOLINE_CALL isoline_component_export_count(isoline_component_t const* component) noexcept
{
    return component == nullptr ? 0 : component->component.exports().size();
}

isoline_error_t* ISOLINE_CALL isoline_component_import_name(isoline_component_t const* component,
                                                            size_t index,
                                                            char const** outName,
                                                            size_t* outLength) noexcept
{
    if (component == nullptr || outName == nullptr || outLength == nullptr)
        return invalid("isoline_component_import_name: an argument is NULL");
    return nameAt(component->component.imports(), index, outName, outLength);
}

isoline_error_t* ISOLINE_CALL isoline_component_export_name(isoline_component_t const* component,
                                                            size_t index,
                                                            char const** outName,
                                                            size_t* outLength) noexcept
{
    if (component == nullptr || outName == nullptr || outLength == nullptr)
        return invalid("isoline_component_export_name: an argument is NULL");
    return nameAt(component->component.exports(), index, outName, outLength);
}

void ISOLINE_CALL isoline_component_hash(isoline_component_t const* component, uint8_t outHash[32]) noexcept
{
    if (component == nullptr || outHash == nullptr)
        return;
    auto const& hash = component->component.hash();
    for (auto const index: std::views::iota(std::size_t { 0 }, hash.size()))
        outHash[index] = static_cast<uint8_t>(hash[index]);
}

char const* ISOLINE_CALL isoline_component_feature_name(isoline_component_feature_t feature) noexcept
{
    auto const* const row = detail::componentFeatureRow(feature);
    // ComponentFeatureTable's names are string literals, NUL-terminated after their view.
    return row == nullptr
               ? nullptr
               : component::ComponentFeatureTable[static_cast<std::size_t>(row->feature)].name.data();
}

char const* ISOLINE_CALL isoline_component_limit_name(isoline_component_limit_t limit) noexcept
{
    auto const* const row = detail::componentLimitRow(limit);
    // LimitTable's names are string literals, NUL-terminated after their view.
    return row == nullptr ? nullptr : component::limitRow(row->limit).name.data();
}
