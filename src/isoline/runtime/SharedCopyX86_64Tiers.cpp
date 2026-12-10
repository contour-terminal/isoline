// SPDX-License-Identifier: Apache-2.0
// The x86-64 kernels' tiers (runtime/SharedCopyX86_64.S, and .asm for MASM): a copy and a fill each, best
// first.

#include <array>

#include <isoline/runtime/SharedBulk.hpp>

extern "C"
{
    void isolineSharedCopyEvex512(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept;
    void isolineSharedCopyEvex256(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept;
    void isolineSharedCopyAvx2(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept;
    void isolineSharedCopySse2(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept;
    void isolineSharedFillEvex512(std::byte* destination, uint8_t value, uint64_t bytes) noexcept;
    void isolineSharedFillEvex256(std::byte* destination, uint8_t value, uint64_t bytes) noexcept;
    void isolineSharedFillAvx2(std::byte* destination, uint8_t value, uint64_t bytes) noexcept;
    void isolineSharedFillSse2(std::byte* destination, uint8_t value, uint64_t bytes) noexcept;
}

namespace isoline::runtime
{

namespace
{
    using compiler::machine::CpuFeature;
    using compiler::machine::CpuFeatures;

    /// What the AVX-512 tiers have in common: vzeroupper (AVX), the zmm and opmask registers (F), byte masks
    /// (BW: vmovdqu8, kmovq, vpbroadcastb of a general register) and the tail's mask, made by bzhi (BMI2).
    constexpr auto Evex = CpuFeatures {}
                              .with(CpuFeature::Avx)
                              .with(CpuFeature::Avx512F)
                              .with(CpuFeature::Avx512Bw)
                              .with(CpuFeature::Bmi2);

    /// Best first: zmm where it keeps the clock; where it does not, the same copy in ymm (ymm16 to ymm20
    /// too, and masks: VL); AVX2; then SSE2, which every x86-64 core runs.
    constexpr auto Tiers = std::to_array<SharedBulkTierRow>({
        { .tier = SharedBulkTier::Evex512,
          .needs = Evex,
          .registers = SharedBulkRegisters::Zmm,
          .copy = &isolineSharedCopyEvex512,
          .fill = &isolineSharedFillEvex512,
          .unsharedFill = &isolineSharedFillEvex512 },
        { .tier = SharedBulkTier::Evex256,
          .needs = Evex.with(CpuFeature::Avx512Vl),
          .registers = SharedBulkRegisters::UpTo256,
          .copy = &isolineSharedCopyEvex256,
          .fill = &isolineSharedFillEvex256,
          .unsharedFill = &isolineSharedFillEvex256 },
        { .tier = SharedBulkTier::Wide,
          .needs = CpuFeatures {}.with(CpuFeature::Avx).with(CpuFeature::Avx2),
          .registers = SharedBulkRegisters::UpTo256,
          .copy = &isolineSharedCopyAvx2,
          .fill = &isolineSharedFillAvx2,
          .unsharedFill = &isolineSharedFillAvx2 },
        { .tier = SharedBulkTier::Baseline,
          .needs = CpuFeatures {},
          .registers = SharedBulkRegisters::UpTo256,
          .copy = &isolineSharedCopySse2,
          .fill = &isolineSharedFillSse2,
          .unsharedFill = &isolineSharedFillSse2 },
    });
} // namespace

std::span<SharedBulkTierRow const> sharedBulkTiers() noexcept
{
    return Tiers;
}

} // namespace isoline::runtime
