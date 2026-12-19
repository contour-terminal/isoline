// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <atomic>
#include <cstdint>

#include <isoline/execution/CodeRegistry.hpp>

namespace isoline::execution::testing
{

/// The registry's seam for its tests: holds a slot torn, as a writer midway through it would, and removes a
/// slot directly.
class CodeRegistryAccess
{
  public:
    /// Makes slot @p index's sequence odd: every find() then reads it as torn, MaximumSlotReads times.
    /// @param registry The registry.
    /// @param index A slot of it, settled (Require).
    static void tear(CodeRegistry& registry, uint32_t index) noexcept
    {
        Require(index < registry._slots.size());
        auto const before = registry._slots[index].sequence.fetch_add(1, std::memory_order_acq_rel);
        Require(before % 2 == 0);
    }

    /// Removes slot @p index's region as a registration's destruction does: what a contract test calls on a
    /// slot no registration holds.
    /// @param registry The registry.
    /// @param index A slot of it.
    static void remove(CodeRegistry& registry, uint32_t index) noexcept { registry.remove(index); }

    /// Makes slot @p index's sequence even again, after tear().
    /// @param registry The registry.
    /// @param index A slot of it, torn (Require).
    static void settle(CodeRegistry& registry, uint32_t index) noexcept
    {
        Require(index < registry._slots.size());
        auto const before = registry._slots[index].sequence.fetch_add(1, std::memory_order_acq_rel);
        Require(before % 2 != 0);
    }
};

} // namespace isoline::execution::testing
