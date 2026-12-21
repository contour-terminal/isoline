// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's instances: made by position (isoline_instance_new(); wasm.h has no channel for why one is refused
// but a trap, so a refusal is NULL and a trap that names it), their exports in order, and host info kept by
// the store, so that copies share it.
#include <core/Utils.hpp>

#include <cstdint>
#include <memory>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/Instance.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/detail/Vector.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

namespace
{

/// No instance: what a function returns that cannot give one.
auto noInstance() noexcept -> wasm_instance_t*
{
    return nullptr;
}

} // namespace

wasm_instance_t* wasm_instance_new(wasm_store_t* store,
                                   wasm_module_t const* module,
                                   wasm_extern_vec_t const* imports,
                                   wasm_trap_t** trap)
{
    return detail::boundary(
        [&]() -> wasm_instance_t* {
            if (trap != nullptr)
                *trap = nullptr;
            auto* instance = static_cast<wasm_instance_t*>(nullptr);
            auto const given = imports == nullptr ? wasm_extern_vec_t {} : *imports;
            auto* const error = isoline_instance_new(
                store, module, given.data, given.data == nullptr ? 0 : given.size, &instance, trap);
            if (error != nullptr && trap != nullptr)
            {
                // A refusal is a trap that says why: wasm.h's only channel.
                auto const owned = detail::ErrorPtr { error };
                *trap = std::make_unique<wasm_trap_t>(owned->message).release();
                return nullptr;
            }
            isoline_error_delete(error);
            return instance;
        },
        noInstance);
}

void wasm_instance_delete(wasm_instance_t* instance)
{
    detail::boundary([&] { delete instance; }, [] {});
}

wasm_instance_t* wasm_instance_copy(wasm_instance_t const* instance)
{
    return detail::boundary(
        [&]() -> wasm_instance_t* {
            return instance == nullptr ? nullptr : detail::cloneOf(*instance).release();
        },
        noInstance);
}

bool wasm_instance_same(wasm_instance_t const* first, wasm_instance_t const* second)
{
    return detail::boundary(
        [&] {
            if (first == nullptr || second == nullptr)
                return false;
            auto const& one = first->context();
            auto const& other = second->context();
            return !one.owner_before(other) && !other.owner_before(one)
                   && first->hostInfoKey() == second->hostInfoKey();
        },
        [] { return false; });
}

void* wasm_instance_get_host_info(wasm_instance_t const* instance)
{
    return detail::boundary(
        [&]() -> void* {
            if (instance == nullptr)
                return nullptr;
            auto const context = detail::lockContext(instance->context());
            return context == nullptr ? nullptr : context->hostInfo(instance->hostInfoKey());
        },
        [] { return static_cast<void*>(nullptr); });
}

void wasm_instance_set_host_info(wasm_instance_t* instance, void* info)
{
    detail::boundary([&] { wasm_instance_set_host_info_with_finalizer(instance, info, nullptr); }, [] {});
}

void wasm_instance_set_host_info_with_finalizer(wasm_instance_t* instance,
                                                void* info,
                                                void (*finalizer)(void*))
{
    detail::boundary(
        [&] {
            // With nowhere to keep it, the finalizer runs at once, so that it runs once whatever happens.
            auto owned = detail::Finalizer { finalizer, info };
            if (instance == nullptr)
                return;
            if (auto const context = detail::lockContext(instance->context()); context != nullptr)
                context->setHostInfo(instance->hostInfoKey(), info, std::move(owned));
        },
        [] {});
}

void wasm_instance_exports(wasm_instance_t const* instance, wasm_extern_vec_t* out)
{
    detail::boundary(
        [&] {
            detail::emptyVector(out);
            if (instance == nullptr || out == nullptr)
                return;
            auto const context = detail::lockContext(instance->context());
            if (context == nullptr)
                return;
            auto const count = instance->module().exports().size();
            auto array = detail::ElementArray<detail::ElementOwnership::Owned, wasm_extern_t*> {
                count, detail::FreshElements::Zeroed
            };
            if (array.empty())
                return;
            for (auto const [index, slot]: core::views::enumerate(array.elements()))
            {
                auto const value = instance->instance().exportAt(static_cast<uint32_t>(index));
                if (!value)
                    return;
                slot = detail::makeExtern(instance->context(), *value).release();
            }
            array.releaseInto(*out);
        },
        [&] { detail::emptyVector(out); });
}
