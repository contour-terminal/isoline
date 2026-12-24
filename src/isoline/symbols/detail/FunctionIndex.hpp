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

/// Finds functions, the inlined copies of functions, and the variables outside of functions, by their names.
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

    /// The entries of variables outside of functions, of static members and of enumerators that may have a
    /// name.
    /// @param name The name.
    /// @return Their places in .debug_info, rising.
    [[nodiscard]] std::vector<uint32_t> values(QualifiedName const& name) const;

    /// The entries of types with a name that are not just declared, and that all units mean by it: none in a
    /// function or in a namespace without a name.
    /// @param path The names of what the type is in, the outermost first, and its own, as they are written.
    /// @return The places in .debug_info, rising, of those that may have it.
    [[nodiscard]] std::vector<uint32_t> types(std::span<std::string_view const> path) const;

    /// Why values() may lack some of a name, as firstFailure(). They leave room for the functions, as types()
    /// do: of many variables it may lack some where it has all functions.
    /// @param name The name.
    /// @return The failure; nothing if it has all of this name.
    [[nodiscard]] std::optional<dwarf::Error> lostValue(QualifiedName const& name) const;

    /// The same for values() and types() together.
    /// @param name A name as an entry has it, without what it is in.
    /// @return The failure; nothing if it has all of this name.
    [[nodiscard]] std::optional<dwarf::Error> lostName(std::string_view name) const;

    /// Why it does not have all functions: the first entry that could not be read, or LimitReached where the
    /// meter was spent or the memory used up.
    /// @return The failure; nothing if it has all.
    [[nodiscard]] std::optional<dwarf::Error> const& firstFailure() const noexcept { return _firstFailure; }

    /// How much memory it takes.
    /// @return The bytes, which do not change.
    [[nodiscard]] uint64_t keptBytes() const noexcept
    {
        return ((_rows.capacity() + _values.capacity() + _types.capacity()) * sizeof(Row))
               + (_lostNames.capacity() / 8);
    }

  private:
    /// A function or a copy with code, a variable or a type.
    struct Row
    {
        uint32_t name = 0;  ///< The number of its name without template arguments.
        uint32_t scope = 0; ///< That of what it is in, or one of the numbers below.
        uint32_t entry = 0; ///< Its place.
    };
    static_assert(sizeof(Row) <= 24, "a hundred megabytes of entries have a million of them");

    class Builder;

    /// The entries of @p rows that may have a name.
    [[nodiscard]] static std::vector<uint32_t> placesIn(std::span<Row const> rows, QualifiedName const& name);

    std::vector<Row> _rows;   ///< By name, then by place.
    std::vector<Row> _values; ///< The variables, as _rows.
    std::vector<Row> _types;  ///< The types, as _rows, but with the number of all they are in as the scope.
    std::optional<dwarf::Error> _firstFailure;
    std::optional<dwarf::Error> _firstLost; ///< The first of _values and _types that there was no room for.
    std::vector<bool> _lostNames;           ///< By some bits of a name's number: whether one of it was lost.
};

} // namespace isoline::symbols::detail
