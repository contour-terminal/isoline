// SPDX-License-Identifier: Apache-2.0
#pragma once

// What compiled code promises about the addresses reached indirectly: the alignment of its call targets, and
// the landing pads at its branch targets. The Compiler emits both; sealing (execution::SealRequest) checks
// the one and may enforce the other.

#include <cstdint>

namespace isoline::compiler
{

/// The alignment of every offset host code calls indirectly (the entry trampoline's): what Windows Control
/// Flow Guard marks call targets in, so that the Compiler pads before the trampoline in every mode, and what
/// sealing checks (execution::SealRequest::callTargets).
inline constexpr auto CallTargetAlignment = uint32_t { 16 };

/// Which branch-target landing pads generated code carries, so that sealing may enforce them.
enum class BranchTargetEnforcement : uint8_t
{
    None,   ///< None: indirect branches may land anywhere (x86-64, and arm64 code without pads).
    ArmBti, ///< arm64 BTI pads at every indirect target (P6 sets it where its OsHardeningRow emits them).
};

/// The last BranchTargetEnforcement enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastBranchTargetEnforcement = BranchTargetEnforcement::ArmBti;

} // namespace isoline::compiler
