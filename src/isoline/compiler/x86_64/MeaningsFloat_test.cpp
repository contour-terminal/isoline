// SPDX-License-Identifier: Apache-2.0
// The x86-64 float instruction meanings (Meanings.def, #538) held to the CPU: each register form encoded by
// the encoder, run by machine/testing/ExecuteOne.hpp on 1024 inputs drawn from the float edge sets (±0, ±inf,
// quiet and signalling NaNs, subnormals, the truncation bounds) and the integer one, and what it writes, the
// flags it states (ucomis's CF, ZF, PF, SF and OF) and the registers it does not write compared with what its
// meaning evaluates to (its kernels by numerics), under its NanRule. A form whose CPU feature the host lacks
// is skipped; a memory form (RM) has no sample. Run where the host runs x86-64 code (Rosetta 2 included);
// elsewhere skipped.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/HostArchitecture.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/testing/ExecuteOne.hpp>
#include <isoline/compiler/machine/testing/FloatMeaning.hpp>
#include <isoline/compiler/machine/testing/KernelEvaluation.hpp>
#include <isoline/compiler/machine/testing/NanAgreement.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/testing/Meanings.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::CodeBuffer;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::Immediate;
using isoline::compiler::machine::MachineOperand;
using isoline::compiler::machine::NanRule;
using isoline::compiler::machine::RegisterName;
using isoline::compiler::machine::RegisterOperand;
using isoline::compiler::machine::testing::agreesUnderNanRule;
using isoline::compiler::machine::testing::evaluateWithKernels;
using isoline::compiler::machine::testing::executeOne;
using isoline::compiler::machine::testing::MachineState;
using isoline::compiler::x86_64::EncodeLabels;
using isoline::compiler::x86_64::Flag;
using isoline::compiler::x86_64::flagVariableOf;
using isoline::compiler::x86_64::Gpr;
using isoline::compiler::x86_64::meaningOf;
using isoline::compiler::x86_64::Mnemonic;
using isoline::compiler::x86_64::OperandKind;
using isoline::compiler::x86_64::Xmm;

namespace
{

/// The float register forms the float rows and sequences emit, each held to the CPU.
constexpr auto FloatForms =
    std::to_array<Mnemonic>({ Mnemonic::AddssRR,         Mnemonic::VaddssRRR,      Mnemonic::SubssRR,
                              Mnemonic::VsubssRRR,       Mnemonic::MulssRR,        Mnemonic::VmulssRRR,
                              Mnemonic::DivssRR,         Mnemonic::VdivssRRR,      Mnemonic::MinssRR,
                              Mnemonic::MaxssRR,         Mnemonic::SqrtssRR,       Mnemonic::RoundssRRI,
                              Mnemonic::UcomissRR,       Mnemonic::Cvtsi2ss32,     Mnemonic::Cvttss2si32,
                              Mnemonic::Cvtsi2ss64,      Mnemonic::Cvttss2si64,    Mnemonic::AddsdRR,
                              Mnemonic::VaddsdRRR,       Mnemonic::SubsdRR,        Mnemonic::VsubsdRRR,
                              Mnemonic::MulsdRR,         Mnemonic::VmulsdRRR,      Mnemonic::DivsdRR,
                              Mnemonic::VdivsdRRR,       Mnemonic::MinsdRR,        Mnemonic::MaxsdRR,
                              Mnemonic::SqrtsdRR,        Mnemonic::RoundsdRRI,     Mnemonic::UcomisdRR,
                              Mnemonic::Cvtsi2sd32,      Mnemonic::Cvttsd2si32,    Mnemonic::Cvtsi2sd64,
                              Mnemonic::Cvttsd2si64,     Mnemonic::Cvtss2sd,       Mnemonic::Cvtsd2ss,
                              Mnemonic::MovdXR,          Mnemonic::MovqXR,         Mnemonic::MovdRX,
                              Mnemonic::MovqRX,          Mnemonic::MovapsRR,       Mnemonic::AndpsRR,
                              Mnemonic::OrpsRR,          Mnemonic::XorpsRR,        Mnemonic::AndnpsRR,
                              Mnemonic::VandpsRRR,       Mnemonic::VorpsRRR,       Mnemonic::VxorpsRRR,
                              Mnemonic::VandnpsRRR,      Mnemonic::AddpsRR,        Mnemonic::SubpsRR,
                              Mnemonic::MulpsRR,         Mnemonic::DivpsRR,        Mnemonic::MinpsRR,
                              Mnemonic::MaxpsRR,         Mnemonic::SqrtpsRR,       Mnemonic::RoundpsRRI,
                              Mnemonic::CmppsRRI,        Mnemonic::VaddpsRRR,      Mnemonic::VsubpsRRR,
                              Mnemonic::VmulpsRRR,       Mnemonic::VdivpsRRR,      Mnemonic::VminpsRRR,
                              Mnemonic::VmaxpsRRR,       Mnemonic::VsqrtpsRR,      Mnemonic::VroundpsRRI,
                              Mnemonic::VcmppsRRRI,      Mnemonic::AddpdRR,        Mnemonic::SubpdRR,
                              Mnemonic::MulpdRR,         Mnemonic::DivpdRR,        Mnemonic::MinpdRR,
                              Mnemonic::MaxpdRR,         Mnemonic::SqrtpdRR,       Mnemonic::RoundpdRRI,
                              Mnemonic::CmppdRRI,        Mnemonic::VaddpdRRR,      Mnemonic::VsubpdRRR,
                              Mnemonic::VmulpdRRR,       Mnemonic::VdivpdRRR,      Mnemonic::VminpdRRR,
                              Mnemonic::VmaxpdRRR,       Mnemonic::VsqrtpdRR,      Mnemonic::VroundpdRRI,
                              Mnemonic::VcmppdRRRI,      Mnemonic::Cvtdq2psRR,     Mnemonic::Cvtdq2pdRR,
                              Mnemonic::Cvtps2pdRR,      Mnemonic::Cvtpd2psRR,     Mnemonic::Cvttps2dqRR,
                              Mnemonic::Cvttpd2dqRR,     Mnemonic::Vcvtdq2psRR,    Mnemonic::Vcvtdq2pdRR,
                              Mnemonic::Vcvtps2pdRR,     Mnemonic::Vcvtpd2psRR,    Mnemonic::Vcvttps2dqRR,
                              Mnemonic::Vcvttpd2dqRR,    Mnemonic::ShufpsRRI,      Mnemonic::VshufpsRRRI,
                              Mnemonic::UnpcklpsRR,      Mnemonic::VunpcklpsRRR,   Mnemonic::Vfmadd213psRRR,
                              Mnemonic::Vfnmadd213psRRR, Mnemonic::Vfmadd213pdRRR, Mnemonic::Vfnmadd213pdRRR,
                              Mnemonic::Vcvtudq2psRR,    Mnemonic::Vcvtudq2pdRR,   Mnemonic::Vcvttps2udqRR,
                              Mnemonic::Vcvttpd2udqRR });

/// RFLAGS' bit of each Flag, in Flag order.
constexpr auto FlagBits = std::to_array<unsigned>({ 0, 6, 7, 11, 2 });

/// A deterministic sequence of 64-bit values (SplitMix64).
uint64_t splitMix(uint64_t& state)
{
    state += 0x9E37'79B9'7F4A'7C15;
    auto mixed = state;
    mixed = (mixed ^ (mixed >> 30U)) * 0xBF58'476D'1CE4'E5B9;
    mixed = (mixed ^ (mixed >> 27U)) * 0x94D0'49BB'1331'11EB;
    return mixed ^ (mixed >> 31U);
}

/// The f32 edge set: ±0, ±inf, NaNs, subnormals, small values and halves, the extremes, the truncation
/// bounds.
constexpr auto F32Edges = std::to_array<uint64_t>({
    0x0000'0000, 0x8000'0000, 0x7F80'0000, 0xFF80'0000, 0x7FC0'0000, 0xFFC0'0000, 0x7FC0'0001, 0x7F80'0001,
    0xFFA0'0000, 0x0000'0001, 0x8000'0001, 0x007F'FFFF, 0x0080'0000, 0x3F80'0000, 0xBF80'0000, 0x3F00'0000,
    0xBF00'0000, 0x3FC0'0000, 0x4020'0000, 0xC020'0000, 0x7F7F'FFFF, 0xFF7F'FFFF, 0x4F00'0000, 0x4EFF'FFFF,
    0xCF00'0000, 0xCF00'0001, 0x4F80'0000, 0x5F00'0000, 0xDF00'0001, 0x5F80'0000, 0xBF7F'FFFF, 0x4B80'0001,
});

/// The f64 edge set, as F32Edges.
constexpr auto F64Edges = std::to_array<uint64_t>({
    0x0000'0000'0000'0000, 0x8000'0000'0000'0000, 0x7FF0'0000'0000'0000, 0xFFF0'0000'0000'0000,
    0x7FF8'0000'0000'0000, 0xFFF8'0000'0000'0000, 0x7FF8'0000'0000'0001, 0x7FF0'0000'0000'0001,
    0x0000'0000'0000'0001, 0x8000'0000'0000'0001, 0x000F'FFFF'FFFF'FFFF, 0x3FF0'0000'0000'0000,
    0xBFF0'0000'0000'0000, 0x3FE0'0000'0000'0000, 0xBFE0'0000'0000'0000, 0x4004'0000'0000'0000,
    0x7FEF'FFFF'FFFF'FFFF, 0xFFEF'FFFF'FFFF'FFFF, 0x41E0'0000'0000'0000, 0xC1E0'0000'0020'0000,
    0x41DF'FFFF'FFFF'FFFF, 0x41F0'0000'0000'0000, 0x43E0'0000'0000'0000, 0xC3E0'0000'0000'0001,
    0x43F0'0000'0000'0000, 0xBFEF'FFFF'FFFF'FFFF, 0x4330'0000'0000'0001, 0x47EF'FFFF'E000'0000,
    0x47EF'FFFF'F000'0000, 0x36A0'0000'0000'0000, 0x3810'0000'0000'0000, 0xC1E0'0000'0000'0000,
});

/// The integer edge set of a conversion's source.
constexpr auto IntegerEdges = std::to_array<uint64_t>({
    0,
    1,
    ~uint64_t { 0 },
    0x7FFF'FFFF,
    0x8000'0000,
    0xFFFF'FFFF,
    0x0100'0001,
    0xFFFF'FFFF'8000'0000,
    0x8000'0000'0000'0000,
    0x7FFF'FFFF'FFFF'FFFF,
    0x0020'0000'0000'0001,
    0x8000'0000'0000'0401,
});

/// What a form's XMM sources hold.
enum class Holds : uint8_t
{
    Singles,      ///< f32 lanes.
    Doubles,      ///< f64 lanes.
    Single,       ///< One f32 in the low bits, junk above.
    Double,       ///< One f64 in the low bits, junk above.
    IntegerLanes, ///< i32 lanes.
};

/// What @p name's XMM sources hold, by its spelling: a conversion's by its source (cvtss2sd an f32, cvtdq2ps
/// integer lanes), every other form's by its suffix.
Holds holdsOf(std::string_view name)
{
    auto const has = [&](std::string_view text) {
        return name.contains(text);
    };
    if (has("dq2p") || has("udq2"))
        return Holds::IntegerLanes;
    if (has("ss2") || has("tss") || name.starts_with("MovdRX") || has("si2ss"))
        return Holds::Single;
    if (has("sd2") || has("tsd") || name.starts_with("MovqRX") || has("si2sd"))
        return Holds::Double;
    if (has("ps2") || has("tps"))
        return Holds::Singles;
    if (has("pd2") || has("tpd"))
        return Holds::Doubles;
    if (has("ss"))
        return Holds::Single;
    if (has("sd"))
        return Holds::Double;
    if (has("pd"))
        return Holds::Doubles;
    return Holds::Singles;
}

/// The CPU features @p name needs, by its spelling.
std::vector<CpuFeature> featuresOf(std::string_view name)
{
    if (name.contains("fmadd") || name.contains("fnmadd"))
        return { CpuFeature::Avx, CpuFeature::Fma };
    if (name.contains("udq"))
        return { CpuFeature::Avx512F, CpuFeature::Avx512Vl };
    if (name.starts_with('V'))
        return { CpuFeature::Avx };
    if (name.contains("ound"))
        return { CpuFeature::Sse41 };
    return {};
}

/// An XMM register's value holding @p holds.
std::array<uint64_t, 2> vectorOf(Holds holds, uint64_t& state)
{
    auto const single = [&] {
        return F32Edges[splitMix(state) % F32Edges.size()];
    };
    auto const single2 = [&] {
        return single() | (single() << 32U);
    };
    auto const dbl = [&] {
        return F64Edges[splitMix(state) % F64Edges.size()];
    };
    auto const integer = [&] {
        auto const value = IntegerEdges[splitMix(state) % IntegerEdges.size()];
        return (value & 0xFFFF'FFFFU) | (IntegerEdges[splitMix(state) % IntegerEdges.size()] << 32U);
    };
    switch (holds)
    {
        case Holds::Singles: return { single2(), single2() };
        case Holds::Doubles: return { dbl(), dbl() };
        case Holds::Single: return { (splitMix(state) & 0xFFFF'FFFF'0000'0000U) | single(), splitMix(state) };
        case Holds::Double: return { dbl(), splitMix(state) };
        case Holds::IntegerLanes: return { integer(), integer() };
    }
    return {};
}

/// An immediate for a slot of @p kind.
uint64_t immediateOf(OperandKind kind, uint64_t random)
{
    switch (kind)
    {
        case OperandKind::Rounding: return std::array<uint64_t, 8> { 0, 1, 2, 3, 8, 9, 10, 11 }[random % 8U];
        case OperandKind::Predicate: return random % 8U;
        case OperandKind::VexPredicate: return random % 32U;
        default: return random % 256U;
    }
}

/// The bytes of @p mnemonic over @p operands.
std::vector<uint8_t> bytesOf(Mnemonic mnemonic, std::span<MachineOperand const> operands)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = CodeBuffer { memory };
    REQUIRE(isoline::compiler::x86_64::encode(mnemonic, operands, EncodeLabels {}, buffer).has_value());
    return { buffer.bytes().begin(), buffer.bytes().end() };
}

/// A form's operands for one sample, its meaning's variables of them, and its destination.
struct SampledOperands
{
    std::vector<MachineOperand> operands;
    std::array<BitVector, 32> variables {};
    std::optional<std::size_t> vectorDestination;  ///< The XMM register it writes: its index of xmm0 … xmm3.
    std::optional<std::size_t> generalDestination; ///< The General register it writes: of rax, rcx, rdx, rbx.
};

/// Draws the explicit operands of @p mnemonic into @p input: an XMM slot the next of xmm0 … xmm3, holding
/// what the form reads; a General one the next of rax, rdx and rbx; an immediate one a value of its kind.
SampledOperands sampleOperands(Mnemonic mnemonic, MachineState& input, uint64_t& state)
{
    constexpr auto Generals = std::array { Gpr::Rax, Gpr::Rdx, Gpr::Rbx };
    constexpr auto GeneralPlaces = std::array<std::size_t, 3> { 0, 2, 3 };
    constexpr auto Vectors = std::array { Xmm::Xmm0, Xmm::Xmm1, Xmm::Xmm2, Xmm::Xmm3 };
    auto const& row = isoline::compiler::x86_64::encodingRow(mnemonic);
    auto const holds = holdsOf(row.name);
    auto sampled = SampledOperands {};
    for (auto const [index, flag]: core::views::enumerate(FlagBits))
        sampled.variables[flagVariableOf(static_cast<Flag>(index))] =
            BitVector { .low = (input.flags >> flag) & 1U, .width = 1 };
    auto nextGeneral = std::size_t { 0 };
    auto nextVector = std::size_t { 0 };
    for (auto const [position, slot]: core::views::enumerate(row.slots))
    {
        if (slot.placement != isoline::compiler::x86_64::Placement::Explicit)
            continue;
        auto const index = static_cast<std::size_t>(position);
        auto const written = slot.role != isoline::compiler::machine::OperandRole::Use;
        if (slot.kind == OperandKind::Vector)
        {
            input.vectors[nextVector] = vectorOf(holds, state);
            sampled.variables[index] = BitVector { .low = input.vectors[nextVector][0],
                                                   .high = input.vectors[nextVector][1],
                                                   .width = 128 };
            if (written && !sampled.vectorDestination && !sampled.generalDestination)
                sampled.vectorDestination = nextVector;
            sampled.operands.emplace_back(
                RegisterOperand { .name = RegisterName::of(physical(Vectors[nextVector])) });
            ++nextVector;
            continue;
        }
        if (slot.kind == OperandKind::General32 || slot.kind == OperandKind::General64)
        {
            auto const place = GeneralPlaces[nextGeneral];
            sampled.variables[index] = BitVector { .low = input.registers[place], .width = 64 };
            if (written && !sampled.vectorDestination && !sampled.generalDestination)
                sampled.generalDestination = place;
            sampled.operands.emplace_back(
                RegisterOperand { .name = RegisterName::of(physical(Generals[nextGeneral])) });
            ++nextGeneral;
            continue;
        }
        auto const value = immediateOf(slot.kind, splitMix(state));
        sampled.variables[index] = BitVector { .low = value, .width = 64 };
        sampled.operands.emplace_back(Immediate { .value = static_cast<int64_t>(value) });
    }
    return sampled;
}

/// Whether the host has every feature of @p features.
bool hostHas(std::span<CpuFeature const> features)
{
    auto const host = isoline::execution::UncappedHostCpuFeatureProbe {}.features();
    return std::ranges::all_of(features, [&](CpuFeature feature) { return host.contains(feature); });
}

/// What the CPU gives of @p mnemonic on @p input, and what its meaning says, for one sample.
struct Run
{
    MachineState input;
    MachineState output;
    MachineState expected;
    uint64_t comparedFlags = 0;
    std::optional<std::size_t> vectorDestination; ///< The XMM register the form writes, if any.
};

/// Runs @p mnemonic on a sample drawn by @p state, and evaluates its meaning on the same.
Run runOnce(Mnemonic mnemonic, isoline::compiler::x86_64::InstructionMeaning const& meaning, uint64_t& state)
{
    auto run = Run {};
    for (auto& reg: run.input.registers)
        reg = IntegerEdges[splitMix(state) % IntegerEdges.size()];
    run.input.flags = splitMix(state) & isoline::compiler::machine::testing::X64ArithmeticFlags;
    auto const sampled = sampleOperands(mnemonic, run.input, state);
    auto const output = executeOne(Architecture::X64, bytesOf(mnemonic, sampled.operands), run.input);
    REQUIRE(output.has_value());
    run.output = *output;
    run.expected = run.input;
    if (meaning.result)
    {
        REQUIRE((sampled.vectorDestination.has_value() || sampled.generalDestination.has_value()));
        auto const value = evaluateWithKernels(meaning.nodes, *meaning.result, sampled.variables);
        if (sampled.vectorDestination)
            run.expected.vectors[*sampled.vectorDestination] = { value.low, value.high };
        else
            run.expected.registers[*sampled.generalDestination] = value.low;
        run.vectorDestination = sampled.vectorDestination;
    }
    auto const writesFlags =
        std::ranges::any_of(meaning.flags, [](auto const& node) { return node.has_value(); });
    run.comparedFlags =
        writesFlags ? uint64_t { 0 } : isoline::compiler::machine::testing::X64ArithmeticFlags;
    for (auto const [index, node]: core::views::enumerate(meaning.flags))
    {
        if (!node)
            continue;
        auto const bit = FlagBits[static_cast<std::size_t>(index)];
        run.comparedFlags |= uint64_t { 1 } << bit;
        run.expected.flags = (run.expected.flags & ~(uint64_t { 1 } << bit))
                             | (evaluateWithKernels(meaning.nodes, *node, sampled.variables).low << bit);
    }
    return run;
}

} // namespace

TEST_CASE("X86_64Meanings.floatAgreeWithTheCpu")
{
    if (isoline::HostArchitecture != Architecture::X64)
        SKIP("the code is x86-64's");
    auto state = uint64_t { 538 };
    auto skipped = 0U;
    for (auto const mnemonic: FloatForms)
    {
        auto const meaning = meaningOf(mnemonic);
        auto const name = isoline::compiler::x86_64::encodingRow(mnemonic).name;
        CAPTURE(name);
        REQUIRE(meaning.has_value());
        if (!hostHas(featuresOf(name)))
        {
            ++skipped;
            continue;
        }
        auto failures = 0U;
        for ([[maybe_unused]] auto const sample: std::views::iota(0U, 1024U))
        {
            auto const run = runOnce(mnemonic, *meaning, state);
            auto vectorsAgree = true;
            for (auto const index: std::views::iota(std::size_t { 0 }, run.output.vectors.size()))
                vectorsAgree =
                    vectorsAgree
                    && agreesUnderNanRule(run.output.vectors[index],
                                          run.expected.vectors[index],
                                          run.vectorDestination == index ? meaning->nanRule : NanRule::Exact,
                                          meaning->nanLaneBits,
                                          meaning->nanLanes);
            auto const agreed =
                vectorsAgree && run.output.registers == run.expected.registers
                && (run.output.flags & run.comparedFlags) == (run.expected.flags & run.comparedFlags);
            if (!agreed && failures++ < 3)
            {
                CAPTURE(run.input.vectors,
                        run.output.vectors,
                        run.expected.vectors,
                        run.input.registers,
                        run.output.registers,
                        run.expected.registers,
                        run.input.flags,
                        run.output.flags,
                        run.expected.flags);
                CHECK(false);
            }
        }
        CHECK(failures == 0);
    }
    if (skipped != 0)
        WARN(skipped << " float forms need a CPU feature this host lacks");
}

TEST_CASE("X86_64Meanings.scalarFloatUpperLanesAgreeWithTheCpu")
{
    // A scalar float form writes its low float and keeps the upper bits of operand 0 in the legacy encoding
    // (addss xmm0, xmm1: xmm0's), of operand 1 under VEX (vaddss xmm0, xmm1, xmm2: xmm1's). Each meaning says
    // which (withUpperOf()), and the CPU agrees.
    if (isoline::HostArchitecture != Architecture::X64)
        SKIP("the code is x86-64's");
    auto state = uint64_t { 386 };
    auto checked = 0U;
    for (auto const mnemonic: FloatForms)
    {
        auto const name = isoline::compiler::x86_64::encodingRow(mnemonic).name;
        auto const holds = holdsOf(name);
        auto const scalarResult = (holds == Holds::Single || holds == Holds::Double)
                                  && !name.starts_with("Mov") && !name.starts_with("Cvtt")
                                  && !name.starts_with("Ucomi");
        if (!scalarResult || !hostHas(featuresOf(name)))
            continue;
        CAPTURE(name);
        ++checked;
        auto const meaning = *meaningOf(mnemonic);
        // The register the upper bits come from: xmm0 (operand 0) legacy, xmm1 (operand 1) under VEX.
        auto const upperFrom = name.starts_with('V') ? std::size_t { 1 } : std::size_t { 0 };
        for ([[maybe_unused]] auto const sample: std::views::iota(0U, 64U))
        {
            auto const run = runOnce(mnemonic, meaning, state);
            // The destination's float: cvtsd2ss's an f32, cvtss2sd's an f64, every other form's its sources'.
            auto const writesDouble =
                !name.contains("2ss") && (holds == Holds::Double || name.contains("2sd"));
            auto const lowBits = writesDouble ? 64U : 32U;
            auto const keptMask = ~uint64_t { 0 } << (lowBits % 64U);
            auto const lowWordKept = lowBits == 64 ? uint64_t { 0 } : keptMask;
            CHECK((run.output.vectors[0][0] & lowWordKept)
                  == (run.input.vectors[upperFrom][0] & lowWordKept));
            CHECK(run.output.vectors[0][1] == run.input.vectors[upperFrom][1]);
            CHECK(run.expected.vectors[0][1] == run.output.vectors[0][1]);
        }
    }
    CHECK(checked > 0);
}

TEST_CASE("X86_64Meanings.scalarFloatNanIsAnyNanInTheLowLaneAlone")
{
    // A scalar form's NaN may be any NaN in the float it computes, never in the upper lanes it copies: a NaN
    // there is operand 0's (or under VEX operand 1's), and the CPU keeps it bit for bit. Checked on any host.
    auto checked = 0U;
    for (auto const mnemonic: FloatForms)
    {
        auto const name = isoline::compiler::x86_64::encodingRow(mnemonic).name;
        auto const holds = holdsOf(name);
        auto const meaning = *meaningOf(mnemonic);
        if ((holds != Holds::Single && holds != Holds::Double) || meaning.nanRule != NanRule::AnyNan)
            continue;
        CAPTURE(name);
        CHECK(meaning.nanLanes == 1);
        ++checked;
    }
    CHECK(checked > 0);
    // addss's result: a NaN in its low float, and in its lane 1 operand 0's NaN, which it copied.
    auto const addss = *meaningOf(Mnemonic::AddssRR);
    auto const expected = std::array<uint64_t, 2> { 0x7FC0'0001'7FC0'0000, 0 };
    auto const otherLowNan = std::array<uint64_t, 2> { 0x7FC0'0001'FFC0'0000, 0 };
    auto const otherUpperNan = std::array<uint64_t, 2> { 0x7FC0'0002'7FC0'0000, 0 };
    CHECK(agreesUnderNanRule(otherLowNan, expected, addss.nanRule, addss.nanLaneBits, addss.nanLanes));
    CHECK_FALSE(
        agreesUnderNanRule(otherUpperNan, expected, addss.nanRule, addss.nanLaneBits, addss.nanLanes));
    // A packed form computes every lane: a NaN in any of them may be any NaN.
    auto const addps = *meaningOf(Mnemonic::AddpsRR);
    CHECK(addps.nanLanes == 4);
    CHECK(agreesUnderNanRule(otherUpperNan, expected, addps.nanRule, addps.nanLaneBits, addps.nanLanes));
}

TEST_CASE("X86_64Meanings.roundingByMxcsrIsNearest")
{
    // roundss's immediate bit 2 takes MXCSR.RC's mode in place of its low two bits: Isoline pins MXCSR's
    // rounding control to round-to-nearest-even (runtime/FloatControlX86_64.cpp), so imm 5 (floor's bits, bit
    // 2 set) rounds to nearest, and imm 1 is floor. Checked on any host.
    auto const meaning = *meaningOf(Mnemonic::RoundssRRI);
    auto const roundedOf = [&](uint64_t immediate) {
        auto variables = std::array<BitVector, 32> {};
        variables[0] = BitVector { .width = 128 };
        variables[1] = BitVector { .low = 0x3FC0'0000, .width = 128 }; // 1.5f
        variables[2] = BitVector { .low = immediate, .width = 64 };
        return evaluateWithKernels(meaning.nodes, *meaning.result, variables).low & 0xFFFF'FFFFU;
    };
    CHECK(roundedOf(1) == 0x3F80'0000);   // floor: 1.0f
    CHECK(roundedOf(5) == 0x4000'0000);   // MXCSR's nearest: 2.0f
    CHECK(roundedOf(0xD) == 0x4000'0000); // the same, the precision exception suppressed
    CHECK(roundedOf(0xA) == 0x4000'0000); // ceil, bit 3 set: 2.0f
}
