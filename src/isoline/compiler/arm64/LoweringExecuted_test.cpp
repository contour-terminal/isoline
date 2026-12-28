// SPDX-License-Identifier: Apache-2.0
// The arm64 lowerings run, not read (P6 Task 9): modules compiled for arm64 through every stage and called
// through the entry trampoline (execution/testing/CompileOne.hpp), their results, traps and steps compared
// with the reference interpreter's. Executed where the host runs arm64 code (natively, or under qemu-user:
// scripts/arm64-cross.sh); skipped elsewhere.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <future>
#include <iterator>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/execution/testing/TypedEntryCalls.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/numerics/Integer.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::compiler::intermediate::Function;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::compileModule;
using isoline::execution::testing::configFor;
using isoline::execution::testing::HarnessLimits;
using isoline::execution::testing::hostRuns;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::IrRewrite;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::execution::testing::withoutNumericChecks;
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

/// How compiled() compiles, beyond Deterministic code for arm64.
struct CompileChoices
{
    CpuFeatures features {}; ///< The CPU features the code may use (the running CPU must have them).
    IrRewrite rewrite {};    ///< Applied to each function before selection; none for none.
    isoline::compiler::SpectreGuard spectre = isoline::compiler::SpectreGuard::Enabled; ///< The clamp.
    /// Whether each clamp is followed by csdb.
    isoline::compiler::SpeculationBarrier speculationBarrier = isoline::compiler::SpeculationBarrier::None;
};

/// @p module compiled for arm64 as @p choices say and instantiated with @p options. On a host that runs no
/// arm64 code the module is still compiled, so that the x86-64 coverage run lowers what only arm64 executes,
/// and the case then skips.
[[nodiscard]] std::unique_ptr<CompiledInstance> compiled(
    std::shared_ptr<isoline::validate::ValidatedModule const> const& module,
    InstanceOptions options = {},
    CompileChoices choices = {})
{
    auto config = configFor(Architecture::Arm64, Deterministic, choices.features);
    config.spectre = choices.spectre;
    config.speculationBarrier = choices.speculationBarrier;
    if (!hostRuns(Architecture::Arm64))
    {
        auto const code = compileModule(*module, config, nullptr, nullptr, std::move(choices.rewrite));
        if (!code)
            UNSCOPED_INFO("refused: " << describe(code.error()));
        REQUIRE(code.has_value());
        SKIP("the code is arm64's");
    }
    auto instance = CompiledInstance::create(module, config, std::move(options), std::move(choices.rewrite));
    if (!instance)
        UNSCOPED_INFO("refused: " << describe(instance.error()));
    REQUIRE(instance.has_value());
    return std::move(*instance);
}

/// @p wat compiled for arm64 and instantiated with @p options, as compiled() of its module.
[[nodiscard]] std::unique_ptr<CompiledInstance> compiled(std::string_view wat, InstanceOptions options = {})
{
    return compiled(moduleOf(wat), std::move(options));
}

/// The trap @p called ended with; none for any other ending.
[[nodiscard]] std::optional<TrapCode> trapOf(std::expected<std::vector<Value>, Abrupt> const& called)
{
    if (called)
        return std::nullopt;
    auto const* trap = std::get_if<Trap>(&called.error());
    if (trap == nullptr)
        return std::nullopt;
    return trap->code;
}

/// The feature sets the executed rows run under on this CPU: the baseline, and Cssc where the CPU has it, so
/// that both a gated row (Selection.def's Requires: ctz and popcnt) and its fallback run.
[[nodiscard]] std::vector<CpuFeatures> featureSetsOfThisCpu()
{
    auto sets = std::vector<CpuFeatures> { CpuFeatures {} };
    if (hostRuns(Architecture::Arm64)
        && isoline::execution::HostCpuFeatureProbe {}.features().contains(CpuFeature::Cssc))
        sets.push_back(CpuFeatures {}.with(CpuFeature::Cssc));
    return sets;
}

/// The integer edges every binary row is run over, as their bit patterns.
constexpr auto I32Edges = std::to_array<uint32_t>(
    { 0, 1, 2, 7, 31, 32, 33, 0x7FFF'FFFF, 0x8000'0000, 0x8000'0001, 0xFFFF'FFFE, 0xFFFF'FFFF, 0x1234'5678 });

/// @copydoc I32Edges
constexpr auto I64Edges = std::to_array<uint64_t>({ 0,
                                                    1,
                                                    2,
                                                    63,
                                                    64,
                                                    65,
                                                    0xFFFF'FFFF,
                                                    0x1'0000'0000,
                                                    0x7FFF'FFFF'FFFF'FFFF,
                                                    0x8000'0000'0000'0000,
                                                    0xFFFF'FFFF'FFFF'FFFE,
                                                    0xFFFF'FFFF'FFFF'FFFF,
                                                    0x0123'4567'89AB'CDEF });

/// One of Task 8's integer operations, by its text, and whether it is a comparison (an i32 result).
struct Operation
{
    std::string_view name; ///< Its text after the type.
    uint8_t operands;      ///< 1 or 2.
    bool isComparison;     ///< Whether it returns an i32 whatever its type.
};

/// Task 8's integer operations: every one of them a function of one module per type.
constexpr auto Operations = std::to_array<Operation>({
    { "add", 2, false },   { "sub", 2, false },  { "mul", 2, false },  { "and", 2, false },
    { "or", 2, false },    { "xor", 2, false },  { "shl", 2, false },  { "shr_s", 2, false },
    { "shr_u", 2, false }, { "rotl", 2, false }, { "rotr", 2, false }, { "eq", 2, true },
    { "ne", 2, true },     { "lt_s", 2, true },  { "lt_u", 2, true },  { "gt_s", 2, true },
    { "gt_u", 2, true },   { "le_s", 2, true },  { "le_u", 2, true },  { "ge_s", 2, true },
    { "ge_u", 2, true },   { "clz", 1, false },  { "ctz", 1, false },  { "popcnt", 1, false },
    { "eqz", 1, true },
});

} // namespace

TEST_CASE("Arm64Executed.integerRowsMatchTheReference")
{
    // At the baseline and with Cssc where the CPU has it: ctz and popcnt select a gated row under Cssc.
    for (auto const features: featureSetsOfThisCpu())
        for (auto const type: { std::string_view { "i32" }, std::string_view { "i64" } })
        {
            CAPTURE(features.contains(CpuFeature::Cssc));
            INFO(type);
            auto const name = std::string { type };
            auto wat = std::string { "(module" };
            for (auto const& operation: Operations)
            {
                auto const twoOperands = operation.operands == 2;
                wat += std::format(" (func (param {0}{1}) (result {2}) ({0}.{3} (local.get 0){4}))",
                                   name,
                                   twoOperands ? " " + name : std::string {},
                                   operation.isComparison ? std::string_view { "i32" } : type,
                                   operation.name,
                                   twoOperands ? " (local.get 1)" : "");
            }
            wat += ")";
            auto const module = moduleOf(wat);
            auto instance = compiled(module, {}, CompileChoices { .features = features });
            auto const valueOf = [&](uint64_t bits) -> Value {
                if (type == "i32")
                    return I32 { static_cast<uint32_t>(bits) };
                return I64 { bits };
            };
            auto values = std::vector<uint64_t> {};
            if (type == "i32")
                values.assign(I32Edges.begin(), I32Edges.end());
            else
                values.assign(I64Edges.begin(), I64Edges.end());
            for (auto const [index, operation]: core::views::enumerate(Operations))
            {
                auto const codeIndex = static_cast<uint32_t>(index);
                for (auto const left: values)
                    for (auto const right: values)
                    {
                        auto arguments = std::vector { valueOf(left) };
                        if (operation.operands == 2)
                            arguments.push_back(valueOf(right));
                        else if (right != values.front())
                            continue;
                        INFO(operation.name << ' ' << left << ' ' << right);
                        CHECK(instance->call(codeIndex, arguments)
                              == runReference(module, codeIndex, arguments).outcome);
                    }
            }
        }
    SECTION("shifts and rotates by a constant, alone and folded into either operand of their users")
    {
        // A rotate by a constant is one extr; a shift or rotate of one use folds into add, sub, and, or and
        // xor as their shifted operand, from either side where the user commutes (ror into the logical ones
        // only). Every amount below, at and past the width, against the reference.
        constexpr auto Shifts = std::to_array<std::string_view>({ "shl", "shr_s", "shr_u", "rotl", "rotr" });
        constexpr auto Users = std::to_array<std::string_view>({ "add", "sub", "and", "or", "xor" });
        for (auto const type: { std::string_view { "i32" }, std::string_view { "i64" } })
        {
            INFO(type);
            auto const amounts = type == "i32" ? std::to_array<uint32_t>({ 0, 1, 7, 31, 32, 33 })
                                               : std::to_array<uint32_t>({ 0, 1, 7, 63, 64, 65 });
            auto wat = std::string { "(module" };
            auto shapes = std::vector<std::string> {};
            for (auto const shift: Shifts)
                for (auto const amount: amounts)
                {
                    auto const shifted =
                        std::format("({0}.{1} (local.get 1) ({0}.const {2}))", type, shift, amount);
                    shapes.push_back(shifted);
                    for (auto const user: Users)
                    {
                        shapes.push_back(std::format("({0}.{1} (local.get 0) {2})", type, user, shifted));
                        shapes.push_back(std::format("({0}.{1} {2} (local.get 0))", type, user, shifted));
                    }
                }
            for (auto const& shape: shapes)
                wat += std::format(" (func (param {0} {0}) (result {0}) {1})", type, shape);
            wat += ")";
            auto const module = moduleOf(wat);
            auto instance = compiled(module);
            auto const valueOf = [&](uint64_t bits) -> Value {
                if (type == "i32")
                    return I32 { static_cast<uint32_t>(bits) };
                return I64 { bits };
            };
            auto const values = type == "i32" ? std::vector<uint64_t>(I32Edges.begin(), I32Edges.end())
                                              : std::vector<uint64_t>(I64Edges.begin(), I64Edges.end());
            for (auto const [index, shape]: core::views::enumerate(shapes))
                for (auto const left: { values.front(), values.back() })
                    for (auto const right: values)
                    {
                        INFO(shape << ' ' << left << ' ' << right);
                        auto const arguments = std::vector { valueOf(left), valueOf(right) };
                        auto const codeIndex = static_cast<uint32_t>(index);
                        CHECK(instance->call(codeIndex, arguments)
                              == runReference(module, codeIndex, arguments).outcome);
                    }
        }
    }
    SECTION("unsigned division and remainder by a constant")
    {
        // Each plan kind (machine/ConstantDivision.hpp): a power of two (1 and 2^31 among them), a 32-bit
        // multiplier (3, 10, 139968), a 33-bit one (7, 641), and the largest divisors; every edge dividend.
        constexpr auto Divisors = std::to_array<uint32_t>(
            { 1, 2, 3, 7, 10, 641, 139968, 0x8000'0000, 0x8000'0001, 0xFFFF'FFFE, 0xFFFF'FFFF });
        auto wat = std::string { "(module" };
        for (auto const divisor: Divisors)
            for (auto const operation: { std::string_view { "div_u" }, std::string_view { "rem_u" } })
                wat += std::format(" (func (param i32) (result i32) (i32.{} (local.get 0) (i32.const {})))",
                                   operation,
                                   static_cast<int32_t>(divisor));
        wat += ")";
        auto const module = moduleOf(wat);
        auto instance = compiled(module);
        // The edges, and dividends at and around multiples of the divisors.
        auto dividends = std::vector<uint32_t>(I32Edges.begin(), I32Edges.end());
        dividends.insert(dividends.end(), { 6, 9, 139967, 139968, 279935, 0xFFFF'FFF9, 0xFFFD'DD2F });
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(Divisors.size() * 2)))
            for (auto const dividend: dividends)
            {
                INFO(Divisors[index / 2] << (index % 2 == 0 ? " div_u " : " rem_u ") << dividend);
                auto const arguments = std::vector<Value> { I32 { dividend } };
                CHECK(instance->call(index, arguments) == runReference(module, index, arguments).outcome);
            }
    }
    SECTION("br_table at count - 1, count and 2^32 - 1, and wrap, select and the extensions")
    {
        constexpr auto Wat = std::string_view { R"((module
  (func (param i32) (result i32)
    (block (block (block (block (br_table 0 1 2 3 (local.get 0))) (return (i32.const 10)))
      (return (i32.const 11))) (return (i32.const 12))) (i32.const 13))
  (func (param i64) (result i32) (i32.wrap_i64 (local.get 0)))
  (func (param i32 i32 i32) (result i32) (select (local.get 0) (local.get 1) (local.get 2)))
  (func (param i32) (result i64) (i64.extend_i32_s (local.get 0)))
  (func (param i32) (result i64) (i64.extend_i32_u (local.get 0)))
  (func (param i64) (result i64) (i64.extend8_s (local.get 0)))
  (func (param i32) (result i32) (i32.extend16_s (local.get 0))))
)" };
        auto const module = moduleOf(Wat);
        auto instance = compiled(Wat);
        for (auto const index: { 0U, 1U, 2U, 3U, 4U, 0xFFFF'FFFFU, 0x8000'0000U })
        {
            INFO("br_table " << index);
            auto const arguments = std::vector<Value> { I32 { index } };
            CHECK(instance->call(0, arguments) == runReference(module, 0, arguments).outcome);
        }
        for (auto const value: I64Edges)
        {
            auto const arguments = std::vector<Value> { I64 { value } };
            CHECK(instance->call(1, arguments) == runReference(module, 1, arguments).outcome);
            CHECK(instance->call(5, arguments) == runReference(module, 5, arguments).outcome);
        }
        for (auto const value: I32Edges)
        {
            auto const arguments = std::vector<Value> { I32 { value } };
            for (auto const codeIndex: { 3U, 4U, 6U })
                CHECK(instance->call(codeIndex, arguments)
                      == runReference(module, codeIndex, arguments).outcome);
            auto const select = std::vector<Value> { I32 { 1 }, I32 { 2 }, I32 { value } };
            CHECK(instance->call(2, select) == runReference(module, 2, select).outcome);
        }
    }
}

TEST_CASE("Arm64Executed.callsTrapsAndImportsRun")
{
    // Direct calls with arguments past the registers and results past them through the result area, a
    // recursion to the depth limit, unreachable, and a host import.
    auto params = std::string {};
    auto args = std::string {};
    for (auto const index: std::views::iota(0, 12))
    {
        params += " i64";
        args += std::format(" (i64.const {})", index + 1);
    }
    auto sum = std::string { "(local.get 0)" };
    for (auto const index: std::views::iota(1, 12))
        sum = std::format("(i64.add {} (local.get {}))", sum, index);
    auto const wat = std::format(
        "(module (import \"host\" \"twice\" (func $twice (param i32) (result i32)))"
        " (func $sum (param{}) (result i64) {})"
        " (func (result i64) (call $sum{}))"
        " (func $many (result i32 i64 i32 i64 i32) (i32.const 1) (i64.const 2) (i32.const 3) (i64.const 4)"
        "  (i32.const 5))"
        " (func (result i64) (local $a i32) (local $b i64) (local $c i32) (local $d i64) (local $e i32)"
        "  (call $many) (local.set $e) (local.set $d) (local.set $c) (local.set $b) (local.set $a)"
        "  (i64.add (i64.add (i64.extend_i32_u (local.get $a)) (local.get $b))"
        "    (i64.add (i64.extend_i32_u (local.get $c)) (i64.add (local.get $d) (i64.extend_i32_u (local.get "
        "$e))))))"
        " (func $deep (param i32) (result i32) (call $deep (i32.add (local.get 0) (i32.const 1))))"
        " (func (result i32) (unreachable))"
        " (func (param i32) (result i32) (call $twice (local.get 0))))",
        params,
        sum,
        args);
    auto options = InstanceOptions {};
    options.imports = [](isoline::runtime::Store& store) {
        auto const address =
            store.addHostFunction(isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                                              .results = { isoline::binary::I32 } },
                                  isoline::runtime::makeHostFunction(
                                      [](isoline::runtime::HostContext& /*context*/,
                                         std::span<Value const> arguments,
                                         std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                                          results[0] = I32 { 2 * std::get<I32>(arguments[0]).bits };
                                          return {};
                                      }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto instance = compiled(wat, std::move(options));
    CHECK(instance->call(1, {})
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I64 { 78 } } });
    CHECK(instance->call(3, {})
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I64 { 15 } } });
    CHECK(trapOf(instance->call(4, std::vector<Value> { I32 { 0 } })) == TrapCode::CallStackExhausted);
    CHECK(trapOf(instance->call(5, {})) == TrapCode::Unreachable);
    CHECK(instance->call(6, std::vector<Value> { I32 { 21 } })
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { 42 } } });
    // The instance still runs after every trap.
    CHECK(instance->call(1, {})
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I64 { 78 } } });
}

TEST_CASE("Arm64Executed.resultAreaPastTheImmediateReach")
{
    // 600 i64 parameters put the entry adapter's result area past an add's 12 bits (sp + high, lsl #12, then
    // the low part); the four results come back through it, called from the host and from wasm.
    constexpr auto Parameters = 600;
    auto params = std::string {};
    auto args = std::string {};
    for (auto const index: std::views::iota(0, Parameters))
    {
        params += " i64";
        args += std::format(" (i64.const {})", index);
    }
    auto const wat = std::format("(module (func $many (param{0}) (result i64 i64 i64 i64)"
                                 "  (local.get 0) (local.get 1) (local.get 598) (local.get 599))"
                                 " (func (result i64 i64 i64 i64) (call $many{1})))",
                                 params,
                                 args);
    auto const module = moduleOf(wat);
    auto instance = compiled(wat);
    auto arguments = std::vector<Value> {};
    for (auto const index: std::views::iota(0, Parameters))
        arguments.emplace_back(I64 { static_cast<uint64_t>(index) * 3 });
    CHECK(instance->call(0, arguments) == runReference(module, 0, arguments).outcome);
    CHECK(instance->call(1, {}) == runReference(module, 1, {}).outcome);
}

TEST_CASE("Arm64Executed.extendOfALoadedI32")
{
    // i64.extend_i32_u of a loaded I32 reuses the load's register (I64ExtendZeroExtendedI32U): its W write
    // zeroed the upper half, a sign-extending byte load's too, and an atomic load's. Of an argument it keeps
    // its mov.
    auto const wat = std::string_view { R"((module (memory 1) (data (i32.const 0) "\ff\ff\ff\ff")
  (func (param i32) (result i64) (i64.extend_i32_u (i32.load (local.get 0))))
  (func (param i32) (result i64) (i64.extend_i32_u (i32.load8_s (local.get 0))))
  (func (param i32) (result i64) (i64.extend_i32_u (i32.atomic.load (local.get 0))))
  (func (param i32) (result i64) (i64.extend_i32_u (local.get 0))))
)" };
    auto const module = moduleOf(wat);
    auto instance = compiled(wat);
    for (auto const function: std::views::iota(0U, 4U))
    {
        CAPTURE(function);
        auto const arguments = std::vector<Value> { I32 { function == 3 ? 0xFFFF'FFFFU : 0U } };
        auto const called = instance->call(function, arguments);
        CHECK(called == runReference(module, function, arguments).outcome);
        REQUIRE(called.has_value());
        CHECK(called->front() == Value { I64 { 0xFFFF'FFFFU } });
    }
}

TEST_CASE("Arm64Executed.zeroExtendedI32Indices")
{
    // An I32 index an i32.wrap_i64 or a load defined reaches the table, dispatch and memory guards without a
    // W move of their own (IndexHighHalf::Zero): the wrap's move dropped the i64's upper half, which must
    // not reach the bound or the address. Each as the reference runs it, its traps included.
    auto const wat =
        std::string_view { R"((module (memory 1) (data (i32.const 0) "\08\00\00\00\00\00\00\00\2a")
  (type $unary (func (result i32)))
  (table 8 funcref) (elem (i32.const 3) $three)
  (func $three (result i32) (i32.const 3))
  (func (param i64) (result i32) (ref.is_null (table.get 0 (i32.wrap_i64 (local.get 0)))))
  (func (param i64) (result i32) (call_indirect (type $unary) (i32.wrap_i64 (local.get 0))))
  (func (param i64) (result i32) (i32.load8_u (i32.wrap_i64 (local.get 0))))
  (func (param i64) (result i32) (i32.load8_u offset=4096 (i32.wrap_i64 (local.get 0))))
  (func (param i64) (result i32) (i32.load8_u (i32.load (i32.wrap_i64 (local.get 0)))))
  (func (param i64) (result i64) (i64.extend_i32_u (i32.wrap_i64 (local.get 0))))
))" };
    auto const module = moduleOf(wat);
    auto instance = compiled(wat);
    for (auto const function: std::views::iota(1U, 7U))
        for (auto const argument: std::to_array<uint64_t>({
                 3,
                 0xFFFF'FFFF'0000'0003ULL,
                 0x0000'0001'0000'0000ULL,
                 0x0000'0005'0000'0009ULL,
                 0xFFFF'FFFF'FFFF'FFFFULL,
             }))
        {
            CAPTURE(function, argument);
            auto const arguments = std::vector<Value> { I64 { argument } };
            CHECK(instance->call(function, arguments) == runReference(module, function, arguments).outcome);
        }
}

TEST_CASE("Arm64Executed.cellsPastTheImmediateReach")
{
    // 33 results back through the adapter's cells, and 33 arguments and results through a host import's:
    // past stp's reach from one base, so the loop over them advances it.
    constexpr auto Count = 33;
    auto results = std::string {};
    auto constants = std::string {};
    auto arguments = std::string {};
    for (auto const index: std::views::iota(0, Count))
    {
        results += " i64";
        constants += std::format(" (i64.const {})", (index * 7) + 1);
        arguments += std::format(" (local.get {})", index);
    }
    auto const wat = std::format("(module (import \"host\" \"h\" (func $h (param{0}) (result{0})))"
                                 " (func (result{0}){1})"
                                 " (func (param{0}) (result{0}) (call $h{2})))",
                                 results,
                                 constants,
                                 arguments);
    auto options = InstanceOptions {};
    options.imports = [](isoline::runtime::Store& store) {
        auto type = isoline::binary::FuncType {};
        type.params.assign(Count, isoline::binary::I64);
        type.results.assign(Count, isoline::binary::I64);
        // Each result is its argument plus its position: every cell read and written at its own place.
        auto const address = store.addHostFunction(
            type,
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext& /*context*/,
                   std::span<Value const> values,
                   std::span<Value> out) noexcept -> std::expected<void, Abrupt> {
                    for (auto const index: std::views::iota(std::size_t { 0 }, values.size()))
                        out[index] = I64 { std::get<I64>(values[index]).bits + index };
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto instance = compiled(wat, std::move(options));
    auto expected = std::vector<Value> {};
    for (auto const index: std::views::iota(0, Count))
        expected.emplace_back(I64 { static_cast<uint64_t>((index * 7) + 1) });
    CHECK(instance->call(0, {}) == std::expected<std::vector<Value>, Abrupt> { expected });
    auto inputs = std::vector<Value> {};
    auto echoed = std::vector<Value> {};
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { Count }))
    {
        inputs.emplace_back(I64 { 1'000 * index });
        echoed.emplace_back(I64 { (1'000 * index) + index });
    }
    CHECK(instance->call(1, inputs) == std::expected<std::vector<Value>, Abrupt> { echoed });
}

TEST_CASE("Arm64Executed.entryArgumentsPastTheScaledReach")
{
    // 4'200 i64 parameters, past raised DecodeLimits: the entry adapter's last stack arguments lie past str's
    // scaled reach from sp, addressed through x16, so the value they carry travels in x17. Each parameter is
    // distinct, and the function adds the last two to the one at the middle of the stack.
    constexpr auto Count = uint64_t { 4'200 };
    auto types = std::string {};
    for ([[maybe_unused]] auto const index: std::views::iota(uint64_t { 0 }, Count))
        types += " i64";
    auto const wat = std::format("(module (func (param{}) (result i64)"
                                 " (i64.add (i64.add (local.get {}) (local.get {})) (local.get 2000))))",
                                 types,
                                 Count - 1,
                                 Count - 2);
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto limits = isoline::binary::DecodeLimits {};
    limits.maxParams = 8'000;
    auto const module = isoline::validate::ValidatedModule::load(*bytes, isoline::FeatureSet::all(), limits);
    REQUIRE(module.has_value());
    auto options = InstanceOptions {};
    options.limits.maxStackValues = 16'384;
    auto instance = compiled(*module, std::move(options));
    auto inputs = std::vector<Value> {};
    for (auto const index: std::views::iota(uint64_t { 0 }, Count))
        inputs.emplace_back(I64 { (1'000'003 * index) + 7 });
    auto const expected = I64 { (1'000'003 * (Count - 1)) + 7 + (1'000'003 * (Count - 2)) + 7
                                + (uint64_t { 1'000'003 } * 2'000) + 7 };
    CHECK(instance->call(0, inputs)
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { expected } });
}

TEST_CASE("Arm64Executed.hostStackPastTheImmediateReach")
{
    // A host import of 2'060 i64 parameters and as many results, past raised DecodeLimits: its last stack
    // arguments lie past ldr's scaled reach from sp, and its last stack results past str's, beyond the
    // result area; both reached through x16. Each result is its argument plus its position.
    constexpr auto Count = 2'060;
    auto types = std::string {};
    auto arguments = std::string {};
    for (auto const index: std::views::iota(0, Count))
    {
        types += " i64";
        arguments += std::format(" (local.get {})", index);
    }
    auto const wat = std::format("(module (import \"host\" \"h\" (func $h (param{0}) (result{0})))"
                                 " (func (param{0}) (result{0}) (call $h{1})))",
                                 types,
                                 arguments);
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto limits = isoline::binary::DecodeLimits {};
    limits.maxParams = 4'000;
    limits.maxResults = 4'000;
    auto const module = isoline::validate::ValidatedModule::load(*bytes, isoline::FeatureSet::all(), limits);
    REQUIRE(module.has_value());
    auto options = InstanceOptions {};
    // The caller's frame holds its 2'060 parameters and the call's 2'060 arguments and results: past the
    // harness's 4'096 stack values.
    options.limits.maxStackValues = 16'384;
    options.imports = [](isoline::runtime::Store& store) {
        auto type = isoline::binary::FuncType {};
        type.params.assign(Count, isoline::binary::I64);
        type.results.assign(Count, isoline::binary::I64);
        auto const address = store.addHostFunction(
            type,
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext& /*context*/,
                   std::span<Value const> values,
                   std::span<Value> out) noexcept -> std::expected<void, Abrupt> {
                    for (auto const index: std::views::iota(std::size_t { 0 }, values.size()))
                        out[index] = I64 { std::get<I64>(values[index]).bits + index };
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    // A wide signature's marshalling is within its cap: the cap grows with the parameters and results
    // (ArtifactExpansionTable's bytesPerLocal).
    auto instance = compiled(*module, std::move(options));
    auto inputs = std::vector<Value> {};
    auto echoed = std::vector<Value> {};
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { Count }))
    {
        inputs.emplace_back(I64 { 1'000 * index });
        echoed.emplace_back(I64 { (1'000 * index) + index });
    }
    auto const called = instance->call(0, inputs);
    REQUIRE(called.has_value());
    REQUIRE(called->size() == echoed.size());
    // The first result off its place, if any: where a slot's offset went wrong.
    auto const mismatch = std::ranges::mismatch(*called, echoed);
    INFO("first wrong result at " << std::distance(called->begin(), mismatch.in1));
    CHECK(mismatch.in1 == called->end());
}

TEST_CASE("Arm64Executed.interruptStopsLoops")
{
    struct Row
    {
        std::string_view name;
        std::string_view wat;
    };
    auto const rows = std::vector<Row> {
        { "(loop br 0)", "(module (func (loop $l (br $l))))" },
        { "br_table loop", "(module (func (local i32) (loop $l (br_table $l $l (local.get 0)))))" },
        { "self-recursion",
          R"((module (func $rec (param i32)
  (if (local.get 0) (then (call $rec (i32.sub (local.get 0) (i32.const 1))))))
  (func (loop $l (call $rec (i32.const 40)) (br $l)))))" },
    };
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto limits = HarnessLimits;
        limits.maxSteps = uint64_t { 4'000'000'000 };
        auto instance = compiled(row.wat, InstanceOptions { .limits = limits });
        auto const interrupter = instance->store().interrupter();
        auto const codeIndex = static_cast<uint32_t>(moduleOf(row.wat)->module().code.size() - 1);
        // The interrupter signals when it is done, so that the join has a deadline: a thread that never
        // finishes is detached and reported rather than hanging the suite (it owns its promise).
        auto interrupted = std::make_shared<std::promise<void>>();
        auto done = interrupted->get_future();
        auto thread = std::thread { [interrupter, interrupted] {
            std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
            interrupter->interrupt();
            interrupted->set_value();
        } };
        auto const started = std::chrono::steady_clock::now();
        auto const called = instance->call(codeIndex, {});
        auto const elapsed = std::chrono::steady_clock::now() - started;
        auto const joinable = done.wait_for(std::chrono::seconds { 5 }) == std::future_status::ready;
        CHECK(joinable);
        if (joinable)
            thread.join();
        else
            thread.detach();
        CHECK(trapOf(called) == TrapCode::Interrupted);
        CHECK(elapsed < std::chrono::seconds { 1 });
    }
}

TEST_CASE("Arm64Executed.loopValuesSurviveEverySlowPoll")
{
    // Twelve i64 and six f64 values carried around a loop: more than AAPCS64 preserves, so the allocator
    // keeps some in the registers the host call clobbers. Observed, every poll takes PollSlow, whose slow
    // path must keep them all (the Safepoint convention): the loop ends with what it ends with unobserved.
    constexpr auto Integers = 12;
    constexpr auto Floats = 6;
    auto locals = std::string {};
    auto step = std::string {};
    auto sum = std::string { "(local.get 1)" };
    for (auto const index: std::views::iota(1, Integers + 1))
    {
        locals += " i64";
        step += std::format(
            " (local.set {0} (i64.add (i64.mul (local.get {0}) (i64.const 3)) (i64.const {0})))", index);
        if (index != 1)
            sum = std::format("(i64.xor (i64.rotl {} (i64.const 7)) (local.get {}))", sum, index);
    }
    for (auto const index: std::views::iota(Integers + 1, Integers + Floats + 1))
    {
        locals += " f64";
        step += std::format(
            " (local.set {0} (f64.add (f64.mul (local.get {0}) (f64.const 0.5)) (f64.const {0})))", index);
        sum = std::format(
            "(i64.add {} (i64.trunc_f64_s (f64.mul (local.get {}) (f64.const 1000))))", sum, index);
    }
    auto const wat = std::format("(module (func (param i32) (result i64) (local{})"
                                 " (loop $l{} (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))"
                                 " {}))",
                                 locals,
                                 step,
                                 sum);
    auto const arguments = std::vector<Value> { I32 { 100 } };
    auto const module = moduleOf(wat);
    auto const unobserved = compiled(module)->call(0, arguments);
    REQUIRE(unobserved.has_value());
    auto polls = isoline::runtime::testing::PollCounter {};
    auto const observed = compiled(module, InstanceOptions { .observer = &polls })->call(0, arguments);
    CHECK(observed == unobserved);
    // Every poll the reference takes, at each site: the loop's 99 back edges among them.
    auto referencePolls = isoline::runtime::testing::PollCounter {};
    CHECK(runReference(module, 0, arguments, InstanceOptions { .observer = &referencePolls }).outcome
          == unobserved);
    for (auto const& row: isoline::runtime::PollSiteTable)
    {
        INFO(row.name);
        CHECK(polls.count(row.site) == referencePolls.count(row.site));
    }
    CHECK(polls.count(isoline::runtime::PollSite::LoopBackEdge) == 99);
}

namespace
{

/// What each callee-saved register is set to around the trampoline: its file and number in the low bits.
[[nodiscard]] constexpr uint64_t sentinelOf(isoline::compiler::machine::PhysicalRegister reg) noexcept
{
    auto const file = reg.registerClass == isoline::compiler::machine::RegisterClass::Float ? 0x100U : 0U;
    return 0x5eed'0000'0000'0000ULL | file | reg.number;
}

/// A thunk of EntryTrampoline's signature around @p trampoline, in arm64 code: it saves x19–x28 and d8–d15,
/// sets each to its sentinel, calls the trampoline with its own arguments, stores what each holds after into
/// observed() (x19 … x28, then d8 … d15), restores and returns the trampoline's status.
class SentinelThunk
{
  public:
    explicit SentinelThunk(isoline::compiler::EntryTrampoline trampoline)
    {
        namespace arm64 = isoline::compiler::arm64;
        using isoline::compiler::machine::MachineOperand;
        for (auto const number: std::views::iota(19, 29))
            _preserved.push_back(arm64::physical(static_cast<arm64::GeneralRegister>(number)));
        for (auto const number: std::views::iota(8, 16))
            _preserved.push_back(arm64::physical(static_cast<arm64::FloatRegister>(number)));
        auto arena = std::pmr::monotonic_buffer_resource {};
        auto buffer = isoline::compiler::machine::CodeBuffer { arena };
        auto assembler = arm64::BufferAssembler { buffer, {}, arena };
        auto const operandOf = [](isoline::compiler::machine::PhysicalRegister reg) {
            return MachineOperand { isoline::compiler::machine::RegisterOperand {
                .name = isoline::compiler::machine::RegisterName::of(reg) } };
        };
        auto const general = [&](arm64::GeneralRegister reg) {
            return operandOf(arm64::physical(reg));
        };
        auto const at = [](arm64::GeneralRegister base, int64_t displacement) {
            return MachineOperand { isoline::compiler::machine::MemoryOperand {
                .base = isoline::compiler::machine::RegisterName::of(arm64::physical(base)),
                .displacement = displacement } };
        };
        auto const emit = [&](arm64::Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) {
            assembler.emit(mnemonic, std::span { operands.begin(), operands.size() });
        };
        auto const constant = [&](arm64::GeneralRegister reg, uint64_t value) {
            arm64::expandConstant(assembler, reg, value, arm64::OperandWidth::X64, arena);
        };
        constexpr auto Frame = int64_t { 16 + (18 * 8) };
        emit(arm64::Mnemonic::StpXPreIndex,
             { general(arm64::GeneralRegister::FramePointer),
               general(arm64::GeneralRegister::LinkRegister),
               at(arm64::GeneralRegister::StackPointer, -Frame) });
        emit(arm64::Mnemonic::AddImmediateX,
             { general(arm64::GeneralRegister::FramePointer),
               general(arm64::GeneralRegister::StackPointer),
               isoline::compiler::machine::Immediate { .value = 0 },
               isoline::compiler::machine::Immediate { .value = 0 } });
        for (auto const [index, reg]: core::views::enumerate(_preserved))
            emit(reg.registerClass == isoline::compiler::machine::RegisterClass::Float
                     ? arm64::Mnemonic::StrD
                     : arm64::Mnemonic::StrX,
                 { operandOf(reg),
                   at(arm64::GeneralRegister::StackPointer, 16 + (8 * static_cast<int64_t>(index))) });
        // x0–x4 are the trampoline's arguments: x16 and x17 carry the sentinels and the addresses.
        for (auto const reg: _preserved)
        {
            if (reg.registerClass == isoline::compiler::machine::RegisterClass::General)
            {
                constant(static_cast<arm64::GeneralRegister>(reg.number), sentinelOf(reg));
                continue;
            }
            constant(arm64::GeneralRegister::X16, sentinelOf(reg));
            emit(arm64::Mnemonic::FmovDX, { operandOf(reg), general(arm64::GeneralRegister::X16) });
        }
        constant(arm64::GeneralRegister::X16, reinterpret_cast<std::uintptr_t>(trampoline));
        emit(arm64::Mnemonic::Blr, { general(arm64::GeneralRegister::X16) });
        constant(arm64::GeneralRegister::X16, reinterpret_cast<std::uintptr_t>(_observed.data()));
        for (auto const [index, reg]: core::views::enumerate(_preserved))
            emit(reg.registerClass == isoline::compiler::machine::RegisterClass::Float
                     ? arm64::Mnemonic::StrD
                     : arm64::Mnemonic::StrX,
                 { operandOf(reg), at(arm64::GeneralRegister::X16, 8 * static_cast<int64_t>(index)) });
        for (auto const [index, reg]: core::views::enumerate(_preserved))
            emit(reg.registerClass == isoline::compiler::machine::RegisterClass::Float
                     ? arm64::Mnemonic::LdrD
                     : arm64::Mnemonic::LdrX,
                 { operandOf(reg),
                   at(arm64::GeneralRegister::StackPointer, 16 + (8 * static_cast<int64_t>(index))) });
        emit(arm64::Mnemonic::LdpXPostIndex,
             { general(arm64::GeneralRegister::FramePointer),
               general(arm64::GeneralRegister::LinkRegister),
               at(arm64::GeneralRegister::StackPointer, Frame) });
        emit(arm64::Mnemonic::Ret, {});
        REQUIRE(buffer.resolve().has_value());
        auto padded = std::vector<std::byte>(16, std::byte { 0 });
        std::ranges::copy(std::as_bytes(buffer.bytes()), std::back_inserter(padded));
        auto sealed = isoline::execution::testing::systemCodeMemory().seal({ .code = padded });
        REQUIRE(sealed.has_value());
        (*sealed)->synchronizeThisThread();
        _sealed = std::move(*sealed);
    }

    SentinelThunk(SentinelThunk const&) = delete;
    SentinelThunk(SentinelThunk&&) = delete;
    SentinelThunk& operator=(SentinelThunk const&) = delete;
    SentinelThunk& operator=(SentinelThunk&&) = delete;
    ~SentinelThunk() = default;

    /// The thunk.
    [[nodiscard]] isoline::compiler::EntryTrampoline entry() const noexcept
    {
        return reinterpret_cast<isoline::compiler::EntryTrampoline>(
            reinterpret_cast<std::uintptr_t>(_sealed->code().data() + 16));
    }

    /// Checks that every register held its sentinel after the trampoline (a Float one its low 64 bits, all
    /// AAPCS64 preserves), and clears what it observed.
    void checkRestored()
    {
        for (auto const [index, reg]: core::views::enumerate(_preserved))
        {
            INFO((reg.registerClass == isoline::compiler::machine::RegisterClass::Float ? "d" : "x")
                 << int { reg.number });
            CHECK(_observed[static_cast<std::size_t>(index)] == sentinelOf(reg));
        }
        _observed.fill(0);
    }

  private:
    std::vector<isoline::compiler::machine::PhysicalRegister> _preserved;
    std::array<uint64_t, 18> _observed {};
    std::unique_ptr<isoline::execution::ISealedCode> _sealed;
};

} // namespace

TEST_CASE("Arm64Executed.typedEntriesKeepTheHostsRegisters")
{
    // A Float register's low 64 bits, all AAPCS64 preserves. x86-64's is
    // TypedEntry.keepsTheHostsRegistersOnAReturnAndOnATrap.
    if (!isoline::execution::testing::hostRuns(isoline::compiler::machine::Architecture::Arm64))
        SKIP("the sentinel thunk is arm64 code");
    isoline::execution::testing::checkTypedEntryKeepsRegisters<SentinelThunk>();
}

TEST_CASE("Arm64Trampoline.trapExitRestoresCalleeSaved")
{
    // A function that uses every callee-saved register the allocator may (values live across a call), and one
    // that traps from below such a frame: both ways out of the trampoline leave x19–x28 and d8–d15 as they
    // found them. The eight f64 parameters arrive in v0–v7 and are read after the call, so they live in
    // d8–d15 (or their slots) when the trap leaves the function's own epilogue unrun.
    constexpr auto Wat = std::string_view { R"((module
  (func $leaf)
  (func (param i64 f64 f64 f64 f64 f64 f64 f64 f64) (result i64)
    (local i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (local.set 9 (i64.add (local.get 0) (i64.const 1))) (local.set 10 (i64.add (local.get 0) (i64.const 2)))
    (local.set 11 (i64.add (local.get 0) (i64.const 3))) (local.set 12 (i64.add (local.get 0) (i64.const 4)))
    (local.set 13 (i64.add (local.get 0) (i64.const 5))) (local.set 14 (i64.add (local.get 0) (i64.const 6)))
    (local.set 15 (i64.add (local.get 0) (i64.const 7))) (local.set 16 (i64.add (local.get 0) (i64.const 8)))
    (local.set 17 (i64.add (local.get 0) (i64.const 9))) (local.set 18 (i64.add (local.get 0) (i64.const 10)))
    (call $leaf)
    (if (i64.eqz (local.get 0)) (then (unreachable)))
    (i64.add (i64.extend_i32_u (i32.add (i32.add (i32.add (f64.lt (local.get 1) (f64.const 0))
                                                          (f64.lt (local.get 2) (f64.const 0)))
                                                 (i32.add (f64.lt (local.get 3) (f64.const 0))
                                                          (f64.lt (local.get 4) (f64.const 0))))
                                        (i32.add (i32.add (f64.lt (local.get 5) (f64.const 0))
                                                          (f64.lt (local.get 6) (f64.const 0)))
                                                 (i32.add (f64.lt (local.get 7) (f64.const 0))
                                                          (f64.lt (local.get 8) (f64.const 0))))))
    (i64.add (local.get 9) (i64.add (local.get 10) (i64.add (local.get 11) (i64.add (local.get 12)
      (i64.add (local.get 13) (i64.add (local.get 14) (i64.add (local.get 15) (i64.add (local.get 16)
      (i64.add (local.get 17) (local.get 18)))))))))))))
)" };
    // i64 n, then eight positive f64s: no f64.lt is true, so the sum is the i64 locals' alone.
    auto const argumentsOf = [](uint64_t first) {
        auto arguments = std::vector<Value> { I64 { first } };
        for (auto const index: std::views::iota(1, 9))
            arguments.emplace_back(F64 { std::bit_cast<uint64_t>(0.5 * index) });
        return arguments;
    };
    auto instance = compiled(Wat);
    auto thunk = SentinelThunk { instance->code().trampoline() };
    auto const returned = instance->callThrough(thunk.entry(), 1, argumentsOf(1));
    CHECK(returned == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I64 { 65 } } });
    thunk.checkRestored();
    CHECK(trapOf(instance->callThrough(thunk.entry(), 1, argumentsOf(0))) == TrapCode::Unreachable);
    thunk.checkRestored();
}

TEST_CASE("Arm64Frame.spillsBeyondTheImmediateRange")
{
    // 5'000 values live at once, each spilled (40'000 bytes of slots): slots past the scaled 12-bit offset's
    // 32'760 bytes are reached through x16 (add x16, sp, #hi, lsl #12); the sum is the reference's.
    constexpr auto Values = 5'000;
    auto wat = std::string { "(module (func (param i64) (result i64)" };
    for ([[maybe_unused]] auto const index: std::views::iota(0, Values))
        wat += std::format(" (i64.add (local.get 0) (i64.const {}))", index);
    for ([[maybe_unused]] auto const index: std::views::iota(1, Values))
        wat += " (i64.add)";
    wat += "))";
    auto const module = moduleOf(wat);
    // On every host: some slot is reached through add x16, sp, #hi, lsl #12.
    auto const code = compileModule(*module, configFor(Architecture::Arm64, Deterministic, {}));
    REQUIRE(code.has_value());
    auto const& bytes = (*code)->compiled().code;
    auto reachesPast = false;
    for (auto const offset: std::views::iota(std::size_t { 0 }, bytes.size() / 4))
    {
        auto const word = isoline::compiler::arm64::codeWordAt(bytes, offset * 4);
        // add (immediate), 64-bit, shifted by 12: sf 1, op 0, S 0, sh 1; Rn sp (31), Rd x16.
        reachesPast =
            reachesPast
            || ((word & 0xFFC0'0000U) == 0x9140'0000U && ((word >> 5) & 31) == 31 && (word & 31) == 16);
    }
    CHECK(reachesPast);
    auto limits = HarnessLimits;
    limits.maxStackValues = uint64_t { 2 } * Values;
    auto instance = compiled(wat, InstanceOptions { .limits = limits });
    auto const arguments = std::vector<Value> { I64 { 3 } };
    CHECK(instance->call(0, arguments)
          == runReference(module, 0, arguments, InstanceOptions { .limits = limits }).outcome);
}

namespace
{

/// The f32 edges of every float lowering: both zeros, ones and infinities; a quiet, a signalling and a
/// negative NaN with a payload; ties of nearest; each truncation's bounds and the floats beside them (2^31,
/// 2^32, 2^63, 2^64 and the largest floats below them, −2^31 and −2^63 and the floats below them, −1 and
/// the float above it); the smallest denormal and the largest float.
constexpr auto F32LoweringEdges = std::to_array<uint32_t>({
    0x0000'0000, 0x8000'0000, 0x3F80'0000, 0xBF80'0000, 0x7F80'0000, 0xFF80'0000, 0x7FC0'0000,
    0x7FA0'0000, 0xFFC0'0001, 0x3F00'0000, 0x3FC0'0000, 0x4020'0000, 0xBF00'0000, 0xC020'0000,
    0x3EFF'FFFF, 0x4AFF'FFFF, 0x4EFF'FFFF, 0x4F00'0000, 0x4F7F'FFFF, 0x4F80'0000, 0x5EFF'FFFF,
    0x5F00'0000, 0x5F7F'FFFF, 0x5F80'0000, 0xCF00'0000, 0xCF00'0001, 0xDF00'0000, 0xDF00'0001,
    0xBF7F'FFFF, 0x3F66'6666, 0xBF66'6666, 0x0000'0001, 0x7F7F'FFFF,
});

/// The f64 edges, as F32LoweringEdges's: 2^31 − 0.5 and −2^31 − 1 (exact as doubles), −2^31 − 0.5, and the
/// largest double below 2^31 too.
constexpr auto F64LoweringEdges = std::to_array<uint64_t>({
    0x0000'0000'0000'0000, 0x8000'0000'0000'0000, 0x3FF0'0000'0000'0000, 0xBFF0'0000'0000'0000,
    0x7FF0'0000'0000'0000, 0xFFF0'0000'0000'0000, 0x7FF8'0000'0000'0000, 0x7FF4'0000'0000'0000,
    0xFFF8'0000'0000'0001, 0x3FE0'0000'0000'0000, 0x3FF8'0000'0000'0000, 0x4004'0000'0000'0000,
    0xBFE0'0000'0000'0000, 0xC004'0000'0000'0000, 0x432F'FFFF'FFFF'FFFF, 0x41DF'FFFF'FFE0'0000,
    0x41DF'FFFF'FFFF'FFFF, 0x41E0'0000'0000'0000, 0x41EF'FFFF'FFFF'FFFF, 0x41F0'0000'0000'0000,
    0xC1E0'0000'0000'0000, 0xC1E0'0000'0010'0000, 0xC1E0'0000'0020'0000, 0x43DF'FFFF'FFFF'FFFF,
    0x43E0'0000'0000'0000, 0x43EF'FFFF'FFFF'FFFF, 0x43F0'0000'0000'0000, 0xC3E0'0000'0000'0000,
    0xC3E0'0000'0000'0001, 0xBFEF'FFFF'FFFF'FFFF, 0x3FEC'CCCC'CCCC'CCCD, 0x0000'0000'0000'0001,
    0x7FEF'FFFF'FFFF'FFFF,
});

/// How many of the float edges a binary operation runs over before BinaryF32Edges' (or BinaryF64Edges')
/// more: min's and max's {±0, ±1, ±inf, qNaN, sNaN}, the first eight of each table.
constexpr auto BinaryEdgeCount = std::size_t { 8 };

/// The f32 edges a binary operation runs over past the first BinaryEdgeCount, by their bits: a negative NaN,
/// 1.5 (a tie) and the smallest denormal.
constexpr auto BinaryF32Edges = std::to_array<uint32_t>({ 0xFFC0'0001, 0x3FC0'0000, 0x0000'0001 });

/// @copydoc BinaryF32Edges
constexpr auto BinaryF64Edges =
    std::to_array<uint64_t>({ 0xFFF8'0000'0000'0001, 0x3FF8'0000'0000'0000, 0x0000'0000'0000'0001 });

/// Whether every edge of @p binary is an edge of @p edges past its first BinaryEdgeCount.
template <typename Bits, std::size_t Binary, std::size_t Edges>
[[nodiscard]] constexpr bool isAmongTheLaterEdges(std::array<Bits, Binary> const& binary,
                                                  std::array<Bits, Edges> const& edges) noexcept
{
    return std::ranges::all_of(binary, [&](Bits bits) {
        return std::ranges::contains(edges | std::views::drop(BinaryEdgeCount), bits);
    });
}

static_assert(isAmongTheLaterEdges(BinaryF32Edges, F32LoweringEdges));
static_assert(isAmongTheLaterEdges(BinaryF64Edges, F64LoweringEdges));

/// The integers a conversion from an integer and a division run over: the integer edges, 2^24 + 1 (the
/// first integer an f32 rounds), and for i64 2^53 + 1, 2^63 + 1 and 2^64 − 1 past it.
constexpr auto I32ConversionEdges = std::to_array<uint32_t>({ 0,
                                                              1,
                                                              2,
                                                              7,
                                                              0x7FFF'FFFF,
                                                              0x8000'0000,
                                                              0x8000'0001,
                                                              0xFFFF'FFFE,
                                                              0xFFFF'FFFF,
                                                              0x0100'0001,
                                                              0xFF00'0001,
                                                              0x1234'5678 });

/// @copydoc I32ConversionEdges
constexpr auto I64ConversionEdges = std::to_array<uint64_t>({ 0,
                                                              1,
                                                              2,
                                                              7,
                                                              0xFFFF'FFFF,
                                                              0x0100'0001,
                                                              0x0020'0000'0000'0001,
                                                              0x7FFF'FFFF'FFFF'FFFF,
                                                              0x8000'0000'0000'0000,
                                                              0x8000'0000'0000'0001,
                                                              0xFFFF'FFFF'FFFF'FFFE,
                                                              0xFFFF'FFFF'FFFF'FFFF,
                                                              0x0123'4567'89AB'CDEF });

/// The type of a lowering's operand or result.
enum class EdgeType : uint8_t
{
    I32, ///< i32.
    I64, ///< i64.
    F32, ///< f32.
    F64, ///< f64.
};

/// One operation Task 10 lowers, by its text: its operand type and count, and its result type.
struct Lowering
{
    std::string_view text; ///< Its instruction.
    EdgeType operand;      ///< Its operands' type.
    uint8_t operands;      ///< 1 or 2.
    EdgeType result;       ///< Its result's type.
};

/// Every Task 10 lowering, and the float comparisons (Task 8's), whose NaN case is the one to check.
constexpr auto Lowerings = std::to_array<Lowering>({
    { "f32.abs", EdgeType::F32, 1, EdgeType::F32 },
    { "f32.neg", EdgeType::F32, 1, EdgeType::F32 },
    { "f32.ceil", EdgeType::F32, 1, EdgeType::F32 },
    { "f32.floor", EdgeType::F32, 1, EdgeType::F32 },
    { "f32.trunc", EdgeType::F32, 1, EdgeType::F32 },
    { "f32.nearest", EdgeType::F32, 1, EdgeType::F32 },
    { "f32.sqrt", EdgeType::F32, 1, EdgeType::F32 },
    { "f32.add", EdgeType::F32, 2, EdgeType::F32 },
    { "f32.sub", EdgeType::F32, 2, EdgeType::F32 },
    { "f32.mul", EdgeType::F32, 2, EdgeType::F32 },
    { "f32.div", EdgeType::F32, 2, EdgeType::F32 },
    { "f32.min", EdgeType::F32, 2, EdgeType::F32 },
    { "f32.max", EdgeType::F32, 2, EdgeType::F32 },
    { "f32.copysign", EdgeType::F32, 2, EdgeType::F32 },
    { "f32.eq", EdgeType::F32, 2, EdgeType::I32 },
    { "f32.ne", EdgeType::F32, 2, EdgeType::I32 },
    { "f32.lt", EdgeType::F32, 2, EdgeType::I32 },
    { "f32.gt", EdgeType::F32, 2, EdgeType::I32 },
    { "f32.le", EdgeType::F32, 2, EdgeType::I32 },
    { "f32.ge", EdgeType::F32, 2, EdgeType::I32 },
    { "f64.abs", EdgeType::F64, 1, EdgeType::F64 },
    { "f64.neg", EdgeType::F64, 1, EdgeType::F64 },
    { "f64.ceil", EdgeType::F64, 1, EdgeType::F64 },
    { "f64.floor", EdgeType::F64, 1, EdgeType::F64 },
    { "f64.trunc", EdgeType::F64, 1, EdgeType::F64 },
    { "f64.nearest", EdgeType::F64, 1, EdgeType::F64 },
    { "f64.sqrt", EdgeType::F64, 1, EdgeType::F64 },
    { "f64.add", EdgeType::F64, 2, EdgeType::F64 },
    { "f64.sub", EdgeType::F64, 2, EdgeType::F64 },
    { "f64.mul", EdgeType::F64, 2, EdgeType::F64 },
    { "f64.div", EdgeType::F64, 2, EdgeType::F64 },
    { "f64.min", EdgeType::F64, 2, EdgeType::F64 },
    { "f64.max", EdgeType::F64, 2, EdgeType::F64 },
    { "f64.copysign", EdgeType::F64, 2, EdgeType::F64 },
    { "f64.eq", EdgeType::F64, 2, EdgeType::I32 },
    { "f64.ne", EdgeType::F64, 2, EdgeType::I32 },
    { "f64.lt", EdgeType::F64, 2, EdgeType::I32 },
    { "f64.gt", EdgeType::F64, 2, EdgeType::I32 },
    { "f64.le", EdgeType::F64, 2, EdgeType::I32 },
    { "f64.ge", EdgeType::F64, 2, EdgeType::I32 },
    { "i32.trunc_f32_s", EdgeType::F32, 1, EdgeType::I32 },
    { "i32.trunc_f32_u", EdgeType::F32, 1, EdgeType::I32 },
    { "i32.trunc_f64_s", EdgeType::F64, 1, EdgeType::I32 },
    { "i32.trunc_f64_u", EdgeType::F64, 1, EdgeType::I32 },
    { "i64.trunc_f32_s", EdgeType::F32, 1, EdgeType::I64 },
    { "i64.trunc_f32_u", EdgeType::F32, 1, EdgeType::I64 },
    { "i64.trunc_f64_s", EdgeType::F64, 1, EdgeType::I64 },
    { "i64.trunc_f64_u", EdgeType::F64, 1, EdgeType::I64 },
    { "i32.trunc_sat_f32_s", EdgeType::F32, 1, EdgeType::I32 },
    { "i32.trunc_sat_f32_u", EdgeType::F32, 1, EdgeType::I32 },
    { "i32.trunc_sat_f64_s", EdgeType::F64, 1, EdgeType::I32 },
    { "i32.trunc_sat_f64_u", EdgeType::F64, 1, EdgeType::I32 },
    { "i64.trunc_sat_f32_s", EdgeType::F32, 1, EdgeType::I64 },
    { "i64.trunc_sat_f32_u", EdgeType::F32, 1, EdgeType::I64 },
    { "i64.trunc_sat_f64_s", EdgeType::F64, 1, EdgeType::I64 },
    { "i64.trunc_sat_f64_u", EdgeType::F64, 1, EdgeType::I64 },
    { "f32.convert_i32_s", EdgeType::I32, 1, EdgeType::F32 },
    { "f32.convert_i32_u", EdgeType::I32, 1, EdgeType::F32 },
    { "f32.convert_i64_s", EdgeType::I64, 1, EdgeType::F32 },
    { "f32.convert_i64_u", EdgeType::I64, 1, EdgeType::F32 },
    { "f64.convert_i32_s", EdgeType::I32, 1, EdgeType::F64 },
    { "f64.convert_i32_u", EdgeType::I32, 1, EdgeType::F64 },
    { "f64.convert_i64_s", EdgeType::I64, 1, EdgeType::F64 },
    { "f64.convert_i64_u", EdgeType::I64, 1, EdgeType::F64 },
    { "f32.demote_f64", EdgeType::F64, 1, EdgeType::F32 },
    { "f64.promote_f32", EdgeType::F32, 1, EdgeType::F64 },
    { "i32.reinterpret_f32", EdgeType::F32, 1, EdgeType::I32 },
    { "i64.reinterpret_f64", EdgeType::F64, 1, EdgeType::I64 },
    { "f32.reinterpret_i32", EdgeType::I32, 1, EdgeType::F32 },
    { "f64.reinterpret_i64", EdgeType::I64, 1, EdgeType::F64 },
    { "i32.div_s", EdgeType::I32, 2, EdgeType::I32 },
    { "i32.div_u", EdgeType::I32, 2, EdgeType::I32 },
    { "i32.rem_s", EdgeType::I32, 2, EdgeType::I32 },
    { "i32.rem_u", EdgeType::I32, 2, EdgeType::I32 },
    { "i64.div_s", EdgeType::I64, 2, EdgeType::I64 },
    { "i64.div_u", EdgeType::I64, 2, EdgeType::I64 },
    { "i64.rem_s", EdgeType::I64, 2, EdgeType::I64 },
    { "i64.rem_u", EdgeType::I64, 2, EdgeType::I64 },
});

/// The text name of @p type.
[[nodiscard]] std::string_view textOf(EdgeType type) noexcept
{
    static constexpr auto Names = std::to_array<std::string_view>({ "i32", "i64", "f32", "f64" });
    return Names[std::to_underlying(type)];
}

/// The values of @p type an operand of an operation of @p operands operands runs over: every edge, or for a
/// binary float operation the first BinaryEdgeCount and three more.
[[nodiscard]] std::vector<Value> edgesOf(EdgeType type, uint8_t operands)
{
    auto values = std::vector<Value> {};
    // A binary float operation's pairs: min's eight, then its Binary*Edges.
    auto const take =
        [&]<typename Bits>(std::span<Bits const> edges, std::span<Bits const> binary, auto box) {
            for (auto const [index, bits]: core::views::enumerate(edges))
            {
                if (operands == 2 && static_cast<std::size_t>(index) >= BinaryEdgeCount
                    && !std::ranges::contains(binary, bits))
                    continue;
                values.emplace_back(box(bits));
            }
        };
    switch (type)
    {
        // An integer division runs over every edge.
        case EdgeType::I32:
            take(std::span<uint32_t const> { I32ConversionEdges },
                 std::span<uint32_t const> { I32ConversionEdges },
                 [](uint32_t bits) { return Value { I32 { bits } }; });
            break;
        case EdgeType::I64:
            take(std::span<uint64_t const> { I64ConversionEdges },
                 std::span<uint64_t const> { I64ConversionEdges },
                 [](uint64_t bits) { return Value { I64 { bits } }; });
            break;
        case EdgeType::F32:
            take(std::span<uint32_t const> { F32LoweringEdges },
                 std::span<uint32_t const> { BinaryF32Edges },
                 [](uint32_t bits) { return Value { F32 { .bits = bits } }; });
            break;
        case EdgeType::F64:
            take(std::span<uint64_t const> { F64LoweringEdges },
                 std::span<uint64_t const> { BinaryF64Edges },
                 [](uint64_t bits) { return Value { F64 { .bits = bits } }; });
            break;
    }
    return values;
}

/// Every lowering of Lowerings, one function each in its order.
[[nodiscard]] std::string loweringsModule()
{
    auto wat = std::string { "(module" };
    for (auto const& lowering: Lowerings)
    {
        auto const operand = textOf(lowering.operand);
        wat += std::format(" (func (param {0}{1}) (result {2}) ({3} (local.get 0){4}))",
                           operand,
                           lowering.operands == 2 ? std::format(" {}", operand) : std::string {},
                           textOf(lowering.result),
                           lowering.text,
                           lowering.operands == 2 ? " (local.get 1)" : "");
    }
    return wat + ")";
}

/// Whose checks decide a numeric instruction's traps in a run.
enum class TrapChecks : uint8_t
{
    Translation,   ///< Translation's trapIfs before it, as every compile has them.
    LoweringAlone, ///< The backend lowering's own: translation's stripped (withoutNumericChecks()).
};

/// One way the lowerings are checked: whose checks decide, and the rewrite that leaves them deciding.
struct TrapCheckRow
{
    TrapChecks checks;          ///< Whose checks decide.
    std::string_view name;      ///< Its name, for the report.
    void (*rewrite)(Function&); ///< The rewrite before selection; none for none.
};

/// Both ways: a lowering's own checks are dead code behind translation's in the first, so only the second
/// shows that they trap.
constexpr auto TrapCheckTable = std::to_array<TrapCheckRow>({
    { .checks = TrapChecks::Translation, .name = "translation's", .rewrite = nullptr },
    { .checks = TrapChecks::LoweringAlone, .name = "the lowering's alone", .rewrite = &withoutNumericChecks },
});

/// The trapIfs of @p function.
[[nodiscard]] std::size_t trapIfsOf(Function const& function)
{
    auto count = std::size_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        if (function.instruction(index).operation == isoline::compiler::intermediate::Operation::TrapIf)
            ++count;
    return count;
}

/// The one value of a call that returned one, or its trap.
[[nodiscard]] std::expected<Value, TrapCode> valueOrTrap(
    std::expected<std::vector<Value>, Abrupt> const& called)
{
    if (!called)
    {
        auto const* trap = std::get_if<Trap>(&called.error());
        REQUIRE(trap != nullptr);
        return std::unexpected { trap->code };
    }
    REQUIRE(called->size() == 1);
    return called->front();
}

} // namespace

TEST_CASE("Arm64Lowering.loweringsMatchTheReference")
{
    // Every float, conversion and division lowering, executed: its result's bits, or its trap, equal the
    // reference interpreter's (numerics::'s kernels) in Deterministic mode, over every edge, at the baseline
    // and with Cssc where the CPU has it; with translation's checks, and with the lowering's alone.
    auto const wat = loweringsModule();
    auto const module = moduleOf(wat);
    for (auto const features: featureSetsOfThisCpu())
        for (auto const& checks: TrapCheckTable)
        {
            CAPTURE(features.contains(CpuFeature::Cssc));
            CAPTURE(checks.name);
            // What the rewrite stripped: none of translation's checks may be left behind the lowering's.
            auto stripped = std::size_t { 0 };
            auto rewrite = IrRewrite {};
            if (checks.rewrite != nullptr)
                rewrite = [&stripped, strip = checks.rewrite](Function& function) {
                    auto const before = trapIfsOf(function);
                    strip(function);
                    stripped += before - trapIfsOf(function);
                    CHECK(trapIfsOf(function) == 0);
                };
            auto instance = compiled(module, {}, CompileChoices { .features = features, .rewrite = rewrite });
            if (checks.checks == TrapChecks::LoweringAlone)
                CHECK(stripped > 0);
            for (auto const [index, lowering]: core::views::enumerate(Lowerings))
            {
                auto const codeIndex = static_cast<uint32_t>(index);
                auto const values = edgesOf(lowering.operand, lowering.operands);
                for (auto const [leftIndex, left]: core::views::enumerate(values))
                    for (auto const [rightIndex, right]: core::views::enumerate(values))
                    {
                        auto arguments = std::vector { left };
                        if (lowering.operands == 2)
                            arguments.push_back(right);
                        else if (rightIndex != 0)
                            continue;
                        // The edges by their positions in edgesOf()'s list.
                        INFO(lowering.text << " edge " << leftIndex << ", " << rightIndex);
                        CHECK(instance->call(codeIndex, arguments)
                              == runReference(module, codeIndex, arguments).outcome);
                    }
            }
            // The edges the plan names, against numerics:: directly.
            auto const indexOf = [](std::string_view text) {
                auto const found = std::ranges::find(Lowerings, text, &Lowering::text);
                REQUIRE(found != Lowerings.end());
                return static_cast<uint32_t>(std::ranges::distance(Lowerings.begin(), found));
            };
            auto const run = [&](std::string_view text, std::vector<Value> const& arguments) {
                return valueOrTrap(instance->call(indexOf(text), arguments));
            };
            namespace numerics = isoline::numerics;
            // nearest's ties go to the even neighbour.
            for (auto const value: { 0.5F, 1.5F, 2.5F, -0.5F, -2.5F })
            {
                auto const argument = F32 { .bits = std::bit_cast<uint32_t>(value) };
                CHECK(run("f32.nearest", { argument }) == Value { numerics::nearest(argument) });
            }
            // i32.trunc_f32_s at 2^31 − 0.5 (an f32 of 2^31), at −2^31 − 1 (an f32 of −2^31) and NaN; the f64
            // forms of the first two, where both are exact.
            CHECK(run("i32.trunc_f32_s", { F32 { .bits = 0x4F00'0000 } })
                  == std::unexpected { TrapCode::IntegerOverflow });
            CHECK(run("i32.trunc_f32_s", { F32 { .bits = 0xCF00'0000 } }) == Value { I32 { 0x8000'0000 } });
            CHECK(run("i32.trunc_f32_s", { F32 { .bits = 0x7FC0'0000 } })
                  == std::unexpected { TrapCode::InvalidConversionToInteger });
            CHECK(run("i32.trunc_f64_s", { F64 { .bits = 0x41DF'FFFF'FFE0'0000 } })
                  == Value { I32 { 0x7FFF'FFFF } });
            CHECK(run("i32.trunc_f64_s", { F64 { .bits = 0xC1E0'0000'0020'0000 } })
                  == std::unexpected { TrapCode::IntegerOverflow });
            // trunc_sat at ±inf and NaN.
            for (auto const bits:
                 { uint32_t { 0x7F80'0000 }, uint32_t { 0xFF80'0000 }, uint32_t { 0x7FC0'0000 } })
            {
                auto const argument = F32 { .bits = bits };
                CHECK(run("i32.trunc_sat_f32_s", { argument })
                      == Value { numerics::truncSaturating<I32, int32_t>(argument) });
                CHECK(run("i64.trunc_sat_f32_u", { argument })
                      == Value { numerics::truncSaturating<I64, uint64_t>(argument) });
            }
            // f32.convert_i64_u past 2^63, at 2^64 − 1 and at 2^24 + 1: one rounding.
            for (auto const value:
                 { (uint64_t { 1 } << 63U) + 1, ~uint64_t { 0 }, (uint64_t { 1 } << 24U) + 1 })
                CHECK(run("f32.convert_i64_u", { I64 { value } })
                      == Value { numerics::convert<F32, uint64_t>(I64 { value }) });
            // The minimum rem −1 is 0; the minimum div −1 traps, as does any division by zero.
            CHECK(run("i32.rem_s", { I32 { 0x8000'0000 }, I32 { 0xFFFF'FFFF } }) == Value { I32 { 0 } });
            CHECK(run("i64.rem_s", { I64 { 0x8000'0000'0000'0000 }, I64 { 0xFFFF'FFFF'FFFF'FFFF } })
                  == Value { I64 { 0 } });
            CHECK(run("i32.div_s", { I32 { 0x8000'0000 }, I32 { 0xFFFF'FFFF } })
                  == std::unexpected { TrapCode::IntegerOverflow });
            CHECK(run("i64.div_u", { I64 { 5 }, I64 { 0 } })
                  == std::unexpected { TrapCode::IntegerDivideByZero });
        }
}

namespace
{

/// Both Spectre modes: every executed memory case runs clamped and unclamped.
constexpr auto SpectreModes =
    std::to_array({ isoline::compiler::SpectreGuard::Enabled, isoline::compiler::SpectreGuard::Disabled });

/// Whether a value of @p T is a number with its bits (a named concept, not `if constexpr (requires ...)` in
/// the lambda that visits it, which MSVC 19.52 mis-evaluates).
template <typename T>
concept HasBits = requires(T const& value) { value.bits; };

/// @p outcome as text, for a failure's message: its results' bits, or its trap's code and subject.
std::string textOf(std::expected<std::vector<Value>, Abrupt> const& outcome)
{
    if (!outcome)
    {
        auto const* trap = std::get_if<Trap>(&outcome.error());
        if (trap == nullptr)
            return "abrupt";
        return std::format("trap {} subject {}",
                           std::to_underlying(trap->code),
                           trap->subject ? std::to_string(*trap->subject) : std::string { "none" });
    }
    auto text = std::string {};
    for (auto const& value: *outcome)
        std::visit(
            [&](auto const& alternative) {
                if constexpr (HasBits<decltype(alternative)>)
                    text += std::format("{:#x} ", static_cast<uint64_t>(alternative.bits));
                else
                    text += "value ";
            },
            value);
    return text;
}

/// @p module's function @p codeIndex called with @p arguments on @p instance and on the reference
/// interpreter: the same results, or the same trap with the same subject.
void matchesTheReference(CompiledInstance& instance,
                         std::shared_ptr<isoline::validate::ValidatedModule const> const& module,
                         uint32_t codeIndex,
                         std::vector<Value> const& arguments)
{
    auto const called = instance.call(codeIndex, arguments);
    auto const expected = runReference(module, codeIndex, arguments).outcome;
    INFO("compiled " << textOf(called) << " reference " << textOf(expected));
    CHECK(called == expected);
}

/// The wrap of every function replaced by an i64.or of its operand with itself, its I32 result kept: the
/// index's register then holds bits 32–63 too, as the guards' contract allows any I32 register to
/// (intermediate/Guards.hpp), so that only a memory32 address computed through uxtw reads the low word.
void wrapKeepsTheHighWord(Function& function)
{
    auto builder = isoline::compiler::intermediate::Builder { function };
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
    {
        auto& instruction = function.instruction(index);
        if (instruction.operation != isoline::compiler::intermediate::Operation::I32WrapI64)
            continue;
        auto const operand = function.operands(instruction.operands)[0];
        instruction.operation = isoline::compiler::intermediate::Operation::I64Or;
        instruction.type = isoline::compiler::intermediate::Type::I64;
        builder.replaceOperands(index, std::array { operand, operand });
    }
}

} // namespace

TEST_CASE("Arm64Memory.wrappedIndexUsesTheLowWord")
{
    // Review Focus 2: i64 0x1'0000'0010, wrapped, then i32.load reads address 16, at offset 0 (the register
    // offset unclamped) and 4. Then the wrap's high word kept in the index's register: still address 16.
    constexpr auto Wat = std::string_view { R"((module (memory 1)
  (data (i32.const 16) "\2a\00\00\00\00\00\00\00\00")
  (func (param i64) (result i32) (i32.load (i32.wrap_i64 (local.get 0))))
  (func (param i64) (result i32) (i32.load offset=4 (i32.wrap_i64 (i64.sub (local.get 0) (i64.const 4)))))
  (func (param i64) (result i32) (i32.load8_u (i32.wrap_i64 (local.get 0)))))
)" };
    auto const module = moduleOf(Wat);
    auto const arguments = std::vector<Value> { I64 { 0x1'0000'0010 } };
    for (auto const spectre: SpectreModes)
        for (auto const& rewrite: { IrRewrite {}, IrRewrite { wrapKeepsTheHighWord } })
            for (auto const barrier: { isoline::compiler::SpeculationBarrier::None,
                                       isoline::compiler::SpeculationBarrier::AfterClamp })
            {
                CAPTURE(static_cast<int>(spectre), static_cast<bool>(rewrite), static_cast<int>(barrier));
                auto instance = compiled(
                    module,
                    {},
                    CompileChoices { .rewrite = rewrite, .spectre = spectre, .speculationBarrier = barrier });
                for (auto const codeIndex: { 0U, 1U, 2U })
                {
                    INFO(codeIndex);
                    CHECK(instance->call(codeIndex, arguments)
                          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { 42 } } });
                    matchesTheReference(*instance, module, codeIndex, arguments);
                }
            }
}

TEST_CASE("Arm64Memory.indexClampEdgesMatchTheReference")
{
    // The index clamp (intermediate::MemoryClamp::Index) is taken only where offset 0 + size lies within the
    // memory's declared minimum: a span equal to the minimum takes it, one byte more keeps the pointer clamp,
    // as does a maximal offset. Each traps exactly where the reference does, at every index across the bound,
    // and a loop that grows the memory each iteration reads its new last word: the bound is the one read
    // after the grow, the limit made from it in its block.
    constexpr auto Wat = std::string_view { R"((module
  (memory $equal 8 (pagesize 1))
  (memory $short 7 (pagesize 1))
  (func (param i32) (result i64) (i64.load $equal (local.get 0)))
  (func (param i32) (result i64) (i64.load $short (local.get 0)))
  (func (param i32) (result i64) (i64.load $equal offset=0xFFFFFFF8 (local.get 0)))
  (func (param i32) (result i64)
    (local $sum i64)
    (loop $grow
      (drop (memory.grow $equal (i32.const 1)))
      (i64.store $equal (i32.sub (memory.size $equal) (i32.const 8)) (i64.extend_i32_u (memory.size $equal)))
      (local.set $sum (i64.add (local.get $sum)
        (i64.load $equal (i32.sub (memory.size $equal) (i32.const 8)))))
      (br_if $grow (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    (i64.add (local.get $sum) (i64.load $equal (i32.sub (memory.size $equal) (i32.const 7))))))
)" };
    auto const module = moduleOf(Wat);
    for (auto const spectre: SpectreModes)
    {
        CAPTURE(static_cast<int>(spectre));
        auto instance = compiled(module, {}, CompileChoices { .spectre = spectre });
        for (auto const index: { 0U, 1U, 6U, 7U, 8U, 0xFFFF'FFF8U, 0xFFFF'FFFFU })
            for (auto const codeIndex: { 0U, 1U, 2U })
            {
                CAPTURE(index, codeIndex);
                matchesTheReference(*instance, module, codeIndex, { I32 { index } });
            }
        // Grown three times, then an access one byte past the last word traps.
        auto const thrice = std::vector<Value> { I32 { 3 } };
        auto grown = compiled(module, {}, CompileChoices { .spectre = spectre });
        CHECK(trapOf(grown->call(3, thrice)) == TrapCode::OutOfBoundsMemoryAccess);
        auto fresh = compiled(module, {}, CompileChoices { .spectre = spectre });
        matchesTheReference(*fresh, module, 3, thrice);
    }
}

TEST_CASE("Arm64Memory.straddlingAccessTraps")
{
    // Every width and both address types: an access whose end, index + offset + size, is the memory's size
    // runs; one byte further it traps OutOfBoundsMemoryAccess, the bytes it would straddle unwritten. Each
    // store probe starts from a zeroed memory, as each reference run starts afresh: one that traps must leave
    // every byte zero (no partial write), one that runs reads its last byte back.
    struct Access
    {
        std::string_view text; ///< Its instruction.
        uint32_t size;         ///< Its bytes.
        std::string_view type; ///< What it loads or stores; none for a store's result.
        bool isStore;          ///< Whether it stores.
    };
    constexpr auto Accesses = std::to_array<Access>({
        { "i32.load8_u", 1, "i32", false },
        { "i32.load16_s", 2, "i32", false },
        { "i32.load", 4, "i32", false },
        { "i64.load32_s", 4, "i64", false },
        { "i64.load", 8, "i64", false },
        { "f32.load", 4, "f32", false },
        { "f64.load", 8, "f64", false },
        { "i32.store8", 1, "i32", true },
        { "i32.store16", 2, "i32", true },
        { "i64.store32", 4, "i64", true },
        { "i64.store", 8, "i64", true },
        { "f64.store", 8, "f64", true },
    });
    constexpr auto Page = uint64_t { 65'536 };
    for (auto const addressType: { std::string_view { "i32" }, std::string_view { "i64" } })
    {
        auto wat = std::format("(module (memory {} 1)", addressType);
        for (auto const& access: Accesses)
            for (auto const offset: { 0U, 4U })
            {
                // A store that runs then reads the memory's last byte back.
                if (access.isStore)
                    wat += std::format(
                        " (func (param {0}) (result i32) ({1} offset={2} (local.get 0) ({3}.const -1))"
                        " (i32.load8_u ({0}.const {4})))",
                        addressType,
                        access.text,
                        offset,
                        access.type,
                        Page - 1);
                else
                    wat += std::format(" (func (param {}) (result {}) ({} offset={} (local.get 0)))",
                                       addressType,
                                       access.type,
                                       access.text,
                                       offset);
            }
        wat += ")";
        auto const module = moduleOf(wat);
        for (auto const spectre: SpectreModes)
        {
            CAPTURE(addressType, static_cast<int>(spectre));
            auto instance = compiled(module, {}, CompileChoices { .spectre = spectre });
            auto codeIndex = 0U;
            for (auto const& access: Accesses)
                for (auto const offset: { 0U, 4U })
                {
                    INFO(access.text << " offset " << offset);
                    for (auto const past: { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 2 } })
                    {
                        auto const index = Page - access.size - offset + past;
                        auto const argument = addressType == "i32"
                                                  ? Value { I32 { static_cast<uint32_t>(index) } }
                                                  : Value { I64 { index } };
                        auto const arguments = std::vector<Value> { argument };
                        auto& store = instance->store();
                        auto const memory = store.moduleInstance(0).memories[0];
                        if (access.isStore)
                            std::ranges::fill(store.memory(memory).bytes(), std::byte { 0 });
                        auto const called = instance->call(codeIndex, arguments);
                        auto const expected = runReference(module, codeIndex, arguments).outcome;
                        INFO("past " << past << " compiled " << textOf(called) << " reference "
                                     << textOf(expected));
                        CHECK((trapOf(called) == TrapCode::OutOfBoundsMemoryAccess) == (past != 0));
                        CHECK(called == expected);
                        if (access.isStore && past != 0)
                            CHECK(std::ranges::all_of(
                                std::as_const(store).memory(memory).bytes(),
                                [](std::byte value) { return value == std::byte { 0 }; }));
                    }
                    ++codeIndex;
                }
        }
    }
}

TEST_CASE("Arm64Memory.largeStaticOffsetReadsTheRightByte")
{
    // offset 0x1'0000 with index 3 reads byte 0x1'0003, both clamped and not: never byte 3, and never past.
    constexpr auto Wat = std::string_view { R"((module (memory 2)
  (data (i32.const 3) "\11") (data (i32.const 65539) "\5a")
  (func (param i32) (result i32) (i32.load8_u offset=65536 (local.get 0)))
  (func (param i64) (result i32) (i32.load8_u offset=65536 (i32.wrap_i64 (local.get 0))))
  (func (param i32) (result i32) (i32.load8_u offset=131071 (local.get 0))))
)" };
    auto const module = moduleOf(Wat);
    for (auto const spectre: SpectreModes)
    {
        CAPTURE(static_cast<int>(spectre));
        auto instance = compiled(module, {}, CompileChoices { .spectre = spectre });
        auto const three = std::vector<Value> { I32 { 3 } };
        CHECK(instance->call(0, three)
              == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { 0x5A } } });
        matchesTheReference(*instance, module, 0, three);
        matchesTheReference(*instance, module, 1, std::vector<Value> { I64 { 0xFFFF'FFFF'0000'0003 } });
        // The last byte, and one past it.
        for (auto const index: { 0U, 1U, 0xFFFF'FFFFU })
            matchesTheReference(*instance, module, 2, std::vector<Value> { I32 { index } });
    }
}

TEST_CASE("Arm64Memory.tablesReferencesAndGlobalsMatchTheReference")
{
    // call_indirect's checks in their order (an element past the table, a null one, a type that differs), the
    // table's element read and written field by field, ref.func, ref.is_null, the globals of every type, and
    // a second memory's base and bound: each against the reference interpreter, both Spectre modes.
    constexpr auto Wat = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (type $nothing (func))
  (table $t 4 funcref)
  (memory 1) (memory $second 2)
  (global $g (mut i32) (i32.const 7)) (global $w (mut i64) (i64.const 0)) (global $f (mut f32) (f32.const 0))
  (global $d (mut f64) (f64.const 1.5)) (global $r (mut funcref) (ref.null func))
  (func $double (type $unary) (i32.mul (local.get 0) (i32.const 2)))
  (func $none (type $nothing))
  (elem (table $t) (i32.const 0) func $double $none)
  (func (param $element i32) (param $value i32) (result i32)
    (call_indirect $t (type $unary) (local.get $value) (local.get $element)))
  (func (param i32 i32) (result i32) (local i32)
    (table.set $t (local.get 1) (table.get $t (local.get 0)))
    (local.set 2 (ref.is_null (table.get $t (local.get 1))))
    (table.set $t (local.get 1) (ref.null func)) (local.get 2))
  (func (result i32) (table.size $t))
  (func (param i32) (result i32) (table.set $t (i32.const 3) (ref.func $double))
    (call_indirect $t (type $unary) (local.get 0) (i32.const 3)))
  (func (param i32) (result i32) (global.set $r (table.get $t (local.get 0))) (ref.is_null (global.get $r)))
  (func (param i32) (result i32) (global.set $g (local.get 0)) (global.get $g))
  (func (param i64) (result i64) (global.set $w (local.get 0)) (global.get $w))
  (func (param f32) (result f32) (global.set $f (local.get 0)) (global.get $f))
  (func (param f64) (result f64) (global.set $d (local.get 0)) (global.get $d))
  (func (param i32) (result i32) (i32.store $second (local.get 0) (i32.const 99)) (i32.load $second (local.get 0)))
  (func (result i32) (memory.size $second))
  (func (result i32) (ref.is_null (ref.func $none)))
  (func (param i32) (result funcref) (table.get $t (local.get 0)))
  (func (result funcref) (ref.func $none))
  (func (param i32) (result funcref) (global.set $r (table.get $t (local.get 0))) (global.get $r))
  (func (param i32) (result funcref) (local funcref)
    (table.set $t (i32.const 2) (table.get $t (local.get 0))) (local.set 1 (table.get $t (i32.const 2)))
    (table.set $t (i32.const 2) (ref.null func)) (local.get 1)))
)" };
    auto const module = moduleOf(Wat);
    // Code indices: $double and $none are 0 and 1.
    for (auto const spectre: SpectreModes)
    {
        CAPTURE(static_cast<int>(spectre));
        auto instance = compiled(module, {}, CompileChoices { .spectre = spectre });
        for (auto const element: { 0U, 1U, 2U, 3U, 4U, 0xFFFF'FFFFU })
        {
            INFO("element " << element);
            matchesTheReference(*instance, module, 2, std::vector<Value> { I32 { element }, I32 { 21 } });
            matchesTheReference(*instance, module, 3, std::vector<Value> { I32 { element }, I32 { 2 } });
            matchesTheReference(*instance, module, 6, std::vector<Value> { I32 { element } });
        }
        CHECK(trapOf(instance->call(2, std::vector<Value> { I32 { 1 }, I32 { 21 } }))
              == TrapCode::IndirectCallTypeMismatch);
        CHECK(trapOf(instance->call(2, std::vector<Value> { I32 { 2 }, I32 { 21 } }))
              == TrapCode::UninitializedElement);
        CHECK(trapOf(instance->call(2, std::vector<Value> { I32 { 4 }, I32 { 21 } }))
              == TrapCode::UndefinedElement);
        matchesTheReference(*instance, module, 4, {});
        matchesTheReference(*instance, module, 5, std::vector<Value> { I32 { 5 } });
        for (auto const value: { 0U, 1U, 0x8000'0000U, 0xFFFF'FFFFU })
            matchesTheReference(*instance, module, 7, std::vector<Value> { I32 { value } });
        for (auto const value: { uint64_t { 0 }, uint64_t { 0x8000'0000'0000'0001 }, ~uint64_t { 0 } })
            matchesTheReference(*instance, module, 8, std::vector<Value> { I64 { value } });
        matchesTheReference(*instance, module, 9, std::vector<Value> { F32 { 0xC0490FDBU } });
        matchesTheReference(*instance, module, 10, std::vector<Value> { F64 { 0x7FF8'0000'0000'0001U } });
        for (auto const index: { 0U, 131'068U, 131'069U, 0xFFFF'FFFFU })
            matchesTheReference(*instance, module, 11, std::vector<Value> { I32 { index } });
        matchesTheReference(*instance, module, 12, {});
        matchesTheReference(*instance, module, 13, {});
        // References as results: every field of a table's element, read, written and moved through a global.
        matchesTheReference(*instance, module, 15, {});
        for (auto const element: { 0U, 1U, 2U, 4U })
            for (auto const codeIndex: { 14U, 16U, 17U })
            {
                INFO("element " << element << " function " << codeIndex);
                matchesTheReference(*instance, module, codeIndex, std::vector<Value> { I32 { element } });
            }
    }
}

TEST_CASE("Arm64Memory.guardsOfThePassesMatchTheReference")
{
    // The passes' guards executed: accesses a dominating check covers (guardAddress), constant ones within
    // the minimum (inBoundsAddress), at the edges of the memory, both Spectre modes.
    constexpr auto Wat = std::string_view { R"((module (memory 1)
  (data (i32.const 0) "\01\02\03\04\05\06\07\08\09\0a\0b\0c\0d\0e\0f\10")
  (data (i32.const 65520) "\f0\f1\f2\f3\f4\f5\f6\f7\f8\f9\fa\fb\fc\fd\fe\ff")
  (func (param i32) (result i64)
    (i64.add (i64.add (i64.load offset=0 (local.get 0)) (i64.load offset=4 (local.get 0)))
             (i64.extend_i32_u (i32.load8_u offset=7 (local.get 0)))))
  (func (result i32) (i32.add (i32.load (i32.const 4)) (i32.load16_u (i32.const 65534)))))
)" };
    auto const module = moduleOf(Wat);
    for (auto const spectre: SpectreModes)
    {
        CAPTURE(static_cast<int>(spectre));
        auto instance = compiled(module, {}, CompileChoices { .spectre = spectre });
        for (auto const index: { 0U, 1U, 65'524U, 65'525U, 65'528U, 0xFFFF'FFFFU })
        {
            INFO(index);
            matchesTheReference(*instance, module, 0, std::vector<Value> { I32 { index } });
        }
        matchesTheReference(*instance, module, 1, {});
    }
}

TEST_CASE("Arm64Memory.callIndirectReachesAHostImport")
{
    // A table's element that is a host import: call_indirect takes the host-call path, which reads the
    // function address from the reference's word (bits 32–63), not the compiled code of its dispatch row.
    constexpr auto Wat = std::string_view { R"((module
  (import "host" "twice" (func $twice (param i32) (result i32)))
  (type $unary (func (param i32) (result i32)))
  (table $t 2 funcref)
  (elem (table $t) (i32.const 1) func $twice)
  (func (param $element i32) (param $value i32) (result i32)
    (call_indirect $t (type $unary) (local.get $value) (local.get $element))))
)" };
    auto options = InstanceOptions {};
    options.imports = [](isoline::runtime::Store& store) {
        auto const address =
            store.addHostFunction(isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                                              .results = { isoline::binary::I32 } },
                                  isoline::runtime::makeHostFunction(
                                      [](isoline::runtime::HostContext& /*context*/,
                                         std::span<Value const> arguments,
                                         std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                                          results[0] = I32 { 2 * std::get<I32>(arguments[0]).bits };
                                          return {};
                                      }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto const module = moduleOf(Wat);
    for (auto const spectre: SpectreModes)
    {
        CAPTURE(static_cast<int>(spectre));
        auto instance = compiled(module, options, CompileChoices { .spectre = spectre });
        for (auto const element: { 0U, 1U, 2U })
        {
            INFO("element " << element);
            auto const arguments = std::vector<Value> { I32 { element }, I32 { 21 } };
            auto const called = instance->call(0, arguments);
            auto const expected = runReference(module, 0, arguments, options).outcome;
            INFO("compiled " << textOf(called) << " reference " << textOf(expected));
            CHECK(called == expected);
        }
        CHECK(instance->call(0, std::vector<Value> { I32 { 1 }, I32 { 21 } })
              == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { 42 } } });
    }
}
