// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
{

/// Why a GC reference the host holds, or an object reached through one, was refused (D9).
enum class RefError : uint8_t
{
    Released,      ///< The handle's slot was released, or never held it: its scope ended, or it was forged.
    NotAnObject,   ///< The reference names no GC object: a null, an i31, a function, a host object.
    WrongStore,    ///< The handle is another store's: its store tag is not this store's.
    FieldIndex,    ///< The field index is not below the struct's field count.
    Immutable,     ///< Only a mutable field or element is set: it is immutable.
    TypeMismatch,  ///< The object, or the value, is not of the type the access needs.
    OutOfBounds,   ///< The element index is not below the array's length, or a range ends past it.
    LimitExceeded, ///< A limit refused it: StoreLimits::maxHostRoots, or the GC heap's; or a poll stopped it.
};

/// The last RefError enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastRefError = RefError::LimitExceeded;

/// A store's tag in its handles (D9): 12 bits, never 0, leased from the process's pool (api::detail::
/// StoreTagLease) and given back when its store is gone. A tag is not unique, though: once all 4,095 are
/// leased, live stores share them round robin, and a tag given back may be leased again while a sharer of it
/// lives. So a dead store's handle may resolve in a later store of the same tag, and two live stores' handles
/// may pass each other's tag check: the tag catches a wrong store only when the tags differ (WrongStore).
/// That stays memory-safe, because a handle is never trusted as a pointer: a store resolves it through its
/// own HostRootTable (its slot bounds-checked, its generation matched, else Released) to a value that table
/// holds, an object of the store's own heap, and type-checks that object for every access, so a stray
/// handle names some object of this store or none, never another store's memory.
using StoreTag = uint16_t;

/// The bits of a handle's address that hold its slot index: StoreLimits::maxHostRoots is at most 2^20.
inline constexpr auto HandleSlotBits = 20U;

/// The largest store tag: the 12 bits of a handle's address above its slot index.
inline constexpr auto MaxStoreTag = StoreTag { (1U << (32U - HandleSlotBits)) - 1U };

/// A slot's generation that retires it: a slot reaching it is never reused, so no generation wraps onto a
/// live slot (D9).
inline constexpr auto RetiredGeneration = UINT32_MAX;

/// Whether @p reference names a GC object, which a moving collector moves: what the host holds as a handle
/// rather than as itself. A null, an i31, a function, a host object and an exception are held as they are.
/// @param reference A reference.
/// @return Whether it is a struct or an array.
[[nodiscard]] constexpr bool isObjectReference(Ref const& reference) noexcept
{
    return reference.kind == RefKind::Struct || reference.kind == RefKind::Array;
}

/// The store's root table: every GC reference a host holds is a handle to one of its slots (D9), never a
/// heap offset, so that a collection, which moves objects, rewrites the slot and the handle stays valid.
///
/// A handle's address is its slot index | its store's tag << HandleSlotBits; its heap's typeIndex, which no
/// non-null object uses (D2), is its slot's 32-bit generation, which every release advances. A handle is
/// refused (RefError) when its tag is another store's, when its slot is free or retired, or when its
/// generation is not its slot's: a released handle never reads another object.
///
/// Slots are scoped (released when the HostRootScope they were taken in ends: a host call's, an
/// api::RootScope) or owned (released one by one: api::OwnedRoot). Scopes nest LIFO per stack
/// (ExecutionContext::innermostRootScope()), so that one fiber's host calls interleave with another's. A
/// scoped slot taken while no scope is open lives as long as the store, as Wasmtime's roots outside a
/// RootScope do. Every slot held counts against StoreLimits::maxHostRoots. As a root source, it reports every
/// slot's cell (RootCategory::Host).
class HostRootScope;

class HostRootTable final: public garbagecollection::IRootSource
{
  public:
    /// An empty table.
    /// @param tag Its store's tag: from 1 to MaxStoreTag (checked).
    /// @param maxRoots The most slots held at once: StoreLimits::maxHostRoots, which the store checks is at
    ///                 most 2^HandleSlotBits.
    /// @param firstGeneration The generation a new slot starts at: 1, but for a test that starts it near
    ///                        RetiredGeneration; below RetiredGeneration (checked).
    HostRootTable(StoreTag tag, uint32_t maxRoots, uint32_t firstGeneration) noexcept;

    /// @p reference as the host holds it: a handle in @p scope for an object, the reference itself for
    /// anything else.
    /// @param reference A reference in store form: an object's address is its heap offset.
    /// @param scope The scope that releases it; null for one that lives as long as the store.
    /// @return The handle or the reference; LimitExceeded once maxRoots slots are held.
    [[nodiscard]] std::expected<Ref, RefError> scoped(Ref const& reference, HostRootScope* scope);

    /// A handle to @p reference's object in a slot of its own, which only release() releases.
    /// @param reference A reference in store form.
    /// @return The handle; NotAnObject for a reference that names no object; LimitExceeded once maxRoots
    ///         slots are held.
    [[nodiscard]] std::expected<Ref, RefError> owned(Ref const& reference);

    /// Keeps @p reference's referent alive for as long as @p scope lives, in a slot of its own, without a
    /// handle: an exception a host function holds by its address within its frame (HostContext), which a
    /// collection under the host function would otherwise reclaim. It moves nothing, so its address stays.
    /// @param reference A reference in store form.
    /// @param scope The scope that releases it; null for one that lives as long as the store.
    /// @return Nothing; LimitExceeded once maxRoots slots are held.
    [[nodiscard]] std::expected<void, RefError> pin(Ref const& reference, HostRootScope* scope);

    /// The reference in store form that @p handle stands for, its view kept: an object's offset where it lies
    /// now. Anything but an object's handle is returned as it is.
    /// @param handle A reference as the host holds it.
    /// @return The reference; WrongStore for another store's handle; Released for one whose slot does not
    ///         hold it (released, retired, never taken, or of another kind).
    [[nodiscard]] std::expected<Ref, RefError> resolve(Ref const& handle) const noexcept;

    /// Releases the owned slot @p handle names. Precondition (checked): it names a slot owned() took and
    /// not yet released.
    /// @param handle An owned handle.
    void release(Ref const& handle) noexcept;

    /// The slots held now, scoped and owned: what counts against maxRoots.
    [[nodiscard]] uint64_t used() const noexcept { return _held; }

    /// The store's tag in its handles.
    [[nodiscard]] StoreTag tag() const noexcept { return _tag; }

    [[nodiscard]] garbagecollection::RootWalk visitRoots(garbagecollection::RootVisitor& visitor) override;

  private:
    friend class HostRootScope;

    /// What a slot holds.
    enum class SlotState : uint8_t
    {
        Free,    ///< Nothing: reusable.
        Scoped,  ///< A scoped handle's object.
        Owned,   ///< An owned handle's object.
        Retired, ///< Nothing, for good: its generation reached RetiredGeneration.
    };

    /// A slot for @p reference's object, in @p state.
    [[nodiscard]] std::expected<Ref, RefError> take(Ref const& reference,
                                                    SlotState state,
                                                    HostRootScope* scope);

    /// Frees @p slot: its cell nulled, its generation advanced, retired at RetiredGeneration.
    void free(uint32_t slot) noexcept;

    /// The slot @p handle names, if it holds it in a state other than Free and Retired.
    [[nodiscard]] std::expected<uint32_t, RefError> slotOf(Ref const& handle) const noexcept;

    StoreTag _tag;                      ///< The store's tag.
    uint32_t _maxRoots;                 ///< StoreLimits::maxHostRoots.
    uint32_t _firstGeneration;          ///< A new slot's generation.
    uint64_t _held = 0;                 ///< The slots held.
    std::vector<Ref> _cells;            ///< Each slot's object, in store form; a null when not held.
    std::vector<uint32_t> _generations; ///< Each slot's generation.
    std::vector<SlotState> _states;     ///< Each slot's state.
    std::vector<uint32_t> _freeSlots;   ///< The free slots, the last freed on top.
};

/// A scope of a HostRootTable's slots for as long as it lives: the innermost of its stack while it is, so
/// that every handle taken on the stack meanwhile is released when it ends. A host call's arguments' scope,
/// and what api::RootScope is made of. Scopes nest LIFO per stack (checked).
class HostRootScope
{
  public:
    /// Opens a scope of @p table on the stack whose innermost scope @p innermost is.
    /// @param table The table; it outlives the scope.
    /// @param innermost The stack's innermost scope (ExecutionContext::innermostRootScope()), which it is
    ///                  until it ends; it outlives the scope.
    HostRootScope(HostRootTable& table, HostRootScope*& innermost) noexcept:
        _table { &table }, _innermost { &innermost }, _outer { innermost }
    {
        innermost = this;
    }

    /// Releases every slot taken in it, and gives the stack its outer scope back. Precondition (checked): it
    /// is its stack's innermost scope. Inline, as every generic host call opens one, mostly taking nothing.
    ~HostRootScope()
    {
        Require(*_innermost == this);
        if (!_slots.empty())
            releaseSlots();
        *_innermost = _outer;
    }

    HostRootScope(HostRootScope const&) = delete;
    HostRootScope(HostRootScope&&) = delete;
    HostRootScope& operator=(HostRootScope const&) = delete;
    HostRootScope& operator=(HostRootScope&&) = delete;

  private:
    friend class HostRootTable;

    /// Releases every slot taken in it.
    void releaseSlots() noexcept;

    HostRootTable* _table;           ///< The table.
    HostRootScope** _innermost;      ///< Its stack's innermost scope.
    HostRootScope* _outer;           ///< The scope it nests in; null for none.
    std::vector<uint32_t> _slots {}; ///< The slots taken in it.
};

/// The pins of the exceptions one host call borrows (HostContext::addException(), invoke()), released when it
/// ends: for a host call that opens no HostRootScope of its own, whose pins would otherwise go to a scope
/// outside the call, or live as long as the store. A call that borrows none pays for no scope. The pins are
/// on no stack's chain of scopes, so a handle the host takes meanwhile goes where it would without them.
///
/// It may end while a collection is paused (D7), which one a host's re-entry left behind is until the
/// HostReturn poll completes it, though what writes the roots completes one first elsewhere (api::RootScope).
/// That is harmless: a release only nulls cells, the table keeping its size, so the resumed walk still counts
/// every cell; what it no longer reaches is garbage; and that poll ends the call in its trap.
class BorrowedRoots
{
  public:
    /// Nothing borrowed yet.
    /// @param outer The stack's innermost scope as the call begins (ExecutionContext::innermostRootScope());
    ///              null for none.
    explicit BorrowedRoots(HostRootScope* outer) noexcept: _outer { outer } {}

    /// Keeps @p reference's referent alive (HostRootTable::pin()) for the call, or for the innermost scope
    /// the host opened within it.
    /// @param table The store's root table; it outlives the call.
    /// @param reference A reference in store form.
    /// @param innermost The stack's innermost scope now.
    /// @return Nothing; LimitExceeded once the table holds StoreLimits::maxHostRoots slots.
    [[nodiscard]] std::expected<void, RefError> pin(HostRootTable& table,
                                                    Ref const& reference,
                                                    HostRootScope* innermost);

  private:
    /// A scope on a stack of its own.
    struct OwnScope
    {
        explicit OwnScope(HostRootTable& table) noexcept: scope { table, innermost } {}

        HostRootScope* innermost = nullptr; ///< The stack: no other scope is ever on it.
        HostRootScope scope;                ///< The scope.
    };

    HostRootScope* _outer;           ///< The innermost scope outside the call; null for none.
    std::optional<OwnScope> _own {}; ///< What the call borrows, from its first pin on.
};

/// Whether @p value is a reference to a GC object (isObjectReference()).
/// @param value A value.
/// @return Whether it is.
[[nodiscard]] constexpr bool holdsObject(Value const& value) noexcept
{
    auto const* const reference = std::get_if<Ref>(&value);
    return reference != nullptr && isObjectReference(*reference);
}

/// Hands @p values to the host: every object among them becomes a handle in @p scope
/// (HostRootTable::scoped()), in place; every other value stays as it is.
/// @param table The store's root table.
/// @param scope The stack's innermost scope; null for none.
/// @param values Values in store form.
/// @return Nothing; LimitExceeded once the table holds StoreLimits::maxHostRoots slots, the values from the
///         one refused on left in store form.
[[nodiscard]] std::expected<void, RefError> rootForHost(HostRootTable& table,
                                                        HostRootScope* scope,
                                                        std::span<Value> values);

/// Takes @p values from the host: every object handle among them becomes the reference it stands for
/// (HostRootTable::resolve()), in place. Call it after the last collection before the values are stored,
/// since a resolved offset is no root.
/// @param table The store's root table.
/// @param values Values as the host holds them.
/// @return Nothing; the refusal of the first handle that does not resolve, the values from it on left as
///         they were.
[[nodiscard]] std::expected<void, RefError> resolveFromHost(HostRootTable const& table,
                                                            std::span<Value> values) noexcept;

} // namespace isoline::runtime
