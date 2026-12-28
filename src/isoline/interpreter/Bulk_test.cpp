// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/execution/testing/EnvironmentNumber.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/testing/Engines.hpp>
#include <isoline/interpreter/testing/Lowering.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>

// The bulk memory operations on the interpreter, against the reference: the same granules, polled at
// the same sites, in the same order, leaving the same partial writes; bounds checked before any write.

using isoline::binary::AddressType;
using isoline::binary::FuncType;
using isoline::binary::Limits;
using isoline::binary::Opcode;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::code;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::i64Const;
using isoline::binary::testing::localGet;
using isoline::binary::testing::ModuleBuilder;
using isoline::interpreter::availableDispatches;
using isoline::interpreter::headerWord;
using isoline::interpreter::LoweredModule;
using isoline::interpreter::OperationId;
using isoline::interpreter::testing::EngineUnderTest;
using isoline::interpreter::testing::handWritten;
using isoline::interpreter::testing::Harness;
using isoline::interpreter::testing::interpreterOfEachDispatch;
using isoline::interpreter::testing::interpreterUnder;
using isoline::interpreter::testing::memoryInstruction;
using isoline::interpreter::testing::op;
using isoline::interpreter::testing::prefixed;
using isoline::interpreter::testing::Reference;
using isoline::runtime::BulkPollBytes;
using isoline::runtime::DebugCode;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Limit;
using isoline::runtime::PollSite;
using isoline::runtime::PollSiteTable;
using isoline::runtime::StoreLimits;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;
using isoline::runtime::testing::PollCounter;
using isoline::runtime::testing::PollTrigger;

namespace binary = isoline::binary;

namespace
{

/// The granules of the large operations: 64 MiB in granules of BulkPollBytes.
constexpr auto LargeGranules = uint64_t { 1'024 };

/// The bytes the large operations move: 64 MiB.
constexpr auto LargeBytes = LargeGranules * BulkPollBytes;

/// How far above its source the overlapping copy writes.
constexpr auto CopyShift = uint64_t { 4'096 };

/// The large operations, each the function of the same index of largeOperations().
enum class Large : uint8_t
{
    Fill, ///< memory.fill of 64 MiB at 0 with 0xAB.
    Copy, ///< memory.copy of 64 MiB from 0 to CopyShift: overlapping, the destination above.
};

/// A memory the large operations run in, which decides what they lower to.
struct LargeMemory
{
    char const* name;        ///< What the row covers.
    AddressType addressType; ///< Its address type.
    uint32_t index;          ///< Its index; a one-page memory 0 precedes a memory of index 1.
};

/// The memories the large operations run in: memory 0 of i32 addresses takes the memory-0 twins
/// (MemoryZeroTwins), the others the generic operations, whose granule loop only they run.
constexpr auto LargeMemories = std::to_array<LargeMemory>({
    { .name = "memory 0, i32 addresses (the memory-0 twins)", .addressType = AddressType::I32, .index = 0 },
    { .name = "memory 0, i64 addresses (memory64)", .addressType = AddressType::I64, .index = 0 },
    { .name = "memory 1, i32 addresses", .addressType = AddressType::I32, .index = 1 },
});

/// The constant @p value as an address of @p type.
[[nodiscard]] Bytes addressConstant(AddressType type, uint64_t value)
{
    return type == AddressType::I64 ? i64Const(static_cast<int64_t>(value))
                                    : i32Const(static_cast<int32_t>(value));
}

/// A module whose memory @p memory holds 64 MiB and a page, and two functions of no params over it:
/// Large::Fill and Large::Copy.
[[nodiscard]] ModuleBuilder largeOperations(LargeMemory const& memory)
{
    auto module = ModuleBuilder {};
    module.type(FuncType {});
    if (memory.index == 1)
        module.memory(Limits { .min = 1, .max = std::nullopt, .addressType = AddressType::I32 });
    module.memory(
        Limits { .min = LargeGranules + 1, .max = std::nullopt, .addressType = memory.addressType });
    auto const index = memory.index;
    auto const at = [&memory](uint64_t value) {
        return addressConstant(memory.addressType, value);
    };
    module.function(0, {}, code({ at(0), i32Const(0xAB), at(LargeBytes), prefixed(11, { index }) }));
    module.function(0, {}, code({ at(CopyShift), at(0), at(LargeBytes), prefixed(10, { index, index }) }));
    return module;
}

/// The bytes of memory @p index of @p harness.
[[nodiscard]] std::span<std::byte> memoryOf(Harness& harness, uint32_t index = 0)
{
    return harness.store().memory(harness.instance().memories.at(index)).bytes();
}

/// Byte @p index of the pattern the copies start from: no two granules alike.
[[nodiscard]] std::byte patternAt(std::size_t index)
{
    return static_cast<std::byte>((index % 251) + 1);
}

/// Fills @p bytes with the pattern: its first period byte by byte, then by doubling copies, so that 64 MiB
/// take a few dozen copies even in an unoptimized build under an emulator.
void writePattern(std::span<std::byte> bytes)
{
    constexpr auto Period = std::size_t { 251 };
    auto const first = std::min(bytes.size(), Period);
    for (auto const index: std::views::iota(std::size_t { 0 }, first))
        bytes[index] = patternAt(index);
    // A whole number of periods doubles each round, so byte i stays patternAt(i).
    auto filled = first;
    while (filled < bytes.size())
    {
        auto const size = std::min(filled, bytes.size() - filled);
        std::memcpy(bytes.data() + filled, bytes.data(), size);
        filled += size;
    }
}

/// The memory @p operation leaves after its first @p granules granules, as a model of its own: a fill upwards
/// from 0, a copy from the top granule down.
[[nodiscard]] std::vector<std::byte> expectedAfter(Large operation, uint64_t granules, std::size_t size)
{
    auto bytes = std::vector<std::byte>(size);
    if (operation == Large::Fill)
    {
        std::fill_n(bytes.begin(), granules * BulkPollBytes, std::byte { 0xAB });
        return bytes;
    }
    writePattern(bytes);
    for (auto const done: std::views::iota(uint64_t { 0 }, granules))
    {
        auto const granule = LargeGranules - 1 - done;
        std::memmove(bytes.data() + CopyShift + (granule * BulkPollBytes),
                     bytes.data() + (granule * BulkPollBytes),
                     BulkPollBytes);
    }
    return bytes;
}

/// The first index at which @p left and @p right differ; their size where they do not. Compared so, a
/// failure names an offset, not 64 MiB of bytes.
[[nodiscard]] std::size_t firstDifference(std::span<std::byte const> left, std::span<std::byte const> right)
{
    REQUIRE(left.size() == right.size());
    if (left.empty() || std::memcmp(left.data(), right.data(), left.size()) == 0)
        return left.size();
    return static_cast<std::size_t>(std::ranges::mismatch(left, right).in1 - left.begin());
}

/// What running a large operation on one engine left.
struct LargeRun
{
    std::optional<TrapCode> trap;  ///< How it ended: none for a return.
    std::vector<std::byte> memory; ///< Memory 0 after it.
    std::vector<uint64_t> polls;   ///< Its polls per site, in PollSiteTable's order.
    uint64_t steps = 0;            ///< Store::used(Limit::Steps).
};

/// Runs @p operation in @p memory on @p engine, observed by a counter that interrupts at @p interruptAt, if
/// any.
[[nodiscard]] LargeRun runLarge(LargeMemory const& memory,
                                Large operation,
                                EngineUnderTest engine,
                                std::optional<PollTrigger> interruptAt)
{
    auto counter = PollCounter { interruptAt };
    auto harness = Harness { largeOperations(memory), engine, StoreLimits {}, &counter };
    counter.interruptAtTrigger(harness.store().interrupter());
    if (operation == Large::Copy)
        writePattern(memoryOf(harness, memory.index));
    auto run = LargeRun {};
    auto const outcome = harness.outcome(std::to_underlying(operation));
    if (!outcome)
    {
        REQUIRE(std::holds_alternative<isoline::runtime::Trap>(outcome.error()));
        run.trap = std::get<isoline::runtime::Trap>(outcome.error()).code;
    }
    auto const bytes = memoryOf(harness, memory.index);
    run.memory.assign(bytes.begin(), bytes.end());
    for (auto const& row: PollSiteTable)
        run.polls.push_back(counter.count(row.site));
    run.steps = harness.store().used(Limit::Steps);
    return run;
}

/// @p module with a memory of one page of @p type, holding the bytes 1, 2, … from address 0 of its 16 first
/// bytes, and a passive data segment of 8 bytes.
[[nodiscard]] ModuleBuilder withSmallMemory(ModuleBuilder module, AddressType type)
{
    module.memory(Limits { .min = 1, .max = std::nullopt, .addressType = type });
    module.dataCount(1);
    module.data({ 0x01, 0x08, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38 });
    return module;
}

/// The value of an address of @p type.
[[nodiscard]] Value addressOf(AddressType type, uint64_t value)
{
    return type == AddressType::I64 ? Value { I64 { value } }
                                    : Value { I32 { static_cast<uint32_t>(value) } };
}

} // namespace

TEST_CASE("Bulk.granulesMatchReference", "[memory]")
{
    // Review Focus 2: a 64 MiB memory.fill and a 64 MiB memory.copy whose destination is above its source,
    // within one memory, poll at every one of their 1'024 granules, as the reference does. Interrupted at
    // the k-th granule poll, each leaves the k - 1 granules before it written: the fill the first, the copy
    // the last, which a model of their own confirms; and leaves exactly the reference's memory.
    // Memory-bound, so tagged [memory]: it runs apart, under the hard cap of the isoline_test_memory rows; at
    // most three 64 MiB memories are live at once.
    // Each in memory 0 of i32 addresses (the memory-0 twins), of i64 addresses, and in memory 1 (the generic
    // operations, by index): their granule loops are not one. The memories are dealt round-robin into
    // ISOLINE_TEST_PARTS parts and this run takes part ISOLINE_TEST_PART, every memory when they are unset:
    // CMake runs the parts as the entries isoline_test_memory.Bulk.granulesMatchReference.<part>
    // (isolineMemoryTestCases).
    auto const parts = isoline::execution::testing::numberFromEnvironment("ISOLINE_TEST_PARTS", 1);
    auto const part = isoline::execution::testing::numberFromEnvironment("ISOLINE_TEST_PART", 0);
    REQUIRE(part < parts);
    REQUIRE(parts <= LargeMemories.size());
    auto const engine = interpreterOfEachDispatch();
    for (auto const [memoryIndex, memory]: core::views::enumerate(LargeMemories))
    {
        if (static_cast<uint64_t>(memoryIndex) % parts != part)
            continue;
        INFO(memory.name);
        for (auto const operation: { Large::Fill, Large::Copy })
        {
            INFO(
                (operation == Large::Fill ? "memory.fill" : "memory.copy, the destination above the source"));
            {
                auto const reference = runLarge(memory, operation, Reference, std::nullopt);
                auto const interpreterRun = runLarge(memory, operation, engine, std::nullopt);
                CHECK_FALSE(interpreterRun.trap.has_value());
                CHECK(interpreterRun.polls == reference.polls);
                CHECK(interpreterRun.polls[std::to_underlying(PollSite::BulkGranule)] == LargeGranules);
                CHECK(interpreterRun.steps == reference.steps);
                CHECK(firstDifference(interpreterRun.memory, reference.memory)
                      == interpreterRun.memory.size());
                CHECK(firstDifference(interpreterRun.memory,
                                      expectedAfter(operation, LargeGranules, interpreterRun.memory.size()))
                      == interpreterRun.memory.size());
            }
            for (auto const k: { uint64_t { 1 }, uint64_t { 513 }, LargeGranules })
            {
                INFO("interrupted at granule poll " << k);
                auto const trigger = PollTrigger { .site = PollSite::BulkGranule, .ordinal = k };
                auto const reference = runLarge(memory, operation, Reference, trigger);
                auto const interpreterRun = runLarge(memory, operation, engine, trigger);
                CHECK(interpreterRun.trap == TrapCode::Interrupted);
                CHECK(reference.trap == TrapCode::Interrupted);
                CHECK(interpreterRun.polls == reference.polls);
                CHECK(interpreterRun.steps == reference.steps);
                CHECK(firstDifference(interpreterRun.memory,
                                      expectedAfter(operation, k - 1, interpreterRun.memory.size()))
                      == interpreterRun.memory.size());
                CHECK(firstDifference(interpreterRun.memory, reference.memory)
                      == interpreterRun.memory.size());
            }
        }
    }
}

TEST_CASE("Bulk.stepLimitStopsAtTheSameGranule", "[memory]")
{
    // Unobserved, the countdown is the executor's alone until it commits: a step budget spent within a fill
    // stops it at the same granule as the reference, with the same steps taken and the same bytes written.
    auto const engine = interpreterOfEachDispatch();
    auto const limits = StoreLimits { .maxSteps = 100 };
    for (auto const& memory: LargeMemories)
    {
        INFO(memory.name);
        auto reference = Harness { largeOperations(memory), Reference, limits };
        auto harness = Harness { largeOperations(memory), engine, limits };
        CHECK(reference.trap(std::to_underlying(Large::Fill)) == TrapCode::StepLimitExceeded);
        CHECK(harness.trap(std::to_underlying(Large::Fill)) == TrapCode::StepLimitExceeded);
        CHECK(harness.store().used(Limit::Steps) == reference.store().used(Limit::Steps));
        CHECK(harness.store().used(Limit::Steps) == 100);
        auto const written = memoryOf(harness, memory.index);
        CHECK(firstDifference(written, memoryOf(reference, memory.index)) == written.size());
        // The entry's poll took one step, each granule's one: 99 granules filled.
        CHECK(written[(99 * BulkPollBytes) - 1] == std::byte { 0xAB });
        CHECK(written[99 * BulkPollBytes] == std::byte { 0 });
    }
}

TEST_CASE("Bulk.boundsCheckedBeforeAnyWrite")
{
    // Every range is checked before the first write, as the reference checks it: a trapping fill, copy or
    // init writes nothing, and no range end overflows, a memory64 one whose end is past 2^64 included.
    auto const engine = interpreterOfEachDispatch();
    constexpr auto Page = uint64_t { 65'536 };
    constexpr auto All = std::numeric_limits<uint64_t>::max();
    for (auto const type: { AddressType::I32, AddressType::I64 })
    {
        INFO((type == AddressType::I64 ? "memory64" : "memory32"));
        auto const a = type == AddressType::I64 ? binary::I64 : binary::I32;
        auto const at = [type](uint64_t value) {
            return addressOf(type, value);
        };
        auto const threeOperands = code({ localGet(0), localGet(1), localGet(2) });
        struct Case
        {
            ModuleBuilder module;
            std::vector<std::vector<Value>> arguments;
        };
        auto cases = std::vector<Case> {};
        cases.push_back(
            { .module = withSmallMemory(
                  isoline::interpreter::testing::functionOf(
                      { a, binary::I32, a }, {}, {}, code({ threeOperands, prefixed(11, { 0 }) })),
                  type),
              .arguments = { { at(1), I32 { 9 }, at(Page) },
                             { at(Page), I32 { 9 }, at(1) },
                             { at(Page - 1), I32 { 9 }, at(All) },
                             { at(All), I32 { 9 }, at(2) } } });
        cases.push_back({ .module = withSmallMemory(
                              isoline::interpreter::testing::functionOf(
                                  { a, a, a }, {}, {}, code({ threeOperands, prefixed(10, { 0, 0 }) })),
                              type),
                          .arguments = { { at(0), at(1), at(Page) },
                                         { at(1), at(0), at(Page) },
                                         { at(0), at(All - 7), at(16) },
                                         { at(All - 7), at(0), at(16) },
                                         { at(8), at(0), at(All) } } });
        cases.push_back({ .module = withSmallMemory(isoline::interpreter::testing::functionOf(
                                                        { a, binary::I32, binary::I32 },
                                                        {},
                                                        {},
                                                        code({ threeOperands, prefixed(8, { 0, 0 }) })),
                                                    type),
                          .arguments = { { at(Page - 7), I32 { 0 }, I32 { 8 } },
                                         { at(0), I32 { 1 }, I32 { 8 } },
                                         { at(0), I32 { 0xFFFF'FFFF }, I32 { 2 } },
                                         { at(All), I32 { 0 }, I32 { 1 } } } });
        for (auto& [module, argumentSets]: cases)
        {
            for (auto const& arguments: argumentSets)
            {
                auto reference = Harness { module, Reference };
                auto harness = Harness { module, engine };
                CHECK(reference.trap(0, arguments) == TrapCode::OutOfBoundsMemoryAccess);
                CHECK(harness.trap(0, arguments) == TrapCode::OutOfBoundsMemoryAccess);
                CHECK(
                    std::ranges::all_of(memoryOf(harness), [](std::byte b) { return b == std::byte { 0 }; }));
                CHECK(harness.store().used(Limit::Steps) == reference.store().used(Limit::Steps));
            }
        }
    }
}

TEST_CASE("Bulk.memory32OperandsIgnoreTheSlotsHighBits")
{
    // Code written by hand fills i32 memory 0 from slots holding i64s, high bits set: an operand of a memory
    // of i32 addresses is read as its low 32 bits, so destination 0xFFFF'FFFF'0000'0010 and count
    // 0xFFFF'FFFF'0000'0004 fill 4 bytes at 16. Read whole, the destination would be out of bounds.
    auto const dispatch = GENERATE(from_range(availableDispatches()));
    auto module = withSmallMemory(
        isoline::interpreter::testing::functionOf({ binary::I64, binary::I32, binary::I64 },
                                                  { binary::I32 },
                                                  {},
                                                  code({ localGet(0),
                                                         op(0xA7),
                                                         localGet(1),
                                                         localGet(2),
                                                         op(0xA7),
                                                         prefixed(11, { 0 }),
                                                         localGet(0),
                                                         op(0xA7),
                                                         memoryInstruction(Opcode::I32Load, 0) })),
        AddressType::I32);
    // By hand: memory.fill s0, s1, s2, #0; i32.load s3, s0, #0; return s3.
    auto const byHand = [dispatch](LoweredModule const& lowered) {
        REQUIRE(lowered.functions().front().frameSlots >= 4);
        return handWritten(lowered,
                           { headerWord(dispatch, OperationId::MemoryFill, DebugCode::Omitted),
                             isoline::interpreter::indexPairWord(0, 1),
                             2,
                             0,
                             headerWord(dispatch, OperationId::I32Load, DebugCode::Omitted),
                             isoline::interpreter::indexPairWord(3, 0),
                             0,
                             headerWord(dispatch, OperationId::Return, DebugCode::Omitted),
                             3 });
    };
    auto harness = Harness { module, interpreterUnder(dispatch), byHand };
    CHECK(harness.result(0, { I64 { 0xFFFF'FFFF'0000'0010 }, I32 { 0x5A }, I64 { 0xFFFF'FFFF'0000'0004 } })
          == Value { I32 { 0x5A5A'5A5A } });
    CHECK(harness.trap(0, { I64 { 0x0000'0000'0001'0000 }, I32 { 0x5A }, I64 { 0xFFFF'FFFF'0000'0001 } })
          == TrapCode::OutOfBoundsMemoryAccess);
}

TEST_CASE("Bulk.memoryGrowReadsAnI32DeltaAs32Bits")
{
    // Code written by hand grows i32 memory 0 by a slot holding 0xFFFF'FFFF'0000'0001: the delta of a memory
    // of i32 addresses is read as its low 32 bits, one page, so the grow succeeds and gives the old size, 1.
    // Read whole, the delta is refused and gives -1.
    auto const dispatch = GENERATE(from_range(availableDispatches()));
    auto module = withSmallMemory(
        isoline::interpreter::testing::functionOf(
            { binary::I64 }, { binary::I32 }, {}, code({ localGet(0), op(0xA7), { 0x40, 0x00 } })),
        AddressType::I32);
    // By hand: memory.grow s1, s0, #0; return s1.
    auto const byHand = [dispatch](LoweredModule const& lowered) {
        REQUIRE(lowered.functions().front().frameSlots >= 2);
        return handWritten(lowered,
                           { headerWord(dispatch, OperationId::MemoryGrow, DebugCode::Omitted),
                             isoline::interpreter::indexPairWord(1, 0),
                             0,
                             headerWord(dispatch, OperationId::Return, DebugCode::Omitted),
                             1 });
    };
    auto harness = Harness { module, interpreterUnder(dispatch), byHand };
    CHECK(harness.result(0, { I64 { 0xFFFF'FFFF'0000'0001 } }) == Value { I32 { 1 } });
}

TEST_CASE("Bulk.everyMemory32OperandIgnoresTheSlotsHighBits")
{
    // Code written by hand runs memory.copy and memory.init over i32 memory 0 from three slots holding i64s,
    // high bits planted in one operand at a time: each operand, the destination, the source and the count, is
    // read as its low 32 bits, so the operation goes on; read whole, any of them would be out of bounds.
    auto const dispatch = GENERATE(from_range(availableDispatches()));
    constexpr auto High = uint64_t { 0xFFFF'FFFF'0000'0000 };
    struct Row
    {
        char const* name;                ///< The operation.
        OperationId id;                  ///< Its operation.
        Bytes instruction;               ///< Its instruction, which the lowered body ends with.
        std::optional<uint64_t> indices; ///< Its immediate (indexPairWord()); none for a memory-0 twin.
    };
    auto const rows = std::vector<Row> {
        { .name = "memory.copy",
          .id = OperationId::MemoryCopy,
          .instruction = prefixed(10, { 0, 0 }),
          .indices = 0 },
        { .name = "memory.init",
          .id = OperationId::MemoryInit,
          .instruction = prefixed(8, { 0, 0 }),
          .indices = 0 },
        { .name = "memory.fill",
          .id = OperationId::MemoryFill,
          .instruction = prefixed(11, { 0 }),
          .indices = 0 },
        // The memory-0 twins (MemoryZeroTwins), which read memory 0 from the registers.
        { .name = "memory.copy.memory0",
          .id = OperationId::MemoryCopyMemory0,
          .instruction = prefixed(10, { 0, 0 }),
          .indices = std::nullopt },
        { .name = "memory.fill.memory0",
          .id = OperationId::MemoryFillMemory0,
          .instruction = prefixed(11, { 0 }),
          .indices = std::nullopt },
    };
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const module = withSmallMemory(
            isoline::interpreter::testing::functionOf({ binary::I64, binary::I64, binary::I64 },
                                                      {},
                                                      {},
                                                      code({ localGet(0),
                                                             op(0xA7),
                                                             localGet(1),
                                                             op(0xA7),
                                                             localGet(2),
                                                             op(0xA7),
                                                             row.instruction })),
            AddressType::I32);
        // By hand: the operation over s0, s1, s2; return s3.
        auto const byHand = [dispatch, &row](LoweredModule const& lowered) {
            REQUIRE(lowered.functions().front().frameSlots >= 4);
            auto const header = headerWord(dispatch, row.id, DebugCode::Omitted);
            auto const slots = isoline::interpreter::indexPairWord(0, 1);
            auto const ret = headerWord(dispatch, OperationId::Return, DebugCode::Omitted);
            if (row.indices)
                return handWritten(lowered, { header, slots, 2, *row.indices, ret, 3 });
            return handWritten(lowered, { header, slots, 2, ret, 3 });
        };
        auto harness = Harness { module, interpreterUnder(dispatch), byHand };
        // Destination 16, source 0 (of the segment, for memory.init), count 4.
        auto const plain = std::array<uint64_t, 3> { 16, 0, 4 };
        for (auto const planted: std::views::iota(std::size_t { 0 }, plain.size()))
        {
            INFO("high bits in operand " << planted);
            auto arguments = std::vector<Value> {};
            for (auto const operand: std::views::iota(std::size_t { 0 }, plain.size()))
                arguments.emplace_back(I64 { plain[operand] | (operand == planted ? High : 0) });
            CHECK(harness.outcome(0, arguments).has_value());
        }
    }
}
