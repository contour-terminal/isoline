// SPDX-License-Identifier: Apache-2.0
// The arm64 kernels' one tier: the copy and the fill in Q-register steps (runtime/SharedCopyArm64.S), which
// every arm64 core runs; the fill serves a shared memory and an unshared one alike, as on x86-64.

#include <array>

#include <isoline/runtime/SharedBulk.hpp>

extern "C"
{
    void isolineSharedCopyBaseline(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept;
    void isolineSharedFillBaseline(std::byte* destination, uint8_t value, uint64_t bytes) noexcept;
}

namespace isoline::runtime
{

namespace
{
    constexpr auto Tiers = std::to_array<SharedBulkTierRow>({
        { .tier = SharedBulkTier::Baseline,
          .needs = compiler::machine::CpuFeatures {},
          .registers = SharedBulkRegisters::UpTo256,
          .copy = &isolineSharedCopyBaseline,
          .fill = &isolineSharedFillBaseline,
          .unsharedFill = &isolineSharedFillBaseline },
    });
} // namespace

std::span<SharedBulkTierRow const> sharedBulkTiers() noexcept
{
    return Tiers;
}

} // namespace isoline::runtime
