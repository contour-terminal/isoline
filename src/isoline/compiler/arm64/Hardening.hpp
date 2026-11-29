// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's per-OS hardening rows and the landing-pad verifier every Arm64Target::encode runs (P6 Decision
// "BTI landing pads and PAC signing are per-OS rows"). Task 9 lands the hook against rows that place no
// pads yet; Task 12 sets SystemV's to Bti, adds the signing column and the emitters that place the pads.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::arm64
{

/// Whether an OS's generated code starts every indirect-branch target with a BTI landing pad.
enum class LandingPads : uint8_t
{
    None, ///< No pads: the OS does not enforce BTI on generated code.
    Bti,  ///< bti c (or paciasp) at every call target, bti j at every jump-table target.
};

/// What one OS asks of generated code.
struct OsHardeningRow
{
    machine::OperatingSystemAbi abi; ///< The OS.
    LandingPads pads;                ///< Its landing pads.
};

/// One row per OperatingSystemAbi, in its order. None everywhere until Task 12 places the pads.
inline constexpr auto OsHardeningTable = std::to_array<OsHardeningRow>({
    { .abi = machine::OperatingSystemAbi::SystemV, .pads = LandingPads::None },
    { .abi = machine::OperatingSystemAbi::Windows, .pads = LandingPads::None },
    { .abi = machine::OperatingSystemAbi::Apple, .pads = LandingPads::None },
});

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, OsHardeningTable.size()))
            if (std::to_underlying(OsHardeningTable[index].abi) != index)
                return false;
        return true;
    }(),
    "OsHardeningTable must hold one row per OperatingSystemAbi, in its order");

/// The row of @p abi.
[[nodiscard]] constexpr OsHardeningRow const& hardeningFor(machine::OperatingSystemAbi abi) noexcept
{
    return OsHardeningTable[std::to_underlying(abi)];
}

/// What reaches an indirect-branch target, and so which pads it accepts.
enum class IndirectTarget : uint8_t
{
    FunctionEntry,   ///< A function's entry: a blr (BTYPE 10).
    EntryAdapter,    ///< An entry adapter: the trampoline's blr.
    Trampoline,      ///< The trampoline: the host's call through a function pointer.
    JumpTableTarget, ///< A br_table target: br x17 (BTYPE 01).
};

/// Why code fails the landing-pad check.
enum class HardeningError : uint8_t
{
    MissingLandingPad,   ///< A target's first instruction is no pad.
    WrongLandingPadKind, ///< It is a pad that does not accept the branch that reaches it.
};

/// The branches a pad accepts.
enum class PadAccepts : uint8_t
{
    Calls, ///< blr (BTYPE 10).
    Jumps, ///< br (BTYPE 01).
};

/// One landing pad: its form and what it accepts.
struct LandingPadRow
{
    Mnemonic form;      ///< The instruction.
    PadAccepts accepts; ///< The branches it lands.
};

/// Every pad generated code places (paciasp is an implicit bti c).
inline constexpr auto LandingPadTable = std::to_array<LandingPadRow>({
    { .form = Mnemonic::BtiC, .accepts = PadAccepts::Calls },
    { .form = Mnemonic::Paciasp, .accepts = PadAccepts::Calls },
    { .form = Mnemonic::BtiJ, .accepts = PadAccepts::Jumps },
});

/// Checks that every indirect-branch target of @p code starts with a pad that accepts its branch, under
/// @p row (Require: each offset is a word of @p code).
/// @param code The code, from its start.
/// @param targets Each target's offset in @p code and kind.
/// @param row The OS's row: under LandingPads::None nothing is asked.
/// @return Nothing; or the first failure.
[[nodiscard]] std::expected<void, HardeningError> verifyLandingPads(
    std::span<std::byte const> code,
    std::span<std::pair<uint32_t, IndirectTarget> const> targets,
    OsHardeningRow const& row);

} // namespace isoline::compiler::arm64
