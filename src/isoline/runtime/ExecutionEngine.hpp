// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::runtime
{

/// Which engine runs a module's code.
///
/// Every engine honours the whole embedding contract (limits, interrupts, poll sites, the frame
/// cost), so the choice changes speed, not behaviour.
enum class ExecutionEngine : uint8_t
{
    /// The reference interpreter: clarity and spec fidelity over speed. It is the oracle of
    /// differential fuzzing, never a production path. It runs the validated module itself, so its
    /// instances hold no ModuleCode.
    Reference,
    /// The interpreter, which runs code lowered from the validated module once, at load.
    Interpreter,
    /// The compiler, which runs native code compiled from the validated module once, at load.
    Compiled,
};

/// The last ExecutionEngine enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastExecutionEngine = ExecutionEngine::Compiled;

} // namespace isoline::runtime
