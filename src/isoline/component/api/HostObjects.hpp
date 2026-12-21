// SPDX-License-Identifier: Apache-2.0
#pragma once
// Store-owned host objects (P14a D6): a host resource whose representation is a slot of its type's object
// table, holding the C++ object the guest's handle stands for. The object lives while an own of it does:
// dropping the last own (the guest's `resource.drop`, ComponentStore::drop(), the store's end or lockdown)
// destroys it, and ComponentStore::release() hands it to the host instead, for an own parameter that moves to
// the host.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include <isoline/component/runtime/Resources.hpp>

namespace isoline::component::api
{

struct StoreState;

/// A host object a store holds on the guest's behalf (P14a D6): what an own handle of an object-backed
/// resource type (HostResourceType::objectBacked()) stands for. Destroyed when its last own drops, when the
/// host releases it (ComponentStore::release()), or with the store. An object that needs what outlives its
/// handle (a file, a socket) holds a share of it, so that work in flight keeps it while the handle goes (D7).
class IHostObject
{
  public:
    virtual ~IHostObject() = default;

  protected:
    IHostObject() = default;
    IHostObject(IHostObject const&) = default;
    IHostObject& operator=(IHostObject const&) = default;
    IHostObject(IHostObject&&) = default;
    IHostObject& operator=(IHostObject&&) = default;
};

/// The objects of one object-backed resource type, across the stores that hold them: one slot per live
/// object, its index the resource's representation, tagged with the store that holds it, so that a store
/// finds only its own. It is the type's destructor: the store's drop of an own destroys the object in its
/// slot. Thread-safe, as one type may serve stores on several threads; each object is used on its store's
/// thread only.
class HostObjectTable final: public runtime::IHostResourceDestructor
{
  public:
    /// Keeps @p object in a free slot for @p store.
    /// @return The slot: the resource's representation.
    /// @throws std::bad_alloc When the table cannot grow.
    [[nodiscard]] uint32_t insert(StoreState const& store, std::unique_ptr<IHostObject> object);

    /// The object in slot @p rep, when @p store holds it.
    /// @return It; or null for a free slot, another store's, or a representation no slot has.
    [[nodiscard]] IHostObject* find(StoreState const& store, uint32_t rep) const noexcept;

    /// Takes the object out of slot @p rep, when @p store holds it, freeing the slot.
    /// @return It; or null, as find().
    [[nodiscard]] std::unique_ptr<IHostObject> take(StoreState const& store, uint32_t rep) noexcept;

    /// Destroys the object in slot @p rep (the store dropped its last own), outside the table's lock, so that
    /// its destructor may reach the table again.
    void destroy(uint32_t rep) noexcept override;

    /// How many objects the table holds, in every store.
    [[nodiscard]] std::size_t size() const noexcept;

  private:
    /// One slot: its object and the store holding it; both null when free.
    struct Slot
    {
        std::unique_ptr<IHostObject> object;
        StoreState const* store = nullptr;
    };

    mutable std::mutex _mutex;
    std::vector<Slot> _slots;    ///< Every slot, by representation.
    std::vector<uint32_t> _free; ///< The free slots, reused before the table grows.
    std::size_t _live = 0;       ///< The slots holding an object.
};

} // namespace isoline::component::api
