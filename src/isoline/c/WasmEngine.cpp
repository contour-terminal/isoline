// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's configs and engines: a config holds engine options (isoline_config_set_engine_options()), and an
// engine is made of them as isoline_engine_new() makes one; wasm.h has no channel for why one is refused,
// so a refusal is NULL.
#include <memory>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

namespace
{

/// The engine @p options describe, or NULL when it is refused or the host has no memory for it.
auto engineOrNull(isoline_engine_options_t const& options) -> wasm_engine_t*
{
    auto state = detail::makeEngineState(options);
    if (!state)
    {
        isoline_error_delete(state.error());
        return nullptr;
    }
    return std::make_unique<wasm_engine_t>(std::move(*state)).release();
}

} // namespace

wasm_config_t* wasm_config_new()
{
    return detail::boundary([] { return std::make_unique<wasm_config_t>().release(); },
                            [] { return static_cast<wasm_config_t*>(nullptr); });
}

void wasm_config_delete(wasm_config_t* config)
{
    detail::boundary([&] { delete config; }, [] {});
}

wasm_engine_t* wasm_engine_new()
{
    return detail::boundary([] { return engineOrNull(isoline_engine_options_t {}); },
                            [] { return static_cast<wasm_engine_t*>(nullptr); });
}

wasm_engine_t* wasm_engine_new_with_config(wasm_config_t* config)
{
    return detail::boundary(
        [&] {
            // The config is the engine's to take, refused or not.
            auto const owned = std::unique_ptr<wasm_config_t> { config };
            return engineOrNull(owned == nullptr ? isoline_engine_options_t {} : owned->options);
        },
        // The config was taken before anything could run out of memory, and is deleted by then.
        [] { return static_cast<wasm_engine_t*>(nullptr); });
}

void wasm_engine_delete(wasm_engine_t* engine)
{
    detail::boundary([&] { delete engine; }, [] {});
}
