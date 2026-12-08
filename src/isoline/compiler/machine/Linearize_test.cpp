// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>
#include <isoline/compiler/machine/Linearize.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/testing/FakeTarget.hpp>

using isoline::compiler::CompileErrorCode;
using isoline::compiler::intermediate::Unnumbered;
using isoline::compiler::machine::BlockId;
using isoline::compiler::machine::BlockOrder;
using isoline::compiler::machine::EdgeTo;
using isoline::compiler::machine::Hotness;
using isoline::compiler::machine::latchesBeforeHeaders;
using isoline::compiler::machine::linearize;
using isoline::compiler::machine::loopEndPositions;
using isoline::compiler::machine::MachineFunction;
using isoline::compiler::machine::RegisterClass;
using isoline::compiler::machine::verifyContiguousLoops;
using isoline::compiler::machine::verifyLayoutCoversItsSuccessors;
using isoline::compiler::machine::testing::FakeOpcode;
using isoline::compiler::machine::testing::LoopsOf;
using isoline::compiler::machine::testing::terminate;

namespace
{

/// A block of a shape: its successors and whether it is cold.
struct ShapeBlock
{
    std::vector<uint32_t> successors; ///< At most two.
    Hotness hotness = Hotness::Normal;
};

/// A machine function of @p shape's control flow, one terminator per block, branching on one value.
MachineFunction functionOf(std::span<ShapeBlock const> shape, std::pmr::memory_resource& memory)
{
    auto function = MachineFunction { memory };
    for (auto const& block: shape)
        std::ignore = function.createBlock(block.hotness);
    auto const condition = function.createVirtualRegister(RegisterClass::General);
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(shape.size())))
    {
        auto edges = std::vector<EdgeTo> {};
        for (auto const successor: shape[index].successors)
            edges.push_back(EdgeTo { .target = BlockId { successor }, .arguments = {} });
        terminate(function, BlockId { index }, edges, condition);
    }
    return function;
}

/// The blocks of @p order, as numbers.
std::vector<uint32_t> numbersOf(BlockOrder const& order)
{
    auto numbers = std::vector<uint32_t> {};
    for (auto const block: order.blocks())
        numbers.push_back(std::to_underlying(block));
    return numbers;
}

/// The order @p numbers of a function of @p blockCount blocks.
BlockOrder orderOf(std::vector<uint32_t> const& numbers,
                   uint32_t blockCount,
                   std::pmr::memory_resource& memory)
{
    auto blocks = std::pmr::vector<BlockId> { &memory };
    for (auto const number: numbers)
        blocks.push_back(BlockId { number });
    return BlockOrder { std::move(blocks), blockCount, memory };
}

} // namespace

TEST_CASE("Linearize.loopsAreContiguous")
{
    std::pmr::monotonic_buffer_resource memory;

    SECTION("a loop whose exit reverse postorder places inside it")
    {
        // 0 → 1; 1 → 2, 3; 2 → 1 (the back edge); 3 returns. A depth-first walk that visits 2 first finishes
        // it first, so reverse postorder is 0 1 3 2, with the exit between the loop's blocks.
        auto const shape = std::vector<ShapeBlock> { { { 1 } }, { { 2, 3 } }, { { 1 } }, { {} } };
        auto const function = functionOf(shape, memory);
        auto const analysis = LoopsOf { function, memory };
        auto const order = linearize(function, analysis.loops, memory);
        REQUIRE(order.has_value());
        CHECK(numbersOf(*order) == std::vector<uint32_t> { 0, 1, 2, 3 });
        CHECK(verifyContiguousLoops(*order, analysis.loops).has_value());
        auto const ends = loopEndPositions(*order, analysis.loops, memory);
        CHECK(ends[1] == 2);
        CHECK(ends[0] == Unnumbered);
        CHECK(ends[3] == Unnumbered);
    }

    SECTION("nested loops, each contiguous inside its parent")
    {
        // 0 → 1 (outer header); 1 → 2 (inner header), 6 (exit); 2 → 3, 5; 3 → 4; 4 → 2 (inner back edge);
        // 5 → 1 (outer back edge); 6 returns.
        auto const shape = std::vector<ShapeBlock> {
            { { 1 } }, { { 2, 6 } }, { { 3, 5 } }, { { 4 } }, { { 2 } }, { { 1 } }, { {} },
        };
        auto const function = functionOf(shape, memory);
        auto const analysis = LoopsOf { function, memory };
        auto const order = linearize(function, analysis.loops, memory);
        REQUIRE(order.has_value());
        CHECK(order->blocks().front() == BlockId { 0 });
        CHECK(order->blocks().back() == BlockId { 6 });
        CHECK(verifyContiguousLoops(*order, analysis.loops).has_value());
        auto const ends = loopEndPositions(*order, analysis.loops, memory);
        // The inner loop {2, 3, 4} is a run starting at its header; the outer loop {1 .. 5} holds it.
        auto const inner = *order->position(BlockId { 2 });
        CHECK(ends[2] == inner + 2);
        for (auto const member: { 3U, 4U })
        {
            CHECK(*order->position(BlockId { member }) > inner);
            CHECK(*order->position(BlockId { member }) <= ends[2]);
        }
        CHECK(*order->position(BlockId { 1 }) == 1);
        CHECK(ends[1] == 5);
    }
}

TEST_CASE("Linearize.coldBlocksGoToTheEndOfTheirInnermostLoop")
{
    // 0 → 1 (header); 1 → 2 (cold), 3; 2 → 4; 3 → 4; 4 → 1 (back edge), 5; 5 → 6 (cold, in no loop), 7;
    // 6 → 7; 7 returns. The cold block 2 ends the loop; the cold block 6 ends the function.
    std::pmr::monotonic_buffer_resource memory;
    auto const shape = std::vector<ShapeBlock> {
        { { 1 } },    { { 2, 3 } }, { { 4 }, Hotness::Cold }, { { 4 } },
        { { 1, 5 } }, { { 6, 7 } }, { { 7 }, Hotness::Cold }, { {} },
    };
    auto const function = functionOf(shape, memory);
    auto const analysis = LoopsOf { function, memory };
    auto const order = linearize(function, analysis.loops, memory);
    REQUIRE(order.has_value());
    CHECK(numbersOf(*order) == std::vector<uint32_t> { 0, 1, 3, 4, 2, 5, 7, 6 });
    CHECK(loopEndPositions(*order, analysis.loops, memory)[1] == *order->position(BlockId { 2 }));

    // A cold block of the loop moved to the end of the function splits the loop: the verifier refuses it.
    auto const split = orderOf({ 0, 1, 3, 4, 5, 7, 6, 2 }, 8, memory);
    auto const refused = verifyContiguousLoops(split, analysis.loops);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == CompileErrorCode::InternalVerificationFailed);
    CHECK(refused.error().pass == "linearize");
}

TEST_CASE("Linearize.coldLoopsMoveWhole")
{
    // 0 → 1, 3; 1 (cold header) → 2; 2 → 1, 3; 3 returns. The loop {1, 2} is cold: it goes after 3, whole.
    std::pmr::monotonic_buffer_resource memory;
    auto const shape = std::vector<ShapeBlock> {
        { { 1, 3 } },
        { { 2 }, Hotness::Cold },
        { { 1, 3 } },
        { {} },
    };
    auto const function = functionOf(shape, memory);
    auto const analysis = LoopsOf { function, memory };
    auto const order = linearize(function, analysis.loops, memory);
    REQUIRE(order.has_value());
    CHECK(numbersOf(*order) == std::vector<uint32_t> { 0, 3, 1, 2 });
}

TEST_CASE("Linearize.leavesUnreachableBlocksOut")
{
    // 0 → 2; 1 → 2 (no path reaches 1); 2 returns.
    std::pmr::monotonic_buffer_resource memory;
    auto const shape = std::vector<ShapeBlock> { { { 2 } }, { { 2 } }, { {} } };
    auto const function = functionOf(shape, memory);
    auto const analysis = LoopsOf { function, memory };
    auto const order = linearize(function, analysis.loops, memory);
    REQUIRE(order.has_value());
    CHECK(numbersOf(*order) == std::vector<uint32_t> { 0, 2 });
    CHECK(order->position(BlockId { 1 }) == std::nullopt);
    CHECK(order->blockCount() == 3);
}

TEST_CASE("Linearize.verifierRefusesBrokenLayouts")
{
    std::pmr::monotonic_buffer_resource memory;
    auto const shape = std::vector<ShapeBlock> { { { 1 } }, { { 2, 3 } }, { { 1 } }, { {} } };
    auto const function = functionOf(shape, memory);
    auto const analysis = LoopsOf { function, memory };
    auto const refuses = [&](std::vector<uint32_t> const& numbers) {
        auto const verified = verifyContiguousLoops(orderOf(numbers, 4, memory), analysis.loops);
        return !verified.has_value() && verified.error().code == CompileErrorCode::InternalVerificationFailed;
    };
    CHECK_FALSE(refuses({ 0, 1, 2, 3 }));
    CHECK(refuses({ 0, 1, 3, 2 })); // the exit inside the loop
    CHECK(refuses({ 0, 2, 1, 3 })); // the header not first
    CHECK(refuses({ 1, 2, 0, 3 })); // the entry not first
    CHECK(refuses({ 0, 1, 3 }));    // a loop block left out
    CHECK(refuses({}));             // nothing laid out
}

TEST_CASE("Linearize.verifierRefusesAReachableBlockLeftOut")
{
    // 0 → 1; 1 returns; laid out as {0} alone. Block 1 is in no loop, so loop contiguity alone accepts it,
    // but every block a laid-out block jumps to must be laid out too.
    std::pmr::monotonic_buffer_resource memory;
    auto const shape = std::vector<ShapeBlock> { { { 1 } }, { {} } };
    auto const function = functionOf(shape, memory);
    auto const analysis = LoopsOf { function, memory };
    auto const order = orderOf({ 0 }, 2, memory);
    CHECK(verifyContiguousLoops(order, analysis.loops).has_value());
    auto const refused = verifyLayoutCoversItsSuccessors(function, order);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == CompileErrorCode::InternalVerificationFailed);
    CHECK(refused.error().pass == "linearize");
    CHECK(verifyLayoutCoversItsSuccessors(function, orderOf({ 0, 1 }, 2, memory)).has_value());
}

TEST_CASE("Linearize.verifierAsksAtEveryHeaderAndItsSort")
{
    // verifyContiguousLoops() orders every loop header by depth (a function has as many loops as blocks), so
    // it counts its work as it goes: asked at every step, it asks once per block on each of its two walks
    // over them, once per step up a header's parents and once per header ranked, its counting sort's two
    // passes over the headers and its one over the depths, and once per header joined to its parent. Stopped
    // at any of those questions, it returns Cancelled.
    using isoline::compiler::intermediate::testing::StoppingInterruption;
    std::pmr::monotonic_buffer_resource memory;
    // 64 loops of one block each in a row: block i → i (its back edge), i + 1; the last block returns.
    constexpr auto Loops = uint32_t { 64 };
    auto shape = std::vector<ShapeBlock> {};
    for (auto const block: std::views::iota(uint32_t { 0 }, Loops))
        shape.push_back(ShapeBlock { .successors = { block, block + 1 } });
    shape.push_back(ShapeBlock {});
    auto const function = functionOf(shape, memory);
    auto const analysis = LoopsOf { function, memory };
    auto const order = linearize(function, analysis.loops, memory);
    REQUIRE(order.has_value());

    constexpr auto Blocks = uint64_t { Loops } + 1;
    constexpr auto Questions = (2 * Blocks) + (5 * uint64_t { Loops }) + 1;
    auto const counting = StoppingInterruption { std::numeric_limits<uint64_t>::max(), 1 };
    CHECK(verifyContiguousLoops(*order, analysis.loops, counting).has_value());
    CHECK(counting.questions() == Questions);
    for (auto const continues: std::views::iota(uint64_t { 0 }, Questions))
    {
        INFO(continues << " questions answered Continue");
        auto const stopping = StoppingInterruption { continues, 1 };
        auto const verified = verifyContiguousLoops(*order, analysis.loops, stopping);
        REQUIRE_FALSE(verified.has_value());
        CHECK(verified.error().code == CompileErrorCode::Cancelled);
    }
}

TEST_CASE("Linearize.latchesMoveBeforeTheirHeaders")
{
    // A latch whose layout predecessor branches to it and to the block after it moves to just before its
    // header: the predecessor's branch becomes the back edge, the exit test at the loop's bottom. Otherwise
    // the layout stays. Target-independent: the jump is the fake target's.
    struct Row
    {
        std::string_view name;
        std::vector<ShapeBlock> shape;
        std::vector<uint32_t> layout;
        std::vector<uint32_t> rotated;
    };
    auto const rows = std::to_array<Row>({
        // 0 → 1; 1 (header, exit test) → 2, 3; 2 (latch) → 1; 3 returns.
        { .name = "exit test on top",
          .shape = { { { 1 } }, { { 2, 3 } }, { { 1 } }, { {} } },
          .layout = { 0, 1, 2, 3 },
          .rotated = { 0, 2, 1, 3 } },
        // 0 → 1; 1 (header) → 2; 2 (exit test) → 3, 4; 3 (latch) → 1; 4 returns: the latch before 1.
        { .name = "exit test inside",
          .shape = { { { 1 } }, { { 2 } }, { { 3, 4 } }, { { 1 } }, { {} } },
          .layout = { 0, 1, 2, 3, 4 },
          .rotated = { 0, 3, 1, 2, 4 } },
        // 0 → 1; 1 → 2, 3; 2 (latch) → 1; 3 returns; laid out 0, 1, 3, 2: the latch's predecessor does
        // not branch to the block after it (there is none), so nothing moves.
        { .name = "latch last",
          .shape = { { { 1 } }, { { 2, 3 } }, { { 1 } }, { {} } },
          .layout = { 0, 1, 3, 2 },
          .rotated = { 0, 1, 3, 2 } },
        // 0 → 1; 1 → 2, 3; 2 → 1, 3 (a conditional latch); 3 returns: no unconditional jump, no rotation.
        { .name = "conditional latch",
          .shape = { { { 1 } }, { { 2, 3 } }, { { 1, 3 } }, { {} } },
          .layout = { 0, 1, 2, 3 },
          .rotated = { 0, 1, 2, 3 } },
        // 0 → 1; 1 (outer header) → 2; 2 (inner header) → 3; 3 → 4, 5; 4 (inner latch) → 2; 5 → 6, 7;
        // 6 (outer latch) → 1; 7 returns: the inner loop's exit is the outer exit test, and both rotate.
        { .name = "nested",
          .shape = { { { 1 } },
                     { { 2 } },
                     { { 3 } },
                     { { 4, 5 } },
                     { { 2 } },
                     { { 6, 7 } },
                     { { 1 } },
                     { {} } },
          .layout = { 0, 1, 2, 3, 4, 5, 6, 7 },
          .rotated = { 0, 6, 1, 4, 2, 3, 5, 7 } },
        // 0 → 1; 1 → 2, 3; 2 (latch) → 1; 3 → 4, 5; 4 (latch) → 3; 5 returns: the first loop exits into the
        // second's header, and both rotate (the first loop's exit then jumps, once).
        { .name = "loops in sequence",
          .shape = { { { 1 } }, { { 2, 3 } }, { { 1 } }, { { 4, 5 } }, { { 3 } }, { {} } },
          .layout = { 0, 1, 2, 3, 4, 5 },
          .rotated = { 0, 2, 1, 4, 3, 5 } },
        // 0 → 0, 1: the entry heads the loop and stays first.
        { .name = "entry header",
          .shape = { { { 0, 1 } }, { {} } },
          .layout = { 0, 1 },
          .rotated = { 0, 1 } },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        std::pmr::monotonic_buffer_resource memory;
        auto const function = functionOf(row.shape, memory);
        auto const analysis = LoopsOf { function, memory };
        auto const layout = orderOf(row.layout, static_cast<uint32_t>(row.shape.size()), memory);
        auto const rotated =
            latchesBeforeHeaders(function,
                                 analysis.graph,
                                 layout,
                                 isoline::compiler::machine::testing::opcodeOf(FakeOpcode::Jump));
        CHECK(numbersOf(rotated) == row.rotated);
    }
}
