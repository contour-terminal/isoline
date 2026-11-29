// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>

#include <isoline/execution/CodeRegistry.hpp>
#include <isoline/execution/FaultHandler.hpp>

namespace isoline::execution::testing
{

/// The fault handler's seam for its tests: what its registry holds, which no embedder reads.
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
};

} // namespace isoline::execution::testing
