// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/detail/RecentlyUsed.hpp>

namespace isoline::symbols::detail
{

/// The longest name that is read or written, in bytes.
inline constexpr auto LongestName = uint64_t { 16 } << 10U;

/// The declaration that an entry completes (DW_AT_specification) or is a copy of (DW_AT_abstract_origin),
/// directly or through others.
/// @param entry The entry.
/// @return The last one on the way: the entry itself where it completes none.
[[nodiscard]] dwarf::Entry declarationOf(dwarf::Entry const& entry);

/// Whether an entry has a flag, by itself.
/// @param entry The entry.
/// @param name The attribute.
/// @return true where it is there and set.
[[nodiscard]] bool hasFlag(dwarf::Entry const& entry, dwarf::At name);

/// The name an entry gives itself.
/// @param entry The entry.
/// @param name The attribute: a name of another kind, such as the linker's.
/// @return A view into its section; empty for none, and for one longer than LongestName.
[[nodiscard]] std::string_view nameOf(dwarf::Entry const& entry, dwarf::At name = dwarf::At::Name);

/// Whether what is in an entry is named after it: a namespace, a type or a function.
/// @param tag The entry's tag.
/// @return true if it is.
[[nodiscard]] bool isScope(dwarf::Tag tag) noexcept;

/// Whether the inline namespaces a function is in are part of its name.
enum class InlineNamespaces : uint8_t
{
    LeftOut, ///< Not: `std::sort`.
    Written, ///< They are: `std::__2::sort`.
};

/// The names of functions with what they are in.
///
/// It keeps what is in what for the units used last. Of a unit too large to be read, functions are named
/// without what they are in.
class FunctionNames
{
  public:
    /// @param unitBytes How large a unit it may read.
    /// @param allowance How much memory it may keep, in bytes.
    FunctionNames(uint64_t unitBytes, uint64_t allowance) noexcept:
        _unitBytes { unitBytes }, _allowance { allowance }
    {
    }

    /// The name of a function with what it is in: `Point::length`, `twice<int>`.
    /// @param function The entry of a function, of a copy inlined somewhere, or of a declaration.
    /// @param inlineOnes Whether inline namespaces are written.
    /// @return The name; the linker's where it has no other, else empty.
    [[nodiscard]] std::string functionName(dwarf::Entry const& function,
                                           InlineNamespaces inlineOnes = InlineNamespaces::LeftOut);

    /// The name of a function alone, which costs no walk over its unit.
    /// @param function As for functionName().
    /// @return The name without what it is in; the linker's where it has no other, else empty.
    [[nodiscard]] static std::string shortName(dwarf::Entry const& function);

    /// Lets go of what was used longest ago until the rest takes no more than @p allowance.
    /// @param allowance The bytes.
    void trim(uint64_t allowance) { _scopes.trim(allowance); }

    /// How much memory it keeps.
    /// @return The bytes, no more than it may.
    [[nodiscard]] uint64_t keptBytes() const noexcept { return _scopes.keptBytes(); }

  private:
    /// For the entries of a unit that are scopes themselves, by rising place, what each is in.
    using Scopes = std::vector<std::pair<uint32_t, uint32_t>>;

    /// What is in what in a unit.
    [[nodiscard]] std::shared_ptr<Scopes const> scopesOf(dwarf::Unit const& unit);

    uint64_t _unitBytes;
    uint64_t _allowance;
    RecentlyUsed<Scopes> _scopes; ///< By the place of the unit.
};

} // namespace isoline::symbols::detail
