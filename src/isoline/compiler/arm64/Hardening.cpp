// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/Hardening.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstring>

namespace isoline::compiler::arm64
{

namespace
{
    /// The branch that reaches a target of @p kind.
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
} // namespace

std::expected<void, HardeningError> verifyLandingPads(
    std::span<std::byte const> code,
    std::span<std::pair<uint32_t, IndirectTarget> const> targets,
    OsHardeningRow const& row)
{
    if (row.pads == LandingPads::None)
        return {};
    for (auto const& [offset, kind]: targets)
    {
        Require(offset % 4 == 0 && offset + 4 <= code.size());
        auto word = uint32_t { 0 };
        std::memcpy(&word, code.data() + offset, sizeof(word));
        auto const pad = std::ranges::find_if(LandingPadTable, [word](LandingPadRow const& candidate) {
            return patternOf(encodingRow(candidate.form)).value == word;
        });
        if (pad == LandingPadTable.end())
            return std::unexpected { HardeningError::MissingLandingPad };
        if (pad->accepts != branchOf(kind))
            return std::unexpected { HardeningError::WrongLandingPadKind };
    }
    return {};
}

} // namespace isoline::compiler::arm64
