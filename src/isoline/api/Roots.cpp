// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/Roots.hpp>

#include <algorithm>
#include <bitset>
#include <cstddef>
#include <mutex>
#include <utility>

#include <isoline/api/Store.hpp>

namespace isoline::api
{

namespace
{
    /// The process's store tags (detail::StoreTagLease): which are leased, and where a shared one is taken
    /// from once every tag is.
    struct StoreTagPool
    {
        std::mutex mutex;                                 ///< Guards the rest: stores are made on any thread.
        std::bitset<runtime::MaxStoreTag + 1U> leased {}; ///< Whether each tag is leased; tag 0 never is.
        runtime::StoreTag nextShared = 1;                 ///< The shared tag the next full lease takes.
    };

    /// The process's pool, made on first use.
    [[nodiscard]] StoreTagPool& storeTagPool() noexcept
    {
        static auto pool = StoreTagPool {};
        return pool;
    }
} // namespace

namespace detail
{
    StoreTagLease::StoreTagLease()
    {
        auto& pool = storeTagPool();
        auto const lock = std::scoped_lock { pool.mutex };
        for (auto const tag:
             std::views::iota(runtime::StoreTag { 1 }, runtime::StoreTag { runtime::MaxStoreTag + 1U }))
        {
            if (!pool.leased.test(tag))
            {
                pool.leased.set(tag);
                _tag = tag;
                return;
            }
        }
        // Every tag is leased: share one, round robin.
        _tag = pool.nextShared;
        pool.nextShared = pool.nextShared == runtime::MaxStoreTag
                              ? runtime::StoreTag { 1 }
                              : static_cast<runtime::StoreTag>(pool.nextShared + 1U);
    }

    StoreTagLease::~StoreTagLease()
    {
        // A shared tag stays leased by the store that leased it first; giving it back here frees it once,
        // which a later store may lease while a sharer lives: sharing only weakens WrongStore, never safety.
        auto& pool = storeTagPool();
        auto const lock = std::scoped_lock { pool.mutex };
        pool.leased.reset(_tag);
    }
} // namespace detail

RootScope::RootScope(Store& store):
    _store { &store }, _scope { store._runtime.hostRoots(), store._runtime.innermostRootScope() }
{
}

RootScope::~RootScope()
{
    // Releasing a slot writes a root (D7): a paused collection is completed first, before _scope ends.
    _store->completePausedCollection();
}

OwnedRoot::OwnedRoot(Store& store, runtime::Ref handle) noexcept:
    _store { &store }, _alive { store._alive }, _handle { handle }
{
}

OwnedRoot::OwnedRoot(OwnedRoot&& other) noexcept:
    _store { std::exchange(other._store, nullptr) },
    _alive { std::move(other._alive) },
    _handle { std::exchange(other._handle, runtime::Ref {}) }
{
}

OwnedRoot& OwnedRoot::operator=(OwnedRoot&& other) noexcept
{
    if (this != &other)
    {
        release();
        _store = std::exchange(other._store, nullptr);
        _alive = std::move(other._alive);
        _handle = std::exchange(other._handle, runtime::Ref {});
    }
    return *this;
}

OwnedRoot::~OwnedRoot()
{
    release();
}

void OwnedRoot::release() noexcept
{
    if (_store == nullptr || _alive.expired())
        return;
    // Releasing a slot writes a root (D7): a paused collection is completed first.
    _store->completePausedCollection();
    _store->_runtime.hostRoots().release(_handle);
    _store = nullptr;
}

} // namespace isoline::api
