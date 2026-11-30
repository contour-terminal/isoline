// SPDX-License-Identifier: Apache-2.0
// BtiCodeMemory where no BTI is enforced (every system but arm64 Linux): nothing is sealed, and no helper
// runs.

#include <chrono>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

#include <isoline/execution/testing/BtiCodeMemory.hpp>

namespace isoline::execution::testing
{

BranchTargetEnforcement branchTargetEnforcement() noexcept
{
    return BranchTargetEnforcement::Unavailable;
}

std::expected<std::unique_ptr<ISealedCode>, CodeMemoryError> BtiCodeMemory::seal(
    std::span<std::byte const> /*bytes*/)
{
    return std::unexpected { CodeMemoryError::ProtectRefused };
}

std::optional<ProcessEnd> runHardeningHelper(std::string_view /*path*/,
                                             HardeningHelperProgram /*program*/,
                                             std::chrono::milliseconds /*deadline*/)
{
    return std::nullopt;
}

} // namespace isoline::execution::testing
