// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>

using isoline::binary::atomicAccessOf;
using isoline::binary::AtomicAccessRow;
using isoline::binary::AtomicAccessTable;
using isoline::binary::AtomicOperation;
using isoline::binary::atomicOperationRow;
using isoline::binary::AtomicOperationTable;
using isoline::binary::AtomicSynchronizationRow;
using isoline::binary::AtomicSynchronizationTable;
using isoline::binary::ByteOrderRule;
using isoline::binary::I32;
using isoline::binary::I64;
using isoline::binary::Opcode;
using isoline::binary::opcodeInfo;
using isoline::binary::UnsharedLowering;
using isoline::binary::ValueKind;

namespace
{

/// The bytes of an atomic access's value type.
std::size_t valueBytes(AtomicAccessRow const& row)
{
    return row.value == I64 ? 8 : 4;
}

/// The text the threads proposal gives @p row's instruction, spelled from its columns:
/// `<type>.atomic.<load|store><width>` or `<type>.atomic.rmw<width>.<operation>`, a narrow
/// access's width written out, and `_u` after every narrow form that has a result.
std::string textOf(AtomicAccessRow const& row)
{
    auto const type = std::string_view { row.value == I64 ? "i64" : "i32" };
    auto const narrow = row.widthBytes < valueBytes(row);
    auto const width = narrow ? std::format("{}", row.widthBytes * 8) : std::string {};
    auto const stem = atomicOperationRow(row.operation).textStem;
    auto const unsignedSuffix =
        std::string_view { narrow && row.operation != AtomicOperation::Store ? "_u" : "" };
    if (row.operation == AtomicOperation::Load || row.operation == AtomicOperation::Store)
        return std::format("{}.atomic.{}{}{}", type, stem, width, unsignedSuffix);
    return std::format("{}.atomic.rmw{}.{}{}", type, width, stem, unsignedSuffix);
}

} // namespace

TEST_CASE("AtomicAccess.everyAtomicOpcodeHasOneRow")
{
    // A compile-time check: AtomicAccess.hpp's static_assert holds it, and this restates it.
    STATIC_CHECK(isoline::binary::detail::everyAtomicOpcodeHasOneRow());
    STATIC_CHECK(AtomicAccessTable.size() + AtomicSynchronizationTable.size() == 67);
    // Seven forms (i32, i64 and the narrow ones) of each of the nine operations.
    CHECK(AtomicAccessTable.size() == 63);
    for (auto const& row: AtomicOperationTable)
    {
        INFO(row.textStem);
        CHECK(std::ranges::count(AtomicAccessTable, row.operation, &AtomicAccessRow::operation) == 7);
    }
    for (auto const& row: AtomicSynchronizationTable)
        CHECK(atomicAccessOf(row.opcode) == nullptr);
    // Plain loads and stores are MemoryAccessTable's, never this table's.
    CHECK(atomicAccessOf(Opcode::I32Load) == nullptr);
    CHECK(atomicAccessOf(Opcode::I64Store32) == nullptr);
}

TEST_CASE("AtomicAccess.lookupFindsEachRow")
{
    for (auto const& row: AtomicAccessTable)
    {
        INFO(opcodeInfo(row.opcode).text);
        REQUIRE(atomicAccessOf(row.opcode) != nullptr);
        CHECK(atomicAccessOf(row.opcode) == &row);
        CHECK(isoline::binary::memoryAccessOf(row.opcode) == nullptr);
    }
}

TEST_CASE("AtomicAccess.rowsAreSpelledAsTheirText")
{
    // Each row's columns spell its instruction's text exactly, so a row with a wrong width, value type or
    // operation names another instruction than its opcode.
    for (auto const& row: AtomicAccessTable)
    {
        INFO(opcodeInfo(row.opcode).text);
        CHECK(opcodeInfo(row.opcode).text == textOf(row));
    }
}

TEST_CASE("AtomicAccess.narrowRowsZeroExtend")
{
    // A narrow atomic with a result zero-extends it: the proposal has only `_u` forms, and no signed
    // one. A store has no result, so its text has no suffix.
    auto narrowRows = std::size_t { 0 };
    for (auto const& row: AtomicAccessTable)
    {
        auto const text = opcodeInfo(row.opcode).text;
        INFO(text);
        CHECK_FALSE(text.ends_with("_s"));
        auto const narrow = row.widthBytes < valueBytes(row);
        if (narrow)
            ++narrowRows;
        CHECK(text.ends_with("_u") == (narrow && row.operation != AtomicOperation::Store));
    }
    // Five narrow forms (i32 8 and 16, i64 8, 16 and 32) of each of the nine operations.
    CHECK(narrowRows == 45);
    CHECK(atomicAccessOf(Opcode::I64AtomicLoad32U)->widthBytes == 4);
    CHECK(atomicAccessOf(Opcode::I64AtomicLoad32U)->value == I64);
    CHECK(atomicAccessOf(Opcode::I32AtomicReadModifyWrite8CompareExchangeU)->widthBytes == 1);
    CHECK(atomicAccessOf(Opcode::I32AtomicReadModifyWrite8CompareExchangeU)->value == I32);
}

TEST_CASE("AtomicAccess.naturalAlignmentIsTheWidth")
{
    CHECK(atomicAccessOf(Opcode::I32AtomicReadModifyWrite8AddU)->naturalAlignment() == 0);
    CHECK(atomicAccessOf(Opcode::I64AtomicStore16)->naturalAlignment() == 1);
    CHECK(atomicAccessOf(Opcode::I32AtomicLoad)->naturalAlignment() == 2);
    CHECK(atomicAccessOf(Opcode::I64AtomicReadModifyWriteExchange)->naturalAlignment() == 3);
}

TEST_CASE("AtomicAccess.unsharedMemoriesLowerPlain")
{
    // D3: no other agent can observe an unshared memory, so every atomic on one is a plain access.
    for (auto const& row: AtomicAccessTable)
    {
        INFO(opcodeInfo(row.opcode).text);
        CHECK(row.unshared == UnsharedLowering::Plain);
    }
}

TEST_CASE("AtomicAccess.addAndSubNeedTheLoop")
{
    // D6: a carry crosses bytes, so add and sub do not commute with a byte swap and run as a
    // compare-exchange loop on a big-endian host; every other operation is one swapped native atomic.
    for (auto const& row: AtomicOperationTable)
    {
        INFO(row.textStem);
        auto const carries = row.operation == AtomicOperation::Add || row.operation == AtomicOperation::Sub;
        CHECK(row.byteOrder
              == (carries ? ByteOrderRule::NeedsCompareExchangeLoop : ByteOrderRule::CommutesWithSwap));
    }
    CHECK(atomicOperationRow(AtomicOperation::Add).byteOrder == ByteOrderRule::NeedsCompareExchangeLoop);
    CHECK(atomicOperationRow(AtomicOperation::Sub).byteOrder == ByteOrderRule::NeedsCompareExchangeLoop);
    CHECK(atomicOperationRow(AtomicOperation::CompareExchange).textStem == "cmpxchg");
    CHECK(atomicOperationRow(AtomicOperation::Exchange).textStem == "xchg");
}

TEST_CASE("AtomicAccess.naturalAlignmentOfEveryMemoryArgument")
{
    // Every instruction with a memory argument has one natural alignment, which the text format leaves
    // implicit: a plain access's, an atomic access's, or wait's and notify's; the rest have none.
    using isoline::binary::ImmediateKind;
    using isoline::binary::naturalAlignmentOf;
    for (auto const& row: isoline::binary::OpcodeTable)
    {
        INFO(row.text);
        auto const takesMemoryArgument =
            row.immediate == ImmediateKind::MemArg || row.immediate == ImmediateKind::MemArgLane;
        CHECK(naturalAlignmentOf(row.opcode).has_value() == takesMemoryArgument);
    }
    CHECK(naturalAlignmentOf(Opcode::MemoryAtomicNotify) == 2U);
    CHECK(naturalAlignmentOf(Opcode::MemoryAtomicWait32) == 2U);
    CHECK(naturalAlignmentOf(Opcode::MemoryAtomicWait64) == 3U);
    CHECK(naturalAlignmentOf(Opcode::I64AtomicReadModifyWrite16AddU) == 1U);
    CHECK(naturalAlignmentOf(Opcode::I64Load) == 3U);
    CHECK_FALSE(naturalAlignmentOf(Opcode::AtomicFence).has_value());
    CHECK_FALSE(naturalAlignmentOf(Opcode::I32Add).has_value());
    // The fence takes no address, so it has no width, rather than a width of zero.
    auto const fence =
        std::ranges::find(AtomicSynchronizationTable, Opcode::AtomicFence, &AtomicSynchronizationRow::opcode);
    REQUIRE(fence != AtomicSynchronizationTable.end());
    CHECK_FALSE(fence->widthBytes.has_value());
    for (auto const& row: AtomicSynchronizationTable)
        if (row.opcode != Opcode::AtomicFence)
            CHECK(row.widthBytes.has_value());
}

TEST_CASE("AtomicAccess.operationAritiesArePinned")
{
    // The proposal's stack shapes, written out by hand per text stem rather than read back from the table:
    // a load pops no value after its address and pushes one, a store pops one and pushes none, a
    // compare-exchange pops two (expected, replacement) and pushes the old value, every other
    // read-modify-write pops one and pushes the old value.
    struct Arity
    {
        std::string_view textStem;
        uint8_t operands;
        uint8_t results;
    };
    constexpr auto Arities = std::to_array<Arity>({
        { .textStem = "load", .operands = 0, .results = 1 },
        { .textStem = "store", .operands = 1, .results = 0 },
        { .textStem = "add", .operands = 1, .results = 1 },
        { .textStem = "sub", .operands = 1, .results = 1 },
        { .textStem = "and", .operands = 1, .results = 1 },
        { .textStem = "or", .operands = 1, .results = 1 },
        { .textStem = "xor", .operands = 1, .results = 1 },
        { .textStem = "xchg", .operands = 1, .results = 1 },
        { .textStem = "cmpxchg", .operands = 2, .results = 1 },
    });
    STATIC_CHECK(Arities.size() == AtomicOperationTable.size());
    for (auto const& row: AtomicOperationTable)
    {
        INFO(row.textStem);
        auto const pinned = std::ranges::find(Arities, row.textStem, &Arity::textStem);
        REQUIRE(pinned != Arities.end());
        CHECK(row.valueOperands == pinned->operands);
        CHECK(row.valueResults == pinned->results);
    }
    // What the validator pops and pushes for every access follows its operation's pinned arity.
    for (auto const& row: AtomicAccessTable)
    {
        INFO(opcodeInfo(row.opcode).text);
        auto const pinned =
            std::ranges::find(Arities, atomicOperationRow(row.operation).textStem, &Arity::textStem);
        REQUIRE(pinned != Arities.end());
        auto const operands = isoline::binary::atomicMemoryOperandsOf(row.opcode);
        REQUIRE(operands.has_value());
        CHECK(operands->operandCount == pinned->operands);
        CHECK(operands->result.has_value() == (pinned->results == 1));
    }
}

TEST_CASE("AtomicAccess.synchronizationAritiesArePinned")
{
    // The proposal's stack shapes of wait and notify, written out by hand rather than read back from
    // AtomicSynchronizationTable: notify pops its count and pushes how many it woke; wait32 and wait64 pop
    // the expected value (i32 or i64) and an i64 timeout and push an i32 outcome. Each reads 4 or 8 bytes at
    // its address; the fence takes no address and has no row here.
    struct Arity
    {
        Opcode opcode;
        uint8_t widthBytes;
        std::vector<ValueKind> operands;
        ValueKind result;
    };
    auto const arities = std::to_array<Arity>({
        { .opcode = Opcode::MemoryAtomicNotify,
          .widthBytes = 4,
          .operands = { ValueKind::I32 },
          .result = ValueKind::I32 },
        { .opcode = Opcode::MemoryAtomicWait32,
          .widthBytes = 4,
          .operands = { ValueKind::I32, ValueKind::I64 },
          .result = ValueKind::I32 },
        { .opcode = Opcode::MemoryAtomicWait64,
          .widthBytes = 8,
          .operands = { ValueKind::I64, ValueKind::I64 },
          .result = ValueKind::I32 },
    });
    for (auto const& pinned: arities)
    {
        INFO(opcodeInfo(pinned.opcode).text);
        auto const operands = isoline::binary::atomicMemoryOperandsOf(pinned.opcode);
        REQUIRE(operands.has_value());
        CHECK(operands->widthBytes == pinned.widthBytes);
        REQUIRE(operands->operandCount == pinned.operands.size());
        CHECK(std::ranges::equal(std::span { operands->operands }.first(operands->operandCount),
                                 pinned.operands));
        CHECK(operands->result == pinned.result);
    }
    // The fence accesses no memory, so it has no memory operands at all.
    CHECK_FALSE(isoline::binary::atomicMemoryOperandsOf(Opcode::AtomicFence).has_value());
    // And every row of the table with an address is pinned above.
    for (auto const& row: AtomicSynchronizationTable)
    {
        INFO(opcodeInfo(row.opcode).text);
        CHECK(row.widthBytes.has_value()
              == (std::ranges::find(arities, row.opcode, &Arity::opcode) != arities.end()));
    }
}
