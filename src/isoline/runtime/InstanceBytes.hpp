// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the records of a store's module instances take of the host's memory (Limit::InstanceBytes), counted
// before they are made. The figures are upper bounds, fixed rather than read from sizeof, so that a store
// refuses the same instantiation on every platform and in every engine; InstanceBytes.cpp checks them against
// the records' sizes, and MemoryBounds.instanceBytesCoverWhatIsHeld against what is really allocated. Each
// allows for its allocations' own headers and, where a record is one of a growing list, for that list's spare
// room and its copy while it grows, but not for the part-empty blocks a list has at most two of, however many
// records it holds: Store::listSlackBytesBound() says what those take.

#include <array>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <string_view>

#include <isoline/binary/Module.hpp>

namespace isoline::runtime
{

/// A module instance's fixed part: its record, and its executor's binding.
inline constexpr auto ModuleInstanceBytes = uint64_t { 1024 };
/// One entry of an index space of an instance: an address, and what compiled code reaches the entity by.
inline constexpr auto IndexEntryBytes = uint64_t { 16 };
/// An element segment, without its items.
inline constexpr auto ElementSegmentBytes = uint64_t { 96 };
/// One item of an element segment: a reference.
inline constexpr auto ElementItemBytes = uint64_t { 16 };
/// A data segment: a view of the module's bytes.
inline constexpr auto DataSegmentBytes = uint64_t { 32 };
/// An export, without its name's bytes.
inline constexpr auto ExportBytes = uint64_t { 128 };

/// The records a store holds, or an instantiation will add to it: one per entity it defines, whoever does.
struct StoreRecords
{
    uint64_t functions = 0; ///< Functions, a host's as well.
    uint64_t tables = 0;    ///< Tables, without their elements.
    uint64_t memories = 0;  ///< Memories, without their bytes.
    uint64_t globals = 0;   ///< Globals.
    uint64_t tags = 0;      ///< Tags.
    uint64_t types = 0;     ///< Interned types.
    uint64_t typeUnits = 0; ///< Those types' units (StoreLimits::maxTypes).
};

/// One row of StoreRecordTable: a kind of record and what one of it takes.
struct StoreRecordRow
{
    uint64_t StoreRecords::* count; ///< The member that counts it.
    std::string_view name;          ///< Its name: "functions".
    uint64_t bytes;                 ///< The most one takes.
};

/// Every kind of record, one row each, in StoreRecords' order.
inline constexpr auto StoreRecordTable = std::to_array<StoreRecordRow>({
    // With its dispatch row, whether or not the store keeps rows.
    { .count = &StoreRecords::functions, .name = "functions", .bytes = 160 },
    { .count = &StoreRecords::tables, .name = "tables", .bytes = 256 },
    // With the allocator's object that holds its bytes.
    { .count = &StoreRecords::memories, .name = "memories", .bytes = 1024 },
    { .count = &StoreRecords::globals, .name = "globals", .bytes = 160 },
    { .count = &StoreRecords::tags, .name = "tags", .bytes = 96 },
    // Its recursion group as it is looked up and as it is resolved, its layout and its display.
    { .count = &StoreRecords::types, .name = "types", .bytes = 896 },
    { .count = &StoreRecords::typeUnits, .name = "type units", .bytes = 64 },
});

/// What @p records take.
/// @param records The records; every count is a store's, capped by its limits, or a module's.
/// @return The bytes, an upper bound.
[[nodiscard]] constexpr uint64_t recordBytes(StoreRecords const& records) noexcept
{
    return std::accumulate(
        StoreRecordTable.begin(),
        StoreRecordTable.end(),
        uint64_t { 0 },
        [&](uint64_t sum, StoreRecordRow const& row) { return sum + (records.*row.count * row.bytes); });
}

/// What one instance of @p module takes beside the records of the entities it defines (recordBytes()): its
/// index spaces, its element segments' references, its data segments' views and its exports. It reads each
/// segment's and each export's size and no item, so it costs less than the instantiation it is asked for.
/// @param module The module.
/// @return The bytes, an upper bound. A segment dropped later is not taken off.
[[nodiscard]] uint64_t instanceBytesOf(binary::Module const& module) noexcept;

} // namespace isoline::runtime
