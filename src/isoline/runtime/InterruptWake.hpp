// SPDX-License-Identifier: Apache-2.0
#pragma once

namespace isoline::runtime
{

/// What an interrupt wakes besides raising the store's flag: a thread parked in a wait, or an event loop that
/// sleeps between turns.
///
/// Interrupter::interrupt() calls wake() once per call, after the flag is raised, on the interrupting thread,
/// which may be inside a signal handler. So wake() is wait-free, allocates nothing, takes no lock and calls
/// only async-signal-safe functions. The Interrupter shares its ownership, so a wake outlives the store and
/// whatever it wakes: a wake whose target is gone does nothing.
class IInterruptWake
{
  public:
    virtual ~IInterruptWake() = default;

    /// Wakes the target, so that it sees the raised flag at once instead of at its next poll or slice.
    virtual void wake() noexcept = 0;
};

} // namespace isoline::runtime
