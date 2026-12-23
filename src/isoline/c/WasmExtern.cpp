// SPDX-License-Identifier: Apache-2.0
//
// wasm.h's externs (wasm_extern_t and the casts between it and its kinds) and what every extern kind shares
// (WASM_DECLARE_REF_BASE: delete, copy, same, host info), and instance.h's tags. An extern whose store is
// deleted is refused: NULL, false, ISOLINE_EXTERNKIND_INVALID.
#include <memory>
#include <type_traits>
#include <variant>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Convert.hpp>
#include <isoline/c/detail/EnumRows.hpp>
#include <isoline/c/detail/Externs.hpp>
#include <isoline/c/detail/Handles.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

namespace detail = isoline::c::detail;

namespace
{

/// The extern @p value as its kind @p Final (wasm_func_t, …); null when it is of another kind, and for null.
template <typename Final, typename Extern>
auto asKind(Extern* value) noexcept -> std::conditional_t<std::is_const_v<Extern>, Final const*, Final*>
{
    if (value == nullptr || !std::holds_alternative<typename Final::Handle>(value->value()))
        return nullptr;
    return static_cast<std::conditional_t<std::is_const_v<Extern>, Final const*, Final*>>(value);
}

/// A copy of @p value, of its own final type; null for null.
template <typename T>
auto copyOf(T const* value) -> T*
{
    return value == nullptr ? nullptr : detail::cloneOf(*value).release();
}

/// What a function returns that cannot give an object of type @p T.
template <typename T>
auto none() noexcept -> T*
{
    return nullptr;
}

/// The C type of @p value; null once its store is deleted, or when the type has no C form.
auto typeOf(wasm_extern_t const& value) -> wasm_externtype_t*
{
    auto const context = detail::lockContext(value.context());
    if (context == nullptr)
        return nullptr;
    auto& store = context->store();
    struct Visitor
    {
        isoline::api::Store& store;

        auto operator()(isoline::api::Function const& function) const -> std::unique_ptr<wasm_externtype_t>
        {
            return detail::toCExternType(&function.type());
        }
        auto operator()(isoline::api::Table const& table) const -> std::unique_ptr<wasm_externtype_t>
        {
            auto const type = store.tableType(table);
            return type ? detail::toCExternType(&*type) : nullptr;
        }
        auto operator()(isoline::api::Memory const& memory) const -> std::unique_ptr<wasm_externtype_t>
        {
            auto const type = store.memoryType(memory);
            return type ? detail::toCExternType(&*type) : nullptr;
        }
        auto operator()(isoline::api::Global const& global) const -> std::unique_ptr<wasm_externtype_t>
        {
            auto const type = store.globalType(global);
            return type ? detail::toCExternType(&*type) : nullptr;
        }
        auto operator()(isoline::api::Tag const& tag) const -> std::unique_ptr<wasm_externtype_t>
        {
            return detail::toCExternType(isoline::api::TagType { .type = &tag.type() });
        }
    };
    return std::visit(Visitor { .store = store }, value.value()).release();
}

} // namespace

// --- wasm_extern_t ------------------------------------------------------------------

void wasm_extern_delete(wasm_extern_t* value)
{
    detail::boundary([&] { delete value; }, [] {});
}

wasm_extern_t* wasm_extern_copy(wasm_extern_t const* value)
{
    return detail::boundary([&] { return copyOf(value); }, none<wasm_extern_t>);
}

bool wasm_extern_same(wasm_extern_t const* first, wasm_extern_t const* second)
{
    return detail::boundary([&] { return detail::sameExtern(first, second); }, [] { return false; });
}

void* wasm_extern_get_host_info(wasm_extern_t const* value)
{
    return detail::boundary([&] { return detail::hostInfoOf(value); }, none<void>);
}

void wasm_extern_set_host_info(wasm_extern_t* value, void* info)
{
    detail::boundary([&] { detail::setHostInfoOf(value, info, nullptr); }, [] {});
}

void wasm_extern_set_host_info_with_finalizer(wasm_extern_t* value, void* info, void (*finalizer)(void*))
{
    detail::boundary([&] { detail::setHostInfoOf(value, info, finalizer); }, [] {});
}

wasm_externkind_t wasm_extern_kind(wasm_extern_t const* value)
{
    return detail::boundary(
        [&] {
            return value == nullptr ? ISOLINE_EXTERNKIND_INVALID
                                    : detail::toCExternKind(
                                          static_cast<isoline::binary::ExternKind>(value->value().index()));
        },
        [] { return ISOLINE_EXTERNKIND_INVALID; });
}

wasm_externtype_t* wasm_extern_type(wasm_extern_t const* value)
{
    return detail::boundary([&] { return value == nullptr ? nullptr : typeOf(*value); },
                            none<wasm_externtype_t>);
}

// --- the casts --------------------------------------------------------------------

wasm_extern_t* wasm_func_as_extern(wasm_func_t* value)
{
    return detail::boundary([&]() -> wasm_extern_t* { return value; }, none<wasm_extern_t>);
}

wasm_extern_t* wasm_global_as_extern(wasm_global_t* value)
{
    return detail::boundary([&]() -> wasm_extern_t* { return value; }, none<wasm_extern_t>);
}

wasm_extern_t* wasm_table_as_extern(wasm_table_t* value)
{
    return detail::boundary([&]() -> wasm_extern_t* { return value; }, none<wasm_extern_t>);
}

wasm_extern_t* wasm_memory_as_extern(wasm_memory_t* value)
{
    return detail::boundary([&]() -> wasm_extern_t* { return value; }, none<wasm_extern_t>);
}

wasm_extern_t const* wasm_func_as_extern_const(wasm_func_t const* value)
{
    return detail::boundary([&]() -> wasm_extern_t const* { return value; }, none<wasm_extern_t const>);
}

wasm_extern_t const* wasm_global_as_extern_const(wasm_global_t const* value)
{
    return detail::boundary([&]() -> wasm_extern_t const* { return value; }, none<wasm_extern_t const>);
}

wasm_extern_t const* wasm_table_as_extern_const(wasm_table_t const* value)
{
    return detail::boundary([&]() -> wasm_extern_t const* { return value; }, none<wasm_extern_t const>);
}

wasm_extern_t const* wasm_memory_as_extern_const(wasm_memory_t const* value)
{
    return detail::boundary([&]() -> wasm_extern_t const* { return value; }, none<wasm_extern_t const>);
}

wasm_func_t* wasm_extern_as_func(wasm_extern_t* value)
{
    return detail::boundary([&] { return asKind<wasm_func_t>(value); }, none<wasm_func_t>);
}

wasm_global_t* wasm_extern_as_global(wasm_extern_t* value)
{
    return detail::boundary([&] { return asKind<wasm_global_t>(value); }, none<wasm_global_t>);
}

wasm_table_t* wasm_extern_as_table(wasm_extern_t* value)
{
    return detail::boundary([&] { return asKind<wasm_table_t>(value); }, none<wasm_table_t>);
}

wasm_memory_t* wasm_extern_as_memory(wasm_extern_t* value)
{
    return detail::boundary([&] { return asKind<wasm_memory_t>(value); }, none<wasm_memory_t>);
}

wasm_func_t const* wasm_extern_as_func_const(wasm_extern_t const* value)
{
    return detail::boundary([&] { return asKind<wasm_func_t>(value); }, none<wasm_func_t const>);
}

wasm_global_t const* wasm_extern_as_global_const(wasm_extern_t const* value)
{
    return detail::boundary([&] { return asKind<wasm_global_t>(value); }, none<wasm_global_t const>);
}

wasm_table_t const* wasm_extern_as_table_const(wasm_extern_t const* value)
{
    return detail::boundary([&] { return asKind<wasm_table_t>(value); }, none<wasm_table_t const>);
}

wasm_memory_t const* wasm_extern_as_memory_const(wasm_extern_t const* value)
{
    return detail::boundary([&] { return asKind<wasm_memory_t>(value); }, none<wasm_memory_t const>);
}

// --- functions, globals and tables: what every extern kind shares ------------------

void wasm_func_delete(wasm_func_t* value)
{
    detail::boundary([&] { delete value; }, [] {});
}

wasm_func_t* wasm_func_copy(wasm_func_t const* value)
{
    return detail::boundary([&] { return copyOf(value); }, none<wasm_func_t>);
}

bool wasm_func_same(wasm_func_t const* first, wasm_func_t const* second)
{
    return detail::boundary([&] { return detail::sameExtern(first, second); }, [] { return false; });
}

void* wasm_func_get_host_info(wasm_func_t const* value)
{
    return detail::boundary([&] { return detail::hostInfoOf(value); }, none<void>);
}

void wasm_func_set_host_info(wasm_func_t* value, void* info)
{
    detail::boundary([&] { detail::setHostInfoOf(value, info, nullptr); }, [] {});
}

void wasm_func_set_host_info_with_finalizer(wasm_func_t* value, void* info, void (*finalizer)(void*))
{
    detail::boundary([&] { detail::setHostInfoOf(value, info, finalizer); }, [] {});
}

void wasm_global_delete(wasm_global_t* value)
{
    detail::boundary([&] { delete value; }, [] {});
}

wasm_global_t* wasm_global_copy(wasm_global_t const* value)
{
    return detail::boundary([&] { return copyOf(value); }, none<wasm_global_t>);
}

bool wasm_global_same(wasm_global_t const* first, wasm_global_t const* second)
{
    return detail::boundary([&] { return detail::sameExtern(first, second); }, [] { return false; });
}

void* wasm_global_get_host_info(wasm_global_t const* value)
{
    return detail::boundary([&] { return detail::hostInfoOf(value); }, none<void>);
}

void wasm_global_set_host_info(wasm_global_t* value, void* info)
{
    detail::boundary([&] { detail::setHostInfoOf(value, info, nullptr); }, [] {});
}

void wasm_global_set_host_info_with_finalizer(wasm_global_t* value, void* info, void (*finalizer)(void*))
{
    detail::boundary([&] { detail::setHostInfoOf(value, info, finalizer); }, [] {});
}

void wasm_table_delete(wasm_table_t* value)
{
    detail::boundary([&] { delete value; }, [] {});
}

wasm_table_t* wasm_table_copy(wasm_table_t const* value)
{
    return detail::boundary([&] { return copyOf(value); }, none<wasm_table_t>);
}

bool wasm_table_same(wasm_table_t const* first, wasm_table_t const* second)
{
    return detail::boundary([&] { return detail::sameExtern(first, second); }, [] { return false; });
}

void* wasm_table_get_host_info(wasm_table_t const* value)
{
    return detail::boundary([&] { return detail::hostInfoOf(value); }, none<void>);
}

void wasm_table_set_host_info(wasm_table_t* value, void* info)
{
    detail::boundary([&] { detail::setHostInfoOf(value, info, nullptr); }, [] {});
}

void wasm_table_set_host_info_with_finalizer(wasm_table_t* value, void* info, void (*finalizer)(void*))
{
    detail::boundary([&] { detail::setHostInfoOf(value, info, finalizer); }, [] {});
}

// --- tags (instance.h) -------------------------------------------------------------

isoline_tag_t* ISOLINE_CALL isoline_extern_as_tag(wasm_extern_t* value) noexcept
{
    return asKind<isoline_tag_t>(value);
}

wasm_extern_t* ISOLINE_CALL isoline_tag_as_extern(isoline_tag_t* tag) noexcept
{
    return tag;
}

wasm_tagtype_t* ISOLINE_CALL isoline_tag_type(isoline_tag_t const* tag) noexcept
{
    return detail::boundary(
        [&]() -> wasm_tagtype_t* {
            auto* const type = tag == nullptr ? nullptr : typeOf(*tag);
            return type == nullptr ? nullptr : wasm_externtype_as_tagtype(type);
        },
        none<wasm_tagtype_t>);
}

void ISOLINE_CALL isoline_tag_delete(isoline_tag_t* tag) noexcept
{
    delete tag;
}
