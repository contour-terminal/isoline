// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <optional>
#include <tuple>
#include <vector>

#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>
#include <isoline/compiler/intermediate/MemoryStretches.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>
#include <isoline/compiler/intermediate/testing/GuardEdges.hpp>

using isoline::compiler::intermediate::guardFunctionAddress;
using isoline::compiler::intermediate::guardMemoryAccess;
using isoline::compiler::intermediate::guardTableIndex;
using isoline::compiler::intermediate::staticEndOverflows;
using isoline::compiler::intermediate::testing::DispatchGuardEdges;
using isoline::compiler::intermediate::testing::EdgeOutcome;
using isoline::compiler::intermediate::testing::MemoryGuardEdges;
using isoline::compiler::intermediate::testing::TableGuardEdges;

namespace
{

constexpr auto All = std::numeric_limits<uint64_t>::max();

/// What a guard should leave for @p row: its offset, element or address when it fits; none when it traps.
template <typename Edge>
std::optional<uint64_t> expected(Edge const& row)
{
    if (row.outcome != EdgeOutcome::Fits)
        return std::nullopt;
    return row.fits;
}

} // namespace

TEST_CASE("Guards.memoryAccessAtTheEdges")
{
    // What checkMemory's compare and select compute on every edge row: the access's offset where it fits,
    // nothing (a trap, and 0 under misspeculation) elsewhere.
    for (auto const& row: MemoryGuardEdges)
    {
        INFO("index " << row.index << ", offset " << row.offset << ", size " << row.size << ", bound "
                      << row.bound);
        CHECK(guardMemoryAccess(row.indexType, row.index, row.offset, row.size, row.bound) == expected(row));
    }
}

TEST_CASE("Guards.tableIndexAtTheEdges")
{
    // checkTable: the element where the index is below the size, nothing elsewhere; a table32's index is its
    // low 32 bits.
    for (auto const& row: TableGuardEdges)
    {
        INFO("index " << row.index << ", size " << row.size);
        CHECK(guardTableIndex(row.indexType, row.index, row.size) == expected(row));
    }
}

TEST_CASE("Guards.functionAddressAtTheEdges")
{
    // checkFunctionReference's row of a non-null reference, and the row table.set writes: a Ref's word holds
    // its address in bits 32 to 63; at or past the capacity, the select leaves 0 and nothing traps.
    for (auto const& row: DispatchGuardEdges)
    {
        INFO("reference " << row.reference << ", capacity " << row.capacity);
        CHECK(row.outcome != EdgeOutcome::Traps);
        CHECK(guardFunctionAddress(row.reference, row.capacity) == expected(row));
    }
}

TEST_CASE("Guards.staticEndOverflowsPastTwoToThe64")
{
    CHECK_FALSE(staticEndOverflows(0, 8));
    CHECK_FALSE(staticEndOverflows(All - 8, 8));
    CHECK(staticEndOverflows(All - 7, 8));
    CHECK(staticEndOverflows(All - 3, 8));
    CHECK(staticEndOverflows(All, 1));
    CHECK(staticEndOverflows(All - 3, 4));
    CHECK_FALSE(staticEndOverflows(All - 4, 4));
}

TEST_CASE("Guards.everyGuardHasItsRow")
{
    // The rows by operation, at run time as the selector reads them: each guard's, and none for the rest.
    using isoline::compiler::intermediate::GuardBound;
    using isoline::compiler::intermediate::guardRowOf;
    using isoline::compiler::intermediate::Operation;
    REQUIRE(guardRowOf(Operation::CheckMemory).has_value());
    CHECK(guardRowOf(Operation::CheckMemory)->bound == GuardBound::MemoryBytes);
    REQUIRE(guardRowOf(Operation::CheckFunctionReference).has_value());
    CHECK(guardRowOf(Operation::CheckFunctionReference)->bound == GuardBound::DispatchCapacity);
    CHECK(guardRowOf(Operation::CheckFunctionReference)->serves == Operation::CheckFunctionReference);
    // call_indirect's row, read from the slot: it compares nothing but null, which traps naming the index.
    REQUIRE(guardRowOf(Operation::LoadTableRow).has_value());
    CHECK(guardRowOf(Operation::LoadTableRow)->bound == GuardBound::StoredRow);
    CHECK(guardRowOf(Operation::LoadTableRow)->serves == Operation::CheckFunctionReference);
    CHECK(guardRowOf(Operation::LoadTableRow)->indexOperand == 1);
    CHECK_FALSE(guardRowOf(Operation::Load).has_value());
    CHECK_FALSE(guardRowOf(Operation::I32Add).has_value());
}

TEST_CASE("Guards.indexClampOnlyWithinTheMinimum")
{
    // The index is clamped exactly where offset + size lie within the memory's minimum, computed without
    // wrapping, and never where the minimum is unknown; the pointer everywhere else.
    using isoline::compiler::intermediate::MemoryClamp;
    using isoline::compiler::intermediate::memoryClampOf;
    struct Row
    {
        uint64_t offset;
        uint64_t size;
        std::optional<uint64_t> minimum;
        MemoryClamp clamp;
    };
    auto const rows = std::to_array<Row>({
        { 0, 4, 65'536, MemoryClamp::Index },
        { 65'532, 4, 65'536, MemoryClamp::Index },
        { 65'533, 4, 65'536, MemoryClamp::Pointer },
        { 65'536, 1, 65'536, MemoryClamp::Pointer },
        { 0, 1, 0, MemoryClamp::Pointer },
        { 0, 8, 8, MemoryClamp::Index },
        { 1, 8, 8, MemoryClamp::Pointer },
        { 0, 4, std::nullopt, MemoryClamp::Pointer },
        { All - 3, 8, All, MemoryClamp::Pointer },
        { All - 8, 8, All, MemoryClamp::Index },
        { All - 7, 8, All, MemoryClamp::Pointer },
        { 8, All, All, MemoryClamp::Pointer },
    });
    for (auto const& row: rows)
    {
        INFO("offset " << row.offset << " size " << row.size << " minimum " << row.minimum.value_or(0));
        CHECK(memoryClampOf(row.offset, row.size, row.minimum) == row.clamp);
    }
}

TEST_CASE("Guards.minimumBytesSaturates")
{
    // At run time, as memoryMinimumBytesOf() calls it per module: an exact product, and a saturated one for a
    // minimum past 2^64 bytes or a page size past 2^63.
    auto const pages = std::vector<uint64_t> { 1, uint64_t { 1 } << 48U, 3 };
    auto const sizes = std::vector<uint8_t> { 16, 16, 64 };
    CHECK(isoline::compiler::intermediate::minimumBytesOf(pages[0], sizes[0]) == 65'536);
    CHECK(isoline::compiler::intermediate::minimumBytesOf(pages[1], sizes[1]) == ~uint64_t { 0 });
    CHECK(isoline::compiler::intermediate::minimumBytesOf(pages[2], sizes[2]) == ~uint64_t { 0 });
}

TEST_CASE("Guards.stretchesOfAnEmptyFunction")
{
    // A function of no blocks has no stretches to number.
    std::pmr::monotonic_buffer_resource memory;
    auto const function = isoline::compiler::intermediate::Function { memory };
    auto const graph = isoline::compiler::intermediate::controlFlowGraphOf(function, memory);
    auto poll = isoline::compiler::intermediate::InterruptionPoll { nullptr };
    std::ignore = isoline::compiler::intermediate::MemoryStretches { function, graph, poll, memory };
    CHECK(graph.blockCount() == 0);
}

TEST_CASE("Guards.stretchesStopAtTheirPoll")
{
    // The stretches' walk takes a step of its poll per instruction: stopped, it ends where it is, the blocks
    // after unreached; not stopped, it reaches them.
    using isoline::compiler::intermediate::Type;
    std::pmr::monotonic_buffer_resource memory;
    auto function = isoline::compiler::intermediate::Function { memory };
    auto builder = isoline::compiler::intermediate::Builder { function };
    auto const entry = builder.createBlock();
    auto const next = builder.createBlock();
    builder.switchTo(entry);
    std::ignore = builder.addParameter(entry, Type::I32);
    std::ignore = builder.emit(isoline::compiler::intermediate::Operation::MemoryBase,
                               std::array { Type::Pointer },
                               {},
                               std::array<uint64_t, 1> { 0 });
    builder.jump(next, {});
    builder.switchTo(next);
    builder.ret({});
    auto const graph = isoline::compiler::intermediate::controlFlowGraphOf(function, memory);
    auto running = isoline::compiler::intermediate::InterruptionPoll { nullptr };
    auto const reached =
        isoline::compiler::intermediate::MemoryStretches { function, graph, running, memory };
    CHECK(reached.entryOf(next) != isoline::compiler::intermediate::UnreachedStretch);
    auto const stopping = isoline::compiler::intermediate::testing::StoppingInterruption { 0, 1 };
    auto stopped = isoline::compiler::intermediate::InterruptionPoll { &stopping };
    auto const partial =
        isoline::compiler::intermediate::MemoryStretches { function, graph, stopped, memory };
    CHECK(stopped.control() == isoline::compiler::intermediate::WalkControl::Stop);
    CHECK(partial.entryOf(next) == isoline::compiler::intermediate::UnreachedStretch);
}

TEST_CASE("Guards.rootGuardOfANonGuardIsItself")
{
    // At run time, as the verifier asks it of every pointer's producer: a guard names its root, anything else
    // itself.
    using isoline::compiler::intermediate::Operation;
    auto const operations = std::vector { Operation::I32Add, Operation::GuardAddress };
    CHECK(isoline::compiler::intermediate::rootGuardOf(operations[0]) == Operation::I32Add);
    CHECK(isoline::compiler::intermediate::rootGuardOf(operations[1]) != Operation::I32Add);
}

TEST_CASE("Guards.memoryIndexAtTheEdges")
{
    // checkMemoryIndex compares the zero-extended index alone, and adds the offset after.
    for (auto const& edge: isoline::compiler::intermediate::testing::MemoryIndexGuardEdges)
    {
        INFO("index " << edge.index << " offset " << edge.offset << " bound " << edge.bound);
        auto const guarded =
            isoline::compiler::intermediate::guardMemoryIndex(edge.index, edge.offset, edge.bound);
        if (edge.outcome == EdgeOutcome::Traps)
            CHECK_FALSE(guarded.has_value());
        else
            CHECK(guarded == std::optional { edge.fits });
    }
}

TEST_CASE("Guards.onlyTheGuardPageGuardsMayFault")
{
    // The three guards of guard pages may fault, and only loads, stores and the atomic accesses take their
    // pointers; every other guard and use is as it was.
    using isoline::compiler::FaultMode;
    using isoline::compiler::intermediate::FaultingRoot;
    using isoline::compiler::intermediate::GuardedUseTable;
    using isoline::compiler::intermediate::GuardTable;
    using isoline::compiler::intermediate::Operation;
    for (auto const& row: GuardTable)
    {
        auto const guardPages = row.operation == Operation::CheckMemoryIndex
                                || row.operation == Operation::ClampAddress
                                || row.operation == Operation::UnguardedAddress;
        CHECK((row.faultMode == FaultMode::MayFault) == guardPages);
        if (guardPages)
            CHECK(row.serves == Operation::CheckMemory);
        // Only checkMemoryIndex selects an index of its own, and only clampAddress takes a dominating one's.
        using isoline::compiler::intermediate::IndexSelect;
        CHECK((row.select == IndexSelect::Own) == (row.operation == Operation::CheckMemoryIndex));
        CHECK((row.select == IndexSelect::Dominating) == (row.operation == Operation::ClampAddress));
    }
    for (auto const& row: GuardedUseTable)
    {
        auto const memoryAccess =
            row.operation == Operation::Load || row.operation == Operation::Store
            || row.operation == Operation::AtomicLoad || row.operation == Operation::AtomicStore
            || row.operation == Operation::AtomicReadModifyWrite
            || row.operation == Operation::AtomicCompareExchange || row.operation == Operation::LoadVector
            || row.operation == Operation::LoadLane || row.operation == Operation::StoreLane;
        CHECK((row.faultingRoot == FaultingRoot::Admitted) == memoryAccess);
    }
}

TEST_CASE("Guards.onlyContainedGuardsNeedNoSelect")
{
    // A guard needs no select only where nothing the guest chooses can take its address outside what it may
    // read: inBoundsAddress (the declared minimum), and unguardedAddress and checkMemoryContained (the
    // layout's reservation and guard). checkMemoryContained is checkMemory's compare and trap without the
    // select: it never faults, and serves checkMemory's uses.
    using isoline::compiler::FaultMode;
    using isoline::compiler::intermediate::GuardTable;
    using isoline::compiler::intermediate::needsNoSelect;
    using isoline::compiler::intermediate::Operation;
    using isoline::compiler::intermediate::PointerClamp;
    for (auto const& row: GuardTable)
    {
        CAPTURE(isoline::compiler::intermediate::nameOf(row.operation));
        auto const withinReservation =
            row.operation == Operation::UnguardedAddress || row.operation == Operation::CheckMemoryContained;
        CHECK((row.clamp == PointerClamp::WithinReservation) == withinReservation);
        CHECK((row.clamp == PointerClamp::WithinMinimum) == (row.operation == Operation::InBoundsAddress));
        CHECK(needsNoSelect(row) == (row.clamp != PointerClamp::Selected));
    }
    auto const contained = isoline::compiler::intermediate::guardRowOf(Operation::CheckMemoryContained);
    auto const check = isoline::compiler::intermediate::guardRowOf(Operation::CheckMemory);
    REQUIRE(contained.has_value());
    REQUIRE(check.has_value());
    CHECK(contained->bound == check->bound);
    CHECK(contained->serves == Operation::CheckMemory);
    CHECK(contained->faultMode == FaultMode::CannotFault);
    CHECK(isoline::compiler::intermediate::strategyGuardRowOf(isoline::runtime::BoundsStrategy::Contained)
              .operation
          == Operation::CheckMemoryContained);
}
