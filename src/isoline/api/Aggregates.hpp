// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <utility>

#include <isoline/api/Extern.hpp>
#include <isoline/runtime/Store.hpp>

/// The struct and array types a host makes objects of (Store::newStruct(), Store::newArray()): handles of the
/// types a store holds, which only the store makes (Store::defineStructType(), Store::defineArrayType()).
namespace isoline::api
{

/// A struct type of a store, interned as a recursion group of its own, final and with no supertype: equal
/// to a module's type declared so (iso-recursive canonicalization), so the guest's objects are of it too.
class StructTypeHandle
{
  public:
    /// Its TypeId in its store: what a concrete heap names in store form (Store::matches()).
    [[nodiscard]] runtime::TypeId id() const noexcept { return _id; }

    /// Whether it is a type of the store @p store names.
    /// @param store A live store's identity.
    /// @return Whether that store holds it.
    [[nodiscard]] bool isOf(StoreId const& store) const noexcept { return _link.isOf(store); }

  private:
    friend class Store;

    /// The type @p id of the store @p link names.
    StructTypeHandle(detail::StoreLink link, runtime::TypeId id) noexcept:
        _link { std::move(link) }, _id { id }
    {
    }

    detail::StoreLink _link; ///< The store that holds it.
    runtime::TypeId _id;     ///< Its TypeId there.
};

/// An array type of a store, interned as StructTypeHandle's types are.
class ArrayTypeHandle
{
  public:
    /// Its TypeId in its store.
    [[nodiscard]] runtime::TypeId id() const noexcept { return _id; }

    /// Whether it is a type of the store @p store names.
    /// @param store A live store's identity.
    /// @return Whether that store holds it.
    [[nodiscard]] bool isOf(StoreId const& store) const noexcept { return _link.isOf(store); }

  private:
    friend class Store;

    /// The type @p id of the store @p link names.
    ArrayTypeHandle(detail::StoreLink link, runtime::TypeId id) noexcept:
        _link { std::move(link) }, _id { id }
    {
    }

    detail::StoreLink _link; ///< The store that holds it.
    runtime::TypeId _id;     ///< Its TypeId there.
};

} // namespace isoline::api
