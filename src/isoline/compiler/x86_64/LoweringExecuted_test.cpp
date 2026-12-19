// SPDX-License-Identifier: Apache-2.0
// The x86-64 lowerings run, not read: modules compiled through every stage and called through the entry
// trampoline (execution/testing/CompileOne.hpp), their results compared bit for bit with numerics::, the
// kernels both interpreters run, and their traps and steps with the reference interpreter's.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/runtime/testing/StackAddress.hpp>

using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::Interruption;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::runtime::Abrupt;
using isoline::runtime::F32;
using isoline::runtime::F64;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

constexpr auto Deterministic = isoline::runtime::ExecutionMode::Deterministic;

/// The features whose rows a lowering test runs both with and without: SSE4.1 (the inline roundss/roundsd
/// rows against their FloatRound fallback) and BMI2 (rorx against rol and ror).
constexpr auto GatedFeatures =
    std::to_array<CpuFeature>({ CpuFeature::Sse41, CpuFeature::Bmi1, CpuFeature::Bmi2 });

/// The feature sets a lowering runs under on this CPU: the baseline, and each of GatedFeatures the CPU has,
/// alone, so that both a gated row and its fallback run.
[[nodiscard]] std::vector<CpuFeatures> featureSetsOfThisCpu()
{
    auto sets = std::vector<CpuFeatures> { CpuFeatures {} };
    auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
    for (auto const feature: GatedFeatures)
        if (host.contains(feature))
            sets.push_back(CpuFeatures {}.with(feature));
    return sets;
}

/// The f32 edges of min and max: both zeros, both ones, both infinities, a quiet and a signalling NaN.
constexpr auto F32Edges = std::to_array<uint32_t>({ 0x0000'0000,
                                                    0x8000'0000,
                                                    0x3f80'0000,
                                                    0xbf80'0000,
                                                    0x7f80'0000,
                                                    0xff80'0000,
                                                    0x7fc0'0000,
                                                    0x7fa0'0000 });

/// @copydoc F32Edges
constexpr auto F64Edges = std::to_array<uint64_t>({ 0x0000'0000'0000'0000,
                                                    0x8000'0000'0000'0000,
                                                    0x3ff0'0000'0000'0000,
                                                    0xbff0'0000'0000'0000,
                                                    0x7ff0'0000'0000'0000,
                                                    0xfff0'0000'0000'0000,
                                                    0x7ff8'0000'0000'0000,
                                                    0x7ff4'0000'0000'0000 });

/// Every lowering Review Focus 2 names, one function each, by code index.
constexpr auto FloatModule = std::string_view { R"((module
  (func (param f32 f32) (result f32) (f32.min (local.get 0) (local.get 1)))
  (func (param f32 f32) (result f32) (f32.max (local.get 0) (local.get 1)))
  (func (param f64 f64) (result f64) (f64.min (local.get 0) (local.get 1)))
  (func (param f64 f64) (result f64) (f64.max (local.get 0) (local.get 1)))
  (func (param f32) (result f32) (f32.nearest (local.get 0)))
  (func (param f64) (result f64) (f64.nearest (local.get 0)))
  (func (param f32) (result f32) (f32.ceil (local.get 0)))
  (func (param f64) (result f64) (f64.floor (local.get 0)))
  (func (param f32) (result f32) (f32.trunc (local.get 0)))
  (func (param f32) (result i32) (i32.trunc_f32_s (local.get 0)))
  (func (param i64) (result f32) (f32.convert_i64_u (local.get 0))))
)" };

/// The result of calling @p function of @p instance with @p arguments: its one value, or its trap.
[[nodiscard]] std::expected<Value, TrapCode> resultOf(CompiledInstance& instance,
                                                      uint32_t function,
                                                      std::vector<Value> const& arguments)
{
    auto const called = instance.call(function, arguments);
    if (!called)
    {
        auto const* trap = std::get_if<Trap>(&called.error());
        REQUIRE(trap != nullptr);
        return std::unexpected { trap->code };
    }
    REQUIRE(called->size() == 1);
    return called->front();
}

/// What numerics:: gives for a trapping truncation of @p value: its value, or its trap.
[[nodiscard]] std::expected<Value, TrapCode> truncated(uint32_t value)
{
    auto const result = isoline::numerics::truncTrapping<I32, int32_t>(F32 { .bits = value });
    if (!result)
        return std::unexpected { result.error().code };
    return Value { *result };
}

} // namespace

TEST_CASE("Lowering.loweringsMatchTheReference")
{
    // Review Focus 2, executed: every float lowering whose corners differ between instruction sets, in
    // Deterministic mode, gives numerics::'s bits, with and without SSE4.1.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    namespace numerics = isoline::numerics;
    for (auto const features: featureSetsOfThisCpu())
    {
        CAPTURE(features.contains(CpuFeature::Sse41));
        auto created = CompiledInstance::create(moduleOf(FloatModule), hostConfig(Deterministic, features));
        REQUIRE(created.has_value());
        auto& instance = **created;
        // min and max over every pair of edges.
        {
            for (auto const a: F32Edges)
                for (auto const b: F32Edges)
                {
                    CAPTURE(a, b);
                    auto const arguments = std::vector<Value> { F32 { .bits = a }, F32 { .bits = b } };
                    CHECK(resultOf(instance, 0, arguments) == Value { numerics::fmin(F32 { a }, F32 { b }) });
                    CHECK(resultOf(instance, 1, arguments) == Value { numerics::fmax(F32 { a }, F32 { b }) });
                }
            for (auto const a: F64Edges)
                for (auto const b: F64Edges)
                {
                    CAPTURE(a, b);
                    auto const arguments = std::vector<Value> { F64 { .bits = a }, F64 { .bits = b } };
                    CHECK(resultOf(instance, 2, arguments) == Value { numerics::fmin(F64 { a }, F64 { b }) });
                    CHECK(resultOf(instance, 3, arguments) == Value { numerics::fmax(F64 { a }, F64 { b }) });
                }
        }
        // Rounding: ties, both zeros, the edges.
        {
            for (auto const value:
                 { 0.5, 1.5, 2.5, -0.5, -1.5, -2.5, 0.49999997, 8388607.5, -0.0, 0.0, 1e30 })
            {
                CAPTURE(value);
                auto const single = F32 { .bits = std::bit_cast<uint32_t>(static_cast<float>(value)) };
                auto const doubled = F64 { .bits = std::bit_cast<uint64_t>(value) };
                CHECK(resultOf(instance, 4, { single }) == Value { numerics::nearest(single) });
                CHECK(resultOf(instance, 5, { doubled }) == Value { numerics::nearest(doubled) });
                CHECK(resultOf(instance, 6, { single }) == Value { numerics::ceil(single) });
                CHECK(resultOf(instance, 7, { doubled }) == Value { numerics::floor(doubled) });
                CHECK(resultOf(instance, 8, { single }) == Value { numerics::trunc(single) });
            }
            for (auto const bits: F32Edges)
            {
                CAPTURE(bits);
                CHECK(resultOf(instance, 4, { F32 { .bits = bits } })
                      == Value { numerics::nearest(F32 { bits }) });
            }
        }
        // i32.trunc_f32_s at its edges.
        {
            // 2^31 − 128 (the largest f32 below 2^31), 2^31, −2^31, −2^31 − 256, a NaN, ±0.9 and both
            // infinities.
            for (auto const bits: std::to_array<uint32_t>({ 0x4eff'ffff,
                                                            0x4f00'0000,
                                                            0xcf00'0000,
                                                            0xcf00'0001,
                                                            0x7fc0'0000,
                                                            0x3f66'6666,
                                                            0xbf66'6666,
                                                            0x7f80'0000,
                                                            0xff80'0000 }))
            {
                CAPTURE(bits);
                CHECK(resultOf(instance, 9, { F32 { .bits = bits } }) == truncated(bits));
            }
        }
        // f32.convert_i64_u past 2^63 and at 2^24 + 1.
        {
            for (auto const value: std::to_array<uint64_t>({ (uint64_t { 1 } << 63U) + 1,
                                                             ~uint64_t { 0 },
                                                             (uint64_t { 1 } << 24U) + 1,
                                                             (uint64_t { 1 } << 63U),
                                                             0 }))
            {
                CAPTURE(value);
                CHECK(resultOf(instance, 10, { I64 { .bits = value } })
                      == Value { numerics::convert<F32, uint64_t>(I64 { value }) });
            }
        }
    }
}

TEST_CASE("Lowering.unsignedDivisionsByConstantsMatchTheDivide")
{
    // i32.div_u and i32.rem_u by a constant, strength-reduced (machine/ConstantDivision.hpp), executed: one
    // divisor of every plan (a shift at 1, 8 and 2^31; an immediate multiplier; one past INT32_MAX in a
    // register; a 33-bit multiplier; the largest shifts) over the dividends where a quotient changes, and
    // the dividend arriving as the sum of two parameters, so that it is an I32 computed in the function.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    constexpr auto Divisors = std::to_array<uint32_t>(
        { 1, 8, 0x8000'0000, 139'968, 1'000, 10, 3, 7, 641, 0x8000'0001, 0xffff'ffff });
    auto wat = std::string { "(module" };
    for (auto const divisor: Divisors)
        for (auto const operation: { "i32.div_u", "i32.rem_u" })
            wat += std::string { " (func (param i32 i32) (result i32) (" } + operation
                   + " (i32.add (local.get 0) (local.get 1)) (i32.const " + std::to_string(divisor) + "))) ";
    wat += ")";
    auto created =
        CompiledInstance::create(moduleOf(wat), hostConfig(isoline::runtime::ExecutionMode::Production, {}));
    REQUIRE(created.has_value());
    auto& instance = **created;
    for (auto const [index, divisor]: core::views::enumerate(Divisors))
    {
        auto dividends =
            std::vector<uint32_t> { 0, 1, 2, 0x7fff'ffff, 0x8000'0000, 0xffff'fffe, 0xffff'ffff };
        for (auto const multiple:
             { uint64_t { 1 }, uint64_t { 2 }, uint64_t { 3 }, uint64_t { 0xffff'ffff } / divisor })
            if (auto const product = multiple * divisor; product <= 0xffff'ffff)
                for (auto const delta: { -1, 0, 1 })
                    dividends.push_back(static_cast<uint32_t>(product + static_cast<uint64_t>(delta)));
        for (auto const dividend: dividends)
        {
            CAPTURE(divisor, dividend);
            // Split so that the sum wraps for the larger half: the add's 32 bits are the dividend.
            auto const arguments =
                std::vector<Value> { I32 { .bits = dividend + 0x9000'0000U }, I32 { .bits = 0x7000'0000U } };
            auto const function = static_cast<uint32_t>(index) * 2;
            CHECK(resultOf(instance, function, arguments) == Value { I32 { .bits = dividend / divisor } });
            CHECK(resultOf(instance, function + 1, arguments)
                  == Value { I32 { .bits = dividend % divisor } });
        }
    }
}

TEST_CASE("Lowering.rotatesByAConstantMatchTheReference")
{
    // i32/i64.rotl and rotr by a constant, executed under every feature set of this CPU (rorx with BMI2, rol
    // and ror without): every count a row's arithmetic treats apart (0, 1, the width − 1, the width, past it,
    // and a negative one, all modulo the width), the source live after the rotate (xor'd back in), over
    // values whose bits tell a left from a right rotate.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    constexpr auto Counts = std::to_array<int64_t>({ 0, 1, 7, 13, 31, 32, 33, 63, 64, 65, -1 });
    constexpr auto Values = std::to_array<uint64_t>({ 0,
                                                      1,
                                                      0x8000'0000'0000'0001U,
                                                      0x0123'4567'89ab'cdefU,
                                                      0xffff'ffff'ffff'ffffU,
                                                      0xf000'0000'8000'000fU });
    struct Row
    {
        std::string_view type;      ///< i32 or i64.
        std::string_view operation; ///< rotl or rotr.
    };
    constexpr auto Rows =
        std::to_array<Row>({ { "i32", "rotl" }, { "i32", "rotr" }, { "i64", "rotl" }, { "i64", "rotr" } });
    auto wat = std::string { "(module" };
    for (auto const& row: Rows)
        for (auto const count: Counts)
            wat +=
                std::format(" (func (param {0}) (result {0}) ({0}.xor ({0}.{1} (local.get 0) ({0}.const {2}))"
                            " (local.get 0)))",
                            row.type,
                            row.operation,
                            count);
    wat += ")";
    for (auto const features: featureSetsOfThisCpu())
    {
        CAPTURE(features.contains(CpuFeature::Bmi2));
        auto created = CompiledInstance::create(
            moduleOf(wat), hostConfig(isoline::runtime::ExecutionMode::Production, features));
        REQUIRE(created.has_value());
        auto& instance = **created;
        auto function = uint32_t { 0 };
        for (auto const& row: Rows)
            for (auto const count: Counts)
            {
                for (auto const value: Values)
                {
                    CAPTURE(row.type, row.operation, count, value);
                    auto const left = row.operation == "rotl";
                    if (row.type == "i32")
                    {
                        auto const bits = static_cast<uint32_t>(value);
                        auto const shift = static_cast<int>(count % 32);
                        auto const rotated = left ? std::rotl(bits, shift) : std::rotr(bits, shift);
                        CHECK(resultOf(instance, function, { I32 { .bits = bits } })
                              == Value { I32 { .bits = rotated ^ bits } });
                    }
                    else
                    {
                        auto const shift = static_cast<int>(count % 64);
                        auto const rotated = left ? std::rotl(value, shift) : std::rotr(value, shift);
                        CHECK(resultOf(instance, function, { I64 { .bits = value } })
                              == Value { I64 { .bits = rotated ^ value } });
                    }
                }
                ++function;
            }
    }
}

TEST_CASE("Lowering.andsOfANotMatchTheReference")
{
    // An and of a not, the not either operand and its all-ones constant either side, executed under every
    // feature set of this CPU (andn with BMI1, xor and and without), both operands live after it (added back
    // in), over values whose bits tell which operand was complemented.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    constexpr auto Values = std::to_array<uint64_t>({ 0,
                                                      1,
                                                      0x8000'0000'0000'0001U,
                                                      0x0123'4567'89ab'cdefU,
                                                      0xffff'ffff'ffff'ffffU,
                                                      0xf0f0'0000'ffff'0f0fU });
    struct Row
    {
        std::string_view type;        ///< i32 or i64.
        std::string_view conjunction; ///< The and: of not a and b, in some spelling.
    };
    constexpr auto Rows = std::to_array<Row>({
        { "i32", "(i32.and (i32.xor (local.get 0) (i32.const -1)) (local.get 1))" },
        { "i32", "(i32.and (local.get 1) (i32.xor (i32.const -1) (local.get 0)))" },
        { "i64", "(i64.and (i64.xor (local.get 0) (i64.const -1)) (local.get 1))" },
        { "i64", "(i64.and (local.get 1) (i64.xor (i64.const -1) (local.get 0)))" },
    });
    auto wat = std::string { "(module" };
    for (auto const& row: Rows)
        wat += std::format(
            " (func (param {0} {0}) (result {0}) ({0}.xor {1} ({0}.add (local.get 0) (local.get 1))))",
            row.type,
            row.conjunction);
    wat += ")";
    for (auto const features: featureSetsOfThisCpu())
    {
        CAPTURE(features.contains(CpuFeature::Bmi1));
        auto created = CompiledInstance::create(
            moduleOf(wat), hostConfig(isoline::runtime::ExecutionMode::Production, features));
        REQUIRE(created.has_value());
        auto& instance = **created;
        for (auto const [function, row]: core::views::enumerate(Rows))
            for (auto const a: Values)
                for (auto const b: Values)
                {
                    CAPTURE(row.conjunction, a, b);
                    if (row.type == "i32")
                    {
                        auto const x = static_cast<uint32_t>(a);
                        auto const y = static_cast<uint32_t>(b);
                        CHECK(resultOf(instance,
                                       static_cast<uint32_t>(function),
                                       { I32 { .bits = x }, I32 { .bits = y } })
                              == Value { I32 { .bits = (~x & y) ^ (x + y) } });
                    }
                    else
                        CHECK(resultOf(instance,
                                       static_cast<uint32_t>(function),
                                       { I64 { .bits = a }, I64 { .bits = b } })
                              == Value { I64 { .bits = (~a & b) ^ (a + b) } });
                }
    }
}

TEST_CASE("Lowering.andsWithAConstantTestedMatchTheReference")
{
    // A branch and a select on an and with a constant, or on its zero test, as test x, imm (testedAndOf()),
    // executed: masks of the sign bit and of high bits, whose immediates sign-extend, over values that set
    // and clear each of them.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    struct Row
    {
        std::string_view type; ///< i32 or i64.
        int64_t mask;          ///< The and's constant.
        bool zeroTest;         ///< Whether the condition is the and's zero test.
    };
    constexpr auto Rows = std::to_array<Row>({ { "i32", 15, false },
                                               { "i32", 15, true },
                                               { "i32", std::numeric_limits<int32_t>::min(), false },
                                               { "i32", std::numeric_limits<int32_t>::min(), true },
                                               { "i64", -16, true },
                                               { "i64", 0x7fff'ffff, true },
                                               { "i64", std::numeric_limits<int32_t>::min(), true } });
    auto wat = std::string { "(module" };
    for (auto const& row: Rows)
    {
        auto const masked = std::format("({0}.and (local.get 0) ({0}.const {1}))", row.type, row.mask);
        // An i64's condition is its zero test: br_if and select read an i32.
        auto const condition = row.zeroTest ? std::format("({}.eqz {})", row.type, masked) : masked;
        // The branch's: br_if out with 1, else 2. The select's: 3 or 4.
        wat += std::format(" (func (param {0}) (result i32) (block (br_if 0 {1}) (return (i32.const 2)))"
                           " (i32.const 1))",
                           row.type,
                           condition);
        wat += std::format(
            " (func (param {0}) (result i32) (select (i32.const 3) (i32.const 4) {1}))", row.type, condition);
    }
    wat += ")";
    auto created =
        CompiledInstance::create(moduleOf(wat), hostConfig(isoline::runtime::ExecutionMode::Production, {}));
    REQUIRE(created.has_value());
    auto& instance = **created;
    constexpr auto Values = std::to_array<uint64_t>({ 0,
                                                      1,
                                                      0x10,
                                                      0x7fff'ffffU,
                                                      0x8000'0000U,
                                                      0xffff'fff0U,
                                                      0x1'0000'0000U,
                                                      0x8000'0000'0000'0000U,
                                                      0xffff'ffff'ffff'ffffU });
    for (auto const [index, row]: core::views::enumerate(Rows))
        for (auto const value: Values)
        {
            CAPTURE(row.type, row.mask, row.zeroTest, value);
            auto const isI32 = row.type == "i32";
            auto const bits =
                isI32 ? (value & static_cast<uint32_t>(row.mask)) : (value & static_cast<uint64_t>(row.mask));
            auto const taken = (bits != 0) != row.zeroTest;
            auto const argument = isI32 ? Value { I32 { .bits = static_cast<uint32_t>(value) } }
                                        : Value { I64 { .bits = value } };
            auto const function = static_cast<uint32_t>(index) * 2;
            CHECK(resultOf(instance, function, { argument }) == Value { I32 { .bits = taken ? 1U : 2U } });
            CHECK(resultOf(instance, function + 1, { argument })
                  == Value { I32 { .bits = taken ? 3U : 4U } });
        }
}

TEST_CASE("Lowering.switchesOnABoundedIndexMatchTheReference")
{
    // br_table of four targets and a fallback, each returning its number, on an index its operation bounds
    // within the table's five entries, the fallback's last (x & 3, x rem_u 4, x >> 30, x & 4, x rem_u 5: no
    // guard) and on one it does not (x & 7: the clamp), executed over values that reach every target and the
    // fallback.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    struct Row
    {
        std::string_view index;          ///< The index's expression of local 0.
        uint32_t (*reference)(uint32_t); ///< What it computes.
    };
    constexpr auto Rows = std::to_array<Row>({
        { "(i32.and (local.get 0) (i32.const 3))", [](uint32_t x) { return x & 3U; } },
        { "(i32.rem_u (local.get 0) (i32.const 4))", [](uint32_t x) { return x % 4U; } },
        { "(i32.shr_u (local.get 0) (i32.const 30))", [](uint32_t x) { return x >> 30U; } },
        { "(i32.and (local.get 0) (i32.const 4))", [](uint32_t x) { return x & 4U; } },
        { "(i32.rem_u (local.get 0) (i32.const 5))", [](uint32_t x) { return x % 5U; } },
        { "(i32.and (local.get 0) (i32.const 7))", [](uint32_t x) { return x & 7U; } },
    });
    constexpr auto Values = std::to_array<uint32_t>(
        { 0, 1, 2, 3, 4, 5, 6, 7, 0x4000'0000U, 0x8000'0001U, 0xC000'0002U, 0xFFFF'FFFFU });
    auto wat = std::string { "(module" };
    for (auto const& row: Rows)
        wat += std::format(" (func (param i32) (result i32) (block (block (block (block (block"
                           " (br_table 0 1 2 3 4 {}))"
                           " (return (i32.const 0))) (return (i32.const 1))) (return (i32.const 2)))"
                           " (return (i32.const 3))) (i32.const 4))",
                           row.index);
    wat += ")";
    auto created =
        CompiledInstance::create(moduleOf(wat), hostConfig(isoline::runtime::ExecutionMode::Production, {}));
    REQUIRE(created.has_value());
    auto& instance = **created;
    for (auto const [function, row]: core::views::enumerate(Rows))
        for (auto const value: Values)
        {
            CAPTURE(row.index, value);
            auto const target = std::min(row.reference(value), 4U);
            CHECK(resultOf(instance, static_cast<uint32_t>(function), { I32 { .bits = value } })
                  == Value { I32 { .bits = target } });
        }
}

TEST_CASE("Lowering.addsOfAShiftedIndexMatchTheReference")
{
    // An add of a shl by 1, 2 or 3 as one lea with a scaled index (ScaledIndexAdd), executed, the shl either
    // operand: the sum wraps in its width as the add and the shift would, the high bits of an i32's operands
    // shifted out, and an i32's result zero-extended.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    struct Row
    {
        std::string_view type; ///< i32 or i64.
        uint32_t count;        ///< The shl's count.
        bool shiftFirst;       ///< Whether the shl is the add's first operand.
    };
    constexpr auto Rows = std::to_array<Row>({ { "i32", 1, false },
                                               { "i32", 2, true },
                                               { "i32", 3, false },
                                               { "i32", 35, false },
                                               { "i64", 1, true },
                                               { "i64", 3, false },
                                               { "i64", 66, false } });
    auto wat = std::string { "(module" };
    for (auto const& row: Rows)
    {
        auto const shifted = std::format("({0}.shl (local.get 1) ({0}.const {1}))", row.type, row.count);
        wat += std::format(" (func (param {0} {0}) (result {0}) ({0}.add {1} {2}))",
                           row.type,
                           row.shiftFirst ? shifted : std::string { "(local.get 0)" },
                           row.shiftFirst ? std::string { "(local.get 0)" } : shifted);
    }
    wat += ")";
    auto created =
        CompiledInstance::create(moduleOf(wat), hostConfig(isoline::runtime::ExecutionMode::Production, {}));
    REQUIRE(created.has_value());
    auto& instance = **created;
    constexpr auto Values = std::to_array<uint64_t>(
        { 0, 1, 0x7fff'ffffU, 0x8000'0001U, 0xffff'ffffU, 0x0123'4567'89ab'cdefU, 0xffff'ffff'ffff'ffffU });
    for (auto const [function, row]: core::views::enumerate(Rows))
        for (auto const a: Values)
            for (auto const b: Values)
            {
                CAPTURE(row.type, row.count, row.shiftFirst, a, b);
                if (row.type == "i32")
                {
                    auto const sum =
                        static_cast<uint32_t>(a) + (static_cast<uint32_t>(b) << (row.count % 32));
                    CHECK(resultOf(instance,
                                   static_cast<uint32_t>(function),
                                   { I32 { .bits = static_cast<uint32_t>(a) },
                                     I32 { .bits = static_cast<uint32_t>(b) } })
                          == Value { I32 { .bits = sum } });
                }
                else
                {
                    auto const sum = a + (b << (row.count % 64));
                    CHECK(resultOf(instance,
                                   static_cast<uint32_t>(function),
                                   { I64 { .bits = a }, I64 { .bits = b } })
                          == Value { I64 { .bits = sum } });
                }
            }
}

TEST_CASE("Lowering.sharedZeroExtensionsStayAsTheyWere")
{
    // A block zero-extends a register once and reads the copy wherever it needs the high half zero
    // (RecentZeroExtensions); a remainder by a constant writes over that copy, which the block then forgets,
    // or over a copy of a dividend whose high half is zero already, never the dividend itself. Executed, each
    // a remainder and a quotient of one dividend: a parameter after an access through it (the words at 0 … 12
    // are 100 … 103), and a sum, which a 32-bit lea zero-extended, read again after its remainder.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    auto created = CompiledInstance::create(moduleOf(R"(
        (module (memory 1)
          (data (i32.const 0) "\64\00\00\00\65\00\00\00\66\00\00\00\67\00\00\00")
          (func (param i32) (result i32)
            (i32.add (i32.add (i32.load (local.get 0)) (i32.rem_u (local.get 0) (i32.const 3)))
                     (i32.div_u (local.get 0) (i32.const 7))))
          (func (param i32) (result i32) (local i32)
            (local.set 1 (i32.add (local.get 0) (local.get 0)))
            (i32.add (i32.rem_u (local.get 1) (i32.const 3)) (i32.div_u (local.get 1) (i32.const 7)))))
    )"),
                                            hostConfig(isoline::runtime::ExecutionMode::Production, {}));
    REQUIRE(created.has_value());
    auto& instance = **created;
    for (auto const address: std::to_array<uint32_t>({ 0, 4, 8, 12 }))
    {
        CAPTURE(address);
        auto const sum = address * 2;
        CHECK(resultOf(instance, 0, { I32 { .bits = address } })
              == Value { I32 { .bits = (100 + (address / 4)) + (address % 3) + (address / 7) } });
        CHECK(resultOf(instance, 1, { I32 { .bits = address } })
              == Value { I32 { .bits = (sum % 3) + (sum / 7) } });
    }
}

TEST_CASE("Lowering.storesOfConstantsWriteTheirBytes")
{
    // A store of a constant through its immediate form, executed: each writes exactly its bytes of the
    // constant over a word of ones, read back whole: a byte's low 8 bits (511 is 0xff), a 32-bit store's low
    // 32 (of i64 2^40 + 5), a 64-bit store's sign-extended immediate (-7), and one past it in a register.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    struct Row
    {
        std::string_view store; ///< The store of the constant at address 0.
        uint64_t word;          ///< The word at address 0 after it.
    };
    constexpr auto Rows = std::to_array<Row>({
        { "(i32.store8 (i32.const 0) (i32.const 511))", 0xffff'ffff'ffff'ffffU },
        { "(i32.store8 (i32.const 0) (i32.const 0))", 0xffff'ffff'ffff'ff00U },
        { "(i32.store (i32.const 0) (i32.const 0x12345678))", 0xffff'ffff'1234'5678U },
        { "(i64.store32 (i32.const 0) (i64.const 0x10000000005))", 0xffff'ffff'0000'0005U },
        { "(i64.store (i32.const 0) (i64.const -7))", 0xffff'ffff'ffff'fff9U },
        { "(i64.store (i32.const 0) (i64.const 0x10000000000))", 0x0000'0100'0000'0000U },
    });
    auto wat = std::string { "(module (memory 1)" };
    for (auto const& row: Rows)
        wat += std::string { " (func (result i64) (i64.store (i32.const 0) (i64.const -1)) " }
               + std::string { row.store } + " (i64.load (i32.const 0)))";
    wat += ")";
    auto created =
        CompiledInstance::create(moduleOf(wat), hostConfig(isoline::runtime::ExecutionMode::Production, {}));
    REQUIRE(created.has_value());
    auto& instance = **created;
    for (auto const [index, row]: core::views::enumerate(Rows))
    {
        CAPTURE(row.store);
        CHECK(resultOf(instance, static_cast<uint32_t>(index), {}) == Value { I64 { .bits = row.word } });
    }
}

TEST_CASE("Lowering.indicesThatWrapAddressTheirLowHalf")
{
    // An I32 index is its low 32 bits: each operation below wraps past 2^32 to address 8, where a marker is
    // stored, executed. The ones a 32-bit form wrote (the lea of an add, a shift, a sub, a multiply) are not
    // zero-extended again before the bounds check, so a high half left in the register would address past the
    // memory and trap.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    struct Row
    {
        std::string_view load; ///< The load, of parameters 0 and 1.
        uint32_t first;        ///< Parameter 0.
        uint32_t second;       ///< Parameter 1.
    };
    constexpr auto Rows = std::to_array<Row>({
        { "(i64.load (i32.add (local.get 0) (local.get 1)))", 0xffff'ffffU, 9 },
        { "(i64.load (i32.add (local.get 0) (i32.const 9)))", 0xffff'ffffU, 0 },
        { "(i64.load offset=4 (i32.add (local.get 0) (local.get 1)))", 0xffff'ffffU, 5 },
        { "(i64.load (i32.shl (local.get 0) (local.get 1)))", 0x4000'0002U, 2 },
        { "(i64.load (i32.sub (local.get 0) (local.get 1)))", 3, 0xffff'fffbU },
        { "(i64.load (i32.mul (local.get 0) (local.get 1)))", 0x8000'0004U, 2 },
    });
    constexpr auto Marker = uint64_t { 0x1122'3344'5566'7788U };
    auto wat = std::string { "(module (memory 1)" };
    for (auto const& row: Rows)
        wat += std::format(" (func (param i32 i32) (result i64) (i64.store (i32.const 8) (i64.const {})) {})",
                           Marker,
                           row.load);
    wat += ")";
    auto created =
        CompiledInstance::create(moduleOf(wat), hostConfig(isoline::runtime::ExecutionMode::Production, {}));
    REQUIRE(created.has_value());
    auto& instance = **created;
    for (auto const [index, row]: core::views::enumerate(Rows))
    {
        CAPTURE(row.load);
        auto const arguments = std::vector<Value> { I32 { .bits = row.first }, I32 { .bits = row.second } };
        CHECK(resultOf(instance, static_cast<uint32_t>(index), arguments)
              == Value { I64 { .bits = Marker } });
    }
}

TEST_CASE("Lowering.foldedFloatOrderingsBranchAndSelectAsCompared")
{
    // Each float comparison read by a branch (if) and by a select, executed on ordered, equal, signed-zero
    // and NaN operands: the folded ucomis and condition give what the comparison gives, false for every
    // ordering with a NaN, eq and ne (not folded) alike.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    struct Row
    {
        std::string_view name; ///< The comparison, as the text format spells it without its type.
        bool (*compare)(double, double);
    };
    constexpr auto Rows = std::to_array<Row>({
        { "lt", [](double a, double b) { return a < b; } },
        { "gt", [](double a, double b) { return a > b; } },
        { "le", [](double a, double b) { return a <= b; } },
        { "ge", [](double a, double b) { return a >= b; } },
        { "eq", [](double a, double b) { return a == b; } },
        { "ne", [](double a, double b) { return a != b; } },
    });
    constexpr auto Nan = std::numeric_limits<double>::quiet_NaN();
    constexpr auto Pairs = std::to_array<std::pair<double, double>>({ { 1.0, 2.0 },
                                                                      { 2.0, 1.0 },
                                                                      { 1.5, 1.5 },
                                                                      { -0.0, 0.0 },
                                                                      { Nan, 1.0 },
                                                                      { 1.0, Nan },
                                                                      { Nan, Nan } });
    auto wat = std::string { "(module" };
    for (auto const type: { "f32", "f64" })
        for (auto const& row: Rows)
            wat += std::format(" (func (param {0} {0}) (result i32) (if (result i32) ({0}.{1} (local.get 0) "
                               "(local.get 1)) (then (i32.const 1)) (else (i32.const 0))))"
                               " (func (param {0} {0}) (result i32) (select (i32.const 1) (i32.const 0) "
                               "({0}.{1} (local.get 0) (local.get 1))))",
                               type,
                               row.name);
    wat += ")";
    auto created =
        CompiledInstance::create(moduleOf(wat), hostConfig(isoline::runtime::ExecutionMode::Production, {}));
    REQUIRE(created.has_value());
    auto& instance = **created;
    auto function = uint32_t { 0 };
    for (auto const isSingle: { true, false })
        for (auto const& row: Rows)
        {
            for (auto const user: { "if", "select" })
                for (auto const& [a, b]: Pairs)
                {
                    CAPTURE(isSingle, row.name, user, a, b);
                    auto const arguments =
                        isSingle
                            ? std::vector<Value> { F32 { .bits =
                                                             std::bit_cast<uint32_t>(static_cast<float>(a)) },
                                                   F32 { .bits = std::bit_cast<uint32_t>(
                                                             static_cast<float>(b)) } }
                            : std::vector<Value> { F64 { .bits = std::bit_cast<uint64_t>(a) },
                                                   F64 { .bits = std::bit_cast<uint64_t>(b) } };
                    auto const expected = I32 { .bits = row.compare(a, b) ? 1U : 0U };
                    CHECK(resultOf(
                              instance, function + (std::string_view { user } == "if" ? 0U : 1U), arguments)
                          == Value { expected });
                }
            function += 2;
        }
}

TEST_CASE("Lowering.switchTakesEveryIndexToItsTarget")
{
    // A br_table of 2'000 entries, its first to one block, the 1'998 between to another (one edge, which they
    // share), its last to a third, and its default to the end, executed in both modes: index 0, 1, the last,
    // the count (the first past the table, so the default) and two far out of range (a negative i32 and its
    // largest unsigned value), each to its target, with the Spectre clamp on.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    constexpr auto Entries = uint32_t { 2'000 };
    auto labels = std::string { " $zero" };
    for ([[maybe_unused]] auto const entry: std::views::iota(uint32_t { 1 }, Entries - 1))
        labels += " $one";
    labels += " $last $default";
    auto const wat = "(module (func (param i32) (result i32)"
                     " (block $default (block $last (block $one (block $zero"
                     "   (br_table"
                     + labels
                     + " (local.get 0)))"
                       "  (return (i32.const 100)))"
                       " (return (i32.const 101)))"
                       " (return (i32.const 102)))"
                       " (i32.const 103)))";
    struct Taken
    {
        uint32_t index;
        uint32_t result;
    };
    for (auto const mode: { isoline::runtime::ExecutionMode::Production, Deterministic })
    {
        auto created = CompiledInstance::create(moduleOf(wat), hostConfig(mode, {}));
        REQUIRE(created.has_value());
        for (auto const [index, result]: { Taken { 0, 100 },
                                           Taken { 1, 101 },
                                           Taken { Entries - 1, 102 },
                                           Taken { Entries, 103 },
                                           Taken { 0x8000'0000, 103 },
                                           Taken { 0xFFFF'FFFF, 103 } })
        {
            CAPTURE(index);
            CHECK(resultOf(**created, 0, { I32 { .bits = index } }) == Value { I32 { .bits = result } });
        }
    }
}

TEST_CASE("Lowering.trapsInLoopsChargeTheReferenceSteps")
{
    // A trap site stores the step countdown only as it traps (trapCountdown): each trap below comes after the
    // loop's polls changed the countdown, so a site that stored a stale one, or none, would charge the store
    // other steps than the reference does.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    struct Row
    {
        std::string_view name;
        std::string_view wat;
        Trap trap;
    };
    for (auto const& [name, wat, trap]: std::to_array<Row>({
             { "a store past the memory's end",
               "(module (memory 1) (func (local i32) (loop (i32.store (local.get 0) (i32.const 1))"
               " (local.set 0 (i32.add (local.get 0) (i32.const 4096))) (br 0))))",
               Trap { TrapCode::OutOfBoundsMemoryAccess } },
             { "a division by zero",
               "(module (func (local i32) (loop (drop (i32.div_u (i32.const 7) (i32.sub (i32.const 50)"
               " (local.get 0)))) (local.set 0 (i32.add (local.get 0) (i32.const 1))) (br 0))))",
               Trap { TrapCode::IntegerDivideByZero } },
             { "an undefined element",
               "(module (type $t (func)) (table 2 funcref) (elem (i32.const 0) $g $g) (func $f (local i32)"
               " (loop (call_indirect (type $t) (local.get 0)) (local.set 0 (i32.add (local.get 0)"
               " (i32.const 1))) (br 0))) (func $g))",
               Trap { TrapCode::UndefinedElement, 2 } },
             { "unreachable after the loop",
               "(module (func (local i32) (loop (local.set 0 (i32.add (local.get 0) (i32.const 1)))"
               " (br_if 0 (i32.lt_u (local.get 0) (i32.const 30)))) unreachable))",
               Trap { TrapCode::Unreachable } },
         }))
    {
        for (auto const mode: { isoline::runtime::ExecutionMode::Production, Deterministic })
        {
            CAPTURE(name, mode);
            auto const module = moduleOf(wat);
            auto created = CompiledInstance::create(module, hostConfig(mode, {}));
            REQUIRE(created.has_value());
            auto& instance = **created;
            auto const compiled = instance.call(0, {});
            REQUIRE_FALSE(compiled.has_value());
            CHECK(compiled.error() == Abrupt { trap });
            auto const reference = runReference(module, 0, {});
            REQUIRE_FALSE(reference.outcome.has_value());
            CHECK(reference.outcome.error() == compiled.error());
            CHECK(instance.store().used(isoline::runtime::Limit::Steps) == reference.steps);
        }
    }
}

TEST_CASE("Lowering.entryTrapsAsTheReferenceDoes")
{
    // A function calling one of 5'000 locals under 1'000 stack values, in Deterministic mode, its native
    // stack granted exactly requiredNativeStack() of its limits: the reference interrupts at the entry's poll
    // when an interrupt is pending, and otherwise exhausts the stack values at the callee's charge, after its
    // poll took a step. The compiled prologue, run, agrees, and the static limit fires before the native one.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    auto text = std::string { "(module\n (func $f (call $g))\n (func $g" };
    for ([[maybe_unused]] auto const local: std::views::iota(0, 5'000))
        text += " (local i32)";
    text += "))\n";
    auto const module = moduleOf(text);
    auto const limits = isoline::runtime::StoreLimits { .maxCallDepth = 1'000, .maxStackValues = 1'000 };
    auto const grant = isoline::execution::requiredNativeStack(
        isoline::compiler::x86_64::X64FrameRule, limits, isoline::compiler::machine::WideValues::No);
    struct Row
    {
        std::string_view name;
        Interruption interruption;
        TrapCode code;
    };
    for (auto const& [name, interruption, code]: std::to_array<Row>({
             { "no interrupt pending: the callee's stack charge, after its poll",
               Interruption::None,
               TrapCode::CallStackExhausted },
             { "an interrupt pending: the entry's poll, before any charge",
               Interruption::Pending,
               TrapCode::Interrupted },
         }))
    {
        CAPTURE(name);
        auto const options =
            InstanceOptions { .limits = limits, .nativeStackBytes = grant, .interruption = interruption };
        auto created = CompiledInstance::create(module, hostConfig(Deterministic, {}), options);
        REQUIRE(created.has_value());
        auto& instance = **created;
        auto compiled = std::optional<std::expected<std::vector<Value>, Abrupt>> {};
        auto room = uint64_t { 0 };
        // A thread with room for the whole grant, so that the limit is the grant's, not the thread's end.
        auto const ran = isoline::runtime::testing::runOnSmallStack(grant + (std::size_t { 4 } << 20U), [&] {
            auto const lowest = isoline::execution::ThreadStackBounds {}.lowestUsableAddress();
            REQUIRE(lowest.has_value());
            room = isoline::runtime::testing::stackAddress() - *lowest;
            compiled = instance.call(0, {});
        });
        REQUIRE(ran.has_value());
        CHECK(room >= grant);
        REQUIRE(compiled.has_value());
        REQUIRE_FALSE(compiled->has_value());
        CHECK(compiled->error() == Abrupt { Trap { code } });
        auto const reference = runReference(module, 0, {}, options);
        REQUIRE_FALSE(reference.outcome.has_value());
        CHECK(reference.outcome.error() == compiled->error());
        CHECK(instance.store().used(isoline::runtime::Limit::Steps) == reference.steps);
        CHECK(instance.store().chargedStackValues() == 0);
    }
}

TEST_CASE("Lowering.foldedTrapsAndNullChecksMatchTheReference")
{
    // Every trap a comparison folds into (CompareIntoTrap: call_indirect's type check and null check, a
    // division's zero divisor, ref.as_non_null), every branch and select on a folded ref.is_null, and the
    // null tests call_ref omits where translation proved the reference not null (Nullness::NonNull): each
    // against the reference interpreter, in both Spectre modes and under every feature set of this CPU. The
    // proofs are held to their scope: one made in an if's arm or a block reaches neither the else arm nor the
    // code after the block, where a null still traps NullFunctionReference.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    constexpr auto Wat = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (type $nothing (func))
  (table $t 4 funcref)
  (table $typed 4 (ref null $unary))
  (func $double (type $unary) (i32.mul (local.get 0) (i32.const 2)))
  (func $none (type $nothing))
  (elem (table $t) (i32.const 0) func $double $none)
  (elem (table $typed) (i32.const 0) (ref null $unary) (ref.func $double))
  ;; 2: call_indirect: UndefinedElement, UninitializedElement, IndirectCallTypeMismatch.
  (func (param $element i32) (param $value i32) (result i32)
    (call_indirect $t (type $unary) (local.get $value) (local.get $element)))
  ;; 3: return_call_indirect, the same checks.
  (func (param $element i32) (param $value i32) (result i32)
    (return_call_indirect $t (type $unary) (local.get $value) (local.get $element)))
  ;; 4: br_on_null, then call_ref of the value it passes on: -1 for a null.
  (func (param $element i32) (param $value i32) (result i32)
    (block $null
      (return (call_ref $unary (local.get $value) (br_on_null $null (table.get $typed (local.get $element))))))
    (i32.const -1))
  ;; 5: ref.as_non_null, then call_ref: NullReference for a null.
  (func (param $element i32) (param $value i32) (result i32)
    (call_ref $unary (local.get $value) (ref.as_non_null (table.get $typed (local.get $element)))))
  ;; 6: a proof in the then arm: the else arm's call_ref still tests.
  (func (param $flag i32) (param $element i32) (result i32) (local $f (ref null $unary))
    (local.set $f (table.get $typed (local.get $element)))
    (if (result i32) (local.get $flag)
      (then (call_ref $unary (i32.const 5) (ref.as_non_null (local.get $f))))
      (else (call_ref $unary (i32.const 5) (local.get $f)))))
  ;; 7: a proof in a block a branch skips: the call_ref after it still tests.
  (func (param $skip i32) (param $element i32) (result i32) (local $f (ref null $unary))
    (local.set $f (table.get $typed (local.get $element)))
    (block $b (br_if $b (local.get $skip)) (drop (ref.as_non_null (local.get $f))))
    (call_ref $unary (i32.const 5) (local.get $f)))
  ;; 8: a proof before a loop holds in it.
  (func (param $count i32) (param $element i32) (result i32) (local $f (ref null $unary)) (local $acc i32)
    (local.set $f (ref.as_non_null (table.get $typed (local.get $element))))
    (local.set $acc (i32.const 1))
    (loop $again
      (local.set $acc (call_ref $unary (local.get $acc) (local.get $f)))
      (br_if $again (local.tee $count (i32.sub (local.get $count) (i32.const 1)))))
    (local.get $acc))
  ;; 9: a select on ref.is_null.
  (func (param $element i32) (param $value i32) (result i32)
    (select (local.get $value) (i32.const 77) (ref.is_null (table.get $typed (local.get $element)))))
  ;; 10: an if on ref.is_null.
  (func (param $element i32) (param $value i32) (result i32)
    (if (result i32) (ref.is_null (table.get $t (local.get $element)))
      (then (i32.const 88)) (else (local.get $value))))
  ;; 11: a division: IntegerDivideByZero, IntegerOverflow.
  (func (param $a i32) (param $b i32) (result i32) (i32.div_s (local.get $a) (local.get $b)))
  ;; 12: an unsigned remainder: IntegerDivideByZero.
  (func (param $a i32) (param $b i32) (result i32) (i32.rem_u (local.get $a) (local.get $b)))
))" };
    auto const module = moduleOf(Wat);
    struct Call
    {
        uint32_t function; ///< Its code index.
        uint32_t first;    ///< Its first argument.
        uint32_t second;   ///< Its second argument.
    };
    auto calls = std::vector<Call> {};
    for (auto const function: { 2U, 3U, 4U, 5U, 9U, 10U })
        for (auto const element: { 0U, 1U, 2U, 3U, 4U, 0xFFFF'FFFFU })
            calls.push_back(Call { .function = function, .first = element, .second = 21 });
    for (auto const function: { 6U, 7U })
        for (auto const flag: { 0U, 1U })
            for (auto const element: { 0U, 1U })
                calls.push_back(Call { .function = function, .first = flag, .second = element });
    for (auto const element: { 0U, 1U })
        calls.push_back(Call { .function = 8, .first = 3, .second = element });
    for (auto const function: { 11U, 12U })
        for (auto const& [a, b]: std::to_array<std::pair<uint32_t, uint32_t>>(
                 { { 7, 2 }, { 7, 0 }, { 0x8000'0000U, 0xFFFF'FFFFU }, { 0xFFFF'FFF9U, 2 } }))
            calls.push_back(Call { .function = function, .first = a, .second = b });
    for (auto const features: featureSetsOfThisCpu())
        for (auto const spectre:
             { isoline::compiler::SpectreGuard::Enabled, isoline::compiler::SpectreGuard::Disabled })
        {
            CAPTURE(features.contains(CpuFeature::Sse41), static_cast<int>(spectre));
            auto const host = hostConfig(Deterministic, features);
            auto created = CompiledInstance::create(
                module, isoline::compiler::CompileConfig { host.target, host.mode, spectre, host.limits });
            REQUIRE(created.has_value());
            auto& instance = **created;
            for (auto const& call: calls)
            {
                CAPTURE(call.function, call.first, call.second);
                auto const arguments = std::vector<Value> { I32 { call.first }, I32 { call.second } };
                auto const expected = runReference(module, call.function, arguments);
                auto const actual = instance.call(call.function, arguments);
                REQUIRE(actual.has_value() == expected.outcome.has_value());
                if (actual.has_value())
                    CHECK(*actual == *expected.outcome);
                else
                    CHECK(actual.error() == expected.outcome.error());
            }
            // The traps the reference agrees on, named: none of them went unchecked.
            struct Trapping
            {
                Call call;     ///< The call.
                TrapCode code; ///< Its trap.
            };
            for (auto const& [call, code]: std::to_array<Trapping>({
                     { { 2, 4, 21 }, TrapCode::UndefinedElement },
                     { { 2, 2, 21 }, TrapCode::UninitializedElement },
                     { { 2, 1, 21 }, TrapCode::IndirectCallTypeMismatch },
                     { { 3, 1, 21 }, TrapCode::IndirectCallTypeMismatch },
                     { { 5, 1, 21 }, TrapCode::NullReference },
                     { { 6, 0, 1 }, TrapCode::NullFunctionReference },
                     { { 6, 1, 1 }, TrapCode::NullReference },
                     { { 7, 1, 1 }, TrapCode::NullFunctionReference },
                     { { 7, 0, 1 }, TrapCode::NullReference },
                     { { 8, 3, 1 }, TrapCode::NullReference },
                     { { 11, 7, 0 }, TrapCode::IntegerDivideByZero },
                     { { 11, 0x8000'0000U, 0xFFFF'FFFFU }, TrapCode::IntegerOverflow },
                     { { 12, 7, 0 }, TrapCode::IntegerDivideByZero },
                 }))
            {
                CAPTURE(call.function, call.first, call.second);
                CHECK(resultOf(instance, call.function, { I32 { call.first }, I32 { call.second } })
                      == std::unexpected { code });
            }
        }
}
