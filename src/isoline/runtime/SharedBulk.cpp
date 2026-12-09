// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/SharedBulk.hpp>

#include <algorithm>
#include <cstring>

#include <isoline/meta/Check.hpp>

namespace isoline::runtime
{

namespace
{
    /// The row this host runs, decided once.
    [[nodiscard]] SharedBulkTierRow const& hostSharedBulkRow() noexcept
    {
        static auto const& row = []() noexcept -> SharedBulkTierRow const& {
            auto const features = execution::HostCpuFeatureProbe {}.features();
            return sharedBulkTierFor(
                sharedBulkTiers(), features, execution::zmmFrequencyOf(execution::hostCpuVendor(), features));
        }();
        return row;
    }

    /// The row of @p tier in this build's tiers, else their last.
    [[nodiscard]] SharedBulkTierRow const& rowOf(SharedBulkTier tier) noexcept
    {
        auto const tiers = sharedBulkTiers();
        auto const found = std::ranges::find(tiers, tier, &SharedBulkTierRow::tier);
        return found != tiers.end() ? *found : tiers.back();
    }
} // namespace

void relaxedSharedCopy(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept
{
    relaxedSharedCopyWith(RelaxedSharedSteps {}, destination, source, bytes);
}

SharedBulkTierRow const& sharedBulkTierFor(std::span<SharedBulkTierRow const> tiers,
                                           compiler::machine::CpuFeatures features,
                                           execution::ZmmFrequency zmm) noexcept
{
    ISOLINE_PRECONDITION(!tiers.empty() && tiers.back().needs == compiler::machine::CpuFeatures {}
                         && tiers.back().registers != SharedBulkRegisters::Zmm);
    auto const runs = [&](SharedBulkTierRow const& row) {
        return features.containsAll(row.needs)
               && (row.registers != SharedBulkRegisters::Zmm || zmm == execution::ZmmFrequency::Kept);
    };
    return *std::ranges::find_if(tiers, runs);
}

SharedBulkTier hostSharedBulkTier() noexcept
{
    return hostSharedBulkRow().tier;
}

SharedCopyEntry hostSharedCopyEntry() noexcept
{
    return hostSharedBulkRow().copy;
}

SharedFillEntry hostSharedFillEntry() noexcept
{
    return hostSharedBulkRow().fill;
}

SharedFillEntry hostUnsharedFillEntry() noexcept
{
    return hostSharedBulkRow().unsharedFill;
}

void sharedCopyKernel(SharedBulkTier tier,
                      std::byte* destination,
                      std::byte const* source,
                      uint64_t bytes) noexcept
{
    rowOf(tier).copy(destination, source, bytes);
}

void sharedFillKernel(SharedBulkTier tier, std::byte* destination, uint8_t value, uint64_t bytes) noexcept
{
    rowOf(tier).fill(destination, value, bytes);
}

void sharedCopy(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept
{
    hostSharedBulkRow().copy(destination, source, bytes);
}

void relaxedSharedFill(std::byte* destination, uint8_t value, uint64_t bytes) noexcept
{
    relaxedSharedFillWith(RelaxedSharedSteps {}, destination, value, bytes);
}

void memsetFill(std::byte* destination, uint8_t value, uint64_t bytes) noexcept
{
    std::memset(destination, value, static_cast<std::size_t>(bytes));
}

void sharedFill(std::byte* destination, uint8_t value, uint64_t bytes) noexcept
{
    hostSharedBulkRow().fill(destination, value, bytes);
}

void unsharedFill(std::byte* destination, uint8_t value, uint64_t bytes) noexcept
{
    hostSharedBulkRow().unsharedFill(destination, value, bytes);
}

void sharedWrite(std::byte* destination, std::span<std::byte const> source) noexcept
{
    relaxedSharedWriteWith(RelaxedSharedSteps {}, destination, source);
}

} // namespace isoline::runtime
