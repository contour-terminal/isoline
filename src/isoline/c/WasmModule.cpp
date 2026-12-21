// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's modules: loaded with a store's engine, described, shared and obtained, with host info of each
// wasm_module_t's own (plan P17a, M7). wasm.h has no channel for why a module is refused: NULL, or false.
#include <memory>
#include <span>
#include <tuple>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Convert.hpp>
#include <isoline/c/detail/Module.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/detail/Vector.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

namespace
{

/// No module: what a function returns that cannot give one.
auto noModule() noexcept -> wasm_module_t*
{
    return nullptr;
}

/// The module @p binary holds, loaded with @p store's engine; or NULL.
auto moduleOrNull(wasm_store_t* store, wasm_byte_vec_t const* binary) -> wasm_module_t*
{
    if (store == nullptr || binary == nullptr || store->context->isDeleted()
        || (binary->data == nullptr && binary->size != 0))
        return nullptr;
    auto module = detail::loadModule(
        store->context->engine().engine, reinterpret_cast<uint8_t const*>(binary->data), binary->size);
    if (!module)
    {
        isoline_error_delete(module.error());
        return nullptr;
    }
    auto const bytes = detail::bytesOf(reinterpret_cast<uint8_t const*>(binary->data), binary->size);
    return std::make_unique<wasm_module_t>(
               detail::shareModule(*std::move(module), store->context->sharedEngine(), bytes))
        .release();
}

/// Fills @p out with one element per description of @p descriptions, made by @p make; the empty vector when
/// one has no C form or the host has no memory for them.
template <typename Vector, typename Description, typename Make>
void describe(Vector* out, std::span<Description const> descriptions, Make make)
{
    using Element = std::remove_pointer_t<decltype(out->data)>;
    detail::emptyVector(out);
    auto array =
        detail::ElementArray<detail::ElementOwnership::Owned, Element> { descriptions.size(),
                                                                         detail::FreshElements::Zeroed };
    if (array.empty())
        return;
    for (auto const& [slot, description]: std::views::zip(array.elements(), descriptions))
    {
        slot = make(description).release();
        if (slot == nullptr)
            return;
    }
    array.releaseInto(*out);
}

/// A name being built: deleted unless a type took it (which leaves it empty).
struct OwnedName
{
    wasm_name_t name {}; ///< The name.

    /// @param text The name's bytes, copied. Throws std::bad_alloc when the host has no memory for them.
    explicit OwnedName(std::string_view text)
    {
        wasm_byte_vec_new(&name, text.size(), text.data());
        if (name.data == nullptr && !text.empty())
            throw std::bad_alloc {};
    }
    OwnedName(OwnedName const&) = delete;
    OwnedName(OwnedName&&) = delete;
    OwnedName& operator=(OwnedName const&) = delete;
    OwnedName& operator=(OwnedName&&) = delete;
    ~OwnedName() { wasm_byte_vec_delete(&name); }
};

/// The C import type of @p description; null when its type has no C form.
auto importTypeOf(isoline::api::ImportDescription const& description) -> std::unique_ptr<wasm_importtype_t>
{
    auto type = detail::toCExternType(description.type);
    if (type == nullptr)
        return nullptr;
    auto module = OwnedName { description.module };
    auto name = OwnedName { description.name };
    auto made = std::make_unique<wasm_importtype_t>(module.name, name.name, type.get());
    std::ignore = type.release(); // The import type owns it, and the names, now.
    return made;
}

/// The C export type of @p description; null when its type has no C form.
auto exportTypeOf(isoline::api::ExportDescription const& description) -> std::unique_ptr<wasm_exporttype_t>
{
    auto type = detail::toCExternType(description.type);
    if (type == nullptr)
        return nullptr;
    auto name = OwnedName { description.name };
    auto made = std::make_unique<wasm_exporttype_t>(name.name, type.get());
    std::ignore = type.release(); // The export type owns it, and the name, now.
    return made;
}

} // namespace

wasm_module_t* wasm_module_new(wasm_store_t* store, wasm_byte_vec_t const* binary)
{
    return detail::boundary([&] { return moduleOrNull(store, binary); }, noModule);
}

bool wasm_module_validate(wasm_store_t* store, wasm_byte_vec_t const* binary)
{
    return detail::boundary(
        [&] {
            auto* const module = moduleOrNull(store, binary);
            delete module;
            return module != nullptr;
        },
        [] { return false; });
}

void wasm_module_delete(wasm_module_t* module)
{
    detail::boundary([&] { delete module; }, [] {});
}

wasm_module_t* wasm_module_copy(wasm_module_t const* module)
{
    return detail::boundary(
        [&]() -> wasm_module_t* { return module == nullptr ? nullptr : detail::cloneOf(*module).release(); },
        noModule);
}

bool wasm_module_same(wasm_module_t const* first, wasm_module_t const* second)
{
    // Copies share one loaded module, which is what makes two module objects the same module.
    return detail::boundary(
        [&] { return first != nullptr && second != nullptr && first->shared() == second->shared(); },
        [] { return false; });
}

void* wasm_module_get_host_info(wasm_module_t const* module)
{
    return detail::boundary([&] { return module == nullptr ? nullptr : module->hostInfo(); },
                            [] { return static_cast<void*>(nullptr); });
}

void wasm_module_set_host_info(wasm_module_t* module, void* info)
{
    detail::boundary(
        [&] {
            if (module != nullptr)
                module->setHostInfo(info, detail::Finalizer { nullptr, nullptr });
        },
        [] {});
}

void wasm_module_set_host_info_with_finalizer(wasm_module_t* module, void* info, void (*finalizer)(void*))
{
    detail::boundary(
        [&] {
            // With no module to hold it, the finalizer runs at once, so that it runs once whatever happens.
            auto owned = detail::Finalizer { finalizer, info };
            if (module != nullptr)
                module->setHostInfo(info, std::move(owned));
        },
        [] {});
}

void wasm_module_imports(wasm_module_t const* module, wasm_importtype_vec_t* out)
{
    detail::boundary(
        [&] {
            if (out == nullptr)
                return;
            if (module == nullptr)
                detail::emptyVector(out);
            else
                describe(out, module->module().imports(), importTypeOf);
        },
        [&] { detail::emptyVector(out); });
}

void wasm_module_exports(wasm_module_t const* module, wasm_exporttype_vec_t* out)
{
    detail::boundary(
        [&] {
            if (out == nullptr)
                return;
            if (module == nullptr)
                detail::emptyVector(out);
            else
                describe(out, module->module().exports(), exportTypeOf);
        },
        [&] { detail::emptyVector(out); });
}

wasm_shared_module_t* wasm_module_share(wasm_module_t const* module)
{
    return detail::boundary(
        [&]() -> wasm_shared_module_t* {
            return module == nullptr ? nullptr
                                     : std::make_unique<wasm_shared_module_t>(module->shared()).release();
        },
        [] { return static_cast<wasm_shared_module_t*>(nullptr); });
}

void wasm_shared_module_delete(wasm_shared_module_t* shared)
{
    detail::boundary([&] { delete shared; }, [] {});
}

wasm_module_t* wasm_module_obtain(wasm_store_t* store, wasm_shared_module_t const* shared)
{
    return detail::boundary(
        [&]() -> wasm_module_t* {
            auto* module = static_cast<wasm_module_t*>(nullptr);
            isoline_error_delete(isoline_module_obtain(store, shared, &module));
            return module;
        },
        noModule);
}
