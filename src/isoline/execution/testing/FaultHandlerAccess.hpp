// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstdint>
#include <optional>

#include <isoline/execution/CodeRegistry.hpp>
#include <isoline/execution/FaultHandler.hpp>

namespace isoline::execution::testing
{

/// The fault handler's seam for its tests: what its registry holds, and how many faults it converted, which
/// no embedder reads.
class FaultHandlerAccess
{
  public:
    /// The registered code that holds @p pc: what a fault there is classified against.
    /// @param handler The handler.
    /// @param pc A program counter.
    /// @return Its region; or std::nullopt when no registered code holds it.
    [[nodiscard]] static std::optional<CodeRegion> regionAt(FaultHandler const& handler,
                                                            std::uintptr_t pc) noexcept
    {
        return handler._registry.find(pc);
    }

    /// The faults @p handler turned into traps since it was installed: what a test reads to know that a trap
    /// came from a fault, not from an explicit check.
    /// @param handler The handler.
    /// @return The count.
    [[nodiscard]] static uint64_t convertedFaults(FaultHandler const& handler) noexcept
    {
        return handler._convertedFaults.load(std::memory_order_relaxed);
    }
};

} // namespace isoline::execution::testing
