// SPDX-License-Identifier: Apache-2.0
#include <isoline/c/detail/ExternAccess.hpp>

#include <isoline/api/Roots.hpp>
#include <isoline/c/detail/Call.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/detail/Values.hpp>

namespace isoline::c::detail
{

namespace
{
    /// An INVALID_ARGUMENT saying @p message.
    [[nodiscard]] auto invalid(std::string_view message) noexcept -> isoline_error_t*
    {
        return newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
    }

    /// STORE_DELETED.
    [[nodiscard]] auto storeDeleted() noexcept -> isoline_error_t*
    {
        return newError(ISOLINE_ERROR_STORE_DELETED, 0, "the store is deleted");
    }

    /// The store @p value is of, when it is alive and not deleted; null otherwise.
    [[nodiscard]] auto storeOf(wasm_extern_t const& value) noexcept -> std::shared_ptr<StoreContext>
    {
        return lockContext(value.context());
    }
} // namespace

template <typename CValue>
auto newGlobal(wasm_store_t* store, wasm_globaltype_t const* type, CValue const* value)
    -> std::expected<std::unique_ptr<wasm_global_t>, isoline_error_t*>
{
    if (store == nullptr || type == nullptr || value == nullptr)
        return std::unexpected { invalid("an argument is NULL") };
    auto const context = lockContext(store->context);
    if (context == nullptr)
        return std::unexpected { storeDeleted() };
    if (auto* const refused = refuseReentry(*context, Reentry::Define); refused != nullptr)
        return std::unexpected { refused };
    auto const globalType =
        binary::GlobalType { .type = type->content().type(), .mutability = type->mutability() };
    auto initial = toValue(*context, *value, globalType.type);
    if (!initial)
        return std::unexpected { initial.error() };
    auto global = context->store().defineGlobal(globalType, *std::move(initial));
    if (!global)
        return std::unexpected { makeError(global.error()) };
    return std::make_unique<wasm_global_t>(context, *std::move(global));
}

template <typename CValue>
auto getGlobal(wasm_global_t const* global, CValue& out) -> isoline_error_t*
{
    if (global == nullptr)
        return invalid("the global is NULL");
    auto const context = storeOf(*global);
    if (context == nullptr)
        return storeDeleted();
    auto& store = context->store();
    auto const type = store.globalType(global->handle());
    if (!type)
        return makeError(type.error());
    // The handle a GC object is read as lives in this scope; the C value roots its own.
    auto const scope = api::RootScope { store };
    auto const value = store.globalValue(global->handle());
    if (!value)
        return makeError(value.error());
    auto converted = toCValue<CValue>(*context, *value, type->type);
    if (!converted)
        return converted.error();
    out = *converted;
    return nullptr;
}

template <typename CValue>
auto setGlobal(wasm_global_t* global, CValue const* value) -> isoline_error_t*
{
    if (global == nullptr || value == nullptr)
        return invalid("an argument is NULL");
    auto const context = storeOf(*global);
    if (context == nullptr)
        return storeDeleted();
    auto& store = context->store();
    auto const type = store.globalType(global->handle());
    if (!type)
        return makeError(type.error());
    if (type->mutability == binary::Mutability::Const)
        return makeError(api::GlobalAccessError::Immutable);
    auto converted = toValue(*context, *value, type->type);
    if (!converted)
        return converted.error();
    auto const set = store.setGlobal(global->handle(), *std::move(converted));
    return set ? nullptr : makeError(set.error());
}

template auto newGlobal<wasm_val_t>(wasm_store_t*, wasm_globaltype_t const*, wasm_val_t const*)
    -> std::expected<std::unique_ptr<wasm_global_t>, isoline_error_t*>;
template auto newGlobal<isoline_val_t>(wasm_store_t*, wasm_globaltype_t const*, isoline_val_t const*)
    -> std::expected<std::unique_ptr<wasm_global_t>, isoline_error_t*>;
template auto getGlobal<wasm_val_t>(wasm_global_t const*, wasm_val_t&) -> isoline_error_t*;
template auto getGlobal<isoline_val_t>(wasm_global_t const*, isoline_val_t&) -> isoline_error_t*;
template auto setGlobal<wasm_val_t>(wasm_global_t*, wasm_val_t const*) -> isoline_error_t*;
template auto setGlobal<isoline_val_t>(wasm_global_t*, isoline_val_t const*) -> isoline_error_t*;

auto newTable(wasm_store_t* store, wasm_tabletype_t const* type, wasm_ref_t const* init)
    -> std::expected<std::unique_ptr<wasm_table_t>, isoline_error_t*>
{
    if (store == nullptr || type == nullptr)
        return std::unexpected { invalid("an argument is NULL") };
    auto const context = lockContext(store->context);
    if (context == nullptr)
        return std::unexpected { storeDeleted() };
    if (auto* const refused = refuseReentry(*context, Reentry::Define); refused != nullptr)
        return std::unexpected { refused };
    auto const tableType = binary::TableType { .element = type->element().type(), .limits = type->limits() };
    auto const element = toRef(*context, init, tableType.element);
    if (!element)
        return std::unexpected { element.error() };
    auto table = context->store().defineTable(tableType, *element);
    if (!table)
        return std::unexpected { makeError(table.error()) };
    return std::make_unique<wasm_table_t>(context, *std::move(table));
}

auto growTable(wasm_table_t* table, uint64_t delta, wasm_ref_t const* init)
    -> std::expected<uint64_t, isoline_error_t*>
{
    if (table == nullptr)
        return std::unexpected { invalid("the table is NULL") };
    auto const context = storeOf(*table);
    if (context == nullptr)
        return std::unexpected { storeDeleted() };
    auto& store = context->store();
    auto const type = store.tableType(table->handle());
    if (!type)
        return std::unexpected { makeError(type.error()) };
    auto const element = toRef(*context, init, type->element);
    if (!element)
        return std::unexpected { element.error() };
    auto const grown = store.growTable(table->handle(), delta, *element);
    if (!grown)
        return std::unexpected { makeError(grown.error()) };
    return *grown;
}

auto tableSize(wasm_table_t const* table) -> std::expected<uint64_t, isoline_error_t*>
{
    if (table == nullptr)
        return std::unexpected { invalid("the table is NULL") };
    auto const context = storeOf(*table);
    if (context == nullptr)
        return std::unexpected { storeDeleted() };
    auto const size = context->store().tableSize(table->handle());
    if (!size)
        return std::unexpected { makeError(size.error()) };
    return *size;
}

auto memoryPages(wasm_memory_t const* memory) -> std::expected<uint64_t, isoline_error_t*>
{
    if (memory == nullptr)
        return std::unexpected { invalid("the memory is NULL") };
    auto const context = storeOf(*memory);
    if (context == nullptr)
        return std::unexpected { storeDeleted() };
    auto const size = context->store().memorySize(memory->handle());
    if (!size)
        return std::unexpected { makeError(size.error()) };
    return size->pages;
}

} // namespace isoline::c::detail
