// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>

namespace isoline::symbols::detail
{

/// How many bytes searched count as one decoded. About what a search passes meanwhile where one byte in
/// twenty is the first one looked for; it is up to 65 times as fast as decoding, and hardly faster where half
/// of all bytes are.
inline constexpr auto SearchedPerDecoded = uint64_t { 16 };

/// After how many places with the bytes looked for, but no function, searchFunction() gives up. An inlined
/// call that is all of a function is one; debug information made to cost time could have millions.
inline constexpr auto MostMisses = uint32_t { 16 };

/// Finds the entry of a function without decoding the entries before it.
///
/// Nothing in a unit leads to a function's entry but the walk over all entries: compilers write no
/// DW_AT_sibling, and the reader would not trust it. But the entry begins with the function's address and
/// size (DW_AT_low_pc, DW_AT_high_pc), as LLVM writes them, and those bytes hardly stand anywhere else. So
/// they are searched for, and what begins there counts if it reads as a function of just this code. Debug
/// information made to deceive may pass off other bytes as the entry; it could lie in the entry itself as
/// well.
/// @param info The debug information.
/// @param unit One of its units.
/// @param body The function's body, by module offsets.
/// @param map The module's code.
/// @param meter What may be decoded, for the addresses' numbers from version 5 on; the search is not counted.
/// @return The entry, at depth 1; nothing if there is none of this form or more than one, or after
/// MostMisses. Then only the walk
///         tells.
[[nodiscard]] std::optional<dwarf::Entry> searchFunction(dwarf::DebugInfo const& info,
                                                         dwarf::Unit const& unit,
                                                         debug::OffsetRange const& body,
                                                         debug::CodeMap const& map,
                                                         ReadMeter const& meter);

} // namespace isoline::symbols::detail
