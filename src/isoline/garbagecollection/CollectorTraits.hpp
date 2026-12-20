// SPDX-License-Identifier: Apache-2.0
#pragma once

// What engines, and compiled code, must know of a collector (P20 Decision D4), and the object layout's
// version (D3): standard-library only, so that isoline_identity's EngineIdentity keys the compiled engine's
// code by them (P20b Task 25, spec §14 rule 4) without reaching the collector.

#include <cstdint>

namespace isoline::garbagecollection
{

/// Whether a collector moves the objects it keeps.
enum class MovesObjects : uint8_t
{
    No,  ///< Objects stay where they were allocated.
    Yes, ///< Objects move: every root and field referring to one is rewritten.
};

/// The last MovesObjects enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastMovesObjects = MovesObjects::Yes;

/// The write barrier a collector needs at every reference store (D4).
enum class BarrierKind : uint8_t
{
    None,      ///< None: no store is recorded.
    Recording, ///< Test-only: records every reference store, so that tests see the hook fire at every site.
};

/// The last BarrierKind enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastBarrierKind = BarrierKind::Recording;

/// When a store asks a collector to collect (D5).
enum class CollectionSchedule : uint8_t
{
    Trigger,        ///< When the trigger is due, the heap is full, or the host asks (CollectionTrigger).
    EverySafepoint, ///< Test-only: also at every safepoint, with CollectionCause::Stress (StressCollector).
};

/// What engines must know of a collector.
struct CollectorTraits
{
    MovesObjects moves;  ///< Whether it moves objects.
    BarrierKind barrier; ///< The barrier it needs.
    /// When the store asks it to collect. It may change only within a collection, as a StressCollector's
    /// ends once its budget is spent; the store reads it again after each.
    CollectionSchedule schedule;

    [[nodiscard]] bool operator==(CollectorTraits const&) const = default;
};

/// The version of the object layout (D3: the header, the field placement, the Ref word), which compiled code
/// bakes into its field offsets and inline allocations: raised by any change to it, so that no artifact
/// compiled for an older layout loads (a key row of the compiled engine's identity).
inline constexpr auto ObjectLayoutVersion = uint32_t { 1 };

} // namespace isoline::garbagecollection
