// SPDX-License-Identifier: Apache-2.0
// The arm64 instruction meanings (Meanings.def) held to the CPU (#536): each form encoded by the encoder, run
// on 256 inputs from the edge set by machine/testing/ExecuteOne.hpp, and its result, NZCV and the registers
// it does not write compared with what its meaning evaluates to. Run where the host runs arm64 code; a form
// of an extension the CPU lacks (FEAT_LSE's on an ARMv8.0 core) is left out, and counted.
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
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/testing/FormFeatures.hpp>
#include <isoline/compiler/arm64/testing/InstructionMeanings.hpp>
#include <isoline/compiler/intermediate/testing/SimdMeanings.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/testing/ExecuteOne.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>

using isoline::compiler::arm64::EncodeLabels;
using isoline::compiler::arm64::FlagsVariable;
using isoline::compiler::arm64::GeneralRegister;
using isoline::compiler::arm64::InstructionVariables;
using isoline::compiler::arm64::meaningOf;
using isoline::compiler::arm64::Mnemonic;
using isoline::compiler::arm64::OperandWidth;
using isoline::compiler::arm64::testing::featuresNeededBy;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::CodeBuffer;
using isoline::compiler::machine::CpuFeature;
using isoline::compiler::machine::CpuFeatures;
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

/// Whether @p row is Arm64Meanings.vectorAgreeWithTheCpu's: a form of a SIMD and floating-point register,
/// every operand a register, an immediate or a condition, whose meaning applies no kernel.
bool isVectorRegisterForm(isoline::compiler::arm64::InstructionMeaning const& row)
{
    using isoline::compiler::arm64::OperandRole;
    auto const& encoding = isoline::compiler::arm64::encodingRow(row.mnemonic);
    auto const isRegisterOrImmediate = [](auto const& slot) {
        return slot.role == OperandRole::Float || slot.role == OperandRole::GeneralOrZero
               || slot.role == OperandRole::Immediate || slot.role == OperandRole::Condition;
    };
    return std::ranges::any_of(encoding.slots,
                               [](auto const& slot) { return slot.role == OperandRole::Float; })
           && std::ranges::all_of(encoding.slots, isRegisterOrImmediate)
           && std::ranges::all_of(row.nodes, [](auto const& node) {
                  return isoline::compiler::machine::evaluateInterprets(node.op);
              });
}

/// One sample of a vector form: its code, its meaning's variables and where it writes its result.
struct VectorSample
{
    std::vector<uint8_t> bytes;                            ///< Its encoding; empty if none took.
    std::array<BitVector, InstructionVariables> variables; ///< Its operands' values.
    /// Where it writes its result: v<n> (Float) or x<n> (GeneralOrZero).
    std::optional<std::pair<isoline::compiler::arm64::OperandRole, std::size_t>> destination;
};

/// @p row's form encoded with the registers of @p input (Float ones v0 …, General ones x0 …) and immediates
/// drawn from @p state until the encoder takes them (a shift's range, a lane's, ext's index).
VectorSample encodedVectorSample(isoline::compiler::arm64::InstructionMeaning const& row,
                                 MachineState const& input,
                                 uint64_t& state)
{
    using isoline::compiler::arm64::OperandRole;
    auto const& encoding = isoline::compiler::arm64::encodingRow(row.mnemonic);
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
                    variables[encoding.slots.size()] = BitVector { .low = input.vectors[floats + 1][0],
                                                                   .high = input.vectors[floats + 1][1],
                                                                   .width = 128 };
                operands.emplace_back(
                    RegisterOperand { .name = RegisterName::of(physical(
                                          static_cast<isoline::compiler::arm64::FloatRegister>(floats))) });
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
        if (isoline::compiler::arm64::encode(row.mnemonic, operands, EncodeLabels {}, buffer).has_value())
        {
            bytes.assign(buffer.bytes().begin(), buffer.bytes().end());
            break;
        }
    }
    return { .bytes = std::move(bytes), .variables = variables, .destination = destination };
}

/// Whether @p row is Arm64Meanings.memoryAgreeWithTheCpu's: a form with a memory operand, but the pairs (ldp,
/// stp: the frame's, #541) and the literal load.
bool isMemoryForm(isoline::compiler::arm64::InstructionMeaning const& row)
{
    using isoline::compiler::arm64::Field;
    using isoline::compiler::arm64::OperandRole;
    auto const& encoding = isoline::compiler::arm64::encodingRow(row.mnemonic);
    auto const memorySlot =
        std::ranges::find(encoding.slots, OperandRole::Memory, &isoline::compiler::arm64::OperandSlot::role);
    return memorySlot != encoding.slots.end()
           && std::ranges::none_of(encoding.fields,
                                   [](auto const& use) { return use.field == Field::SecondTransfer; })
           && row.mnemonic != Mnemonic::LdrQPageOffset;
}

/// @return The fields @p row's operands encode into, in operand order.
std::vector<isoline::compiler::arm64::Field> operandFieldsOf(
    isoline::compiler::arm64::InstructionMeaning const& row)
{
    auto fields = std::vector<isoline::compiler::arm64::Field> {};
    for (auto const& use: isoline::compiler::arm64::encodingRow(row.mnemonic).fields)
        if (use.binding == isoline::compiler::arm64::FieldBinding::Operand)
            fields.push_back(use.field);
    return fields;
}

/// @return The operand a memory form @p row writes its result to: stlxr's status, casal's comparand, a load's
/// or an LSE form's transfer register; none for a form without a result.
std::optional<std::size_t> memoryDestinationOf(isoline::compiler::arm64::InstructionMeaning const& row)
{
    using isoline::compiler::arm64::Field;
    if (!row.result.has_value())
        return std::nullopt;
    auto const fields = operandFieldsOf(row);
    for (auto const wanted: { Field::Status, Field::Comparand, Field::Transfer })
        if (auto const found = std::ranges::find(fields, wanted); found != fields.end())
            return static_cast<std::size_t>(found - fields.begin());
    return std::nullopt;
}

/// What a table holds for a FormCensus to check.
struct ExpectedForms
{
    unsigned atLeast = 0;  ///< The forms it has at least, run or left out.
    unsigned gated = 0;    ///< How many of them need a feature beyond ARMv8.0's.
    CpuFeatures needed {}; ///< The features those need: on a CPU with them every form runs.
};

/// The forms of a table that ran on this CPU, and those left out because it lacks a feature they need.
class FormCensus
{
  public:
    /// Counts @p form as run or as left out, by the features it needs and this CPU's own, uncapped: a test
    /// build's cap limits what is selected, not what the CPU runs.
    /// @return Whether this CPU runs @p form.
    [[nodiscard]] bool admits(Mnemonic form)
    {
        auto const isRunnable = _host.containsAll(featuresNeededBy(form));
        ++(isRunnable ? _ran : _leftOut);
        return isRunnable;
    }

    /// Checks that every form of the table ran on a CPU with the features they need, and every form but the
    /// gated ones on one without; says so where some were left out.
    void check(ExpectedForms const& expected) const
    {
        CAPTURE(_ran, _leftOut);
        CHECK(_ran + _leftOut >= expected.atLeast);
        CHECK(_leftOut == (_host.containsAll(expected.needed) ? 0U : expected.gated));
        if (_leftOut != 0)
            WARN(_leftOut << " forms need a CPU feature this host lacks; " << _ran << " ran");
    }

  private:
    CpuFeatures _host = isoline::execution::UncappedHostCpuFeatureProbe {}.features();
    unsigned _ran = 0;     ///< The forms that ran.
    unsigned _leftOut = 0; ///< The forms whose features this CPU lacks.
};

/// The memory forms of FEAT_LSE: ldaddal, ldclral, ldeoral, ldsetal, swpal and casal, of four widths each.
constexpr auto LseForms = 24U;

} // namespace

TEST_CASE("Arm64Meanings.formsNeedWhatTheirSelectionRowsRequire")
{
    // What the executed cases leave out on a CPU without a feature, on any host: of the forms with a meaning,
    // exactly FEAT_LSE's, which its selection rows require; not the baseline forms those rows emit beside
    // them (the address's add, the operand's transform, casal's copy), nor the LL/SC loop's, which no
    // selection row emits.
    auto const lse = CpuFeatures {}.with(CpuFeature::Lse);
    auto gated = 0U;
    for (auto const& row: isoline::compiler::arm64::InstructionMeaningTable)
    {
        auto const needed = featuresNeededBy(row.mnemonic);
        if (needed == CpuFeatures {})
            continue;
        CAPTURE(isoline::compiler::arm64::encodingRow(row.mnemonic).name);
        CHECK(needed == lse);
        CHECK(isMemoryForm(row));
        ++gated;
    }
    CHECK(gated == LseForms);
    for (auto const form: { Mnemonic::LdaddalB, Mnemonic::LdclralH, Mnemonic::SwpalW, Mnemonic::CasalX })
        CHECK(featuresNeededBy(form) == lse);
    for (auto const form: { Mnemonic::CntW, Mnemonic::CntX, Mnemonic::CtzW, Mnemonic::CtzX })
        CHECK(featuresNeededBy(form) == CpuFeatures {}.with(CpuFeature::Cssc));
    for (auto const form:
         { Mnemonic::OrrX, Mnemonic::SubX, Mnemonic::OrnW, Mnemonic::LdaxrB, Mnemonic::StlxrX })
        CHECK(featuresNeededBy(form) == CpuFeatures {});
}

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
    auto census = FormCensus {};
    for (auto const& row: isoline::compiler::arm64::InstructionMeaningTable)
    {
        auto const& encoding = isoline::compiler::arm64::encodingRow(row.mnemonic);
        if (!isVectorRegisterForm(row) || !census.admits(row.mnemonic))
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
            auto [bytes, variables, destination] = encodedVectorSample(row, input, state);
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
    }
    census.check({ .atLeast = 131, .gated = 0, .needed = {} });
}

TEST_CASE("Arm64Meanings.memoryAgreeWithTheCpu")
{
    // Every form with a memory operand and a meaning but the pairs (ldp, stp: the frame's, #541) and the
    // literal load: its memory operand [x1] (and [x1, x2] where the form takes an index, x2 0) 16 bytes into
    // a buffer of random bytes, its General registers x0 then x3, its Float one v0. What it writes to its
    // destination (a load's transfer register, stlxr's status, casal's comparand, an LSE form's transfer
    // register), every other register and the buffer are compared with its meaning, the buffer its memory
    // from address 0. stlxr runs with no reservation, so its monitor's verdict is 0.
    // FEAT_LSE's forms run where the CPU has it.
    using isoline::compiler::arm64::Field;
    using isoline::compiler::arm64::FloatRegister;
    using isoline::compiler::arm64::OperandRole;
    using isoline::compiler::machine::applyEffects;
    using isoline::compiler::machine::MemoryOperand;
    if (isoline::HostArchitecture != Architecture::Arm64)
        SKIP("the code is arm64's");
    constexpr auto AccessOffset = uint64_t { 16 };
    auto state = uint64_t { 5400 };
    auto census = FormCensus {};
    for (auto const& row: isoline::compiler::arm64::InstructionMeaningTable)
    {
        auto const& encoding = isoline::compiler::arm64::encodingRow(row.mnemonic);
        if (!isMemoryForm(row) || !census.admits(row.mnemonic))
            continue;
        CAPTURE(encoding.name);
        auto const operandFields = operandFieldsOf(row);
        auto const isIndexed = std::ranges::find(operandFields, Field::SecondSource) != operandFields.end()
                               && encoding.slots.size() == 2;
        auto const destination = memoryDestinationOf(row);
        auto failures = 0U;
        for (auto const sample: std::views::iota(0U, 64U))
        {
            alignas(16) auto buffer = std::array<uint8_t, 64> {};
            for (auto& byte: buffer)
                byte = static_cast<uint8_t>(splitMix(state));
            // Half the samples make a compare-exchange's comparand the bytes it finds.
            auto const before = buffer;
            auto input = MachineState {};
            input.registers = { splitMix(state), 0, 0, splitMix(state) };
            if (sample % 2 == 0)
                std::memcpy(input.registers.data(), buffer.data() + AccessOffset, 8);
            input.registers[1] =
                static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(buffer.data() + AccessOffset));
            input.vectors[0] = { splitMix(state), splitMix(state) };
            input.flags = (splitMix(state) & 0xFU) << 28U;
            auto variables = std::array<BitVector, InstructionVariables + 1> {};
            variables[FlagsVariable] = BitVector { .low = input.flags >> 28U, .width = 4 };
            auto operands = std::vector<MachineOperand> {};
            auto generals = std::array { std::size_t { 0 }, std::size_t { 3 } };
            auto nextGeneral = std::size_t { 0 };
            auto registerOf = std::vector<std::optional<std::size_t>> {};
            for (auto const [index, slot]: core::views::enumerate(encoding.slots))
            {
                auto const position = static_cast<std::size_t>(index);
                if (slot.role == OperandRole::Memory)
                {
                    variables[position] = BitVector { .low = AccessOffset, .width = 64 };
                    auto memoryOperand =
                        MemoryOperand { .base = RegisterName::of(physical(GeneralRegister::X1)) };
                    if (isIndexed)
                        memoryOperand.index = RegisterName::of(physical(GeneralRegister::X2));
                    operands.emplace_back(memoryOperand);
                    registerOf.emplace_back(std::nullopt);
                    continue;
                }
                if (slot.role == OperandRole::Float)
                {
                    variables[position] =
                        BitVector { .low = input.vectors[0][0], .high = input.vectors[0][1], .width = 128 };
                    operands.emplace_back(RegisterOperand {
                        .name = RegisterName::of(physical(static_cast<FloatRegister>(0))) });
                    registerOf.emplace_back(std::nullopt);
                    continue;
                }
                REQUIRE(slot.role == OperandRole::GeneralOrZero);
                REQUIRE(nextGeneral < generals.size());
                auto const reg = generals[nextGeneral++];
                variables[position] = BitVector { .low = input.registers[reg], .width = 64 };
                operands.emplace_back(RegisterOperand {
                    .name = RegisterName::of(physical(static_cast<GeneralRegister>(reg))) });
                registerOf.emplace_back(reg);
            }
            auto const output = executeOne(Architecture::Arm64, bytesOf(row.mnemonic, operands), input);
            REQUIRE(output.has_value());
            auto expected = input;
            if (row.result.has_value())
            {
                REQUIRE(destination.has_value());
                auto const value = evaluate(row.nodes, *row.result, variables, before);
                if (registerOf[*destination].has_value())
                    expected.registers[*registerOf[*destination]] = value.low;
                else
                    expected.vectors[0] = { value.low, value.high };
            }
            auto expectedBuffer = before;
            applyEffects(row.nodes, row.effects, variables, expectedBuffer);
            if ((output->registers != expected.registers || output->vectors != expected.vectors
                 || output->flags != expected.flags || buffer != expectedBuffer)
                && failures++ < 3)
            {
                CAPTURE(sample,
                        input.registers,
                        output->registers,
                        expected.registers,
                        before,
                        buffer,
                        expectedBuffer);
                CHECK(false);
            }
        }
        CHECK(failures == 0);
    }
    census.check({ .atLeast = 90, .gated = LseForms, .needed = CpuFeatures {}.with(CpuFeature::Lse) });
}
