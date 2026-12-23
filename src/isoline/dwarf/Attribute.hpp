// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>

#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Sections.hpp>

namespace isoline::dwarf
{

class Entry;
class Unit;

/// What Attribute::asFlag() gives. An `if` does not take it, as it would take an Expected<bool> and ask
/// whether there is a flag, not whether it is set.
enum class FlagState : uint8_t
{
    NoFlag, ///< The value is no flag.
    Clear,
    Set,
};

/// One value with a name and a form: an attribute of an entry, or a field of a line table's header.
///
/// It says where its value lies and decodes it when asked, through the accessor of the kind the caller
/// expects. An accessor gives BadForm for a value of another kind (asFlag() a state of its own), and
/// UnsupportedForm for a form that is known but not read (type units, supplementary files, and what GNU wrote
/// before DWARF 5).
///
/// It is a small value that may be copied and kept, as long as the DebugInfo it comes from lives (see there).
class Attribute
{
  public:
    /// Reads past one value and says where it lies. A value in the form `indirect` gets the form written
    /// there.
    /// @param unit The unit the value belongs to, which it keeps a pointer to.
    /// @param values Where the value begins, in any section; afterwards behind it.
    /// @param name What the value is; At::Null where names are of another kind.
    /// @param form How it is written.
    /// @param implicit The value itself, for Form::ImplicitConst.
    /// @return The attribute; Truncated, or BadForm for a form whose size is not known, behind which nothing
    ///         can be read.
    [[nodiscard]] static Expected<Attribute> read(
        Unit const& unit, ByteReader& values, At name, Form form, int64_t implicit = 0);

    /// What the value is.
    /// @return The attribute's name.
    [[nodiscard]] At name() const noexcept { return _name; }

    /// How the value is written.
    /// @return Its form, never Form::Indirect.
    [[nodiscard]] Form form() const noexcept { return _form; }

    /// The unit it belongs to.
    /// @return The unit, which lives as long as the DebugInfo.
    [[nodiscard]] Unit const& unit() const noexcept { return *_unit; }

    /// A number that is not negative.
    /// @return The number; BadForm for a negative one.
    [[nodiscard]] Expected<uint64_t> asUnsigned() const;

    /// A number with a sign. One of fixed size (data1 to data8) does not say whether it has a sign: it is
    /// taken as one of that size that has.
    /// @return The number; BadForm for one beyond the largest int64_t.
    [[nodiscard]] Expected<int64_t> asSigned() const;

    /// A string, wherever it is kept.
    /// @param longest The most bytes it may have; no more are looked at.
    /// @return A view of it in its section, of any bytes; LimitReached for one beyond @p longest or
    ///         Limits::stringLength.
    [[nodiscard]] Expected<std::string_view> asString(
        uint64_t longest = std::numeric_limits<uint64_t>::max()) const;

    /// An address, written here or in .debug_addr. It may be dead: isDeadAddress().
    /// @return The address.
    [[nodiscard]] Expected<uint64_t> asAddress() const;

    /// The entry a reference leads to, in this unit or, with the form ref_addr, in any.
    /// There is no way from it to its parent, which the format does not name: who needs parents, for
    /// qualified names, notes them in a walk over the unit by Entry::next().
    /// @return The entry, at depth 1; BadOffset if none begins there.
    [[nodiscard]] Expected<Entry> asReference() const;

    /// A location expression.
    /// @return A view of its bytes; BadForm for a location list, which asOffset() gives.
    [[nodiscard]] Expected<std::span<std::byte const>> asExpression() const;

    /// The bytes of a block or of a number of 16 bytes, such as a constant value.
    /// @return A view of them.
    [[nodiscard]] Expected<std::span<std::byte const>> asBytes() const;

    /// A flag.
    /// @return Whether it is set; NoFlag for a value of another kind.
    [[nodiscard]] FlagState asFlag() const noexcept;

    /// The place of a line table, a range list or a location list. Which section it counts in follows from
    /// the attribute's name and, for the lists, the unit's version. An index is looked up in the unit's table
    /// of offsets. The section is not checked for the place.
    /// @return The offset from the start of that section.
    [[nodiscard]] Expected<uint64_t> asOffset() const;

  private:
    Attribute(
        Unit const& unit, SectionId section, uint32_t offset, At name, Form form, int64_t implicit) noexcept:
        _unit { &unit },
        _implicit { implicit },
        _offset { offset },
        _name { name },
        _form { form },
        _section { section }
    {
    }

    /// A failure at this value.
    [[nodiscard]] std::unexpected<Error> failure(ErrorCode code) const noexcept;

    /// The failure of an accessor that does not take this form.
    [[nodiscard]] std::unexpected<Error> otherKind() const noexcept;

    /// A reader at the value.
    [[nodiscard]] ByteReader reader() const noexcept;

    /// The number written in the entry: a constant, an offset or an index.
    [[nodiscard]] Expected<uint64_t> number() const;

    Unit const* _unit;
    int64_t _implicit;
    uint32_t _offset;
    At _name;
    Form _form;
    SectionId _section;
};

} // namespace isoline::dwarf
