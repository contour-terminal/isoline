// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::machine
{

/// Where a value lives at a point of generated code, as the fault handler reads it there.
enum class FaultSiteLocationKind : uint8_t
{
    /// In the execution state: generated code stored it before the point, so the handler reads it where a
    /// trap exit does (the step countdown before every access that may fault).
    ExecutionState,
    Register,  ///< In a physical register of the native context.
    FrameSlot, ///< In a slot of the frame, at a displacement from the frame pointer.
};

/// A value's location at a point of generated code.
struct FaultSiteLocation
{
    FaultSiteLocationKind kind = FaultSiteLocationKind::ExecutionState; ///< Which kind of place.
    uint8_t registerNumber = 0;    ///< Register: its number in the general register file.
    int32_t frameDisplacement = 0; ///< FrameSlot: its displacement from the frame pointer.

    /// Whether both name the same place.
    [[nodiscard]] constexpr bool operator==(FaultSiteLocation const&) const noexcept = default;
};

/// What a fault at an instruction is: the trap it raises, and where the step countdown is then.
struct AccessFault
{
    runtime::TrapCode trap = runtime::TrapCode::OutOfBoundsMemoryAccess; ///< The trap a fault there is.
    FaultSiteLocation stepCountdown {}; ///< Where the step countdown is when it faults.
};

/// What a fault of a memory operand that may fault in a guard page is (FaultMode::MayFault), the one mapping
/// every target's encoder records its fault sites from: an out-of-bounds memory access, with the step
/// countdown in the execution state, since translation stores the live countdown before every such access and
/// the verifier holds every pass to it. Until the register-resident countdown (P5 T19) locates it at the
/// site, no site has the Register or FrameSlot kind.
inline constexpr auto MemoryAccessFault =
    AccessFault { .trap = runtime::TrapCode::OutOfBoundsMemoryAccess,
                  .stepCountdown = FaultSiteLocation { .kind = FaultSiteLocationKind::ExecutionState } };

} // namespace isoline::compiler::machine
