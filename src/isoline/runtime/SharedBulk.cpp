// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/SharedBulk.hpp>

#include <algorithm>

#include <isoline/meta/Check.hpp>

namespace isoline::runtime
{

namespace
{
    /// The row this host runs, decided once.
    [[nodiscard]] SharedCopyTierRow const& hostSharedCopyRow() noexcept
    {
        static auto const& row = []() noexcept -> SharedCopyTierRow const& {
            auto const features = execution::HostCpuFeatureProbe {}.features();
            return sharedCopyTierFor(
                sharedCopyTiers(), features, execution::zmmFrequencyOf(execution::hostCpuVendor(), features));
        }();
        return row;
    }
} // namespace

void relaxedSharedCopy(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept
{
    relaxedSharedCopyWith(RelaxedSharedSteps {}, destination, source, bytes);
}

SharedCopyTierRow const& sharedCopyTierFor(std::span<SharedCopyTierRow const> tiers,
                                           compiler::machine::CpuFeatures features,
                                           execution::ZmmFrequency zmm) noexcept
{
    ISOLINE_PRECONDITION(!tiers.empty() && tiers.back().needs == compiler::machine::CpuFeatures {}
                         && tiers.back().registers != SharedCopyRegisters::Zmm);
    auto const runs = [&](SharedCopyTierRow const& row) {
        return features.containsAll(row.needs)
               && (row.registers != SharedCopyRegisters::Zmm || zmm == execution::ZmmFrequency::Kept);
    };
    return *std::ranges::find_if(tiers, runs);
}

SharedCopyTier hostSharedCopyTier() noexcept
{
    return hostSharedCopyRow().tier;
}

SharedCopyEntry hostSharedCopyEntry() noexcept
{
    return hostSharedCopyRow().entry;
}

void sharedCopyKernel(SharedCopyTier tier,
                      std::byte* destination,
                      std::byte const* source,
                      uint64_t bytes) noexcept
{
    auto const tiers = sharedCopyTiers();
    auto const found = std::ranges::find(tiers, tier, &SharedCopyTierRow::tier);
    (found != tiers.end() ? *found : tiers.back()).entry(destination, source, bytes);
}

void sharedCopy(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept
{
    hostSharedCopyRow().entry(destination, source, bytes);
}

void sharedFill(std::byte* destination, uint8_t value, uint64_t bytes) noexcept
{
    relaxedSharedFillWith(RelaxedSharedSteps {}, destination, value, bytes);
}

void sharedWrite(std::byte* destination, std::span<std::byte const> source) noexcept
{
    relaxedSharedWriteWith(RelaxedSharedSteps {}, destination, source);
}

} // namespace isoline::runtime
