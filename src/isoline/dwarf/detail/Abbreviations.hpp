// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>

namespace isoline::dwarf::detail
{

/// The shape of an entry: its tag, and where the names and forms of its attributes are. The names and forms
/// stay in .debug_abbrev, so a table is small enough to be kept: 16 bytes for a declaration of at least 5.
struct Abbreviation
{
    uint32_t code = 0;                         ///< The number entries name it by, not 0.
    uint32_t specifications = 0;               ///< Where its names and forms begin, in .debug_abbrev.
    uint16_t fixedBytes = 0;                   ///< The size of the values, less the addresses among them.
    uint16_t addresses = 0;                    ///< How many addresses are among them.
    Tag tag {};                                ///< What such an entry describes.
    HasChildren hasChildren = HasChildren::No; ///< Whether a list of children follows.
    ValueSizes sizes = ValueSizes::Fixed;      ///< Whether the two sizes above hold.
};
static_assert(sizeof(Abbreviation) == 16);

/// The abbreviations of the units that name one place of .debug_abbrev, read when first asked for and then
/// kept.
class AbbreviationTable
{
  public:
    /// The table that lies from @p begin to at most @p end.
    /// @param begin Where it begins.
    /// @param end Where the next table begins that a supported unit names. No table reads into another, so
    /// all
    ///            of them together read the section once, however many units a file claims to have. The
    ///            price: a unit whose header names a place inside this table ends it there, and entries of
    ///            other units that need a later row give BadAbbreviation. No compiler writes such a header.
    AbbreviationTable(uint32_t begin, uint32_t end) noexcept: _begin { begin }, _end { end } {}

    /// Where the table begins.
    /// @return The offset in .debug_abbrev.
    [[nodiscard]] uint32_t begin() const noexcept { return _begin; }

    /// Where the table ends at the latest.
    /// @return The offset in .debug_abbrev.
    [[nodiscard]] uint32_t end() const noexcept { return _end; }

    /// Finds an abbreviation.
    /// @param code Its number.
    /// @param section A reader from begin() to end(), used the first time alone.
    /// @param limits What to refuse.
    /// @return The abbreviation; nullptr if the table has none of that number; or, if a damaged declaration
    /// ended
    ///         the table before it was found, that damage.
    [[nodiscard]] Expected<Abbreviation const*> find(uint64_t code, ByteReader section, Limits const& limits);

    /// How much memory the table keeps beyond itself.
    /// @return The bytes; 0 until it is read.
    [[nodiscard]] uint64_t keptBytes() const noexcept;

  private:
    /// What was read.
    struct Content
    {
        std::vector<Abbreviation> rows {}; ///< By code; of two with one code the first counts.
        std::optional<Error> damage {};    ///< What ended the table early.
    };

    /// Reads the table.
    [[nodiscard]] static Content contentOf(ByteReader section, Limits const& limits);

    uint32_t _begin;
    uint32_t _end;
    std::unique_ptr<Content const> _content; ///< Nothing until first asked.
};

} // namespace isoline::dwarf::detail
