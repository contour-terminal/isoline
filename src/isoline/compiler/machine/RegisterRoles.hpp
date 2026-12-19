// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::compiler::machine
{

/// The general registers generated code pins, by their numbers in the target's register file (x86-64's
/// RegisterTable: rax 0 … r15 15): what the fault handler reads from a faulting thread's native context to
/// find its execution state, its instance, and its frame. One value per architecture
/// (TargetRow::registerRoles).
struct RegisterRoles
{
    uint8_t executionState = 0;  ///< The register holding the invocation's ExecutionState*.
    uint8_t instanceContext = 0; ///< The register holding the running function's InstanceContext*.
    uint8_t framePointer = 0;    ///< The frame pointer, from which a FrameSlot location is displaced.

    /// Whether both name the same registers.
    [[nodiscard]] constexpr bool operator==(RegisterRoles const&) const noexcept = default;
};

} // namespace isoline::compiler::machine
