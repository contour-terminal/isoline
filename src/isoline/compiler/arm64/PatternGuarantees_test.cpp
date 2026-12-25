// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::compiler::arm64::guaranteeOf;
using isoline::compiler::arm64::Pattern;
using isoline::compiler::arm64::SelectionRowId;
using isoline::compiler::arm64::testing::selectOf;
using isoline::compiler::intermediate::Type;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::evaluate;

namespace
{

/// One row a pattern selects, of an operation whose operand @p operand is a constant.
struct GuaranteeRow
{
    std::string_view wat;              ///< The module, its constant `{}`, in hexadecimal.
    SelectionRowId row;                ///< The row the pattern selects.
    Pattern pattern;                   ///< Its pattern.
    Type type;                         ///< The type guaranteeOf() reads the constant at.
    unsigned operand;                  ///< The constant's operand.
    uint64_t mask;                     ///< The constant's bits: its type's.
    std::optional<uint64_t> violating; ///< A constant the row does not match, if there is one.
};

constexpr auto I32Mask = uint64_t { 0xFFFF'FFFF };
constexpr auto I64Mask = ~uint64_t { 0 };

// clang-format off
constexpr auto GuaranteeRows = std::to_array<GuaranteeRow>({
    { R"((module (func (param i64) (result i64) (i64.add (local.get 0) (i64.const 0x{:x})))))",
      SelectionRowId::I64AddImmediate, Pattern::RhsArithmeticImmediate, Type::I64, 1, I64Mask, 0x1001 },
    { R"((module (func (param i32) (result i32) (i32.add (local.get 0) (i32.const 0x{:x})))))",
      SelectionRowId::I32AddImmediate, Pattern::RhsArithmeticImmediate, Type::I32, 1, I32Mask, 0x1001 },
    { R"((module (func (param i64) (result i64) (i64.and (local.get 0) (i64.const 0x{:x})))))",
      SelectionRowId::I64AndImmediate, Pattern::RhsLogicalImmediate, Type::I64, 1, I64Mask, 0x5 },
    { R"((module (func (param i32) (result i32) (i32.and (local.get 0) (i32.const 0x{:x})))))",
      SelectionRowId::I32AndImmediate, Pattern::RhsLogicalImmediate, Type::I32, 1, I32Mask, 0x5 },
    { R"((module (func (param i32) (result i32) (i32.div_u (local.get 0) (i32.const 0x{:x})))))",
      SelectionRowId::I32DivUConstant, Pattern::RhsNonZeroConstant, Type::I32, 1, I32Mask, 0 },
    { R"((module (func (param i64 i64 i64) (result i64 i64)
           (i64.add128 (local.get 0) (local.get 1) (local.get 2) (i64.const 0x{:x})))))",
      SelectionRowId::I64Add128ZeroHigh, Pattern::ZeroSecondHigh, Type::I64, 3, I64Mask, 1 },
});
// clang-format on

/// A deterministic sequence of 64-bit values (SplitMix64).
uint64_t splitMix(uint64_t& state)
{
    state += 0x9E37'79B9'7F4A'7C15;
    auto mixed = state;
    mixed = (mixed ^ (mixed >> 30U)) * 0xBF58'476D'1CE4'E5B9;
    mixed = (mixed ^ (mixed >> 27U)) * 0x94D0'49BB'1331'11EB;
    return mixed ^ (mixed >> 31U);
}

/// The constants a row is tried with: the edges of the immediates, and random values of every magnitude.
std::vector<uint64_t> samplesOf(GuaranteeRow const& row)
{
    auto values = std::vector<uint64_t> { 0,
                                          1,
                                          2,
                                          3,
                                          0x7F,
                                          0x80,
                                          0xFF,
                                          0x7FFF'FFFF,
                                          0x8000'0000,
                                          0xFFFF'FFFF,
                                          ~uint64_t { 0 },
                                          ~uint64_t { 0x7F },
                                          ~uint64_t { 0x80 },
                                          ~uint64_t { 0x7FFF'FFFF } };
    auto state = uint64_t { 536 } + row.operand;
    // Three of each magnitude, some of them negated.
    for (auto const bits: { 8U, 8U, 8U, 16U, 16U, 16U, 31U, 31U, 31U, 33U, 33U, 33U, 63U, 63U, 63U })
    {
        auto const value = splitMix(state) >> (64U - bits);
        values.push_back((state & 1U) != 0 ? ~value : value);
    }
    for (auto& value: values)
        value &= row.mask;
    return values;
}

/// Whether @p row's pattern's guarantee holds of the constant @p value.
bool guaranteeHolds(GuaranteeRow const& row, uint64_t value)
{
    auto const guarantee = guaranteeOf(row.pattern, row.type);
    REQUIRE(guarantee.has_value());
    auto variables = std::array<BitVector, 4> {};
    variables[row.operand] = BitVector { .low = value, .width = 64 };
    return evaluate(guarantee->nodes, guarantee->root, variables) == BitVector { .low = 1, .width = 1 };
}

/// Whether @p row is selected of its module with the constant @p value.
bool isSelected(GuaranteeRow const& row, uint64_t value)
{
    auto bytes = isoline::text::compileText(std::vformat(row.wat, std::make_format_args(value)),
                                            isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return selectOf(*bytes)->statistics.hitsOf(row.row) == 1;
}

} // namespace

TEST_CASE("Arm64Selector.patternGuaranteesHold")
{
    for (auto const& row: GuaranteeRows)
    {
        CAPTURE(isoline::compiler::arm64::nameOf(row.row));
        auto matched = 0U;
        for (auto const value: samplesOf(row))
        {
            CAPTURE(value);
            if (!isSelected(row, value))
                continue;
            ++matched;
            CHECK(guaranteeHolds(row, value));
        }
        CHECK(matched > 0);
        if (row.violating.has_value())
        {
            CHECK_FALSE(isSelected(row, *row.violating));
            CHECK_FALSE(guaranteeHolds(row, *row.violating));
        }
    }
}

TEST_CASE("Arm64Selector.immediateGuaranteesAreTheEncoders")
{
    // Beyond the selector's samples: the guarantee holds of a constant exactly where the encoder takes it.
    auto state = uint64_t { 528 };
    auto const holdsOf = [](Pattern pattern, Type type, uint64_t value) {
        auto const guarantee = guaranteeOf(pattern, type);
        REQUIRE(guarantee.has_value());
        auto variables = std::array<BitVector, 4> {};
        variables[1] = BitVector { .low = value, .width = 64 };
        return evaluate(guarantee->nodes, guarantee->root, variables) == BitVector { .low = 1, .width = 1 };
    };
    auto values = std::vector<uint64_t> {};
    for (auto const& row:
         isoline::compiler::arm64::logicalImmediates(isoline::compiler::arm64::OperandWidth::X64))
        values.push_back(row.value);
    for (auto const& row:
         isoline::compiler::arm64::logicalImmediates(isoline::compiler::arm64::OperandWidth::W32))
        values.push_back(row.value);
    for (auto const sample: std::views::iota(0U, 4096U))
    {
        auto const value = splitMix(state);
        values.push_back(value >> (sample % 64U));
        values.push_back(value & 0xFFFU);
        values.push_back((value & 0xFFFU) << 12U);
        values.push_back(uint64_t { 0 } - (value & 0xFF'FFFFU));
    }
    for (auto const value: values)
    {
        CAPTURE(value);
        using isoline::compiler::arm64::OperandWidth;
        CHECK(holdsOf(Pattern::RhsLogicalImmediate, Type::I64, value)
              == isoline::compiler::arm64::encodeLogicalImmediate(value, OperandWidth::X64).has_value());
        CHECK(holdsOf(Pattern::RhsLogicalImmediate, Type::I32, value & 0xFFFF'FFFF)
              == isoline::compiler::arm64::encodeLogicalImmediate(value & 0xFFFF'FFFF, OperandWidth::W32)
                     .has_value());
        CHECK(
            holdsOf(Pattern::RhsArithmeticImmediate, Type::I64, value)
            == isoline::compiler::arm64::encodeArithmeticImmediate(static_cast<int64_t>(value)).has_value());
        auto const word = static_cast<int64_t>(static_cast<int32_t>(static_cast<uint32_t>(value)));
        CHECK(holdsOf(Pattern::RhsArithmeticImmediate, Type::I32, value & 0xFFFF'FFFF)
              == isoline::compiler::arm64::encodeArithmeticImmediate(word).has_value());
    }
}

TEST_CASE("Arm64Selector.patternsWithoutAGuarantee")
{
    CHECK_FALSE(guaranteeOf(Pattern::Any, Type::I32).has_value());
    CHECK_FALSE(guaranteeOf(Pattern::RhsShiftImmediate, Type::I64).has_value());
    static_assert(guaranteeOf(Pattern::RhsLogicalImmediate, Type::I64).has_value());
}
