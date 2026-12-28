// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>

namespace isoline::dwarf
{

/// Why memory cannot be read.
enum class ReadError : uint8_t
{
    OutsideMemory, ///< The address is not one of the memory, or of no memory at all.
    NoMemory,      ///< The program has none.
};

/// Why a value is not available.
///
/// The enumerators are the rows of ReasonTable, in the same order.
enum class Reason : uint8_t
{
    /// The program does not keep it: an optimiser dropped the value, or a linker the variable.
    OptimizedAway,
    /// The debug information does not tell enough: how wide a number is, whether it has a sign, what its
    /// upper bytes are, or what a division by 0 gives.
    Uncertain,
    /// The paused program does not give what is needed: memory (Unavailable::error), or a local, an operand
    /// or a register that is not there.
    NotReadable,
    /// The variable is counted from the function's frame base, which is gone. A caller of evaluate() that
    /// finds that out gives it as the frame base.
    FrameBaseLost,
    /// An operator, a type or a unit that the reader does not know or follow.
    Unsupported,
    /// The debug information is damaged.
    Malformed,
    /// Limits stopped the evaluation.
    LimitReached,
};

/// The last Reason enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastReason = Reason::LimitReached;

/// One row of ReasonTable: a reason and what to tell a person about it.
struct ReasonRow
{
    Reason reason;            ///< The reason this row describes; equal to the row's index.
    std::string_view message; ///< What is wrong with the value.
};

/// Every reason, one row per Reason enumerator, in enumerator order.
inline constexpr auto ReasonTable = std::to_array<ReasonRow>({
    { .reason = Reason::OptimizedAway, .message = "optimized away" },
    { .reason = Reason::Uncertain, .message = "the debug information does not tell enough" },
    { .reason = Reason::NotReadable, .message = "not readable in the paused program" },
    { .reason = Reason::FrameBaseLost, .message = "the address of the function's stack frame is lost" },
    { .reason = Reason::Unsupported, .message = "described in a way that is not supported" },
    { .reason = Reason::Malformed, .message = "the debug information is damaged" },
    { .reason = Reason::LimitReached, .message = "too costly to find" },
});

// As many rows as enumerators, whose reasons only rise: each row is at its enumerator's index.
static_assert(ReasonTable.size() == static_cast<std::size_t>(std::to_underlying(LastReason)) + 1
                  && std::ranges::adjacent_find(ReasonTable,
                                                std::ranges::greater_equal {},
                                                &ReasonRow::reason)
                         == ReasonTable.end(),
              "ReasonTable must hold one row per Reason, at the index of its enumerator");

/// A value that nobody can tell.
struct Unavailable
{
    Reason why {}; ///< Why.
    std::optional<ReadError>
        error {}; ///< Why the memory could not be read, for Reason::NotReadable of memory.

    /// Compares two such values.
    [[nodiscard]] bool operator==(Unavailable const&) const noexcept = default;
};

/// Describes a reason for a person.
/// @param reason The reason.
/// @return Its words in ReasonTable, such as "optimized away".
[[nodiscard]] constexpr std::string_view messageOf(Reason reason) noexcept
{
    return ReasonTable[std::to_underlying(reason)].message;
}

} // namespace isoline::dwarf
