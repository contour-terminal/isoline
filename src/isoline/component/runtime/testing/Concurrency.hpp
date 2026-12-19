// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include <isoline/component/runtime/Scheduler.hpp>

namespace isoline::component::runtime::testing
{

/// Test-only access to ConcurrencyConfig's knobs past the embedder's default: the maker of
/// ConcurrencyTestingKey. Not part of the embedding API, and not installed: forcing every call onto a fiber
/// (FiberPolicy::Always) and shuffling the ticks (SchedulingOrder::SeededRandom) are for the tests, the spec
/// runner's force-fibers variant and the fuzzer.
struct ConcurrencyAccess
{
    /// The key to ConcurrencyConfig's testing constructor.
    /// @return The key.
    [[nodiscard]] static constexpr ConcurrencyTestingKey key() noexcept { return {}; }
};

/// A store's concurrency with @p fibers, ticks in FIFO order.
/// @param fibers When a call runs on a fiber.
/// @return The configuration.
[[nodiscard]] constexpr ConcurrencyConfig concurrencyOf(FiberPolicy fibers) noexcept
{
    return ConcurrencyConfig { ConcurrencyAccess::key(), fibers, SchedulingOrder::Fifo, 0 };
}

/// A store's concurrency with ticks in @p order, from @p seed, calls on a fiber only where they may block.
/// @param order The order ticks pick ready threads in.
/// @param seed SchedulingOrder::SeededRandom's seed.
/// @return The configuration.
[[nodiscard]] constexpr ConcurrencyConfig concurrencyOf(SchedulingOrder order, uint64_t seed) noexcept
{
    return ConcurrencyConfig { ConcurrencyAccess::key(), FiberPolicy::Static, order, seed };
}

} // namespace isoline::component::runtime::testing
