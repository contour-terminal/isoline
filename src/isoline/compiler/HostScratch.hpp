// SPDX-License-Identifier: Apache-2.0
#pragma once

// The host-call scratch an imported function's call takes (CompiledCode::hostScratchValues): one rule, which
// the compile writes and the structure checks of a loaded object derive again (object/Structure.cpp).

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

} // namespace isoline::compiler
