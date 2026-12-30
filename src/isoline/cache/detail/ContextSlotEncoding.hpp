// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <expected>
#include <span>
#include <vector>

#include <isoline/cache/ObjectError.hpp>
#include <isoline/runtime/ContextSlot.hpp>

namespace isoline::cache::detail
{

/// The bytes of one context slot import, as a cache key hashes it and an envelope carries it: the function
/// index as four bytes, little-endian, then the direction, the width and the slot, one byte each, and a zero.
inline constexpr auto ContextSlotImportBytes = std::size_t { 8 };

/// @param import A context slot import.
/// @return Its bytes.
[[nodiscard]] std::array<std::byte, ContextSlotImportBytes> encodeContextSlotImport(
    runtime::ContextSlotImport import) noexcept;

/// @param imports A list of context slot imports.
/// @return The bytes of each, in order.
[[nodiscard]] std::vector<std::byte> encodeContextSlotImports(
    std::span<runtime::ContextSlotImport const> imports);

/// The inverse of encodeContextSlotImports(), over bytes that may be anyone's.
/// @param bytes The bytes, all of which must be the encoding.
/// @return The list; LengthMismatch for bytes that end inside an import, BadSource for one that does not
///         ascend strictly by function, or that holds no enumerator, no slot or a last byte other than zero.
[[nodiscard]] std::expected<std::vector<runtime::ContextSlotImport>, ObjectError> decodeContextSlotImports(
    std::span<std::byte const> bytes);

} // namespace isoline::cache::detail
