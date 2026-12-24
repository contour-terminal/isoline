// SPDX-License-Identifier: Apache-2.0
//
// instance.h: instantiation by position, with errors that name the import, and a trap for an
// initialization that failed.
#include <isoline/c/detail/Instance.hpp>

#include <core/Utils.hpp>

#include <memory>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Call.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/detail/Module.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

namespace isoline::c::detail
{

auto makeExtern(std::weak_ptr<StoreContext> const& context, api::Extern const& value)
    -> std::unique_ptr<wasm_extern_t>
{
    struct Visitor
    {
        std::weak_ptr<StoreContext> const& context;

        auto operator()(api::Function const& handle) const -> std::unique_ptr<wasm_extern_t>
        {
            return std::make_unique<wasm_func_t>(context, handle);
        }
        auto operator()(api::Table const& handle) const -> std::unique_ptr<wasm_extern_t>
        {
            return std::make_unique<wasm_table_t>(context, handle);
        }
        auto operator()(api::Memory const& handle) const -> std::unique_ptr<wasm_extern_t>
        {
            return std::make_unique<wasm_memory_t>(context, handle);
        }
        auto operator()(api::Global const& handle) const -> std::unique_ptr<wasm_extern_t>
        {
            return std::make_unique<wasm_global_t>(context, handle);
        }
        auto operator()(api::Tag const& handle) const -> std::unique_ptr<wasm_extern_t>
        {
            return std::make_unique<isoline_tag_t>(context, handle);
        }
    };
    return std::visit(Visitor { .context = context }, value);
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

} // namespace

isoline_error_t* ISOLINE_CALL isoline_instance_new(wasm_store_t* store,
                                                   wasm_module_t const* module,
                                                   wasm_extern_t const* const* imports,
                                                   size_t importCount,
                                                   wasm_instance_t** outInstance,
                                                   wasm_trap_t** outTrap) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (store == nullptr || module == nullptr || outInstance == nullptr
                || (imports == nullptr && importCount != 0))
                return invalid("isoline_instance_new: an argument is NULL");
            if (outTrap != nullptr)
                *outTrap = nullptr;
            auto const context = detail::lockContext(store->context);
            if (context == nullptr)
                return detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the store is deleted");
            if (auto* const refused = detail::refuseReentry(*context, detail::Reentry::Define);
                refused != nullptr)
                return refused;
            auto const given = importCount == 0
                                   ? std::span<wasm_extern_t const* const> {}
                                   : std::span<wasm_extern_t const* const> { imports, importCount };
            auto const expected = module->module().imports().size();
            if (given.size() != expected)
                return detail::makeError(
                    isoline::api::ImportCountMismatch { .expected = static_cast<uint32_t>(expected),
                                                        .given = static_cast<uint32_t>(given.size()) });
            auto externs = std::vector<isoline::api::Extern> {};
            externs.reserve(given.size());
            for (auto const [index, value]: core::views::enumerate(given))
            {
                // Nothing given for an import is an import with no definition, as a name no Imports define
                // is.
                if (value == nullptr)
                    return detail::makeError(isoline::api::LinkError {
                        isoline::runtime::LinkErrorCode::UnknownImport, static_cast<uint32_t>(index) });
                externs.push_back(value->value());
            }
            // A start function calls into the guest, and its host functions run inside this entry.
            auto const entry = detail::StoreContext::EntryScope { *context };
            auto instance = context->store().instantiateByPosition(module->module(), externs);
            if (instance)
            {
                *outInstance =
                    std::make_unique<wasm_instance_t>(
                        context, *std::move(instance), module->module(), context->nextInstanceSerial())
                        .release();
                return nullptr;
            }
            // Initializing the instance failed as a call does: a trap (a host function's own, by identity),
            // or, for a caller that takes none, an error of code CALL holding it.
            if (auto const* const failed = std::get_if<isoline::api::CallError>(&instance.error());
                failed != nullptr)
            {
                auto trap = detail::trapOf(*context, *failed);
                if (outTrap == nullptr)
                    return detail::errorOfTrap(std::move(trap));
                *outTrap = trap.release();
                return nullptr;
            }
            return detail::makeError(instance.error());
        },
        [] { return detail::hostMemoryExhaustedError(); });
}

bool ISOLINE_CALL isoline_error_import_index(isoline_error_t const* error, uint32_t* outIndex) noexcept
{
    auto const* const index = error == nullptr ? nullptr : std::get_if<detail::ImportIndex>(&error->extra);
    if (index == nullptr || outIndex == nullptr)
        return false;
    *outIndex = index->index;
    return true;
}
