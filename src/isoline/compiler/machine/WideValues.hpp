// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::compiler::machine
{

/// Whether code involves a v128 value anywhere (P5b Decision D5): code that does takes the wide rate for its
/// whole frame cost (FrameRule::bytesPerWideStackValue), and a module of such code needs the wide native
/// grant (execution::requiredNativeStack()). A reference is one word, as in P5.
enum class WideValues : uint8_t
{
    No,  ///< Scalars and references only: the narrow rate.
    Yes, ///< A v128 somewhere: the wide rate.
};

/// The last WideValues enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastWideValues = WideValues::Yes;

} // namespace isoline::compiler::machine
