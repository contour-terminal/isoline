// SPDX-License-Identifier: Apache-2.0
#pragma once

// What a component store keeps of its component instances for its whole life, beside what its core store
// keeps of their module instances (isoline/runtime/InstanceBytes.hpp): counted against the same limit,
// StoreLimits::maxInstanceBytes, before it is made. The figures are fixed upper bounds as those are;
// RecordBytes.cpp checks them against the records' sizes, and ComponentMemory.instanceBytesCoverWhatIsHeld
// against what is really allocated.

#include <array>
#include <cstdint>
#include <numeric>
#include <string_view>

namespace isoline::component::runtime
{

/// The records one step of an instantiation adds to its store.
struct ComponentRecords
{
    uint64_t instances = 0;      ///< Component instances, without their handles.
    uint64_t slots = 0;          ///< Entries of their index spaces.
    uint64_t coreInstances = 0;  ///< Core instances, synthesized ones as well.
    uint64_t coreExports = 0;    ///< Exports of those.
    uint64_t instanceValues = 0; ///< Lists of a component instance's exports, a host instance's as well.
    uint64_t namedValues = 0;    ///< Entries of those lists.
    uint64_t lifted = 0;         ///< Functions of `canon lift`.
    uint64_t lowered = 0;        ///< Functions of `canon lower`.
    uint64_t builtins = 0;       ///< Functions of every other canonical built-in.
    uint64_t resourceTypes = 0;  ///< Runtime resource types, a host's as well.
    uint64_t bindings = 0;       ///< Resources an instance's types name, each bound to its runtime type.
    uint64_t hostNames = 0;      ///< Copies of a host's export names; their bytes are live-value bytes.
    uint64_t codes = 0;          ///< Components instantiated from, or imported as components.
};

/// One row of ComponentRecordTable: a kind of record and what one of it takes.
struct ComponentRecordRow
{
    uint64_t ComponentRecords::* count; ///< The member that counts it.
    std::string_view name;              ///< Its name: "slots".
    uint64_t bytes;                     ///< The most one takes.
};

/// Every kind of record, one row each, in ComponentRecords' order.
inline constexpr auto ComponentRecordTable = std::to_array<ComponentRecordRow>({
    // Its frame, its canonical ABI state and its bindings' maps.
    { .count = &ComponentRecords::instances, .name = "component instances", .bytes = 3072 },
    { .count = &ComponentRecords::slots, .name = "slots", .bytes = 64 },
    { .count = &ComponentRecords::coreInstances, .name = "core instances", .bytes = 160 },
    { .count = &ComponentRecords::coreExports, .name = "core exports", .bytes = 80 },
    { .count = &ComponentRecords::instanceValues, .name = "instance values", .bytes = 128 },
    { .count = &ComponentRecords::namedValues, .name = "named values", .bytes = 80 },
    { .count = &ComponentRecords::lifted, .name = "lifted functions", .bytes = 384 },
    // The core functions these two make are the core store's own records.
    { .count = &ComponentRecords::lowered, .name = "lowered functions", .bytes = 512 },
    { .count = &ComponentRecords::builtins, .name = "built-ins", .bytes = 768 },
    // One of a growing list, and a host's found by its identity.
    { .count = &ComponentRecords::resourceTypes, .name = "resource types", .bytes = 384 },
    { .count = &ComponentRecords::bindings, .name = "resource bindings", .bytes = 64 },
    { .count = &ComponentRecords::hostNames, .name = "host names", .bytes = 96 },
    { .count = &ComponentRecords::codes, .name = "components", .bytes = 384 },
});

static_assert(sizeof(ComponentRecords) == ComponentRecordTable.size() * sizeof(uint64_t),
              "ComponentRecordTable must hold one row per member of ComponentRecords");

/// What @p records take.
/// @param records The records; every count is bounded by the size of the component or of its imports.
/// @return The bytes, an upper bound.
[[nodiscard]] constexpr uint64_t componentRecordBytes(ComponentRecords const& records) noexcept
{
    return std::accumulate(
        ComponentRecordTable.begin(),
        ComponentRecordTable.end(),
        uint64_t { 0 },
        [&](uint64_t sum, ComponentRecordRow const& row) { return sum + (records.*row.count * row.bytes); });
}

} // namespace isoline::component::runtime
