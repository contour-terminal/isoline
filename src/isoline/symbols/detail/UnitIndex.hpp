// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Unit.hpp>

namespace isoline::symbols::detail
{

/// Whether what is in an entry is named after it: a namespace, a type or a function.
/// @param tag The entry's tag.
/// @return true if it is.
[[nodiscard]] bool isScope(dwarf::Tag tag) noexcept;

/// What a walk over a unit finds that no entry tells: what each named thing is in, where declared variables
/// are defined, which function has the code at an address, and which variables and types there are. It keeps
/// places, 4 or 8 bytes each, and no text but the names of inline namespaces.
class UnitIndex
{
  public:
    /// Walks the unit once.
    /// @param unit The unit, which must outlive the index.
    /// @param readBudget How many bytes of it may be read.
    /// @return The index; LimitReached for a larger unit, or why an entry cannot be read.
    [[nodiscard]] static dwarf::Expected<UnitIndex> of(dwarf::Unit const& unit, uint64_t readBudget);

    /// The namespace, type or function an entry is in; blocks of functions are passed over.
    /// @param entry A type, function, namespace, static member or `using` of this unit.
    /// @return It; nothing for what is in none.
    [[nodiscard]] std::optional<dwarf::Entry> scopeOf(dwarf::Entry const& entry) const;

    /// The definition of a variable that is declared elsewhere, such as a static member.
    /// @param declaration The declaration, an entry of this unit.
    /// @return It; nothing if the unit has none.
    [[nodiscard]] std::optional<dwarf::Entry> definitionOf(dwarf::Entry const& declaration) const;

    /// The variables outside of functions that are defined here and have a name.
    /// @return Their places, rising.
    [[nodiscard]] std::span<uint32_t const> statics() const noexcept { return _statics; }

    /// The types that have a name and are not just declared.
    /// @return Their places, rising.
    [[nodiscard]] std::span<uint32_t const> types() const noexcept { return _types; }

    /// The types that have a name and are just declared.
    /// @return Their places, rising.
    [[nodiscard]] std::span<uint32_t const> declaredTypes() const noexcept { return _declaredTypes; }

    /// The enumerations that are not just declared, also those without a name and in functions.
    /// @return Their places, rising.
    [[nodiscard]] std::span<uint32_t const> enumerations() const noexcept { return _enumerations; }

    /// The entries of namespaces, one for each place where one is opened.
    /// @return Their places, rising.
    [[nodiscard]] std::span<uint32_t const> namespaces() const noexcept { return _namespaces; }

    /// What `using` and the aliases of namespaces bring outside of functions.
    /// @return The places of the entries that say so, rising.
    [[nodiscard]] std::span<uint32_t const> imports() const noexcept { return _imports; }

    /// What has a name outside of functions and is of a kind that is none of the others.
    /// @return The places of the entries, rising.
    [[nodiscard]] std::span<uint32_t const> others() const noexcept { return _others; }

    /// The inline namespaces with what they are in, such as `std::__2`, the longest first.
    /// @return Their names.
    [[nodiscard]] std::span<std::string const> inlineNamespaces() const noexcept { return _inlineNamespaces; }

    /// How much memory the index takes.
    /// @return The bytes, about.
    [[nodiscard]] uint64_t keptBytes() const noexcept;

  private:
    /// A place that belongs to another.
    struct Link
    {
        uint32_t from = 0;
        uint32_t to = 0;
    };

    /// Whether something is in a function, at any depth.
    enum class Within : uint8_t
    {
        Unit, ///< It is in none.
        Function,
    };

    explicit UnitIndex(dwarf::Unit const& unit) noexcept: _unit { &unit } {}

    /// Notes what one entry is.
    void add(dwarf::Entry const& entry, std::optional<uint32_t> scope, Within within);

    /// Where the link from @p entry leads.
    [[nodiscard]] std::optional<dwarf::Entry> follow(std::span<Link const> links,
                                                     dwarf::Entry const& entry) const;

    /// The names of the inline namespaces, whose places are given.
    void nameInlineNamespaces(std::span<uint32_t const> places);

    dwarf::Unit const* _unit;
    std::vector<Link> _scopes;      ///< By rising Link::from.
    std::vector<Link> _definitions; ///< By rising Link::from.
    std::vector<uint32_t> _statics;
    std::vector<uint32_t> _types;
    std::vector<uint32_t> _declaredTypes;
    std::vector<uint32_t> _enumerations;
    std::vector<uint32_t> _namespaces;
    std::vector<uint32_t> _imports;
    std::vector<uint32_t> _others;
    std::vector<std::string> _inlineNamespaces;
};

} // namespace isoline::symbols::detail
