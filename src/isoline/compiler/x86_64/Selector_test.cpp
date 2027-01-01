// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/SimdOperations.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/translation/NumericRules.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/SimdLowering.hpp>
#include <isoline/compiler/x86_64/testing/TableTarget.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace
{

using isoline::binary::FuncType;
using isoline::binary::ValueType;
using isoline::binary::testing::code;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::i64Const;
using isoline::binary::testing::localGet;
using isoline::binary::testing::memoryAccess;
using isoline::compiler::SpectreGuard;
using isoline::compiler::intermediate::OperandType;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::translation::numericOperationOf;
using isoline::compiler::translation::testing::Bytes;
using isoline::compiler::translation::testing::everyCompiledOpcode;
using isoline::compiler::translation::testing::ModuleBuilder;
using isoline::compiler::translation::testing::ofParameters;
using isoline::compiler::translation::testing::opcodeBytes;
using isoline::compiler::x86_64::Emission;
using isoline::compiler::x86_64::encodingRow;
using isoline::compiler::x86_64::isSelectionTableComplete;
using isoline::compiler::x86_64::Mnemonic;
using isoline::compiler::x86_64::Pattern;
using isoline::compiler::x86_64::RowsByOperation;
using isoline::compiler::x86_64::SelectionRow;
using isoline::compiler::x86_64::SelectionRowCount;
using isoline::compiler::x86_64::SelectionRowId;
using isoline::compiler::x86_64::SelectionTable;
using isoline::compiler::x86_64::testing::AllFeatures;
using isoline::compiler::x86_64::testing::findRun;
using isoline::compiler::x86_64::testing::joined;
using isoline::compiler::x86_64::testing::namesOf;
using isoline::compiler::x86_64::testing::Optimization;
using isoline::compiler::x86_64::testing::SelectionOptions;
using isoline::compiler::x86_64::testing::selectOf;
using MachineCpuFeatures = isoline::compiler::machine::CpuFeatures;

/// The value type of an operand type.
ValueType valueTypeOf(OperandType type)
{
    switch (type)
    {
        case OperandType::I32: return isoline::binary::I32;
        case OperandType::I64: return isoline::binary::I64;
        case OperandType::F32: return isoline::binary::F32;
        default: return isoline::binary::F64;
    }
}

/// The full-width load of an operand type, at offset 0 of the address in local 2.
Bytes loadOf(OperandType type)
{
    auto const opcode = [type]() -> uint8_t {
        switch (type)
        {
            case OperandType::I32: return 0x28;
            case OperandType::I64: return 0x29;
            case OperandType::F32: return 0x2A;
            default: return 0x2B;
        }
    }();
    return code({ localGet(2), memoryAccess(opcode, 0, 0) });
}

/// A module of one function (param @p first, @p second, @p third) with @p body, a memory and a table.
ModuleBuilder moduleOf(ValueType first, ValueType second, ValueType third, Bytes const& body)
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { first, second, third }, .results = {} });
    builder.function(0, {}, body);
    builder.memory(isoline::compiler::translation::testing::memoryOf(isoline::binary::AddressType::I32));
    return builder;
}

/// A module of one function (param @p first, @p second, i32) with @p body, a memory and a table.
ModuleBuilder moduleOf(ValueType first, ValueType second, Bytes const& body)
{
    return moduleOf(first, second, isoline::binary::I32, body);
}

/// The bytes of wide arithmetic's instruction @p code: 19 i64.add128, 20 i64.sub128, 22 i64.mul_wide_u.
Bytes wideOpcode(uint8_t code)
{
    return { 0xFC, code };
}

/// A module of one function (param i64 i64 i64) applying the 128-bit @p operation (add128, sub128) to its
/// parameters and @p high as the right high half, both results dropped.
ModuleBuilder wideOfConstantHigh(Bytes const& operation, Bytes const& high)
{
    auto const i64 = isoline::binary::I64;
    return moduleOf(
        i64, i64, i64, code({ localGet(0), localGet(1), localGet(2), high, operation, { 0x1A }, { 0x1A } }));
}

/// One example of selection: a module and how it is selected.
struct Example
{
    std::string name;         ///< What it is.
    ModuleBuilder module;     ///< Its module; function 0 is selected.
    SelectionOptions options; ///< How.
};

/// Every SIMD operation x86-64 lowers (P5b Task 22: the float ones; Task 21: the integer ones; Task 23b: the
/// integer ones an AVX-512 row lowers), of its parameters, its result dropped, at every SimdTierTable row
/// that lowers it (each tier's rows: SSE2's, SSE4.1's, AVX's, AVX-512's) and in both modes (Deterministic's
/// canonicalizeNanVector); and a select of two vectors.
std::vector<Example> vectorExamples()
{
    auto result = std::vector<Example> {};
    // Every SimdTierTable row, by name and features.
    auto tiers = std::vector<std::pair<std::string_view, MachineCpuFeatures>> {};
    for (auto const& tier: isoline::compiler::x86_64::SimdTierTable)
        tiers.emplace_back(tier.name, tier.features);
    auto const first = std::to_underlying(isoline::compiler::intermediate::FirstGeneratedVectorOperation);
    auto const last = std::to_underlying(isoline::compiler::intermediate::LastOperation);
    for (auto const index:
         std::views::iota(first, static_cast<std::remove_cvref_t<decltype(first)>>(last + 1)))
    {
        auto const& range = RowsByOperation[index];
        auto const rows = std::span { SelectionTable }.subspan(range.begin, range.end - range.begin);
        // The row a tier selects: the first whose features it has (every vector row matches Any).
        auto const lowersAt = [&](MachineCpuFeatures features) {
            auto const row = std::ranges::find_if(rows, [&](SelectionRow const& candidate) {
                return features.containsAll(candidate.requirement);
            });
            return row->emitter.kind != isoline::compiler::x86_64::EmitterKind::Unlowered;
        };
        if (std::ranges::none_of(isoline::compiler::x86_64::SimdTierTable,
                                 [&](auto const& tier) { return lowersAt(tier.features); }))
            continue;
        auto const opcode = isoline::compiler::intermediate::generatedFromOf(static_cast<Operation>(index));
        REQUIRE(opcode.has_value());
        auto const& info = isoline::binary::opcodeInfo(*opcode);
        auto const params = isoline::binary::signatureInfo(info.signature).paramKinds();
        auto const typeOf = [&](std::size_t position) {
            return ValueType { .kind = params[std::min(position, params.size() - 1)] };
        };
        auto body = Bytes {};
        // The module's third parameter is an i32: a third operand of another type (v128.bitselect's mask)
        // is the first parameter again, a v128 too.
        for (auto const position: std::views::iota(std::size_t { 0 }, params.size()))
        {
            auto const isThirdVector = position == 2 && params[position] != isoline::binary::ValueKind::I32;
            body = code({ body, localGet(isThirdVector ? 0U : static_cast<uint32_t>(position)) });
        }
        for (auto const& [tierName, tierFeatures]:
             tiers | std::views::filter([&](auto const& tier) { return lowersAt(tier.second); }))
            for (auto const mode: { isoline::runtime::ExecutionMode::Deterministic,
                                    isoline::runtime::ExecutionMode::Production })
            {
                auto options = isoline::compiler::x86_64::testing::simdSelection(tierFeatures);
                options.translation.mode = mode;
                result.push_back(Example {
                    .name = std::format("{} at {}", info.text, tierName),
                    .module = moduleOf(typeOf(0),
                                       typeOf(1),
                                       params.size() > 2 ? typeOf(2)
                                                         : ValueType { .kind = isoline::binary::I32.kind },
                                       code({ body, opcodeBytes(*opcode), { 0x1A } })),
                    .options = options });
            }
    }
    // The vector operations no SimdOperations.def row generated (P5b Task 23's constants, shuffles, lanes,
    // loads and stores): each SIMD instruction's sample of one, at every tier.
    for (auto const& sample: everyCompiledOpcode(isoline::compiler::translation::testing::Placement::Body,
                                                 isoline::compiler::x86_64::testing::simdLowered()))
    {
        auto const operation = isoline::compiler::intermediate::vectorOperationOf(sample.info->opcode);
        if (sample.info->proposal != isoline::Feature::Simd || !operation
            || isoline::compiler::intermediate::generatedFromOf(*operation))
            continue;
        for (auto const& [tierName, tierFeatures]: tiers)
        {
            auto const options = isoline::compiler::x86_64::testing::simdSelection(tierFeatures);
            result.push_back(Example { .name = std::format("{} at {}", sample.info->text, tierName),
                                       .module = sample.module,
                                       .options = options });
        }
    }
    // The shifts by a constant count (P5b Task 23b): vpsraq's immediate at the AVX-512 tiers, and GFNI's byte
    // shifts, which no tier holds (D29), at AVX2's and AVX-512 full's with GFNI.
    auto const avx2 = std::ranges::find(isoline::compiler::x86_64::SimdTierTable,
                                        std::string_view { "AVX2" },
                                        &isoline::compiler::x86_64::SimdTierRow::name);
    auto const full = std::ranges::find(isoline::compiler::x86_64::SimdTierTable,
                                        std::string_view { "AVX-512 full" },
                                        &isoline::compiler::x86_64::SimdTierRow::name);
    REQUIRE(avx2 != isoline::compiler::x86_64::SimdTierTable.end());
    REQUIRE(full != isoline::compiler::x86_64::SimdTierTable.end());
    for (auto const opcode: { isoline::binary::Opcode::I8x16Shl,
                              isoline::binary::Opcode::I8x16ShrS,
                              isoline::binary::Opcode::I8x16ShrU,
                              isoline::binary::Opcode::I64x2ShrS })
        for (auto const features: { avx2->features.with(isoline::compiler::machine::CpuFeature::Gfni),
                                    full->features.with(isoline::compiler::machine::CpuFeature::Gfni) })
            result.push_back(Example {
                .name = std::format("{} by a constant", isoline::binary::opcodeInfo(opcode).text),
                .module = moduleOf(isoline::binary::V128,
                                   isoline::binary::I32,
                                   code({ localGet(0), i32Const(11), opcodeBytes(opcode), { 0x1A } })),
                .options = isoline::compiler::x86_64::testing::simdSelection(features) });
    // Every shift by a constant count at SSE2's tier and AVX2's, without GFNI: their immediate rows.
    auto const sse2 = std::ranges::find(isoline::compiler::x86_64::SimdTierTable,
                                        std::string_view { "SSE2" },
                                        &isoline::compiler::x86_64::SimdTierRow::name);
    REQUIRE(sse2 != isoline::compiler::x86_64::SimdTierTable.end());
    for (auto const opcode: { isoline::binary::Opcode::I8x16Shl,
                              isoline::binary::Opcode::I8x16ShrS,
                              isoline::binary::Opcode::I8x16ShrU,
                              isoline::binary::Opcode::I16x8Shl,
                              isoline::binary::Opcode::I16x8ShrS,
                              isoline::binary::Opcode::I16x8ShrU,
                              isoline::binary::Opcode::I32x4Shl,
                              isoline::binary::Opcode::I32x4ShrS,
                              isoline::binary::Opcode::I32x4ShrU,
                              isoline::binary::Opcode::I64x2Shl,
                              isoline::binary::Opcode::I64x2ShrS,
                              isoline::binary::Opcode::I64x2ShrU })
        for (auto const features: { sse2->features, avx2->features })
            result.push_back(Example {
                .name = std::format("{} by a constant, no GFNI", isoline::binary::opcodeInfo(opcode).text),
                .module = moduleOf(isoline::binary::V128,
                                   isoline::binary::I32,
                                   code({ localGet(0), i32Const(11), opcodeBytes(opcode), { 0x1A } })),
                .options = isoline::compiler::x86_64::testing::simdSelection(features) });
    // D23's fusions (P5b Task 23c), at AVX-512 full: a bitwise tree of two nodes under each root, the rotates
    // of either width, and the VNNI dot-accumulate.
    auto const v128 = isoline::binary::V128;
    auto const fusion = [&](std::string_view name, Bytes const& body) {
        result.push_back(
            Example { .name = std::string { name },
                      .module = moduleOf(v128, v128, v128, code({ body, { 0x1A } })),
                      .options = isoline::compiler::x86_64::testing::simdSelection(full->features) });
    };
    auto const simd = [](isoline::binary::Opcode opcode) {
        return opcodeBytes(opcode);
    };
    auto const pair = code({ localGet(0), localGet(1), simd(isoline::binary::Opcode::V128Xor), localGet(2) });
    using enum isoline::binary::Opcode;
    fusion("a not of a bitwise tree", code({ pair, simd(V128And), simd(V128Not) }));
    fusion("an and of a bitwise tree", code({ pair, simd(V128And) }));
    fusion("an andnot of a bitwise tree", code({ pair, simd(V128Andnot) }));
    fusion("an or of a bitwise tree", code({ pair, simd(V128Or) }));
    fusion("a xor of a bitwise tree", code({ pair, simd(V128Xor) }));
    for (auto const& [shl, shr, left, right]:
         { std::tuple { I32x4Shl, I32x4ShrU, 7, 25 }, std::tuple { I64x2Shl, I64x2ShrU, 12, 52 } })
        fusion(std::format("a rotate of {}", isoline::binary::opcodeInfo(shl).text),
               code({ localGet(0),
                      i32Const(left),
                      simd(shl),
                      localGet(0),
                      i32Const(right),
                      simd(shr),
                      simd(V128Or) }));
    fusion("a dot-accumulate",
           code({ localGet(0), localGet(1), simd(I32x4DotI16x8S), localGet(2), simd(I32x4Add) }));
    // AVX-VNNI's VEX rows (D23), which no tier holds: the dot-accumulate and the relaxed dot product's
    // production row, at AVX2's with AVX-VNNI (no AVX-512 VNNI, whose rows would take the relaxed one).
    auto vnni = isoline::compiler::x86_64::testing::simdSelection(
        avx2->features.with(isoline::compiler::machine::CpuFeature::AvxVnni));
    vnni.translation.mode = isoline::runtime::ExecutionMode::Production;
    for (auto const& [name, body]:
         { std::pair {
               "a VEX dot-accumulate",
               code({ localGet(0), localGet(1), simd(I32x4DotI16x8S), localGet(2), simd(I32x4Add) }) },
           std::pair {
               "a VEX relaxed dot product",
               code({ localGet(0), localGet(1), localGet(2), simd(I32x4RelaxedDotI8x16I7x16AddS) }) } })
        result.push_back(Example {
            .name = name, .module = moduleOf(v128, v128, v128, code({ body, { 0x1A } })), .options = vnni });
    result.push_back(Example {
        .name = "a select of two vectors",
        .module = moduleOf(v128, v128, code({ localGet(0), localGet(1), localGet(2), { 0x1B, 0x1A } })),
        .options = isoline::compiler::x86_64::testing::simdSelection({}) });
    // Its condition a comparison the select folds (CompareIntoSelect): the vectors' select reads its flags.
    result.push_back(Example {
        .name = "a select of two vectors by a comparison",
        .module = moduleOf(
            v128, v128, code({ localGet(0), localGet(1), localGet(2), i32Const(7), { 0x48, 0x1B, 0x1A } })),
        .options = isoline::compiler::x86_64::testing::simdSelection({}) });
    return result;
}

/// A dispatch row's TypeId read into a register: a type check whose cmp cannot read it in memory, the TypeId
/// used twice. No translation emits that; the rewrite builds it.
Example typeIdInARegister()
{
    auto checked = ModuleBuilder {};
    checked.type(FuncType {});
    checked.table(isoline::compiler::translation::testing::tableOf(isoline::binary::AddressType::I32));
    checked.function(0, {}, code({ i32Const(0), { 0x11, 0x00, 0x00 } }));
    return Example { .name = "a dispatch row's TypeId in a register",
                     .module = std::move(checked),
                     .options = SelectionOptions {
                         .rewrite = [](isoline::compiler::intermediate::Function& function) {
                             auto read = std::optional<isoline::compiler::intermediate::ValueId> {};
                             for (auto const index: std::views::iota(0U, function.instructionCount()))
                             {
                                 auto const& instruction = function.instruction(index);
                                 if (instruction.operation == Operation::LoadDispatchType)
                                     read = function.operands(instruction.results)[0];
                                 else if (instruction.operation == Operation::I32Ne && read)
                                     std::ranges::fill(function.operands(instruction.operands), *read);
                             }
                             REQUIRE(read.has_value());
                         } } };
}

/// f32.const 1.5 or f64.const 1.5, by @p type.
Bytes floatConstantOf(OperandType type)
{
    return type == OperandType::F32 ? Bytes { 0x43, 0x00, 0x00, 0xC0, 0x3F }
                                    : Bytes { 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF8, 0x3F };
}

/// The float operation @p name, of opcode @p op and operands of type @p operand, of a constant on either
/// side, read from the function's pool; none for an integer operation.
std::vector<Example> floatConstantExamples(std::string const& name, OperandType operand, Bytes const& op)
{
    auto result = std::vector<Example> {};
    if (operand != OperandType::F32 && operand != OperandType::F64)
        return result;
    auto const type = valueTypeOf(operand);
    auto const constant = floatConstantOf(operand);
    for (auto const& [side, body]: { std::pair { " of a constant", code({ localGet(0), constant }) },
                                     std::pair { " of a constant left", code({ constant, localGet(0) }) } })
        result.push_back(Example { .name = name + side,
                                   .module = moduleOf(type, type, code({ body, op, { 0x1A } })),
                                   .options = {} });
    return result;
}

/// Every opcode sample of the translation suite at @p features, and every numeric operation of two operands
/// with its right operand a local, a constant and a load, with its comparisons into a branch and a select.
std::vector<Example> examples()
{
    auto result = std::vector<Example> {};
    for (auto const features: { MachineCpuFeatures {}, AllFeatures })
        for (auto& sample: everyCompiledOpcode(isoline::compiler::translation::testing::Placement::Body,
                                               isoline::compiler::x86_64::testing::sampledFeatures()))
            result.push_back(Example { .name = std::string { sample.info->text },
                                       .module = std::move(sample.module),
                                       .options = SelectionOptions { .features = features } });
    for (auto const& info: isoline::binary::OpcodeTable)
    {
        auto const operation = numericOperationOf(info.opcode);
        if (!operation)
            continue;
        auto const operands = isoline::compiler::intermediate::operandSignatureRow(
                                  isoline::compiler::intermediate::operationRow(*operation).operands)
                                  .fixed();
        auto const name = std::string { info.text };
        auto const op = opcodeBytes(info.opcode);
        if (isoline::binary::signatureInfo(info.signature).resultCount != 1)
        {
            // Wide arithmetic: of its parameters, each of its results dropped, without and with every feature
            // (mul_wide_u's mulx is BMI2's).
            for (auto const features: { MachineCpuFeatures {}, AllFeatures })
                result.push_back(Example { .name = name + " of locals",
                                           .module = ofParameters(info),
                                           .options = SelectionOptions { .features = features } });
            continue;
        }
        if (operands.size() == 1)
        {
            auto const type = valueTypeOf(operands[0]);
            result.push_back(Example { .name = name + " of a local",
                                       .module = moduleOf(type, type, code({ localGet(0), op, { 0x1A } })),
                                       .options = {} });
            continue;
        }
        if (operands.size() != 2 || operands[0] != operands[1])
            continue;
        auto const type = valueTypeOf(operands[0]);
        auto const isInteger = operands[0] == OperandType::I32 || operands[0] == OperandType::I64;
        result.push_back(
            Example { .name = name + " of two locals",
                      .module = moduleOf(type, type, code({ localGet(0), localGet(1), op, { 0x1A } })),
                      .options = {} });
        result.push_back(Example {
            .name = name + " of a load",
            .module = moduleOf(type, type, code({ localGet(0), loadOf(operands[0]), op, { 0x1A } })),
            .options = {} });
        std::ranges::move(floatConstantExamples(name, operands[0], op), std::back_inserter(result));
        if (!isInteger)
            continue;
        auto const constant = operands[0] == OperandType::I32 ? i32Const(7) : i64Const(-7);
        // Without and with every feature: a gated row may fold the constant (rorx).
        for (auto const features: { MachineCpuFeatures {}, AllFeatures })
            result.push_back(
                Example { .name = name + " of a constant",
                          .module = moduleOf(type, type, code({ localGet(0), constant, op, { 0x1A } })),
                          .options = SelectionOptions { .features = features } });
        if (isoline::compiler::intermediate::operationRow(*operation).result
            == isoline::compiler::intermediate::ResultRule::I32)
        {
            // A comparison: into an if's branch and into a select, with a local and with a constant.
            for (auto const& right: { localGet(1), constant })
            {
                result.push_back(Example {
                    .name = name + " into a branch",
                    .module = moduleOf(type, type, code({ localGet(0), right, op, { 0x04, 0x40, 0x0B } })),
                    .options = {} });
                result.push_back(Example {
                    .name = name + " into a select",
                    .module =
                        moduleOf(type,
                                 type,
                                 code({ localGet(2), localGet(2), localGet(0), right, op, { 0x1B, 0x1A } })),
                    .options = {} });
            }
        }
    }
    // A 128-bit add and sub of a right high half that is a small constant: adc and sbb of an imm8.
    for (auto const& wide: { wideOpcode(19), wideOpcode(20) })
        result.push_back(Example { .name = "a 128-bit operation of a constant high half",
                                   .module = wideOfConstantHigh(wide, i64Const(0)),
                                   .options = {} });
    for (auto const& eqz: { Bytes { 0x45 }, Bytes { 0x50 } })
    {
        auto const type = eqz[0] == 0x45 ? isoline::binary::I32 : isoline::binary::I64;
        result.push_back(
            Example { .name = "eqz into a branch",
                      .module = moduleOf(type, type, code({ localGet(0), eqz, { 0x04, 0x40, 0x0B } })),
                      .options = {} });
        result.push_back(Example {
            .name = "eqz into a select",
            .module =
                moduleOf(type, type, code({ localGet(2), localGet(2), localGet(0), eqz, { 0x1B, 0x1A } })),
            .options = {} });
    }
    // Bounds-check elimination's two results: an access a check of the same index dominates (guardAddress
    // under SpectreGuard::Enabled), and a constant index within the minimum (inBoundsAddress).
    auto const i32 = isoline::binary::I32;
    result.push_back(Example { .name = "a dominated access",
                               .module = moduleOf(i32,
                                                  i32,
                                                  code({ localGet(2),
                                                         memoryAccess(0x28, 0, 0),
                                                         { 0x1A },
                                                         localGet(2),
                                                         memoryAccess(0x2D, 0, 2),
                                                         { 0x1A } })),
                               .options = SelectionOptions { .optimization = Optimization::Passes } });
    // An add of a shl by 3 of one use: lea with the index scaled (ScaledIndexAdd), in both widths.
    for (auto const& [type, shift, shl, add]: std::to_array<std::tuple<ValueType, Bytes, uint8_t, uint8_t>>({
             { i32, i32Const(3), 0x74, 0x6A },
             { isoline::binary::I64, i64Const(3), 0x86, 0x7C },
         }))
        result.push_back(Example {
            .name = "an add of a scaled index",
            .module =
                moduleOf(type, type, code({ localGet(0), localGet(1), shift, { shl }, { add }, { 0x1A } })),
            .options = {} });
    // An add of a constant to an add of one use: one lea of both registers and the constant (AddOfAddConst),
    // in both widths.
    for (auto const& [type, constant, add]: std::to_array<std::tuple<ValueType, Bytes, uint8_t>>({
             { i32, i32Const(12345), 0x6A },
             { isoline::binary::I64, i64Const(12345), 0x7C },
         }))
        result.push_back(Example {
            .name = "an add of a constant to an add",
            .module = moduleOf(
                type, type, code({ localGet(0), localGet(1), { add }, constant, { add }, { 0x1A } })),
            .options = {} });
    // An and of a not of one use: andn (AndOfNot, BMI1), in both widths.
    for (auto const& [type, ones, xorOpcode, andOpcode]:
         std::to_array<std::tuple<ValueType, Bytes, uint8_t, uint8_t>>({
             { i32, i32Const(-1), 0x73, 0x71 },
             { isoline::binary::I64, i64Const(-1), 0x85, 0x83 },
         }))
        result.push_back(Example {
            .name = "an and of a not",
            .module = moduleOf(
                type, type, code({ localGet(0), ones, { xorOpcode }, localGet(1), { andOpcode }, { 0x1A } })),
            .options = SelectionOptions { .features = AllFeatures } });
    result.push_back(
        Example { .name = "a store of a constant",
                  .module = moduleOf(i32, i32, code({ localGet(2), i32Const(7), memoryAccess(0x36, 0, 0) })),
                  .options = {} });
    result.push_back(
        Example { .name = "a constant access",
                  .module = moduleOf(i32, i32, code({ i32Const(16), memoryAccess(0x28, 0, 0), { 0x1A } })),
                  .options = SelectionOptions { .optimization = Optimization::Passes } });
    // Guard pages: a capped layout checks the index alone and clamps the access it dominates
    // (checkMemoryIndex, clampAddress); Wasmtime's layout checks nothing (unguardedAddress).
    auto capped = SelectionOptions { .optimization = Optimization::Passes };
    capped.translation.guardLayout =
        isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                         .guardBytes = uint64_t { 32 } << 20 };
    result.push_back(Example { .name = "a dominated access under a capped layout",
                               .module = moduleOf(i32,
                                                  i32,
                                                  code({ localGet(2),
                                                         memoryAccess(0x28, 0, 0),
                                                         { 0x1A },
                                                         localGet(2),
                                                         memoryAccess(0x28, 0, 64),
                                                         { 0x1A } })),
                               .options = capped });
    auto parity = SelectionOptions {};
    parity.translation.guardLayout =
        isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                         .guardBytes = uint64_t { 32 } << 20 };
    result.push_back(
        Example { .name = "an access under Wasmtime's layout",
                  .module = moduleOf(i32, i32, code({ localGet(2), memoryAccess(0x28, 0, 8), { 0x1A } })),
                  .options = parity });
    // x86-64's straddling stores never tear, so its translation emits no checkMemoryContained; the row
    // exists for the operation's sake and is reached here by translating as for a target whose stores may.
    auto tearing = parity;
    tearing.translation.storeAtomicity = isoline::runtime::StoreFaultAtomicity::MayTear;
    result.push_back(
        Example { .name = "a contained store check",
                  .module = moduleOf(i32, i32, code({ localGet(2), i32Const(7), memoryAccess(0x36, 0, 0) })),
                  .options = tearing });
    // A loop's back edge polls its countdown; a Deterministic f32.add is canonicalized; memory 1's base and
    // bound come through the instance's views; an imported function is called through its dispatch row; and
    // an instruction a pass removed (left in place) selects nothing.
    result.push_back(
        Example { .name = "a loop",
                  .module = moduleOf(i32, i32, code({ { 0x03, 0x40 }, localGet(0), { 0x0D, 0x00, 0x0B } })),
                  .options = {} });
    // A division in a loop: its trap site comes after the poll changed the countdown, which it names to its
    // trap path (trapCountdown).
    result.push_back(Example { .name = "a trap site in a loop",
                               .module = moduleOf(i32,
                                                  i32,
                                                  code({ { 0x03, 0x40 },
                                                         localGet(0),
                                                         localGet(0),
                                                         { 0x6E, 0x1A },
                                                         localGet(0),
                                                         { 0x0D, 0x00, 0x0B } })),
                               .options = {} });
    auto const f32 = isoline::binary::F32;
    result.push_back(Example {
        .name = "a Deterministic f32.add",
        .module = moduleOf(f32, f32, code({ localGet(0), localGet(1), { 0x92, 0x1A } })),
        .options =
            SelectionOptions { .translation = { .mode = isoline::runtime::ExecutionMode::Deterministic } } });
    auto memories = moduleOf(i32, i32, code({ localGet(2), { 0x28, 0x42, 0x01, 0x00, 0x1A } }));
    memories.memory(isoline::compiler::translation::testing::memoryOf(isoline::binary::AddressType::I32));
    result.push_back(
        Example { .name = "an access of memory 1", .module = std::move(memories), .options = {} });
    auto imports = ModuleBuilder {};
    imports.type(FuncType { .params = { i32, i32, i32 }, .results = {} });
    imports.type(FuncType { .params = { i32 }, .results = { i32 } });
    imports.importFunction("host", "f", 1);
    imports.function(0, {}, code({ localGet(0), isoline::binary::testing::call(0), { 0x1A } }));
    result.push_back(Example { .name = "a call of an import", .module = std::move(imports), .options = {} });
    // A tail call of an import: return_call_import, through the import's dispatch row.
    auto tailImports = ModuleBuilder {};
    tailImports.type(FuncType { .params = { i32 }, .results = { i32 } });
    tailImports.importFunction("host", "f", 0);
    tailImports.function(0, {}, code({ localGet(0), { 0x12, 0x00 } }));
    result.push_back(
        Example { .name = "a tail call of an import", .module = std::move(tailImports), .options = {} });
    // A throw with its payload, caught in its own frame (P5b Decision D15): the pad reads the caught value
    // (caughtValue's row).
    auto caught = ModuleBuilder {};
    caught.type(FuncType { .params = {}, .results = {} });
    caught.type(FuncType { .params = { i32 }, .results = {} });
    caught.tag(1);
    caught.function(0,
                    {},
                    code({ { 0x02, 0x7F },                         // block $h (result i32)
                           { 0x1F, 0x40, 0x01, 0x00, 0x00, 0x00 }, // try_table (catch $e $h)
                           i32Const(7),
                           { 0x08, 0x00 },                 // throw $e
                           { 0x0B, 0x00, 0x0B, 0x1A } })); // end; unreachable; end; drop
    result.push_back(Example { .name = "a throw caught", .module = std::move(caught), .options = {} });
    // A Production loop around a call: its back edge charges the countdown alone (PollCountdown).
    auto callingLoop = ModuleBuilder {};
    callingLoop.type(FuncType {});
    callingLoop.function(
        0, {}, code({ { 0x03, 0x40 }, isoline::binary::testing::call(1), { 0x0C, 0x00, 0x0B } }));
    callingLoop.function(0, {}, code({}));
    result.push_back(
        Example { .name = "a loop around a call", .module = std::move(callingLoop), .options = {} });
    result.push_back(Example {
        .name = "an unused constant, removed",
        .module = moduleOf(i32, i32, code({ i32Const(3), { 0x1A } })),
        .options = SelectionOptions { .removal = isoline::compiler::x86_64::testing::Removal::UnusedPure } });
    // A Ref global read and written: its RawValue cell's two words; arguments past the internal convention's
    // registers read from the caller's frame; and a dispatched call of a wide signature, Refs and stack
    // arguments and results in its host-call path, under either guard.
    auto const externRef = isoline::binary::ExternRef;
    auto const f64 = isoline::binary::F64;
    auto refGlobal = ModuleBuilder {};
    refGlobal.type(FuncType {});
    refGlobal.global(
        isoline::binary::GlobalType { .type = externRef, .mutability = isoline::binary::Mutability::Var },
        { 0xD0, 0x6F });
    refGlobal.function(0, {}, code({ { 0x23, 0x00, 0x24, 0x00 } }));
    result.push_back(
        Example { .name = "a Ref global read and written", .module = std::move(refGlobal), .options = {} });
    auto wideParams = std::vector<isoline::binary::ValueType>(8, i32);
    wideParams.insert(wideParams.end(), 10, f64);
    auto incoming = ModuleBuilder {};
    incoming.type(FuncType { .params = wideParams, .results = {} });
    incoming.function(0, {}, code({ localGet(7), { 0x1A }, localGet(17), { 0x1A } }));
    result.push_back(
        Example { .name = "arguments on the stack", .module = std::move(incoming), .options = {} });
    for (auto const abi: { isoline::compiler::machine::OperatingSystemAbi::SystemV,
                           isoline::compiler::machine::OperatingSystemAbi::Windows })
        for (auto const spectre: { SpectreGuard::Enabled, SpectreGuard::Disabled })
        {
            auto params = std::vector<isoline::binary::ValueType>(7, i32);
            params.push_back(externRef);
            params.insert(params.end(), 9, f64);
            params.push_back(f32);
            auto const results =
                std::vector<isoline::binary::ValueType> { externRef, i32, f64, externRef, f32, f64, f32 };
            auto arguments = Bytes {};
            for ([[maybe_unused]] auto const index: std::views::iota(0, 7))
                arguments = code({ arguments, i32Const(1) });
            arguments = code({ arguments, { 0xD0, 0x6F } });
            for ([[maybe_unused]] auto const index: std::views::iota(0, 9))
                arguments = code({ arguments, { 0x44, 0, 0, 0, 0, 0, 0, 0, 0 } });
            arguments = code({ arguments, { 0x43, 0, 0, 0, 0 } });
            auto dispatched = ModuleBuilder {};
            dispatched.type(FuncType {});
            dispatched.type(FuncType { .params = params, .results = results });
            dispatched.table(
                isoline::compiler::translation::testing::tableOf(isoline::binary::AddressType::I32));
            dispatched.function(0,
                                {},
                                code({ arguments,
                                       i32Const(0),
                                       { 0x11, 0x01, 0x00 },
                                       { 0x1A, 0x1A, 0x1A, 0x1A, 0x1A, 0x1A, 0x1A } }));
            result.push_back(Example { .name = "a wide dispatched call",
                                       .module = std::move(dispatched),
                                       .options = SelectionOptions { .spectre = spectre, .abi = abi } });
        }
    result.push_back(typeIdInARegister());
    // The entry poll and charge where the prologue cannot run them: after another poll, after another
    // instruction, in another block. No translation emits that; the rewrite builds it.
    auto late = ModuleBuilder {};
    late.type(FuncType {});
    late.function(0, {}, {});
    result.push_back(Example {
        .name = "an entry poll and charge where the prologue cannot run them",
        .module = std::move(late),
        .options = SelectionOptions { .rewrite = [](isoline::compiler::intermediate::Function& function) {
            using isoline::compiler::intermediate::Type;
            using isoline::runtime::PollSite;
            auto replacement = isoline::compiler::intermediate::Function { function.memory() };
            auto builder = isoline::compiler::intermediate::Builder { replacement };
            auto const pollAt = [&](PollSite site) {
                std::ignore = builder.emit(Operation::PollStored,
                                           {},
                                           {},
                                           std::array { static_cast<uint64_t>(std::to_underlying(site)) });
            };
            auto const charge = [&] {
                std::ignore = builder.emit(Operation::EnterFrame, {}, {}, std::array { uint64_t { 2 } });
            };
            auto const entry = builder.createBlock();
            auto const next = builder.createBlock();
            builder.switchTo(entry);
            pollAt(PollSite::LoopBackEdge);
            charge();
            std::ignore = builder.emit(
                Operation::I32Const, std::array { Type::I32 }, {}, std::array { uint64_t { 1 } });
            pollAt(PollSite::FunctionEntry);
            charge();
            builder.jump(next, {});
            builder.switchTo(next);
            pollAt(PollSite::FunctionEntry);
            charge();
            std::ignore = builder.emit(Operation::LeaveFrame, {}, {}, std::array { uint64_t { 2 } });
            builder.ret({});
            function = std::move(replacement);
        } } });
    // A branch to two cold blocks, neither of which follows it: jcc, then jmp.
    result.push_back(
        Example { .name = "a branch to two cold blocks",
                  .module = moduleOf(i32, i32, code({ localGet(0), { 0x04, 0x40, 0x00, 0x05, 0x00, 0x0B } })),
                  .options = {} });
    // Results: in registers, and past them in the caller's result area; a select of floats; a narrow load
    // that cannot fold into a wider operation.
    auto returns = ModuleBuilder {};
    returns.type(FuncType { .params = { i32, f64 }, .results = { i32 } });
    returns.type(FuncType { .params = { i32, f64 }, .results = { i32, f64, externRef, i32, f64, i32 } });
    returns.function(0, {}, localGet(0));
    returns.function(
        1, {}, code({ localGet(0), localGet(1), { 0xD0, 0x6F }, localGet(0), localGet(1), localGet(0) }));
    result.push_back(Example { .name = "a result in a register", .module = returns, .options = {} });
    result.push_back(Example { .name = "results in the caller's area",
                               .module = returns,
                               .options = SelectionOptions { .translation = { .codeIndex = 1 } } });
    result.push_back(Example {
        .name = "a select of floats",
        .module = moduleOf(f64, i32, code({ localGet(0), localGet(0), localGet(1), { 0x1B, 0x1A } })),
        .options = {} });
    result.push_back(Example {
        .name = "a narrow load beside an add",
        .module =
            moduleOf(i32, i32, code({ localGet(0), localGet(2), memoryAccess(0x2D, 0, 0), { 0x6A, 0x1A } })),
        .options = {} });
    // The threads proposal's operations, on a shared memory (Atomics_test.cpp runs each row).
    using Opcode = isoline::binary::Opcode;
    auto threads = SelectionOptions {};
    threads.translation.features = isoline::compiler::compiledFeatures().with(isoline::Feature::Threads);
    auto const atomic = [](Opcode opcode) {
        auto const alignment = isoline::binary::naturalAlignmentOf(opcode).value_or(0);
        return code({ isoline::compiler::translation::testing::opcodeBytes(opcode),
                      isoline::binary::testing::encodeU32(alignment),
                      isoline::binary::testing::encodeU32(0) });
    };
    auto const withMemory = [i32](Bytes body, isoline::binary::Sharing sharing) {
        auto builder = isoline::compiler::translation::testing::oneFunction(
            isoline::binary::FuncType { .params = { i32, i32, i32 }, .results = { i32 } },
            {},
            std::move(body));
        builder.memory(isoline::binary::MemoryType {
            .limits = isoline::binary::Limits { .min = 1,
                                                .max = 2,
                                                .addressType = isoline::binary::AddressType::I32 },
            .sharing = sharing });
        return builder;
    };
    auto const shared = [&](Bytes body) {
        return withMemory(std::move(body), isoline::binary::Sharing::Shared);
    };
    for (auto const& [name, body]: std::to_array<std::pair<std::string_view, Bytes>>({
             { "an atomic load", code({ localGet(0), atomic(Opcode::I32AtomicLoad) }) },
             { "an atomic store",
               code({ localGet(0), localGet(1), atomic(Opcode::I32AtomicStore), localGet(1) }) },
             { "an atomic add",
               code({ localGet(0), localGet(1), atomic(Opcode::I32AtomicReadModifyWriteAdd) }) },
             { "an atomic or of no use",
               code({ localGet(0),
                      localGet(1),
                      atomic(Opcode::I32AtomicReadModifyWriteOr),
                      { 0x1A },
                      localGet(1) }) },
             { "an atomic add of a constant, of no use",
               code({ localGet(0),
                      isoline::binary::testing::i32Const(1),
                      atomic(Opcode::I32AtomicReadModifyWriteAdd),
                      { 0x1A },
                      localGet(1) }) },
             { "an atomic compare-exchange",
               code({ localGet(0),
                      localGet(1),
                      localGet(2),
                      atomic(Opcode::I32AtomicReadModifyWriteCompareExchange) }) },
             { "a fence",
               code({ isoline::compiler::translation::testing::opcodeBytes(Opcode::AtomicFence),
                      { 0x00 },
                      localGet(1) }) },
             { "a shared memory.copy",
               code({ localGet(0), localGet(1), localGet(2), { 0xFC, 0x0A, 0x00, 0x00 }, localGet(1) }) },
             { "a shared memory.fill",
               code({ localGet(0), localGet(1), localGet(2), { 0xFC, 0x0B, 0x00 }, localGet(1) }) },
             { "a shared memory's size",
               code({ isoline::compiler::translation::testing::opcodeBytes(Opcode::MemorySize), { 0x00 } }) },
         }))
        result.push_back(
            Example { .name = std::string { name }, .module = shared(body), .options = threads });
    // An unshared memory's read-modify-write is a load, an operation and a store, folded into one plain
    // instruction in memory.
    for (auto const& [name, body]: std::to_array<std::pair<std::string_view, Bytes>>({
             { "an unshared atomic xor, of no use",
               code({ localGet(0),
                      localGet(1),
                      atomic(Opcode::I32AtomicReadModifyWriteXor),
                      { 0x1A },
                      localGet(1) }) },
             { "an unshared atomic add of a constant, of no use",
               code({ localGet(0),
                      isoline::binary::testing::i32Const(1),
                      atomic(Opcode::I32AtomicReadModifyWriteAdd),
                      { 0x1A },
                      localGet(1) }) },
         }))
        result.push_back(Example { .name = std::string { name },
                                   .module = withMemory(body, isoline::binary::Sharing::Unshared),
                                   .options = threads });
    // Every context slot access (#576).
    auto slots = isoline::compiler::translation::testing::contextSlotSample();
    result.push_back(
        Example { .name = "context slots",
                  .module = std::move(slots.module),
                  .options = SelectionOptions { .translation = { .contextSlots = std::move(slots.list) } } });
    std::ranges::move(vectorExamples(), std::back_inserter(result));
    return result;
}

/// The forms @p emitter names: what the row's selection must contain.
std::vector<std::string_view> formsOf(Emission const& emitter)
{
    auto forms = std::vector<std::string_view> {};
    if (emitter.form != Mnemonic::Ud2)
        forms.push_back(encodingRow(emitter.form).name);
    return forms;
}

} // namespace

TEST_CASE("Selector.standsInATableOfTheSameShape")
{
    // A test's own table (testing::TableTarget) may change a row's emitter, never which row it is, its root,
    // its pattern, the CPU feature it needs or its cost.
    using isoline::compiler::x86_64::testing::isSelectionTableShaped;
    CHECK(isSelectionTableShaped(SelectionTable));
    auto planted = std::vector<SelectionRow>(SelectionTable.begin(), SelectionTable.end());
    planted.back().emitter.condition = isoline::compiler::x86_64::ConditionCode::Parity;
    CHECK(isSelectionTableShaped(planted));
    auto repatterned = std::vector<SelectionRow>(SelectionTable.begin(), SelectionTable.end());
    repatterned.back().pattern = Pattern::RhsConst32;
    CHECK_FALSE(isSelectionTableShaped(repatterned));
    auto rerooted = std::vector<SelectionRow>(SelectionTable.begin(), SelectionTable.end());
    rerooted.front().root = rerooted.back().root;
    CHECK_FALSE(isSelectionTableShaped(rerooted));
    auto ungated = std::vector<SelectionRow>(SelectionTable.begin(), SelectionTable.end());
    auto const gated = std::ranges::find_if(ungated, [](SelectionRow const& row) {
        return row.requirement != isoline::compiler::machine::CpuFeatures {};
    });
    REQUIRE(gated != ungated.end());
    gated->requirement = isoline::compiler::machine::CpuFeatures {};
    CHECK_FALSE(isSelectionTableShaped(ungated));
    auto recosted = std::vector<SelectionRow>(SelectionTable.begin(), SelectionTable.end());
    ++recosted.back().cost;
    CHECK_FALSE(isSelectionTableShaped(recosted));
    CHECK_FALSE(isSelectionTableShaped(std::span { SelectionTable }.first(SelectionTable.size() - 1)));
}

TEST_CASE("Selector.tableTargetSelectsByItsTable")
{
    // The planted table selects, and the shipped one is untouched: f32.lt's row inverted gives the other
    // condition, and the statistics count the rows the target selected.
    auto planted = std::vector<SelectionRow>(SelectionTable.begin(), SelectionTable.end());
    planted[static_cast<std::size_t>(SelectionRowId::F32Lt)].emitter.condition =
        isoline::compiler::x86_64::ConditionCode::BelowOrEqual;
    auto const description = isoline::compiler::machine::TargetDescription {};
    auto target = isoline::compiler::x86_64::testing::TableTarget::create(description, std::move(planted));
    REQUIRE(target.has_value());
    CHECK((*target)->description() == description);
    CHECK((*target)->statistics().hitsOf(SelectionRowId::F32Lt) == 0);
    CHECK(SelectionTable[static_cast<std::size_t>(SelectionRowId::F32Lt)].emitter.condition
          == isoline::compiler::x86_64::ConditionCode::Above);
}

TEST_CASE("Selector.tableIsComplete")
{
    // Rows in Operation order, each operation's last row its baseline (also static_asserted).
    CHECK(isSelectionTableComplete());
    // And refuses a table out of order, an operation without rows, and a baseline that needs a feature.
    using isoline::compiler::x86_64::RowRange;
    using isoline::compiler::x86_64::RowsByOperation;
    auto const ranges = std::vector<RowRange>(RowsByOperation.begin(), RowsByOperation.end());
    auto swapped = std::vector<SelectionRow>(SelectionTable.begin(), SelectionTable.end());
    std::swap(swapped[0], swapped[1]);
    CHECK_FALSE(isSelectionTableComplete(swapped, ranges));
    auto emptied = ranges;
    emptied[0].end = emptied[0].begin;
    CHECK_FALSE(isSelectionTableComplete(SelectionTable, emptied));
    auto gated = std::vector<SelectionRow>(SelectionTable.begin(), SelectionTable.end());
    gated[ranges[0].end - 1U].requirement =
        isoline::compiler::machine::CpuFeatures {}.with(isoline::compiler::machine::CpuFeature::Sse41);
    CHECK_FALSE(isSelectionTableComplete(gated, ranges));
    auto names = std::set<std::string_view> {};
    for (auto const& row: SelectionTable)
    {
        INFO(row.name);
        CHECK(names.insert(row.name).second);
        CHECK(static_cast<std::size_t>(row.row) == static_cast<std::size_t>(&row - SelectionTable.data()));
    }
    for (auto const operation:
         std::views::iota(std::size_t { 0 }, isoline::compiler::intermediate::OperationCount))
    {
        auto const& range = RowsByOperation[operation];
        INFO(isoline::compiler::intermediate::nameOf(static_cast<Operation>(operation)));
        REQUIRE(range.begin < range.end);
        auto const& baseline = SelectionTable[range.end - 1];
        CHECK(baseline.requirement == isoline::compiler::machine::CpuFeatures {});
        CHECK(baseline.pattern == Pattern::Any);
        for (auto const index: std::views::iota(range.begin, range.end))
            CHECK(SelectionTable[index].root == static_cast<Operation>(operation));
    }
}

TEST_CASE("Selector.everyRowIsExercised")
{
    // Every row is selected by at least one example; and whenever a row is selected, the function holds the
    // form its emitter names. Every selected function passes the machine verifier (selectOf()).
    auto hits = std::vector<uint64_t>(SelectionRowCount, 0);
    for (auto& example: examples())
    {
        INFO(example.name);
        auto const selected = selectOf(example.module, example.options);
        auto const names = namesOf(*selected->function);
        // It allocates and encodes too: every row's forms take the operands its emitter gives them.
        CHECK_FALSE(isoline::compiler::x86_64::testing::encodedOf(*selected).empty());
        for (auto const& row: SelectionTable)
        {
            auto const rowHits = selected->statistics.hitsOf(row.row);
            if (rowHits == 0)
                continue;
            hits[static_cast<std::size_t>(row.row)] += rowHits;
            INFO(row.name << ": " << joined(names));
            for (auto const form: formsOf(row.emitter))
            {
                // A zero-extending copy of a register whose high half is Zero is written whole.
                auto const isWidened = std::ranges::any_of(
                    isoline::compiler::x86_64::WideningCopies,
                    [&](isoline::compiler::x86_64::WideningCopy const& copy) {
                        return encodingRow(copy.narrow).name == form
                               && std::ranges::contains(names, encodingRow(copy.whole).name);
                    });
                auto const holdsForm =
                    std::ranges::contains(names, form)
                    || (row.emitter.alternate != Mnemonic::Ud2
                        && std::ranges::contains(names, encodingRow(row.emitter.alternate).name))
                    || isWidened;
                CHECK(holdsForm);
            }
        }
    }
    for (auto const& row: SelectionTable)
    {
        // An Unlowered row refuses rather than selects (Compiler.selectionRefusesTailCallsOnArm64). The
        // garbage-collection rows are selected from a module of their own, with the feature lowered
        // (X86_64Gc.everySelectionRowExercised).
        if (row.emitter.kind == isoline::compiler::x86_64::EmitterKind::Unlowered
            || (row.root >= Operation::HeapBase && row.root <= Operation::ConvertView))
            continue;
        INFO("row never selected: " << row.name);
        CHECK(hits[static_cast<std::size_t>(row.row)] != 0);
    }
}

TEST_CASE("Selector.foldsSingleUseLoadOnlyAcrossAllowedEffects")
{
    auto const i32 = isoline::binary::I32;
    auto const add = Bytes { 0x6A };
    auto const load = code({ localGet(1), memoryAccess(0x28, 0, 0) });
    SECTION("nothing between: the load is add's memory operand")
    {
        auto const selected = selectOf(moduleOf(i32, i32, code({ localGet(0), load, add, { 0x1A } })));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::contains(names, std::string_view { "Add32RM" }));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Add32RR" }));
        CHECK(selected->statistics.hitsOf(SelectionRowId::I32AddMemory) == 1);
    }
    SECTION("a trapping division between (MayTrap): still folded")
    {
        auto const divide = code({ localGet(0), localGet(2), { 0x6E, 0x1A } }); // i32.div_u, drop
        auto const selected =
            selectOf(moduleOf(i32, i32, code({ localGet(0), load, divide, add, { 0x1A } })));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::contains(names, std::string_view { "Add32RM" }));
    }
    SECTION("a load that may fault (guard pages), a division between: a separate load")
    {
        // Explicitly checked, the same load folds across the division (above); under Wasmtime's layout the
        // load is the access's only check, a trap site of its own, and stays where translation put it.
        auto const divide = code({ localGet(0), localGet(2), { 0x6D, 0x1A } }); // i32.div_s, drop
        auto options = SelectionOptions {};
        options.translation.guardLayout =
            isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                             .guardBytes = uint64_t { 32 } << 20 };
        auto const selected =
            selectOf(moduleOf(i32, i32, code({ localGet(0), load, divide, add, { 0x1A } })), options);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(selected->statistics.hitsOf(SelectionRowId::UnguardedAddress) == 1);
        CHECK(selected->statistics.hitsOf(SelectionRowId::I32AddMemory) == 0);
        CHECK(std::ranges::contains(names, std::string_view { "Mov32RM" }));
        // The add takes the loaded register, however it is selected: never the load as its operand.
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Add32RM" }));
    }
    SECTION("a store between (WritesMemory): a separate load")
    {
        auto const store = code({ localGet(2), i32Const(0), memoryAccess(0x36, 0, 0) });
        auto const selected = selectOf(moduleOf(i32, i32, code({ localGet(0), load, store, add, { 0x1A } })));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Add32RM" }));
        CHECK(std::ranges::contains(names, std::string_view { "Mov32RM" }));
        CHECK(std::ranges::contains(names, std::string_view { "Lea64RM" })); // the add of two registers
    }
    SECTION("a call between (Call): a separate load")
    {
        auto builder =
            moduleOf(i32, i32, code({ localGet(0), load, isoline::binary::testing::call(1), add, { 0x1A } }));
        builder.type(FuncType {});
        builder.function(1, {}, {});
        auto const selected = selectOf(builder);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Add32RM" }));
    }
    SECTION("a load of two uses is not folded")
    {
        auto builder =
            moduleOf(i32, i32, code({ localGet(0), load, { 0x22, 0x01 }, add, localGet(1), { 0x6A, 0x1A } }));
        auto const selected = selectOf(builder);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Add32RM" }));
    }
}

TEST_CASE("Selector.dividesByANonZeroConstantWithoutADivide")
{
    // random's kernel, seed * 3877 + 29573 rem_u 139968: a nonzero constant divisor is a multiplication, with
    // no divide (and so no rax/rdx), no zero test (and so no trap) and the divisor folded, not materialized.
    // Selected after the passes, as the engine does: translation's zero-divisor guard folds away for a
    // nonzero constant. A zero divisor, unoptimized, keeps the divide and its trap.
    auto const i32 = isoline::binary::I32;
    struct Case
    {
        std::string_view name;      ///< The instruction.
        Bytes opcode;               ///< div_u or rem_u.
        SelectionRowId constantRow; ///< The row a nonzero divisor selects.
        SelectionRowId divideRow;   ///< The row a zero divisor keeps.
    };
    for (auto const& row:
         { Case { "i32.div_u", { 0x6E }, SelectionRowId::I32DivUConstant, SelectionRowId::I32DivU },
           Case { "i32.rem_u", { 0x70 }, SelectionRowId::I32RemUConstant, SelectionRowId::I32RemU } })
    {
        INFO(row.name);
        auto const selected =
            selectOf(moduleOf(i32, i32, code({ localGet(0), i32Const(139'968), row.opcode, { 0x1A } })),
                     SelectionOptions { .optimization = Optimization::Passes });
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(selected->statistics.hitsOf(row.constantRow) == 1);
        CHECK(selected->statistics.hitsOf(row.divideRow) == 0);
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Div32R" }));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Test32RR" }));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Mov32RI" }));
        CHECK(std::ranges::contains(names, std::string_view { "Imul64RRI" }));
        auto const zero =
            selectOf(moduleOf(i32, i32, code({ localGet(0), i32Const(0), row.opcode, { 0x1A } })));
        auto const zeroNames = namesOf(*zero->function);
        INFO(joined(zeroNames));
        CHECK(zero->statistics.hitsOf(row.divideRow) == 1);
        CHECK(std::ranges::contains(zeroNames, std::string_view { "Div32R" }));
    }
}

TEST_CASE("Selector.addsOfTwoRegistersTakeThreeAddresses")
{
    // An add of two registers is lea dst, [a + b]: its result is a register of its own, so an operand that
    // stays live is not copied first (heapsort's and matrix's mov rdx, rcx; add edx, edi). An I32's lea is
    // the 32-bit form, which zero-extends the sum.
    auto const i32 = isoline::binary::I32;
    auto const i64 = isoline::binary::I64;
    for (auto const& [name, type, add, lea]:
         std::to_array<std::tuple<std::string_view, ValueType, uint8_t, std::string_view>>({
             { "i32.add", i32, 0x6A, "Lea32RM" },
             { "i64.add", i64, 0x7C, "Lea64RM" },
         }))
    {
        INFO(name);
        // Both operands stay live: each is added again after.
        auto const body =
            code({ localGet(0), localGet(1), { add }, localGet(0), { add }, localGet(1), { add }, { 0x1A } });
        auto const selected = selectOf(moduleOf(type, type, body));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::count(names, lea) == 3);
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Add32RR" }));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Add64RR" }));
    }
}

TEST_CASE("Selector.indicesAZeroExtendingFormWroteAreNotExtendedAgain")
{
    // An I32 index is zero-extended before its bounds check (mov r32, r32), unless a 32-bit form wrote it,
    // which zero-extends already: an i32.add's lea, a shift, in the block or in one before it (#42: ctype's
    // frame base, made in the entry block, was copied again in its loop on every pass). A parameter and a
    // select (cmov r64) keep the copy, once per block: a second access through the same index reads the
    // block's copy.
    auto const i32 = isoline::binary::I32;
    auto const load = memoryAccess(0x28, 2, 0);
    struct Row
    {
        std::string_view name;
        Bytes body;
        std::ptrdiff_t extensions;
    };
    auto const rows = std::to_array<Row>({
        { "an i32.add's sum", code({ localGet(0), localGet(1), { 0x6A }, load, { 0x1A } }), 0 },
        { "an i32.shl's result", code({ localGet(0), i32Const(3), { 0x74 }, load, { 0x1A } }), 0 },
        { "a parameter", code({ localGet(0), load, { 0x1A } }), 1 },
        { "a parameter, the index of two loads",
          code({ localGet(0), load, { 0x1A }, localGet(0), memoryAccess(0x28, 2, 4), { 0x1A } }),
          1 },
        { "a select's choice", code({ localGet(0), localGet(1), localGet(2), { 0x1B }, load, { 0x1A } }), 1 },
        { "a sum from the block before",
          code({ localGet(0),
                 localGet(1),
                 { 0x6A },
                 { 0x21, 0x00 }, // local.set 0
                 { 0x02, 0x40 }, // block: br_if ends the sum's block
                 localGet(2),
                 { 0x0D, 0x00 },
                 { 0x0B },
                 localGet(0),
                 load,
                 { 0x1A } }),
          0 },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const selected = selectOf(moduleOf(i32, i32, row.body));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::count(names, std::string_view { "Mov32RR" }) == row.extensions);
    }
}

TEST_CASE("Selector.dividendsAZeroExtendingFormWroteAreNotExtendedAgain")
{
    // The 64-bit multiply of a division by a constant and the 64-bit conversion of f64.convert_i32_u read
    // their I32 whole: zero-extended with mov r32, r32, unless the block last wrote it with a 32-bit form
    // (random's lea eax, [rax + 29573]; mov eax, eax before every rem_u). A shift's and or shr zero-extends
    // its own result, so its two-address copy is the whole register's. Selected after the passes, as the
    // engine does.
    auto const i32 = isoline::binary::I32;
    auto const sum = code({ localGet(0), localGet(1), { 0x6A } });
    auto const parameter = localGet(0);
    struct Row
    {
        std::string_view name;
        Bytes dividend;            ///< The I32 the operation reads.
        Bytes operation;           ///< Its instructions after the dividend, ending in a store of the result.
        std::ptrdiff_t extensions; ///< The mov r32, r32 it keeps.
    };
    // Each result is stored, so that no pass removes an operation that cannot trap.
    auto const storeI32 = memoryAccess(0x36, 2, 0);
    auto const remainder = code({ i32Const(139'968), { 0x70 }, storeI32 });
    auto const quotient = code({ i32Const(139'968), { 0x6E }, storeI32 });
    auto const shifted = code({ i32Const(8), { 0x6E }, storeI32 });
    auto const converted = code({ { 0xB8 }, memoryAccess(0x39, 3, 0) }); // f64.convert_i32_u, f64.store
    auto const rows = std::to_array<Row>({
        { "rem_u of an i32.add's sum", sum, remainder, 0 },
        { "div_u of an i32.add's sum", sum, quotient, 0 },
        { "rem_u of a parameter", parameter, remainder, 1 },
        { "div_u of a parameter", parameter, quotient, 1 },
        { "div_u by a power of two of a parameter", parameter, shifted, 0 },
        { "f64.convert_i32_u of an i32.add's sum", sum, converted, 0 },
        { "f64.convert_i32_u of a parameter", parameter, converted, 1 },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const selected = selectOf(moduleOf(i32, i32, code({ i32Const(0), row.dividend, row.operation })),
                                       SelectionOptions { .optimization = Optimization::Passes });
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::count(names, std::string_view { "Mov32RR" }) == row.extensions);
    }
}

TEST_CASE("Selector.rotatesByAConstantTakeThreeAddressesWithBmi2")
{
    // A rotate by a constant with BMI2 is one rorx into a register of its own: its source, which stays live,
    // is not copied first (ratelimit's SipHash: mov r11, r10; rol r11, 16). Without BMI2 it is rol or ror on
    // a copy: one register copy more, the rest of the function (the entry's, the xor's) alike.
    // Lowering.rotatesByAConstantMatchTheReference runs both.
    auto const i32 = isoline::binary::I32;
    auto const i64 = isoline::binary::I64;
    struct Row
    {
        std::string_view name;
        ValueType type;
        Bytes rotate;              ///< The constant and the rotate.
        uint8_t xorOpcode;         ///< The type's xor, which reads the source after the rotate.
        std::string_view baseline; ///< The form without BMI2.
        std::string_view rorx;     ///< The form with it.
    };
    auto const rows = std::to_array<Row>({
        { "i32.rotl", i32, code({ i32Const(13), { 0x77 } }), 0x73, "Rol32RI8", "Rorx32RRI" },
        { "i32.rotr", i32, code({ i32Const(13), { 0x78 } }), 0x73, "Ror32RI8", "Rorx32RRI" },
        { "i64.rotl", i64, code({ i64Const(13), { 0x89 } }), 0x85, "Rol64RI8", "Rorx64RRI" },
        { "i64.rotr", i64, code({ i64Const(13), { 0x8A } }), 0x85, "Ror64RI8", "Rorx64RRI" },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const body = code({ localGet(0), row.rotate, localGet(0), { row.xorOpcode }, { 0x1A } });
        auto const namesWith = [&](MachineCpuFeatures features) {
            return namesOf(
                *selectOf(moduleOf(row.type, row.type, body), SelectionOptions { .features = features })
                     ->function);
        };
        auto const baseline = namesWith(MachineCpuFeatures {});
        auto const rorx = namesWith(AllFeatures);
        INFO(joined(baseline) << " / " << joined(rorx));
        CHECK(std::ranges::count(baseline, row.baseline) == 1);
        CHECK(std::ranges::count(rorx, row.rorx) == 1);
        CHECK_FALSE(std::ranges::contains(rorx, row.baseline));
        CHECK(std::ranges::count(rorx, std::string_view { "Mov64RR" })
              == std::ranges::count(baseline, std::string_view { "Mov64RR" }) - 1);
    }
}

TEST_CASE("Selector.scalarFloatArithmeticReadsItsConstantsInMemory")
{
    // A float constant is the instruction's memory operand, an entry of the function's pool, on the right of
    // any operation and, unless it is a NaN, on the left of a commutative one: nothing loads it into a
    // register first (micro-float built seven in its loop, two instructions each). Under AVX the operation is
    // its VEX form of three operands, and its other operand, which stays live here, is not copied first.
    // NumericEdges.constantFloatOperandsMatchOnEdgeValues runs them all.
    struct Row
    {
        std::string_view name;
        ValueType type;
        Bytes body;              ///< The operation of local 0 and the constant.
        uint8_t add;             ///< The type's add, which reads local 0 again.
        std::string_view legacy; ///< The form without AVX.
        std::string_view vex;    ///< The form with it.
        std::string_view load;   ///< The constant's load into a register, where it takes one; else empty.
    };
    auto const f32 = isoline::binary::F32;
    auto const f64 = isoline::binary::F64;
    auto const single = floatConstantOf(OperandType::F32);
    auto const twice = floatConstantOf(OperandType::F64);
    auto const nan = Bytes { 0x44, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF8, 0x7F };
    auto const rows = std::to_array<Row>({
        { "x + c", f32, code({ localGet(0), single, { 0x92 } }), 0x92, "AddssRM", "VaddssRRM", "" },
        { "c * x", f32, code({ single, localGet(0), { 0x94 } }), 0x92, "MulssRM", "VmulssRRM", "" },
        { "x - c", f64, code({ localGet(0), twice, { 0xA1 } }), 0xA0, "SubsdRM", "VsubsdRRM", "" },
        { "x / c", f64, code({ localGet(0), twice, { 0xA3 } }), 0xA0, "DivsdRM", "VdivsdRRM", "" },
        { "c + x", f64, code({ twice, localGet(0), { 0xA0 } }), 0xA0, "AddsdRM", "VaddsdRRM", "" },
        { "c - x", f64, code({ twice, localGet(0), { 0xA1 } }), 0xA0, "SubsdRR", "VsubsdRRR", "MovsdRM" },
        { "c / x", f64, code({ twice, localGet(0), { 0xA3 } }), 0xA0, "DivsdRR", "VdivsdRRR", "MovsdRM" },
        { "NaN * x", f64, code({ nan, localGet(0), { 0xA2 } }), 0xA0, "MulsdRR", "VmulsdRRR", "MovsdRM" },
        { "x * NaN", f64, code({ localGet(0), nan, { 0xA2 } }), 0xA0, "MulsdRM", "VmulsdRRM", "" },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const body = code({ row.body, localGet(0), { row.add }, { 0x1A } });
        auto const namesWith = [&](MachineCpuFeatures features) {
            return namesOf(
                *selectOf(moduleOf(row.type, row.type, body), SelectionOptions { .features = features })
                     ->function);
        };
        auto const legacy = namesWith(MachineCpuFeatures {});
        auto const vex = namesWith(MachineCpuFeatures {}.with(isoline::compiler::machine::CpuFeature::Avx));
        INFO(joined(legacy) << " / " << joined(vex));
        CHECK(std::ranges::contains(legacy, row.legacy));
        CHECK(std::ranges::contains(vex, row.vex));
        CHECK_FALSE(std::ranges::contains(vex, row.legacy));
        for (auto const& names: { legacy, vex })
        {
            CHECK(std::ranges::count(names, std::string_view { "MovsdRM" }) == (row.load.empty() ? 0 : 1));
            CHECK_FALSE(std::ranges::contains(names, std::string_view { "MovqXR" }));
            CHECK_FALSE(std::ranges::contains(names, std::string_view { "MovdXR" }));
        }
        // Two copies of a first operand without AVX, the operation's and the add's; none with it.
        CHECK(std::ranges::count(legacy, std::string_view { "MovapsRR" })
              == std::ranges::count(vex, std::string_view { "MovapsRR" }) + 2);
    }
    SECTION("zero takes no pool entry")
    {
        auto const zero = Bytes { 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
        auto const selected = selectOf(moduleOf(f64, f64, code({ zero, localGet(0), { 0xA1 }, { 0x1A } })),
                                       SelectionOptions {});
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(selected->function->constants().empty());
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "MovsdRM" }));
    }
}

TEST_CASE("Selector.unsignedWideProductsTakeMulxWithBmi2")
{
    // i64.mul_wide_u with BMI2 is one mulx: the multiplicand read in rdx, the product's halves into
    // registers of their own, rax untouched (wide-bignum-mul's mov; mov rax; mul; mov; mov). Without BMI2 it
    // is mul of a copy of the multiplicand, the product in rdx:rax: one register copy more. mul_wide_s keeps
    // imul either way, mulx having no signed form. WideArithmetic.loweringsMatchNumerics runs all three.
    auto const i64 = isoline::binary::I64;
    auto const namesWith = [&](uint8_t operation, MachineCpuFeatures features) {
        auto const body = code({ localGet(0), localGet(1), wideOpcode(operation), { 0x1A }, { 0x1A } });
        return namesOf(
            *selectOf(moduleOf(i64, i64, body), SelectionOptions { .features = features })->function);
    };
    auto const baseline = namesWith(22, MachineCpuFeatures {});
    auto const mulx = namesWith(22, AllFeatures);
    auto const mulxOnly =
        namesWith(22, MachineCpuFeatures {}.with(isoline::compiler::machine::CpuFeature::Bmi2));
    auto const signedProduct = namesWith(21, AllFeatures);
    INFO(joined(baseline) << " / " << joined(mulx) << " / " << joined(signedProduct));
    CHECK(std::ranges::count(baseline, std::string_view { "Mul64R" }) == 1);
    CHECK_FALSE(std::ranges::contains(baseline, std::string_view { "Mulx64RRR" }));
    CHECK(std::ranges::count(mulx, std::string_view { "Mulx64RRR" }) == 1);
    CHECK_FALSE(std::ranges::contains(mulx, std::string_view { "Mul64R" }));
    CHECK(std::ranges::count(mulx, std::string_view { "Mov64RR" })
          == std::ranges::count(baseline, std::string_view { "Mov64RR" }) - 1);
    CHECK(std::ranges::count(mulxOnly, std::string_view { "Mulx64RRR" }) == 1);
    CHECK(std::ranges::count(signedProduct, std::string_view { "Imul64R" }) == 1);
    CHECK_FALSE(std::ranges::contains(signedProduct, std::string_view { "Mulx64RRR" }));
}

TEST_CASE("Selector.carryChainsReadASmallConstantHighHalfAsAnImmediate")
{
    // An i64.add128 or i64.sub128 whose right high half is a constant that fits an imm8 is adc or sbb of
    // the immediate: the constant in no register (wide-bignum-mul's mov r11d, 0 before each adc of a word
    // added to a 128-bit value). A wider constant stays in a register. WideArithmetic.loweringsMatchNumerics
    // runs them.
    struct Row
    {
        std::string_view name;
        Bytes operation;            ///< add128 or sub128.
        Bytes high;                 ///< The right high half.
        std::string_view immediate; ///< The high halves' form of an imm8.
        std::string_view registers; ///< Their form of a register.
        std::ptrdiff_t immediates; ///< How many of the immediate form it takes: 1, or 0 for a wider constant.
    };
    auto const rows = std::to_array<Row>({
        { "add128 of 0", wideOpcode(19), i64Const(0), "Adc64RI8", "Adc64RR", 1 },
        { "add128 of 127", wideOpcode(19), i64Const(127), "Adc64RI8", "Adc64RR", 1 },
        { "add128 of -128", wideOpcode(19), i64Const(-128), "Adc64RI8", "Adc64RR", 1 },
        { "add128 of 128", wideOpcode(19), i64Const(128), "Adc64RI8", "Adc64RR", 0 },
        { "sub128 of 0", wideOpcode(20), i64Const(0), "Sbb64RI8", "Sbb64RR", 1 },
        { "sub128 of -1", wideOpcode(20), i64Const(-1), "Sbb64RI8", "Sbb64RR", 1 },
        { "sub128 of 2^32", wideOpcode(20), i64Const(int64_t { 1 } << 32), "Sbb64RI8", "Sbb64RR", 0 },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const namesOfHigh = [&](Bytes const& high) {
            return namesOf(*selectOf(wideOfConstantHigh(row.operation, high), SelectionOptions {})->function);
        };
        auto const names = namesOfHigh(row.high);
        // The same of a register high half: as many instructions, but for a wider constant's materialization.
        auto const ofRegister = namesOfHigh(localGet(2));
        INFO(joined(names) << " / " << joined(ofRegister));
        CHECK(std::ranges::count(names, row.immediate) == row.immediates);
        CHECK(std::ranges::count(names, row.registers) == 1 - row.immediates);
        CHECK(std::ssize(names) == std::ssize(ofRegister) + 1 - row.immediates);
    }
}

TEST_CASE("Selector.andsOfANotTakeAndnWithBmi1")
{
    // An and of a not (a xor with all ones) of one use, in the block, is one andn with BMI1: the not's
    // operand complemented in place, into a register of its own, with no not and no copy (base64's mov r13,
    // r8; xor r13d, -1; and r12d, r13d). The not may be either operand, its all-ones constant either side. A
    // not of a second use, a xor with another constant, or no BMI1 keeps the xor and the and.
    // Lowering.andsOfANotMatchTheReference runs both.
    auto const i32 = isoline::binary::I32;
    auto const i64 = isoline::binary::I64;
    auto const not32 = [](Bytes const& value) {
        return code({ value, i32Const(-1), { 0x73 } });
    };
    auto const not64 = [](Bytes const& value) {
        return code({ value, i64Const(-1), { 0x85 } });
    };
    struct Row
    {
        std::string_view name;
        ValueType type;
        Bytes body;           ///< Its instructions, the result dropped.
        std::ptrdiff_t andns; ///< How many andn it takes with BMI1.
    };
    auto const rows = std::to_array<Row>({
        { "i32: ~a & b", i32, code({ not32(localGet(0)), localGet(1), { 0x71 }, { 0x1A } }), 1 },
        { "i32: b & ~a", i32, code({ localGet(1), not32(localGet(0)), { 0x71 }, { 0x1A } }), 1 },
        { "i32: (-1 ^ a) & b",
          i32,
          code({ i32Const(-1), localGet(0), { 0x73 }, localGet(1), { 0x71 }, { 0x1A } }),
          1 },
        { "i64: ~a & b", i64, code({ not64(localGet(0)), localGet(1), { 0x83 }, { 0x1A } }), 1 },
        { "i32: a not of two uses",
          i32,
          code({ not32(localGet(0)),
                 { 0x21, 0x02 },
                 localGet(2),
                 localGet(1),
                 { 0x71 },
                 localGet(2),
                 { 0x71 },
                 { 0x1A } }),
          0 },
        { "i32: a xor with another constant",
          i32,
          code({ localGet(0), i32Const(-2), { 0x73 }, localGet(1), { 0x71 }, { 0x1A } }),
          0 },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const namesWith = [&](MachineCpuFeatures features) {
            auto builder = moduleOf(row.type, row.type, row.body);
            return namesOf(*selectOf(builder, SelectionOptions { .features = features })->function);
        };
        auto const baseline = namesWith(MachineCpuFeatures {});
        auto const bmi1 = namesWith(AllFeatures);
        INFO(joined(baseline) << " / " << joined(bmi1));
        auto const andn =
            row.type == i32 ? std::string_view { "Andn32RRR" } : std::string_view { "Andn64RRR" };
        auto const xors = [](std::vector<std::string_view> const& names) {
            return std::ranges::count_if(names,
                                         [](std::string_view name) { return name.starts_with("Xor"); });
        };
        CHECK(std::ranges::count(baseline, andn) == 0);
        CHECK(std::ranges::count(bmi1, andn) == row.andns);
        CHECK(xors(bmi1) == xors(baseline) - row.andns);
    }
}

TEST_CASE("Selector.anAddOfAConstantToAnAddIsOneLea")
{
    // (a + b) + c, the inner add of one use, in the block, and c a constant a displacement holds, is one lea
    // of both registers and c: micro-memory's index update, index × C + sum + 12345, made two dependent lea
    // on its loop's chain where Cranelift makes one (#42). An inner add of a second use, or a constant past
    // 32 bits, stays two.
    auto const i32 = isoline::binary::I32;
    auto const i64 = isoline::binary::I64;
    struct Row
    {
        std::string_view name;
        ValueType type;
        Bytes body;           ///< Its instructions, the result dropped.
        std::ptrdiff_t fused; ///< How many adds take both registers and the constant in one lea.
        std::ptrdiff_t leas;  ///< How many lea it makes.
    };
    auto const rows = std::to_array<Row>({
        { "i32: (a + b) + 12345",
          i32,
          code({ localGet(0), localGet(1), { 0x6A }, i32Const(12345), { 0x6A }, { 0x1A } }),
          1,
          1 },
        { "i64: (a + b) + 12345",
          i64,
          code({ localGet(0), localGet(1), { 0x7C }, i64Const(12345), { 0x7C }, { 0x1A } }),
          1,
          1 },
        { "i32: (a + b) + 12345, the sum used again",
          i32,
          code({ localGet(0),
                 localGet(1),
                 { 0x6A },
                 { 0x22, 0x01 },
                 i32Const(12345),
                 { 0x6A },
                 localGet(1),
                 { 0x6A },
                 { 0x1A } }),
          0,
          3 },
        { "i64: (a + b) + 2^40, a constant past 32 bits",
          i64,
          code({ localGet(0), localGet(1), { 0x7C }, i64Const(int64_t { 1 } << 40), { 0x7C }, { 0x1A } }),
          0,
          2 },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const selected = selectOf(moduleOf(row.type, row.type, row.body));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        auto const fusedRow = row.type == i32 ? SelectionRowId::I32AddOfAdd : SelectionRowId::I64AddOfAdd;
        CHECK(std::cmp_equal(selected->statistics.hitsOf(fusedRow), row.fused));
        auto const lea = row.type == i32 ? std::string_view { "Lea32RM" } : std::string_view { "Lea64RM" };
        CHECK(std::ranges::count(names, lea) == row.leas);
    }
}

TEST_CASE("Selector.addsOfAShiftedIndexScaleItInTheirLea")
{
    // An add of a shl by 1, 2 or 3 (modulo the width) of one use, in the block, is one lea with the index
    // scaled by 2, 4 or 8: heapsort's mov r11, r10; shl r11d, 3; lea ecx, [rdi + r11] is lea ecx, [rdi + r10
    // × 8], as Cranelift's is. The shl may be either operand. A shl by another count, by a count no constant
    // gives, or one of a second use, stays.
    auto const i32 = isoline::binary::I32;
    auto const i64 = isoline::binary::I64;
    struct Row
    {
        std::string_view name;
        ValueType type;
        Bytes body;            ///< Its instructions, the result dropped.
        std::ptrdiff_t scaled; ///< How many adds take a scaled index.
        std::ptrdiff_t shifts; ///< How many shl it keeps.
    };
    auto const shl32 = [](int32_t count) {
        return code({ i32Const(count), { 0x74 } });
    };
    auto const shl64 = [](int64_t count) {
        return code({ i64Const(count), { 0x86 } });
    };
    auto const rows = std::to_array<Row>({
        { "i32: a + (b << 3)", i32, code({ localGet(0), localGet(1), shl32(3), { 0x6A }, { 0x1A } }), 1, 0 },
        { "i32: (b << 1) + a", i32, code({ localGet(1), shl32(1), localGet(0), { 0x6A }, { 0x1A } }), 1, 0 },
        { "i32: a + (b << 34), modulo 32",
          i32,
          code({ localGet(0), localGet(1), shl32(34), { 0x6A }, { 0x1A } }),
          1,
          0 },
        { "i64: a + (b << 2)", i64, code({ localGet(0), localGet(1), shl64(2), { 0x7C }, { 0x1A } }), 1, 0 },
        { "i32: a + (b << 4)", i32, code({ localGet(0), localGet(1), shl32(4), { 0x6A }, { 0x1A } }), 0, 1 },
        { "i32: a + (b << 32), modulo 32 no shift",
          i32,
          code({ localGet(0), localGet(1), shl32(32), { 0x6A }, { 0x1A } }),
          0,
          1 },
        { "i32: a + (b << 3), the shift in another block",
          i32,
          code({ localGet(0), localGet(1), shl32(3), localGet(1), { 0x04, 0x40, 0x0B }, { 0x6A }, { 0x1A } }),
          0,
          1 },
        { "i32: a + (b << b), a count that is no constant",
          i32,
          code({ localGet(0), localGet(1), localGet(1), { 0x74 }, { 0x6A }, { 0x1A } }),
          0,
          0 },
        { "i32: a + (b << 3), the shift used again",
          i32,
          code({ localGet(0),
                 localGet(1),
                 shl32(3),
                 { 0x22, 0x01 },
                 { 0x6A },
                 localGet(1),
                 { 0x6A },
                 { 0x1A } }),
          0,
          1 },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const selected = selectOf(moduleOf(row.type, row.type, row.body));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        auto const scaledRow = row.type == i32 ? SelectionRowId::I32AddScaled : SelectionRowId::I64AddScaled;
        CHECK(std::cmp_equal(selected->statistics.hitsOf(scaledRow), row.scaled));
        auto const shl = row.type == i32 ? std::string_view { "Shl32RI8" } : std::string_view { "Shl64RI8" };
        CHECK(std::ranges::count(names, shl) == row.shifts);
    }
}

TEST_CASE("Selector.floatOrderingsFoldIntoTheirBranchAndSelect")
{
    // A float ordering (lt, gt, le, ge) a branch or a select reads alone is folded into it: ucomiss or
    // ucomisd, then the branch or the cmov on its condition, with no setcc of a flag in between. eq and ne,
    // whose results combine two flags, keep theirs.
    auto const f32 = isoline::binary::F32;
    auto const f64 = isoline::binary::F64;
    struct Row
    {
        std::string_view name;
        ValueType type;
        uint8_t opcode;
        std::string_view compare;
        std::ptrdiff_t setccs; ///< The setcc each user keeps.
    };
    auto const rows = std::to_array<Row>({
        { "f32.lt", f32, 0x5D, "UcomissRR", 0 },
        { "f32.gt", f32, 0x5E, "UcomissRR", 0 },
        { "f32.le", f32, 0x5F, "UcomissRR", 0 },
        { "f32.ge", f32, 0x60, "UcomissRR", 0 },
        { "f64.lt", f64, 0x63, "UcomisdRR", 0 },
        { "f64.gt", f64, 0x64, "UcomisdRR", 0 },
        { "f64.le", f64, 0x65, "UcomisdRR", 0 },
        { "f64.ge", f64, 0x66, "UcomisdRR", 0 },
        { "f64.eq", f64, 0x61, "UcomisdRR", 2 },
        { "f64.ne", f64, 0x62, "UcomisdRR", 2 },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        // if (a <op> b) { drop } : a branch on the comparison.
        auto const branch = selectOf(moduleOf(
            row.type, row.type, code({ localGet(0), localGet(1), { row.opcode }, { 0x04, 0x40, 0x0B } })));
        auto const branchNames = namesOf(*branch->function);
        INFO(joined(branchNames));
        // Folded, the comparison is the pseudo-instruction's own.
        CHECK(std::ranges::count(branchNames, row.compare) == (row.setccs == 0 ? 0 : 1));
        CHECK(std::ranges::count(branchNames, std::string_view { "Setcc8R" }) == row.setccs);
        CHECK(std::ranges::contains(branchNames, std::string_view { "float-compare-branch" })
              == (row.setccs == 0));
        // select(1, 0, a <op> b): a cmov on the comparison.
        auto const select = selectOf(moduleOf(
            row.type,
            row.type,
            code(
                { i32Const(1), i32Const(0), localGet(0), localGet(1), { row.opcode }, { 0x1B }, { 0x1A } })));
        auto const selectNames = namesOf(*select->function);
        INFO(joined(selectNames));
        CHECK(std::ranges::count(selectNames, row.compare) == 1);
        CHECK(std::ranges::count(selectNames, std::string_view { "Setcc8R" }) == row.setccs);
    }
}

TEST_CASE("Selector.andsWithAConstantTestIntoTheirBranchAndSelect")
{
    // A branch or a select on an and with a constant of one use, in the block, or on its zero test, tests the
    // operand against the constant (test x, imm) with no and, no copy for it and no test of its result: the
    // callref benchmark's mov r13, rbx; and r13d, 15; test r13d, r13d; je is test ebx, 15; je. An and of a
    // second use, or with a constant no immediate holds, keeps its and. Lowering.andsWithAConstantTested-
    // MatchTheReference runs them.
    auto const i32 = isoline::binary::I32;
    auto const i64 = isoline::binary::I64;
    struct Row
    {
        std::string_view name;
        ValueType type;
        Bytes condition;       ///< Its instructions, leaving the I32 condition.
        std::string_view test; ///< The test it emits; empty where its and stays.
    };
    auto const and32 = code({ localGet(0), i32Const(15), { 0x71 } });
    auto const and64 = code({ localGet(0), i64Const(-16), { 0x83 } });
    auto const wide64 = code({ localGet(0), i64Const(int64_t { 1 } << 40), { 0x83 } });
    auto const rows = std::to_array<Row>({
        { "i32: x & 15", i32, and32, "Test32RI" },
        { "i32: eqz(x & 15)", i32, code({ and32, { 0x45 } }), "Test32RI" },
        { "i64: x & -16, wrapped", i64, code({ and64, { 0xA7 } }), "" },
        { "i64: eqz(x & -16)", i64, code({ and64, { 0x50 } }), "Test64RI" },
        { "i64: eqz(x & 1 << 40), no immediate", i64, code({ wide64, { 0x50 } }), "" },
        { "i32: eqz(x & 15), the and stored too",
          i32,
          code({ and32, { 0x22, 0x02 }, { 0x45 }, i32Const(0), localGet(2), { 0x36, 0x02, 0x00 } }),
          "" },
    });
    auto const isAnd = [](std::string_view name) {
        return name.starts_with("And");
    };
    for (auto const& row: rows)
    {
        INFO(row.name);
        // block (br_if 0 (condition)) end: a branch on it.
        auto const branch = selectOf(
            moduleOf(row.type, row.type, code({ { 0x02, 0x40 }, row.condition, { 0x0D, 0x00 }, { 0x0B } })));
        auto const branchNames = namesOf(*branch->function);
        INFO(joined(branchNames));
        // select(1, 0, condition): a cmov on it.
        auto const select = selectOf(moduleOf(
            row.type, row.type, code({ i32Const(1), i32Const(0), row.condition, { 0x1B }, { 0x1A } })));
        auto const selectNames = namesOf(*select->function);
        INFO(joined(selectNames));
        auto const fused = !row.test.empty();
        CHECK((std::ranges::count_if(branchNames, isAnd) == 0) == fused);
        CHECK((std::ranges::count_if(selectNames, isAnd) == 0) == fused);
        if (fused)
            CHECK(std::ranges::contains(selectNames, row.test));
    }
}

TEST_CASE("Selector.twoAddressCopiesMoveTheWholeRegister")
{
    // A two-address I32 operation copies its first operand and rewrites the copy with a 32-bit form, which
    // writes all 64 bits: the copy is mov r64, which the encoder leaves out where the allocator puts it onto
    // its source (base64's mov r32, r32 before every 32-bit operation). Each emitter kind that copies.
    auto const i32 = isoline::binary::I32;
    struct Case
    {
        std::string_view name; ///< The operation.
        Bytes body;            ///< Its function body.
        std::string_view form; ///< The form that rewrites the copy.
    };
    using Names = std::vector<std::string_view>;
    auto const cases = std::to_array<Case>({
        { "i32.sub of two locals", code({ localGet(0), localGet(1), { 0x6B, 0x1A } }), "Sub32RR" },
        { "i32.xor of a constant", code({ localGet(0), i32Const(-1), { 0x73, 0x1A } }), "Xor32RI8" },
        { "i32.shl of a local", code({ localGet(0), localGet(1), { 0x74, 0x1A } }), "Shl32RCl" },
        { "i32.shr_u of a constant", code({ localGet(0), i32Const(8), { 0x76, 0x1A } }), "Shr32RI8" },
        { "i32.add of a load",
          code({ localGet(0), localGet(1), memoryAccess(0x28, 0, 0), { 0x6A, 0x1A } }),
          "Add32RM" },
    });
    for (auto const& row: cases)
    {
        INFO(row.name);
        auto const selected = selectOf(moduleOf(i32, i32, row.body));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(findRun(names, Names { "Mov64RR", row.form }).has_value());
        CHECK_FALSE(findRun(names, Names { "Mov32RR", row.form }).has_value());
    }
}

TEST_CASE("Selector.clampsReadTheFunctionsZero")
{
    // Under SpectreGuard::Enabled each checked access clamps its pointer with a cmov of 0, read from the
    // function's one constant 0 (Writer::clampZero()): no register is made 0 for it, in any block, and each
    // clamp keeps its compare and cmov.
    auto const i32 = isoline::binary::I32;
    auto const load = [](uint32_t local) {
        return code({ localGet(local), memoryAccess(0x28, 2, 0), { 0x1A } });
    };
    struct Case
    {
        std::string_view name;
        Bytes body;
        SpectreGuard spectre;
        std::size_t zeros;  ///< Constants of 0 in the function's pool.
        std::size_t clamps; ///< cmovs of a constant.
    };
    for (auto const& row: std::to_array<Case>({
             { "one load", load(0), SpectreGuard::Enabled, 1, 1 },
             { "three loads", code({ load(0), load(1), load(2) }), SpectreGuard::Enabled, 1, 3 },
             { "loads in two blocks",
               code({ load(0), localGet(1), { 0x04, 0x40 }, load(2), { 0x0B } }),
               SpectreGuard::Enabled,
               1,
               2 },
             { "three loads, unguarded", code({ load(0), load(1), load(2) }), SpectreGuard::Disabled, 0, 0 },
         }))
    {
        INFO(row.name);
        auto const selected =
            selectOf(moduleOf(i32, i32, row.body), SelectionOptions { .spectre = row.spectre });
        auto const& function = *selected->function;
        auto materialized = std::size_t { 0 };
        auto clamps = std::size_t { 0 };
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const instruction: function.instructions(isoline::compiler::machine::BlockId { block }))
            {
                auto const opcode = function.instruction(instruction).opcode;
                auto const operands = function.operands(instruction);
                if (opcode == isoline::compiler::x86_64::opcodeOf(Mnemonic::Cmovcc64RM))
                {
                    ++clamps;
                    auto const& constant = std::get<isoline::compiler::machine::ConstantOperand>(operands[2]);
                    CHECK(function.constants()[constant.slot] == 0);
                }
                if (opcode == isoline::compiler::x86_64::opcodeOf(Mnemonic::Mov32RI)
                    && std::get<isoline::compiler::machine::Immediate>(operands[1]).value == 0)
                    ++materialized;
            }
        CHECK(materialized == 0);
        CHECK(std::ranges::count(function.constants(), uint64_t { 0 })
              == static_cast<std::ptrdiff_t>(row.zeros));
        CHECK(clamps == row.clamps);
    }
}

TEST_CASE("Selector.indexClampFollowsTheMinimum")
{
    // Where an access lies within its memory's declared minimum, its check clamps index + offset and the
    // access reads [base + reach]: no pointer of its own (intermediate::MemoryClampTable); elsewhere, and in
    // a memory of minimum 0, the check clamps a pointer the access reads alone. A covered access a dominating
    // index-clamped check serves moves its address on by a displacement, with no guardAddress select.
    auto const i32 = isoline::binary::I32;
    auto const load = [](uint8_t opcode, uint32_t align, uint32_t offset) {
        return code({ localGet(2), memoryAccess(opcode, align, offset), { 0x1A } });
    };
    struct Case
    {
        std::string_view name;
        uint64_t minimumPages; ///< The memory's declared minimum.
        Bytes body;
        std::size_t indexed; ///< The accesses read through [base + reach]: each one where MemoryClamp::Index.
        std::size_t selects; ///< guardAddress's test + cmove pairs.
    };
    for (auto const& row: std::to_array<Case>({
             { "within one page", 1, load(0x28, 2, 8), 1, 0 },
             { "at the page's end", 1, load(0x28, 2, 65'532), 1, 0 },
             { "past the page", 1, load(0x28, 2, 65'533), 0, 0 },
             { "minimum 0", 0, load(0x28, 2, 8), 0, 0 },
             { "covered, within", 1, code({ load(0x29, 3, 0), load(0x28, 2, 4) }), 2, 0 },
             { "covered, minimum 0", 0, code({ load(0x29, 3, 0), load(0x28, 2, 4) }), 0, 1 },
         }))
    {
        INFO(row.name);
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { i32, i32, i32 }, .results = {} });
        builder.function(0, {}, row.body);
        builder.memory(isoline::binary::MemoryType {
            .limits = isoline::binary::Limits { .min = row.minimumPages,
                                                .max = std::nullopt,
                                                .addressType = isoline::binary::AddressType::I32 } });
        auto const selected = selectOf(
            builder,
            SelectionOptions { .optimization = isoline::compiler::x86_64::testing::Optimization::Passes });
        auto const& function = *selected->function;
        INFO(joined(namesOf(function)));
        auto indexed = std::size_t { 0 };
        auto selects = std::size_t { 0 };
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const instruction: function.instructions(isoline::compiler::machine::BlockId { block }))
            {
                auto const opcode = function.instruction(instruction).opcode;
                if (opcode == isoline::compiler::x86_64::opcodeOf(Mnemonic::Test64RR))
                    ++selects;
                if (opcode != isoline::compiler::x86_64::opcodeOf(Mnemonic::Mov32RM)
                    && opcode != isoline::compiler::x86_64::opcodeOf(Mnemonic::Mov64RM))
                    continue;
                auto const& memory =
                    std::get<isoline::compiler::machine::MemoryOperand>(function.operands(instruction)[1]);
                if (memory.index.kind == isoline::compiler::machine::RegisterKind::Virtual)
                    ++indexed;
            }
        CHECK(indexed == row.indexed);
        CHECK(selects == row.selects);
    }
}

TEST_CASE("Selector.anIndexClampWithoutOffsetCopiesTheIndexWhole")
{
    // An index-clamped check's reach is index + offset, which its cmova writes: without an offset, a whole
    // copy of the index (Mov64RR), which the allocator may coalesce and the encoder then leaves out, not a
    // lea of the index alone; with one, the lea that adds it. The bound less the access's size takes a lea
    // either way, and the entry copies the three arguments.
    auto const i32 = isoline::binary::I32;
    for (auto const& [name, offset, lea]:
         { std::tuple { "at offset 0", 0U, false }, std::tuple { "at offset 8", 8U, true } })
    {
        INFO(name);
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { i32, i32, i32 }, .results = {} });
        builder.function(0, {}, code({ localGet(2), memoryAccess(0x28, 2, offset), { 0x1A } }));
        builder.memory(isoline::binary::MemoryType {
            .limits = isoline::binary::Limits {
                .min = 1, .max = std::nullopt, .addressType = isoline::binary::AddressType::I32 } });
        auto const selected = selectOf(
            builder,
            SelectionOptions { .optimization = isoline::compiler::x86_64::testing::Optimization::Passes });
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::count(names, std::string_view { "Lea64RM" }) == (lea ? 2 : 1));
        CHECK(std::ranges::count(names, std::string_view { "Mov64RR" }) == (lea ? 3 : 4));
    }
}

TEST_CASE("Selector.aSwitchOnABoundedIndexNeedsNoGuard")
{
    // br_table of four targets and a fallback, on an index its operations bound by four
    // (intermediate::knownBitsOf()), four being the fallback's entry, the last of the table's five: the
    // switch goes without a guard; an index that may pass four, or that nothing bounds, keeps the clamp, or
    // without Spectre mitigations the compare and branch.
    auto const i32 = isoline::binary::I32;
    using isoline::compiler::x86_64::SwitchGuard;
    struct Row
    {
        std::string_view name;
        Bytes index; ///< Pushes the index.
        SpectreGuard spectre;
        SwitchGuard guard;
    };
    auto const by = [](uint8_t opcode, int32_t constant) {
        return code({ localGet(0), isoline::binary::testing::i32Const(constant), { opcode } });
    };
    for (auto const& row: std::to_array<Row>({
             { "x & 3", by(0x71, 3), SpectreGuard::Enabled, SwitchGuard::Bounded },
             { "3 & x",
               code({ isoline::binary::testing::i32Const(3), localGet(0), { 0x71 } }),
               SpectreGuard::Enabled,
               SwitchGuard::Bounded },
             { "x & 4", by(0x71, 4), SpectreGuard::Enabled, SwitchGuard::Bounded },
             { "x & 5", by(0x71, 5), SpectreGuard::Enabled, SwitchGuard::Clamp },
             { "x rem_u 4", by(0x70, 4), SpectreGuard::Enabled, SwitchGuard::Bounded },
             { "x rem_u 5", by(0x70, 5), SpectreGuard::Enabled, SwitchGuard::Bounded },
             { "x rem_u 6", by(0x70, 6), SpectreGuard::Enabled, SwitchGuard::Clamp },
             { "x >> 30", by(0x76, 30), SpectreGuard::Enabled, SwitchGuard::Bounded },
             { "x >> 62, which shifts by 30", by(0x76, 62), SpectreGuard::Enabled, SwitchGuard::Bounded },
             { "x >> 33, which shifts by 1", by(0x76, 33), SpectreGuard::Enabled, SwitchGuard::Clamp },
             { "x >> 29", by(0x76, 29), SpectreGuard::Enabled, SwitchGuard::Clamp },
             { "x", localGet(0), SpectreGuard::Enabled, SwitchGuard::Clamp },
             { "x, no Spectre mitigation", localGet(0), SpectreGuard::Disabled, SwitchGuard::Branch },
             { "x & 3, no Spectre mitigation", by(0x71, 3), SpectreGuard::Disabled, SwitchGuard::Bounded },
         }))
    {
        INFO(row.name);
        // Five nested blocks; br_table 0 1 2 3, the fallback 4.
        auto body = Bytes {};
        for ([[maybe_unused]] auto const level: std::views::iota(0, 5))
            body = code({ body, { 0x02, 0x40 } });
        body = code({ body, row.index, { 0x0E, 0x04, 0x00, 0x01, 0x02, 0x03, 0x04 } });
        for ([[maybe_unused]] auto const level: std::views::iota(0, 5))
            body = code({ body, { 0x0B } });
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { i32 }, .results = {} });
        builder.function(0, {}, body);
        auto const selected = selectOf(builder, SelectionOptions { .spectre = row.spectre });
        auto const& function = *selected->function;
        INFO(joined(namesOf(function)));
        auto guards = std::vector<int64_t> {};
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const instruction: function.instructions(isoline::compiler::machine::BlockId { block }))
                if (function.instruction(instruction).opcode
                    == isoline::compiler::x86_64::opcodeOf(isoline::compiler::x86_64::Pseudo::Switch))
                    guards.push_back(
                        std::get<isoline::compiler::machine::Immediate>(function.operands(instruction)[4])
                            .value);
        REQUIRE(guards.size() == 1);
        auto const expected = static_cast<int64_t>(std::to_underlying(row.guard));
        CHECK(guards[0] == expected);
    }
}

TEST_CASE("Selector.storesAConstantAsAnImmediate")
{
    // A store of a constant writes it as the store's immediate (sieve's mov byte ptr [p], 0), so that it
    // takes no register: a byte's low bits, a 32-bit store's, and a 64-bit store's when it fits a
    // sign-extended 32 bits. A 2-byte store and a 64-bit constant past 32 bits keep a register.
    auto const i32 = isoline::binary::I32;
    struct Case
    {
        std::string_view name; ///< The store.
        Bytes body;            ///< Its function body.
        std::string_view form; ///< The store's form.
        bool materializes;     ///< Whether the constant takes a register.
    };
    auto const cases = std::to_array<Case>({
        { "i32.store8 of 0", code({ localGet(2), i32Const(0), memoryAccess(0x3A, 0, 0) }), "Mov8MI", false },
        { "i32.store8 of 511",
          code({ localGet(2), i32Const(511), memoryAccess(0x3A, 0, 0) }),
          "Mov8MI",
          false },
        { "i32.store of -1",
          code({ localGet(2), i32Const(-1), memoryAccess(0x36, 0, 0) }),
          "Mov32MI",
          false },
        { "i64.store32 of 2^40 + 5",
          code({ localGet(2), i64Const((int64_t { 1 } << 40) + 5), memoryAccess(0x3E, 0, 0) }),
          "Mov32MI",
          false },
        { "i64.store of -7",
          code({ localGet(2), i64Const(-7), memoryAccess(0x37, 0, 0) }),
          "Mov64MI32",
          false },
        // -2^31, the least a sign-extended imm32 holds, and 2^31, the least past it.
        { "i64.store of -2^31",
          code({ localGet(2),
                 i64Const(int64_t { std::numeric_limits<int32_t>::min() }),
                 memoryAccess(0x37, 0, 0) }),
          "Mov64MI32",
          false },
        { "i64.store of 2^31",
          code({ localGet(2), i64Const(int64_t { 1 } << 31), memoryAccess(0x37, 0, 0) }),
          "Mov64MR",
          true },
        { "i64.store of 2^40",
          code({ localGet(2), i64Const(int64_t { 1 } << 40), memoryAccess(0x37, 0, 0) }),
          "Mov64MR",
          true },
        { "i32.store16 of 7", code({ localGet(2), i32Const(7), memoryAccess(0x3B, 0, 0) }), "Mov16MR", true },
    });
    for (auto const& row: cases)
    {
        INFO(row.name);
        auto const selected = selectOf(moduleOf(i32, i32, row.body));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::contains(names, row.form));
        CHECK(selected->statistics.hitsOf(SelectionRowId::StoreImmediate) == (row.materializes ? 0U : 1U));
        // The checked access's Spectre clamp reads the function's constant 0; the stored constant is
        // materialized only when kept.
        auto const materialized = std::ranges::count(names, std::string_view { "Mov32RI" })
                                  + std::ranges::count(names, std::string_view { "Mov64RI" });
        CHECK(materialized == (row.materializes ? 1 : 0));
    }
}

TEST_CASE("Selector.featureGatedRowsFallBack")
{
    struct Case
    {
        std::string_view name;   ///< The instruction.
        Bytes body;              ///< Its function body.
        SelectionRowId gated;    ///< The row its feature enables.
        SelectionRowId baseline; ///< The row it falls back to.
        std::string_view form;   ///< The gated row's instruction.
    };
    auto const i32 = isoline::binary::I32;
    auto const f32 = isoline::binary::F32;
    auto const cases = std::vector<Case> {
        { "i32.popcnt",
          code({ localGet(0), { 0x69, 0x1A } }),
          SelectionRowId::I32PopcntPopcnt,
          SelectionRowId::I32Popcnt,
          "Popcnt32RR" },
        { "i32.clz",
          code({ localGet(0), { 0x67, 0x1A } }),
          SelectionRowId::I32ClzLzcnt,
          SelectionRowId::I32Clz,
          "Lzcnt32RR" },
        { "i32.ctz",
          code({ localGet(0), { 0x68, 0x1A } }),
          SelectionRowId::I32CtzTzcnt,
          SelectionRowId::I32Ctz,
          "Tzcnt32RR" },
        { "f32.nearest",
          code({ localGet(0), { 0x90, 0x1A } }),
          SelectionRowId::F32NearestSse41,
          SelectionRowId::F32Nearest,
          "RoundssRRI" },
    };
    for (auto const& entry: cases)
    {
        INFO(entry.name);
        auto const type = entry.name.starts_with("f32") ? f32 : i32;
        auto const with =
            selectOf(moduleOf(type, type, entry.body), SelectionOptions { .features = AllFeatures });
        auto const without = selectOf(moduleOf(type, type, entry.body));
        CHECK(with->statistics.hitsOf(entry.gated) == 1);
        CHECK(with->statistics.hitsOf(entry.baseline) == 0);
        CHECK(without->statistics.hitsOf(entry.gated) == 0);
        CHECK(without->statistics.hitsOf(entry.baseline) == 1);
        CHECK(std::ranges::contains(namesOf(*with->function), entry.form));
        CHECK_FALSE(std::ranges::contains(namesOf(*without->function), entry.form));
    }
    // Without SSE4.1, a rounding calls the FloatRound stub.
    auto const baseline = selectOf(moduleOf(f32, f32, code({ localGet(0), { 0x8D, 0x1A } })));
    CHECK(std::ranges::contains(namesOf(*baseline->function), std::string_view { "call-stub" }));
}

TEST_CASE("X86_64Selector.requiresIsASubsetTest")
{
    // D25: a row applies when every feature of its Requires set is the target's, not one of them.
    // f32.nearest's SSE4.1 row, made to require {AVX, FMA} in a table of the test's own, is skipped under
    // {AVX} alone and under {FMA} alone, and taken under both: a subset test, not an overlap.
    using isoline::compiler::machine::CpuFeature;
    using isoline::compiler::machine::CpuFeatures;
    auto table = std::vector<SelectionRow>(SelectionTable.begin(), SelectionTable.end());
    auto& gated = table[static_cast<std::size_t>(SelectionRowId::F32NearestSse41)];
    gated.requirement = CpuFeatures {}.with(CpuFeature::Avx).with(CpuFeature::Fma);
    auto const f32 = isoline::binary::F32;
    auto const module = moduleOf(f32, f32, code({ localGet(0), { 0x90, 0x1A } }));
    struct Case
    {
        CpuFeatures features {};
        SelectionRowId selected = SelectionRowId::F32Nearest;
    };
    auto const avx = CpuFeatures {}.with(CpuFeature::Avx);
    auto const fma = CpuFeatures {}.with(CpuFeature::Fma);
    for (auto const& entry: { Case { avx, SelectionRowId::F32Nearest },
                              Case { fma, SelectionRowId::F32Nearest },
                              Case { AllFeatures.with(CpuFeature::Avx), SelectionRowId::F32Nearest },
                              Case { avx.with(CpuFeature::Fma), SelectionRowId::F32NearestSse41 },
                              Case { AllFeatures.with(CpuFeature::Avx).with(CpuFeature::Fma),
                                     SelectionRowId::F32NearestSse41 } })
    {
        auto const selected =
            selectOf(module, SelectionOptions { .features = entry.features, .table = table });
        CHECK(selected->statistics.hitsOf(entry.selected) == 1);
        CHECK(selected->statistics.hitsOf(SelectionRowId::F32Nearest)
                  + selected->statistics.hitsOf(SelectionRowId::F32NearestSse41)
              == 1);
    }
}

TEST_CASE("X86_64Selector.anAlignedSlotTakesOnlyAProvenAlignment")
{
    // A legacy SSE packed operand (M128A) raises #GP at an address not 16-byte aligned, so the machine
    // verifier takes there only a memory operand whose alignment is proven: not a computed address, and not a
    // constant-pool slot, which is 8-byte aligned (ConstantSlotBytes; a V128 constant is the module's
    // pool's). The same operand stands in the unaligned move's M128 slot, and in the VEX form's.
    using isoline::compiler::machine::ConstantOperand;
    using isoline::compiler::machine::MachineFunction;
    using isoline::compiler::machine::MachineOperand;
    using isoline::compiler::machine::MemoryOperand;
    using isoline::compiler::machine::RegisterClass;
    using isoline::compiler::machine::RegisterOperand;
    auto const target = isoline::compiler::x86_64::X64Target::create(
        isoline::compiler::x86_64::testing::descriptionOf(SelectionOptions { .features = AllFeatures }));
    REQUIRE(target.has_value());
    /// The memory operand a case puts in the row's memory slot.
    enum class Address : uint8_t
    {
        Computed, ///< A base register's address.
        Constant, ///< A constant-pool slot's.
    };
    // Whether the verifier takes @p mnemonic's row with each register operand a fresh register of its class
    // and role, and an @p address in its memory slot.
    auto const verifies = [&](Mnemonic mnemonic, Address address) {
        auto arena = std::pmr::monotonic_buffer_resource {};
        auto function = MachineFunction { arena };
        auto const entry = function.createBlock(isoline::compiler::machine::Hotness::Normal);
        auto const memory =
            address == Address::Constant
                ? MachineOperand { ConstantOperand { .slot = 0 } }
                : MachineOperand { MemoryOperand {
                      .base = function.name(function.createVirtualRegister(RegisterClass::General)) } };
        auto operands = std::vector<MachineOperand> {};
        for (auto const& constraint: isoline::compiler::x86_64::constraintsOf(mnemonic))
            if (constraint.memory == isoline::compiler::machine::AllowsMemory::No)
                operands.emplace_back(RegisterOperand {
                    .name = function.name(function.createVirtualRegister(constraint.registerClass)),
                    .role = constraint.role });
            else
                operands.push_back(memory);
        std::ignore = function.append(entry, isoline::compiler::x86_64::opcodeOf(mnemonic), operands);
        return isoline::compiler::machine::verifyMachineFunction(function, *target).has_value();
    };
    for (auto const address: { Address::Computed, Address::Constant })
    {
        INFO("address " << (address == Address::Computed ? "computed" : "constant"));
        CHECK_FALSE(verifies(Mnemonic::MovapsRM, address));
        CHECK_FALSE(verifies(Mnemonic::MovapsMR, address));
        CHECK_FALSE(verifies(Mnemonic::AndpsRM, address));
        CHECK_FALSE(verifies(Mnemonic::PadddRM, address));
        CHECK_FALSE(verifies(Mnemonic::VmovapsRM, address));
        CHECK(verifies(Mnemonic::MovupsRM, address));
        CHECK(verifies(Mnemonic::MovdquMR, address));
        CHECK(verifies(Mnemonic::VandpsRRM, address));
        CHECK(verifies(Mnemonic::VmovupsRM, address));
    }
}

TEST_CASE("Selector.spectreGuardFollowsConfig")
{
    // checkMemory's cmova replaces the effective pointer (base + index + offset, a lea) by 0, after the
    // trap's ja: only under SpectreGuard::Enabled.
    auto const i32 = isoline::binary::I32;
    auto const body = code({ localGet(2), memoryAccess(0x28, 0, 8), { 0x1A } });
    auto const run = [&](SpectreGuard spectre) {
        return namesOf(
            *selectOf(moduleOf(i32, i32, body), SelectionOptions { .spectre = spectre })->function);
    };
    auto const enabled = run(SpectreGuard::Enabled);
    auto const disabled = run(SpectreGuard::Disabled);
    INFO(joined(enabled) << "\n" << joined(disabled));
    auto const guardEnabled = std::vector<std::string_view> { "Cmp64RR", "trap-if", "Cmovcc64RM", "Mov32RM" };
    auto const guardDisabled = std::vector<std::string_view> { "Cmp64RR", "trap-if", "Mov32RM" };
    CHECK(isoline::compiler::x86_64::testing::findRun(enabled, guardEnabled).has_value());
    CHECK_FALSE(std::ranges::contains(disabled, std::string_view { "Cmovcc64RM" }));
    CHECK(isoline::compiler::x86_64::testing::findRun(disabled, guardDisabled).has_value());
}

TEST_CASE("Selector.wideConstantsStayInRegisters")
{
    // A 64-bit comparison's or operation's constant past a sign-extended 32 bits is no immediate: it is
    // materialized, and the register form compares it (the operands' type decides, not the result's I32).
    auto const i64 = isoline::binary::I64;
    for (auto const& op: { Bytes { 0x53 }, Bytes { 0x7D } }) // i64.lt_s, i64.sub
    {
        auto const selected =
            selectOf(moduleOf(i64, i64, code({ localGet(0), i64Const(int64_t { 1 } << 40), op, { 0x1A } })));
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::contains(names, std::string_view { "Mov64RI" }));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Cmp64RI" }));
        CHECK((std::ranges::contains(names, std::string_view { "Cmp64RR" })
               || std::ranges::contains(names, std::string_view { "Sub64RR" })));
    }
}

TEST_CASE("Selector.stopsWhenCancelled")
{
    // One count of instructions across the phases: a function of N additions polls N times counting uses, N
    // deciding and N emitting (and some more for its entry), so a cancelled compile stops in the phase
    // where the count crosses the interval.
    constexpr auto Interval = 65'536;
    for (auto const additions: { Interval + 10, (Interval / 2) + 10, (Interval / 3) + 10 })
    {
        INFO(additions << " additions");
        auto body = Bytes {};
        body.reserve(static_cast<std::size_t>(additions) * 4);
        for ([[maybe_unused]] auto const index: std::views::iota(0, additions))
            body.insert(body.end(), { 0x20, 0x00, 0x20, 0x00, 0x6A, 0x21, 0x00 });
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { isoline::binary::I32 }, .results = {} });
        builder.function(0, {}, body);
        auto const translated = isoline::compiler::translation::testing::translateOf(builder);
        REQUIRE(translated->function.has_value());
        auto const options = SelectionOptions {};
        auto const target = isoline::compiler::x86_64::X64Target::create(
            isoline::compiler::x86_64::testing::descriptionOf(options));
        REQUIRE(target.has_value());
        auto const config =
            isoline::compiler::CompileConfig { isoline::compiler::x86_64::testing::descriptionOf(options),
                                               isoline::runtime::ExecutionMode::Production,
                                               SpectreGuard::Enabled };
        auto cancellation = isoline::compiler::CompileCancellation {};
        cancellation.cancel();
        auto const interruption = isoline::compiler::CancellationInterruption { cancellation };
        auto const context = isoline::compiler::machine::SelectionContext { .config = config,
                                                                            .module = *translated->module,
                                                                            .codeIndex = 0,
                                                                            .importedFunctions = 0,
                                                                            .interruption = interruption,
                                                                            .memory = translated->memory };
        auto selector =
            isoline::compiler::x86_64::Selector { options.features, target->conventions(), SelectionTable };
        auto const selected = selector.select(*translated->function, context);
        REQUIRE_FALSE(selected.has_value());
        CHECK(selected.error().code == isoline::compiler::CompileErrorCode::Cancelled);
    }
}

TEST_CASE("Selector.copiesAZeroHighHalfWhole")
{
    // i64.extend_i32_u of an i32.add's result: the add wrote a 32-bit form, so the high half is Zero already
    // and the extension is a whole-register copy (Mov64RR), which the allocator may coalesce away. Of a
    // parameter, whose high half the block does not know, it stays a zero-extending Mov32RR.
    for (auto const& [name, body, widened]:
         { std::tuple { "of an addition", code({ localGet(0), localGet(1), { 0x6A, 0xAD } }), true },
           // The extension's whole copy keeps the high half Zero: the wrap's copy of it is whole too.
           std::tuple { "of a wrap of an extension of an addition",
                        code({ localGet(0), localGet(1), { 0x6A, 0xAD, 0xA7, 0xAD } }),
                        true },
           std::tuple { "of a parameter", code({ localGet(0), { 0xAD } }), false } })
    {
        INFO(name);
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { isoline::binary::I32, isoline::binary::I32 },
                                .results = { isoline::binary::I64 } });
        builder.function(0, {}, body);
        auto const selected = selectOf(builder);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::contains(names, std::string_view { "Mov32RR" }) == !widened);
    }
}

TEST_CASE("Selector.contextLoadsShareMemoryZerosView")
{
    // memory.grow reloads the context, memory 0's base and bound among it, and the load after it reads both:
    // the two share one load of memory 0's view from the instance context (r14), as the function's entry
    // does, so the function loads the view twice, not four times.
    auto const body =
        code({ localGet(2), { 0x40, 0x00, 0x1A }, localGet(2), memoryAccess(0x28, 2, 0), { 0x1A } });
    auto const selected = selectOf(moduleOf(isoline::binary::I32, isoline::binary::I32, body));
    auto const& function = *selected->function;
    auto const memory0 = static_cast<int64_t>(
        isoline::compiler::layoutOf(isoline::compiler::InstanceContextField::Memory0).offset);
    auto const instanceContext = isoline::compiler::machine::RegisterName::of(
        isoline::compiler::x86_64::physical(isoline::compiler::x86_64::Gpr::R14));
    auto views = 0;
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.instructions(isoline::compiler::machine::BlockId { block }))
            for (auto const& operand: function.operands(index))
                if (auto const* address = std::get_if<isoline::compiler::machine::MemoryOperand>(&operand);
                    address != nullptr && address->base == instanceContext
                    && address->displacement == memory0)
                    ++views;
    INFO(joined(namesOf(function)));
    CHECK(views == 2);
}

TEST_CASE("Selector.tableZerosViewIsOneLoadFromTheContext")
{
    // Table 0's view is the context's table0 (r14 + InstanceContextField::Table0), one load, as memory 0's is
    // memory0; another table's is two, the context's tables, then its entry.
    constexpr auto Wat = std::string_view { R"((module
  (type $t (func (param i32) (result i32)))
  (table $first 2 funcref)
  (table $second 2 funcref)
  (func (param i32 i32) (result i32)
    (i32.add (call_indirect $first (type $t) (local.get 0) (local.get 1)) (table.size $second))))
)" };
    auto const bytes = isoline::text::compileText(Wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const selected = selectOf(*bytes);
    auto const& function = *selected->function;
    auto const instanceContext = isoline::compiler::machine::RegisterName::of(
        isoline::compiler::x86_64::physical(isoline::compiler::x86_64::Gpr::R14));
    auto const countOf = [&](isoline::compiler::InstanceContextField field) {
        auto const displacement = static_cast<int64_t>(isoline::compiler::layoutOf(field).offset);
        auto count = 0;
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const index: function.instructions(isoline::compiler::machine::BlockId { block }))
                for (auto const& operand: function.operands(index))
                    if (auto const* address =
                            std::get_if<isoline::compiler::machine::MemoryOperand>(&operand);
                        address != nullptr && address->base == instanceContext
                        && address->displacement == displacement)
                        ++count;
        return count;
    };
    INFO(joined(namesOf(function)));
    CHECK(countOf(isoline::compiler::InstanceContextField::Table0) == 1); // call_indirect's table 0
    CHECK(countOf(isoline::compiler::InstanceContextField::Tables) == 1); // table.size's table 1
}

TEST_CASE("Selector.pollsWhileItsMachineFunctionGrows")
{
    // A function of 64 loads: far too little work for selection's own count to ask anything (an interval of
    // 65'536 units), yet its machine function's pools grow as it is emitted. Each growth is polled
    // (MachineFunction::growAhead()): under an interruption that asks at every step, the first one stops the
    // selection. Unpolled, as std::vector grows, the selection would finish.
    auto body = Bytes {};
    for ([[maybe_unused]] auto const load: std::views::iota(0, 64))
    {
        auto const access = code({ localGet(2), memoryAccess(0x28, 2, 0), { 0x1A } });
        body.insert(body.end(), access.begin(), access.end());
    }
    auto const translated = isoline::compiler::translation::testing::translateOf(
        moduleOf(isoline::binary::I32, isoline::binary::I32, body));
    REQUIRE(translated->function.has_value());
    auto const options = SelectionOptions {};
    auto const target = isoline::compiler::x86_64::X64Target::create(
        isoline::compiler::x86_64::testing::descriptionOf(options));
    REQUIRE(target.has_value());
    auto const config =
        isoline::compiler::CompileConfig { isoline::compiler::x86_64::testing::descriptionOf(options),
                                           isoline::runtime::ExecutionMode::Production,
                                           SpectreGuard::Enabled };
    for (auto const& [continues, finished]:
         { std::pair { uint64_t { 1'000'000 }, true }, std::pair { uint64_t { 0 }, false } })
    {
        INFO("Stop after " << continues << " questions");
        auto const interruption =
            isoline::compiler::intermediate::testing::StoppingInterruption { continues, 1 };
        auto const context = isoline::compiler::machine::SelectionContext { .config = config,
                                                                            .module = *translated->module,
                                                                            .codeIndex = 0,
                                                                            .importedFunctions = 0,
                                                                            .interruption = interruption,
                                                                            .memory = translated->memory };
        auto selector =
            isoline::compiler::x86_64::Selector { options.features, target->conventions(), SelectionTable };
        auto const selected = selector.select(*translated->function, context);
        CHECK(interruption.questions() > 0);
        CHECK(selected.has_value() == finished);
        if (!finished)
        {
            REQUIRE_FALSE(selected.has_value());
            CHECK(selected.error().code == isoline::compiler::CompileErrorCode::Cancelled);
            CHECK(interruption.questions() == 1);
        }
    }
}

namespace
{

/// Every row's emission, built again at run time from Selection.def's Emitter column.
std::vector<Emission> emissionsAtRunTime()
{
    using namespace isoline::compiler::x86_64::emitters;
    using isoline::compiler::x86_64::EmitterKind;
    using isoline::compiler::x86_64::StepRowId;
    using isoline::compiler::x86_64::StubRowId;
    using enum isoline::compiler::x86_64::EmitterKind;
    using enum isoline::compiler::x86_64::ConditionCode;
    using enum isoline::compiler::x86_64::VectorEncoding;
    using enum isoline::compiler::x86_64::VectorSequence;
    using enum isoline::compiler::x86_64::VectorTier;
    auto emissions = std::vector<Emission> {};
#define ISOLINE_SELECTION(rowName, rowRoot, rowPattern, rowRequires, rowCost, rowEmitter) \
    emissions.push_back(rowEmitter);
#include <isoline/compiler/x86_64/Selection.def>
#undef ISOLINE_SELECTION
    return emissions;
}

} // namespace

TEST_CASE("Selector.emittersSpellTheirRows")
{
    // The Emitter column's helpers, run at run time, give what the table holds; and every row is named.
    auto const emissions = emissionsAtRunTime();
    REQUIRE(emissions.size() == SelectionTable.size());
    for (auto const& row: SelectionTable)
    {
        INFO(row.name);
        CHECK(emissions[static_cast<std::size_t>(row.row)] == row.emitter);
        CHECK(isoline::compiler::x86_64::nameOf(row.row) == row.name);
    }
}

TEST_CASE("Selector.spectreRowsFollowStrategy")
{
    // The clamp follows the strategy: IndexOnly selects 0 with a cmov under SpectreGuard::Enabled and not
    // under Disabled; Elided compares nothing, so it emits no cmov under either.
    auto const i32 = isoline::binary::I32;
    auto const body = code({ localGet(0), memoryAccess(0x28, 0, 8), { 0x1A } });
    for (auto const spectre: { SpectreGuard::Enabled, SpectreGuard::Disabled })
        for (auto const reservation: { uint64_t { 1 } << 20, uint64_t { 4 } << 30 })
        {
            INFO("spectre " << static_cast<int>(spectre) << " reservation " << reservation);
            auto options = SelectionOptions { .spectre = spectre };
            options.translation.guardLayout =
                isoline::runtime::MemoryLayout { .reservationBytes = reservation,
                                                 .guardBytes = uint64_t { 32 } << 20 };
            auto const selected = selectOf(moduleOf(i32, i32, body), options);
            auto const names = namesOf(*selected->function);
            INFO(joined(names));
            auto const elided = reservation == (uint64_t { 4 } << 30);
            CHECK(selected->statistics.hitsOf(elided ? SelectionRowId::UnguardedAddress
                                                     : SelectionRowId::CheckMemoryIndex)
                  == 1);
            CHECK(std::ranges::contains(names, std::string_view { "Cmovcc64RM" })
                  == (!elided && spectre == SpectreGuard::Enabled));
        }
}

TEST_CASE("Selector.comparisonsFoldIntoTrapsAndNullTests")
{
    // A trap's or a branch's condition defined by a comparison of one use in the block is that comparison's
    // flags (CompareIntoTrap, CompareIntoBranch): no setcc, no movzx, no second test. ref.is_null is such a
    // comparison, a test of the Ref's kind byte; and call_ref tests no reference translation proved not null.
    struct Case
    {
        std::string_view name;              ///< What it is.
        std::string_view body;              ///< Function 0's body, of (param i32 i32) (result i32).
        std::vector<SelectionRowId> rows;   ///< The fusing rows it selects, once each.
        std::vector<SelectionRowId> unused; ///< The rows it no longer selects.
        uint32_t byteTests; ///< How many Test8RR it holds outside a compare-branch, which names its form.
    };
    using enum SelectionRowId;
    auto const cases = std::to_array<Case>({
        { "call_indirect: the type check",
          "(call_indirect $t (type $unary) (local.get 1) (local.get 0))",
          { TrapIfCompare },
          { TrapIf, I32Ne, LoadDispatchType },
          0 },
        { "ref.as_non_null, then call_ref: one test, the trap's",
          "(call_ref $unary (local.get 1) (ref.as_non_null (table.get $typed (local.get 0))))",
          { TrapIfCompare },
          { TrapIf, RefIsNull },
          1 },
        { "br_on_null, then call_ref: one test, the branch's",
          "(block $null (return (call_ref $unary (local.get 1)"
          " (br_on_null $null (table.get $typed (local.get 0)))))) (i32.const -1)",
          { BranchCompare },
          { Branch, RefIsNull },
          0 },
        { "call_ref of a reference not proved: its own test",
          "(call_ref $unary (local.get 1) (table.get $typed (local.get 0)))",
          {},
          { RefIsNull },
          1 },
        { "a division's zero divisor",
          "(i32.div_u (local.get 0) (local.get 1))",
          { TrapIfCompare },
          { TrapIf, I32Eqz },
          0 },
    });
    for (auto const& [name, body, rows, unused, byteTests]: cases)
    {
        INFO(name);
        auto const wat = std::format(R"((module
  (type $unary (func (param i32) (result i32)))
  (table $t 2 funcref)
  (table $typed 2 (ref null $unary))
  (func (param i32 i32) (result i32) {}))
)",
                                     body);
        auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto const selected = selectOf(*bytes);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        for (auto const row: rows)
            CHECK(selected->statistics.hitsOf(row) == 1);
        for (auto const row: unused)
            CHECK(selected->statistics.hitsOf(row) == 0);
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Setcc8R" }));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Movzx32R8" }));
        CHECK(std::ranges::count(names, std::string_view { "Test8RR" }) == byteTests);
        // call_indirect's type check reads the row's TypeId in memory.
        if (name.starts_with("call_indirect"))
            CHECK(std::ranges::contains(names, std::string_view { "Cmp32RM" }));
    }
}

TEST_CASE("Selector.typeCheckReadsTheRowInMemoryOnlyWhereItMayMove")
{
    // call_indirect's type check reads the dispatch row's TypeId as its cmp's memory operand (Cmp32RM), which
    // moves the read from its loadDispatchType down to the trap: for i32.eq and i32.ne, whichever operand it
    // is, and only within the block and past nothing that writes. Each case rewrites the check translation
    // emits into one no translation emits.
    using isoline::compiler::intermediate::BlockId;
    using isoline::compiler::intermediate::Function;
    struct Check
    {
        uint32_t read;    ///< The loadDispatchType.
        uint32_t compare; ///< The comparison of the TypeId it reads.
    };
    struct Case
    {
        std::string_view name;             ///< What the rewrite makes of the check.
        void (*rewrite)(Function&, Check); ///< Rewrites function 0's check.
        bool readsInMemory;                ///< Whether the cmp reads the TypeId in memory.
    };
    auto const cases = std::to_array<Case>({
        { "as translated", [](Function&, Check) {}, true },
        { "an i32.eq",
          [](Function& function, Check check) {
              function.instruction(check.compare).operation = Operation::I32Eq;
          },
          true },
        { "the TypeId read is the second operand",
          [](Function& function, Check check) {
              std::ranges::reverse(function.operands(function.instruction(check.compare).operands));
          },
          true },
        { "an ordered comparison",
          [](Function& function, Check check) {
              function.instruction(check.compare).operation = Operation::I32LtU;
          },
          false },
        { "a comparison with a parameter, which no instruction defines",
          [](Function& function, Check check) {
              auto const parameter = function.operands(function.block(BlockId { 0 }).parameters)[0];
              function.operands(function.instruction(check.compare).operands)[0] = parameter;
          },
          false },
        { "a store between the read and the trap",
          [](Function& function, Check check) {
              auto& instructions = function.block(BlockId { 0 }).instructions;
              auto const store = std::ranges::find_if(instructions, [&](uint32_t index) {
                  return function.instruction(index).operation == Operation::StoreGlobal;
              });
              REQUIRE(store != instructions.end());
              auto const read = std::ranges::find(instructions, check.read);
              REQUIRE(store < read);
              std::rotate(store, store + 1, read + 1);
          },
          false },
        { "the read in the block before the trap's",
          [](Function& function, Check check) {
              auto builder = isoline::compiler::intermediate::Builder { function };
              auto const after = builder.createBlock();
              auto& instructions = function.block(BlockId { 0 }).instructions;
              auto const compare = std::ranges::find(instructions, check.compare);
              REQUIRE(compare != instructions.end());
              function.block(after).instructions.assign(compare, instructions.end());
              instructions.erase(compare, instructions.end());
              builder.switchTo(BlockId { 0 });
              builder.jump(after, {});
          },
          false },
    });
    auto const bytes = isoline::text::compileText(R"((module
  (type $unary (func (param i32) (result i32)))
  (table $t 2 funcref)
  (global $g (mut i32) (i32.const 0))
  (func (param i32 i32) (result i32)
    (global.set $g (local.get 1))
    (call_indirect $t (type $unary) (local.get 1) (local.get 0))))
)",
                                                  isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    for (auto const& [name, rewrite, readsInMemory]: cases)
    {
        INFO(name);
        auto options = SelectionOptions {};
        options.rewrite = [rewrite](Function& function) {
            auto read = std::optional<uint32_t> {};
            auto compare = std::optional<uint32_t> {};
            for (auto const index: std::views::iota(0U, function.instructionCount()))
            {
                auto const operation = function.instruction(index).operation;
                if (operation == Operation::LoadDispatchType)
                    read = index;
                else if (operation == Operation::I32Ne && read)
                    compare = index;
            }
            REQUIRE(read.has_value());
            REQUIRE(compare.has_value());
            rewrite(function, Check { .read = *read, .compare = *compare });
        };
        auto const selected = selectOf(*bytes, options);
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(selected->statistics.hitsOf(SelectionRowId::TrapIfCompare) == 1);
        CHECK(std::ranges::contains(names, std::string_view { "Cmp32RM" }) == readsInMemory);
    }
}

TEST_CASE("X86_64Selector.refusesWhatNoRowLowers")
{
    // A function whose operation's row is Unlowered is refused, the row's feature named; and one of a V128
    // value, where the features selection lowers lack SIMD, is refused naming SIMD before any row is read.
    auto const add =
        moduleOf(isoline::binary::I32,
                 isoline::binary::I32,
                 code({ localGet(0), localGet(1), opcodeBytes(isoline::binary::Opcode::I32Add), { 0x1A } }));
    auto unlowered = std::vector<SelectionRow>(SelectionTable.begin(), SelectionTable.end());
    for (auto& row: unlowered)
        if (row.root == Operation::I32Add)
            row.emitter = isoline::compiler::x86_64::emitters::unlowered(isoline::Feature::WideArithmetic);
    auto options = SelectionOptions {};
    options.table = unlowered;
    auto const refused = isoline::compiler::x86_64::testing::trySelectOf(add.build(), options);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == isoline::compiler::CompileErrorCode::UnsupportedFeature);
    CHECK(refused.error().feature == isoline::Feature::WideArithmetic);
    CHECK(refused.error().function == 0);

    auto const vectors = moduleOf(isoline::binary::V128,
                                  isoline::binary::V128,
                                  code({ localGet(0), localGet(1), localGet(2), { 0x1B, 0x1A } }));
    auto withoutSimd = SelectionOptions {};
    withoutSimd.lowered = isoline::compiler::moduleFeatures(isoline::compiler::machine::Architecture::X64)
                              .without(isoline::Feature::Simd)
                              .without(isoline::Feature::RelaxedSimd);
    auto const noSimd = isoline::compiler::x86_64::testing::trySelectOf(vectors.build(), withoutSimd);
    REQUIRE_FALSE(noSimd.has_value());
    CHECK(noSimd.error().code == isoline::compiler::CompileErrorCode::UnsupportedFeature);
    CHECK(noSimd.error().feature == isoline::Feature::Simd);
}

TEST_CASE("Selector.edgeOnlyConstantsAreMaterializedOnTheirEdge")
{
    // A loop's exit value set to a constant on its last iteration's path (local 1 = 1337), merged with
    // another exit's: the constant is an argument of the loop's exit edge only, materialized in the edge's
    // split block, not in the loop where every iteration ran it (shootout-base64's decoder, #42). A constant
    // a jump passes on is materialized before the jump, and one the loop reads stays where it is.
    auto const wat = std::string_view { R"((module
      (func (param i32) (result i32) (local i32 i32)
        block
          loop
            local.get 2
            i32.const 7
            i32.eq
            if
              i32.const 7
              local.set 1
              br 2
            end
            i32.const 1337
            local.set 1
            local.get 2
            i32.const 1
            i32.add
            local.tee 2
            local.get 0
            i32.ne
            br_if 0
          end
        end
        local.get 1)))" };
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const selected = isoline::compiler::x86_64::testing::selectOf(
        *bytes,
        isoline::compiler::x86_64::testing::SelectionOptions {
            .optimization = isoline::compiler::x86_64::testing::Optimization::Passes });
    auto const& function = *selected->function;
    auto const materializes = [&](isoline::compiler::machine::BlockId block, int64_t value) {
        return std::ranges::any_of(function.instructions(block), [&](uint32_t index) {
            auto const operands = function.operands(index);
            return isoline::compiler::x86_64::mnemonicOf(function.instruction(index).opcode)
                       == Mnemonic::Mov32RI
                   && operands.size() == 2
                   && std::holds_alternative<isoline::compiler::machine::Immediate>(operands[1])
                   && std::get<isoline::compiler::machine::Immediate>(operands[1]).value == value;
        });
    };
    auto blocks = std::vector<isoline::compiler::machine::BlockId> {};
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        if (materializes(isoline::compiler::machine::BlockId { block }, 1337))
            blocks.push_back(isoline::compiler::machine::BlockId { block });
    REQUIRE(blocks.size() == 1);
    // The edge's own block: one edge out, to the join whose parameter takes it.
    auto const edges = function.edges(blocks.front());
    REQUIRE(edges.size() == 1);
    CHECK(!function.parameters(edges.front().target).empty());
}
