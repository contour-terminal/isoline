// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <span>

#include <isoline/runtime/ContextSlot.hpp>

namespace isoline::runtime
{

class Store;

/// An executor's hold on its store's current context slots: while it stands, the slots of the thread whose
/// code runs live in the executor's own cells, where its generated code reaches them, and that thread's own
/// storage is stale. The store copies them out to the old thread's storage and in from the new one's as the
/// thread changes (Store::setContextSlots()), so whatever else reads or writes them goes through
/// Store::contextSlots(), which then is the cells. With no thread they are zero, so that code run then by
/// mistake finds nothing of a thread that may be gone.
///
/// It takes the current thread's slots over as it begins and writes them back as it ends. A store may end
/// first: its lease then ends nothing. A store has one lease at most (checked), as two copies would drift
/// apart.
class ContextSlotLease
{
  public:
    /// Precondition (checked): @p store has no lease.
    /// @param store The store.
    /// @param cells Where the slots live from now on; they outlive the lease.
    ContextSlotLease(Store& store, std::span<uint64_t, ContextSlotCount> cells) noexcept;

    ContextSlotLease(ContextSlotLease const&) = delete;
    ContextSlotLease(ContextSlotLease&&) = delete;
    ContextSlotLease& operator=(ContextSlotLease const&) = delete;
    ContextSlotLease& operator=(ContextSlotLease&&) = delete;
    ~ContextSlotLease();

  private:
    friend class Store;

    /// Moves the slots as the thread changes: out of the cells to @p from, then in from @p to, or zeros.
    /// @param from The old thread's storage; null for no thread.
    /// @param to The new thread's storage; null for no thread.
    void exchange(uint64_t* from, uint64_t const* to) noexcept;

    Store* _store; ///< The store; null once it ended.
    std::span<uint64_t, ContextSlotCount> _cells;
};

} // namespace isoline::runtime
