// SPDX-License-Identifier: Apache-2.0
//
// Serialized modules (plan P17a, D10): a module's compiled code sealed under its engine's key, and loaded
// again only once its bytes verify under that key (docs/cache.md: nothing unverified reaches code memory),
// with the module validated again (check 8). wasm.h has no channel for why: an empty vector, or NULL.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Cache.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/detail/Module.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/detail/Vector.hpp>
#include <isoline/c/isoline.h>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>

namespace isoline::c::detail
{

auto loadVerified(api::Engine const& engine, cache::VerifiedObject const& object)
    -> std::expected<api::Module, api::LoadError>
{
    return engine.loadPrecompiled(object, {});
}

auto serializeModule(LoadedModule const& module, Precompile const& precompile)
    -> std::expected<std::vector<std::byte>, isoline_error_t*>
{
    if (!keepsModuleBytes(*module.engine))
        return std::unexpected { makeError(
            api::PrecompiledRefused { api::PrecompiledRefusal::NotCompiledEngine }) };
    auto const& engine = module.engine->engine;
    auto precompiled = precompile(engine, module.bytes);
    if (!precompiled)
        return std::unexpected { makeError(precompiled.error()) };
    auto contents =
        cache::ObjectContents { .source =
                                    cache::CoreModuleSource { .moduleHash = cache::hashModule(module.bytes) },
                                .identity = engine.identity(),
                                .moduleBytes = module.bytes,
                                .payload = std::move(precompiled->payload) };
    // sealObject() takes only what every reader reads: a larger object is refused here, as a value.
    if (!cache::fitsWithin(contents, cache::ObjectLimits {}))
        return std::unexpected { newError(ISOLINE_ERROR_MODULE_TOO_LARGE,
                                          0,
                                          "the module's serialized code would be larger than any object") };
    return cache::sealObject(module.engine->serializationKey, std::move(contents)).release();
}

auto deserializeModule(std::shared_ptr<EngineState const> const& engine,
                       std::span<std::byte const> bytes,
                       LoadVerified const& load) -> std::expected<SharedModule, isoline_error_t*>
{
    auto const limits = cache::ObjectLimits {};
    // Before the bytes are copied: a size the caller lies about is refused unread.
    if (bytes.size() > limits.maxObjectBytes)
        return std::unexpected { makeError(cache::ObjectError::TooLarge) };
    auto verified = cache::verifyObject(
        engine->serializationKey, std::vector<std::byte> { bytes.begin(), bytes.end() }, limits);
    if (!verified)
        return std::unexpected { makeError(verified.error()) };
    auto module = load(engine->engine, *verified);
    if (!module)
        return std::unexpected { makeError(module.error()) };
    return shareModule(*std::move(module), engine, verified->view().moduleBytes);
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

/// Fills @p out with @p bytes.
/// @return Whether the host had the memory for them; @p out is empty when it had not.
auto fill(wasm_byte_vec_t* out, std::span<std::byte const> bytes) -> bool
{
    wasm_byte_vec_new(out, bytes.size(), reinterpret_cast<char const*>(bytes.data()));
    return out->data != nullptr || bytes.empty();
}

} // namespace

void wasm_module_serialize(wasm_module_t const* module, wasm_byte_vec_t* out)
{
    detail::boundary(
        [&] {
            if (out == nullptr)
                return;
            detail::emptyVector(out);
            if (module == nullptr)
                return;
            auto serialized = detail::serializeModule(module->loaded());
            if (!serialized)
            {
                isoline_error_delete(serialized.error());
                return;
            }
            std::ignore = fill(out, *serialized);
        },
        [&] { detail::emptyVector(out); });
}

wasm_module_t* wasm_module_deserialize(wasm_store_t* store, wasm_byte_vec_t const* bytes)
{
    return detail::boundary(
        [&]() -> wasm_module_t* {
            if (store == nullptr || bytes == nullptr || store->context->isDeleted()
                || (bytes->data == nullptr && bytes->size != 0))
                return nullptr;
            auto module = detail::deserializeModule(
                store->context->sharedEngine(),
                detail::bytesOf(reinterpret_cast<uint8_t const*>(bytes->data), bytes->size));
            if (!module)
            {
                isoline_error_delete(module.error());
                return nullptr;
            }
            return std::make_unique<wasm_module_t>(*std::move(module)).release();
        },
        [] { return static_cast<wasm_module_t*>(nullptr); });
}

isoline_error_t* ISOLINE_CALL isoline_module_serialize(wasm_module_t const* module,
                                                       wasm_byte_vec_t* outBytes) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (module == nullptr || outBytes == nullptr)
                return invalid("isoline_module_serialize: an argument is NULL");
            detail::emptyVector(outBytes);
            auto serialized = detail::serializeModule(module->loaded());
            if (!serialized)
                return serialized.error();
            return fill(outBytes, *serialized) ? nullptr : outOfMemory();
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_module_deserialize(wasm_engine_t* engine,
                                                         uint8_t const* bytes,
                                                         size_t size,
                                                         wasm_module_t** outModule) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (engine == nullptr || outModule == nullptr || (bytes == nullptr && size != 0))
                return invalid("isoline_module_deserialize: an argument is NULL");
            auto module = detail::deserializeModule(engine->state, detail::bytesOf(bytes, size));
            if (!module)
                return module.error();
            *outModule = std::make_unique<wasm_module_t>(*std::move(module)).release();
            return nullptr;
        },
        outOfMemory);
}
