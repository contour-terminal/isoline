// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::interpreter
{

/// How the interpreter moves from one operation to the next.
///
/// A module is lowered for one of them, which its code's header words depend on, so the choice is
/// made when the module is loaded. Every dispatch runs every module alike; they differ in speed.
enum class Dispatch : uint8_t
{
    /// A loop over a switch on each operation's OperationId: portable C++, compiled everywhere.
    Switch,
    /// Direct threading by labels as values: one function holding every operation's body, each ending in a
    /// jump to the next one's label (computed goto); compiled only by compilers that have labels as values,
    /// the GNU-compatible ones.
    Threaded,
    /// Direct-threaded handlers, each ending in a guaranteed tail call to the next: compiled only where
    /// the compiler guarantees the tail call.
    TailCall,
};

/// The last Dispatch enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastDispatch = Dispatch::TailCall;

} // namespace isoline::interpreter
