// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::differential
{

/// The most objects observeReference() walks of the graph a reference reaches.
inline constexpr auto MaxObservedObjects = uint64_t { 1'024 };

/// The most bytes of scalar fields and elements observeReference() reads of that graph.
inline constexpr auto MaxObservedFieldBytes = uint64_t { 64 } << 10;

/// Whether observeReference() walked the whole graph or stopped at one of its bounds.
enum class ReferenceWalk : uint8_t
{
    Complete,  ///< Every object the reference reaches was hashed.
    Truncated, ///< MaxObservedObjects or MaxObservedFieldBytes cut the walk.
};

/// How a GC reference a call left is observed (P20 Task 14), so that two stores and two engines, whose
/// objects lie at other offsets and whose TypeIds may differ, compare it: never by its handle or offset.
struct ObservedReference
{
    runtime::RefKind kind = runtime::RefKind::Null; ///< What it refers to.
    binary::AbstractHeapType view =
        binary::AbstractHeapType::None; ///< Its view's top (D2), or a null's bottom.
    uint32_t payload = 0;               ///< An i31's payload; 0 for every other kind.
    uint64_t type = 0;  ///< Its object's type, structurally (canonicalTypeDigest()); 0 for no object.
    uint64_t graph = 0; ///< A digest of the object graph it reaches, breadth first, within the bounds.
    ReferenceWalk walk = ReferenceWalk::Complete; ///< Whether the bounds cut the walk.

    /// Whether both observe the same.
    [[nodiscard]] bool operator==(ObservedReference const&) const = default;
};

/// A digest of the store's type @p type, structurally: its finality, supertypes and composite type, every
/// type it names rendered the same way, each by the order it is first reached in, breadth first. Two
/// stores' TypeIds of equal types reach equal digests, whatever order they were interned in.
/// @param store The store.
/// @param type A TypeId of it.
/// @return The digest.
[[nodiscard]] uint64_t canonicalTypeDigest(runtime::Store const& store, runtime::TypeId type);

/// Observes @p reference in @p store: its kind, view and i31 payload, and for a struct or an array its
/// type (canonicalTypeDigest()) and a digest of the graph it reaches, breadth first over at most
/// MaxObservedObjects objects and MaxObservedFieldBytes field bytes, hashing each object's type, its scalar
/// fields and, for each reference field, the referent's discovery index (or its null, or its i31 payload).
/// Precondition: no collection is paused, and @p reference is a value of @p store.
/// @param store The store.
/// @param reference The reference.
/// @return Its observation.
[[nodiscard]] ObservedReference observeReference(runtime::Store& store, runtime::Ref const& reference);

} // namespace isoline::differential
