// SPDX-License-Identifier: Apache-2.0
// xmm16 to xmm31 in the allocator (P5b Task 23d, Decision D26): allocated where the features have AVX-512 F,
// VL, BW and DQ (UpperVectorFeatures), caller-saved under System V, Microsoft x64 and WasmInternal, so a
// vector live across a call leaves them for its slot, and no prologue saves one (Windows' unwind codes cannot
// name one); and named by no code of a tier below them (D27's scan).

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/registerallocation/testing/AssignmentChecker.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/compiler/x86_64/Disassembler.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/SimdLowering.hpp>
#include <isoline/compiler/x86_64/testing/SimdTiers.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace x64 = isoline::compiler::x86_64;

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::Convention;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::machine::LocationKind;
using isoline::compiler::machine::MachineFunction;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::compiler::machine::PhysicalRegister;
using isoline::compiler::machine::RegisterClass;
using isoline::compiler::machine::ValueWidth;
using isoline::compiler::x86_64::SimdTierRow;
using isoline::compiler::x86_64::SimdTierTable;
using isoline::compiler::x86_64::testing::atTiers;
using isoline::compiler::x86_64::testing::BothModes;
using isoline::compiler::x86_64::testing::compileSimd;
using isoline::compiler::x86_64::testing::selectOf;
using isoline::compiler::x86_64::testing::simdSelection;
using isoline::compiler::x86_64::testing::TierRun;
using isoline::execution::testing::configFor;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::runtime::ExecutionMode;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Value;

namespace
{

/// How many vectors the loop of loopModuleText() carries: more than sixteen registers hold, fewer than 32.
constexpr auto LoopLive = std::size_t { 30 };

/// How many vectors acrossCallsModuleText()'s functions keep live at once: past sixteen, so that some live
/// in xmm16 to xmm31 where they are allocated.
constexpr auto CallLive = std::size_t { 24 };

/// The host function acrossCallsModuleText() imports adds this to its argument.
constexpr auto HostAddend = uint64_t { 1000 };

/// What the tests call loopModuleText()'s function with: $x, and $n iterations.
constexpr auto LoopArgument = uint64_t { 0x0f0e'0d0c'0b0a'0908 };
constexpr auto LoopIterations = uint32_t { 3 }; ///< @copydoc LoopArgument

/// What the tests call acrossCallsModuleText()'s $f with.
constexpr auto CallArgument = uint64_t { 0x0123'4567'89ab'cdef };

/// A function (param $x i64) (param $n i32) (result i64) of LoopLive vectors: v_k = splat($x + k), carried
/// through $n ≥ 1 iterations of v_k += v_(k+1 mod LoopLive), in order, then their xor's lane 0. Every vector
/// is live across the whole loop body, and dies only where its next value is made.
[[nodiscard]] std::string loopModuleText()
{
    auto text = std::string { "(module (func (param i64 i32) (result i64)" };
    for (auto const index: std::views::iota(std::size_t { 0 }, LoopLive))
        text += std::format(" (local $v{} v128)", index);
    for (auto const index: std::views::iota(std::size_t { 0 }, LoopLive))
        text += std::format(
            " (local.set $v{} (i64x2.splat (i64.add (local.get 0) (i64.const {}))))", index, index);
    text += " (loop $body";
    for (auto const index: std::views::iota(std::size_t { 0 }, LoopLive))
        text += std::format(" (local.set $v{0} (i64x2.add (local.get $v{0}) (local.get $v{1})))",
                            index,
                            (index + 1) % LoopLive);
    text += " (br_if $body (local.tee 1 (i32.sub (local.get 1) (i32.const 1)))))";
    auto reduced = std::string { "(local.get $v0)" };
    for (auto const index: std::views::iota(std::size_t { 1 }, LoopLive))
        reduced = std::format("(v128.xor {} (local.get $v{}))", reduced, index);
    text += std::format(" (i64x2.extract_lane 0 {})))", reduced);
    return text;
}

/// What loopModuleText()'s function returns for @p x and @p n.
[[nodiscard]] uint64_t loopResultOf(uint64_t x, uint32_t n)
{
    auto lanes = std::array<uint64_t, LoopLive> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, LoopLive))
        lanes[index] = x + index;
    for ([[maybe_unused]] auto const iteration: std::views::iota(uint32_t { 0 }, n))
        for (auto const index: std::views::iota(std::size_t { 0 }, LoopLive))
            lanes[index] += lanes[(index + 1) % LoopLive];
    return std::ranges::fold_left(lanes, uint64_t { 0 }, [](uint64_t a, uint64_t b) { return a ^ b; });
}

/// A module of a host import, $host (i64 → i64), and two functions, each keeping CallLive vectors live at
/// once: $clobber (code index 0) makes them of its v128 parameter (w_k = p + splat(k)) and returns their xor;
/// $f (code index 1), (param $x i64) (result i64), makes v_k = splat($x + 7k + 1), keeps them across a call
/// of $clobber and one of the host, and returns lane 0 of the xor of them all and $clobber's result, plus the
/// host's result. Every vector of $f is live across both calls.
[[nodiscard]] std::string acrossCallsModuleText()
{
    auto text = std::string { R"((module (import "host" "add" (func $host (param i64) (result i64))))"
                              " (func $clobber (param v128) (result v128)" };
    for (auto const index: std::views::iota(std::size_t { 0 }, CallLive))
        text += std::format(" (local $w{} v128)", index);
    for (auto const index: std::views::iota(std::size_t { 0 }, CallLive))
        text +=
            std::format(" (local.set $w{0} (i64x2.add (local.get 0) (i64x2.splat (i64.const {0}))))", index);
    auto clobbered = std::string { "(local.get $w0)" };
    for (auto const index: std::views::iota(std::size_t { 1 }, CallLive))
        clobbered = std::format("(v128.xor {} (local.get $w{}))", clobbered, index);
    text += std::format(" {})", clobbered);
    text += " (func $f (param i64) (result i64) (local $r v128) (local $h i64)";
    for (auto const index: std::views::iota(std::size_t { 0 }, CallLive))
        text += std::format(" (local $v{} v128)", index);
    for (auto const index: std::views::iota(std::size_t { 0 }, CallLive))
        text += std::format(
            " (local.set $v{} (i64x2.splat (i64.add (local.get 0) (i64.const {}))))", index, (7 * index) + 1);
    text += " (local.set $r (call $clobber (local.get $v0)))";
    text += " (local.set $h (call $host (local.get 0)))";
    auto reduced = std::string { "(local.get $r)" };
    for (auto const index: std::views::iota(std::size_t { 0 }, CallLive))
        reduced = std::format("(v128.xor {} (local.get $v{}))", reduced, index);
    text += std::format(" (i64.add (i64x2.extract_lane 0 {}) (local.get $h))))", reduced);
    return text;
}

/// What acrossCallsModuleText()'s $f returns for @p x.
[[nodiscard]] uint64_t acrossCallsResultOf(uint64_t x)
{
    auto vectors = std::array<uint64_t, CallLive> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, CallLive))
        vectors[index] = x + (7 * index) + 1;
    auto clobbered = uint64_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, CallLive))
        clobbered ^= vectors[0] + index;
    auto const all = std::ranges::fold_left(vectors, clobbered, [](uint64_t a, uint64_t b) { return a ^ b; });
    return all + x + HostAddend;
}

/// The host function acrossCallsModuleText() imports, added to @p store: its argument plus HostAddend.
[[nodiscard]] isoline::runtime::ExternValue addingHost(isoline::runtime::Store& store)
{
    auto type = isoline::binary::FuncType {};
    type.params.assign(1, isoline::binary::I64);
    type.results.assign(1, isoline::binary::I64);
    auto const address = store.addHostFunction(
        type,
        isoline::runtime::makeHostFunction(
            [](isoline::runtime::HostContext& /*context*/,
               std::span<Value const> values,
               std::span<Value> out) noexcept -> std::expected<void, isoline::runtime::Abrupt> {
                out[0] = I64 { .bits = std::get<I64>(values[0]).bits + HostAddend };
                return {};
            }));
    REQUIRE(address.has_value());
    return isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func, .address = *address };
}

/// The bytes of the module @p wat spells.
[[nodiscard]] std::vector<std::byte> bytesOf(std::string_view wat)
{
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// The SimdTierTable row named @p name.
[[nodiscard]] SimdTierRow const& tierNamed(std::string_view name)
{
    auto const tier = std::ranges::find(SimdTierTable, name, &SimdTierRow::name);
    REQUIRE(tier != SimdTierTable.end());
    return *tier;
}

/// Whether @p tier's code may name xmm16 to xmm31: its features have UpperVectorFeatures.
[[nodiscard]] bool allocatesUpper(SimdTierRow const& tier) noexcept
{
    return tier.features.containsAll(x64::UpperVectorFeatures);
}

/// Function @p codeIndex of @p bytes, selected for @p features under @p abi and allocated (in place).
[[nodiscard]] std::unique_ptr<x64::testing::Selected> allocatedOf(std::vector<std::byte> const& bytes,
                                                                  uint32_t codeIndex,
                                                                  CpuFeatures features,
                                                                  OperatingSystemAbi abi)
{
    auto options = simdSelection(features);
    options.abi = abi;
    options.translation.mode = ExecutionMode::Production;
    options.translation.codeIndex = codeIndex;
    auto selected = selectOf(bytes, options);
    std::ignore = x64::testing::encodingOf(*selected);
    return selected;
}

/// The moves of @p function that take a vector out of or into its slot.
[[nodiscard]] std::size_t vectorSlotMovesOf(MachineFunction const& function)
{
    auto moves = std::size_t { 0 };
    for (auto const instruction: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        for (auto const& move: function.movesBefore(instruction))
            if (move.from.width == ValueWidth::Vector
                && (move.from.kind == LocationKind::Slot || move.to.kind == LocationKind::Slot))
                ++moves;
    return moves;
}

/// What the instructions of compiled code name of AVX-512's registers.
struct NamedRegisters
{
    std::size_t upperVectors = 0; ///< Operands naming one of xmm16 to xmm31.
    std::size_t opmasks = 0;      ///< Operands naming an opmask register, and write masks.
};

/// What every function of @p code names of AVX-512's registers, each decoded from its start until its end
/// or the first bytes that are no instruction (its constants).
[[nodiscard]] NamedRegisters namedRegistersOf(isoline::compiler::CompiledCode const& code)
{
    auto const bytes = std::span { reinterpret_cast<uint8_t const*>(code.code.data()), code.code.size() };
    auto named = NamedRegisters {};
    for (auto const [index, start]: core::views::enumerate(code.functionOffsets))
    {
        auto const next = static_cast<std::size_t>(index) + 1;
        auto const end =
            next < code.functionOffsets.size() ? std::size_t { code.functionOffsets[next] } : bytes.size();
        auto offset = std::size_t { start };
        while (offset < end)
        {
            auto const instruction = x64::decodeInstruction(bytes.subspan(offset));
            if (!instruction)
                break;
            auto const& row = x64::encodingRow(instruction->mnemonic);
            // holds_alternative and get, not get_if: GCC 14 at -O2 reads get_if of a span's element as a
            // possible null dereference (-Wnull-dereference).
            for (auto const& operand: instruction->explicitOperands())
                if (std::holds_alternative<isoline::compiler::machine::RegisterOperand>(operand))
                    if (auto const& name =
                            std::get<isoline::compiler::machine::RegisterOperand>(operand).name;
                        name.registerClass == RegisterClass::Float && name.number >= x64::RegistersPerFile)
                        ++named.upperVectors;
            named.opmasks += static_cast<std::size_t>(
                std::ranges::count(row.slots, x64::OperandKind::Opmask, &x64::OperandSlot::kind));
            if (instruction->evex.mask != x64::Opmask::K0)
                ++named.opmasks;
            offset += instruction->length;
        }
    }
    return named;
}

/// @p wat compiled for @p features under @p abi in Production mode.
[[nodiscard]] isoline::compiler::CompiledCode compiledAt(std::string_view wat,
                                                         CpuFeatures features,
                                                         OperatingSystemAbi abi)
{
    auto config = configFor(Architecture::X64, ExecutionMode::Production, features);
    config.target.abi = abi;
    auto const code = compileSimd(*moduleOf(wat), config);
    if (!code)
        UNSCOPED_INFO("refused: " << isoline::compiler::describe(code.error()));
    REQUIRE(code.has_value());
    return (*code)->compiled();
}

} // namespace

TEST_CASE("CallingConvention.highVectorsAreCallerSaved", "[simd]")
{
    // P5b D26: xmm16 to xmm31 are caller-saved under System V and Microsoft x64, as their ABIs have it, and
    // under WasmInternal, which preserves no vector; a poll's slow path saves them, so a loop keeps its
    // vectors in them across its polls.
    SECTION("no convention but a poll's preserves one")
    {
        auto const rows = std::to_array<isoline::compiler::machine::ConventionRow const*>({
            &x64::conventionRow(Convention::SystemV),
            &x64::conventionRow(Convention::Windows64),
            &x64::conventionRow(Convention::WasmInternal),
            &x64::WasmInternalContextReloadConvention,
        });
        for (auto const* row: rows)
        {
            INFO("convention " << static_cast<int>(row->convention));
            for (auto const reg: x64::UpperVectorRegisters)
            {
                INFO("xmm" << static_cast<int>(reg.number));
                CHECK_FALSE(row->calleeSaved.contains(reg));
                CHECK_FALSE(isoline::compiler::machine::calleeSavedFor(
                                *row, isoline::compiler::intermediate::Type::V128)
                                .contains(reg));
            }
        }
        for (auto const reg: x64::UpperVectorRegisters)
            CHECK(x64::conventionRow(Convention::Safepoint).calleeSaved.contains(reg));
    }
    SECTION("a vector in one of them, live across a Wasm and a host call, is spilled around them")
    {
        // $f at the AVX-512 full tier, under either host ABI: some of its vectors live in xmm16 to xmm31, and
        // leave them for their slots before the calls; the assignment checker, which clobbers every register
        // a call's convention does not preserve, finds each read of the value its definition made.
        auto const bytes = bytesOf(acrossCallsModuleText());
        auto const& tier = tierNamed("AVX-512 full");
        for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
        {
            INFO("abi " << static_cast<int>(abi));
            auto options = simdSelection(tier.features);
            options.abi = abi;
            options.translation.mode = ExecutionMode::Production;
            options.translation.codeIndex = 1;
            auto const before = selectOf(bytes, options);
            auto after = selectOf(bytes, options);
            auto& memory = after->translated->memory;
            auto const frameCost = after->translated->module->frameCost(1);
            auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
            auto const frame =
                isoline::compiler::registerallocation::LinearScanAllocator {
                    isoline::compiler::CompileLimits {}
                }.allocate(*after->function,
                           *after->target,
                           frameCost,
                           x64::testing::neverInterrupted,
                           *allocationArena);
            REQUIRE(frame.has_value());
            auto const checked = isoline::compiler::registerallocation::testing::checkAssignment(
                *before->function, *after->function, *after->target, *frame, frameCost, memory);
            CHECK(checked.has_value());
            CHECK(frame->calleeSaved.countIn(RegisterClass::Float) == 0);
            auto upperSpills = std::size_t { 0 };
            for (auto const instruction:
                 std::views::iota(uint32_t { 0 }, after->function->instructionCount()))
                for (auto const& move: after->function->movesBefore(instruction))
                    if (move.from.kind == LocationKind::Register
                        && x64::isUpperVector(move.from.physicalRegister())
                        && move.to.kind == LocationKind::Slot)
                        ++upperSpills;
            CHECK(upperSpills > 0);
        }
    }
    SECTION("and survives both calls, at every tier")
    {
        auto options = InstanceOptions {};
        options.imports = [](isoline::runtime::Store& store) {
            return std::vector { addingHost(store) };
        };
        atTiers(
            moduleOf(acrossCallsModuleText()),
            BothModes,
            [](TierRun const& run) {
                auto const arguments = std::to_array<Value>({ I64 { .bits = CallArgument } });
                auto const results = run.instance.call(1, arguments);
                REQUIRE(results.has_value());
                REQUIRE(results->size() == 1);
                CHECK(std::get<I64>(results->front()).bits == acrossCallsResultOf(CallArgument));
            },
            options);
    }
}

TEST_CASE("X86_64Simd.thirtyTwoLiveVectorsDoNotSpill", "[simd]")
{
    // P5b D26: 30 vectors live across a loop body spill where sixteen registers hold them (the AVX2 tier) and
    // do not where 32 do (AVX-512 full); and the loop computes the same at every tier.
    auto const bytes = bytesOf(loopModuleText());
    for (auto const& tier: SimdTierTable)
    {
        INFO("tier " << tier.name);
        auto const selected = allocatedOf(bytes, 0, tier.features, OperatingSystemAbi::SystemV);
        auto const moves = vectorSlotMovesOf(*selected->function);
        if (allocatesUpper(tier))
            CHECK(moves == 0);
        else
            CHECK(moves > 0);
    }
    atTiers(moduleOf(loopModuleText()), BothModes, [](TierRun const& run) {
        auto const arguments =
            std::to_array<Value>({ I64 { .bits = LoopArgument }, I32 { .bits = LoopIterations } });
        auto const results = run.instance.call(0, arguments);
        REQUIRE(results.has_value());
        REQUIRE(results->size() == 1);
        CHECK(std::get<I64>(results->front()).bits == loopResultOf(LoopArgument, LoopIterations));
    });
}

TEST_CASE("X86_64Simd.noHighRegistersBelowAvx512")
{
    // D27's scan: the code of a tier without UpperVectorFeatures names none of xmm16 to xmm31, and the code
    // of a tier without AVX-512 F no opmask register either; the AVX-512 tiers' code of the same functions,
    // which keep more vectors live than sixteen registers hold, does name xmm16 to xmm31. The target's Float
    // file follows the features.
    for (auto const& tier: SimdTierTable)
    {
        INFO("tier " << tier.name);
        auto const target = x64::X64Target::create(
            isoline::compiler::machine::TargetDescription { .architecture = Architecture::X64,
                                                            .abi = OperatingSystemAbi::SystemV,
                                                            .features = tier.features });
        REQUIRE(target.has_value());
        CHECK(target->allocatable(RegisterClass::Float).size()
              == (allocatesUpper(tier) ? x64::EvexVectorRegisters : x64::RegistersPerFile));
        auto upper = std::size_t { 0 };
        for (auto const& wat: { loopModuleText(), acrossCallsModuleText() })
        {
            auto const named = namedRegistersOf(compiledAt(wat, tier.features, OperatingSystemAbi::SystemV));
            upper += named.upperVectors;
            if (!tier.features.contains(CpuFeature::Avx512F))
                CHECK(named.opmasks == 0);
        }
        if (allocatesUpper(tier))
            CHECK(upper > 0);
        else
            CHECK(upper == 0);
    }
}

TEST_CASE("X86_64Simd.noHighRegistersWithoutBwAndDq")
{
    // D26 as amended (Task 23d): F and VL alone are not enough. A value in xmm16 to xmm31 makes the encoder
    // take the EVEX form of every VEX row that reads it, and those forms need BW (vpaddb) or DQ (vxorps); a
    // CPU of F and VL without either (a masked probe) gets sixteen Float registers, and code naming none past
    // xmm15, though its XMM instructions are encoded as AVX-512's (VectorEncoding::Evex).
    auto const& avx512 = tierNamed("AVX-512");
    for (auto const lacking: { CpuFeature::Avx512Bw, CpuFeature::Avx512Dq })
    {
        auto const features = avx512.features.without(CpuFeatures {}.with(lacking));
        INFO("without feature " << static_cast<int>(lacking));
        REQUIRE(features.containsAll(CpuFeatures {}.with(CpuFeature::Avx512F).with(CpuFeature::Avx512Vl)));
        CHECK(x64::vectorEncodingFor(features) == x64::VectorEncoding::Evex);
        CHECK(x64::allocatableFloat(features).size() == x64::RegistersPerFile);
        auto const target = x64::X64Target::create(isoline::compiler::machine::TargetDescription {
            .architecture = Architecture::X64, .abi = OperatingSystemAbi::SystemV, .features = features });
        REQUIRE(target.has_value());
        CHECK(target->allocatable(RegisterClass::Float).size() == x64::RegistersPerFile);
        for (auto const& wat: { loopModuleText(), acrossCallsModuleText() })
            CHECK(namedRegistersOf(compiledAt(wat, features, OperatingSystemAbi::SystemV)).upperVectors == 0);
    }
    // With both, the AVX-512 tier's set, they are allocated.
    CHECK(x64::allocatableFloat(avx512.features).size() == x64::EvexVectorRegisters);
    CHECK(avx512.features.containsAll(x64::UpperVectorFeatures));
}

TEST_CASE("X86_64Simd.rowsWithoutAnEvexFormKeepTheirOperandsLow")
{
    // D26's Low16, a table scan of every encoding row in code that allocates xmm16 to xmm31 (the AVX-512 full
    // tier): each free XMM operand may take them exactly where the form the Assembler emits it as (a legacy
    // form's same-shape VEX form, D10; any other row itself) has an EVEX form. So every NoEvex row's XMM
    // operands are Low16 (vptest, vpblendvb, the movemasks, the AVX-VNNI VEX forms), and a legacy move is
    // not. An EVEX column needs no feature past UpperVectorFeatures but GFNI's, which the VEX form's own
    // selection requires: so "an EVEX form" is "one this target runs", and no feature check is needed beside
    // it.
    auto const target = x64::X64Target::create(
        isoline::compiler::machine::TargetDescription { .architecture = Architecture::X64,
                                                        .abi = OperatingSystemAbi::SystemV,
                                                        .features = tierNamed("AVX-512 full").features });
    REQUIRE(target.has_value());
    auto noEvexRows = std::size_t { 0 };
    for (auto const& row: x64::EncodingTable)
    {
        INFO(row.name);
        auto const encoded = x64::sameShapeVexFormOf(row.mnemonic).value_or(row.mnemonic);
        auto const expected = x64::hasEvexForm(x64::encodingRow(encoded))
                                  ? isoline::compiler::machine::RegisterSubset::All
                                  : isoline::compiler::machine::RegisterSubset::Low16;
        auto vectors = std::size_t { 0 };
        for (auto const& constraint: target->constraints(x64::opcodeOf(row.mnemonic)))
            if (constraint.registerClass == RegisterClass::Float && !constraint.fixed
                && constraint.role != isoline::compiler::machine::OperandRole::Clobber)
            {
                CHECK(constraint.subset == expected);
                ++vectors;
            }
        if (row.evex.form == x64::EvexForm::None && vectors != 0)
        {
            CHECK(expected == isoline::compiler::machine::RegisterSubset::Low16);
            ++noEvexRows;
        }
    }
    CHECK(noEvexRows > 0);
    auto const subsetOf = [&](x64::Mnemonic mnemonic) {
        return target->constraints(x64::opcodeOf(mnemonic))[0].subset;
    };
    CHECK(subsetOf(x64::Mnemonic::VptestRR) == isoline::compiler::machine::RegisterSubset::Low16);
    CHECK(subsetOf(x64::Mnemonic::AddsdRR) == isoline::compiler::machine::RegisterSubset::Low16);
    CHECK(subsetOf(x64::Mnemonic::MovapsRR) == isoline::compiler::machine::RegisterSubset::All);
    CHECK(subsetOf(x64::Mnemonic::VpadddRRR) == isoline::compiler::machine::RegisterSubset::All);
}

TEST_CASE("Unwind.windowsRecordsNoHighVectorSave")
{
    // P5b D26: no prologue saves one of xmm16 to xmm31 (Windows' UNWIND_INFO cannot name one: its register
    // field is four bits), as no convention preserves one. Code at the AVX-512 full tier under Microsoft x64
    // that keeps vectors in them records the saves of xmm6 to xmm15 alone: the trampoline's, and each typed
    // entry's, whose frame is the trampoline's.
    auto const& tier = tierNamed("AVX-512 full");
    auto const& windows = x64::conventionRow(Convention::Windows64);
    for (auto const& wat: { loopModuleText(), acrossCallsModuleText() })
    {
        auto const code = compiledAt(wat, tier.features, OperatingSystemAbi::Windows);
        CHECK(namedRegistersOf(code).upperVectors > 0);
        auto saves = std::vector<uint32_t> {};
        for (auto const& record: code.unwindRecords)
            if (record.operation == isoline::compiler::UnwindOperation::SaveXmm128)
                saves.push_back(record.registerNumber);
        auto const preserved = windows.calleeSaved.countIn(RegisterClass::Float);
        CHECK(saves.size() == preserved * code.callTargets.size());
        for (auto const number: saves)
        {
            INFO("xmm" << number);
            CHECK(number < x64::RegistersPerFile);
            CHECK(windows.calleeSaved.contains(PhysicalRegister { .registerClass = RegisterClass::Float,
                                                                  .number = static_cast<uint8_t>(number) }));
        }
    }
}
