// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/testing/SmtLib.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/numerics/Integer.hpp>
#include <isoline/numerics/SimdLanes.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/RefSlot.hpp>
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
    return evaluate(row.nodes, *row.result, variables);
}

/// Whether the SMT-LIB text @p text reads the variable @p index: its name whole, not the prefix of another's
/// (v1 of v10).
[[nodiscard]] bool readsVariable(std::string_view text, uint16_t index)
{
    auto const name = std::format(" v{}", index);
    for (auto at = text.find(name); at != std::string_view::npos; at = text.find(name, at + 1))
        if (auto const end = at + name.size(); end == text.size() || text[end] < '0' || text[end] > '9')
            return true;
    return false;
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
    // A relaxed operation's meanings are its choices' (RelaxedOperationMeaningTable), no row of its own;
    // every other operation has one since the exceptions' (#541's L6).
    CHECK_FALSE(meaningOf(Operation::F32x4RelaxedMadd).has_value());
    CHECK(meaningOf(Operation::Throw).has_value());
}

TEST_CASE("OperationMeanings.relaxedRowsAreKeptApart")
{
    // ISOLINE_RELAXED_OPERATION_MEANING (#528's E11) rows go to RelaxedOperationMeaningTable, one per
    // (operation, choice), never to OperationMeaningTable: a production operation's meaning is a target's
    // choice's (#537), as is a relaxed float operation's (#538). The operator's deterministic operation has
    // an ordinary meaning, the text's profile, and no relaxed row.
    using isoline::compiler::intermediate::relaxedMeaningOf;
    using isoline::compiler::intermediate::RelaxedOperationMeaningTable;
    STATIC_REQUIRE_FALSE(RelaxedOperationMeaningTable.empty());
    STATIC_REQUIRE(relaxedMeaningOf(Operation::I8x16RelaxedSwizzleProduction, 1).has_value());
    STATIC_REQUIRE_FALSE(relaxedMeaningOf(Operation::I8x16RelaxedSwizzle, 0).has_value());
    CHECK_FALSE(meaningOf(Operation::I8x16RelaxedSwizzleProduction).has_value());
    CHECK(meaningOf(Operation::I8x16RelaxedSwizzle).has_value());
    for (auto const& row: RelaxedOperationMeaningTable)
    {
        CHECK_FALSE(meaningOf(row.meaning.operation).has_value());
        CHECK(relaxedMeaningOf(row.meaning.operation, row.choice).has_value());
    }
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
    static_assert(evaluate(Row.nodes, *Row.result, Operands) == BitVector { .low = 1, .width = 32 });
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

namespace
{

using isoline::compiler::intermediate::OperationContext;
using isoline::compiler::intermediate::operationTypeVariableOf;
using isoline::compiler::intermediate::TrapCodeSource;
using isoline::compiler::intermediate::Type;

static_assert(isoline::compiler::intermediate::operationVariableOf(OperationContext::ExecutionState)
                  < std::tuple_size_v<Variables>,
              "the tests' variables hold every variable a meaning names");

/// A type as its variable holds it: its enumerator.
constexpr BitVector typeWord(Type type)
{
    return BitVector { .low = std::to_underlying(type), .width = 8 };
}

/// Bytes of memory a meaning's Load nodes read, from address 0.
class Memory
{
  public:
    /// Writes the @p bytes low bytes of @p value at @p address, little-endian.
    void write(uint64_t address, uint64_t value, std::size_t bytes = sizeof(uint64_t))
    {
        REQUIRE(address + bytes <= _bytes.size());
        for (auto const byte: std::views::iota(std::size_t { 0 }, bytes))
            _bytes[address + byte] = static_cast<uint8_t>(value >> (8U * byte));
    }

    [[nodiscard]] std::span<uint8_t const> bytes() const noexcept { return _bytes; }

  private:
    std::vector<uint8_t> _bytes = std::vector<uint8_t>(16'384);
};

/// Whether @p row's trap condition holds on @p variables and @p memory.
bool trapsOn(OperationMeaning const& row, Variables const& variables, Memory const& memory)
{
    REQUIRE(row.trapsWhen.has_value());
    return evaluate(row.nodes, *row.trapsWhen, variables, memory.bytes())
           == BitVector { .low = 1, .width = 1 };
}

/// What @p row computes on @p variables and @p memory.
BitVector resultOn(OperationMeaning const& row, Variables const& variables, Memory const& memory)
{
    REQUIRE(row.result.has_value());
    return evaluate(row.nodes, *row.result, variables, memory.bytes());
}

} // namespace

TEST_CASE("OperationMeanings.checkMemoryAgreesWithGuards")
{
    // Its index is the operand's type's (guardedIndexOf()): an I32's low 32 bits, an I64's 64. Its trap
    // condition is !guardMemoryAccess(type, ...) on the edges of index, offset, span and bound (an end past
    // 2^64 trapping), its result base + *guardMemoryAccess(...).
    using isoline::compiler::intermediate::guardMemoryAccess;
    auto const row = meaningOf(Operation::CheckMemory);
    REQUIRE(row.has_value());
    REQUIRE(row->trapsWhen.has_value());
    CHECK(row->trap == TrapCode::OutOfBoundsMemoryAccess);
    CHECK(row->trapSource == TrapCodeSource::Row);
    constexpr auto Base = uint64_t { 0x7000'0000'0000 };
    auto variables = Variables {};
    auto const memory = Memory {};
    for (auto const type: { Type::I32, Type::I64 })
        for (auto const bound: { uint64_t { 0 },
                                 uint64_t { 4 },
                                 uint64_t { 0x1'0000 },
                                 uint64_t { 0xFFFF'FFFF },
                                 uint64_t { 0x1'0000'0010 },
                                 ~uint64_t { 0 } })
            for (auto const index: { uint64_t { 0 },
                                     bound - 1,
                                     bound,
                                     uint64_t { 0xFFFF'FFFF },
                                     uint64_t { 0x1'0000'0000 },
                                     uint64_t { 0xDEAD'BEEF'0000'0010 },
                                     ~uint64_t { 0 } })
                for (auto const offset: { uint64_t { 0 },
                                          uint64_t { 16 },
                                          uint64_t { 0xFFFF'FFFF },
                                          uint64_t { 0xFFFF'FFFF'FFFF'FFF0 } })
                    for (auto const span: { uint64_t { 1 }, uint64_t { 4 }, uint64_t { 16 } })
                    {
                        variables[operationVariableOf(0)] = word(index);
                        variables[operationTypeVariableOf(0)] = typeWord(type);
                        variables[operationVariableOf(1)] = word(Base);
                        variables[operationVariableOf(2)] = word(bound);
                        variables[operationVariableOf(ImmediateField::Offset)] = word(offset);
                        variables[operationVariableOf(ImmediateField::Span)] = word(span);
                        auto const guarded = guardMemoryAccess(type, index, offset, span, bound);
                        CAPTURE(std::to_underlying(type), index, offset, span, bound);
                        CHECK(trapsOn(*row, variables, memory) == !guarded.has_value());
                        if (guarded.has_value())
                            CHECK(resultOn(*row, variables, memory) == word(Base + *guarded));
                    }
}

TEST_CASE("OperationMeanings.checkTableAgreesWithGuards")
{
    // The table's view is table 0's straight from the instance context, any other's through the context's
    // tables; its size and data are the view's. The trap condition is !guardTableIndex(type, index, size),
    // with the code its `trap` immediate names; the result is the slot, data + *guardTableIndex(...) slots.
    using isoline::compiler::InstanceContextField;
    using isoline::compiler::layoutOf;
    using isoline::compiler::TableViewField;
    using isoline::compiler::intermediate::guardTableIndex;
    auto const row = meaningOf(Operation::CheckTable);
    REQUIRE(row.has_value());
    REQUIRE(row->trapsWhen.has_value());
    CHECK(row->trapSource == TrapCodeSource::TrapImmediate);
    constexpr auto Context = uint64_t { 0 };
    constexpr auto Tables = uint64_t { 8'192 };
    constexpr auto Data = uint64_t { 0x7000'0000'0000 };
    constexpr auto Table = uint64_t { 3 };
    // Table 0's view and table 3's, each at a place of its own, their data apart.
    constexpr auto ViewOf = std::to_array<uint64_t>({ 8'448, 0, 0, 8'704 });
    REQUIRE(layoutOf(InstanceContextField::Table0).offset + sizeof(uint64_t) <= Tables);
    REQUIRE(layoutOf(InstanceContextField::Tables).offset + sizeof(uint64_t) <= Tables);
    auto memory = Memory {};
    memory.write(Context + layoutOf(InstanceContextField::Table0).offset, ViewOf[0]);
    memory.write(Context + layoutOf(InstanceContextField::Tables).offset, Tables);
    memory.write(Tables + (Table * sizeof(void*)), ViewOf[Table]);
    auto variables = Variables {};
    variables[operationVariableOf(OperationContext::InstanceContext)] = word(Context);
    for (auto const table: { uint64_t { 0 }, Table })
        for (auto const type: { Type::I32, Type::I64 })
            for (auto const size:
                 { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 0xFFFF'FFFF }, uint64_t { 0x1'0000'0001 } })
            {
                auto const data = Data + (table << 32U);
                memory.write(ViewOf[table] + layoutOf(TableViewField::Data).offset, data);
                memory.write(ViewOf[table] + layoutOf(TableViewField::Size).offset, size);
                for (auto const index: { uint64_t { 0 },
                                         size - 1,
                                         size,
                                         uint64_t { 0x1'0000'0000 },
                                         uint64_t { 0xDEAD'BEEF'0000'0000 },
                                         ~uint64_t { 0 } })
                {
                    variables[operationVariableOf(0)] = word(index);
                    variables[operationTypeVariableOf(0)] = typeWord(type);
                    variables[operationVariableOf(ImmediateField::Table)] = word(table);
                    auto const guarded = guardTableIndex(type, index, size);
                    CAPTURE(table, std::to_underlying(type), size, index);
                    CHECK(trapsOn(*row, variables, memory) == !guarded.has_value());
                    if (guarded.has_value())
                        CHECK(resultOn(*row, variables, memory)
                              == word(data + (*guarded * isoline::compiler::RefSlotBytes)));
                }
            }
}

TEST_CASE("OperationMeanings.loadTableRowReadsTheSlotsRow")
{
    // The row a table slot holds, at its `row_offset`; a null one traps with the code its `trap` immediate
    // names. The index only names the trap's subject.
    auto const row = meaningOf(Operation::LoadTableRow);
    REQUIRE(row.has_value());
    REQUIRE(row->trapsWhen.has_value());
    CHECK(row->trapSource == TrapCodeSource::TrapImmediate);
    constexpr auto Slot = uint64_t { 4'096 };
    constexpr auto RowOffset = isoline::runtime::RefSlot::layout().rowOffset;
    auto memory = Memory {};
    auto variables = Variables {};
    variables[operationVariableOf(0)] = word(Slot);
    variables[operationVariableOf(1)] = word(0xDEAD'BEEF'0000'0007);
    variables[operationVariableOf(ImmediateField::RowOffset)] = word(RowOffset);
    for (auto const stored:
         { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 0x7000'0000'1000 }, ~uint64_t { 0 } })
    {
        memory.write(Slot + RowOffset, stored);
        CAPTURE(stored);
        CHECK(trapsOn(*row, variables, memory) == (stored == 0));
        if (stored != 0)
            CHECK(resultOn(*row, variables, memory) == word(stored));
    }
}

TEST_CASE("OperationMeanings.checkFunctionReferenceAgreesWithGuards")
{
    // A null reference traps, with the code its `trap` immediate names; any other gives its function's
    // dispatch row, the store's rows (the execution state's) + guardFunctionAddress()'s address rows, which a
    // reference the store issued always has.
    using isoline::compiler::ExecutionStateField;
    using isoline::compiler::layoutOf;
    using isoline::compiler::intermediate::guardFunctionAddress;
    using isoline::runtime::Ref;
    using isoline::runtime::RefKind;
    auto const row = meaningOf(Operation::CheckFunctionReference);
    REQUIRE(row.has_value());
    REQUIRE(row->trapsWhen.has_value());
    CHECK(row->trapSource == TrapCodeSource::TrapImmediate);
    constexpr auto State = uint64_t { 0 };
    constexpr auto Rows = uint64_t { 0x7000'0000'0000 };
    constexpr auto Capacity = uint64_t { 1 } << 32U;
    auto memory = Memory {};
    memory.write(State + layoutOf(ExecutionStateField::DispatchRows).offset, Rows);
    auto variables = Variables {};
    variables[operationVariableOf(OperationContext::ExecutionState)] = word(State);
    for (auto const kind: { RefKind::Null, RefKind::Func })
        for (auto const address:
             { uint32_t { 0 }, uint32_t { 1 }, uint32_t { 0x8000 }, uint32_t { 0xFFFF'FFFF } })
        {
            auto const reference =
                isoline::runtime::wordOf(Ref { .kind = kind, .heap = {}, .address = address });
            variables[operationVariableOf(0)] = word(reference);
            CAPTURE(std::to_underlying(kind), address);
            CHECK(trapsOn(*row, variables, memory) == (kind == RefKind::Null));
            if (kind == RefKind::Null)
                continue;
            auto const guarded = guardFunctionAddress(reference, Capacity);
            REQUIRE(guarded.has_value());
            CHECK(resultOn(*row, variables, memory)
                  == word(Rows + (*guarded * sizeof(isoline::runtime::FunctionDispatch))));
        }
}

TEST_CASE("OperationMeanings.checkArrayIndexAgreesWithTheArrayLength")
{
    // The I32 index against the length the array's header holds (garbagecollection::ArrayLengthOffset past
    // the array's heap offset, the Ref word's address, from the heap base), unsigned; past it, the code its
    // `trap` immediate names. The result is base + index × size.
    using isoline::garbagecollection::ArrayLengthOffset;
    using isoline::runtime::Ref;
    using isoline::runtime::RefKind;
    auto const row = meaningOf(Operation::CheckArrayIndex);
    REQUIRE(row.has_value());
    REQUIRE(row->trapsWhen.has_value());
    CHECK(row->trapSource == TrapCodeSource::TrapImmediate);
    constexpr auto HeapBase = uint64_t { 1'024 };
    constexpr auto ArrayOffset = uint32_t { 256 };
    auto memory = Memory {};
    auto variables = Variables {};
    variables[operationVariableOf(0)] = word(HeapBase);
    variables[operationVariableOf(1)] =
        word(isoline::runtime::wordOf(Ref { .kind = RefKind::Array, .heap = {}, .address = ArrayOffset }));
    for (auto const length: { uint32_t { 0 }, uint32_t { 1 }, uint32_t { 5 }, uint32_t { 0xFFFF'FFFF } })
    {
        memory.write(HeapBase + ArrayOffset + ArrayLengthOffset, length, sizeof(length));
        for (auto const index: { uint64_t { 0 },
                                 uint64_t { length } - 1,
                                 uint64_t { length },
                                 uint64_t { length } + 1,
                                 uint64_t { 0xDEAD'BEEF'0000'0000 } | (uint64_t { length } - 1) })
            for (auto const size: { uint64_t { 1 }, uint64_t { 8 }, uint64_t { 16 } })
            {
                variables[operationVariableOf(2)] = word(index);
                variables[operationVariableOf(ImmediateField::Size)] = word(size);
                auto const narrow = static_cast<uint32_t>(index);
                CAPTURE(length, index, size);
                CHECK(trapsOn(*row, variables, memory) == (narrow >= length));
                if (narrow < length)
                    CHECK(resultOn(*row, variables, memory) == word(HeapBase + (uint64_t { narrow } * size)));
            }
    }
}

TEST_CASE("OperationMeanings.checkAlignmentTrapsWhereTheAddressIsNotAligned")
{
    // It has no result, and traps UnalignedAtomic unless index + offset is a multiple of the span (an I32
    // index's high half deciding nothing, as no bit above the span's does).
    auto const row = meaningOf(Operation::CheckAlignment);
    REQUIRE(row.has_value());
    CHECK_FALSE(row->result.has_value());
    REQUIRE(row->trapsWhen.has_value());
    CHECK(row->trap == TrapCode::UnalignedAtomic);
    CHECK(row->trapSource == TrapCodeSource::Row);
    auto const memory = Memory {};
    auto variables = Variables {};
    for (auto const span: { uint64_t { 1 }, uint64_t { 2 }, uint64_t { 4 }, uint64_t { 8 } })
        for (auto const index: { uint64_t { 0 },
                                 uint64_t { 1 },
                                 uint64_t { 6 },
                                 uint64_t { 0xFFFF'FFFF },
                                 uint64_t { 0xDEAD'BEEF'0000'0008 },
                                 ~uint64_t { 0 } })
            for (auto const offset:
                 { uint64_t { 0 }, uint64_t { 2 }, uint64_t { 4 }, uint64_t { 0xFFFF'FFFF } })
            {
                variables[operationVariableOf(0)] = word(index);
                variables[operationVariableOf(ImmediateField::Offset)] = word(offset);
                variables[operationVariableOf(ImmediateField::Span)] = word(span);
                CAPTURE(span, index, offset);
                CHECK(trapsOn(*row, variables, memory) == ((index + offset) % span != 0));
            }
}

TEST_CASE("OperationMeanings.selectChoosesByItsCondition")
{
    // select(a, b, c) is a where c's low 32 bits are not zero, else b: the operands' bits whole, at 128 bits,
    // so that one meaning serves every type.
    auto const row = meaningOf(Operation::Select);
    REQUIRE(row.has_value());
    CHECK_FALSE(row->trapsWhen.has_value());
    auto const memory = Memory {};
    auto variables = Variables {};
    constexpr auto A =
        BitVector { .low = 0x0123'4567'89AB'CDEF, .high = 0xFEDC'BA98'7654'3210, .width = 128 };
    constexpr auto B =
        BitVector { .low = 0x1111'2222'3333'4444, .high = 0x5555'6666'7777'8888, .width = 128 };
    variables[operationVariableOf(0)] = A;
    variables[operationVariableOf(1)] = B;
    for (auto const condition:
         { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 0x8000'0000 }, uint64_t { 0xDEAD'BEEF'0000'0000 } })
    {
        variables[operationVariableOf(2)] = word(condition);
        CAPTURE(condition);
        CHECK(resultOn(*row, variables, memory) == (static_cast<uint32_t>(condition) != 0 ? A : B));
    }
}

TEST_CASE("OperationMeanings.everyGuardHasAMeaning")
{
    // Every operation of GuardTable, and checkAlignment, the first check of an atomic access.
    for (auto const& guard: isoline::compiler::intermediate::GuardTable)
    {
        CAPTURE(isoline::compiler::intermediate::nameOf(guard.operation));
        CHECK(meaningOf(guard.operation).has_value());
    }
    CHECK(meaningOf(Operation::CheckAlignment).has_value());
}

TEST_CASE("OperationMeanings.guardsStateTheirClamp")
{
    // A guard's meaning states where its lowering selects under SpectreGuard::Enabled: checkMemory,
    // checkMemoryIndex, checkTable and checkArrayIndex exactly where they trap; guardAddress and
    // checkFunctionReference on conditions of their own; a guard whose pointer needs no select, and every
    // operation that is no guard, nowhere.
    using isoline::compiler::intermediate::ClampRule;
    using isoline::compiler::intermediate::guardRowOf;
    using isoline::compiler::intermediate::needsNoSelect;
    using isoline::compiler::intermediate::OperationMeaningTable;
    constexpr auto OnTrap = std::to_array({ Operation::CheckMemory,
                                            Operation::CheckMemoryIndex,
                                            Operation::CheckTable,
                                            Operation::CheckArrayIndex });
    constexpr auto OwnCondition =
        std::to_array({ Operation::GuardAddress, Operation::CheckFunctionReference });
    for (auto const& row: OperationMeaningTable)
    {
        CAPTURE(isoline::compiler::intermediate::nameOf(row.operation));
        auto const guard = guardRowOf(row.operation);
        if (std::ranges::contains(OnTrap, row.operation))
        {
            CHECK(row.clamp == ClampRule::OnTrapCondition);
            CHECK(row.trapsWhen.has_value());
        }
        else if (std::ranges::contains(OwnCondition, row.operation))
            CHECK(row.clamp == ClampRule::OwnCondition);
        else
            CHECK(row.clamp == ClampRule::None);
        if (guard && needsNoSelect(*guard))
            CHECK(row.clamp == ClampRule::None);
        if (!guard)
            CHECK(row.clamp == ClampRule::None);
    }
}

TEST_CASE("OperationMeanings.everyClampStatesWhatItGives")
{
    // A clamp is part of its guard's meaning (#536): every guard that clamps states its clamped result, at
    // its result's width, and one that clamps on a condition of its own states that condition, 1 bit; no
    // other operation states either.
    using isoline::compiler::intermediate::ClampRule;
    for (auto const& meaning: isoline::compiler::intermediate::OperationMeaningTable)
    {
        CAPTURE(isoline::compiler::intermediate::nameOf(meaning.operation));
        CHECK(meaning.clampedResult.has_value() == (meaning.clamp != ClampRule::None));
        CHECK(meaning.clampWhen.has_value() == (meaning.clamp == ClampRule::OwnCondition));
        if (meaning.clampedResult)
            CHECK(meaning.nodes[*meaning.clampedResult].width == meaning.nodes[*meaning.result].width);
        if (meaning.clampWhen)
            CHECK(meaning.nodes[*meaning.clampWhen].width == 1);
    }
}

TEST_CASE("OperationMeanings.resultVariableIsNoOtherVariable")
{
    // The variable a NanRule::AnyNan row's accepts reads (a lowering's result) is none that a meaning reads
    // for anything else: no operand, immediate, operand type or context. One shared variable would equate a
    // lowering's result with, say, the memory's minimum in every query that names both.
    using isoline::compiler::intermediate::OperationContext;
    using isoline::compiler::intermediate::OperationOperandVariables;
    using isoline::compiler::intermediate::operationResultVariable;
    using isoline::compiler::intermediate::operationTypeVariableOf;
    auto others = std::vector<uint16_t> {};
    for (auto const operand: std::views::iota(0U, unsigned { OperationOperandVariables }))
    {
        others.push_back(operationVariableOf(operand));
        others.push_back(operationTypeVariableOf(operand));
    }
    for (auto const field:
         std::views::iota(0U, unsigned { isoline::compiler::intermediate::OperationImmediateVariables }))
        others.push_back(operationVariableOf(static_cast<ImmediateField>(field)));
    for (auto const context: { OperationContext::InstanceContext,
                               OperationContext::ExecutionState,
                               OperationContext::MemoryMinimum,
                               OperationContext::TypeKind,
                               OperationContext::TypeDepth,
                               OperationContext::FrameAccounting,
                               OperationContext::ReleaseIntoTailCall,
                               OperationContext::SwitchTargets })
        others.push_back(operationVariableOf(context));
    for (auto const other: others)
        CHECK(other != operationResultVariable());
    CHECK(operationResultVariable() < std::tuple_size_v<Variables>);
}

TEST_CASE("OperationMeanings.copyArrayInlineCallsOverEveryOperand")
{
    // Two lowerings of array.copy's inline path that differ only in their count (or their source offset,
    // their base, their element type) pass the stub other bytes: the meaning's call reads each, so the two
    // are other terms, never one.
    using isoline::compiler::machine::testing::smtLibOf;
    auto const meaning = meaningOf(Operation::CopyArrayInline);
    REQUIRE(meaning.has_value());
    REQUIRE(meaning->call.has_value());
    auto const call = smtLibOf(meaning->nodes, *meaning->call);
    for (auto const operand: std::views::iota(0U, 6U))
    {
        INFO(operand);
        CHECK(readsVariable(call, operationVariableOf(operand)));
    }
    CHECK(readsVariable(call, operationVariableOf(ImmediateField::TypeIndex)));
    REQUIRE(meaning->contract.has_value());
    CHECK(meaning->contract->operands == isoline::compiler::intermediate::CallOperands::Stated);
}

TEST_CASE("OperationMeanings.variadicStubCallsSayTheyOmitOperands")
{
    // A variadic operation's values cross the host scratch and no fixed variable names them: its contract
    // says so, and only such an operation's may.
    using isoline::compiler::intermediate::CallOperands;
    for (auto const operation: { Operation::AllocateStruct, Operation::AllocateArray, Operation::BulkArray })
    {
        INFO(isoline::compiler::intermediate::nameOf(operation));
        auto const meaning = meaningOf(operation);
        REQUIRE(meaning.has_value());
        REQUIRE(meaning->contract.has_value());
        CHECK(meaning->contract->operands == CallOperands::Omitted);
    }
}

TEST_CASE("OperationMeanings.stubCallsStateTheirContracts")
{
    // Every operation whose effect is a call and that has a meaning states it by its contract (#541's E19):
    // its result, or where it has none its meaning's root, is the uninterpreted call of its contract's
    // callee, and it states no trap condition and no write of its own, which its contract's effects state.
    // The stub-call rows' contracts name the stubs their selection rows call, and collect exactly where that
    // stub records its exit frame (an allocation's); a call's callee its operands name (#541's L4). A tail
    // call's effect is a terminator's (Effect::Control), but it leaves by a call of its callee: it states
    // that call by its contract too (#541's L5), and so does a throw, which leaves by its stub's (#541's L6).
    using isoline::compiler::RuntimeStub;
    using isoline::compiler::intermediate::ContractEffect;
    using isoline::compiler::intermediate::Effect;
    using isoline::compiler::intermediate::effectOf;
    using isoline::compiler::machine::MeaningOp;
    constexpr auto TailCalls = std::to_array({ Operation::ReturnCall,
                                               Operation::ReturnCallImport,
                                               Operation::ReturnCallIndirect,
                                               Operation::ReturnCallReference,
                                               Operation::Throw,
                                               Operation::ThrowReference });
    auto contracted = std::vector<Operation> {};
    for (auto const& row: isoline::compiler::intermediate::OperationMeaningTable)
    {
        if (effectOf(row.operation) != Effect::Call && !std::ranges::contains(TailCalls, row.operation))
        {
            CHECK_FALSE(row.contract.has_value());
            continue;
        }
        INFO(isoline::compiler::intermediate::nameOf(row.operation));
        REQUIRE(row.contract.has_value());
        contracted.push_back(row.operation);
        CHECK_FALSE(row.trapsWhen.has_value());
        CHECK(row.effects.empty());
        REQUIRE(row.call.has_value());
        if (row.result.has_value())
            CHECK(*row.call == *row.result);
        else
            // Its meaning's root: no node reads it.
            CHECK_FALSE(
                std::ranges::any_of(row.nodes, [&](isoline::compiler::machine::MeaningNode const& node) {
                    auto const children = isoline::compiler::machine::operandsOf(node);
                    return std::ranges::contains(
                        std::span(children).first(isoline::compiler::machine::operandCountOf(node)),
                        *row.call);
                }));
        auto const& call = row.nodes[*row.call];
        CHECK(call.op == MeaningOp::Call);
        CHECK(isoline::compiler::machine::calleeOf(call.literal)
              == isoline::compiler::intermediate::calleeLiteralOf(*row.contract));
        // A call of a callee its operands name may do anything a call may (callsStateTheirCallee).
        if (row.contract->calleeKind != isoline::compiler::intermediate::CalleeKind::Stub)
            continue;
        // A stub that records its exit frame does so for a walk of the compiled frames: a collection's, which
        // a throw's exception (Store::addException()) and an allocation may run. throw_ref's stub makes no
        // exception: it records its exit frame for the unwinder's walk alone, and allocates nothing.
        auto const callee = std::to_underlying(row.contract->callee);
        CHECK(row.contract->effects.contains(ContractEffect::Collects)
              == (isoline::compiler::recordsExitFrame(callee)
                  && row.contract->callee != RuntimeStub::ThrowReference));
    }
    auto const pilots = std::to_array<std::pair<Operation, RuntimeStub>>({
        { Operation::AllocateStruct, RuntimeStub::AllocateObject },
        { Operation::AllocateArray, RuntimeStub::AllocateObject },
        { Operation::BulkArray, RuntimeStub::BulkArray },
        { Operation::CopyArrayInline, RuntimeStub::CopyElements },
    });
    for (auto const& [operation, stub]: pilots)
    {
        INFO(isoline::compiler::intermediate::nameOf(operation));
        CHECK(std::ranges::contains(contracted, operation));
        auto const meaning = meaningOf(operation);
        REQUIRE(meaning.has_value());
        REQUIRE(meaning->contract.has_value());
        CHECK(meaning->contract->callee == stub);
        CHECK(meaning->contract->effects.contains(ContractEffect::ClobbersMemory));
        CHECK(meaning->contract->effects.contains(ContractEffect::Countdown));
        CHECK(meaning->contract->effects.contains(ContractEffect::Traps));
    }
    // No other operation's meaning names a contract.
    CHECK(std::ranges::count_if(isoline::compiler::intermediate::OperationMeaningTable,
                                [](OperationMeaning const& row) { return row.contract.has_value(); })
          == static_cast<std::ptrdiff_t>(contracted.size()));
}

TEST_CASE("OperationMeanings.callsStateTheirCallee")
{
    // A call's meaning is its contract's (#541's L4): the uninterpreted call of its callee, which no fixed
    // stub is but the callee its operands and immediates name (CalleeKind): a function by its index (call, a
    // module's; call_import, an import's), a table's row of its type and table (call_indirect, the row its
    // operand 0 is, loadTableRow's), a reference's row of its type (call_reference,
    // checkFunctionReference's), or the stub its immediate names (call_stub). Its arguments are variadic:
    // they cross the callee's convention, which no fixed variable names, so its contract says
    // CallOperands::Omitted. What the callee may do is its effects: write memory, charge the countdown, trap,
    // collect, and throw.
    using isoline::compiler::intermediate::CalleeKind;
    using isoline::compiler::intermediate::calleeLiteralOf;
    using isoline::compiler::intermediate::CallOperands;
    using isoline::compiler::intermediate::ContractEffect;
    using isoline::compiler::machine::testing::smtLibOf;
    struct Callee
    {
        Operation operation;
        CalleeKind kind;
        std::vector<uint16_t> identity; ///< The variables that name its callee, which its call reads.
    };
    auto const operand0 = operationVariableOf(0U);
    auto const callees = std::to_array<Callee>({
        { Operation::Call, CalleeKind::Function, { operationVariableOf(ImmediateField::Function) } },
        { Operation::CallImport, CalleeKind::Import, { operationVariableOf(ImmediateField::Function) } },
        { Operation::CallIndirect,
          CalleeKind::Table,
          { operand0,
            operationVariableOf(ImmediateField::TypeIndex),
            operationVariableOf(ImmediateField::Table) } },
        { Operation::CallReference,
          CalleeKind::Reference,
          { operand0, operationVariableOf(ImmediateField::TypeIndex) } },
        { Operation::CallStub, CalleeKind::StubFromImmediate, { operationVariableOf(ImmediateField::Stub) } },
    });
    for (auto const& [operation, kind, identity]: callees)
    {
        INFO(isoline::compiler::intermediate::nameOf(operation));
        auto const meaning = meaningOf(operation);
        REQUIRE(meaning.has_value());
        REQUIRE(meaning->contract.has_value());
        CHECK(meaning->contract->calleeKind == kind);
        CHECK(meaning->contract->operands == CallOperands::Omitted);
        REQUIRE(meaning->call.has_value());
        auto const& call = meaning->nodes[*meaning->call];
        CHECK(call.op == isoline::compiler::machine::MeaningOp::Call);
        CHECK(isoline::compiler::machine::calleeOf(call.literal) == calleeLiteralOf(*meaning->contract));
        auto const text = smtLibOf(meaning->nodes, *meaning->call);
        for (auto const variable: identity)
            CHECK(readsVariable(text, variable));
        for (auto const effect: { ContractEffect::ClobbersMemory,
                                  ContractEffect::Countdown,
                                  ContractEffect::Traps,
                                  ContractEffect::Collects,
                                  ContractEffect::Throws })
            CHECK(meaning->contract->effects.contains(effect));
        // It returns to the instruction after it: it leaves no function.
        CHECK_FALSE(meaning->contract->effects.contains(ContractEffect::LeavesFunction));
    }
    // A callee kind's call is no stub's: its callee byte names no RuntimeStub.
    CHECK(calleeLiteralOf(isoline::compiler::intermediate::contractOf(
              CalleeKind::Function, isoline::compiler::intermediate::CallEffects, CallOperands::Omitted))
          > std::to_underlying(isoline::compiler::LastRuntimeStub));
}

namespace
{
/// Whether a throw's stub may run a collection.
enum class Collection : uint8_t
{
    Never,  ///< It allocates nothing.
    MayRun, ///< It allocates, and may collect to make room.
};
} // namespace

TEST_CASE("OperationMeanings.exceptionsStateTheirStubs")
{
    // A throw's meaning is its stub's call (#541's L6): the Throw stub of its tag, whose values cross the
    // host scratch (CallOperands::Omitted), or the ThrowReference stub of its exnref (Stated); each may write
    // memory, trap and throw. A throw makes its exception in the store's arena, which may collect to make
    // room (Store::addException()); throw_ref makes none and collects nowhere. A caught value is no call: its
    // value is the host-scratch cell its immediate names, read as load_global reads a global's.
    using isoline::compiler::RuntimeStub;
    using isoline::compiler::intermediate::CallOperands;
    using isoline::compiler::intermediate::ContractEffect;
    using isoline::compiler::machine::testing::smtLibOf;
    struct Thrower
    {
        Operation operation;
        RuntimeStub stub;
        CallOperands operands;
        uint16_t identity;   ///< The variable its call reads: the tag, or the exnref.
        Collection collects; ///< Whether its stub may collect.
    };
    auto const throwers = std::to_array<Thrower>({
        { Operation::Throw,
          RuntimeStub::Throw,
          CallOperands::Omitted,
          operationVariableOf(ImmediateField::Tag),
          Collection::MayRun },
        { Operation::ThrowReference,
          RuntimeStub::ThrowReference,
          CallOperands::Stated,
          operationVariableOf(0U),
          Collection::Never },
    });
    for (auto const& [operation, stub, operands, identity, collects]: throwers)
    {
        INFO(isoline::compiler::intermediate::nameOf(operation));
        auto const meaning = meaningOf(operation);
        REQUIRE(meaning.has_value());
        REQUIRE(meaning->contract.has_value());
        CHECK(meaning->contract->callee == stub);
        CHECK(meaning->contract->operands == operands);
        CHECK_FALSE(meaning->result.has_value());
        REQUIRE(meaning->call.has_value());
        CHECK(readsVariable(smtLibOf(meaning->nodes, *meaning->call), identity));
        CHECK(meaning->contract->effects.contains(ContractEffect::Throws));
        CHECK(meaning->contract->effects.contains(ContractEffect::Traps));
        CHECK(meaning->contract->effects.contains(ContractEffect::ClobbersMemory));
        CHECK(meaning->contract->effects.contains(ContractEffect::Collects)
              == (collects == Collection::MayRun));
        CHECK_FALSE(meaning->contract->effects.contains(ContractEffect::Countdown));
    }
    auto const caught = meaningOf(Operation::CaughtValue);
    REQUIRE(caught.has_value());
    CHECK_FALSE(caught->contract.has_value());
    REQUIRE(caught->result.has_value());
    auto const text = smtLibOf(caught->nodes, *caught->result);
    for (auto const variable: { operationVariableOf(OperationContext::ExecutionState),
                                operationVariableOf(ImmediateField::Cell),
                                operationVariableOf(ImmediateField::Type) })
        CHECK(readsVariable(text, variable));
}

TEST_CASE("OperationMeanings.tailCallsStateTheirCallee")
{
    // A tail call's meaning is its call's (#541's L5): the uninterpreted call of the callee its operands and
    // immediates name, as call's, call_indirect's and call_reference's: a function by its index (return_call,
    // a module's function; return_call_import, an import, as call_import's), a table's row of its type and
    // table (return_call_indirect, the row its operand 0 is), a reference's row of its type
    // (return_call_reference). Its arguments are variadic, so its contract says CallOperands::Omitted, and
    // the callee's results are its function's, returned to its caller: it leaves its function by its call
    // (ContractEffect::LeavesFunction), which a call that falls through does not. What the callee may do is a
    // call's effects.
    using isoline::compiler::intermediate::CalleeKind;
    using isoline::compiler::intermediate::calleeLiteralOf;
    using isoline::compiler::intermediate::CallOperands;
    using isoline::compiler::intermediate::ContractEffect;
    using isoline::compiler::machine::testing::smtLibOf;
    struct Callee
    {
        Operation operation;
        CalleeKind kind;
        std::vector<uint16_t> identity; ///< The variables that name its callee, which its call reads.
    };
    auto const operand0 = operationVariableOf(0U);
    auto const callees = std::to_array<Callee>({
        { Operation::ReturnCall, CalleeKind::Function, { operationVariableOf(ImmediateField::Function) } },
        { Operation::ReturnCallImport,
          CalleeKind::Import,
          { operationVariableOf(ImmediateField::Function) } },
        { Operation::ReturnCallIndirect,
          CalleeKind::Table,
          { operand0,
            operationVariableOf(ImmediateField::TypeIndex),
            operationVariableOf(ImmediateField::Table) } },
        { Operation::ReturnCallReference,
          CalleeKind::Reference,
          { operand0, operationVariableOf(ImmediateField::TypeIndex) } },
    });
    for (auto const& [operation, kind, identity]: callees)
    {
        INFO(isoline::compiler::intermediate::nameOf(operation));
        auto const meaning = meaningOf(operation);
        REQUIRE(meaning.has_value());
        REQUIRE(meaning->contract.has_value());
        CHECK(meaning->contract->calleeKind == kind);
        CHECK(meaning->contract->operands == CallOperands::Omitted);
        REQUIRE(meaning->call.has_value());
        auto const& call = meaning->nodes[*meaning->call];
        CHECK(call.op == isoline::compiler::machine::MeaningOp::Call);
        CHECK(isoline::compiler::machine::calleeOf(call.literal) == calleeLiteralOf(*meaning->contract));
        auto const text = smtLibOf(meaning->nodes, *meaning->call);
        for (auto const variable: identity)
            CHECK(readsVariable(text, variable));
        for (auto const effect: { ContractEffect::ClobbersMemory,
                                  ContractEffect::Countdown,
                                  ContractEffect::Traps,
                                  ContractEffect::Collects,
                                  ContractEffect::Throws,
                                  ContractEffect::LeavesFunction })
            CHECK(meaning->contract->effects.contains(effect));
    }
    // A tail call's callee is its call's, one uninterpreted function each: return_call_import's is
    // call_import's, return_call's call's.
    for (auto const& [tail, call]: std::to_array<std::pair<Operation, Operation>>({
             { Operation::ReturnCall, Operation::Call },
             { Operation::ReturnCallImport, Operation::CallImport },
             { Operation::ReturnCallIndirect, Operation::CallIndirect },
             { Operation::ReturnCallReference, Operation::CallReference },
         }))
    {
        INFO(isoline::compiler::intermediate::nameOf(tail));
        CHECK(calleeLiteralOf(*meaningOf(tail)->contract) == calleeLiteralOf(*meaningOf(call)->contract));
    }
}

TEST_CASE("OperationMeanings.switchTakesItsFallbackPastItsTargets")
{
    // switch(index) takes its index's target where the index is below the number of its targets past the
    // fallback, else the fallback, numbered past them: an off-by-one bound check computes something else
    // (#541's L1).
    auto const row = meaningOf(Operation::Switch);
    REQUIRE(row.has_value());
    REQUIRE(row->result.has_value());
    CHECK_FALSE(row->trapsWhen.has_value());
    auto variables = Variables {};
    for (auto const targets: { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 3 } })
        for (auto const index:
             { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 2 }, uint64_t { 3 }, uint64_t { 0xFFFF'FFFF } })
        {
            CAPTURE(targets, index);
            variables[operationVariableOf(0)] = word(0xABCD'0000'0000'0000 | index);
            variables[operationVariableOf(OperationContext::SwitchTargets)] = word(targets);
            CHECK(resultOf(*row, variables).low == (index < targets ? index : targets));
        }
}

TEST_CASE("OperationMeanings.branchConditionIsOneBit")
{
    // branch(condition) takes its first target where its I32 condition is non-zero: its meaning is that one
    // bit, of the condition's low 32 bits alone, and it never traps (#541's L1).
    auto const row = meaningOf(Operation::Branch);
    REQUIRE(row.has_value());
    REQUIRE(row->result.has_value());
    CHECK_FALSE(row->trapsWhen.has_value());
    auto variables = Variables {};
    for (auto const condition: { uint64_t { 0 },
                                 uint64_t { 1 },
                                 uint64_t { 0x8000'0000 },
                                 uint64_t { 0xFFFF'FFFF },
                                 uint64_t { 0xDEAD'BEEF'0000'0000 } })
    {
        CAPTURE(condition);
        variables[operationVariableOf(0)] = word(condition);
        auto const taken = resultOf(*row, variables);
        CHECK(taken.width == 1);
        CHECK(taken.low == (static_cast<uint32_t>(condition) != 0 ? 1U : 0U));
    }
}

TEST_CASE("OperationMeanings.trapIfTrapsWhenItsOperandIsNonZero")
{
    // trap_if(condition) [trap] traps with its immediate's code exactly where its I32 condition is non-zero;
    // trap [trap] always; neither has a result (#541's L1).
    auto const trapIf = meaningOf(Operation::TrapIf);
    REQUIRE(trapIf.has_value());
    REQUIRE(trapIf->trapsWhen.has_value());
    CHECK_FALSE(trapIf->result.has_value());
    CHECK(trapIf->trapSource == isoline::compiler::intermediate::TrapCodeSource::TrapImmediate);
    auto variables = Variables {};
    for (auto const condition:
         { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 0x8000'0000 }, uint64_t { 0x1'0000'0000 } })
    {
        CAPTURE(condition);
        variables[operationVariableOf(0)] = word(condition);
        CHECK(evaluate(trapIf->nodes, *trapIf->trapsWhen, variables).low
              == (static_cast<uint32_t>(condition) != 0 ? 1U : 0U));
    }
    auto const trap = meaningOf(Operation::Trap);
    REQUIRE(trap.has_value());
    REQUIRE(trap->trapsWhen.has_value());
    CHECK_FALSE(trap->result.has_value());
    CHECK(trap->trapSource == isoline::compiler::intermediate::TrapCodeSource::TrapImmediate);
    CHECK(evaluate(trap->nodes, *trap->trapsWhen, variables).low == 1);
}

TEST_CASE("OperationMeanings.pollDecrementsTheCountdown")
{
    // poll(countdown, flag) [site] and poll_countdown(countdown) [site] give the countdown less the step
    // their site charges, where it does not run out: one where its PollSiteTable row charges any, none where
    // it charges nothing (an atomic poll's), at every site; neither has a trap of its own (its slow path's
    // stub may leave one pending, the contract's). countdown_past_entry gives one less, or 0 where it was 0
    // (#541's L2).
    auto variables = Variables {};
    STATIC_CHECK(std::ranges::any_of(isoline::runtime::PollSiteTable, [](auto const& row) {
        return row.charge == isoline::runtime::StepCharge::None;
    }));
    for (auto const operation: { Operation::Poll, Operation::PollCountdown })
    {
        auto const row = meaningOf(operation);
        REQUIRE(row.has_value());
        REQUIRE(row->result.has_value());
        CHECK_FALSE(row->trapsWhen.has_value());
        for (auto const& siteRow: isoline::runtime::PollSiteTable)
            for (auto const countdown: { uint64_t { 5 }, uint64_t { 1 }, uint64_t { 0x7FFF'FFFF'FFFF } })
            {
                auto const site = siteRow.site;
                auto const charge = siteRow.charge != isoline::runtime::StepCharge::None ? 1U : 0U;
                CAPTURE(std::to_underlying(operation), static_cast<int>(site), countdown);
                variables[operationVariableOf(0)] = word(countdown);
                variables[operationVariableOf(ImmediateField::Site)] = word(std::to_underlying(site));
                CHECK(resultOf(*row, variables) == word(countdown - charge));
            }
    }
    auto const past = meaningOf(Operation::CountdownPastEntry);
    REQUIRE(past.has_value());
    for (auto const countdown: { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 9 } })
    {
        variables[operationVariableOf(0)] = word(countdown);
        CHECK(resultOf(*past, variables) == word(countdown == 0 ? 0 : countdown - 1));
    }
}

namespace
{
/// What a frame row leaves of the frame counts.
enum class Counts : uint8_t
{
    Unchanged, ///< What they held: no charge stays, or none is given back.
    Changed,   ///< Less the charge (enter_frame), or plus it (leave_frame).
};

using isoline::compiler::intermediate::FrameAccounting;

/// A pattern of a frame's rows that a verifier tells apart by the two variables it binds per selected row
/// (OperationContext::FrameAccounting, ReleaseIntoTailCall), and what the row leaves of the counts.
struct FramePattern
{
    char const* name;           ///< The rows it stands for.
    FrameAccounting accounting; ///< The function's frame accounting.
    uint64_t intoTailCall;      ///< ReleaseIntoTailCall's bit.
    Counts counts;              ///< What the row leaves of the counts.
};

/// Every pattern of enter_frame's rows: x86-64's and arm64's EnterFrame and EnterFrameAtEntry, charged or
/// only checked.
constexpr auto EnterFramePatterns = std::to_array<FramePattern>({
    { "EnterFrame of a frame charged", FrameAccounting::Charged, 0, Counts::Changed },
    { "EnterFrame of a frame only checked", FrameAccounting::CheckedOnly, 0, Counts::Unchanged },
});

/// Every pattern of leave_frame's rows on either target.
constexpr auto LeaveFramePatterns = std::to_array<FramePattern>({
    { "LeaveFrame", FrameAccounting::Charged, 0, Counts::Changed },
    { "LeaveCheckedFrame (emits nothing)", FrameAccounting::CheckedOnly, 0, Counts::Unchanged },
    { "arm64's LeaveFrameIntoTailCall (emits nothing)", FrameAccounting::Charged, 1, Counts::Unchanged },
});

/// The address and value of @p effect of @p row under @p variables and @p memory.
std::pair<uint64_t, uint64_t> writtenBy(OperationMeaning const& row,
                                        isoline::compiler::machine::MemoryEffect const& effect,
                                        Variables const& variables,
                                        Memory const& memory)
{
    return std::pair { evaluate(row.nodes, effect.address, variables, memory.bytes()).low,
                       evaluate(row.nodes, effect.value, variables, memory.bytes()).low };
}
} // namespace

TEST_CASE("OperationMeanings.enterFrameChargesItsFrame")
{
    // enter_frame [frame_cost] traps with CallStackExhausted where the call depth left is 0 or the stack
    // values left are fewer than its cost (#541's L3). A frame charged keeps both counts less the charge, 1
    // and the cost; one only checked leaves them as they were (its rows give the charge back, or never store
    // it), whichever the function's frame accounting is a variable of the meaning. Where it traps, it may
    // have written either count (x86-64 subs in memory before each check), which the trap exit resets.
    using isoline::compiler::ExecutionStateField;
    using isoline::compiler::layoutOf;
    using isoline::compiler::intermediate::TrapWrites;
    auto const row = meaningOf(Operation::EnterFrame);
    REQUIRE(row.has_value());
    CHECK_FALSE(row->result.has_value());
    CHECK(row->trap == isoline::runtime::TrapCode::CallStackExhausted);
    CHECK(row->trapWrites == TrapWrites::ResetByTrapExit);
    REQUIRE(row->effects.size() == 2);
    constexpr auto State = uint64_t { 4'096 };
    auto const depthAt = State + layoutOf(ExecutionStateField::CallDepthLeft).offset;
    auto const valuesAt = State + layoutOf(ExecutionStateField::StackValuesLeft).offset;
    auto variables = Variables {};
    variables[operationVariableOf(OperationContext::ExecutionState)] = word(State);
    for (auto const& pattern: EnterFramePatterns)
        for (auto const depth: { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 900 } })
            for (auto const values: { uint64_t { 0 }, uint64_t { 4 }, uint64_t { 5 }, uint64_t { 1 } << 40U })
                for (auto const cost: { uint64_t { 0 }, uint64_t { 5 }, uint64_t { 1 } << 33U })
                {
                    CAPTURE(pattern.name, depth, values, cost);
                    auto memory = Memory {};
                    memory.write(depthAt, depth, 4);
                    memory.write(valuesAt, values);
                    variables[operationVariableOf(ImmediateField::FrameCost)] = word(cost);
                    variables[operationVariableOf(OperationContext::FrameAccounting)] =
                        word(std::to_underlying(pattern.accounting));
                    variables[operationVariableOf(OperationContext::ReleaseIntoTailCall)] =
                        word(pattern.intoTailCall);
                    CHECK(trapsOn(*row, variables, memory) == (depth == 0 || values < cost));
                    auto const charged = pattern.counts == Counts::Changed;
                    CHECK(writtenBy(*row, row->effects[0], variables, memory)
                          == std::pair { depthAt, charged ? (depth - 1) & 0xFFFF'FFFFU : depth });
                    CHECK(writtenBy(*row, row->effects[1], variables, memory)
                          == std::pair { valuesAt, charged ? values - cost : values });
                }
    auto const returned = meaningOf(Operation::Return);
    REQUIRE(returned.has_value());
    CHECK_FALSE(returned->result.has_value());
    CHECK_FALSE(returned->trapsWhen.has_value());
    CHECK(returned->effects.empty());
}

TEST_CASE("OperationMeanings.leaveFrameGivesBackWhatWasCharged")
{
    // leave_frame [frame_cost] gives back the call depth's one and the frame's stack values where its frame
    // is charged and the give-back is its own; where the frame is only checked (LeaveCheckedFrame), or the
    // target moves the give-back into the tail call after it (arm64's LeaveFrameIntoTailCall), it writes back
    // what the counts hold: rows that emit nothing compute it (#541's L3).
    using isoline::compiler::ExecutionStateField;
    using isoline::compiler::layoutOf;
    auto const row = meaningOf(Operation::LeaveFrame);
    REQUIRE(row.has_value());
    CHECK_FALSE(row->result.has_value());
    CHECK_FALSE(row->trapsWhen.has_value());
    REQUIRE(row->effects.size() == 2);
    constexpr auto State = uint64_t { 8'192 };
    auto const depthAt = State + layoutOf(ExecutionStateField::CallDepthLeft).offset;
    auto const valuesAt = State + layoutOf(ExecutionStateField::StackValuesLeft).offset;
    auto variables = Variables {};
    variables[operationVariableOf(OperationContext::ExecutionState)] = word(State);
    for (auto const& pattern: LeaveFramePatterns)
        for (auto const depth: { uint64_t { 0 }, uint64_t { 7 } })
            for (auto const values: { uint64_t { 0 }, uint64_t { 1 } << 40U })
                for (auto const cost: { uint64_t { 0 }, uint64_t { 5 } })
                {
                    CAPTURE(pattern.name, depth, values, cost);
                    auto memory = Memory {};
                    memory.write(depthAt, depth, 4);
                    memory.write(valuesAt, values);
                    variables[operationVariableOf(ImmediateField::FrameCost)] = word(cost);
                    variables[operationVariableOf(OperationContext::FrameAccounting)] =
                        word(std::to_underlying(pattern.accounting));
                    variables[operationVariableOf(OperationContext::ReleaseIntoTailCall)] =
                        word(pattern.intoTailCall);
                    auto const givesBack = pattern.counts == Counts::Changed;
                    CHECK(writtenBy(*row, row->effects[0], variables, memory)
                          == std::pair { depthAt, givesBack ? depth + 1 : depth });
                    CHECK(writtenBy(*row, row->effects[1], variables, memory)
                          == std::pair { valuesAt, givesBack ? values + cost : values });
                }
}

TEST_CASE("OperationMeanings.writesBeforeATrapAreTheTrapExits")
{
    // Where an operation traps it writes nothing, every write ordered after its checks; enter_frame alone may
    // have written the frame counts before the check that traps (x86-64's subs in memory), which the trap
    // exit sets back to the invocation's own (TrapWrites::ResetByTrapExit): each write of such a row is one
    // of those two counts, and no other row writes before a trap.
    using isoline::compiler::ExecutionStateField;
    using isoline::compiler::layoutOf;
    using isoline::compiler::intermediate::TrapWrites;
    constexpr auto State = uint64_t { 4'096 };
    auto variables = Variables {};
    variables[operationVariableOf(OperationContext::ExecutionState)] = word(State);
    auto const resets = std::array { State + layoutOf(ExecutionStateField::CallDepthLeft).offset,
                                     State + layoutOf(ExecutionStateField::StackValuesLeft).offset };
    auto rows = std::vector<Operation> {};
    for (auto const& row: isoline::compiler::intermediate::OperationMeaningTable)
    {
        if (row.trapWrites == TrapWrites::Nothing)
            continue;
        INFO(isoline::compiler::intermediate::nameOf(row.operation));
        rows.push_back(row.operation);
        CHECK(row.trapsWhen.has_value());
        for (auto const& effect: row.effects)
            CHECK(std::ranges::contains(resets, writtenBy(row, effect, variables, Memory {}).first));
    }
    CHECK(rows == std::vector { Operation::EnterFrame });
}

TEST_CASE("OperationMeanings.contextSlotAccessesReadAndWriteTheirSlot")
{
    // context_slot_get [slot] reads the thread's slot from the execution state, its low half for an i32;
    // context_slot_set writes the whole slot, an i32's high half zero whatever its register's holds (#576).
    // None traps.
    using isoline::compiler::ExecutionStateField;
    using isoline::compiler::layoutOf;
    constexpr auto State = uint64_t { 4'096 };
    constexpr auto Held = uint64_t { 0x0123'4567'89AB'CDEF };
    auto variables = Variables {};
    variables[operationVariableOf(OperationContext::ExecutionState)] = word(State);
    variables[operationVariableOf(0)] = word(Held);
    for (auto const slot: { uint64_t { 0 }, uint64_t { 1 } })
    {
        CAPTURE(slot);
        auto const at = State + layoutOf(ExecutionStateField::ContextSlots).offset + (8 * slot);
        variables[operationVariableOf(ImmediateField::ContextSlot)] = word(slot);
        auto memory = Memory {};
        memory.write(at, Held);
        for (auto const& [operation, value]: { std::pair { Operation::ContextSlotGet32, Held & 0xFFFF'FFFFU },
                                               std::pair { Operation::ContextSlotGet64, Held } })
        {
            auto const row = meaningOf(operation);
            REQUIRE(row.has_value());
            REQUIRE(row->result.has_value());
            CHECK_FALSE(row->trapsWhen.has_value());
            CHECK(row->effects.empty());
            CHECK(evaluate(row->nodes, *row->result, variables, memory.bytes()).low == value);
        }
        for (auto const& [operation, value]: { std::pair { Operation::ContextSlotSet32, Held & 0xFFFF'FFFFU },
                                               std::pair { Operation::ContextSlotSet64, Held } })
        {
            auto const row = meaningOf(operation);
            REQUIRE(row.has_value());
            CHECK_FALSE(row->result.has_value());
            CHECK_FALSE(row->trapsWhen.has_value());
            REQUIRE(row->effects.size() == 1);
            CHECK(row->effects[0].bytes == 8);
            CHECK(writtenBy(*row, row->effects[0], variables, memory) == std::pair { at, value });
        }
    }
}
