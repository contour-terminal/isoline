// SPDX-License-Identifier: Apache-2.0
// The arm64 float instruction meanings (Meanings.def, #538) held to the CPU: each form encoded by the
// encoder, run by machine/testing/ExecuteOne.hpp on 256 inputs drawn from the float edge sets (±0, ±inf,
// quiet and signalling NaNs, subnormals, the truncation bounds) and the integer one, its destination, NZCV
// and the registers it does not write compared with what its meaning evaluates to (its kernels by numerics),
// under its NanRule: a NaN lane of an AnyNan form may be any NaN. An S or D form's upper bits are junk on
// input and zero on output. Run where the host runs arm64 code.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <ranges>
#include <span>
#include <vector>

#include <isoline/HostArchitecture.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/InstructionMeanings.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/FloatMeaning.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/testing/ExecuteOne.hpp>
#include <isoline/compiler/machine/testing/KernelEvaluation.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::arm64::EncodeLabels;
using isoline::compiler::arm64::FlagsVariable;
using isoline::compiler::arm64::FloatRegister;
using isoline::compiler::arm64::GeneralRegister;
using isoline::compiler::arm64::InstructionVariables;
using isoline::compiler::arm64::meaningOf;
using isoline::compiler::arm64::Mnemonic;
using isoline::compiler::arm64::OperandRole;
using isoline::compiler::arm64::RegisterView;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::CodeBuffer;
using isoline::compiler::machine::Immediate;
using isoline::compiler::machine::MachineOperand;
using isoline::compiler::machine::NanRule;
using isoline::compiler::machine::RegisterName;
using isoline::compiler::machine::RegisterOperand;
using isoline::compiler::machine::testing::evaluateWithKernels;
using isoline::compiler::machine::testing::executeOne;
using isoline::compiler::machine::testing::MachineState;

namespace
{

/// The float forms the float rows emit, each held to the CPU.
constexpr auto FloatForms = std::to_array<Mnemonic>({ Mnemonic::FmovS,
                                                      Mnemonic::FabsS,
                                                      Mnemonic::FnegS,
                                                      Mnemonic::FaddS,
                                                      Mnemonic::FsubS,
                                                      Mnemonic::FmulS,
                                                      Mnemonic::FdivS,
                                                      Mnemonic::FminS,
                                                      Mnemonic::FmaxS,
                                                      Mnemonic::FsqrtS,
                                                      Mnemonic::FrintnS,
                                                      Mnemonic::FrintpS,
                                                      Mnemonic::FrintmS,
                                                      Mnemonic::FrintzS,
                                                      Mnemonic::FcmpS,
                                                      Mnemonic::FcselS,
                                                      Mnemonic::FmovSImmediate,
                                                      Mnemonic::FmovD,
                                                      Mnemonic::FabsD,
                                                      Mnemonic::FnegD,
                                                      Mnemonic::FaddD,
                                                      Mnemonic::FsubD,
                                                      Mnemonic::FmulD,
                                                      Mnemonic::FdivD,
                                                      Mnemonic::FminD,
                                                      Mnemonic::FmaxD,
                                                      Mnemonic::FsqrtD,
                                                      Mnemonic::FrintnD,
                                                      Mnemonic::FrintpD,
                                                      Mnemonic::FrintmD,
                                                      Mnemonic::FrintzD,
                                                      Mnemonic::FcmpD,
                                                      Mnemonic::FcselD,
                                                      Mnemonic::FmovDImmediate,
                                                      Mnemonic::FcvtDS,
                                                      Mnemonic::FcvtSD,
                                                      Mnemonic::FmovWS,
                                                      Mnemonic::FmovXD,
                                                      Mnemonic::FmovSW,
                                                      Mnemonic::FmovDX,
                                                      Mnemonic::FcvtzsWS,
                                                      Mnemonic::FcvtzuWS,
                                                      Mnemonic::ScvtfSW,
                                                      Mnemonic::UcvtfSW,
                                                      Mnemonic::FcvtzsWD,
                                                      Mnemonic::FcvtzuWD,
                                                      Mnemonic::ScvtfDW,
                                                      Mnemonic::UcvtfDW,
                                                      Mnemonic::FcvtzsXS,
                                                      Mnemonic::FcvtzuXS,
                                                      Mnemonic::ScvtfSX,
                                                      Mnemonic::UcvtfSX,
                                                      Mnemonic::FcvtzsXD,
                                                      Mnemonic::FcvtzuXD,
                                                      Mnemonic::ScvtfDX,
                                                      Mnemonic::UcvtfDX,
                                                      Mnemonic::FabsFourSingles,
                                                      Mnemonic::FnegFourSingles,
                                                      Mnemonic::FaddFourSingles,
                                                      Mnemonic::FsubFourSingles,
                                                      Mnemonic::FmulFourSingles,
                                                      Mnemonic::FdivFourSingles,
                                                      Mnemonic::FminFourSingles,
                                                      Mnemonic::FmaxFourSingles,
                                                      Mnemonic::FsqrtFourSingles,
                                                      Mnemonic::FrintnFourSingles,
                                                      Mnemonic::FrintpFourSingles,
                                                      Mnemonic::FrintmFourSingles,
                                                      Mnemonic::FrintzFourSingles,
                                                      Mnemonic::FcmeqFourSingles,
                                                      Mnemonic::FcmgeFourSingles,
                                                      Mnemonic::FcmgtFourSingles,
                                                      Mnemonic::FmlaFourSingles,
                                                      Mnemonic::FmlsFourSingles,
                                                      Mnemonic::FmulLaneZeroFourSingles,
                                                      Mnemonic::FabsTwoDoubles,
                                                      Mnemonic::FnegTwoDoubles,
                                                      Mnemonic::FaddTwoDoubles,
                                                      Mnemonic::FsubTwoDoubles,
                                                      Mnemonic::FmulTwoDoubles,
                                                      Mnemonic::FdivTwoDoubles,
                                                      Mnemonic::FminTwoDoubles,
                                                      Mnemonic::FmaxTwoDoubles,
                                                      Mnemonic::FsqrtTwoDoubles,
                                                      Mnemonic::FrintnTwoDoubles,
                                                      Mnemonic::FrintpTwoDoubles,
                                                      Mnemonic::FrintmTwoDoubles,
                                                      Mnemonic::FrintzTwoDoubles,
                                                      Mnemonic::FcmeqTwoDoubles,
                                                      Mnemonic::FcmgeTwoDoubles,
                                                      Mnemonic::FcmgtTwoDoubles,
                                                      Mnemonic::FmlaTwoDoubles,
                                                      Mnemonic::FmlsTwoDoubles,
                                                      Mnemonic::FmulLaneZeroTwoDoubles,
                                                      Mnemonic::FcvtzsFourSingles,
                                                      Mnemonic::FcvtzuFourSingles,
                                                      Mnemonic::ScvtfFourSingles,
                                                      Mnemonic::UcvtfFourSingles,
                                                      Mnemonic::FcvtzsTwoDoubles,
                                                      Mnemonic::FcvtzuTwoDoubles,
                                                      Mnemonic::ScvtfTwoDoubles,
                                                      Mnemonic::UcvtfTwoDoubles,
                                                      Mnemonic::FcvtlTwoDoubles,
                                                      Mnemonic::FcvtnTwoSingles });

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

/// The lane width, 32 or 64, of the float values a register view holds; 0 for one of no float lanes.
unsigned laneBitsOf(RegisterView view)
{
    switch (view)
    {
        case RegisterView::Single:
        case RegisterView::TwoWords:
        case RegisterView::FourWords: return 32;
        case RegisterView::Double:
        case RegisterView::TwoDoublewords: return 64;
        default: return 0;
    }
}

/// Whether a float register holds one scalar in its low bits or lanes in all of them.
enum class FloatShape : uint8_t
{
    Lanes,  ///< Lanes in all 128 bits.
    Scalar, ///< One S or D value in the low bits, junk above.
};

/// A float register's value: lanes of @p laneBits from the edge set, junk above a scalar's.
std::array<uint64_t, 2> floatValueOf(unsigned laneBits, FloatShape shape, uint64_t& state)
{
    auto const pick = [&] {
        auto const random = splitMix(state);
        return laneBits == 32 ? F32Edges[random % F32Edges.size()] : F64Edges[random % F64Edges.size()];
    };
    if (shape == FloatShape::Scalar)
    {
        auto const junk = splitMix(state);
        return { laneBits == 32 ? (junk & 0xFFFF'FFFF'0000'0000U) | pick() : pick(), splitMix(state) };
    }
    if (laneBits == 64)
        return { pick(), pick() };
    return { pick() | (pick() << 32U), pick() | (pick() << 32U) };
}

/// Whether the lane at @p index, of @p laneBits, of the 128-bit @p value is a NaN.
bool isNanLane(std::array<uint64_t, 2> const& value, unsigned index, unsigned laneBits)
{
    auto const word = value[index * laneBits / 64];
    if (laneBits == 64)
        return isoline::numerics::isNan(isoline::runtime::F64 { word });
    auto const lane = static_cast<uint32_t>(word >> ((index * laneBits) % 64));
    return isoline::numerics::isNan(isoline::runtime::F32 { lane });
}

/// Whether the CPU's @p actual agrees with the meaning's @p expected under @p rule: a NaN lane of an AnyNan
/// form any NaN, every other bit equal.
bool agrees(std::array<uint64_t, 2> const& actual,
            std::array<uint64_t, 2> const& expected,
            NanRule rule,
            unsigned laneBits)
{
    if (rule != NanRule::AnyNan)
        return actual == expected;
    for (auto const index: std::views::iota(0U, 128U / laneBits))
    {
        auto const word = index * laneBits / 64;
        auto const shift = (index * laneBits) % 64;
        auto const mask = laneBits == 64 ? ~uint64_t { 0 } : uint64_t { 0xFFFF'FFFF } << shift;
        auto const nan = isNanLane(expected, index, laneBits);
        if (nan ? !isNanLane(actual, index, laneBits) : (actual[word] & mask) != (expected[word] & mask))
            return false;
    }
    return true;
}

/// The bytes of @p mnemonic over @p operands.
std::vector<uint8_t> bytesOf(Mnemonic mnemonic, std::span<MachineOperand const> operands)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = CodeBuffer { memory };
    REQUIRE(isoline::compiler::arm64::encode(mnemonic, operands, EncodeLabels {}, buffer).has_value());
    return { buffer.bytes().begin(), buffer.bytes().end() };
}

/// A form's operands for one sample, and its meaning's variables of them.
struct SampledOperands
{
    std::vector<MachineOperand> operands;
    std::array<BitVector, InstructionVariables> variables {};
    bool destinationIsFloat = false; ///< Whether operand 0 is a Float register (a local fact of the sample).
};

/// Draws the operands of @p row into @p input: each register slot the next register of its class, a float one
/// of its view's lanes (@p formLaneBits for a bare one), an immediate a random condition or 8-bit value.
SampledOperands sampleOperands(isoline::compiler::arm64::EncodingRow const& row,
                               unsigned formLaneBits,
                               MachineState& input,
                               uint64_t& state)
{
    constexpr auto Generals =
        std::array { GeneralRegister::X0, GeneralRegister::X1, GeneralRegister::X2, GeneralRegister::X3 };
    constexpr auto Floats =
        std::array { FloatRegister::V0, FloatRegister::V1, FloatRegister::V2, FloatRegister::V3 };
    auto sampled = SampledOperands {};
    auto& variables = sampled.variables;
    auto& operands = sampled.operands;
    variables[FlagsVariable] = BitVector { .low = input.flags >> 28U, .width = 4 };
    auto nextGeneral = std::size_t { 0 };
    auto nextFloat = std::size_t { 0 };
    for (auto const [position, slot]: core::views::enumerate(row.slots))
    {
        auto const index = static_cast<std::size_t>(position);
        switch (slot.role)
        {
            case OperandRole::Float: {
                auto const laneBits = laneBitsOf(slot.view) != 0 ? laneBitsOf(slot.view) : formLaneBits;
                auto const shape = slot.view == RegisterView::Single || slot.view == RegisterView::Double
                                       ? FloatShape::Scalar
                                       : FloatShape::Lanes;
                input.vectors[nextFloat] = floatValueOf(laneBits, shape, state);
                sampled.destinationIsFloat = sampled.destinationIsFloat || index == 0;
                variables[index] = BitVector { .low = input.vectors[nextFloat][0],
                                               .high = input.vectors[nextFloat][1],
                                               .width = 128 };
                operands.emplace_back(
                    RegisterOperand { .name = RegisterName::of(physical(Floats[nextFloat])) });
                ++nextFloat;
                break;
            }
            case OperandRole::GeneralOrZero:
            case OperandRole::GeneralOrStack:
                variables[index] = BitVector { .low = input.registers[nextGeneral], .width = 64 };
                operands.emplace_back(
                    RegisterOperand { .name = RegisterName::of(physical(Generals[nextGeneral])) });
                ++nextGeneral;
                break;
            default: {
                auto const value =
                    slot.role == OperandRole::Condition ? splitMix(state) % 16U : splitMix(state) % 256U;
                variables[index] = BitVector { .low = value, .width = 64 };
                operands.emplace_back(Immediate { .value = static_cast<int64_t>(value) });
                break;
            }
        }
    }
    return sampled;
}

} // namespace

TEST_CASE("Arm64Meanings.floatAgreeWithTheCpu")
{
    if (isoline::HostArchitecture != Architecture::Arm64)
        SKIP("the code is arm64's");
    auto state = uint64_t { 538 };
    for (auto const mnemonic: FloatForms)
    {
        auto const meaning = meaningOf(mnemonic);
        auto const& row = isoline::compiler::arm64::encodingRow(mnemonic);
        CAPTURE(row.name);
        REQUIRE(meaning.has_value());
        // The float lanes of the form: its destination's, else (fcmp, a conversion to a General register) its
        // first float source's.
        auto formLaneBits = 0U;
        for (auto const& slot: row.slots)
            if (formLaneBits == 0)
                formLaneBits = laneBitsOf(slot.view);
        auto failures = 0U;
        for (auto const sample: std::views::iota(0U, 256U))
        {
            auto input = MachineState {};
            for (auto const index: std::views::iota(std::size_t { 0 }, input.registers.size()))
                input.registers[index] = IntegerEdges[(splitMix(state) + sample) % IntegerEdges.size()];
            input.flags = (splitMix(state) & 0xFU) << 28U;
            auto const sampled = sampleOperands(row, formLaneBits, input, state);
            auto const& variables = sampled.variables;
            auto const destinationIsFloat = sampled.destinationIsFloat;
            auto const output = executeOne(Architecture::Arm64, bytesOf(mnemonic, sampled.operands), input);
            REQUIRE(output.has_value());
            auto expected = input;
            if (meaning->result)
            {
                auto const value = evaluateWithKernels(meaning->nodes, *meaning->result, variables);
                if (destinationIsFloat)
                    expected.vectors[0] = { value.low, value.high };
                else
                    expected.registers[0] = value.low;
            }
            if (meaning->flags)
                expected.flags = evaluateWithKernels(meaning->nodes, *meaning->flags, variables).low << 28U;
            auto const destinationAgrees =
                agrees(output->vectors[0], expected.vectors[0], meaning->nanRule, meaning->nanLaneBits);
            auto const othersAgree = output->registers == expected.registers
                                     && output->flags == expected.flags
                                     && std::ranges::equal(output->vectors | std::views::drop(1),
                                                           expected.vectors | std::views::drop(1));
            if (!(destinationAgrees && othersAgree) && failures++ < 3)
            {
                CAPTURE(sample,
                        input.vectors,
                        output->vectors,
                        expected.vectors,
                        input.registers,
                        output->registers,
                        expected.registers,
                        input.flags,
                        output->flags,
                        expected.flags);
                CHECK(false);
            }
        }
        CHECK(failures == 0);
    }
}
