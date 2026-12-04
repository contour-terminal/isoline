// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>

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

/// The last FaultSiteLocationKind enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastFaultSiteLocationKind = FaultSiteLocationKind::FrameSlot;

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
/// countdown in the general register @p countdownRegister, where the access names one
/// (MemoryOperand::countdown: translation names the live countdown to the access, and the allocator keeps it
/// in a register there), else in the execution state, which then holds the live one (the verifier holds
/// every pass to one or the other). No site has the FrameSlot kind: the allocator gives the countdown a
/// register at the access, reloading it there if it was spilled.
/// @param countdownRegister The number of the general register holding the countdown, if one does.
/// @return The fault.
[[nodiscard]] constexpr AccessFault memoryAccessFault(std::optional<uint8_t> countdownRegister) noexcept
{
    auto const countdown = countdownRegister
                               ? FaultSiteLocation { .kind = FaultSiteLocationKind::Register,
                                                     .registerNumber = *countdownRegister }
                               : FaultSiteLocation { .kind = FaultSiteLocationKind::ExecutionState };
    return AccessFault { .trap = runtime::TrapCode::OutOfBoundsMemoryAccess, .stepCountdown = countdown };
}

} // namespace isoline::compiler::machine
