// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's branch layout (P6 Decision "Branch ranges"): b.cond, cbz and cbnz reach −1 MiB … 1 MiB − 4 and tbz
// and tbnz −32 KiB … 32 KiB − 4, so a conditional branch to a block out of reach is relaxed into the inverted
// branch over an unconditional b (±128 MiB). layoutBranches() lays the function out in block order with
// every conditional branch short, and iterates: each pass sizes every instruction by the encoder's own
// expansion (Expansion.hpp, into a SizingAssembler), and relaxes each short branch whose block lies out of
// its fixup's range. Sizes only grow, so the forms reach a fixed point; past MaximumRelaxationPasses every
// relaxable branch is relaxed, which is always in range, and one more pass sizes that. Each pass is O(n) in
// the function's instructions, and each polls the compile's cancellation as it ends. The encoder (Task 9)
// emits the function with the same forms and Requires that it emitted codeBytes.

#include <cstdint>
#include <expected>
#include <memory_resource>
#include <vector>

#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/machine/Linearize.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>

namespace isoline::compiler::arm64
{

class IPseudoExpander;

/// How a conditional branch is emitted.
enum class BranchForm : uint8_t
{
    Short,   ///< As it is: one word, its displacement in its own field (or no branch at all).
    Relaxed, ///< The inverted condition over a b: two words, the b reaching the block (a far b.al or b.nv,
             ///< which always branches: the b alone).
};

/// The most layout passes before every relaxable branch is relaxed.
inline constexpr uint8_t MaximumRelaxationPasses = 8;

/// The passes a layout that reaches no fixed point runs: every relaxing one, then the one that sizes the
/// function with every relaxable branch relaxed.
inline constexpr uint8_t FallbackPasses = MaximumRelaxationPasses + 1;

/// A function's layout: each instruction's branch form, where each block starts, and the function's size.
struct BranchLayout
{
    std::pmr::vector<BranchForm> forms;      ///< Per instruction, by index: its form (Short for any but a
                                             ///< conditional branch to a block).
    std::pmr::vector<uint32_t> blockOffsets; ///< Per block, by BlockId: its offset from the body's start,
                                             ///< past the prologue (0 for a block the order leaves out).
    /// Per far branch (IAssembler::farBranchTo()), by its index in emission order: its form. A branch to an
    /// out-of-line path or a trap site, laid out after the body, is relaxed exactly as a block's is.
    std::pmr::vector<BranchForm> farForms;
    uint32_t codeBytes = 0; ///< The bytes the encoder emits for the function's body.
    uint8_t passes = 0;     ///< How many layout passes ran: at most
                            ///< MaximumRelaxationPasses, or FallbackPasses.
};

/// Lays out @p function's blocks in @p order and relaxes its conditional branches to a fixed point.
/// @param function The function, allocated: physical registers, its moves set.
/// @param order Its block layout; every block a branch reaches is laid out.
/// @param memory What the layout and the passes allocate from.
/// @param poll The compile's cancellation, stepped by the function's instructions once per pass.
/// @param lowering What sizes the frame's pseudo-instructions, as the encoder emits them; null for a
///                 function without any.
/// @return The layout; or InternalVerificationFailed (pass "branch-layout") for a relaxable b.al or b.nv,
///         whose inversion would never branch (the selector emits b for an unconditional branch); or
///         Cancelled, once a pass's poll was answered so.
[[nodiscard]] std::expected<BranchLayout, CompileError> layoutBranches(
    machine::MachineFunction const& function,
    machine::BlockOrder const& order,
    std::pmr::memory_resource& memory,
    CancellationPoll& poll,
    IPseudoExpander* lowering = nullptr);

} // namespace isoline::compiler::arm64
