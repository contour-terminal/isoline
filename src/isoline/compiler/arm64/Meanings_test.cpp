// SPDX-License-Identifier: Apache-2.0
// The arm64 instruction meanings (Meanings.def) held to the CPU (#536): each form encoded by the encoder, run
// on 256 inputs from the edge set by machine/testing/ExecuteOne.hpp, and its result, NZCV and the registers
// it does not write compared with what its meaning evaluates to. Run where the host runs arm64 code.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <vector>

#include <isoline/HostArchitecture.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/InstructionMeanings.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/intermediate/testing/SimdMeanings.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/testing/ExecuteOne.hpp>

using isoline::compiler::arm64::EncodeLabels;
using isoline::compiler::arm64::FlagsVariable;
using isoline::compiler::arm64::GeneralRegister;
using isoline::compiler::arm64::InstructionVariables;
using isoline::compiler::arm64::meaningOf;
using isoline::compiler::arm64::Mnemonic;
using isoline::compiler::arm64::OperandWidth;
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

namespace
{

/// What an operand of a form is, and which values a sample gives it.
enum class Slot : uint8_t
{
    Register,         ///< The next of x0 … x3.
    Immediate12,      ///< An add or sub's 12-bit immediate.
    Shift12,          ///< Whether it is shifted by 12.
    ShiftType,        ///< lsl, lsr or asr.
    LogicalShiftType, ///< lsl, lsr, asr or ror.
    Amount,           ///< A shift amount or bit position below the width.
    Logical,          ///< A logical immediate of the width.
    Condition,        ///< A condition code, al and nv included.
};

/// The operands of a form's shape, in its encoding row's order.
enum class Shape : uint8_t
{
    TwoRegisters,
    ThreeRegisters,
    FourRegisters,
    Select,
    ArithmeticImmediate,
    LogicalImmediate,
    ArithmeticShifted,
    LogicalShifted,
    Bitfield,
    Extract,
};

/// The slots of @p shape.
std::vector<Slot> slotsOf(Shape shape)
{
    using enum Slot;
    switch (shape)
    {
        case Shape::TwoRegisters: return { Register, Register };
        case Shape::ThreeRegisters: return { Register, Register, Register };
        case Shape::FourRegisters: return { Register, Register, Register, Register };
        case Shape::Select: return { Register, Register, Register, Condition };
        case Shape::ArithmeticImmediate: return { Register, Register, Immediate12, Shift12 };
        case Shape::LogicalImmediate: return { Register, Register, Logical };
        case Shape::ArithmeticShifted: return { Register, Register, Register, ShiftType, Amount };
        case Shape::LogicalShifted: return { Register, Register, Register, LogicalShiftType, Amount };
        case Shape::Bitfield: return { Register, Register, Amount, Amount };
        case Shape::Extract: return { Register, Register, Register, Amount };
    }
    return {};
}

/// A form whose meaning is held to the CPU.
struct ExecutedForm
{
    Mnemonic mnemonic;
    Shape shape;
    uint8_t width; ///< Its operand width: 32 or 64.
};

// clang-format off
#define ISOLINE_BOTH_WIDTHS(Name, Form) { Mnemonic::Name##W, Shape::Form, 32 }, { Mnemonic::Name##X, Shape::Form, 64 }
constexpr auto ExecutedForms = std::to_array<ExecutedForm>({
    ISOLINE_BOTH_WIDTHS(Add, ThreeRegisters), ISOLINE_BOTH_WIDTHS(Sub, ThreeRegisters),
    ISOLINE_BOTH_WIDTHS(Adds, ThreeRegisters), ISOLINE_BOTH_WIDTHS(Subs, ThreeRegisters),
    ISOLINE_BOTH_WIDTHS(And, ThreeRegisters), ISOLINE_BOTH_WIDTHS(Orr, ThreeRegisters),
    ISOLINE_BOTH_WIDTHS(Eor, ThreeRegisters), ISOLINE_BOTH_WIDTHS(Orn, ThreeRegisters),
    ISOLINE_BOTH_WIDTHS(Ands, ThreeRegisters),
    ISOLINE_BOTH_WIDTHS(AddImmediate, ArithmeticImmediate), ISOLINE_BOTH_WIDTHS(SubImmediate, ArithmeticImmediate),
    ISOLINE_BOTH_WIDTHS(AddsImmediate, ArithmeticImmediate), ISOLINE_BOTH_WIDTHS(SubsImmediate, ArithmeticImmediate),
    ISOLINE_BOTH_WIDTHS(AndImmediate, LogicalImmediate), ISOLINE_BOTH_WIDTHS(OrrImmediate, LogicalImmediate),
    ISOLINE_BOTH_WIDTHS(EorImmediate, LogicalImmediate), ISOLINE_BOTH_WIDTHS(AndsImmediate, LogicalImmediate),
    ISOLINE_BOTH_WIDTHS(AddShifted, ArithmeticShifted), ISOLINE_BOTH_WIDTHS(SubShifted, ArithmeticShifted),
    ISOLINE_BOTH_WIDTHS(AddsShifted, ArithmeticShifted), ISOLINE_BOTH_WIDTHS(SubsShifted, ArithmeticShifted),
    ISOLINE_BOTH_WIDTHS(AndShifted, LogicalShifted), ISOLINE_BOTH_WIDTHS(OrrShifted, LogicalShifted),
    ISOLINE_BOTH_WIDTHS(EorShifted, LogicalShifted), ISOLINE_BOTH_WIDTHS(AndsShifted, LogicalShifted),
    ISOLINE_BOTH_WIDTHS(Madd, FourRegisters), ISOLINE_BOTH_WIDTHS(Msub, FourRegisters),
    ISOLINE_BOTH_WIDTHS(Udiv, ThreeRegisters), ISOLINE_BOTH_WIDTHS(Sdiv, ThreeRegisters),
    ISOLINE_BOTH_WIDTHS(Lslv, ThreeRegisters), ISOLINE_BOTH_WIDTHS(Lsrv, ThreeRegisters),
    ISOLINE_BOTH_WIDTHS(Asrv, ThreeRegisters), ISOLINE_BOTH_WIDTHS(Rorv, ThreeRegisters),
    ISOLINE_BOTH_WIDTHS(Clz, TwoRegisters), ISOLINE_BOTH_WIDTHS(Rbit, TwoRegisters),
    ISOLINE_BOTH_WIDTHS(Csel, Select), ISOLINE_BOTH_WIDTHS(Csinc, Select),
    ISOLINE_BOTH_WIDTHS(Csinv, Select), ISOLINE_BOTH_WIDTHS(Csneg, Select),
    ISOLINE_BOTH_WIDTHS(Ubfm, Bitfield), ISOLINE_BOTH_WIDTHS(Sbfm, Bitfield),
    ISOLINE_BOTH_WIDTHS(Extr, Extract),
    { Mnemonic::AdcX, Shape::ThreeRegisters, 64 }, { Mnemonic::SbcX, Shape::ThreeRegisters, 64 },
    { Mnemonic::UmulhX, Shape::ThreeRegisters, 64 }, { Mnemonic::SmulhX, Shape::ThreeRegisters, 64 },
});
#undef ISOLINE_BOTH_WIDTHS
// clang-format on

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
int64_t immediateOf(Slot slot, uint8_t width, uint64_t random)
{
    switch (slot)
    {
        case Slot::Immediate12:
            return static_cast<int64_t>(
                std::array<uint64_t, 4> { 0, 1, 0xFFF, random & 0xFFFU }[random >> 62U]);
        case Slot::Shift12: return static_cast<int64_t>(random & 1U);
        case Slot::ShiftType: return static_cast<int64_t>(random % 3U);
        case Slot::LogicalShiftType: return static_cast<int64_t>(random % 4U);
        case Slot::Amount: return static_cast<int64_t>(random % width);
        case Slot::Logical: {
            auto const table = isoline::compiler::arm64::logicalImmediates(width == 32 ? OperandWidth::W32
                                                                                       : OperandWidth::X64);
            return static_cast<int64_t>(table[random % table.size()].value);
        }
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
    REQUIRE(isoline::compiler::arm64::encode(mnemonic, operands, EncodeLabels {}, buffer).has_value());
    return { buffer.bytes().begin(), buffer.bytes().end() };
}

} // namespace

TEST_CASE("Arm64Meanings.agreeWithTheCpu")
{
    if (isoline::HostArchitecture != Architecture::Arm64)
        SKIP("the code is arm64's");
    auto const edges = edgeSet();
    REQUIRE(edges.size() == 64);
    constexpr auto Registers =
        std::array { GeneralRegister::X0, GeneralRegister::X1, GeneralRegister::X2, GeneralRegister::X3 };
    auto state = uint64_t { 536 };
    for (auto const& form: ExecutedForms)
    {
        auto const meaning = meaningOf(form.mnemonic);
        CAPTURE(isoline::compiler::arm64::EncodingTable[static_cast<std::size_t>(form.mnemonic)].name);
        REQUIRE(meaning.has_value());
        auto const slots = slotsOf(form.shape);
        auto failures = 0U;
        for (auto const sample: std::views::iota(0U, 256U))
        {
            auto input = MachineState {};
            input.registers = { splitMix(state),
                                edges[sample % 64],
                                edges[((sample / 4) + (sample * 5)) % 64],
                                edges[((sample * 11) + 7) % 64] };
            input.flags = (splitMix(state) & 0xFU) << 28U;
            auto variables = std::array<BitVector, InstructionVariables> {};
            variables[FlagsVariable] = BitVector { .low = input.flags >> 28U, .width = 4 };
            auto operands = std::vector<MachineOperand> {};
            auto nextRegister = std::size_t { 0 };
            for (auto const [index, slot]: core::views::enumerate(slots))
            {
                auto const position = static_cast<std::size_t>(index);
                if (slot == Slot::Register)
                {
                    variables[position] = BitVector { .low = input.registers[nextRegister], .width = 64 };
                    operands.emplace_back(
                        RegisterOperand { .name = RegisterName::of(physical(Registers[nextRegister])) });
                    ++nextRegister;
                    continue;
                }
                auto const value = immediateOf(slot, form.width, splitMix(state));
                variables[position] = BitVector { .low = static_cast<uint64_t>(value), .width = 64 };
                operands.emplace_back(Immediate { .value = value });
            }
            auto const output = executeOne(Architecture::Arm64, bytesOf(form.mnemonic, operands), input);
            REQUIRE(output.has_value());
            auto expected = input;
            if (meaning->result)
                expected.registers[0] = evaluate(meaning->nodes, *meaning->result, variables).low;
            if (meaning->flags)
                expected.flags = evaluate(meaning->nodes, *meaning->flags, variables).low << 28U;
            if ((output->registers != expected.registers || output->flags != expected.flags)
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
}

TEST_CASE("Arm64Meanings.vectorAgreeWithTheCpu")
{
    // Every form with a SIMD and floating-point register operand and a meaning (the NEON forms of #537, and
    // stage 1's), run on 128 inputs: its Float registers in v0 to v3 (the destination first), its General
    // ones in x0 to x3, an immediate drawn until the encoder takes it (a shift's range, a lane's, ext's
    // index); what it writes, every vector and General register and NZCV compared with its meaning. A form
    // whose meaning applies a kernel is Arm64Meanings.floatAgreeWithTheCpu's (#538).
    using isoline::compiler::arm64::OperandRole;
    if (isoline::HostArchitecture != Architecture::Arm64)
        SKIP("the code is arm64's");
    auto const vectors = isoline::compiler::intermediate::testing::simdTestVectors(60, 5376);
    auto state = uint64_t { 5377 };
    auto checked = 0U;
    for (auto const& row: isoline::compiler::arm64::InstructionMeaningTable)
    {
        auto const& encoding = isoline::compiler::arm64::encodingRow(row.mnemonic);
        auto const isRegisterOrImmediate = [](auto const& slot) {
            return slot.role == OperandRole::Float || slot.role == OperandRole::GeneralOrZero
                   || slot.role == OperandRole::Immediate || slot.role == OperandRole::Condition;
        };
        if (std::ranges::none_of(encoding.slots,
                                 [](auto const& slot) { return slot.role == OperandRole::Float; })
            || !std::ranges::all_of(encoding.slots, isRegisterOrImmediate)
            || !std::ranges::all_of(row.nodes, [](auto const& node) {
                   return isoline::compiler::machine::evaluateInterprets(node.op);
               }))
            continue;
        CAPTURE(encoding.name);
        auto failures = 0U;
        for (auto const sample: std::views::iota(std::size_t { 0 }, std::size_t { 128 }))
        {
            auto input = MachineState {};
            for (auto const index: std::views::iota(std::size_t { 0 }, input.vectors.size()))
            {
                auto const& vector = vectors[(sample + (index * 13)) % vectors.size()];
                input.vectors[index] = { vector.lanes[0], vector.lanes[1] };
            }
            input.registers = { splitMix(state), splitMix(state), splitMix(state), splitMix(state) };
            input.flags = (splitMix(state) & 0xFU) << 28U;
            auto bytes = std::vector<uint8_t> {};
            auto variables = std::array<BitVector, InstructionVariables> {};
            auto destination = std::optional<std::pair<OperandRole, std::size_t>> {};
            for (auto const attempt: std::views::iota(0U, 512U))
            {
                auto operands = std::vector<MachineOperand> {};
                auto floats = std::size_t { 0 };
                auto generals = std::size_t { 0 };
                destination.reset();
                for (auto const [index, slot]: core::views::enumerate(encoding.slots))
                {
                    auto const position = static_cast<std::size_t>(index);
                    if (slot.role == OperandRole::Float)
                    {
                        destination = destination.value_or(std::pair { slot.role, floats });
                        variables[position] = BitVector { .low = input.vectors[floats][0],
                                                          .high = input.vectors[floats][1],
                                                          .width = 128 };
                        // A table of two registers reads the next one too, unnamed: the meaning's operand
                        // after the explicit ones (TblTwoRegisters).
                        if (slot.view == isoline::compiler::arm64::RegisterView::TableOfTwo)
                            variables[encoding.slots.size()] =
                                BitVector { .low = input.vectors[floats + 1][0],
                                            .high = input.vectors[floats + 1][1],
                                            .width = 128 };
                        operands.emplace_back(RegisterOperand {
                            .name = RegisterName::of(
                                physical(static_cast<isoline::compiler::arm64::FloatRegister>(floats))) });
                        ++floats;
                        continue;
                    }
                    if (slot.role == OperandRole::GeneralOrZero)
                    {
                        destination = destination.value_or(std::pair { slot.role, generals });
                        variables[position] = BitVector { .low = input.registers[generals], .width = 64 };
                        operands.emplace_back(RegisterOperand {
                            .name = RegisterName::of(physical(static_cast<GeneralRegister>(generals))) });
                        ++generals;
                        continue;
                    }
                    auto const value = static_cast<int64_t>(splitMix(state) % (attempt < 256 ? 17U : 65U));
                    variables[position] = BitVector { .low = static_cast<uint64_t>(value), .width = 64 };
                    operands.emplace_back(Immediate { .value = value });
                }
                auto memory = std::pmr::monotonic_buffer_resource {};
                auto buffer = CodeBuffer { memory };
                if (isoline::compiler::arm64::encode(row.mnemonic, operands, EncodeLabels {}, buffer)
                        .has_value())
                {
                    bytes.assign(buffer.bytes().begin(), buffer.bytes().end());
                    break;
                }
            }
            REQUIRE_FALSE(bytes.empty());
            REQUIRE(destination.has_value());
            variables[FlagsVariable] = BitVector { .low = input.flags >> 28U, .width = 4 };
            auto const output = executeOne(Architecture::Arm64, bytes, input);
            REQUIRE(output.has_value());
            auto expected = input;
            if (row.result)
            {
                auto const result = evaluate(row.nodes, *row.result, variables);
                if (destination->first == OperandRole::Float)
                    expected.vectors[destination->second] = { result.low, result.high };
                else
                    expected.registers[destination->second] = result.low;
            }
            if (row.flags)
                expected.flags = evaluate(row.nodes, *row.flags, variables).low << 28U;
            if ((output->vectors != expected.vectors || output->registers != expected.registers
                 || output->flags != expected.flags)
                && failures++ < 3)
            {
                CAPTURE(sample,
                        input.vectors,
                        output->vectors,
                        expected.vectors,
                        input.registers,
                        output->registers);
                CHECK(false);
            }
        }
        CHECK(failures == 0);
        ++checked;
    }
    CHECK(checked > 130);
}
