// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::compiler
{

/// Whether compiled code emits the poll sites a store polls only when it has a poll observer
/// (runtime::PollEmission::ObserverOnly: the Atomic poll before every atomic instruction but a wait, D10).
enum class ObserverPolls : uint8_t
{
    /// Not emitted: production code, which pays nothing for them. A store with a poll observer must refuse a
    /// module compiled so when the module has such a site (InstantiateError::ObserverPollsMissing, D10); one
    /// without is the same code either way.
    Omitted,
    /// Emitted, for a store with a poll observer (a deterministic scheduler). Every schedule-point poll then
    /// also reloads the shared memories' bounds, as an atomic does (D4), since another agent may run there.
    Emitted,
};

/// The last ObserverPolls enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastObserverPolls = ObserverPolls::Emitted;

} // namespace isoline::compiler
