// SPDX-License-Identifier: Apache-2.0
#pragma once

// A process-wide object that is never destroyed: what a signal handler, or another static's destructor, may
// still reach while the process exits.

namespace isoline::platform
{

/// Holds a @p T and never destroys it: a union's member is destroyed only by the union's own destructor,
/// which destroys nothing. Static destruction runs in the reverse order of construction, so a function-local
/// static made after a static that uses it at exit (a FaultHandler a global holds uninstalls its
/// interception) would be gone first; this one stays valid through the exit.
template <typename T>
union Immortal {
    T value; ///< The object.

    /// Constructs the object in place, value-initialized.
    Immortal() noexcept(noexcept(T {})): value {} {}

    Immortal(Immortal const&) = delete;
    Immortal(Immortal&&) = delete;
    auto operator=(Immortal const&) -> Immortal& = delete;
    auto operator=(Immortal&&) -> Immortal& = delete;

    // Destroys nothing: the object outlives every use of it.
    ~Immortal() {} // uncovered(immortal-static)
};

} // namespace isoline::platform
