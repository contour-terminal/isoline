// SPDX-License-Identifier: Apache-2.0
#pragma once

// The dispatch rows of a test's or a harness's runtime::Store (StoreServices::dispatchRows), reserved over a
// SystemVirtualMemory of their own: what api::Store reserves over its engine's virtual memory. Test support,
// linked into no shipped binary.

#include <core/Assert.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/Limits.hpp>

namespace isoline::runtime::testing
{

/// Dispatch rows for @p capacity functions, over the system's virtual memory (Require: reserved).
/// @param capacity The most functions the store holds; the default limit's unless given.
/// @return The rows.
[[nodiscard]] inline DispatchRowTable keptDispatchRows(
    uint32_t capacity = StoreLimits {}.maxFunctionInstances)
{
    auto rows = DispatchRowTable::reserve(std::make_shared<platform::SystemVirtualMemory>(), capacity);
    Require(rows.has_value());
    return std::move(*rows);
}

/// What StoreServices::dispatchRows holds for a store that keeps @p rows: keptDispatchRows() of @p capacity
/// where they are Kept, none where they are Omitted.
/// @param rows Whether the store keeps them.
/// @param capacity The most functions the store holds.
/// @return The rows, or none.
[[nodiscard]] inline std::optional<DispatchRowTable> dispatchRowsOf(
    DispatchRows rows, uint32_t capacity = StoreLimits {}.maxFunctionInstances)
{
    if (rows == DispatchRows::Omitted)
        return std::nullopt;
    return keptDispatchRows(capacity);
}

} // namespace isoline::runtime::testing
