// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/random/HostRandom.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <new>
#include <span>

#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/WasiContext.hpp>

namespace isoline::wasi::random
{

namespace
{
    /// @p body's value; HostMemoryExhausted when it had no memory.
    template <typename F>
    [[nodiscard]] auto guarded(F const& body) noexcept -> typed::HostResult<decltype(body())>
    {
        try
        {
            return body();
        }
        catch (std::bad_alloc const&)
        {
            return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
        }
    }
} // namespace

std::vector<uint8_t> randomBytes(core::IRandom& source, uint64_t maxLen, WasiLimits const& limits)
{
    auto const count = static_cast<std::size_t>(std::min(maxLen, limits.maxRandomBytesPerCall));
    auto bytes = std::vector<uint8_t>(count);
    source.fill(std::as_writable_bytes(std::span { bytes }));
    return bytes;
}

uint64_t randomU64(core::IRandom& source)
{
    auto bytes = std::array<std::byte, sizeof(uint64_t)> {};
    source.fill(bytes);
    return std::bit_cast<uint64_t>(bytes);
}

HostRandom::HostRandom(WasiServices const& services, WasiLimits const& limits) noexcept:
    _random { &services.random }, _insecureRandom { &services.insecureRandom }, _limits { limits }
{
}

typed::HostResult<std::vector<uint8_t>> HostRandom::getRandomBytes(typed::HostCall& /*call*/,
                                                                   uint64_t maxLen) noexcept
{
    return guarded([&] { return randomBytes(*_random, maxLen, _limits); });
}

typed::HostResult<uint64_t> HostRandom::getRandomU64(typed::HostCall& /*call*/) noexcept
{
    return guarded([&] { return randomU64(*_random); });
}

typed::HostResult<std::vector<uint8_t>> HostRandom::getInsecureRandomBytes(typed::HostCall& /*call*/,
                                                                           uint64_t maxLen) noexcept
{
    return guarded([&] { return randomBytes(*_insecureRandom, maxLen, _limits); });
}

typed::HostResult<uint64_t> HostRandom::getInsecureRandomU64(typed::HostCall& /*call*/) noexcept
{
    return guarded([&] { return randomU64(*_insecureRandom); });
}

typed::HostResult<std::tuple<uint64_t, uint64_t>> HostRandom::getInsecureSeed(typed::HostCall& call) noexcept
{
    auto const seed = call.state<WasiContext>().insecureSeed();
    return std::tuple { seed.first, seed.second };
}

} // namespace isoline::wasi::random
