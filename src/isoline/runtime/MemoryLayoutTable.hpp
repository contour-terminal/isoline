// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <string_view>

#include <isoline/meta/EnumRows.hpp>

// The memory layout as data: what a guard-page engine lays every linear memory out with, and the published
// layouts an embedder picks from. Standard-library only, so that an embedder that never links the engine
// (P8's isoline_identity) names the same layout the engine's code relies on.

namespace isoline::runtime
{

/// The largest guard a layout may have: 2 GiB. The guard strategies fold every offset whose access ends
/// within the guard into the addressing mode, and x86-64's displacement is a signed 32-bit field, so with
/// this cap every folded offset is at most INT32_MAX.
inline constexpr uint64_t MaximumGuardBytes = uint64_t { 1 } << 31;

/// How a guard-page engine lays out every linear memory: the address space reserved from its first byte,
/// and the inaccessible guard after that. Fixed at the engine's construction; explicit mode has none
/// (std::nullopt wherever a layout is taken).
struct MemoryLayout
{
    uint64_t reservationBytes = 0; ///< The bytes reserved from the memory's base.
    uint64_t guardBytes = 0;       ///< The inaccessible bytes after the reservation.

    /// Whether both lay memories out alike.
    [[nodiscard]] constexpr bool operator==(MemoryLayout const&) const noexcept = default;
};

/// Whether boundsStrategyFor() and memoryRequirementsFor() accept @p layout: its guard is at most
/// MaximumGuardBytes, and its reservation plus its guard is a u64.
/// @param layout The layout.
/// @return Whether it is well-formed.
[[nodiscard]] constexpr bool isWellFormed(MemoryLayout const& layout) noexcept
{
    return layout.guardBytes <= MaximumGuardBytes
           && layout.reservationBytes <= std::numeric_limits<uint64_t>::max() - layout.guardBytes;
}

/// A published layout (MemoryLayoutTable): data an embedder picks, never a default.
enum class LayoutRow : uint8_t
{
    WasmtimeParity, ///< Wasmtime's defaults, for 64-bit Linux, macOS and Windows: 4 GiB, guard 32 MiB.
    /// The memory cap as the reservation, guard 32 MiB: FreeBSD, whose RLIMIT_AS cannot hold a 4 GiB
    /// reservation, and any embedder under an address-space cap.
    Capped,
};

/// The last LayoutRow enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastLayoutRow = LayoutRow::Capped;

/// Where a published layout's reservation comes from.
enum class ReservationSize : uint8_t
{
    Fixed,     ///< The row's reservationBytes.
    MemoryCap, ///< The embedder's memory cap (StoreLimits::maxMemoryBytes), rounded up to whole pages.
};

/// The last ReservationSize enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastReservationSize = ReservationSize::MemoryCap;

/// One published layout: a row of MemoryLayoutTable.
struct MemoryLayoutRow
{
    LayoutRow row = LayoutRow::WasmtimeParity;            ///< The row.
    std::string_view name;                                ///< Its name, as configuration spells it.
    ReservationSize reservation = ReservationSize::Fixed; ///< Where its reservation comes from.
    uint64_t reservationBytes = 0;                        ///< Its reservation when Fixed; 0 otherwise.
    uint64_t guardBytes = 0;                              ///< Its guard.
};

/// Every LayoutRow, at its enumerator's index.
inline constexpr auto MemoryLayoutTable = std::to_array<MemoryLayoutRow>({
    { .row = LayoutRow::WasmtimeParity,
      .name = "wasmtime-parity",
      .reservation = ReservationSize::Fixed,
      .reservationBytes = uint64_t { 4 } << 30,
      .guardBytes = uint64_t { 32 } << 20 },
    { .row = LayoutRow::Capped,
      .name = "capped",
      .reservation = ReservationSize::MemoryCap,
      .reservationBytes = 0,
      .guardBytes = uint64_t { 32 } << 20 },
});

static_assert(meta::firstMisplacedRow<LastLayoutRow>(MemoryLayoutTable, &MemoryLayoutRow::row)
                  == meta::NoMisplacedRow,
              "MemoryLayoutTable has one row per enumerator, at its index");

/// The layout of published row @p row, for an embedder whose memories may hold @p maxMemoryBytes and whose
/// pages are @p pageSize bytes. Always well-formed (isWellFormed()).
///
/// Preconditions (checked): @p row is an enumerator; @p pageSize is a power of two; @p maxMemoryBytes is at
/// most 2^64 - 1 - MaximumGuardBytes - @p pageSize, so that its rounding and the guard after it are a u64.
/// @param row The published row.
/// @param maxMemoryBytes The memory cap, which a MemoryCap row reserves.
/// @param pageSize The system's page size (platform::IVirtualMemory::pageSize()).
/// @return The layout.
[[nodiscard]] MemoryLayout layoutOf(LayoutRow row, uint64_t maxMemoryBytes, uint64_t pageSize) noexcept;

} // namespace isoline::runtime
