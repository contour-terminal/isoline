// SPDX-License-Identifier: Apache-2.0
// arm64's selection-time sequences by their shape (P6 Task 10): what each float, conversion and division row
// selects, read off the machine function, with and without the CPU features its rows require. Lowering's
// executed half is LoweringExecuted_test.cpp's.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/TruncationBounds.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>
#include <isoline/runtime/Trap.hpp>

namespace
{

using isoline::binary::FuncType;
using isoline::binary::Opcode;
using isoline::binary::ValueType;
using isoline::binary::testing::code;
using isoline::binary::testing::drop;
using isoline::binary::testing::localGet;
using isoline::compiler::arm64::ConditionCode;
using isoline::compiler::arm64::EncodingTable;
using isoline::compiler::arm64::OperandWidth;
using isoline::compiler::arm64::testing::AllFeatures;
using isoline::compiler::arm64::testing::instructionsOf;
using isoline::compiler::arm64::testing::namesOf;
using isoline::compiler::arm64::testing::SelectedInstruction;
using isoline::compiler::arm64::testing::SelectionOptions;
using isoline::compiler::arm64::testing::selectOf;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::machine::Immediate;
using isoline::compiler::machine::RegisterName;
using isoline::compiler::machine::RegisterOperand;
using isoline::compiler::translation::testing::Bytes;
using isoline::compiler::translation::testing::ModuleBuilder;
using isoline::compiler::translation::testing::opcodeBytes;
using isoline::runtime::TrapCode;

constexpr auto I32 = isoline::binary::I32;
constexpr auto I64 = isoline::binary::I64;
constexpr auto F32 = isoline::binary::F32;
constexpr auto F64 = isoline::binary::F64;

/// A module of one function of @p parameters, whose body applies @p opcode to all of them and drops the
/// result.
ModuleBuilder applying(std::vector<ValueType> const& parameters, Opcode opcode)
{
    auto body = Bytes {};
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(parameters.size())))
        body = code({ body, localGet(index) });
    return isoline::compiler::translation::testing::oneFunction(
        FuncType { .params = parameters, .results = {} }, {}, code({ body, opcodeBytes(opcode), drop() }));
}

/// @p names joined by spaces, for a failure's message.
std::string joined(std::vector<std::string_view> const& names)
{
    auto text = std::string {};
    for (auto const name: names)
        text += std::string { name } + ' ';
    return text;
}

/// The position at which @p sequence runs in @p names, contiguously; none when it does not.
std::optional<std::size_t> positionOf(std::vector<std::string_view> const& names,
                                      std::vector<std::string_view> const& sequence)
{
    auto const found = std::ranges::search(names, sequence);
    if (found.empty())
        return std::nullopt;
    return static_cast<std::size_t>(std::ranges::distance(names.begin(), found.begin()));
}

/// The value of immediate operand @p position of @p instruction.
int64_t immediateAt(SelectedInstruction const& instruction, std::size_t position)
{
    REQUIRE(position < instruction.operands.size());
    auto const* value = std::get_if<Immediate>(&instruction.operands[position]);
    REQUIRE(value != nullptr);
    return value->value;
}

/// The register of operand @p position of @p instruction.
RegisterName registerAt(SelectedInstruction const& instruction, std::size_t position)
{
    REQUIRE(position < instruction.operands.size());
    auto const* reg = std::get_if<RegisterOperand>(&instruction.operands[position]);
    REQUIRE(reg != nullptr);
    return reg->name;
}

/// Whether operand @p position of @p instruction is the zero register.
bool isZeroRegisterAt(SelectedInstruction const& instruction, std::size_t position)
{
    auto const* reg = std::get_if<RegisterOperand>(&instruction.operands[position]);
    return reg != nullptr
           && reg->name
                  == RegisterName::of(
                      isoline::compiler::arm64::physical(isoline::compiler::arm64::GeneralRegister::Zero));
}

/// One sequence's shape: an operation of the given operands, at a feature level, and the instructions its row
/// selects, in order.
struct Shape
{
    std::string_view name;                 ///< What it is.
    std::vector<ValueType> parameters;     ///< The operation's operands, its function's parameters.
    Opcode opcode;                         ///< The operation.
    CpuFeatures features;                  ///< The target's features.
    std::vector<std::string_view> selects; ///< What its row selects.
};

/// Every Task 10 lowering, and the Cssc rows beside their baselines.
std::vector<Shape> shapes()
{
    auto const baseline = CpuFeatures {};
    auto result = std::vector<Shape> {
        { "f32.add", { F32, F32 }, Opcode::F32Add, baseline, { "FaddS" } },
        { "f32.sub", { F32, F32 }, Opcode::F32Sub, baseline, { "FsubS" } },
        { "f32.mul", { F32, F32 }, Opcode::F32Mul, baseline, { "FmulS" } },
        { "f32.div", { F32, F32 }, Opcode::F32Div, baseline, { "FdivS" } },
        { "f64.add", { F64, F64 }, Opcode::F64Add, baseline, { "FaddD" } },
        { "f64.sub", { F64, F64 }, Opcode::F64Sub, baseline, { "FsubD" } },
        { "f64.mul", { F64, F64 }, Opcode::F64Mul, baseline, { "FmulD" } },
        { "f64.div", { F64, F64 }, Opcode::F64Div, baseline, { "FdivD" } },
        // fmin and fmax order −0 below +0 and propagate a NaN under FPCR.AH = 0: one instruction each.
        { "f32.min", { F32, F32 }, Opcode::F32Min, baseline, { "FminS" } },
        { "f32.max", { F32, F32 }, Opcode::F32Max, baseline, { "FmaxS" } },
        { "f64.min", { F64, F64 }, Opcode::F64Min, baseline, { "FminD" } },
        { "f64.max", { F64, F64 }, Opcode::F64Max, baseline, { "FmaxD" } },
        // Each rounding is the instruction's own: nearest ties to even, ceil up, floor down, trunc to zero.
        { "f32.nearest", { F32 }, Opcode::F32Nearest, baseline, { "FrintnS" } },
        { "f32.ceil", { F32 }, Opcode::F32Ceil, baseline, { "FrintpS" } },
        { "f32.floor", { F32 }, Opcode::F32Floor, baseline, { "FrintmS" } },
        { "f32.trunc", { F32 }, Opcode::F32Trunc, baseline, { "FrintzS" } },
        { "f64.nearest", { F64 }, Opcode::F64Nearest, baseline, { "FrintnD" } },
        { "f64.ceil", { F64 }, Opcode::F64Ceil, baseline, { "FrintpD" } },
        { "f64.floor", { F64 }, Opcode::F64Floor, baseline, { "FrintmD" } },
        { "f64.trunc", { F64 }, Opcode::F64Trunc, baseline, { "FrintzD" } },
        { "f32.sqrt", { F32 }, Opcode::F32Sqrt, baseline, { "FsqrtS" } },
        { "f64.sqrt", { F64 }, Opcode::F64Sqrt, baseline, { "FsqrtD" } },
        { "f32.abs", { F32 }, Opcode::F32Abs, baseline, { "FabsS" } },
        { "f32.neg", { F32 }, Opcode::F32Neg, baseline, { "FnegS" } },
        { "f64.abs", { F64 }, Opcode::F64Abs, baseline, { "FabsD" } },
        { "f64.neg", { F64 }, Opcode::F64Neg, baseline, { "FnegD" } },
        { "f32.copysign",
          { F32, F32 },
          Opcode::F32Copysign,
          baseline,
          { "FmovWS", "FmovWS", "AndImmediateW", "AndImmediateW", "OrrW", "FmovSW" } },
        { "f64.copysign",
          { F64, F64 },
          Opcode::F64Copysign,
          baseline,
          { "FmovXD", "FmovXD", "AndImmediateX", "AndImmediateX", "OrrX", "FmovDX" } },
        // A trapping truncation: NaN, then the lower and the upper bound, then fcvtz*. Its bounds are
        // synthesized unless fmov's immediate is one (−1 is).
        { "i32.trunc_f32_s",
          { F32 },
          Opcode::I32TruncF32S,
          baseline,
          { "FcmpS",
            "TrapIf",
            "MoveConstant",
            "FmovSW",
            "FcmpS",
            "TrapIf",
            "MoveConstant",
            "FmovSW",
            "FcmpS",
            "TrapIf",
            "FcvtzsWS" } },
        { "i32.trunc_f32_u",
          { F32 },
          Opcode::I32TruncF32U,
          baseline,
          { "FcmpS",
            "TrapIf",
            "FmovSImmediate",
            "FcmpS",
            "TrapIf",
            "MoveConstant",
            "FmovSW",
            "FcmpS",
            "TrapIf",
            "FcvtzuWS" } },
        { "i32.trunc_f64_s",
          { F64 },
          Opcode::I32TruncF64S,
          baseline,
          { "FcmpD",
            "TrapIf",
            "MoveConstant",
            "FmovDX",
            "FcmpD",
            "TrapIf",
            "MoveConstant",
            "FmovDX",
            "FcmpD",
            "TrapIf",
            "FcvtzsWD" } },
        { "i32.trunc_f64_u",
          { F64 },
          Opcode::I32TruncF64U,
          baseline,
          { "FcmpD",
            "TrapIf",
            "FmovDImmediate",
            "FcmpD",
            "TrapIf",
            "MoveConstant",
            "FmovDX",
            "FcmpD",
            "TrapIf",
            "FcvtzuWD" } },
        { "i64.trunc_f32_s",
          { F32 },
          Opcode::I64TruncF32S,
          baseline,
          { "FcmpS",
            "TrapIf",
            "MoveConstant",
            "FmovSW",
            "FcmpS",
            "TrapIf",
            "MoveConstant",
            "FmovSW",
            "FcmpS",
            "TrapIf",
            "FcvtzsXS" } },
        { "i64.trunc_f32_u",
          { F32 },
          Opcode::I64TruncF32U,
          baseline,
          { "FcmpS",
            "TrapIf",
            "FmovSImmediate",
            "FcmpS",
            "TrapIf",
            "MoveConstant",
            "FmovSW",
            "FcmpS",
            "TrapIf",
            "FcvtzuXS" } },
        { "i64.trunc_f64_s",
          { F64 },
          Opcode::I64TruncF64S,
          baseline,
          { "FcmpD",
            "TrapIf",
            "MoveConstant",
            "FmovDX",
            "FcmpD",
            "TrapIf",
            "MoveConstant",
            "FmovDX",
            "FcmpD",
            "TrapIf",
            "FcvtzsXD" } },
        { "i64.trunc_f64_u",
          { F64 },
          Opcode::I64TruncF64U,
          baseline,
          { "FcmpD",
            "TrapIf",
            "FmovDImmediate",
            "FcmpD",
            "TrapIf",
            "MoveConstant",
            "FmovDX",
            "FcmpD",
            "TrapIf",
            "FcvtzuXD" } },
        // A saturating truncation is fcvtz* alone: it saturates, and gives 0 for a NaN, as Wasm does.
        { "i32.trunc_sat_f32_s", { F32 }, Opcode::I32TruncSatF32S, baseline, { "FcvtzsWS" } },
        { "i32.trunc_sat_f32_u", { F32 }, Opcode::I32TruncSatF32U, baseline, { "FcvtzuWS" } },
        { "i32.trunc_sat_f64_s", { F64 }, Opcode::I32TruncSatF64S, baseline, { "FcvtzsWD" } },
        { "i32.trunc_sat_f64_u", { F64 }, Opcode::I32TruncSatF64U, baseline, { "FcvtzuWD" } },
        { "i64.trunc_sat_f32_s", { F32 }, Opcode::I64TruncSatF32S, baseline, { "FcvtzsXS" } },
        { "i64.trunc_sat_f32_u", { F32 }, Opcode::I64TruncSatF32U, baseline, { "FcvtzuXS" } },
        { "i64.trunc_sat_f64_s", { F64 }, Opcode::I64TruncSatF64S, baseline, { "FcvtzsXD" } },
        { "i64.trunc_sat_f64_u", { F64 }, Opcode::I64TruncSatF64U, baseline, { "FcvtzuXD" } },
        // A conversion from an integer is one rounding, even from a u64.
        { "f32.convert_i32_s", { I32 }, Opcode::F32ConvertI32S, baseline, { "ScvtfSW" } },
        { "f32.convert_i32_u", { I32 }, Opcode::F32ConvertI32U, baseline, { "UcvtfSW" } },
        { "f32.convert_i64_s", { I64 }, Opcode::F32ConvertI64S, baseline, { "ScvtfSX" } },
        { "f32.convert_i64_u", { I64 }, Opcode::F32ConvertI64U, baseline, { "UcvtfSX" } },
        { "f64.convert_i32_s", { I32 }, Opcode::F64ConvertI32S, baseline, { "ScvtfDW" } },
        { "f64.convert_i32_u", { I32 }, Opcode::F64ConvertI32U, baseline, { "UcvtfDW" } },
        { "f64.convert_i64_s", { I64 }, Opcode::F64ConvertI64S, baseline, { "ScvtfDX" } },
        { "f64.convert_i64_u", { I64 }, Opcode::F64ConvertI64U, baseline, { "UcvtfDX" } },
        { "f32.demote_f64", { F64 }, Opcode::F32DemoteF64, baseline, { "FcvtSD" } },
        { "f64.promote_f32", { F32 }, Opcode::F64PromoteF32, baseline, { "FcvtDS" } },
        { "i32.reinterpret_f32", { F32 }, Opcode::I32ReinterpretF32, baseline, { "FmovWS" } },
        { "i64.reinterpret_f64", { F64 }, Opcode::I64ReinterpretF64, baseline, { "FmovXD" } },
        { "f32.reinterpret_i32", { I32 }, Opcode::F32ReinterpretI32, baseline, { "FmovSW" } },
        { "f64.reinterpret_i64", { I64 }, Opcode::F64ReinterpretI64, baseline, { "FmovDX" } },
        // Division: sdiv and udiv trap on nothing, so each checks its divisor, and div_s its overflow.
        { "i32.div_s",
          { I32, I32 },
          Opcode::I32DivS,
          baseline,
          { "TrapIfZero", "AddsImmediateW", "CselW", "SubsImmediateW", "TrapIf", "SdivW" } },
        { "i64.div_s",
          { I64, I64 },
          Opcode::I64DivS,
          baseline,
          { "TrapIfZero", "AddsImmediateX", "CselX", "SubsImmediateX", "TrapIf", "SdivX" } },
        { "i32.div_u", { I32, I32 }, Opcode::I32DivU, baseline, { "TrapIfZero", "UdivW" } },
        { "i64.div_u", { I64, I64 }, Opcode::I64DivU, baseline, { "TrapIfZero", "UdivX" } },
        { "i32.rem_s", { I32, I32 }, Opcode::I32RemS, baseline, { "TrapIfZero", "SdivW", "MsubW" } },
        { "i64.rem_s", { I64, I64 }, Opcode::I64RemS, baseline, { "TrapIfZero", "SdivX", "MsubX" } },
        { "i32.rem_u", { I32, I32 }, Opcode::I32RemU, baseline, { "TrapIfZero", "UdivW", "MsubW" } },
        { "i64.rem_u", { I64, I64 }, Opcode::I64RemU, baseline, { "TrapIfZero", "UdivX", "MsubX" } },
        // The bit counts and rotate (Task 8's rows), at both feature levels.
        { "i32.popcnt",
          { I32 },
          Opcode::I32Popcnt,
          baseline,
          { "FmovSW", "CntEightBytes", "AddvEightBytes", "FmovWS" } },
        { "i64.popcnt",
          { I64 },
          Opcode::I64Popcnt,
          baseline,
          { "FmovDX", "CntEightBytes", "AddvEightBytes", "FmovWS" } },
        { "i32.popcnt, Cssc", { I32 }, Opcode::I32Popcnt, AllFeatures, { "CntW" } },
        { "i64.popcnt, Cssc", { I64 }, Opcode::I64Popcnt, AllFeatures, { "CntX" } },
        { "i32.ctz", { I32 }, Opcode::I32Ctz, baseline, { "RbitW", "ClzW" } },
        { "i64.ctz", { I64 }, Opcode::I64Ctz, baseline, { "RbitX", "ClzX" } },
        { "i32.ctz, Cssc", { I32 }, Opcode::I32Ctz, AllFeatures, { "CtzW" } },
        { "i64.ctz, Cssc", { I64 }, Opcode::I64Ctz, AllFeatures, { "CtzX" } },
        { "i32.rotl", { I32, I32 }, Opcode::I32Rotl, baseline, { "SubW", "RorvW" } },
        { "i64.rotl", { I64, I64 }, Opcode::I64Rotl, baseline, { "SubX", "RorvX" } },
    };
    // Every float lowering's shape holds with Cssc too: no float row is gated on it.
    auto const count = result.size();
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
        if (result[index].features == baseline && !result[index].name.ends_with("popcnt")
            && !result[index].name.ends_with("ctz"))
        {
            auto withFeatures = result[index];
            withFeatures.features = AllFeatures;
            result.push_back(withFeatures);
        }
    return result;
}

} // namespace

TEST_CASE("Arm64Lowering.sequencesHaveTheExpectedShape")
{
    for (auto const& shape: shapes())
    {
        INFO(shape.name << (shape.features == AllFeatures ? " (every feature)" : ""));
        auto const selected = selectOf(applying(shape.parameters, shape.opcode),
                                       SelectionOptions { .features = shape.features });
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(positionOf(names, shape.selects).has_value());
    }
    SECTION("Deterministic mode canonicalizes a NaN-producing result")
    {
        for (auto const& [type, opcode, selects]:
             { std::tuple {
                   F32,
                   Opcode::F32Add,
                   std::vector<std::string_view> { "FaddS", "MoveConstant", "FmovSW", "FcmpS", "FcselS" } },
               std::tuple {
                   F64,
                   Opcode::F64Min,
                   std::vector<std::string_view> { "FminD", "MoveConstant", "FmovDX", "FcmpD", "FcselD" } } })
        {
            auto options = SelectionOptions {};
            options.translation.mode = isoline::runtime::ExecutionMode::Deterministic;
            auto const selected = selectOf(applying({ type, type }, opcode), options);
            auto const names = namesOf(*selected->function);
            INFO(joined(names));
            CHECK(positionOf(names, selects).has_value());
            // The canonical NaN, and fcsel taking it on vs (unordered: the value is a NaN).
            auto const instructions = instructionsOf(*selected->function);
            auto const at = *positionOf(names, selects);
            auto const canonical = static_cast<uint64_t>(immediateAt(instructions[at + 1], 1));
            CHECK(canonical == (type == F32 ? uint64_t { 0x7FC0'0000 } : uint64_t { 0x7FF8'0000'0000'0000 }));
            CHECK(immediateAt(instructions[at + 4], 3) == std::to_underlying(ConditionCode::Overflow));
            CHECK(registerAt(instructions[at + 4], 1) == registerAt(instructions[at + 2], 0));
            CHECK(registerAt(instructions[at + 4], 2) == registerAt(instructions[at], 0));
        }
    }
    SECTION("a trapping truncation traps a NaN, then each bound translation's table gives")
    {
        // i32.trunc_f32_s and i64.trunc_f64_s: both bounds synthesized (MoveConstant, fmov), each compare
        // reading the operand and the bound, each trap on its condition with its code.
        struct Case
        {
            ValueType type;                                       ///< The operand's type.
            Opcode opcode;                                        ///< The truncation.
            isoline::compiler::intermediate::Operation operation; ///< Its IR operation.
            std::string_view compare;                             ///< fcmp's form.
            std::string_view move;                                ///< The bound's fmov.
            std::string_view convert;                             ///< fcvtz*.
        };
        using isoline::compiler::intermediate::Operation;
        for (auto const& entry: std::to_array<Case>(
                 { { F32, Opcode::I32TruncF32S, Operation::I32TruncF32S, "FcmpS", "FmovSW", "FcvtzsWS" },
                   { F64, Opcode::I64TruncF64S, Operation::I64TruncF64S, "FcmpD", "FmovDX", "FcvtzsXD" } }))
        {
            INFO(entry.convert);
            auto const selects =
                std::vector<std::string_view> { entry.compare, "TrapIf", "MoveConstant", entry.move,
                                                entry.compare, "TrapIf", "MoveConstant", entry.move,
                                                entry.compare, "TrapIf", entry.convert };
            auto const selected = selectOf(applying({ entry.type }, entry.opcode));
            auto const names = namesOf(*selected->function);
            INFO(joined(names));
            auto const at = positionOf(names, selects);
            REQUIRE(at.has_value());
            auto const instructions = instructionsOf(*selected->function);
            auto const bounds = isoline::compiler::intermediate::truncationBoundsOf(entry.operation);
            REQUIRE(bounds.has_value());
            auto const operand = registerAt(instructions[*at], 0);
            // fcmp x, x; b.vs → InvalidConversionToInteger.
            CHECK(registerAt(instructions[*at], 1) == operand);
            CHECK(immediateAt(instructions[*at + 1], 0) == std::to_underlying(ConditionCode::Overflow));
            CHECK(immediateAt(instructions[*at + 1], 1)
                  == std::to_underlying(TrapCode::InvalidConversionToInteger));
            // The lower bound: at or below it (ls) traps IntegerOverflow; then the upper: at or above it
            // (ge).
            struct Bound
            {
                std::size_t at;          ///< Its MoveConstant's position in the sequence.
                uint64_t bits;           ///< Its bits.
                ConditionCode condition; ///< Its trap's condition.
            };
            for (auto const& bound: { Bound { 2, bounds->lower, ConditionCode::LowerOrSame },
                                      Bound { 6, bounds->upper, ConditionCode::GreaterOrEqual } })
            {
                auto const moved = static_cast<uint64_t>(immediateAt(instructions[*at + bound.at], 1));
                CHECK(moved == bound.bits);
                auto const& compare = instructions[*at + bound.at + 2];
                CHECK(registerAt(compare, 0) == operand);
                CHECK(registerAt(compare, 1) == registerAt(instructions[*at + bound.at + 1], 0));
                CHECK(immediateAt(instructions[*at + bound.at + 3], 0)
                      == std::to_underlying(bound.condition));
                CHECK(immediateAt(instructions[*at + bound.at + 3], 1)
                      == std::to_underlying(TrapCode::IntegerOverflow));
            }
            CHECK(registerAt(instructions[*at + 10], 1) == operand);
        }
    }
    SECTION("no encoding row writes FPCR, nor any system register")
    {
        for (auto const& row: EncodingTable)
        {
            INFO(row.name);
            CHECK_FALSE(row.llvmTemplate.starts_with("msr"));
            CHECK_FALSE(row.llvmTemplate.contains("fpcr"));
        }
    }
}

TEST_CASE("Arm64Lowering.noFusedMultiplyAddIsSelected")
{
    // f64.add(f64.mul(a, b), c) rounds twice, as Wasm says: fmul, then fadd of its product, at each width and
    // for a subtraction too; no integer multiply-accumulate (madd, msub) is ever chosen for a float.
    struct Case
    {
        ValueType type;            ///< The operands' type.
        Opcode multiply;           ///< mul.
        Opcode combine;            ///< add or sub.
        std::string_view product;  ///< The multiply's form.
        std::string_view combined; ///< The add's or sub's form.
    };
    for (auto const& entry:
         std::to_array<Case>({ { F64, Opcode::F64Mul, Opcode::F64Add, "FmulD", "FaddD" },
                               { F64, Opcode::F64Mul, Opcode::F64Sub, "FmulD", "FsubD" },
                               { F32, Opcode::F32Mul, Opcode::F32Add, "FmulS", "FaddS" } }))
    {
        INFO(entry.combined);
        auto const module = isoline::compiler::translation::testing::oneFunction(
            FuncType { .params = { entry.type, entry.type, entry.type }, .results = {} },
            {},
            code({ localGet(0),
                   localGet(1),
                   opcodeBytes(entry.multiply),
                   localGet(2),
                   opcodeBytes(entry.combine),
                   drop() }));
        auto const selected = selectOf(module);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        auto const at = positionOf(names, { entry.product, entry.combined });
        REQUIRE(at.has_value());
        auto const instructions = instructionsOf(*selected->function);
        CHECK(registerAt(instructions[*at + 1], 1) == registerAt(instructions[*at], 0));
        for (auto const fused: { "MaddW", "MaddX", "MsubW", "MsubX" })
            CHECK(std::ranges::count(names, std::string_view { fused }) == 0);
    }
}

TEST_CASE("Arm64Lowering.divisionTrapsExplicitly")
{
    // The entry copies the two parameters out in order (OrrX): the k-th copy's register is parameter k.
    auto const parameterOf = [](std::vector<SelectedInstruction> const& instructions, std::size_t index) {
        auto copies = std::vector<SelectedInstruction> {};
        std::ranges::copy_if(
            instructions, std::back_inserter(copies), [](SelectedInstruction const& instruction) {
                return instruction.name == "OrrX";
            });
        REQUIRE(index < copies.size());
        return registerAt(copies[index], 0);
    };
    struct Case
    {
        ValueType type;                        ///< The operands' type.
        Opcode opcode;                         ///< The division.
        OperandWidth width;                    ///< Its width.
        std::vector<std::string_view> selects; ///< What its row selects.
    };
    for (auto const& entry: std::to_array<Case>(
             { { I32,
                 Opcode::I32DivS,
                 OperandWidth::W32,
                 { "TrapIfZero", "AddsImmediateW", "CselW", "SubsImmediateW", "TrapIf", "SdivW" } },
               { I64,
                 Opcode::I64DivS,
                 OperandWidth::X64,
                 { "TrapIfZero", "AddsImmediateX", "CselX", "SubsImmediateX", "TrapIf", "SdivX" } },
               { I32, Opcode::I32RemS, OperandWidth::W32, { "TrapIfZero", "SdivW", "MsubW" } },
               { I64, Opcode::I64DivU, OperandWidth::X64, { "TrapIfZero", "UdivX" } } }))
    {
        INFO(entry.selects.back());
        auto const selected = selectOf(applying({ entry.type, entry.type }, entry.opcode));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        auto const at = positionOf(names, entry.selects);
        REQUIRE(at.has_value());
        auto const instructions = instructionsOf(*selected->function);
        auto const dividend = parameterOf(instructions, 0);
        auto const divisor = parameterOf(instructions, 1);
        // cbz divisor → trap IntegerDivideByZero, at the divisor's own width.
        auto const& zeroTest = instructions[*at];
        CHECK(registerAt(zeroTest, 0) == divisor);
        CHECK(immediateAt(zeroTest, 1) == std::to_underlying(TrapCode::IntegerDivideByZero));
        CHECK(immediateAt(zeroTest, 2) == std::to_underlying(entry.width));
        auto const& division =
            instructions[*at + entry.selects.size() - (entry.opcode == Opcode::I32RemS ? 2 : 1)];
        CHECK(registerAt(division, 1) == dividend);
        CHECK(registerAt(division, 2) == divisor);
        if (entry.opcode == Opcode::I32RemS)
        {
            // msub r, q, b, a: a − q × b. The minimum rem −1 needs no check: sdiv gives the minimum, and it
            // less itself is 0.
            auto const& remainder = instructions[*at + 2];
            CHECK(registerAt(remainder, 1) == registerAt(division, 0));
            CHECK(registerAt(remainder, 2) == divisor);
            CHECK(registerAt(remainder, 3) == dividend);
            CHECK(std::ranges::count(names.begin() + static_cast<std::ptrdiff_t>(*at),
                                     names.begin() + static_cast<std::ptrdiff_t>(*at + entry.selects.size()),
                                     std::string_view { "TrapIf" })
                  == 0);
        }
        if (entry.opcode != Opcode::I32DivS && entry.opcode != Opcode::I64DivS)
            continue;
        // div_s: cmn divisor, #1; csel t, dividend, zr, eq; cmp t, #1; b.vs → trap IntegerOverflow.
        auto const& negated = instructions[*at + 1];
        CHECK(isZeroRegisterAt(negated, 0));
        CHECK(registerAt(negated, 1) == divisor);
        CHECK(immediateAt(negated, 2) == 1);
        auto const& select = instructions[*at + 2];
        CHECK(registerAt(select, 1) == dividend);
        CHECK(isZeroRegisterAt(select, 2));
        CHECK(immediateAt(select, 3) == std::to_underlying(ConditionCode::Equal));
        auto const& compare = instructions[*at + 3];
        CHECK(isZeroRegisterAt(compare, 0));
        CHECK(registerAt(compare, 1) == registerAt(select, 0));
        CHECK(immediateAt(compare, 2) == 1);
        auto const& trap = instructions[*at + 4];
        CHECK(immediateAt(trap, 0) == std::to_underlying(ConditionCode::Overflow));
        CHECK(immediateAt(trap, 1) == std::to_underlying(TrapCode::IntegerOverflow));
    }
}
