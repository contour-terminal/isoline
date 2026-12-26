// SPDX-License-Identifier: Apache-2.0
//
// Review Focus 2 over every numeric instruction: compiled code computes, on the edge values of its operand
// types, the bits the reference interpreter computes, or traps with its trap, in Deterministic mode, with and
// without the optional CPU features its selection rows are gated on; and the host's floating-point
// environment never reaches it.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cfenv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/FloatEnvironment.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::binary::OpcodeInfo;
using isoline::binary::ValueKind;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::runtime::Abrupt;
using isoline::runtime::ExecutionMode;
using isoline::runtime::Value;

namespace
{

/// The edges of i32: both ends of each signed and unsigned range, ±1, 0, a shift count's wrap, and one bit
/// that only a 32-bit reinterpretation keeps.
constexpr auto I32Edges = std::to_array<uint32_t>(
    { 0, 1, 2, 0xFFFF'FFFF, 0x7FFF'FFFF, 0x8000'0000, 0x8000'0001, 31, 32, 33, 0x0000'FF80, 0x8000'7FFF });

/// The edges of i64, as I32Edges.
constexpr auto I64Edges = std::to_array<uint64_t>({ 0,
                                                    1,
                                                    2,
                                                    ~uint64_t { 0 },
                                                    0x7FFF'FFFF'FFFF'FFFF,
                                                    0x8000'0000'0000'0000,
                                                    0x8000'0000'0000'0001,
                                                    63,
                                                    64,
                                                    0x0000'0000'8000'0000,
                                                    0x0000'0001'0000'0000,
                                                    0xFFFF'FFFF'0000'0000 });

/// The edges of f32: both zeros, ±1, ±0.5 and 2.5 (ties), both infinities, quiet and signalling NaNs of both
/// signs with payloads, the smallest subnormal, the largest finite, and the truncations' bounds (±2^31, the
/// largest f32 below 2^31, 2^32, 2^63, 2^64, −2^31 − 256).
constexpr auto F32Edges = std::to_array<uint32_t>(
    { 0x0000'0000, 0x8000'0000, 0x3F80'0000, 0xBF80'0000, 0x3F00'0000, 0xBF00'0000, 0x4020'0000, 0x7F80'0000,
      0xFF80'0000, 0x7FC0'0000, 0xFFC0'0001, 0x7FA0'0000, 0xFF80'0001, 0x0000'0001, 0x7F7F'FFFF, 0x4F00'0000,
      0xCF00'0000, 0x4EFF'FFFF, 0x4F80'0000, 0x5F00'0000, 0x5F80'0000, 0xCF00'0001 });

/// The edges of f64, as F32Edges, with −2^31 − 1 and −2^31 − 0.5 for i32's truncations.
constexpr auto F64Edges = std::to_array<uint64_t>(
    { 0x0000'0000'0000'0000, 0x8000'0000'0000'0000, 0x3FF0'0000'0000'0000, 0xBFF0'0000'0000'0000,
      0x3FE0'0000'0000'0000, 0xBFE0'0000'0000'0000, 0x4004'0000'0000'0000, 0x7FF0'0000'0000'0000,
      0xFFF0'0000'0000'0000, 0x7FF8'0000'0000'0000, 0xFFF8'0000'0000'0001, 0x7FF4'0000'0000'0000,
      0xFFF0'0000'0000'0001, 0x0000'0000'0000'0001, 0x7FEF'FFFF'FFFF'FFFF, 0x41E0'0000'0000'0000,
      0xC1E0'0000'0000'0000, 0x41DF'FFFF'FFC0'0000, 0x41F0'0000'0000'0000, 0x43E0'0000'0000'0000,
      0x43F0'0000'0000'0000, 0xC1E0'0000'0020'0000, 0xC1E0'0000'0010'0000, 0x3810'0000'0000'0000 });

/// The edge values of @p kind.
[[nodiscard]] std::vector<Value> edgesOf(ValueKind kind)
{
    auto values = std::vector<Value> {};
    switch (kind)
    {
        case ValueKind::I32:
            for (auto const bits: I32Edges)
                values.emplace_back(isoline::runtime::I32 { .bits = bits });
            break;
        case ValueKind::I64:
            for (auto const bits: I64Edges)
                values.emplace_back(isoline::runtime::I64 { .bits = bits });
            break;
        case ValueKind::F32:
            for (auto const bits: F32Edges)
                values.emplace_back(isoline::runtime::F32 { .bits = bits });
            break;
        case ValueKind::F64:
            for (auto const bits: F64Edges)
                values.emplace_back(isoline::runtime::F64 { .bits = bits });
            break;
        case ValueKind::V128:
        case ValueKind::Ref: FAIL("not a numeric kind"); break;
    }
    return values;
}

/// Whether @p kind is a number's.
[[nodiscard]] constexpr bool isNumber(ValueKind kind) noexcept
{
    return kind == ValueKind::I32 || kind == ValueKind::I64 || kind == ValueKind::F32
           || kind == ValueKind::F64;
}

/// Whether @p info is a numeric instruction the compiler compiles: no immediate (the constants have one), a
/// fixed signature of numbers to one number, of a compiled feature.
[[nodiscard]] bool isNumeric(OpcodeInfo const& info) noexcept
{
    if (info.immediate != isoline::binary::ImmediateKind::None
        || info.signature == isoline::binary::OpcodeSignature::Special)
        return false;
    auto const& signature = isoline::binary::SignatureTable[static_cast<std::size_t>(info.signature)];
    return !signature.paramKinds().empty() && signature.resultKinds().size() == 1
           && std::ranges::all_of(signature.paramKinds(), &isNumber)
           && std::ranges::all_of(signature.resultKinds(), &isNumber)
           && isoline::compiler::compiledFeatures().includes(info.required);
}

/// The module of one function that applies @p info to its parameters, exported as its code index 0.
[[nodiscard]] std::shared_ptr<isoline::validate::ValidatedModule const> moduleApplying(OpcodeInfo const& info)
{
    using namespace isoline::binary::testing;
    auto const& signature = isoline::binary::SignatureTable[static_cast<std::size_t>(info.signature)];
    auto type = isoline::binary::FuncType {};
    auto body = Bytes {};
    for (auto const [position, kind]: core::views::enumerate(signature.paramKinds()))
    {
        type.params.push_back(isoline::binary::ValueType { .kind = kind });
        body = code({ body, localGet(static_cast<uint32_t>(position)) });
    }
    type.results.push_back(isoline::binary::ValueType { .kind = signature.resultKinds().front() });
    body = info.prefix == isoline::binary::NoPrefix ? code({ body, { static_cast<uint8_t>(info.code) } })
                                                    : code({ body, { info.prefix }, encodeU32(info.code) });
    auto builder = ModuleBuilder {};
    builder.type(type).function(0, {}, body);
    auto loaded = isoline::validate::ValidatedModule::load(
        builder.build(), isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
    REQUIRE(loaded.has_value());
    return std::move(*loaded);
}

/// The CPU feature sets the compiled code is checked under: the baseline, and every feature the running CPU
/// has (x86-64's SSE4.1 rounding, POPCNT, LZCNT and BMI1's TZCNT; arm64's FEAT_CSSC), so each gated row's
/// baseline fallback and the gated row itself.
[[nodiscard]] std::vector<CpuFeatures> featureSetsOfThisCpu()
{
    auto const cpu = isoline::execution::HostCpuFeatureProbe {}.features();
    auto sets = std::vector<CpuFeatures> { CpuFeatures {} };
    if (cpu != CpuFeatures {})
        sets.push_back(cpu);
    return sets;
}

/// The features of @p features, by enumerator, for a failure's report.
[[nodiscard]] std::vector<CpuFeature> featuresIn(CpuFeatures features)
{
    auto contained = std::vector<CpuFeature> {};
    for (auto const& row: isoline::compiler::machine::CpuFeatureTable)
        if (features.contains(row.feature))
            contained.push_back(row.feature);
    return contained;
}

/// One module instantiated on the reference interpreter, its functions called again and again.
class ReferenceInstance
{
  public:
    explicit ReferenceInstance(std::shared_ptr<isoline::validate::ValidatedModule const> module):
        _store { isoline::execution::testing::HarnessLimits,
                 isoline::runtime::StoreServices { .allocator = _allocator } }
    {
        auto const instantiated = isoline::runtime::instantiate(_store, _interpreter, std::move(module), {});
        REQUIRE(instantiated.has_value());
        _functions = _store.moduleInstance(*instantiated).functions;
    }

    /// Calls function @p index with @p arguments.
    [[nodiscard]] std::expected<std::vector<Value>, Abrupt> call(uint32_t index,
                                                                 std::span<Value const> arguments)
    {
        auto const function = _functions.at(index);
        auto results = std::vector<Value>(_store.functionType(function).results.size());
        auto const invoked =
            isoline::runtime::invokeChecked(_store, _interpreter, function, arguments, results);
        if (!invoked.outcome)
            return std::unexpected { invoked.outcome.error() };
        return results;
    }

  private:
    isoline::runtime::HeapMemoryAllocator _allocator;
    isoline::runtime::Store _store;
    isoline::reference::ReferenceInterpreter _interpreter;
    std::vector<isoline::runtime::FuncAddr> _functions;
};

/// Whether two outcomes agree: the same result bits, or a trap of the same code.
[[nodiscard]] bool agree(std::expected<std::vector<Value>, Abrupt> const& compiled,
                         std::expected<std::vector<Value>, Abrupt> const& reference)
{
    if (compiled.has_value() != reference.has_value())
        return false;
    if (compiled)
        return *compiled == *reference;
    auto const* const compiledTrap = std::get_if<isoline::runtime::Trap>(&compiled.error());
    auto const* const referenceTrap = std::get_if<isoline::runtime::Trap>(&reference.error());
    return compiledTrap != nullptr && referenceTrap != nullptr && compiledTrap->code == referenceTrap->code;
}

/// Whether a value of @p T is a number with its bits (a named concept, not `if constexpr (requires ...)` in
/// the lambda that visits it, which MSVC 19.52 mis-evaluates).
template <typename T>
concept HasBits = requires(T const& value) { value.bits; };

/// @p values' bits, for a failure's report.
[[nodiscard]] std::string describe(std::span<Value const> values)
{
    auto text = std::string {};
    for (auto const& value: values)
        text += std::visit(
            [](auto const& number) -> std::string {
                if constexpr (HasBits<decltype(number)>)
                    return std::format("{:#x} ", number.bits);
                else
                    return "? ";
            },
            value);
    return text;
}

/// Every combination of @p edges' values, one per operand, in order.
[[nodiscard]] std::vector<std::vector<Value>> combinationsOf(std::span<std::vector<Value> const> edges)
{
    auto combinations = std::vector<std::vector<Value>> { {} };
    for (auto const& values: edges)
    {
        auto next = std::vector<std::vector<Value>> {};
        for (auto const& prefix: combinations)
            for (auto const& value: values)
            {
                auto combination = prefix;
                combination.push_back(value);
                next.push_back(std::move(combination));
            }
        combinations = std::move(next);
    }
    return combinations;
}

/// The text format's literal of the @p Float of bits @p bits: a NaN with its sign and payload, an infinity,
/// or the number in hexadecimal, exact.
template <typename Float, typename Bits>
[[nodiscard]] std::string literalOf(Bits bits)
{
    auto const value = std::bit_cast<Float>(bits);
    auto const sign = std::signbit(value) ? "-" : "";
    if (std::isnan(value))
    {
        constexpr auto Payload = (Bits { 1 } << (std::numeric_limits<Float>::digits - 1)) - 1;
        return std::format("{}nan:{:#x}", sign, bits & Payload);
    }
    if (std::isinf(value))
        return std::format("{}inf", sign);
    return std::format("{}0x{:a}", sign, std::fabs(value));
}

} // namespace

TEST_CASE("NumericEdges.everyNumericOpcodeMatchesOnEdgeValues")
{
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto opcodes = 0;
    auto calls = 0;
    for (auto const& info: isoline::binary::OpcodeTable)
    {
        if (!isNumeric(info))
            continue;
        CAPTURE(info.text);
        ++opcodes;
        auto const module = moduleApplying(info);
        auto reference = ReferenceInstance { module };
        auto const& signature = isoline::binary::SignatureTable[static_cast<std::size_t>(info.signature)];
        auto edges = std::vector<std::vector<Value>> {};
        for (auto const kind: signature.paramKinds())
            edges.push_back(edgesOf(kind));
        auto const combinations = combinationsOf(edges);
        for (auto const features: featureSetsOfThisCpu())
        {
            CAPTURE(featuresIn(features));
            auto created =
                CompiledInstance::create(module, hostConfig(ExecutionMode::Deterministic, features));
            REQUIRE(created.has_value());
            auto& compiled = **created;
            for (auto const& arguments: combinations)
            {
                CAPTURE(describe(arguments));
                auto const expected = reference.call(0, arguments);
                auto const actual = compiled.call(0, arguments);
                CHECK(agree(actual, expected));
                ++calls;
            }
        }
    }
    CHECK(opcodes == 136);
    CHECK(calls > opcodes * 100);
}

TEST_CASE("NumericEdges.constantFloatOperandsMatchOnEdgeValues")
{
    // The same with one operand a constant, which x86-64 reads from the function's pool as the instruction's
    // memory operand, a commutative operation's on either side: every edge value as the constant, left and
    // right, against every edge value.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    struct Operand
    {
        std::string_view type; ///< Its type's name.
        ValueKind kind;        ///< Its type's kind.
    };
    auto calls = std::size_t { 0 };
    for (auto const& [type, kind]:
         std::to_array<Operand>({ { "f32", ValueKind::F32 }, { "f64", ValueKind::F64 } }))
    {
        auto const edges = edgesOf(kind);
        auto const constantOf = [&](Value const& value) {
            return kind == ValueKind::F32
                       ? std::format("(f32.const {})",
                                     literalOf<float>(std::get<isoline::runtime::F32>(value).bits))
                       : std::format("(f64.const {})",
                                     literalOf<double>(std::get<isoline::runtime::F64>(value).bits));
        };
        for (auto const operation: std::to_array<std::string_view>({ "add", "sub", "mul", "div" }))
        {
            CAPTURE(type, operation);
            auto text = std::string { "(module\n" };
            for (auto const& constant: edges)
            {
                text += std::format("(func (param {0}) (result {0}) ({0}.{1} (local.get 0) {2}))\n",
                                    type,
                                    operation,
                                    constantOf(constant));
                text += std::format("(func (param {0}) (result {0}) ({0}.{1} {2} (local.get 0)))\n",
                                    type,
                                    operation,
                                    constantOf(constant));
            }
            auto const module = moduleOf(text + ")");
            auto reference = ReferenceInstance { module };
            for (auto const features: featureSetsOfThisCpu())
            {
                CAPTURE(featuresIn(features));
                auto created =
                    CompiledInstance::create(module, hostConfig(ExecutionMode::Deterministic, features));
                REQUIRE(created.has_value());
                for (auto const function:
                     std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(edges.size()) * 2))
                    for (auto const& argument: edges)
                    {
                        auto const arguments = std::span { &argument, 1 };
                        CAPTURE(function, describe(arguments));
                        CHECK(agree((*created)->call(function, arguments),
                                    reference.call(function, arguments)));
                        ++calls;
                    }
            }
        }
    }
    constexpr auto Operations = std::size_t { 4 };
    constexpr auto Sides = std::size_t { 2 };
    CHECK(calls >= Operations * Sides
                       * ((F32Edges.size() * F32Edges.size()) + (F64Edges.size() * F64Edges.size())));
}

TEST_CASE("NumericEdges.coverEveryNumericOpcode")
{
    // On every host, executed or not: the filter takes every numeric row of the table, not none (the MVP's
    // arithmetic, comparisons and conversions, sign extension and the saturating truncations), each one's
    // module validates, and every operand kind has its edges.
    auto opcodes = 0;
    for (auto const& info: isoline::binary::OpcodeTable)
    {
        if (!isNumeric(info))
            continue;
        CAPTURE(info.text);
        ++opcodes;
        CHECK(moduleApplying(info) != nullptr);
    }
    CHECK(opcodes == 136);
    for (auto const kind: { ValueKind::I32, ValueKind::I64, ValueKind::F32, ValueKind::F64 })
        CHECK(edgesOf(kind).size() >= 12);
}

TEST_CASE("NumericEdges.hostRoundingDoesNotLeakIntoCompiledCode")
{
    // The host rounds upward and flushes subnormals, then calls the guest, which calls back into the host,
    // which re-enters the guest: every invocation runs under the IEEE defaults (FloatEnvironmentScope), and
    // the results are the reference's. Also under a C library whose fesetround() clears the sticky flags
    // (P3's stand-in for wine's ucrtbase).
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Rounding = std::string_view { R"((module
  (import "host" "reenter" (func $reenter (param f64 f64 f64 f64) (result f64)))
  (func $compute (param f64 f64 f64 f64) (result f64)
    (f64.add (f64.div (local.get 0) (local.get 1)) (f64.mul (local.get 2) (local.get 3))))
  (func (param f64 f64 f64 f64) (result f64)
    (call $reenter (local.get 0) (local.get 1) (local.get 2) (local.get 3)))
  (func (param f32 f32) (result f32)
    (f32.add (f32.div (local.get 0) (local.get 1)) (f32.demote_f64 (f64.promote_f32 (local.get 0)))))
  (func (param f32 f32) (result f32) (f32.min (local.get 0) (local.get 1)))
  (func (param f32 f32) (result f32) (f32.max (local.get 0) (local.get 1)))
  (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))
  (func (param f64 f64) (result f64) (f64.add (local.get 0) (local.get 1)))
  (func (unreachable)))
)" };
    /// A C library whose fesetround() also clears the sticky exception flags.
    class FlagClearingRoundingMode final: public isoline::runtime::IRoundingMode
    {
      public:
        [[nodiscard]] int get() const noexcept override { return std::fegetround(); }

        void set(int mode) noexcept override
        {
            std::fesetround(mode);
            std::feclearexcept(FE_ALL_EXCEPT);
        }
    };
    auto flagClearing = FlagClearingRoundingMode {};
    // The host departs from the defaults again, then invokes $compute (the store's function after the
    // import).
    auto const reenter = [](isoline::runtime::HostContext& context,
                            std::span<Value const> arguments,
                            std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
        isoline::runtime::testing::departFromIeeeDefaults();
        auto const& caller = context.store().moduleInstance(*context.callerInstance());
        return context.invoke(caller.functions[1], arguments, results);
    };
    auto const imports = [&](isoline::runtime::Store& store) {
        auto const f64 = isoline::binary::F64;
        auto const address = store.addHostFunction(
            isoline::binary::FuncType { .params = { f64, f64, f64, f64 }, .results = { f64 } },
            isoline::runtime::makeHostFunction(reenter));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    // 1/3 rounds below its value, and 2^-1022 × 0.5 is subnormal: upward rounding or a flush changes both.
    auto const quotient = std::vector<Value> { isoline::runtime::F64 { .bits = 0x3FF0'0000'0000'0000 },
                                               isoline::runtime::F64 { .bits = 0x4008'0000'0000'0000 },
                                               isoline::runtime::F64 { .bits = 0x0010'0000'0000'0000 },
                                               isoline::runtime::F64 { .bits = 0x3FE0'0000'0000'0000 } };
    auto const single = std::vector<Value> { isoline::runtime::F32 { .bits = 0x3F80'0000 },
                                             isoline::runtime::F32 { .bits = 0x40E0'0000 } };
    // What arm64's FPCR changes besides rounding (departFromIeeeDefaults() sets each bit its core holds):
    // under AH, f32.min(-0, +0) is +0 and f32.max(NaN, 1) is 1 (the second operand either way); FIZ reads a
    // subnormal operand as zero, FZ flushes a subnormal result; DN replaces a NaN's payload and sign.
    auto const f32 = [](uint32_t bits) {
        return Value { isoline::runtime::F32 { .bits = bits } };
    };
    auto const f64 = [](uint64_t bits) {
        return Value { isoline::runtime::F64 { .bits = bits } };
    };
    struct AlternateCase
    {
        uint32_t function;
        std::vector<Value> arguments;
    };
    auto const alternates = std::to_array<AlternateCase>({
        { .function = 3, .arguments = { f32(0x8000'0000), f32(0x0000'0000) } },
        { .function = 3, .arguments = { f32(0x0000'0000), f32(0x8000'0000) } },
        { .function = 4, .arguments = { f32(0x7FC0'0000), f32(0x3F80'0000) } },
        { .function = 4, .arguments = { f32(0x3F80'0000), f32(0x7FC0'0000) } },
        { .function = 4, .arguments = { f32(0x8000'0000), f32(0x0000'0000) } },
        { .function = 5, .arguments = { f32(0x0000'0001), f32(0x0000'0001) } },
        { .function = 5, .arguments = { f32(0x0080'0000), f32(0x8000'0001) } },
        { .function = 6, .arguments = { f64(0x0000'0000'0000'0001), f64(0x0000'0000'0000'0001) } },
    });
    // DN is seen only where a NaN keeps its bits: under Production, which does not canonicalize NaN results.
    // A NaN with a payload, one with its sign set, and a signalling one, each beside a number: what the
    // compiled code gives under the defaults is what it must give under the departed host.
    struct NanCase
    {
        uint32_t function;
        std::vector<Value> arguments;
    };
    auto const nans = std::to_array<NanCase>({
        { .function = 5, .arguments = { f32(0x7FC0'0001), f32(0x3F80'0000) } },
        { .function = 5, .arguments = { f32(0x3F80'0000), f32(0xFFC0'0000) } },
        { .function = 5, .arguments = { f32(0x7F80'0001), f32(0x3F80'0000) } },
        { .function = 3, .arguments = { f32(0x7FC0'0001), f32(0x3F80'0000) } },
        { .function = 4, .arguments = { f32(0x3F80'0000), f32(0xFFC0'0000) } },
        { .function = 6, .arguments = { f64(0x7FF8'0000'0000'0001), f64(0x3FF0'0000'0000'0000) } },
    });
    // The control bits the scopes govern (FZ, DN, AH, FIZ, NEP, the rounding mode): what every return to the
    // host, and every trap exit, must leave as the host had them.
    auto const governed = [](isoline::runtime::FloatControlWord word) {
        return isoline::runtime::governedBits(isoline::runtime::hostFloatControlLayout(), word);
    };
    for (auto* const rounding: std::to_array<isoline::runtime::IRoundingMode*>({ nullptr, &flagClearing }))
    {
        CAPTURE(rounding != nullptr);
        auto const options = InstanceOptions { .imports = imports, .roundingMode = rounding };
        auto const module = moduleOf(Rounding);
        auto const expectedDirect = isoline::execution::testing::runReference(module, 0, quotient, options);
        auto const expectedNested = isoline::execution::testing::runReference(module, 1, quotient, options);
        auto const expectedSingle = isoline::execution::testing::runReference(module, 2, single, options);
        REQUIRE(expectedDirect.outcome.has_value());
        REQUIRE(expectedNested.outcome == expectedDirect.outcome);
        REQUIRE(expectedSingle.outcome.has_value());
        auto created =
            CompiledInstance::create(module, hostConfig(ExecutionMode::Deterministic, {}), options);
        REQUIRE(created.has_value());
        auto& compiled = **created;
        auto production =
            CompiledInstance::create(module, hostConfig(ExecutionMode::Production, {}), options);
        REQUIRE(production.has_value());
        auto nanResults = std::vector<decltype((*production)->call(0, {}))> {};
        for (auto const& nan: nans)
            nanResults.push_back((*production)->call(nan.function, nan.arguments));
        // The payload survives under the defaults, so DN, which would replace it, is seen.
        CHECK(nanResults[0]
              == std::expected<std::vector<Value>, Abrupt> { std::vector { f32(0x7FC0'0001) } });
        auto const host = isoline::runtime::testing::HostFloatEnvironment {};
        isoline::runtime::testing::departFromIeeeDefaults();
        auto const departed = isoline::runtime::readFloatControl();
        CHECK(compiled.call(0, quotient) == expectedDirect.outcome);
        CHECK(governed(isoline::runtime::readFloatControl()) == governed(departed));
        CHECK(compiled.call(1, quotient) == expectedDirect.outcome);
        CHECK(governed(isoline::runtime::readFloatControl()) == governed(departed));
        CHECK(compiled.call(2, single) == expectedSingle.outcome);
        CHECK(governed(isoline::runtime::readFloatControl()) == governed(departed));
        for (auto const& alternate: alternates)
        {
            CAPTURE(alternate.function, describe(alternate.arguments));
            auto const expected = isoline::execution::testing::runReference(
                module, alternate.function, alternate.arguments, options);
            REQUIRE(expected.outcome.has_value());
            isoline::runtime::testing::departFromIeeeDefaults();
            CHECK(compiled.call(alternate.function, alternate.arguments) == expected.outcome);
            CHECK(governed(isoline::runtime::readFloatControl()) == governed(departed));
        }
        for (auto const index: std::views::iota(std::size_t { 0 }, nans.size()))
        {
            CAPTURE(nans[index].function, describe(nans[index].arguments));
            REQUIRE(nanResults[index].has_value());
            CHECK((*production)->call(nans[index].function, nans[index].arguments) == nanResults[index]);
            CHECK(governed(isoline::runtime::readFloatControl()) == governed(departed));
        }
        // A trap leaves through the trap exit, not a return: the host's environment is its own again too.
        auto const trapped = compiled.call(7, {});
        REQUIRE_FALSE(trapped.has_value());
        auto const* const trap = std::get_if<isoline::runtime::Trap>(&trapped.error());
        REQUIRE(trap != nullptr);
        CHECK(trap->code == isoline::runtime::TrapCode::Unreachable);
        CHECK(governed(isoline::runtime::readFloatControl()) == governed(departed));
        CHECK(std::fegetround() == FE_UPWARD);
    }
}
