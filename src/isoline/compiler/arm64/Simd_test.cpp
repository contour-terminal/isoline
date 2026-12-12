// SPDX-License-Identifier: Apache-2.0
// arm64's SIMD lowering (P5b Tasks 25 and 26) executed: every vector operation compiled for arm64 and run on
// vectors of edge lanes, its result compared with its numerics kernel (numerics/SimdKernels.hpp), lane by
// lane and NaN by NaN (P5b Decision D13); and a vector kept across calls whose callees clobber the upper
// halves of v8–v15 (#71's Review focus 9). Executed where the host runs arm64 code; compiled and skipped
// elsewhere.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/arm64/ShufflePatterns.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/SimdOperations.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/translation/VectorTranslation.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/numerics/SimdShape.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::Type;
using isoline::compiler::machine::Architecture;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::configFor;
using isoline::execution::testing::hostRuns;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::runtime::Abrupt;
using isoline::runtime::ExecutionMode;
using isoline::runtime::F32;
using isoline::runtime::F64;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::V128;
using isoline::runtime::Value;

namespace
{

/// Which of the vector operations a case runs.
enum class Lanes : uint8_t
{
    Integer, ///< Those of integer lanes and the bitwise ones: no float in their text.
    Float,   ///< Those whose text names an f32 or f64 lane: the float arithmetic and the conversions.
};

/// One vector operation: its intermediate operation and the instruction it was generated from.
struct VectorCase
{
    Operation operation;            ///< The operation.
    isoline::binary::Opcode opcode; ///< Its instruction.
    std::string_view text;          ///< The instruction's name.
};

/// Every SIMD operation SimdOperations.def generated of @p lanes, relaxed SIMD's left out.
[[nodiscard]] std::vector<VectorCase> casesOf(Lanes lanes)
{
    auto cases = std::vector<VectorCase> {};
    auto const first = std::to_underlying(isoline::compiler::intermediate::FirstGeneratedVectorOperation);
    auto const last = std::to_underlying(isoline::compiler::intermediate::LastOperation);
    for (auto const index:
         std::views::iota(first, static_cast<std::remove_cvref_t<decltype(first)>>(last + 1)))
    {
        auto const operation = static_cast<Operation>(index);
        auto const opcode = isoline::compiler::intermediate::generatedFromOf(operation);
        REQUIRE(opcode.has_value());
        auto const& info = isoline::binary::opcodeInfo(*opcode);
        if (info.proposal != isoline::Feature::Simd)
            continue;
        auto const isFloat = info.text.contains("f32") || info.text.contains("f64");
        if (isFloat == (lanes == Lanes::Float))
            cases.push_back(VectorCase { .operation = operation, .opcode = *opcode, .text = info.text });
    }
    return cases;
}

/// The text format's name of @p type.
[[nodiscard]] std::string_view typeName(isoline::compiler::intermediate::OperandType type)
{
    using isoline::compiler::intermediate::OperandType;
    switch (type)
    {
        case OperandType::I32: return "i32";
        case OperandType::I64: return "i64";
        case OperandType::F32: return "f32";
        case OperandType::F64: return "f64";
        case OperandType::V128: return "v128";
        default: break;
    }
    FAIL("no vector operation takes a " << std::to_underlying(type));
    return "";
}

/// A module of one function per case, in order: its operands as parameters, its result returned.
[[nodiscard]] std::string moduleTextOf(std::span<VectorCase const> cases)
{
    auto text = std::string { "(module" };
    for (auto const& vectorCase: cases)
    {
        auto const& row = isoline::compiler::intermediate::operationRow(vectorCase.operation);
        auto params = std::string {};
        auto gets = std::string {};
        for (auto const [index, operand]: core::views::enumerate(
                 isoline::compiler::intermediate::operandSignatureRow(row.operands).fixed()))
        {
            params += std::format(" {}", typeName(operand));
            gets += std::format(" (local.get {})", index);
        }
        auto const result = vectorCase.text.ends_with("any_true") || vectorCase.text.ends_with("all_true")
                                    || vectorCase.text.ends_with("bitmask")
                                ? "i32"
                                : "v128";
        text += std::format(" (func (param{}) (result {}){} {})", params, result, gets, vectorCase.text);
    }
    return text + ")";
}

/// @p low and @p high as a vector.
[[nodiscard]] constexpr V128 vectorOf(uint64_t low, uint64_t high) noexcept
{
    return V128 { .lanes = { low, high } };
}

/// Two f32 lanes' bits as a word.
[[nodiscard]] constexpr uint64_t singles(uint32_t low, uint32_t high) noexcept
{
    return low | (uint64_t { high } << 32);
}

/// The vectors every operation runs on: zero, all ones, every lane's extremes, mixed signs, ascending bytes,
/// and float lanes of every class (zeros of both signs, infinities, quiet and signalling NaNs with payloads,
/// a subnormal, halves for rounding, values past the integer conversions' ranges).
[[nodiscard]] std::vector<V128> vectorsOfEdges()
{
    auto vectors = std::vector<V128> {
        vectorOf(0, 0),
        vectorOf(~uint64_t { 0 }, ~uint64_t { 0 }),
        vectorOf(0x8000'0000'0000'0000, 0x7FFF'FFFF'FFFF'FFFF),
        vectorOf(0x8080'8080'8080'8080, 0x7F7F'7F7F'7F7F'7F7F),
        vectorOf(0x8000'7FFF'0001'FFFF, 0x0080'FF7F'8001'7FFE),
        vectorOf(0x0807'0605'0403'0201, 0x100F'0E0D'0C0B'0A09),
        vectorOf(0x00FF'00FF'00FF'00FF, 0xFF00'FF00'00FF'FF00),
        vectorOf(singles(0x3FC0'0000, 0xC010'0000), singles(0x7FC0'0001, 0x8000'0000)), // 1.5, −2.25, NaN, −0
        vectorOf(singles(0x7F80'0000, 0xFF80'0000), singles(0x7F80'0001, 0x4F40'0000)), // ±∞, sNaN, 3·2^30
        vectorOf(singles(0x0000'0001, 0x3F00'0000),
                 singles(0x4020'0000, 0xC060'0000)), // subnormal, .5, 2.5, −3.5
        vectorOf(singles(0xCF00'0001, 0x4F80'0000),
                 singles(0xFFC1'2345, 0x0000'0000)),            // < −2^31, 2^32, −NaN, 0
        vectorOf(0x3FF8'0000'0000'0000, 0x8000'0000'0000'0000), // 1.5, −0
        vectorOf(0x7FF4'0000'0000'0001, 0x7FF0'0000'0000'0000), // sNaN with a payload, +∞
        vectorOf(0x4004'0000'0000'0000, 0xC00C'0000'0000'0000), // 2.5, −3.5
        vectorOf(0x41E0'0000'0000'0000, 0xC1E0'0000'0020'0000), // 2^31, just below −2^31
        vectorOf(0x0000'0000'0000'0001, 0xFFF8'0000'0000'0000), // a subnormal, −NaN
    };
    // A few of no pattern (a fixed LCG): lanes the edges do not line up.
    auto state = uint64_t { 0x9E37'79B9'7F4A'7C15 };
    auto const next = [&] {
        state = (state * 6'364'136'223'846'793'005) + 1'442'695'040'888'963'407;
        return state;
    };
    for ([[maybe_unused]] auto const index: std::views::iota(0, 4))
    {
        auto const low = next();
        vectors.push_back(vectorOf(low, next()));
    }
    return vectors;
}

/// Whether the @p bytes-byte lane of @p vector at @p index is a NaN.
[[nodiscard]] bool isNanLane(V128 vector, std::size_t index, Type lanes)
{
    if (lanes == Type::F32)
    {
        auto const bits = static_cast<uint32_t>(vector.lanes[index / 2] >> (32 * (index % 2)));
        return (bits & 0x7F80'0000) == 0x7F80'0000 && (bits & 0x007F'FFFF) != 0;
    }
    auto const bits = vector.lanes[index];
    return (bits & 0x7FF0'0000'0000'0000) == 0x7FF0'0000'0000'0000 && (bits & 0x000F'FFFF'FFFF'FFFF) != 0;
}

/// @p vector with lane @p index of @p lanes replaced by @p bits.
[[nodiscard]] V128 withLane(V128 vector, std::size_t index, Type lanes, uint64_t bits)
{
    if (lanes == Type::F64)
    {
        vector.lanes[index] = bits;
        return vector;
    }
    auto const shift = 32 * (index % 2);
    auto& word = vector.lanes[index / 2];
    word = (word & ~(uint64_t { 0xFFFF'FFFF } << shift)) | (bits << shift);
    return vector;
}

/// Whether @p actual is what an operation whose kernel computed @p expected may give in @p mode: equal, but
/// where the operation's NaN lanes (vectorNanLanesOf()) are concerned: a NaN lane of the kernel's is the
/// canonical NaN in Deterministic mode (canonicalizeNanVector), and any NaN in Production mode.
[[nodiscard]] bool matches(V128 actual, V128 expected, Operation operation, ExecutionMode mode)
{
    auto const lanes = isoline::compiler::translation::vectorNanLanesOf(operation);
    if (!lanes)
        return actual == expected;
    auto const count = *lanes == Type::F32 ? std::size_t { 4 } : std::size_t { 2 };
    auto const canonical =
        *lanes == Type::F32 ? uint64_t { 0x7FC0'0000 } : uint64_t { 0x7FF8'0000'0000'0000 };
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
    {
        if (!isNanLane(expected, index, *lanes))
            continue;
        if (mode == ExecutionMode::Deterministic)
            expected = withLane(expected, index, *lanes, canonical);
        else if (isNanLane(actual, index, *lanes))
            expected = withLane(expected,
                                index,
                                *lanes,
                                *lanes == Type::F32
                                    ? static_cast<uint32_t>(actual.lanes[index / 2] >> (32 * (index % 2)))
                                    : actual.lanes[index]);
    }
    return actual == expected;
}

/// A splat's argument for @p scalar, by the scalar type its instruction's text names.
[[nodiscard]] Value splatArgumentOf(std::string_view text, uint64_t scalar)
{
    if (text.starts_with("i64x2"))
        return Value { I64 { scalar } };
    if (text.starts_with("f64x2"))
        return Value { F64 { scalar } };
    if (text.starts_with("f32x4"))
        return Value { F32 { static_cast<uint32_t>(scalar) } };
    return Value { I32 { static_cast<uint32_t>(scalar) } };
}

/// A splat's vector of @p scalar, by the lane width its instruction's text names.
[[nodiscard]] V128 splatOf(std::string_view text, uint64_t scalar)
{
    auto const bits = [&] {
        if (text.starts_with("i8x16"))
            return 8U;
        if (text.starts_with("i16x8"))
            return 16U;
        if (text.starts_with("i32x4") || text.starts_with("f32x4"))
            return 32U;
        return 64U;
    }();
    auto const lane = bits == 64 ? scalar : scalar & ((uint64_t { 1 } << bits) - 1);
    auto word = uint64_t { 0 };
    for (auto const index: std::views::iota(0U, 64 / bits))
        word |= lane << (index * bits);
    return vectorOf(word, word);
}

/// The text's form of @p vector, for a failure's message.
[[nodiscard]] std::string show(V128 vector)
{
    return std::format("{:016x}:{:016x}", vector.lanes[1], vector.lanes[0]);
}

/// Every case of @p lanes compiled for arm64 in @p mode and run on every vector of edges (and every pair,
/// and a triple per pair, a shift count or a scalar of edges), each result compared with its kernel's.
void runCases(Lanes lanes, ExecutionMode mode)
{
    auto const cases = casesOf(lanes);
    REQUIRE(!cases.empty());
    auto const module = moduleOf(moduleTextOf(cases));
    auto const config = configFor(Architecture::Arm64, mode, {});
    if (!hostRuns(Architecture::Arm64))
    {
        auto const code = isoline::execution::testing::compileModule(*module, config);
        if (!code)
            UNSCOPED_INFO("refused: " << isoline::compiler::describe(code.error()));
        REQUIRE(code.has_value());
        SKIP("the code is arm64's");
    }
    auto instance = CompiledInstance::create(module, config);
    if (!instance)
        UNSCOPED_INFO("refused: " << isoline::compiler::describe(instance.error()));
    REQUIRE(instance.has_value());
    auto const vectors = vectorsOfEdges();
    auto const scalars = std::to_array<uint64_t>({ 0,
                                                   1,
                                                   7,
                                                   8,
                                                   15,
                                                   16,
                                                   31,
                                                   32,
                                                   33,
                                                   63,
                                                   64,
                                                   65,
                                                   0x80,
                                                   0x7FFF'FFFF,
                                                   0xFFFF'FFFF,
                                                   0x8000'0000'0000'0000,
                                                   0x3FC0'0000,
                                                   0x7FC0'0001,
                                                   0x7FF4'0000'0000'0001,
                                                   0x1234'5678'9ABC'DEF0 });
    auto checked = 0U;
    for (auto const [codeIndex, vectorCase]: core::views::enumerate(cases))
    {
        INFO(vectorCase.text);
        auto const call = [&](std::vector<Value> const& arguments) -> Value {
            auto const result = (*instance)->call(static_cast<uint32_t>(codeIndex), arguments);
            REQUIRE(result.has_value());
            REQUIRE(result->size() == 1);
            ++checked;
            return result->front();
        };
        auto const expectVector = [&](Value const& actual, V128 expected, std::string const& operands) {
            auto const* vector = std::get_if<V128>(&actual);
            REQUIRE(vector != nullptr);
            INFO("operands " << operands << ": " << show(*vector) << ", the kernel " << show(expected));
            CHECK(matches(*vector, expected, vectorCase.operation, mode));
        };
        switch (isoline::numerics::simdShape(vectorCase.opcode))
        {
            case isoline::numerics::SimdShape::Unary: {
                auto const kernel = isoline::numerics::simdUnaryKernel(vectorCase.opcode);
                for (auto const a: vectors)
                    expectVector(call({ a }), kernel(a), show(a));
            }
            break;
            case isoline::numerics::SimdShape::Binary: {
                auto const kernel = isoline::numerics::simdBinaryKernel(vectorCase.opcode);
                for (auto const a: vectors)
                    for (auto const b: vectors)
                        expectVector(call({ a, b }), kernel(a, b), show(a) + " " + show(b));
            }
            break;
            case isoline::numerics::SimdShape::Ternary: {
                auto const kernel = isoline::numerics::simdTernaryKernel(vectorCase.opcode);
                for (auto const [index, a]: core::views::enumerate(vectors))
                    for (auto const b: vectors)
                    {
                        auto const c = vectors[((static_cast<std::size_t>(index) * 7) + 3) % vectors.size()];
                        expectVector(
                            call({ a, b, c }), kernel(a, b, c), show(a) + " " + show(b) + " " + show(c));
                    }
            }
            break;
            case isoline::numerics::SimdShape::Test: {
                auto const kernel = isoline::numerics::simdTestKernel(vectorCase.opcode);
                for (auto const a: vectors)
                {
                    INFO("operand " << show(a));
                    CHECK(call({ a }) == Value { kernel(a) });
                }
            }
            break;
            case isoline::numerics::SimdShape::Shift: {
                auto const kernel = isoline::numerics::simdShiftKernel(vectorCase.opcode);
                for (auto const a: vectors)
                    for (auto const count: scalars)
                        expectVector(call({ a, I32 { static_cast<uint32_t>(count) } }),
                                     kernel(a, static_cast<uint32_t>(count)),
                                     show(a) + std::format(" {}", static_cast<uint32_t>(count)));
            }
            break;
            case isoline::numerics::SimdShape::Splat:
                for (auto const scalar: scalars)
                {
                    auto const argument = splatArgumentOf(vectorCase.text, scalar);
                    expectVector(
                        call({ argument }), splatOf(vectorCase.text, scalar), std::format("{:x}", scalar));
                }
                break;
            default: FAIL("no kernel of " << vectorCase.text); break;
        }
    }
    CHECK(checked > cases.size() * 16);
}

} // namespace

TEST_CASE("Arm64Simd.integerRowsMatchTheKernels")
{
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        INFO("mode " << std::to_underlying(mode));
        runCases(Lanes::Integer, mode);
    }
}

TEST_CASE("Arm64Simd.floatRowsMatchTheKernels")
{
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        INFO("mode " << std::to_underlying(mode));
        runCases(Lanes::Float, mode);
    }
}

namespace
{

/// How many vectors the callee keeps live at once: more than the Float registers outside v8–v15 (24), so
/// that it assigns some of v8–v15 and, as AAPCS64 lets it, saves only their low halves.
constexpr auto CalleeVectors = 28;

/// Writes every bit of v8–v15, whose low halves AAPCS64 makes the compiler restore and whose upper halves it
/// leaves as written: what a host function may do to a caller's vector registers.
void clobberUpperHalves() noexcept
{
#if defined(__aarch64__) && (defined(__clang__) || defined(__GNUC__))
    asm volatile("movi v8.16b, #0xA5\n\tmovi v9.16b, #0xA5\n\tmovi v10.16b, #0xA5\n\tmovi v11.16b, #0xA5\n\t"
                 "movi v12.16b, #0xA5\n\tmovi v13.16b, #0xA5\n\tmovi v14.16b, #0xA5\n\tmovi v15.16b, #0xA5"
                 :
                 :
                 : "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15");
#endif
}

/// A poll observer that writes every bit of every vector register a host call may clobber, v8–v15's upper
/// halves among them, at each poll: so that a poll's slow path, which every observed poll takes, keeps what
/// it must of each.
class ClobberingObserver final: public isoline::runtime::IPollObserver
{
  public:
    void onPoll(isoline::runtime::PollSite /*site*/) noexcept override
    {
        ++_polls;
        clobberUpperHalves();
#if defined(__aarch64__) && (defined(__clang__) || defined(__GNUC__))
        asm volatile(
            "movi v0.16b, #0x5A\n\tmovi v1.16b, #0x5A\n\tmovi v2.16b, #0x5A\n\tmovi v7.16b, #0x5A\n\t"
            "movi v16.16b, #0x5A\n\tmovi v24.16b, #0x5A\n\tmovi v31.16b, #0x5A"
            :
            :
            : "v0", "v1", "v2", "v7", "v16", "v24", "v31");
#endif
    }

    /// How many polls it saw.
    [[nodiscard]] uint64_t polls() const noexcept { return _polls; }

  private:
    uint64_t _polls = 0;
};

} // namespace

TEST_CASE("Arm64Simd.vectorsSurviveEveryPollsSlowPath")
{
    // #210's review, S1 and S2: an observed poll takes its slow path, which calls the host. The entry poll's
    // keeps the v128 arguments still in v0 and v1 before the frame (S2), and the loop's back-edge poll keeps
    // the vectors live across it (S1), each as a q, v8–v15 included.
    auto const module = moduleOf(
        "(module (func (param $a v128) (param $b v128) (param $n i32) (result v128) (local $acc v128)"
        " (loop $l (local.set $acc (i32x4.add (local.get $acc) (local.get $b)))"
        "  (br_if $l (local.tee $n (i32.sub (local.get $n) (i32.const 1)))))"
        " (i32x4.add (local.get $acc) (local.get $a))))");
    auto const a = vectorOf(0x0000'0002'0000'0001, 0x0000'0004'0000'0003);
    auto const b = vectorOf(0x0000'0020'0000'0010, 0x0000'0040'0000'0030);
    auto const expected = vectorOf(0x0000'00A2'0000'0051, 0x0000'0144'0000'00F3); // a + 5b
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        INFO("mode " << std::to_underlying(mode));
        auto const config = configFor(Architecture::Arm64, mode, {});
        if (!hostRuns(Architecture::Arm64))
        {
            REQUIRE(isoline::execution::testing::compileModule(*module, config).has_value());
            SKIP("the code is arm64's");
        }
        auto observer = ClobberingObserver {};
        auto instance = CompiledInstance::create(module, config, InstanceOptions { .observer = &observer });
        if (!instance)
            UNSCOPED_INFO("refused: " << isoline::compiler::describe(instance.error()));
        REQUIRE(instance.has_value());
        auto const result = (*instance)->call(0, std::vector<Value> { a, b, I32 { 5 } });
        REQUIRE(result.has_value());
        INFO(show(std::get<V128>(result->front())) << " expected " << show(expected));
        CHECK(std::get<V128>(result->front()) == expected);
        CHECK(observer.polls() >= 5);
    }
}

TEST_CASE("Arm64Simd.vectorSurvivesACallInHighHalves")
{
    // #71's Review focus 9: v8–v15 keep only their low 64 bits across a call (AAPCS64, and WasmInternal after
    // it), so a vector live across one must not stay in them. $f keeps x = a + b across a host call that
    // writes all of v8–v15 and across a WasmInternal call to $g, which keeps more vectors live than the
    // registers outside v8–v15 hold, so that it uses some of v8–v15 and saves only their low halves.
    auto temporaries = std::string {};
    auto sum = std::string { "(local.get 1)" };
    for (auto const index: std::views::iota(1, CalleeVectors + 1))
    {
        temporaries += std::format(
            " (local.set {} (i32x4.add (local.get 0) (i32x4.splat (i32.const {}))))", index, index);
        if (index > 1)
            sum = std::format("(i32x4.add {} (local.get {}))", sum, index);
    }
    auto const wat = std::format(
        "(module (import \"host\" \"clobber\" (func $clobber))"
        " (func $g (param v128) (result v128) (local{}){} {})"
        " (func $f (param $a v128) (param $b v128) (result v128) (local $x v128)"
        "  (local.set $x (i32x4.add (local.get $a) (local.get $b)))"
        "  (call $clobber)"
        "  (i32x4.add (local.get $x) (call $g (local.get $b)))))",
        [] {
            auto locals = std::string {};
            for ([[maybe_unused]] auto const index: std::views::iota(0, CalleeVectors))
                locals += " v128";
            return locals;
        }(),
        temporaries,
        sum);
    auto options = InstanceOptions {};
    options.imports = [](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType {},
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext& /*context*/,
                   std::span<Value const> /*arguments*/,
                   std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                    clobberUpperHalves();
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        INFO("mode " << std::to_underlying(mode));
        auto const module = moduleOf(wat);
        auto const config = configFor(Architecture::Arm64, mode, {});
        if (!hostRuns(Architecture::Arm64))
        {
            auto const code = isoline::execution::testing::compileModule(*module, config);
            REQUIRE(code.has_value());
            SKIP("the code is arm64's");
        }
        auto instance = CompiledInstance::create(module, config, options);
        if (!instance)
            UNSCOPED_INFO("refused: " << isoline::compiler::describe(instance.error()));
        REQUIRE(instance.has_value());
        // $g(b) = Σ (b + i) over i in 1 … 28 = 28b + 406 per lane; $f = a + b + $g(b) = a + 29b + 406.
        for (auto const& [a, b]: std::to_array<std::pair<V128, V128>>({
                 { vectorOf(0x0000'0002'0000'0001, 0x0000'0004'0000'0003),
                   vectorOf(0x0000'0020'0000'0010, 0x0000'0040'0000'0030) },
                 { vectorOf(0xFFFF'FFFF'8000'0000, 0x7FFF'FFFF'0000'0000),
                   vectorOf(0x1234'5678, 0xDEAD'BEEF) },
             }))
        {
            auto expected = V128 {};
            for (auto const lane: std::views::iota(0U, 4U))
            {
                auto const laneOf = [&](V128 vector) {
                    return static_cast<uint32_t>(vector.lanes[lane / 2] >> (32 * (lane % 2)));
                };
                auto const value = laneOf(a) + (29U * laneOf(b)) + 406U;
                expected.lanes[lane / 2] |= uint64_t { value } << (32 * (lane % 2));
            }
            auto const result = (*instance)->call(1, std::vector<Value> { a, b });
            REQUIRE(result.has_value());
            REQUIRE(result->size() == 1);
            INFO(show(std::get<V128>(result->front())) << " expected " << show(expected));
            CHECK(std::get<V128>(result->front()) == expected);
        }
    }
}

TEST_CASE("Arm64Simd.vectorsCrossEveryBoundaryWhole")
{
    // A V128 keeps its 16 bytes wherever it travels (#210's review, S3): as a parameter in a register and on
    // the stack (the ninth Float-class one), as a result in a register and in the result area, through the
    // entry adapter, across a WasmInternal call with stack arguments and results, and through a host call's
    // cells, its stack-passed argument and its result.
    auto params = std::string {};
    auto gets = std::string {};
    for (auto const index: std::views::iota(0, 10))
    {
        params += " v128";
        gets += std::format(" (local.get {})", index);
    }
    auto const wat = std::format(
        "(module (import \"host\" \"echo\" (func $echo (param{0}) (result v128 v128 v128)))"
        " (func $last (param{0}) (result v128 v128 v128) (local.get 9) (local.get 0) (local.get 8))"
        " (func (param{0}) (result v128 v128 v128) (call $last{1}))"
        " (func (param{0}) (result v128 v128 v128) (call $echo{1})))",
        params,
        gets);
    auto options = InstanceOptions {};
    options.imports = [](isoline::runtime::Store& store) {
        auto type = isoline::binary::FuncType {};
        type.params.assign(10, isoline::binary::V128);
        type.results.assign(3, isoline::binary::V128);
        auto const address =
            store.addHostFunction(type,
                                  isoline::runtime::makeHostFunction(
                                      [](isoline::runtime::HostContext& /*context*/,
                                         std::span<Value const> arguments,
                                         std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                                          results[0] = arguments[9];
                                          results[1] = arguments[0];
                                          results[2] = arguments[8];
                                          return {};
                                      }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto arguments = std::vector<Value> {};
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 10 }))
        arguments.emplace_back(vectorOf(0x0101'0101'0101'0101 * (index + 1), 0xF0F0'0000'0000'0000 | index));
    auto const expected = std::vector<Value> { arguments[9], arguments[0], arguments[8] };
    auto const module = moduleOf(wat);
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        INFO("mode " << std::to_underlying(mode));
        auto const config = configFor(Architecture::Arm64, mode, {});
        if (!hostRuns(Architecture::Arm64))
        {
            REQUIRE(isoline::execution::testing::compileModule(*module, config).has_value());
            SKIP("the code is arm64's");
        }
        auto instance = CompiledInstance::create(module, config, options);
        if (!instance)
            UNSCOPED_INFO("refused: " << isoline::compiler::describe(instance.error()));
        REQUIRE(instance.has_value());
        for (auto const codeIndex: { 0U, 1U, 2U })
        {
            INFO("function " << codeIndex);
            auto const result = (*instance)->call(codeIndex, arguments);
            REQUIRE(result.has_value());
            CHECK(*result == expected);
        }
    }
}

namespace
{

/// The kernel of i8x16.shuffle: byte i of the result is byte lanes[i] of a's and b's concatenation.
[[nodiscard]] V128 shuffleOf(isoline::compiler::arm64::ShuffleLanes const& lanes, V128 a, V128 b)
{
    auto const byteOf = [&](uint8_t index) {
        auto const& vector = index < 16 ? a : b;
        auto const at = index % 16U;
        return static_cast<uint64_t>((vector.lanes[at / 8] >> (8 * (at % 8))) & 0xFF);
    };
    auto result = V128 {};
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
        result.lanes[index / 8] |= byteOf(lanes[index]) << (8 * (index % 8));
    return result;
}

/// i8x16.shuffle's text of @p lanes.
[[nodiscard]] std::string shuffleText(isoline::compiler::arm64::ShuffleLanes const& lanes)
{
    auto text = std::string { "i8x16.shuffle" };
    for (auto const lane: lanes)
        text += std::format(" {}", lane);
    return text;
}

} // namespace

TEST_CASE("Arm64Simd.shufflePatternsMatchTheKernel")
{
    // P5b Decision D12: every row of ShufflePatternTable selected by a shuffle it is the cheapest match of,
    // in both operand orders where it takes two, and run against the shuffle's kernel; tbl of the pair
    // v30/v31 by a shuffle no cheaper row matches, with more vectors live than the other registers hold.
    using isoline::compiler::arm64::ShuffleLanes;
    using isoline::compiler::arm64::ShufflePatternTable;
    using isoline::compiler::arm64::ShuffleShape;
    auto shuffles = std::vector<ShuffleLanes> {};
    for (auto const& row: ShufflePatternTable)
    {
        auto lanes = std::optional<ShuffleLanes> {};
        switch (row.shape)
        {
            case ShuffleShape::Insert: {
                // The first operand but for its last lane, the second's lane 0.
                auto inserted = ShuffleLanes {};
                for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
                    inserted[index] = static_cast<uint8_t>(index);
                for (auto const byte: std::views::iota(std::size_t { 0 }, std::size_t { row.laneBytes }))
                    inserted[16 - row.laneBytes + byte] = static_cast<uint8_t>(16 + byte);
                lanes = inserted;
            }
            break;
            case ShuffleShape::TableOne:
                lanes = ShuffleLanes { 3, 9, 1, 14, 0, 0, 7, 12, 5, 2, 11, 6, 15, 4, 8, 13 };
                break;
            case ShuffleShape::TableTwo:
                lanes = ShuffleLanes { 3, 25, 1, 30, 16, 0, 7, 28, 5, 18, 11, 22, 31, 4, 8, 13 };
                break;
            default:
                lanes = isoline::compiler::arm64::detail::lanesOf(
                    row, 0, 1, isoline::compiler::arm64::detail::parametersOf(row) > 1 ? 1 : 0);
                break;
        }
        REQUIRE(lanes.has_value());
        INFO(std::to_underlying(row.pattern) << " " << shuffleText(*lanes));
        auto const match = isoline::compiler::arm64::selectShuffle(*lanes);
        CHECK(ShufflePatternTable[std::to_underlying(match.pattern)].cost <= row.cost);
        shuffles.push_back(*lanes);
        // The same with the operands exchanged.
        auto swapped = *lanes;
        for (auto& lane: swapped)
            lane = static_cast<uint8_t>(lane ^ 16U);
        shuffles.push_back(swapped);
    }
    // Every row is the one selected for some shuffle above.
    for (auto const& row: ShufflePatternTable)
    {
        INFO(static_cast<int>(row.pattern));
        CHECK(std::ranges::any_of(shuffles, [&](ShuffleLanes const& lanes) {
            return isoline::compiler::arm64::selectShuffle(lanes).pattern == row.pattern;
        }));
    }
    auto text = std::string { "(module" };
    for (auto const& lanes: shuffles)
        text += std::format(" (func (param v128 v128) (result v128) ({} (local.get 0) (local.get 1)))",
                            shuffleText(lanes));
    // tbl of two registers while 30 vectors are live, so that v30 and v31 hold others' values around it: each
    // set first, the shuffle into local 0, then each added to it, one statement at a time.
    auto locals = std::string {};
    auto sets = std::string {};
    auto sums = std::string {};
    for (auto const index: std::views::iota(2, 32))
    {
        locals += " v128";
        sets += std::format(
            " (local.set {} (i32x4.add (local.get 0) (i32x4.splat (i32.const {}))))", index, index);
        sums += std::format(" (local.set 0 (i32x4.add (local.get 0) (local.get {})))", index);
    }
    text += std::format(" (func (param v128 v128) (result v128) (local{}){} (local.set 0 ({} (local.get 0) "
                        "(local.get 1))){} (local.get 0))",
                        locals,
                        sets,
                        shuffleText(shuffles.back()),
                        sums);
    text += ")";
    auto const module = moduleOf(text);
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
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
        auto const vectors = vectorsOfEdges();
        for (auto const [codeIndex, lanes]: core::views::enumerate(shuffles))
        {
            INFO(shuffleText(lanes));
            for (auto const a: vectors)
            {
                auto const b = vectorOf(~a.lanes[1], a.lanes[0] ^ 0x0123'4567'89AB'CDEF);
                auto const result =
                    (*instance)->call(static_cast<uint32_t>(codeIndex), std::vector<Value> { a, b });
                REQUIRE(result.has_value());
                CHECK(show(std::get<V128>(result->front())) == show(shuffleOf(lanes, a, b)));
            }
        }
        // The live vectors' sum: Σ (a + i) over i in 2 … 31 = 30a + 495, beside the shuffle.
        auto const a = vectorOf(0x0000'0002'0000'0001, 0x0000'0004'0000'0003);
        auto const b = vectorOf(0x1111'1111'2222'2222, 0x3333'3333'4444'4444);
        auto expected = shuffleOf(shuffles.back(), a, b);
        for (auto const lane: std::views::iota(0U, 4U))
        {
            auto const shift = 32 * (lane % 2);
            auto const laneOf = [&](V128 vector) {
                return static_cast<uint32_t>(vector.lanes[lane / 2] >> shift);
            };
            auto const value = laneOf(expected) + (30U * laneOf(a)) + 495U;
            expected.lanes[lane / 2] = (expected.lanes[lane / 2] & ~(uint64_t { 0xFFFF'FFFF } << shift))
                                       | (uint64_t { value } << shift);
        }
        auto const result =
            (*instance)->call(static_cast<uint32_t>(shuffles.size()), std::vector<Value> { a, b });
        REQUIRE(result.has_value());
        CHECK(show(std::get<V128>(result->front())) == show(expected));
    }
}

TEST_CASE("Arm64Simd.constantPoolReachedByAdrp")
{
    // P5b Decision D11: a v128.const no modified immediate writes is the module pool's, after every function,
    // which adrp reaches by page (±4 GiB). Here the first function's constant lies more than 4 MiB away, past
    // four functions of over 1 MiB each, and the last function shares the first's constant: one entry, once.
    auto const body = [] {
        auto text = std::string {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, 300'000))
            text += " (local.set 0 (i32.mul (local.get 0) (local.get 1)))";
        return text;
    }();
    auto text = std::string { "(module (func (result v128) (v128.const i32x4 1 2 3 4))" };
    for ([[maybe_unused]] auto const index: std::views::iota(0, 4))
        text += std::format(" (func (param i32 i32) (result i32){} (local.get 0))", body);
    text += " (func (result v128) (i32x4.add (v128.const i32x4 1 2 3 4) (v128.const i32x4 5 6 7 8))))";
    auto const module = moduleOf(text);
    auto const config = configFor(Architecture::Arm64, ExecutionMode::Production, {});
    auto const code = isoline::execution::testing::compileModule(*module, config);
    if (!code)
        UNSCOPED_INFO("refused: " << isoline::compiler::describe(code.error()));
    REQUIRE(code.has_value());
    auto const& compiled = (*code)->compiled();
    // The pool: a data range past the functions, two constants of 16 bytes, 16-byte aligned, more than 4 MiB
    // past the first function.
    auto const pool = std::ranges::find_if(compiled.dataRanges, [&](auto const& range) {
        return range.size >= 32 && range.offset > compiled.functionOffsets[4];
    });
    REQUIRE(pool != compiled.dataRanges.end());
    // Its padding to 16 bytes joins the run: the constants are its last 32 bytes, both of them.
    auto const constants = uint64_t { pool->offset } + pool->size - 32;
    CHECK(pool->size < 32 + 16);
    CHECK(constants % 16 == 0);
    CHECK(constants - compiled.functionOffsets[0] > uint64_t { 4 } << 20);
    CHECK(compiled.functionOffsets[2] - compiled.functionOffsets[1] > uint64_t { 1 } << 20);
    if (!hostRuns(Architecture::Arm64))
        SKIP("the code is arm64's");
    auto instance = CompiledInstance::create(module, config);
    REQUIRE(instance.has_value());
    CHECK((*instance)->call(0, {})
          == std::expected<std::vector<Value>, Abrupt> {
              std::vector<Value> { vectorOf(0x0000'0002'0000'0001, 0x0000'0004'0000'0003) } });
    CHECK((*instance)->call(5, {})
          == std::expected<std::vector<Value>, Abrupt> {
              std::vector<Value> { vectorOf(0x0000'0008'0000'0006, 0x0000'000C'0000'000A) } });
}

namespace
{

/// The trap a call ended with; none for any other ending.
[[nodiscard]] std::optional<isoline::runtime::TrapCode> trapOf(
    std::expected<std::vector<Value>, Abrupt> const& called)
{
    if (called)
        return std::nullopt;
    auto const* trap = std::get_if<isoline::runtime::Trap>(&called.error());
    if (trap == nullptr)
        return std::nullopt;
    return trap->code;
}

} // namespace

TEST_CASE("Arm64Simd.vectorAccessStraddlingTheEndTraps")
{
    // #71's Review focus 10: a vector access is checked over every byte it touches: v128.load and v128.store
    // at bytes − 15, load64_lane and load64_zero at bytes − 7, a splat load and a lane store past the end,
    // all trap, and the accesses one byte lower run; a memory64 v128.load near 2^64 traps rather than wraps.
    auto const module = moduleOf(R"((module
  (memory 1)
  (memory $wide i64 1)
  (func (param i32) (result v128) (v128.load (local.get 0)))
  (func (param i32) (v128.store (local.get 0) (v128.const i64x2 -1 -1)))
  (func (param i32) (result v128) (v128.load64_lane 1 (local.get 0) (v128.const i64x2 0 0)))
  (func (param i32) (result v128) (v128.load64_zero (local.get 0)))
  (func (param i32) (result v128) (v128.load32_splat (local.get 0)))
  (func (param i32) (v128.store16_lane 7 (local.get 0) (v128.const i64x2 -1 -1)))
  (func (param i64) (result v128) (v128.load $wide (local.get 0)))
  (func (param i32) (result v128) (v128.load8x8_s (local.get 0))))
)");
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        auto const config = configFor(Architecture::Arm64, mode, {});
        if (!hostRuns(Architecture::Arm64))
        {
            REQUIRE(isoline::execution::testing::compileModule(*module, config).has_value());
            SKIP("the code is arm64's");
        }
        auto instance = CompiledInstance::create(module, config);
        REQUIRE(instance.has_value());
        constexpr auto Bytes = uint32_t { 65'536 };
        auto const at = [](uint32_t address) {
            return std::vector<Value> { I32 { address } };
        };
        auto constexpr OutOfBounds = isoline::runtime::TrapCode::OutOfBoundsMemoryAccess;
        for (auto const& [codeIndex, width]: std::to_array<std::pair<uint32_t, uint32_t>>(
                 { { 0, 16 }, { 1, 16 }, { 2, 8 }, { 3, 8 }, { 4, 4 }, { 5, 2 }, { 7, 8 } }))
        {
            INFO("function " << codeIndex);
            CHECK(trapOf((*instance)->call(codeIndex, at(Bytes - width + 1))) == OutOfBounds);
            CHECK(trapOf((*instance)->call(codeIndex, at(Bytes - 1))) == OutOfBounds);
            CHECK(trapOf((*instance)->call(codeIndex, at(0xFFFF'FFFF))) == OutOfBounds);
            CHECK((*instance)->call(codeIndex, at(Bytes - width)).has_value());
        }
        // The straddling store wrote nothing: the last 16 bytes are still 0 before the store that fits.
        auto const loaded = (*instance)->call(0, at(Bytes - 32));
        REQUIRE(loaded.has_value());
        CHECK(std::get<V128>(loaded->front()) == V128 {});
        for (auto const address: { ~uint64_t { 0 } - 7, ~uint64_t { 0 }, uint64_t { Bytes } - 15 })
        {
            INFO("memory64 at " << address);
            CHECK(trapOf((*instance)->call(6, std::vector<Value> { I64 { address } })) == OutOfBounds);
        }
        CHECK((*instance)->call(6, std::vector<Value> { I64 { uint64_t { Bytes } - 16 } }).has_value());
    }
}
