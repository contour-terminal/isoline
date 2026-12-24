// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>

namespace isoline::dwarf
{

/// Addresses of code, never empty when the reader gives them, in 64 bits whatever the address size. They are
/// the program's own: in a WebAssembly module they count from the start of the code section's contents.
struct AddressRange
{
    uint64_t begin = 0; ///< The first address.
    uint64_t end = 0;   ///< The address behind the last one.

    /// Whether an address lies in the range.
    /// @param address The address.
    /// @return true from begin on, up to end.
    [[nodiscard]] constexpr bool contains(uint64_t address) const noexcept
    {
        return begin <= address && address < end;
    }

    /// Compares two ranges.
    [[nodiscard]] bool operator==(AddressRange const&) const noexcept = default;
};

/// The code an entry describes: its DW_AT_ranges, else DW_AT_low_pc to DW_AT_high_pc.
///
/// Left out are ranges that are empty, that a linker dropped (their start or the base they count from is
/// dead: isDeadAddress()), and that end beyond the address space: addresses are added in 64 bits and never
/// wrap. Whether the rest lies in the module's code is for the caller to check.
/// @param entry The entry, such as a unit's root or a function.
/// @return The ranges in the order they are written, which may be any and may overlap; none for an entry
///         without code. Or why they cannot be read; LimitReached beyond Limits::addressRanges and
///         Limits::addressRangesRead.
[[nodiscard]] Expected<std::vector<AddressRange>> rangesOf(Entry const& entry);

/// The location expression that holds at an address.
/// @param location An attribute such as DW_AT_location or DW_AT_frame_base: an expression, which holds
///                 everywhere, or a location list.
/// @param pc The address.
/// @return The expression, which evaluate() takes. In a list it is that of the first entry around @p pc, any
///         of which is right where several are, else the list's default; nothing if there is none. Or why the
///         list cannot be read up to there.
[[nodiscard]] Expected<std::optional<std::span<std::byte const>>> expressionAt(Attribute const& location,
                                                                               uint64_t pc);

/// A location expression, and where it holds.
struct LocationAt
{
    std::span<std::byte const> expression {}; ///< The expression, which evaluate() takes.
    /// The code that the list's entry gives it for; nothing for an expression without a list and for a list's
    /// default, which hold wherever no other does.
    std::optional<AddressRange> range {};
};

/// As expressionAt(), and tells for which code it is.
/// @param location An attribute such as DW_AT_location.
/// @param pc The address.
/// @return What holds there; nothing, or why it cannot be read, as expressionAt().
[[nodiscard]] Expected<std::optional<LocationAt>> locationAt(Attribute const& location, uint64_t pc);

/// Whether a walk goes on.
enum class Walk : uint8_t
{
    Stop,
    GoOn,
};

/// Goes through what a location attribute gives: each entry of a list, in its order, or the one expression.
/// Entries without code, and those that a linker dropped, are left out (rangesOf()).
/// @param location An attribute such as DW_AT_location.
/// @param visitor Gets each, and says whether to go on.
/// @return Nothing, also where the visitor ended it; or why the rest cannot be read.
[[nodiscard]] Expected<void> visitLocations(Attribute const& location,
                                            std::function<Walk(LocationAt const&)> const& visitor);

} // namespace isoline::dwarf
