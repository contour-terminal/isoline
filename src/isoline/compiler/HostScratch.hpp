// SPDX-License-Identifier: Apache-2.0
#pragma once

// The host-call scratch an imported function's call takes (CompiledCode::hostScratchValues): one rule, which
// the compile writes and the structure checks of a loaded object derive again (object/Structure.cpp). And
// the scratch an exception of a tag crosses: its payload into the Throw stub, and its payload and exnref to
// the landing pad that catches it (P5b D15).

#include <algorithm>
#include <cstdint>

#include <isoline/binary/Types.hpp>

namespace isoline::compiler
{

/// The host-call scratch cells a call of an imported function of @p type takes: max(params, results), the
/// RawValue cells a CallHost of it marshals through (ExecutionState::hostScratch).
/// @param type The imported function's type.
/// @return Its cells.
[[nodiscard]] inline uint32_t hostScratchCellsOf(binary::FuncType const& type) noexcept
{
    return static_cast<uint32_t>(std::max(type.params.size(), type.results.size()));
}

/// The scratch cells an exception of a tag of @p type crosses: its payload, one value per cell, which a throw
/// hands the Throw stub and the unwinder hands a landing pad, then one more, the exnref a catch_ref or
/// catch_all_ref clause's pad reads after the payload (translation::exceptionReferenceCell()).
/// @param type The tag's type.
/// @return params + 1.
[[nodiscard]] inline uint32_t caughtScratchCellsOf(binary::FuncType const& type) noexcept
{
    return static_cast<uint32_t>(type.params.size()) + 1;
}

} // namespace isoline::compiler
