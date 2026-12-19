// SPDX-License-Identifier: Apache-2.0
#pragma once

// Whether a fault is a guest's trap, decided from the faulting thread's context alone. A fault is a trap only
// when the kernel raised it (an AccessViolation or a BusError, never a sent signal), at a recorded fault site
// of registered guard-page code, and at an address inside that site's memory: from its base to the end of its
// reservation, or of its bytes when they reach further, plus the layout's guard. Anything else chains to the
// handler that would have run without Isoline: a host bug inside generated code, a wild pointer the compiler
// let through, a signal sent with kill. Pure, and async-signal-safe: no allocation, no lock, and the only
// memory it reads besides the registry is the faulting thread's own ExecutionState and InstanceContext,
// reached through the registers generated code pins.

#include <cstdint>
#include <variant>

#include <isoline/compiler/machine/RegisterRoles.hpp>
#include <isoline/execution/CodeRegistry.hpp>
#include <isoline/platform/FaultContext.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::execution
{

/// A fault that is a guest's trap: where the thread resumes, the trap it raises, and the step countdown it
/// raises it with.
struct TrapAtFault
{
    /// Where the thread resumes: its ExecutionState::faultResume, the trampoline's return site.
    std::uintptr_t resume = 0;
    runtime::TrapCode trap = runtime::TrapCode::OutOfBoundsMemoryAccess; ///< The site's trap.
    uint64_t stepsLeft = 0; ///< The countdown at the site, read from its location.

    /// Whether both are the same decision.
    [[nodiscard]] constexpr bool operator==(TrapAtFault const&) const noexcept = default;
};

/// A fault that is not a guest's: it goes to the handler that would have run without Isoline.
struct ChainFault
{
    /// Every chain is the same decision.
    [[nodiscard]] constexpr bool operator==(ChainFault const&) const noexcept = default;
};

/// What the handler does with a fault.
using FaultDecision = std::variant<ChainFault, TrapAtFault>;

/// Whether the fault @p context describes is a guest's trap.
/// @param context The faulting thread's state.
/// @param registry The guard-page code regions.
/// @param roles The registers the target's generated code pins (machine::TargetRow::registerRoles).
/// @return TrapAtFault for a kernel fault at a recorded site whose address lies in its memory's reach, of a
///         thread whose entry recorded where it resumes; else ChainFault.
[[nodiscard]] FaultDecision classifyFault(platform::IFaultContext const& context,
                                          CodeRegistry const& registry,
                                          compiler::machine::RegisterRoles roles) noexcept;

/// Applies @p trap to the faulting thread: stores its countdown and its trap in the thread's ExecutionState
/// as a trap site does (stepsLeft and PendingAbrupt, both trivially copyable, plain stores), then resumes the
/// thread at its ExecutionState::faultResume, the return site of the trampoline's call, which leaves through
/// the trap exit with the trap pending.
/// @param context The faulting thread's state, which classifyFault() returned @p trap for.
/// @param trap The decision.
/// @param roles The registers the target's generated code pins.
void applyTrap(platform::IFaultContext& context,
               TrapAtFault const& trap,
               compiler::machine::RegisterRoles roles) noexcept;

} // namespace isoline::execution
