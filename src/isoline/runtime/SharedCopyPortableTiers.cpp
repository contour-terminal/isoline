// SPDX-License-Identifier: Apache-2.0
// The one tier of a build without bulk kernels: the relaxed C++ steps for a shared memory
// (relaxedSharedCopy(), relaxedSharedFill()), std::memset for an unshared one.

#include <array>

#include <isoline/runtime/SharedBulk.hpp>

namespace isoline::runtime
{

namespace
{
    constexpr auto Tiers = std::to_array<SharedBulkTierRow>({
        { .tier = SharedBulkTier::Baseline,
          .needs = compiler::machine::CpuFeatures {},
          .registers = SharedBulkRegisters::UpTo256,
          .copy = &relaxedSharedCopy,
          .fill = &relaxedSharedFill,
          .unsharedFill = &memsetFill },
    });
} // namespace

std::span<SharedBulkTierRow const> sharedBulkTiers() noexcept
{
    return Tiers;
}

} // namespace isoline::runtime
