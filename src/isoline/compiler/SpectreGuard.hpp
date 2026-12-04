// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::compiler
{

/// Whether generated code clamps a checked address under misspeculation (spec §10): a memory access's
/// effective pointer becomes 0 once its bounds check fails, a table index its bound, a br_table index
/// its default entry, each with a conditional move, so that a mispredicted check reads nothing it
/// must not. Enabled by default, as Wasmtime's dynamic heaps are.
enum class SpectreGuard : uint8_t
{
    Disabled, ///< Bounds checks branch only.
    Enabled,  ///< Every checked address is also clamped.
};

/// The last SpectreGuard enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastSpectreGuard = SpectreGuard::Enabled;

} // namespace isoline::compiler
