// SPDX-License-Identifier: Apache-2.0
//
// module.h: modules loaded and validated by an engine, and obtained into a store of its identity.
#include <isoline/c/detail/Module.hpp>

#include <cstddef>
#include <memory>
#include <span>
#include <variant>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

namespace isoline::c::detail
{

auto loadModule(api::Engine const& engine, uint8_t const* bytes, std::size_t size)
    -> std::expected<api::Module, isoline_error_t*>
{
    // A span of the caller's size, which load() checks against the module byte limit before it reads a byte
    // (api::LoadLimits::maxModuleBytes): a lying size over a short buffer is refused, never read.
    auto const input = size == 0
                           ? std::span<std::byte const> {}
                           : std::span<std::byte const> { reinterpret_cast<std::byte const*>(bytes), size };
    auto loaded = engine.load(input);
    if (loaded)
        return *std::move(loaded);
    auto* const error = makeError(loaded.error());
    if (auto const feature = api::requiredFeature(loaded.error());
        feature && error->lifetime == ErrorLifetime::Owned
        && std::holds_alternative<std::monostate>(error->extra))
        error->extra = *feature;
    return std::unexpected { error };
}

} // namespace isoline::c::detail

namespace detail = isoline::c::detail;

namespace
{

/// An INVALID_ARGUMENT error saying @p message.
auto invalid(std::string_view message) noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
}

/// The immortal out-of-memory error.
auto outOfMemory() noexcept -> isoline_error_t*
{
    return detail::hostMemoryExhaustedError();
}

} // namespace

isoline_error_t* ISOLINE_CALL isoline_module_new(wasm_engine_t* engine,
                                                 uint8_t const* bytes,
                                                 size_t size,
                                                 wasm_module_t** outModule) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (engine == nullptr || outModule == nullptr || (bytes == nullptr && size != 0))
                return invalid("isoline_module_new: an argument is NULL");
            auto module = detail::loadModule(detail::engineOf(*engine), bytes, size);
            if (!module)
                return module.error();
            *outModule = std::make_unique<wasm_module_t>(
                             std::make_shared<isoline::api::Module const>(*std::move(module)))
                             .release();
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_module_validate(wasm_engine_t* engine,
                                                      uint8_t const* bytes,
                                                      size_t size) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (engine == nullptr || (bytes == nullptr && size != 0))
                return invalid("isoline_module_validate: an argument is NULL");
            auto const module = detail::loadModule(detail::engineOf(*engine), bytes, size);
            return module ? nullptr : module.error();
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_module_obtain(wasm_store_t* store,
                                                    wasm_shared_module_t const* shared,
                                                    wasm_module_t** outModule) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (store == nullptr || shared == nullptr || outModule == nullptr)
                return invalid("isoline_module_obtain: an argument is NULL");
            if (store->context->isDeleted())
                return detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the store is deleted");
            if (shared->module->engine() != store->context->engine().engine.identity())
                return detail::makeError(isoline::api::EngineMismatch {});
            *outModule = std::make_unique<wasm_module_t>(shared->module).release();
            return nullptr;
        },
        outOfMemory);
}
