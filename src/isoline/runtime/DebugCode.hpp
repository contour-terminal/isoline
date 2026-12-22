// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::runtime
{

/// Whether an engine's code can stop before every instruction, for a debugger.
///
/// It is fixed when a module's code is made, and is part of what that code depends on.
enum class DebugCode : uint8_t
{
    Omitted, ///< Production code: it holds no debug stop.
    Emitted, ///< Debug code: a debug stop comes before every instruction, and nothing is merged across one.
};

/// The last DebugCode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastDebugCode = DebugCode::Emitted;

} // namespace isoline::runtime
