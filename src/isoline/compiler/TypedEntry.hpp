// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>

// The typed entries (docs/design/typed-host-calls.md): generated code a host calls a function of one
// signature through, its arguments in the registers the host's C convention passes them in, in one call where
// the entry trampoline and an adapter take two. What both sides of that boundary agree on is here: the
// record, and the C type each WebAssembly type crosses as.

namespace isoline::compiler
{

/// What a typed entry runs: its first argument.
struct TypedEntryRecord
{
    ExecutionState* state = nullptr;          ///< The store's execution state.
    InstanceContext const* context = nullptr; ///< The function's instance.
    void const* function = nullptr;           ///< The function's code.
    /// Where the results go that no register returns (typedEntryResultOf()): a cell each, as the entry
    /// adapter writes them. Not read for a function that has none.
    runtime::RawValue* results = nullptr;
};
static_assert(std::is_standard_layout_v<TypedEntryRecord>);

/// Where a function's results cross a typed entry.
enum class TypedEntryResult : uint8_t
{
    None,    ///< It has none.
    General, ///< The one result, an integer: in the host's first integer result register, a uint64_t.
    Float,   ///< The one result, a float: in the host's first float result register, a double's bits.
    Cells,   ///< A v128, or more than one result: in TypedEntryRecord::results.
};

/// The last TypedEntryResult enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastTypedEntryResult = TypedEntryResult::Cells;

/// The most bytes of stack a typed entry takes below its saves: its outgoing arguments, its result area and
/// the words it keeps its own arguments in. A signature that needs more has none, and a caller counts as many
/// for every one, so that no entry is asked for its own.
inline constexpr auto TypedEntryAreaLimit = uint64_t { 2048 };

/// The C type @p type crosses a typed entry as: every integer a uint64_t and every float a double holding its
/// bits, so that no host convention packs a stack argument narrower than a word (Apple's arm64 does); a v128
/// a pointer to its 16 bytes. None for a reference, which a host value is checked against its store for.
/// @param type The WebAssembly type.
/// @return The type of the host convention's argument.
[[nodiscard]] constexpr std::optional<intermediate::Type> typedEntryArgumentOf(
    intermediate::Type type) noexcept
{
    switch (type)
    {
        case intermediate::Type::I32:
        case intermediate::Type::I64: return intermediate::Type::I64;
        case intermediate::Type::F32:
        case intermediate::Type::F64: return intermediate::Type::F64;
        case intermediate::Type::V128: return intermediate::Type::Pointer;
        case intermediate::Type::Ref:
        case intermediate::Type::Pointer: break;
    }
    return std::nullopt;
}

/// Where the results of @p results cross a typed entry.
/// @param results The results' types.
/// @return Where.
[[nodiscard]] constexpr TypedEntryResult typedEntryResultOf(
    std::span<intermediate::Type const> results) noexcept
{
    if (results.empty())
        return TypedEntryResult::None;
    if (results.size() > 1 || results.front() == intermediate::Type::V128)
        return TypedEntryResult::Cells;
    return typedEntryArgumentOf(results.front()) == intermediate::Type::F64 ? TypedEntryResult::Float
                                                                            : TypedEntryResult::General;
}

/// A typed entry's places on both sides.
struct TypedEntryLayout
{
    std::pmr::vector<intermediate::Type> parameters;     ///< The function's parameters.
    std::pmr::vector<intermediate::Type> results;        ///< Its results.
    std::pmr::vector<intermediate::Type> hostParameters; ///< The entry's: the record, then each parameter's.
    machine::CallAssignment internal;                    ///< The function's, under the internal convention.
    machine::Assignment host;                            ///< The entry's arguments, under the host's.
    TypedEntryResult result = TypedEntryResult::None;    ///< Where the results cross.
    uint64_t resultArea =
        0; ///< Where the result area begins, from the area's bottom: past the outgoing arguments.
    uint64_t wordsAt = 0;   ///< Where the kept arguments begin, a word each, the record's first.
    uint64_t areaBytes = 0; ///< The whole area, aligned to 16.
};

/// The layout of the typed entry of functions of @p parameters and @p results; none where it has none: a
/// reference among its types, or an area past TypedEntryAreaLimit.
/// @param parameters The functions' parameters.
/// @param results Their results.
/// @param internalRow The target's internal convention.
/// @param hostRow The host's.
/// @param memory What the layout allocates from.
/// @return The layout.
[[nodiscard]] std::optional<TypedEntryLayout> typedEntryLayoutOf(
    std::span<intermediate::Type const> parameters,
    std::span<intermediate::Type const> results,
    machine::ConventionRow const& internalRow,
    machine::ConventionRow const& hostRow,
    std::pmr::memory_resource& memory);

/// Whether the register arguments of @p layout can be moved straight from the host's registers to the
/// function's, in order: every place a register, no v128, no result through memory, and no move onto a
/// register a later one reads. What most signatures are; the others go through the area.
/// @param layout The layout.
/// @return Whether they can.
[[nodiscard]] bool movesInRegisters(TypedEntryLayout const& layout) noexcept;

} // namespace isoline::compiler
