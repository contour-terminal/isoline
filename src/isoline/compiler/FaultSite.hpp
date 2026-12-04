// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler
{

/// An instruction of generated code whose memory operand may fault in a guard page (FaultMode::MayFault):
/// where a fault the kernel raises is a guest trap rather than a crash, and what the handler needs to raise
/// it exactly.
struct FaultSite
{
    uint32_t codeOffset = 0; ///< Its first byte, into the module's code.
    uint32_t memory = 0;     ///< The memory it accesses.
    runtime::TrapCode trap = runtime::TrapCode::OutOfBoundsMemoryAccess; ///< The trap a fault there is.
    machine::FaultSiteLocation stepCountdown {}; ///< Where the step countdown is when it faults.

    /// Whether both are the same site.
    [[nodiscard]] constexpr bool operator==(FaultSite const&) const noexcept = default;
};

static_assert(sizeof(FaultSite) == FaultSiteBytes,
              "a fault site's record is the published 20 bytes (CompileLimits)");

} // namespace isoline::compiler
