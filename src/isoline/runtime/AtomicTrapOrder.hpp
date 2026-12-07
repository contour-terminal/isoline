// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/Trap.hpp>

// The order in which a threads instruction checks its effective address, and the trap each failed check ends
// with (D9): one row per kind of instruction, which every engine reads, so that an access both unaligned and
// out of bounds traps alike everywhere. Task 0 measured it in the spec interpreter and in Wasmtime 50.0.3
// (both modes): alignment first, as the proposal's prose orders it too (instructions.rst, exec-atomic.rmw
// step 8 before step 14).

namespace isoline::runtime
{

/// One check of a threads instruction's effective address.
enum class AtomicCheck : uint8_t
{
    Alignment, ///< The effective address is a multiple of the access's width.
    Sharing,   ///< The memory is shared.
    Bounds,    ///< The access lies within the memory's length.
};

/// The last AtomicCheck enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastAtomicCheck = AtomicCheck::Bounds;

/// One check: the trap its failure ends with.
struct AtomicCheckRow
{
    AtomicCheck check;     ///< The check.
    TrapCode trap;         ///< What its failure traps.
    std::string_view name; ///< How the documentation names it.
};

/// Every check, one row each, in AtomicCheck order.
inline constexpr auto AtomicCheckTable = std::to_array<AtomicCheckRow>({
    { .check = AtomicCheck::Alignment, .trap = TrapCode::UnalignedAtomic, .name = "alignment" },
    { .check = AtomicCheck::Sharing, .trap = TrapCode::ExpectedSharedMemory, .name = "sharing" },
    { .check = AtomicCheck::Bounds, .trap = TrapCode::OutOfBoundsMemoryAccess, .name = "bounds" },
});

static_assert(meta::firstMisplacedRow<LastAtomicCheck>(AtomicCheckTable, &AtomicCheckRow::check)
                  == meta::NoMisplacedRow,
              "AtomicCheckTable must hold one row per AtomicCheck, at the index of its enumerator");

/// The kinds of threads instruction that take an address, each checking it in an order of its own.
enum class AtomicAddressUse : uint8_t
{
    Access, ///< An atomic load, store or read-modify-write (binary::AtomicAccessTable).
    Wait,   ///< memory.atomic.wait32 and wait64, which trap on an unshared memory.
    Notify, ///< memory.atomic.notify, which counts 0 on an unshared memory instead of trapping.
};

/// The last AtomicAddressUse enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastAtomicAddressUse = AtomicAddressUse::Notify;

/// The checks one kind of instruction makes, in the order it makes them: the first that fails is its trap.
struct AtomicTrapOrderRow
{
    AtomicAddressUse use;              ///< The kind of instruction.
    std::array<AtomicCheck, 3> checks; ///< Its checks, first to last; the first `count` of them.
    uint8_t count;                     ///< How many of checks it makes.

    /// Its checks, in order.
    /// @return The first count of checks.
    [[nodiscard]] constexpr std::span<AtomicCheck const> order() const noexcept
    {
        return std::span { checks }.first(count);
    }
};

/// Every kind of threads instruction that takes an address, one row each, in AtomicAddressUse order. An
/// access and notify check alignment, then bounds; a wait checks alignment, then sharing, then bounds (the
/// spec interpreter; Wasmtime checks bounds before sharing, a known divergence the T2s lane names, Task 13).
inline constexpr auto AtomicTrapOrderTable = std::to_array<AtomicTrapOrderRow>({
    { .use = AtomicAddressUse::Access,
      .checks = { AtomicCheck::Alignment, AtomicCheck::Bounds },
      .count = 2 },
    { .use = AtomicAddressUse::Wait,
      .checks = { AtomicCheck::Alignment, AtomicCheck::Sharing, AtomicCheck::Bounds },
      .count = 3 },
    { .use = AtomicAddressUse::Notify,
      .checks = { AtomicCheck::Alignment, AtomicCheck::Bounds },
      .count = 2 },
});

static_assert(meta::firstMisplacedRow<LastAtomicAddressUse>(AtomicTrapOrderTable, &AtomicTrapOrderRow::use)
                  == meta::NoMisplacedRow,
              "AtomicTrapOrderTable must hold one row per AtomicAddressUse, at the index of its enumerator");

/// The trap of the first check of @p use's AtomicTrapOrderTable row that fails.
/// @param use The kind of instruction.
/// @param fails Whether a check fails: a callable of an AtomicCheck returning bool.
/// @return The trap code of the first check that fails, or nullopt when every check passes.
template <typename Fails>
[[nodiscard]] constexpr std::optional<TrapCode> firstFailedAtomicCheck(AtomicAddressUse use,
                                                                       Fails const& fails)
{
    for (auto const check: AtomicTrapOrderTable[static_cast<std::size_t>(use)].order())
        if (fails(check))
            return AtomicCheckTable[static_cast<std::size_t>(check)].trap;
    return std::nullopt;
}

/// Whether @p use's AtomicTrapOrderTable row makes @p check: where a wait relies on its Sharing check to
/// reach a shared memory only, it asserts so at compile time, the only time it is asked.
/// @param use The kind of instruction.
/// @param check The check.
/// @return Whether the row lists it.
[[nodiscard]] consteval bool checksAddress(AtomicAddressUse use, AtomicCheck check) noexcept
{
    return std::ranges::find(AtomicTrapOrderTable[static_cast<std::size_t>(use)].order(), check)
           != AtomicTrapOrderTable[static_cast<std::size_t>(use)].order().end();
}

} // namespace isoline::runtime
