// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/VectorSequences.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/SimdOperations.hpp>
#include <isoline/compiler/machine/MachineVerifier.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/compiler/translation/NumericRules.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>

namespace
{

using isoline::binary::FuncType;
using isoline::binary::ValueType;
using isoline::binary::testing::code;
using isoline::binary::testing::drop;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::i64Const;
using isoline::binary::testing::localGet;
using isoline::compiler::CompileErrorCode;
using isoline::compiler::arm64::AtomicInstructions;
using isoline::compiler::arm64::ConditionCode;
using isoline::compiler::arm64::EmitterKind;
using isoline::compiler::arm64::encodingRow;
using isoline::compiler::arm64::inverse;
using isoline::compiler::arm64::isSelectionTableComplete;
using isoline::compiler::arm64::Mnemonic;
using isoline::compiler::arm64::opcodeOf;
using isoline::compiler::arm64::Pseudo;
using isoline::compiler::arm64::rowsByOperation;
using isoline::compiler::arm64::RowsByOperation;
using isoline::compiler::arm64::SelectionRow;
using isoline::compiler::arm64::SelectionRowCount;
using isoline::compiler::arm64::SelectionTable;
using isoline::compiler::arm64::VectorSequence;
using isoline::compiler::arm64::testing::AllFeatures;
using isoline::compiler::arm64::testing::FrameRewrite;
using isoline::compiler::arm64::testing::instructionsOf;
using isoline::compiler::arm64::testing::namesOf;
using isoline::compiler::arm64::testing::SelectedInstruction;
using isoline::compiler::arm64::testing::SelectionOptions;
using isoline::compiler::arm64::testing::selectOf;
using isoline::compiler::arm64::testing::trySelect;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::translation::testing::Bytes;
using isoline::compiler::translation::testing::ModuleBuilder;
using isoline::compiler::translation::testing::ofParameters;
using isoline::compiler::translation::testing::opcodeBytes;
using MachineCpuFeatures = isoline::compiler::machine::CpuFeatures;
using isoline::compiler::machine::MachineOperand;

constexpr auto I32 = isoline::binary::I32;
constexpr auto I64 = isoline::binary::I64;
constexpr auto F32 = isoline::binary::F32;
constexpr auto F64 = isoline::binary::F64;

/// An if with an empty body: a branch on the value on the stack.
Bytes ifEmpty()
{
    return { 0x04, 0x40, 0x0B };
}

/// select.
Bytes select()
{
    return { 0x1B };
}

/// local.tee @p index.
Bytes localTee(uint8_t index)
{
    return { 0x22, index };
}

/// f32.const of @p bits.
Bytes f32Const(uint32_t bits)
{
    auto bytes = Bytes { 0x43 };
    for (auto const shift: { 0U, 8U, 16U, 24U })
        bytes.push_back(static_cast<uint8_t>(bits >> shift));
    return bytes;
}

/// f64.const of @p bits.
Bytes f64Const(uint64_t bits)
{
    auto bytes = Bytes { 0x44 };
    for (auto const shift: std::views::iota(0U, 8U))
        bytes.push_back(static_cast<uint8_t>(bits >> (shift * 8)));
    return bytes;
}

/// A module of one function (param @p first, @p second, i32) with @p body and no results.
ModuleBuilder moduleOf(ValueType first, ValueType second, Bytes const& body)
{
    return isoline::compiler::translation::testing::oneFunction(
        FuncType { .params = { first, second, I32 }, .results = {} }, {}, body);
}

/// The value type of an operand type.
ValueType valueTypeOf(isoline::compiler::intermediate::OperandType type)
{
    using isoline::compiler::intermediate::OperandType;
    switch (type)
    {
        case OperandType::I32: return I32;
        case OperandType::I64: return I64;
        case OperandType::F32: return F32;
        default: return F64;
    }
}

/// The instructions of @p function named @p name.
std::vector<SelectedInstruction> named(std::vector<SelectedInstruction> const& instructions,
                                       std::string_view name)
{
    auto found = std::vector<SelectedInstruction> {};
    for (auto const& instruction: instructions)
        if (instruction.name == name)
            found.push_back(instruction);
    return found;
}

/// The value of immediate operand @p position of @p instruction.
int64_t immediateAt(SelectedInstruction const& instruction, std::size_t position)
{
    REQUIRE(position < instruction.operands.size());
    auto const* value = std::get_if<isoline::compiler::machine::Immediate>(&instruction.operands[position]);
    REQUIRE(value != nullptr);
    return value->value;
}

/// Whether register operand @p position of @p instruction is the zero register.
bool isZeroRegisterAt(SelectedInstruction const& instruction, std::size_t position)
{
    auto const* reg =
        std::get_if<isoline::compiler::machine::RegisterOperand>(&instruction.operands[position]);
    return reg != nullptr
           && reg->name
                  == isoline::compiler::machine::RegisterName::of(
                      isoline::compiler::arm64::physical(isoline::compiler::arm64::GeneralRegister::Zero));
}

/// The register of operand @p position of @p instruction.
isoline::compiler::machine::RegisterName registerAt(SelectedInstruction const& instruction,
                                                    std::size_t position)
{
    REQUIRE(position < instruction.operands.size());
    auto const* reg =
        std::get_if<isoline::compiler::machine::RegisterOperand>(&instruction.operands[position]);
    REQUIRE(reg != nullptr);
    return reg->name;
}

/// Whether @p names contains @p name.
bool contains(std::vector<std::string_view> const& names, std::string_view name)
{
    return std::ranges::find(names, name) != names.end();
}

/// @p names joined by spaces, for a failure's message.
std::string joined(std::vector<std::string_view> const& names)
{
    auto text = std::string {};
    for (auto const name: names)
        text += std::string { name } + ' ';
    return text;
}

/// One example of selection: a module and how it is selected.
struct Example
{
    std::string name;         ///< What it is.
    ModuleBuilder module {};  ///< Its module; function 0 is selected.
    SelectionOptions options; ///< How.
    std::string_view wat {};  ///< Its module as text instead, when there is one.
};

/// Every numeric operation with rows: of a local; of two locals, a local and several constants, and as a
/// comparison into a branch and a select; at the baseline and with every feature.
std::vector<Example> numericExamples()
{
    auto result = std::vector<Example> {};
    for (auto const features: { MachineCpuFeatures {}, AllFeatures })
        for (auto const& info: isoline::binary::OpcodeTable)
        {
            auto const operation = isoline::compiler::translation::numericOperationOf(info.opcode);
            if (!operation)
                continue;
            auto const& range = RowsByOperation[static_cast<std::size_t>(*operation)];
            if (range.begin == range.end)
                continue;
            auto const operands = isoline::compiler::intermediate::operandSignatureRow(
                                      isoline::compiler::intermediate::operationRow(*operation).operands)
                                      .fixed();
            auto const name = std::string { info.text };
            auto const op = opcodeBytes(info.opcode);
            auto const options = SelectionOptions { .features = features };
            if (operands.empty())
                continue; // a constant: its own examples below
            if (isoline::binary::signatureInfo(info.signature).resultCount != 1)
            {
                // Wide arithmetic: of its parameters, each of its results dropped.
                result.push_back(Example {
                    .name = name + " of locals", .module = ofParameters(info), .options = options });
                // A 128-bit add's or sub's second high half the constant 0: ZeroSecondHigh.
                if (operands.size() == 4)
                    result.push_back(Example {
                        .name = name + " of a widened addend",
                        .module = moduleOf(
                            I64,
                            I64,
                            code({ localGet(0), localGet(1), localGet(0), i64Const(0), op, drop(), drop() })),
                        .options = options });
                continue;
            }
            auto const type = valueTypeOf(operands[0]);
            if (operands.size() == 1)
            {
                result.push_back(Example { .name = name + " of a local",
                                           .module = moduleOf(type, type, code({ localGet(0), op, drop() })),
                                           .options = options });
                continue;
            }
            result.push_back(
                Example { .name = name + " of two locals",
                          .module = moduleOf(type, type, code({ localGet(0), localGet(1), op, drop() })),
                          .options = options });
            auto const isI32 = operands[0] == isoline::compiler::intermediate::OperandType::I32;
            // Its result an I32 (a comparison's, or an I32 operation's), on which a branch and a select may
            // test.
            auto const isCondition = isI32
                                     || isoline::compiler::intermediate::operationRow(*operation).result
                                            == isoline::compiler::intermediate::ResultRule::I32;
            auto const isInteger = isI32 || operands[0] == isoline::compiler::intermediate::OperandType::I64;
            if (!isInteger)
            {
                if (!isCondition)
                    continue;
                for (auto const& right: { localGet(1), localGet(0) })
                {
                    result.push_back(
                        Example { .name = name + " into a branch",
                                  .module = moduleOf(type, type, code({ localGet(0), right, op, ifEmpty() })),
                                  .options = options });
                    result.push_back(Example {
                        .name = name + " into a select",
                        .module = moduleOf(
                            type,
                            type,
                            code({ localGet(2), localGet(2), localGet(0), right, op, select(), drop() })),
                        .options = options });
                }
                continue;
            }
            for (auto const constant:
                 { int64_t { 7 }, int64_t { 4096 }, int64_t { -8 }, int64_t { 0xFF00 }, int64_t { 33 } })
            {
                auto const right = isI32 ? i32Const(static_cast<int32_t>(constant)) : i64Const(constant);
                result.push_back(
                    Example { .name = name + " of a constant",
                              .module = moduleOf(type, type, code({ localGet(0), right, op, drop() })),
                              .options = options });
                if (!isCondition)
                    continue;
                result.push_back(
                    Example { .name = name + " into a branch",
                              .module = moduleOf(type, type, code({ localGet(0), right, op, ifEmpty() })),
                              .options = options });
                result.push_back(Example {
                    .name = name + " into a select",
                    .module = moduleOf(
                        type,
                        type,
                        code({ localGet(2), localGet(2), localGet(0), right, op, select(), drop() })),
                    .options = options });
            }
            if (isCondition)
                result.push_back(Example {
                    .name = name + " into a branch",
                    .module = moduleOf(type, type, code({ localGet(0), localGet(1), op, ifEmpty() })),
                    .options = options });
        }
    return result;
}

/// The folding shapes: shifted operands, products, bit and zero tests; branches and selects on a local;
/// constants in registers.
std::vector<Example> foldingExamples()
{
    auto result = std::vector<Example> {};
    for (auto const& [width, constant, shl, add, sub, mul, andOp, eqz, ne]: { std::tuple { I32,
                                                                                           i32Const(3),
                                                                                           Bytes { 0x74 },
                                                                                           Bytes { 0x6A },
                                                                                           Bytes { 0x6B },
                                                                                           Bytes { 0x6C },
                                                                                           Bytes { 0x71 },
                                                                                           Bytes { 0x45 },
                                                                                           Bytes { 0x47 } },
                                                                              std::tuple { I64,
                                                                                           i64Const(3),
                                                                                           Bytes { 0x86 },
                                                                                           Bytes { 0x7C },
                                                                                           Bytes { 0x7D },
                                                                                           Bytes { 0x7E },
                                                                                           Bytes { 0x83 },
                                                                                           Bytes { 0x50 },
                                                                                           Bytes { 0x52 } } })
    {
        auto const isI32 = width == I32;
        auto const zero = isI32 ? i32Const(0) : i64Const(0);
        auto const bit = isI32 ? i32Const(16) : i64Const(int64_t { 1 } << 40);
        result.push_back(Example {
            .name = "add of a shifted local",
            .module = moduleOf(width, width, code({ localGet(0), localGet(1), constant, shl, add, drop() })),
            .options = {} });
        result.push_back(Example {
            .name = "sub of a shifted local",
            .module = moduleOf(width, width, code({ localGet(0), localGet(1), constant, shl, sub, drop() })),
            .options = {} });
        // and, or and xor: and's opcode, then the next two.
        for (auto const offset: { uint8_t { 0 }, uint8_t { 1 }, uint8_t { 2 } })
            result.push_back(Example { .name = "a logical operation of a shifted local",
                                       .module = moduleOf(width,
                                                          width,
                                                          code({ localGet(0),
                                                                 localGet(1),
                                                                 constant,
                                                                 shl,
                                                                 { static_cast<uint8_t>(andOp[0] + offset) },
                                                                 drop() })),
                                       .options = {} });
        result.push_back(Example {
            .name = "add of a product",
            .module =
                moduleOf(width, width, code({ localGet(0), localGet(1), localGet(0), mul, add, drop() })),
            .options = {} });
        result.push_back(Example {
            .name = "sub of a product",
            .module =
                moduleOf(width, width, code({ localGet(0), localGet(1), localGet(0), mul, sub, drop() })),
            .options = {} });
        result.push_back(Example {
            .name = "a bit test into a branch",
            .module = moduleOf(width, width, code({ localGet(0), bit, andOp, zero, ne, ifEmpty() })),
            .options = {} });
        result.push_back(
            Example { .name = "a bit test's eqz into a branch",
                      .module = moduleOf(width, width, code({ localGet(0), bit, andOp, eqz, ifEmpty() })),
                      .options = {} });
        result.push_back(Example { .name = "eqz into a branch",
                                   .module = moduleOf(width, width, code({ localGet(0), eqz, ifEmpty() })),
                                   .options = {} });
        result.push_back(Example {
            .name = "eqz into a select",
            .module = moduleOf(
                width, width, code({ localGet(2), localGet(2), localGet(0), eqz, select(), drop() })),
            .options = {} });
    }
    result.push_back(
        Example { .name = "a single-bit and into a branch",
                  .module = moduleOf(I32, I32, code({ localGet(0), i32Const(8), { 0x71 }, ifEmpty() })),
                  .options = {} });
    result.push_back(Example { .name = "a branch on a local",
                               .module = moduleOf(I32, I32, code({ localGet(2), ifEmpty() })),
                               .options = {} });
    result.push_back(Example {
        .name = "a select on a local",
        .module = moduleOf(I64, I64, code({ localGet(0), localGet(1), localGet(2), select(), drop() })),
        .options = {} });
    result.push_back(
        Example { .name = "a constant in a register",
                  .module = moduleOf(I32, I32, code({ localGet(0), i32Const(0x12345), { 0x71 }, drop() })),
                  .options = {} });
    result.push_back(Example {
        .name = "a 64-bit constant in a register",
        .module =
            moduleOf(I64, I64, code({ localGet(0), i64Const(0x1234'0000'FFF7'FFFF), { 0x83 }, drop() })),
        .options = {} });
    for (auto const bits: { uint32_t { 0x3FC0'0000 }, uint32_t { 0 }, uint32_t { 0x3DCC'CCCD } })
        result.push_back(
            Example { .name = "an f32 constant",
                      .module = moduleOf(F32, F32, code({ localGet(0), f32Const(bits), { 0x5B }, drop() })),
                      .options = {} });
    for (auto const bits:
         { uint64_t { 0x3FF8'0000'0000'0000 }, uint64_t { 0 }, uint64_t { 0x3FB9'9999'9999'999A } })
        result.push_back(
            Example { .name = "an f64 constant",
                      .module = moduleOf(F64, F64, code({ localGet(0), f64Const(bits), { 0x61 }, drop() })),
                      .options = {} });
    // i32.wrap_i64 of an i64.shr_u by 61, known below 2^32: its operand's register (NarrowI64Operand).
    result.push_back(Example {
        .name = "a wrap of a narrow shift",
        .module = moduleOf(I64, I64, code({ localGet(0), i64Const(61), { 0x88 }, { 0xA7 }, drop() })),
        .options = {} });
    return result;
}

/// The names a row of @p kind leaves in its function: each inner list one of whose names must appear.
std::vector<std::vector<std::string_view>> expectedNamesOf(SelectionRow const& row)
{
    auto const& emitter = row.emitter;
    auto const form = encodingRow(emitter.form).name;
    auto const alternate = encodingRow(emitter.alternate).name;
    switch (emitter.kind)
    {
        case EmitterKind::Nothing:
        case EmitterKind::SameRegister: return {};
        case EmitterKind::Constant: return { { "MoveConstant" } };
        case EmitterKind::FloatConstant:
            return { { "FmovSImmediate", "FmovDImmediate", "FmovSW", "FmovDX" } };
        case EmitterKind::CompareImmediate:
        case EmitterKind::ArithmeticImmediate: return { { form, alternate } };
        case EmitterKind::CompareZero:
        case EmitterKind::Compare:
        case EmitterKind::FloatCompare:
            return { { form }, { "CsincW", "BCond", "CselW", "CselX", "FcselS", "FcselD" } };
        case EmitterKind::UnaryPair:
        case EmitterKind::HighHalf:
        case EmitterKind::RotateLeft:
        case EmitterKind::CarryChain:
        case EmitterKind::WideProduct: return { { form }, { alternate } };
        case EmitterKind::PopulationCount:
            return { { form }, { "CntEightBytes" }, { "AddvEightBytes" }, { "FmovWS" } };
        case EmitterKind::Multiply: return { { form } };
        case EmitterKind::Divide: return { { "TrapIfZero" }, { form } };
        case EmitterKind::Remainder: return { { "TrapIfZero" }, { form }, { alternate } };
        case EmitterKind::DivideByConstant:
            return { { "UmaddlX", "UbfmW", "AndImmediateW", "MoveConstant" } };
        case EmitterKind::TruncateChecked: return { { "FcmpS", "FcmpD" }, { "TrapIf" }, { form } };
        case EmitterKind::CopySign:
            return { { "FmovWS", "FmovXD" },
                     { "AndImmediateW", "AndImmediateX" },
                     { "OrrW", "OrrX" },
                     { "FmovSW", "FmovDX" } };
        case EmitterKind::CanonicalizeNan: return { { "FcmpS", "FcmpD" }, { "FcselS", "FcselD" } };
        case EmitterKind::Select:
        case EmitterKind::CompareSelect:
            return { { "CselW", "CselX", "FcselS", "FcselD", "BslSixteenBytes" } };
        case EmitterKind::SwappedBinary:
        case EmitterKind::ByLaneZero: return { { form } };
        case EmitterKind::VectorShiftImmediate: return { { form, alternate } };
        case EmitterKind::VectorSequence: {
            // Every step's form, from the sequence's row (a Constant step's MoveConstant).
            auto names = std::vector<std::vector<std::string_view>> {};
            auto const& sequence =
                isoline::compiler::arm64::vectorSequenceRow(static_cast<VectorSequence>(emitter.parameter));
            for (auto const& step: std::span { sequence.steps.data(), sequence.count })
                names.push_back({ step.kind == isoline::compiler::arm64::SequenceStepKind::Constant
                                      ? std::string_view { "MoveConstant" }
                                      : encodingRow(step.form).name });
            return names;
        }
        case EmitterKind::CanonicalizeNanVector:
            return { { "FcmeqFourSingles", "FcmeqTwoDoubles" }, { "MoveConstant" }, { "BslSixteenBytes" } };
        case EmitterKind::VectorConstant: return { { "VectorModifiedImmediate", "LoadVectorConstant" } };
        case EmitterKind::VectorLoad:
            return { { "LdurQ",
                       "LdurS",
                       "LdurD",
                       "LdrQRegister",
                       "LdrSRegister",
                       "LdrDRegister",
                       "Ld1rSixteenBytes",
                       "Ld1rEightHalfwords",
                       "Ld1rFourWords",
                       "Ld1rTwoDoublewords" } };
        case EmitterKind::LaneLoad:
            return { { "OrrSixteenBytes" },
                     { "Ld1LaneByte", "Ld1LaneHalfword", "Ld1LaneWord", "Ld1LaneDoubleword" } };
        case EmitterKind::LaneStore:
            return { { "St1LaneByte", "St1LaneHalfword", "St1LaneWord", "St1LaneDoubleword" } };
        case EmitterKind::ExtractLane:
            return { { "UmovByte",
                       "UmovHalfword",
                       "UmovWord",
                       "UmovDoubleword",
                       "SmovWByte",
                       "SmovWHalfword",
                       "DupScalarWord",
                       "DupScalarDoubleword" } };
        case EmitterKind::ReplaceLane: return { { "OrrSixteenBytes" } };
        case EmitterKind::Shuffle: return {};
        case EmitterKind::Branch: return { { form }, { alternate } };
        case EmitterKind::BitTestBranch: return { { "Tbz", "Tbnz" }, { "B" } };
        case EmitterKind::ZeroTestBranch: return { { "CbzW", "CbzX", "CbnzW", "CbnzX" }, { "B" } };
        case EmitterKind::CompareBranch: return { { "BCond" }, { "B" } };
        // The countdown right after the entry poll is the copy out of EntryCountdown, in the entry block.
        case EmitterKind::LoadContext: return { { "LdrX", "OrrX" } };
        case EmitterKind::StoreContext: return { { "StrX" } };
        // The trap sites after it name the countdown: their trap paths store it.
        case EmitterKind::TrapCountdown: return { { "TrapIf", "TrapIfSubject", "TrapIfZero", "Trap" } };
        case EmitterKind::CountdownPastEntry: return { { "SubsImmediateX" }, { "CselX" } };
        case EmitterKind::InterruptFlagAddress: return { { "LdrX" } };
        case EmitterKind::Poll: return { { "Poll" } };
        case EmitterKind::PollCountdown: return { { "PollCountdown" } };
        case EmitterKind::PollStored: return { { "PollStored" } };
        case EmitterKind::EntryPoll:
        case EmitterKind::EntryCharge: return { { "Entry" } };
        case EmitterKind::EnterFrame:
            return { { "SubsImmediateW" }, { "SubsImmediateX", "SubsX" }, { "TrapIf" } };
        case EmitterKind::LeaveFrame: return { { "AddImmediateW" }, { "AddImmediateX", "AddX" } };
        case EmitterKind::Call: return { { "CallDirect" } };
        case EmitterKind::CallImport: return { { "CallDispatched" }, { "RestoreInstanceContext" } };
        case EmitterKind::CallStub: return { { "CallStub" }, { "TrapIfPending" } };
        case EmitterKind::TrapIf: return { { "TrapIf" } };
        case EmitterKind::CheckMemory:
            // The reach, or the index widened for the block's checks of it (MemoryCheck::widenedIndex); the
            // end, or the index an index-clamped check clamps for the load that folds its address.
            return { { "MoveConstant", "OrrW" },
                     { "AddExtendedX", "AddsX", "AddImmediateX", "CselW" },
                     { "SubsX" },
                     { "TrapIf" } };
        case EmitterKind::GuardAddress:
        case EmitterKind::InBoundsAddress: return { { "AddImmediateX", "AddX" } };
        case EmitterKind::GuardPageAddress: return {};
        case EmitterKind::Load:
        case EmitterKind::Store: {
            // One of the forms of its table, addressed as its parameter says: a guard-page address's access
            // in whichever its offset takes (indexedAccess()), every other in its row's alone.
            auto const address = static_cast<isoline::compiler::arm64::AccessAddress>(emitter.parameter);
            auto forms = std::vector<std::string_view> {};
            using isoline::compiler::arm64::AccessAddress;
            using isoline::compiler::arm64::AccessForm;
            auto columns = std::vector { AccessForm::RegisterOffset };
            if (address == AccessAddress::GuardPage)
                columns = { AccessForm::Unscaled, AccessForm::Scaled, AccessForm::RegisterOffset };
            else if (address == AccessAddress::Unscaled)
                columns = { AccessForm::Unscaled };
            auto const add = [&](auto const& entry) {
                for (auto const column: columns)
                    forms.push_back(encodingRow(isoline::compiler::arm64::mnemonicOf(entry, column)).name);
            };
            if (emitter.kind == EmitterKind::Load)
                std::ranges::for_each(isoline::compiler::arm64::LoadFormTable, add);
            else
                std::ranges::for_each(isoline::compiler::arm64::StoreFormTable, add);
            return { forms };
        }
        case EmitterKind::MemoryBase:
        case EmitterKind::MemoryBound:
        case EmitterKind::TableSize:
        case EmitterKind::LoadGlobal:
        case EmitterKind::StoreGlobal: return { { "LdrX" } };
        case EmitterKind::CheckTable:
            return { { "SubsX" }, { "TrapIf", "TrapIfSubject" }, { "AddShiftedX" } };
        case EmitterKind::LoadTableElement: return { { "LdurX" } };
        // The word, then the row: the address's row, kept for a function's kind only.
        case EmitterKind::StoreTableElement: return { { "SturX" }, { "AddShiftedX" }, { "SubsImmediateX" } };
        // The slot's row, then its null test naming the index.
        case EmitterKind::LoadTableRow: return { { "LdurX" }, { "TrapIfZeroSubject" } };
        case EmitterKind::CheckFunctionReference:
            return {
                { "AndsImmediateX" }, { "TrapIf", "TrapIfSubject" }, { "UbfmX" }, { "AddShiftedX" }
            }; // the null test, then the row of the address: rows + address * 24
        case EmitterKind::LoadDispatchType:
        case EmitterKind::TypeId: return { { "LdrW", "LdrWRegister" } };
        case EmitterKind::RefNull: return { { "MoveConstant" } };
        case EmitterKind::RefFunc: return { { "MoveConstant" }, { "OrrShiftedX" } };
        case EmitterKind::RefIsNull: return { { "AndsImmediateX" }, { "CsincW" } };
        case EmitterKind::CallIndirect: return { { "CallDispatched" }, { "RestoreInstanceContext" } };
        case EmitterKind::CheckAlignment: return { { "AndsImmediateW" }, { "TrapIf" } };
        case EmitterKind::AtomicLoad: return { { "LdarB", "LdarH", "LdarW", "LdarX" } };
        case EmitterKind::AtomicStore: return { { "StlrB", "StlrH", "StlrW", "StlrX" } };
        case EmitterKind::AtomicReadModifyWrite:
            if (static_cast<AtomicInstructions>(emitter.parameter) == AtomicInstructions::Exclusive)
                return { { "ExclusiveReadModifyWrite" } };
            return { { "LdaddalB", "LdaddalH", "LdaddalW", "LdaddalX", "LdclralB", "LdclralH", "LdclralW",
                       "LdclralX", "LdsetalB", "LdsetalH", "LdsetalW", "LdsetalX", "LdeoralB", "LdeoralH",
                       "LdeoralW", "LdeoralX", "SwpalB",   "SwpalH",   "SwpalW",   "SwpalX" } };
        case EmitterKind::AtomicCompareExchange:
            if (static_cast<AtomicInstructions>(emitter.parameter) == AtomicInstructions::Exclusive)
                return { { "ExclusiveCompareExchange" } };
            return { { "CasalB", "CasalH", "CasalW", "CasalX" } };
        case EmitterKind::SharedMemorySize: return { { "AddImmediateX" }, { "LdarX" } };
        case EmitterKind::Switch: return { { "Switch" } };
        case EmitterKind::Return: return { { "Return" } };
        case EmitterKind::Trap: return { { "Trap" } };
        case EmitterKind::TailCall: return { { "TailCallDirect", "TailCallDispatched" } };
        case EmitterKind::TailCallIndirect: return { { "TailCallDispatched" } };
        case EmitterKind::CaughtValue: return { { "LdrX" } };
        case EmitterKind::Throw:
        case EmitterKind::ThrowReference: return { { "CallStub" }, { "ThrowExit" } };
        default: return { { form } };
    }
}

/// @p emitter spelled again by the helper its kind's rows use (Selector.hpp's emitters namespace).
isoline::compiler::arm64::Emission respelled(isoline::compiler::arm64::Emission const& emitter)
{
    namespace emitters = isoline::compiler::arm64::emitters;
    switch (emitter.kind)
    {
        case EmitterKind::Nothing: return emitters::nothing();
        case EmitterKind::SameRegister:
        case EmitterKind::Constant:
        case EmitterKind::FloatConstant:
        case EmitterKind::CopySign:
        case EmitterKind::CanonicalizeNan:
        case EmitterKind::CompareSelect:
        case EmitterKind::BitTestBranch:
        case EmitterKind::ZeroTestBranch:
        case EmitterKind::CompareBranch:
        case EmitterKind::LoadContext:
        case EmitterKind::StoreContext:
        case EmitterKind::TrapCountdown:
        case EmitterKind::CountdownPastEntry:
        case EmitterKind::InterruptFlagAddress:
        case EmitterKind::Poll:
        case EmitterKind::PollCountdown:
        case EmitterKind::PollStored:
        case EmitterKind::EntryPoll:
        case EmitterKind::EnterFrame:
        case EmitterKind::EntryCharge:
        case EmitterKind::LeaveFrame:
        case EmitterKind::Call:
        case EmitterKind::CallImport:
        case EmitterKind::CallStub:
        case EmitterKind::TrapIf:
        case EmitterKind::CheckMemory:
        case EmitterKind::GuardAddress:
        case EmitterKind::InBoundsAddress:
        case EmitterKind::GuardPageAddress:
        case EmitterKind::MemoryBase:
        case EmitterKind::MemoryBound:
        case EmitterKind::CheckTable:
        case EmitterKind::LoadTableElement:
        case EmitterKind::StoreTableElement:
        case EmitterKind::TableSize:
        case EmitterKind::LoadTableRow:
        case EmitterKind::LoadDispatchType:
        case EmitterKind::TypeId:
        case EmitterKind::RefNull:
        case EmitterKind::RefFunc:
        case EmitterKind::RefIsNull:
        case EmitterKind::LoadGlobal:
        case EmitterKind::StoreGlobal:
        case EmitterKind::CallIndirect:
        case EmitterKind::CheckAlignment:
        case EmitterKind::AtomicLoad:
        case EmitterKind::AtomicStore:
        case EmitterKind::SharedMemorySize:
        case EmitterKind::Switch:
        case EmitterKind::Return:
        case EmitterKind::Trap:
        case EmitterKind::TailCall:
        case EmitterKind::TailCallIndirect:
        case EmitterKind::CaughtValue:
        case EmitterKind::Throw:
        case EmitterKind::ThrowReference:
        case EmitterKind::CanonicalizeNanVector:
        case EmitterKind::VectorConstant:
        case EmitterKind::VectorLoad:
        case EmitterKind::LaneLoad:
        case EmitterKind::LaneStore:
        case EmitterKind::ExtractLane:
        case EmitterKind::ReplaceLane:
        case EmitterKind::Shuffle: return emitters::special(emitter.kind);
        case EmitterKind::SwappedBinary: return emitters::swapped(emitter.form);
        case EmitterKind::VectorSequence:
            return emitters::sequence(static_cast<VectorSequence>(emitter.parameter));
        case EmitterKind::AtomicReadModifyWrite:
        case EmitterKind::AtomicCompareExchange:
            return emitters::atomic(emitter.kind, static_cast<AtomicInstructions>(emitter.parameter));
        case EmitterKind::Unlowered:
            return emitters::unlowered(static_cast<isoline::Feature>(emitter.parameter));
        case EmitterKind::Load:
        case EmitterKind::Store:
            return emitters::access(emitter.kind,
                                    static_cast<isoline::compiler::arm64::AccessAddress>(emitter.parameter));
        case EmitterKind::UnaryPair:
        case EmitterKind::HighHalf:
        case EmitterKind::Remainder:
        case EmitterKind::ArithmeticImmediate:
        case EmitterKind::RotateLeft:
        case EmitterKind::CarryChain:
        case EmitterKind::WideProduct:
        case EmitterKind::Select:
        case EmitterKind::Branch: return emitters::pair(emitter.kind, emitter.form, emitter.alternate);
        case EmitterKind::CompareZero:
        case EmitterKind::CompareImmediate:
        case EmitterKind::Compare:
        case EmitterKind::FloatCompare:
            return emitters::compare(emitter.kind, emitter.form, emitter.alternate, emitter.condition);
        case EmitterKind::ShiftImmediate:
            return emitters::shiftImmediate(
                emitter.form, static_cast<isoline::compiler::arm64::ShiftDirection>(emitter.parameter));
        case EmitterKind::RotateImmediate:
            return emitters::rotateImmediate(
                emitter.form, static_cast<isoline::compiler::arm64::ShiftDirection>(emitter.parameter));
        case EmitterKind::VectorShiftImmediate:
            return emitters::vectorShiftImmediate(emitter.form, emitter.alternate, emitter.parameter);
        case EmitterKind::Extend: return emitters::extend(emitter.form, emitter.parameter);
        case EmitterKind::Divide:
            return emitters::divide(
                emitter.form, static_cast<isoline::compiler::arm64::DivisionOverflow>(emitter.parameter));
        case EmitterKind::DivideByConstant:
            return emitters::divideByConstant(
                static_cast<isoline::compiler::arm64::DivisionResult>(emitter.parameter));
        default: return emitters::of(emitter.kind, emitter.form);
    }
}

/// @p function's first instruction of @p from turned into @p to with @p immediates and no result: an effect
/// on its own, with no check of translation's around it (a trap-if-subject is call_indirect's, Task 11).
void retyped(isoline::compiler::intermediate::Function& function,
             Operation from,
             Operation to,
             std::vector<uint64_t> immediates)
{
    auto builder = isoline::compiler::intermediate::Builder { function };
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
    {
        auto& instruction = function.instruction(index);
        if (instruction.operation != from)
            continue;
        instruction.operation = to;
        instruction.results.count = 0;
        builder.replaceImmediates(index, immediates);
        return;
    }
    FAIL("no instruction to retype");
}

/// One example per row of the frame's, the polls', the calls', the traps' and the switch's: translated as
/// they are, frame and all.
std::vector<Example> frameExamples()
{
    using isoline::binary::testing::ModuleBuilder;
    auto const none = SelectionOptions { .frame = FrameRewrite::None };
    auto result = std::vector<Example> {};
    auto const deterministic = [&] {
        auto options = none;
        options.translation.mode = isoline::runtime::ExecutionMode::Deterministic;
        return options;
    };
    // The entry's poll and charge, a loop's poll on the countdown, the return.
    result.push_back(
        { "loop", moduleOf(I32, I32, code({ { 0x03, 0x40, 0x0C, 0x00, 0x0B } })), deterministic() });
    // The same loop in Production mode.
    result.push_back(
        { "loop, production", moduleOf(I32, I32, code({ { 0x03, 0x40, 0x0C, 0x00, 0x0B } })), none });
    // A trap site in a loop, after its poll counted down: the countdown it names is stored for its trap path.
    result.push_back(
        { "division in a loop",
          moduleOf(
              I32,
              I32,
              code({ { 0x03, 0x40 }, localGet(0), localGet(1), { 0x6D }, drop(), { 0x0C, 0x00, 0x0B } })),
          deterministic() });
    // Tail calls (P5b Task 7): of the module's own function, of an import, through a table and through a
    // reference, the last two with stack arguments.
    result.push_back({ "return_call", {}, none, R"((module
  (func $f (param i64) (result i64) (return_call $f (local.get 0)))))" });
    result.push_back({ "return_call of an import", {}, none, R"((module
  (import "m" "f" (func $g (param i64) (result i64)))
  (func (param i64) (result i64) (return_call $g (local.get 0)))))" });
    result.push_back({ "return_call_indirect", {}, none, R"((module
  (type $wide (func (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (table 1 funcref)
  (func (param i64) (result i64)
    (return_call_indirect (type $wide) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
      (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (i32.const 0)))))" });
    // A throw with its payload, caught in its own frame (P5b Decision D15): the pad reads the caught value,
    // and a throw_ref of a null exnref.
    result.push_back({ "throw caught", {}, none, R"((module
  (tag $e (param i32 i64))
  (func (param i32) (result i32)
    (block $h (result i32 i64)
      (try_table (catch $e $h) (throw $e (local.get 0) (i64.const 7)))
      (unreachable))
    (drop)
    (if (i32.eqz (local.get 0)) (then (throw_ref (ref.null exn))))))
)" });
    result.push_back({ "return_call_ref", {}, none, R"((module
  (type $unary (func (param i64) (result i64)))
  (func (param i64) (param (ref null $unary)) (result i64) (return_call_ref $unary (local.get 0) (local.get 1)))))" });
    // A direct call: the callee charges its frame and gives it back.
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = {}, .results = {} })
            .function(0, {}, code({ { 0x10, 0x01 } }))
            .function(0, {}, code({}));
        result.push_back({ "call", builder, deterministic() });
    }
    // A Production loop around a call: its back edge charges the countdown alone (PollCountdown).
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = {}, .results = {} })
            .function(0, {}, code({ { 0x03, 0x40, 0x10, 0x01, 0x0C, 0x00, 0x0B } }))
            .function(0, {}, code({}));
        result.push_back({ "a loop around a call, production", builder, none });
    }
    // A call of an import, through its dispatch row.
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { I32 }, .results = { I32 } })
            .importFunction("host", "f", 0)
            .function(0, {}, code({ localGet(0), { 0x10, 0x00 } }));
        result.push_back({ "call import", builder, none });
    }
    // A stub: memory.grow.
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { I32 }, .results = { I32 } })
            .memory(isoline::binary::Limits { .min = 1, .max = std::nullopt })
            .function(0, {}, code({ localGet(0), { 0x40, 0x00 } }));
        result.push_back({ "memory.grow", builder, none });
    }
    // A switch, a trap.
    result.push_back(
        { "br_table",
          moduleOf(I32,
                   I32,
                   code({ { 0x02, 0x40, 0x02, 0x40 }, localGet(0), { 0x0E, 0x01, 0x00, 0x01, 0x0B, 0x0B } })),
          none });
    result.push_back({ "unreachable", moduleOf(I32, I32, code({ { 0x00 } })), none });
    // Deterministic mode's canonicalization of a NaN-producing operation's result, at each width.
    for (auto const type: { F32, F64 })
        result.push_back({ "a canonicalized add",
                           moduleOf(type,
                                    type,
                                    code({ localGet(0),
                                           localGet(1),
                                           { static_cast<uint8_t>(type == F32 ? 0x92 : 0xA0) },
                                           drop() })),
                           deterministic() });
    // A poll and a charge away from the entry (its poll's site another), which the body runs.
    auto awayFromEntry = deterministic();
    awayFromEntry.rewrite = [](isoline::compiler::intermediate::Function& function) {
        auto builder = isoline::compiler::intermediate::Builder { function };
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
            if (function.instruction(index).operation == Operation::PollStored)
            {
                builder.replaceImmediates(
                    index,
                    std::array { uint64_t { std::to_underlying(isoline::runtime::PollSite::LoopBackEdge) } });
                return;
            }
    };
    result.push_back({ "poll and charge in the body", moduleOf(I32, I32, code({})), awayFromEntry });
    // The trap-ifs alone: a division's and a truncation's are the numeric examples'.
    auto trapIf = none;
    trapIf.rewrite = [](isoline::compiler::intermediate::Function& function) {
        retyped(function, Operation::I32Eqz, Operation::TrapIf, { 3 });
    };
    result.push_back({ "trap if", moduleOf(I32, I32, code({ localGet(0), { 0x45 }, drop() })), trapIf });
    return result;
}

/// One example per row of the memories', the tables', the references' and the globals' (P6 Task 11), as
/// text: every load and store form, both addressings, both address types, the passes' guards.
/// Every atomic access of a shared memory, each width and operation once, a fence and memory.size.
constexpr auto EveryAtomic = std::string_view { R"((module (memory 1 1 shared)
  (func (param i32)
    (drop (i32.atomic.load8_u (local.get 0))) (drop (i32.atomic.load16_u (local.get 0)))
    (drop (i32.atomic.load (local.get 0))) (drop (i64.atomic.load offset=8 (local.get 0)))
    (i32.atomic.store8 (local.get 0) (i32.const 1)) (i32.atomic.store16 (local.get 0) (i32.const 1))
    (i32.atomic.store offset=3 (local.get 0) (i32.const 1)) (i64.atomic.store (local.get 0) (i64.const 1))
    (drop (i32.atomic.rmw8.add_u (local.get 0) (i32.const 1)))
    (drop (i32.atomic.rmw16.sub_u (local.get 0) (i32.const 1)))
    (drop (i32.atomic.rmw.and (local.get 0) (i32.const 1)))
    (drop (i64.atomic.rmw.or (local.get 0) (i64.const 1)))
    (drop (i64.atomic.rmw32.xor_u (local.get 0) (i64.const 1)))
    (drop (i64.atomic.rmw8.xchg_u (local.get 0) (i64.const 1)))
    (drop (i32.atomic.rmw8.cmpxchg_u (local.get 0) (i32.const 1) (i32.const 2)))
    (drop (i32.atomic.rmw16.cmpxchg_u (local.get 0) (i32.const 1) (i32.const 2)))
    (drop (i32.atomic.rmw.cmpxchg (local.get 0) (i32.const 1) (i32.const 2)))
    (drop (i64.atomic.rmw.cmpxchg (local.get 0) (i64.const 1) (i64.const 2)))
    (atomic.fence) (drop (memory.size))))
)" };

/// Every SIMD operation of SimdOperations.def arm64 lowers, of its parameters, its result dropped; a
/// v128.const of a modified immediate and one synthesized; a select of vectors; a float operation in
/// Deterministic mode (its canonicalizeNanVector).
std::vector<Example> vectorExamples()
{
    static auto texts = std::deque<std::string> {};
    auto result = std::vector<Example> {};
    auto const add = [&](std::string name, std::string wat, isoline::runtime::ExecutionMode mode) {
        texts.push_back(std::move(wat));
        auto options = SelectionOptions {};
        options.translation.mode = mode;
        result.push_back(Example { .name = std::move(name), .options = options, .wat = texts.back() });
    };
    auto const first = std::to_underlying(isoline::compiler::intermediate::FirstGeneratedVectorOperation);
    auto const last = std::to_underlying(isoline::compiler::intermediate::LastOperation);
    for (auto const index:
         std::views::iota(first, static_cast<std::remove_cvref_t<decltype(first)>>(last + 1)))
    {
        auto const operation = static_cast<Operation>(index);
        auto const& range = RowsByOperation[index];
        if (SelectionTable[range.end - 1].emitter.kind == EmitterKind::Unlowered)
            continue;
        auto const opcode = isoline::compiler::intermediate::generatedFromOf(operation);
        REQUIRE(opcode.has_value());
        auto const& info = isoline::binary::opcodeInfo(*opcode);
        auto params = std::string {};
        auto gets = std::string {};
        auto const signature = isoline::binary::signatureInfo(info.signature);
        for (auto const [position, kind]: core::views::enumerate(signature.paramKinds()))
        {
            params += [&]() -> std::string_view {
                switch (kind)
                {
                    case isoline::binary::ValueKind::V128: return " v128";
                    case isoline::binary::ValueKind::I64: return " i64";
                    case isoline::binary::ValueKind::F32: return " f32";
                    case isoline::binary::ValueKind::F64: return " f64";
                    default: return " i32";
                }
            }();
            gets += std::format(" (local.get {})", position);
        }
        for (auto const mode:
             { isoline::runtime::ExecutionMode::Production, isoline::runtime::ExecutionMode::Deterministic })
            add(std::format("{} of parameters", info.text),
                std::format("(module (func (param{}){} {} drop))", params, gets, info.text),
                mode);
    }
    // The vector memory accesses, the lanes and the shuffles (P5b Task 26): each of an address in local 0.
    for (auto const access: std::to_array<std::string_view>({
             "(drop (v128.load (local.get 0)))",
             "(drop (v128.load8x8_s (local.get 0)))",
             "(drop (v128.load16x4_u (local.get 0)))",
             "(drop (v128.load32_zero (local.get 0)))",
             "(drop (v128.load64_zero (local.get 0)))",
             "(drop (v128.load8_splat (local.get 0)))",
             "(drop (v128.load64_splat (local.get 0)))",
             "(drop (v128.load16_lane 3 (local.get 0) (v128.const i64x2 0 0)))",
             "(v128.store32_lane 1 (local.get 0) (v128.const i64x2 0 0))",
             "(v128.store (local.get 0) (v128.const i64x2 0 0))",
             "(drop (i32x4.extract_lane 2 (i32x4.splat (local.get 0))))",
             "(drop (i8x16.extract_lane_s 9 (i32x4.splat (local.get 0))))",
             "(drop (f64x2.extract_lane 1 (i32x4.splat (local.get 0))))",
             "(drop (i16x8.replace_lane 5 (i32x4.splat (local.get 0)) (local.get 0)))",
             "(drop (f32x4.replace_lane 3 (i32x4.splat (local.get 0)) (f32.const 1)))",
             "(drop (i8x16.shuffle 0 17 2 19 4 21 6 23 8 25 10 27 12 29 14 31 (i32x4.splat (local.get 0)) "
             "(i32x4.splat (i32.const 7))))",
         }))
        add(std::string { access },
            std::format("(module (memory 1) (func (param i32) {}))", access),
            isoline::runtime::ExecutionMode::Production);
    // Each vector shift by a constant count (RhsShiftImmediate).
    for (auto const shift: std::to_array<std::string_view>({ "i8x16.shl",
                                                             "i8x16.shr_s",
                                                             "i8x16.shr_u",
                                                             "i16x8.shl",
                                                             "i16x8.shr_s",
                                                             "i16x8.shr_u",
                                                             "i32x4.shl",
                                                             "i32x4.shr_s",
                                                             "i32x4.shr_u",
                                                             "i64x2.shl",
                                                             "i64x2.shr_s",
                                                             "i64x2.shr_u" }))
        add(std::format("{} by a constant", shift),
            std::format("(module (func (param v128) ({} (local.get 0) (i32.const 3)) drop))", shift),
            isoline::runtime::ExecutionMode::Production);
    add("a product by a splat of singles",
        "(module (func (param v128 f32) (result v128) (f32x4.mul (local.get 0) (f32x4.splat (local.get "
        "1)))))",
        isoline::runtime::ExecutionMode::Production);
    add("a product by a splat of doubles",
        "(module (func (param v128 f64) (result v128) (f64x2.mul (f64x2.splat (local.get 1)) (local.get "
        "0))))",
        isoline::runtime::ExecutionMode::Production);
    add("a conversion of a high half, signed",
        "(module (func (param v128) (result v128) (f64x2.convert_low_i32x4_s (i8x16.shuffle 8 9 10 11 12 13 "
        "14 15 "
        "8 9 10 11 12 13 14 15 (local.get 0) (local.get 0)))))",
        isoline::runtime::ExecutionMode::Production);
    add("a conversion of a high half, unsigned",
        "(module (func (param v128 v128) (result v128) (f64x2.convert_low_i32x4_u (i8x16.shuffle 24 25 26 27 "
        "28 29 "
        "30 31 0 1 2 3 4 5 6 7 (local.get 0) (local.get 1)))))",
        isoline::runtime::ExecutionMode::Production);
    add("a shuffle of a shuffle",
        "(module (func (param v128) (result v128) (i8x16.shuffle 0 1 2 3 4 5 6 7 10 11 8 9 14 15 12 13 "
        "(i8x16.shuffle 2 3 0 1 6 7 4 5 8 9 10 11 12 13 14 15 (local.get 0) (local.get 0)) (local.get 0))))",
        isoline::runtime::ExecutionMode::Production);
    add("v128.const of a modified immediate",
        "(module (func (v128.const i32x4 0 0 0 0) drop))",
        isoline::runtime::ExecutionMode::Production);
    add("v128.const synthesized",
        "(module (func (v128.const i32x4 1 2 3 4) drop))",
        isoline::runtime::ExecutionMode::Production);
    add("a select of vectors",
        "(module (func (param v128 v128 i32) (result v128) (select (local.get 0) (local.get 1) (local.get "
        "2))))",
        isoline::runtime::ExecutionMode::Production);
    // Each bit select of an operand that ends there, first or second (ConsumedFirstOperand,
    // ConsumedSecondOperand), in both modes: the relaxed lane selects are rows of their own in each.
    for (auto const select: std::to_array<std::string_view>({ "v128.bitselect",
                                                              "i8x16.relaxed_laneselect",
                                                              "i16x8.relaxed_laneselect",
                                                              "i32x4.relaxed_laneselect",
                                                              "i64x2.relaxed_laneselect" }))
        for (auto const mode:
             { isoline::runtime::ExecutionMode::Production, isoline::runtime::ExecutionMode::Deterministic })
        {
            add(std::format("{} of a first operand it ends", select),
                std::format("(module (func (param v128 v128 v128) (result v128) ({} (v128.not (local.get 0)) "
                            "(local.get 1) (local.get 2))))",
                            select),
                mode);
            add(std::format("{} of a second operand it ends", select),
                std::format("(module (func (param v128 v128 v128) (result v128) ({} (local.get 0) (v128.not "
                            "(local.get 1)) (local.get 2))))",
                            select),
                mode);
        }
    add("f32x4.add canonicalized",
        "(module (func (param v128 v128) (result v128) (f32x4.add (local.get 0) (local.get 1))))",
        isoline::runtime::ExecutionMode::Deterministic);
    add("f64x2.add canonicalized",
        "(module (func (param v128 v128) (result v128) (f64x2.add (local.get 0) (local.get 1))))",
        isoline::runtime::ExecutionMode::Deterministic);
    return result;
}

std::vector<Example> memoryExamples()
{
    auto const unclamped = SelectionOptions { .spectre = isoline::compiler::SpectreGuard::Disabled };
    auto const optimized =
        SelectionOptions { .optimization = isoline::compiler::arm64::testing::Optimization::Passes };
    auto result = std::vector<Example> {};
    // Every load and store form at offset 8, [pointer, #−size]; at offset 0 unclamped, [base, index].
    constexpr auto EveryAccess = std::string_view { R"((module (memory 1)
  (func (param i32)
    (drop (i32.load8_u offset=8 (local.get 0))) (drop (i32.load8_s offset=8 (local.get 0)))
    (drop (i32.load16_u offset=8 (local.get 0))) (drop (i32.load16_s offset=8 (local.get 0)))
    (drop (i32.load offset=8 (local.get 0)))
    (drop (i64.load8_u offset=8 (local.get 0))) (drop (i64.load8_s offset=8 (local.get 0)))
    (drop (i64.load16_u offset=8 (local.get 0))) (drop (i64.load16_s offset=8 (local.get 0)))
    (drop (i64.load32_u offset=8 (local.get 0))) (drop (i64.load32_s offset=8 (local.get 0)))
    (drop (i64.load offset=8 (local.get 0)))
    (drop (f32.load offset=8 (local.get 0))) (drop (f64.load offset=8 (local.get 0)))
    (i32.store8 offset=8 (local.get 0) (i32.const 1)) (i32.store16 offset=8 (local.get 0) (i32.const 1))
    (i32.store offset=8 (local.get 0) (i32.const 1))
    (i64.store8 offset=8 (local.get 0) (i64.const 1)) (i64.store16 offset=8 (local.get 0) (i64.const 1))
    (i64.store32 offset=8 (local.get 0) (i64.const 1)) (i64.store offset=8 (local.get 0) (i64.const 1))
    (f32.store offset=8 (local.get 0) (f32.const 1)) (f64.store offset=8 (local.get 0) (f64.const 1))))
)" };
    constexpr auto AtOffsetZero = std::string_view { R"((module (memory 1)
  (func (param i32) (drop (i32.load (local.get 0))) (i64.store (local.get 0) (i64.const 1))))
)" };
    constexpr auto ExtendedLoad = std::string_view { R"((module (memory 1)
  (func (param i32) (result i64) (i64.extend_i32_u (i32.load (local.get 0)))))
)" };
    // Guard pages: a capped layout checks the index (checkMemoryIndex), and a dominated access reuses its
    // clamped index (clampAddress); a layout whose reservation holds every index checks none
    // (unguardedAddress).
    constexpr auto Dominated = std::string_view { R"((module (memory 1)
  (func (param i32) (drop (i32.load offset=8 (local.get 0))) (drop (i32.load8_u offset=300 (local.get 0)))
    (i32.store8 (local.get 0) (i32.const 1))))
)" };
    auto capped =
        SelectionOptions { .optimization = isoline::compiler::arm64::testing::Optimization::Passes };
    capped.translation.guardLayout =
        isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                         .guardBytes = uint64_t { 32 } << 20 };
    auto whole = SelectionOptions {};
    whole.translation.guardLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                                                     .guardBytes = uint64_t { 32 } << 20 };
    result.push_back({ "guard pages, the index checked", {}, capped, Dominated });
    result.push_back({ "guard pages, nothing checked", {}, whole, Dominated });
    // A store that may tear (arm64's, runtime::StoreFaultAtomicity::MayTear) keeps its check; where the
    // reservation contains every address it can form, the check selects nothing (checkMemoryContained).
    auto tearing = whole;
    tearing.translation.storeAtomicity = isoline::runtime::StoreFaultAtomicity::MayTear;
    result.push_back({ "guard pages, a contained store check",
                       {},
                       tearing,
                       R"((module (memory 1) (func (param i32) (i32.store (local.get 0) (i32.const 1)))))" });
    result.push_back({ "every access", {}, {}, EveryAccess });
    result.push_back({ "accesses at offset 0, unclamped", {}, unclamped, AtOffsetZero });
    // Within the declared minimum a load's check clamps the index, which the load adds to the base itself;
    // a vector load's too, but a splat's, which has no register offset.
    result.push_back(
        { "loads at offset 0, index-clamped",
          {},
          SelectionOptions { .minimums = isoline::compiler::arm64::testing::MemoryMinimums::Declared },
          R"((module (memory 1) (func (param i32 i32 i32)
  (drop (i32.load (local.get 0))) (drop (v128.load (local.get 1))) (drop (v128.load32_splat (local.get 2))))))" });
    result.push_back({ "an extend of a loaded i32", {}, {}, ExtendedLoad });
    result.push_back(
        { "a memory64 access",
          {},
          {},
          R"((module (memory i64 1) (func (param i64) (drop (i32.load offset=4 (local.get 0))))))" });
    // A second access the first's check covers takes its address through guardAddress; a constant one within
    // the minimum is inBoundsAddress.
    result.push_back({ "the passes' guards",
                       {},
                       optimized,
                       R"((module (memory 1) (func (param i32)
  (drop (i32.load offset=4 (local.get 0))) (drop (i32.load8_u offset=6 (local.get 0)))
  (drop (i32.load (i32.const 16))))))" });
    result.push_back({ "another memory's base and bound",
                       {},
                       {},
                       R"((module (memory 1) (memory $second 1)
  (func (param i32) (drop (i32.load $second (local.get 0))))))" });
    result.push_back(
        { "tables, references and globals",
          {},
          {},
          R"((module (table 2 funcref) (global $g (mut i32) (i32.const 0)) (global $r (mut funcref) (ref.null func))
  (elem declare func 0)
  (func (param i32)
    (table.set (local.get 0) (table.get (local.get 0)))
    (drop (table.size)) (drop (ref.is_null (ref.func 0))) (drop (ref.null func))
    (global.set $g (global.get $g)) (global.set $r (global.get $r))))
)" });
    result.push_back({ "call_indirect",
                       {},
                       {},
                       R"((module (type $t (func)) (table 1 funcref)
  (func (param i32) (call_indirect (type $t) (local.get 0)))))" });
    // The threads proposal's accesses of a shared memory, every width and operation: the LL/SC loops at the
    // baseline, FEAT_LSE's forms with Lse; an offset that is not a multiple of the width adds before its tst.
    auto threads = SelectionOptions {};
    threads.translation.features = isoline::compiler::compiledFeatures().with(isoline::Feature::Threads);
    auto threadsWithLse = threads;
    threadsWithLse.features = AllFeatures;
    for (auto const& options: { threads, threadsWithLse })
        result.push_back({ "atomics", {}, options, EveryAtomic });
    // call_ref of a nullable typed reference: CheckFunctionReference, then CallReference.
    result.push_back({ "call_ref",
                       {},
                       {},
                       R"((module (type $t (func (param i32) (result i32)))
  (func (param (ref null $t)) (param i32) (result i32) (call_ref $t (local.get 1) (local.get 0)))))" });
    return result;
}

/// NZCV after a comparison of two floats in @p order (fcmp's): less, equal, greater, or unordered.
struct Flags
{
    bool isNegative = false;  ///< N.
    bool isZero = false;      ///< Z.
    bool hasCarry = false;    ///< C.
    bool hasOverflow = false; ///< V.
};

/// Whether @p condition holds on @p flags (the ARM ARM's ConditionHolds()).
bool holds(ConditionCode condition, Flags flags)
{
    switch (condition)
    {
        case ConditionCode::Equal: return flags.isZero;
        case ConditionCode::NotEqual: return !flags.isZero;
        case ConditionCode::CarrySet: return flags.hasCarry;
        case ConditionCode::CarryClear: return !flags.hasCarry;
        case ConditionCode::Minus: return flags.isNegative;
        case ConditionCode::Plus: return !flags.isNegative;
        case ConditionCode::Overflow: return flags.hasOverflow;
        case ConditionCode::NoOverflow: return !flags.hasOverflow;
        case ConditionCode::Higher: return flags.hasCarry && !flags.isZero;
        case ConditionCode::LowerOrSame: return !flags.hasCarry || flags.isZero;
        case ConditionCode::GreaterOrEqual: return flags.isNegative == flags.hasOverflow;
        case ConditionCode::Less: return flags.isNegative != flags.hasOverflow;
        case ConditionCode::Greater: return !flags.isZero && flags.isNegative == flags.hasOverflow;
        case ConditionCode::LessOrEqual: return flags.isZero || flags.isNegative != flags.hasOverflow;
        default: return true;
    }
}

/// One float comparison: its opcodes, the condition its row must hold, and its result per relation.
struct FloatComparison
{
    uint8_t f32Opcode;        ///< The f32 opcode.
    uint8_t f64Opcode;        ///< The f64 opcode.
    ConditionCode condition;  ///< The row's condition.
    std::array<bool, 4> wasm; ///< Its Wasm result on less, equal, greater, unordered.
};

constexpr auto FloatComparisons = std::to_array<FloatComparison>({
    { .f32Opcode = 0x5B,
      .f64Opcode = 0x61,
      .condition = ConditionCode::Equal,
      .wasm = { false, true, false, false } },
    { .f32Opcode = 0x5C,
      .f64Opcode = 0x62,
      .condition = ConditionCode::NotEqual,
      .wasm = { true, false, true, true } },
    { .f32Opcode = 0x5D,
      .f64Opcode = 0x63,
      .condition = ConditionCode::Minus,
      .wasm = { true, false, false, false } },
    { .f32Opcode = 0x5E,
      .f64Opcode = 0x64,
      .condition = ConditionCode::Greater,
      .wasm = { false, false, true, false } },
    { .f32Opcode = 0x5F,
      .f64Opcode = 0x65,
      .condition = ConditionCode::LowerOrSame,
      .wasm = { true, true, false, false } },
    { .f32Opcode = 0x60,
      .f64Opcode = 0x66,
      .condition = ConditionCode::GreaterOrEqual,
      .wasm = { false, true, true, false } },
});

/// fcmp's NZCV for less, equal, greater and unordered (the ARM ARM's FPCompare()).
constexpr auto FcmpFlags = std::to_array<Flags>({
    { .isNegative = true, .isZero = false, .hasCarry = false, .hasOverflow = false },
    { .isNegative = false, .isZero = true, .hasCarry = true, .hasOverflow = false },
    { .isNegative = false, .isZero = false, .hasCarry = true, .hasOverflow = false },
    { .isNegative = false, .isZero = false, .hasCarry = true, .hasOverflow = true },
});

} // namespace

TEST_CASE("Arm64Selector.tableIsComplete")
{
    STATIC_CHECK(isSelectionTableComplete());
    CHECK(SelectionRowCount == SelectionTable.size());
    // Every operation has rows, its baseline last (Task 11 emptied the table of pending operations, P21 Task
    // 17 selects the threads proposal's: arm64 leaves no operation unselected).
    for (auto const operation:
         std::views::iota(std::size_t { 0 }, isoline::compiler::intermediate::OperationCount))
    {
        auto const& range = RowsByOperation[operation];
        INFO(isoline::compiler::intermediate::nameOf(static_cast<Operation>(operation)));
        REQUIRE(range.begin != range.end);
        CHECK(SelectionTable[range.end - 1].requirement == MachineCpuFeatures {});
        CHECK(SelectionTable[range.end - 1].pattern == isoline::compiler::arm64::Pattern::Any);
    }
    auto const table = std::vector<SelectionRow>(SelectionTable.begin(), SelectionTable.end());
    // The same check at run time, over a copy: complete as it is.
    CHECK(isSelectionTableComplete(table, rowsByOperation(table)));
    // Every row's emitter is exactly what its spelling in Selection.def gives: no field set by hand.
    for (auto const& row: table)
    {
        INFO(row.name);
        CHECK(respelled(row.emitter) == row.emitter);
        CHECK(isoline::compiler::arm64::nameOf(row.row) == row.name);
    }
    // A fused multiply-add (Fusion RelaxedOnly: fmla, fmls) is relaxed SIMD's production madd and nmadd's
    // alone (P5b Decision D14), never a Wasm float operation's (P6 Global Constraints).
    for (auto const& row: table)
    {
        auto forms =
            std::vector<isoline::compiler::arm64::Mnemonic> { row.emitter.form, row.emitter.alternate };
        if (row.emitter.kind == EmitterKind::VectorSequence)
        {
            auto const& sequence = isoline::compiler::arm64::vectorSequenceRow(
                static_cast<VectorSequence>(row.emitter.parameter));
            for (auto const& step: std::span { sequence.steps.data(), sequence.count })
                forms.push_back(step.form);
        }
        auto const fuses = std::ranges::any_of(forms, [](isoline::compiler::arm64::Mnemonic form) {
            return encodingRow(form).fusion == isoline::compiler::arm64::Fusion::RelaxedOnly;
        });
        INFO(row.name);
        CHECK(fuses
              == (row.root == Operation::FusedMultiplyAddF32x4
                  || row.root == Operation::FusedNegatedMultiplyAddF32x4
                  || row.root == Operation::FusedMultiplyAddF64x2
                  || row.root == Operation::FusedNegatedMultiplyAddF64x2));
    }
    SECTION("a row out of operation order")
    {
        auto broken = table;
        std::swap(broken[1], broken[5]);
        CHECK_FALSE(isSelectionTableComplete(broken, rowsByOperation(broken)));
    }
    SECTION("an operation's baseline row gated")
    {
        auto broken = table;
        auto const& range = RowsByOperation[static_cast<std::size_t>(Operation::I32Ctz)];
        broken[range.end - 1].requirement = AllFeatures;
        CHECK_FALSE(isSelectionTableComplete(broken, rowsByOperation(broken)));
    }
    SECTION("an operation without rows")
    {
        // ref.is_null's one row taken out: every other row moves up one.
        auto const& range = RowsByOperation[static_cast<std::size_t>(Operation::RefIsNull)];
        auto broken = table;
        broken.erase(broken.begin() + range.begin);
        for (auto const index: std::views::iota(std::size_t { 0 }, broken.size()))
            broken[index].row = static_cast<isoline::compiler::arm64::SelectionRowId>(index);
        CHECK_FALSE(isSelectionTableComplete(broken, rowsByOperation(broken)));
    }
}

TEST_CASE("Arm64Selector.extendOfAZeroExtendedI32ReusesItsRegister")
{
    // A W register's write zeroes its upper half, so i64.extend_i32_u of an I32 a load or an i32.wrap_i64's W
    // move wrote is that register (I64ExtendZeroExtendedI32U, no mov); of an argument, whose upper half
    // AAPCS64 leaves unspecified, it is the mov.
    struct Row
    {
        std::string_view wat;
        isoline::compiler::arm64::SelectionRowId row;
        std::ptrdiff_t
            moves; ///< The W moves (OrrW): a load's check widening its index, a wrap, the extend's.
    };
    for (
        auto const& row: std::to_array<Row>({
            { R"((module (memory 1) (func (param i32) (result i64) (i64.extend_i32_u (i32.load (local.get 0))))))",
              isoline::compiler::arm64::SelectionRowId::I64ExtendZeroExtendedI32U,
              1 },
            { R"((module (memory 1) (func (param i32) (result i64) (i64.extend_i32_u (i32.load16_s (local.get 0))))))",
              isoline::compiler::arm64::SelectionRowId::I64ExtendZeroExtendedI32U,
              1 },
            { R"((module (func (param i64) (result i64) (i64.extend_i32_u (i32.wrap_i64 (local.get 0))))))",
              isoline::compiler::arm64::SelectionRowId::I64ExtendZeroExtendedI32U,
              1 },
            { R"((module (memory 1) (func (param i32) (result i64) (i64.extend_i32_u (local.get 0)))))",
              isoline::compiler::arm64::SelectionRowId::I64ExtendI32U,
              1 },
        }))
    {
        CAPTURE(row.wat);
        auto const selected =
            selectOf(isoline::compiler::arm64::testing::bytesOf(row.wat), SelectionOptions {});
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(selected->statistics.hitsOf(row.row) == 1);
        CHECK(std::ranges::count(names, std::string_view { "OrrW" }) == row.moves);
    }
}

TEST_CASE("Arm64Selector.zeroExtendedI32IndexIsGuardedAsItIs")
{
    // An I32 index whose register a W write defined (a load's, an i32.wrap_i64's) is zero-extended already:
    // the table, dispatch and memory guards read it as it is, with no W move of their own. An argument's
    // index keeps its move.
    struct Row
    {
        std::string_view wat;
        std::ptrdiff_t moves; ///< The W moves (OrrW) left.
    };
    for (
        auto const& row: std::to_array<Row>({
            // The wrap's move alone; the table guard's is gone.
            { R"((module (table 8 funcref) (func (param i64) (result funcref)
                    (table.get 0 (i32.wrap_i64 (local.get 0))))))",
              1 },
            // The argument's move, by the table guard.
            { R"((module (table 8 funcref) (func (param i32) (result funcref) (table.get 0 (local.get 0)))))",
              1 },
            // The load's check widens its argument; the table guard reads the loaded index as it is.
            { R"((module (memory 1) (table 8 funcref) (func (param i32) (result funcref)
                    (table.get 0 (i32.load (local.get 0))))))",
              1 },
            // A pointer chase: the outer access's index is the inner load's register.
            { R"((module (memory 1) (func (param i32) (result i32) (i32.load (i32.load (local.get 0))))))",
              1 },
            { R"((module (memory 1) (func (param i32) (result i32)
                    (i32.load offset=4096 (i32.load (local.get 0))))))",
              1 },
            // call_indirect of a loaded element index: neither the table guard nor the dispatch's subject
            // moves it.
            { R"((module (memory 1) (type $t (func)) (table 8 funcref) (func (param i32)
                    (call_indirect (type $t) (i32.load (local.get 0))))))",
              1 },
        }))
    {
        CAPTURE(row.wat);
        auto const selected =
            selectOf(isoline::compiler::arm64::testing::bytesOf(row.wat), SelectionOptions {});
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::count(names, std::string_view { "OrrW" }) == row.moves);
    }
}

TEST_CASE("Arm64Selector.trapsFoldTheirComparison")
{
    // A trap on a comparison of one use takes the comparison's flags (TrapIfCompare): cmp and the trap's
    // b.cond, no cset and cmp #0 between them. call_indirect's type check is an i32.ne; its null slot's check
    // is loadTableRow's own.
    constexpr auto Wat = std::string_view { R"((module
  (type $t (func (param i32) (result i32)))
  (table 2 funcref)
  (func (param i32 i32) (result i32) (call_indirect (type $t) (local.get 0) (local.get 1)))))" };
    auto const selected = selectOf(isoline::compiler::arm64::testing::bytesOf(Wat), SelectionOptions {});
    auto const names = namesOf(*selected->function);
    INFO(joined(names));
    CHECK(selected->statistics.hitsOf(isoline::compiler::arm64::SelectionRowId::TrapIfCompare) == 1);
    CHECK(selected->statistics.hitsOf(isoline::compiler::arm64::SelectionRowId::TrapIf) == 0);
    CHECK(selected->statistics.hitsOf(isoline::compiler::arm64::SelectionRowId::LoadTableRow) == 1);
    CHECK_FALSE(contains(names, "CsincW"));
}

TEST_CASE("Arm64Selector.wideAddOfAWidenedAddendReadsXzr")
{
    // A 128-bit add or sub whose second high half is the constant 0 (a 64-bit addend widened, as a bignum's
    // carry is) reads xzr for it (ZeroSecondHigh): adc or sbc of xzr, and no constant made for the 0.
    struct Row
    {
        std::string_view wat;
        isoline::compiler::arm64::SelectionRowId row;
    };
    for (auto const& row: std::to_array<Row>({
             { R"((module (func (param i64 i64 i64) (result i64 i64)
  (i64.add128 (local.get 0) (local.get 1) (local.get 2) (i64.const 0)))))",
               isoline::compiler::arm64::SelectionRowId::I64Add128ZeroHigh },
             { R"((module (func (param i64 i64 i64) (result i64 i64)
  (i64.sub128 (local.get 0) (local.get 1) (local.get 2) (i64.const 0)))))",
               isoline::compiler::arm64::SelectionRowId::I64Sub128ZeroHigh },
         }))
    {
        CAPTURE(row.wat);
        auto const selected =
            selectOf(isoline::compiler::arm64::testing::bytesOf(row.wat), SelectionOptions {});
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(selected->statistics.hitsOf(row.row) == 1);
        CHECK_FALSE(contains(names, "MoveConstant"));
    }
}

TEST_CASE("Arm64Selector.tableZerosViewIsOneLoadFromTheContext")
{
    // Table 0's view is the context's table0 (x27 + InstanceContextField::Table0), one load, as memory 0's is
    // memory0; another table's is two, the context's tables, then its entry.
    constexpr auto Wat = std::string_view { R"((module
  (type $t (func (param i32) (result i32)))
  (table $first 2 funcref)
  (table $second 2 funcref)
  (func (param i32 i32) (result i32)
    (i32.add (call_indirect $first (type $t) (local.get 0) (local.get 1)) (table.size $second))))
)" };
    auto const selected = selectOf(isoline::compiler::arm64::testing::bytesOf(Wat), SelectionOptions {});
    auto const& function = *selected->function;
    auto const contextRegister = isoline::compiler::machine::RegisterName::of(
        isoline::compiler::arm64::physical(isoline::compiler::arm64::InstanceContextRegister));
    auto const countOf = [&](isoline::compiler::InstanceContextField field) {
        auto const displacement = static_cast<int64_t>(isoline::compiler::layoutOf(field).offset);
        auto count = 0;
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const index: function.instructions(isoline::compiler::machine::BlockId { block }))
                for (auto const& operand: function.operands(index))
                    if (auto const* address =
                            std::get_if<isoline::compiler::machine::MemoryOperand>(&operand);
                        address != nullptr && address->base == contextRegister
                        && address->displacement == displacement)
                        ++count;
        return count;
    };
    CHECK(countOf(isoline::compiler::InstanceContextField::Table0) == 1); // call_indirect's table 0
    CHECK(countOf(isoline::compiler::InstanceContextField::Tables) == 1); // table.size's table 1
}

TEST_CASE("Arm64Selector.aWrappedSingleBitTestBranchesOnTheBit")
{
    // A branch on i32.wrap_i64 of a single-bit i64.and below bit 32 tests that bit of the and's operand
    // (BranchBitTest: tbnz), the and and the wrap folded; a bit at or past 32, which the wrap drops, does
    // not.
    struct Row
    {
        uint64_t mask;
        bool folds;
    };
    for (auto const& row:
         std::to_array<Row>({ { 2, true }, { uint64_t { 1 } << 31, true }, { uint64_t { 1 } << 40, false } }))
    {
        auto const wat = std::format(R"((module (func (param i64) (result i32)
  (if (result i32) (i32.wrap_i64 (i64.and (local.get 0) (i64.const {}))) (then (i32.const 1)) (else (i32.const 0))))))",
                                     row.mask);
        CAPTURE(row.mask);
        auto const selected = selectOf(isoline::compiler::arm64::testing::bytesOf(wat), SelectionOptions {});
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK((selected->statistics.hitsOf(isoline::compiler::arm64::SelectionRowId::BranchBitTest) == 1)
              == row.folds);
        CHECK(contains(names, "Tbnz") == row.folds);
        CHECK(contains(names, "AndImmediateX") != row.folds);
    }
}

TEST_CASE("Arm64Selector.zeroExtendingOperationsWriteOnlyWRegisters")
{
    // ZeroExtendingI32Operations vouches that its results' upper halves are zero, which memory checks rely
    // on to skip zero-extending an index: every row of each emits W forms alone (its form and its second
    // one), whose destination is a W register. The selector still checks what each row emitted; this holds
    // the list to the table, so that a row of another width added to a listed operation fails here.
    using isoline::compiler::arm64::encodingRow;
    using isoline::compiler::arm64::Mnemonic;
    using isoline::compiler::arm64::RegisterView;
    using isoline::compiler::arm64::RowWidth;
    auto const writesW = [](Mnemonic form) {
        auto const& row = encodingRow(form);
        return row.width == RowWidth::W32 && !row.slots.empty()
               && row.slots.front().view == RegisterView::Word;
    };
    auto const allRowsWriteW = [&](isoline::compiler::intermediate::Operation operation) {
        auto rows = 0;
        for (auto const& row: SelectionTable)
        {
            if (row.root != operation)
                continue;
            ++rows;
            if (!writesW(row.emitter.form)
                || (row.emitter.alternate != Mnemonic::Brk && !writesW(row.emitter.alternate)))
                return false;
        }
        return rows != 0;
    };
    for (auto const operation: isoline::compiler::arm64::ZeroExtendingI32Operations)
    {
        INFO(std::to_underlying(operation));
        CHECK(allRowsWriteW(operation));
    }
    // The check is no tautology: an X row, and an I32 operation one of whose rows is X, fail it.
    CHECK_FALSE(allRowsWriteW(isoline::compiler::intermediate::Operation::I64Add));
    CHECK_FALSE(allRowsWriteW(isoline::compiler::intermediate::Operation::I64Mul));
}

TEST_CASE("Arm64Selector.anIndexAWInstructionWroteIsNotZeroExtendedAgain")
{
    // A check of an index a W instruction wrote takes its register as it is (the write cleared its upper
    // half): an i32.add's, a W load's, an i32.wrap_i64's W move. Every other index is zero-extended by a W
    // move first: a function's parameter (AAPCS64 leaves its upper half unspecified), a call's result, and a
    // block's or a loop's parameter (a merge of what its edges pass, though each edge passes a W write); each
    // check of one takes its own move.
    struct Row
    {
        std::string_view name;
        std::string_view wat;
        uint32_t codeIndex;
        std::size_t moves;
    };
    for (auto const& row: std::to_array<Row>({
             { "an i32.add's",
               "(module (memory 1) (func (param i32) (result i64) (i64.load (i32.add (local.get 0) "
               "(i32.const 64)))))",
               0,
               0 },
             { "an i32.sub's",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.sub (local.get 0) "
               "(local.get 1)))))",
               0,
               0 },
             { "an i32.mul's",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.mul (local.get 0) "
               "(local.get 1)))))",
               0,
               0 },
             { "an i32.add of a product's",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.add (local.get 0) "
               "(i32.mul (local.get 0) (local.get 1))))))",
               0,
               0 },
             { "an i32.add of a shift's",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.add (local.get 0) "
               "(i32.shl (local.get 1) (i32.const 3))))))",
               0,
               0 },
             { "an i32.and's",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.and (local.get 0) "
               "(local.get 1)))))",
               0,
               0 },
             { "an i32.or's, its own orr",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.or (local.get 0) "
               "(local.get 1)))))",
               0,
               1 },
             { "an i32.xor's",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.xor (local.get 0) "
               "(i32.const 255)))))",
               0,
               0 },
             { "an i32.shl's",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.shl (local.get 0) "
               "(local.get 1)))))",
               0,
               0 },
             { "an i32.shl by a constant's",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.shl (local.get 0) "
               "(i32.const 4)))))",
               0,
               0 },
             { "an i32.shr_s's",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.shr_s (local.get 0) "
               "(i32.const 4)))))",
               0,
               0 },
             { "an i32.shr_u's",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.shr_u (local.get 0) "
               "(local.get 1)))))",
               0,
               0 },
             { "an i32.rotl's",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.rotl (local.get 0) "
               "(local.get 1)))))",
               0,
               0 },
             { "an i32.rotr by a constant's",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.rotr (local.get 0) "
               "(i32.const 7)))))",
               0,
               0 },
             { "an i32.wrap_i64 of a shift right by 61, known below 2^32: no move",
               "(module (memory 1) (func (param i64) (result i64) (i64.load (i32.wrap_i64 (i64.shr_u "
               "(local.get 0) (i64.const 61))))))",
               0,
               0 },
             { "an i32.wrap_i64 of a zero extension, known below 2^32: the extend's W move alone",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.wrap_i64 "
               "(i64.extend_i32_u (local.get 0))))))",
               0,
               1 },
             { "a parameter's",
               "(module (memory 1) (func (param i32) (result i64) (i64.load (local.get 0))))",
               0,
               1 },
             { "a loaded value's",
               "(module (memory 1) (func (param i32) (result i64) (i64.load (i32.load (local.get 0)))))",
               0,
               1 },
             { "an i32.sub's, through a block's result",
               "(module (memory 1) (func (param i32) (result i64) (i64.load (block (result i32)"
               " (br_if 0 (i32.sub (local.get 0) (i32.const 8)) (local.get 0)) (drop) (i32.const 16)))))",
               0,
               1 },
             { "a call's result",
               "(module (memory 1) (func $f (result i32) (i32.const 8)) (func (result i64) (i64.load (call "
               "$f))))",
               1,
               1 },
             { "a loop's parameter",
               "(module (memory 1) (func (param i32) (result i64) (local i64)"
               " (loop $l (local.set 1 (i64.load (local.get 0)))"
               " (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 8))))) (local.get 1)))",
               0,
               1 },
         }))
    {
        INFO(row.name);
        auto options =
            SelectionOptions { .minimums = isoline::compiler::arm64::testing::MemoryMinimums::Declared };
        options.translation.codeIndex = row.codeIndex;
        auto const selected = selectOf(isoline::compiler::arm64::testing::bytesOf(row.wat), options);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::cmp_equal(std::ranges::count(names, std::string_view { "OrrW" }), row.moves));
    }
}

TEST_CASE("Arm64Selector.everyRowIsExercised")
{
    auto hits = std::vector<uint64_t>(SelectionRowCount, 0);
    auto const allocator =
        isoline::compiler::registerallocation::LinearScanAllocator { isoline::compiler::CompileLimits {} };
    auto all = numericExamples();
    std::ranges::move(foldingExamples(), std::back_inserter(all));
    std::ranges::move(frameExamples(), std::back_inserter(all));
    std::ranges::move(memoryExamples(), std::back_inserter(all));
    std::ranges::move(vectorExamples(), std::back_inserter(all));
    for (auto const& example: all)
    {
        INFO(example.name);
        auto selected =
            example.wat.empty()
                ? selectOf(example.module, example.options)
                : selectOf(isoline::compiler::arm64::testing::bytesOf(example.wat), example.options);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        for (auto const index: std::views::iota(std::size_t { 0 }, SelectionRowCount))
        {
            auto const rowHits =
                selected->statistics.hitsOf(static_cast<isoline::compiler::arm64::SelectionRowId>(index));
            if (rowHits == 0)
                continue;
            hits[index] += rowHits;
            INFO(SelectionTable[index].name);
            for (auto const& alternatives: expectedNamesOf(SelectionTable[index]))
                CHECK(std::ranges::any_of(alternatives,
                                          [&](std::string_view name) { return contains(names, name); }));
        }
        // What selection emits, the register allocator takes: arm64's constraints are its rows'.
        auto const target = isoline::compiler::arm64::testing::targetOf(
            isoline::compiler::arm64::testing::descriptionOf(example.options.features));
        auto& function = *selected->function;
        auto allocationArena = isoline::compiler::testing::AllocationArena { selected->translated->memory };
        auto const frame = allocator.allocate(function,
                                              target,
                                              selected->translated->module->frameCost(0),
                                              isoline::compiler::arm64::testing::neverInterrupted,
                                              *allocationArena);
        REQUIRE(frame.has_value());
        CHECK(isoline::compiler::machine::verifyAllocatedMachineFunction(function, target).has_value());
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, SelectionRowCount))
    {
        // An Unlowered row refuses rather than selects: none since P5b Task 7.
        if (SelectionTable[index].emitter.kind == EmitterKind::Unlowered)
            continue;
        INFO(SelectionTable[index].name);
        CHECK(hits[index] > 0);
    }
}

TEST_CASE("Arm64Selector.immediatePatterns")
{
    struct Case
    {
        std::string_view name;             ///< What it is.
        ValueType type;                    ///< The operand type.
        Bytes constant;                    ///< The constant.
        Bytes operation;                   ///< The operation.
        std::string_view form;             ///< The form it selects.
        std::array<int64_t, 2> immediates; ///< Its immediates after the registers.
    };
    auto const cases = std::to_array<Case>({
        { "add x, 4095 → add imm", I64, i64Const(4095), { 0x7C }, "AddImmediateX", { 4095, 0 } },
        { "add x, 4096 → add imm, lsl 12", I64, i64Const(4096), { 0x7C }, "AddImmediateX", { 1, 1 } },
        { "add x, -8 → sub", I64, i64Const(-8), { 0x7C }, "SubImmediateX", { 8, 0 } },
        { "i32 add x, -8 → sub", I32, i32Const(-8), { 0x6A }, "SubImmediateW", { 8, 0 } },
        { "sub x, -8 → add", I32, i32Const(-8), { 0x6B }, "AddImmediateW", { 8, 0 } },
        { "i32.shl x, 33 → lsl #1", I32, i32Const(33), { 0x74 }, "UbfmW", { 31, 30 } },
        { "i64.shl x, 65 → lsl #1", I64, i64Const(65), { 0x86 }, "UbfmX", { 63, 62 } },
        { "i32.shr_u x, 33 → lsr #1", I32, i32Const(33), { 0x76 }, "UbfmW", { 1, 31 } },
        { "i64.shr_s x, 65 → asr #1", I64, i64Const(65), { 0x87 }, "SbfmX", { 1, 63 } },
    });
    for (auto const& entry: cases)
    {
        INFO(entry.name);
        auto selected = selectOf(
            moduleOf(entry.type, entry.type, code({ localGet(0), entry.constant, entry.operation, drop() })));
        auto const instructions = instructionsOf(*selected->function);
        INFO(joined(namesOf(*selected->function)));
        auto const found = named(instructions, entry.form);
        REQUIRE(found.size() == 1);
        CHECK(immediateAt(found[0], 2) == entry.immediates[0]);
        CHECK(immediateAt(found[0], 3) == entry.immediates[1]);
        CHECK_FALSE(contains(namesOf(*selected->function), "MoveConstant"));
    }
    SECTION("and x, 0xFF00 → and imm")
    {
        auto selected =
            selectOf(moduleOf(I64, I64, code({ localGet(0), i64Const(0xFF00), { 0x83 }, drop() })));
        auto const found = named(instructionsOf(*selected->function), "AndImmediateX");
        REQUIRE(found.size() == 1);
        CHECK(immediateAt(found[0], 2) == 0xFF00);
        CHECK_FALSE(contains(namesOf(*selected->function), "MoveConstant"));
    }
    SECTION("and x, 0x1234 → synthesized + and")
    {
        auto selected =
            selectOf(moduleOf(I64, I64, code({ localGet(0), i64Const(0x1234), { 0x83 }, drop() })));
        auto const instructions = instructionsOf(*selected->function);
        auto const constants = named(instructions, "MoveConstant");
        REQUIRE(constants.size() == 1);
        CHECK(immediateAt(constants[0], 1) == 0x1234);
        CHECK(immediateAt(constants[0], 2)
              == std::to_underlying(isoline::compiler::arm64::OperandWidth::X64));
        CHECK(named(instructions, "AndX").size() == 1);
        CHECK(named(instructions, "AndImmediateX").empty());
    }
    SECTION("a 32-bit constant keeps its width")
    {
        auto selected = selectOf(moduleOf(I32, I32, code({ localGet(0), i32Const(-2), { 0x6C }, drop() })));
        auto const constants = named(instructionsOf(*selected->function), "MoveConstant");
        REQUIRE(constants.size() == 1);
        CHECK(immediateAt(constants[0], 1) == 0xFFFF'FFFE);
        CHECK(immediateAt(constants[0], 2)
              == std::to_underlying(isoline::compiler::arm64::OperandWidth::W32));
    }
    SECTION("cmp x, -8 → cmn")
    {
        auto selected = selectOf(moduleOf(I32, I32, code({ localGet(0), i32Const(-8), { 0x48 }, drop() })));
        auto const found = named(instructionsOf(*selected->function), "AddsImmediateW");
        REQUIRE(found.size() == 1);
        CHECK(isZeroRegisterAt(found[0], 0));
        CHECK(immediateAt(found[0], 2) == 8);
    }
}

TEST_CASE("Arm64Selector.shiftedOperandFoldsOnlySingleUse")
{
    SECTION("a single use folds, its amount masked")
    {
        auto selected = selectOf(
            moduleOf(I32, I32, code({ localGet(0), localGet(1), i32Const(35), { 0x74 }, { 0x6A }, drop() })));
        auto const instructions = instructionsOf(*selected->function);
        INFO(joined(namesOf(*selected->function)));
        auto const found = named(instructions, "AddShiftedW");
        REQUIRE(found.size() == 1);
        CHECK(immediateAt(found[0], 3) == 0); // lsl
        CHECK(immediateAt(found[0], 4) == 3); // 35 & 31
        CHECK(named(instructions, "UbfmW").empty());
        CHECK(named(instructions, "MoveConstant").empty());
    }
    SECTION("a shift right folds as its own shift type")
    {
        auto selected = selectOf(
            moduleOf(I64, I64, code({ localGet(0), localGet(1), i64Const(5), { 0x87 }, { 0x85 }, drop() })));
        auto const found = named(instructionsOf(*selected->function), "EorShiftedX");
        REQUIRE(found.size() == 1);
        CHECK(immediateAt(found[0], 3) == 2); // asr
        CHECK(immediateAt(found[0], 4) == 5);
    }
    SECTION("a shift of two uses stays")
    {
        // (x + s) ^ s, s = y << 3: s has two uses, so neither folds it.
        auto selected = selectOf(moduleOf(I32,
                                          I32,
                                          code({ localGet(0),
                                                 localGet(1),
                                                 i32Const(3),
                                                 { 0x74 },
                                                 localTee(2),
                                                 { 0x6A },
                                                 localGet(2),
                                                 { 0x73 },
                                                 drop() })));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(contains(names, "UbfmW"));
        CHECK(contains(names, "AddW"));
        CHECK(contains(names, "EorW"));
        CHECK_FALSE(contains(names, "AddShiftedW"));
        CHECK_FALSE(contains(names, "EorShiftedW"));
    }
    SECTION("a shift by a register stays")
    {
        auto selected = selectOf(
            moduleOf(I32, I32, code({ localGet(0), localGet(1), localGet(2), { 0x74 }, { 0x6A }, drop() })));
        auto const names = namesOf(*selected->function);
        CHECK(contains(names, "LslvW"));
        CHECK(contains(names, "AddW"));
    }
}

TEST_CASE("Arm64Selector.shiftedOperandFoldsFromEitherSideOfACommutingRoot")
{
    // shl(y, k) op x, the shift first: add, and, or and xor commute, so it folds as x op (y shifted).
    struct Case
    {
        std::string_view name; ///< What it is.
        ValueType type;        ///< The operands' type.
        Bytes shift;           ///< The shift's opcode.
        Bytes root;            ///< The root's opcode.
        std::string_view form; ///< The shifted form it selects.
        int64_t shiftType;     ///< The form's shift field.
    };
    auto const cases = std::to_array<Case>({
        { "i32 shl first into add", I32, { 0x74 }, { 0x6A }, "AddShiftedW", 0 },
        { "i32 shr_u first into xor", I32, { 0x76 }, { 0x73 }, "EorShiftedW", 1 },
        { "i64 shr_s first into and", I64, { 0x87 }, { 0x83 }, "AndShiftedX", 2 },
        { "i64 shl first into or", I64, { 0x86 }, { 0x84 }, "OrrShiftedX", 0 },
    });
    for (auto const& entry: cases)
    {
        INFO(entry.name);
        auto const amount = entry.type == I32 ? i32Const(13) : i64Const(13);
        auto selected =
            selectOf(moduleOf(entry.type,
                              entry.type,
                              code({ localGet(1), amount, entry.shift, localGet(0), entry.root, drop() })));
        auto const instructions = instructionsOf(*selected->function);
        INFO(joined(namesOf(*selected->function)));
        auto const found = named(instructions, entry.form);
        REQUIRE(found.size() == 1);
        // The unshifted operand is x (local 0), the shifted one y (local 1): copied out in order (OrrX).
        auto const copies = named(instructions, "OrrX");
        REQUIRE(copies.size() >= 2);
        CHECK(registerAt(found[0], 1) == registerAt(copies[0], 0));
        CHECK(registerAt(found[0], 2) == registerAt(copies[1], 0));
        CHECK(immediateAt(found[0], 3) == entry.shiftType);
        CHECK(immediateAt(found[0], 4) == 13);
    }
    SECTION("sub folds only its second operand")
    {
        auto selected = selectOf(
            moduleOf(I32, I32, code({ localGet(1), i32Const(3), { 0x74 }, localGet(0), { 0x6B }, drop() })));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(contains(names, "UbfmW"));
        CHECK(contains(names, "SubW"));
        CHECK_FALSE(contains(names, "SubShiftedW"));
    }
}

TEST_CASE("Arm64Selector.rotateByAConstant")
{
    SECTION("rotl and rotr by a constant are one extr of the value with itself, rotl by k as ror by w - k")
    {
        struct Case
        {
            std::string_view name; ///< What it is.
            ValueType type;        ///< The operand type.
            Bytes constant;        ///< The amount.
            Bytes operation;       ///< rotl or rotr.
            std::string_view form; ///< ExtrW or ExtrX.
            int64_t rotation;      ///< The ror amount.
        };
        auto const cases = std::to_array<Case>({
            { "i32.rotl x, 7 → ror #25", I32, i32Const(7), { 0x77 }, "ExtrW", 25 },
            { "i32.rotr x, 39 → ror #7", I32, i32Const(39), { 0x78 }, "ExtrW", 7 },
            { "i32.rotl x, 32 → ror #0", I32, i32Const(32), { 0x77 }, "ExtrW", 0 },
            { "i64.rotl x, 1 → ror #63", I64, i64Const(1), { 0x89 }, "ExtrX", 63 },
            { "i64.rotr x, 64 → ror #0", I64, i64Const(64), { 0x8A }, "ExtrX", 0 },
        });
        for (auto const& entry: cases)
        {
            INFO(entry.name);
            auto selected = selectOf(moduleOf(
                entry.type, entry.type, code({ localGet(0), entry.constant, entry.operation, drop() })));
            auto const instructions = instructionsOf(*selected->function);
            auto const names = namesOf(*selected->function);
            INFO(joined(names));
            auto const found = named(instructions, entry.form);
            REQUIRE(found.size() == 1);
            CHECK(registerAt(found[0], 1) == registerAt(found[0], 2));
            CHECK(immediateAt(found[0], 3) == entry.rotation);
            CHECK_FALSE(contains(names, "MoveConstant"));
            CHECK_FALSE(contains(names, "RorvW"));
            CHECK_FALSE(contains(names, "RorvX"));
        }
    }
    SECTION("a single-use rotate by a constant folds into and, or and xor as ror")
    {
        // x ^ rotl(y, 7): eor x, y, ror #25.
        auto selected = selectOf(
            moduleOf(I32, I32, code({ localGet(0), localGet(1), i32Const(7), { 0x77 }, { 0x73 }, drop() })));
        auto const instructions = instructionsOf(*selected->function);
        INFO(joined(namesOf(*selected->function)));
        auto const found = named(instructions, "EorShiftedW");
        REQUIRE(found.size() == 1);
        CHECK(immediateAt(found[0], 3) == 3); // ror
        CHECK(immediateAt(found[0], 4) == 25);
        CHECK(named(instructions, "ExtrW").empty());
        // rotr(y, 9) | x, the rotate first: orr x, y, ror #9.
        auto first = selectOf(
            moduleOf(I64, I64, code({ localGet(1), i64Const(9), { 0x8A }, localGet(0), { 0x84 }, drop() })));
        auto const orrs = named(instructionsOf(*first->function), "OrrShiftedX");
        REQUIRE(orrs.size() == 1);
        CHECK(immediateAt(orrs[0], 3) == 3);
        CHECK(immediateAt(orrs[0], 4) == 9);
    }
    SECTION("a rotate never folds into add or sub, whose shift field reserves ror")
    {
        auto selected = selectOf(
            moduleOf(I32, I32, code({ localGet(0), localGet(1), i32Const(7), { 0x77 }, { 0x6A }, drop() })));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(contains(names, "ExtrW"));
        CHECK(contains(names, "AddW"));
        CHECK_FALSE(contains(names, "AddShiftedW"));
    }
}

TEST_CASE("Arm64Selector.vectorShiftByAConstant")
{
    // A constant count is one shl, sshr or ushr by its immediate, masked to the lane's bits, with no count
    // through a General register; a count of 0 modulo the lane's bits is shl #0, which sshr and ushr cannot
    // encode.
    struct Case
    {
        std::string_view shift; ///< The operation.
        int32_t count;          ///< Its constant count.
        std::string_view form;  ///< The form it selects.
        int64_t immediate;      ///< Its count immediate.
    };
    auto const cases = std::to_array<Case>({
        { "i8x16.shl", 3, "ShlSixteenBytes", 3 },
        { "i8x16.shr_s", 9, "SshrSixteenBytes", 1 },
        { "i8x16.shr_u", 5, "UshrSixteenBytes", 5 },
        { "i8x16.shr_u", 8, "ShlSixteenBytes", 0 },
        { "i16x8.shl", 17, "ShlEightHalfwords", 1 },
        { "i16x8.shr_s", 15, "SshrEightHalfwords", 15 },
        { "i32x4.shl", 12, "ShlFourWords", 12 },
        { "i32x4.shr_u", 25, "UshrFourWords", 25 },
        { "i32x4.shr_s", 32, "ShlFourWords", 0 },
        { "i64x2.shr_s", 63, "SshrTwoDoublewords", 63 },
        { "i64x2.shr_u", 65, "UshrTwoDoublewords", 1 },
    });
    for (auto const& entry: cases)
    {
        auto const wat =
            std::format("(module (func (param v128) (result v128) ({} (local.get 0) (i32.const {}))))",
                        entry.shift,
                        entry.count);
        INFO(wat);
        auto selected = selectOf(isoline::compiler::arm64::testing::bytesOf(wat), SelectionOptions {});
        auto const instructions = instructionsOf(*selected->function);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        auto const found = named(instructions, entry.form);
        REQUIRE(found.size() == 1);
        CHECK(immediateAt(found[0], 2) == entry.immediate);
        for (auto const absent: std::to_array<std::string_view>(
                 { "MoveConstant", "AndImmediateW", "DupGeneralSixteenBytes", "UshlSixteenBytes" }))
            CHECK_FALSE(contains(names, absent));
    }
    SECTION("a count of a register keeps the sequence")
    {
        auto selected =
            selectOf(isoline::compiler::arm64::testing::bytesOf(
                         "(module (func (param v128 i32) (result v128) (i8x16.shr_u (local.get 0) "
                         "(local.get 1))))"),
                     SelectionOptions {});
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(contains(names, "UshlSixteenBytes"));
        CHECK_FALSE(contains(names, "UshrSixteenBytes"));
    }
}

TEST_CASE("Arm64Selector.shuffleOfAShuffleComposes")
{
    // blake3's rotation by 16 as two shuffles, each of one doubleword's halfword pairs: composed, one rev32.
    constexpr auto Rotation = std::string_view {
        "(module (func (param v128) (result v128) (i8x16.shuffle 0 1 2 3 4 5 6 7 10 11 8 9 14 15 12 13 "
        "(i8x16.shuffle 2 3 0 1 6 7 4 5 8 9 10 11 12 13 14 15 (local.get 0) (local.get 0)) (local.get 0))))"
    };
    SECTION("the composition matches a pattern of the inner shuffle's operands")
    {
        auto selected = selectOf(isoline::compiler::arm64::testing::bytesOf(Rotation), SelectionOptions {});
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::count(names, std::string_view { "Rev32EightHalfwords" }) == 1);
        CHECK_FALSE(contains(names, "TblOneRegister"));
        CHECK_FALSE(contains(names, "LoadVectorConstant"));
    }
    SECTION("a composition costlier than its two shuffles is not made")
    {
        // The inner interleaves words of a and b (zip1), the outer swaps its doublewords (ext): two
        // instructions, cheaper than the one table of both their composition is, so they stay apart.
        auto selected = selectOf(isoline::compiler::arm64::testing::bytesOf(
                                     "(module (func (param v128 v128) (result v128) (i8x16.shuffle 8 9 10 11 "
                                     "12 13 14 15 0 1 2 3 4 5 6 7 (i8x16.shuffle 0 1 2 3 16 17 18 19 4 5 6 7 "
                                     "20 21 22 23 (local.get 0) (local.get 1)) (local.get 0))))"),
                                 SelectionOptions {});
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(contains(names, "Zip1FourWords"));
        CHECK(contains(names, "ExtSixteenBytes"));
        CHECK_FALSE(contains(names, "TblTwoRegisters"));
    }
    SECTION("an inner shuffle of another use stays")
    {
        auto selected = selectOf(
            isoline::compiler::arm64::testing::bytesOf(
                "(module (func (param v128) (result v128) (local v128) (local.set 1 (i8x16.shuffle 2 3 "
                "0 1 6 7 4 5 8 9 10 11 12 13 14 15 (local.get 0) (local.get 0))) (v128.xor (local.get 1) "
                "(i8x16.shuffle 0 1 2 3 4 5 6 7 10 11 8 9 14 15 12 13 (local.get 1) (local.get 1)))))"),
            SelectionOptions {});
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::count(names, std::string_view { "TblOneRegister" }) == 2);
        CHECK_FALSE(contains(names, "Rev32EightHalfwords"));
    }
}

TEST_CASE("Arm64Selector.aBitSelectCopiesTheOperandThatEndsThere")
{
    // v128.bitselect copies one operand into its result, which its instruction then keeps: the mask (bsl),
    // or, where the first or the second operand ends at the select (of one use, defined earlier in the
    // block), that one (bif inserting the second's bits where the mask is clear, bit the first's where it is
    // set), whose register the allocator may then leave the result in. A mask live on is never the copied one
    // then.
    struct Case
    {
        std::string_view body; ///< The function's body: of v128 parameters 0, 1 and 2.
        std::string_view form; ///< The select's form.
    };
    auto const cases = std::to_array<Case>({
        { "(v128.bitselect (local.get 0) (local.get 1) (local.get 2))", "BslSixteenBytes" },
        { "(v128.bitselect (v128.not (local.get 0)) (local.get 1) (local.get 2))", "BifSixteenBytes" },
        { "(v128.bitselect (local.get 0) (v128.not (local.get 1)) (local.get 2))", "BitSixteenBytes" },
        { "(v128.bitselect (v128.not (local.get 0)) (v128.not (local.get 1)) (local.get 2))",
          "BifSixteenBytes" },
        // A first operand of another use lives on: the second ends there.
        { "(local.set 3 (v128.not (local.get 0))) (v128.xor (local.get 3) (v128.bitselect (local.get 3) "
          "(v128.not (local.get 1)) (local.get 2)))",
          "BitSixteenBytes" },
        // Of another use each: the mask is copied.
        { "(local.set 3 (v128.not (local.get 0))) (v128.xor (local.get 3) (v128.bitselect (local.get 3) "
          "(local.get 3) (local.get 2)))",
          "BslSixteenBytes" },
    });
    for (auto const& entry: cases)
    {
        auto const wat =
            std::format("(module (func (param v128 v128 v128) (result v128) (local v128) {}))", entry.body);
        INFO(wat);
        auto selected = selectOf(isoline::compiler::arm64::testing::bytesOf(wat), SelectionOptions {});
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        auto const selects = std::ranges::count(names, std::string_view { "BslSixteenBytes" })
                             + std::ranges::count(names, std::string_view { "BifSixteenBytes" })
                             + std::ranges::count(names, std::string_view { "BitSixteenBytes" });
        CHECK(selects == 1);
        CHECK(contains(names, entry.form));
    }
}

TEST_CASE("Arm64Selector.productBySplatTakesLaneZero")
{
    // f32x4.mul and f64x2.mul by a single-use splat of a scalar, on either side: one fmul by lane 0 of the
    // scalar's register, no dup; a splat of another use stays, and the product takes its register.
    struct Case
    {
        std::string_view body; ///< The function's body: of v128 parameter 0, f32 1 and f64 2.
        std::string_view form; ///< The form it selects.
        bool isFolded;         ///< Whether the splat folds.
    };
    auto const cases = std::to_array<Case>({
        { "(f32x4.mul (local.get 0) (f32x4.splat (local.get 1)))", "FmulLaneZeroFourSingles", true },
        { "(f32x4.mul (f32x4.splat (local.get 1)) (local.get 0))", "FmulLaneZeroFourSingles", true },
        { "(f64x2.mul (local.get 0) (f64x2.splat (local.get 2)))", "FmulLaneZeroTwoDoubles", true },
        { "(f64x2.mul (f64x2.splat (local.get 2)) (local.get 0))", "FmulLaneZeroTwoDoubles", true },
        { "(local.set 3 (f32x4.splat (local.get 1))) (f32x4.add (local.get 3) (f32x4.mul (local.get 0) "
          "(local.get 3)))",
          "FmulFourSingles",
          false },
    });
    for (auto const& entry: cases)
    {
        auto const wat =
            std::format("(module (func (param v128 f32 f64) (result v128) (local v128) {}))", entry.body);
        INFO(wat);
        auto selected = selectOf(isoline::compiler::arm64::testing::bytesOf(wat), SelectionOptions {});
        auto const instructions = instructionsOf(*selected->function);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        auto const products = named(instructions, entry.form);
        REQUIRE(products.size() == 1);
        auto const dups = std::ranges::count(names, std::string_view { "DupElementFourWords" })
                          + std::ranges::count(names, std::string_view { "DupElementTwoDoublewords" });
        CHECK(dups == (entry.isFolded ? 0 : 1));
    }
}

TEST_CASE("Arm64Selector.conversionOfAHighHalf")
{
    // f64x2.convert_low_i32x4_{s,u} of a single-use shuffle whose low doubleword is an operand's high one:
    // sshll2 or ushll2 of that operand, then the conversion; no dup, no shuffle. Any other shuffle stays.
    struct Case
    {
        std::string_view body;    ///< Of v128 parameters 0 and 1.
        std::string_view widen;   ///< The widening form, or empty where nothing folds.
        std::string_view convert; ///< The conversion.
    };
    auto const cases = std::to_array<Case>({
        { "(f64x2.convert_low_i32x4_u (i8x16.shuffle 8 9 10 11 12 13 14 15 8 9 10 11 12 13 14 15 "
          "(local.get 0) (local.get 0)))",
          "Ushll2TwoDoublewords",
          "UcvtfTwoDoubles" },
        { "(f64x2.convert_low_i32x4_s (i8x16.shuffle 24 25 26 27 28 29 30 31 0 1 2 3 4 5 6 7 (local.get 0) "
          "(local.get 1)))",
          "Sshll2TwoDoublewords",
          "ScvtfTwoDoubles" },
        { "(f64x2.convert_low_i32x4_u (i8x16.shuffle 12 13 14 15 8 9 10 11 0 1 2 3 4 5 6 7 (local.get 0) "
          "(local.get 0)))",
          "",
          "UcvtfTwoDoubles" },
    });
    for (auto const& entry: cases)
    {
        auto const wat = std::format("(module (func (param v128 v128) (result v128) {}))", entry.body);
        INFO(wat);
        auto selected = selectOf(isoline::compiler::arm64::testing::bytesOf(wat), SelectionOptions {});
        auto const instructions = instructionsOf(*selected->function);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(contains(names, entry.convert));
        if (entry.widen.empty())
        {
            CHECK_FALSE(contains(names, "Ushll2TwoDoublewords"));
            CHECK(contains(names, "UshllTwoDoublewords"));
            continue;
        }
        auto const widened = named(instructions, entry.widen);
        REQUIRE(widened.size() == 1);
        CHECK_FALSE(contains(names, "DupElementTwoDoublewords"));
        CHECK_FALSE(contains(names, "TblOneRegister"));
        CHECK_FALSE(contains(names, "ExtSixteenBytes"));
        CHECK_FALSE(contains(names, "UshllTwoDoublewords"));
        CHECK_FALSE(contains(names, "SshllTwoDoublewords"));
    }
}

TEST_CASE("Arm64Selector.unsignedDivisionByAConstantMultiplies")
{
    // i32.div_u and i32.rem_u by a nonzero constant: no udiv and no zero-divisor trap, the divisor's plan
    // (machine/ConstantDivision.hpp) in its instructions. Arm64Executed checks the values.
    struct Case
    {
        std::string_view name;                     ///< What it is.
        int32_t divisor;                           ///< The constant.
        uint8_t opcode;                            ///< div_u or rem_u.
        std::vector<std::string_view> present;     ///< The forms it emits.
        std::vector<std::string_view> absent = {}; ///< The forms it does not.
    };
    auto const cases = std::to_array<Case>({
        { "div_u by 8: lsr", 8, 0x6E, { "UbfmW" }, { "UmaddlX", "AndImmediateW" } },
        { "rem_u by 8: and", 8, 0x70, { "AndImmediateW" }, { "UmaddlX", "UbfmW" } },
        { "rem_u by 1: 0", 1, 0x70, {}, { "AndImmediateW", "UbfmW", "UmaddlX" } },
        { "div_u by 10: umull, lsr", 10, 0x6E, { "MoveConstant", "UmaddlX", "UbfmX" }, { "AddExtendedX" } },
        { "div_u by 7: umull, the high word plus a, lsr",
          7,
          0x6E,
          { "MoveConstant", "UmaddlX", "AddExtendedX", "UbfmX" } },
        { "rem_u by 139968: the quotient's msub", 139968, 0x70, { "UmaddlX", "UbfmX", "MsubW" } },
        { "div_u by 0xFFFFFFFF", -1, 0x6E, { "UmaddlX", "UbfmX" } },
    });
    for (auto const& entry: cases)
    {
        INFO(entry.name);
        auto selected = selectOf(
            moduleOf(I32, I32, code({ localGet(0), i32Const(entry.divisor), { entry.opcode }, drop() })));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        for (auto const name: entry.present)
            CHECK(contains(names, name));
        for (auto const name: entry.absent)
            CHECK_FALSE(contains(names, name));
        CHECK_FALSE(contains(names, "UdivW"));
        CHECK_FALSE(contains(names, "TrapIfZero"));
    }
    SECTION("a zero divisor keeps the division and its trap")
    {
        auto selected = selectOf(moduleOf(I32, I32, code({ localGet(0), i32Const(0), { 0x6E }, drop() })));
        auto const names = namesOf(*selected->function);
        CHECK(contains(names, "TrapIfZero"));
        CHECK(contains(names, "UdivW"));
    }
}

TEST_CASE("Arm64Selector.compareIntoBranchForms")
{
    struct Case
    {
        std::string_view name;      ///< What it is.
        ValueType type;             ///< The operand type.
        Bytes condition;            ///< The condition's code.
        std::string_view form;      ///< The branch it selects.
        std::optional<int64_t> bit; ///< tbz's and tbnz's bit.
    };
    auto const cases = std::to_array<Case>({
        { "i32 eq 0 → cbz", I32, code({ localGet(0), i32Const(0), { 0x46 } }), "CbzW", std::nullopt },
        { "i64 eq 0 → cbz", I64, code({ localGet(0), i64Const(0), { 0x51 } }), "CbzX", std::nullopt },
        { "i32 eqz → cbz", I32, code({ localGet(0), { 0x45 } }), "CbzW", std::nullopt },
        { "i64 ne 0 → cbnz", I64, code({ localGet(0), i64Const(0), { 0x52 } }), "CbnzX", std::nullopt },
        { "and(x, 1 << 4) != 0 → tbnz",
          I32,
          code({ localGet(0), i32Const(16), { 0x71 }, i32Const(0), { 0x47 } }),
          "Tbnz",
          4 },
        { "and(x, 1 << 4) → tbnz", I32, code({ localGet(0), i32Const(16), { 0x71 } }), "Tbnz", 4 },
        { "and(x, 1 << 40) == 0 → tbz",
          I64,
          code({ localGet(0), i64Const(int64_t { 1 } << 40), { 0x83 }, i64Const(0), { 0x51 } }),
          "Tbz",
          40 },
        { "eqz(and(x, 1 << 63)) → tbz",
          I64,
          code({ localGet(0), i64Const(std::bit_cast<int64_t>(uint64_t { 1 } << 63)), { 0x83 }, { 0x50 } }),
          "Tbz",
          63 },
    });
    for (auto const& entry: cases)
    {
        INFO(entry.name);
        auto selected = selectOf(moduleOf(entry.type, entry.type, code({ entry.condition, ifEmpty() })));
        auto const instructions = instructionsOf(*selected->function);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        auto const found = named(instructions, entry.form);
        REQUIRE(found.size() == 1);
        if (entry.bit)
            CHECK(immediateAt(found[0], 1) == *entry.bit);
        for (auto const absent: { "SubsW",
                                  "SubsX",
                                  "SubsImmediateW",
                                  "SubsImmediateX",
                                  "CsincW",
                                  "AndImmediateW",
                                  "AndImmediateX",
                                  "MoveConstant",
                                  "CbnzW" })
            if (absent != entry.form)
                CHECK_FALSE(contains(names, absent));
    }
    SECTION("eq with a constant other than zero is no cbz")
    {
        auto selected = selectOf(moduleOf(I32, I32, code({ localGet(0), i32Const(7), { 0x46 }, ifEmpty() })));
        auto const instructions = instructionsOf(*selected->function);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(named(instructions, "SubsImmediateW").size() == 1);
        auto const branches = named(instructions, "BCond");
        REQUIRE(branches.size() == 1);
        CHECK(immediateAt(branches[0], 0) == std::to_underlying(ConditionCode::Equal));
        CHECK_FALSE(contains(names, "CbzW"));
    }
    SECTION("a bit test of two bits is no tbz")
    {
        auto selected =
            selectOf(moduleOf(I32, I32, code({ localGet(0), i32Const(24), { 0x71 }, ifEmpty() })));
        auto const names = namesOf(*selected->function);
        CHECK(contains(names, "AndImmediateW"));
        CHECK(contains(names, "CbnzW"));
        CHECK_FALSE(contains(names, "Tbnz"));
    }
    SECTION("i64 lt_u → cmp + b.lo")
    {
        auto selected = selectOf(moduleOf(I64, I64, code({ localGet(0), localGet(1), { 0x54 }, ifEmpty() })));
        auto const instructions = instructionsOf(*selected->function);
        auto const compares = named(instructions, "SubsX");
        REQUIRE(compares.size() == 1);
        CHECK(isZeroRegisterAt(compares[0], 0));
        auto const branches = named(instructions, "BCond");
        REQUIRE(branches.size() == 1);
        CHECK(immediateAt(branches[0], 0) == std::to_underlying(ConditionCode::CarryClear));
        CHECK(named(instructions, "CsincW").empty());
    }
    SECTION("a comparison of two uses sets a register")
    {
        // c = x < y, used by the branch and by an add after it: no fold.
        auto selected = selectOf(moduleOf(I32,
                                          I32,
                                          code({ localGet(0),
                                                 localGet(1),
                                                 { 0x48 },
                                                 localTee(2),
                                                 ifEmpty(),
                                                 localGet(2),
                                                 localGet(0),
                                                 { 0x6A },
                                                 drop() })));
        auto const names = namesOf(*selected->function);
        CHECK(contains(names, "CsincW"));
        CHECK(contains(names, "CbnzW"));
        CHECK_FALSE(contains(names, "BCond"));
    }
}

TEST_CASE("Arm64Selector.floatComparesHandleUnordered")
{
    // The condition each row names holds exactly where Wasm's comparison is true: on less, equal, greater,
    // and on an unordered operand (a NaN), for which only ne is.
    for (auto const& comparison: FloatComparisons)
        for (auto const relation: std::views::iota(std::size_t { 0 }, FcmpFlags.size()))
        {
            INFO(static_cast<int>(comparison.f64Opcode) << " relation " << relation);
            CHECK(holds(comparison.condition, FcmpFlags[relation]) == comparison.wasm[relation]);
        }
    for (auto const& comparison: FloatComparisons)
        for (auto const isDouble: { false, true })
        {
            auto const type = isDouble ? F64 : F32;
            auto const opcode = Bytes { isDouble ? comparison.f64Opcode : comparison.f32Opcode };
            INFO(static_cast<int>(opcode[0]));
            auto const fcmp = isDouble ? std::string_view { "FcmpD" } : std::string_view { "FcmpS" };
            {
                auto selected =
                    selectOf(moduleOf(type, type, code({ localGet(0), localGet(1), opcode, drop() })));
                auto const instructions = instructionsOf(*selected->function);
                CHECK(named(instructions, fcmp).size() == 1);
                auto const sets = named(instructions, "CsincW");
                REQUIRE(sets.size() == 1);
                CHECK(immediateAt(sets[0], 3) == std::to_underlying(*inverse(comparison.condition)));
            }
            {
                auto selected = selectOf(moduleOf(
                    type,
                    type,
                    code({ localGet(2), localGet(2), localGet(0), localGet(1), opcode, select(), drop() })));
                auto const instructions = instructionsOf(*selected->function);
                CHECK(named(instructions, fcmp).size() == 1);
                auto const selects = named(instructions, "CselW");
                REQUIRE(selects.size() == 1);
                CHECK(immediateAt(selects[0], 3) == std::to_underlying(comparison.condition));
            }
            {
                auto selected =
                    selectOf(moduleOf(type, type, code({ localGet(0), localGet(1), opcode, ifEmpty() })));
                auto const instructions = instructionsOf(*selected->function);
                CHECK(named(instructions, fcmp).size() == 1);
                auto const branches = named(instructions, "BCond");
                REQUIRE(branches.size() == 1);
                CHECK(immediateAt(branches[0], 0) == std::to_underlying(comparison.condition));
            }
        }
}

TEST_CASE("Arm64Selector.wrapWritesAWRegister")
{
    // i32.wrap_i64 of a parameter: a mov w, w (orr from wzr), which clears bits 32–63, never elided even
    // where the value is already in a register.
    auto selected = selectOf(
        moduleOf(I64, I64, code({ localGet(0), { 0xA7 }, localGet(0), { 0xA7 }, { 0x6A }, drop() })));
    auto const instructions = instructionsOf(*selected->function);
    INFO(joined(namesOf(*selected->function)));
    auto const moves = named(instructions, "OrrW");
    REQUIRE(moves.size() == 2);
    for (auto const& move: moves)
    {
        CHECK(isZeroRegisterAt(move, 1));
        CHECK_FALSE(isZeroRegisterAt(move, 2));
    }
    SECTION("so does i64.extend_i32_u")
    {
        auto extended = selectOf(moduleOf(I32, I32, code({ localGet(0), { 0xAD }, drop() })));
        CHECK(named(instructionsOf(*extended->function), "OrrW").size() == 1);
    }
}

TEST_CASE("Arm64Selector.csscRowsFallBack")
{
    struct Case
    {
        std::string_view name;                  ///< What it is.
        ValueType type;                         ///< The operand type.
        Bytes operation;                        ///< The operation.
        std::vector<std::string_view> baseline; ///< What it selects without Cssc, in order.
        std::string_view cssc;                  ///< What it selects with it.
    };
    auto const cases = std::to_array<Case>({
        { "i32.popcnt", I32, { 0x69 }, { "FmovSW", "CntEightBytes", "AddvEightBytes", "FmovWS" }, "CntW" },
        { "i64.popcnt", I64, { 0x7B }, { "FmovDX", "CntEightBytes", "AddvEightBytes", "FmovWS" }, "CntX" },
        { "i32.ctz", I32, { 0x68 }, { "RbitW", "ClzW" }, "CtzW" },
        { "i64.ctz", I64, { 0x7A }, { "RbitX", "ClzX" }, "CtzX" },
    });
    for (auto const& entry: cases)
    {
        INFO(entry.name);
        auto const module = moduleOf(entry.type, entry.type, code({ localGet(0), entry.operation, drop() }));
        auto baseline = selectOf(module);
        auto const names = namesOf(*baseline->function);
        INFO(joined(names));
        CHECK(std::ranges::search(names, entry.baseline).size() == entry.baseline.size());
        CHECK_FALSE(contains(names, entry.cssc));
        auto cssc = selectOf(module, SelectionOptions { .features = AllFeatures });
        auto const csscNames = namesOf(*cssc->function);
        CHECK(contains(csscNames, entry.cssc));
        for (auto const name: entry.baseline)
            CHECK_FALSE(contains(csscNames, name));
    }
}

TEST_CASE("Arm64Selector.argumentsPastEightArriveOnTheStack")
{
    SECTION("an argument on the stack is loaded from the caller's frame")
    {
        auto const module = isoline::compiler::translation::testing::oneFunction(
            FuncType { .params = std::vector<ValueType>(9, I64), .results = {} }, {}, code({}));
        auto const selected = selectOf(module);
        CHECK(contains(namesOf(*selected->function), "LoadIncomingGeneral"));
    }
    SECTION("eight arguments arrive in registers")
    {
        auto const module = isoline::compiler::translation::testing::oneFunction(
            FuncType { .params = std::vector<ValueType>(8, I64), .results = {} }, {}, code({}));
        auto const selected = trySelect(module);
        REQUIRE(selected.has_value());
        CHECK(named(instructionsOf(*(*selected)->function), "OrrX").size() == 8);
    }
}

TEST_CASE("Arm64Instructions.callRowsAtRunTime")
{
    // The layouts and rows PseudoTable's call rows are built with, derived again at run time: they agree with
    // the constants.
    namespace arm64 = isoline::compiler::arm64;
    namespace rows = arm64::pseudoRows;
    using isoline::compiler::machine::OperandRole;
    using isoline::compiler::machine::RegisterClass;
    auto const lead = std::array { arm64::detail::NotRead };
    auto const layout = rows::wasmCall(lead.size());
    CHECK(layout.size() == rows::DirectLayout.size());
    CHECK(rows::StubLayout.results == rows::Host.integerResults.size());
    CHECK(rows::StubLayout.result(0) == rows::StubLayout.clobber() + 1);
    // A result's position is its register's among the row's results, General then Float; none for another.
    CHECK(arm64::resultIndexOf(rows::Internal, rows::Internal.integerResults[1]) == 1);
    CHECK(arm64::resultIndexOf(rows::Internal, rows::Internal.floatResults[0])
          == rows::Internal.integerResults.size());
    CHECK_FALSE(
        arm64::resultIndexOf(rows::Internal, arm64::physical(arm64::GeneralRegister::X19)).has_value());
    auto const direct = arm64::detail::callRows<rows::DirectLayout.size()>(layout, lead, rows::Internal);
    CHECK(std::ranges::equal(direct, rows::CallDirect));
    auto const stub = arm64::detail::callRows<rows::StubLayout.size()>(rows::StubLayout, lead, rows::Host);
    CHECK(std::ranges::equal(stub, rows::CallStub));
    // A layout without argument positions passes none of its row's argument registers.
    auto const pollLead = std::array { arm64::detail::general(OperandRole::UseDef),
                                       arm64::detail::general(OperandRole::Use),
                                       arm64::detail::NotRead };
    auto const poll =
        arm64::detail::callRows<rows::PollLayout.size()>(rows::PollLayout, pollLead, rows::Host);
    CHECK(std::ranges::equal(poll, rows::Poll));
    CHECK(arm64::detail::general(OperandRole::Use).registerClass == RegisterClass::General);
    CHECK(arm64::detail::ofClass(OperandRole::Def, RegisterClass::Float).registerClass
          == RegisterClass::Float);
    CHECK(arm64::detail::fixedTo(OperandRole::Use, arm64::physical(arm64::GeneralRegister::X8)).fixed == 8);
    // A tail call's layout is a Wasm call's without its results, which are the caller's.
    auto const tail = rows::wasmTailCall(4);
    CHECK(tail.lead == rows::TailDirectLayout.lead);
    CHECK(tail.arguments == layout.arguments);
    CHECK(tail.resultPointer == layout.resultPointer);
    CHECK(tail.results == 0);
    CHECK(tail.size() == rows::TailDirectLayout.size());
    CHECK(rows::wasmTailCall(rows::TailDispatchedLayout.lead).size() == rows::TailDispatchedLayout.size());
    // Selection.def's Unlowered spelling: the refusal's kind, naming its feature in its parameter.
    auto const refusal = isoline::compiler::arm64::emitters::unlowered(isoline::Feature::Simd);
    CHECK(refusal.kind == EmitterKind::Unlowered);
    CHECK(refusal.parameter == std::to_underlying(isoline::Feature::Simd));
}

TEST_CASE("Arm64Instructions.constraintsFollowTheRows")
{
    using isoline::compiler::arm64::constraintsOf;
    using isoline::compiler::machine::AllowsMemory;
    using isoline::compiler::machine::OperandRole;
    using isoline::compiler::machine::RegisterClass;
    struct Case
    {
        uint16_t opcode;                ///< The opcode.
        std::vector<OperandRole> roles; ///< Its register operands' roles, in order.
    };
    auto const cases = std::to_array<Case>({
        { opcodeOf(Mnemonic::AddW), { OperandRole::Def, OperandRole::Use, OperandRole::Use } },
        { opcodeOf(Mnemonic::SubsImmediateX), { OperandRole::Def, OperandRole::Use } },
        { opcodeOf(Mnemonic::MovkX), { OperandRole::UseDef } },
        { opcodeOf(Mnemonic::LdrX), { OperandRole::Def, OperandRole::Use } },
        { opcodeOf(Mnemonic::StrX), { OperandRole::Use, OperandRole::Use } },
        { opcodeOf(Mnemonic::LdpX), { OperandRole::Def, OperandRole::Def, OperandRole::Use } },
        { opcodeOf(Mnemonic::CbzW), { OperandRole::Use } },
        { opcodeOf(Mnemonic::Tbnz), { OperandRole::Use } },
        { opcodeOf(Mnemonic::FcmpD), { OperandRole::Use, OperandRole::Use } },
        { opcodeOf(Pseudo::MoveConstant), { OperandRole::Def } },
    });
    for (auto const& entry: cases)
    {
        INFO(isoline::compiler::arm64::opcodeName(entry.opcode));
        // The rows at immediates, conditions and labels are not read: keep the register and memory slots'.
        auto const rows = constraintsOf(entry.opcode);
        auto registerRoles = std::vector<OperandRole> {};
        if (auto const mnemonic = isoline::compiler::arm64::mnemonicOf(entry.opcode))
        {
            for (auto const [index, slot]: core::views::enumerate(encodingRow(*mnemonic).slots))
                if (slot.role != isoline::compiler::arm64::OperandRole::Immediate
                    && slot.role != isoline::compiler::arm64::OperandRole::Condition
                    && slot.role != isoline::compiler::arm64::OperandRole::Label)
                    registerRoles.push_back(rows[static_cast<std::size_t>(index)].role);
        }
        else
            registerRoles.push_back(rows[0].role);
        CHECK(registerRoles == entry.roles);
    }
    // Every row's constraints, derived at run time, are its row of the table.
    for (auto const& row: isoline::compiler::arm64::EncodingTable)
    {
        INFO(row.name);
        auto const derived = constraintsOf(row);
        auto const& tabled = isoline::compiler::arm64::OpcodeConstraintTable[opcodeOf(row.mnemonic)];
        CHECK(derived.count == tabled.count);
        CHECK(std::ranges::equal(derived.rows, tabled.rows));
    }
    CHECK(constraintsOf(opcodeOf(Mnemonic::LdrX))[1].memory == AllowsMemory::Yes);
    CHECK(constraintsOf(opcodeOf(Mnemonic::FcmpD))[0].registerClass == RegisterClass::Float);
    CHECK(constraintsOf(opcodeOf(Pseudo::AllocateStack)).size() == 1);
}

TEST_CASE("Arm64Instructions.registerListsNameEveryRegister")
{
    // tbl's table of two reads v<n> and v<n + 1>, which no allocator places as a pair: the table is fixed to
    // v30 and the register after it is a fixed Use of its own, after the explicit operands.
    using isoline::compiler::arm64::constraintsOf;
    using isoline::compiler::machine::OperandConstraint;
    using isoline::compiler::machine::OperandRole;
    using isoline::compiler::machine::RegisterClass;
    auto const fixedUse = [](uint8_t number) {
        return OperandConstraint { .role = OperandRole::Use,
                                   .registerClass = RegisterClass::Float,
                                   .fixed = number };
    };
    auto const two = constraintsOf(opcodeOf(Mnemonic::TblTwoRegisters));
    REQUIRE(two.size() == 4);
    CHECK(two[0] == OperandConstraint { .role = OperandRole::Def, .registerClass = RegisterClass::Float });
    CHECK(two[1] == fixedUse(30));
    CHECK(two[2] == OperandConstraint { .role = OperandRole::Use, .registerClass = RegisterClass::Float });
    CHECK(two[3] == fixedUse(31));
    // A table of one register is an ordinary Use.
    auto const one = constraintsOf(opcodeOf(Mnemonic::TblOneRegister));
    REQUIRE(one.size() == 3);
    CHECK_FALSE(one[1].fixed.has_value());
    // constrainedOperandsOf(), the table's static_assert, at run time: the list's further register counted
    // once, and every row within MaximumConstrainedOperands.
    using isoline::compiler::arm64::constrainedOperandsOf;
    using isoline::compiler::arm64::encodingRow;
    CHECK(constrainedOperandsOf(encodingRow(Mnemonic::TblTwoRegisters)) == two.size());
    CHECK(constrainedOperandsOf(encodingRow(Mnemonic::TblOneRegister)) == one.size());
    for (auto const& row: isoline::compiler::arm64::EncodingTable)
    {
        INFO(row.name);
        CHECK(constrainedOperandsOf(row) <= isoline::compiler::arm64::MaximumConstrainedOperands);
    }
}

TEST_CASE("Arm64Selector.multiplyAccumulateForms")
{
    struct Case
    {
        std::string_view name; ///< What it is.
        Bytes body;            ///< The code, over locals 0 (x) and 1 (y).
        std::string_view form; ///< The form it selects.
        bool isFused;          ///< Whether the mul folds into it.
    };
    auto const cases = std::to_array<Case>({
        { "x + x * y → madd",
          code({ localGet(0), localGet(0), localGet(1), { 0x6C }, { 0x6A } }),
          "MaddW",
          true },
        { "x * y + x → madd",
          code({ localGet(0), localGet(1), { 0x6C }, localGet(0), { 0x6A } }),
          "MaddW",
          true },
        { "x - x * y → msub",
          code({ localGet(0), localGet(0), localGet(1), { 0x6C }, { 0x6B } }),
          "MsubW",
          true },
        { "x * y - x → mul, sub",
          code({ localGet(0), localGet(1), { 0x6C }, localGet(0), { 0x6B } }),
          "SubW",
          false },
    });
    for (auto const& entry: cases)
    {
        INFO(entry.name);
        auto selected = selectOf(moduleOf(I32, I32, code({ entry.body, drop() })));
        auto const instructions = instructionsOf(*selected->function);
        INFO(joined(namesOf(*selected->function)));
        CHECK(named(instructions, entry.form).size() == 1);
        // A product on its own is madd with the zero register as its addend.
        auto const standalone =
            std::ranges::count_if(named(instructions, "MaddW"), [](SelectedInstruction const& instruction) {
                return isZeroRegisterAt(instruction, 3);
            });
        CHECK(standalone == (entry.isFused ? 0 : 1));
        if (entry.isFused)
        {
            // The addend is x, the operand that is no product, which is also the product's first factor.
            auto const fused = named(instructions, entry.form)[0];
            CHECK_FALSE(isZeroRegisterAt(fused, 3));
            CHECK(fused.operands[3] == fused.operands[1]);
        }
    }
}

namespace
{

/// How a comparison with a constant sets the flags.
enum class FlagSource : uint8_t
{
    Subtraction,     ///< subs a, b: cmp.
    NegatedAddition, ///< adds a, −b: cmn, which the CompareImmediate row emits for a negative constant.
};

/// NZCV of subs @p a, @p b at @p bits; or, from NegatedAddition, of adds @p a, −@p b (cmn), what the
/// CompareImmediate row emits for a negative constant.
Flags subtractionFlags(uint64_t a, uint64_t b, uint32_t bits, FlagSource source)
{
    auto const mask = bits == 64 ? ~uint64_t { 0 } : (uint64_t { 1 } << bits) - 1;
    auto const sign = uint64_t { 1 } << (bits - 1);
    if (source == FlagSource::NegatedAddition)
    {
        auto const addend = (0 - b) & mask;
        auto const result = (a + addend) & mask;
        return Flags { .isNegative = (result & sign) != 0,
                       .isZero = result == 0,
                       .hasCarry = a > mask - addend,
                       .hasOverflow = (~(a ^ addend) & (a ^ result) & sign) != 0 };
    }
    auto const result = (a - b) & mask;
    return Flags { .isNegative = (result & sign) != 0,
                   .isZero = result == 0,
                   .hasCarry = a >= b,
                   .hasOverflow = ((a ^ b) & (a ^ result) & sign) != 0 };
}

/// One integer comparison and its Wasm result.
struct IntegerComparison
{
    Operation operation;                                ///< The I32 comparison.
    bool (*wasm)(int64_t, int64_t, uint64_t, uint64_t); ///< Its result on the operands, signed then unsigned.
};

constexpr auto IntegerComparisons = std::to_array<IntegerComparison>({
    { .operation = Operation::I32Eq,
      .wasm = [](int64_t a, int64_t b, uint64_t, uint64_t) { return a == b; } },
    { .operation = Operation::I32Ne,
      .wasm = [](int64_t a, int64_t b, uint64_t, uint64_t) { return a != b; } },
    { .operation = Operation::I32LtS,
      .wasm = [](int64_t a, int64_t b, uint64_t, uint64_t) { return a < b; } },
    { .operation = Operation::I32LtU,
      .wasm = [](int64_t, int64_t, uint64_t a, uint64_t b) { return a < b; } },
    { .operation = Operation::I32GtS,
      .wasm = [](int64_t a, int64_t b, uint64_t, uint64_t) { return a > b; } },
    { .operation = Operation::I32GtU,
      .wasm = [](int64_t, int64_t, uint64_t a, uint64_t b) { return a > b; } },
    { .operation = Operation::I32LeS,
      .wasm = [](int64_t a, int64_t b, uint64_t, uint64_t) { return a <= b; } },
    { .operation = Operation::I32LeU,
      .wasm = [](int64_t, int64_t, uint64_t a, uint64_t b) { return a <= b; } },
    { .operation = Operation::I32GeS,
      .wasm = [](int64_t a, int64_t b, uint64_t, uint64_t) { return a >= b; } },
    { .operation = Operation::I32GeU,
      .wasm = [](int64_t, int64_t, uint64_t a, uint64_t b) { return a >= b; } },
});

} // namespace

TEST_CASE("Arm64Selector.integerConditionsMatchWasm")
{
    // Each integer comparison's condition holds on subs's flags exactly where Wasm's comparison is true, and
    // on adds's flags of the negated constant (cmn), which its immediate row selects for a negative one.
    auto const samples = std::to_array<int64_t>({ 0,
                                                  1,
                                                  -1,
                                                  7,
                                                  -8,
                                                  4095,
                                                  -4096,
                                                  0x7FFF'FFFF,
                                                  -0x7FFF'FFFF - 1,
                                                  0x7FFF'FFFF'FFFF'FFFF,
                                                  -0x7FFF'FFFF'FFFF'FFFF - 1,
                                                  0x1'0000'0000 });
    for (auto const& comparison: IntegerComparisons)
        for (auto const bits: { 32U, 64U })
        {
            // The I64 comparisons lie as far from I64Eq as the I32 ones from I32Eq.
            auto const operation = bits == 32
                                       ? comparison.operation
                                       : static_cast<Operation>(std::to_underlying(Operation::I64Eq)
                                                                + std::to_underlying(comparison.operation)
                                                                - std::to_underlying(Operation::I32Eq));
            auto const& range = RowsByOperation[static_cast<std::size_t>(operation)];
            auto const& immediateRow = SelectionTable[range.begin];
            auto const& registerRow = SelectionTable[range.end - 1];
            INFO(registerRow.name);
            REQUIRE(immediateRow.emitter.kind == EmitterKind::CompareImmediate);
            CHECK(immediateRow.emitter.condition == registerRow.emitter.condition);
            auto const mask = bits == 64 ? ~uint64_t { 0 } : uint64_t { 0xFFFF'FFFF };
            auto const signedOf = [bits](uint64_t value) {
                return bits == 64 ? static_cast<int64_t>(value)
                                  : static_cast<int64_t>(static_cast<int32_t>(static_cast<uint32_t>(value)));
            };
            auto const minimum = signedOf(uint64_t { 1 } << (bits - 1));
            for (auto const a: samples)
                for (auto const b: samples)
                {
                    auto const left = static_cast<uint64_t>(a) & mask;
                    auto const right = static_cast<uint64_t>(b) & mask;
                    auto const expected = comparison.wasm(signedOf(left), signedOf(right), left, right);
                    INFO(a << " against " << b << " at " << bits << " bits");
                    CHECK(holds(registerRow.emitter.condition,
                                subtractionFlags(left, right, bits, FlagSource::Subtraction))
                          == expected);
                    if (signedOf(right) < 0 && signedOf(right) != minimum)
                        CHECK(holds(registerRow.emitter.condition,
                                    subtractionFlags(left, right, bits, FlagSource::NegatedAddition))
                              == expected);
                }
        }
}

TEST_CASE("Arm64Selector.stopsWhenCancelled")
{
    // One count of instructions across the phases: a function of N additions polls N times counting uses, N
    // deciding and N emitting, so a cancelled compile stops in the phase where the count crosses the
    // interval.
    constexpr auto Interval = 65'536;
    for (auto const additions: { Interval + 10, (Interval / 2) + 10, (Interval / 3) + 10 })
    {
        INFO(additions << " additions");
        auto body = Bytes {};
        body.reserve(static_cast<std::size_t>(additions) * 7);
        for ([[maybe_unused]] auto const index: std::views::iota(0, additions))
            body.insert(body.end(), { 0x20, 0x00, 0x20, 0x00, 0x6A, 0x21, 0x00 });
        auto const module = isoline::compiler::translation::testing::oneFunction(
            FuncType { .params = { I32 }, .results = {} }, {}, body);
        auto const selected =
            trySelect(module,
                      SelectionOptions {
                          .cancellation = isoline::compiler::translation::testing::Cancellation::Cancelled });
        REQUIRE_FALSE(selected.has_value());
        CHECK(selected.error().code == CompileErrorCode::Cancelled);
    }
}

TEST_CASE("Arm64Selector.argumentsArriveInTheirRegisters")
{
    // Five results, three of them integers: the third goes to the result area, whose pointer arrives in x8
    // and shifts no argument. The entry copies the pointer out first, then the arguments from x0, v0, x1
    // and x2.
    auto const module = isoline::compiler::translation::testing::oneFunction(
        FuncType { .params = { I64, F64, I32, isoline::binary::ExternRef },
                   .results = { I32, I64, F32, F64, isoline::binary::ExternRef } },
        {},
        code({ i32Const(1),
               i64Const(2),
               f32Const(0x3F80'0000),
               f64Const(0x3FF0'0000'0000'0000),
               localGet(3) }));
    auto selected = selectOf(module);
    auto const& function = *selected->function;
    auto const entry = function.instructions(isoline::compiler::machine::BlockId { 0 });
    auto copies = std::vector<std::pair<std::string_view, isoline::compiler::machine::PhysicalRegister>> {};
    for (auto const index: entry)
    {
        auto const name = isoline::compiler::arm64::opcodeName(function.instruction(index).opcode);
        if (name == "B" || name == "Entry")
            continue;
        auto const operands = function.operands(index);
        auto const& source = std::get<isoline::compiler::machine::RegisterOperand>(operands.back());
        REQUIRE(source.name.kind == isoline::compiler::machine::RegisterKind::Physical);
        copies.emplace_back(name, source.name.physicalRegister());
    }
    using isoline::compiler::arm64::FloatRegister;
    using isoline::compiler::arm64::GeneralRegister;
    using isoline::compiler::arm64::physical;
    auto const expected =
        std::vector<std::pair<std::string_view, isoline::compiler::machine::PhysicalRegister>> {
            { "OrrX", physical(GeneralRegister::X8) }, { "OrrX", physical(GeneralRegister::X0) },
            { "FmovD", physical(FloatRegister::V0) },  { "OrrX", physical(GeneralRegister::X1) },
            { "OrrX", physical(GeneralRegister::X2) },
        };
    CHECK(copies == expected);
}

TEST_CASE("Arm64Selector.criticalEdgesAreSplit")
{
    // (block (result i32) (i32.const 1) (br_if 0 (local.get 2)) drop (i32.const 2)): the br_if's taken edge
    // passes 1 to the block's end, which the fallthrough reaches too. That edge is critical, so it goes
    // through a block of its own, which passes the argument on and holds only a b.
    auto selected = selectOf(moduleOf(I32,
                                      I32,
                                      code({ { 0x02, 0x7F },
                                             i32Const(1),
                                             localGet(2),
                                             { 0x0D, 0x00 },
                                             drop(),
                                             i32Const(2),
                                             { 0x0B },
                                             drop() })));
    auto const& function = *selected->function;
    INFO(joined(namesOf(function)));
    using isoline::compiler::machine::BlockId;
    auto const isBranch = [&](uint32_t index) {
        return isoline::compiler::arm64::opcodeName(function.instruction(index).opcode) == "CbnzW";
    };
    auto const blocks = std::views::iota(uint32_t { 0 }, function.blockCount());
    auto const branch = std::ranges::find_if(blocks, [&](uint32_t block) {
        return std::ranges::any_of(function.instructions(BlockId { block }), isBranch);
    });
    REQUIRE(branch != blocks.end());
    // The branch passes nothing itself; its taken edge reaches the join through a block of one b that does.
    auto const edges = function.edges(BlockId { *branch });
    REQUIRE(edges.size() == 2);
    for (auto const& edge: edges)
        CHECK(function.arguments(edge).empty());
    auto const split = edges[0].target;
    auto const instructions = function.instructions(split);
    REQUIRE(instructions.size() == 1);
    CHECK(isoline::compiler::arm64::opcodeName(function.instruction(instructions[0]).opcode) == "B");
    REQUIRE(function.edges(split).size() == 1);
    CHECK(function.arguments(function.edges(split)[0]).size() == 1);
    CHECK(function.parameters(function.edges(split)[0].target).size() == 1);
    CHECK(contains(namesOf(function), "CbnzW"));
}

TEST_CASE("Arm64Selector.emittersPlaceTheirOperands")
{
    // The entry copies the three parameters out in order (OrrX), so the k-th copy's register is local k.
    auto const parameterOf = [](std::vector<SelectedInstruction> const& instructions, std::size_t local) {
        auto const copies = named(instructions, "OrrX");
        REQUIRE(local < copies.size());
        return registerAt(copies[local], 0);
    };
    SECTION("rotl negates its amount, then rotates right by it")
    {
        struct Case
        {
            ValueType type;            ///< The operands' type.
            uint8_t opcode;            ///< rotl's.
            std::string_view negation; ///< The sub that negates the amount.
            std::string_view rotate;   ///< The rotate right.
        };
        for (auto const& entry:
             std::to_array<Case>({ { I32, 0x77, "SubW", "RorvW" }, { I64, 0x89, "SubX", "RorvX" } }))
        {
            auto selected = selectOf(moduleOf(
                entry.type, entry.type, code({ localGet(0), localGet(1), { entry.opcode }, drop() })));
            auto const instructions = instructionsOf(*selected->function);
            INFO(joined(namesOf(*selected->function)));
            auto const negations = named(instructions, entry.negation);
            auto const rotates = named(instructions, entry.rotate);
            REQUIRE(negations.size() == 1);
            REQUIRE(rotates.size() == 1);
            // sub neg, zr, amount: zero less the amount, never the amount less zero.
            CHECK(isZeroRegisterAt(negations[0], 1));
            CHECK(registerAt(negations[0], 2) == parameterOf(instructions, 1));
            // rorv result, value, neg.
            CHECK(registerAt(rotates[0], 1) == parameterOf(instructions, 0));
            CHECK(registerAt(rotates[0], 2) == registerAt(negations[0], 0));
        }
    }
    SECTION("each sign extension keeps bits 0 … its top bit")
    {
        struct Case
        {
            ValueType type;        ///< The operand's type.
            uint8_t opcode;        ///< The extension's.
            std::string_view form; ///< Its bitfield move.
            int64_t topBit;        ///< Its top bit.
        };
        for (auto const& entry: std::to_array<Case>({ { I32, 0xC0, "SbfmW", 7 },
                                                      { I32, 0xC1, "SbfmW", 15 },
                                                      { I64, 0xC2, "SbfmX", 7 },
                                                      { I64, 0xC3, "SbfmX", 15 },
                                                      { I64, 0xC4, "SbfmX", 31 },
                                                      { I32, 0xAC, "SbfmX", 31 } }))
        {
            INFO("opcode " << int { entry.opcode });
            auto selected =
                selectOf(moduleOf(entry.type, entry.type, code({ localGet(0), { entry.opcode }, drop() })));
            auto const instructions = instructionsOf(*selected->function);
            auto const extensions = named(instructions, entry.form);
            REQUIRE(extensions.size() == 1);
            CHECK(registerAt(extensions[0], 1) == parameterOf(instructions, 0));
            CHECK(immediateAt(extensions[0], 2) == 0);
            CHECK(immediateAt(extensions[0], 3) == entry.topBit);
        }
    }
    SECTION("a float constant is fmov's immediate, the zero register's +0, or its bits")
    {
        struct Case
        {
            std::string_view name;               ///< What it is.
            Bytes constant;                      ///< The constant.
            std::vector<std::string_view> forms; ///< What it selects, in order.
            std::optional<int64_t> immediate {}; ///< The fmov immediate or the bits moved.
        };
        auto const cases = std::to_array<Case>({
            { "f32 1.0", f32Const(0x3F80'0000), { "FmovSImmediate" }, 0x70 },
            { "f64 -2.0", f64Const(0xC000'0000'0000'0000), { "FmovDImmediate" }, 0x80 },
            { "f32 +0", f32Const(0), { "FmovSW" } },
            { "f64 +0", f64Const(0), { "FmovDX" } },
            // −0 is no fmov immediate and not the zero register's bits: its sign bit is moved.
            { "f32 -0", f32Const(0x8000'0000), { "MoveConstant", "FmovSW" }, 0x8000'0000 },
            { "f64 -0",
              f64Const(0x8000'0000'0000'0000),
              { "MoveConstant", "FmovDX" },
              std::bit_cast<int64_t>(uint64_t { 0x8000'0000'0000'0000 }) },
            { "f32 0.1", f32Const(0x3DCC'CCCD), { "MoveConstant", "FmovSW" }, 0x3DCC'CCCD },
        });
        for (auto const& entry: cases)
        {
            INFO(entry.name);
            auto selected = selectOf(moduleOf(I32, I32, code({ entry.constant, drop() })));
            auto instructions = instructionsOf(*selected->function);
            std::erase_if(instructions, [](SelectedInstruction const& instruction) {
                return instruction.name == "OrrX" || instruction.name == "B" || instruction.name == "Entry";
            });
            INFO(joined(namesOf(*selected->function)));
            REQUIRE(instructions.size() == entry.forms.size());
            for (auto const [position, form]: core::views::enumerate(entry.forms))
                CHECK(instructions[static_cast<std::size_t>(position)].name == form);
            if (entry.forms.size() == 1 && !entry.immediate)
                CHECK(isZeroRegisterAt(instructions[0], 1));
            if (entry.immediate)
                CHECK(immediateAt(instructions[0], 1) == *entry.immediate);
            if (entry.forms.size() == 2)
                CHECK(registerAt(instructions[1], 1) == registerAt(instructions[0], 0));
        }
    }
}

TEST_CASE("Arm64Selector.selectsByItsOwnTable")
{
    // A table without i32.add's immediate, shifted-register and multiply-accumulate rows: its baseline row
    // alone selects an add of a constant, which a selector reading SelectionTable's ranges would not.
    auto table = std::vector<SelectionRow>(SelectionTable.begin(), SelectionTable.end());
    auto const& range = RowsByOperation[static_cast<std::size_t>(Operation::I32Add)];
    REQUIRE(range.end - range.begin > 1);
    table.erase(table.begin() + range.begin, table.begin() + range.end - 1);
    for (auto const index: std::views::iota(std::size_t { 0 }, table.size()))
        table[index].row = static_cast<isoline::compiler::arm64::SelectionRowId>(index);
    auto const body = code({ localGet(0), i32Const(4), { 0x6A }, drop() });
    auto const own = selectOf(moduleOf(I32, I32, body), { .table = table });
    auto const names = namesOf(*own->function);
    INFO(joined(names));
    CHECK(contains(names, "AddW"));
    CHECK_FALSE(contains(names, "AddImmediateW"));
    auto const full = selectOf(moduleOf(I32, I32, body));
    CHECK(contains(namesOf(*full->function), "AddImmediateW"));
}

TEST_CASE("Arm64Selector.aDirectTailCallCarriesTheCostsTheEntriesCharge")
{
    // A direct tail call's caller and callee costs (TailCallDirect's second and third operands), which pick
    // the callee's tail entry (machine::TailEntryKind::Equal where they are equal), are the stack values each
    // function's own entry charges (Pseudo::Entry's third operand): the same ValidatedModule::frameCost. The
    // call depth the entries charge is one call each, which a tail call's release and charge always cancel.
    // Equal costs ($a and $b, of the same signature, locals and body shape) and unequal ones alike.
    constexpr auto Wat = std::string_view { R"((module
  (func $a (param i32) (result i32) (local i64)
    (if (result i32) (i32.eqz (local.get 0)) (then (return_call $c (i32.const 1)))
      (else (return_call $b (i32.sub (local.get 0) (i32.const 1))))))
  (func $b (param i32) (result i32) (local i64)
    (if (result i32) (i32.eqz (local.get 0)) (then (return_call $c (i32.const 2)))
      (else (return_call $a (i32.sub (local.get 0) (i32.const 1))))))
  (func $c (param i32) (result i32) (local i64 i64 i64 i64)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 3))
      (else (return_call $a (i32.const 0))))))
)" };
    auto const costOf = [&](uint32_t codeIndex) {
        auto options = SelectionOptions { .frame = FrameRewrite::None };
        options.translation.codeIndex = codeIndex;
        auto const selected = selectOf(isoline::compiler::arm64::testing::bytesOf(Wat), options);
        auto const instructions = instructionsOf(*selected->function);
        auto const entries = named(instructions, "Entry");
        REQUIRE(entries.size() == 1);
        auto calls = std::vector<std::pair<int64_t, int64_t>> {};
        for (auto const& call: named(instructions, "TailCallDirect"))
            calls.emplace_back(immediateAt(call, 1), immediateAt(call, 2));
        return std::pair { immediateAt(entries[0], 2), calls };
    };
    auto const [a, fromA] = costOf(0);
    auto const [b, fromB] = costOf(1);
    auto const [c, fromC] = costOf(2);
    CHECK(a == b);
    CHECK(a < c);
    // $a's calls of $c and $b, $b's of $c and $a, $c's of $a: caller's cost, then callee's.
    CHECK(fromA.size() == 2);
    CHECK(std::ranges::contains(fromA, std::pair { a, c }));
    CHECK(std::ranges::contains(fromA, std::pair { a, b }));
    CHECK(fromB.size() == 2);
    CHECK(std::ranges::contains(fromB, std::pair { b, c }));
    CHECK(std::ranges::contains(fromB, std::pair { b, a }));
    CHECK(fromC == std::vector { std::pair { c, a } });
}

TEST_CASE("Arm64Selector.aFrameOnlyCheckedStoresNoCounts")
{
    // A frame only checked (FrameAccounting::CheckedOnly) charged away from the entry (EnterFrame's Any row):
    // the counts are loaded, each subtracted and trapped on a borrow, and stored nowhere; a charged frame's
    // charge stores them back (stp). Without the entry poll, nothing in the function runs other code.
    auto const withoutEntryPoll = [](isoline::compiler::intermediate::Function& function) {
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
            if (function.instruction(index).operation == Operation::PollStored)
                function.remove(index);
    };
    auto const checked =
        selectOf(moduleOf(I32, I32, code({})), { .frame = FrameRewrite::None, .rewrite = withoutEntryPoll });
    auto const names = namesOf(*checked->function);
    INFO(joined(names));
    CHECK(contains(names, "LdpX"));
    CHECK(contains(names, "TrapIf"));
    CHECK_FALSE(contains(names, "StpX"));
    // With a call, the frame is charged and its counts stored.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = {}, .results = {} })
        .function(0, {}, code({ { 0x10, 0x01 } }))
        .function(0, {}, code({}));
    auto const charged = selectOf(builder, { .frame = FrameRewrite::None, .rewrite = withoutEntryPoll });
    CHECK(contains(namesOf(*charged->function), "StpX"));
}

TEST_CASE("Arm64Selector.refusesAVectorItsLoweredFeaturesLeaveOut")
{
    // Selection lowers the values of the features its context names (machine::SelectionContext::lowered,
    // the target's loweredFeatures() in a compile): a function of a v128 value, where SIMD is not among
    // them, is refused UnsupportedFeature naming SIMD and the function, before anything reads its type.
    auto const wat = "(module (func (param v128) (result v128) (local.get 0)))";
    auto options = SelectionOptions {};
    options.lowered = isoline::compiler::moduleFeatures(isoline::compiler::machine::Architecture::Arm64)
                          .without(isoline::Feature::Simd);
    auto const refused = trySelect(isoline::compiler::arm64::testing::bytesOf(wat), options);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == CompileErrorCode::UnsupportedFeature);
    CHECK(refused.error().feature == isoline::Feature::Simd);
    CHECK(refused.error().function == uint32_t { 0 });
    // Arm64's own features lower it.
    CHECK(trySelect(isoline::compiler::arm64::testing::bytesOf(wat)).has_value());
}

TEST_CASE("Arm64Selector.aRowsOwnWritesDecideAnUpperHalf")
{
    // An i32 of ZeroExtendingI32Operations or AlwaysWWrittenI32Operations is taken for zero-extended only
    // where the row that selected it wrote its register as a W register alone (noteUpperHalves()): a check
    // of it as an index then needs no W move of its own. A table whose row writes it otherwise, an X form
    // (i32.add's add of X registers) or a pseudo-instruction (i32.atomic.load's MoveConstant), leaves it
    // unknown, and the check zero-extends it first: one W move more.
    struct Row
    {
        std::string_view name;
        std::string_view wat;
        Operation operation;
        isoline::compiler::arm64::Emission emission;
    };
    for (auto const& row: std::to_array<Row>({
             { "an i32.add of an X form",
               "(module (memory 1) (func (param i32 i32) (result i64) (i64.load (i32.add (local.get 0) "
               "(local.get 1)))))",
               Operation::I32Add,
               isoline::compiler::arm64::emitters::of(EmitterKind::Binary, Mnemonic::AddX) },
             { "an i32.atomic.load of a pseudo-instruction",
               "(module (memory 1 1 shared) (func (param i32) (result i64) (i64.load (i32.atomic.load "
               "(local.get 0)))))",
               Operation::AtomicLoad,
               isoline::compiler::arm64::emitters::special(EmitterKind::Constant) },
         }))
    {
        INFO(row.name);
        // The operation's baseline row alone, emitting as the row says.
        auto table = std::vector<SelectionRow>(SelectionTable.begin(), SelectionTable.end());
        auto const& range = RowsByOperation[static_cast<std::size_t>(row.operation)];
        REQUIRE(range.end > range.begin);
        table[range.end - 1].emitter = row.emission;
        table.erase(table.begin() + range.begin, table.begin() + range.end - 1);
        for (auto const index: std::views::iota(std::size_t { 0 }, table.size()))
            table[index].row = static_cast<isoline::compiler::arm64::SelectionRowId>(index);
        auto const movesOf = [&](std::span<SelectionRow const> rows) {
            auto const selected = selectOf(
                isoline::compiler::arm64::testing::bytesOf(row.wat),
                { .table = rows, .minimums = isoline::compiler::arm64::testing::MemoryMinimums::Declared });
            auto const names = namesOf(*selected->function);
            INFO(joined(names));
            return std::ranges::count(names, std::string_view { "OrrW" });
        };
        CHECK(movesOf(table) == movesOf(SelectionTable) + 1);
    }
}

TEST_CASE("Arm64Selector.aDirectTailCallHandsTheCountdownWhereItLives")
{
    // TailCallDirect's fourth operand, the countdown it hands the callee's tail entry (tailCountdown()): an
    // Immediate 0 where no leaveFrame right before the call left its release pending (a function without its
    // frame's operations, the call one of its block's first once the removed ones are compacted away); else
    // the register the live countdown is in, found back through the call's block and each single edge into
    // it: the FunctionEntry poll's copy (OrrX out of EntryCountdown), past other context values' reloads; a
    // call's reload; a loop's poll's, stored before the call. Past a merge only the stored one is known,
    // which is loaded there (LdrX of the execution state).
    using isoline::compiler::machine::MemoryOperand;
    using isoline::compiler::machine::OperandRole;
    using isoline::compiler::machine::RegisterOperand;
    enum class Frame : uint8_t
    {
        Kept,     ///< As translated.
        Removed,  ///< withoutFrame(): its leaveFrame Removed.
        Compacted ///< And the removed instructions gone (intermediate::Function::compact()).
    };
    enum class Handed : uint8_t
    {
        Nothing,   ///< Immediate 0, the release not pending.
        EntryCopy, ///< The FunctionEntry poll's countdown.
        Loaded,    ///< A load of the stored one.
        Polled,    ///< A poll's, stored before the call.
        PastEntry, ///< A leaf's call's countdown_past_entry: its csel (#42).
    };
    struct Row
    {
        std::string_view name;
        std::string_view wat;
        Frame frame;
        Handed handed;
    };
    auto const stepsLeft = static_cast<int64_t>(
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::StepsLeft).offset);
    for (
        auto const& row: std::to_array<Row>({
            { "the first of its block",
              R"((module (func (return_call 1)) (func)))",
              Frame::Compacted,
              Handed::Nothing },
            { "after a call, no leaveFrame before it",
              R"((module (func (call 1) (return_call 1)) (func)))",
              Frame::Removed,
              Handed::Nothing },
            { "at the entry", R"((module (func (return_call 1)) (func)))", Frame::Kept, Handed::EntryCopy },
            { "after a store, past the memory base's reload",
              R"((module (memory 1) (func (param i32) (i32.store (local.get 0) (i32.const 1)) (return_call 1))
                  (func)))",
              Frame::Kept,
              Handed::EntryCopy },
            { "after a call",
              R"((module (func (call 1) (return_call 1)) (func (loop))))",
              Frame::Kept,
              Handed::Loaded },
            { "after a leaf's call",
              R"((module (func (call 1) (return_call 1)) (func)))",
              Frame::Kept,
              Handed::PastEntry },
            { "after a loop",
              R"((module (func (param i32) (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
                  (return_call 1)) (func)))",
              Frame::Kept,
              Handed::Polled },
            { "after a merge",
              R"((module (func (param i32) (if (local.get 0) (then (call 1))) (return_call 1)) (func (loop))))",
              Frame::Kept,
              Handed::Loaded },
        }))
    {
        INFO(row.name);
        auto options = SelectionOptions { .frame = row.frame == Frame::Kept ? FrameRewrite::None
                                                                            : FrameRewrite::WithoutFrame };
        if (row.frame == Frame::Compacted)
            options.rewrite = [](isoline::compiler::intermediate::Function& function) {
                function.compact();
            };
        auto const selected = selectOf(isoline::compiler::arm64::testing::bytesOf(row.wat), options);
        auto const instructions = instructionsOf(*selected->function);
        INFO(joined(namesOf(*selected->function)));
        auto const calls = named(instructions, "TailCallDirect");
        REQUIRE(calls.size() == 1);
        auto const& call = calls[0];
        if (row.handed == Handed::Nothing)
        {
            CHECK(immediateAt(call, 1) == isoline::compiler::arm64::NoPendingRelease);
            CHECK(immediateAt(call, 3) == 0);
            continue;
        }
        CHECK(immediateAt(call, 1) != isoline::compiler::arm64::NoPendingRelease);
        auto const* const handed = std::get_if<RegisterOperand>(&call.operands[3]);
        REQUIRE(handed != nullptr);
        // The instructions that write its register, and those that read it.
        auto const definition =
            std::ranges::find_if(instructions, [&](SelectedInstruction const& instruction) {
                auto const* const first = instruction.operands.empty()
                                              ? nullptr
                                              : std::get_if<RegisterOperand>(instruction.operands.data());
                return first != nullptr && first->name == handed->name && first->role == OperandRole::Def;
            });
        switch (row.handed)
        {
            case Handed::EntryCopy:
                REQUIRE(definition != instructions.end());
                CHECK(definition->name == "OrrX");
                break;
            case Handed::Loaded: {
                REQUIRE(definition != instructions.end());
                CHECK(definition->name == "LdrX");
                REQUIRE(definition->operands.size() == 2);
                auto const* const address = std::get_if<MemoryOperand>(&definition->operands[1]);
                REQUIRE(address != nullptr);
                CHECK(address->displacement == stepsLeft);
            }
            break;
            case Handed::Polled:
                // The countdown the loop's poll left, which the translation stored before the call (StrX to
                // the execution state).
                CHECK(std::ranges::any_of(named(instructions, "StrX"), [&](SelectedInstruction const& store) {
                    auto const* const stored = std::get_if<RegisterOperand>(store.operands.data());
                    auto const* const address = std::get_if<MemoryOperand>(&store.operands.back());
                    return stored != nullptr && stored->name == handed->name && address != nullptr
                           && address->displacement == stepsLeft;
                }));
                break;
            case Handed::PastEntry:
                REQUIRE(definition != instructions.end());
                CHECK(definition->name == "CselX");
                break;
            case Handed::Nothing: break;
        }
    }
}

TEST_CASE("Arm64Selector.vectorSequencesAreWellFormedAtRunTime")
{
    // VectorSequenceTable's static_assert, run at run time: each row at its enumerator's index and well
    // formed; the spelling VectorSequences.def is written in rebuilds a row as the table holds it; and rows
    // broken one rule at a time are refused.
    namespace arm64 = isoline::compiler::arm64;
    namespace sq = arm64::sequences;
    using arm64::isWellFormed;
    using arm64::SequenceStep;
    using arm64::VectorSequenceRow;
    using arm64::VectorSequenceTable;
    for (auto const index: std::views::iota(std::size_t { 0 }, VectorSequenceTable.size()))
    {
        INFO(index);
        CHECK(static_cast<std::size_t>(VectorSequenceTable[index].sequence) == index);
        CHECK(isWellFormed(VectorSequenceTable[index]));
    }
    auto const sameSteps = [](VectorSequenceRow const& left, VectorSequenceRow const& right) {
        return left.sequence == right.sequence && left.count == right.count
               && std::ranges::equal(std::span { left.steps }.first(left.count),
                                     std::span { right.steps }.first(right.count),
                                     [](SequenceStep const& one, SequenceStep const& other) {
                                         return one.kind == other.kind && one.form == other.form
                                                && one.count == other.count && one.constant == other.constant
                                                && one.operands == other.operands;
                                     });
    };
    // Values read at run time, so that the spelling's functions run there too rather than fold to constants.
    auto const values = std::vector<int64_t> { 0, 1 };
    auto const conditions = std::vector { ConditionCode::Equal };
    auto const anyTrue = arm64::sequenceOf(
        VectorSequence::AnyTrue,
        { sq::step(Mnemonic::UmaxvFourWords, { sq::V0, sq::Op0 }),
          sq::step(Mnemonic::FmovWS, { sq::G0, sq::V0 }),
          sq::step(Mnemonic::SubsImmediateW, { sq::Z, sq::G0, sq::imm(values[0]), sq::imm(values[0]) }),
          sq::step(Mnemonic::CsincW, { sq::Res, sq::Z, sq::Z, sq::cond(conditions[0]) }) });
    CHECK(isWellFormed(anyTrue));
    CHECK(sameSteps(anyTrue, VectorSequenceTable[std::to_underlying(VectorSequence::AnyTrue)]));
    // A constant into a General temporary, then read.
    auto const splatOfAConstant =
        arm64::sequenceOf(VectorSequence::AnyTrue,
                          { sq::constant(sq::G0, static_cast<uint64_t>(values[1])),
                            sq::step(Mnemonic::DupGeneralTwoDoublewords, { sq::Res, sq::G0 }) });
    CHECK(isWellFormed(splatOfAConstant));
    CHECK(splatOfAConstant.steps[0].constant == uint64_t { 1 });
    struct Broken
    {
        std::string_view name;
        VectorSequenceRow row;
    };
    auto const negate = [](arm64::SequenceOperand destination, arm64::SequenceOperand source) {
        return sq::step(Mnemonic::NotSixteenBytes, { destination, source });
    };
    auto tooManySteps = anyTrue;
    tooManySteps.count = static_cast<uint8_t>(arm64::MaximumSequenceSteps + 1);
    auto stepOfNoOperands = anyTrue;
    stepOfNoOperands.steps[0].count = 0;
    for (auto const& broken: std::to_array<Broken>({
             { "no steps", VectorSequenceRow { .sequence = VectorSequence::AnyTrue } },
             { "more steps than a row holds", tooManySteps },
             { "a step of no operands", stepOfNoOperands },
             { "a constant into a vector",
               arm64::sequenceOf(VectorSequence::AnyTrue, { sq::constant(sq::V0, 1) }) },
             { "a step short of its form's operands",
               arm64::sequenceOf(VectorSequence::AnyTrue,
                                 { sq::step(Mnemonic::NotSixteenBytes, { sq::Res }) }) },
             { "a memory operand",
               arm64::sequenceOf(VectorSequence::AnyTrue,
                                 { sq::step(Mnemonic::LdrX, { sq::G0, sq::Op0 }) }) },
             { "a register where an immediate goes",
               arm64::sequenceOf(
                   VectorSequence::AnyTrue,
                   { sq::constant(sq::G0, 0),
                     sq::step(Mnemonic::SubsImmediateW, { sq::Z, sq::G0, sq::Op0, sq::imm(0) }) }) },
             { "an immediate where a register goes",
               arm64::sequenceOf(VectorSequence::AnyTrue, { negate(sq::Res, sq::imm(1)) }) },
             { "a General temporary where a vector goes",
               arm64::sequenceOf(VectorSequence::AnyTrue,
                                 { sq::constant(sq::G0, 0), negate(sq::Res, sq::G0) }) },
             { "an operand written",
               arm64::sequenceOf(VectorSequence::AnyTrue, { negate(sq::Op0, sq::Op1) }) },
             { "a temporary read before it is written",
               arm64::sequenceOf(VectorSequence::AnyTrue, { negate(sq::Res, sq::V0) }) },
             { "a temporary written twice",
               arm64::sequenceOf(
                   VectorSequence::AnyTrue,
                   { negate(sq::V0, sq::Op0), negate(sq::V0, sq::Op0), negate(sq::Res, sq::V0) }) },
             { "no result", arm64::sequenceOf(VectorSequence::AnyTrue, { negate(sq::V0, sq::Op0) }) },
         }))
    {
        INFO(broken.name);
        CHECK_FALSE(isWellFormed(broken.row));
    }
}

TEST_CASE("Arm64Selector.aViewsWordsAreOneLdpOnlyInTheirOrderAndSideBySide")
{
    // Memory 0's base and bound are read by one ldp where the bound's load comes right after the base's, as
    // translation emits them (Translation::loadContext()). In the other order, or with the load of an
    // execution-state field between them, each is an ldr of its own; the rewrites build both.
    using isoline::compiler::intermediate::BlockId;
    using isoline::compiler::intermediate::ContextValue;
    using isoline::compiler::intermediate::Function;
    // Where block 0 of the function loads context value @p value.
    static constexpr auto LoadOf = [](Function& function, ContextValue value) {
        auto& instructions = function.block(BlockId { 0 }).instructions;
        auto const load = std::ranges::find_if(instructions, [&](uint32_t index) {
            auto const& instruction = function.instruction(index);
            return instruction.operation == Operation::LoadContext
                   && function.immediates(instruction.immediates)[0] == std::to_underlying(value);
        });
        REQUIRE(load != instructions.end());
        return load;
    };
    struct Row
    {
        std::string_view name;      ///< What the rewrite does.
        void (*rewrite)(Function&); ///< Reorders block 0's loads.
        std::ptrdiff_t pairs;       ///< The ldp of the view's words selected.
    };
    for (auto const& row: std::to_array<Row>({
             { "as translated", [](Function&) {}, 1 },
             { "the bound first",
               [](Function& function) {
                   std::iter_swap(LoadOf(function, ContextValue::Memory0Base),
                                  LoadOf(function, ContextValue::Memory0Bound));
               },
               0 },
             { "the step countdown's load between them",
               [](Function& function) {
                   auto const countdown = LoadOf(function, ContextValue::StepCountdown);
                   auto const base = LoadOf(function, ContextValue::Memory0Base);
                   REQUIRE(countdown < base);
                   std::rotate(countdown, countdown + 1, base + 1);
               },
               0 },
         }))
    {
        INFO(row.name);
        auto const selected =
            selectOf(isoline::compiler::arm64::testing::bytesOf(
                         "(module (memory 1) (func (param i32) (result i32) (i32.load (local.get 0))))"),
                     SelectionOptions { .frame = isoline::compiler::arm64::testing::FrameRewrite::None,
                                        .rewrite = row.rewrite });
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::count(names, std::string_view { "LdpX" }) == row.pairs);
    }
}

TEST_CASE("Arm64Selector.aLoopsBoundLimitIsMadeOnceWhereTheBoundIs")
{
    // Memory 0's base and bound, loaded one after the other, are one ldp of its view (after the view's own
    // ldr); and the limit an index-clamped check compares its index with, bound − size, is made right after
    // the bound's definition, once, before the loop whose every iteration's check reads it: no sub in the
    // loop's body. The passes run first, as in a compile: the bound is no parameter of the loop.
    constexpr auto Wat = std::string_view {
        "(module (memory 1) (func (param i32) (result i64) (local i32 i64)"
        " (loop $l (local.set 2 (i64.add (local.get 2) (i64.load (local.get 1))))"
        " (br_if $l (i32.ne (local.tee 1 (i32.add (local.get 1) (i32.const 8))) (i32.const 64))))"
        " (local.get 2)))"
    };
    auto const selected = selectOf(
        isoline::compiler::arm64::testing::bytesOf(Wat),
        SelectionOptions { .frame = isoline::compiler::arm64::testing::FrameRewrite::None,
                           .optimization = isoline::compiler::arm64::testing::Optimization::Passes,
                           .minimums = isoline::compiler::arm64::testing::MemoryMinimums::Declared });
    auto const names = namesOf(*selected->function);
    INFO(joined(names));
    auto const view =
        std::ranges::search(names, std::array<std::string_view, 3> { "LdrX", "LdpX", "SubImmediateX" });
    REQUIRE_FALSE(view.empty());
    CHECK(std::ranges::count(names, std::string_view { "SubImmediateX" }) == 1);
    auto const check = std::ranges::find(names, std::string_view { "TrapIf" });
    REQUIRE(check != names.end());
    CHECK(view.begin() < check);
}

TEST_CASE("Arm64Selector.aCallRefTestsNoReferenceANullTestRuledOut")
{
    // call_ref tests its reference's kind byte for null (ands, then TrapIf) unless a test that dominates it
    // ruled null out: br_on_null's branch, whose non-null edge leads to it, or ref.as_non_null's trap before
    // it. A reference nothing tested, and one tested on another path only, are tested.
    struct Row
    {
        std::string_view name;
        std::string_view body;
        std::size_t tests;
    };
    for (auto const& row: std::to_array<Row>({
             { "untested", "(call_ref $f (local.get 0) (local.get 1))", 1 },
             { "past br_on_null",
               "(block $null (result i32) (call_ref $f (local.get 0) (br_on_null $null (local.get 1))) "
               "(return))",
               1 },
             { "past ref.as_non_null", "(call_ref $f (local.get 0) (ref.as_non_null (local.get 1)))", 1 },
             { "tested on another path",
               "(if (result i32) (ref.is_null (local.get 1)) (then (i32.const 0))"
               " (else (i32.const 1))) (drop) (call_ref $f (local.get 0) (local.get 1))",
               2 },
         }))
    {
        INFO(row.name);
        auto const wat =
            std::format("(module (type $f (func (param i32) (result i32))) (func (param i32) (param "
                        "(ref null $f)) (result i32) {}))",
                        row.body);
        auto const selected = selectOf(
            isoline::compiler::arm64::testing::bytesOf(wat),
            SelectionOptions { .frame = isoline::compiler::arm64::testing::FrameRewrite::None,
                               .optimization = isoline::compiler::arm64::testing::Optimization::Passes });
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::cmp_equal(std::ranges::count(names, std::string_view { "AndsImmediateX" })
                                 + std::ranges::count(names, std::string_view { "TstImmediateX" }),
                             row.tests));
    }
}
