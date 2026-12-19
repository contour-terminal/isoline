// SPDX-License-Identifier: Apache-2.0
#pragma once
// The identity of what stream and future ends carry (P12 Task 6b). The canonical ABI compares an end's
// element type with the one it is lifted or lowered as (definitions.py's `end.t != t`), and the two are
// types of two components, of two arenas, whose graphs a guest chooses. So a store gives every such type one
// id as it instantiates, charged and polled there, and a call compares ids.

#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <map>

#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace isoline::component::runtime
{

class ResourceBindings;
struct InstantiationFailure;

/// One value type of a store, whatever component, arena or definition it is written in: two ids are equal
/// exactly when their types are one type to definitions.py, their resources the same runtime types.
struct ElementTypeId
{
    uint64_t value = 0; ///< 0 for none given (UnidentifiedElement), which no end is lifted or lowered as.

    /// Ids compare by their number.
    auto operator<=>(ElementTypeId const&) const = default;
};

/// No identity: what an element type has that no store identified.
inline constexpr auto UnidentifiedElement = ElementTypeId { .value = 0 };

/// What a stream or a future without a payload carries: one identity, no type's.
inline constexpr auto NoElement = ElementTypeId { .value = 1 };

/// What an identification's work is charged to: an instantiation.
class IIdentificationMeter
{
  public:
    virtual ~IIdentificationMeter() = default;

    /// Charges @p steps, before what they count is done: each is a type, a child or at most
    /// LabelBytesPerStep bytes of a label, hashed or compared once.
    /// @param steps The steps.
    /// @return Nothing; or why the instantiation ends: its step limit, or what a poll ended in.
    [[nodiscard]] virtual std::expected<void, InstantiationFailure> charge(uint64_t steps) = 0;
};

/// The bytes of a label one step hashes or compares.
inline constexpr auto LabelBytesPerStep = std::size_t { 64 };

/// A store's element types, each structure held once, its inner types by their ids and its resources by
/// their runtime types, so that a type is compared with another in the time of its own fields, never of the
/// types below it. It names the types in their arenas, which the store keeps, and holds its bytes in the
/// store's live-bytes budget until it is destroyed. A store whose components name no stream and no future
/// holds an empty one.
class ElementTypeTable
{
  public:
    /// An empty table.
    /// @param budget The store's live value bytes; it outlives the table.
    /// @param digestMask Which bits of a structure's digest it is found by: all of them, or fewer for a test
    ///        of structures that collide. A digest only ever tells where to look.
    explicit ElementTypeTable(canonical::LiveBytesBudget& budget,
                              uint64_t digestMask = std::numeric_limits<uint64_t>::max()) noexcept:
        _budget { &budget }, _digestMask { digestMask }
    {
    }

    ElementTypeTable(ElementTypeTable const&) = delete;
    ElementTypeTable& operator=(ElementTypeTable const&) = delete;
    ElementTypeTable(ElementTypeTable&&) = delete;
    ElementTypeTable& operator=(ElementTypeTable&&) = delete;
    /// Gives its bytes back.
    ~ElementTypeTable();

    /// Identifies @p root and every type inside it that @p bindings has no identity for yet, each visited
    /// once however often it is shared, inner types first, and binds the identities in @p bindings. Every
    /// resource they name is bound in it already (checked).
    /// @param arena The types; it and @p bindings outlive the table.
    /// @param root A type of @p arena.
    /// @param bindings The instance @p root is a type of; takes the identities.
    /// @param meter Charged the work.
    /// @return Nothing; or LimitExceeded of LiveValueBytes, or @p meter's failure, some types unidentified.
    /// @throws std::bad_alloc When an identity cannot be stored.
    [[nodiscard]] std::expected<void, InstantiationFailure> identify(types::TypeArena const& arena,
                                                                     types::TypeId root,
                                                                     ResourceBindings& bindings,
                                                                     IIdentificationMeter& meter);

    /// @return The structures it holds.
    [[nodiscard]] std::size_t size() const noexcept { return _structures.size(); }

  private:
    /// A structure: the first type that had it, and the identity every type of it has.
    struct Structure
    {
        types::TypeArena const* arena;    ///< The type's arena.
        types::TypeId type;               ///< The type.
        ResourceBindings const* bindings; ///< Its instance's, which identify its inner types and resources.
        ElementTypeId id;                 ///< The identity.
    };

    /// The identity of @p type, whose inner types have theirs: its structure's, added when it is new.
    [[nodiscard]] std::expected<ElementTypeId, InstantiationFailure> identityOf(
        types::TypeArena const& arena,
        types::TypeId type,
        ResourceBindings const& bindings,
        IIdentificationMeter& meter);

    /// Takes @p bytes from the budget for the table's life.
    [[nodiscard]] std::expected<void, InstantiationFailure> hold(uint64_t bytes);

    canonical::LiveBytesBudget* _budget;
    uint64_t _digestMask;
    uint64_t _heldBytes = 0;                           ///< What it took from the budget.
    std::multimap<uint64_t, Structure> _structures {}; ///< Every structure, by its digest.

  public:
    /// The bytes a structure takes of the budget: its node of the index.
    static constexpr auto BytesPerStructure =
        uint64_t { sizeof(std::pair<uint64_t const, Structure>) + (4 * sizeof(void*)) };
    /// The bytes a type takes for each instance it is identified in: its node among the instance's bindings.
    static constexpr auto BytesPerType =
        uint64_t { sizeof(std::pair<types::TypeId const, ElementTypeId>) + (4 * sizeof(void*)) };
};

} // namespace isoline::component::runtime
