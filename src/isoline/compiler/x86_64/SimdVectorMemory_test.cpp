// SPDX-License-Identifier: Apache-2.0
// x86-64's vector memory, lanes, shuffles and constants (P5b Task 23) executed at every SimdTierTable row in
// both modes: v128.const from the module's pool (D11), i8x16.shuffle by ShufflePatternTable (D12) against
// its kernel, every vector load, lane load and lane store, extract and replace at every lane against a
// byte-level reference, splats and swizzle against their kernels; an access straddling the end of memory
// traps (#71's Review focus 10), and the explicit check clamps the access's whole address under Spectre. A
// tier the host lacks is skipped with the features it misses named (D27); where the host runs no x86-64
// code, every tier is compiled and none run.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/VectorConstantPool.hpp>
#include <isoline/compiler/machine/testing/CodeBytes.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/ShufflePatterns.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/VectorChoices.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/SimdLowering.hpp>
#include <isoline/compiler/x86_64/testing/SimdTiers.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SimdCases.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::machine::testing::littleEndianAt;
using isoline::compiler::x86_64::SelectionRowCount;
using isoline::compiler::x86_64::SelectionTable;
using isoline::compiler::x86_64::ShuffleLanes;
using isoline::compiler::x86_64::ShufflePatternTable;
using isoline::compiler::x86_64::ShuffleShape;
using isoline::compiler::x86_64::SimdTierRow;
using isoline::compiler::x86_64::SimdTierTable;
using isoline::compiler::x86_64::testing::atTiers;
using isoline::compiler::x86_64::testing::BothModes;
using isoline::compiler::x86_64::testing::compileSimd;
using isoline::compiler::x86_64::testing::selectOf;
using isoline::compiler::x86_64::testing::simdSelection;
using isoline::compiler::x86_64::testing::TierRun;
using isoline::execution::testing::configFor;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::simd::show;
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

/// @p low and @p high as a vector.
[[nodiscard]] constexpr V128 vectorOf(uint64_t low, uint64_t high) noexcept
{
    return V128 { .lanes = { low, high } };
}

/// The bytes of @p vector, the lowest first.
[[nodiscard]] std::array<uint8_t, 16> bytesOf(V128 vector) noexcept
{
    return std::bit_cast<std::array<uint8_t, 16>>(vector.lanes);
}

/// The vector of @p bytes, the lowest first.
[[nodiscard]] V128 vectorOfBytes(std::array<uint8_t, 16> const& bytes) noexcept
{
    return V128 { .lanes = std::bit_cast<std::array<uint64_t, 2>>(bytes) };
}

/// The only Production mode, for a module of no NaN.
constexpr auto ProductionOnly = std::to_array({ ExecutionMode::Production });

/// The kernel of i8x16.shuffle: byte i of the result is byte lanes[i] of a's and b's concatenation.
[[nodiscard]] V128 shuffleOf(ShuffleLanes const& lanes, V128 a, V128 b)
{
    auto const left = bytesOf(a);
    auto const right = bytesOf(b);
    auto result = std::array<uint8_t, 16> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
        result[index] = lanes[index] < 16 ? left[lanes[index]] : right[lanes[index] - 16U];
    return vectorOfBytes(result);
}

/// i8x16.shuffle's text of @p lanes.
[[nodiscard]] std::string shuffleText(ShuffleLanes const& lanes)
{
    auto text = std::string { "i8x16.shuffle" };
    for (auto const lane: lanes)
        text += std::format(" {}", lane);
    return text;
}

/// The features a shuffle pattern row is tried at: the lowest tier that has its requirement.
[[nodiscard]] CpuFeatures tierOf(isoline::compiler::x86_64::ShufflePatternRow const& row)
{
    auto const tier = std::ranges::find_if(SimdTierTable, [&](SimdTierRow const& candidate) {
        return candidate.features.containsAll(row.requirement);
    });
    REQUIRE(tier != SimdTierTable.end());
    return tier->features;
}

/// A shuffle row @p row computes, which no cheaper row (at its tier) computes but where the generator
/// leaves it: its generator's lanes of a parameter that is no simpler shape's, the tables' and the words'
/// lanes no instruction of the other rows takes.
[[nodiscard]] ShuffleLanes sampleOf(isoline::compiler::x86_64::ShufflePatternRow const& row)
{
    using isoline::compiler::x86_64::detail::lanesOf;
    auto const parameter = [&] -> uint8_t {
        switch (row.shape)
        {
            case ShuffleShape::ShuffleDoublewords:
            case ShuffleShape::ShuffleLowWords:
            case ShuffleShape::ShuffleHighWords: return 0x1B;
            case ShuffleShape::ShuffleSingles: return 0x4E;
            case ShuffleShape::AlignRight: return 5;
            case ShuffleShape::BlendWords: return 0xA5;
            default: return 0;
        }
    }();
    switch (row.shape)
    {
        case ShuffleShape::TableOne:
            return ShuffleLanes { 3, 9, 1, 14, 0, 0, 7, 12, 5, 2, 11, 6, 15, 4, 8, 13 };
        case ShuffleShape::TableTwo:
        case ShuffleShape::PermuteTwo:
        case ShuffleShape::Words:
            return ShuffleLanes { 3, 25, 1, 30, 16, 0, 7, 28, 5, 18, 11, 22, 31, 4, 8, 13 };
        default: break;
    }
    auto const lanes = lanesOf(row, 0, 1, parameter);
    REQUIRE(lanes.has_value());
    return *lanes;
}

/// @p count shuffles of no pattern but some structure (a fixed LCG): any lanes of both operands, of one
/// operand, of whole words or doublewords, of each operand's half, so that every row is tried.
[[nodiscard]] std::vector<ShuffleLanes> randomShuffles(std::size_t count)
{
    auto state = uint64_t { 0x2545'F491'4F6C'DD1D };
    auto const next = [&] {
        state = (state * 6'364'136'223'846'793'005) + 1'442'695'040'888'963'407;
        return static_cast<uint32_t>(state >> 33U);
    };
    auto shuffles = std::vector<ShuffleLanes> {};
    shuffles.reserve(count);
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
    {
        auto lanes = ShuffleLanes {};
        auto const kind = index % 5;
        // Bytes, bytes of one operand, words, doublewords, and each byte from its own place of either
        // operand.
        constexpr auto Widths = std::to_array({ 1U, 1U, 2U, 4U, 1U });
        auto const width = Widths[kind];
        for (auto const lane: std::views::iota(0U, 16U / width))
        {
            auto const source = kind == 1 ? next() % (16U / width) : next() % (32U / width);
            for (auto const byte: std::views::iota(0U, width))
                lanes[(lane * width) + byte] = static_cast<uint8_t>((source * width) + byte);
        }
        if (kind == 4)
            for (auto const lane: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
                lanes[lane] = static_cast<uint8_t>(next() % 2 == 0 ? lane : lane + 16);
        shuffles.push_back(lanes);
    }
    return shuffles;
}

/// The module of one function (param v128 v128) (result v128) per shuffle of @p shuffles.
[[nodiscard]] std::string shuffleModuleOf(std::span<ShuffleLanes const> shuffles)
{
    auto text = std::string { "(module" };
    for (auto const& lanes: shuffles)
        text += std::format(" (func (param v128 v128) (result v128) ({} (local.get 0) (local.get 1)))",
                            shuffleText(lanes));
    return text + ")";
}

/// Runs every shuffle of @p shuffles at @p run's tier on vectors of edges, each against its kernel.
void runShuffles(TierRun const& run, std::span<ShuffleLanes const> shuffles, std::span<V128 const> vectors)
{
    for (auto const [codeIndex, lanes]: core::views::enumerate(shuffles))
    {
        INFO(shuffleText(lanes));
        for (auto const a: vectors)
        {
            auto const b = vectorOf(~a.lanes[1], a.lanes[0] ^ uint64_t { 0x0123'4567'89AB'CDEF });
            auto const result =
                run.instance.call(static_cast<uint32_t>(codeIndex), std::vector<Value> { a, b });
            REQUIRE(result.has_value());
            CHECK(show(std::get<V128>(result->front())) == show(shuffleOf(lanes, a, b)));
        }
    }
}

} // namespace

TEST_CASE("X86_64Simd.shufflePatternsMatchTheKernel")
{
    // P5b Decision D12: every row of ShufflePatternTable selected at the lowest tier that runs it by a
    // shuffle it is the cheapest match of, in both operand orders; every row selected for some shuffle at
    // some tier; each run against the shuffle's kernel at every tier, and so are 10'000 shuffles of no
    // pattern, at every tier, which each tier selects its own rows for.
    auto shuffles = std::vector<ShuffleLanes> {};
    for (auto const& row: ShufflePatternTable)
    {
        auto const lanes = sampleOf(row);
        INFO(static_cast<int>(row.pattern) << " " << shuffleText(lanes));
        auto const features = row.shape == ShuffleShape::Words ? CpuFeatures {} : tierOf(row);
        auto const match = isoline::compiler::x86_64::selectShuffle(lanes, features);
        CHECK(ShufflePatternTable[std::to_underlying(match.pattern)].cost <= row.cost);
        shuffles.push_back(lanes);
        // The same with the operands exchanged.
        auto swapped = lanes;
        for (auto& lane: swapped)
            lane = static_cast<uint8_t>(lane ^ 16U);
        shuffles.push_back(swapped);
    }
    for (auto const& row: ShufflePatternTable)
    {
        INFO(static_cast<int>(row.pattern));
        CHECK(std::ranges::any_of(SimdTierTable, [&](SimdTierRow const& tier) {
            return std::ranges::any_of(shuffles, [&](ShuffleLanes const& lanes) {
                return isoline::compiler::x86_64::selectShuffle(lanes, tier.features).pattern == row.pattern;
            });
        }));
    }
    auto const vectors = isoline::execution::testing::simd::vectorsOfEdges();
    atTiers(moduleOf(shuffleModuleOf(shuffles)), BothModes, [&](TierRun const& run) {
        runShuffles(run, shuffles, vectors);
    });
    // 10'000 shuffles of no pattern, in modules of 500 functions, on a few vectors each, run at the tiers
    // that select shuffles differently (SSE4.2's are SSE4.1's, AVX-512's AVX2's: no row of theirs).
    auto const selectingTiers = std::to_array<SimdTierRow>(
        { SimdTierTable[0], SimdTierTable[1], SimdTierTable[2], SimdTierTable[4] });
    auto const random = randomShuffles(10'000);
    auto const few = std::span { vectors }.first(4);
    for (auto const chunk: std::views::iota(std::size_t { 0 }, random.size() / 500))
    {
        auto const part = std::span { random }.subspan(chunk * 500, 500);
        // Every shuffle matches the row it selects at every tier: the selector's choice computes the lanes.
        for (auto const& tier: SimdTierTable)
            for (auto const& lanes: part)
            {
                auto const match = isoline::compiler::x86_64::selectShuffle(lanes, tier.features);
                auto const& row = ShufflePatternTable[std::to_underlying(match.pattern)];
                REQUIRE(tier.features.containsAll(row.requirement));
                REQUIRE(isoline::compiler::x86_64::matchShuffle(row, lanes) == match);
            }
        atTiers(
            moduleOf(shuffleModuleOf(part)),
            ProductionOnly,
            [&](TierRun const& run) { runShuffles(run, part, few); },
            {},
            selectingTiers);
    }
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

TEST_CASE("X86_64Simd.vectorAccessStraddlingTheEndTraps")
{
    // #71's Review focus 10 at every tier: a vector access is checked over every byte it touches: v128.load
    // and v128.store at bytes − 15, load64_lane and load64_zero at bytes − 7, a splat load and a lane store
    // past the end, an extending load, a byte splat and a byte lane's load and store, all trap, and the
    // accesses one byte lower run; a memory64 v128.load near 2^64 traps rather than wraps.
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
  (func (param i32) (result v128) (v128.load8x8_s (local.get 0)))
  (func (param i32) (result v128) (v128.load8_splat (local.get 0)))
  (func (param i32) (result v128) (v128.load8_lane 9 (local.get 0) (v128.const i64x2 0 0)))
  (func (param i32) (v128.store8_lane 13 (local.get 0) (v128.const i64x2 -1 -1)))
  (func (param i32) (v128.store32_lane 2 (local.get 0) (v128.const i64x2 -1 -1))))
)");
    atTiers(module, BothModes, [&](TierRun const& run) {
        constexpr auto Bytes = uint32_t { 65'536 };
        auto const at = [](uint32_t address) {
            return std::vector<Value> { I32 { address } };
        };
        constexpr auto OutOfBounds = isoline::runtime::TrapCode::OutOfBoundsMemoryAccess;
        for (auto const& [codeIndex, width]: std::to_array<std::pair<uint32_t, uint32_t>>({ { 0, 16 },
                                                                                            { 1, 16 },
                                                                                            { 2, 8 },
                                                                                            { 3, 8 },
                                                                                            { 4, 4 },
                                                                                            { 5, 2 },
                                                                                            { 7, 8 },
                                                                                            { 8, 1 },
                                                                                            { 9, 1 },
                                                                                            { 10, 1 },
                                                                                            { 11, 4 } }))
        {
            INFO("function " << codeIndex);
            CHECK(trapOf(run.instance.call(codeIndex, at(Bytes - width + 1))) == OutOfBounds);
            CHECK(trapOf(run.instance.call(codeIndex, at(Bytes - 1 + (width == 1 ? 1 : 0)))) == OutOfBounds);
            CHECK(trapOf(run.instance.call(codeIndex, at(0xFFFF'FFFF))) == OutOfBounds);
            CHECK(run.instance.call(codeIndex, at(Bytes - width)).has_value());
        }
        // The straddling stores wrote nothing: the 16 bytes below those that fit are still 0.
        auto const loaded = run.instance.call(0, at(Bytes - 32));
        REQUIRE(loaded.has_value());
        CHECK(std::get<V128>(loaded->front()) == V128 {});
        for (auto const address: { ~uint64_t { 0 } - 7, ~uint64_t { 0 }, uint64_t { Bytes } - 15 })
        {
            INFO("memory64 at " << address);
            CHECK(trapOf(run.instance.call(6, std::vector<Value> { I64 { address } })) == OutOfBounds);
        }
        CHECK(run.instance.call(6, std::vector<Value> { I64 { uint64_t { Bytes } - 16 } }).has_value());
    });
}

namespace
{

/// One vector access of local 0's address and the bytes it touches.
struct AccessCase
{
    std::string_view body; ///< The access.
    int64_t bytes;         ///< What it touches.
};

/// Every shape of vector access, each at offset 32.
constexpr auto AccessCases = std::to_array<AccessCase>({
    { "(drop (v128.load offset=32 (local.get 0)))", 16 },
    { "(drop (v128.load8x8_s offset=32 (local.get 0)))", 8 },
    { "(drop (v128.load16x4_u offset=32 (local.get 0)))", 8 },
    { "(drop (v128.load32_zero offset=32 (local.get 0)))", 4 },
    { "(drop (v128.load64_zero offset=32 (local.get 0)))", 8 },
    { "(drop (v128.load8_splat offset=32 (local.get 0)))", 1 },
    { "(drop (v128.load16_splat offset=32 (local.get 0)))", 2 },
    { "(drop (v128.load64_splat offset=32 (local.get 0)))", 8 },
    { "(drop (v128.load8_lane offset=32 5 (local.get 0) (v128.const i64x2 0 0)))", 1 },
    { "(drop (v128.load32_lane offset=32 3 (local.get 0) (v128.const i64x2 0 0)))", 4 },
    { "(drop (v128.load64_lane offset=32 1 (local.get 0) (v128.const i64x2 0 0)))", 8 },
    { "(v128.store8_lane offset=32 3 (local.get 0) (v128.const i64x2 0 0))", 1 },
    { "(v128.store16_lane offset=32 6 (local.get 0) (v128.const i64x2 0 0))", 2 },
    { "(v128.store32_lane offset=32 1 (local.get 0) (v128.const i64x2 0 0))", 4 },
    { "(v128.store64_lane offset=32 0 (local.get 0) (v128.const i64x2 0 0))", 8 },
    { "(v128.store offset=32 (local.get 0) (v128.const i64x2 0 0))", 16 },
});

/// The register of @p operand, a register operand.
[[nodiscard]] isoline::compiler::machine::RegisterName registerAt(
    isoline::compiler::machine::MachineOperand const& operand)
{
    auto const* reg = std::get_if<isoline::compiler::machine::RegisterOperand>(&operand);
    REQUIRE(reg != nullptr);
    return reg->name;
}

/// The memory operand of guest memory among @p operands, a vector access's: none where it has none (the
/// function's constants are RIP-relative ConstantOperands, never MemoryOperands).
[[nodiscard]] std::optional<isoline::compiler::machine::MemoryOperand> accessOf(
    std::span<isoline::compiler::machine::MachineOperand const> operands)
{
    for (auto const& operand: operands)
        if (auto const* memory = std::get_if<isoline::compiler::machine::MemoryOperand>(&operand))
            return *memory;
    return std::nullopt;
}

} // namespace

namespace
{

/// What a vector access's check and clamp left in its function: the cmova that clamps, the largest
/// displacement of a lea before it (the check's end), and the first access of guest memory after it.
struct ClampScan
{
    std::optional<uint32_t> clamp {};                                   ///< The clamping cmova.
    std::optional<int64_t> end {};                                      ///< The check's end's displacement.
    std::optional<isoline::compiler::machine::MemoryOperand> access {}; ///< The access's memory operand.
};

/// The ClampScan of @p function, a vector access's.
[[nodiscard]] ClampScan scanClampOf(isoline::compiler::machine::MachineFunction const& function)
{
    auto scan = ClampScan {};
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.instructions(isoline::compiler::machine::BlockId { block }))
        {
            auto const name =
                isoline::compiler::x86_64::testing::opcodeName(function.instruction(index).opcode);
            auto const memory = accessOf(function.operands(index));
            if (!scan.clamp)
            {
                if (name == "Lea64RM" && memory)
                    scan.end = std::max(scan.end.value_or(0), memory->displacement);
                if (name == "Cmovcc64RM")
                    scan.clamp = index;
                continue;
            }
            if (!scan.access && memory && memory->faultMode == isoline::compiler::FaultMode::CannotFault
                && name != "Lea64RM" && name != "Cmovcc64RM")
                scan.access = memory;
        }
    return scan;
}

} // namespace

TEST_CASE("X86_64Simd.spectreClampsVectorAccesses")
{
    // #71's Review focus 10 (P5b Task 23): every vector access is checked over its whole width, and reaches
    // memory only through the address a cmova clamped whole: the check's end is index + offset + the access's
    // bytes, and the access's memory operand is the clamped pointer itself (MemoryClamp::Pointer, the minimum
    // unknown), or the base plus the clamped index + offset (MemoryClamp::Index, within the declared
    // minimum), with no displacement left after the clamp, at every tier.
    using isoline::compiler::machine::MachineFunction;
    using isoline::compiler::x86_64::testing::MemoryMinimums;
    using isoline::compiler::x86_64::testing::namesOf;
    for (auto const& [body, bytes]: AccessCases)
        for (auto const& tier: SimdTierTable)
            for (auto const minimums: { MemoryMinimums::Unknown, MemoryMinimums::Declared })
            {
                INFO(body << " at " << tier.name << ", minimums "
                          << (minimums == MemoryMinimums::Declared ? "declared" : "unknown"));
                auto const text = std::format("(module (memory 1) (func (param i32) {}))", body);
                auto const module = isoline::text::compileText(text, isoline::text::TextLimits {});
                REQUIRE(module.has_value());
                auto options = simdSelection(tier.features);
                options.minimums = minimums;
                auto const selected = selectOf(*module, options);
                auto const& function = *selected->function;
                auto const names = namesOf(function);
                INFO(isoline::compiler::x86_64::testing::joined(names));
                auto const [clamp, end, access] = scanClampOf(function);
                REQUIRE(clamp.has_value());
                REQUIRE(access.has_value());
                auto const clamped = registerAt(function.operands(*clamp)[1]);
                if (minimums == MemoryMinimums::Unknown)
                {
                    // Pointer: end = index + 32 + bytes against the bound; the access [pointer] alone.
                    CHECK(end == 32 + bytes);
                    CHECK(access->base == clamped);
                    CHECK(access->index.kind == isoline::compiler::machine::RegisterKind::None);
                }
                else
                {
                    // Index: reach = index + 32 against bound − bytes; the access [base + reach].
                    CHECK(end == 32);
                    CHECK(access->index == clamped);
                }
                CHECK(access->displacement == 0);
            }
}

TEST_CASE("X86_64Simd.constantPoolIsDeterministic")
{
    // P5b Decision D11: every v128.const but zero (pxor) and all ones (pcmpeqd) is the module pool's, after
    // every function, data in dataRanges, each entry 16-byte aligned, deduplicated in first-use order across
    // the module's functions; two compiles give the same bytes, and a module of the same constants first used
    // in another order the pool in that order. Each function returns its constant at every tier.
    constexpr auto First = std::to_array<std::pair<uint64_t, uint64_t>>({
        { 0x0000'0002'0000'0001, 0x0000'0004'0000'0003 },
        { 0x1111'1111'2222'2222, 0x3333'3333'4444'4444 },
        { 0x0000'0002'0000'0001, 0x0000'0004'0000'0003 },
        { 0, 0 },
        { ~uint64_t { 0 }, ~uint64_t { 0 } },
        { 0x8000'0000'0000'0000, 1 },
        { 0x1111'1111'2222'2222, 0x3333'3333'4444'4444 },
    });
    auto const textOf = [](std::span<std::pair<uint64_t, uint64_t> const> constants) {
        auto text = std::string { "(module" };
        for (auto const& [low, high]: constants)
            text += std::format(" (func (result v128) (v128.const i64x2 {} {}))",
                                static_cast<int64_t>(low),
                                static_cast<int64_t>(high));
        return text + ")";
    };
    auto const distinctOf = [](std::span<std::pair<uint64_t, uint64_t> const> constants) {
        auto distinct = std::vector<std::pair<uint64_t, uint64_t>> {};
        for (auto const& constant: constants)
        {
            auto const trivial = constant == std::pair { uint64_t { 0 }, uint64_t { 0 } }
                                 || constant == std::pair { ~uint64_t { 0 }, ~uint64_t { 0 } };
            if (!trivial && !std::ranges::contains(distinct, constant))
                distinct.push_back(constant);
        }
        return distinct;
    };
    auto reversed = std::vector(First.begin(), First.end());
    std::ranges::reverse(reversed);
    for (auto const& tier: SimdTierTable)
        for (auto const& constants: { std::vector(First.begin(), First.end()), reversed })
        {
            INFO("tier " << tier.name);
            auto const module = moduleOf(textOf(constants));
            auto const config = configFor(Architecture::X64, ExecutionMode::Production, tier.features);
            auto const first = compileSimd(*module, config);
            REQUIRE(first.has_value());
            auto const second = compileSimd(*module, config);
            REQUIRE(second.has_value());
            auto const& compiled = (*first)->compiled();
            CHECK(compiled.code == (*second)->compiled().code);
            CHECK(compiled.dataRanges == (*second)->compiled().dataRanges);
            // The pool: the data run past the last function, its constants its last bytes, 16-aligned.
            auto const expected = distinctOf(constants);
            auto const pool = std::ranges::find_if(compiled.dataRanges, [&](auto const& range) {
                return range.offset > compiled.functionOffsets.back();
            });
            REQUIRE(pool != compiled.dataRanges.end());
            auto const poolBytes = expected.size() * 16;
            REQUIRE(pool->size >= poolBytes);
            CHECK(pool->size < poolBytes + 16);
            auto const start = uint64_t { pool->offset } + pool->size - poolBytes;
            CHECK(start % 16 == 0);
            CHECK(start > compiled.functionOffsets.back());
            REQUIRE(compiled.code.size() >= start + poolBytes);
            for (auto const [index, constant]: core::views::enumerate(expected))
            {
                // Each half little-endian, as x86-64's data is on every host.
                auto const at = start + (16 * static_cast<std::size_t>(index));
                CHECK(littleEndianAt<uint64_t>(compiled.code, at) == constant.first);
                CHECK(littleEndianAt<uint64_t>(compiled.code, at + 8) == constant.second);
            }
        }
    atTiers(moduleOf(textOf(First)), ProductionOnly, [&](TierRun const& run) {
        for (auto const [codeIndex, constant]: core::views::enumerate(First))
            CHECK(run.instance.call(static_cast<uint32_t>(codeIndex), {})
                  == std::expected<std::vector<Value>, Abrupt> {
                      std::vector<Value> { vectorOf(constant.first, constant.second) } });
    });
}

namespace
{

/// The bytes the vector memory test's memory starts with at 0: (i · 37 + 11) mod 256, 512 of them.
[[nodiscard]] std::vector<uint8_t> initialBytes()
{
    auto bytes = std::vector<uint8_t>(512);
    for (auto const [index, byte]: core::views::enumerate(bytes))
        byte = static_cast<uint8_t>(((static_cast<uint32_t>(index) * 37U) + 11U) & 0xFFU);
    return bytes;
}

/// The data segment's string of @p bytes.
[[nodiscard]] std::string dataOf(std::span<uint8_t const> bytes)
{
    auto text = std::string {};
    for (auto const byte: bytes)
        text += std::format("\\{:02x}", byte);
    return text;
}

/// One vector load: its instruction and how it makes a vector of the bytes it reads.
struct LoadCase
{
    std::string_view text; ///< The instruction.
    uint8_t bytes;         ///< What it reads.
    /// What it gives of those bytes (the first @p bytes of them).
    V128 (*of)(std::span<uint8_t const> bytes);
};

/// Every lane of @p Into wide of the first bytes of @p bytes, each lane of @p From wide extended by
/// @p Extension.
template <std::unsigned_integral From, std::unsigned_integral Into, isoline::binary::Extension Extension>
[[nodiscard]] V128 extended(std::span<uint8_t const> bytes)
{
    auto result = std::array<uint8_t, 16> {};
    constexpr auto Bits = 8U * sizeof(From);
    for (auto const lane: std::views::iota(std::size_t { 0 }, 16 / sizeof(Into)))
    {
        auto from = From {};
        std::memcpy(&from, bytes.data() + (lane * sizeof(From)), sizeof(From));
        auto into = static_cast<Into>(from);
        // Sign-extended: the bits above From's own set where its top bit is.
        if constexpr (Extension == isoline::binary::Extension::Sign)
        {
            auto const top = static_cast<uint64_t>(from) >> (Bits - 1U);
            if ((top & 1U) != 0)
                into = static_cast<Into>(static_cast<uint64_t>(into) | (~uint64_t { 0 } << Bits));
        }
        std::memcpy(result.data() + (lane * sizeof(Into)), &into, sizeof(Into));
    }
    return vectorOfBytes(result);
}

/// @p bytes's first @p Width bytes in every lane.
template <std::size_t Width>
[[nodiscard]] V128 splat(std::span<uint8_t const> bytes)
{
    auto result = std::array<uint8_t, 16> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
        result[index] = bytes[index % Width];
    return vectorOfBytes(result);
}

/// @p bytes's first @p Width bytes in the lowest lane, the rest 0.
template <std::size_t Width>
[[nodiscard]] V128 zeroExtended(std::span<uint8_t const> bytes)
{
    auto result = std::array<uint8_t, 16> {};
    std::ranges::copy(bytes.first(Width), result.begin());
    return vectorOfBytes(result);
}

/// Every vector load, in VectorLoad order.
constexpr auto LoadCases = std::to_array<LoadCase>({
    { "v128.load", 16, &zeroExtended<16> },
    { "v128.load8_splat", 1, &splat<1> },
    { "v128.load16_splat", 2, &splat<2> },
    { "v128.load32_splat", 4, &splat<4> },
    { "v128.load64_splat", 8, &splat<8> },
    { "v128.load32_zero", 4, &zeroExtended<4> },
    { "v128.load64_zero", 8, &zeroExtended<8> },
    { "v128.load8x8_s", 8, &extended<uint8_t, uint16_t, isoline::binary::Extension::Sign> },
    { "v128.load8x8_u", 8, &extended<uint8_t, uint16_t, isoline::binary::Extension::Zero> },
    { "v128.load16x4_s", 8, &extended<uint16_t, uint32_t, isoline::binary::Extension::Sign> },
    { "v128.load16x4_u", 8, &extended<uint16_t, uint32_t, isoline::binary::Extension::Zero> },
    { "v128.load32x2_s", 8, &extended<uint32_t, uint64_t, isoline::binary::Extension::Sign> },
    { "v128.load32x2_u", 8, &extended<uint32_t, uint64_t, isoline::binary::Extension::Zero> },
});

/// One lane shape: its lanes' prefix and width, and its scalar's type.
struct LaneShape
{
    std::string_view prefix; ///< i8x16, …, f64x2.
    std::string_view scalar; ///< i32, i64, f32 or f64.
    uint8_t bytes;           ///< A lane's width.
};

constexpr auto LaneShapes = std::to_array<LaneShape>({
    { "i8x16", "i32", 1 },
    { "i16x8", "i32", 2 },
    { "i32x4", "i32", 4 },
    { "i64x2", "i64", 8 },
    { "f32x4", "f32", 4 },
    { "f64x2", "f64", 8 },
});

/// The scalar Value of @p bits of @p shape, as a lane's extract gives it: an integer's extended by
/// @p extension into an i32, a float's bits.
[[nodiscard]] Value scalarOf(LaneShape const& shape, uint64_t bits, isoline::binary::Extension extension)
{
    auto const isSigned = extension == isoline::binary::Extension::Sign;
    if (shape.scalar == "f32")
        return F32 { static_cast<uint32_t>(bits) };
    if (shape.scalar == "f64")
        return F64 { bits };
    if (shape.scalar == "i64")
        return I64 { bits };
    if (shape.bytes == 1)
        return I32 { isSigned ? static_cast<uint32_t>(static_cast<int32_t>(static_cast<uint8_t>(bits) ^ 0x80U)
                                                      - 0x80)
                              : static_cast<uint32_t>(bits & 0xFFU) };
    if (shape.bytes == 2)
        return I32 { isSigned ? static_cast<uint32_t>(
                                    static_cast<int32_t>(static_cast<uint16_t>(bits) ^ 0x8000U) - 0x8000)
                              : static_cast<uint32_t>(bits & 0xFFFFU) };
    return I32 { static_cast<uint32_t>(bits) };
}

/// The suffix of an extract of @p shape: _s or _u for an integer lane narrower than 32 bits, by
/// @p extension; none for the others.
[[nodiscard]] std::string_view extractSuffixOf(LaneShape const& shape, isoline::binary::Extension extension)
{
    if (shape.bytes > 2)
        return "";
    return extension == isoline::binary::Extension::Sign ? "_s" : "_u";
}

/// Lane @p lane of @p bytes wide of @p vector, its bits.
[[nodiscard]] uint64_t laneBits(V128 vector, uint8_t lane, uint8_t bytes)
{
    auto const all = bytesOf(vector);
    auto bits = uint64_t { 0 };
    std::memcpy(&bits, all.data() + (std::size_t { lane } * bytes), bytes);
    return bits;
}

/// @p vector with lane @p lane of @p bytes wide @p bits.
[[nodiscard]] V128 withLaneBits(V128 vector, uint8_t lane, uint8_t bytes, uint64_t bits)
{
    auto all = bytesOf(vector);
    std::memcpy(all.data() + (std::size_t { lane } * bytes), &bits, bytes);
    return vectorOfBytes(all);
}

/// The scalars a replace runs on: integers of every width's extremes, float bits of NaNs with payloads.
constexpr auto Scalars = std::to_array<uint64_t>({ 0,
                                                   0xFF,
                                                   0x80,
                                                   0x7FFF'FF81,
                                                   0xFFFF'8000,
                                                   0x7FC0'0001,
                                                   0xFF80'0001,
                                                   0x8000'0000'0000'0000,
                                                   0x7FF4'0000'0000'0001,
                                                   0x1234'5678'9ABC'DEF0 });

/// The Value of @p bits as @p shape's scalar operand.
[[nodiscard]] Value operandOf(LaneShape const& shape, uint64_t bits)
{
    if (shape.scalar == "f32")
        return F32 { static_cast<uint32_t>(bits) };
    if (shape.scalar == "f64")
        return F64 { bits };
    if (shape.scalar == "i64")
        return I64 { bits };
    return I32 { static_cast<uint32_t>(bits) };
}

/// The addresses each access runs at: aligned, odd, and mixed offsets within the initial bytes.
constexpr auto Addresses = std::to_array<uint32_t>({ 0, 1, 3, 7, 16, 37, 100, 255, 480 });

} // namespace

namespace
{

/// One extract of the lane test: its shape, lane and extension.
struct ExtractCase
{
    LaneShape shape;                      ///< Its lanes.
    uint8_t lane;                         ///< Its lane.
    isoline::binary::Extension extension; ///< A narrow integer lane's.
};

/// The lane test's module: every load, extract, replace, lane load, lane store and v128.store, in that
/// order, of memory starting with initialBytes(); and what each function is.
struct LaneModule
{
    std::string text;                                    ///< The module.
    std::vector<ExtractCase> extracts;                   ///< Every extract, in order.
    std::vector<std::pair<LaneShape, uint8_t>> replaces; ///< Every replace, in order.
    std::vector<std::pair<uint8_t, uint8_t>>
        laneAccesses; ///< Every lane load's (and store's) width and lane.
};

/// The lane test's module of @p initial bytes.
[[nodiscard]] LaneModule laneModuleOf(std::span<uint8_t const> initial)
{
    using isoline::binary::Extension;
    auto module =
        LaneModule { .text = std::format("(module (memory 1) (data (i32.const 0) \"{}\")", dataOf(initial)),
                     .extracts = {},
                     .replaces = {},
                     .laneAccesses = {} };
    for (auto const& load: LoadCases)
        module.text += std::format(" (func (param i32) (result v128) ({} (local.get 0)))", load.text);
    auto replaceText = std::string {};
    for (auto const& shape: LaneShapes)
        for (auto const lane: std::views::iota(uint8_t { 0 }, static_cast<uint8_t>(16 / shape.bytes)))
        {
            for (auto const extension: { Extension::Zero, Extension::Sign })
            {
                if (extension == Extension::Sign && shape.bytes > 2)
                    continue;
                module.text +=
                    std::format(" (func (param v128) (result {}) ({}.extract_lane{} {} (local.get 0)))",
                                shape.scalar,
                                shape.prefix,
                                extractSuffixOf(shape, extension),
                                lane);
                module.extracts.push_back(
                    ExtractCase { .shape = shape, .lane = lane, .extension = extension });
            }
            replaceText += std::format(
                " (func (param v128 {}) (result v128) ({}.replace_lane {} (local.get 0) (local.get 1)))",
                shape.scalar,
                shape.prefix,
                lane);
            module.replaces.emplace_back(shape, lane);
            if (shape.scalar.starts_with('i'))
                module.laneAccesses.emplace_back(shape.bytes, lane);
        }
    module.text += replaceText;
    for (auto const& [bytes, lane]: module.laneAccesses)
        module.text += std::format(
            " (func (param i32 v128) (result v128) (v128.load{}_lane {} (local.get 0) (local.get 1)))",
            bytes * 8,
            lane);
    for (auto const& [bytes, lane]: module.laneAccesses)
        module.text += std::format(
            " (func (param i32 v128) (v128.store{}_lane {} (local.get 0) (local.get 1)))", bytes * 8, lane);
    module.text += " (func (param i32 v128) (v128.store (local.get 0) (local.get 1))))";
    return module;
}

/// A run of the lane test's module at one tier: its instance, the next function, and the memory it should
/// hold.
struct LaneRun
{
    TierRun const& run;          ///< The tier's run.
    std::vector<uint8_t> memory; ///< What its memory should hold.
    std::vector<V128> vectors;   ///< The vectors run on.
    uint32_t codeIndex = 0;      ///< The next function.

    /// The function at codeIndex called with @p arguments, its one result (Require: returned).
    [[nodiscard]] Value call(std::vector<Value> const& arguments) const
    {
        auto const result = run.instance.call(codeIndex, arguments);
        REQUIRE(result.has_value());
        return result->empty() ? Value {} : result->front();
    }
};

/// Every vector load at every address, against what the bytes there make.
void runLoads(LaneRun& lanes)
{
    for (auto const& load: LoadCases)
    {
        INFO(load.text);
        for (auto const address: Addresses)
        {
            INFO("at " << address);
            auto const expected = load.of(std::span { lanes.memory }.subspan(address, 16));
            CHECK(show(std::get<V128>(lanes.call({ I32 { address } }))) == show(expected));
        }
        ++lanes.codeIndex;
    }
}

/// Every extract of @p module on every vector, against its lane's bits.
void runExtracts(LaneRun& lanes, LaneModule const& module)
{
    for (auto const& [shape, lane, extension]: module.extracts)
    {
        INFO(shape.prefix << ".extract_lane" << extractSuffixOf(shape, extension) << " " << int { lane });
        for (auto const vector: lanes.vectors)
        {
            INFO(show(vector));
            CHECK(lanes.call({ vector }) == scalarOf(shape, laneBits(vector, lane, shape.bytes), extension));
        }
        ++lanes.codeIndex;
    }
}

/// Every replace of @p module of every scalar into a few vectors, against the vector with the lane's bytes
/// replaced.
void runReplaces(LaneRun& lanes, LaneModule const& module)
{
    for (auto const& [shape, lane]: module.replaces)
    {
        INFO(shape.prefix << ".replace_lane " << int { lane });
        for (auto const vector: std::span { lanes.vectors }.first(8))
            for (auto const scalar: Scalars)
            {
                INFO(show(vector) << " " << scalar);
                auto const result = lanes.call({ vector, operandOf(shape, scalar) });
                CHECK(show(std::get<V128>(result)) == show(withLaneBits(vector, lane, shape.bytes, scalar)));
            }
        ++lanes.codeIndex;
    }
}

/// Every lane load of @p module at every address into a few vectors, against the vector with the lane the
/// bytes there.
void runLaneLoads(LaneRun& lanes, LaneModule const& module)
{
    for (auto const& [bytes, lane]: module.laneAccesses)
    {
        INFO("v128.load" << bytes * 8 << "_lane " << int { lane });
        for (auto const address: Addresses)
            for (auto const vector: std::span { lanes.vectors }.first(4))
            {
                auto bits = uint64_t { 0 };
                std::memcpy(&bits, lanes.memory.data() + address, bytes);
                CHECK(show(std::get<V128>(lanes.call({ I32 { address }, vector })))
                      == show(withLaneBits(vector, lane, bytes, bits)));
            }
        ++lanes.codeIndex;
    }
}

/// The two 16-byte windows around @p address, read by v128.load (function 0), against what memory should
/// hold.
void checkMemoryAt(LaneRun const& lanes, uint32_t address)
{
    auto const window = address & ~uint32_t { 15 };
    for (auto const at: { window, window + 16 })
    {
        auto const result = lanes.run.instance.call(0, std::vector<Value> { I32 { at } });
        REQUIRE(result.has_value());
        CHECK(show(std::get<V128>(result->front()))
              == show(zeroExtended<16>(std::span { lanes.memory }.subspan(at, 16))));
    }
}

/// Every lane store of @p module and v128.store, each to its own address, then the memory around it read.
void runStores(LaneRun& lanes, LaneModule const& module)
{
    auto store = 0U;
    for (auto const& [bytes, lane]: module.laneAccesses)
    {
        INFO("v128.store" << bytes * 8 << "_lane " << int { lane });
        auto const address = 600U + (37U * store++ % 300U);
        auto const vector = lanes.vectors[store % lanes.vectors.size()];
        std::ignore = lanes.call({ I32 { address }, vector });
        auto const bits = laneBits(vector, lane, bytes);
        std::memcpy(lanes.memory.data() + address, &bits, bytes);
        checkMemoryAt(lanes, address);
        ++lanes.codeIndex;
    }
    for (auto const address: { 513U, 600U, 777U })
    {
        INFO("v128.store at " << address);
        auto const vector = lanes.vectors[address % lanes.vectors.size()];
        std::ignore = lanes.call({ I32 { address }, vector });
        std::ranges::copy(bytesOf(vector), lanes.memory.begin() + address);
        checkMemoryAt(lanes, address);
        checkMemoryAt(lanes, address + 15);
    }
}

} // namespace

TEST_CASE("X86_64Simd.vectorMemoryAndLanesMatchTheirReference")
{
    // Every vector load (VectorChoiceTable's shapes, each at its tiers), every lane's load and store, extract
    // (signed and unsigned) and replace at every lane, and v128.store, run at every tier in both modes
    // against a byte-level reference: what the bytes in memory and the vectors' lanes make, lane by lane.
    auto const initial = initialBytes();
    auto const module = laneModuleOf(initial);
    atTiers(moduleOf(module.text), BothModes, [&](TierRun const& run) {
        auto lanes = LaneRun { .run = run,
                               .memory = initial,
                               .vectors = isoline::execution::testing::simd::vectorsOfEdges() };
        lanes.memory.resize(1024, 0);
        runLoads(lanes);
        runExtracts(lanes, module);
        runReplaces(lanes, module);
        runLaneLoads(lanes, module);
        runStores(lanes, module);
    });
}

TEST_CASE("X86_64Simd.splatsAndSwizzleMatchTheKernels")
{
    // The splats of a General register's scalar (AVX2's vpbroadcast, SSSE3's pshufb, SSE2's unpacks) and
    // i8x16.swizzle (SSSE3's saturated pshufb, SSE2's VectorSwizzle stub) against their kernels at every
    // tier.
    using isoline::compiler::intermediate::Operation;
    auto cases =
        isoline::execution::testing::simd::casesOf(isoline::execution::testing::simd::Lanes::Integer);
    std::erase_if(cases, [](auto const& vectorCase) {
        return !std::ranges::contains(std::to_array({ Operation::I8x16Swizzle,
                                                      Operation::I8x16Splat,
                                                      Operation::I16x8Splat,
                                                      Operation::I32x4Splat,
                                                      Operation::I64x2Splat }),
                                      vectorCase.operation);
    });
    REQUIRE(cases.size() == 5);
    atTiers(
        moduleOf(isoline::execution::testing::simd::moduleTextOf(cases)), BothModes, [&](TierRun const& run) {
            CHECK(isoline::execution::testing::simd::runCasesOn(run.instance, cases, run.mode)
                  > cases.size() * 16);
        });
}

namespace
{

/// The body of a function (param i32 v128 v128) of every vector load, lane access, extract, replace, splat,
/// swizzle, constant and a shuffle of each ShufflePatternTable row's sample.
[[nodiscard]] std::string everyVectorAccessBody()
{
    using isoline::binary::Extension;
    auto body = std::string {};
    for (auto const& load: LoadCases)
        body += std::format(" (drop ({} offset=8 (local.get 0)))", load.text);
    for (auto const& shape: LaneShapes)
        for (auto const lane: std::views::iota(uint8_t { 0 }, static_cast<uint8_t>(16 / shape.bytes)))
        {
            auto const suffix = extractSuffixOf(shape, Extension::Sign);
            body += std::format(" (drop ({}.extract_lane{} {} (local.get 1)))", shape.prefix, suffix, lane);
            if (shape.bytes <= 2)
                body += std::format(" (drop ({}.extract_lane_u {} (local.get 1)))", shape.prefix, lane);
            body += std::format(
                " (drop ({0}.replace_lane {1} (local.get 1) ({0}.extract_lane{2} 0 (local.get 1))))",
                shape.prefix,
                lane,
                suffix);
            if (!shape.scalar.starts_with('i'))
                continue;
            body += std::format(
                " (drop (v128.load{}_lane {} (local.get 0) (local.get 1)))", shape.bytes * 8, lane);
            body += std::format(" (v128.store{}_lane {} (local.get 0) (local.get 1))", shape.bytes * 8, lane);
            body += std::format(
                " (drop ({}.splat ({}.extract_lane{} 0 (local.get 1))))", shape.prefix, shape.prefix, suffix);
        }
    body += " (v128.store (local.get 0) (i8x16.swizzle (local.get 1) (v128.const i64x2 7 -1)))";
    for (auto const& row: ShufflePatternTable)
        body += std::format(" (drop ({} (local.get 1) (local.get 2)))", shuffleText(sampleOf(row)));
    return body;
}

/// Marks in @p reached the VectorChoiceTable rows @p selected reaches: for each VectorChoice row it
/// selected, each shape's first row at its tier, for each lane.
void markChoicesReached(isoline::compiler::x86_64::testing::Selected const& selected,
                        std::vector<bool>& reached)
{
    using isoline::compiler::x86_64::VectorChoiceTable;
    for (auto const& row: SelectionTable)
    {
        if (row.emitter.kind != isoline::compiler::x86_64::EmitterKind::VectorChoice
            || selected.statistics.hitsOf(row.row) == 0)
            continue;
        auto const tier = static_cast<isoline::compiler::x86_64::VectorTier>(row.emitter.parameter);
        for (auto const& [index, choice]: core::views::enumerate(VectorChoiceTable))
            for (auto const lane:
                 std::views::iota(0, int { isoline::compiler::x86_64::lanesOf(choice.shape) }))
                if (choice.operation == row.root
                    && isoline::compiler::x86_64::vectorChoiceOf(
                           choice.operation, choice.shape, static_cast<uint8_t>(lane), tier)
                           == &choice)
                    reached[static_cast<std::size_t>(index)] = true;
    }
}

/// Whether @p row is one of P5b Task 23's selection rows: of a constant, a shuffle, a lane, an access, a
/// swizzle or a splat of a General register.
[[nodiscard]] bool isTask23Row(isoline::compiler::x86_64::SelectionRow const& row)
{
    using isoline::compiler::intermediate::Operation;
    return std::ranges::contains(std::to_array({ Operation::V128Const,
                                                 Operation::Shuffle,
                                                 Operation::ExtractLane,
                                                 Operation::ReplaceLane,
                                                 Operation::LoadVector,
                                                 Operation::LoadLane,
                                                 Operation::StoreLane,
                                                 Operation::I8x16Swizzle,
                                                 Operation::I8x16Splat,
                                                 Operation::I16x8Splat,
                                                 Operation::I32x4Splat,
                                                 Operation::I64x2Splat }),
                                 row.root);
}

} // namespace

TEST_CASE("X86_64Simd.vectorMemoryRowsAreVexUnderAvxAndAllSelected")
{
    // D10 for Task 23's rows: a function of every vector load, lane access, extract, replace, splat, swizzle,
    // constant and a shuffle of each row's sample, encoded at every tier with AVX, has no legacy SSE form;
    // and every VectorChoiceTable row and every Task 23 selection row is selected at some tier.
    auto const text =
        std::format("(module (memory 1) (func (param i32 v128 v128){}))", everyVectorAccessBody());
    auto const module = isoline::text::compileText(text, isoline::text::TextLimits {});
    REQUIRE(module.has_value());
    auto hits = std::vector<uint64_t>(SelectionRowCount, 0);
    auto reached = std::vector<bool>(isoline::compiler::x86_64::VectorChoiceTable.size(), false);
    for (auto const& tier: SimdTierTable)
        for (auto const mode: BothModes)
        {
            INFO("tier " << tier.name);
            auto options = simdSelection(tier.features);
            options.translation.mode = mode;
            auto selected = selectOf(*module, options);
            for (auto const& row: SelectionTable)
                hits[static_cast<std::size_t>(row.row)] += selected->statistics.hitsOf(row.row);
            markChoicesReached(*selected, reached);
            if (!tier.features.contains(isoline::compiler::machine::CpuFeature::Avx))
                continue;
            for (auto const& entry: isoline::compiler::x86_64::testing::encodedOf(*selected))
            {
                INFO(isoline::compiler::x86_64::encodingRow(entry.mnemonic).name);
                CHECK_FALSE(isoline::compiler::x86_64::testing::isLegacySse(
                    isoline::compiler::x86_64::encodingRow(entry.mnemonic)));
            }
        }
    for (auto const index: std::views::iota(std::size_t { 0 }, reached.size()))
    {
        INFO("choice row never reached: " << index);
        CHECK(reached[index]);
    }
    for (auto const& row: SelectionTable | std::views::filter(isTask23Row))
    {
        INFO("row never selected: " << row.name);
        CHECK(hits[static_cast<std::size_t>(row.row)] != 0);
    }
}
