// SPDX-License-Identifier: Apache-2.0
#pragma once

// One instruction, run (#536): its bytes, encoded by the target's encoder, between a fixed prologue that
// loads four registers and the flags from a MachineState and an epilogue that stores them back, sealed into
// code memory and called; four 128-bit vector registers too, in and out (#528's A0), for the SIMD and float
// meanings. The tests that hold each target's instruction meanings (x86_64/Meanings.def,
// arm64/Meanings.def) to the CPU run their samples through it, where the host runs the target.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::machine::testing
{

/// The registers an instruction run by executeOne() reads and writes, and the flags.
struct MachineState
{
    /// arm64: x0 to x3; x86-64: rax, rcx, rdx and rbx, in that order.
    std::array<uint64_t, 4> registers {};
    /// arm64: NZCV, N at bit 31; x86-64: RFLAGS, of which the harness sets CF, PF, ZF, SF and OF only.
    uint64_t flags = 0;
    /// The word before the vectors, which their alignment leaves unused.
    uint64_t unused = 0;
    /// The 128-bit vector registers, each its low and high 64 bits: arm64's v0 to v3, x86-64's xmm0 to xmm3.
    /// At offset 48, 16-byte aligned, where the harness loads and stores them in pairs (arm64) or one by one.
    alignas(16) std::array<std::array<uint64_t, 2>, 4> vectors {};
};

static_assert(offsetof(MachineState, flags) == 32 && offsetof(MachineState, vectors) == 48,
              "executeOne()'s harness reads and writes a MachineState at these offsets");

/// Why executeOne() ran nothing.
enum class ExecuteOneError : uint8_t
{
    AnotherArchitecture, ///< The host does not run the target's code.
    CodeMemoryRefused,   ///< The code memory would not seal the code.
};

/// The x86-64 flags the harness sets from a MachineState: CF, PF, ZF, SF and OF.
inline constexpr auto X64ArithmeticFlags = uint64_t { 0x8C5 };

/// Runs @p instruction once on @p input.
/// @param architecture The instruction's target.
/// @param instruction Its bytes, which read and write only the registers of a MachineState (and the flags).
/// @param input The registers and flags before it.
/// @return The registers and flags after it; or why it did not run.
[[nodiscard]] std::expected<MachineState, ExecuteOneError> executeOne(Architecture architecture,
                                                                      std::span<uint8_t const> instruction,
                                                                      MachineState const& input);

} // namespace isoline::compiler::machine::testing
