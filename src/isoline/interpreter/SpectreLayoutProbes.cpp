// SPDX-License-Identifier: Apache-2.0
//
// The layout facts the Spectre lint (scripts/check-spectre-select.py) reads release objects by, pinned on
// every target the lint runs on. It reads no debug information: the offsets of the fields a handler loads
// its memory's base and size from, and the sizes of the results a call returns into the caller's stack,
// are rows of its tables (LOADED_FIELDS, CHAINED_FIELDS, VIRTUAL_RESULTS, CALL_RESULTS, STATE_FIELDS,
// ELEMENT_COUNTS). A layout change that moved one would leave the lint reading another field as the base.
//
// What is standard-layout is pinned here at compile time. The private fields are pinned by the probes
// below: each reads one of them through its accessor, and the lint checks that each probe's code loads at
// the offsets its table names (LAYOUT_PROBES), so a moved field is a lint finding on that very target.
// This file is compiled for the lint alone (tests/CMakeLists.txt), into no library.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

#include <isoline/interpreter/Context.hpp>
#include <isoline/runtime/AtomicExecution.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

namespace
{

using isoline::interpreter::State;
using isoline::runtime::AtomicMemory;
using isoline::runtime::Ref;
using isoline::runtime::Trap;

// STATE_FIELDS: pc, fp, context, memory0, memory0Size.
static_assert(offsetof(State, pc) == 0x0 && offsetof(State, fp) == 0x8 && offsetof(State, context) == 0x10
              && offsetof(State, memory0) == 0x18 && offsetof(State, memory0Size) == 0x20);
// ELEMENT_COUNTS: a table's elements are 16 bytes, counted by a shift of 4.
static_assert(sizeof(Ref) == 16);
// CALL_RESULTS: atomicMemoryOf()'s AtomicMemory, base at 0 and length at 8, 0x18 bytes.
static_assert(offsetof(AtomicMemory, base) == 0x0 && offsetof(AtomicMemory, length) == 0x8
              && sizeof(AtomicMemory) == 0x18);
// CALL_RESULTS: checkAtomicAddress()'s, pollApart()'s and bulkOperation()'s poll's std::expected, 0x20 bytes.
static_assert(sizeof(std::expected<uint64_t, Trap>) == 0x20 && sizeof(std::expected<void, Trap>) == 0x20);

} // namespace

// C linkage, so that the lint finds each by its plain name.
extern "C"
{

    /// LOADED_FIELDS' base: SharedLinearMemory::_base.
    /// @param memory The shared memory.
    /// @return Its base, as base() loads it.
    std::byte* isolineSpectreProbeSharedBase(isoline::runtime::SharedLinearMemory const& memory) noexcept
    {
        return memory.base();
    }

    /// LOADED_FIELDS' size: SharedLinearMemory::_length.
    /// @param memory The shared memory.
    /// @return Its length, loaded as a shared row loads it.
    uint64_t isolineSpectreProbeSharedLength(isoline::runtime::SharedLinearMemory const& memory) noexcept
    {
        return memory.length().load(std::memory_order_relaxed);
    }

    /// CHAINED_FIELDS' shared memory: MemoryInstance::_shared.
    /// @param memory The memory.
    /// @return Its shared memory, or null.
    isoline::runtime::SharedLinearMemory const* isolineSpectreProbeMemoryShared(
        isoline::runtime::MemoryInstance const& memory) noexcept
    {
        return memory.shared().get();
    }

    /// CHAINED_FIELDS' storage and its vtable, and VIRTUAL_RESULTS' slot: MemoryInstance::_memory, its vtable
    /// pointer, and ILinearMemory::bytes()'s slot in it.
    /// @param memory The memory, unshared.
    /// @return Its bytes' first, as unsharedBytes() returns them.
    std::byte* isolineSpectreProbeUnsharedBytes(isoline::runtime::MemoryInstance& memory) noexcept
    {
        return memory.unsharedBytes().data();
    }

    /// CHAINED_FIELDS' table elements: TableInstance::_elements' begin.
    /// @param table The table.
    /// @return Its first element's address.
    isoline::runtime::Ref const* isolineSpectreProbeTableBegin(
        isoline::runtime::TableInstance const& table) noexcept
    {
        return table.elements().data();
    }

    /// CHAINED_FIELDS' table elements: TableInstance::_elements' end.
    /// @param table The table.
    /// @return The address past its last element.
    isoline::runtime::Ref const* isolineSpectreProbeTableEnd(
        isoline::runtime::TableInstance const& table) noexcept
    {
        auto const elements = table.elements();
        return elements.data() + elements.size();
    }
}
