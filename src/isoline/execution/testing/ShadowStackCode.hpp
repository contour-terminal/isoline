// SPDX-License-Identifier: Apache-2.0
#pragma once

// Hand-encoded arm64 code that runs the GCS row's sequences (compiler/machine/ShadowStack.hpp's
// ArmGcsSaveCode and ArmGcsUnwindCode, the bytes P6 emits) as a trampoline and its trap exit would, until
// P6's arm64 backend emits them itself: the subject of ShadowStackArm64_test. Two functions, sealed together:
//
//   run(depth, state): stp x29, x30, [sp, #-16]!; mov x29, sp; sub sp, sp, #16 (the slot, at [sp]); the
//     save; records sp, the entry stack pointer, in state; bl recurse.
//   recurse(depth, state): stp x29, x30, [sp, #-16]!; while depth is not 0, depth − 1 and bl recurse; at
//     the bottom it records sp and jumps to the exit, every frame and its return address left behind.
//   exit: sp = the entry stack pointer; the unwind; records the slot and, where it is not 0, gcspr_el0;
//     then run's own epilogue and ret, which under GCS must match the entry pushed by run's caller.
//
// So where GCS is off the slot holds 0 and the unwind is skipped; where it is on, the unwind pops every
// return address recurse pushed, and run returns. Test support, linked into no shipped binary.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <isoline/execution/CodeMemory.hpp>

namespace isoline::execution::testing
{

/// What run records, at the offsets its stores name.
struct ShadowStackRunState
{
    uint64_t entryStackPointer = 0;  ///< sp once run's frame is built: the slot's address.
    uint64_t savedSlot = 0;          ///< The slot as the exit read it: the save's shadow-stack pointer, or 0.
    uint64_t pointerAfterUnwind = 0; ///< gcspr_el0 after the unwind; 0 where the slot is.
    uint64_t deepestStackPointer = 0; ///< sp at the bottom of the recursion.
};

/// The bytes each frame recurse builds takes.
inline constexpr auto RecurseFrameBytes = uint64_t { 16 };

/// run's and recurse's code.
struct ShadowStackCode
{
    std::vector<std::byte> code; ///< The instructions.
    uint32_t runOffset = 0;      ///< Where run starts (a call target).
};

/// What the exit finds in the slot.
enum class SlotAtExit : uint8_t
{
    AsSaved, ///< What the save stored.
    /// A pointer that is not 0, stored over it before the unwind: GCS as if it went off between the save and
    /// the trap. The exit then records the slot but never reads gcspr_el0 (pointerAfterUnwind stays 0).
    Forged,
};

/// The code, its save and unwind ShadowStackTable's arm64 row's encodings.
/// @param slot What the exit finds in the slot.
[[nodiscard]] ShadowStackCode shadowStackCodeOf(SlotAtExit slot);

/// run's signature: run(depth, state).
using ShadowStackRun = void (*)(uint64_t depth, ShadowStackRunState* state);

/// ShadowStackCode sealed through the system's code memory.
class SealedShadowStackCode
{
  public:
    /// Seals @p code (Require: the seal succeeds).
    explicit SealedShadowStackCode(ShadowStackCode code);

    /// Calls run: @p depth frames of recurse below run's call, then the jump to the exit.
    /// @param depth How many times recurse calls itself.
    /// @return What run recorded.
    [[nodiscard]] ShadowStackRunState run(uint64_t depth) const;

  private:
    ShadowStackCode _code;                ///< The code.
    std::unique_ptr<ISealedCode> _sealed; ///< Its sealed copy.
};

} // namespace isoline::execution::testing
