// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>

namespace isoline::symbols::detail
{

/// Finds functions, and the inlined copies of functions, by their names.
///
/// Building it reads every entry of every unit once. It keeps no names but numbers made of them, 12 bytes for
/// each entry, so what it finds are candidates, whose names the caller compares.
class FunctionIndex
{
  public:
    /// Reads the names.
    /// @param info The debug information.
    /// @param meter What may be read for it.
    /// @param allowance How much memory it may take, in bytes.
    /// @return The index, of what could be read: firstFailure().
    [[nodiscard]] static FunctionIndex of(dwarf::DebugInfo const& info,
                                          ReadMeter const& meter,
                                          uint64_t allowance);

    /// The entries of functions and inlined copies that may have a name. Whether they have code in the module
    /// is not known.
    /// @param name The name.
    /// @return Their places in .debug_info, rising.
    [[nodiscard]] std::vector<uint32_t> candidates(QualifiedName const& name) const;

    /// Why it does not have all functions: the first entry that could not be read, or LimitReached where the
    /// meter was spent or the memory used up.
    /// @return The failure; nothing if it has all.
    [[nodiscard]] std::optional<dwarf::Error> const& firstFailure() const noexcept { return _firstFailure; }

    /// How much memory it takes.
    /// @return The bytes, which do not change.
    [[nodiscard]] uint64_t keptBytes() const noexcept { return _rows.capacity() * sizeof(Row); }

  private:
    /// A function or a copy with code.
    struct Row
    {
        uint32_t name = 0;  ///< The number of its name without template arguments.
        uint32_t scope = 0; ///< That of what it is in, or one of the numbers below.
        uint32_t entry = 0; ///< Its place.
    };
    static_assert(sizeof(Row) <= 24, "a hundred megabytes of entries have a million of them");

    class Builder;

    std::vector<Row> _rows; ///< By name, then by place.
    std::optional<dwarf::Error> _firstFailure;
};

} // namespace isoline::symbols::detail
