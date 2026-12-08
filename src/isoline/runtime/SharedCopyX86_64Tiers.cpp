// SPDX-License-Identifier: Apache-2.0
// The x86-64 kernel's tiers (runtime/SharedCopyX86_64.S, and .asm for MASM): one entry each, best first.

#include <array>

#include <isoline/runtime/SharedBulk.hpp>

extern "C"
{
    void isolineSharedCopyEvex512(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept;
    void isolineSharedCopyEvex256(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept;
    void isolineSharedCopyAvx2(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept;
    void isolineSharedCopySse2(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept;
}

namespace isoline::runtime
{

namespace
{
    using compiler::machine::CpuFeature;
    using compiler::machine::CpuFeatures;

    /// What the AVX-512 tiers have in common: vzeroupper (AVX), the zmm and opmask registers (F), byte masks
    /// (BW: vmovdqu8, kmovq) and the tail's mask, made by bzhi (BMI2).
    constexpr auto Evex = CpuFeatures {}
                              .with(CpuFeature::Avx)
                              .with(CpuFeature::Avx512F)
                              .with(CpuFeature::Avx512Bw)
                              .with(CpuFeature::Bmi2);

    /// Best first: zmm where it keeps the clock; where it does not, the same copy in ymm (ymm16 to ymm20
    /// too, and masks: VL); AVX2; then SSE2, which every x86-64 core runs.
    constexpr auto Tiers = std::to_array<SharedCopyTierRow>({
        { .tier = SharedCopyTier::Evex512,
          .needs = Evex,
          .registers = SharedCopyRegisters::Zmm,
          .entry = &isolineSharedCopyEvex512 },
        { .tier = SharedCopyTier::Evex256,
          .needs = Evex.with(CpuFeature::Avx512Vl),
          .registers = SharedCopyRegisters::UpTo256,
          .entry = &isolineSharedCopyEvex256 },
        { .tier = SharedCopyTier::Wide,
          .needs = CpuFeatures {}.with(CpuFeature::Avx).with(CpuFeature::Avx2),
          .registers = SharedCopyRegisters::UpTo256,
          .entry = &isolineSharedCopyAvx2 },
        { .tier = SharedCopyTier::Baseline,
          .needs = CpuFeatures {},
          .registers = SharedCopyRegisters::UpTo256,
          .entry = &isolineSharedCopySse2 },
    });
} // namespace

std::span<SharedCopyTierRow const> sharedCopyTiers() noexcept
{
    return Tiers;
}

} // namespace isoline::runtime
