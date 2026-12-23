// SPDX-License-Identifier: Apache-2.0
#pragma once
// The resolver seam (P14b D3): every name the WASI host looks up passes the WasiHost's lookup rules, comes
// back without IPv4-mapped addresses, and waits its turn at a FIFO gate shared by every resolver of the
// process, so that stalled lookups never hold more than the gate's capacity of the blocking pool that file
// I/O runs on too.

#include <core/async/IExecutor.hpp>
#include <core/async/Task.hpp>
#include <core/net/IAsyncAddressResolver.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>

#include <isoline/wasi/policy/NetworkPolicy.hpp>

namespace isoline::wasi::policy
{

class LookupGate;

/// One lookup's place at a LookupGate, held while the lookup runs and given back when destroyed.
class LookupSlot
{
  public:
    /// @param gate The gate the slot was taken from; null for a slot that holds nothing.
    explicit LookupSlot(LookupGate* gate) noexcept: _gate { gate } {}
    ~LookupSlot();
    LookupSlot(LookupSlot const&) = delete;
    LookupSlot& operator=(LookupSlot const&) = delete;
    LookupSlot(LookupSlot&& other) noexcept;
    LookupSlot& operator=(LookupSlot&&) = delete;

  private:
    LookupGate* _gate;
};

/// The process's bound on lookups in flight (D3): at most @c capacity at once, further ones wait first in,
/// first out. Thread-safe: resolvers on several loops may share one gate. A waiter is resumed on the executor
/// it waits on; one whose flow is stopped while it waits leaves the queue and throws
/// core::async::OperationCancelled.
///
/// A slot is given back when the lookup's task ends, a cancelled one's when it unwinds, which can be before
/// its getaddrinfo returns: the native services' executor resolver bounds the blocking jobs themselves
/// (its maxInFlight, set to the same capacity by the native services, refuses the rest as ResourceExhausted).
class LookupGate
{
  public:
    /// @param capacity The most lookups in flight at once; at least 1.
    explicit LookupGate(uint32_t capacity) noexcept;
    LookupGate(LookupGate const&) = delete;
    LookupGate& operator=(LookupGate const&) = delete;
    LookupGate(LookupGate&&) = delete;
    LookupGate& operator=(LookupGate&&) = delete;
    ~LookupGate() = default;

    /// Takes a slot, waiting for one when every slot is taken.
    /// @param executor Where the waiting flow resumes: its loop. Not null; it outlives the wait.
    /// @return The slot.
    /// @throws core::async::OperationCancelled when the flow is stopped while it waits.
    [[nodiscard]] core::async::Task<LookupSlot> enter(core::async::IExecutor* executor);

    /// @return The slots taken.
    [[nodiscard]] uint32_t inFlight() const;

    /// @return The lookups waiting for a slot.
    [[nodiscard]] std::size_t waiting() const;

  private:
    friend class LookupSlot;
    struct Waiter;

    /// Gives a slot back: to the first waiter still waiting, or to the gate.
    void leave() noexcept;

    /// Takes the first waiter out of the queue, the slot leave() gives back changing hands to it; with none
    /// waiting, the slot goes back to the gate.
    /// @return The waiter; null when none waited.
    [[nodiscard]] std::shared_ptr<Waiter> nextWaiter() noexcept;

    /// Removes @p waiter from the queue if it is still there.
    /// @return Whether it was there; when it was not, a slot had been handed to it.
    [[nodiscard]] bool forget(Waiter const* waiter) noexcept;

    uint32_t _capacity;
    mutable std::mutex _mutex;
    uint32_t _inFlight = 0;
    std::deque<std::shared_ptr<Waiter>> _waiters;
};

/// Decorates @p inner (D3): a name no lookup rule of @p policy admits is refused
/// (NetErrorCode::PermissionDenied) before anything is asked; an IPv4-mapped answer is dropped (D2), and a
/// lookup left with none answers NetErrorCode::NameNotFound; every lookup holds a slot of @p gate while @p
/// inner runs it. An IP literal is no lookup: it passes to @p inner without a rule or a slot, and its address
/// is checked where it is used. A lookup with no loop (inline) takes no slot either: it blocks its caller,
/// never the blocking pool.
/// @param inner The resolver that looks names up; outlives the result.
/// @param policy The WasiHost's network policy.
/// @param gate The process's lookup gate; outlives the result.
/// @return The resolver.
[[nodiscard]] std::unique_ptr<core::net::IAsyncAddressResolver> makePolicedResolver(
    core::net::IAsyncAddressResolver& inner, NetworkPolicy policy, LookupGate& gate);

} // namespace isoline::wasi::policy
