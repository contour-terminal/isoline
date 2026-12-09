// SPDX-License-Identifier: Apache-2.0
// The arm64 kernels' one tier: the copy in Q-register steps (runtime/SharedCopyArm64.S), which every arm64
// core runs; no fill kernel, so a shared memory fills in relaxed steps and an unshared one through
// std::memset.

#include <array>

#include <isoline/runtime/SharedBulk.hpp>

extern "C" void isolineSharedCopyBaseline(std::byte* destination,
                                          std::byte const* source,
                                          uint64_t bytes) noexcept;

namespace isoline::runtime
{

namespace
{
    constexpr auto Tiers = std::to_array<SharedBulkTierRow>({
        { .tier = SharedBulkTier::Baseline,
          .needs = compiler::machine::CpuFeatures {},
          .registers = SharedBulkRegisters::UpTo256,
          .copy = &isolineSharedCopyBaseline,
          .fill = &relaxedSharedFill,
          .unsharedFill = &memsetFill },
    });
} // namespace

std::span<SharedBulkTierRow const> sharedBulkTiers() noexcept
{
    return Tiers;
}

} // namespace isoline::runtime
