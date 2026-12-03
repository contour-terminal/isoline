// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's per-OS hardening rows, what each places in generated code, and the verifier every
// Arm64Target::encode runs (P6 Decision "BTI landing pads and PAC signing are per-OS rows"). The OS row of a
// TargetDescription's ABI names a landing-pad policy and a return-address signing scheme; each is a few
// placements (an instruction at a site: a call target, a jump-table target, before a return), so a scheme is
// rows added, not emitters edited. Every instruction here is in HINT space: a NOP on a core without BTI or
// PAC (ARMv8.0), so the rows depend on the OS alone, never on the CPU's features.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/IndirectTargets.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::arm64
{

/// Whether an OS's generated code starts every indirect-branch target with a BTI landing pad.
enum class LandingPads : uint8_t
{
    None, ///< No pads: the OS does not enforce BTI on generated code.
    Bti,  ///< bti c (or paciasp) at every call target, bti j at every jump-table target.
};

/// What code with @p pads asks sealing to enforce (CompiledCode::branchTargets).
/// @param pads The OS row's landing pads.
/// @return ArmBti where the code carries BTI pads; None where it carries none.
[[nodiscard]] constexpr BranchTargetEnforcement branchTargetsOf(LandingPads pads) noexcept
{
    return pads == LandingPads::Bti ? BranchTargetEnforcement::ArmBti : BranchTargetEnforcement::None;
}

/// What one OS asks of generated code.
struct OsHardeningRow
{
    machine::OperatingSystemAbi abi; ///< The OS.
    LandingPads pads;                ///< Its landing pads.
    /// Its return-address signing (FrameDescription.hpp's, the signing column of every frame it builds).
    ReturnAddressSigning signing = ReturnAddressSigning::None;
};

/// One row per OperatingSystemAbi, in its order. SystemV (Linux, FreeBSD) matches distribution toolchains'
/// -mbranch-protection=standard; Windows matches MSVC's default (/guard:signret is opt-in); Apple's arm64
/// (not arm64e) processes use neither, and macOS does not enforce BTI.
inline constexpr auto OsHardeningTable = std::to_array<OsHardeningRow>({
    { .abi = machine::OperatingSystemAbi::SystemV,
      .pads = LandingPads::Bti,
      .signing = ReturnAddressSigning::KeyASpModifier },
    { .abi = machine::OperatingSystemAbi::Windows,
      .pads = LandingPads::None,
      .signing = ReturnAddressSigning::None },
    { .abi = machine::OperatingSystemAbi::Apple,
      .pads = LandingPads::None,
      .signing = ReturnAddressSigning::None },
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

/// Where generated code places a hardening instruction.
enum class HardeningSite : uint8_t
{
    CallTarget,   ///< The first instruction of every function, entry adapter and the trampoline.
    JumpTarget,   ///< The first instruction of every br_table target block.
    BeforeReturn, ///< Immediately before every ret.
};

/// One instruction a landing-pad policy places.
struct PadPlacementRow
{
    LandingPads pads;   ///< The policy.
    HardeningSite site; ///< Where.
    Mnemonic form;      ///< What.
};

/// What each landing-pad policy places: None nothing.
inline constexpr auto PadPlacementTable = std::to_array<PadPlacementRow>({
    { .pads = LandingPads::Bti, .site = HardeningSite::CallTarget, .form = Mnemonic::BtiC },
    { .pads = LandingPads::Bti, .site = HardeningSite::JumpTarget, .form = Mnemonic::BtiJ },
});

/// One instruction a signing scheme places.
struct SigningPlacementRow
{
    ReturnAddressSigning signing; ///< The scheme.
    HardeningSite site;           ///< Where.
    Mnemonic form;                ///< What.
};

/// What each signing scheme places: None nothing. Its CallTarget form takes the place of the pads' (paciasp
/// is an implicit bti c, which LandingPadTable states).
inline constexpr auto SigningPlacementTable = std::to_array<SigningPlacementRow>({
    { .signing = ReturnAddressSigning::KeyASpModifier,
      .site = HardeningSite::CallTarget,
      .form = Mnemonic::Paciasp },
    { .signing = ReturnAddressSigning::KeyASpModifier,
      .site = HardeningSite::BeforeReturn,
      .form = Mnemonic::Autiasp },
});

/// What reaches an indirect-branch target, and so which pads it accepts.
enum class IndirectTarget : uint8_t
{
    FunctionEntry,   ///< A function's entry: a blr (BTYPE 10).
    EntryAdapter,    ///< An entry adapter: the trampoline's blr.
    Trampoline,      ///< The trampoline: the host's call through a function pointer.
    JumpTableTarget, ///< A br_table target: br x17 (BTYPE 01).
};

/// Why code fails the hardening check.
enum class HardeningError : uint8_t
{
    MissingLandingPad,   ///< A target's first instruction is no pad.
    WrongLandingPadKind, ///< It is a pad that does not accept the branch that reaches it.
    UnsignedReturn, ///< Under a signing row: a frame's entry that does not sign, or a ret not authenticated.
};

/// A failure of the hardening check, and where.
struct HardeningFailure
{
    HardeningError error = HardeningError::MissingLandingPad; ///< What failed.
    uint32_t offset = 0;                                      ///< The offending word's offset in the code.

    /// Whether both are the same failure at the same word.
    [[nodiscard]] constexpr bool operator==(HardeningFailure const&) const noexcept = default;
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

/// One site and the branches a pad there must accept.
struct SitePadRow
{
    HardeningSite site;                ///< The site; equal to its index.
    std::optional<PadAccepts> accepts; ///< What its pad accepts; none where no branch lands.
};

/// Every site, in HardeningSite order: a call target's pad a blr, a jump target's a br; nothing lands before
/// a return.
inline constexpr auto SitePadTable = std::to_array<SitePadRow>({
    { .site = HardeningSite::CallTarget, .accepts = PadAccepts::Calls },
    { .site = HardeningSite::JumpTarget, .accepts = PadAccepts::Jumps },
    { .site = HardeningSite::BeforeReturn, .accepts = std::nullopt },
});

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, SitePadTable.size()))
            if (std::to_underlying(SitePadTable[index].site) != index)
                return false;
        return std::to_underlying(SitePadTable.back().site)
               == std::to_underlying(HardeningSite::BeforeReturn);
    }(),
    "SitePadTable lists every HardeningSite once, in order");

/// What a pad at @p site must accept: SitePadTable's row of it.
[[nodiscard]] constexpr std::optional<PadAccepts> padAcceptsAt(HardeningSite site) noexcept
{
    return SitePadTable[std::to_underlying(site)].accepts;
}

/// Whether @p form is a pad of LandingPadTable that accepts @p accepts.
[[nodiscard]] constexpr bool isPadFor(Mnemonic form, PadAccepts accepts) noexcept
{
    return std::ranges::any_of(LandingPadTable, [&](LandingPadRow const& row) {
        return row.form == form && row.accepts == accepts;
    });
}

static_assert(
    [] {
        // Every placement at a target site is a pad that lands that site's branch, so that what a row places
        // is what verifyLandingPads() accepts.
        for (auto const& row: PadPlacementTable)
            if (auto const accepts = padAcceptsAt(row.site); accepts && !isPadFor(row.form, *accepts))
                return false;
        for (auto const& row: SigningPlacementTable)
            if (auto const accepts = padAcceptsAt(row.site); accepts && !isPadFor(row.form, *accepts))
                return false;
        return true;
    }(),
    "every placement at a call or jump target must be a LandingPadTable pad for that branch");

/// The instruction @p row places at @p site: its signing scheme's there, else its landing-pad policy's.
/// @return It; none where the row places nothing.
[[nodiscard]] std::optional<Mnemonic> placementOf(OsHardeningRow const& row, HardeningSite site) noexcept;

/// Checks @p code against @p row (Require: each target's and label's offset is a word of @p code). Under
/// LandingPads::Bti every indirect-branch target starts with a pad that accepts its branch (paciasp counts as
/// bti c). Under a signing scheme every call target, each a frame's entry, starts with the scheme's signing
/// instruction, every ret is immediately preceded by its authenticating one, and no label is bound at a ret:
/// a direct branch there would return without authenticating. A ret is found as its word: no other word of
/// generated code can equal it (a jump-table entry is an offset within the 128 MiB a module spans). The check
/// is of the code's shape and its labels, not of its flow: what reaches a ret other than by falling into it
/// from its autiasp is a label, so every way in is covered.
/// @param code The code of one function, adapter or trampoline, from its start.
/// @param targets Each target's offset in @p code and kind.
/// @param labels The offset in @p code of every label bound in it: where a direct branch may land.
/// @param row The OS's row: under LandingPads::None and ReturnAddressSigning::None nothing is asked.
/// @return Nothing; or the first failure, naming the word's offset in @p code.
[[nodiscard]] std::expected<void, HardeningFailure> verifyLandingPads(
    std::span<std::byte const> code,
    std::span<std::pair<uint32_t, IndirectTarget> const> targets,
    std::span<uint32_t const> labels,
    OsHardeningRow const& row);

/// verifyLandingPads() of what was emitted into @p buffer from @p start to its end, the targets and labels
/// given as offsets into the buffer (Require: each at or past @p start).
/// @param buffer The buffer.
/// @param start Where the code begins: a function's, adapter's or the trampoline's first byte.
/// @param targets Each target's offset in @p buffer and kind.
/// @param labels The offset in @p buffer of every label bound past @p start.
/// @param row The row checked against.
/// @param memory What the offsets from @p start are kept in.
/// @return Nothing; or the first failure, its offset from @p start.
[[nodiscard]] std::expected<void, HardeningFailure> verifyEmittedHardening(
    machine::CodeBuffer const& buffer,
    uint64_t start,
    std::span<std::pair<uint64_t, IndirectTarget> const> targets,
    std::span<uint64_t const> labels,
    OsHardeningRow const& row,
    std::pmr::memory_resource& memory);

} // namespace isoline::compiler::arm64
