// SPDX-License-Identifier: Apache-2.0
// The arm64 kernel's one tier (runtime/SharedCopyArm64.S): Q-register steps, which every arm64 core runs.

#include <array>

#include <isoline/runtime/SharedBulk.hpp>

extern "C" void isolineSharedCopyBaseline(std::byte* destination,
                                          std::byte const* source,
                                          uint64_t bytes) noexcept;

namespace isoline::runtime
{

namespace
{
    constexpr auto Tiers = std::to_array<SharedCopyTierRow>({
        { .tier = SharedCopyTier::Baseline,
          .needs = compiler::machine::CpuFeatures {},
          .registers = SharedCopyRegisters::UpTo256,
          .entry = &isolineSharedCopyBaseline },
    });
} // namespace

std::span<SharedCopyTierRow const> sharedCopyTiers() noexcept
{
    return Tiers;
}

} // namespace isoline::runtime
