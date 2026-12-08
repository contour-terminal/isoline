// SPDX-License-Identifier: Apache-2.0
// The one tier of a build without a shared copy kernel: the relaxed C++ steps (relaxedSharedCopy()).

#include <array>

#include <isoline/runtime/SharedBulk.hpp>

namespace isoline::runtime
{

namespace
{
    constexpr auto Tiers = std::to_array<SharedCopyTierRow>({
        { .tier = SharedCopyTier::Baseline,
          .needs = compiler::machine::CpuFeatures {},
          .registers = SharedCopyRegisters::UpTo256,
          .entry = &relaxedSharedCopy },
    });
} // namespace

std::span<SharedCopyTierRow const> sharedCopyTiers() noexcept
{
    return Tiers;
}

} // namespace isoline::runtime
