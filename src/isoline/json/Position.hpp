// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::json
{

/// A place in a JSON text.
struct Position
{
    uint32_t line = 0;   ///< The line, counted from 1; 0 for what was not read from a text.
    uint32_t column = 0; ///< The byte in the line, counted from 1; 0 for what was not read from a text.

    /// Compares two places.
    [[nodiscard]] bool operator==(Position const&) const noexcept = default;
};

} // namespace isoline::json
