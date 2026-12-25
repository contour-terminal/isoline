// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <type_traits>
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
    CHECK_FALSE(meaningOf(Operation::F32Add).has_value());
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

namespace
{

using isoline::runtime::I32;
using isoline::runtime::I64;
namespace numerics = isoline::numerics;

/// What an integer operation computes on its operands: its result, at its width, or what it traps with.
struct Outcome
{
    BitVector result;
    std::optional<TrapCode> trap;

    bool operator==(Outcome const&) const = default;
};

/// The operands of an integer operation's check, as 64-bit registers.
using Operands = std::array<uint64_t, 4>;

/// The bits of @p box as @p Width bits.
template <typename Box>
constexpr BitVector bitsOf(Box box)
{
    return BitVector { .low = box.bits, .width = static_cast<uint8_t>(numerics::WidthOf<Box>) };
}

/// The register @p bits as the integer value type @p Box: its low bits.
template <typename Box>
constexpr Box boxOf(uint64_t bits)
{
    return Box { static_cast<numerics::BitsOf<Box>>(bits) };
}

/// The Outcome of a numerics:: kernel's result: a value, a bool (a comparison's i32), or an expected one.
template <typename Result>
constexpr Outcome outcomeOf(Result const& result)
{
    if constexpr (std::is_same_v<Result, bool>)
        return { .result = BitVector { .low = result ? 1U : 0U, .width = 32 }, .trap = std::nullopt };
    else if constexpr (requires { result.has_value(); })
    {
        if (!result.has_value())
            return { .result = {}, .trap = result.error().code };
        return { .result = bitsOf(*result), .trap = std::nullopt };
    }
    else
        return { .result = bitsOf(result), .trap = std::nullopt };
}

/// A unary numerics:: kernel over @p Box.
template <typename Box, auto Kernel>
constexpr Outcome unary(Operands const& operands)
{
    return outcomeOf(Kernel(boxOf<Box>(operands[0])));
}

/// A binary numerics:: kernel over @p Box.
template <typename Box, auto Kernel>
constexpr Outcome binary(Operands const& operands)
{
    return outcomeOf(Kernel(boxOf<Box>(operands[0]), boxOf<Box>(operands[1])));
}

/// A wide numerics:: kernel's two results as one 128-bit value, the second above the first.
constexpr Outcome wideOutcomeOf(numerics::Halves halves)
{
    return { .result = BitVector { .low = halves[0], .high = halves[1], .width = 128 },
             .trap = std::nullopt };
}

/// What a constant gives: its immediate.
template <typename Box>
constexpr Outcome constant(Operands const& operands)
{
    return outcomeOf(boxOf<Box>(operands[0]));
}

/// How a row's operands are given.
enum class Shape : uint8_t
{
    Immediate, ///< One immediate, the Value field, and no operand.
    Unary,     ///< One operand.
    Binary,    ///< Two operands.
    Wide,      ///< Four, two 128-bit values' halves.
};

/// One integer operation and the numerics:: kernel it is checked against.
struct IntegerRow
{
    Operation operation;
    Shape shape;
    uint8_t operandWidth; ///< Its operands' width: 32 or 64.
    Outcome (*expected)(Operands const&);
};

// clang-format off
constexpr auto IntegerRows = std::to_array<IntegerRow>({
    { Operation::I32Const, Shape::Immediate, 32, &constant<I32> },
    { Operation::I64Const, Shape::Immediate, 64, &constant<I64> },
    { Operation::I32Eqz, Shape::Unary, 32, &unary<I32, &numerics::eqz<I32>> },
    { Operation::I32Eq, Shape::Binary, 32, &binary<I32, &numerics::eq<I32>> },
    { Operation::I32Ne, Shape::Binary, 32, &binary<I32, &numerics::ne<I32>> },
    { Operation::I32LtS, Shape::Binary, 32, &binary<I32, &numerics::ltS<I32>> },
    { Operation::I32LtU, Shape::Binary, 32, &binary<I32, &numerics::ltU<I32>> },
    { Operation::I32GtS, Shape::Binary, 32, &binary<I32, &numerics::gtS<I32>> },
    { Operation::I32GtU, Shape::Binary, 32, &binary<I32, &numerics::gtU<I32>> },
    { Operation::I32LeS, Shape::Binary, 32, &binary<I32, &numerics::leS<I32>> },
    { Operation::I32LeU, Shape::Binary, 32, &binary<I32, &numerics::leU<I32>> },
    { Operation::I32GeS, Shape::Binary, 32, &binary<I32, &numerics::geS<I32>> },
    { Operation::I32GeU, Shape::Binary, 32, &binary<I32, &numerics::geU<I32>> },
    { Operation::I32Clz, Shape::Unary, 32, &unary<I32, &numerics::clz<I32>> },
    { Operation::I32Ctz, Shape::Unary, 32, &unary<I32, &numerics::ctz<I32>> },
    { Operation::I32Popcnt, Shape::Unary, 32, &unary<I32, &numerics::popcnt<I32>> },
    { Operation::I32Add, Shape::Binary, 32, &binary<I32, &numerics::add<I32>> },
    { Operation::I32Sub, Shape::Binary, 32, &binary<I32, &numerics::sub<I32>> },
    { Operation::I32Mul, Shape::Binary, 32, &binary<I32, &numerics::mul<I32>> },
    { Operation::I32DivS, Shape::Binary, 32, &binary<I32, &numerics::divS<I32>> },
    { Operation::I32DivU, Shape::Binary, 32, &binary<I32, &numerics::divU<I32>> },
    { Operation::I32RemS, Shape::Binary, 32, &binary<I32, &numerics::remS<I32>> },
    { Operation::I32RemU, Shape::Binary, 32, &binary<I32, &numerics::remU<I32>> },
    { Operation::I32And, Shape::Binary, 32, &binary<I32, &numerics::bitAnd<I32>> },
    { Operation::I32Or, Shape::Binary, 32, &binary<I32, &numerics::bitOr<I32>> },
    { Operation::I32Xor, Shape::Binary, 32, &binary<I32, &numerics::bitXor<I32>> },
    { Operation::I32Shl, Shape::Binary, 32, &binary<I32, &numerics::shl<I32>> },
    { Operation::I32ShrS, Shape::Binary, 32, &binary<I32, &numerics::shrS<I32>> },
    { Operation::I32ShrU, Shape::Binary, 32, &binary<I32, &numerics::shrU<I32>> },
    { Operation::I32Rotl, Shape::Binary, 32, &binary<I32, &numerics::rotl<I32>> },
    { Operation::I32Rotr, Shape::Binary, 32, &binary<I32, &numerics::rotr<I32>> },
    { Operation::I64Eqz, Shape::Unary, 64, &unary<I64, &numerics::eqz<I64>> },
    { Operation::I64Eq, Shape::Binary, 64, &binary<I64, &numerics::eq<I64>> },
    { Operation::I64Ne, Shape::Binary, 64, &binary<I64, &numerics::ne<I64>> },
    { Operation::I64LtS, Shape::Binary, 64, &binary<I64, &numerics::ltS<I64>> },
    { Operation::I64LtU, Shape::Binary, 64, &binary<I64, &numerics::ltU<I64>> },
    { Operation::I64GtS, Shape::Binary, 64, &binary<I64, &numerics::gtS<I64>> },
    { Operation::I64GtU, Shape::Binary, 64, &binary<I64, &numerics::gtU<I64>> },
    { Operation::I64LeS, Shape::Binary, 64, &binary<I64, &numerics::leS<I64>> },
    { Operation::I64LeU, Shape::Binary, 64, &binary<I64, &numerics::leU<I64>> },
    { Operation::I64GeS, Shape::Binary, 64, &binary<I64, &numerics::geS<I64>> },
    { Operation::I64GeU, Shape::Binary, 64, &binary<I64, &numerics::geU<I64>> },
    { Operation::I64Clz, Shape::Unary, 64, &unary<I64, &numerics::clz<I64>> },
    { Operation::I64Ctz, Shape::Unary, 64, &unary<I64, &numerics::ctz<I64>> },
    { Operation::I64Popcnt, Shape::Unary, 64, &unary<I64, &numerics::popcnt<I64>> },
    { Operation::I64Add, Shape::Binary, 64, &binary<I64, &numerics::add<I64>> },
    { Operation::I64Sub, Shape::Binary, 64, &binary<I64, &numerics::sub<I64>> },
    { Operation::I64Mul, Shape::Binary, 64, &binary<I64, &numerics::mul<I64>> },
    { Operation::I64DivS, Shape::Binary, 64, &binary<I64, &numerics::divS<I64>> },
    { Operation::I64DivU, Shape::Binary, 64, &binary<I64, &numerics::divU<I64>> },
    { Operation::I64RemS, Shape::Binary, 64, &binary<I64, &numerics::remS<I64>> },
    { Operation::I64RemU, Shape::Binary, 64, &binary<I64, &numerics::remU<I64>> },
    { Operation::I64And, Shape::Binary, 64, &binary<I64, &numerics::bitAnd<I64>> },
    { Operation::I64Or, Shape::Binary, 64, &binary<I64, &numerics::bitOr<I64>> },
    { Operation::I64Xor, Shape::Binary, 64, &binary<I64, &numerics::bitXor<I64>> },
    { Operation::I64Shl, Shape::Binary, 64, &binary<I64, &numerics::shl<I64>> },
    { Operation::I64ShrS, Shape::Binary, 64, &binary<I64, &numerics::shrS<I64>> },
    { Operation::I64ShrU, Shape::Binary, 64, &binary<I64, &numerics::shrU<I64>> },
    { Operation::I64Rotl, Shape::Binary, 64, &binary<I64, &numerics::rotl<I64>> },
    { Operation::I64Rotr, Shape::Binary, 64, &binary<I64, &numerics::rotr<I64>> },
    { Operation::I32WrapI64, Shape::Unary, 64, &unary<I64, &numerics::wrap> },
    { Operation::I64ExtendI32S, Shape::Unary, 32, &unary<I32, &numerics::extendS> },
    { Operation::I64ExtendI32U, Shape::Unary, 32, &unary<I32, &numerics::extendU> },
    { Operation::I32Extend8S, Shape::Unary, 32, &unary<I32, &numerics::extendSigned<I32, int8_t>> },
    { Operation::I32Extend16S, Shape::Unary, 32, &unary<I32, &numerics::extendSigned<I32, int16_t>> },
    { Operation::I64Extend8S, Shape::Unary, 64, &unary<I64, &numerics::extendSigned<I64, int8_t>> },
    { Operation::I64Extend16S, Shape::Unary, 64, &unary<I64, &numerics::extendSigned<I64, int16_t>> },
    { Operation::I64Extend32S, Shape::Unary, 64, &unary<I64, &numerics::extendSigned<I64, int32_t>> },
    { Operation::I64Add128, Shape::Wide, 64, [](Operands const& operands) {
        return wideOutcomeOf(numerics::add128({ operands[0], operands[1] }, { operands[2], operands[3] })); } },
    { Operation::I64Sub128, Shape::Wide, 64, [](Operands const& operands) {
        return wideOutcomeOf(numerics::sub128({ operands[0], operands[1] }, { operands[2], operands[3] })); } },
    { Operation::I64MulWideS, Shape::Binary, 64, [](Operands const& operands) {
        return wideOutcomeOf(numerics::mulWideS(operands[0], operands[1])); } },
    { Operation::I64MulWideU, Shape::Binary, 64, [](Operands const& operands) {
        return wideOutcomeOf(numerics::mulWideU(operands[0], operands[1])); } },
});
// clang-format on

/// The 64-bit edge set: 0, ±1, ±2, the extremes, the shift counts around 32 and 64, the powers of two
/// and their neighbours every fourth bit, and the 32-bit extremes as 64-bit values, 64 values.
std::vector<uint64_t> wideEdgeSet()
{
    auto values = std::vector<uint64_t> { 0,
                                          1,
                                          2,
                                          ~uint64_t { 0 },
                                          ~uint64_t { 1 },
                                          uint64_t { 1 } << 63U,
                                          (uint64_t { 1 } << 63U) - 1U,
                                          (uint64_t { 1 } << 63U) + 1U,
                                          31,
                                          32,
                                          33,
                                          63,
                                          64,
                                          65,
                                          0xFFFF'FFFF,
                                          0x8000'0000,
                                          0x7FFF'FFFF,
                                          0xFFFF'FFFF'8000'0000,
                                          0xFFFF'FFFF'0000'0000 };
    for (auto const shift: std::views::iota(1U, 16U))
        for (auto const value: { (uint64_t { 1 } << (shift * 4U)) - 1U,
                                 uint64_t { 1 } << (shift * 4U),
                                 (uint64_t { 1 } << (shift * 4U)) + 1U })
            if (std::ranges::find(values, value) == values.end())
                values.push_back(value);
    auto state = uint64_t { 536 };
    while (values.size() < 64)
        values.push_back(splitMix(state));
    values.resize(64);
    return values;
}

/// What @p row's meaning gives on @p variables: its result, or the trap whose condition holds first.
Outcome meaningOutcomeOf(OperationMeaning const& row, Variables const& variables)
{
    constexpr auto Holds = BitVector { .low = 1, .width = 1 };
    if (row.trapsWhen.has_value() && evaluate(row.nodes, *row.trapsWhen, variables) == Holds)
        return { .result = {}, .trap = row.trap };
    if (row.secondTrapsWhen.has_value() && evaluate(row.nodes, *row.secondTrapsWhen, variables) == Holds)
        return { .result = {}, .trap = row.secondTrap };
    return { .result = resultOf(row, variables), .trap = std::nullopt };
}

/// Whether @p operation is one of Wasm's i32 or i64 instructions: its text names the type, and its operands
/// are integers, or none (a constant).
constexpr bool isIntegerOperation(isoline::compiler::intermediate::OperationRow const& row)
{
    using isoline::compiler::intermediate::OperandSignature;
    auto const integerOperands =
        row.operands == OperandSignature::None || row.operands == OperandSignature::I32
        || row.operands == OperandSignature::I64 || row.operands == OperandSignature::I32I32
        || row.operands == OperandSignature::I64I64 || row.operands == OperandSignature::I64I64I64I64;
    return integerOperands && (row.text.starts_with("i32.") || row.text.starts_with("i64."));
}

} // namespace

TEST_CASE("OperationMeanings.everyIntegerOperationAgreesWithNumerics")
{
    auto const narrow = edgeSet();
    auto const wide = wideEdgeSet();
    REQUIRE(wide.size() == 64);
    for (auto const& row: IntegerRows)
    {
        auto const meaning = meaningOf(row.operation);
        CAPTURE(isoline::compiler::intermediate::nameOf(row.operation));
        REQUIRE(meaning.has_value());
        // An i32 operand's register holds junk above its low half, which the meaning must ignore.
        auto const valuesOf = [&](uint64_t junk) {
            auto values = std::vector<uint64_t> {};
            if (row.operandWidth == 32)
                for (auto const value: narrow)
                    values.push_back(junk | value);
            else
                values = wide;
            return values;
        };
        auto const lhsValues = valuesOf(0xDEAD'BEEF'0000'0000);
        auto const rhsValues = row.shape == Shape::Binary || row.shape == Shape::Wide
                                   ? valuesOf(0x1234'5678'0000'0000)
                                   : std::vector<uint64_t> { 0 };
        auto variables = Variables {};
        auto failures = 0U;
        for (auto const lhs: lhsValues)
        {
            for (auto const rhs: rhsValues)
            {
                // A wide operation's two values are built from the pair: (lhs, rhs) and (rhs, ~lhs).
                auto const operands =
                    row.shape == Shape::Wide ? Operands { lhs, rhs, rhs, ~lhs } : Operands { lhs, rhs, 0, 0 };
                if (row.shape == Shape::Immediate)
                    variables[operationVariableOf(ImmediateField::Value)] = word(lhs);
                else
                    for (auto const operand: std::views::iota(0U, 4U))
                        variables[operationVariableOf(operand)] = word(operands[operand]);
                auto const expected = row.expected(operands);
                auto const actual = meaningOutcomeOf(*meaning, variables);
                if (actual != expected && failures++ < 4)
                {
                    CAPTURE(lhs,
                            rhs,
                            actual.result.low,
                            actual.result.high,
                            expected.result.low,
                            expected.result.high);
                    CHECK(actual == expected);
                }
            }
        }
        CHECK(failures == 0);
    }
}

TEST_CASE("OperationMeanings.everyIntegerOperationHasAMeaning")
{
    auto integerOperations = 0U;
    for (auto const& row: isoline::compiler::intermediate::OperationTable)
    {
        if (!isIntegerOperation(row))
            continue;
        ++integerOperations;
        CAPTURE(row.text);
        CHECK(meaningOf(row.operation).has_value());
        CHECK(std::ranges::find(IntegerRows, row.operation, &IntegerRow::operation) != IntegerRows.end());
    }
    // The table above checks each of them, and nothing else.
    CHECK(integerOperations == IntegerRows.size());
}

TEST_CASE("OperationMeanings.checkMemoryContainedAgreesWithGuards")
{
    // Its trap condition is !guardMemoryAccess(I32, ...) on the edges of index, offset, span and bound (the
    // index's high half ignored, an end past 2^64 trapping), its result base + *guardMemoryAccess(...).
    using isoline::compiler::intermediate::guardMemoryAccess;
    using isoline::compiler::intermediate::Type;
    auto const row = meaningOf(Operation::CheckMemoryContained);
    REQUIRE(row.has_value());
    REQUIRE(row->trapsWhen.has_value());
    CHECK(row->trap == TrapCode::OutOfBoundsMemoryAccess);
    constexpr auto Base = uint64_t { 0x7000'0000'0000 };
    auto variables = Variables {};
    for (auto const bound:
         { uint64_t { 0 }, uint64_t { 4 }, uint64_t { 0x1'0000 }, uint64_t { 0xFFFF'FFFF } })
        for (auto const index: { uint64_t { 0 },
                                 bound - 1,
                                 bound,
                                 uint64_t { 0xFFFF'FFFF },
                                 uint64_t { 0xDEAD'BEEF'0000'0010 } })
            for (auto const offset: { uint64_t { 0 }, uint64_t { 16 }, uint64_t { 0xFFFF'FFFF'FFFF'FFF0 } })
                for (auto const span: { uint64_t { 1 }, uint64_t { 4 }, uint64_t { 16 } })
                {
                    variables[operationVariableOf(0)] = word(index);
                    variables[operationVariableOf(1)] = word(Base);
                    variables[operationVariableOf(2)] = word(bound);
                    variables[operationVariableOf(ImmediateField::Offset)] = word(offset);
                    variables[operationVariableOf(ImmediateField::Span)] = word(span);
                    auto const guarded = guardMemoryAccess(Type::I32, index, offset, span, bound);
                    CAPTURE(index, offset, span, bound);
                    CHECK(evaluate(row->nodes, *row->trapsWhen, variables)
                          == BitVector { .low = guarded.has_value() ? 0U : 1U, .width = 1 });
                    if (guarded.has_value())
                        CHECK(resultOf(*row, variables) == word(Base + *guarded));
                }
}

TEST_CASE("OperationMeanings.addressGuardsAgreeWithGuards")
{
    // The guards that compare nothing trap nowhere. clampAddress and unguardedAddress give base +
    // guardMemoryIndex()'s value (its index an I32's low 32 bits) wherever that has one; guardAddress and
    // inBoundsAddress their pointer + offset.
    auto variables = Variables {};
    constexpr auto Base = uint64_t { 0x7000'0000'0000 };
    for (auto const operation: { Operation::ClampAddress, Operation::UnguardedAddress })
    {
        auto const row = meaningOf(operation);
        REQUIRE(row.has_value());
        CHECK_FALSE(row->trapsWhen.has_value());
        for (auto const index:
             { uint64_t { 0 }, uint64_t { 0xFFFF'FFFE }, uint64_t { 0xDEAD'BEEF'0000'0010 } })
            for (auto const offset: { uint64_t { 0 }, uint64_t { 16 }, uint64_t { 0x7FFF'FFFF } })
            {
                variables[operationVariableOf(0)] = word(index);
                variables[operationVariableOf(1)] = word(Base);
                variables[operationVariableOf(ImmediateField::Offset)] = word(offset);
                auto const guarded = guardMemoryIndex(index, offset, 0xFFFF'FFFF);
                REQUIRE(guarded.has_value());
                CAPTURE(index, offset);
                CHECK(resultOf(*row, variables) == word(Base + *guarded));
            }
    }
    for (auto const operation: { Operation::GuardAddress, Operation::InBoundsAddress })
    {
        auto const row = meaningOf(operation);
        REQUIRE(row.has_value());
        CHECK_FALSE(row->trapsWhen.has_value());
        for (auto const pointer: { uint64_t { 0 }, Base, ~uint64_t { 0 } })
            for (auto const offset: { uint64_t { 0 }, uint64_t { 4 }, uint64_t { 0x7FFF'FFFF } })
            {
                variables[operationVariableOf(0)] = word(pointer);
                variables[operationVariableOf(ImmediateField::Offset)] = word(offset);
                CAPTURE(pointer, offset);
                CHECK(resultOf(*row, variables) == word(pointer + offset));
            }
    }
}
