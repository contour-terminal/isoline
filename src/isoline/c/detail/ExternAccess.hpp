// SPDX-License-Identifier: Apache-2.0
//
// What wasm.h's and extern.h's global and table functions share (plan P17a, Task 16): each operation once,
// over either C value type, reporting every refusal as an error that the wasm_ functions, which have no
// channel for it, discard.
#pragma once

#include <cstdint>
#include <expected>
#include <memory>

#include <isoline/c/detail/Handles.hpp>
#include <isoline/c/isoline.h>

namespace isoline::c::detail
{

/// A global of @p store, of @p type, holding @p value.
/// @tparam CValue wasm_val_t or isoline_val_t.
/// @return The global, owned by the caller; or the error it was refused with, owned by the caller. Throws
///         std::bad_alloc when the host has no memory for it.
template <typename CValue>
[[nodiscard]] auto newGlobal(wasm_store_t* store, wasm_globaltype_t const* type, CValue const* value)
    -> std::expected<std::unique_ptr<wasm_global_t>, isoline_error_t*>;

/// Reads @p global into @p out, whose reference, if it holds one, the caller owns.
/// @return Null; or the error it was refused with, owned by the caller, @p out untouched.
template <typename CValue>
[[nodiscard]] auto getGlobal(wasm_global_t const* global, CValue& out) -> isoline_error_t*;

/// Assigns @p value to @p global.
/// @return Null; or the error it was refused with, owned by the caller.
template <typename CValue>
[[nodiscard]] auto setGlobal(wasm_global_t* global, CValue const* value) -> isoline_error_t*;

/// A table of @p store, of @p type, each element @p init (null: the null of its element type).
/// @return The table, owned by the caller; or the error it was refused with, owned by the caller.
[[nodiscard]] auto newTable(wasm_store_t* store, wasm_tabletype_t const* type, wasm_ref_t const* init)
    -> std::expected<std::unique_ptr<wasm_table_t>, isoline_error_t*>;

/// Grows @p table by @p delta elements holding @p init.
/// @return Its size before; or the error it was refused with, owned by the caller.
[[nodiscard]] auto growTable(wasm_table_t* table, uint64_t delta, wasm_ref_t const* init)
    -> std::expected<uint64_t, isoline_error_t*>;

/// The size of @p table.
/// @return It; or the error it was refused with, owned by the caller.
[[nodiscard]] auto tableSize(wasm_table_t const* table) -> std::expected<uint64_t, isoline_error_t*>;

/// The size of @p memory, in its pages.
/// @return It; or the error it was refused with, owned by the caller.
[[nodiscard]] auto memoryPages(wasm_memory_t const* memory) -> std::expected<uint64_t, isoline_error_t*>;

} // namespace isoline::c::detail
