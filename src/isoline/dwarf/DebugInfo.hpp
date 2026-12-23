// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>

namespace isoline::dwarf
{

namespace detail
{
    struct Context;
} // namespace detail

/// The debug information of one module: DWARF 4 and 5, in the 32-bit format, for addresses of 4 and 8 bytes.
///
/// Opening reads the headers of the units and nothing else. Abbreviations are read when an entry first needs
/// them, up to the one it needs, and kept; all else is read each time it is asked for.
///
/// **Lifetime.** Units, entries, attributes and cursors point into this object; strings and blocks are views
/// into the caller's sections. All of them stay good while this object lives and the sections stay where they
/// are, whatever is read in between. Moving a DebugInfo keeps them good: what they point to does not move
/// with it. The object moved from may only be destroyed or assigned to.
///
/// **Threads.** Reading keeps counts and abbreviations, behind const functions too: one DebugInfo, with all
/// that comes from it, belongs to one thread at a time.
class DebugInfo
{
  public:
    /// Opens debug information. Sections other than .debug_info may be missing: what needs one gives
    /// NoSection.
    /// @param sections The sections, whose bytes must outlive the result.
    /// @param limits What to refuse.
    /// @return The debug information; NoSection without .debug_info, Truncated or BadForm if a unit's length
    /// leads
    ///         out of the section, or LimitReached. A single unit that cannot be read is no failure:
    ///         Unit::problem().
    [[nodiscard]] static Expected<DebugInfo> of(Sections const& sections, Limits const& limits = {});

    DebugInfo(DebugInfo const&) = delete;
    DebugInfo& operator=(DebugInfo const&) = delete;
    DebugInfo(DebugInfo&& other) noexcept;
    DebugInfo& operator=(DebugInfo&& other) noexcept;
    ~DebugInfo();

    /// All units, in the order of the section.
    /// @return The units, which do not move while this object lives.
    [[nodiscard]] std::span<Unit const> units() const noexcept;

    /// The unit that holds a place.
    /// @param offset The place in .debug_info.
    /// @return The unit, or nullptr for a place past the last one.
    [[nodiscard]] Unit const* unitAt(uint64_t offset) const noexcept;

    /// The entry at a place, such as Entry::offset() gave.
    /// @param offset The place in .debug_info.
    /// @return The entry, at depth 1, as Unit::entryAt() gives it; BadOffset outside of all units.
    [[nodiscard]] Expected<Entry> entryAt(uint64_t offset) const;

    /// The sections being read.
    /// @return The sections given to of().
    [[nodiscard]] Sections const& sections() const noexcept;

    /// How much was decoded since opening began.
    /// @return The counts, which go on rising.
    [[nodiscard]] ReadCounters const& counters() const noexcept;

    /// How much memory this object keeps on the heap: its units, and the abbreviations read so far. The
    /// sections are the caller's and do not count. It is added up anew by each call, over all units.
    /// @return The bytes, which grow only while abbreviations are read for the first time.
    [[nodiscard]] uint64_t keptBytes() const noexcept;

  private:
    explicit DebugInfo(std::unique_ptr<detail::Context> context) noexcept;

    std::unique_ptr<detail::Context> _context; ///< On the heap, so that what points to it survives a move.
};

} // namespace isoline::dwarf
