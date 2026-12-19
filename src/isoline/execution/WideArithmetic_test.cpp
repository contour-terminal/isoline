// SPDX-License-Identifier: Apache-2.0
//
// Wide arithmetic on compiled code (P5b Decision D9), on the host's backend (x86-64 natively, arm64 under
// arm64-cross): i64.add128, i64.sub128, i64.mul_wide_s and i64.mul_wide_u against numerics::, for operands
// drawn from the edges of an i64, in plain shapes and in hostile ones: operands that are one value, and
// halves that stay live across a stretch of other values, which spills them; a right high half that is a
// constant (x86-64's adc and sbb of an imm8), and a bignum's column, a product and two words added to it.
// Without and with the CPU's features: x86-64's mul_wide_u is mulx with BMI2.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/numerics/Integer.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::CompileConfig;
using isoline::compiler::SpectreGuard;
using isoline::compiler::machine::CpuFeatures;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::moduleOf;
using isoline::numerics::Halves;
using isoline::runtime::ExecutionMode;
using isoline::runtime::I64;
using isoline::runtime::Value;

namespace
{

/// How many values the pressure functions keep live across their wide instruction: more than either target
/// has registers to allocate, so that some of them, or the halves, are spilled around it.
constexpr auto LiveAcross = std::size_t { 32 };

/// The edges of an i64 the operands are drawn from.
constexpr auto Edges =
    std::to_array<uint64_t>({ 0, 1, 0x7FFF'FFFF'FFFF'FFFF, 0x8000'0000'0000'0000, 0xFFFF'FFFF'FFFF'FFFF });

/// The functions of the module, by code index.
enum class Case : uint8_t
{
    Add,          ///< add128 of its four parameters.
    Sub,          ///< sub128 of its four parameters.
    MulSigned,    ///< mul_wide_s of its two parameters.
    MulUnsigned,  ///< mul_wide_u of its two parameters.
    AddAliased,   ///< add128 of (x, y, x, y): every operand twice.
    SubSelf,      ///< sub128 of (x, y, x, y): zero, whatever the borrow.
    SquareSigned, ///< mul_wide_s of (x, x).
    AddUnderLoad, ///< add128 of its parameters, LiveAcross values live across it.
    SubUnderLoad, ///< sub128 of its parameters, LiveAcross values live across it.
    MulUnderLoad, ///< mul_wide_u of its first two parameters, LiveAcross values live across it.
    AddZeroHigh,  ///< add128 of its first three parameters and a high half of 0: adc of an imm8.
    AddByteHigh,  ///< add128 of its first three parameters and a high half of 127, an imm8's largest.
    SubOnesHigh,  ///< sub128 of its first three parameters and a high half of -1 (all ones).
    SubWideHigh,  ///< sub128 of its first three parameters and a high half of 2^63, which fits no imm8.
    Column, ///< mul_wide_u of its first two parameters, plus the third, plus the fourth: a bignum's column.
};

/// The constant right high halves of AddZeroHigh, AddByteHigh, SubOnesHigh and SubWideHigh.
constexpr auto ZeroHigh = uint64_t { 0 };
constexpr auto ByteHigh = uint64_t { 127 };
constexpr auto OnesHigh = uint64_t { 0xFFFF'FFFF'FFFF'FFFF };
constexpr auto WideHigh = uint64_t { 0x8000'0000'0000'0000 };

/// The first local of the LiveAcross values; local 4 holds the high half set aside.
constexpr auto FirstValue = std::size_t { 5 };

/// The locals of a pressure function: the high half set aside, then the LiveAcross values.
[[nodiscard]] std::string pressureLocals()
{
    auto text = std::string { " (local i64)" };
    for ([[maybe_unused]] auto const value: std::views::iota(std::size_t { 0 }, LiveAcross))
        text += " (local i64)";
    return text;
}

/// LiveAcross values, each its own (local.get 0 xor'd with a distinct constant) in a local, then their sum
/// pushed: each value's next use comes before the wide instruction, so the parameter it next needs latest,
/// the one its second row alone reads, is evicted, and reloaded between its two rows.
[[nodiscard]] std::string pushedValues()
{
    auto text = std::string {};
    for (auto const value: std::views::iota(std::size_t { 0 }, LiveAcross))
        text += std::format(" (local.set {} (i64.xor (local.get 0) (i64.const {})))",
                            FirstValue + value,
                            (value + 1) * 0x9E37'79B9);
    for (auto const value: std::views::iota(std::size_t { 0 }, LiveAcross))
        text += std::format(" local.get {}{}", FirstValue + value, value == 0 ? "" : " i64.add");
    return text;
}

/// Folds the sum under the two halves, and the LiveAcross values, into the low one: the result is {low ^
/// sum ^ every value, high}.
[[nodiscard]] std::string foldedValues()
{
    // The stack holds the sum, low, high: high is set aside, low xor'd with the sum and with every value, and
    // high pushed back on top.
    auto text = std::string { " local.set 4 i64.xor" };
    for (auto const value: std::views::iota(std::size_t { 0 }, LiveAcross))
        text += std::format(" local.get {} i64.xor", FirstValue + value);
    return text + " local.get 4";
}

/// The module: one function per Case, in Case order.
[[nodiscard]] std::string wat()
{
    auto const quad = std::string_view { "(param i64 i64 i64 i64) (result i64 i64)" };
    auto const pair = std::string_view { "(param i64 i64) (result i64 i64)" };
    auto const operands = std::string_view { "local.get 0 local.get 1 local.get 2 local.get 3" };
    auto const aliased = std::string_view { "local.get 0 local.get 1 local.get 0 local.get 1" };
    auto const underLoad = [&](std::string_view arguments, std::string_view instruction) {
        return std::format("(func {}{}{} {} {}{})\n",
                           quad,
                           pressureLocals(),
                           pushedValues(),
                           arguments,
                           instruction,
                           foldedValues());
    };
    auto text = std::string { "(module\n" };
    text += std::format("(func {} {} i64.add128)\n", quad, operands);
    text += std::format("(func {} {} i64.sub128)\n", quad, operands);
    text += std::format("(func {} local.get 0 local.get 1 i64.mul_wide_s)\n", pair);
    text += std::format("(func {} local.get 0 local.get 1 i64.mul_wide_u)\n", pair);
    text += std::format("(func {} {} i64.add128)\n", pair, aliased);
    text += std::format("(func {} {} i64.sub128)\n", pair, aliased);
    text += std::format("(func {} local.get 0 local.get 0 i64.mul_wide_s)\n", pair);
    text += underLoad(operands, "i64.add128");
    text += underLoad(operands, "i64.sub128");
    text += underLoad("local.get 0 local.get 1", "i64.mul_wide_u");
    auto const ofConstantHigh = [&](std::string_view instruction, uint64_t high) {
        return std::format(
            "(func {} local.get 0 local.get 1 local.get 2 i64.const {} {})\n", quad, high, instruction);
    };
    text += ofConstantHigh("i64.add128", ZeroHigh);
    text += ofConstantHigh("i64.add128", ByteHigh);
    text += ofConstantHigh("i64.sub128", OnesHigh);
    text += ofConstantHigh("i64.sub128", WideHigh);
    // wide-bignum-mul's column: (high, low) = a × b + c + d, each word added with a high half of 0.
    text += std::format("(func {} (local i64 i64)"
                        " local.get 0 local.get 1 i64.mul_wide_u local.set 5 local.set 4"
                        " local.get 4 local.get 5 local.get 2 i64.const 0 i64.add128 local.set 5 local.set 4"
                        " local.get 4 local.get 5 local.get 3 i64.const 0 i64.add128)\n",
                        quad);
    return text + ")";
}

/// What a pressure function xors its low half with, for a first parameter of @p first: the LiveAcross
/// values' sum and each of them.
[[nodiscard]] uint64_t pushedXor(uint64_t first)
{
    auto sum = uint64_t { 0 };
    auto folded = uint64_t { 0 };
    for (auto const value: std::views::iota(std::size_t { 1 }, LiveAcross + 1))
    {
        sum += first ^ (value * 0x9E37'79B9);
        folded ^= first ^ (value * 0x9E37'79B9);
    }
    return sum ^ folded;
}

/// The CPU feature sets the code is compiled with: none, and every feature this CPU has, so that both a
/// gated row (x86-64's mulx) and the baseline it falls back to run.
[[nodiscard]] std::vector<CpuFeatures> featureSetsOfThisCpu()
{
    auto const cpu = isoline::execution::HostCpuFeatureProbe {}.features();
    auto sets = std::vector<CpuFeatures> { CpuFeatures {} };
    if (cpu != CpuFeatures {})
        sets.push_back(cpu);
    return sets;
}

/// The results a call returns @p halves as: their bits, low half first.
[[nodiscard]] std::vector<uint64_t> resultsOf(Halves const& halves)
{
    return { halves[0], halves[1] };
}

/// The arguments @p values.
[[nodiscard]] std::vector<Value> argumentsOf(std::span<uint64_t const> values)
{
    auto arguments = std::vector<Value> {};
    for (auto const value: values)
        arguments.emplace_back(I64 { value });
    return arguments;
}

/// The results of @p function on @p instance for @p values, which must return i64s: their bits.
[[nodiscard]] std::vector<uint64_t> callOf(CompiledInstance& instance,
                                           Case function,
                                           std::span<uint64_t const> values)
{
    auto const results = instance.call(static_cast<uint32_t>(function), argumentsOf(values));
    REQUIRE(results.has_value());
    auto bits = std::vector<uint64_t> {};
    for (auto const& result: *results)
    {
        auto const* const value = std::get_if<I64>(&result);
        REQUIRE(value != nullptr);
        bits.push_back(value->bits);
    }
    return bits;
}

} // namespace

TEST_CASE("WideArithmetic.loweringsMatchNumerics")
{
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto const module = moduleOf(wat());
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        for (auto const features: featureSetsOfThisCpu())
        {
            auto const host = hostConfig(mode, features);
            auto created = CompiledInstance::create(
                module, CompileConfig { host.target, host.mode, SpectreGuard::Enabled, host.limits });
            REQUIRE(created.has_value());
            auto& instance = **created;
            for (auto const a: Edges)
                for (auto const b: Edges)
                {
                    CAPTURE(mode, features == CpuFeatures {}, a, b);
                    auto const pair = std::array { a, b };
                    CHECK(callOf(instance, Case::MulSigned, pair)
                          == resultsOf(isoline::numerics::mulWideS(a, b)));
                    CHECK(callOf(instance, Case::MulUnsigned, pair)
                          == resultsOf(isoline::numerics::mulWideU(a, b)));
                    CHECK(callOf(instance, Case::AddAliased, pair)
                          == resultsOf(isoline::numerics::add128(Halves { a, b }, Halves { a, b })));
                    CHECK(callOf(instance, Case::SubSelf, pair) == resultsOf(Halves { 0, 0 }));
                    CHECK(callOf(instance, Case::SquareSigned, std::array { a, a })
                          == resultsOf(isoline::numerics::mulWideS(a, a)));
                    auto const product = isoline::numerics::mulWideU(a, b);
                    CHECK(callOf(instance,
                                 Case::MulUnderLoad,
                                 std::array { a, b, uint64_t { 0 }, uint64_t { 0 } })
                          == resultsOf(Halves { product[0] ^ pushedXor(a), product[1] }));
                    for (auto const c: Edges)
                        for (auto const d: Edges)
                        {
                            CAPTURE(c, d);
                            auto const quad = std::array { a, b, c, d };
                            auto const sum = isoline::numerics::add128(Halves { a, b }, Halves { c, d });
                            auto const difference =
                                isoline::numerics::sub128(Halves { a, b }, Halves { c, d });
                            CHECK(callOf(instance, Case::Add, quad) == resultsOf(sum));
                            CHECK(callOf(instance, Case::Sub, quad) == resultsOf(difference));
                            CHECK(callOf(instance, Case::AddUnderLoad, quad)
                                  == resultsOf(Halves { sum[0] ^ pushedXor(a), sum[1] }));
                            CHECK(callOf(instance, Case::SubUnderLoad, quad)
                                  == resultsOf(Halves { difference[0] ^ pushedXor(a), difference[1] }));
                            auto const column = isoline::numerics::add128(
                                isoline::numerics::add128(isoline::numerics::mulWideU(a, b), Halves { c, 0 }),
                                Halves { d, 0 });
                            CHECK(callOf(instance, Case::Column, quad) == resultsOf(column));
                        }
                    for (auto const c: Edges)
                    {
                        CAPTURE(c);
                        auto const quad = std::array { a, b, c, uint64_t { 0 } };
                        auto const left = Halves { a, b };
                        CHECK(callOf(instance, Case::AddZeroHigh, quad)
                              == resultsOf(isoline::numerics::add128(left, Halves { c, ZeroHigh })));
                        CHECK(callOf(instance, Case::AddByteHigh, quad)
                              == resultsOf(isoline::numerics::add128(left, Halves { c, ByteHigh })));
                        CHECK(callOf(instance, Case::SubOnesHigh, quad)
                              == resultsOf(isoline::numerics::sub128(left, Halves { c, OnesHigh })));
                        CHECK(callOf(instance, Case::SubWideHigh, quad)
                              == resultsOf(isoline::numerics::sub128(left, Halves { c, WideHigh })));
                    }
                }
        }
}
