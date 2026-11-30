// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/Hardening.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstring>
#include <ranges>

namespace isoline::compiler::arm64
{

namespace
{
    /// The branch that reaches a target of @p kind: a blr for every frame's entry, a br for a jump-table
    /// target.
    [[nodiscard]] constexpr PadAccepts branchOf(IndirectTarget kind) noexcept
    {
        switch (kind)
        {
            case IndirectTarget::FunctionEntry:
            case IndirectTarget::EntryAdapter:
            case IndirectTarget::Trampoline: return PadAccepts::Calls;
            case IndirectTarget::JumpTableTarget: return PadAccepts::Jumps;
        }
        return PadAccepts::Calls; // uncovered(target-without-case)
    }

    /// The word of @p code at @p offset (Require: within it).
    [[nodiscard]] uint32_t wordAt(std::span<std::byte const> code, std::size_t offset)
    {
        Require(offset % 4 == 0 && offset + 4 <= code.size());
        auto word = uint32_t { 0 };
        std::memcpy(&word, code.data() + offset, sizeof(word));
        return word;
    }

    /// The instruction signing scheme @p signing places at @p site; none where it places nothing.
    [[nodiscard]] std::optional<Mnemonic> signingFormAt(ReturnAddressSigning signing,
                                                        HardeningSite site) noexcept
    {
        for (auto const& placement: SigningPlacementTable)
            if (placement.signing == signing && placement.site == site)
                return placement.form;
        return std::nullopt;
    }

    /// The word of @p form, whose every field is fixed.
    [[nodiscard]] constexpr uint32_t wordOf(Mnemonic form) noexcept
    {
        return patternOf(encodingRow(form)).value;
    }
} // namespace

std::optional<Mnemonic> placementOf(OsHardeningRow const& row, HardeningSite site) noexcept
{
    if (auto const signedForm = signingFormAt(row.signing, site))
        return signedForm;
    for (auto const& placement: PadPlacementTable)
        if (placement.pads == row.pads && placement.site == site)
            return placement.form;
    return std::nullopt;
}

std::expected<void, HardeningFailure> verifyLandingPads(
    std::span<std::byte const> code,
    std::span<std::pair<uint32_t, IndirectTarget> const> targets,
    OsHardeningRow const& row)
{
    auto const fail = [](HardeningError error, std::size_t offset) {
        return std::unexpected { HardeningFailure { .error = error,
                                                    .offset = static_cast<uint32_t>(offset) } };
    };
    auto const sign = signingFormAt(row.signing, HardeningSite::CallTarget);
    for (auto const& [offset, kind]: targets)
    {
        auto const word = wordAt(code, offset);
        auto const branch = branchOf(kind);
        if (row.pads == LandingPads::Bti)
        {
            auto const pad = std::ranges::find_if(LandingPadTable, [word](LandingPadRow const& candidate) {
                return wordOf(candidate.form) == word;
            });
            if (pad == LandingPadTable.end())
                return fail(HardeningError::MissingLandingPad, offset);
            if (pad->accepts != branch)
                return fail(HardeningError::WrongLandingPadKind, offset);
        }
        // Every call target is a frame's entry, which signs its return address first.
        if (sign && branch == PadAccepts::Calls && word != wordOf(*sign))
            return fail(HardeningError::UnsignedReturn, offset);
    }
    auto const authenticate = signingFormAt(row.signing, HardeningSite::BeforeReturn);
    if (!authenticate)
        return {};
    for (auto const word: std::views::iota(std::size_t { 0 }, code.size() / 4))
        if (auto const offset = word * 4;
            wordAt(code, offset) == wordOf(Mnemonic::Ret)
            && (offset == 0 || wordAt(code, offset - 4) != wordOf(*authenticate)))
            return fail(HardeningError::UnsignedReturn, offset);
    return {};
}

} // namespace isoline::compiler::arm64
