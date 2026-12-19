// SPDX-License-Identifier: Apache-2.0
#pragma once

// Stand-ins a compiled engine's tests configure it with: a CPU of chosen features, and code memory that
// counts its seals. Linked into no shipped binary.

#include <atomic>
#include <cstdint>
#include <expected>
#include <memory>

#include <isoline/api/Types.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>

namespace isoline::api::testing
{

/// A CPU of the given features only, standing in for the running one.
class FakeCpu final: public ICpuFeatureProbe
{
  public:
    /// A CPU of @p features.
    /// @param features What it reports.
    explicit FakeCpu(CpuFeatures features) noexcept: _features { features } {}

    /// @return The features it was made with.
    [[nodiscard]] CpuFeatures features() const noexcept override { return _features; }

  private:
    CpuFeatures _features; ///< What it reports.
};

/// Code memory that counts its seals, sealing through the system's, or refusing every seal.
class CountingCodeMemory final: public ICodeMemory
{
  public:
    /// Whether it seals.
    enum class Sealing : uint8_t
    {
        Refused, ///< Every seal is refused MapRefused.
        Granted, ///< Every seal goes to the system's code memory.
    };

    /// Code memory that seals as @p sealing says.
    /// @param sealing Whether it seals.
    explicit CountingCodeMemory(Sealing sealing) noexcept: _sealing { sealing } {}

    /// Counts the seal, then refuses it or seals through the system's code memory.
    /// @param request What to seal.
    /// @return The sealed code, or MapRefused.
    [[nodiscard]] std::expected<std::unique_ptr<ISealedCode>, CodeMemoryError> seal(
        SealRequest const& request) override
    {
        _seals.fetch_add(1, std::memory_order_relaxed);
        if (_sealing == Sealing::Refused)
            return std::unexpected { CodeMemoryError::MapRefused };
        return execution::testing::systemCodeMemory().seal(request);
    }

    /// @return The seals asked for so far.
    [[nodiscard]] uint32_t seals() const noexcept { return _seals.load(std::memory_order_relaxed); }

  private:
    Sealing _sealing;                   ///< Whether it seals.
    std::atomic<uint32_t> _seals { 0 }; ///< The seals asked for so far.
};

} // namespace isoline::api::testing
