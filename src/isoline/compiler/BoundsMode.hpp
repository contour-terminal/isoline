// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::compiler
{

/// How a compile bounds-checks linear-memory accesses (spec §7): explicitly, or relying on guard pages
/// where the engine's layout lets it (runtime::boundsStrategyFor()).
enum class BoundsMode : uint8_t
{
    Explicit,   ///< Every access is checked against its memory's size: nothing relies on a fault.
    GuardPages, ///< Accesses the layout covers fault in a guard instead of being checked whole.
};

/// Whether a memory access may fault: what a guard-page access relies on, and what the code around it
/// must keep in place (a faulting access is a trap site, never removed or moved past another effect).
enum class FaultMode : uint8_t
{
    CannotFault, ///< Its address was checked whole, or lies within the memory's minimum.
    MayFault,    ///< An address past the end lands in the guard and faults there.
};

/// The last FaultMode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastFaultMode = FaultMode::MayFault;

} // namespace isoline::compiler
