// SPDX-License-Identifier: Apache-2.0
// The x86-64 instruction meanings (Meanings.def) held to the CPU (#536): each form encoded by the encoder,
// run on 256 inputs from the edge set by machine/testing/ExecuteOne.hpp, and what it writes, CF, ZF, SF and
// OF (each its meaning states) and the registers it does not write compared with what its meaning evaluates
// to. Run where the host runs x86-64 code; elsewhere skipped. A form of an extension the CPU lacks is left
// out, and counted.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/HostArchitecture.hpp>
#include <isoline/compiler/intermediate/testing/SimdMeanings.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/testing/ExecuteOne.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>
#include <isoline/compiler/x86_64/testing/FormFeatures.hpp>
#include <isoline/compiler/x86_64/testing/Meanings.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::CodeBuffer;
using isoline::compiler::machine::evaluate;
using isoline::compiler::machine::Immediate;
using isoline::compiler::machine::MachineOperand;
using isoline::compiler::machine::RegisterName;
using isoline::compiler::machine::RegisterOperand;
using isoline::compiler::machine::testing::executeOne;
using isoline::compiler::machine::testing::MachineState;
using isoline::compiler::x86_64::EncodeLabels;
using isoline::compiler::x86_64::Flag;
using isoline::compiler::x86_64::flagVariableOf;
using isoline::compiler::x86_64::Gpr;
using isoline::compiler::x86_64::implicitVariableOf;
using isoline::compiler::x86_64::meaningOf;
using isoline::compiler::x86_64::Mnemonic;

namespace
{

/// What an operand of a form is.
enum class Slot : uint8_t
{
    Register,    ///< The next of rax, rdx and rbx (rcx is cl, a shift's count).
    Immediate32, ///< A sign-extended 32-bit immediate.
    Immediate8,  ///< A sign-extended 8-bit immediate.
    Count,       ///< An 8-bit shift or rotate count, any value (the instruction masks it).
    Condition,   ///< A condition code.
};

/// The explicit operands of a form's shape, in its encoding row's order.
enum class Shape : uint8_t
{
    OneRegister,
    TwoRegisters,
    ThreeRegisters,
    RegisterImmediate32,
    RegisterImmediate8,
    RegisterCount,
    TwoRegistersImmediate32,
    TwoRegistersCount,
    ConditionRegister,
    ConditionTwoRegisters,
};

/// The slots of @p shape.
std::vector<Slot> slotsOf(Shape shape)
{
    using enum Slot;
    switch (shape)
    {
        case Shape::OneRegister: return { Register };
        case Shape::TwoRegisters: return { Register, Register };
        case Shape::ThreeRegisters: return { Register, Register, Register };
        case Shape::RegisterImmediate32: return { Register, Immediate32 };
        case Shape::RegisterImmediate8: return { Register, Immediate8 };
        case Shape::RegisterCount: return { Register, Count };
        case Shape::TwoRegistersImmediate32: return { Register, Register, Immediate32 };
        case Shape::TwoRegistersCount: return { Register, Register, Count };
        case Shape::ConditionRegister: return { Condition, Register };
        case Shape::ConditionTwoRegisters: return { Condition, Register, Register };
    }
    return {};
}

/// A form whose meaning is held to the CPU.
struct ExecutedForm
{
    Mnemonic mnemonic;
    Shape shape;
    uint8_t width; ///< Its operand width.
};

// clang-format off
constexpr auto ExecutedForms = std::to_array<ExecutedForm>({
    { Mnemonic::Add32RR, Shape::TwoRegisters, 32 },
    { Mnemonic::Add32RI, Shape::RegisterImmediate32, 32 },
    { Mnemonic::Add32RI8, Shape::RegisterImmediate8, 32 },
    { Mnemonic::Sub32RR, Shape::TwoRegisters, 32 },
    { Mnemonic::Sub32RI, Shape::RegisterImmediate32, 32 },
    { Mnemonic::Sub32RI8, Shape::RegisterImmediate8, 32 },
    { Mnemonic::And32RR, Shape::TwoRegisters, 32 },
    { Mnemonic::And32RI, Shape::RegisterImmediate32, 32 },
    { Mnemonic::And32RI8, Shape::RegisterImmediate8, 32 },
    { Mnemonic::Or32RR, Shape::TwoRegisters, 32 },
    { Mnemonic::Or32RI, Shape::RegisterImmediate32, 32 },
    { Mnemonic::Or32RI8, Shape::RegisterImmediate8, 32 },
    { Mnemonic::Xor32RR, Shape::TwoRegisters, 32 },
    { Mnemonic::Xor32RI, Shape::RegisterImmediate32, 32 },
    { Mnemonic::Xor32RI8, Shape::RegisterImmediate8, 32 },
    { Mnemonic::Cmp32RR, Shape::TwoRegisters, 32 },
    { Mnemonic::Cmp32RI, Shape::RegisterImmediate32, 32 },
    { Mnemonic::Cmp32RI8, Shape::RegisterImmediate8, 32 },
    { Mnemonic::Test32RR, Shape::TwoRegisters, 32 },
    { Mnemonic::Test32RI, Shape::RegisterImmediate32, 32 },
    { Mnemonic::Imul32RR, Shape::TwoRegisters, 32 },
    { Mnemonic::Imul32RRI, Shape::TwoRegistersImmediate32, 32 },
    { Mnemonic::Neg32R, Shape::OneRegister, 32 },
    { Mnemonic::Not32R, Shape::OneRegister, 32 },
    { Mnemonic::Shl32RI8, Shape::RegisterCount, 32 },
    { Mnemonic::Shl32RCl, Shape::OneRegister, 32 },
    { Mnemonic::Shr32RI8, Shape::RegisterCount, 32 },
    { Mnemonic::Shr32RCl, Shape::OneRegister, 32 },
    { Mnemonic::Sar32RI8, Shape::RegisterCount, 32 },
    { Mnemonic::Sar32RCl, Shape::OneRegister, 32 },
    { Mnemonic::Rol32RI8, Shape::RegisterCount, 32 },
    { Mnemonic::Rol32RCl, Shape::OneRegister, 32 },
    { Mnemonic::Ror32RI8, Shape::RegisterCount, 32 },
    { Mnemonic::Ror32RCl, Shape::OneRegister, 32 },
    { Mnemonic::Rorx32RRI, Shape::TwoRegistersCount, 32 },
    { Mnemonic::Andn32RRR, Shape::ThreeRegisters, 32 },
    { Mnemonic::Lzcnt32RR, Shape::TwoRegisters, 32 },
    { Mnemonic::Tzcnt32RR, Shape::TwoRegisters, 32 },
    { Mnemonic::Popcnt32RR, Shape::TwoRegisters, 32 },
    { Mnemonic::Mov32RR, Shape::TwoRegisters, 32 },
    { Mnemonic::Add64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::Add64RI, Shape::RegisterImmediate32, 64 },
    { Mnemonic::Add64RI8, Shape::RegisterImmediate8, 64 },
    { Mnemonic::Sub64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::Sub64RI, Shape::RegisterImmediate32, 64 },
    { Mnemonic::Sub64RI8, Shape::RegisterImmediate8, 64 },
    { Mnemonic::And64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::And64RI, Shape::RegisterImmediate32, 64 },
    { Mnemonic::And64RI8, Shape::RegisterImmediate8, 64 },
    { Mnemonic::Or64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::Or64RI, Shape::RegisterImmediate32, 64 },
    { Mnemonic::Or64RI8, Shape::RegisterImmediate8, 64 },
    { Mnemonic::Xor64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::Xor64RI, Shape::RegisterImmediate32, 64 },
    { Mnemonic::Xor64RI8, Shape::RegisterImmediate8, 64 },
    { Mnemonic::Cmp64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::Cmp64RI, Shape::RegisterImmediate32, 64 },
    { Mnemonic::Cmp64RI8, Shape::RegisterImmediate8, 64 },
    { Mnemonic::Test64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::Test64RI, Shape::RegisterImmediate32, 64 },
    { Mnemonic::Imul64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::Imul64RRI, Shape::TwoRegistersImmediate32, 64 },
    { Mnemonic::Neg64R, Shape::OneRegister, 64 },
    { Mnemonic::Not64R, Shape::OneRegister, 64 },
    { Mnemonic::Shl64RI8, Shape::RegisterCount, 64 },
    { Mnemonic::Shl64RCl, Shape::OneRegister, 64 },
    { Mnemonic::Shr64RI8, Shape::RegisterCount, 64 },
    { Mnemonic::Shr64RCl, Shape::OneRegister, 64 },
    { Mnemonic::Sar64RI8, Shape::RegisterCount, 64 },
    { Mnemonic::Sar64RCl, Shape::OneRegister, 64 },
    { Mnemonic::Rol64RI8, Shape::RegisterCount, 64 },
    { Mnemonic::Rol64RCl, Shape::OneRegister, 64 },
    { Mnemonic::Ror64RI8, Shape::RegisterCount, 64 },
    { Mnemonic::Ror64RCl, Shape::OneRegister, 64 },
    { Mnemonic::Rorx64RRI, Shape::TwoRegistersCount, 64 },
    { Mnemonic::Andn64RRR, Shape::ThreeRegisters, 64 },
    { Mnemonic::Lzcnt64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::Tzcnt64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::Popcnt64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::Mov64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::Adc64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::Sbb64RR, Shape::TwoRegisters, 64 },
    { Mnemonic::Movzx32R8, Shape::TwoRegisters, 32 },
    { Mnemonic::Movzx32R16, Shape::TwoRegisters, 32 },
    { Mnemonic::Movsx32R8, Shape::TwoRegisters, 32 },
    { Mnemonic::Movsx32R16, Shape::TwoRegisters, 32 },
    { Mnemonic::Movsx64R8, Shape::TwoRegisters, 64 },
    { Mnemonic::Movsx64R16, Shape::TwoRegisters, 64 },
    { Mnemonic::Movsxd64R32, Shape::TwoRegisters, 32 },
    { Mnemonic::Adc64RI8, Shape::RegisterImmediate8, 64 },
    { Mnemonic::Sbb64RI8, Shape::RegisterImmediate8, 64 },
    { Mnemonic::Setcc8R, Shape::ConditionRegister, 64 },
    { Mnemonic::Cmovcc64RR, Shape::ConditionTwoRegisters, 64 },
});
// clang-format on

/// The registers explicit operands take, in order, and their places in a MachineState.
constexpr auto ExplicitRegisters = std::array { Gpr::Rax, Gpr::Rdx, Gpr::Rbx };
constexpr auto ExplicitPlaces = std::array<std::size_t, 3> { 0, 2, 3 };

/// The place of rcx, cl's register, in a MachineState.
constexpr auto CountPlace = std::size_t { 1 };

/// Each flag a meaning names, and its bit in RFLAGS.
constexpr auto FlagBits = std::to_array<std::pair<Flag, unsigned>>({ { Flag::Carry, 0 },
                                                                     { Flag::Zero, 6 },
                                                                     { Flag::Sign, 7 },
                                                                     { Flag::Overflow, 11 },
                                                                     { Flag::Parity, 2 } });

/// A deterministic sequence of 64-bit values (SplitMix64).
uint64_t splitMix(uint64_t& state)
{
    state += 0x9E37'79B9'7F4A'7C15;
    auto mixed = state;
    mixed = (mixed ^ (mixed >> 30U)) * 0xBF58'476D'1CE4'E5B9;
    mixed = (mixed ^ (mixed >> 27U)) * 0x94D0'49BB'1331'11EB;
    return mixed ^ (mixed >> 31U);
}

/// The 64-bit edge set: 0, ±1, the extremes of both widths, and powers of two and their neighbours.
std::vector<uint64_t> edgeSet()
{
    auto values = std::vector<uint64_t> { 0,
                                          1,
                                          ~uint64_t { 0 },
                                          uint64_t { 1 } << 63U,
                                          (uint64_t { 1 } << 63U) - 1U,
                                          0xFFFF'FFFF,
                                          0x8000'0000,
                                          0x7FFF'FFFF,
                                          0xFFFF'FFFF'8000'0000,
                                          31,
                                          32,
                                          33,
                                          63,
                                          64,
                                          65 };
    for (auto const shift: std::views::iota(1U, 64U))
        for (auto const value: { uint64_t { 1 } << shift, (uint64_t { 1 } << shift) - 1U })
            if (values.size() < 64 && std::ranges::find(values, value) == values.end())
                values.push_back(value);
    return values;
}

/// A value for an immediate slot.
int64_t immediateOf(Slot slot, uint64_t random)
{
    switch (slot)
    {
        case Slot::Immediate32: return static_cast<int32_t>(static_cast<uint32_t>(random));
        case Slot::Immediate8: return static_cast<int8_t>(static_cast<uint8_t>(random));
        case Slot::Count: return static_cast<int64_t>(random % 256U);
        case Slot::Condition: return static_cast<int64_t>(random % 16U);
        case Slot::Register: break;
    }
    return 0;
}

/// The bytes of @p mnemonic over @p operands.
std::vector<uint8_t> bytesOf(Mnemonic mnemonic, std::span<MachineOperand const> operands)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = CodeBuffer { memory };
    REQUIRE(isoline::compiler::x86_64::encode(mnemonic, operands, EncodeLabels {}, buffer).has_value());
    return { buffer.bytes().begin(), buffer.bytes().end() };
}

} // namespace

TEST_CASE("X86_64Meanings.formsNeedWhatTheirRowsRequire")
{
    // What the executed cases leave out on a CPU without a feature, on any host: of ExecutedForms the bit
    // counts, andn and rorx alone, each by its selection rows' requirement; of the vector forms beyond their
    // prefix's AVX or AVX-512, those of a further extension.
    using isoline::compiler::machine::CpuFeature;
    using isoline::compiler::machine::CpuFeatures;
    using isoline::compiler::x86_64::testing::featuresNeededBy;
    auto const gated = std::ranges::count_if(
        ExecutedForms, [](auto const& form) { return featuresNeededBy(form.mnemonic) != CpuFeatures {}; });
    CHECK(gated == 10);
    auto const needsJust = [](Mnemonic form, CpuFeature feature) {
        return featuresNeededBy(form) == CpuFeatures {}.with(feature);
    };
    CHECK(needsJust(Mnemonic::Popcnt32RR, CpuFeature::Popcnt));
    CHECK(needsJust(Mnemonic::Popcnt64RR, CpuFeature::Popcnt));
    CHECK(needsJust(Mnemonic::Lzcnt32RR, CpuFeature::Lzcnt));
    CHECK(needsJust(Mnemonic::Lzcnt64RR, CpuFeature::Lzcnt));
    CHECK(needsJust(Mnemonic::Tzcnt32RR, CpuFeature::Bmi1));
    CHECK(needsJust(Mnemonic::Tzcnt64RR, CpuFeature::Bmi1));
    CHECK(needsJust(Mnemonic::Andn32RRR, CpuFeature::Bmi1));
    CHECK(needsJust(Mnemonic::Andn64RRR, CpuFeature::Bmi1));
    CHECK(needsJust(Mnemonic::Rorx32RRI, CpuFeature::Bmi2));
    CHECK(needsJust(Mnemonic::Rorx64RRI, CpuFeature::Bmi2));
    CHECK(featuresNeededBy(Mnemonic::VpopcntbRR).contains(CpuFeature::Avx512Bitalg));
    CHECK(featuresNeededBy(Mnemonic::VpdpwssdRRR).contains(CpuFeature::Avx512Vnni));
    CHECK(featuresNeededBy(Mnemonic::VpdpwssdVexRRR).contains(CpuFeature::AvxVnni));
    CHECK(featuresNeededBy(Mnemonic::Vgf2p8affineqbRRRI).contains(CpuFeature::Gfni));
    CHECK(featuresNeededBy(Mnemonic::Vpermi2bRRR).contains(CpuFeature::Avx512Vbmi));
    CHECK(featuresNeededBy(Mnemonic::PaddbRR) == CpuFeatures {});
}

TEST_CASE("X86_64Meanings.agreeWithTheCpu")
{
    if (isoline::HostArchitecture != Architecture::X64)
        SKIP("the code is x86-64's");
    auto const edges = edgeSet();
    REQUIRE(edges.size() == 64);
    auto state = uint64_t { 536 };
    auto const host = isoline::execution::UncappedHostCpuFeatureProbe {}.features();
    auto leftOut = 0U;
    for (auto const& form: ExecutedForms)
    {
        if (!host.containsAll(isoline::compiler::x86_64::testing::featuresNeededBy(form.mnemonic)))
        {
            ++leftOut;
            continue;
        }
        auto const meaning = meaningOf(form.mnemonic);
        CAPTURE(isoline::compiler::x86_64::EncodingTable[static_cast<std::size_t>(form.mnemonic)].name);
        REQUIRE(meaning.has_value());
        auto const slots = slotsOf(form.shape);
        auto const writesFlags =
            std::ranges::any_of(meaning->flags, [](auto const& node) { return node.has_value(); });
        auto failures = 0U;
        for (auto const sample: std::views::iota(0U, 256U))
        {
            auto input = MachineState {};
            input.registers = { edges[sample % 64],
                                splitMix(state) % 256U,
                                edges[((sample / 4) + (sample * 5)) % 64],
                                edges[((sample * 11) + 7) % 64] };
            input.flags = splitMix(state) & isoline::compiler::machine::testing::X64ArithmeticFlags;
            auto variables = std::array<BitVector, 32> {};
            for (auto const& [flag, bit]: FlagBits)
                variables[flagVariableOf(flag)] = BitVector { .low = (input.flags >> bit) & 1U, .width = 1 };
            variables[implicitVariableOf(Gpr::Rcx)] =
                BitVector { .low = input.registers[CountPlace], .width = 64 };
            auto operands = std::vector<MachineOperand> {};
            auto registers = std::size_t { 0 };
            auto destination = std::optional<std::size_t> {};
            for (auto const [index, slot]: core::views::enumerate(slots))
            {
                auto const position = static_cast<std::size_t>(index);
                if (slot == Slot::Register)
                {
                    auto const place = ExplicitPlaces[registers];
                    destination = destination.value_or(place);
                    variables[position] = BitVector { .low = input.registers[place], .width = 64 };
                    operands.emplace_back(
                        RegisterOperand { .name = RegisterName::of(physical(ExplicitRegisters[registers])) });
                    ++registers;
                    continue;
                }
                auto const value = immediateOf(slot, splitMix(state));
                variables[position] = BitVector { .low = static_cast<uint64_t>(value), .width = 64 };
                operands.emplace_back(Immediate { .value = value });
            }
            auto const output = executeOne(Architecture::X64, bytesOf(form.mnemonic, operands), input);
            REQUIRE(output.has_value());
            auto expected = input;
            if (meaning->result)
                expected.registers[*destination] = evaluate(meaning->nodes, *meaning->result, variables).low;
            // The flags a meaning states, and every flag of a form that writes none; PF is stated by none.
            auto comparedFlags =
                writesFlags ? uint64_t { 0 } : isoline::compiler::machine::testing::X64ArithmeticFlags;
            for (auto const [index, node]: core::views::enumerate(meaning->flags))
            {
                if (!node)
                    continue;
                auto const bit = FlagBits[static_cast<std::size_t>(index)].second;
                comparedFlags |= uint64_t { 1 } << bit;
                expected.flags = (expected.flags & ~(uint64_t { 1 } << bit))
                                 | (evaluate(meaning->nodes, *node, variables).low << bit);
            }
            if ((output->registers != expected.registers
                 || (output->flags & comparedFlags) != (expected.flags & comparedFlags))
                && failures++ < 3)
            {
                CAPTURE(sample,
                        input.registers,
                        input.flags,
                        output->registers,
                        output->flags,
                        expected.registers,
                        expected.flags);
                CHECK(false);
            }
        }
        CHECK(failures == 0);
    }
    if (leftOut != 0)
        WARN(leftOut << " of " << ExecutedForms.size() << " forms need a CPU feature this host lacks");
}

namespace
{

/// What @p mnemonic's meaning gives on explicit operands @p operands, cl @p count and the flags @p flags
/// (bits of RFLAGS): its result, or nothing, and CF, ZF, SF and OF as RFLAGS bits, each it states.
std::pair<std::optional<uint64_t>, uint64_t> evaluated(Mnemonic mnemonic,
                                                       std::span<uint64_t const> operands,
                                                       uint64_t flags,
                                                       uint64_t count = 0)
{
    auto const meaning = meaningOf(mnemonic);
    REQUIRE(meaning.has_value());
    auto variables = std::array<BitVector, 32> {};
    for (auto const [index, value]: core::views::enumerate(operands))
        variables[static_cast<std::size_t>(index)] = BitVector { .low = value, .width = 64 };
    for (auto const& [flag, bit]: FlagBits)
        variables[flagVariableOf(flag)] = BitVector { .low = (flags >> bit) & 1U, .width = 1 };
    variables[implicitVariableOf(Gpr::Rcx)] = BitVector { .low = count, .width = 64 };
    auto result = std::optional<uint64_t> {};
    if (meaning->result)
        result = evaluate(meaning->nodes, *meaning->result, variables).low;
    auto stated = uint64_t { 0 };
    for (auto const [index, node]: core::views::enumerate(meaning->flags))
        if (node)
            stated |= evaluate(meaning->nodes, *node, variables).low
                      << FlagBits[static_cast<std::size_t>(index)].second;
    return { result, stated };
}

constexpr auto CF = uint64_t { 0x1 };
constexpr auto ZF = uint64_t { 0x40 };
constexpr auto SF = uint64_t { 0x80 };
constexpr auto OF = uint64_t { 0x800 };

} // namespace

TEST_CASE("X86_64Meanings.spotValues")
{
    // Hand-checked against the SDM, so that a host without x86-64 still checks the subtle rows.
    using Operands = std::vector<uint64_t>;
    // shl by 63 moves bit 0 to the top: CF the bit shifted out last (bit 1), SF set; by 64 & 63 = 0: no flag
    // changes.
    CHECK(evaluated(Mnemonic::Shl64RI8, Operands { 3, 63 }, 0)
          == std::pair { std::optional<uint64_t> { uint64_t { 1 } << 63U }, CF | SF });
    CHECK(evaluated(Mnemonic::Shl64RI8, Operands { 3, 64 }, CF | ZF)
          == std::pair { std::optional<uint64_t> { 3 }, CF | ZF });
    // shr of 1 by 1: zero, CF the 1; sar of the least value by 31 (32-bit, from cl): all ones.
    CHECK(evaluated(Mnemonic::Shr32RI8, Operands { 1, 1 }, 0)
          == std::pair { std::optional<uint64_t> { 0 }, CF | ZF });
    CHECK(evaluated(Mnemonic::Sar32RCl, Operands { 0x8000'0000 }, 0, 31).first == 0xFFFF'FFFF);
    // ror by 1 of 1: the top bit, CF it; SF and ZF as they were.
    CHECK(evaluated(Mnemonic::Ror64RCl, Operands { 1 }, ZF, 1)
          == std::pair { std::optional<uint64_t> { uint64_t { 1 } << 63U }, CF | ZF });
    // sbb 0 - 0 - CF: all ones and a borrow; adc all ones + 0 + CF: 0 and a carry.
    CHECK(evaluated(Mnemonic::Sbb64RR, Operands { 0, 0 }, CF)
          == std::pair { std::optional<uint64_t> { ~uint64_t { 0 } }, CF | SF });
    CHECK(evaluated(Mnemonic::Adc64RR, Operands { ~uint64_t { 0 }, 0 }, CF)
          == std::pair { std::optional<uint64_t> { 0 }, CF | ZF });
    // imul 0x4000'0000 × 2 at 32 bits overflows (CF and OF; SF and ZF undefined, so not stated).
    CHECK(evaluated(Mnemonic::Imul32RR, Operands { 0x4000'0000, 2 }, 0)
          == std::pair { std::optional<uint64_t> { 0x8000'0000 }, CF | OF });
    // lzcnt of 0: the width, CF set; popcnt of 0: ZF.
    CHECK(evaluated(Mnemonic::Lzcnt32RR, Operands { 0, 0 }, 0)
          == std::pair { std::optional<uint64_t> { 32 }, CF });
    CHECK(evaluated(Mnemonic::Popcnt64RR, Operands { 0, 0 }, CF | SF)
          == std::pair { std::optional<uint64_t> { 0 }, ZF });
    // neg of 0 borrows nothing; of the least value overflows.
    CHECK(evaluated(Mnemonic::Neg32R, Operands { 0 }, 0) == std::pair { std::optional<uint64_t> { 0 }, ZF });
    CHECK(evaluated(Mnemonic::Neg32R, Operands { 0x8000'0000 }, 0)
          == std::pair { std::optional<uint64_t> { 0x8000'0000 }, CF | SF | OF });
    // setcc writes the low byte only.
    CHECK(evaluated(Mnemonic::Setcc8R, Operands { 4, 0xFFFF'FF00 }, ZF).first == 0xFFFF'FF01);
}

namespace
{

/// The CPU features a vector form needs on the host: roughly by its prefix, a legacy SSE form SSE4.2 and
/// SSSE3, a VEX one AVX, an EVEX one AVX-512 F, VL, BW and DQ; and what the rows that select it require
/// (AVX-512's BITALG, VBMI and VNNI, AVX-VNNI, GFNI).
isoline::compiler::machine::CpuFeatures hostFeaturesFor(Mnemonic form)
{
    using isoline::compiler::machine::CpuFeature;
    using isoline::compiler::machine::CpuFeatures;
    auto const kind =
        isoline::compiler::x86_64::prefixRow(isoline::compiler::x86_64::encodingRow(form).prefix).kind;
    auto features = CpuFeatures {}.with(CpuFeature::Ssse3).with(CpuFeature::Sse41).with(CpuFeature::Sse42);
    if (kind == isoline::compiler::x86_64::PrefixKind::Vex)
        features = features.with(CpuFeature::Avx);
    if (kind == isoline::compiler::x86_64::PrefixKind::Evex)
        features = features.with(CpuFeature::Avx512F)
                       .with(CpuFeature::Avx512Vl)
                       .with(CpuFeature::Avx512Bw)
                       .with(CpuFeature::Avx512Dq);
    return features.with(isoline::compiler::x86_64::testing::featuresNeededBy(form));
}

} // namespace

TEST_CASE("X86_64Meanings.vectorAgreeWithTheCpu")
{
    // Every form with a vector operand and a meaning (the SIMD forms of #537, and stage 1's), run on 64
    // inputs: its XMM operands in xmm0 to xmm3 (the destination first), its General ones in rax, rdx and rbx,
    // an immediate random; what it writes, and the vector and General registers it does not, compared with
    // its meaning. A form of an opmask or a memory operand is left out (the harness has neither), as is one
    // whose meaning applies a kernel (X86_64Meanings.floatAgreeWithTheCpu's, #538); a form whose features the
    // host lacks is skipped.
    using isoline::compiler::x86_64::OperandKind;
    if (isoline::HostArchitecture != Architecture::X64)
        SKIP("the code is x86-64's");
    auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
    auto const vectors = isoline::compiler::intermediate::testing::simdTestVectors(60, 5372);
    auto state = uint64_t { 5373 };
    auto checked = 0U;
    auto skipped = 0U;
    for (auto const& row: isoline::compiler::x86_64::InstructionMeaningTable)
    {
        auto const& encoding = isoline::compiler::x86_64::encodingRow(row.mnemonic);
        auto const explicitSlots =
            encoding.slots.first(isoline::compiler::x86_64::explicitOperandsOf(encoding));
        auto const isVector = std::ranges::any_of(
            explicitSlots, [](auto const& slot) { return slot.kind == OperandKind::Vector; });
        auto const isHarnessed = std::ranges::all_of(explicitSlots, [](auto const& slot) {
            return slot.kind == OperandKind::Vector || slot.kind == OperandKind::General32
                   || slot.kind == OperandKind::General64 || slot.kind == OperandKind::Unsigned8
                   || slot.kind == OperandKind::Signed8;
        });
        auto const isInterpreted = std::ranges::all_of(row.nodes, [](auto const& node) {
            return isoline::compiler::machine::evaluateInterprets(node.op);
        });
        if (!isVector || !isHarnessed || !isInterpreted || !row.result
            || encoding.slots.size() != explicitSlots.size())
            continue;
        if (!host.containsAll(hostFeaturesFor(row.mnemonic)))
        {
            ++skipped;
            continue;
        }
        CAPTURE(encoding.name);
        auto failures = 0U;
        for (auto const sample: std::views::iota(std::size_t { 0 }, std::size_t { 64 }))
        {
            auto input = MachineState {};
            for (auto const index: std::views::iota(std::size_t { 0 }, input.vectors.size()))
            {
                auto const& vector = vectors[(sample + (index * 13)) % vectors.size()];
                input.vectors[index] = { vector.lanes[0], vector.lanes[1] };
            }
            input.registers = { splitMix(state), splitMix(state), splitMix(state), splitMix(state) };
            auto variables = std::array<BitVector, 32> {};
            auto operands = std::vector<MachineOperand> {};
            auto vectorsTaken = 0U;
            auto generalsTaken = std::size_t { 0 };
            auto destination = std::optional<std::pair<OperandKind, std::size_t>> {};
            for (auto const [index, slot]: core::views::enumerate(explicitSlots))
            {
                auto const position = static_cast<std::size_t>(index);
                if (slot.kind == OperandKind::Vector)
                {
                    auto const place = vectorsTaken++;
                    destination = destination.value_or(std::pair { slot.kind, std::size_t { place } });
                    variables[position] = BitVector { .low = input.vectors[place][0],
                                                      .high = input.vectors[place][1],
                                                      .width = 128 };
                    operands.emplace_back(RegisterOperand {
                        .name =
                            RegisterName::of(physical(static_cast<isoline::compiler::x86_64::Xmm>(place))) });
                    continue;
                }
                if (slot.kind == OperandKind::General32 || slot.kind == OperandKind::General64)
                {
                    auto const place = ExplicitPlaces[generalsTaken];
                    destination = destination.value_or(std::pair { slot.kind, place });
                    variables[position] = BitVector { .low = input.registers[place], .width = 64 };
                    operands.emplace_back(RegisterOperand {
                        .name = RegisterName::of(physical(ExplicitRegisters[generalsTaken])) });
                    ++generalsTaken;
                    continue;
                }
                auto const value = static_cast<int64_t>(splitMix(state) % 256U);
                variables[position] = BitVector { .low = static_cast<uint64_t>(value), .width = 64 };
                operands.emplace_back(Immediate { .value = value });
            }
            REQUIRE(destination.has_value());
            auto const output = executeOne(Architecture::X64, bytesOf(row.mnemonic, operands), input);
            REQUIRE(output.has_value());
            auto expected = input;
            auto const result = evaluate(row.nodes, *row.result, variables);
            if (destination->first == OperandKind::Vector)
                expected.vectors[destination->second] = { result.low, result.high };
            else
                expected.registers[destination->second] = result.low;
            if ((output->vectors != expected.vectors || output->registers != expected.registers)
                && failures++ < 3)
            {
                CAPTURE(sample,
                        input.vectors,
                        input.registers,
                        output->vectors,
                        output->registers,
                        expected.vectors);
                CHECK(false);
            }
        }
        CHECK(failures == 0);
        ++checked;
    }
    CAPTURE(checked, skipped);
    CHECK(checked > 0);
    if (skipped != 0)
        WARN(skipped << " vector forms need a CPU feature this host lacks; " << checked << " ran");
}

namespace
{

/// Whether @p kind is a General memory operand's.
bool isGeneralMemory(isoline::compiler::x86_64::OperandKind kind)
{
    using isoline::compiler::x86_64::OperandKind;
    return kind == OperandKind::Memory8 || kind == OperandKind::Memory16 || kind == OperandKind::Memory32
           || kind == OperandKind::Memory64;
}

/// Whether @p encoding is X86_64Meanings.memoryAgreeWithTheCpu's: a form with a General memory operand, every
/// other operand implicit, a General register or an 8- or 32-bit immediate, none a vector.
bool isGeneralMemoryForm(isoline::compiler::x86_64::EncodingRow const& encoding)
{
    using isoline::compiler::x86_64::OperandKind;
    using isoline::compiler::x86_64::Placement;
    auto const isTaken = [](auto const& slot) {
        return slot.placement == Placement::Implicit || isGeneralMemory(slot.kind)
               || isoline::compiler::x86_64::isRegisterKind(slot.kind) || slot.kind == OperandKind::Signed8
               || slot.kind == OperandKind::Unsigned8 || slot.kind == OperandKind::Signed32
               || slot.kind == OperandKind::Unsigned32;
    };
    return std::ranges::any_of(encoding.slots, [](auto const& slot) { return isGeneralMemory(slot.kind); })
           && std::ranges::all_of(encoding.slots, isTaken)
           && std::ranges::none_of(encoding.slots,
                                   [](auto const& slot) { return slot.kind == OperandKind::Vector; });
}

/// Where X86_64Meanings.memoryAgreeWithTheCpu's memory operand points: 16 bytes into its buffer.
constexpr auto MemoryAccessOffset = uint64_t { 16 };

/// The operands of a memory form's sample, and the register its result goes to.
struct MemoryOperands
{
    std::vector<MachineOperand> operands; ///< Its explicit operands, in order.
    std::size_t destination = 0;          ///< The register place it writes: rax, unless it defines one.
};

/// @p encoding's explicit operands for one sample: its memory operand [rcx] at the access offset, its General
/// registers rdx then rbx of @p input, an immediate drawn from @p state; each operand's value in @p
/// variables.
MemoryOperands boundMemoryOperands(isoline::compiler::x86_64::EncodingRow const& encoding,
                                   MachineState const& input,
                                   uint64_t& state,
                                   std::array<BitVector, 32>& variables)
{
    using isoline::compiler::machine::MemoryOperand;
    using isoline::compiler::machine::OperandRole;
    using isoline::compiler::x86_64::OperandKind;
    using isoline::compiler::x86_64::Placement;
    constexpr auto AccessOffset = MemoryAccessOffset;
    constexpr auto RegisterPlaces = std::array<std::size_t, 2> { 2, 3 };
    constexpr auto Registers = std::array { Gpr::Rdx, Gpr::Rbx };
    auto operands = std::vector<MachineOperand> {};
    auto registers = std::size_t { 0 };
    auto destination = std::size_t { 0 }; // rax, unless an explicit register is defined
    auto position = std::size_t { 0 };
    for (auto const& slot: encoding.slots)
    {
        if (slot.placement == Placement::Implicit)
            continue;
        if (isGeneralMemory(slot.kind))
        {
            variables[position] = BitVector { .low = AccessOffset, .width = 64 };
            operands.emplace_back(MemoryOperand { .base = RegisterName::of(physical(Gpr::Rcx)) });
        }
        else if (isoline::compiler::x86_64::isRegisterKind(slot.kind))
        {
            auto const place = RegisterPlaces[registers];
            if (slot.role != OperandRole::Use)
                destination = place;
            variables[position] = BitVector { .low = input.registers[place], .width = 64 };
            operands.emplace_back(
                RegisterOperand { .name = RegisterName::of(physical(Registers[registers])) });
            ++registers;
        }
        else
        {
            auto const value = slot.kind == OperandKind::Signed8 || slot.kind == OperandKind::Unsigned8
                                   ? static_cast<int64_t>(static_cast<int8_t>(splitMix(state)))
                                   : static_cast<int64_t>(static_cast<int32_t>(splitMix(state)));
            // An unsigned slot takes the value's bits, never a negative value, which the encoder refuses.
            auto taken = value;
            if (slot.kind == OperandKind::Unsigned32)
                taken = static_cast<int64_t>(static_cast<uint32_t>(value));
            if (slot.kind == OperandKind::Unsigned8)
                taken = static_cast<int64_t>(static_cast<uint8_t>(value));
            variables[position] = BitVector { .low = static_cast<uint64_t>(taken), .width = 64 };
            operands.emplace_back(Immediate { .value = taken });
        }
        ++position;
    }
    return { .operands = std::move(operands), .destination = destination };
}

} // namespace

TEST_CASE("X86_64Meanings.memoryAgreeWithTheCpu")
{
    // Every form with a General memory operand and a meaning (the loads and stores, the lock-prefixed
    // read-modify-writes, xadd, xchg and cmpxchg): its memory operand [rcx] 16 bytes into a buffer of random
    // bytes, its General registers rdx then rbx, rax its implicit one; an immediate drawn at random. What it
    // writes to its register (its explicit one it defines, else rax), the flags its meaning states, every
    // other register and the buffer are compared with its meaning, the buffer its memory from address 0.
    using isoline::compiler::machine::applyEffects;
    if (isoline::HostArchitecture != Architecture::X64)
        SKIP("the code is x86-64's");
    constexpr auto AccessOffset = MemoryAccessOffset;
    constexpr auto MemoryPlace = std::size_t { 1 }; // rcx
    auto state = uint64_t { 5390 };
    auto checked = 0U;
    for (auto const& row: isoline::compiler::x86_64::InstructionMeaningTable)
    {
        auto const& encoding =
            isoline::compiler::x86_64::EncodingTable[static_cast<std::size_t>(row.mnemonic)];
        if (!isGeneralMemoryForm(encoding))
            continue;
        CAPTURE(encoding.name);
        auto const writesFlags =
            std::ranges::any_of(row.flags, [](auto const& node) { return node.has_value(); });
        auto failures = 0U;
        for (auto const sample: std::views::iota(0U, 128U))
        {
            alignas(16) auto buffer = std::array<uint8_t, 64> {};
            for (auto& byte: buffer)
                byte = static_cast<uint8_t>(splitMix(state));
            auto const before = buffer;
            auto input = MachineState {};
            input.registers = { splitMix(state), 0, splitMix(state), splitMix(state) };
            // Half the samples make cmpxchg's rax the bytes it finds.
            if (sample % 2 == 0)
                std::memcpy(input.registers.data(), buffer.data() + AccessOffset, 8);
            input.registers[MemoryPlace] =
                static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(buffer.data() + AccessOffset));
            input.flags = splitMix(state) & isoline::compiler::machine::testing::X64ArithmeticFlags;
            auto variables = std::array<BitVector, 32> {};
            for (auto const& [flag, bit]: FlagBits)
                variables[flagVariableOf(flag)] = BitVector { .low = (input.flags >> bit) & 1U, .width = 1 };
            variables[implicitVariableOf(Gpr::Rax)] = BitVector { .low = input.registers[0], .width = 64 };
            auto const [operands, destination] = boundMemoryOperands(encoding, input, state, variables);
            auto const output = executeOne(Architecture::X64, bytesOf(row.mnemonic, operands), input);
            REQUIRE(output.has_value());
            auto expected = input;
            if (row.result)
                expected.registers[destination] = evaluate(row.nodes, *row.result, variables, before).low;
            auto comparedFlags =
                writesFlags ? uint64_t { 0 } : isoline::compiler::machine::testing::X64ArithmeticFlags;
            for (auto const [index, node]: core::views::enumerate(row.flags))
            {
                if (!node)
                    continue;
                auto const bit = FlagBits[static_cast<std::size_t>(index)].second;
                comparedFlags |= uint64_t { 1 } << bit;
                expected.flags = (expected.flags & ~(uint64_t { 1 } << bit))
                                 | (evaluate(row.nodes, *node, variables, before).low << bit);
            }
            auto expectedBuffer = before;
            applyEffects(row.nodes, row.effects, variables, expectedBuffer);
            if ((output->registers != expected.registers
                 || (output->flags & comparedFlags) != (expected.flags & comparedFlags)
                 || buffer != expectedBuffer)
                && failures++ < 3)
            {
                CAPTURE(sample,
                        input.registers,
                        output->registers,
                        expected.registers,
                        output->flags,
                        expected.flags);
                CHECK(false);
            }
        }
        CHECK(failures == 0);
        ++checked;
    }
    CHECK(checked >= 60);
}

TEST_CASE("X86_64Meanings.evexMaskSelectsTheFormsElements")
{
    // An EVEX form's write mask selects its destination's elements, one bit each: not always its EVEX.W's
    // (AVX512BW's bytes and words; a conversion that widens or narrows; vgf2p8affineqb's bytes under W1).
    using isoline::compiler::x86_64::encodingRow;
    using isoline::compiler::x86_64::evexElementBitsOf;
    auto const elementBitsOf = [](Mnemonic form) {
        return evexElementBitsOf(encodingRow(form).evex);
    };
    CHECK(elementBitsOf(Mnemonic::VpaddbRRR) == 8);
    CHECK(elementBitsOf(Mnemonic::VpshufbRRR) == 8);
    CHECK(elementBitsOf(Mnemonic::Vgf2p8affineqbRRRI) == 8);
    CHECK(elementBitsOf(Mnemonic::VpaddwRRR) == 16);
    CHECK(elementBitsOf(Mnemonic::VptestnmwKRR) == 16);
    CHECK(elementBitsOf(Mnemonic::VpackssdwRRR) == 16);
    CHECK(elementBitsOf(Mnemonic::VpternlogdRRRI) == 32);
    CHECK(elementBitsOf(Mnemonic::Vcvtpd2psRR) == 32);
    CHECK(elementBitsOf(Mnemonic::VpternlogqRRRI) == 64);
    CHECK(elementBitsOf(Mnemonic::Vcvtdq2pdRR) == 64);
    CHECK(elementBitsOf(Mnemonic::VpmovsxdqRR) == 64);

    // The production meanings a composition applies: a merging mask lane by lane, and a broadcast.
    using isoline::compiler::x86_64::MaskVariable;
    auto variables = std::array<BitVector, 3> {};
    variables[std::to_underlying(MaskVariable::Computed)] = { .low = ~uint64_t { 0 },
                                                              .high = ~uint64_t { 0 },
                                                              .width = 128 };
    variables[std::to_underlying(MaskVariable::Held)] = { .width = 128 };
    variables[std::to_underlying(MaskVariable::Mask)] = { .low = 0b101, .width = 64 };
    auto const merged = [&](uint8_t elementBits) {
        auto const meaning = isoline::compiler::x86_64::evexMergeMeaningOf(elementBits);
        return evaluate(meaning.nodes, meaning.root, variables);
    };
    CHECK(merged(8).low == 0xFF'00FF);
    CHECK(merged(16).low == 0xFFFF'0000'FFFF);
    CHECK(merged(32).low == 0xFFFF'FFFF);
    CHECK(merged(32).high == 0xFFFF'FFFF);
    CHECK(merged(64).low == ~uint64_t { 0 });
    CHECK(merged(64).high == 0);
    auto const element = std::array { BitVector { .low = 0x1111'1188, .width = 32 } };
    auto const broadcast =
        isoline::compiler::x86_64::evexBroadcastMeaningOf(isoline::compiler::x86_64::EvexBroadcast::Bits32);
    auto const value = evaluate(broadcast.nodes, broadcast.root, element);
    CHECK(value.low == 0x1111'1188'1111'1188);
    CHECK(value.high == 0x1111'1188'1111'1188);
}
