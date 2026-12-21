// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:random (P14a Task 12): random, insecure and insecure-seed over WasiServices' random sources.

#include <core/Random.hpp>

#include <cstdint>
#include <tuple>
#include <vector>

#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/WasiServices.hpp>
#include <isoline/wasi/generated/random/insecure.hpp>
#include <isoline/wasi/generated/random/insecureSeed.hpp>
#include <isoline/wasi/generated/random/random.hpp>

namespace isoline::wasi::random
{

/// @p maxLen bytes of @p source, clamped to WasiLimits::maxRandomBytesPerCall before anything is allocated
/// (Review Focus 3): at least one byte when @p maxLen is not 0, none when it is.
/// @param source The source.
/// @param maxLen The guest's length.
/// @param limits The caps.
/// @return The bytes.
[[nodiscard]] std::vector<uint8_t> randomBytes(core::IRandom& source,
                                               uint64_t maxLen,
                                               WasiLimits const& limits);

/// A u64 of @p source.
[[nodiscard]] uint64_t randomU64(core::IRandom& source);

/// wasi:random's three interfaces.
class HostRandom final:
    public generated::random::random::IHost,
    public generated::random::insecure::IHost,
    public generated::random::insecureSeed::IHost
{
  public:
    /// The interfaces over @p services' random sources (which outlive the host) with @p limits.
    HostRandom(WasiServices const& services, WasiLimits const& limits) noexcept;

    [[nodiscard]] typed::HostResult<std::vector<uint8_t>> getRandomBytes(typed::HostCall& call,
                                                                         uint64_t maxLen) noexcept override;
    [[nodiscard]] typed::HostResult<uint64_t> getRandomU64(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::vector<uint8_t>> getInsecureRandomBytes(
        typed::HostCall& call, uint64_t maxLen) noexcept override;
    [[nodiscard]] typed::HostResult<uint64_t> getInsecureRandomU64(typed::HostCall& call) noexcept override;
    /// The store's WasiContext's seed: one per context.
    [[nodiscard]] typed::HostResult<std::tuple<uint64_t, uint64_t>> getInsecureSeed(
        typed::HostCall& call) noexcept override;

  private:
    core::IRandom* _random;
    core::IRandom* _insecureRandom;
    WasiLimits _limits;
};

} // namespace isoline::wasi::random
