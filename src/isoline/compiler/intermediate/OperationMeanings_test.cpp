// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <ranges>
#include <vector>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/OperationMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/numerics/Integer.hpp>
#include <isoline/numerics/SimdLanes.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::intermediate::guardMemoryIndex;
using isoline::compiler::intermediate::ImmediateField;
using isoline::compiler::intermediate::meaningOf;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::OperationMeaning;
using isoline::compiler::intermediate::operationVariableOf;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::evaluate;
using isoline::runtime::TrapCode;
using isoline::runtime::V128;

namespace
{

/// Enough variables for every operand and immediate an operation's meaning names.
using Variables = std::array<BitVector, 64>;

/// The 64-bit value @p bits as a variable.
constexpr BitVector word(uint64_t bits)
{
    return BitVector { .low = bits, .width = 64 };
}

/// What @p row computes on @p variables.
constexpr BitVector resultOf(OperationMeaning const& row, Variables const& variables)
{
    return evaluate(row.nodes, row.result, variables);
}

/// The 32-bit edge set: 0, 1, -1, INT32_MIN, INT32_MAX, and the powers of two and their neighbours, 64
/// values.
std::vector<uint32_t> edgeSet()
{
    auto values = std::vector<uint32_t> { 0, 1, 0xFFFF'FFFF, 0x8000'0000, 0x7FFF'FFFF };
    for (auto const shift: std::views::iota(1U, 32U))
        for (auto const value: { (1U << shift) - 1U, 1U << shift, (1U << shift) + 1U })
            if (std::ranges::find(values, value) == values.end())
                values.push_back(value);
    values.resize(64);
    return values;
}

/// A deterministic sequence of 64-bit values (SplitMix64).
constexpr uint64_t splitMix(uint64_t& state)
{
    state += 0x9E37'79B9'7F4A'7C15;
    auto mixed = state;
    mixed = (mixed ^ (mixed >> 30U)) * 0xBF58'476D'1CE4'E5B9;
    mixed = (mixed ^ (mixed >> 27U)) * 0x94D0'49BB'1331'11EB;
    return mixed ^ (mixed >> 31U);
}

} // namespace

TEST_CASE("OperationMeanings.i32AddAgreesWithNumerics")
{
    auto const row = meaningOf(Operation::I32Add);
    REQUIRE(row.has_value());
    CHECK_FALSE(row->trapsWhen.has_value());
    auto const values = edgeSet();
    REQUIRE(values.size() == 64);
    auto variables = Variables {};
    for (auto const lhs: values)
    {
        for (auto const rhs: values)
        {
            // The registers' high halves hold junk the meaning ignores, as an I32 operand's does.
            variables[operationVariableOf(0)] = word(0xDEAD'BEEF'0000'0000 | lhs);
            variables[operationVariableOf(1)] = word(0x1234'5678'0000'0000 | rhs);
            auto const expected =
                isoline::numerics::add(isoline::runtime::I32 { lhs }, isoline::runtime::I32 { rhs });
            auto const actual = resultOf(*row, variables);
            CHECK(actual == BitVector { .low = expected.bits, .width = 32 });
        }
    }
}

TEST_CASE("OperationMeanings.i8x16NeAgreesWithLanes")
{
    auto const row = meaningOf(Operation::I8x16Ne);
    REQUIRE(row.has_value());
    CHECK_FALSE(row->trapsWhen.has_value());
    auto state = uint64_t { 528 };
    auto variables = Variables {};
    for (auto const vector: std::views::iota(0U, 32U))
    {
        auto const lhs = V128 { .lanes = { splitMix(state), splitMix(state) } };
        // Half the vectors differ from their pair in a few bytes only, so that both lane results occur.
        auto const mask = V128 { .lanes = { splitMix(state), splitMix(state) } };
        auto const rhs = vector % 2 == 0
                             ? V128 { .lanes = { splitMix(state), splitMix(state) } }
                             : V128 { .lanes = { lhs.lanes[0] ^ (mask.lanes[0] & 0x00FF'0000'FF00'00FF),
                                                 lhs.lanes[1] ^ (mask.lanes[1] & 0xFF00'00FF'0000'FF00) } };
        variables[operationVariableOf(0)] =
            BitVector { .low = lhs.lanes[0], .high = lhs.lanes[1], .width = 128 };
        variables[operationVariableOf(1)] =
            BitVector { .low = rhs.lanes[0], .high = rhs.lanes[1], .width = 128 };
        auto const expected = isoline::numerics::mapLanes<
            uint8_t,
            &isoline::numerics::laneCompare<uint8_t, std::not_equal_to<>, isoline::binary::Extension::Zero>>(
            lhs, rhs);
        CHECK(resultOf(*row, variables)
              == BitVector { .low = expected.lanes[0], .high = expected.lanes[1], .width = 128 });
    }
}

TEST_CASE("OperationMeanings.checkMemoryIndexAgreesWithGuards")
{
    auto const row = meaningOf(Operation::CheckMemoryIndex);
    REQUIRE(row.has_value());
    REQUIRE(row->trapsWhen.has_value());
    CHECK(row->trap == TrapCode::OutOfBoundsMemoryAccess);
    constexpr auto Bounds = std::to_array<uint64_t>({ 0, 1, 0x1'0000, 0xFFFF'FFFF, 0x1'0000'0000 });
    constexpr auto Offsets = std::to_array<uint64_t>({ 0, 16, 0x7FFF'FFFF, 0xFFFF'FFFF });
    constexpr auto Bases = std::to_array<uint64_t>({ 0, 0x7000'0000'0000 });
    auto variables = Variables {};
    for (auto const bound: Bounds)
    {
        // The index's edges around the bound, and its register's high half set, which the guard ignores.
        auto const indices = std::to_array<uint64_t>({ 0,
                                                       1,
                                                       bound - 1,
                                                       bound,
                                                       bound + 1,
                                                       0xFFFF'FFFF,
                                                       0xDEAD'BEEF'0000'0010,
                                                       0xFFFF'FFFF'0000'0000 | (bound - 1) });
        for (auto const index: indices)
        {
            for (auto const offset: Offsets)
            {
                for (auto const base: Bases)
                {
                    variables[operationVariableOf(0)] = word(index);
                    variables[operationVariableOf(1)] = word(base);
                    variables[operationVariableOf(2)] = word(bound);
                    variables[operationVariableOf(ImmediateField::Offset)] = word(offset);
                    auto const guarded = guardMemoryIndex(index, offset, bound);
                    auto const traps = evaluate(row->nodes, *row->trapsWhen, variables);
                    CAPTURE(index, offset, bound, base);
                    CHECK(traps == BitVector { .low = guarded.has_value() ? 0U : 1U, .width = 1 });
                    if (guarded.has_value())
                        CHECK(resultOf(*row, variables) == word(base + *guarded));
                }
            }
        }
    }
}

TEST_CASE("OperationMeanings.operationWithoutARowHasNone")
{
    CHECK_FALSE(meaningOf(Operation::I32Sub).has_value());
    CHECK_FALSE(meaningOf(Operation::Removed).has_value());
}

TEST_CASE("OperationMeanings.evaluateAtBuildTime")
{
    static constexpr auto Row = *meaningOf(Operation::I32Add);
    static constexpr auto Operands = [] {
        auto variables = Variables {};
        variables[0] = word(0xFFFF'FFFF);
        variables[1] = word(2);
        return variables;
    }();
    static_assert(evaluate(Row.nodes, Row.result, Operands) == BitVector { .low = 1, .width = 32 });
    CHECK(resultOf(Row, Operands) == BitVector { .low = 1, .width = 32 });
}
