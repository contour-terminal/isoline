// SPDX-License-Identifier: Apache-2.0
// arm64's relaxed SIMD rows (P5b Task 26, Decision D14) executed: in Production mode each relaxed operator's
// production row computes the choice Arm64RelaxedChoiceTable records for it, against that choice's kernel
// (numerics::evaluateRelaxed()); in Deterministic mode each computes the text's deterministic profile
// (RelaxedChoicePolicy::deterministic()), its NaN lanes canonical. Executed where the host runs arm64 code;
// compiled and skipped elsewhere.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/arm64/RelaxedChoices.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::machine::Architecture;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::configFor;
using isoline::execution::testing::hostRuns;
using isoline::execution::testing::moduleOf;
using isoline::runtime::ExecutionMode;
using isoline::runtime::V128;
using isoline::runtime::Value;

namespace
{

/// @p low and @p high as a vector.
[[nodiscard]] constexpr V128 vectorOf(uint64_t low, uint64_t high) noexcept
{
    return V128 { .lanes = { low, high } };
}

/// Two 32-bit lanes as a word.
[[nodiscard]] constexpr uint64_t pairOf(uint32_t low, uint32_t high) noexcept
{
    return low | (uint64_t { high } << 32);
}

/// The vectors each operator runs on: lanes of every float class, the integer and byte extremes, indices of
/// swizzle in and past range, the dot products' -128 * -128 pairs, masks of mixed top bits.
[[nodiscard]] std::vector<V128> relaxedOperands()
{
    return {
        vectorOf(0, 0),
        vectorOf(~uint64_t { 0 }, ~uint64_t { 0 }),
        vectorOf(0x8080'8080'8080'8080, 0x8080'8080'8080'8080),
        vectorOf(0x7F7F'7F7F'7F7F'7F7F, 0x0102'0304'1011'8F10),
        vectorOf(0x8000'7FFF'8000'8000, 0x0001'FFFF'7FFF'8000),
        vectorOf(pairOf(0x3FC0'0000, 0xC010'0000), pairOf(0x7FC0'0001, 0x8000'0000)),
        vectorOf(pairOf(0x7F80'0000, 0xFF80'0000), pairOf(0x0000'0000, 0x4F80'0000)),
        vectorOf(pairOf(0x3F80'0001, 0x4B80'0001), pairOf(0xCF00'0001, 0x3EAA'AAAB)),
        vectorOf(0x3FF8'0000'0000'0000, 0x8000'0000'0000'0000),
        vectorOf(0x7FF4'0000'0000'0001, 0x41F0'0000'0000'0000),
        vectorOf(0x3FF0'0000'0000'0001, 0x3FD5'5555'5555'5555),
        vectorOf(0x0F1F'2F3F'0001'0203, 0x80FF'1011'0A0B'0C0D),
        vectorOf(0x00FF'00FF'FF00'FF00, 0x8000'0000'7FFF'FFFF),
    };
}

/// The text of @p vector, for a failure's message.
[[nodiscard]] std::string show(V128 vector)
{
    return std::format("{:016x}:{:016x}", vector.lanes[1], vector.lanes[0]);
}

/// The float lane width of @p text's result: 4 for an f32x4 instruction, 8 for an f64x2 one, 0 for an integer
/// one.
[[nodiscard]] std::size_t floatLaneBytesOf(std::string_view text)
{
    if (text.starts_with("f32x4"))
        return 4U;
    if (text.starts_with("f64x2"))
        return 8U;
    return 0U;
}

/// Whether the @p bytes-byte lane @p index of @p vector is a NaN.
[[nodiscard]] bool isNanLane(V128 vector, std::size_t index, std::size_t bytes)
{
    if (bytes == 4)
    {
        auto const bits = static_cast<uint32_t>(vector.lanes[index / 2] >> (32 * (index % 2)));
        return (bits & 0x7F80'0000) == 0x7F80'0000 && (bits & 0x007F'FFFF) != 0;
    }
    auto const bits = vector.lanes[index];
    return (bits & 0x7FF0'0000'0000'0000) == 0x7FF0'0000'0000'0000 && (bits & 0x000F'FFFF'FFFF'FFFF) != 0;
}

/// Whether @p actual is @p expected: equal, but a NaN lane of a float result, where either is NaN, is any NaN
/// in Production mode (Wasm's NaN payloads are nondeterministic there) and the canonical NaN in Deterministic
/// mode, as the kernel's.
[[nodiscard]] bool matches(V128 actual, V128 expected, std::string_view text, ExecutionMode mode)
{
    auto const bytes = floatLaneBytesOf(text);
    if (bytes == 0 || mode == ExecutionMode::Deterministic)
        return actual == expected;
    for (auto const index: std::views::iota(std::size_t { 0 }, 16 / bytes))
    {
        if (isNanLane(actual, index, bytes) != isNanLane(expected, index, bytes))
            return false;
        if (!isNanLane(actual, index, bytes))
            continue;
        // Both NaN: take the actual lane's bits.
        auto const mask = bytes == 4 ? uint64_t { 0xFFFF'FFFF } << (32 * (index % 2)) : ~uint64_t { 0 };
        auto const word = bytes == 4 ? index / 2 : index;
        expected.lanes[word] = (expected.lanes[word] & ~mask) | (actual.lanes[word] & mask);
    }
    return actual == expected;
}

/// Every relaxed operator compiled for arm64 in @p mode and run on the operands, each result compared with
/// the kernel of the choice @p choiceOf names.
template <typename ChoiceOf>
void runRelaxed(ExecutionMode mode, ChoiceOf const& choiceOf)
{
    auto opcodes = std::vector<isoline::binary::Opcode> {};
    auto text = std::string { "(module" };
    for (auto const index: std::views::iota(std::size_t { 0 }, isoline::numerics::RelaxedOpcodeCount))
    {
        auto const opcode = static_cast<isoline::binary::Opcode>(
            std::to_underlying(isoline::numerics::FirstRelaxedOpcode) + index);
        auto const& info = isoline::binary::opcodeInfo(opcode);
        auto const operands = isoline::binary::signatureInfo(info.signature).paramKinds().size();
        auto params = std::string {};
        auto gets = std::string {};
        for (auto const operand: std::views::iota(std::size_t { 0 }, operands))
        {
            params += " v128";
            gets += std::format(" (local.get {})", operand);
        }
        text += std::format(" (func (param{}) (result v128){} {})", params, gets, info.text);
        opcodes.push_back(opcode);
    }
    auto const module = moduleOf(text + ")");
    auto const config = configFor(Architecture::Arm64, mode, {});
    if (!hostRuns(Architecture::Arm64))
    {
        REQUIRE(isoline::execution::testing::compileModule(*module, config).has_value());
        SKIP("the code is arm64's");
    }
    auto instance = CompiledInstance::create(module, config);
    if (!instance)
        UNSCOPED_INFO("refused: " << isoline::compiler::describe(instance.error()));
    REQUIRE(instance.has_value());
    auto const vectors = relaxedOperands();
    for (auto const [codeIndex, opcode]: core::views::enumerate(opcodes))
    {
        auto const& info = isoline::binary::opcodeInfo(opcode);
        auto const choice = choiceOf(opcode);
        INFO(info.text << ", choice " << static_cast<int>(choice));
        auto const operands = isoline::binary::signatureInfo(info.signature).paramKinds().size();
        for (auto const [first, a]: core::views::enumerate(vectors))
            for (auto const b: vectors)
            {
                auto arguments = std::vector<V128> { a, b };
                if (operands == 3)
                    arguments.push_back(
                        vectors[((static_cast<std::size_t>(first) * 5) + 2) % vectors.size()]);
                arguments.resize(operands);
                auto values = std::vector<Value>(arguments.begin(), arguments.end());
                auto const result = (*instance)->call(static_cast<uint32_t>(codeIndex), values);
                REQUIRE(result.has_value());
                auto const actual = std::get<V128>(result->front());
                auto const expected = isoline::numerics::evaluateRelaxed(opcode, choice, arguments);
                INFO(show(actual) << " expected " << show(expected) << " of " << show(a) << " " << show(b));
                CHECK(matches(actual, expected, info.text, mode));
            }
    }
}

} // namespace

TEST_CASE("Arm64Relaxed.productionRowsMatchTheirChoice")
{
    runRelaxed(ExecutionMode::Production, [](isoline::binary::Opcode opcode) {
        return isoline::compiler::arm64::arm64RelaxedPolicy().choiceOf(opcode);
    });
}

TEST_CASE("Arm64Relaxed.deterministicRowsMatchTheProfile")
{
    runRelaxed(ExecutionMode::Deterministic, [](isoline::binary::Opcode opcode) {
        return isoline::numerics::RelaxedChoicePolicy::deterministic().choiceOf(opcode);
    });
}

TEST_CASE("Arm64Relaxed.policyIsNormativeAtRunTime")
{
    // RelaxedChoices.hpp's static_assert, run at run time on any host: Arm64RelaxedChoiceTable's policy is
    // normative, and it is the table's, row by row.
    auto const policy = isoline::compiler::arm64::arm64RelaxedPolicy();
    CHECK(isoline::numerics::checkNormative(policy).has_value());
    for (auto const& row: isoline::compiler::arm64::Arm64RelaxedChoiceTable)
    {
        INFO(std::to_underlying(row.opcode));
        CHECK(policy.choiceOf(row.opcode) == row.choice);
    }
}
