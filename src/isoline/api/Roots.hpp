// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <memory>

#include <isoline/runtime/HostRoots.hpp>
#include <isoline/runtime/Value.hpp>

/// The GC references a host holds (D9): handles into its store's root table, never heap offsets, so that a
/// collection, which moves objects, never leaves the host a stale one.
///
/// Every object reference the api hands out is such a handle: a result of Store::call(), a value
/// Store::globalValue() or Store::tableGet() reads, a field Store::structGet() reads, an object
/// Store::newStruct() makes. It is rooted in the innermost open RootScope, and released when that scope
/// ends; one taken while none is open lives as long as the store. An OwnedRoot holds one past every scope.
/// A handle used once released is refused (RefError::Released), and another store's
/// (RefError::WrongStore), never read.
namespace isoline::api
{

class Store;

using runtime::RefError;

/// A LIFO scope of a store's handles: every handle the store hands out while it is the innermost open scope
/// is released when it ends. Scopes nest; each must end before the one opened before it (checked). A host
/// function runs in a scope of its call's own, its arguments' handles in it.
class RootScope
{
  public:
    /// Opens a scope of @p store's handles.
    /// @param store The store; it outlives the scope.
    explicit RootScope(Store& store);

    /// Releases the handles taken in it, completing a paused collection first (D7), as every writer of the
    /// roots does. Precondition (checked): it is the innermost open scope.
    ~RootScope();

    RootScope(RootScope const&) = delete;
    RootScope(RootScope&&) = delete;
    RootScope& operator=(RootScope const&) = delete;
    RootScope& operator=(RootScope&&) = delete;

  private:
    Store* _store;                 ///< The store.
    runtime::HostRootScope _scope; ///< The scope proper, the innermost of the current stack's.
};

/// A handle that survives every scope (Store::own()), until it is destroyed: charged against
/// StoreLimits::maxHostRoots for as long as it lives. Move-only; a moved-from one holds nothing.
class OwnedRoot
{
  public:
    /// The handle: a reference as the host holds it, which the store's accessors and calls take.
    [[nodiscard]] runtime::Ref ref() const noexcept { return _handle; }

    /// Takes over @p other's root, leaving @p other holding none.
    OwnedRoot(OwnedRoot&& other) noexcept;
    /// Releases this root, then takes over @p other's, leaving @p other holding none.
    /// @return This root.
    OwnedRoot& operator=(OwnedRoot&& other) noexcept;
    OwnedRoot(OwnedRoot const&) = delete;
    OwnedRoot& operator=(OwnedRoot const&) = delete;

    /// Releases its slot, unless its store is gone.
    ~OwnedRoot();

  private:
    friend class Store;

    /// The owned handle @p handle of @p store.
    OwnedRoot(Store& store, runtime::Ref handle) noexcept;

    /// Releases the slot it holds, if it holds one and its store lives.
    void release() noexcept;

    Store* _store;              ///< The store; null once moved from.
    std::weak_ptr<void> _alive; ///< The store's alive-token: expired once the store is gone.
    runtime::Ref _handle;       ///< The handle.
};

namespace detail
{
    /// A store's tag in its handles (D9), leased for the store's life from the process's pool, so that
    /// another store's handle is told apart. The process's, like StoreId's serial numbers, rather than an
    /// engine's: two engines' stores are told apart too. Once every tag is leased, tags are shared: a shared
    /// tag only stops a foreign handle being told apart (its generation and its kind are still checked),
    /// never makes one readable as another object.
    class StoreTagLease
    {
      public:
        /// Leases the lowest free tag.
        StoreTagLease();

        /// Gives it back.
        ~StoreTagLease();

        StoreTagLease(StoreTagLease const&) = delete;
        StoreTagLease(StoreTagLease&&) = delete;
        StoreTagLease& operator=(StoreTagLease const&) = delete;
        StoreTagLease& operator=(StoreTagLease&&) = delete;

        /// The tag: from 1 to runtime::MaxStoreTag.
        [[nodiscard]] runtime::StoreTag tag() const noexcept { return _tag; }

      private:
        runtime::StoreTag _tag = 0; ///< The tag; 0 until the constructor leases one.
    };
} // namespace detail

} // namespace isoline::api
